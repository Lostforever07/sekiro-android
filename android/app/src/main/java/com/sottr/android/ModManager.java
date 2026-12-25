package com.sottr.android;

import android.content.ContentResolver;
import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import be.stef.arcana.Arcana;
import be.stef.arcana.ArcanaEntry;

import org.apache.commons.compress.archivers.sevenz.SevenZArchiveEntry;
import org.apache.commons.compress.archivers.sevenz.SevenZFile;
import org.json.JSONObject;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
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
 * external filesDir/mods/<mod_id>/. Supports importing .zip, .7z, and .rar
 * archives, multi-skin variant selection, and direct folder import via
 * Android SAF with automatic Sekiro asset-path placement.
 */
final class ModManager {
    private static final String PREF_ORDER = "mod_order_v1";
    private static final String PREF_DISABLED = "mod_disabled_v1";
    private static final String META_FILE = "mod_info.json";

    private static final int FMT_ZIP = 1;
    private static final int FMT_7Z = 2;
    private static final int FMT_RAR = 3;

    private static final Set<String> SEKIRO_ROOT_DIRS = new HashSet<>(Arrays.asList(
            "action", "asset", "chr", "event", "facegen", "font", "map", "menu", "movie",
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

    static final class VariantOption {
        final String label;
        final String prefix;
        final int fileCount;

        VariantOption(String label, String prefix, int fileCount) {
            this.label = label;
            this.prefix = prefix;
            this.fileCount = fileCount;
        }
    }

    static final class ArchiveInspection {
        final String displayName;
        final File tempFile;
        final int format;
        final List<VariantOption> variants;

        ArchiveInspection(String displayName, File tempFile, int format, List<VariantOption> variants) {
            this.displayName = displayName;
            this.tempFile = tempFile;
            this.format = format;
            this.variants = variants;
        }

        void cleanup() {
            if (tempFile != null && tempFile.exists()) tempFile.delete();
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
            try (InputStream is = new FileInputStream(meta)) {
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

    static String homeBadgeText(Context ctx, SharedPreferences p) {
        List<ModEntry> all = list(ctx, p);
        int active = 0;
        for (ModEntry m : all) if (m.enabled) active++;
        if (all.isEmpty()) return null;
        if (active == 0) return all.size() + " off";
        return active + " active";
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

    private static int detectFormat(File file, String displayName) throws Exception {
        byte[] hdr = new byte[8];
        int n;
        try (FileInputStream fis = new FileInputStream(file)) {
            n = fis.read(hdr);
        }
        if (n >= 4 && hdr[0] == 0x50 && hdr[1] == 0x4B) return FMT_ZIP;
        if (n >= 6 && hdr[0] == 0x37 && hdr[1] == 0x7A && (hdr[2] & 0xFF) == 0xBC
                && (hdr[3] & 0xFF) == 0xAF && hdr[4] == 0x27 && hdr[5] == 0x1C) {
            return FMT_7Z;
        }
        if (n >= 7 && hdr[0] == 0x52 && hdr[1] == 0x61 && hdr[2] == 0x72 && hdr[3] == 0x21
                && hdr[4] == 0x1A && hdr[5] == 0x07
                && (hdr[6] == 0x00 || (n >= 8 && hdr[6] == 0x01 && hdr[7] == 0x00))) {
            return FMT_RAR;
        }
        String low = displayName != null ? displayName.toLowerCase(Locale.ROOT) : "";
        if (low.endsWith(".7z")) return FMT_7Z;
        if (low.endsWith(".rar")) return FMT_RAR;
        return FMT_ZIP;
    }

    /**
     * Copies the selected archive URI to app cache and inspects its entries
     * (.zip, .7z, .rar) to detect single-mod or multi-skin variants.
     */
    static ArchiveInspection inspectArchive(Context ctx, Uri uri) throws Exception {
        String displayName = queryDisplayName(ctx, uri);
        String cleanName = stripArchiveExt(displayName != null ? displayName : ("Mod_" + (System.currentTimeMillis() % 100000)));
        if (cleanName.isEmpty()) cleanName = "SekiroMod";

        File tmp = File.createTempFile("mod_import_", ".arc", ctx.getCacheDir());
        try {
            try (InputStream is = ctx.getContentResolver().openInputStream(uri);
                 FileOutputStream fos = new FileOutputStream(tmp)) {
                if (is == null) throw new IllegalArgumentException("Could not open selected file");
                byte[] buf = new byte[65536];
                int r;
                while ((r = is.read(buf)) > 0) fos.write(buf, 0, r);
            }

            int fmt = detectFormat(tmp, displayName);
            List<String> paths;
            if (fmt == FMT_7Z) paths = listSevenZPaths(tmp);
            else if (fmt == FMT_RAR) paths = listRarPaths(tmp);
            else paths = listZipPaths(tmp);

            if (paths.isEmpty()) throw new IllegalArgumentException("Archive is empty");

            List<VariantOption> variants = detectVariants(paths);
            return new ArchiveInspection(cleanName, tmp, fmt, variants);
        } catch (Exception e) {
            if (tmp.exists()) tmp.delete();
            throw e;
        }
    }

    /**
     * Extracts an inspected archive into files/mods/<id>/ using the selected
     * stripPrefix (or auto-detected prefix if stripPrefix is null).
     */
    static ModEntry importInspectedArchive(Context ctx, SharedPreferences p,
                                           ArchiveInspection insp,
                                           String stripPrefix,
                                           String variantName) throws Exception {
        String finalName = insp.displayName;
        if (variantName != null && !variantName.isEmpty()) {
            finalName = insp.displayName + " - " + variantName;
        }
        String effectivePrefix = stripPrefix != null ? stripPrefix : "";

        File dstDir = allocateModDir(ctx, finalName);
        String id = dstDir.getName();
        int extracted;
        try {
            if (insp.format == FMT_7Z) extracted = extractSevenZ(insp.tempFile, dstDir, effectivePrefix);
            else if (insp.format == FMT_RAR) extracted = extractRar(insp.tempFile, dstDir, effectivePrefix);
            else extracted = extractZip(insp.tempFile, dstDir, effectivePrefix);
        } catch (Exception e) {
            deleteTree(dstDir);
            throw e;
        }

        if (extracted == 0) {
            deleteTree(dstDir);
            throw new IllegalArgumentException("No mod asset files found in archive");
        }
        return finalizeInstalledMod(p, dstDir, id, finalName, extracted);
    }

    /**
     * Imports an extracted mod folder picked via ACTION_OPEN_DOCUMENT_TREE.
     * Supports picking either a mod root folder (containing parts/, chr/, etc.),
     * directly picking a Sekiro asset folder (such as parts/ or chr/),
     * or picking a folder with loose .partsbnd.dcx / .chrbnd.dcx files.
     */
    static ModEntry importFolder(Context ctx, SharedPreferences p, Uri treeUri) throws Exception {
        ContentResolver cr = ctx.getContentResolver();
        String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        Uri rootDocUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, rootDocId);

        String pickedName = queryDocumentName(cr, rootDocUri);
        if (pickedName == null || pickedName.trim().isEmpty()) {
            pickedName = lastSegment(rootDocId);
        }
        if (pickedName == null || pickedName.trim().isEmpty()) {
            pickedName = "ModFolder_" + (System.currentTimeMillis() % 100000);
        }
        pickedName = pickedName.trim();

        boolean pickedIsSekiroRoot = SEKIRO_ROOT_DIRS.contains(pickedName.toLowerCase(Locale.ROOT));
        String modDisplayName = pickedName;
        if (pickedIsSekiroRoot) {
            String parentName = parentSegment(rootDocId);
            if (parentName != null && !parentName.isEmpty()
                    && !parentName.equalsIgnoreCase("Download")
                    && !parentName.equalsIgnoreCase("Emulation")) {
                modDisplayName = parentName + " (" + pickedName + ")";
            } else {
                modDisplayName = "Custom " + pickedName + " Mod";
            }
        }

        List<FolderFile> files = new ArrayList<>();
        String initialPrefix = pickedIsSekiroRoot ? (pickedName.toLowerCase(Locale.ROOT) + "/") : "";
        walkDocumentTree(cr, treeUri, rootDocId, initialPrefix, files, 0);
        if (files.isEmpty()) {
            throw new IllegalArgumentException("Selected folder has no files");
        }

        List<String> relPaths = new ArrayList<>(files.size());
        for (FolderFile ff : files) relPaths.add(ff.relPath);
        String stripPrefix = pickedIsSekiroRoot ? "" : detectSingleStripPrefix(relPaths);

        File dstDir = allocateModDir(ctx, modDisplayName);
        String id = dstDir.getName();
        String canonRoot = dstDir.getCanonicalPath() + File.separator;
        int copied = 0;
        byte[] buf = new byte[65536];
        try {
            for (FolderFile ff : files) {
                String rel = normalizeRelTarget(ff.relPath, stripPrefix);
                if (rel == null) continue;
                File outFile = new File(dstDir, rel);
                String canonOut = outFile.getCanonicalPath();
                if (!canonOut.startsWith(canonRoot)) continue;
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                try (InputStream is = cr.openInputStream(ff.uri);
                     FileOutputStream fos = new FileOutputStream(outFile)) {
                    if (is == null) continue;
                    int r;
                    while ((r = is.read(buf)) > 0) fos.write(buf, 0, r);
                }
                copied++;
            }
        } catch (Exception e) {
            deleteTree(dstDir);
            throw e;
        }

        if (copied == 0) {
            deleteTree(dstDir);
            throw new IllegalArgumentException("No mod asset files found in selected folder");
        }
        return finalizeInstalledMod(p, dstDir, id, modDisplayName, copied);
    }

    private static final class FolderFile {
        final Uri uri;
        final String relPath;
        FolderFile(Uri uri, String relPath) {
            this.uri = uri;
            this.relPath = relPath;
        }
    }

    private static void walkDocumentTree(ContentResolver cr, Uri treeUri, String docId,
                                         String prefix, List<FolderFile> out, int depth) {
        if (depth > 16) return;
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        String[] cols = new String[] {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE
        };
        try (Cursor c = cr.query(childrenUri, cols, null, null, null)) {
            if (c == null) return;
            while (c.moveToNext()) {
                String childId = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                if (name == null || name.isEmpty() || name.startsWith(".")) continue;
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    if ("__MACOSX".equals(name)) continue;
                    walkDocumentTree(cr, treeUri, childId, prefix + name + "/", out, depth + 1);
                } else {
                    Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, childId);
                    out.add(new FolderFile(fileUri, prefix + name));
                }
            }
        } catch (Exception ignored) { }
    }

    private static List<String> listZipPaths(File zipFile) throws Exception {
        List<String> paths = new ArrayList<>();
        try (ZipInputStream zis = new ZipInputStream(new FileInputStream(zipFile))) {
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                if (!ze.isDirectory()) {
                    String n = cleanEntryPath(ze.getName());
                    if (n != null) paths.add(n);
                }
                zis.closeEntry();
            }
        }
        return paths;
    }

    private static List<String> listSevenZPaths(File szFile) throws Exception {
        List<String> paths = new ArrayList<>();
        try (SevenZFile sz = SevenZFile.builder().setFile(szFile).get()) {
            SevenZArchiveEntry entry;
            while ((entry = sz.getNextEntry()) != null) {
                if (!entry.isDirectory()) {
                    String n = cleanEntryPath(entry.getName());
                    if (n != null) paths.add(n);
                }
            }
        }
        return paths;
    }

    private static List<String> listRarPaths(File rarFile) throws Exception {
        List<String> paths = new ArrayList<>();
        for (ArcanaEntry entry : Arcana.listEntries(rarFile)) {
            String raw = entry.getName();
            if (raw == null || raw.endsWith("/") || raw.endsWith("\\")) continue;
            String n = cleanEntryPath(raw);
            if (n != null) paths.add(n);
        }
        return paths;
    }

    private static int extractZip(File zipFile, File dstDir, String stripPrefix) throws Exception {
        int extracted = 0;
        byte[] buf = new byte[65536];
        String canonRoot = dstDir.getCanonicalPath() + File.separator;
        try (ZipInputStream zis = new ZipInputStream(new FileInputStream(zipFile))) {
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                if (ze.isDirectory()) { zis.closeEntry(); continue; }
                String n = cleanEntryPath(ze.getName());
                String rel = n != null ? normalizeRelTarget(n, stripPrefix) : null;
                if (rel == null) { zis.closeEntry(); continue; }
                File outFile = new File(dstDir, rel);
                if (!outFile.getCanonicalPath().startsWith(canonRoot)) { zis.closeEntry(); continue; }
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                try (FileOutputStream fos = new FileOutputStream(outFile)) {
                    int r;
                    while ((r = zis.read(buf)) > 0) fos.write(buf, 0, r);
                }
                extracted++;
                zis.closeEntry();
            }
        }
        return extracted;
    }

    private static int extractSevenZ(File szFile, File dstDir, String stripPrefix) throws Exception {
        int extracted = 0;
        byte[] buf = new byte[65536];
        String canonRoot = dstDir.getCanonicalPath() + File.separator;
        try (SevenZFile sz = SevenZFile.builder().setFile(szFile).get()) {
            SevenZArchiveEntry entry;
            while ((entry = sz.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String n = cleanEntryPath(entry.getName());
                String rel = n != null ? normalizeRelTarget(n, stripPrefix) : null;
                if (rel == null) continue;
                File outFile = new File(dstDir, rel);
                if (!outFile.getCanonicalPath().startsWith(canonRoot)) continue;
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                try (FileOutputStream fos = new FileOutputStream(outFile)) {
                    int r;
                    while ((r = sz.read(buf, 0, buf.length)) > 0) fos.write(buf, 0, r);
                }
                extracted++;
            }
        }
        return extracted;
    }

    private static int extractRar(File rarFile, File dstDir, String stripPrefix) throws Exception {
        File stageDir = new File(rarFile.getParentFile(), "rar_stage_" + System.nanoTime());
        if (!stageDir.mkdirs()) {
            throw new IllegalStateException("Could not create temporary extraction folder");
        }
        try {
            Arcana.extractTo(rarFile, stageDir);
            String canonRoot = dstDir.getCanonicalPath() + File.separator;
            return moveStagedFiles(stageDir, "", dstDir, canonRoot, stripPrefix);
        } finally {
            deleteTree(stageDir);
        }
    }

    private static int moveStagedFiles(File dir, String relPrefix, File dstDir,
                                       String canonRoot, String stripPrefix) throws Exception {
        File[] kids = dir.listFiles();
        if (kids == null) return 0;
        int moved = 0;
        byte[] buf = new byte[65536];
        for (File f : kids) {
            String relPath = relPrefix.isEmpty() ? f.getName() : (relPrefix + "/" + f.getName());
            if (f.isDirectory()) {
                if ("__MACOSX".equals(f.getName())) continue;
                moved += moveStagedFiles(f, relPath, dstDir, canonRoot, stripPrefix);
            } else {
                String n = cleanEntryPath(relPath);
                String rel = n != null ? normalizeRelTarget(n, stripPrefix) : null;
                if (rel == null) continue;
                File outFile = new File(dstDir, rel);
                if (!outFile.getCanonicalPath().startsWith(canonRoot)) continue;
                File parent = outFile.getParentFile();
                if (parent != null && !parent.exists()) parent.mkdirs();
                if (!f.renameTo(outFile)) {
                    try (FileInputStream fis = new FileInputStream(f);
                         FileOutputStream fos = new FileOutputStream(outFile)) {
                        int r;
                        while ((r = fis.read(buf)) > 0) fos.write(buf, 0, r);
                    }
                    f.delete();
                }
                moved++;
            }
        }
        return moved;
    }

    private static String cleanEntryPath(String raw) {
        if (raw == null) return null;
        String n = raw.replace('\\', '/');
        while (n.startsWith("/")) n = n.substring(1);
        if (n.isEmpty() || n.contains("__MACOSX/") || n.contains("..")) return null;
        return n;
    }

    /**
     * Strips the chosen prefix, filters out PC-only DLL/INI/README files, and
     * auto-places loose Sekiro asset files (like *.partsbnd.dcx) into their
     * proper Sekiro subdirectory when the archive/folder had no parts/ wrapper.
     */
    private static String normalizeRelTarget(String n, String stripPrefix) {
        if (stripPrefix != null && !stripPrefix.isEmpty()) {
            if (!n.startsWith(stripPrefix)) return null;
            n = n.substring(stripPrefix.length());
        }
        while (n.startsWith("/")) n = n.substring(1);
        if (n.isEmpty() || n.contains("..")) return null;

        String low = n.toLowerCase(Locale.ROOT);
        String base = low.contains("/") ? low.substring(low.lastIndexOf('/') + 1) : low;
        if (base.equals("dinput8.dll") || base.equals("modengine.ini")
                || base.endsWith(".txt") || base.endsWith(".md")
                || base.endsWith(".url") || base.endsWith(".exe")
                || base.endsWith(".bat") || base.equals("thumbs.db")
                || base.equals(".ds_store")) {
            return null;
        }

        int sl = n.indexOf('/');
        if (sl > 0) {
            String top = n.substring(0, sl).toLowerCase(Locale.ROOT);
            if (SEKIRO_ROOT_DIRS.contains(top)) return n;
        } else if (low.equals("regulation.bin")) {
            return n;
        }

        String autoDir = autoTargetSubdir(base);
        if (autoDir != null) return autoDir + "/" + n;
        return n;
    }

    private static String autoTargetSubdir(String lowerFilename) {
        if (lowerFilename.contains(".partsbnd")) return "parts";
        if (lowerFilename.contains(".chrbnd") || lowerFilename.contains(".anibnd")
                || lowerFilename.contains(".texbnd") || lowerFilename.contains(".behbnd")) return "chr";
        if (lowerFilename.contains(".parambnd")) return "param/gameparam";
        if (lowerFilename.contains(".msgbnd")) return "msg";
        if (lowerFilename.contains(".mtdbnd")) return "mtd";
        if (lowerFilename.contains(".ffxbnd")) return "sfx";
        if (lowerFilename.contains(".objbnd")) return "obj";
        if (lowerFilename.contains(".mapbnd")) return "map";
        if (lowerFilename.contains(".menubnd")) return "menu";
        if (lowerFilename.endsWith(".fsb") || lowerFilename.endsWith(".fev")
                || lowerFilename.endsWith(".bnk") || lowerFilename.endsWith(".wem")) return "sound";
        if (lowerFilename.endsWith(".tpf.dcx") || lowerFilename.endsWith(".tpf")) {
            if (lowerFilename.startsWith("am_") || lowerFilename.startsWith("bd_")
                    || lowerFilename.startsWith("hd_") || lowerFilename.startsWith("lg_")
                    || lowerFilename.startsWith("wp_") || lowerFilename.startsWith("fc_")) {
                return "parts";
            }
        }
        return null;
    }

    /**
     * Finds distinct Sekiro mod roots inside an archive. If a pack contains
     * multiple skins (e.g. "SkinA/parts/...", "SkinB/parts/..."), returns one
     * VariantOption per skin so the user can pick which one to install.
     */
    private static List<VariantOption> detectVariants(List<String> paths) {
        LinkedHashMap<String, Integer> rootCounts = new LinkedHashMap<>();
        for (String p : paths) {
            String[] segs = p.split("/");
            for (int i = 0; i < segs.length; i++) {
                String segLow = segs[i].toLowerCase(Locale.ROOT);
                boolean isRoot = (i < segs.length - 1 && SEKIRO_ROOT_DIRS.contains(segLow))
                        || segLow.equals("regulation.bin");
                if (isRoot) {
                    StringBuilder sb = new StringBuilder();
                    for (int k = 0; k < i; k++) sb.append(segs[k]).append('/');
                    String pref = sb.toString();
                    Integer cur = rootCounts.get(pref);
                    rootCounts.put(pref, (cur == null ? 0 : cur) + 1);
                    break;
                }
            }
        }

        if (rootCounts.size() >= 2) {
            List<VariantOption> out = new ArrayList<>();
            for (Map.Entry<String, Integer> e : rootCounts.entrySet()) {
                String pref = e.getKey();
                String label = pref.isEmpty() ? "Root files" : pref.substring(0, pref.length() - 1);
                out.add(new VariantOption(label, pref, e.getValue()));
            }
            return out;
        }
        if (rootCounts.size() == 1) {
            Map.Entry<String, Integer> only = rootCounts.entrySet().iterator().next();
            return Collections.singletonList(new VariantOption("", only.getKey(), only.getValue()));
        }

        String fallback = detectSingleStripPrefix(paths);
        return Collections.singletonList(new VariantOption("", fallback, paths.size()));
    }

    private static String detectSingleStripPrefix(List<String> paths) {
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

    private static File allocateModDir(Context ctx, String displayName) {
        String baseId = displayName.replaceAll("[^A-Za-z0-9._-]", "_");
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
        return dstDir;
    }

    private static ModEntry finalizeInstalledMod(SharedPreferences p, File dstDir,
                                                 String id, String displayName, int fileCount) {
        try (FileOutputStream fos = new FileOutputStream(new File(dstDir, META_FILE))) {
            JSONObject meta = new JSONObject();
            meta.put("name", displayName);
            fos.write(meta.toString().getBytes(StandardCharsets.UTF_8));
        } catch (Exception ignored) { }

        List<String> order = savedOrder(p);
        order.remove(id);
        order.add(0, id);
        saveOrder(p, order);
        setEnabled(p, id, true);

        return new ModEntry(id, displayName, dstDir.getAbsolutePath(), fileCount, true);
    }

    private static String stripArchiveExt(String name) {
        String low = name.toLowerCase(Locale.ROOT);
        String[] exts = {".tar.gz", ".tar.xz", ".tar.bz2", ".zip", ".rar", ".7z", ".tar", ".gz", ".xz", ".bz2"};
        for (String ext : exts) {
            if (low.endsWith(ext) && name.length() > ext.length()) {
                return name.substring(0, name.length() - ext.length()).trim();
            }
        }
        return name.trim();
    }

    private static String queryDisplayName(Context ctx, Uri uri) {
        try (Cursor c = ctx.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) { }
        return lastSegment(uri.getLastPathSegment());
    }

    private static String queryDocumentName(ContentResolver cr, Uri docUri) {
        try (Cursor c = cr.query(docUri, new String[]{DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) { }
        return null;
    }

    private static String lastSegment(String s) {
        if (s == null) return null;
        int sl = Math.max(s.lastIndexOf('/'), s.lastIndexOf(':'));
        return sl >= 0 ? s.substring(sl + 1) : s;
    }

    private static String parentSegment(String s) {
        if (s == null) return null;
        int sl = s.lastIndexOf('/');
        if (sl <= 0) return null;
        String up = s.substring(0, sl);
        int sl2 = Math.max(up.lastIndexOf('/'), up.lastIndexOf(':'));
        return sl2 >= 0 ? up.substring(sl2 + 1) : up;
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
