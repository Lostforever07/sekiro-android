package com.sottr.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;

import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Manages Sekiro loose-file mods (Mod Engine compatible) stored in
 * external filesDir/mods/<mod_id>/. Supports importing Nexus Mods .zip archives
 * with automatic Sekiro asset-root detection, manual folder drop-in, enable/disable
 * toggles, and priority ordering.
 */
final class ModManager {
    private static final String PREF_ORDER = "mod_order_v1";
    private static final String PREF_DISABLED = "mod_disabled_v1";
    private static final String META_FILE = "mod_info.json";

    private static final Set<String> SEKIRO_ROOT_DIRS = new HashSet<>(Arrays.asList(
            "action", "chr", "event", "facegen", "font", "map", "menu", "movie",
            "msg", "mtd", "obj", "other", "param", "parts", "script", "sfx",
            "shader", "sound"
    ));

    static final class ModEntry {
        final String id;
        final String name;
        final String dirPath;
        final int fileCount;
        final boolean enabled;

        ModEntry(String id, String name, String dirPath, int fileCount, boolean enabled) {
            this.id = id;
            this.name = name;
            this.dirPath = dirPath;
            this.fileCount = fileCount;
            this.enabled = enabled;
        }
    }

    static File modsRoot(Context ctx) {
        File ext = ctx.getExternalFilesDir(null);
        File base = ext != null ? ext : ctx.getFilesDir();
        File dir = new File(base, "mods");
        if (!dir.exists()) dir.mkdirs();
        return dir;
    }

    private static Set<String> disabledSet(SharedPreferences p) {
        Set<String> s = p.getStringSet(PREF_DISABLED, null);
        return s == null ? new HashSet<>() : new HashSet<>(s);
    }

    private static List<String> savedOrder(SharedPreferences p) {
        String raw = p.getString(PREF_ORDER, "");
        List<String> out = new ArrayList<>();
        if (raw == null || raw.isEmpty()) return out;
        for (String line : raw.split("\n")) {
            String t = line.trim();
            if (!t.isEmpty() && !out.contains(t)) out.add(t);
        }
        return out;
    }

    private static void saveOrder(SharedPreferences p, List<String> order) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < order.size(); i++) {
            if (i > 0) sb.append('\n');
            sb.append(order.get(i));
        }
        p.edit().putString(PREF_ORDER, sb.toString()).apply();
    }

    private static String readModName(File dir) {
        File meta = new File(dir, META_FILE);
        if (meta.isFile()) {
            try (InputStream is = new java.io.FileInputStream(meta)) {
                byte[] b = new byte[(int) Math.min(meta.length(), 16384)];
                int n = is.read(b);
                if (n > 0) {
                    JSONObject j = new JSONObject(new String(b, 0, n, StandardCharsets.UTF_8));
                    String nm = j.optString("name", "").trim();
                    if (!nm.isEmpty()) return nm;
                }
            } catch (Exception ignored) { }
        }
        return dir.getName();
    }

    private static int countFiles(File dir, int depth) {
        if (depth > 16 || dir == null || !dir.isDirectory()) return 0;
        File[] kids = dir.listFiles();
        if (kids == null) return 0;
        int n = 0;
        for (File f : kids) {
            if (f.isDirectory()) {
                n += countFiles(f, depth + 1);
            } else if (f.isFile()) {
                String nm = f.getName();
                if (depth == 0 && (META_FILE.equals(nm) || "modengine.ini".equalsIgnoreCase(nm))) continue;
                n++;
            }
        }
        return n;
    }

    /** Returns all installed mods in priority order (highest priority first). */
    static List<ModEntry> list(Context ctx, SharedPreferences p) {
        File root = modsRoot(ctx);
        File[] dirs = root.listFiles();
        Map<String, File> byId = new LinkedHashMap<>();
        if (dirs != null) {
            Arrays.sort(dirs, (a, b) -> a.getName().compareToIgnoreCase(b.getName()));
            for (File d : dirs) {
                if (d.isDirectory() && !d.getName().startsWith(".")) {
                    byId.put(d.getName(), d);
                }
            }
        }
        Set<String> disabled = disabledSet(p);
        List<String> order = savedOrder(p);
        List<ModEntry> out = new ArrayList<>();
        Set<String> seen = new HashSet<>();

        for (String id : order) {
            File d = byId.get(id);
            if (d == null) continue;
            seen.add(id);
            out.add(new ModEntry(id, readModName(d), d.getAbsolutePath(), countFiles(d, 0), !disabled.contains(id)));
        }
        for (Map.Entry<String, File> e : byId.entrySet()) {
            if (seen.contains(e.getKey())) continue;
            File d = e.getValue();
            out.add(new ModEntry(e.getKey(), readModName(d), d.getAbsolutePath(), countFiles(d, 0), !disabled.contains(e.getKey())));
        }
        return out;
    }

    static void setEnabled(SharedPreferences p, String id, boolean enabled) {
        Set<String> dis = disabledSet(p);
        if (enabled) dis.remove(id);
        else dis.add(id);
        p.edit().putStringSet(PREF_DISABLED, dis).apply();
    }

    static void move(Context ctx, SharedPreferences p, String id, int delta) {
        List<ModEntry> all = list(ctx, p);
        List<String> ids = new ArrayList<>();
        for (ModEntry m : all) ids.add(m.id);
        int idx = ids.indexOf(id);
        int dst = idx + delta;
        if (idx < 0 || dst < 0 || dst >= ids.size()) return;
        ids.remove(idx);
        ids.add(dst, id);
        saveOrder(p, ids);
    }

    static void remove(Context ctx, SharedPreferences p, String id) {
        File d = new File(modsRoot(ctx), id);
        deleteTree(d);
        Set<String> dis = disabledSet(p);
        dis.remove(id);
        List<String> order = savedOrder(p);
        order.remove(id);
        p.edit().putStringSet(PREF_DISABLED, dis).apply();
        saveOrder(p, order);
    }

    static String getEnabledModDirsEnv(Context ctx, SharedPreferences p) {
        List<ModEntry> all = list(ctx, p);
        StringBuilder sb = new StringBuilder();
        for (ModEntry m : all) {
            if (!m.enabled || m.fileCount <= 0) continue;
            if (sb.length() > 0) sb.append(':');
            sb.append(m.dirPath);
        }
        return sb.toString();
    }

    static String summaryText(Context ctx, SharedPreferences p) {
        List<ModEntry> all = list(ctx, p);
        int active = 0;
        for (ModEntry m : all) if (m.enabled) active++;
        if (all.isEmpty()) return "None";
        if (active == 0) return "Off (" + all.size() + " installed)";
        return active + " active / " + all.size();
    }

    static String diagSummary(Context ctx, SharedPreferences p) {
        List<ModEntry> all = list(ctx, p);
        StringBuilder sb = new StringBuilder();
        int active = 0;
        for (ModEntry m : all) {
            if (!m.enabled) continue;
            if (active > 0) sb.append(',');
            sb.append(m.name).append('(').append(m.fileCount).append(')');
            active++;
        }
        return active == 0 ? "none" : (active + " active [" + sb + "]");
    }

    /**
     * Imports a Nexus Mods .zip archive into files/mods/<id>/, automatically
     * locating the Sekiro asset root (parts/, chr/, param/, msg/, etc.) so
     * extra wrapper folders inside the archive are stripped cleanly.
     */
    static ModEntry importZip(Context ctx, SharedPreferences p, Uri uri) throws Exception {
        String displayName = queryDisplayName(ctx, uri);
        String cleanName = displayName != null ? displayName : ("Mod_" + (System.currentTimeMillis() % 100000));
        if (cleanName.toLowerCase(Locale.ROOT).endsWith(".zip")) {
            cleanName = cleanName.substring(0, cleanName.length() - 4);
        }
        cleanName = cleanName.trim();
        if (cleanName.isEmpty()) cleanName = "SekiroMod";

        // Pass 1: inspect zip entries to find the Sekiro root prefix (if wrapped)
        List<String> paths = new ArrayList<>();
        try (InputStream is = ctx.getContentResolver().openInputStream(uri)) {
            if (is == null) throw new IllegalArgumentException("Could not open selected file");
            ZipInputStream zis = new ZipInputStream(is);
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                if (!ze.isDirectory()) {
                    String n = ze.getName().replace('\\', '/');
                    while (n.startsWith("/")) n = n.substring(1);
                    if (!n.isEmpty() && !n.contains("__MACOSX/")) paths.add(n);
                }
                zis.closeEntry();
            }
        }
        if (paths.isEmpty()) throw new IllegalArgumentException("ZIP archive is empty");

        String stripPrefix = detectStripPrefix(paths);

        String baseId = cleanName.replaceAll("[^A-Za-z0-9._-]", "_");
        if (baseId.isEmpty()) baseId = "mod";
        File root = modsRoot(ctx);
        String id = baseId;
        File dstDir = new File(root, id);
        int suffix = 2;
        while (dstDir.exists()) {
            id = baseId + "_" + suffix++;
            dstDir = new File(root, id);
        }
        if (!dstDir.mkdirs()) throw new IllegalStateException("Failed to create mod folder");

        int extracted = 0;
        byte[] buf = new byte[32768];
        String canonRoot = dstDir.getCanonicalPath() + File.separator;
        try (InputStream is = ctx.getContentResolver().openInputStream(uri)) {
            if (is == null) throw new IllegalArgumentException("Could not reopen selected file");
            ZipInputStream zis = new ZipInputStream(is);
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                if (ze.isDirectory()) { zis.closeEntry(); continue; }
                String n = ze.getName().replace('\\', '/');
                while (n.startsWith("/")) n = n.substring(1);
                if (n.isEmpty() || n.contains("__MACOSX/")) { zis.closeEntry(); continue; }
                if (!stripPrefix.isEmpty()) {
                    if (!n.startsWith(stripPrefix)) { zis.closeEntry(); continue; }
                    n = n.substring(stripPrefix.length());
                }
                if (n.isEmpty() || n.contains("..")) { zis.closeEntry(); continue; }
                // Skip PC-only Mod Engine DLL/INI files so they don't clutter the mod index
                String low = n.toLowerCase(Locale.ROOT);
                if (low.equals("dinput8.dll") || low.equals("modengine.ini") || low.endsWith(".txt") || low.endsWith(".md")) {
                    zis.closeEntry();
                    continue;
                }
                File outFile = new File(dstDir, n);
                String canonOut = outFile.getCanonicalPath();
                if (!canonOut.startsWith(canonRoot)) { zis.closeEntry(); continue; }
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                try (FileOutputStream fos = new FileOutputStream(outFile)) {
                    int r;
                    while ((r = zis.read(buf)) > 0) fos.write(buf, 0, r);
                }
                extracted++;
                zis.closeEntry();
            }
        } catch (Exception e) {
            deleteTree(dstDir);
            throw e;
        }

        if (extracted == 0) {
            deleteTree(dstDir);
            throw new IllegalArgumentException("No mod asset files found in archive");
        }

        // Write mod_info.json with friendly name
        try (FileOutputStream fos = new FileOutputStream(new File(dstDir, META_FILE))) {
            JSONObject meta = new JSONObject();
            meta.put("name", cleanName);
            fos.write(meta.toString().getBytes(StandardCharsets.UTF_8));
        } catch (Exception ignored) { }

        // Put newly imported mod at top of priority list and enabled
        List<String> order = savedOrder(p);
        order.remove(id);
        order.add(0, id);
        saveOrder(p, order);
        setEnabled(p, id, true);

        return new ModEntry(id, cleanName, dstDir.getAbsolutePath(), extracted, true);
    }

    private static String detectStripPrefix(List<String> paths) {
        // 1. Prefer the shallowest directory containing a known Sekiro asset folder (parts/, chr/, param/, etc.)
        String best = null;
        int bestDepth = Integer.MAX_VALUE;
        for (String p : paths) {
            String[] segs = p.split("/");
            for (int i = 0; i < segs.length; i++) {
                String segLow = segs[i].toLowerCase(Locale.ROOT);
                boolean isRoot = (i < segs.length - 1 && SEKIRO_ROOT_DIRS.contains(segLow))
                        || segLow.equals("regulation.bin");
                if (isRoot && i < bestDepth) {
                    bestDepth = i;
                    StringBuilder sb = new StringBuilder();
                    for (int k = 0; k < i; k++) sb.append(segs[k]).append('/');
                    best = sb.toString();
                    break;
                }
            }
        }
        if (best != null) return best;

        // 2. Fallback: if every entry shares one top-level wrapper folder, strip it
        String firstTop = null;
        for (String p : paths) {
            int sl = p.indexOf('/');
            if (sl <= 0) return "";
            String top = p.substring(0, sl + 1);
            if (firstTop == null) firstTop = top;
            else if (!firstTop.equals(top)) return "";
        }
        return firstTop != null ? firstTop : "";
    }

    private static String queryDisplayName(Context ctx, Uri uri) {
        try (Cursor c = ctx.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) { }
        String last = uri.getLastPathSegment();
        if (last != null) {
            int sl = Math.max(last.lastIndexOf('/'), last.lastIndexOf(':'));
            return sl >= 0 ? last.substring(sl + 1) : last;
        }
        return null;
    }

    private static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) for (File k : kids) deleteTree(k);
        }
        f.delete();
    }
}
