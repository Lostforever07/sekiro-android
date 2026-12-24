/*
 * w64_jit.c - Clean-room bridge between the Win64 runtime (CPU / eh64 / HLE / DXVK COM)
 * and the on-device Cranelift ARM64/x86-64 JIT backend (libsottrjit.a / jit/).
 *
 * Compiled when W64_LAZY_JIT=1 (zero statically lifted game code in the APK).
 */
#ifdef W64_LAZY_JIT
#define _GNU_SOURCE
#include "w64.h"
#include "eh64.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- exact C ABI matching jit/src/cpu.rs ---- */
#define SE_OK 0
#define SE_RETURN_PREDICTION_CAP64 256

typedef struct {
    uint64_t base, size;
    uint8_t *data;
    int32_t writable, _pad;
} SeRegion;

typedef struct {
    uint64_t guest_return, guest_rsp_after;
    void *host_continuation;
} SeReturnPrediction64;

typedef struct SeCpu SeCpu;
typedef int32_t (*SeDispatchFn64)(SeCpu *, uint64_t);
typedef int32_t (*SeNtFn64)(SeCpu *);
typedef int32_t (*SeCpuidFn64)(void *, uint32_t, uint32_t, uint32_t *);
typedef int32_t (*SeXgetbvFn64)(void *, uint32_t, uint64_t *);

struct SeCpu {
    uint64_t r[16];
    uint64_t rip;
    uint64_t flags;
    uint64_t defined_flags;
    uint8_t  xmm[16][16];
    SeRegion *regions;
    size_t   region_count;
    uint64_t steps;
    uint64_t step_limit;
    int32_t  error;
    int32_t  _pad0;
    SeDispatchFn64 dispatch;
    uint32_t call_depth;
    uint32_t call_limit;
    uint64_t gs_base;
    void    *platform_context;
    SeCpuidFn64  cpuid;
    SeXgetbvFn64 xgetbv;
    uint32_t last_error;
    uint32_t mxcsr;
    void    *execution_context;
    void    *safepoint;
    SeReturnPrediction64 return_predictions[SE_RETURN_PREDICTION_CAP64];
    uint32_t return_prediction_depth;
    uint32_t return_prediction_overflow;
    uint64_t return_prediction_hits;
    uint64_t return_prediction_misses;
    void    *region_gate;
    size_t  *region_count_shared;
};

_Static_assert(sizeof(SeCpu) == 6704, "SeCpu size mismatch with jit/src/cpu.rs");
_Static_assert(offsetof(SeCpu, rip) == 128, "SeCpu.rip offset mismatch");
_Static_assert(offsetof(SeCpu, xmm) == 152, "SeCpu.xmm offset mismatch");
_Static_assert(offsetof(SeCpu, dispatch) == 448, "SeCpu.dispatch offset mismatch");
_Static_assert(offsetof(SeCpu, gs_base) == 464, "SeCpu.gs_base offset mismatch");
_Static_assert(offsetof(SeCpu, mxcsr) == 500, "SeCpu.mxcsr offset mismatch");

/* Rust exports from jit/src/lib.rs */
extern void w64_jit_set_eh_hook(void *eh_call_fn);
extern void w64_jit_prepare_hash(const uint8_t *image_bytes, size_t image_size);
extern int32_t w64_jit_init(uint64_t image_base, const uint8_t *image_bytes, size_t image_size, const char *cache_dir, uint64_t runtime_entry);
extern int32_t w64_jit_add_image(uint64_t image_base, const uint8_t *image_bytes, size_t image_size, uint64_t runtime_entry);
extern int32_t w64_jit_call(SeCpu *c, uint64_t target);
extern int32_t w64_jit_call_raw(SeCpu *c, uint64_t target);
extern void w64_jit_stats(uint64_t *compiled_out, uint64_t *cached_out);

extern void dispatch(CPU *c, uint64_t target);
extern int w64_native_call_fast_r(uint64_t *r, const void *xmm, uint64_t fn);
extern int w64_hle_is_no_xmm(uint64_t target);

/* ---- register sync between w64 CPU and Cranelift SeCpu ---- */
static inline void sync_w64_to_se(SeCpu *sc, const CPU *c)
{
    memcpy(sc->r, &c->rax, 16 * sizeof(uint64_t));
    sc->rip = c->rip;
    uint64_t fl = 2;
    if (c->cf) fl |= 1;
    if (c->pf) fl |= 4;
    if (c->af) fl |= 16;
    if (c->zf) fl |= 64;
    if (c->sf) fl |= 128;
    if (c->of) fl |= 2048;
    sc->flags = fl;
    sc->defined_flags = 0x8D5;
    memcpy(sc->xmm, c->xmm, 16 * 16);
    sc->mxcsr = c->mxcsr ? c->mxcsr : 0x1F80u;
    sc->gs_base = (uint64_t)(uintptr_t)w64_teb;
}

static inline void sync_se_to_w64(CPU *c, const SeCpu *sc)
{
    memcpy(&c->rax, sc->r, 16 * sizeof(uint64_t));
    c->rip = sc->rip;
    uint64_t fl = sc->flags;
    c->cf = (fl & 1) != 0;
    c->pf = (fl & 4) != 0;
    c->af = (fl & 16) != 0;
    c->zf = (fl & 64) != 0;
    c->sf = (fl & 128) != 0;
    c->of = (fl & 2048) != 0;
    memcpy(c->xmm, sc->xmm, 16 * 16);
    c->mxcsr = sc->mxcsr;
}

/* Match AOT do_cpuid() in cpu64.h (baseline x86-64 + SSE2, ECX=0) so Unity 6, IL2CPP,
 * CRT, and Burst take the exact verified baseline 128-bit SSE2 paths without SSE4.2/AVX. */
static int32_t se_cpuid_cb(void *ctx, uint32_t leaf, uint32_t subleaf, uint32_t *out)
{
    (void)ctx; (void)subleaf;
    out[0] = out[1] = out[2] = out[3] = 0;
    switch (leaf) {
    case 0:
        out[0] = 1;
        out[1] = 0x756e6547u; /* "Genu" */
        out[3] = 0x49656e69u; /* "ineI" */
        out[2] = 0x6c65746eu; /* "ntel" */
        break;
    case 1:
        out[0] = 0x000306A9u;
        out[1] = 0x00040800u;
        /* UE5.4 checks CPUID leaf 1 ECX bit 20 (SSE4.2) in FWindowsPlatformMisc::PlatformPreInit.
         * Keep SSSE3/SSE4.1/AVX disabled so libpng/zlib/CRT stay on verified SSE2 paths. */
        out[2] = (1u << 13); /* CMPXCHG16B only; keep SSE4.2 off so MSVC CRT stays on verified SSE2 paths */
        out[3] = (1u << 0) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 11)
               | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
        break;
    case 0x80000000u:
        out[0] = 0x80000001u;
        break;
    case 0x80000001u:
        out[2] = 1u;
        out[3] = (1u << 29) | (1u << 20) | (1u << 11);
        break;
    default:
        break;
    }
    return 1;
}

static int32_t se_xgetbv_cb(void *ctx, uint32_t xcr, uint64_t *out)
{
    (void)ctx;
    *out = (xcr == 0) ? 0x3ull : 0ull; /* x87 + SSE */
    return 1;
}

/* Called by Cranelift JIT when a guest CALL/JMP lands outside PE images
 * (HLE sentinels 0xE5E3xxxx, DXVK native COM vtables, or return sentinel 0). */
static int32_t se_dispatch_bridge(SeCpu *sc, uint64_t target)
{
    uint64_t ret_addr = rd64(sc->r[4]);
    if (__builtin_expect(!W64_IS_SENTINEL(target), 1)) {
        if (__builtin_expect(w64_native_call_fast_r(sc->r, sc->xmm, target), 1)) {
            sc->rip = ret_addr;
            return SE_OK;
        }
    } else if (__builtin_expect(w64_hle_is_no_xmm(target), 1)) {
        /* Perf #50: leaf integer Win32 HLE call - skip 512-byte XMM copy + flag pack/unpack. */
        CPU *c = (CPU *)sc->execution_context;
        if (!c) c = w64_cpu();
        memcpy(&c->rax, sc->r, 16 * sizeof(uint64_t));
        c->rip = sc->rip;
        dispatch(c, target);
        memcpy(sc->r, &c->rax, 16 * sizeof(uint64_t));
        sc->rip = ret_addr;
        return SE_OK;
    }
    CPU *c = (CPU *)sc->execution_context;
    if (!c) c = w64_cpu();
    sync_se_to_w64(c, sc);
    dispatch(c, target);
    sync_w64_to_se(sc, c);
    sc->rip = ret_addr;
    return SE_OK;
}

/* C++ EH3/EH4 landing-pad wrapper invoked by Cranelift JIT ONLY for functions whose .pdata
 * unwind info has UNW_FLAG_EHANDLER or UNW_FLAG_UHANDLER (~3% of functions). */
static int32_t w64_jit_eh_call(SeCpu *sc, uint64_t func_va, SeNtFn64 func)
{
    es3_ehframe_t ef;
    jmp_buf jb;
    uint32_t saved_depth = sc->call_depth;
    uint64_t resume_pc = 0;
    es3_eh_push(&ef, func_va, &jb);
    for (;;) {
        if (_setjmp(jb) == 0) {
            int32_t rc = resume_pc ? w64_jit_call_raw(sc, resume_pc) : func(sc);
            es3_eh_pop(&ef);
            return rc;
        }
        /* es3_eh_throw caught an exception in func_va and unwound w64 CPU *c! */
        CPU *c = (CPU *)sc->execution_context;
        if (!c) c = w64_cpu();
        sc->call_depth = saved_depth;
        sc->error = SE_OK;
        sync_w64_to_se(sc, c);
        resume_pc = ef.resume;
    }
}


static void sekiro_patch_cb_off(uint64_t base, size_t img_size, uint32_t rva, const char *name)
{
    if (rva + 9 > img_size) return;
    static const uint8_t k_expect[9] = { 0x41, 0x80, 0x38, 0x00, 0x0f, 0x95, 0xc0, 0x88, 0x02 };
    uint8_t *p = (uint8_t *)(uintptr_t)(base + rva);
    if (memcmp(p, k_expect, 9) != 0) {
        fprintf(stderr, "[gfx-patch] skip %s rva=0x%x (pattern mismatch)\n", name, rva);
        return;
    }
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    uintptr_t page = (uintptr_t)p & ~((uintptr_t)pgsz - 1);
    size_t len = (((uintptr_t)p + 9) - page + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[gfx-patch] mprotect rw failed for %s\n", name);
        return;
    }
    p[4] = 0x31; p[5] = 0xc0; p[6] = 0x90;
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    fprintf(stderr, "[gfx-patch] TRUE OFF %s rva=0x%x\n", name, rva);
}

static void sekiro_patch_ret_fn(uint64_t base, size_t img_size, uint32_t rva, const uint8_t *sig, size_t sig_len, const char *label)
{
    if ((size_t)rva + sig_len > img_size) return;
    uint8_t *fn = (uint8_t *)(uintptr_t)(base + rva);
    if (memcmp(fn, sig, sig_len) != 0) {
        fprintf(stderr, "[gfx-patch] skip %s rva=0x%x (sig mismatch)\n", label, rva);
        return;
    }
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    uintptr_t pg = (uintptr_t)fn & ~((uintptr_t)pgsz - 1);
    size_t ln = (((uintptr_t)fn + 1) - pg + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
    if (mprotect((void *)pg, ln, PROT_READ | PROT_WRITE) == 0) {
        fn[0] = 0xc3;
        mprotect((void *)pg, ln, PROT_READ | PROT_EXEC);
        fprintf(stderr, "[gfx-patch] RET %s rva=0x%x\n", label, rva);
    }
}

static void sekiro_patch_grass(uint64_t base, size_t img_size)
{
    const char *gm = getenv("W64_GRASS_MODE");
    if (!gm || !*gm || strcmp(gm, "100") == 0) return;
    int off = (strcmp(gm, "off") == 0);
    int half = (strcmp(gm, "50") == 0);
    if (!off && !half) return;
    const uint32_t rva = 0xf8c5a0;
    if ((size_t)rva + 16 > img_size) return;
    uint8_t *p = (uint8_t *)(uintptr_t)(base + rva);
    static const uint8_t k_orig[11] = {
        0x48,0x8b,0xc1, 0x48,0x8b,0x49,0x20, 0x48,0xff,0x60,0x28
    };
    if (memcmp(p, k_orig, 11) != 0) {
        fprintf(stderr, "[gfx-patch] skip Grass rva=0x%x (pattern mismatch)\n", rva);
        return;
    }
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    uintptr_t page = (uintptr_t)p & ~((uintptr_t)pgsz - 1);
    size_t len = (((uintptr_t)p + 16) - page + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[gfx-patch] mprotect rw failed for Grass\n");
        return;
    }
    if (off) {
        p[0] = 0xc3;
        fprintf(stderr, "[gfx-patch] GRASS OFF rva=0x%x\n", rva);
        static const uint8_t k_disp[11] = { 0x48,0x89,0x5c,0x24,0x18,0x48,0x89,0x6c,0x24,0x20,0x56 };
        sekiro_patch_ret_fn(base, img_size, 0xfb1a80, k_disp, sizeof(k_disp), "GRASS_DISP_DRAW");
    } else {
        static const uint8_t k_half[16] = {
            0x48,0x8b,0xc1, 0xa8,0x80, 0x74,0x01, 0xc3,
            0x48,0x8b,0x49,0x20, 0x48,0xff,0x60,0x28
        };
        memcpy(p, k_half, 16);
        fprintf(stderr, "[gfx-patch] GRASS 50%% rva=0x%x\n", rva);
        static const uint8_t k_bb[10] = { 0x40,0x55,0x57,0x41,0x56,0x48,0x8d,0x6c,0x24,0xb9 };
        static const uint8_t k_ft[10] = { 0x40,0x55,0x53,0x56,0x48,0x8d,0x6c,0x24,0xb9,0x48 };
        sekiro_patch_ret_fn(base, img_size, 0xfa8160, k_bb, sizeof(k_bb), "GRASS_BILLBOARD_DRAW");
        sekiro_patch_ret_fn(base, img_size, 0xfabe00, k_ft, sizeof(k_ft), "GRASS_FLATTUFT_DRAW");
    }
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
}

static void sekiro_patch_cloth(uint64_t base, size_t img_size)
{
    const char *cm = getenv("W64_CLOTH_OFF");
    if (!cm || strcmp(cm, "1") != 0) return;
    const uint32_t rva = 0x1046d10;
    if ((size_t)rva + 16 > img_size) return;
    uint8_t *p = (uint8_t *)(uintptr_t)(base + rva);
    static const uint8_t k_orig[11] = {
        0x48,0x8b,0xc1, 0x48,0x8b,0x49,0x20, 0x48,0xff,0x60,0x28
    };
    if (memcmp(p, k_orig, 11) != 0) {
        fprintf(stderr, "[gfx-patch] skip Cloth rva=0x%x (pattern mismatch)\n", rva);
        return;
    }
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    uintptr_t page = (uintptr_t)p & ~((uintptr_t)pgsz - 1);
    size_t len = (((uintptr_t)p + 16) - page + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[gfx-patch] mprotect rw failed for Cloth\n");
        return;
    }
    p[0] = 0xc3;
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    fprintf(stderr, "[gfx-patch] CLOTH OFF rva=0x%x\n", rva);
}


static void sekiro_patch_gfx_callbacks(uint64_t base, size_t img_size)
{
    const char *preset = getenv("W64_GFX_PRESET");
    const char *e_cgfx = getenv("W64_CUSTOM_GFX");
    int cv[13] = {0,0,0,0,0,0,0,0,0,0,0,0,0};
    if (preset && strcmp(preset, "low") == 0) {
        /* Performance (Low): TRUE OFF all optional engine effects (Water stays playable). */
    } else if (preset && strcmp(preset, "custom") == 0 && e_cgfx && *e_cgfx) {
        if (sscanf(e_cgfx, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                   &cv[0],&cv[1],&cv[2],&cv[3],&cv[4],&cv[5],&cv[6],
                   &cv[7],&cv[8],&cv[9],&cv[10],&cv[11],&cv[12]) != 13) return;
    } else {
        return;
    }
    if (cv[1]  == 0) sekiro_patch_cb_off(base, img_size, 0xf7da50, "AA");
    if (cv[3]  == 0) sekiro_patch_cb_off(base, img_size, 0xf7dae0, "DOF");
    if (cv[4]  == 0) sekiro_patch_cb_off(base, img_size, 0xf7da00, "MotionBlur");
    if (cv[2]  == 0 && img_size > 0xf807b0ULL + 10) {
        uint8_t *fn = (uint8_t *)(uintptr_t)(base + 0xf807b0ULL);
        static const uint8_t sig[10] = { 0x41,0x80,0x39,0x00,0x0f,0x95,0xc0,0x41,0x88,0x00 };
        if (memcmp(fn, sig, sizeof(sig)) == 0) {
            long pgsz = sysconf(_SC_PAGESIZE);
            if (pgsz <= 0) pgsz = 4096;
            uintptr_t pg = (uintptr_t)fn & ~((uintptr_t)pgsz - 1);
            size_t ln = (((uintptr_t)fn + 10) - pg + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
            if (mprotect((void *)pg, ln, PROT_READ | PROT_WRITE) == 0) {
                fn[4] = 0x31; fn[5] = 0xc0; fn[6] = 0x90;
                mprotect((void *)pg, ln, PROT_READ | PROT_EXEC);
                fprintf(stderr, "[gfx-patch] TRUE OFF SSAO rva=0xf807b0\n");
            }
        }
    }
    if (cv[5]  == 0) {
        sekiro_patch_cb_off(base, img_size, 0xf7da80, "Shadows");
        static const uint8_t k_csm[6]   = {0x48,0x8b,0xc4,0x55,0x56,0x57};
        static const uint8_t k_dls[7]   = {0x48,0x8b,0xc4,0x55,0x57,0x41,0x56};
        static const uint8_t k_sss[14]  = {0x48,0x8b,0xc4,0x48,0x83,0xec,0x58,0x80,0xb9,0xb0,0x00,0x00,0x00,0x00};
        static const uint8_t k_sgsh[7]  = {0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x08};
        sekiro_patch_ret_fn(base, img_size, 0x205bf0, k_csm,  sizeof(k_csm),  "SHADOW_CASCADED");
        sekiro_patch_ret_fn(base, img_size, 0x274670, k_dls,  sizeof(k_dls),  "SHADOW_DYN_LIGHT");
        sekiro_patch_ret_fn(base, img_size, 0x27fb00, k_sss,  sizeof(k_sss),  "SHADOW_SCREEN_SPACE");
        sekiro_patch_ret_fn(base, img_size, 0x37abd0, k_sgsh, sizeof(k_sgsh), "SHADOW_SG_SCENE");
    }
    if (cv[7]  == 0 && img_size > 0xf80720ULL + 30) {
        uint8_t *fn = (uint8_t *)(uintptr_t)(base + 0xf80720ULL);
        static const uint8_t sig[30] = {
            0x41,0x80,0x39,0x00,0x0f,0x95,0xc0,0x41,0x88,0x00,
            0x41,0x80,0x79,0x01,0x00,0x0f,0x95,0xc0,0x41,0x88,0x40,0x01,
            0x41,0x80,0x79,0x02,0x00,0x0f,0x95,0xc0
        };
        if (memcmp(fn, sig, sizeof(sig)) == 0) {
            long pgsz = sysconf(_SC_PAGESIZE);
            if (pgsz <= 0) pgsz = 4096;
            uintptr_t pg = (uintptr_t)fn & ~((uintptr_t)pgsz - 1);
            size_t ln = (((uintptr_t)fn + 30) - pg + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
            if (mprotect((void *)pg, ln, PROT_READ | PROT_WRITE) == 0) {
                fn[4] = 0x31; fn[5] = 0xc0; fn[6] = 0x90;
                fn[15] = 0x31; fn[16] = 0xc0; fn[17] = 0x90;
                fn[27] = 0x31; fn[28] = 0xc0; fn[29] = 0x90;
                mprotect((void *)pg, ln, PROT_READ | PROT_EXEC);
                fprintf(stderr, "[gfx-patch] TRUE OFF Effects rva=0xf80720\n");
            }
        }
    }
    if (cv[6]  == 0 && img_size > 0xf7d920ULL + 24) {
        uint8_t *fn = (uint8_t *)(uintptr_t)(base + 0xf7d920ULL);
        static const uint8_t sig[24] = {
            0x41,0x8b,0x00,0x89,0x02,0x41,0x80,0x78,
            0x04,0x00,0x0f,0x95,0xc0,0x88,0x42,0x04,
            0x41,0x80,0x78,0x05,0x00,0x0f,0x95,0xc0
        };
        if (memcmp(fn, sig, sizeof(sig)) == 0) {
            long pgsz = sysconf(_SC_PAGESIZE);
            if (pgsz <= 0) pgsz = 4096;
            uintptr_t pg = (uintptr_t)fn & ~((uintptr_t)pgsz - 1);
            size_t ln = (((uintptr_t)fn + 24) - pg + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
            if (mprotect((void *)pg, ln, PROT_READ | PROT_WRITE) == 0) {
                fn[10] = 0x31; fn[11] = 0xc0; fn[12] = 0x90;
                fn[21] = 0x31; fn[22] = 0xc0; fn[23] = 0x90;
                mprotect((void *)pg, ln, PROT_READ | PROT_EXEC);
                fprintf(stderr, "[gfx-patch] TRUE OFF Lighting rva=0xf7d920\n");
            }
        }
    }
    if (cv[8]  == 0) sekiro_patch_cb_off(base, img_size, 0xf7d9f0, "Decals");
    if (cv[9]  == 0) {
        sekiro_patch_cb_off(base, img_size, 0xf7d950, "Reflections");
        static const uint8_t k_env[8] = {0x48,0x83,0xec,0x48,0x4c,0x89,0x41,0x28};
        sekiro_patch_ret_fn(base, img_size, 0x37ae40, k_env, sizeof(k_env), "ENVMAP_SG_SCENE");
    }
/* Water (cv[10]) intentionally untouched so water rendering/physics never break. */
    if (cv[11] == 0) sekiro_patch_cb_off(base, img_size, 0xf7da60, "Shaders");
    if (cv[12] == 0 && img_size > 0xf7d9b0ULL + 17) {
        uint8_t *fn = (uint8_t *)(uintptr_t)(base + 0xf7d9b0ULL);
        static const uint8_t sig[16] = {
            0x41,0x80,0x38,0x00,0x0f,0x95,0xc0,0x88,
            0x02,0x41,0x80,0x78,0x01,0x00,0x0f,0x95
        };
        if (memcmp(fn, sig, sizeof(sig)) == 0) {
            long pgsz = sysconf(_SC_PAGESIZE);
            if (pgsz <= 0) pgsz = 4096;
            uintptr_t pg = (uintptr_t)fn & ~((uintptr_t)pgsz - 1);
            size_t ln = (((uintptr_t)fn + 17) - pg + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
            if (mprotect((void *)pg, ln, PROT_READ | PROT_WRITE) == 0) {
                fn[4] = 0x31; fn[5] = 0xc0; fn[6] = 0x90;
                fn[14] = 0x31; fn[15] = 0xc0; fn[16] = 0x90;
                mprotect((void *)pg, ln, PROT_READ | PROT_EXEC);
                fprintf(stderr, "[gfx-patch] TRUE OFF Volumetric rva=0xf7d9b0\n");
            }
        }
    }
}


static void sekiro_patch_far_detail(uint64_t base, size_t img_size)
{
    int want_off = 0;
    const char *preset = getenv("W64_GFX_PRESET");
    const char *e_cgfx = getenv("W64_CUSTOM_GFX");
    if (preset && strcmp(preset, "custom") == 0 && e_cgfx && *e_cgfx) {
        int cv[13] = {1,1,0,0,0,1,1,1,1,1,1,1,0};
        if (sscanf(e_cgfx, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                   &cv[0],&cv[1],&cv[2],&cv[3],&cv[4],&cv[5],&cv[6],
                   &cv[7],&cv[8],&cv[9],&cv[10],&cv[11],&cv[12]) == 13) {
            want_off = (cv[8] == 0) ? 1 : 0;
        }
    } else if (preset && strcmp(preset, "low") == 0) {
        want_off = 1;
    } else {
        const char *e_lod = getenv("W64_GFX_LOD_LOW");
        if (e_lod && e_lod[0] == '1') want_off = 1;
    }
    if (!want_off) return;
    /* Verified sekiro.exe constructor at 0x1aa91c..0x1aa93b (right after memset(rdi+0x3d0, 0, 0xfa0)):
     * sets [rdi+0x3ec]=1.0f, [rdi+0x3f1]=1 (ForceOverrideDrawDist), [rdi+0x3f4]=50.0f (OverrideDrawDist). */
    const uint32_t rva = 0x1aa91c;
    if ((size_t)rva + 31 > img_size) return;
    uint8_t *p = (uint8_t *)(uintptr_t)(base + rva);
    static const uint8_t k_orig[31] = {
        0x40,0x88,0xb7,0xe8,0x03,0x00,0x00,
        0xc7,0x87,0xec,0x03,0x00,0x00,0x00,0x00,0x80,0x3f,
        0x66,0x89,0xb7,0xf0,0x03,0x00,0x00,
        0x48,0x89,0xb7,0xf4,0x03,0x00,0x00
    };
    if (memcmp(p, k_orig, sizeof(k_orig)) != 0) {
        fprintf(stderr, "[gfx-patch] skip FarDetail rva=0x%x (sig mismatch)\n", rva);
        return;
    }
    float far_dist = 35.0f;
    const char *e_fd = getenv("W64_FAR_DIST");
    if (e_fd && *e_fd) {
        float v = (float)atof(e_fd);
        if (v >= 15.0f && v <= 200.0f) far_dist = v;
    }
    uint8_t k_far[31] = {
        0xc7,0x87,0xec,0x03,0x00,0x00,0x00,0x00,0x80,0x3f,  /* [rdi+0x3ec] = 1.0f */
        0xc6,0x87,0xf1,0x03,0x00,0x00,0x01,                 /* [rdi+0x3f1] = 1 (ForceOverrideDrawDist) */
        0xc7,0x87,0xf4,0x03,0x00,0x00,0x00,0x00,0x48,0x42,  /* [rdi+0x3f4] = far_dist */
        0x90,0x90,0x90,0x90
    };
    memcpy(k_far + 23, &far_dist, 4);
    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0) pgsz = 4096;
    uintptr_t page = (uintptr_t)p & ~((uintptr_t)pgsz - 1);
    size_t len = (((uintptr_t)p + 31) - page + (size_t)pgsz - 1) & ~((size_t)pgsz - 1);
    if (mprotect((void *)page, len, PROT_READ | PROT_WRITE) != 0) {
        fprintf(stderr, "[gfx-patch] mprotect rw failed for FarDetail\n");
        return;
    }
    memcpy(p, k_far, sizeof(k_far));
    mprotect((void *)page, len, PROT_READ | PROT_EXEC);
    fprintf(stderr, "[gfx-patch] FAR DETAIL OFF (%.0fm draw-dist override) rva=0x%x\n", far_dist, rva);
}

static int g_jit_ready;

int w64_jit_setup(const char *userdir)
{
    if (g_nmods <= 0) return -1;
    char cdir[1200];
    snprintf(cdir, sizeof cdir, "%s/aot_cache", userdir && *userdir ? userdir : ".");
    mkdir(cdir, 0777);
    /* Hash clean PE first so <pe_sha16> stays constant, then patch BEFORE
     * w64_jit_init so AOT precompiles the bypassed patched functions cleanly. */
    w64_jit_prepare_hash((const uint8_t *)(uintptr_t)g_mods[0].base, (size_t)g_mods[0].size);
    sekiro_patch_gfx_callbacks(g_mods[0].base, (size_t)g_mods[0].size);
    sekiro_patch_far_detail(g_mods[0].base, (size_t)g_mods[0].size);
    sekiro_patch_grass(g_mods[0].base, (size_t)g_mods[0].size);
    sekiro_patch_cloth(g_mods[0].base, (size_t)g_mods[0].size);
    w64_jit_set_eh_hook((void *)(uintptr_t)w64_jit_eh_call);
    if (w64_jit_init(g_mods[0].base, (const uint8_t *)(uintptr_t)g_mods[0].base,
                     (size_t)g_mods[0].size, cdir, g_mods[0].entry) != 0) {
        w64_log("[jit] w64_jit_init failed");
        return -1;
    }
    for (int i = 1; i < g_nmods; i++) {
        if (w64_jit_add_image(g_mods[i].base, (const uint8_t *)(uintptr_t)g_mods[i].base,
                              (size_t)g_mods[i].size, g_mods[i].entry) != 0) {
            w64_log("[jit] w64_jit_add_image failed for %s", g_mods[i].spec->name);
            return -1;
        }
    }
    uint64_t comp = 0, cached = 0;
    w64_jit_stats(&comp, &cached);
    w64_log("[aot] AOT-only ready (%d PE images, %llu cached functions from %s)",
            g_nmods, (unsigned long long)cached, cdir);
    g_jit_ready = 1;
    return 0;
}

static __thread SeCpu *t_secpu;
static __thread SeCpu *t_active_secpu;

typedef struct w64_sj_frame {
    struct w64_sj_frame *prev;
    jmp_buf jb;
    es3_ehframe_t *saved_eh;
    uint64_t resume_pc;
} w64_sj_frame_t;
static __thread w64_sj_frame_t *t_sj_frame;

int w64_jit_longjmp(CPU *c, uint64_t target_rip)
{
    (void)c;
    if (!t_sj_frame) return 0;
    t_sj_frame->resume_pc = target_rip;
    _longjmp(t_sj_frame->jb, 1);
    return 1;
}

void w64_jit_sync_fault(CPU *c)
{
    if (c && t_active_secpu) sync_se_to_w64(c, t_active_secpu);
}

int w64_jit_dispatch(CPU *c, uint64_t target)
{
    if (!g_jit_ready) return 0;
    SeCpu *sc = t_secpu;
    SeCpu *volatile prev_active = t_active_secpu;
    int nested = (sc != NULL);
    SeCpu local_sc;
    if (!sc) {
        sc = calloc(1, sizeof(SeCpu));
        t_secpu = sc;
    } else {
        /* Nested host->guest callback (e.g. WndProc, TLS callback, catch funclet):
         * use a fresh frame-local SeCpu so outer SeCpu call_depth/error stay intact. */
        memset(&local_sc, 0, sizeof local_sc);
        sc = &local_sc;
    }
    SeCpu *volatile sc_v = sc;
    CPU *volatile c_v = c;
    volatile uint64_t entry_ret = c->rsp ? rd64(c->rsp) : 0;

    sc->dispatch = se_dispatch_bridge;
    sc->cpuid = se_cpuid_cb;
    sc->xgetbv = se_xgetbv_cb;
    sc->call_limit = 16384;
    sc->step_limit = UINT64_MAX;
    sc->error = SE_OK;
    sc->execution_context = c;
    sync_w64_to_se(sc, c);
    t_active_secpu = sc;

    w64_sj_frame_t sj;
    sj.prev = t_sj_frame;
    sj.saved_eh = es3_eh_get_top();
    sj.resume_pc = 0;
    t_sj_frame = &sj;

    int32_t rc;
    if (_setjmp(sj.jb) == 0) {
        rc = w64_jit_call(sc_v, target);
    } else {
        /* Guest longjmp() unwound across host/JIT stack frames: restore EH top,
         * sync restored Win64 regs into SeCpu, and resume guest execution cleanly
         * (including stepping back up guest callers on RET until entry_ret). */
        es3_eh_set_top(sj.saved_eh);
        sc_v->call_depth = 0;
        sc_v->error = SE_OK;
        sc_v->return_prediction_depth = 0;
        sync_w64_to_se(sc_v, c_v);
        t_active_secpu = sc_v;
        uint64_t next_pc = sj.resume_pc;
        rc = SE_OK;
        while (rc == SE_OK && next_pc != entry_ret && next_pc != 0) {
            rc = w64_jit_call_raw(sc_v, next_pc);
            next_pc = sc_v->rip;
        }
    }

    t_sj_frame = sj.prev;
    t_active_secpu = prev_active;
    sync_se_to_w64(c_v, sc_v);
    (void)nested;
    if (rc != SE_OK) {
        w64_fatal(c_v, "[jit] execution error rc=%d err=%d target=%#llx rip=%#llx",
                  rc, sc_v->error, (unsigned long long)target, (unsigned long long)sc_v->rip);
    }
    return 1;
}
#endif /* W64_LAZY_JIT */
