/*
 * modules_lazy.c - Clean-room module layout table for Sekiro: Shadows Die Twice.
 * Loads sekiro.exe and its companion x86-64 DLLs from the user's PC copy at runtime.
 */
#ifdef W64_LAZY_JIT
#include "w64_gen.h"

static const uint32_t k_zero_disp = 0;

const w64_modspec_t w64_modspecs[] = {
    { "sekiro",       "sekiro.exe",          0x140000000ull, NULL, &k_zero_disp, NULL, 0 },
    { "oo2core_6_win64", "oo2core_6_win64.dll", 0x180000000ull, NULL, &k_zero_disp, NULL, 0 },
    { "fmodex64",     "fmodex64.dll",        0x181000000ull, NULL, &k_zero_disp, NULL, 0 },
    { "fmod_event64", "fmod_event64.dll",    0x182000000ull, NULL, &k_zero_disp, NULL, 0 },
};

const int w64_nmodspecs = (int)(sizeof(w64_modspecs) / sizeof(w64_modspecs[0]));
#endif /* W64_LAZY_JIT */
