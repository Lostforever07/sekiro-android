package com.sottr.android;

/**
 * sottr-native-touch-v1: what SottrActivity needs from either touch
 * layout (NativePadView, the default, or PadView Classic Layout A).
 * Touch is always on; the activity hides the overlay only while a
 * real external gamepad is present (PadView owns that classification)
 * and clears held touch on pause / focus loss. Editors stay visible
 * and publish no native input.
 */
interface TouchOverlay {
    /** Hide/show only this overlay; hiding publishes neutral touch. */
    void setHiddenForGamepad(boolean hidden, String why);

    /** Release every held owner/axis/key (editor: local only). */
    void clearInput(String why);

    /** Short state for logs: nav / game / classic. */
    String stateName();
}
