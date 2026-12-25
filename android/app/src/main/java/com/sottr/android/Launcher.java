package com.sottr.android;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * Start screen for Shadow of the Tomb Raider Android: locates or imports PC game data
 * (including removable SD cards via getExternalFilesDirs), manages Vulkan drivers
 * (Auto / Bundled Turnip / System / Custom .zip/.so), saves, presets, and launches the game.
 */
public class Launcher extends Activity {
    private static final int PICK_FOLDER = 1, PICK_PACK = 2, PICK_DRIVER = 3, EXPORT_LOG = 4, PICK_MOD = 5, PICK_MOD_FOLDER = 6;
    static final String PREFS = "sottrrecomp";
    static final boolean LOG = "1".equals(System.getenv("W64_LOG")); // loggers-off
    static final String PREF_RES = "res_mode";     // RenderRes modes; saved 900/1080 migrate
    static final String PREF_PRESET = "gfx_preset"; // low | balanced | high
    static final String PREF_FPS = "fps_cap";      // 30 | 60 | 90 | 120
    static final String PREF_AA = "aa_mode";       // off | smaa | taa, default taa
    static final String PREF_MOTION_BLUR = "motion_blur"; // default off
    static final String PREF_DOF = "depth_of_field";      // default off
    static final String PREF_WINFG = "winfg_x2";   // legacy bool
    static final String PREF_FG_MULT = "zerofg_mult"; // "0", "2", "3", "4"
    static final String PREF_UPSCALE = "upscale_mode"; // off | sgsr1 | fsr1, default off
    static final String PREF_SHARPEN = "upscale_sharpen"; // low | default | high
    static final String PREF_UPSCALE_OUT = "upscale_out"; // 720 | 900 | 1080 | native
    static final String PREF_OPT_GFX = "opt_gfx"; // DXVK CPU+shader fast-path
    static final String PREF_MIP_LOD_BIAS = "mip_lod_bias"; // 0.0 .. 3.0
    static final String PREF_TEX_QUAL = "tex_quality"; // ultralow | low | medium | high
    static final String PREF_GRASS_MODE = "grass_mode"; // 100 | 50 | off
    static final String PREF_CLOTH_OFF = "cloth_physics_off"; // "0" on | "1" off
    static final String PREF_LOW_TEX = "low_tex_cap"; // "0" native | "256" | "128" | "64"
    static final String PREF_COLOR_GRADE = "color_grade"; // sekiro_cc | vivid | off
    static final String PREF_CPU_TSO = "cpu_tso_mode"; // "1" smart | "2" balanced | "3" strict
    static final String PREF_CUSTOM_GFX = "custom_gfx_13"; // 13 comma-sep ints 0..3
    private final java.util.List<Runnable> uiRowRefreshers = new java.util.ArrayList<>();
    private void refreshUiRows() {
        for (Runnable r : uiRowRefreshers) r.run();
    }
    static final String PREF_LANG = "game_lang";   // game (unset) | Steam spelling
    static final String PREF_GFX_REAL_V1 = "gfx_real_v1";
    // 12 SOTTR Steam languages (exact spellings; no Dutch/Japanese).
    // "game" first: no env is set, so the old stub + the language saved
    // in-game (Russian persisted CI117) keep working untouched.
    static final String[] GAME_LANGS = {"english", "french", "italian", "german",
            "spanish", "koreana", "polish", "brazilian", "russian",
            "schinese", "tchinese", "arabic"};
    static final String[] LANG_VALUES = {"game", "english", "french", "italian", "german",
            "spanish", "koreana", "polish", "brazilian", "russian",
            "schinese", "tchinese", "arabic"};
    static final int[] LANG_NAME_RES = {R.string.lang_game, R.string.lang_english,
            R.string.lang_french, R.string.lang_italian, R.string.lang_german,
            R.string.lang_spanish, R.string.lang_koreana, R.string.lang_polish,
            R.string.lang_brazilian, R.string.lang_russian, R.string.lang_schinese,
            R.string.lang_tchinese, R.string.lang_arabic};
    static String aaMode(SharedPreferences p) {
        String m = p.getString(PREF_AA, "taa");
        return "off".equals(m) || "smaa".equals(m) ? m : "taa";
    }
    static String upscaleMode(SharedPreferences p) {
        String m = p.getString(PREF_UPSCALE, "sgsr1");
        return "off".equals(m) || "fsr1".equals(m) ? m : "sgsr1";
    }
    static String upscaleOutMode(SharedPreferences p) {
        String m = p.getString(PREF_UPSCALE_OUT, "720");
        if ("720".equals(m) || "900".equals(m) || "1080".equals(m) || "native".equals(m)) return m;
        return "720";
    }
    static int[] upscaleOutSize(String mode, int panelW, int panelH, int minW, int minH) {
        int targetH = panelH;
        if ("720".equals(mode)) targetH = 720;
        else if ("900".equals(mode)) targetH = 900;
        else if ("1080".equals(mode)) targetH = 1080;
        if (targetH >= panelH) return new int[]{panelW, panelH};
        int outH = Math.max(minH, targetH) & ~1;
        int outW = Math.max(minW, (int) Math.round((double) outH * panelW / panelH)) & ~1;
        if (outW > panelW) outW = panelW;
        if (outH > panelH) outH = panelH;
        return new int[]{outW, outH};
    }
    static boolean optGfxEnabled(SharedPreferences p) {
        return p.getBoolean(PREF_OPT_GFX, true);
    }
    static String sharpenMode(SharedPreferences p) {
        String m = p.getString(PREF_SHARPEN, "default");
        return "low".equals(m) || "high".equals(m) ? m : "default";
    }
    static String gameLang(SharedPreferences p) {
        String m = p.getString(PREF_LANG, "game");
        for (String l : LANG_VALUES) if (l.equals(m)) return m;
        return "game";
    }
    static int fpsCap(SharedPreferences p) {
        int f = p.getInt(PREF_FPS, 30);
        return f == 30 || f == 60 || f == 90 || f == 120 ? f : 30;
    }
    /** Real landscape panel pixels {w, h}, shared by label and game. */
    static int[] panelSize(Activity a) {
        android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
        a.getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        return new int[]{Math.max(dm.widthPixels, dm.heightPixels),
                Math.min(dm.widthPixels, dm.heightPixels)};
    }
    /* sottr-native-touch-v1: touch is always on (hidden only for a real
     * external gamepad); the choice is which layout. The dead old
     * Auto/On/Off value is never read again: absent or invalid layout
     * means Native, even if an old install had touch off or a custom
     * Classic pad saved (that Classic layout stays saved, untouched). */
    static final String PREF_TOUCH_LAYOUT = "touch_layout"; // native | classic
    static final String TOUCH_LAYOUT_NATIVE = "native";
    static final String TOUCH_LAYOUT_CLASSIC = "classic";
    static String normalizeTouchLayout(String v) {
        return TOUCH_LAYOUT_NATIVE.equals(v) ? TOUCH_LAYOUT_NATIVE : TOUCH_LAYOUT_CLASSIC;
    }
    static String touchLayout(SharedPreferences p) {
        try {
            return TOUCH_LAYOUT_CLASSIC;
        } catch (Exception e) {
            return TOUCH_LAYOUT_CLASSIC; // wrong-typed pref: default, never crash
        }
    }
    static final String PREF_HUD = "hud_on";       // boolean, default on
    static final String PREF_PERF = "perf_tweaks"; // legacy master switch: default for the split switches below
    static final String PREF_PERF_ASYNC = "perf_async";       // partial on 2.7.1: upstream-default compiler threads vs 1 (no DXVK_ASYNC)
    static final String PREF_PERF_AFFINITY = "perf_affinity"; // pin game threads to big cores
    static final String PREF_PERF_LATENCY = "perf_latency_v2"; // dxgi.maxFrameLatency=1 (default OFF -> 2)
    static final String PREF_PERF_CACHE = "perf_cache";       // partial on 2.7.1: Mesa cache size only (no DXVK on-disk cache)

    /** Split perf switch value; unset switches inherit the old master toggle (default on, except latency=off). */
    static boolean perfPref(SharedPreferences p, String key) {
        if (PREF_PERF_LATENCY.equals(key)) return p.getBoolean(key, false);
        return p.getBoolean(key, p.getBoolean(PREF_PERF, true));
    }
    static final String PREF_PAD_POPUP = "pad_popup"; // gamepad connected popup, default on
    /* Graphics compression switches: OFF (default) = no override, the
     * real preset value stands; ON = the cheap registry override (CAS
     * ON = sharpen on). gfx_real_v1 resets the old default-on saved
     * switches once so they cannot cripple the real Balanced preset,
     * and drops the dead Light Balanced / AA-SMAA-switch / ZeroFG prefs. */
    static final String PREF_GFX_SCALE = "gfx_scale";         // int 100 | 75 | 50 (ResolutionModifier)
    static final String PREF_GFX_TEX_LOW = "gfx_tex_low";
    static final String PREF_GFX_SHADOW_LOW = "gfx_shadow_low";
    static final String PREF_GFX_CONTACT_OFF = "gfx_contact_off";
    static final String PREF_GFX_AO_OFF = "gfx_ao_off";
    static final String PREF_GFX_ANISO_TRI = "gfx_aniso_tri";
    static final String PREF_GFX_CAS = "gfx_cas";
    static final String PREF_GFX_VOL_OFF = "gfx_vol_off";
    static final String PREF_GFX_TESS_OFF = "gfx_tess_off";
    static final String PREF_GFX_SSR_OFF = "gfx_ssr_off";
    static final String PREF_GFX_LOD_LOW = "gfx_lod_low";
    static boolean gfxPref(SharedPreferences p, String key) { return p.getBoolean(key, false); }
    static void migrateGfxRealV1(SharedPreferences p) {
        if (p.getBoolean(PREF_GFX_REAL_V1, false)) return;
        SharedPreferences.Editor e = p.edit();
        for (String k : new String[]{PREF_GFX_TEX_LOW, PREF_GFX_SHADOW_LOW,
                PREF_GFX_CONTACT_OFF, PREF_GFX_AO_OFF, PREF_GFX_ANISO_TRI, PREF_GFX_CAS,
                PREF_GFX_VOL_OFF, PREF_GFX_TESS_OFF, PREF_GFX_SSR_OFF, PREF_GFX_LOD_LOW,
                "gfx_aa_smaa", "perf_light", "zerofg"}) e.remove(k);
        e.putBoolean(PREF_GFX_REAL_V1, true).apply();
    }

    private TextView status, helpView, locationView;
    private LinearLayout progressPanel;
    private Typeface uiFont;
    private float uiScale = 1f;
    private int panelW, contentX, contentW, currentScreen;
    private View[] screenRoots;
    private ScrollView[] screenScrolls;
    @SuppressWarnings("unchecked")
    private final List<RowButton>[] screenRows = new List[]{
            new ArrayList<>(), new ArrayList<>(), new ArrayList<>(),
            new ArrayList<>(), new ArrayList<>(), new ArrayList<>(),
            new ArrayList<>()};
    private final int[] selectedRows = new int[7];
    private LinearLayout modsListCard;
    private TextView modsStatusBanner;
    private final List<Runnable> chipRefreshes = new ArrayList<>();
    private View homeVignette, innerBackdrop;
    private int fullScreenW, fullScreenH;
    private FooterView footer;
    private PreviewView touchPreview;
    private boolean gameReady;
    private ProgressBar bar;
    private Button cancelBtn;
    private RowButton play, importBtn, packBtn, modsBtn, homeModsBtn;
    private RowButton presetBtn, resBtn, fpsBtn, hudBtn, touchBtn, drvBtn, importDrvBtn, removeDrvBtn, clearJitBtn, copyLogBtn, exportLogBtn;
    private RowButton perfAsyncBtn, perfAffinityBtn, perfLatencyBtn, perfCacheBtn;
    private RowButton aaBtn, motionBlurBtn, dofBtn, winfgBtn, upscaleBtn, sharpenBtn, langBtn;
    private RowButton gfxScaleBtn, gfxTexBtn, gfxShadowBtn, gfxContactBtn, gfxAoBtn,
            gfxAnisoBtn, gfxCasBtn, gfxVolBtn, gfxTessBtn, gfxSsrBtn, gfxLodBtn;
    private RowButton gamepadBtn, padCustomizeBtn, padPopupBtn, resetPadBtn;
    private View padEditorRoot; // non-null only while the controller editor is open
    private InputManager inputManager;
    private final InputManager.InputDeviceListener gamepadListener = new InputManager.InputDeviceListener() {
        @Override public void onInputDeviceAdded(int deviceId) { updateGamepadButton(); }
        @Override public void onInputDeviceRemoved(int deviceId) { updateGamepadButton(); }
        @Override public void onInputDeviceChanged(int deviceId) { updateGamepadButton(); }
    };
    private android.os.ParcelFileDescriptor packFd;
    private GameImporter importer;
    private final Handler ui = new Handler(Looper.getMainLooper());

    /** All mounted app-specific game directories (internal + removable SD cards). */
    static List<File> allImportDirs(Activity a) {
        List<File> out = new ArrayList<>();
        File[] ext = a.getExternalFilesDirs(null);
        if (ext != null) {
            for (File f : ext) {
                if (f != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(f))) {
                    out.add(new File(f, "game"));
                }
            }
        }
        if (out.isEmpty()) {
            File def = a.getExternalFilesDir(null);
            if (def != null) out.add(new File(def, "game"));
        }
        return out;
    }

    /** All mounted OBB directories (internal + removable SD cards). */
    static List<File> allObbDirs(Activity a) {
        List<File> out = new ArrayList<>();
        File[] obbs = a.getObbDirs();
        if (obbs != null) {
            for (File f : obbs) {
                if (f != null && Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState(f))) {
                    out.add(f);
                }
            }
        }
        return out;
    }

    /** Preferred import destination: mounted volume with the most free space (prefers SD card for 23.5 GB PAK). */
    static File bestImportDir(Activity a) {
        List<File> dirs = allImportDirs(a);
        File best = dirs.get(0);
        long bestFree = GameImporter.freeBytes(best);
        for (int i = 1; i < dirs.size(); i++) {
            File cand = dirs.get(i);
            long free = GameImporter.freeBytes(cand);
            if (free > bestFree) { best = cand; bestFree = free; }
        }
        return best;
    }

    static boolean isSdCard(Activity a, File dir) {
        File[] ext = a.getExternalFilesDirs(null);
        if (ext != null && ext.length > 1) {
            String p = dir.getAbsolutePath();
            for (int i = 1; i < ext.length; i++) {
                if (ext[i] != null && p.startsWith(ext[i].getAbsolutePath())) return true;
            }
        }
        return false;
    }

    /** Locates installed game data across internal storage, removable SD card, and OBB dirs. */
    static File gameDir(Activity a) {
        for (File d : allImportDirs(a)) {
            if (GameImporter.installed(d)) return d;
        }
        for (File o : allObbDirs(a)) {
            if (GameImporter.installed(o)) return o;
        }
        return bestImportDir(a);
    }

    /** saves=private-v1: real app-private internal storage (data/data),
     *  NOT Android/media FUSE. User 2026-12-15: SOTTR also freezes on
     *  Continue/New Game, same as ROTTR did before CI30 (main thread in
     *  Steam RemoteStorage #19 doing directory work on the media saves
     *  folder; SOTTR also probes Documents saveN.dat there). Saves,
     *  profile, Documents routing (W64_SAVEDIR in k32_file.c) and Steam
     *  RemoteStorage all live here now; existing saves are migrated once
     *  (migrateSavesToPrivate) and the originals stay untouched as
     *  backup. In-place updates keep this directory; uninstalling the
     *  app deletes it. Clear JIT Cache only touches userDir caches,
     *  never this. Logs still export to Download. */
    static File saveDir(Activity a) {
        File s = new File(a.getFilesDir(), "saves");
        s.mkdirs();
        return s;
    }

    /** Every place a previous SOTTR build may have written saves:
     *  Android/media/<pkg>/saves on every volume (v1.0.3), the
     *  userDir/steam_saves fallback, and the old un-routed Documents
     *  tree under userDir. */
    @SuppressWarnings("deprecation")
    private static List<File> legacySaveDirs(Activity a) {
        List<File> out = new ArrayList<>();
        File[] media = a.getExternalMediaDirs();
        if (media != null) for (File m : media) if (m != null) out.add(new File(m, "saves"));
        out.add(new File(userDir(a), "steam_saves"));
        out.add(new File(userDir(a), "C/Users/Player/AppData/Roaming/Sekiro"));
        return out;
    }

    /* One-time saves migration, adapted from ROTTR CI30 (device-proven:
     *  copied=4 failed=0, no freeze after). Kicked off-thread from
     *  refresh() so a slow FUSE listing cannot hang the launcher;
     *  startGame()/SottrActivity call the synchronized migration
     *  directly, which waits for that worker, so the game never starts
     *  before migration finished. Newest mtime wins, an empty file
     *  never replaces a real one, a newer private save is never
     *  overwritten by an older media copy, originals are left
     *  untouched, and the marker is only written when nothing failed
     *  (otherwise the next launch retries). */
    private static volatile boolean saveMigrationKicked;

    private void migrateLegacySaves() {
        if (saveMigrationKicked || new File(getFilesDir(), ".saves_private_v1").exists()) return;
        saveMigrationKicked = true;
        new Thread(() -> migrateSavesToPrivate(this), "save-migration").start();
    }

    static synchronized void migrateSavesToPrivate(Activity a) {
        File marker = new File(a.getFilesDir(), ".saves_private_v1");
        if (marker.exists()) return;
        long t0 = System.currentTimeMillis();
        int[] counts = new int[3]; // copied, kept-newer, failed
        File dst = saveDir(a);
        for (File src : legacySaveDirs(a)) {
            if (src.getAbsolutePath().equals(dst.getAbsolutePath())) continue;
            migrateTree(src, dst, 0, counts);
        }
        String report = "saves=private-v1 copied=" + counts[0] + " kept-newer=" + counts[1]
                + " failed=" + counts[2] + " took=" + (System.currentTimeMillis() - t0)
                + "ms dst=" + dst.getAbsolutePath() + " (originals untouched)";
        if (Launcher.LOG) android.util.Log.i("SOTTRRecomp", "[saves] " + report);
        try {
            java.nio.file.Files.write(new File(a.getFilesDir(), ".saves_private_v1_report").toPath(),
                    report.getBytes(StandardCharsets.UTF_8));
            if (counts[2] == 0) {
                java.nio.file.Files.write(marker.toPath(), report.getBytes(StandardCharsets.UTF_8));
            }
        } catch (Exception e) {
            android.util.Log.w("SOTTRRecomp", "[saves] migration marker write failed: " + e);
        }
    }

    private static void migrateTree(File src, File dst, int depth, int[] counts) {
        if (src == null || depth > 4) return;
        File[] kids = src.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            if (k.isDirectory()) { migrateTree(k, new File(dst, k.getName()), depth + 1, counts); continue; }
            if (!k.isFile() || k.length() <= 0 || ".nomedia".equals(k.getName())) continue;
            File d = new File(dst, k.getName());
            if (!d.exists()) { // FUSE is case-insensitive, private storage is not
                File[] have = dst.listFiles();
                if (have != null) for (File h : have)
                    if (h.getName().equalsIgnoreCase(k.getName())) { d = h; break; }
            }
            if (d.isFile() && d.length() > 0 && d.lastModified() >= k.lastModified()) {
                counts[1]++;
                continue;
            }
            try {
                dst.mkdirs();
                File tmp = new File(dst, k.getName() + ".migrating");
                java.nio.file.Files.copy(k.toPath(), tmp.toPath(),
                        java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                if (tmp.length() != k.length()) { tmp.delete(); counts[2]++; continue; }
                tmp.setLastModified(k.lastModified());
                java.nio.file.Files.move(tmp.toPath(), d.toPath(),
                        java.nio.file.StandardCopyOption.REPLACE_EXISTING);
                d.setLastModified(k.lastModified());
                counts[0]++;
            } catch (Exception e) {
                counts[2]++;
                android.util.Log.w("SOTTRRecomp", "[saves] migrate failed " + k + " -> " + d + ": " + e);
            }
        }
    }

    static File userDir(Activity a) { return new File(a.getExternalFilesDir(null), "user"); }
    static File jitCacheDir(Activity a) { return new File(userDir(a), "jit_cache"); }
    static File aotCacheDir(Activity a) { return new File(userDir(a), "aot_cache"); }

    private int dp(int v) { return (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()); }

    private static long dirSize(File f) {
        if (f == null || !f.exists()) return 0L;
        if (f.isFile()) return f.length();
        File[] list = f.listFiles();
        if (list == null) return 0L;
        long s = 0L;
        for (File c : list) s += dirSize(c);
        return s;
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        File[] list = f.listFiles();
        if (list != null) for (File c : list) deleteRecursive(c);
        f.delete();
    }

    private String driverLabel(SharedPreferences p) {
        String mode = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        if ("turnip".equals(mode)) return getString(R.string.drv_turnip);
        if ("system".equals(mode)) return getString(R.string.drv_system);
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        if (cd != null) return getString(R.string.drv_custom, cd.name);
        return getString(R.string.drv_auto);
    }

    private boolean isLowRamDevice() {
        android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (am == null) return false;
        android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(mi);
        return mi.totalMem > 0L && mi.totalMem <= (9L << 30);
    }

    private String defaultPreset() { return "low"; }
    private int defaultFps() { return 60; }
    /* Public first-launch defaults: real Balanced, 720 mode (1280 wide,
     * never native; 960 wide on low-RAM), TAA, 60 cap, Win-FG/upscale
     * OFF (untested presenter paths must not break a first launch),
     * HUD on, driver Auto. Fixes the inverted old default (low-RAM big
     * panels got 1920 wide). Saved prefs are unaffected. */
    private String defaultRes() { return "540"; }
    private String currentResMode(SharedPreferences p) {
        int[] panel = panelSize(this);
        return RenderRes.effectiveMode(p.getString(PREF_RES, defaultRes()), panel[0], panel[1]);
    }

    /** One on/off switch per perf feature, so heat/stutter can be A/B tested singly. */
    private RowButton perfSwitchButton(String prefKey) {
        java.util.function.IntConsumer toggle = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(prefKey, !perfPref(p, prefKey)).apply();
            updateSettingButtons();
        };
        return settingButton(v -> toggle.accept(1), toggle);
    }

    /** One on/off switch per graphics-compression feature. */
    private RowButton gfxSwitchButton(String prefKey) {
        java.util.function.IntConsumer toggle = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(prefKey, !gfxPref(p, prefKey)).apply();
            updateSettingButtons();
        };
        return settingButton(v -> toggle.accept(1), toggle);
    }

    private RowButton toggleButton(String key, boolean def) {
        java.util.function.IntConsumer t = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(key, !p.getBoolean(key, def)).apply();
            updateSettingButtons();
        };
        return settingButton(v -> t.accept(1), t);
    }
    private RowButton cycleButton(String key, String def, String[] vals) {
        java.util.function.IntConsumer c = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String cur = p.getString(key, def);
            int i = java.util.Arrays.asList(vals).indexOf(cur);
            p.edit().putString(key, vals[i < 0 ? 0 : Math.floorMod(i + dir, vals.length)]).apply();
            updateSettingButtons();
        };
        return settingButton(v -> c.accept(1), c);
    }

    private String onOff(boolean v) { return getString(v ? R.string.hud_on : R.string.hud_off); }

    private void updateSettingButtons() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        if (presetBtn == null) return;

        String preset = p.getString(PREF_PRESET, defaultPreset());
        int pStr = "balanced".equals(preset) ? R.string.preset_balanced
                : "high".equals(preset) ? R.string.preset_high : R.string.preset_low;
        int pShort = "balanced".equals(preset) ? R.string.value_balanced
                : "high".equals(preset) ? R.string.value_high : R.string.value_low;
        presetBtn.setRow(getString(R.string.label_preset), getString(pShort), getString(pStr));

        int[] panel = panelSize(this);
        String res = currentResMode(p);
        int[] rs = RenderRes.renderSize(res, panel[0], panel[1]);
        resBtn.setRow(getString(R.string.label_resolution), rs[0] + "\u00d7" + rs[1],
                "native".equals(res) ? getString(R.string.res_native) : null);
        String aa = aaMode(p);
        aaBtn.setRow(getString(R.string.label_aa),
                getString("off".equals(aa) ? R.string.hud_off
                        : "smaa".equals(aa) ? R.string.aa_smaa : R.string.aa_taa), null);
        motionBlurBtn.setRow(getString(R.string.label_motion_blur),
                onOff(p.getBoolean(PREF_MOTION_BLUR, false)), null);
        dofBtn.setRow(getString(R.string.label_dof),
                onOff(p.getBoolean(PREF_DOF, false)), null);
        int fps = fpsCap(p);
        fpsBtn.setRow(getString(R.string.label_frame_rate), getString(R.string.value_fps, fps),
                getString(fps == 30 ? R.string.fps_30 : fps == 90 ? R.string.fps_90
                        : fps == 120 ? R.string.fps_120 : R.string.fps_60));
        winfgBtn.setRow(getString(R.string.label_winfg),
                onOff(p.getBoolean(PREF_WINFG, false)), getString(R.string.winfg_detail));
        String up = upscaleMode(p);
        upscaleBtn.setRow(getString(R.string.label_upscale),
                getString("sgsr1".equals(up) ? R.string.upscale_sgsr1
                        : "fsr1".equals(up) ? R.string.upscale_fsr1 : R.string.hud_off),
                getString(R.string.upscale_detail));
        String sh = sharpenMode(p);
        sharpenBtn.setRow(getString(R.string.label_sharpen),
                getString("low".equals(sh) ? R.string.sharpen_low
                        : "high".equals(sh) ? R.string.sharpen_high : R.string.sharpen_default), null);
        langBtn.setRow(getString(R.string.label_language),
                getString(LANG_NAME_RES[java.util.Arrays.asList(LANG_VALUES).indexOf(gameLang(p))]),
                getString(R.string.language_detail));
        perfAsyncBtn.setRow(getString(R.string.label_perf_async), onOff(perfPref(p, PREF_PERF_ASYNC)), null);
        perfAffinityBtn.setRow(getString(R.string.label_perf_affinity), onOff(perfPref(p, PREF_PERF_AFFINITY)), null);
        perfLatencyBtn.setRow(getString(R.string.label_perf_latency), onOff(perfPref(p, PREF_PERF_LATENCY)), null);
        perfCacheBtn.setRow(getString(R.string.label_perf_cache), onOff(perfPref(p, PREF_PERF_CACHE)), null);
        gfxScaleBtn.setRow(getString(R.string.label_resolution_scale), p.getInt(PREF_GFX_SCALE, 100) + "%", null);
        gfxTexBtn.setRow(getString(R.string.label_gfx_tex), onOff(gfxPref(p, PREF_GFX_TEX_LOW)), null);
        gfxShadowBtn.setRow(getString(R.string.label_gfx_shadow), onOff(gfxPref(p, PREF_GFX_SHADOW_LOW)), null);
        gfxContactBtn.setRow(getString(R.string.label_gfx_contact), onOff(gfxPref(p, PREF_GFX_CONTACT_OFF)), null);
        gfxAoBtn.setRow(getString(R.string.label_gfx_ao), onOff(gfxPref(p, PREF_GFX_AO_OFF)), null);
        gfxAnisoBtn.setRow(getString(R.string.label_gfx_aniso), onOff(gfxPref(p, PREF_GFX_ANISO_TRI)), null);
        gfxCasBtn.setRow(getString(R.string.label_gfx_cas), onOff(gfxPref(p, PREF_GFX_CAS)), null);
        gfxVolBtn.setRow(getString(R.string.label_gfx_vol), onOff(gfxPref(p, PREF_GFX_VOL_OFF)), null);
        gfxTessBtn.setRow(getString(R.string.label_gfx_tess), onOff(gfxPref(p, PREF_GFX_TESS_OFF)), null);
        gfxSsrBtn.setRow(getString(R.string.label_gfx_ssr), onOff(gfxPref(p, PREF_GFX_SSR_OFF)), null);
        gfxLodBtn.setRow(getString(R.string.label_gfx_lod), onOff(gfxPref(p, PREF_GFX_LOD_LOW)), null);

        hudBtn.setRow(getString(R.string.label_hud), onOff(p.getBoolean(PREF_HUD, true)), null);
        boolean classic = TOUCH_LAYOUT_CLASSIC.equals(touchLayout(p));
        touchBtn.setRow(getString(R.string.label_touch_layout),
                getString(classic ? R.string.value_classic : R.string.value_native),
                getString(classic ? R.string.touch_layout_classic : R.string.touch_layout_native));
        padPopupBtn.setRow(getString(R.string.label_gamepad_popup),
                onOff(p.getBoolean(PREF_PAD_POPUP, true)), null);
        updateGamepadButton();
        if (touchPreview != null) touchPreview.invalidate();

        String mode = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        VulkanDriverManager.CustomDriver selCustom = VulkanDriverManager.findSelected(this, p);
        String shortDriver = selCustom != null ? getString(R.string.value_custom)
                : "turnip".equals(mode) ? getString(R.string.value_turnip)
                : "system".equals(mode) ? getString(R.string.value_system) : getString(R.string.value_auto);
        drvBtn.setRow(getString(R.string.label_driver), shortDriver, driverLabel(p));
        removeDrvBtn.setVisibility(selCustom != null ? View.VISIBLE : View.GONE);
        for (Runnable r : chipRefreshes) r.run();
        if (screenRows != null) validateSelection(currentScreen);
    }

    /** Gamepad management status: connected hardware pad name(s), live-updated. */
    private void updateGamepadButton() {
        if (gamepadBtn == null) return;
        List<InputDevice> pads = PadView.realGamepads();
        String detail;
        if (pads.isEmpty()) {
            detail = getString(R.string.gamepad_none);
        } else {
            String name = PadView.gamepadName(pads.get(0));
            if (name == null) name = getString(R.string.gamepad_generic);
            detail = pads.size() > 1 ? getString(R.string.gamepad_plus_more, name, pads.size() - 1) : name;
        }
        gamepadBtn.setRow(getString(R.string.label_gamepad), null, detail);
    }

    private void cycleDriver(int dir) {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        List<String> modes = new ArrayList<>();
        modes.add("auto");
        modes.add("turnip");
        modes.add("system");
        for (VulkanDriverManager.CustomDriver d : VulkanDriverManager.list(this)) {
            modes.add("custom:" + d.id);
        }
        String cur = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        int idx = Math.max(0, modes.indexOf(cur));
        String next = modes.get((idx + dir + modes.size()) % modes.size());
        p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, next).apply();
        updateSettingButtons();
    }

    private void updateModsButton() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        if (homeModsBtn != null) {
            homeModsBtn.setRow("MODS", ModManager.homeBadgeText(this, p), null);
        }
        if (modsBtn != null) {
            modsBtn.setRow("Mod Loader", ModManager.summaryText(this, p),
                    "Sekiro Mod Engine (.zip/.rar/.7z or folder import)");
        }
        refreshModsPage();
    }

    private void updateJitCacheButton() {
        updateModsButton();
        if (clearJitBtn == null) return;
        File u = userDir(this);
        long bytes = dirSize(aotCacheDir(this)) + dirSize(jitCacheDir(this))
                + dirSize(new File(u, "dxvk_cache"))
                + dirSize(new File(u, "mesa_cache"))
                + dirSize(new File(getCacheDir(), "mesa_cache"))
                + dirSize(new File(u, "app_process64.dxvk-cache"))
                + dirSize(new File(u, "vk_pipeline.cache"));
        String sz = bytes <= 0L
                ? getString(R.string.status_jit_cache_empty)
                : String.format(Locale.ROOT, "%.1f MB", bytes / (1024.0 * 1024.0));
        clearJitBtn.setRow(getString(R.string.label_clear_aot), sz,
                getString(R.string.cache_kept_detail));
        clearJitBtn.setEnabled(bytes > 0L);
        clearJitBtn.invalidate();
        if (screenRows != null) validateSelection(currentScreen);
    }

    private String readSmallFile(File f) {
        if (!f.isFile()) return "";
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] b = new byte[(int) Math.min(f.length(), 4096)];
            int n = fis.read(b);
            return n > 0 ? new String(b, 0, n, StandardCharsets.UTF_8).trim() : "";
        } catch (Exception e) {
            return "";
        }
    }

    private static String gfxOverrideSummary(SharedPreferences p) {
        String[] keys = {PREF_GFX_TEX_LOW, PREF_GFX_SHADOW_LOW, PREF_GFX_CONTACT_OFF,
                PREF_GFX_AO_OFF, PREF_GFX_ANISO_TRI, PREF_GFX_CAS, PREF_GFX_VOL_OFF,
                PREF_GFX_TESS_OFF, PREF_GFX_SSR_OFF, PREF_GFX_LOD_LOW};
        StringBuilder b = new StringBuilder();
        for (String k : keys) if (gfxPref(p, k)) { if (b.length() > 0) b.append(','); b.append(k); }
        return b.length() == 0 ? "none" : b.toString();
    }

    private void appendDiagnosticHeader(StringBuilder sb) {
        migrateGfxRealV1(getSharedPreferences(PREFS, MODE_PRIVATE));
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        sb.append("=== Sekiro: Shadows Die Twice Android Diagnostic Header ===\n");
        sb.append("App: v").append(BuildConfig.VERSION_NAME)
          .append(" (code ").append(BuildConfig.VERSION_CODE)
          .append(", on-device AOT aot=on-device-v3 aot-harvest-v2 aot-compile-v3 sottrjit-v7 sync-transition-v1 code-l1=8192 com-cache=512 hud=5ms registry=loaded sottr-eclipse-launcher-v1 pad-nav=1 touch-back=1 dxvk-only-v2 gfx-real-v1 winfg-v1 upscale-v1 hud-honest-v1)").append(")\n");
        sb.append("Device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
          .append(" (Android ").append(Build.VERSION.RELEASE).append(" / API ").append(Build.VERSION.SDK_INT);
        if (Build.VERSION.SDK_INT >= 31 && Build.SOC_MODEL != null && !Build.SOC_MODEL.isEmpty()) {
            sb.append(" / SoC ").append(Build.SOC_MODEL);
        }
        sb.append(")\n");
        int[] dPanel = panelSize(this);
        String dRes = currentResMode(p);
        int[] dRs = RenderRes.renderSize(dRes, dPanel[0], dPanel[1]);
        sb.append("Launcher Settings: gfx-real-v1=1 res=").append(dRes)
          .append(" render=").append(dRs[0]).append('x').append(dRs[1])
          .append(" panel=").append(dPanel[0]).append('x').append(dPanel[1])
          .append(" preset=").append(p.getString(PREF_PRESET, defaultPreset()))
          .append(" aa=").append(aaMode(p))
          .append(" motionblur=").append(p.getBoolean(PREF_MOTION_BLUR, false) ? 1 : 0)
          .append(" dof=").append(p.getBoolean(PREF_DOF, false) ? 1 : 0)
          .append(" fps=").append(fpsCap(p))
          .append(" winfg-v1=").append(p.getBoolean(PREF_WINFG, false) ? "x2" : "off")
          .append(" upscale-v1=").append(upscaleMode(p))
          .append(" sharpen=").append(sharpenMode(p))
          .append(" scale=").append(p.getInt(PREF_GFX_SCALE, 100))
          .append(" gfx-overrides=").append(gfxOverrideSummary(p))
          .append(" perf=async:").append(perfPref(p, PREF_PERF_ASYNC) ? 1 : 0)
          .append(",affinity:").append(perfPref(p, PREF_PERF_AFFINITY) ? 1 : 0)
          .append(",latency:").append(perfPref(p, PREF_PERF_LATENCY) ? 1 : 0)
          .append(",cache:").append(perfPref(p, PREF_PERF_CACHE) ? 1 : 0)
          .append(" lang=").append(gameLang(p))
          .append(" driver=").append(p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto"))
          .append(" hud=").append(p.getBoolean(PREF_HUD, true) ? 1 : 0)
          .append(" touch_layout=").append(touchLayout(p))
          .append(" pad_popup=").append(p.getBoolean(PREF_PAD_POPUP, true))
          .append(" hud-honest-v1=measured-presents\n");
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        // dxvk-only-v2: one backend for every driver, so the selected
        // line is unconditional. What actually loaded last launch
        // (driver mode, actual driver, cache namespace) is in
        // last_diag.txt, appended below -- no probe file to go stale.
        sb.append("DXVK Backend (selected): dxvk-only-v2 backend=dxvk-2.7.1 (libmain, every driver; no DXVK-Native fallback)\n");
        if (cd != null) {
            sb.append("Custom Vulkan Driver: ").append(cd.name).append(" (").append(cd.dirPath).append('/').append(cd.libName).append(")\n");
        }
        String lastDiag = readSmallFile(new File(userDir(this), "last_diag.txt"));
        if (!lastDiag.isEmpty()) {
            sb.append(lastDiag).append('\n');
        } else {
            String gpuModel = readSmallFile(new File("/sys/class/kgsl/kgsl-3d0/gpu_model"));
            if (!gpuModel.isEmpty()) sb.append("GPU: ").append(gpuModel).append('\n');
        }
        sb.append("Touch: layout=").append(touchLayout(p)).append(' ')
          .append(NativePadView.touchEditorDiagnostic(p)).append('\n');
        sb.append("GameDir: ").append(gameDir(this).getAbsolutePath()).append('\n');
        sb.append("Mods: ").append(ModManager.diagSummary(this, p)).append('\n');
        sb.append("Saves: saves=private-v1 ").append(saveDir(this).getAbsolutePath()).append('\n');
        String mig = readSmallFile(new File(getFilesDir(), ".saves_private_v1_report"));
        sb.append("SaveMigration: ").append(mig.isEmpty() ? "(not run yet)" : mig).append('\n');
        sb.append("=================================================\n");
    }

    private void appendTailFiltered(StringBuilder sb, File f, long maxBytes, String tag) {
        if (!f.isFile()) { sb.append("(not present)\n"); return; }
        long len = f.length();
        if (len <= 0L) { sb.append("(empty)\n"); return; }
        try (java.io.RandomAccessFile raf = new java.io.RandomAccessFile(f, "r")) {
            int cap = (int) Math.min(len, maxBytes);
            if (len > cap) {
                raf.seek(len - cap);
                sb.append("[").append(tag).append("] truncated first ").append((len - cap) / 1024L).append(" KB of ").append(f.getName()).append('\n');
            }
            byte[] buf = new byte[cap];
            raf.readFully(buf);
            String text = new String(buf, StandardCharsets.UTF_8);
            String[] lines = text.split("\n");
            int start = len > cap && lines.length > 1 ? 1 : 0;
            int suppressed = 0;
            for (int i = start; i < lines.length; i++) {
                String line = lines[i];
                /* Collapse repetitive teardown/DXGI query spam so real errors stay visible */
                if (line.contains("Unknown interface query") || line.contains("DeleteCriticalSection")
                        || line.contains("VirtualFree") || line.startsWith("warn:  hp: fence sync")) {
                    suppressed++;
                    continue;
                }
                sb.append(line).append('\n');
            }
            if (suppressed > 0) sb.append("[").append(tag).append("] filtered ").append(suppressed).append(" noisy lines\n");
        } catch (Exception e) {
            sb.append("[").append(tag).append("] read error (").append(f.getName()).append("): ").append(e.getMessage()).append('\n');
        }
    }

    private void copyRuntimeLog() {
        StringBuilder sb = new StringBuilder();
        appendDiagnosticHeader(sb);
        File logFile = new File(userDir(this), "runtime.log");
        boolean hasLog = logFile.isFile() && logFile.length() > 0L;
        if (hasLog) {
            appendTailFiltered(sb, logFile, 256L * 1024L, "copy-log");
        }
        File errFile = new File(userDir(this), "stderr.log");
        if (errFile.isFile() && errFile.length() > 0L) {
            String errTail = readSmallFile(errFile);
            if (!errTail.isEmpty()) {
                sb.append("\n--- stderr / JIT ---\n").append(errTail).append('\n');
            }
        }
        String out = sb.toString();
        ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.setPrimaryClip(ClipData.newPlainText("sottr-runtime.log", out));
            if (hasLog) showStatus(getString(R.string.status_log_copied, Math.max(1, out.length() / 1024)));
            else showStatus(R.string.status_log_empty);
        }
    }

    private String buildExportLog() {
        StringBuilder sb = new StringBuilder(65536);
        appendDiagnosticHeader(sb);
        File u = userDir(this);
        sb.append("\n=== runtime.log ===\n");
        appendTailFiltered(sb, new File(u, "runtime.log"), 2L * 1024L * 1024L, "export-log");

        File errFile = new File(u, "stderr.log");
        if (errFile.isFile() && errFile.length() > 0L) {
            sb.append("\n=== stderr.log ===\n");
            appendTailFiltered(sb, errFile, 512L * 1024L, "export-log");
        }

        File[] extras = u.listFiles((dir, name) -> {
            String lo = name.toLowerCase(Locale.US);
            return lo.startsWith("crash") || lo.startsWith("stopdump") || lo.startsWith("port-last-trap")
                    || lo.endsWith("_d3d11.log") || lo.endsWith(".dmp.txt");
        });
        if (extras != null && extras.length > 0) {
            java.util.Arrays.sort(extras, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
            int count = Math.min(extras.length, 4);
            for (int i = 0; i < count; i++) {
                if (!extras[i].isFile() || extras[i].length() <= 0L) continue;
                sb.append("\n=== ").append(extras[i].getName()).append(" ===\n");
                appendTailFiltered(sb, extras[i], 256L * 1024L, "export-log");
            }
        }

        sb.append("\n=== logcat (recent process lines) ===\n");
        try {
            Process proc = new ProcessBuilder("logcat", "-d", "-t", "200", "--pid=" + android.os.Process.myPid())
                    .redirectErrorStream(true).start();
            try (BufferedReader br = new BufferedReader(new InputStreamReader(proc.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                int totalChars = 0;
                while ((line = br.readLine()) != null && totalChars < 65536) {
                    sb.append(line).append('\n');
                    totalChars += line.length() + 1;
                }
            }
            proc.destroy();
        } catch (Exception e) {
            sb.append("(logcat unavailable: ").append(e.getMessage()).append(")\n");
        }
        return sb.toString();
    }

    private void exportRuntimeLog() {
        String ts = new java.text.SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new java.util.Date());
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("text/plain");
        i.putExtra(Intent.EXTRA_TITLE, "sottr-log-" + ts + ".txt");
        try {
            startActivityForResult(i, EXPORT_LOG);
        } catch (Exception e) {
            showStatus(getString(R.string.status_log_export_failed, String.valueOf(e.getMessage())));
        }
    }


    // ---- sottr-eclipse-launcher-v1: approved eclipse / gold-glass design ----
    // The thick perspective frame, Lara/eclipse scene, gold title and
    // GRAPHICS heading are direct slices of the user-approved design
    // images (title is never re-typeset). Only the dynamic interior is
    // real UI: one bundled OFL font (Noto Sans SemiBold) for every
    // launcher label, chamfered teal glass rows, gold value pills and a
    // moving gold focus glow shared by touch and gamepad.
    private static final int GOLD = Color.rgb(255, 190, 82);
    private static final int CYAN = Color.rgb(242, 236, 224);
    private static final int CREAM = Color.rgb(243, 236, 222);
    private static final int CREAM_DIM = Color.rgb(196, 186, 172);
    private static final int SCREEN_HOME = 0, SCREEN_GRAPHICS = 1, SCREEN_EFFECTS = 2, SCREEN_PERFORMANCE = 3, SCREEN_CONTROLS = 4, SCREEN_OPTIONS = 5, SCREEN_MODS = 6;

    /** Design units: the approved art is 1280 px tall, so every launcher
     *  measurement scales from the real display height. */
    private int u(float v) { return Math.max(1, Math.round(v * uiScale)); }

    private GradientDrawable rounded(int fill, int stroke, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        if (stroke != 0) d.setStroke(Math.max(1, dp(1)), stroke);
        return d;
    }

    private static Path chamferPath(float x, float y, float w, float h, float c) {
        Path p = new Path();
        p.moveTo(x + c, y);
        p.lineTo(x + w - c, y);
        p.lineTo(x + w, y + c);
        p.lineTo(x + w, y + h - c);
        p.lineTo(x + w - c, y + h);
        p.lineTo(x + c, y + h);
        p.lineTo(x, y + h - c);
        p.lineTo(x, y + c);
        p.close();
        return p;
    }

    private Paint uiPaint(float textUnits, int color) {
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setTypeface(uiFont);
        p.setTextSize(u(textUnits));
        p.setColor(color);
        return p;
    }

    /** Shrink (never truncate first) so long German labels still fit. */
    private void fitText(Paint p, String text, float maxWidth, float minUnits) {
        if (text == null || maxWidth <= 0) return;
        while (p.measureText(text) > maxWidth && p.getTextSize() > u(minUnits)) {
            p.setTextSize(p.getTextSize() - Math.max(1f, uiScale));
        }
    }

    /** One real menu / setting / action row drawn as approved glass. */
    private class RowButton extends Button {
        static final int MENU = 0, SETTING = 1, ACTION = 2;
        final int style;
        String label = "", value, detail;
        boolean selected;
        int screen = -1;
        java.util.function.IntConsumer adjuster;

        RowButton(int style) {
            super(Launcher.this);
            this.style = style;
            setBackground(null);
            setStateListAnimator(null);
            setFocusable(false); // own focus model: system D-pad must not double-step
            setSoundEffectsEnabled(false);
            setPadding(0, 0, 0, 0);
            setMinHeight(0);
            setMinimumHeight(0);
            setTypeface(uiFont);
        }

        void setRow(String label, String value, String detail) {
            this.label = label != null ? label : "";
            this.value = value;
            this.detail = detail;
            setContentDescription(this.label + (value != null ? ": " + value : "")
                    + (detail != null ? ". " + detail : ""));
            invalidate();
        }

        @Override protected void onDraw(Canvas cv) {
            float w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            boolean on = selected && isEnabled();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            if (style == MENU) {
                if (on) {
                    Path brush = new Path();
                    brush.moveTo(u(8), h * 0.20f);
                    brush.quadTo(w * 0.48f, h * 0.06f, w - u(16), h * 0.24f);
                    brush.lineTo(w - u(4), h * 0.78f);
                    brush.quadTo(w * 0.45f, h * 0.94f, u(14), h * 0.80f);
                    brush.close();
                    p.setStyle(Paint.Style.FILL);
                    p.setShader(new LinearGradient(0, 0, w, 0,
                            new int[]{Color.argb(235, 218, 92, 22), Color.argb(220, 180, 62, 14), Color.argb(0, 140, 38, 8)},
                            new float[]{0f, 0.72f, 1f}, Shader.TileMode.CLAMP));
                    cv.drawPath(brush, p);
                    p.setShader(null);
                } else {
                    p.setStyle(Paint.Style.FILL);
                    p.setShader(new LinearGradient(0, 0, w, 0,
                            new int[]{Color.argb(95, 12, 12, 16), Color.argb(0, 12, 12, 16)},
                            new float[]{0f, 1f}, Shader.TileMode.CLAMP));
                    cv.drawRoundRect(new android.graphics.RectF(u(6), u(8), w - u(6), h - u(8)), u(10), u(10), p);
                    p.setShader(null);
                }
            } else {
                float inset = u(3);
                android.graphics.RectF rr = new android.graphics.RectF(inset, inset, w - inset, h - inset);
                float rad = u(14);
                p.setStyle(Paint.Style.FILL);
                int top = on ? Color.argb(235, 168, 76, 22)
                        : isEnabled() ? Color.argb(215, 24, 26, 34) : Color.argb(160, 18, 19, 24);
                int bot = on ? Color.argb(235, 108, 44, 12)
                        : isEnabled() ? Color.argb(220, 16, 18, 24) : Color.argb(165, 14, 15, 20);
                p.setShader(new LinearGradient(0, 0, 0, h, top, bot, Shader.TileMode.CLAMP));
                cv.drawRoundRect(rr, rad, rad, p);
                p.setShader(null);
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(u(on ? 3f : 1.6f));
                p.setColor(on ? GOLD : Color.argb(65, 225, 185, 110));
                cv.drawRoundRect(rr, rad, rad, p);
            }

            float textX = u(style == MENU ? 48 : 36);
            float rightLimit = w - u(28);
            if (value != null) rightLimit -= drawValuePill(cv, w, h, on) + u(18);
            else if (style == ACTION) {
                Paint chev = uiPaint(46, on ? GOLD : CYAN);
                cv.drawText("›", w - u(58), h / 2f + u(16), chev);
                rightLimit = w - u(78);
            }
            if (style == MENU) {
                Paint tp = uiPaint(66, on ? Color.rgb(255, 226, 160) : CYAN);
                tp.setLetterSpacing(0.04f);
                tp.setShadowLayer(u(5), 0, u(3), Color.argb(210, 0, 0, 0));
                float detailW = detail != null ? w * 0.34f : 0;
                fitText(tp, label, rightLimit - textX - detailW, 30);
                cv.drawText(label, textX, h / 2f + tp.getTextSize() * 0.36f, tp);
                if (detail != null) {
                    Paint dp2 = uiPaint(22, on ? Color.rgb(255, 220, 170) : CREAM_DIM);
                    dp2.setTextAlign(Paint.Align.RIGHT);
                    fitText(dp2, detail, w * 0.36f, 15);
                    cv.drawText(detail, w - u(42), h / 2f + u(8), dp2);
                }
                return;
            }
            Paint tp = uiPaint(31, !isEnabled() ? CREAM_DIM
                    : on ? Color.rgb(255, 232, 190) : Color.rgb(242, 236, 224));
            tp.setShadowLayer(u(4), 0, u(2), Color.argb(200, 0, 0, 0));
            fitText(tp, label, rightLimit - textX, 19);
            boolean hasDetail = detail != null && !detail.isEmpty();
            cv.drawText(label, textX, hasDetail ? h * 0.44f : h / 2f + tp.getTextSize() * 0.36f, tp);
            if (hasDetail) {
                Paint dp2 = uiPaint(20, on ? Color.rgb(255, 214, 160) : CREAM_DIM);
                fitText(dp2, detail, rightLimit - textX, 14);
                cv.drawText(detail, textX, h * 0.79f, dp2);
            }
        }

        private float drawValuePill(Canvas cv, float w, float h, boolean on) {
            Paint tp = uiPaint(27, Color.rgb(255, 232, 190));
            String text = adjuster != null ? "‹  " + value + "  ›" : value;
            float pillW = Math.min(w * 0.38f, Math.max(u(190), tp.measureText(text) + u(44)));
            float pillH = Math.min(h - u(22), u(58));
            float x = w - u(24) - pillW, y = (h - pillH) / 2f;
            Path pill = chamferPath(x, y, pillW, pillH, u(16));
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, y, 0, y + pillH,
                    new int[]{Color.argb(245, 176, 104, 28), Color.argb(245, 112, 62, 14),
                            Color.argb(245, 70, 38, 8)},
                    new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
            cv.drawPath(pill, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(on ? 3.5f : 2.5f));
            p.setColor(Color.rgb(255, 198, 96));
            cv.drawPath(pill, p);
            tp.setTextAlign(Paint.Align.CENTER);
            tp.setShadowLayer(u(3), 0, u(2), Color.argb(200, 0, 0, 0));
            fitText(tp, text, pillW - u(18), 16);
            cv.drawText(text, x + pillW / 2f, h / 2f + tp.getTextSize() * 0.36f, tp);
            return pillW + u(24);
        }
    }

    /** A Confirm / B Back (/ Change) bar from the approved screens.
     *  touch-back=1: on Graphics / Controls / Options the first item is
     *  a real gold touch button (back arrow + localized Back), not just
     *  a gamepad hint -- device test 2026-12-15 found no way back by
     *  touch. It runs the same backAction() as phone Back, so sections
     *  return Home with settings/focus kept; the editor keeps its own
     *  visible Cancel and an import keeps its visible Cancel button
     *  (touch Back never silently cancels an import). Home keeps the
     *  approved hints only, Exit is already a menu row. */
    private class FooterView extends View {
        boolean showChange;
        boolean showTouchBack;
        private final RectF touchBackRect = new RectF();
        private boolean touchBackPressed;
        FooterView() { super(Launcher.this); setClickable(false); }
        @Override public boolean onTouchEvent(MotionEvent e) {
            if (!showTouchBack || touchBackRect.isEmpty()) return false;
            boolean inside = touchBackRect.contains(e.getX(), e.getY());
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    if (!inside) return false;
                    touchBackPressed = true;
                    invalidate();
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (touchBackPressed != inside) {
                        touchBackPressed = inside;
                        invalidate();
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                    touchBackPressed = false;
                    invalidate();
                    if (inside) backAction();
                    return true;
                case MotionEvent.ACTION_CANCEL:
                    touchBackPressed = false;
                    invalidate();
                    return true;
                default:
                    return false;
            }
        }
        @Override protected void onDraw(Canvas cv) {
            float w = getWidth(), h = getHeight();
            Path path = chamferPath(u(3), u(3), w - u(6), h - u(6), u(26));
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, 0, 0, h,
                    new int[]{Color.argb(225, 24, 38, 44), Color.argb(235, 7, 15, 20)},
                    null, Shader.TileMode.CLAMP));
            cv.drawPath(path, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(2.5f));
            p.setColor(Color.argb(190, 190, 220, 220));
            cv.drawPath(path, p);
            float x = u(42);
            if (showTouchBack) {
                x = drawTouchBack(cv, x, h);
                // The touch button wins the space; gamepad hints follow
                // only while they still fit inside the panel (German).
                String confirm = getString(R.string.launcher_confirm);
                if (x + u(34) + hintWidth(confirm) <= w - u(24)) {
                    x = drawHint(cv, x + u(34), h, "A", confirm);
                    String change = getString(R.string.launcher_change);
                    if (showChange && x + u(34) + hintWidth(change) <= w - u(24)) {
                        drawHint(cv, x + u(34), h, "‹›", change);
                    }
                }
                return;
            }
            touchBackRect.setEmpty();
            x = drawHint(cv, x, h, "A", getString(R.string.launcher_confirm));
            x = drawHint(cv, x + u(34), h, "B", getString(R.string.launcher_back));
            if (showChange) drawHint(cv, x + u(34), h, "‹›", getString(R.string.launcher_change));
        }
        private float hintWidth(String label) {
            return u(58) + u(16) + uiPaint(27, CREAM).measureText(label);
        }
        /** Big gold touch target: drawn back arrow + localized label. */
        private float drawTouchBack(Canvas cv, float x, float h) {
            String label = getString(R.string.launcher_back);
            Paint tp = uiPaint(30, Color.rgb(255, 240, 210));
            float bw = Math.max(u(210), u(92) + tp.measureText(label) + u(34));
            float bh = Math.min(h - u(16), u(80));
            float y = (h - bh) / 2f;
            touchBackRect.set(x, y, x + bw, y + bh);
            Path btn = chamferPath(x, y, bw, bh, u(18));
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, y, 0, y + bh,
                    touchBackPressed
                            ? new int[]{Color.rgb(230, 150, 52), Color.rgb(150, 88, 22)}
                            : new int[]{Color.rgb(176, 104, 28), Color.rgb(70, 38, 8)},
                    null, Shader.TileMode.CLAMP));
            cv.drawPath(btn, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(touchBackPressed ? 4.5f : 3.5f));
            p.setColor(Color.rgb(255, 198, 96));
            cv.drawPath(btn, p);
            // Back arrow sign, drawn (never a font-glyph gamble).
            Paint ap = new Paint(Paint.ANTI_ALIAS_FLAG);
            ap.setStyle(Paint.Style.STROKE);
            ap.setStrokeWidth(u(6));
            ap.setStrokeCap(Paint.Cap.ROUND);
            ap.setStrokeJoin(Paint.Join.ROUND);
            ap.setColor(Color.rgb(255, 240, 210));
            float ax = x + u(30), ay = h / 2f, aw = u(38), ah = u(17);
            Path arrow = new Path();
            arrow.moveTo(ax + aw, ay);
            arrow.lineTo(ax, ay);
            arrow.moveTo(ax + u(18), ay - ah);
            arrow.lineTo(ax, ay);
            arrow.lineTo(ax + u(18), ay + ah);
            cv.drawPath(arrow, ap);
            tp.setShadowLayer(u(3), 0, u(2), Color.argb(200, 0, 0, 0));
            cv.drawText(label, x + u(92), h / 2f + tp.getTextSize() * 0.36f, tp);
            return x + bw;
        }
        private float drawHint(Canvas cv, float x, float h, String key, String label) {
            float s = u(58), y = (h - s) / 2f;
            Path chip = chamferPath(x, y, s, s, u(14));
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, y, 0, y + s,
                    new int[]{Color.rgb(150, 88, 22), Color.rgb(66, 36, 8)}, null, Shader.TileMode.CLAMP));
            cv.drawPath(chip, p);
            p.setShader(null);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(3));
            p.setColor(GOLD);
            cv.drawPath(chip, p);
            Paint kp = uiPaint(key.length() > 1 ? 24 : 34, Color.rgb(255, 226, 170));
            kp.setTextAlign(Paint.Align.CENTER);
            cv.drawText(key, x + s / 2f, h / 2f + kp.getTextSize() * 0.36f, kp);
            Paint tp = uiPaint(27, CREAM);
            cv.drawText(label, x + s + u(16), h / 2f + u(10), tp);
            return x + s + u(16) + tp.measureText(label);
        }
    }

    /** Honest schematic touch preview (Customize shows the real editor;
     *  Classic has exactly one B, unlike the AI design mock). */
    private class PreviewView extends View {
        PreviewView() { super(Launcher.this); }
        @Override protected void onDraw(Canvas cv) {
            float w = getWidth(), h = getHeight();
            boolean classic = TOUCH_LAYOUT_CLASSIC.equals(
                    touchLayout(getSharedPreferences(PREFS, MODE_PRIVATE)));
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            Path box = chamferPath(u(3), u(3), w - u(6), h - u(6), u(20));
            p.setColor(Color.argb(205, 6, 20, 26));
            cv.drawPath(box, p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(2));
            p.setColor(Color.argb(170, 130, 210, 205));
            cv.drawPath(box, p);
            Paint title = uiPaint(23, CYAN);
            title.setLetterSpacing(0.05f);
            cv.drawText(getString(classic ? R.string.touch_preview_classic
                    : R.string.touch_preview_native), u(30), u(42), title);
            float cy = h * 0.55f;
            drawStick(cv, w * 0.17f, cy, u(58));
            if (classic) {
                drawStick(cv, w * 0.52f, cy + u(28), u(50));
                // D-pad
                Paint dp2 = new Paint(Paint.ANTI_ALIAS_FLAG);
                dp2.setColor(Color.argb(220, 20, 60, 66));
                float dx = w * 0.17f, dy = cy - u(92);
                cv.drawRoundRect(new RectF(dx - u(14), dy - u(42), dx + u(14), dy + u(42)), u(8), u(8), dp2);
                cv.drawRoundRect(new RectF(dx - u(42), dy - u(14), dx + u(42), dy + u(14)), u(8), u(8), dp2);
                float bx = w * 0.82f;
                drawPadButton(cv, bx, cy - u(62), "Y", Color.rgb(190, 150, 50));
                drawPadButton(cv, bx - u(64), cy, "X", Color.rgb(60, 130, 190));
                drawPadButton(cv, bx + u(64), cy, "B", Color.rgb(190, 70, 60));
                drawPadButton(cv, bx, cy + u(62), "A", Color.rgb(70, 170, 110));
            } else {
                String[] labels = {getString(R.string.touch_interact), getString(R.string.touch_aim),
                        getString(R.string.touch_dodge), getString(R.string.touch_jump)};
                float bx = w * 0.80f;
                float[][] at = {{0, -64}, {-92, -14}, {-58, 54}, {62, 42}};
                for (int i = 0; i < labels.length; i++) {
                    float x = bx + u(at[i][0]), y = cy + u(at[i][1]);
                    Paint bp = new Paint(Paint.ANTI_ALIAS_FLAG);
                    bp.setColor(Color.argb(225, 16, 62, 70));
                    cv.drawCircle(x, y, u(i == 3 ? 46 : 38), bp);
                    bp.setStyle(Paint.Style.STROKE);
                    bp.setStrokeWidth(u(2.5f));
                    bp.setColor(i == 3 ? GOLD : CYAN);
                    cv.drawCircle(x, y, u(i == 3 ? 46 : 38), bp);
                    Paint lp = uiPaint(14, CREAM);
                    lp.setTextAlign(Paint.Align.CENTER);
                    fitText(lp, labels[i], u(72), 10);
                    cv.drawText(labels[i], x, y + lp.getTextSize() * 0.36f, lp);
                }
            }
            Paint note = uiPaint(18, CREAM_DIM);
            fitText(note, getString(R.string.touch_preview_note), w - u(60), 13);
            cv.drawText(getString(R.string.touch_preview_note), u(30), h - u(18), note);
        }
        private void drawStick(Canvas cv, float x, float y, float r) {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setColor(Color.argb(220, 8, 28, 34));
            cv.drawCircle(x, y, r, p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(3));
            p.setColor(CYAN);
            cv.drawCircle(x, y, r, p);
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, y - r / 2, 0, y + r / 2,
                    new int[]{Color.rgb(70, 190, 190), Color.rgb(10, 60, 70)}, null, Shader.TileMode.CLAMP));
            cv.drawCircle(x, y, r * 0.52f, p);
        }
        private void drawPadButton(Canvas cv, float x, float y, String s, int color) {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setColor(Color.argb(230, 14, 30, 36));
            cv.drawCircle(x, y, u(34), p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(u(3));
            p.setColor(color);
            cv.drawCircle(x, y, u(34), p);
            Paint tp = uiPaint(28, CREAM);
            tp.setTextAlign(Paint.Align.CENTER);
            cv.drawText(s, x, y + u(10), tp);
        }
    }

    private RowButton featureButton(int textRes, View.OnClickListener l) {
        RowButton b = new RowButton(RowButton.ACTION);
        if (textRes != 0) b.setRow(getString(textRes), null, null);
        if (l != null) b.setOnClickListener(l);
        return b;
    }

    private RowButton settingButton(View.OnClickListener l,
                                    java.util.function.IntConsumer adjuster) {
        RowButton b = new RowButton(RowButton.SETTING);
        if (l != null) b.setOnClickListener(l);
        b.adjuster = adjuster;
        return b;
    }

    private TextView uiText(float units, int color) {
        TextView t = new TextView(this);
        t.setTypeface(uiFont);
        t.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(units * 1.12f));
        t.setTextColor(color);
        t.setIncludeFontPadding(false);
        return t;
    }

    private TextView sectionLabel(int textRes) {
        TextView t = uiText(22, GOLD);
        t.setText(textRes);
        t.setAllCaps(true);
        t.setLetterSpacing(0.08f);
        t.setPadding(u(8), u(18), 0, u(8));
        return t;
    }

    private TextView glassText(float units, int color) {
        TextView t = uiText(units, color);
        t.setPadding(u(26), u(18), u(26), u(18));
        t.setLineSpacing(0, 1.12f);
        t.setBackground(rounded(Color.argb(190, 7, 22, 28), Color.argb(130, 130, 210, 205), 10));
        return t;
    }

    private void addBlock(LinearLayout page, View v, int heightUnits) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                heightUnits > 0 ? u(heightUnits) : ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = u(10);
        page.addView(v, lp);
    }

    /** Register a row for gamepad focus; touch down syncs the same focus. */
    private void registerRow(int screen, RowButton row) {
        row.screen = screen;
        screenRows[screen].add(row);
        row.setOnTouchListener((v, e) -> {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN && row.isEnabled()) {
                selectRow(screen, row, false);
            }
            return false; // click / scroll handling stays normal
        });
    }

    private void addFeature(LinearLayout page, int screen, RowButton row) {
        registerRow(screen, row);
        addBlock(page, row, 84);
    }

    private List<RowButton> focusableRows(int screen) {
        List<RowButton> out = new ArrayList<>();
        for (RowButton r : screenRows[screen]) {
            if (r.getVisibility() == View.VISIBLE && r.isEnabled()) out.add(r);
        }
        return out;
    }

    private void selectRow(int screen, RowButton row, boolean scroll) {
        List<RowButton> rows = focusableRows(screen);
        int idx = rows.indexOf(row);
        if (idx < 0) return;
        selectedRows[screen] = idx;
        for (RowButton r : screenRows[screen]) {
            boolean sel = r == row;
            if (r.selected != sel) { r.selected = sel; r.invalidate(); }
        }
        if (scroll) ensureRowVisible(screen, row);
    }

    private void validateSelection(int screen) {
        List<RowButton> rows = focusableRows(screen);
        if (rows.isEmpty()) return;
        int idx = Math.max(0, Math.min(selectedRows[screen], rows.size() - 1));
        RowButton current = null;
        for (RowButton r : screenRows[screen]) if (r.selected && rows.contains(r)) current = r;
        selectRow(screen, current != null ? current : rows.get(idx), false);
    }

    private RowButton selectedRow() {
        List<RowButton> rows = focusableRows(currentScreen);
        if (rows.isEmpty()) return null;
        return rows.get(Math.max(0, Math.min(selectedRows[currentScreen], rows.size() - 1)));
    }

    private void ensureRowVisible(int screen, RowButton row) {
        ScrollView sv = screenScrolls != null ? screenScrolls[screen] : null;
        if (sv == null) return;
        row.post(() -> {
            int top = row.getTop() - u(14);
            int bottom = row.getBottom() + u(14);
            if (top < sv.getScrollY()) sv.smoothScrollTo(0, Math.max(0, top));
            else if (bottom > sv.getScrollY() + sv.getHeight()) {
                sv.smoothScrollTo(0, Math.max(0, bottom - sv.getHeight()));
            }
        });
    }

    private void moveSelection(int dir) {
        List<RowButton> rows = focusableRows(currentScreen);
        if (rows.isEmpty()) return;
        int idx = (Math.max(0, Math.min(selectedRows[currentScreen], rows.size() - 1))
                + dir + rows.size()) % rows.size();
        selectRow(currentScreen, rows.get(idx), true);
    }

    private void showScreen(int screen) {
        currentScreen = screen;
        if (homeVignette != null) homeVignette.setVisibility(screen == SCREEN_HOME ? View.VISIBLE : View.GONE);
        if (innerBackdrop != null) innerBackdrop.setVisibility(screen != SCREEN_HOME ? View.VISIBLE : View.GONE);
        if (footer != null) footer.setVisibility(screen == SCREEN_HOME ? View.VISIBLE : View.GONE);
        refreshUiRows();
        if (screenRoots != null) {
            for (int i = 0; i < screenRoots.length; i++) {
                if (screenRoots[i] != null) {
                    screenRoots[i].setVisibility(i == screen ? View.VISIBLE : View.GONE);
                }
            }
        }
        if (footer != null) {
            footer.showChange = screen == SCREEN_GRAPHICS || screen == SCREEN_EFFECTS
                    || screen == SCREEN_PERFORMANCE || screen == SCREEN_CONTROLS;
            footer.showTouchBack = false;
            footer.setVisibility(View.GONE);
            footer.setContentDescription(footer.showTouchBack
                    ? getString(R.string.launcher_back) : null);
            footer.invalidate();
        }
        if (screen == SCREEN_CONTROLS) {
            updateGamepadButton();
            if (touchPreview != null) touchPreview.invalidate();
        }
        validateSelection(screen);
        RowButton r = selectedRow();
        if (r != null) ensureRowVisible(screen, r);
    }

    private void backAction() {
        if (padEditorRoot != null) { closePadEditor(); return; }
        if (currentScreen != SCREEN_HOME) showScreen(SCREEN_HOME);
        else finish();
    }

    /** LB/RB: Graphics <-> Controls <-> Options (RB from Home opens Graphics). */
    private void cycleSection(int dir) {
        if (currentScreen == SCREEN_HOME) {
            showScreen(dir > 0 ? SCREEN_GRAPHICS : SCREEN_OPTIONS);
            return;
        }
        int next = SCREEN_GRAPHICS + ((currentScreen - SCREEN_GRAPHICS + dir + 6) % 6);
        showScreen(next);
    }

    private void place(FrameLayout parent, View v, int x, int y, int w, int h) {
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(w, h);
        lp.leftMargin = x;
        lp.topMargin = y;
        parent.addView(v, lp);
    }

    private ImageView artView(int res) {
        ImageView v = new ImageView(this);
        v.setImageResource(res);
        v.setScaleType(ImageView.ScaleType.FIT_XY);
        v.setClickable(false);
        return v;
    }

    private void applyImmersive() {
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN
                | WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS);
        View decor = getWindow().getDecorView();
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = decor.getWindowInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) applyImmersive();
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (!isTaskRoot() && Intent.ACTION_MAIN.equals(getIntent().getAction())
                && getIntent().hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish();
            return;
        }
        applyImmersive();
        migrateGfxRealV1(getSharedPreferences(PREFS, MODE_PRIVATE));
        inputManager = (InputManager) getSystemService(INPUT_SERVICE);
        if (inputManager != null) inputManager.registerInputDeviceListener(gamepadListener, ui);
        for (File d : allImportDirs(this)) d.mkdirs();
        userDir(this).mkdirs();
        if (Build.VERSION.SDK_INT >= 33) {
            // Predictive Back may never dispatch KEYCODE_BACK.
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::backAction);
        }

        // One bundled OFL font for every dynamic launcher label.
        try {
            uiFont = Typeface.createFromAsset(getAssets(), "fonts/NotoSans-SemiBold.ttf");
        } catch (Exception e) {
            android.util.Log.w("SOTTRRecomp", "[launcher] bundled font failed: " + e);
            uiFont = Typeface.DEFAULT_BOLD;
        }
        android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        int screenW = Math.max(dm.widthPixels, dm.heightPixels);
        int screenH = Math.min(dm.widthPixels, dm.heightPixels);
        uiScale = screenH / 1280f;
        fullScreenW = screenW;
        fullScreenH = screenH;
        panelW = Math.max(u(760), Math.min(u(1080), Math.round(screenW * 0.40f)));
        contentX = u(76);
        contentW = screenW - u(152);

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(10, 11, 15));

        ImageView bgArt = new ImageView(this);
        bgArt.setImageResource(R.drawable.sekiro_bg);
        bgArt.setScaleType(ImageView.ScaleType.CENTER_CROP);
        bgArt.setClickable(false);
        place(root, bgArt, 0, 0, screenW, screenH);

        homeVignette = new View(this);
        homeVignette.setBackground(new GradientDrawable(
                GradientDrawable.Orientation.LEFT_RIGHT,
                new int[]{Color.argb(215, 10, 10, 14), Color.argb(145, 10, 10, 14), Color.argb(0, 10, 10, 14)}));
        place(root, homeVignette, 0, 0, Math.round(screenW * 0.62f), screenH);

        innerBackdrop = new View(this);
        innerBackdrop.setBackgroundColor(Color.argb(218, 12, 13, 18));
        innerBackdrop.setVisibility(View.GONE);
        place(root, innerBackdrop, 0, 0, screenW, screenH);

        screenRoots = new View[7];
        screenScrolls = new ScrollView[7];

        // ---- Real actions/settings (same prefs as before) ----
        importBtn = featureButton(0, v -> pickFolder());
        importBtn.setRow(getString(R.string.btn_import_folder), null, getString(R.string.import_folder_detail));
        packBtn = featureButton(0, v -> pickPack());
        packBtn.setRow(getString(R.string.btn_import_pack), null, getString(R.string.import_pack_detail));
        java.util.function.IntConsumer adjustPreset = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String[] vals = {"low", "balanced", "high"};
            p.edit().putString(PREF_PRESET, cycleValue(vals, p.getString(PREF_PRESET, defaultPreset()), dir)).apply();
            updateSettingButtons();
        };
        presetBtn = settingButton(v -> adjustPreset.accept(1), adjustPreset);
        java.util.function.IntConsumer adjustRes = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int[] panel = panelSize(this);
            String[] modes = RenderRes.resModes(panel[0], panel[1]);
            int i = java.util.Arrays.asList(modes).indexOf(currentResMode(p));
            p.edit().putString(PREF_RES,
                    modes[i < 0 ? 0 : Math.floorMod(i + dir, modes.length)]).apply();
            updateSettingButtons();
        };
        resBtn = settingButton(v -> adjustRes.accept(1), adjustRes);
        aaBtn = cycleButton(PREF_AA, "taa", new String[]{"off", "smaa", "taa"});
        motionBlurBtn = toggleButton(PREF_MOTION_BLUR, false);
        dofBtn = toggleButton(PREF_DOF, false);
        java.util.function.IntConsumer adjustFps = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int[] vals = {30, 60, 90, 120};
            p.edit().putInt(PREF_FPS, cycleValue(vals, fpsCap(p), dir)).apply();
            updateSettingButtons();
        };
        fpsBtn = settingButton(v -> adjustFps.accept(1), adjustFps);
        winfgBtn = toggleButton(PREF_WINFG, false);
        upscaleBtn = cycleButton(PREF_UPSCALE, "sgsr1", new String[]{"off", "sgsr1", "fsr1"});
        sharpenBtn = cycleButton(PREF_SHARPEN, "default", new String[]{"low", "default", "high"});
        langBtn = cycleButton(PREF_LANG, "game", LANG_VALUES);
        perfAsyncBtn = perfSwitchButton(PREF_PERF_ASYNC);
        perfAffinityBtn = perfSwitchButton(PREF_PERF_AFFINITY);
        perfLatencyBtn = perfSwitchButton(PREF_PERF_LATENCY);
        perfCacheBtn = perfSwitchButton(PREF_PERF_CACHE);
        java.util.function.IntConsumer adjustScale = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            int[] vals = {50, 75, 100};
            p.edit().putInt(PREF_GFX_SCALE, cycleValue(vals, p.getInt(PREF_GFX_SCALE, 100), dir)).apply();
            updateSettingButtons();
        };
        gfxScaleBtn = settingButton(v -> adjustScale.accept(1), adjustScale);
        gfxTexBtn = gfxSwitchButton(PREF_GFX_TEX_LOW);
        gfxShadowBtn = gfxSwitchButton(PREF_GFX_SHADOW_LOW);
        gfxContactBtn = gfxSwitchButton(PREF_GFX_CONTACT_OFF);
        gfxAoBtn = gfxSwitchButton(PREF_GFX_AO_OFF);
        gfxAnisoBtn = gfxSwitchButton(PREF_GFX_ANISO_TRI);
        gfxCasBtn = gfxSwitchButton(PREF_GFX_CAS);
        gfxVolBtn = gfxSwitchButton(PREF_GFX_VOL_OFF);
        gfxTessBtn = gfxSwitchButton(PREF_GFX_TESS_OFF);
        gfxSsrBtn = gfxSwitchButton(PREF_GFX_SSR_OFF);
        gfxLodBtn = gfxSwitchButton(PREF_GFX_LOD_LOW);
        java.util.function.IntConsumer adjustHud = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_HUD, !p.getBoolean(PREF_HUD, true)).apply();
            updateSettingButtons();
        };
        hudBtn = settingButton(v -> adjustHud.accept(1), adjustHud);
        drvBtn = settingButton(v -> cycleDriver(1), this::cycleDriver);
        importDrvBtn = featureButton(0, v -> pickDriver());
        importDrvBtn.setRow(getString(R.string.btn_import_driver), null, getString(R.string.driver_import_detail));
        removeDrvBtn = featureButton(R.string.btn_remove_driver, v -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
            if (cd != null) {
                VulkanDriverManager.remove(this, cd.id);
                p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, "auto").apply();
                updateSettingButtons();
                showStatus(R.string.drv_removed);
            }
        });
        java.util.function.IntConsumer adjustTouch = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            String next = TOUCH_LAYOUT_CLASSIC.equals(touchLayout(p))
                    ? TOUCH_LAYOUT_NATIVE : TOUCH_LAYOUT_CLASSIC;
            p.edit().putString(PREF_TOUCH_LAYOUT, next).apply();
            updateSettingButtons();
        };
        touchBtn = settingButton(v -> adjustTouch.accept(1), adjustTouch);
        gamepadBtn = featureButton(0, v -> {
            updateGamepadButton();
            List<InputDevice> pads = PadView.realGamepads();
            if (pads.isEmpty()) {
                showStatus(R.string.gamepad_none_hint);
            } else {
                StringBuilder sb = new StringBuilder();
                for (InputDevice d : pads) {
                    if (sb.length() > 0) sb.append(", ");
                    String n = PadView.gamepadName(d);
                    sb.append(n != null ? n : getString(R.string.gamepad_generic));
                }
                showStatus(getString(R.string.gamepad_connected, sb.toString()));
            }
        });
        padCustomizeBtn = featureButton(0, v -> openPadEditor());
        padCustomizeBtn.setRow(getString(R.string.btn_customize_short), null, getString(R.string.customize_detail));
        java.util.function.IntConsumer adjustPopup = dir -> {
            SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            p.edit().putBoolean(PREF_PAD_POPUP, !p.getBoolean(PREF_PAD_POPUP, true)).apply();
            updateSettingButtons();
        };
        padPopupBtn = settingButton(v -> adjustPopup.accept(1), adjustPopup);
        resetPadBtn = featureButton(0, v -> {
            // Both layouts back to defaults, Native selected again.
            SharedPreferences.Editor e = getSharedPreferences(PREFS, MODE_PRIVATE).edit();
            NativePadView.clearSavedPositions(e);
            e.putString(PREF_TOUCH_LAYOUT, TOUCH_LAYOUT_NATIVE)
                    .remove(NativePadView.PREF_NATIVE_SCALE)
                    .remove(PadView.PREF_PAD_CUSTOM)
                    .remove(PadView.PREF_PAD_OPACITY)
                    .putBoolean(PREF_PAD_POPUP, true)
                    .apply();
            updateSettingButtons();
            showStatus(R.string.pad_reset_done);
        });
        resetPadBtn.setRow(getString(R.string.btn_reset_controller_short), null,
                getString(R.string.reset_controller_detail));
        {
            modsBtn = new RowButton(RowButton.SETTING);
            modsBtn.setOnClickListener(v -> showModsDialog());
            updateModsButton();
        }
        {
            clearJitBtn = new RowButton(RowButton.SETTING);
            clearJitBtn.setOnClickListener(v -> {
                File u = userDir(this);
                deleteRecursive(aotCacheDir(this));
                deleteRecursive(jitCacheDir(this));
                deleteRecursive(new File(u, "dxvk_cache"));
                deleteRecursive(new File(u, "mesa_cache"));
                deleteRecursive(new File(getCacheDir(), "mesa_cache"));
                new File(u, "app_process64.dxvk-cache").delete();
                new File(u, "vk_pipeline.cache").delete();
                updateJitCacheButton();
                showStatus(R.string.status_jit_cache_cleared);
            });
        }
        copyLogBtn = featureButton(R.string.btn_copy_log, v -> copyRuntimeLog());
        exportLogBtn = featureButton(R.string.btn_export_log, v -> exportRuntimeLog());
        RowButton githubBtn = featureButton(0, v -> {
            try {
                startActivity(new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://github.com/Rinto02/shadow-of-the-tomb-raider-android")));
            } catch (Exception ignored) { }
        });
        githubBtn.setRow(getString(R.string.btn_github_short), null, getString(R.string.github_detail));

        locationView = glassText(23, CREAM);
        helpView = glassText(21, CREAM_DIM);

        // ---- HOME: exact Wolf bg + transparent Sekiro title + clean brushstroke menu ----
        FrameLayout home = new FrameLayout(this);
        android.graphics.Bitmap logoBmp = loadTransparentLogo();
        int menuStartY;
        int homeColW = Math.min(u(700), Math.round(screenW * 0.36f));
        if (logoBmp != null) {
            ImageView logoIv = new ImageView(this);
            logoIv.setImageBitmap(logoBmp);
            logoIv.setScaleType(ImageView.ScaleType.FIT_START);
            int lw = Math.min(u(820), Math.round(screenW * 0.42f));
            int lh = Math.max(u(140), Math.round(lw * (logoBmp.getHeight() / (float) logoBmp.getWidth())));
            place(home, logoIv, contentX, u(54), lw, lh);
            menuStartY = u(54) + lh + u(46);
        } else {
            TextView homeTitle = uiText(88, GOLD);
            homeTitle.setText("SEKIRO");
            homeTitle.setLetterSpacing(0.10f);
            homeTitle.setShadowLayer(u(8), 0, u(4), Color.argb(210, 40, 24, 0));
            place(home, homeTitle, contentX, u(64), homeColW, u(120));
            TextView homeSub = uiText(30, CREAM_DIM);
            homeSub.setText("SHADOWS DIE TWICE");
            homeSub.setLetterSpacing(0.14f);
            place(home, homeSub, contentX + u(4), u(188), homeColW, u(48));
            menuStartY = u(276);
        }

        play = new RowButton(RowButton.MENU);
        play.setOnClickListener(v -> {
            if (importer != null) return;
            if (GameImporter.installed(gameDir(this))) startGame();
            else {
                showScreen(SCREEN_OPTIONS);
                showStatus(R.string.launcher_import_first);
            }
        });
        String[] homeNames = {"PLAY", "PERFORMANCE", "CONTROLS", "MODS", "STORAGE", "EXIT", "EXPORT LOG"};
        RowButton[] menu = new RowButton[homeNames.length];
        menu[0] = play;
        int itemH = u(88);
        int itemStep = u(100);
        for (int i = 0; i < menu.length; i++) {
            if (menu[i] == null) menu[i] = new RowButton(RowButton.MENU);
            menu[i].setRow(homeNames[i], null, null);
            registerRow(SCREEN_HOME, menu[i]);
            place(home, menu[i], contentX, menuStartY + i * itemStep, homeColW, itemH);
        }
        homeModsBtn = menu[3];
        updateModsButton();
        menu[1].setOnClickListener(v -> showScreen(SCREEN_GRAPHICS));
        menu[2].setOnClickListener(v -> showScreen(SCREEN_CONTROLS));
        menu[3].setOnClickListener(v -> showModsDialog());
        menu[4].setOnClickListener(v -> showScreen(SCREEN_OPTIONS));
        menu[5].setOnClickListener(v -> finish());
        menu[6].setOnClickListener(v -> exportRuntimeLog());
        screenRoots[SCREEN_HOME] = home;
        place(root, home, 0, 0, screenW, screenH);

        // ---- PERFORMANCE: Obsidian + Antique Gold 2-column card layout ----
        LinearLayout gfxPage = new LinearLayout(this);
        gfxPage.setOrientation(LinearLayout.VERTICAL);
        gfxPage.setPadding(0, u(6), 0, u(28));

        // Active GPU / Driver status banner pill
        final TextView drvBanner = uiText(25, Color.rgb(230, 198, 122));
        drvBanner.setPadding(u(26), u(16), u(26), u(16));
        drvBanner.setBackground(rounded(Color.argb(232, 18, 28, 25), Color.argb(115, 230, 198, 122), 14));
        uiRowRefreshers.add(() -> {
            SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
            drvBanner.setText("GPU Driver:  " + driverLabel(sp));
        });
        LinearLayout.LayoutParams banLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        banLp.bottomMargin = u(20);
        gfxPage.addView(drvBanner, banLp);

        // Side-by-side 2-column row: PICTURE (left) + SPEED (right)
        LinearLayout twoCol = new LinearLayout(this);
        twoCol.setOrientation(LinearLayout.HORIZONTAL);
        twoCol.setBaselineAligned(false);

        LinearLayout leftCol = new LinearLayout(this);
        leftCol.setOrientation(LinearLayout.VERTICAL);
        LinearLayout rightCol = new LinearLayout(this);
        rightCol.setOrientation(LinearLayout.VERTICAL);

        // PICTURE CARD
        LinearLayout picCard = makeDarkCard(leftCol, "PICTURE");
        addSettingRow(picCard, "Output resolution",
            () -> {
                int[] panel = panelSize(this);
                int[] rs = RenderRes.renderSize(currentResMode(getSharedPreferences(PREFS, MODE_PRIVATE)), panel[0], panel[1]);
                return rs[0] + " x " + rs[1];
            },
            "Sets game render resolution (exact 16:9). Applies on next launch.",
            () -> {
                int[] panel = panelSize(this);
                String[] modes = RenderRes.resModes(panel[0], panel[1]);
                String[] labels = new String[modes.length];
                for (int i = 0; i < modes.length; i++) {
                    int[] rs = RenderRes.renderSize(modes[i], panel[0], panel[1]);
                    labels[i] = rs[0] + " x " + rs[1];
                }
                showRadioDialog("Output resolution", labels, modes,
                    currentResMode(getSharedPreferences(PREFS, MODE_PRIVATE)),
                    val -> {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_RES, val).apply();
                        updateSettingButtons();
                        refreshUiRows();
                    });
            });

        addSettingRow(picCard, "Texture quality",
            () -> {
                SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
                String q = sp.getString(PREF_TEX_QUAL, "ultralow");
                if ("potato".equals(q)) return "Potato (64px)";
                if ("ultralow".equals(q)) return "Ultra Low (128px)";
                if ("low".equals(q)) return "Low (256px)";
                if ("medium".equals(q)) return "Medium";
                if ("high".equals(q)) return "High (Native)";
                return "Ultra Low (128px)";
            },
            "Sets DXVK mip bias + texture cap together (cuts VRAM bandwidth while keeping UI sharp).",
            () -> showRadioDialog("Texture quality",
                new String[]{"Potato (64px - max speed)", "Ultra Low (128px - recommended)", "Low (256px)", "Medium", "High (Native)"},
                new String[]{"potato", "ultralow", "low", "medium", "high"},
                getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_TEX_QUAL, "ultralow"),
                val -> {
                    String bias = "potato".equals(val) ? "4.0"
                            : ("ultralow".equals(val) ? "3.0"
                            : ("low".equals(val) ? "2.0"
                            : ("medium".equals(val) ? "1.0" : "0.0")));
                    String cap = "potato".equals(val) ? "64"
                            : ("ultralow".equals(val) ? "128"
                            : ("low".equals(val) ? "256" : "0"));
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                        .putString(PREF_TEX_QUAL, val)
                        .putString(PREF_MIP_LOD_BIAS, bias)
                        .putString(PREF_LOW_TEX, cap)
                        .apply();
                    updateSettingButtons();
                    refreshUiRows();
                }));

        addSettingRow(picCard, "Color grading",
            () -> {
                String g = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_COLOR_GRADE, "off");
                return "vivid".equals(g) ? "Vivid" : "Off (Original)";
            },
            "Boosts vibrance and removes Sekiro's grey tint inside SGSR1 at 0 FPS cost.",
            () -> {
                String cur = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_COLOR_GRADE, "off");
                if (!"vivid".equals(cur)) cur = "off";
                showRadioDialog("Color grading",
                    new String[]{"Off (Original)", "Vivid"},
                    new String[]{"off", "vivid"},
                    cur,
                    val -> {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(PREF_COLOR_GRADE, val)
                            .apply();
                        refreshUiRows();
                    });
            });

        addSettingRow(picCard, "Upscaler",
            () -> {
                String u = upscaleMode(getSharedPreferences(PREFS, MODE_PRIVATE));
                if ("off".equals(u)) return "Off (Native)";
                if ("fsr1".equals(u)) return "FSR 1.0";
                return "SGSR 1.0 (Sharp, fast)";
            },
            "Spatial upscaling from render resolution to screen.",
            () -> showRadioDialog("Upscaler",
                new String[]{"SGSR 1.0 (sharp, fast, one pass)", "FSR 1.0 (sharp)", "Off (native)"},
                new String[]{"sgsr1", "fsr1", "off"},
                upscaleMode(getSharedPreferences(PREFS, MODE_PRIVATE)),
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_UPSCALE, val).apply();
                    updateSettingButtons();
                    refreshUiRows();
                }));

        addSettingRow(picCard, "Upscale output",
            () -> {
                String m = upscaleOutMode(getSharedPreferences(PREFS, MODE_PRIVATE));
                int[] pn = panelSize(this);
                int[] sz = upscaleOutSize(m, pn[0], pn[1], 640, 360);
                if ("native".equals(m)) return "Native (" + sz[0] + " x " + sz[1] + ")";
                return m + "p (" + sz[0] + " x " + sz[1] + ")";
            },
            "SGSR / FSR output surface resolution (stays fullscreen, lower cuts GPU heat).",
            () -> {
                int[] pn = panelSize(this);
                int[] s720 = upscaleOutSize("720", pn[0], pn[1], 640, 360);
                int[] s900 = upscaleOutSize("900", pn[0], pn[1], 640, 360);
                int[] s1080 = upscaleOutSize("1080", pn[0], pn[1], 640, 360);
                showRadioDialog("Upscale output",
                    new String[]{
                        "720p (" + s720[0] + " x " + s720[1] + ", recommended)",
                        "900p (" + s900[0] + " x " + s900[1] + ", balanced)",
                        "1080p (" + s1080[0] + " x " + s1080[1] + ", sharp)",
                        "Native (" + pn[0] + " x " + pn[1] + ", full panel)"
                    },
                    new String[]{"720", "900", "1080", "native"},
                    upscaleOutMode(getSharedPreferences(PREFS, MODE_PRIVATE)),
                    val -> {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_UPSCALE_OUT, val).apply();
                        updateSettingButtons();
                        refreshUiRows();
                    });
            });

        addSettingRow(picCard, "Sharpening",
            () -> {
                String sh = sharpenMode(getSharedPreferences(PREFS, MODE_PRIVATE));
                if ("low".equals(sh)) return "Low";
                if ("high".equals(sh)) return "High";
                return "Default";
            },
            "Edge sharpening strength for SGSR / FSR.",
            () -> showRadioDialog("Sharpening",
                new String[]{"Low", "Default", "High"},
                new String[]{"low", "default", "high"},
                sharpenMode(getSharedPreferences(PREFS, MODE_PRIVATE)),
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_SHARPEN, val).apply();
                    updateSettingButtons();
                    refreshUiRows();
                }));

        addSettingRow(picCard, "Optimise graphics",
            () -> optGfxEnabled(getSharedPreferences(PREFS, MODE_PRIVATE)) ? "On (Faster CPU + GPU)" : "Off (Strict DXVK)",
            "DXVK cached dynamic resources, relaxed barriers, and shader fast-path.",
            () -> showRadioDialog("Optimise graphics",
                new String[]{"On (Faster CPU + GPU)", "Off (Strict DXVK)"},
                new String[]{"on", "off"},
                optGfxEnabled(getSharedPreferences(PREFS, MODE_PRIVATE)) ? "on" : "off",
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(PREF_OPT_GFX, "on".equals(val)).apply();
                    updateSettingButtons();
                    refreshUiRows();
                }));

        // SPEED CARD
        LinearLayout spdCard = makeDarkCard(rightCol, "SPEED");
        addSettingRow(spdCard, "Graphics Settings",
            () -> {
                String pr = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_PRESET, defaultPreset());
                if ("custom".equals(pr)) return "Custom (13 engine sliders)";
                if ("max".equals(pr)) return "Max";
                if ("high".equals(pr) || "original".equals(pr)) return "Original (High)";
                if ("balanced".equals(pr)) return "Balanced";
                return "Performance (Low)";
            },
            "Choose a preset or pick Custom for all 13 engine sliders.",
            () -> showRadioDialog("Graphics Settings",
                new String[]{"Max", "Original (High)", "Balanced", "Performance (Low)", "Custom..."},
                new String[]{"max", "high", "balanced", "low", "custom"},
                getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_PRESET, defaultPreset()),
                val -> {
                    if ("custom".equals(val)) {
                        showCustomGraphicsDialog(() -> {
                            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_PRESET, "custom").apply();
                            updateSettingButtons();
                            refreshUiRows();
                        });
                    } else {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_PRESET, val).apply();
                        updateSettingButtons();
                        refreshUiRows();
                    }
                }));

        addSettingRow(spdCard, "Frame rate cap",
            () -> fpsCap(getSharedPreferences(PREFS, MODE_PRIVATE)) + " FPS",
            "Target frame rate limit.",
            () -> showRadioDialog("Frame rate cap",
                new String[]{"30 FPS", "60 FPS", "90 FPS", "120 FPS"},
                new String[]{"30", "60", "90", "120"},
                String.valueOf(fpsCap(getSharedPreferences(PREFS, MODE_PRIVATE))),
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(PREF_FPS, Integer.parseInt(val)).apply();
                    updateSettingButtons();
                    refreshUiRows();
                }));

        /* CPU speed (TSO) UI removed: hard-locked to Balanced (t2/t2+) in SottrActivity. */

        addSettingRow(spdCard, "Grass density",
            () -> {
                String g = getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_GRASS_MODE, "off");
                if ("off".equals(g)) return "Off (Fastest)";
                if ("50".equals(g)) return "50% (Balanced)";
                return "100% (Default)";
            },
            "Reduces or disables Sekiro grass clusters for higher FPS. Takes effect without recompiling cache.",
            () -> showRadioDialog("Grass density",
                new String[]{"Off (Fastest - no grass)", "50% (Balanced - half grass)", "100% (Default - full grass)"},
                new String[]{"off", "50", "100"},
                getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_GRASS_MODE, "off"),
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_GRASS_MODE, val).apply();
                    refreshUiRows();
                }));

        addSettingRow(spdCard, "Cloth physics",
            () -> "1".equals(getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_CLOTH_OFF, "1"))
                ? "Off (Fastest)" : "On (Default)",
            "Disables Havok cloth simulation (cloak, robes, banners) for higher CPU FPS without recompiling cache.",
            () -> showRadioDialog("Cloth physics",
                new String[]{"Off (Fastest - no cloth sim)", "On (Default)"},
                new String[]{"1", "0"},
                getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_CLOTH_OFF, "1"),
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_CLOTH_OFF, val).apply();
                    refreshUiRows();
                }));



        addSettingRow(spdCard, "GPU driver",
            () -> driverLabel(getSharedPreferences(PREFS, MODE_PRIVATE)),
            "Select System or Turnip Vulkan driver, or install a custom .zip.",
            this::showDriverDialog);

        addSettingRow(spdCard, "Frame generation",
            () -> {
                SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
                String mVal = sp.getString(PREF_FG_MULT, sp.getBoolean(PREF_WINFG, false) ? "2" : "0");
                if ("2".equals(mVal)) return "ZeroFG - On - 2x";
                if ("3".equals(mVal)) return "ZeroFG - On - 3x";
                if ("4".equals(mVal)) return "ZeroFG - On - 4x";
                return "Off";
            },
            "ZeroFG 1.3.0 optical-flow frame generation (doubles smoothness).",
            () -> {
                SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
                String cur = sp.getString(PREF_FG_MULT, sp.getBoolean(PREF_WINFG, false) ? "2" : "0");
                showRadioDialog("Frame generation (ZeroFG)",
                    new String[]{"Off", "ZeroFG - 2x", "ZeroFG - 3x", "ZeroFG - 4x"},
                    new String[]{"0", "2", "3", "4"},
                    cur,
                    val -> {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(PREF_FG_MULT, val)
                            .putBoolean(PREF_WINFG, !"0".equals(val))
                            .apply();
                        updateSettingButtons();
                        refreshUiRows();
                    });
            });

        LinearLayout.LayoutParams lColLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        lColLp.rightMargin = u(16);
        LinearLayout.LayoutParams rColLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        rColLp.leftMargin = u(16);
        twoCol.addView(leftCol, lColLp);
        twoCol.addView(rightCol, rColLp);
        gfxPage.addView(twoCol, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // COLLAPSIBLE ADVANCED DRAWER (hidden by default)
        LinearLayout advHeader = new LinearLayout(this);
        advHeader.setOrientation(LinearLayout.HORIZONTAL);
        advHeader.setGravity(Gravity.CENTER_VERTICAL);
        advHeader.setPadding(u(26), u(20), u(26), u(20));
        advHeader.setBackground(rounded(Color.argb(228, 18, 28, 25), Color.argb(70, 230, 198, 122), 14));
        TextView advTitle = uiText(26, Color.rgb(166, 179, 172));
        advTitle.setText("ADVANCED");
        advTitle.setLetterSpacing(0.10f);
        advHeader.addView(advTitle, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        final TextView advToggleTxt = uiText(25, Color.rgb(230, 198, 122));
        advToggleTxt.setText("Show v");
        advHeader.addView(advToggleTxt);
        LinearLayout.LayoutParams advHlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        advHlp.topMargin = u(20);
        gfxPage.addView(advHeader, advHlp);

        final LinearLayout advBody = new LinearLayout(this);
        advBody.setOrientation(LinearLayout.VERTICAL);
        advBody.setVisibility(View.GONE);
        advBody.setPadding(0, u(14), 0, 0);
        addTwoColGrid(advBody, SCREEN_GRAPHICS, new RowButton[]{
            hudBtn, perfAsyncBtn,
            perfAffinityBtn, perfLatencyBtn,
            perfCacheBtn
        });
        gfxPage.addView(advBody, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        advHeader.setOnClickListener(v -> {
            boolean show = advBody.getVisibility() != View.VISIBLE;
            advBody.setVisibility(show ? View.VISIBLE : View.GONE);
            advToggleTxt.setText(show ? "Hide ^" : "Show v");
        });

        FrameLayout graphics = innerScreen(SCREEN_GRAPHICS, gfxPage, screenH, "PERFORMANCE");
        screenRoots[SCREEN_GRAPHICS] = graphics;
        place(root, graphics, 0, 0, screenW, screenH);

        // ---- EFFECTS: 3-column solid gold (ON) / dark charcoal (OFF) real Sekiro engine switches ----
        LinearLayout fxPage = new LinearLayout(this);
        fxPage.setOrientation(LinearLayout.VERTICAL);
        TextView fxSub = uiText(22, CREAM_DIM);
        fxSub.setText("REAL SEKIRO ENGINE SETTINGS  -  GOLD = ON / HIGH   CHARCOAL = OFF / LIGHTER");
        LinearLayout.LayoutParams fxSubLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        fxSubLp.bottomMargin = u(16);
        fxPage.addView(fxSub, fxSubLp);

        final String[][] fxDefs = new String[][]{
            {"ANTI-ALIASING",   "aa_str",        "off",   "1"},
            {"SSAO",            "gfx_ao_off",    "inv",   "0"},
            {"LIGHT SCATTER",   "gfx_vol_off",   "inv",   "0"},
            {"LENS EFFECTS",    "gfx_dof",       "dir",   "0"},
            {"MOTION BLUR",     "gfx_motion_blur","dir",  "0"},
            {"SHADOWS",         "gfx_shadow_low","inv",   "0"},
            {"DYNAMIC LIGHTS",  "gfx_light_low", "inv",   "0"},
            {"MAP EFFECTS",     "gfx_fx_low",    "inv",   "0"},
            {"REFLECTIONS",     "gfx_ssr_off",   "inv",   "0"},
            {"WATER QUALITY",   "gfx_water_low", "inv",   "0"},
            {"SKIN / SHADERS",  "gfx_shade_low", "inv",   "0"},
            {"FAR DETAIL",      "gfx_lod_low",   "inv",   "0"},
        };
        final Button[] fxBtns = new Button[fxDefs.length];
        final Runnable refreshFx = () -> {
            android.content.SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
            for (int k = 0; k < fxDefs.length; k++) {
                String label = fxDefs[k][0], key = fxDefs[k][1], mode = fxDefs[k][2];
                boolean isOn;
                if ("aa_str".equals(mode)) {
                    isOn = !"off".equals(aaMode(p));
                } else if ("inv".equals(mode)) {
                    isOn = !p.getBoolean(key, false);
                } else {
                    isOn = p.getBoolean(key, false);
                }
                Button fxBtn = fxBtns[k];
                if (fxBtn == null) continue;
                fxBtn.setText(label + ": " + (isOn ? "ON" : "OFF"));
                fxBtn.setTextColor(isOn ? Color.rgb(24, 18, 8) : Color.rgb(180, 184, 194));
                fxBtn.setBackground(rounded(
                        isOn ? Color.rgb(236, 194, 48) : Color.argb(215, 28, 30, 38),
                        isOn ? Color.rgb(255, 224, 102) : Color.argb(90, 120, 126, 140), 10));
            }
        };
        for (int r = 0; r < fxDefs.length; r += 3) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            for (int c = 0; c < 3; c++) {
                int idx = r + c;
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, u(74), 1f);
                if (c > 0) lp.leftMargin = u(14);
                if (idx < fxDefs.length) {
                    final int fIdx = idx;
                    Button fxCell = new Button(this);
                    fxCell.setTypeface(uiFont, android.graphics.Typeface.BOLD);
                    fxCell.setAllCaps(true);
                    fxCell.setFocusable(false);
                    fxCell.setMinHeight(0);
                    fxCell.setMinimumHeight(0);
                    fxCell.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(23));
                    fxCell.setPadding(u(14), u(10), u(14), u(10));
                    fxCell.setOnClickListener(v -> {
                        android.content.SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
                        String key = fxDefs[fIdx][1], mode = fxDefs[fIdx][2];
                        if ("aa_str".equals(mode)) {
                            boolean wasOn = !"off".equals(aaMode(p));
                            p.edit().putString(PREF_AA, wasOn ? "off" : "taa").apply();
                        } else {
                            p.edit().putBoolean(key, !p.getBoolean(key, false)).apply();
                        }
                        refreshFx.run();
                        updateSettingButtons();
                    });
                    fxBtns[idx] = fxCell;
                    row.addView(fxCell, lp);
                } else {
                    row.addView(new View(this), lp);
                }
            }
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            rlp.bottomMargin = u(12);
            fxPage.addView(row, rlp);
        }
        // ALL ON / ALL LIGHT quick bar
        LinearLayout fxQuick = new LinearLayout(this);
        fxQuick.setOrientation(LinearLayout.HORIZONTAL);
        fxQuick.setGravity(Gravity.CENTER_HORIZONTAL);
        Button allOnBtn = new Button(this);
        allOnBtn.setText("ALL ON");
        allOnBtn.setGravity(Gravity.CENTER);
        allOnBtn.setPadding(u(14), 0, u(14), 0);
        allOnBtn.setMinHeight(0);
        allOnBtn.setMinimumHeight(0);
        allOnBtn.setIncludeFontPadding(false);
        allOnBtn.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        allOnBtn.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        allOnBtn.setTextColor(Color.rgb(24, 18, 8));
        allOnBtn.setBackground(rounded(Color.rgb(236, 194, 48), Color.rgb(255, 224, 102), 10));
        allOnBtn.setOnClickListener(v -> {
            android.content.SharedPreferences.Editor ed = getSharedPreferences(PREFS, MODE_PRIVATE).edit();
            ed.putString(PREF_AA, "taa");
            for (String[] d : fxDefs) {
                if ("inv".equals(d[2])) ed.putBoolean(d[1], false);
                else if ("dir".equals(d[2])) ed.putBoolean(d[1], true);
            }
            ed.apply();
            refreshFx.run();
            updateSettingButtons();
        });
        Button allOffBtn = new Button(this);
        allOffBtn.setText("ALL OFF / LIGHT");
        allOffBtn.setGravity(Gravity.CENTER);
        allOffBtn.setPadding(u(14), 0, u(14), 0);
        allOffBtn.setMinHeight(0);
        allOffBtn.setMinimumHeight(0);
        allOffBtn.setIncludeFontPadding(false);
        allOffBtn.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        allOffBtn.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        allOffBtn.setTextColor(Color.rgb(235, 232, 226));
        allOffBtn.setBackground(rounded(Color.argb(225, 36, 38, 48), Color.argb(120, 180, 180, 190), 10));
        allOffBtn.setOnClickListener(v -> {
            android.content.SharedPreferences.Editor ed = getSharedPreferences(PREFS, MODE_PRIVATE).edit();
            ed.putString(PREF_AA, "off");
            for (String[] d : fxDefs) {
                if ("inv".equals(d[2])) ed.putBoolean(d[1], true);
                else if ("dir".equals(d[2])) ed.putBoolean(d[1], false);
            }
            ed.apply();
            refreshFx.run();
            updateSettingButtons();
        });
        LinearLayout.LayoutParams qlp1 = new LinearLayout.LayoutParams(u(260), u(68));
        LinearLayout.LayoutParams qlp2 = new LinearLayout.LayoutParams(u(280), u(68));
        qlp2.leftMargin = u(20);
        fxQuick.addView(allOnBtn, qlp1);
        fxQuick.addView(allOffBtn, qlp2);
        LinearLayout.LayoutParams fxQlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        fxQlp.topMargin = u(10);
        fxPage.addView(fxQuick, fxQlp);
        refreshFx.run();
        FrameLayout effects = innerScreen(SCREEN_EFFECTS, fxPage, screenH, "EFFECTS");
        screenRoots[SCREEN_EFFECTS] = effects;
        place(root, effects, 0, 0, screenW, screenH);

        // ---- PERFORMANCE: Frame Gen, Vulkan Driver, CPU/Shader Tweaks, HUD ----
        LinearLayout perfPage = new LinearLayout(this);
        perfPage.setOrientation(LinearLayout.VERTICAL);
        addChipRow(perfPage, "Frame Generation (ZeroFG)",
                new String[]{"Off", "x2", "x3", "x4"},
                new String[]{"0", "2", "3", "4"},
                () -> {
                    android.content.SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
                    String mVal = p.getString(PREF_FG_MULT, "");
                    if ("0".equals(mVal) || "2".equals(mVal) || "3".equals(mVal) || "4".equals(mVal)) return mVal;
                    return p.getBoolean(PREF_WINFG, false) ? "2" : "0";
                },
                val -> {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(PREF_FG_MULT, val)
                            .putBoolean(PREF_WINFG, !"0".equals(val))
                            .apply();
                    updateSettingButtons();
                });
        /* moved to advBody inside unified PERFORMANCE page */
        perfPage.addView(sectionLabel(R.string.sec_vulkan));
        registerRow(SCREEN_PERFORMANCE, drvBtn);
        LinearLayout.LayoutParams drvLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, u(92));
        drvLp.bottomMargin = u(14);
        perfPage.addView(drvBtn, drvLp);
        addTwoColGrid(perfPage, SCREEN_PERFORMANCE, new RowButton[]{
                importDrvBtn, removeDrvBtn
        });
        FrameLayout performance = innerScreen(SCREEN_PERFORMANCE, perfPage, screenH, "PERFORMANCE");
        screenRoots[SCREEN_PERFORMANCE] = performance;
        place(root, performance, 0, 0, screenW, screenH);

        // ---- CONTROLS: Camera Sensitivity % slider + clean controls (no Native TR icons, no preview box) ----
        LinearLayout ctlPage = new LinearLayout(this);
        ctlPage.setOrientation(LinearLayout.VERTICAL);
        LinearLayout sensCard = new LinearLayout(this);
        sensCard.setOrientation(LinearLayout.VERTICAL);
        sensCard.setPadding(u(24), u(18), u(24), u(18));
        sensCard.setBackground(rounded(Color.argb(215, 22, 24, 34), Color.argb(90, 212, 162, 74), 12));
        LinearLayout sensTop = new LinearLayout(this);
        sensTop.setOrientation(LinearLayout.HORIZONTAL);
        sensTop.setGravity(Gravity.CENTER_VERTICAL);
        TextView sensLbl = uiText(28, Color.rgb(245, 240, 232));
        sensLbl.setText("Camera Sensitivity (Touch Look)");
        final TextView sensVal = uiText(28, GOLD);
        int curSens = getSharedPreferences(PREFS, MODE_PRIVATE).getInt("camera_sens_pct", 100);
        sensVal.setText(curSens + "%");
        sensTop.addView(sensLbl, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        sensTop.addView(sensVal, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        sensCard.addView(sensTop);

        android.widget.SeekBar sensBar = new android.widget.SeekBar(this);
        sensBar.setMax(55); // 25% to 300% in 5% steps
        sensBar.setProgress(Math.max(0, Math.min(55, (curSens - 25) / 5)));
        sensBar.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar bar, int prog, boolean fromUser) {
                int pct = 25 + prog * 5;
                sensVal.setText(pct + "%");
                if (fromUser) getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt("camera_sens_pct", pct).apply();
            }
            @Override public void onStartTrackingTouch(android.widget.SeekBar bar) {}
            @Override public void onStopTrackingTouch(android.widget.SeekBar bar) {}
        });
        LinearLayout.LayoutParams sblp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sblp.topMargin = u(10);
        sensCard.addView(sensBar, sblp);
        LinearLayout.LayoutParams sclp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sclp.bottomMargin = u(18);
        ctlPage.addView(sensCard, sclp);

        addTwoColGrid(ctlPage, SCREEN_CONTROLS, new RowButton[]{
                gamepadBtn, padCustomizeBtn,
                padPopupBtn, resetPadBtn
        });
        FrameLayout controls = innerScreen(SCREEN_CONTROLS, ctlPage, screenH, "CONTROLS");
        screenRoots[SCREEN_CONTROLS] = controls;
        place(root, controls, 0, 0, screenW, screenH);

        // ---- SETTINGS: Game Data, Cache, Logs (No About wall, no leftover GitHub link) ----
        LinearLayout optPage = new LinearLayout(this);
        optPage.setOrientation(LinearLayout.VERTICAL);
        addTwoColGrid(optPage, SCREEN_OPTIONS, new RowButton[]{
                importBtn, packBtn,
                modsBtn, langBtn,
                clearJitBtn, copyLogBtn,
                exportLogBtn
        });
        addBlock(optPage, locationView, 0);
        FrameLayout options = innerScreen(SCREEN_OPTIONS, optPage, screenH, "SETTINGS");
        screenRoots[SCREEN_OPTIONS] = options;
        place(root, options, 0, 0, screenW, screenH);

        // ---- MODS: Dedicated Sekiro Obsidian + Antique Gold Mod Manager ----
        LinearLayout modsPage = new LinearLayout(this);
        modsPage.setOrientation(LinearLayout.VERTICAL);
        modsPage.setPadding(0, u(6), 0, u(28));

        modsStatusBanner = uiText(25, Color.rgb(230, 198, 122));
        modsStatusBanner.setPadding(u(26), u(16), u(26), u(16));
        modsStatusBanner.setBackground(rounded(Color.argb(232, 18, 28, 25), Color.argb(115, 230, 198, 122), 14));
        LinearLayout.LayoutParams mbLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mbLp.bottomMargin = u(18);
        modsPage.addView(modsStatusBanner, mbLp);

        LinearLayout modActions = new LinearLayout(this);
        modActions.setOrientation(LinearLayout.HORIZONTAL);
        modActions.setBaselineAligned(false);
        LinearLayout.LayoutParams maLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        maLp.bottomMargin = u(20);

        TextView importArcBtn = uiText(24, Color.rgb(246, 224, 166));
        importArcBtn.setText("+ IMPORT ARCHIVE (.zip / .rar / .7z)");
        importArcBtn.setTypeface(uiFont, Typeface.BOLD);
        importArcBtn.setGravity(Gravity.CENTER);
        importArcBtn.setPadding(u(20), u(18), u(20), u(18));
        importArcBtn.setBackground(rounded(Color.argb(235, 44, 34, 18), Color.argb(200, 230, 198, 122), 14));
        importArcBtn.setOnClickListener(v -> pickMod());
        LinearLayout.LayoutParams b1Lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        b1Lp.rightMargin = u(14);
        modActions.addView(importArcBtn, b1Lp);

        TextView importDirBtn = uiText(24, CREAM);
        importDirBtn.setText("+ IMPORT MOD FOLDER");
        importDirBtn.setTypeface(uiFont, Typeface.BOLD);
        importDirBtn.setGravity(Gravity.CENTER);
        importDirBtn.setPadding(u(20), u(18), u(20), u(18));
        importDirBtn.setBackground(rounded(Color.argb(235, 20, 32, 29), Color.argb(145, 186, 172, 134), 14));
        importDirBtn.setOnClickListener(v -> pickModFolder());
        LinearLayout.LayoutParams b2Lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        modActions.addView(importDirBtn, b2Lp);
        modsPage.addView(modActions, maLp);

        modsListCard = makeDarkCard(modsPage, "INSTALLED MODS");
        refreshModsPage();

        FrameLayout modsScreen = innerScreen(SCREEN_MODS, modsPage, screenH, "MODS");
        screenRoots[SCREEN_MODS] = modsScreen;
        place(root, modsScreen, 0, 0, screenW, screenH);

        footer = new FooterView();
        place(root, footer, contentX, u(1092), contentW, u(104));

        // Centered high-visibility status / error / progress card (tap to dismiss when idle)
        progressPanel = new LinearLayout(this);
        progressPanel.setVisibility(View.GONE);
        progressPanel.setOrientation(LinearLayout.VERTICAL);
        progressPanel.setPadding(u(36), u(26), u(36), u(26));
        progressPanel.setElevation(dp(14));
        progressPanel.setBackground(rounded(Color.argb(246, 12, 24, 24), GOLD, 18));
        progressPanel.setOnClickListener(v -> {
            if (importer == null) {
                ui.removeCallbacks(hideStatus);
                progressPanel.setVisibility(View.GONE);
            }
        });
        LinearLayout statusRow = new LinearLayout(this);
        statusRow.setOrientation(LinearLayout.HORIZONTAL);
        statusRow.setGravity(Gravity.CENTER_VERTICAL);
        status = uiText(28, CREAM);
        status.setTypeface(uiFont, Typeface.BOLD);
        status.setGravity(Gravity.CENTER);
        status.setMaxLines(4);
        status.setLineSpacing(0, 1.15f);
        status.setEllipsize(android.text.TextUtils.TruncateAt.END);
        statusRow.addView(status, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        cancelBtn = new Button(this);
        cancelBtn.setText(R.string.btn_cancel);
        cancelBtn.setTypeface(uiFont);
        cancelBtn.setAllCaps(true);
        cancelBtn.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        cancelBtn.setTextColor(Color.rgb(255, 220, 200));
        cancelBtn.setFocusable(false);
        cancelBtn.setBackground(rounded(Color.argb(230, 130, 38, 28), Color.argb(230, 235, 110, 90), 10));
        cancelBtn.setVisibility(View.GONE);
        cancelBtn.setOnClickListener(v -> { if (importer != null) importer.cancel(); });
        statusRow.addView(cancelBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, u(64)));
        progressPanel.addView(statusRow);
        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        bar.setProgressTintList(android.content.res.ColorStateList.valueOf(GOLD));
        bar.setProgressBackgroundTintList(android.content.res.ColorStateList.valueOf(Color.argb(90, 255, 255, 255)));
        bar.setVisibility(View.GONE);
        LinearLayout.LayoutParams barLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, u(16));
        barLp.topMargin = u(16);
        progressPanel.addView(bar, barLp);
        int ppW = Math.min(contentW, Math.round(screenW * 0.66f));
        FrameLayout.LayoutParams ppLp = new FrameLayout.LayoutParams(ppW, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        root.addView(progressPanel, ppLp);

        updateSettingButtons();
        updateJitCacheButton();
        showScreen(SCREEN_HOME);
        setContentView(root);
        refresh();
        if (getIntent().getBooleanExtra("autostart", false) && GameImporter.installed(gameDir(this))) {
            startGame();
        }
    }

    private static String cycleValue(String[] vals, String cur, int dir) {
        int idx = 0;
        for (int i = 0; i < vals.length; i++) if (vals[i].equals(cur)) idx = i;
        return vals[(idx + dir + vals.length) % vals.length];
    }

    private static int cycleValue(int[] vals, int cur, int dir) {
        int idx = 0;
        for (int i = 0; i < vals.length; i++) if (vals[i] == cur) idx = i;
        return vals[(idx + dir + vals.length) % vals.length];
    }

    /** Approved inner screen: Graphics gold heading image, or title image
     *  + localized heading for Controls/Options; scroll area inside the
     *  same frame, footer stays fixed below it. */
    private android.graphics.Bitmap loadTransparentLogo() {
        try {
            android.graphics.BitmapFactory.Options o = new android.graphics.BitmapFactory.Options();
            o.inPreferredConfig = android.graphics.Bitmap.Config.ARGB_8888;
            android.graphics.Bitmap src = android.graphics.BitmapFactory.decodeResource(getResources(), R.drawable.sekiro_logo, o);
            if (src == null) return null;
            int w = src.getWidth(), h = src.getHeight();
            int[] px = new int[w * h];
            src.getPixels(px, 0, w, 0, 0, w, h);
            int minX = w, minY = h, maxX = 0, maxY = 0;
            for (int y = 0; y < h; y++) {
                int row = y * w;
                for (int x = 0; x < w; x++) {
                    int c = px[row + x];
                    int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
                    int mx = Math.max(r, Math.max(g, b));
                    float a = (mx - 14f) / 76f;
                    if (a <= 0f) { px[row + x] = 0; continue; }
                    if (a > 1f) a = 1f;
                    float sa = Math.max(a, 0.12f);
                    int nr = Math.min(255, Math.round(r / sa));
                    int ng = Math.min(255, Math.round(g / sa));
                    int nb = Math.min(255, Math.round(b / sa));
                    int na = Math.round(a * 255f);
                    px[row + x] = (na << 24) | (nr << 16) | (ng << 8) | nb;
                    if (na > 8) {
                        if (x < minX) minX = x;
                        if (x > maxX) maxX = x;
                        if (y < minY) minY = y;
                        if (y > maxY) maxY = y;
                    }
                }
            }
            if (maxX <= minX || maxY <= minY) return null;
            int x0 = Math.max(0, minX - 4), y0 = Math.max(0, minY - 4);
            int cw = Math.min(w - x0, (maxX - x0) + 5);
            int ch = Math.min(h - y0, (maxY - y0) + 5);
            android.graphics.Bitmap out = android.graphics.Bitmap.createBitmap(cw, ch, android.graphics.Bitmap.Config.ARGB_8888);
            int[] cropped = new int[cw * ch];
            for (int y = 0; y < ch; y++) System.arraycopy(px, (y0 + y) * w + x0, cropped, y * cw, cw);
            out.setPixels(cropped, 0, cw, 0, 0, cw, ch);
            src.recycle();
            return out;
        } catch (Throwable t) {
            return null;
        }
    }

    private void addChipRow(LinearLayout page, String title, String[] labels, String[] values,
            java.util.function.Supplier<String> getter, java.util.function.Consumer<String> setter) {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.HORIZONTAL);
        card.setGravity(Gravity.CENTER_VERTICAL);
        card.setPadding(u(26), u(16), u(22), u(16));
        card.setBackground(rounded(Color.argb(210, 22, 24, 32), Color.argb(60, 225, 185, 110), 14));

        TextView lbl = uiText(30, CREAM);
        lbl.setText(title);
        card.addView(lbl, new LinearLayout.LayoutParams(u(420), ViewGroup.LayoutParams.WRAP_CONTENT));

        android.widget.HorizontalScrollView hsv = new android.widget.HorizontalScrollView(this);
        hsv.setHorizontalScrollBarEnabled(false);
        hsv.setFocusable(false);
        LinearLayout chips = new LinearLayout(this);
        chips.setOrientation(LinearLayout.HORIZONTAL);
        chips.setGravity(Gravity.CENTER_VERTICAL);
        Button[] btns = new Button[labels.length];
        for (int i = 0; i < labels.length; i++) {
            final String v = values[i];
            Button b = new Button(this);
            b.setText(labels[i]);
            b.setTypeface(uiFont);
            b.setAllCaps(false);
            b.setFocusable(false);
            b.setMinHeight(0);
            b.setMinimumHeight(0);
            b.setMinWidth(0);
            b.setMinimumWidth(0);
            b.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(26));
            b.setPadding(u(28), u(14), u(28), u(14));
            b.setOnClickListener(view -> setter.accept(v));
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            if (i > 0) blp.leftMargin = u(14);
            chips.addView(b, blp);
            btns[i] = b;
        }
        hsv.addView(chips);
        card.addView(hsv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.bottomMargin = u(14);
        page.addView(card, clp);

        chipRefreshes.add(() -> {
            String cur = getter.get();
            for (int i = 0; i < btns.length; i++) {
                boolean active = values[i].equals(cur);
                btns[i].setTextColor(active ? Color.rgb(255, 245, 225) : CREAM_DIM);
                btns[i].setBackground(rounded(
                        active ? Color.argb(240, 198, 84, 22) : Color.argb(190, 32, 35, 46),
                        active ? GOLD : Color.argb(70, 180, 175, 165), 10));
            }
        });
    }

    private void addTwoColGrid(LinearLayout page, int screen, RowButton[] items) {
        for (int i = 0; i < items.length; i += 2) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            RowButton left = items[i];
            RowButton right = (i + 1 < items.length) ? items[i + 1] : null;
            if (left != null) {
                registerRow(screen, left);
                LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(0, u(96), 1f);
                llp.rightMargin = u(10);
                row.addView(left, llp);
            }
            if (right != null) {
                registerRow(screen, right);
                LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(0, u(96), 1f);
                rlp.leftMargin = u(10);
                row.addView(right, rlp);
            } else {
                View spacer = new View(this);
                LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(0, u(96), 1f);
                slp.leftMargin = u(10);
                row.addView(spacer, slp);
            }
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.bottomMargin = u(14);
            page.addView(row, lp);
        }
    }

    private LinearLayout makeDarkCard(LinearLayout parent, String sectionTitle) {
        TextView hdr = uiText(22, Color.rgb(166, 179, 172));
        hdr.setText(sectionTitle);
        hdr.setLetterSpacing(0.12f);
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.leftMargin = u(10);
        hlp.bottomMargin = u(10);
        parent.addView(hdr, hlp);

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(rounded(Color.argb(232, 19, 29, 26), Color.argb(85, 76, 98, 88), 18));
        card.setPadding(u(8), u(6), u(8), u(6));
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.bottomMargin = u(14);
        parent.addView(card, clp);
        return card;
    }

    private void addSettingRow(LinearLayout card, String title, java.util.function.Supplier<String> valGetter,
            String desc, Runnable onClick) {
        if (card.getChildCount() > 0) {
            View div = new View(this);
            div.setBackgroundColor(Color.argb(55, 166, 179, 172));
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 1);
            dlp.leftMargin = u(20);
            dlp.rightMargin = u(20);
            card.addView(div, dlp);
        }
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(u(22), u(20), u(22), u(20));
        row.setOnClickListener(v -> onClick.run());

        LinearLayout texts = new LinearLayout(this);
        texts.setOrientation(LinearLayout.VERTICAL);
        TextView tvTitle = uiText(31, Color.rgb(242, 237, 226));
        tvTitle.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        tvTitle.setText(title);
        texts.addView(tvTitle);

        final TextView tvVal = uiText(25, Color.rgb(230, 198, 122));
        LinearLayout.LayoutParams vlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        vlp.topMargin = u(4);
        texts.addView(tvVal, vlp);

        if (desc != null && !desc.isEmpty()) {
            TextView tvDesc = uiText(21, Color.rgb(154, 169, 162));
            tvDesc.setText(desc);
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.topMargin = u(4);
            texts.addView(tvDesc, dlp);
        }
        row.addView(texts, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        TextView chev = uiText(32, Color.rgb(166, 179, 172));
        chev.setText(">");
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.leftMargin = u(16);
        row.addView(chev, clp);

        uiRowRefreshers.add(() -> tvVal.setText(valGetter.get()));
        card.addView(row, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
    }

    private void showRadioDialog(String title, String[] labels, String[] values, String currentVal,
            java.util.function.Consumer<String> onSelect) {
        final android.app.AlertDialog[] holder = new android.app.AlertDialog[1];
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(u(34), u(28), u(34), u(22));
        box.setBackground(rounded(Color.rgb(19, 30, 27), Color.argb(120, 230, 198, 122), 20));

        TextView tvH = uiText(34, Color.rgb(242, 237, 226));
        tvH.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        tvH.setText(title);
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.bottomMargin = u(18);
        box.addView(tvH, hlp);

        ScrollView sv = new ScrollView(this);
        LinearLayout list = new LinearLayout(this);
        list.setOrientation(LinearLayout.VERTICAL);
        for (int i = 0; i < labels.length; i++) {
            final String v = values[i];
            boolean sel = v.equals(currentVal);
            LinearLayout item = new LinearLayout(this);
            item.setOrientation(LinearLayout.HORIZONTAL);
            item.setGravity(Gravity.CENTER_VERTICAL);
            item.setPadding(u(16), u(18), u(16), u(18));
            item.setBackground(rounded(
                sel ? Color.argb(120, 42, 62, 54) : Color.TRANSPARENT,
                sel ? Color.argb(140, 230, 198, 122) : Color.TRANSPARENT, 12));

            TextView dot = uiText(30, sel ? Color.rgb(230, 198, 122) : Color.rgb(130, 145, 138));
            dot.setText(sel ? "(o)" : "( )");
            item.addView(dot);

            TextView tv = uiText(28, sel ? Color.rgb(248, 244, 234) : Color.rgb(206, 214, 210));
            tv.setText(labels[i]);
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            tlp.leftMargin = u(18);
            item.addView(tv, tlp);

            item.setOnClickListener(view -> {
                if (holder[0] != null) holder[0].dismiss();
                onSelect.accept(v);
            });
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            ilp.bottomMargin = u(6);
            list.addView(item, ilp);
        }
        sv.addView(list);
        LinearLayout.LayoutParams svLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        box.addView(sv, svLp);

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.setGravity(Gravity.END);
        Button cancel = new Button(this);
        cancel.setText("Cancel");
        cancel.setAllCaps(false);
        cancel.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(26));
        cancel.setTextColor(Color.rgb(230, 198, 122));
        cancel.setBackgroundColor(Color.TRANSPARENT);
        cancel.setOnClickListener(v -> { if (holder[0] != null) holder[0].dismiss(); });
        actions.addView(cancel);
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        alp.topMargin = u(12);
        box.addView(actions, alp);

        android.app.AlertDialog dlg = new android.app.AlertDialog.Builder(this).setView(box).create();
        holder[0] = dlg;
        if (dlg.getWindow() != null) dlg.getWindow().setBackgroundDrawableResource(android.R.color.transparent);
        dlg.show();
    }

    private void showModsDialog() {
        refreshModsPage();
        showScreen(SCREEN_MODS);
    }

    private void refreshModsPage() {
        if (modsListCard == null || modsStatusBanner == null) return;
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        java.util.List<ModManager.ModEntry> list = ModManager.list(this, p);
        int active = 0;
        for (ModManager.ModEntry m : list) if (m.enabled) active++;
        if (list.isEmpty()) {
            modsStatusBanner.setText("Mod Engine:  No mods installed  -  Top mod has highest priority");
        } else {
            modsStatusBanner.setText("Mod Engine:  " + active + " active / " + list.size()
                    + " installed  -  Top mod has highest priority");
        }

        modsListCard.removeAllViews();
        if (list.isEmpty()) {
            TextView empty = uiText(24, CREAM_DIM);
            empty.setText("No mods installed yet.\nTap '+ IMPORT ARCHIVE' (.zip, .rar, .7z) or '+ IMPORT MOD FOLDER' above.");
            empty.setGravity(Gravity.CENTER);
            empty.setPadding(u(24), u(34), u(24), u(34));
            modsListCard.addView(empty, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
            return;
        }

        for (int i = 0; i < list.size(); i++) {
            final ModManager.ModEntry m = list.get(i);
            final int idx = i;
            if (i > 0) {
                View div = new View(this);
                div.setBackgroundColor(Color.argb(55, 166, 179, 172));
                LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(1)));
                dlp.leftMargin = u(16);
                dlp.rightMargin = u(16);
                modsListCard.addView(div, dlp);
            }

            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(u(18), u(16), u(18), u(16));

            TextView rank = uiText(24, m.enabled ? Color.rgb(230, 198, 122) : Color.rgb(122, 130, 126));
            rank.setText("#" + (i + 1));
            rank.setTypeface(uiFont, Typeface.BOLD);
            LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(u(54), ViewGroup.LayoutParams.WRAP_CONTENT);
            row.addView(rank, rLp);

            LinearLayout info = new LinearLayout(this);
            info.setOrientation(LinearLayout.VERTICAL);
            TextView title = uiText(26, m.enabled ? CREAM : Color.rgb(142, 148, 144));
            title.setText(m.name);
            title.setTypeface(uiFont, Typeface.BOLD);
            title.setSingleLine(true);
            title.setEllipsize(android.text.TextUtils.TruncateAt.END);
            info.addView(title);

            TextView sub = uiText(20, m.enabled ? Color.rgb(154, 214, 166) : Color.rgb(138, 144, 140));
            sub.setText(m.fileCount + (m.fileCount == 1 ? " file  -  " : " files  -  ")
                    + (m.enabled ? "Active" : "Disabled"));
            LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            subLp.topMargin = u(4);
            info.addView(sub, subLp);

            LinearLayout.LayoutParams infoLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            infoLp.rightMargin = u(14);
            row.addView(info, infoLp);

            // 1-tap ON/OFF toggle pill
            TextView toggleBtn = uiText(21, m.enabled ? Color.rgb(206, 250, 218) : Color.rgb(172, 178, 174));
            toggleBtn.setText(m.enabled ? "ON" : "OFF");
            toggleBtn.setTypeface(uiFont, Typeface.BOLD);
            toggleBtn.setGravity(Gravity.CENTER);
            toggleBtn.setPadding(u(20), u(10), u(20), u(10));
            toggleBtn.setBackground(m.enabled
                    ? rounded(Color.argb(230, 26, 76, 48), Color.argb(210, 114, 212, 146), 10)
                    : rounded(Color.argb(220, 32, 38, 36), Color.argb(130, 130, 140, 136), 10));
            toggleBtn.setOnClickListener(v -> {
                ModManager.setEnabled(p, m.id, !m.enabled);
                updateModsButton();
            });
            LinearLayout.LayoutParams tLp = new LinearLayout.LayoutParams(u(88), ViewGroup.LayoutParams.WRAP_CONTENT);
            tLp.rightMargin = u(10);
            row.addView(toggleBtn, tLp);

            // Priority UP button
            boolean canUp = idx > 0;
            TextView upBtn = uiText(21, canUp ? CREAM : Color.rgb(92, 98, 95));
            upBtn.setText("^");
            upBtn.setTypeface(uiFont, Typeface.BOLD);
            upBtn.setGravity(Gravity.CENTER);
            upBtn.setPadding(u(14), u(10), u(14), u(10));
            upBtn.setBackground(rounded(
                    canUp ? Color.argb(220, 26, 38, 34) : Color.argb(140, 22, 28, 26),
                    canUp ? Color.argb(140, 180, 166, 126) : Color.argb(60, 100, 108, 104), 10));
            if (canUp) {
                upBtn.setOnClickListener(v -> {
                    ModManager.move(this, p, m.id, -1);
                    refreshModsPage();
                });
            }
            LinearLayout.LayoutParams uLp = new LinearLayout.LayoutParams(u(58), ViewGroup.LayoutParams.WRAP_CONTENT);
            uLp.rightMargin = u(8);
            row.addView(upBtn, uLp);

            // Priority DOWN button
            boolean canDown = idx < list.size() - 1;
            TextView dnBtn = uiText(21, canDown ? CREAM : Color.rgb(92, 98, 95));
            dnBtn.setText("v");
            dnBtn.setTypeface(uiFont, Typeface.BOLD);
            dnBtn.setGravity(Gravity.CENTER);
            dnBtn.setPadding(u(14), u(10), u(14), u(10));
            dnBtn.setBackground(rounded(
                    canDown ? Color.argb(220, 26, 38, 34) : Color.argb(140, 22, 28, 26),
                    canDown ? Color.argb(140, 180, 166, 126) : Color.argb(60, 100, 108, 104), 10));
            if (canDown) {
                dnBtn.setOnClickListener(v -> {
                    ModManager.move(this, p, m.id, 1);
                    refreshModsPage();
                });
            }
            LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(u(58), ViewGroup.LayoutParams.WRAP_CONTENT);
            dLp.rightMargin = u(10);
            row.addView(dnBtn, dLp);

            // Delete button with clean confirmation
            TextView delBtn = uiText(21, Color.rgb(255, 198, 192));
            delBtn.setText("X");
            delBtn.setTypeface(uiFont, Typeface.BOLD);
            delBtn.setGravity(Gravity.CENTER);
            delBtn.setPadding(u(14), u(10), u(14), u(10));
            delBtn.setBackground(rounded(Color.argb(225, 76, 26, 22), Color.argb(190, 220, 96, 86), 10));
            delBtn.setOnClickListener(v -> showRadioDialog(
                    "Delete mod: " + m.name + "?",
                    new String[]{"Delete permanently", "Keep mod"},
                    new String[]{"yes", "no"},
                    "",
                    choice -> {
                        if ("yes".equals(choice)) {
                            ModManager.remove(this, p, m.id);
                            updateModsButton();
                            showStatus("Deleted mod: " + m.name);
                        }
                    }));
            row.addView(delBtn, new LinearLayout.LayoutParams(u(58), ViewGroup.LayoutParams.WRAP_CONTENT));

            modsListCard.addView(row, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
    }

    private void pickMod() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, PICK_MOD);
    }

    private void pickModFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(i, PICK_MOD_FOLDER);
    }

    private void showModVariantPicker(final ModManager.ArchiveInspection insp) {
        java.util.List<String> labels = new java.util.ArrayList<>();
        java.util.List<String> vals = new java.util.ArrayList<>();
        for (int i = 0; i < insp.variants.size(); i++) {
            ModManager.VariantOption v = insp.variants.get(i);
            labels.add(v.label + " (" + v.fileCount + " files)");
            vals.add("v:" + i);
        }
        labels.add("Cancel");
        vals.add("__cancel__");
        showRadioDialog("Choose skin / variant from " + insp.displayName,
            labels.toArray(new String[0]), vals.toArray(new String[0]), "",
            sel -> {
                if (sel == null || !sel.startsWith("v:")) {
                    insp.cleanup();
                    return;
                }
                int idx = Integer.parseInt(sel.substring(2));
                final ModManager.VariantOption chosen = insp.variants.get(idx);
                showStatus("Extracting " + chosen.label + "...");
                new Thread(() -> {
                    try {
                        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
                        ModManager.ModEntry m = ModManager.importInspectedArchive(
                                this, p, insp, chosen.prefix, chosen.label);
                        ui.post(() -> {
                            updateModsButton();
                            showStatus("Mod imported: " + m.name + " (" + m.fileCount + " files)");
                        });
                    } catch (Exception e) {
                        ui.post(() -> showStatus("Mod import failed: " + e.getMessage()));
                    } finally {
                        insp.cleanup();
                    }
                }, "mod-variant-import").start();
            });
    }

    private void showDriverDialog() {
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        java.util.List<VulkanDriverManager.CustomDriver> list = VulkanDriverManager.list(this);
        java.util.List<String> labels = new java.util.ArrayList<>();
        java.util.List<String> vals = new java.util.ArrayList<>();
        labels.add("Auto (recommended)"); vals.add("auto");
        labels.add("System (phone Vulkan driver)"); vals.add("system");
        for (VulkanDriverManager.CustomDriver d : list) {
            labels.add(d.name);
            vals.add("custom:" + d.id);
        }
        labels.add("+ Install custom driver (.zip)..."); vals.add("__install__");
        VulkanDriverManager.CustomDriver sel = VulkanDriverManager.findSelected(this, p);
        if (sel != null) {
            labels.add("- Remove selected (" + sel.name + ")"); vals.add("__remove__");
        }
        String cur = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
        showRadioDialog("GPU driver (applies on next launch)",
            labels.toArray(new String[0]), vals.toArray(new String[0]), cur,
            val -> {
                if ("__install__".equals(val)) {
                    pickDriver();
                } else if ("__remove__".equals(val)) {
                    VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
                    if (cd != null) {
                        VulkanDriverManager.remove(this, cd.id);
                        p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, "auto").apply();
                        updateSettingButtons();
                        refreshUiRows();
                    }
                } else {
                    p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, val).apply();
                    updateSettingButtons();
                    refreshUiRows();
                }
            });
    }

    private void showCustomGraphicsDialog(Runnable onSaved) {
        final String[] names = {
            "Texture filtering",
            "Anti-aliasing",
            "Ambient occlusion (SSAO)",
            "Lens effects (DoF)",
            "Motion blur",
            "Shadows (Sun + Above + Light)",
            "Dynamic lights",
            "Map effects",
            "Far detail (50m cutoff when OFF)",
            "Reflections (SSR + Env + Wet)",
            "Water ripples + physics",
            "Skin / Shaders",
            "Light scatter (Volumetric)"
        };
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        final int[] vals = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0};
        String saved = p.getString(PREF_CUSTOM_GFX, "");
        if (saved != null && !saved.isEmpty()) {
            String[] parts = saved.split(",");
            for (int i = 0; i < Math.min(13, parts.length); i++) {
                try {
                    int v = Integer.parseInt(parts[i].trim());
                    vals[i] = (v > 0) ? 1 : 0;
                } catch (Exception ignored) {}
            }
        }

        final android.app.AlertDialog[] holder = new android.app.AlertDialog[1];
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(u(34), u(24), u(34), u(18));
        box.setBackground(rounded(Color.rgb(19, 30, 27), Color.argb(120, 230, 198, 122), 20));

        TextView tvH = uiText(32, Color.rgb(242, 237, 226));
        tvH.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        tvH.setText("Engine graphics (ON / OFF)");
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.bottomMargin = u(12);
        box.addView(tvH, hlp);

        ScrollView sv = new ScrollView(this);
        LinearLayout list = new LinearLayout(this);
        list.setOrientation(LinearLayout.VERTICAL);
        final Button[] btns = new Button[names.length];

        final Runnable styleBtn = () -> {
            for (int k = 0; k < names.length; k++) {
                Button b = btns[k];
                if (b == null) continue;
                boolean isOn = vals[k] != 0;
                b.setText(names[k] + ": " + (isOn ? "ON" : "OFF"));
                b.setTextColor(isOn ? Color.rgb(24, 18, 8) : Color.rgb(190, 196, 204));
                b.setBackground(rounded(
                        isOn ? Color.rgb(230, 198, 122) : Color.argb(220, 28, 36, 34),
                        isOn ? Color.rgb(255, 226, 148) : Color.argb(110, 120, 134, 130), 10));
            }
        };

        for (int i = 0; i < names.length; i++) {
            final int idx = i;
            Button rowBtn = new Button(this);
            rowBtn.setAllCaps(false);
            rowBtn.setTypeface(uiFont, android.graphics.Typeface.BOLD);
            rowBtn.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(23));
            rowBtn.setPadding(u(18), u(10), u(18), u(10));
            rowBtn.setMinHeight(0);
            rowBtn.setMinimumHeight(0);
            rowBtn.setOnClickListener(v -> {
                vals[idx] = (vals[idx] == 0) ? 1 : 0;
                styleBtn.run();
            });
            btns[idx] = rowBtn;
            LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, u(64));
            blp.bottomMargin = u(10);
            list.addView(rowBtn, blp);
        }
        styleBtn.run();
        sv.addView(list);
        LinearLayout.LayoutParams svLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, u(620));
        box.addView(sv, svLp);

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        actions.setGravity(Gravity.END);

        Button allOff = new Button(this);
        allOff.setText("All OFF");
        allOff.setAllCaps(false);
        allOff.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        allOff.setTextColor(Color.rgb(230, 198, 122));
        allOff.setBackgroundColor(Color.TRANSPARENT);
        allOff.setOnClickListener(v -> {
            for (int i = 0; i < 13; i++) vals[i] = 0;
            styleBtn.run();
        });

        Button allOn = new Button(this);
        allOn.setText("All ON");
        allOn.setAllCaps(false);
        allOn.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        allOn.setTextColor(Color.rgb(166, 179, 172));
        allOn.setBackgroundColor(Color.TRANSPARENT);
        allOn.setOnClickListener(v -> {
            for (int i = 0; i < 13; i++) vals[i] = 1;
            styleBtn.run();
        });

        Button cancel = new Button(this);
        cancel.setText("Cancel");
        cancel.setAllCaps(false);
        cancel.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
        cancel.setTextColor(Color.rgb(166, 179, 172));
        cancel.setBackgroundColor(Color.TRANSPARENT);
        cancel.setOnClickListener(v -> { if (holder[0] != null) holder[0].dismiss(); });

        Button ok = new Button(this);
        ok.setText("OK");
        ok.setAllCaps(true);
        ok.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        ok.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(26));
        ok.setTextColor(Color.rgb(230, 198, 122));
        ok.setBackgroundColor(Color.TRANSPARENT);
        ok.setOnClickListener(v -> {
            StringBuilder sbStr = new StringBuilder();
            for (int i = 0; i < 13; i++) {
                if (i > 0) sbStr.append(',');
                sbStr.append(vals[i]);
            }
            p.edit().putString(PREF_CUSTOM_GFX, sbStr.toString()).putString(PREF_PRESET, "custom").apply();
            if (holder[0] != null) holder[0].dismiss();
            if (onSaved != null) onSaved.run();
        });
        actions.addView(allOff);
        actions.addView(allOn);
        actions.addView(cancel);
        actions.addView(ok);
        LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        alp.topMargin = u(10);
        box.addView(actions, alp);

        android.app.AlertDialog dlg = new android.app.AlertDialog.Builder(this).setView(box).create();
        holder[0] = dlg;
        if (dlg.getWindow() != null) dlg.getWindow().setBackgroundDrawableResource(android.R.color.transparent);
        dlg.show();
    }

    private FrameLayout innerScreen(int screen, LinearLayout page, int screenH, String titleText) {
        FrameLayout f = new FrameLayout(this);
        Button backPill = new Button(this);
        backPill.setText("<- BACK");
        backPill.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        backPill.setAllCaps(true);
        backPill.setFocusable(false);
        backPill.setMinHeight(0);
        backPill.setMinimumHeight(0);
        backPill.setMinWidth(0);
        backPill.setMinimumWidth(0);
        backPill.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(22));
        backPill.setPadding(u(22), u(12), u(22), u(12));
        backPill.setTextColor(Color.rgb(245, 240, 232));
        backPill.setBackground(rounded(Color.argb(215, 32, 34, 46), Color.argb(120, 212, 162, 74), 10));
        backPill.setOnClickListener(v -> showScreen(SCREEN_HOME));
        place(f, backPill, contentX, u(50), u(156), u(68));

        TextView h = uiText(46, GOLD);
        h.setText(titleText);
        h.setLetterSpacing(0.08f);
        h.setShadowLayer(u(6), 0, u(3), Color.argb(200, 30, 16, 0));
        place(f, h, contentX + u(176), u(48), u(540), u(78));

        LinearLayout tabs = new LinearLayout(this);
        tabs.setOrientation(LinearLayout.HORIZONTAL);
        tabs.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        String[] tabNames = {"PERFORMANCE", "CONTROLS", "STORAGE"};
        int[] tabScreens = {SCREEN_GRAPHICS, SCREEN_CONTROLS, SCREEN_OPTIONS};
        for (int i = 0; i < tabNames.length; i++) {
            final int target = tabScreens[i];
            boolean cur = (target == screen);
            Button tb = new Button(this);
            tb.setText(tabNames[i]);
            tb.setTypeface(uiFont, cur ? android.graphics.Typeface.BOLD : android.graphics.Typeface.NORMAL);
            tb.setAllCaps(true);
            tb.setFocusable(false);
            tb.setMinHeight(0);
            tb.setMinimumHeight(0);
            tb.setMinWidth(0);
            tb.setMinimumWidth(0);
            tb.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(24));
            tb.setPadding(u(28), u(14), u(28), u(14));
            tb.setTextColor(cur ? Color.rgb(230, 198, 122) : Color.rgb(166, 179, 172));
            tb.setBackground(rounded(
                    cur ? Color.argb(235, 26, 40, 36) : Color.argb(170, 14, 22, 20),
                    cur ? Color.rgb(230, 198, 122) : Color.argb(55, 166, 179, 172), 12));
            tb.setOnClickListener(v -> showScreen(target));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            if (i > 0) tlp.leftMargin = u(14);
            tabs.addView(tb, tlp);
        }
        Button playFab = new Button(this);
        playFab.setText("PLAY");
        playFab.setTypeface(uiFont, android.graphics.Typeface.BOLD);
        playFab.setAllCaps(true);
        playFab.setFocusable(false);
        playFab.setMinHeight(0);
        playFab.setMinimumHeight(0);
        playFab.setMinWidth(0);
        playFab.setMinimumWidth(0);
        playFab.setTextSize(TypedValue.COMPLEX_UNIT_PX, u(25));
        playFab.setPadding(u(32), u(14), u(32), u(14));
        playFab.setTextColor(Color.rgb(15, 22, 19));
        playFab.setBackground(rounded(Color.rgb(230, 198, 122), Color.rgb(245, 222, 162), 28));
        playFab.setOnClickListener(v -> {
            if (importer != null) return;
            if (GameImporter.installed(gameDir(this))) startGame();
            else {
                showScreen(SCREEN_OPTIONS);
                showStatus(R.string.launcher_import_first);
            }
        });
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.leftMargin = u(22);
        tabs.addView(playFab, plp);
        place(f, tabs, contentX + u(440), u(44), contentW - u(440), u(82));

        int scrollTop = u(150);
        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(false);
        sv.setVerticalScrollBarEnabled(true);
        sv.setScrollbarFadingEnabled(false);
        sv.setFocusable(false);
        page.setPadding(0, 0, u(10), u(18));
        sv.addView(page, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        screenScrolls[screen] = sv;
        place(f, sv, contentX, scrollTop, contentW, Math.max(u(400), screenH - scrollTop - u(18)));
        f.setVisibility(View.GONE);
        return f;
    }

    @Override protected void onResume() {
        super.onResume();
        updateJitCacheButton();
        updateSettingButtons();
        if (play != null && importer == null) refresh();
    }

    @Override protected void onDestroy() {
        if (inputManager != null) inputManager.unregisterInputDeviceListener(gamepadListener);
        super.onDestroy();
    }

    /** Transient message in the panel under the title (import progress,
     *  log/driver results). Game location is NOT shown there anymore;
     *  it lives in Choose Game (locationView). Auto-hides when idle. */
    private void showStatus(CharSequence msg) {
        if (status == null) return;
        status.setText(msg);
        if (progressPanel != null) {
            String low = msg != null ? msg.toString().toLowerCase(Locale.ROOT) : "";
            boolean isErr = low.contains("fail") || low.contains("error") || low.contains("cannot") || low.contains("not supported");
            if (isErr) {
                progressPanel.setBackground(rounded(Color.argb(248, 38, 14, 14), Color.rgb(235, 102, 92), 18));
            } else {
                progressPanel.setBackground(rounded(Color.argb(246, 12, 24, 24), GOLD, 18));
            }
            progressPanel.setVisibility(View.VISIBLE);
            progressPanel.bringToFront();
        }
        ui.removeCallbacks(hideStatus);
        if (importer == null) ui.postDelayed(hideStatus, 4500);
    }
    private void showStatus(int res) { showStatus(getString(res)); }
    private final Runnable hideStatus = () -> {
        if (importer == null && progressPanel != null) progressPanel.setVisibility(View.GONE);
    };

    private void updateStartRow() {
        if (play != null) {
            play.setRow(getString(R.string.launcher_start).toUpperCase(Locale.getDefault()), null,
                    getString(gameReady ? R.string.ready_to_launch : R.string.not_ready));
        }
    }

    private void refresh() {
        migrateLegacySaves();
        File target = bestImportDir(this);
        String targetKind = getString(isSdCard(this, target) ? R.string.status_source_sdcard : R.string.status_source_internal);
        File obb = getObbDir();
        helpView.setText(getString(R.string.help_text,
                targetKind,
                GameImporter.freeBytes(target) / 1e9,
                target.getAbsolutePath(),
                obb != null ? obb.getAbsolutePath() : "Android/obb/com.sottr.android",
                saveDir(this).getAbsolutePath(),
                userDir(this).getAbsolutePath()));

        File found = gameDir(this);
        boolean ok = GameImporter.installed(found);
        List<File> packSearch = new ArrayList<>(allObbDirs(this));
        packSearch.add(GameImporter.HUB_FALLBACK);
        File pack = ok ? null : GameImporter.findPack(packSearch);
        if (pack != null && importer == null) { unpack(pack, pack::delete); return; }
        gameReady = ok;
        updateStartRow();
        if (ok) {
            String src;
            if (isSdCard(this, found)) src = getString(R.string.status_source_sdcard);
            else if (obb != null && found.getAbsolutePath().startsWith(obb.getAbsolutePath())) src = getString(R.string.status_source_hub);
            else src = getString(R.string.status_source_internal);
            locationView.setText(getString(R.string.status_data_found, src, found.getAbsolutePath()));
        } else {
            locationView.setText(R.string.status_no_data);
        }
        if (importer == null && progressPanel != null) progressPanel.setVisibility(View.GONE);
    }

    private void setBusy(boolean busy) {
        gameReady = !busy && GameImporter.installed(gameDir(this));
        updateStartRow();
        importBtn.setEnabled(!busy);
        packBtn.setEnabled(!busy);
        validateSelection(currentScreen);
        if (progressPanel != null) progressPanel.setVisibility(busy ? View.VISIBLE : View.GONE);
        cancelBtn.setVisibility(busy ? View.VISIBLE : View.GONE);
        bar.setVisibility(busy ? View.VISIBLE : View.GONE);
    }

    private void unpack(File pack, java.util.function.BooleanSupplier afterwards) {
        setBusy(true);
        File dest = bestImportDir(this);
        importer = new GameImporter(this, dest, (file, done, total, bps) -> ui.post(() -> {
            bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
            String rate = bps > 0 ? String.format(Locale.ROOT, " (%.0f MB/s)", bps / 1e6) : "";
            showStatus(getString(R.string.progress_extracting, file, done / 1e9, total / 1e9, rate));
        }));
        final GameImporter imp = importer;
        final android.os.ParcelFileDescriptor pfd = packFd;
        new Thread(() -> {
            GameImporter.Result r;
            if (pfd != null) {
                try (java.io.FileInputStream fis = new java.io.FileInputStream(pfd.getFileDescriptor())) {
                    r = imp.extractPack(fis.getChannel(), afterwards);
                } catch (Exception e) {
                    r = new GameImporter.Result(false, getString(R.string.imp_extract_failed, String.valueOf(e.getMessage())));
                }
            } else {
                r = imp.extractPack(pack, afterwards);
            }
            final GameImporter.Result res = r;
            ui.post(() -> {
                importer = null;
                if (packFd != null) { try { packFd.close(); } catch (Exception ignored) { } packFd = null; }
                setBusy(false);
                refresh();
                boolean ok = GameImporter.installed(gameDir(this));
                gameReady = ok;
                updateStartRow();
                showStatus(ok ? getString(R.string.status_ready_to_play, res.message) : res.message);
            });
        }, "unpack").start();
    }

    private void startGame() {
        migrateSavesToPrivate(this); // waits for the refresh() worker if running
        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
        Intent i = new Intent(this, SottrActivity.class);
        i.putExtra("game_dir", gameDir(this).getAbsolutePath());
        i.putExtra("user_dir", userDir(this).getAbsolutePath());
        i.putExtra("save_dir", saveDir(this).getAbsolutePath());
        i.putExtra("res_mode", currentResMode(p));
        i.putExtra("gfx_preset", p.getString(PREF_PRESET, defaultPreset()));
        i.putExtra("fps_cap", fpsCap(p));
        i.putExtra("perf_async", perfPref(p, PREF_PERF_ASYNC));
        i.putExtra("perf_affinity", perfPref(p, PREF_PERF_AFFINITY));
        i.putExtra("perf_latency", perfPref(p, PREF_PERF_LATENCY));
        i.putExtra("perf_cache", perfPref(p, PREF_PERF_CACHE));
        i.putExtra("gfx_scale", p.getInt(PREF_GFX_SCALE, 100));
        i.putExtra("gfx_tex_low", gfxPref(p, PREF_GFX_TEX_LOW));
        i.putExtra("gfx_shadow_low", gfxPref(p, PREF_GFX_SHADOW_LOW));
        i.putExtra("gfx_contact_off", gfxPref(p, PREF_GFX_CONTACT_OFF));
        i.putExtra("gfx_ao_off", gfxPref(p, PREF_GFX_AO_OFF));
        i.putExtra("gfx_aniso_tri", gfxPref(p, PREF_GFX_ANISO_TRI));
        i.putExtra("gfx_cas", gfxPref(p, PREF_GFX_CAS));
        i.putExtra("gfx_vol_off", gfxPref(p, PREF_GFX_VOL_OFF));
        i.putExtra("gfx_tess_off", gfxPref(p, PREF_GFX_TESS_OFF));
        i.putExtra("gfx_ssr_off", gfxPref(p, PREF_GFX_SSR_OFF));
        i.putExtra("gfx_lod_low", gfxPref(p, PREF_GFX_LOD_LOW));
        i.putExtra("aa_mode", aaMode(p));
        i.putExtra("motion_blur", p.getBoolean(PREF_MOTION_BLUR, false));
        i.putExtra("depth_of_field", p.getBoolean(PREF_DOF, false));
        i.putExtra("winfg_x2", p.getBoolean(PREF_WINFG, false));
        i.putExtra("upscale_mode", upscaleMode(p));
        i.putExtra("upscale_sharpen", sharpenMode(p));
        i.putExtra("upscale_out", upscaleOutMode(p));
        i.putExtra("opt_gfx", optGfxEnabled(p));
        i.putExtra("game_lang", gameLang(p));
        i.putExtra(PREF_TOUCH_LAYOUT, touchLayout(p));
        i.putExtra("pad_popup", p.getBoolean(PREF_PAD_POPUP, true));
        i.putExtra("hud_on", p.getBoolean(PREF_HUD, true));
        // dxvk-only-v2: exactly "custom" here (with dir/lib) only for a
        // resolved import; this chooses the Vulkan driver only, the
        // backend is DXVK 2.7.1 either way. A stale "custom:<deleted>"
        // pref is normalised to Auto (what the driver row already
        // shows) instead of reaching native code.
        VulkanDriverManager.CustomDriver cd = VulkanDriverManager.findSelected(this, p);
        if (cd != null) {
            i.putExtra("vk_driver", "custom");
            i.putExtra("vk_dir", cd.dirPath);
            i.putExtra("vk_lib", cd.libName);
            i.putExtra("vk_name", cd.name);
        } else {
            String mode = p.getString(VulkanDriverManager.PREF_DRIVER_MODE, "auto");
            if (mode.startsWith("custom:")) {
                mode = "auto";
                p.edit().putString(VulkanDriverManager.PREF_DRIVER_MODE, mode).apply();
            }
            i.putExtra("vk_driver", mode);
        }
        startActivity(i);
    }

    private void pickPack() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[] { "application/zip", "application/x-zip-compressed", "application/octet-stream" });
        startActivityForResult(i, PICK_PACK);
    }

    private void pickDriver() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, PICK_DRIVER);
    }


    /** sottr-native-touch-v1 editor: edits the SELECTED layout in the
     *  same shell (localized GAME / AIM / WEAPON / NAV tabs, opacity
     *  slider, Reset / Cancel / Save, predictive Back, gamepad B).
     *  Native tabs mirror the real dynamic states and -/+ is the
     *  global control size; Classic tabs filter Layout A and -/+
     *  resizes the selected control, exactly as before. One shared
     *  saved position per control either way, Reset resets only this
     *  working copy, Save is the only writer, and Cancel / Back
     *  discard without touching the saved layout. The editor view is
     *  forced visible by setEditMode, so a connected gamepad never
     *  hides it, and it publishes no native input. */
    private void openPadEditor() {
        if (padEditorRoot != null) return;
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.argb(255, 8, 18, 12));
        final boolean nativeLayout = !TOUCH_LAYOUT_CLASSIC.equals(
                touchLayout(getSharedPreferences(PREFS, MODE_PRIVATE)));
        final NativePadView nativeEditor = nativeLayout ? new NativePadView(this) : null;
        final PadView classicEditor = nativeLayout ? null : new PadView(this, 1f);
        if (nativeEditor != null) nativeEditor.setEditMode(true);
        if (classicEditor != null) classicEditor.setEditMode(true);
        View editorView = nativeLayout ? nativeEditor : classicEditor;
        root.addView(editorView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(6), dp(2), dp(6), dp(2));
        bar.setBackgroundColor(Color.argb(220, 10, 24, 16));
        // State tabs, in EDIT_* order (identical in both layouts).
        int[] tabLabels = {R.string.pad_editor_tab_game, R.string.pad_editor_tab_aim,
                R.string.pad_editor_tab_weapon, R.string.pad_editor_tab_nav};
        Button[] tabs = new Button[tabLabels.length];
        for (int i = 0; i < tabs.length; i++) {
            final int tab = i;
            Button b = padEditorButton(getString(tabLabels[i]));
            stylePadEditorTab(b, i == PadView.EDIT_GAME);
            b.setOnClickListener(v -> {
                if (nativeEditor != null) nativeEditor.setEditTab(tab);
                if (classicEditor != null) classicEditor.setEditTab(tab);
                for (int j = 0; j < tabs.length; j++) stylePadEditorTab(tabs[j], j == tab);
            });
            tabs[i] = b;
            bar.addView(b);
        }
        android.widget.SeekBar opacity = new android.widget.SeekBar(this);
        opacity.setMax(80); // 20..100%
        opacity.setProgress(Math.round((nativeEditor != null
                ? nativeEditor.getOpacity() : classicEditor.getOpacity()) * 100) - 20);
        opacity.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar sb, int v, boolean u) {
                if (nativeEditor != null) nativeEditor.setOpacity((v + 20) / 100f);
                if (classicEditor != null) classicEditor.setOpacity((v + 20) / 100f);
            }
            @Override public void onStartTrackingTouch(android.widget.SeekBar sb) { }
            @Override public void onStopTrackingTouch(android.widget.SeekBar sb) { }
        });
        // The slider takes whatever width the buttons leave, so the
        // bar fits the phone in English and in German alike.
        bar.addView(opacity, new LinearLayout.LayoutParams(0, dp(36), 1f));
        // Native -/+ = global size; Classic -/+ = selected control.
        Button smaller = padEditorButton("−");
        smaller.setOnClickListener(v -> {
            if (nativeEditor != null) nativeEditor.adjustScale(0.9f);
            if (classicEditor != null) classicEditor.adjustSelectedSize(0.9f);
        });
        bar.addView(smaller);
        Button bigger = padEditorButton("+");
        bigger.setOnClickListener(v -> {
            if (nativeEditor != null) nativeEditor.adjustScale(1.1f);
            if (classicEditor != null) classicEditor.adjustSelectedSize(1.1f);
        });
        bar.addView(bigger);
        Button reset = padEditorButton(getString(R.string.btn_pad_editor_reset));
        reset.setOnClickListener(v -> {
            if (nativeEditor != null) nativeEditor.resetCustom();
            if (classicEditor != null) classicEditor.resetCustom();
            opacity.setProgress(80);
        });
        bar.addView(reset);
        Button cancel = padEditorButton("\u2190 " + getString(R.string.btn_pad_editor_cancel));
        bar.addView(cancel);
        Button done = padEditorButton(getString(R.string.btn_pad_editor_done));
        bar.addView(done);
        // Hint under the bar, touch-transparent so controls under it
        // still drag. The bar itself is one 40dp row at the very top
        // (bottom 42dp): the default top controls of both layouts
        // start well below it, so it never covers them.
        TextView hint = new TextView(this);
        hint.setText(nativeLayout ? R.string.pad_editor_title_native : R.string.pad_editor_title);
        hint.setTypeface(uiFont);
        hint.setTextColor(CREAM_DIM);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10);
        hint.setSingleLine(true);
        hint.setClickable(false);
        hint.setFocusable(false);
        FrameLayout.LayoutParams hintLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        hintLp.topMargin = dp(43);
        root.addView(hint, hintLp);
        int barWidth = Math.min(dp(700), getResources().getDisplayMetrics().widthPixels - dp(12));
        FrameLayout.LayoutParams barLp = new FrameLayout.LayoutParams(
                barWidth, ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        barLp.topMargin = dp(2);
        root.addView(bar, barLp);
        ViewGroup content = findViewById(android.R.id.content);
        content.addView(root, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        padEditorRoot = root;
        // The launcher predictive-Back callback closes the editor first.
        cancel.setOnClickListener(v -> closePadEditor());
        done.setOnClickListener(v -> {
            if (nativeEditor != null) nativeEditor.saveCustom();
            if (classicEditor != null) classicEditor.saveCustom();
            closePadEditor();
            showStatus(R.string.pad_editor_saved);
        });
    }

    private Button padEditorButton(CharSequence text) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setSingleLine(true);
        b.setMinWidth(0); b.setMinimumWidth(0);
        b.setMinHeight(0); b.setMinimumHeight(0);
        b.setPadding(dp(6), 0, dp(6), 0);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        b.setTypeface(uiFont);
        b.setTextColor(CREAM);
        b.setBackground(rounded(Color.argb(165, 16, 18, 14), Color.argb(120, 232, 178, 84), 8));
        b.setStateListAnimator(null);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, dp(36));
        lp.setMargins(dp(1), 0, dp(1), 0);
        b.setLayoutParams(lp);
        return b;
    }

    private void stylePadEditorTab(Button b, boolean selected) {
        b.setTextColor(selected ? GOLD : CREAM_DIM);
        b.setBackground(selected
                ? rounded(Color.argb(140, 70, 52, 24), Color.argb(235, 232, 178, 84), 8)
                : rounded(Color.argb(165, 16, 18, 14), Color.argb(120, 232, 178, 84), 8));
    }

    /** Close the editor without writing anything (Save writes first). */
    private void closePadEditor() {
        if (padEditorRoot == null) return;
        ViewGroup content = findViewById(android.R.id.content);
        if (content != null) content.removeView(padEditorRoot);
        padEditorRoot = null;
    }

    // ---- Launcher gamepad navigation (pad-nav=1) ----
    // Any physical Bluetooth/USB pad: D-pad keys + hat, left stick, A
    // confirm, B back, left/right change the focused value, LB/RB switch
    // Graphics/Controls/Options. Own focus model (rows are not Android-
    // focusable), one step per direction with hat/key de-duplication and
    // held-direction repeat, scroll follows, touch syncs the same focus.
    // The editor keeps its own B and swallows launcher navigation; file
    // pickers and the game are other activities, so nothing leaks there.
    // uinput-xiaomi is not filtered here and in-game rules are untouched.
    private int lastNavDir;
    private long lastNavAt;
    private int motionDir;
    private final Runnable motionRepeat = new Runnable() {
        @Override public void run() {
            if (motionDir == 0 || padEditorRoot != null) return;
            stepDirection(motionDir, android.os.SystemClock.uptimeMillis(), true);
            ui.postDelayed(this, 150);
        }
    };

    /** dir: 1 up, 2 down, 3 left, 4 right. Returns false when a duplicate
     *  hat+key report of the same physical press is suppressed. */
    private boolean stepDirection(int dir, long now, boolean repeat) {
        if (!repeat && dir == lastNavDir && now - lastNavAt < 110) return false;
        if (repeat && now - lastNavAt < 120) return false;
        lastNavDir = dir;
        lastNavAt = now;
        if (dir == 1) moveSelection(-1);
        else if (dir == 2) moveSelection(1);
        else {
            RowButton r = selectedRow();
            if (r != null && r.adjuster != null) r.adjuster.accept(dir == 3 ? -1 : 1);
        }
        return true;
    }

    private static boolean isNavKey(int code) {
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_UP: case KeyEvent.KEYCODE_DPAD_DOWN:
            case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_DPAD_RIGHT:
            case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_BUTTON_L1:
            case KeyEvent.KEYCODE_BUTTON_R1: case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER: case KeyEvent.KEYCODE_ESCAPE:
                return true;
            default:
                return false;
        }
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        int code = e.getKeyCode();
        if (padEditorRoot != null) {
            if (code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_ESCAPE
                    || code == KeyEvent.KEYCODE_BUTTON_B) {
                // Back / gamepad B discards, like Cancel. On down, and
                // consumed, so the matching up cannot also leave the app.
                if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0)
                    closePadEditor();
                return true;
            }
            return isNavKey(code) || super.dispatchKeyEvent(e); // no launcher leak
        }
        if (code == KeyEvent.KEYCODE_BACK) {
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) backAction();
            return true;
        }
        if (!isNavKey(code)) return super.dispatchKeyEvent(e);
        if (e.getAction() != KeyEvent.ACTION_DOWN) return true;
        long now = e.getEventTime();
        switch (code) {
            case KeyEvent.KEYCODE_DPAD_UP: stepDirection(1, now, e.getRepeatCount() > 0); break;
            case KeyEvent.KEYCODE_DPAD_DOWN: stepDirection(2, now, e.getRepeatCount() > 0); break;
            case KeyEvent.KEYCODE_DPAD_LEFT: stepDirection(3, now, e.getRepeatCount() > 0); break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: stepDirection(4, now, e.getRepeatCount() > 0); break;
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
                if (e.getRepeatCount() == 0) {
                    if (importer != null && cancelBtn != null
                            && cancelBtn.getVisibility() == View.VISIBLE) {
                        // During an import A must not start another action;
                        // B (below) cancels, touch Cancel stays visible.
                    } else {
                        RowButton r = selectedRow();
                        if (r != null) r.performClick();
                    }
                }
                break;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_ESCAPE:
                if (e.getRepeatCount() == 0) {
                    if (importer != null) importer.cancel();
                    else backAction();
                }
                break;
            case KeyEvent.KEYCODE_BUTTON_L1:
                if (e.getRepeatCount() == 0) cycleSection(-1);
                break;
            case KeyEvent.KEYCODE_BUTTON_R1:
                if (e.getRepeatCount() == 0) cycleSection(1);
                break;
            default:
                break;
        }
        return true;
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if ((e.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                && e.getActionMasked() == MotionEvent.ACTION_MOVE) {
            if (padEditorRoot != null) return true;
            float hatX = e.getAxisValue(MotionEvent.AXIS_HAT_X);
            float hatY = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            float x = Math.abs(hatX) > 0.5f ? hatX : e.getAxisValue(MotionEvent.AXIS_X);
            float y = Math.abs(hatY) > 0.5f ? hatY : e.getAxisValue(MotionEvent.AXIS_Y);
            int dir = 0;
            if (Math.max(Math.abs(x), Math.abs(y)) > 0.55f) {
                dir = Math.abs(y) >= Math.abs(x) ? (y < 0 ? 1 : 2) : (x < 0 ? 3 : 4);
            }
            if (dir != motionDir) {
                motionDir = dir;
                ui.removeCallbacks(motionRepeat);
                if (dir != 0) {
                    stepDirection(dir, e.getEventTime(), false);
                    ui.postDelayed(motionRepeat, 390);
                }
            }
            return true;
        }
        return super.dispatchGenericMotionEvent(e);
    }

    private void pickFolder() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(i, PICK_FOLDER);
    }

    @Override protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == EXPORT_LOG && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            new Thread(() -> {
                try {
                    byte[] payload = buildExportLog().getBytes(StandardCharsets.UTF_8);
                    try (java.io.OutputStream os = getContentResolver().openOutputStream(uri, "wt")) {
                        if (os == null) throw new java.io.IOException("openOutputStream returned null");
                        os.write(payload);
                        os.flush();
                    }
                    int kb = Math.max(1, (payload.length + 1023) / 1024);
                    ui.post(() -> showStatus(getString(R.string.status_log_exported, kb)));
                } catch (Exception e) {
                    ui.post(() -> showStatus(getString(R.string.status_log_export_failed, String.valueOf(e.getMessage()))));
                }
            }, "log-export").start();
            return;
        }
        if (req == PICK_MOD && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            showStatus("Inspecting mod archive...");
            new Thread(() -> {
                ModManager.ArchiveInspection insp = null;
                boolean handedOff = false;
                try {
                    insp = ModManager.inspectArchive(this, uri);
                    if (insp.variants.size() >= 2) {
                        final ModManager.ArchiveInspection ready = insp;
                        handedOff = true;
                        ui.post(() -> showModVariantPicker(ready));
                    } else {
                        String pref = insp.variants.isEmpty() ? "" : insp.variants.get(0).prefix;
                        SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
                        ModManager.ModEntry m = ModManager.importInspectedArchive(this, p, insp, pref, null);
                        ui.post(() -> {
                            updateModsButton();
                            showStatus("Mod imported: " + m.name + " (" + m.fileCount + " files)");
                        });
                    }
                } catch (Exception e) {
                    ui.post(() -> showStatus("Mod import failed: " + e.getMessage()));
                } finally {
                    if (insp != null && !handedOff) insp.cleanup();
                }
            }, "mod-import").start();
            return;
        }
        if (req == PICK_MOD_FOLDER && res == RESULT_OK && data != null && data.getData() != null) {
            Uri treeUri = data.getData();
            showStatus("Importing mod folder...");
            new Thread(() -> {
                try {
                    SharedPreferences p = getSharedPreferences(PREFS, MODE_PRIVATE);
                    ModManager.ModEntry m = ModManager.importFolder(this, p, treeUri);
                    ui.post(() -> {
                        updateModsButton();
                        showStatus("Mod folder imported: " + m.name + " (" + m.fileCount + " files)");
                    });
                } catch (Exception e) {
                    ui.post(() -> showStatus("Folder import failed: " + e.getMessage()));
                }
            }, "mod-folder-import").start();
            return;
        }
        if (req == PICK_DRIVER && res == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            new Thread(() -> {
                try {
                    VulkanDriverManager.CustomDriver drv = VulkanDriverManager.importUri(this, uri);
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString(VulkanDriverManager.PREF_DRIVER_MODE, "custom:" + drv.id).apply();
                    ui.post(() -> {
                        updateSettingButtons();
                        showStatus(getString(R.string.drv_imported, drv.name));
                    });
                } catch (Exception e) {
                    ui.post(() -> showStatus(getString(R.string.drv_import_failed, String.valueOf(e.getMessage()))));
                }
            }, "drv-import").start();
            return;
        }
        if (req == PICK_PACK && res == RESULT_OK && data != null && data.getData() != null) {
            Uri doc = data.getData();
            try {
                packFd = getContentResolver().openFileDescriptor(doc, "r");
                if (packFd == null) { showStatus(R.string.status_pack_unreadable); return; }
                unpack(null, () -> {
                    try { return android.provider.DocumentsContract.deleteDocument(getContentResolver(), doc); }
                    catch (Exception ignored) { return false; }
                });
            } catch (Exception e) {
                showStatus(getString(R.string.status_pack_unreadable_err, String.valueOf(e.getMessage())));
            }
            return;
        }
        if (req != PICK_FOLDER || res != RESULT_OK || data == null || data.getData() == null) return;
        Uri tree = data.getData();
        setBusy(true);
        File dest = bestImportDir(this);
        importer = new GameImporter(this, dest, (file, done, total, bps) -> ui.post(() -> {
            bar.setProgress(total > 0 ? (int) (done * 1000 / total) : 0);
            String rate = bps > 0 ? String.format(Locale.ROOT, " (%.0f MB/s)", bps / 1e6) : "";
            showStatus(getString(R.string.progress_copying, file, done / 1e9, total / 1e9, rate));
        }));
        new Thread(() -> {
            GameImporter.Result r = importer.importTree(tree);
            ui.post(() -> {
                importer = null;
                setBusy(false);
                refresh();
                if (!r.ok || !GameImporter.installed(gameDir(this))) showStatus(r.message);
                else showStatus(getString(R.string.status_ready_to_play, r.message));
            });
        }, "import").start();
    }
}
