package com.sottr.android;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Handler;
import android.os.Looper;
import android.util.SparseArray;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;

/**
 * Classic Layout A (sottr-native-touch-v1 keeps it as the Controls
 * option; NativePadView is the default). Xbox gamepad layout: LT/LB and
 * RT/RB shoulders, D-pad, left/right sticks, coloured A/B/X/Y, View/Menu.
 * The game prompts A/B at its dialogs ("A YES / B NO"), so A/B here are
 * the confirm/cancel buttons. Internally every button drives XInput
 * pad 0 + Windows.Gaming.Input (the game sees its original Xbox
 * controller) AND the matching keyboard key (A=Enter, B=Esc at dialogs;
 * A=Space jump, B=C crouch in gameplay), because the game also asks for
 * keyboard input and only reads keys via raw input. No keyboard grid.
 * Drag anywhere else = camera look; a real hardware gamepad still works
 * alongside (merged in native code) and hides this overlay.
 */
public class PadView extends View implements TouchOverlay {
    static final int DPAD_UP = 0x1, DPAD_DOWN = 0x2, DPAD_LEFT = 0x4, DPAD_RIGHT = 0x8;
    static final int START = 0x10, BACK = 0x20, LS = 0x40, RS = 0x80, LB = 0x100, RB = 0x200;
    static final int A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000;
    static final int LT = 1 << 16, RT = 1 << 17;

    private static final int GAME = 0, ALWAYS = 2;

    static final String PREF_PAD_CUSTOM = "pad_custom_v2"; // id:fx,fy,size;... normalized (Sekiro ink HUD)
    static final String PREF_PAD_OPACITY = "pad_opacity"; // 20..100 %
    /* sottr-editor-tabs-v1: editor tabs. For Classic these are
     * editor-only filters over the one Layout A Xbox overlay (the
     * dynamic states live in NativePadView). Gameplay always shows the
     * full overlay, and a control has ONE shared saved position/size
     * no matter which tab edited it (same pad_custom record). */
    static final int EDIT_GAME = 0, EDIT_AIM = 1, EDIT_WEAPON = 2, EDIT_NAV = 3;
    private static final class Btn {
        final String id;
        final String glyph, label;
        float customFx = -1, customFy = -1, customSize = 1f, defR;
        final int bits, vk, kind;
        final RectF r = new RectF();
        Bitmap icon;
        Btn(String id, String glyph, String label, int bits, int kind) {
            this.id = id; this.glyph = glyph; this.label = label; this.bits = bits; this.vk = 0; this.kind = kind;
        }
    }

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), stroke = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG), small = new Paint(Paint.ANTI_ALIAS_FLAG),
            iconPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG),
            pressRing = new Paint(Paint.ANTI_ALIAS_FLAG),
            editRing = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF tmpRect = new RectF();
    private Bitmap stickRingBmp, stickKnobBmp;
    private final Btn[] btns = {
        // Sekiro HUD layout: shoulders, face buttons, dpad, stick clicks, view/menu, + Combat Art (LB|RB)
        new Btn("LT","LT", "", LT, GAME),
        new Btn("LB","LB", "", LB, GAME),
        new Btn("RT","RT", "", RT, GAME),
        new Btn("RB","RB", "", RB, GAME),
        new Btn("Y","Y", "", Y, GAME),
        new Btn("X","X", "", X, GAME),
        new Btn("B","B", "", B, GAME),
        new Btn("A","A", "", A, GAME),
        new Btn("DU","▲", "", DPAD_UP, GAME),
        new Btn("DD","▼", "", DPAD_DOWN, GAME),
        new Btn("DL","◀", "", DPAD_LEFT, GAME),
        new Btn("DR","▶", "", DPAD_RIGHT, GAME),
        new Btn("L3","L3", "", LS, GAME),
        new Btn("R3","R3", "", RS, GAME),
        new Btn("VIEW","⧉", "VIEW", BACK, GAME),
        new Btn("MENU","☰", "MENU", START, GAME),
        new Btn("ART","ART", "", LB | RB, GAME),
    };
    private final boolean[] btnPressed = new boolean[btns.length];
    private final RectF toggle = new RectF();
    private boolean shown, contextMode, editMode;
    private float opacity = 1f;
    private int selected = -1; // btn index, -1 = left stick, -4 = right stick
    private float stickFx = -1, stickFy = -1, stickSize = 1f, defStickR;
    private float rStickFx = -1, rStickFy = -1, rStickSize = 1f;
    private float cameraSens = 1.0f;
    private boolean hasSavedLayout, hasSavedRStick, layoutAMigrated;
    private float dragOffX, dragOffY, pinchDist;
    // Editor group drag: D-pad (btns 8..11) is bound as one cross.
    // The joystick is separate: drag/resize each independently.
    private float dragStartX, dragStartY, snapStickX, snapStickY, snapRStickX, snapRStickY;
    private final float[] snapX = new float[btns.length], snapY = new float[btns.length];
    private boolean dpadNormalized;
    private boolean dragActive; // only drag when touch started on an element
    private boolean pinchActive; // only pinch a drag that started on an element
    private int editTab = EDIT_GAME;
    private int savedCount; // recognized pad_custom entries (16 buttons + 2 sticks max)
    private final RectF snapBounds = new RectF(); // selected visual bounds at drag start
    private static boolean isDpad(int i) { return i >= 8 && i <= 11; }
    private static boolean yFixLogged;
    private float scale = 1f;
    private int lastW, lastH;
    private float lookX, lookY;
    static final float LOOK_GAIN = 1.0f;
    private final SparseArray<Integer> owner = new SparseArray<>();
    private float stickCx, stickCy, stickR, lx, ly, rsX0, rsY0;
    private float rStickCx, rStickCy, rStickR, rx, ry;
    private long rsT0;
    private boolean rsMoved;
    private int held, stickBits;
    private final boolean[] vkDown = new boolean[256];
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable contextPoll = new Runnable() {
        @Override public void run() {
            {
                try {
                    int ctx = SottrActivity.nativeInputContext();
                    boolean want = (ctx & 3) != 0; // cursor shown or profile prompt
                    if (want != contextMode) { contextMode = want; invalidate(); }
                } catch (Throwable ignored) { }
            }
            handler.postDelayed(this, 400);
        }
    };

    static boolean isRealGamepad(InputDevice d) {
        if (d == null || d.isVirtual()) return false;
        int src = d.getSources();
        boolean hasPad = (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (!hasPad) return false;
        String name = d.getName();
        if (name != null) {
            String lo = name.toLowerCase(java.util.Locale.ROOT);
            if (lo.contains("uinput-fpc") || lo.contains("fingerprint") || lo.contains("fpc")
                    || lo.contains("goodix") || lo.contains("gpio-keys") || lo.contains("touchscreen")
                    || lo.contains("synaptics") || lo.contains("focaltech") || lo.contains("atmel")
                    || lo.contains("elan") || lo.contains("sensor") || lo.contains("virtual")
                    || lo.contains("qwerty")) {
                return false;
            }
        }
        return true;
    }

    /** All connected real hardware gamepads (touchscreen/sensor fakes filtered out). */
    static java.util.List<InputDevice> realGamepads() {
        java.util.List<InputDevice> out = new java.util.ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (isRealGamepad(d)) out.add(d);
        }
        return out;
    }

    static String gamepadName(InputDevice d) {
        if (d == null) return null;
        String n = d.getName();
        return (n != null && !n.trim().isEmpty()) ? n.trim() : null;
    }

    /** touch-gamepad-hide-v1 (ROTTR, device-proven), VISIBILITY ONLY.
     *  isRealGamepad() is unchanged, so notification and every input
     *  path keep their behaviour. A device may hide touch only when
     *  Android reports it external and non-virtual and it passes the
     *  gamepad/joystick + known-fake checks. Exact-name guard:
     *  uinput-xiaomi can never hide touch even if a ROM reports it
     *  external; this does not remove, filter or disable its input
     *  or notification. */
    static boolean hidesTouch(InputDevice d) {
        if (d == null || d.isVirtual() || !d.isExternal() || !isRealGamepad(d)) return false;
        String name = d.getName();
        return name == null || !"uinput-xiaomi".equalsIgnoreCase(name.trim());
    }

    static java.util.List<InputDevice> touchVisibilityCandidates() {
        java.util.List<InputDevice> out = new java.util.ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (d == null) continue;
            int src = d.getSources();
            if ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) out.add(d);
        }
        return out;
    }

    static String touchDeviceDiagnostic(InputDevice d) {
        String name = d.getName() != null ? d.getName().trim() : "";
        name = name.replace('\n', ' ').replace('\r', ' ').replace('"', '\'');
        return "id=" + d.getId() + " name=\"" + name + "\""
                + " external=" + (d.isExternal() ? 1 : 0)
                + " virtual=" + (d.isVirtual() ? 1 : 0)
                + " sources=0x" + Integer.toHexString(d.getSources())
                + " vendor=0x" + Integer.toHexString(d.getVendorId())
                + " product=0x" + Integer.toHexString(d.getProductId())
                + " notification-pad=" + (isRealGamepad(d) ? 1 : 0)
                + " hides-touch=" + (hidesTouch(d) ? 1 : 0);
    }

    /** Hide/show only this overlay. Hiding clears held touch first
     *  (hardware pads merge separately, physical input untouched);
     *  editor always stays visible. HUD/notification are separate. */
    @Override public String stateName() { return "classic"; }

    /** Release all held touch. In the editor this is local only: the
     *  editor must never publish native pad/key state. */
    @Override public void clearInput(String why) {
        if (editMode) {
            owner.clear(); lx = ly = rx = ry = 0; stickBits = 0; held = 0;
            invalidate();
            return;
        }
        release();
    }

    @Override public void setHiddenForGamepad(boolean hidden, String why) {
        if (editMode) { shown = true; setVisibility(VISIBLE); setEnabled(true); setClickable(true); invalidate(); return; }
        if (hidden) release();
        shown = !hidden;
        setVisibility(hidden ? GONE : VISIBLE);
        setEnabled(!hidden);
        setClickable(!hidden);
        if (!hidden) recompute();
        invalidate();
    }

    /** Resizable on-screen controller: 0.70 (small) .. 1.20 (large), 1.0 default. */
    public void setScale(float s) {
        scale = Math.max(0.70f, Math.min(1.20f, s));
        if (lastW > 0 && lastH > 0) layoutPad(lastW, lastH);
        invalidate();
    }

    public PadView(Context c) {
        this(c, 1f);
    }

    public PadView(Context c, float scale) {
        super(c);
        this.scale = Math.max(0.70f, Math.min(1.20f, scale));
        // touch-gamepad-hide-v1: always on from start, no top toggle,
        // no Auto/Off gate. SottrActivity hides only for a proven real
        // external gamepad and restores on disconnect.
        shown = true;
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeWidth(1.6f);
        stroke.setColor(Color.argb(110, 255, 255, 255));
        text.setColor(Color.argb(240, 255, 255, 255));
        text.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        text.setTextAlign(Paint.Align.CENTER);
        small.setColor(Color.argb(220, 255, 255, 255));
        small.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        small.setTextAlign(Paint.Align.CENTER);
        pressRing.setStyle(Paint.Style.STROKE);
        pressRing.setStrokeWidth(4.5f);
        editRing.setStyle(Paint.Style.STROKE);
        editRing.setStrokeWidth(4f);
        editRing.setColor(Color.argb(255, 232, 178, 84));
        loadHudIcons(c);
        loadCustom();
        // Sparse: once per PadView (editor open / game launch), never per frame.
        if (Launcher.LOG) android.util.Log.i("SOTTRRecomp", "[input] sottr-editor-tabs-v1 tabs=GAME/AIM/WEAPON/NAV"
                + " custom=" + (hasSavedLayout ? 1 : 0) + " count=" + savedCount);
        if (!yFixLogged) {
            yFixLogged = true;
            if (Launcher.LOG) android.util.Log.i("SOTTRRecomp", "[input] sottr-y-map-fix-v1 touch-y=xinput-only other-mirrors=kept");
        }
        handler.postDelayed(contextPoll, 600);
    }

    private Bitmap loadAssetBitmap(Context c, String path) {
        try (java.io.InputStream is = c.getAssets().open(path)) {
            return BitmapFactory.decodeStream(is);
        } catch (Exception ignored) {
            return null;
        }
    }

    private void loadHudIcons(Context c) {
        stickRingBmp = loadAssetBitmap(c, "hud/stick_ring.png");
        stickKnobBmp = loadAssetBitmap(c, "hud/stick_knob.png");
        for (Btn b : btns) {
            b.icon = loadAssetBitmap(c, "hud/btn_" + b.id + ".png");
        }
    }

    private void place(int i, float cx, float cy, float r) {
        btns[i].defR = r;
        if (btns[i].customFx >= 0 && lastW > 0) {
            cx = btns[i].customFx * lastW; cy = btns[i].customFy * lastH;
        }
        // Size always applies, even at the Layout A default position:
        // before, -/+ or pinch on a never-dragged button changed only
        // customSize and showed nothing until a drag (or a save/reload).
        r = r * btns[i].customSize;
        btns[i].r.set(cx - r, cy - r, cx + r, cy + r);
    }
    private int alpha(int a) { return Math.max(0, Math.min(255, Math.round(a * opacity))); }
    private int argb(int a, int r, int g, int b) { return Color.argb(alpha(a), r, g, b); }
    public void setEditMode(boolean e) {
        editMode = e; shown = true; dragActive = false; pinchActive = false; pinchDist = 0;
        if (e && !selectedInEditTab())
            selected = editTab == EDIT_AIM ? 0 : editTab == EDIT_WEAPON ? 8 : -1;
        setVisibility(VISIBLE); setEnabled(true); setClickable(true); invalidate();
    }

    /* Tab membership from the existing SOTTR mapping only, no new
     * mappings invented (indices: 0 LT, 1 LB, 2 RT, 3 RB, 4 Y, 5 X,
     * 6 B, 7 A, 8..11 D-pad, 12 L3, 13 R3, 14 VIEW, 15 MENU):
     *  GAME   full Layout A (all 16 buttons + both sticks; L3 lives here)
     *  AIM    LT/RMB aim, RT/LMB bow, LB/RB shoulders, R3 instinct,
     *         right (camera) stick, and the face buttons the gameplay
     *         map already uses in combat (A, B crouch, X, Y XInput-only)
     *  WEAPON the D-pad group alone (documented weapon swap; D-pad Up's
     *         heal mirror stays, the cross is one bound group)
     *  NAV    D-pad arrows, A confirm, B cancel, VIEW map, MENU,
     *         left stick (movement + menu arrows), right stick (camera) */
    private boolean buttonInEditTab(int i) {
        switch (editTab) {
        case EDIT_AIM: return i <= 7 || i == 13 || i == 16;
        case EDIT_WEAPON: return isDpad(i);
        case EDIT_NAV: return isDpad(i) || i == 6 || i == 7 || i == 14 || i == 15;
        default: return true; // EDIT_GAME
        }
    }
    private boolean stickInEditTab(boolean right) {
        if (editTab == EDIT_AIM) return right;
        return editTab != EDIT_WEAPON; // GAME and NAV show both sticks
    }
    private boolean selectedInEditTab() {
        return selected == -4 ? stickInEditTab(true)
                : selected < 0 ? stickInEditTab(false) : buttonInEditTab(selected);
    }
    /** Switch the editor filter only. Positions/sizes are shared, so
     *  nothing is copied per tab; a selection the new tab hides moves
     *  to that tab's first control so -/+ never resize a hidden one. */
    public void setEditTab(int tab) {
        editTab = Math.max(EDIT_GAME, Math.min(EDIT_NAV, tab));
        dragActive = false; pinchActive = false; pinchDist = 0;
        if (!selectedInEditTab())
            selected = editTab == EDIT_AIM ? 0 : editTab == EDIT_WEAPON ? 8 : -1;
        shown = true; setVisibility(VISIBLE); setEnabled(true); setClickable(true);
        invalidate();
    }

    /** What is actually drawn: shoulders are wider-than-tall rectangles. */
    private RectF buttonVisualRect(int i) {
        return new RectF(btns[i].r);
    }
    private RectF selectedBounds() {
        if (selected == -4) return new RectF(rStickCx - rStickR, rStickCy - rStickR, rStickCx + rStickR, rStickCy + rStickR);
        if (selected < 0) return new RectF(stickCx - stickR, stickCy - stickR, stickCx + stickR, stickCy + stickR);
        if (isDpad(selected)) {
            RectF g = buttonVisualRect(8);
            for (int i = 9; i <= 11; i++) g.union(buttonVisualRect(i));
            return g;
        }
        return buttonVisualRect(selected);
    }
    /** Shift that puts [lo,hi] fully inside [0,extent] (centred if larger). */
    private static float shiftToFit(float lo, float hi, float extent) {
        if (hi - lo >= extent) return (extent - (hi - lo)) / 2f - lo;
        if (lo < 0) return -lo;
        if (hi > extent) return extent - hi;
        return 0;
    }
    private void shiftSelected(float dx, float dy) {
        if (selected == -4) {
            rStickFx = (rStickCx + dx) / lastW; rStickFy = (rStickCy + dy) / lastH;
        } else if (selected < 0) {
            stickFx = (stickCx + dx) / lastW; stickFy = (stickCy + dy) / lastH;
        } else if (isDpad(selected)) {
            for (int i = 8; i <= 11; i++) {
                btns[i].customFx = (btns[i].r.centerX() + dx) / lastW;
                btns[i].customFy = (btns[i].r.centerY() + dy) / lastH;
            }
        } else {
            btns[selected].customFx = (btns[selected].r.centerX() + dx) / lastW;
            btns[selected].customFy = (btns[selected].r.centerY() + dy) / lastH;
        }
    }
    /** Whole control/group on screen, not just its centre: the old
     *  centre-only clamp01 left controls half off screen and flattened
     *  the D-pad cross against an edge (each direction clamped alone). */
    private void clampSelectedOnScreen() {
        if (lastW <= 0 || lastH <= 0) return;
        RectF b = selectedBounds();
        float dx = shiftToFit(b.left, b.right, lastW), dy = shiftToFit(b.top, b.bottom, lastH);
        if (dx != 0 || dy != 0) { shiftSelected(dx, dy); layoutPad(lastW, lastH); }
    }
    public String selectedName() { return selected == -4 ? "Right Joystick" : selected < 0 ? "Left Joystick" : isDpad(selected) ? "D-Pad" : btns[selected].id; }
    public float getOpacity() { return opacity; }
    public void setOpacity(float o) { opacity = Math.max(0.2f, Math.min(1f, o)); invalidate(); }
    public void adjustSelectedSize(float f) {
        if (!(f > 0) || Float.isInfinite(f)) return; // degenerate pinch distance
        if (selected == -4) {
            rStickSize = Math.max(0.4f, Math.min(2.2f, rStickSize * f));
        } else if (selected < 0) {
            // Left joystick only: D-pad/right stick untouched.
            stickSize = Math.max(0.4f, Math.min(2.2f, stickSize * f));
        } else if (isDpad(selected)) {
            // D-pad only: all four buttons + cross spacing scale
            // together, never one button alone, joystick untouched.
            float cx = 0, cy = 0;
            for (int i = 8; i <= 11; i++) { cx += btns[i].r.centerX(); cy += btns[i].r.centerY(); }
            cx /= 4f; cy /= 4f;
            // Spacing uses the factor the clamped size actually got:
            // before, repeated +/- past 0.4/2.2 kept spreading or
            // collapsing the cross while the buttons stopped resizing.
            float oldSize = btns[8].customSize;
            float newSize = Math.max(0.4f, Math.min(2.2f, oldSize * f));
            float eff = oldSize > 0 ? newSize / oldSize : 1f;
            for (int i = 8; i <= 11; i++) {
                float nx = cx + (btns[i].r.centerX() - cx) * eff;
                float ny = cy + (btns[i].r.centerY() - cy) * eff;
                if (lastW > 0) { btns[i].customFx = nx / lastW; btns[i].customFy = ny / lastH; }
                btns[i].customSize = newSize;
            }
        } else {
            btns[selected].customSize = Math.max(0.4f, Math.min(2.2f, btns[selected].customSize * f));
        }
        if (lastW > 0) { layoutPad(lastW, lastH); clampSelectedOnScreen(); }
        invalidate();
    }
    public void resetCustom() {
        for (Btn b : btns) { b.customFx = b.customFy = -1; b.customSize = 1f; }
        stickFx = stickFy = -1; stickSize = 1f; rStickFx = rStickFy = -1; rStickSize = 1f; opacity = 1f;
        if (lastW > 0) layoutPad(lastW, lastH);
        invalidate();
    }
    private void loadCustom() {
        try {
            android.content.SharedPreferences p = getContext().getSharedPreferences(Launcher.PREFS, Context.MODE_PRIVATE);
            opacity = Math.max(0.2f, Math.min(1f, p.getInt(PREF_PAD_OPACITY, 100) / 100f));
            String v = p.getString(PREF_PAD_CUSTOM, "");
            if (v == null || v.isEmpty()) return;
            hasSavedLayout = true;
            for (String part : v.split(";")) {
                String[] kv = part.split(":");
                if (kv.length != 2) continue;
                String[] n = kv[1].split(",");
                if (n.length != 3) continue;
                float fx = Float.parseFloat(n[0]), fy = Float.parseFloat(n[1]), sz = Float.parseFloat(n[2]);
                if ("STICK".equals(kv[0])) { stickFx = fx; stickFy = fy; stickSize = sz; savedCount++; continue; }
                if ("RSTICK".equals(kv[0])) { rStickFx = fx; rStickFy = fy; rStickSize = sz; hasSavedRStick = true; savedCount++; continue; }
                for (Btn b : btns) if (b.id.equals(kv[0])) { b.customFx = fx; b.customFy = fy; b.customSize = sz; savedCount++; }
            }
        } catch (Exception ignored) { }
    }
    public void saveCustom() {
        StringBuilder sb = new StringBuilder();
        // Save every element (even untouched) so editor layout is exact in game.
        for (Btn b : btns) {
            float fx = b.customFx >= 0 ? b.customFx : (lastW > 0 ? b.r.centerX() / lastW : 0);
            float fy = b.customFy >= 0 ? b.customFy : (lastH > 0 ? b.r.centerY() / lastH : 0);
            sb.append(b.id).append(':').append(fx).append(',').append(fy).append(',').append(b.customSize).append(';');
        }
        float sfx = stickFx >= 0 ? stickFx : (lastW > 0 ? stickCx / lastW : 0);
        float sfy = stickFy >= 0 ? stickFy : (lastH > 0 ? stickCy / lastH : 0);
        sb.append("STICK:").append(sfx).append(',').append(sfy).append(',').append(stickSize).append(';');
        float rsfx = rStickFx >= 0 ? rStickFx : (lastW > 0 ? rStickCx / lastW : 0);
        float rsfy = rStickFy >= 0 ? rStickFy : (lastH > 0 ? rStickCy / lastH : 0);
        sb.append("RSTICK:").append(rsfx).append(',').append(rsfy).append(',').append(rStickSize);
        getContext().getSharedPreferences(Launcher.PREFS, Context.MODE_PRIVATE).edit()
            .putString(PREF_PAD_CUSTOM, sb.toString())
            .putInt(PREF_PAD_OPACITY, Math.round(opacity * 100)).apply();
        // Only writer of pad_custom: Cancel/Back never reach here.
        hasSavedLayout = true; savedCount = btns.length + 2;
        if (Launcher.LOG) android.util.Log.i("SOTTRRecomp", "[input] sottr-editor-tabs-v1 saved custom=1 count=" + savedCount);
    }

    @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
        lastW = w; lastH = h;
        layoutPad(w, h);
    }

    private void layoutPad(int w, int h) {
        if (!dpadNormalized && w > 0) {
            dpadNormalized = true;
            boolean any = false; float cx = 0, cy = 0, sz = 0; int n = 0;
            for (int i = 8; i <= 11; i++) if (btns[i].customFx >= 0) {
                any = true; cx += btns[i].customFx * w; cy += btns[i].customFy * h; sz += btns[i].customSize; n++;
            }
            if (any && n > 0) {
                // Old saves could have the four D-pad buttons scattered
                // (dragged one by one). Re-form the bound cross around
                // their centre so the group starts intact.
                cx /= n; cy /= n; sz /= n;
                float dd = Math.min(w, h) / 12f * scale * 1.02f * sz;
                float[][] off = {{0, -dd}, {0, dd}, {-dd, 0}, {dd, 0}};
                for (int i = 8; i <= 11; i++) {
                    btns[i].customFx = (cx + off[i - 8][0]) / w;
                    btns[i].customFy = (cy + off[i - 8][1]) / h;
                    btns[i].customSize = sz;
                }
            }
        }
        // Controller scaling (Tweaks): one unit drives every button,
        // stick and anchor, so the whole pad grows/shrinks together.
        if (!layoutAMigrated) {
            layoutAMigrated = true;
            if (hasSavedLayout && !hasSavedRStick) {
                // Layout A migration: old saves have ABXY/R3 where the
                // right (camera) joystick now lives. Reset only those
                // to Layout A defaults; every other custom element and
                // the left stick/D-pad stay exactly as saved.
                for (int i : new int[]{4, 5, 6, 7, 13}) {
                    btns[i].customFx = btns[i].customFy = -1; btns[i].customSize = 1f;
                }
            }
        }
        float u = Math.min(w, h) / 12f * scale;
        // Left stick (bottom-left, matching Sekiro ink HUD)
        defStickR = u * 1.66f; stickR = defStickR * stickSize;
        stickCx = w * 0.132f; stickCy = h * 0.774f;
        if (stickFx >= 0) { stickCx = stickFx * w; stickCy = stickFy * h; }
        rStickR = defStickR * rStickSize; rStickCx = w * 0.642f; rStickCy = h * 0.774f;
        if (rStickFx >= 0) { rStickCx = rStickFx * w; rStickCy = rStickFy * h; }
        // Top-right combat cluster: LT (Grapple), LB (Deflect), RB (Attack), ART (LB+RB), RT (Prosthetic), MENU
        place(0,  w * 0.624f, h * 0.241f, u * 0.84f);       // LT (Grapple)
        place(1,  w * 0.738f, h * 0.219f, u * 1.04f);       // LB (Deflect)
        place(3,  w * 0.851f, h * 0.271f, u * 1.12f);       // RB (Attack)
        place(16, w * 0.776f, h * 0.430f, u * 0.93f);       // ART (Combat Art = LB + RB)
        place(2,  w * 0.919f, h * 0.429f, u * 0.93f);       // RT (Prosthetic)
        place(15, w * 0.943f, h * 0.127f, u * 0.92f);       // MENU
        // Bottom-right face cluster: Y, X, B, A + R3 lock-on
        float fr = u * 0.84f;
        place(4,  w * 0.862f, h * 0.644f, fr);              // Y (Switch Prosthetic)
        place(5,  w * 0.795f, h * 0.761f, fr);              // X (Interact)
        place(6,  w * 0.928f, h * 0.761f, fr);              // B (Dodge / Sprint)
        place(7,  w * 0.862f, h * 0.880f, fr);              // A (Jump)
        place(13, w * 0.746f, h * 0.904f, u * 0.75f);       // R3 (Lock-On)
        // Left-side D-pad cross (USE / DOWN Eavesdrop / LEFT / RIGHT) + L3 Crouch + VIEW
        float dx = w * 0.334f, dy = h * 0.780f, dr = u * 0.79f, dd = u * 1.24f;
        place(8,  dx, dy - dd, dr);                         // DU (USE / Healing Gourd)
        place(9,  dx, dy + dd, dr);                         // DD (DOWN / Eavesdrop)
        place(10, dx - dd, dy, dr);                         // DL (LEFT)
        place(11, dx + dd, dy, dr);                         // DR (RIGHT)
        place(12, w * 0.227f, h * 0.622f, u * 0.75f);       // L3 (Crouch)
        place(14, w * 0.071f, h * 0.443f, u * 0.75f);       // VIEW
        toggle.set(w / 2f - u * 0.95f, u * 0.25f, w / 2f + u * 0.95f, u * 0.95f);
        text.setTextSize(u * 0.52f);
        small.setTextSize(u * 0.30f);
    }

    private void drawStick(Canvas cv, float cx, float cy, float r, float ax, float ay) {
        if (stickRingBmp != null && stickKnobBmp != null) {
            iconPaint.setAlpha(alpha(230));
            tmpRect.set(cx - r, cy - r, cx + r, cy + r);
            cv.drawBitmap(stickRingBmp, null, tmpRect, iconPaint);
            float kr = r * 0.46f;
            float kx = cx + ax * r * 0.46f;
            float ky = cy - ay * r * 0.46f;
            iconPaint.setAlpha(alpha(245));
            tmpRect.set(kx - kr, ky - kr, kx + kr, ky + kr);
            cv.drawBitmap(stickKnobBmp, null, tmpRect, iconPaint);
            return;
        }
        fill.setColor(argb(34, 255, 255, 255));
        cv.drawCircle(cx, cy, r, fill);
        cv.drawCircle(cx, cy, r, stroke);
        small.setTextSize(r * 0.24f);
        cv.drawText("▲", cx, cy - r * 0.72f, small);
        cv.drawText("▼", cx, cy + r * 0.88f, small);
        cv.drawText("◀", cx - r * 0.82f, cy + small.getTextSize() / 3, small);
        cv.drawText("▶", cx + r * 0.82f, cy + small.getTextSize() / 3, small);
        fill.setColor(argb(130, 255, 255, 255));
        cv.drawCircle(cx + ax * r * 0.55f, cy - ay * r * 0.55f, r * 0.40f, fill);
    }

    /** Editor tabs filter draw + hit together; gameplay is never filtered. */
    private boolean visible(int i) {
        return shown && (!editMode || buttonInEditTab(i));
    }

    @Override protected void onDraw(Canvas cv) {
        if (editMode) { cv.drawColor(Color.argb(190, 8, 18, 12)); }
        if (!shown) return;
        stroke.setAlpha(alpha(110)); small.setAlpha(alpha(220));
        if (!editMode || stickInEditTab(false)) drawStick(cv, stickCx, stickCy, stickR, lx, ly);
        // Right stick removed: built-in touch camera rotation handles camera look
        for (int i = 0; i < btns.length; i++) {
            Btn b = btns[i];
            if (!visible(i)) continue;
            boolean down = btnPressed[i] || (b.bits != 0 && (held & b.bits) == b.bits) || (b.vk != 0 && vkDown[b.vk]);
            RectF r = b.r;
            if (b.icon != null) {
                tmpRect.set(r);
                if (down) {
                    float inset = r.width() * 0.05f;
                    tmpRect.inset(inset, inset);
                }
                iconPaint.setAlpha(down ? 255 : alpha(235));
                cv.drawBitmap(b.icon, null, tmpRect, iconPaint);
                if (down) {
                    pressRing.setColor(Color.argb(235, 236, 188, 92));
                    cv.drawOval(tmpRect, pressRing);
                }
                continue;
            }
            fill.setColor(down ? argb(130, 255, 255, 255) : argb(46, 0, 0, 0));
            cv.drawOval(r, fill);
            cv.drawOval(r, stroke);
            float gs = Math.min(r.width(), r.height()) * 0.44f;
            text.setTextSize(gs);
            float gy = b.label.isEmpty() ? r.centerY() + gs / 3 : r.centerY() + gs * 0.18f;
            int tc = argb(240, 255, 255, 255);
            if (b.bits == A) tc = argb(255, 90, 220, 110);
            else if (b.bits == B) tc = argb(255, 240, 90, 90);
            else if (b.bits == X) tc = argb(255, 90, 160, 255);
            else if (b.bits == Y) tc = argb(255, 250, 210, 80);
            text.setColor(tc);
            cv.drawText(b.glyph, r.centerX(), gy, text);
            text.setColor(argb(240, 255, 255, 255));
            if (!b.label.isEmpty()) {
                small.setTextSize(Math.min(r.width(), r.height()) * 0.20f);
                cv.drawText(b.label, r.centerX(), r.centerY() + r.height() * 0.34f, small);
            }
        }
        if (editMode) {
            if (selected == -4) {
                cv.drawCircle(rStickCx, rStickCy, rStickR + 6, editRing);
            } else if (selected < 0) {
                cv.drawCircle(stickCx, stickCy, stickR + 6, editRing);
            } else if (isDpad(selected)) {
                RectF g = new RectF(btns[8].r);
                for (int i = 9; i <= 11; i++) g.union(btns[i].r);
                g.inset(-6, -6);
                cv.drawRoundRect(g, g.height() * 0.25f, g.height() * 0.25f, editRing);
            } else {
                tmpRect.set(btns[selected].r);
                tmpRect.inset(-4, -4);
                cv.drawOval(tmpRect, editRing);
            }
        }
    }

    private int hit(float x, float y) {
        if (!shown) return -2;
        int best = -2; float bestDist = Float.MAX_VALUE;
        for (int i = 0; i < btns.length; i++) {
            if (!visible(i)) continue;
            RectF r = new RectF(btns[i].r);
            r.inset(-r.width() * 0.30f, -r.height() * 0.30f);
            if (!r.contains(x, y)) continue;
            float ddx = x - btns[i].r.centerX(), ddy = y - btns[i].r.centerY();
            float dist = ddx * ddx + ddy * ddy;
            if (dist < bestDist) { bestDist = dist; best = i; }
        }
        if (best >= 0) return best;
        float dx = x - stickCx, dy = y - stickCy;
        float lDist = dx * dx + dy * dy;
        float rdx = x - rStickCx, rdy = y - rStickCy;
        float rDist = rdx * rdx + rdy * rdy;
        boolean lHit = (!editMode || stickInEditTab(false)) && lDist < stickR * stickR * 2.1f;
        boolean rHit = false; // Right stick removed
        if (lHit && rHit) return lDist <= rDist ? -1 : -4;
        if (rHit) return -4;
        if (lHit) return -1;
        return -2;
    }

    @Override public boolean onTouchEvent(MotionEvent e) {
        int a = e.getActionMasked(), idx = e.getActionIndex(), id = e.getPointerId(idx);
        if (editMode) return editTouch(e, a, idx);
        switch (a) {
        case MotionEvent.ACTION_DOWN: case MotionEvent.ACTION_POINTER_DOWN: {
            int h = hit(e.getX(idx), e.getY(idx));
            if (!shown) return false;
            if (getParent() != null) getParent().requestDisallowInterceptTouchEvent(true);
            owner.put(id, h);
            if (h == -2) { rsX0 = lookX = e.getX(idx); rsY0 = lookY = e.getY(idx); rsT0 = e.getEventTime(); rsMoved = false; int pct = getContext().getSharedPreferences("sottr_prefs", android.content.Context.MODE_PRIVATE).getInt("camera_sens_pct", 100); cameraSens = Math.max(0.25f, Math.min(3.0f, pct / 100f)); }
            recompute();
            move(e);
            return true;
        }
        case MotionEvent.ACTION_MOVE:
            move(e);
            return true;
        case MotionEvent.ACTION_UP: case MotionEvent.ACTION_POINTER_UP: case MotionEvent.ACTION_CANCEL: {
            Integer h = owner.get(id);
            owner.remove(id);
            if (a == MotionEvent.ACTION_CANCEL || a == MotionEvent.ACTION_UP) owner.clear();
            // Disabled empty-screen nativeTap mouse click: in Sekiro PC, LMB is Attack / Heavy Attack.
            if (h != null && h == -1) { lx = ly = 0; }
            if (h != null && h == -4) { rx = ry = 0; }
            if (owner.size() == 0) { lx = ly = rx = ry = 0; }
            recompute();
            return true;
        }
        }
        return true;
    }

    private static float clamp01(float v) { return Math.max(0f, Math.min(1f, v)); }

    private boolean editTouch(MotionEvent e, int a, int idx) {
        if (getParent() != null) getParent().requestDisallowInterceptTouchEvent(true);
        if (e.getPointerCount() >= 2) {
            if (e.getPointerCount() > 2) {
                // A third finger used to fall through to the one-finger
                // drag below with pointer 0 and jump the selection.
                dragActive = false; pinchActive = false; pinchDist = 0;
                return true;
            }
            float d = (float) Math.hypot(e.getX(0) - e.getX(1), e.getY(0) - e.getY(1));
            if (a == MotionEvent.ACTION_POINTER_DOWN) {
                // Pinch only if the first finger started on a control:
                // before, pinching empty space resized the selection.
                pinchActive = dragActive && d > 0;
                pinchDist = pinchActive ? d : 0;
            } else if (a == MotionEvent.ACTION_POINTER_UP || a == MotionEvent.ACTION_CANCEL) {
                // Pinch ended: remaining finger must not resume the old
                // drag snapshot (it would jump the selected element).
                // It stays inert until lifted and touched again.
                pinchActive = false; pinchDist = 0; dragActive = false;
            } else if (a == MotionEvent.ACTION_MOVE && pinchActive && pinchDist > 0 && d > 0) {
                adjustSelectedSize(d / pinchDist); pinchDist = d;
            }
            return true;
        }
        float x = e.getX(idx), y = e.getY(idx);
        if (a == MotionEvent.ACTION_DOWN) {
            int h = hit(x, y);
            dragActive = (h >= 0 || h == -1 || h == -4);
            pinchActive = false; pinchDist = 0;
            // Empty space (or a control this tab hides): no selection
            // change, no drag, and no pinch from this touch.
            if (!dragActive) return true;
            selected = h;
            // Snapshot every centre; the drag applies one shared delta.
            dragStartX = x; dragStartY = y;
            snapStickX = stickCx; snapStickY = stickCy; snapRStickX = rStickCx; snapRStickY = rStickCy;
            for (int i = 0; i < btns.length; i++) { snapX[i] = btns[i].r.centerX(); snapY[i] = btns[i].r.centerY(); }
            snapBounds.set(selectedBounds());
            invalidate();
        } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) {
            dragActive = false; pinchActive = false; pinchDist = 0;
        } else if (a == MotionEvent.ACTION_MOVE && dragActive) {
            float dx = x - dragStartX, dy = y - dragStartY;
            // Clamp the shared delta by the whole visual bounds, so a
            // stick/button/D-pad group stops fully on screen and the
            // D-pad cross keeps its shape at every edge.
            dx += shiftToFit(snapBounds.left + dx, snapBounds.right + dx, lastW);
            dy += shiftToFit(snapBounds.top + dy, snapBounds.bottom + dy, lastH);
            if (selected == -4) {
                rStickFx = clamp01((snapRStickX + dx) / lastW);
                rStickFy = clamp01((snapRStickY + dy) / lastH);
            } else if (selected < 0) {
                // Left joystick only: D-pad/right stick stay.
                stickFx = clamp01((snapStickX + dx) / lastW);
                stickFy = clamp01((snapStickY + dy) / lastH);
            } else if (isDpad(selected)) {
                // Bound group: all four D-pad buttons move together,
                // cross shape preserved, joystick stays where it is.
                for (int i = 8; i <= 11; i++) {
                    btns[i].customFx = clamp01((snapX[i] + dx) / lastW);
                    btns[i].customFy = clamp01((snapY[i] + dy) / lastH);
                }
            } else {
                btns[selected].customFx = clamp01((snapX[selected] + dx) / lastW);
                btns[selected].customFy = clamp01((snapY[selected] + dy) / lastH);
            }
            layoutPad(lastW, lastH); invalidate();
        }
        return true;
    }

    private void move(MotionEvent e) {
        boolean changed = false;
        for (int i = 0; i < e.getPointerCount(); i++) {
            Integer h = owner.get(e.getPointerId(i));
            if (h == null) continue;
            float x = e.getX(i), y = e.getY(i);
            if (h == -1) {
                float dx = (x - stickCx) / stickR, dy = (y - stickCy) / stickR, m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (dx != lx || -dy != ly) { lx = dx; ly = -dy; changed = true; }
            } else if (h == -4) {
                // Right joystick = camera (XInput RX/RY).
                float dx = (x - rStickCx) / rStickR, dy = (y - rStickCy) / rStickR, m = (float) Math.hypot(dx, dy);
                if (m > 1) { dx /= m; dy /= m; }
                if (dx != rx || -dy != ry) { rx = dx; ry = -dy; changed = true; }
            } else if (h == -2) {
                if (Math.hypot(x - rsX0, y - rsY0) > Math.max(stickR * 0.06f, 6f)) rsMoved = true;
                if (rsMoved) SottrActivity.nativeLook((x - lookX) * LOOK_GAIN * cameraSens * 1.35f / getWidth(), (y - lookY) * LOOK_GAIN * cameraSens * 1.35f / getHeight());
                lookX = x; lookY = y;
            }
        }
        // In menus/prompts the joystick also drives arrows/D-pad.
        int sb = 0;
        if (contextMode) {
            if (ly > 0.55f) sb |= DPAD_UP;
            if (ly < -0.55f) sb |= DPAD_DOWN;
            if (lx < -0.55f) sb |= DPAD_LEFT;
            if (lx > 0.55f) sb |= DPAD_RIGHT;
        }
        if (sb != stickBits) { stickBits = sb; changed = true; }
        if (changed) recompute();
    }

    private void release() { owner.clear(); lx = ly = rx = ry = 0; stickBits = 0; recompute(); }

    /* Every button also sends its keyboard key. At dialogs/menus
     * (contextMode: cursor shown or profile prompt) A sends ONLY Enter
     * and B ONLY Esc - the extra Space/C gameplay keys sent alongside
     * before could cancel/toggle the YES/NO choice. In gameplay A=Enter,
     * B=C (crouch), X=E, LB=Shift, RB=F, LT/RMB aim,
     * RT/LMB bow, L3=Shift sprint, R3=Q instinct, View=M map,
     * Menu=Esc, D-pad=arrows (+H heal on Up in gameplay).
     * Y is deliberately NOT mirrored (sottr-y-map-fix-v1): Y + Tab opened
     * the map on top of the gameplay action (device-checked on the
     * physical pad 2026-12-15; touch had the identical Y=Tab entry).
     * Y is XInput/WGI only; the map stays on VIEW. All other mirrors are
     * kept exactly as device-verified. */
    private static final int[][] KEY_MAP_DIALOG = {
        {A, 0x0D}, {B, 0x1B}, {START, 0x0D}, {BACK, 0x1B},
        {DPAD_UP, 0x26}, {DPAD_DOWN, 0x28}, {DPAD_LEFT, 0x25}, {DPAD_RIGHT, 0x27},
    };
    private static final int[][] KEY_MAP_GAME = {
        {A, 0x0D}, {B, 0x43}, {START, 0x1B}, {BACK, 0x4D},
        {DPAD_UP, 0x26}, {DPAD_DOWN, 0x28}, {DPAD_LEFT, 0x25}, {DPAD_RIGHT, 0x27},
        {X, 0x45}, {LB, 0x10}, {RB, 0x46}, {LS, 0x10}, {RS, 0x51},
        {LT, 0x02}, {RT, 0x01},
    };
    private void recompute() {
        held = stickBits;
        java.util.Arrays.fill(btnPressed, false);
        boolean[] want = new boolean[256];
        for (int i = 0; i < owner.size(); i++) {
            Integer oh = owner.valueAt(i);
            if (oh == null || oh < 0 || oh >= btns.length) continue;
            btnPressed[oh] = true;
            held |= btns[oh].bits;
            if (btns[oh].vk != 0) want[btns[oh].vk] = true;
        }
        // Sekiro reads XInput natively; skip keyboard/mouse mirroring so D-pad and buttons do not double-fire.
        SottrActivity.nativeSetPad(held & 0xFFFF, (held & LT) != 0 ? 255 : 0, (held & RT) != 0 ? 255 : 0,
                (int) (lx * 32767), (int) (ly * 32767), (int) (rx * 32767), (int) (ry * 32767));
        invalidate();
    }
}
