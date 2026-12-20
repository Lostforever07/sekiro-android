/*
 * sekiro_compat.c - Clean-room Win64 compatibility stubs for Sekiro: Shadows Die Twice
 * (sekiro.exe + oo2core_6_win64.dll + fmodex64.dll + fmod_event64.dll).
 */
#include "w64.h"
#include <ctype.h>
#include <stdint.h>
#include <string.h>

static void sek_ret0_(CPU *c) { RET(0); }
static void sek_ret1_(CPU *c) { RET(1); }
static void sek_ret_neg1_(CPU *c) { RET((uint64_t)(int64_t)-1); }
static void sek_ret_enotimpl_(CPU *c) { RET(0x80004001ull); }
static void sek_ret_mmsys_notsupp_(CPU *c) { RET(8ull); } /* MMSYSERR_NOTSUPPORTED */
static void sek_ret_ldap_down_(CPU *c) { RET(0x51ull); }    /* LDAP_SERVER_DOWN */

/* ---- KERNEL32 ---- */
static void sek_GetSystemDefaultLCID_(CPU *c) { RET(0x0409ull); }
static void sek_GetSystemDefaultLangID_(CPU *c) { RET(0x0409ull); }
static void sek_GetSystemDefaultLocaleName_(CPU *c) {
    uint16_t *dst = (uint16_t *)(uintptr_t)A(0);
    int cap = (int)A(1);
    static const uint16_t loc[] = { 'e', 'n', '-', 'U', 'S', 0 };
    if (!dst || cap < 6) { RET(0); return; }
    memcpy(dst, loc, sizeof(loc));
    RET(6);
}
static void sek_GlobalMemoryStatus_(CPU *c) {
    uint8_t *p = (uint8_t *)(uintptr_t)A(0);
    if (!p) { RET(0); return; }
    /* Win64 MEMORYSTATUS (56 bytes): dwLength, dwMemoryLoad, 6x SIZE_T */
    memset(p, 0, 56);
    uint32_t dwLen = 56, dwLoad = 25;
    uint64_t total = 4ull * 1024 * 1024 * 1024;
    uint64_t avail = 3ull * 1024 * 1024 * 1024;
    memcpy(p + 0, &dwLen, 4);
    memcpy(p + 4, &dwLoad, 4);
    memcpy(p + 8, &total, 8);
    memcpy(p + 16, &avail, 8);
    memcpy(p + 24, &total, 8);
    memcpy(p + 32, &avail, 8);
    memcpy(p + 40, &total, 8);
    memcpy(p + 48, &avail, 8);
    RET(0);
}
static void sek_GetDriveTypeA_(CPU *c) { RET(3ull); } /* DRIVE_FIXED */
static void sek_GetWindowsDirectoryA_(CPU *c) {
    char *dst = (char *)(uintptr_t)A(0);
    uint32_t cap = (uint32_t)A(1);
    const char *w = "C:\\Windows";
    uint32_t n = 10;
    if (dst && cap > n) memcpy(dst, w, n + 1);
    RET(n);
}

/* ---- USER32 ---- */
static void sek_CharLowerBuffA_(CPU *c) {
    unsigned char *s = (unsigned char *)(uintptr_t)A(0);
    uint32_t n = (uint32_t)A(1);
    if (!s) { RET(0); return; }
    for (uint32_t i = 0; i < n; i++) s[i] = (unsigned char)tolower(s[i]);
    RET(n);
}

/* ---- GDI32 ---- */
static void sek_CreateBitmap_(CPU *c) { RET(0x000000005E000001ull); }
static void sek_GetTextMetricsW_(CPU *c) {
    uint8_t *tm = (uint8_t *)(uintptr_t)A(1);
    if (tm) {
        memset(tm, 0, 60);
        int32_t h = 16, asc = 13, desc = 3, ave = 8, maxw = 16;
        memcpy(tm + 0, &h, 4);
        memcpy(tm + 4, &asc, 4);
        memcpy(tm + 8, &desc, 4);
        memcpy(tm + 20, &ave, 4);
        memcpy(tm + 24, &maxw, 4);
    }
    RET(1);
}

/* ---- OLE32 ---- */
static int hex_val(uint16_t ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}
static void sek_CLSIDFromString_(CPU *c) {
    const uint16_t *s = (const uint16_t *)(uintptr_t)A(0);
    uint8_t *g = (uint8_t *)(uintptr_t)A(1);
    if (!s || !g) { RET(0x80070057ull); return; }
    if (*s == '{') s++;
    uint8_t raw[16];
    int n = 0;
    while (*s && n < 16) {
        if (*s == '-' || *s == '}') { s++; continue; }
        int hi = hex_val(s[0]), lo = hex_val(s[1]);
        if (hi < 0 || lo < 0) { RET(0x800401F3ull); return; }
        raw[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    if (n != 16) { RET(0x800401F3ull); return; }
    /* Little-endian Data1/Data2/Data3 + big-endian Data4 */
    g[0] = raw[3]; g[1] = raw[2]; g[2] = raw[1]; g[3] = raw[0];
    g[4] = raw[5]; g[5] = raw[4];
    g[6] = raw[7]; g[7] = raw[6];
    memcpy(g + 8, raw + 8, 8);
    RET(0);
}

static const w64_export_t sekiro_compat_exports[] = {
    /* ADVAPI32 */
    { "ADVAPI32.dll", "CryptDecrypt", sek_ret0_ },
    { "ADVAPI32.dll", "CryptDestroyKey", sek_ret1_ },
    { "ADVAPI32.dll", "CryptEnumProvidersW", sek_ret0_ },
    { "ADVAPI32.dll", "CryptExportKey", sek_ret0_ },
    { "ADVAPI32.dll", "CryptGetProvParam", sek_ret0_ },
    { "ADVAPI32.dll", "CryptGetUserKey", sek_ret0_ },
    { "ADVAPI32.dll", "CryptSetHashParam", sek_ret0_ },
    { "ADVAPI32.dll", "CryptSignHashW", sek_ret0_ },
    { "ADVAPI32.dll", "DeregisterEventSource", sek_ret1_ },
    { "ADVAPI32.dll", "InitializeSecurityDescriptor", sek_ret1_ },
    { "ADVAPI32.dll", "RegisterEventSourceW", sek_ret1_ },
    { "ADVAPI32.dll", "ReportEventW", sek_ret1_ },
    { "ADVAPI32.dll", "SetSecurityDescriptorDacl", sek_ret1_ },

    /* BINK2W64 */
    { "bink2w64.dll", "BinkAllocateFrameBuffers", sek_ret0_ },
    { "bink2w64.dll", "BinkControlBackgroundIO", sek_ret0_ },
    { "bink2w64.dll", "BinkGetRealtime", sek_ret0_ },
    { "bink2w64.dll", "BinkGoto", sek_ret0_ },
    { "bink2w64.dll", "BinkOpenXAudio2", sek_ret0_ },
    { "bink2w64.dll", "BinkRegisterFrameBuffers", sek_ret0_ },
    { "bink2w64.dll", "BinkRequestStopAsyncThread", sek_ret1_ },
    { "bink2w64.dll", "BinkSetIOSize", sek_ret0_ },
    { "bink2w64.dll", "BinkSetVolume", sek_ret0_ },
    { "bink2w64.dll", "BinkWaitStopAsyncThread", sek_ret1_ },

    /* CRYPT32 */
    { "CRYPT32.dll", "CertDuplicateCertificateContext", sek_ret0_ },
    { "CRYPT32.dll", "CertFindCertificateInStore", sek_ret0_ },
    { "CRYPT32.dll", "CertGetCertificateContextProperty", sek_ret0_ },

    /* D3D9 / D3DX11_43 / IMM32 */
    { "d3d9.dll", "D3DPERF_GetStatus", sek_ret0_ },
    { "d3dx11_43.dll", "D3DX11SaveTextureToFileW", sek_ret_enotimpl_ },
    { "IMM32.dll", "ImmDisableIME", sek_ret1_ },

    /* GDI32 */
    { "GDI32.dll", "CreateBitmap", sek_CreateBitmap_ },
    { "GDI32.dll", "EnumFontFamiliesExW", sek_ret1_ },
    { "GDI32.dll", "GetGlyphOutlineW", sek_ret_neg1_ },
    { "GDI32.dll", "GetKerningPairsW", sek_ret0_ },
    { "GDI32.dll", "GetTextMetricsW", sek_GetTextMetricsW_ },

    /* KERNEL32 */
    { "KERNEL32.dll", "ConvertFiberToThread", sek_ret1_ },
    { "KERNEL32.dll", "DeleteFiber", sek_ret0_ },
    { "KERNEL32.dll", "GetDriveTypeA", sek_GetDriveTypeA_ },
    { "KERNEL32.dll", "GetSystemDefaultLCID", sek_GetSystemDefaultLCID_ },
    { "KERNEL32.dll", "GetSystemDefaultLangID", sek_GetSystemDefaultLangID_ },
    { "KERNEL32.dll", "GetSystemDefaultLocaleName", sek_GetSystemDefaultLocaleName_ },
    { "KERNEL32.dll", "GetWindowsDirectoryA", sek_GetWindowsDirectoryA_ },
    { "KERNEL32.dll", "GlobalMemoryStatus", sek_GlobalMemoryStatus_ },
    { "KERNEL32.dll", "OpenFile", sek_ret_neg1_ },
    { "KERNEL32.dll", "QueueUserAPC", sek_ret1_ },
    { "KERNEL32.dll", "ReadConsoleA", sek_ret0_ },

    /* MSACM32 (force FMOD to skip ACM codecs) */
    { "MSACM32.dll", "acmFormatSuggest", sek_ret_mmsys_notsupp_ },
    { "MSACM32.dll", "acmStreamConvert", sek_ret_mmsys_notsupp_ },
    { "MSACM32.dll", "acmStreamOpen", sek_ret_mmsys_notsupp_ },
    { "MSACM32.dll", "acmStreamPrepareHeader", sek_ret_mmsys_notsupp_ },
    { "MSACM32.dll", "acmStreamSize", sek_ret_mmsys_notsupp_ },
    { "MSACM32.dll", "acmStreamUnprepareHeader", sek_ret_mmsys_notsupp_ },

    /* OLE32 / USER32 */
    { "ole32.dll", "CLSIDFromString", sek_CLSIDFromString_ },
    { "USER32.dll", "CharLowerBuffA", sek_CharLowerBuffA_ },

    /* WINMM (force FMOD onto WASAPI instead of legacy waveOut/waveIn) */
    { "WINMM.dll", "mciSendCommandA", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveInAddBuffer", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveInClose", sek_ret0_ },
    { "WINMM.dll", "waveInPrepareHeader", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveInReset", sek_ret0_ },
    { "WINMM.dll", "waveInStart", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveInUnprepareHeader", sek_ret0_ },
    { "WINMM.dll", "waveOutClose", sek_ret0_ },
    { "WINMM.dll", "waveOutGetPosition", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveOutPrepareHeader", sek_ret_mmsys_notsupp_ },
    { "WINMM.dll", "waveOutReset", sek_ret0_ },
    { "WINMM.dll", "waveOutUnprepareHeader", sek_ret0_ },
    { "WINMM.dll", "waveOutWrite", sek_ret_mmsys_notsupp_ },

    /* WLDAP32 (offline stubs) */
    { "WLDAP32.dll", "#22", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#26", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#27", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#30", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#32", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#33", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#35", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#41", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#46", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#50", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#60", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#79", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#143", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#200", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#211", sek_ret_ldap_down_ },
    { "WLDAP32.dll", "#301", sek_ret_ldap_down_ },

    /* WS2_32 / WSOCK32 */
    { "WS2_32.dll", "#51", sek_ret0_ },
    { "WS2_32.dll", "#55", sek_ret0_ },
    { "WS2_32.dll", "#56", sek_ret0_ },
    { "WSOCK32.dll", "#103", sek_ret0_ },
    { "WSOCK32.dll", "#108", sek_ret0_ },

    { 0 }
};

__attribute__((constructor(105))) static void sekiro_compat_init(void)
{
    w64_register(sekiro_compat_exports);
}
