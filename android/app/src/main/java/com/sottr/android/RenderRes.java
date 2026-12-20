package com.sottr.android;

/**
 * Single source of truth for Sekiro internal 16:9 render resolution.
 * Labels match the exact 16:9 pixels written to GraphicsConfig.xml and DXVK.
 */
final class RenderRes {
    private RenderRes() { }

    static final String[] ALL = {"360", "450", "540", "720"};

    static String normalizeResMode(String mode) {
        if ("360".equals(mode)) return "360";
        if ("432".equals(mode) || "450".equals(mode)) return "450";
        if ("540".equals(mode)) return "540";
        return "720";
    }

    /** Exact 16:9 render pixels {w, h} accepted by Sekiro CSWindow. */
    static int[] renderSize(String mode, int panelW, int panelH) {
        mode = normalizeResMode(mode);
        if ("360".equals(mode)) return new int[]{640, 360};
        if ("450".equals(mode)) return new int[]{800, 450};
        if ("540".equals(mode)) return new int[]{960, 540};
        return new int[]{1280, 720};
    }

    static String[] resModes(int panelW, int panelH) {
        return ALL;
    }

    static String effectiveMode(String mode, int panelW, int panelH) {
        return normalizeResMode(mode);
    }
}
