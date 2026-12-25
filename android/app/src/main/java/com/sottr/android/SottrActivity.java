package com.sottr.android;

import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.hardware.input.InputManager;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.RelativeLayout;
import android.widget.TextView;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

import java.io.File;
import java.io.InputStream;

/**
 * Runs Shadow of the Tomb Raider via clean-room on-device precompiled AOT only (no JIT during gameplay):
 * SDL3 hosts the Vulkan surface, input and audio; the one game library
 * (dxvk-only-v2: libmain.so = DXVK 2.7.1 for every Vulkan driver, no
 * DXVK-Native fallback) hosts the Win64 runtime, Cranelift ARM64
 * AOT compiler, WASAPI audio sink, libadrenotools Vulkan loader, and Direct3D 11 via DXVK.
 */
public class SottrActivity extends SDLActivity {
    /** Split perf switch: intent extra wins, else saved pref (inheriting legacy master). */
    private static boolean perfExtra(android.content.Intent in, SharedPreferences prefs,
                                     String extra, String prefKey) {
        if (in != null && in.hasExtra(extra)) return in.getBooleanExtra(extra, !Launcher.PREF_PERF_LATENCY.equals(prefKey));
        return Launcher.perfPref(prefs, prefKey);
    }
    private TouchOverlay padView; // NativePadView (default) or Classic PadView
    private HudView hudView;
    private String touchLayout = Launcher.TOUCH_LAYOUT_NATIVE;
    private boolean padPopup = true;
    private TextView padPopupView;
    private InputManager inputManager;
    private final java.util.Map<Integer, String> knownPads = new java.util.HashMap<>();
    private final Handler padHandler = new Handler(Looper.getMainLooper());
    private final Runnable hidePadPopup = () -> {
        if (padPopupView != null) padPopupView.setVisibility(View.GONE);
    };
    private final InputManager.InputDeviceListener gamepadListener = new InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int deviceId) {
            InputDevice d = InputDevice.getDevice(deviceId);
            // Notification unchanged (uinput-xiaomi included); visibility
            // is classified separately in PadView.hidesTouch().
            if (PadView.isRealGamepad(d)) {
                String name = PadView.gamepadName(d);
                if (name == null) name = getString(R.string.gamepad_generic);
                knownPads.put(deviceId, name);
                showPadPopup(getString(R.string.gamepad_connected, name));
            }
            refreshTouchVisibility("device-added-" + deviceId);
        }
        @Override public void onInputDeviceRemoved(int deviceId) {
            clearHardwareTriggers(deviceId);
            String name = knownPads.remove(deviceId);
            if (name != null) showPadPopup(getString(R.string.gamepad_disconnected, name));
            refreshTouchVisibility("device-removed-" + deviceId);
        }
        @Override public void onInputDeviceChanged(int deviceId) {
            refreshTouchVisibility("device-changed-" + deviceId);
        }
    };
    private final Runnable touchStartupConfirm = () -> refreshTouchVisibility("startup-confirm");

    private void touchLog(String s) {
        // sparse-proof-v1: bounded pad/touch proof always exported
        // (trigger transitions capped at 24, visibility is event-only);
        // everything else stays behind W64_LOG=1.
        if (!Launcher.LOG && !s.contains("hw-pad-xinput-only-v2 trigger-fallback")
                && !s.contains("touch-gamepad-hide-v1")) return;
        android.util.Log.i("SOTTRRecomp", s);
        try { nativeTouchLog(s); } catch (Throwable ignored) { }
    }

    // hw-pad-xinput-only-v2 (issue #2): standard Android trigger fallback.
    // SDLControllerManager explicitly leaves KEYCODE_BUTTON_L2/R2 without
    // SDL controller buttons, and whether raw axes become SDL gamepad
    // trigger axes depends on SDL's per-device mapping. So Android keys
    // and axes are also merged into XInput/WGI here, without consuming
    // the events: SDL still receives everything and its analog path is
    // kept. Per device/side, once a real axis has moved it wins over the
    // digital key (analog precision preserved); a key-only pad gets 255
    // while held. Z/RZ are a last resort only when RX+RY also exist and no explicit
    // trigger axis does, so a pad whose
    // right stick is Z/RZ cannot get stuck triggers. State clears on key
    // up, motion cancel, disconnect, pause and focus loss.
    private static final class TriggerState {
        final int[] key = new int[2];
        final int[] axis = new int[2];
        final boolean[] axisSeen = new boolean[2];
    }
    private final java.util.Map<Integer, TriggerState> triggerStates = new java.util.HashMap<>();
    private final String[] triggerLastSource = { "none", "none" };
    private final boolean[] triggerPressed = new boolean[2];
    private final boolean[] triggerFirstNonzero = new boolean[2];
    private int publishedTriggerLt, publishedTriggerRt, triggerProofLines;

    private TriggerState triggerState(int deviceId) {
        TriggerState s = triggerStates.get(deviceId);
        if (s == null) { s = new TriggerState(); triggerStates.put(deviceId, s); }
        return s;
    }
    private void publishHardwareTriggers() {
        int[] merged = new int[2];
        for (TriggerState s : triggerStates.values()) {
            for (int side = 0; side < 2; side++) {
                int v = s.axisSeen[side] ? s.axis[side] : Math.max(s.axis[side], s.key[side]);
                merged[side] = Math.max(merged[side], v);
            }
        }
        if (merged[0] == publishedTriggerLt && merged[1] == publishedTriggerRt) return;
        publishedTriggerLt = merged[0]; publishedTriggerRt = merged[1];
        try { nativeSetHardwareTriggers(merged[0], merged[1]); } catch (Throwable ignored) { }
        for (int side = 0; side < 2; side++) {
            boolean now = merged[side] > 30;
            if (merged[side] > 0 && !triggerFirstNonzero[side]) {
                triggerFirstNonzero[side] = true;
                touchLog("[input] hw-pad-xinput-only-v2 trigger-fallback first-nonzero side="
                        + (side == 0 ? "LT" : "RT") + " source=" + triggerLastSource[side]
                        + " xinput-fallback=" + merged[side]);
            }
            if (now != triggerPressed[side]) {
                triggerPressed[side] = now;
                if (triggerProofLines++ < 24)
                    touchLog("[input] hw-pad-xinput-only-v2 trigger-fallback transition side="
                            + (side == 0 ? "LT" : "RT") + " source=" + triggerLastSource[side]
                            + " xinput-fallback=" + merged[side] + " pressed=" + (now ? 1 : 0));
            }
        }
    }
    private void clearHardwareTriggers(int deviceId) {
        if (deviceId < 0) triggerStates.clear(); else triggerStates.remove(deviceId);
        publishHardwareTriggers();
    }
    /* Built-in handheld pads may be reported virtual, so trigger input
     * uses pad/joystick source + known non-pad names, not the stricter
     * touch-visibility classification. uinput-xiaomi is not filtered. */
    private boolean isTriggerDevice(InputDevice d) {
        if (d == null) return false;
        int src = d.getSources();
        if ((src & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD
                && (src & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK) return false;
        String name = d.getName();
        if (name == null) return true;
        String lo = name.toLowerCase(java.util.Locale.ROOT);
        return !lo.contains("fingerprint") && !lo.contains("gpio-keys")
                && !lo.contains("touchscreen") && !lo.contains("sensor")
                && !lo.contains("qwerty");
    }
    private void handleTriggerKey(KeyEvent event) {
        int kc = event.getKeyCode();
        if (kc != KeyEvent.KEYCODE_BUTTON_L2 && kc != KeyEvent.KEYCODE_BUTTON_R2) return;
        InputDevice d = event.getDevice();
        if (!isTriggerDevice(d)) return;
        int side = kc == KeyEvent.KEYCODE_BUTTON_L2 ? 0 : 1;
        if (event.getAction() == KeyEvent.ACTION_DOWN) {
            triggerState(event.getDeviceId()).key[side] = 255;
            triggerLastSource[side] = side == 0 ? "java-key-L2" : "java-key-R2";
        } else if (event.getAction() == KeyEvent.ACTION_UP) {
            TriggerState s = triggerStates.get(event.getDeviceId());
            if (s != null) s.key[side] = 0;
        } else return;
        publishHardwareTriggers();
    }
    private int triggerAxisByte(InputDevice d, MotionEvent event, int axis) {
        InputDevice.MotionRange r = d.getMotionRange(axis);
        if (r == null || r.getMax() <= r.getMin()) return -1;
        float n = (event.getAxisValue(axis) - r.getMin()) / (r.getMax() - r.getMin());
        n = Math.max(0f, Math.min(1f, n));
        if (n <= 0.02f) return 0;
        return Math.round((n - 0.02f) / 0.98f * 255f);
    }
    private void handleTriggerAxes(MotionEvent event) {
        if ((event.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) == 0) return;
        InputDevice d = event.getDevice();
        if (!isTriggerDevice(d)) return;
        if (event.getActionMasked() == MotionEvent.ACTION_CANCEL) {
            clearHardwareTriggers(event.getDeviceId());
            return;
        }
        if (event.getActionMasked() != MotionEvent.ACTION_MOVE
                && event.getActionMasked() != MotionEvent.ACTION_HOVER_MOVE) return;
        boolean rightStickAccounted = d.getMotionRange(MotionEvent.AXIS_RX) != null
                && d.getMotionRange(MotionEvent.AXIS_RY) != null;
        int[][] axes = {
                { MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE, MotionEvent.AXIS_Z },
                { MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, MotionEvent.AXIS_RZ } };
        String[][] names = {
                { "java-axis-LTRIGGER", "java-axis-BRAKE", "java-axis-Z" },
                { "java-axis-RTRIGGER", "java-axis-GAS", "java-axis-RZ" } };
        TriggerState s = triggerState(event.getDeviceId());
        for (int side = 0; side < 2; side++) {
            int best = -1; String bestName = null;
            for (int i = 0; i < axes[side].length; i++) {
                if (i == 2 && (!rightStickAccounted || best >= 0)) continue; // Z/RZ last resort only
                int v = triggerAxisByte(d, event, axes[side][i]);
                if (v > best) { best = v; bestName = names[side][i]; }
            }
            if (best < 0) continue;
            s.axis[side] = best;
            if (best > 0) {
                s.axisSeen[side] = true;
                triggerLastSource[side] = bestName;
            }
        }
        publishHardwareTriggers();
    }

    /** touch-gamepad-hide-v1: event-driven, no polling. Touch always
     *  on from start; hide only while a real external pad is present,
     *  restore on disconnect. HUD/notification stay. */
    private void refreshTouchVisibility(String why) {
        if (padView == null) return;
        int externalPads = 0;
        for (InputDevice d : PadView.touchVisibilityCandidates()) {
            if (PadView.hidesTouch(d)) externalPads++;
            touchLog("[touch] touch-gamepad-hide-v1 device " + PadView.touchDeviceDiagnostic(d)
                    + " reason=" + why);
        }
        padView.setHiddenForGamepad(externalPads > 0, why);
        touchLog("[touch] touch-gamepad-hide-v1 decision reason=" + why
                + " external-pads=" + externalPads
                + " touch=" + (externalPads > 0 ? "hidden" : "visible")
                + " layout=" + touchLayout + " state=" + padView.stateName());
    }

    @Override protected void onResume() {
        super.onResume();
        // sottr-rumble-v1: poll only while resumed; tick() also gates on focus.
        rumbleResumed = true;
        rumbleHandler.removeCallbacks(rumblePoll);
        rumbleHandler.post(rumblePoll);
        refreshTouchVisibility("resume");
    }

    @Override protected void onPause() {
        // No owner/axis/key may survive into the background.
        clearHardwareTriggers(-1);
        if (padView != null) padView.clearInput("pause");
        // sottr-rumble-v1: no vibration in the background, whatever the motors say.
        rumbleResumed = false;
        rumbleHandler.removeCallbacks(rumblePoll);
        stopRumble();
        super.onPause();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) refreshTouchVisibility("focus-gained");
        else { clearHardwareTriggers(-1); if (padView != null) padView.clearInput("focus loss"); }
        rumbleFocused = hasFocus;          // sottr-rumble-v1
        if (!hasFocus) stopRumble();
    }

    /** Gamepad connected/disconnected name popup, top-right under the HUD pill. */
    private void showPadPopup(String text) {
        if (!padPopup || padPopupView == null) return;
        padPopupView.setText(text);
        padPopupView.setVisibility(View.VISIBLE);
        padPopupView.bringToFront();
        padHandler.removeCallbacks(hidePadPopup);
        padHandler.postDelayed(hidePadPopup, 4000);
    }
    private LinearLayout bootOverlay;
    private TextView bootTitleView, bootSubView;
    private final Handler bootHandler = new Handler(Looper.getMainLooper());
    private final Runnable bootPoll = new Runnable() {
        @Override public void run() {
            if (bootOverlay == null) return;
            long[] st = null;
            try { st = nativeBootStats(); } catch (Throwable ignored) { }
            if (st != null && st.length >= 3) {
                if (st[2] > 0) {
                    bootOverlay.setVisibility(View.GONE);
                    return;
                }
                long comp = st[0], cached = st[1];
                if (st.length >= 6 && st[4] > 0 && st[5] == 0) {
                    bootSubView.setText(getString(R.string.boot_aot_compiling, st[3], st[4]));
                } else if (comp > 0) {
                    bootSubView.setText(getString(R.string.boot_jit_compiling, comp, cached));
                } else if (cached > 0) {
                    bootSubView.setText(getString(R.string.boot_jit_cached, cached));
                }
            }
            bootHandler.postDelayed(this, 400);
        }
    };

    /* dxvk-only-v2 (branch modern-dxvk): ONE game library, libmain.so =
     * DXVK 2.7.1, loaded for System / Auto / bundled Turnip / imported
     * custom drivers alike. The launcher driver setting chooses the
     * Vulkan driver only -- there is no DXVK-Native library, no backend
     * selection, no launch probe and no fallback backend in this APK
     * (user correction over the superseded dual/preflight design). An
     * unsupported driver fails loudly in DXVK itself (info log:
     * "Skipping: <reason>" / no adapters; load-store-op-none is
     * optional in 2.7.1) and the factory guard returns E_FAIL
     * instead of the old null crash; the game may
     * still exit on that E_FAIL, and a driver that crashes inside its
     * own enumeration still crashes. That is the honest price of
     * DXVK-only, and main/v1.1.0 (DXVK-Native) is untouched.
     * The custom candidate is still resolved ONCE here and reused by
     * the env block in onCreate, exactly as before: the launcher
     * intent wins and says exactly "custom", with dir/lib, only when
     * findSelected() resolved a real import, so a stale
     * "custom:<deleted>" pref means Auto; without an intent extra the
     * saved selection is resolved the same way. The game process is
     * killed in onDestroy, so a changed driver takes effect on the
     * next start. The per-driver dxvk271 cache namespace is set
     * NATIVELY after driver resolution (android_main.c), because
     * only native code knows what Auto picked or whether a probe
     * fell back to the System driver; 2.7.1 itself has no on-disk
     * DXVK shader/state cache. */
    private boolean driverSelectionResolved;
    private String intentVkMode;
    private VulkanDriverManager.CustomDriver customCandidate;

    private VulkanDriverManager.CustomDriver resolveCustomCandidate() {
        if (!driverSelectionResolved) {
            driverSelectionResolved = true;
            android.content.Intent in = getIntent();
            intentVkMode = in != null ? in.getStringExtra("vk_driver") : null;
            if ("custom".equals(intentVkMode)) {
                String dir = in.getStringExtra("vk_dir");
                String lib = in.getStringExtra("vk_lib");
                if (dir != null && !dir.isEmpty() && lib != null && !lib.isEmpty()) {
                    String name = in.getStringExtra("vk_name");
                    customCandidate = new VulkanDriverManager.CustomDriver(
                            new File(dir).getName(), name != null ? name : lib, dir, lib);
                }
                // "custom" without dir/lib is malformed, not a candidate:
                // the env block passes the mode through exactly as
                // before (native sees no dir/lib and takes its Auto
                // branch), still on DXVK 2.7.1.
            } else if (intentVkMode == null) {
                customCandidate = VulkanDriverManager.findSelected(this,
                        getSharedPreferences(Launcher.PREFS, MODE_PRIVATE));
            }
            // Any other intent mode (system / turnip / auto / stale
            // "custom:<deleted>") is deliberately not a candidate, even
            // if the saved pref still points at an import.
        }
        return customCandidate;
    }

    /* bundled-turnip-v1: extractNativeLibs=false keeps
     * libvulkan_turnip.so inside the APK, so native access() on the
     * dladdr "base.apk!/lib/..." path always failed and Auto (Adreno
     * 6xx) / forced Bundled Turnip silently fell back to System on
     * every phone, even though the APK ships the driver. Extract it
     * once to private filesDir/bundled_vk (re-extract when the size
     * or CRC32 no longer matches the APK entry, e.g. after an update)
     * and hand native the real directory. Imported custom drivers
     * already live in private storage and are unaffected. */
    private void extractBundledTurnip() {
        try {
            File dir = new File(getFilesDir(), "bundled_vk");
            dir.mkdirs();
            File out = new File(dir, "libvulkan_turnip.so");
            try (java.util.zip.ZipFile z = new java.util.zip.ZipFile(getApplicationInfo().sourceDir)) {
                java.util.zip.ZipEntry e = z.getEntry("lib/arm64-v8a/libvulkan_turnip.so");
                if (e == null) {
                    Log.w("SOTTRRecomp", "[driver] bundled-turnip-v1 extract=missing-in-apk");
                    return;
                }
                boolean ok = out.isFile() && out.length() == e.getSize()
                        && crc32(out) == e.getCrc();
                if (!ok) {
                    File tmp = new File(dir, "libvulkan_turnip.so.tmp");
                    try (InputStream is = z.getInputStream(e);
                         java.io.FileOutputStream fos = new java.io.FileOutputStream(tmp)) {
                        byte[] buf = new byte[262144];
                        int n;
                        while ((n = is.read(buf)) > 0) fos.write(buf, 0, n);
                    }
                    if (tmp.length() != e.getSize() || crc32(tmp) != e.getCrc()) {
                        tmp.delete();
                        Log.w("SOTTRRecomp", "[driver] bundled-turnip-v1 extract=crc-mismatch");
                        return;
                    }
                    if (out.exists()) out.delete();
                    if (!tmp.renameTo(out)) {
                        Log.w("SOTTRRecomp", "[driver] bundled-turnip-v1 extract=rename-failed");
                        return;
                    }
                }
                out.setReadable(true, false);
                out.setExecutable(true, false);
                nativeSetenv("SOTTR_BUNDLED_VK_DIR", dir.getAbsolutePath());
                Log.i("SOTTRRecomp", "[driver] bundled-turnip-v1 extracted=" + out.getAbsolutePath()
                        + " size=" + out.length() + " crc-ok=1 reused=" + (ok ? 1 : 0));
            }
        } catch (Throwable t) {
            Log.w("SOTTRRecomp", "[driver] bundled-turnip-v1 extract=failed " + t);
        }
    }

    private static long crc32(File f) {
        java.util.zip.CRC32 crc = new java.util.zip.CRC32();
        try (InputStream is = new java.io.FileInputStream(f)) {
            byte[] buf = new byte[262144];
            int n;
            while ((n = is.read(buf)) > 0) crc.update(buf, 0, n);
        } catch (Throwable t) {
            return -1;
        }
        return crc.getValue();
    }

    @Override protected String[] getLibraries() {
        /* loggers-off (ROTTR 483261b): DXVK's logger is a static built
         * when the .so loads, so native setenv in SDL_main is too late.
         * SDL calls getLibraries() before loading anything; W64_LOG=1
         * debugging keeps info. dxvk-only-v2: always libmain. */
        try {
            android.system.Os.setenv("DXVK_LOG_LEVEL", Launcher.LOG ? "info" : "none", true);
        } catch (Throwable ignored) { }
        return new String[] { "SDL3", "main" };
    }

    /** Steam spelling -> ISO 639-1 for the runtime locale shim. */
    private static String isoLang(String steam) {
        switch (steam) {
            case "french": return "fr";
            case "italian": return "it";
            case "german": return "de";
            case "spanish": return "es";
            case "polish": return "pl";
            case "brazilian": return "pt";
            case "russian": return "ru";
            case "schinese": case "tchinese": return "zh";
            case "koreana": return "ko";
            case "arabic": return "ar";
            default: return "en";
        }
    }

    @Override protected String[] getArguments() {
        String g = getIntent() != null ? getIntent().getStringExtra("game_dir") : null;
        String u = getIntent() != null ? getIntent().getStringExtra("user_dir") : null;
        String userPath = u != null ? u : Launcher.userDir(this).getAbsolutePath();
        return new String[] {
            g != null ? g : Launcher.gameDir(this).getAbsolutePath(),
            userPath
        };
    }

    static native void nativeSetPad(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    static native void nativeSetHardwareTriggers(int lt, int rt);
    static native void nativeTap(float x, float y);
    static native void nativeLook(float dx, float dy);
    static native void nativeKey(int vk, boolean down);
    static native void nativeTouchLog(String line);
    static native int nativeInputContext();
    static native void nativeMouseButton(int btn, boolean down);
    static native long[] nativeBootStats();
    static native long[] nativeHudStats();
    // nativeHudBadge: dead (zero callers), declaration removed
    static native int nativeRumbleAmplitude();
    static native void nativeRumbleInit(int present, int amplitude, int sdk);

    /* ---- sottr-rumble-v1: gamepad motors -> phone vibrator ------------
     * Ported from ROTTR rumble-v3. Native keeps only atomic motor state
     * (xinput.c, XInput + WGI); this activity owns the Vibrator. A 25 ms
     * main-looper poll (one JNI call, atomic loads, and the guest thread
     * never attaches to the JVM or blocks on a binder call) turns it into
     * vibration:
     *  - bounded 200 ms one-shots renewed at 100 ms while the motors stay
     *    nonzero, so if this poller or the process stops the effect ends
     *    within the one-shot, and renewal lands before the effect ends;
     *  - re-issued early only when the amplitude moves by 8/255 or more,
     *    so a game calling XInputSetState every frame with a slow ramp
     *    does not restart the actuator every frame (smaller moves are
     *    picked up at the next renewal);
     *  - zero motors cancel on the next poll (<=25 ms); pause, focus loss
     *    and destroy cancel synchronously, and nothing vibrates while
     *    backgrounded or unfocused even if the game left motors nonzero.
     * Heavy-only (user 2026-12-15: strong/deadly/dangerous actions only,
     * small and simple places must not rumble): native ignores raw
     * amplitude below 128 completely, no floor/boost, and rescales only
     * the passed 128..255 -> 80..255; counters/maxima in runtime.log.
     * Zero/below-threshold cancels on the next 25 ms poll, so duration
     * follows the game. Game activity only: no launcher, menu-UI or
     * touch-button haptics of our own. As in ROTTR the target is always
     * the phone; a physical pad's own motors are not driven.
     * No amplitude control: same on/off behaviour at DEFAULT_AMPLITUDE.
     * No vibrator or any failure: logged once, rumble off, never a crash. */
    private static final long RUMBLE_POLL_MS = 25;
    private static final long RUMBLE_ONESHOT_MS = 200;
    private static final long RUMBLE_RENEW_MS = 100;
    private static final int RUMBLE_REISSUE_DELTA = 8;
    private Vibrator vibrator;
    private boolean rumbleAmplitude;
    private boolean rumbleResumed;
    private boolean rumbleFocused = true;
    private boolean rumbleErrorLogged;
    private boolean rumbleFirstLogged;
    private int rumbleCurrent;          // amplitude now playing, 0 = off
    private long rumbleIssuedMs;
    private final Handler rumbleHandler = new Handler(Looper.getMainLooper());
    private final Runnable rumblePoll = new Runnable() {
        @Override public void run() {
            rumbleTick();
            if (rumbleResumed) rumbleHandler.postDelayed(this, RUMBLE_POLL_MS);
        }
    };

    private void initRumble() {
        try {
            if (Build.VERSION.SDK_INT >= 31) {
                VibratorManager vm = (VibratorManager) getSystemService(VIBRATOR_MANAGER_SERVICE);
                vibrator = vm != null ? vm.getDefaultVibrator() : null;
            } else {
                vibrator = (Vibrator) getSystemService(VIBRATOR_SERVICE);
            }
            if (vibrator != null && !vibrator.hasVibrator()) vibrator = null;
            rumbleAmplitude = vibrator != null && vibrator.hasAmplitudeControl();
        } catch (Throwable t) {
            vibrator = null;
            Log.w("SOTTRRecomp", "[rumble] sottr-rumble-v1 vibrator lookup failed: " + t);
        }
        if (Launcher.LOG) Log.i("SOTTRRecomp", "[rumble] sottr-rumble-v1 vibrator=" + (vibrator != null ? 1 : 0)
                + " amplitude-control=" + (rumbleAmplitude ? 1 : 0)
                + " heavy-only threshold=128");
        try {
            nativeRumbleInit(vibrator != null ? 1 : 0, rumbleAmplitude ? 1 : 0,
                    Build.VERSION.SDK_INT);
        } catch (Throwable t) {
            Log.w("SOTTRRecomp", "[rumble] sottr-rumble-v1 native init failed: " + t);
        }
    }

    private void stopRumble() {
        rumbleCurrent = 0;
        if (vibrator == null) return;
        try { vibrator.cancel(); } catch (Throwable ignored) { }
    }

    private void rumbleTick() {
        if (vibrator == null) return;
        if (!rumbleResumed || !rumbleFocused) {
            if (rumbleCurrent != 0) stopRumble();
            return;
        }
        int amp;
        try {
            amp = nativeRumbleAmplitude();
        } catch (Throwable t) {
            if (!rumbleErrorLogged) {
                rumbleErrorLogged = true;
                Log.w("SOTTRRecomp", "[rumble] sottr-rumble-v1 native poll failed, rumble off: " + t);
            }
            stopRumble();
            vibrator = null;
            return;
        }
        if (amp < 0) amp = 0;
        if (amp > 255) amp = 255;
        int nativeAmp = amp;
        // Native already applied heavy-only threshold/scale; on/off
        // actuators keep one level so a ramp cannot churn re-issues.
        if (amp > 0 && !rumbleAmplitude) amp = 255;
        if (nativeAmp > 0 && !rumbleFirstLogged) {
            rumbleFirstLogged = true;
            if (Launcher.LOG) Log.i("SOTTRRecomp", "[rumble] sottr-rumble-v1 first nonzero native-amplitude="
                    + nativeAmp + " phone-amplitude=" + amp
                    + " amplitude-control=" + (rumbleAmplitude ? 1 : 0)
                    + " (raw motors in runtime.log first nonzero line)");
        }
        if (amp == 0) {
            if (rumbleCurrent != 0) stopRumble();
            return;
        }
        long now = SystemClock.uptimeMillis();
        if (rumbleCurrent != 0
                && Math.abs(amp - rumbleCurrent) < RUMBLE_REISSUE_DELTA
                && now - rumbleIssuedMs < RUMBLE_RENEW_MS) return;
        try {
            vibrator.vibrate(VibrationEffect.createOneShot(RUMBLE_ONESHOT_MS,
                    rumbleAmplitude ? amp : VibrationEffect.DEFAULT_AMPLITUDE));
            rumbleCurrent = amp;
            rumbleIssuedMs = now;
        } catch (Throwable t) {
            if (!rumbleErrorLogged) {
                rumbleErrorLogged = true;
                Log.w("SOTTRRecomp", "[rumble] sottr-rumble-v1 vibrate failed, rumble off: " + t);
            }
            stopRumble();
            vibrator = null;
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (mSurface == null) return;
        initRumble();   // sottr-rumble-v1; polling starts in onResume
        android.content.Intent in = getIntent();
        SharedPreferences prefs = getSharedPreferences(Launcher.PREFS, MODE_PRIVATE);
        Launcher.migrateGfxRealV1(prefs);
        // sottr-native-touch-v1: intent extra wins, else the saved
        // layout; absent/invalid is Native (old Auto/On/Off never read).
        touchLayout = (in != null && in.hasExtra(Launcher.PREF_TOUCH_LAYOUT))
                ? Launcher.normalizeTouchLayout(in.getStringExtra(Launcher.PREF_TOUCH_LAYOUT))
                : Launcher.touchLayout(prefs);
        padPopup = (in != null && in.hasExtra("pad_popup")) ? in.getBooleanExtra("pad_popup", true)
                : prefs.getBoolean(Launcher.PREF_PAD_POPUP, true);
        if (mLayout != null) {
            View touchView;
            if (Launcher.TOUCH_LAYOUT_CLASSIC.equals(touchLayout)) {
                PadView classic = new PadView(this, 1f);
                padView = classic;
                touchView = classic;
            } else {
                NativePadView nativePad = new NativePadView(this);
                padView = nativePad;
                touchView = nativePad;
            }
            touchLog("[touch] " + NativePadView.MARKER + " layout=" + touchLayout
                    + " state=" + padView.stateName());
            mLayout.addView(touchView,
                    new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

            /* Non-blocking first-boot JIT compilation indicator; hides automatically on first Vulkan Present */
            bootOverlay = new LinearLayout(this);
            bootOverlay.setOrientation(LinearLayout.HORIZONTAL);
            bootOverlay.setGravity(Gravity.CENTER_VERTICAL);
            bootOverlay.setClickable(false);
            bootOverlay.setFocusable(false);
            int padH = Math.round(18 * getResources().getDisplayMetrics().density);
            int padV = Math.round(12 * getResources().getDisplayMetrics().density);
            bootOverlay.setPadding(padH, padV, padH, padV);
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(Color.argb(205, 14, 16, 22));
            bg.setCornerRadius(14 * getResources().getDisplayMetrics().density);
            bg.setStroke(2, Color.argb(120, 218, 56, 58));
            bootOverlay.setBackground(bg);

            ProgressBar spinner = new ProgressBar(this);
            int spSize = Math.round(28 * getResources().getDisplayMetrics().density);
            LinearLayout.LayoutParams spLp = new LinearLayout.LayoutParams(spSize, spSize);
            spLp.rightMargin = Math.round(14 * getResources().getDisplayMetrics().density);
            bootOverlay.addView(spinner, spLp);

            LinearLayout col = new LinearLayout(this);
            col.setOrientation(LinearLayout.VERTICAL);
            bootTitleView = new TextView(this);
            bootTitleView.setText(R.string.boot_jit_title);
            bootTitleView.setTextColor(Color.WHITE);
            bootTitleView.setTextSize(14f);
            bootSubView = new TextView(this);
            bootSubView.setText(R.string.boot_jit_init);
            bootSubView.setTextColor(Color.argb(210, 200, 205, 215));
            bootSubView.setTextSize(12f);
            col.addView(bootTitleView);
            col.addView(bootSubView);
            bootOverlay.addView(col);

            RelativeLayout.LayoutParams olp = new RelativeLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            olp.addRule(RelativeLayout.CENTER_IN_PARENT);
            mLayout.addView(bootOverlay, olp);
            bootHandler.postDelayed(bootPoll, 500);

            /* Small top-right HUD pill: FPS / CPU / GPU / battery temp only
             * (default on, launcher toggle; tap = FPS-only, long-press = hide).
             * Right margin clears the PadView "Pad" toggle in the corner. */
            boolean hudOn = (in != null && in.hasExtra("hud_on")) ? in.getBooleanExtra("hud_on", true)
                    : prefs.getBoolean(Launcher.PREF_HUD, true);
            if (hudOn) {
                hudView = new HudView(this);
                RelativeLayout.LayoutParams hlp = new RelativeLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                hlp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
                hlp.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
                hlp.topMargin = Math.round(4 * getResources().getDisplayMetrics().density);
                hlp.rightMargin = Math.round(72 * getResources().getDisplayMetrics().density);
                mLayout.addView(hudView, hlp);
                hudView.start();
            }

            /* Gamepad name popup: top-right, under the HUD pill, auto-hides. */
            float dens = getResources().getDisplayMetrics().density;
            padPopupView = new TextView(this);
            padPopupView.setTextColor(Color.rgb(243, 236, 222));
            padPopupView.setTextSize(13f);
            padPopupView.setTypeface(android.graphics.Typeface.DEFAULT_BOLD);
            padPopupView.setPadding(Math.round(14 * dens), Math.round(7 * dens),
                    Math.round(14 * dens), Math.round(7 * dens));
            GradientDrawable popBg = new GradientDrawable();
            popBg.setColor(Color.argb(205, 14, 16, 12));
            popBg.setCornerRadius(20 * dens);
            popBg.setStroke(Math.max(1, Math.round(dens)), Color.argb(180, 232, 178, 84));
            padPopupView.setBackground(popBg);
            padPopupView.setVisibility(View.GONE);
            padPopupView.setClickable(false);
            padPopupView.setFocusable(false);
            RelativeLayout.LayoutParams plp = new RelativeLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            plp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
            plp.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
            plp.topMargin = Math.round(40 * dens);
            plp.rightMargin = Math.round(12 * dens);
            mLayout.addView(padPopupView, plp);

            /* Live gamepad connect/disconnect + initial connected name. */
            inputManager = (InputManager) getSystemService(INPUT_SERVICE);
            if (inputManager != null) inputManager.registerInputDeviceListener(gamepadListener, padHandler);
            for (InputDevice d : PadView.realGamepads()) {
                String name = PadView.gamepadName(d);
                if (name == null) name = getString(R.string.gamepad_generic);
                knownPads.put(d.getId(), name);
            }
            if (!knownPads.isEmpty()) {
                String first = knownPads.values().iterator().next();
                padHandler.postDelayed(() -> showPadPopup(getString(R.string.gamepad_connected, first)), 900);
            }
            refreshTouchVisibility("startup");
            padHandler.postDelayed(touchStartupConfirm, 2500);
        }

        /* saves=private-v1: app-private filesDir/saves (data/data), never
         * Android/media FUSE. Always the private dir, even if an old
         * intent extra says otherwise; migration must be finished first. */
        Launcher.migrateSavesToPrivate(this);
        String saveDir = Launcher.saveDir(this).getAbsolutePath();
        nativeSetenv("W64_SAVEDIR", saveDir);

        /* Graphics preset & FPS cap */
        String preset = (in != null && in.hasExtra("gfx_preset")) ? in.getStringExtra("gfx_preset") : prefs.getString(Launcher.PREF_PRESET, "low");
        if (!"balanced".equals(preset) && !"high".equals(preset) && !"custom".equals(preset) && !"max".equals(preset)) preset = "low";
        int fpsCap = (in != null && in.hasExtra("fps_cap")) ? in.getIntExtra("fps_cap", 30) : Launcher.fpsCap(prefs);
        if (fpsCap != 30 && fpsCap != 60 && fpsCap != 90 && fpsCap != 120) fpsCap = 30;
        nativeSetenv("W64_GFX_PRESET", preset);
        String customGfx = prefs.getString(Launcher.PREF_CUSTOM_GFX, "");
        nativeSetenv("W64_CUSTOM_GFX", customGfx != null ? customGfx : "");
        /* Hard-locked to Balanced TSO (t2/t2+) for everyone. */
        nativeSetenv("SE64_JIT_TSO", "2");
        String grassMode = prefs.getString(Launcher.PREF_GRASS_MODE, "off");
        if (!"off".equals(grassMode) && !"50".equals(grassMode) && !"100".equals(grassMode)) grassMode = "off";
        nativeSetenv("W64_GRASS_MODE", grassMode);
        String clothOff = prefs.getString(Launcher.PREF_CLOTH_OFF, "1");
        nativeSetenv("W64_CLOTH_OFF", "1".equals(clothOff) ? "1" : "0");
        String texQual = prefs.getString(Launcher.PREF_TEX_QUAL, "ultralow");
        if (texQual == null || texQual.isEmpty()) texQual = "ultralow";
        String defBias = "potato".equals(texQual) ? "4.0"
                : ("ultralow".equals(texQual) ? "3.0"
                : ("low".equals(texQual) ? "2.0"
                : ("medium".equals(texQual) ? "1.0" : "0.0")));
        String defCap = "potato".equals(texQual) ? "64"
                : ("ultralow".equals(texQual) ? "128"
                : ("low".equals(texQual) ? "256" : "0"));
        String lowTex = prefs.getString(Launcher.PREF_LOW_TEX, defCap);
        nativeSetenv("W64_LOW_TEX", lowTex != null ? lowTex : defCap);
        String mipBias = prefs.getString(Launcher.PREF_MIP_LOD_BIAS, defBias);
        nativeSetenv("W64_MIP_LOD_BIAS", mipBias != null ? mipBias : defBias);
        nativeSetenv("W64_GFX_TEX_QUAL", texQual);
        String colorGrade = prefs.getString(Launcher.PREF_COLOR_GRADE, "sekiro_cc");
        nativeSetenv("SOTTR_COLOR_GRADE", (colorGrade != null && !colorGrade.isEmpty()) ? colorGrade : "sekiro_cc");
        nativeSetenv("W64_FPS_CAP", String.valueOf(fpsCap));
        /* gfx-real-v1/winfg-v1/upscale-v1: always explicit on or off, so
         * a stale env can never enable a path. Language is the one
         * exception: "game" sets NO env, preserving the old stub and
         * the language saved in-game. */
        String aa = (in != null && in.hasExtra("aa_mode")) ? in.getStringExtra("aa_mode") : Launcher.aaMode(prefs);
        if (!"off".equals(aa) && !"smaa".equals(aa)) aa = "taa";
        boolean motionBlur = (in != null && in.hasExtra("motion_blur")) ? in.getBooleanExtra("motion_blur", false)
                : prefs.getBoolean(Launcher.PREF_MOTION_BLUR, false);
        boolean dof = (in != null && in.hasExtra("depth_of_field")) ? in.getBooleanExtra("depth_of_field", false)
                : prefs.getBoolean(Launcher.PREF_DOF, false);
        boolean winfg = (in != null && in.hasExtra("winfg_x2")) ? in.getBooleanExtra("winfg_x2", false)
                : prefs.getBoolean(Launcher.PREF_WINFG, false);
        String upscale = (in != null && in.hasExtra("upscale_mode")) ? in.getStringExtra("upscale_mode") : Launcher.upscaleMode(prefs);
        if (!"sgsr1".equals(upscale) && !"fsr1".equals(upscale)) upscale = "off";
        String sharpen = (in != null && in.hasExtra("upscale_sharpen")) ? in.getStringExtra("upscale_sharpen") : Launcher.sharpenMode(prefs);
        String upscaleOut = (in != null && in.hasExtra("upscale_out")) ? in.getStringExtra("upscale_out") : Launcher.upscaleOutMode(prefs);
        boolean optGfx = (in != null && in.hasExtra("opt_gfx")) ? in.getBooleanExtra("opt_gfx", true) : Launcher.optGfxEnabled(prefs);
        nativeSetenv("W64_OPT_GFX", optGfx ? "1" : "0");
        if (!"low".equals(sharpen) && !"high".equals(sharpen)) sharpen = "default";
        nativeSetenv("W64_AA_MODE", aa);
        nativeSetenv("W64_MOTION_BLUR", motionBlur ? "1" : "0");
        nativeSetenv("W64_DOF", dof ? "1" : "0");
        String fgMult = prefs.getString(Launcher.PREF_FG_MULT, winfg ? "2" : "0");
        nativeSetenv("SOTTR_WINFG", (fgMult != null && !fgMult.isEmpty()) ? fgMult : (winfg ? "2" : "0"));
        android.content.SharedPreferences sekiroPrefs = getSharedPreferences("sottr_prefs", MODE_PRIVATE);
        nativeSetenv("W64_GFX_LIGHT_LOW", sekiroPrefs.getBoolean("gfx_light_low", false) ? "1" : "0");
        nativeSetenv("W64_GFX_FX_LOW", sekiroPrefs.getBoolean("gfx_fx_low", false) ? "1" : "0");
        nativeSetenv("W64_GFX_WATER_LOW", sekiroPrefs.getBoolean("gfx_water_low", false) ? "1" : "0");
        nativeSetenv("W64_GFX_SHADE_LOW", sekiroPrefs.getBoolean("gfx_shade_low", false) ? "1" : "0");
        nativeSetenv("SOTTR_UPSCALE", upscale);
        nativeSetenv("SOTTR_UPSCALE_SHARP", sharpen);
        String gameLang = (in != null && in.hasExtra("game_lang")) ? in.getStringExtra("game_lang") : Launcher.gameLang(prefs);
        boolean langOk = false;
        for (String l : Launcher.GAME_LANGS) langOk |= l.equals(gameLang);
        if (langOk) {
            nativeSetenv("SOTTR_STEAM_LANG", gameLang);
            nativeSetenv("W64_LANG", isoLang(gameLang));
        } else gameLang = "game";
        /* Split perf switches: each feature its own env, unset inherits legacy master. */
        boolean perfAsync = perfExtra(in, prefs, "perf_async", Launcher.PREF_PERF_ASYNC);
        boolean perfAffinity = perfExtra(in, prefs, "perf_affinity", Launcher.PREF_PERF_AFFINITY);
        boolean perfLatency = perfExtra(in, prefs, "perf_latency", Launcher.PREF_PERF_LATENCY);
        boolean perfCache = perfExtra(in, prefs, "perf_cache", Launcher.PREF_PERF_CACHE);
        nativeSetenv("W64_PERF_ASYNC", perfAsync ? "1" : "0");
        nativeSetenv("W64_PERF_AFFINITY", perfAffinity ? "1" : "0");
        nativeSetenv("W64_PERF_LATENCY", perfLatency ? "1" : "0");
        nativeSetenv("W64_PERF_CACHE", perfCache ? "1" : "0");
        /* Graphics compression switches: each its own env, native forces the
         * matching game registry value at launch (see sottr_apply_gfx_switches). */
        nativeSetenv("W64_GFX_SCALE", String.valueOf(
                (in != null && in.hasExtra("gfx_scale")) ? in.getIntExtra("gfx_scale", 100)
                        : prefs.getInt(Launcher.PREF_GFX_SCALE, 100)));
        String[][] gfxSwitches = {
            {"gfx_tex_low", Launcher.PREF_GFX_TEX_LOW, "W64_GFX_TEX_LOW"},
            {"gfx_shadow_low", Launcher.PREF_GFX_SHADOW_LOW, "W64_GFX_SHADOW_LOW"},
            {"gfx_contact_off", Launcher.PREF_GFX_CONTACT_OFF, "W64_GFX_CONTACT_OFF"},
            {"gfx_ao_off", Launcher.PREF_GFX_AO_OFF, "W64_GFX_AO_OFF"},
            {"gfx_aniso_tri", Launcher.PREF_GFX_ANISO_TRI, "W64_GFX_ANISO_TRI"},
            {"gfx_cas", Launcher.PREF_GFX_CAS, "W64_GFX_CAS"},
            {"gfx_vol_off", Launcher.PREF_GFX_VOL_OFF, "W64_GFX_VOL_OFF"},
            {"gfx_tess_off", Launcher.PREF_GFX_TESS_OFF, "W64_GFX_TESS_OFF"},
            {"gfx_ssr_off", Launcher.PREF_GFX_SSR_OFF, "W64_GFX_SSR_OFF"},
            {"gfx_lod_low", Launcher.PREF_GFX_LOD_LOW, "W64_GFX_LOD_LOW"},
        };
        for (String[] g : gfxSwitches) {
            boolean on = (in != null && in.hasExtra(g[0]))
                    ? in.getBooleanExtra(g[0], false) : Launcher.gfxPref(prefs, g[1]);
            nativeSetenv(g[2], on ? "1" : "0");
        }
        nativeSetenv("W64_PERF_TWEAKS",
                (perfAsync || perfAffinity || perfLatency || perfCache) ? "1" : "0");
        android.view.WindowManager.LayoutParams lp = getWindow().getAttributes();
        /* Most 120 Hz OLED panels reject 30 Hz and fall back to 120 Hz; request 60 Hz (exact 2x divider) for 30 FPS. */
        /* Win-FG on: panel must show both frames (2x cap, max 120). */
        lp.preferredRefreshRate = winfg ? (float) Math.min(120, fpsCap * 2)
                : (fpsCap <= 30) ? 60f : (float) fpsCap;
        if (android.os.Build.VERSION.SDK_INT >= 35) {
            try { getWindow().getDecorView().setRequestedFrameRate(android.view.View.REQUESTED_FRAME_RATE_CATEGORY_HIGH); } catch (Throwable ignored) {}
        }
        getWindow().setAttributes(lp);

        /* Vulkan driver selection (Auto / Bundled Turnip / System / Custom .zip/.so) */
        File vkTmp = new File(getCacheDir(), "adrenotools");
        vkTmp.mkdirs();
        nativeSetenv("SOTTR_VK_TEMP_DIR", vkTmp.getAbsolutePath());
        File mesaCache = new File(getCacheDir(), "mesa_cache");
        mesaCache.mkdirs();
        nativeSetenv("SOTTR_MESA_CACHE_DIR", mesaCache.getAbsolutePath());
        /* dxvk-only-v2: the candidate resolved once above, reused
         * verbatim for the env. Driver selection only -- libmain /
         * DXVK 2.7.1 is already loaded whatever this says. */
        VulkanDriverManager.CustomDriver custom = resolveCustomCandidate();
        String vkMode;
        if (custom != null) {
            vkMode = "custom";
            nativeSetenv("SOTTR_VK_DRIVER", vkMode);
            nativeSetenv("SOTTR_VK_DRIVER_DIR", custom.dirPath);
            nativeSetenv("SOTTR_VK_DRIVER_LIB", custom.libName);
            nativeSetenv("SOTTR_VK_DRIVER_NAME", custom.name);
        } else if (intentVkMode != null) {
            // A stale "custom:<deleted>" is not a native mode; it means Auto
            // (the launcher label already reads Auto for it). System /
            // bundled Turnip / Auto pass through exactly as before.
            vkMode = intentVkMode.startsWith("custom:") ? "auto" : intentVkMode;
            nativeSetenv("SOTTR_VK_DRIVER", vkMode);
        } else {
            String saved = prefs.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
            vkMode = saved.startsWith("custom:") ? "auto" : saved;
            nativeSetenv("SOTTR_VK_DRIVER", vkMode);
        }
        /* modloader-v1: pass active Sekiro loose-file mod roots (colon-separated, priority order) */
        String modDirsEnv = ModManager.getEnabledModDirsEnv(this, prefs);
        nativeSetenv("W64_MOD_DIRS", modDirsEnv != null ? modDirsEnv : "");
        /* bundled-turnip-v1: only Auto / forced Bundled Turnip need
         * the extracted driver; System and imported custom skip it. */
        if ("turnip".equals(vkMode) || "auto".equals(vkMode)) extractBundledTurnip();
        /* dxvk-only-v2: no cache env from Java. Native code makes
         * the dxvk271 namespace after it knows the ACTUAL driver
         * (system / bundled-turnip / custom-<import>, each under
         * user/dxvk_cache/<key>/dxvk271), so Auto and a failed custom
         * probe can never share another driver's namespace. 2.7.1
         * has no shader-cache env; driver caches stay Mesa/System. */
        if (Launcher.LOG) Log.i("SOTTRRecomp", "[driver] dxvk-only-v2 backend=dxvk-2.7.1 driver=" + vkMode
                + " lib=libmain no-native-fallback=1");

        /* RenderRes: same source the launcher label prints. Panel-equal
         * size keeps the old native path (no fixed surface/render env).
         * Upscaling: only the surface is panel-sized, and only when the
         * render is smaller; game/DXGI/registry stay internal. */
        String resMode = (in != null && in.hasExtra("res_mode")) ? in.getStringExtra("res_mode") : prefs.getString(Launcher.PREF_RES, "540");
        int[] panel = Launcher.panelSize(this);
        int[] rs = RenderRes.renderSize(resMode, panel[0], panel[1]);
        boolean smaller = rs[0] < panel[0] || rs[1] < panel[1];
        int[] surf = Launcher.upscaleOutSize(upscaleOut, panel[0], panel[1], rs[0], rs[1]);
        if (!"off".equals(upscale) && smaller) {
            mSurface.setLayoutParams(new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
            mSurface.getHolder().setFixedSize(surf[0], surf[1]);
            nativeSetenv("SOTTR_SURFACE_SIZE", surf[0] + "x" + surf[1]);
            nativeSetenv("W64_RENDER_SIZE", rs[0] + "x" + rs[1]);
        } else {
            nativeSetenv("SOTTR_SURFACE_SIZE", "");
            if (smaller) {
                mSurface.setLayoutParams(new RelativeLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                mSurface.getHolder().setFixedSize(rs[0], rs[1]);
                nativeSetenv("W64_RENDER_SIZE", rs[0] + "x" + rs[1]);
            }
        }
        SDLSurface.setRenderSize(rs[0], rs[1]); // mouse/pen in render pixels
        if (Launcher.LOG) Log.i("SOTTRRecomp", "[gfx] gfx-real-v1 res=" + RenderRes.normalizeResMode(resMode)
                + " render=" + rs[0] + "x" + rs[1] + " panel=" + panel[0] + "x" + panel[1]
                + " preset=" + preset + " aa=" + aa + " motionblur=" + (motionBlur ? 1 : 0)
                + " dof=" + (dof ? 1 : 0) + " fps=" + fpsCap
                + " winfg-v1=" + (winfg ? "x2" : "off") + " upscale-v1=" + upscale
                + " sharpen=" + sharpen + " surface="
                + (!"off".equals(upscale) && smaller ? surf[0] + "x" + surf[1] : "render") + " opt-gfx=" + (optGfx ? 1 : 0)
                + " lang=" + gameLang + " hud-honest-v1=measured-presents");
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int kc = event.getKeyCode();
        handleTriggerKey(event);
        // hw-pad-xinput-only-v2: only phone system Back sends Esc; a
        // gamepad/joystick BACK/B must
        // fall through to SDL as a pad button (ROTTR hw-pad fix).
        InputDevice dev = event.getDevice();
        int allSources = event.getSource() | (dev != null ? dev.getSources() : 0);
        boolean padSource = (allSources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (allSources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (kc == KeyEvent.KEYCODE_BACK && !padSource) {
            if (event.getAction() == KeyEvent.ACTION_DOWN) nativeKey(0x1B /* VK_ESCAPE */, true);
            else if (event.getAction() == KeyEvent.ACTION_UP) nativeKey(0x1B /* VK_ESCAPE */, false);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        handleTriggerAxes(event);
        return super.dispatchGenericMotionEvent(event);
    }

    @Override protected void onDestroy() {
        bootHandler.removeCallbacks(bootPoll);
        rumbleResumed = false;             // sottr-rumble-v1
        rumbleHandler.removeCallbacks(rumblePoll);
        stopRumble();
        padHandler.removeCallbacks(hidePadPopup);
        padHandler.removeCallbacks(touchStartupConfirm);
        if (inputManager != null) inputManager.unregisterInputDeviceListener(gamepadListener);
        if (hudView != null) hudView.stop();
        super.onDestroy();
        /* Clean native process teardown so relaunch never hits SDL single-window state */
        Process.killProcess(Process.myPid());
    }
}
