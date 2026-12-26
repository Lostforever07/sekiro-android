/*
 * native_call.c - guest calls into native objects, and the d3d11/dxgi entry points.
 *
 * The guest is identity-mapped, so the COM objects DXVK creates are directly usable by the
 * recompiled game: same memory, and the COM layout (vtable pointer first, methods in declaration
 * order, `this` first) is the same in the Win64 and the native ABI. Only the call itself differs:
 * the guest's `call [rax+N]` lands in dispatch() with a host code address, which forwards it here.
 *
 * Arguments are moved from the Win64 registers/stack to native ones. Integer and pointer
 * arguments map positionally (the native callee ignores surplus ones), so every method is called
 * through one 14-argument prototype - except the few with float arguments or a float result, and
 * the DXGI descriptions whose WCHAR strings are 4 bytes wide in DXVK native. Those are found once
 * per method address (hp_native_classify in gfx/hp_d3d11.cpp) and remembered.
 */
#define _GNU_SOURCE
#include "w64.h"
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <time.h>
#if defined(__ANDROID__) && defined(__aarch64__)
#include <ucontext.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

extern uint64_t w64_jit_lookup_host_pc(size_t host_pc, size_t *off_out);

int hp_native_classify(void *self, uint64_t fn);                       /* gfx/hp_d3d11.cpp */
int32_t hp_native_desc_call(int kind, void *self, uint64_t fn, void *out);
uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t *a);
int32_t hp_native_present(int kind, void *self, uint64_t fn, uint32_t sync, uint32_t flags, const void *params);
int32_t hp_d3d11_create_device(void *adapter, uint32_t driver, uint32_t flags, const void *levels, uint32_t nlevels,
                               uint32_t sdk, void **device, void *level, void **context);
int32_t hp_dxgi_create_factory(uint32_t flags, const void *riid, void **out);

enum { NK_UNKNOWN = 0, NK_GENERIC, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD, NK_PRESENT, NK_PRESENT1, NK_CREATE_SC, NK_CREATE_SC_HWND, NK_RESIZE_BUFFERS, NK_REG4, NK_REG8, NK_DESC_FIRST = 16,
       NK_STATE_VS = 60, NK_STATE_PS, NK_STATE_GS, NK_STATE_CS, NK_STATE_HS, NK_STATE_DSS, NK_STATE_IL, NK_STATE_TOPO, NK_STATE_RS, NK_STATE_DS, NK_STATE_BS, NK_STATE_IB,
       NK_STATE_VSCB, NK_STATE_PSCB, NK_STATE_GSCB, NK_STATE_CSCB, NK_STATE_HSCB, NK_STATE_DSCB,
       NK_STATE_VSSMP, NK_STATE_PSSMP, NK_STATE_GSSMP, NK_STATE_CSSMP, NK_STATE_HSSMP, NK_STATE_DSSMP,
       NK_STATE_PSSRV, NK_STATE_VSSRV, NK_STATE_GSSRV, NK_STATE_CSSRV, NK_STATE_HSSRV, NK_STATE_DSSRV,
       NK_STATE_VP, NK_STATE_SCISSOR, NK_STATE_OMRT,
       NK_DRAW_IDX, NK_DRAW,
       NK_STATE_CLEAR, NK_STATE_EXEC_CL,
       NK_STATE_VSCB1, NK_STATE_PSCB1, NK_STATE_GSCB1, NK_STATE_CSCB1, NK_STATE_OMRT_UAV, NK_STATE_CSUAV, NK_DRAW_IDXI, NK_DRAW_INST, NK_STATE_VB,
       NK_UNMAP, NK_CLEAR_RTV, NK_COPY_RES, NK_DISPATCH, NK_BEGIN, NK_END, NK_FLUSH, NK_DISCARD, NK_SETPRED,
       NK_MAP, NK_UPD_SUB, NK_UPD_SUB1, NK_GET_DATA,
       NK_COUNT_MAX };

/* ---- the native images: code ranges (call targets), whole ranges (vtables) ----
 * dxvk-modern-v2 (adapted from ROTTR; its CI #36 device crash):
 * this used to register ONLY the image containing range_init.
 * That was correct while DXVK 1.9 was statically linked into the
 * game library (still true for the Linux host dev build);
 * DXVK 2.7.1 lives in libdxvk_dxgi.so + libdxvk_d3d11.so
 * (DT_NEEDED from libmain, so both are loaded before any libmain
 * code runs), and in ROTTR the first guest COM call --
 * IDXGIFactory::EnumAdapters(0, out), vtable slot 7, right after
 * CreateDXGIFactory succeeded -- died as "dispatch to unknown
 * guest address". The vtable check in kind_of() missed the same
 * way, so classification (float args, DXGI desc WCHAR conversion,
 * Present, fast context methods) would never have run either.
 *
 * Now every image that can own a guest-visible COM object is
 * registered: the game library itself (host COM shims, and the
 * whole of DXVK in the host build, where the anchors below
 * resolve into it and nothing else matches), each DXVK library
 * found by its DT_NEEDED anchor symbol, and any other loaded
 * libdxvk_*.so by name (belt and braces if an anchor ever resolves
 * to a PLT stub, and it picks up libdxvk_d3d10core.so if something
 * ever loads it -- today nothing does: no DT_NEEDED references it
 * and no D3D10 entry point is exposed to the guest, D3D10
 * interfaces live inside libdxvk_d3d11.so). Ranges come from
 * dl_iterate_phdr PT_LOAD spans, so ASLR, stripped symbols and
 * 16-KiB pages do not matter. Guest PE VAs and the HLE sentinel
 * range are reserved far from host mappings, so a host code
 * address can never be mistaken for guest code. */
#include "native_ranges.h"
/* Addresses only, never called through these declarations: the
 * anchors the game library is linked against (gfx/hp_d3d11.cpp
 * has the real prototypes). */
extern void D3D11CreateDevice(void);
extern void CreateDXGIFactory1(void);

static w64_native_range_t g_ranges[W64_NATIVE_RANGES_MAX];
static int g_nranges;
static int g_ranges_ready;          /* atomic: fast path reads it lock-free */
static pthread_once_t g_ranges_once = PTHREAD_ONCE_INIT;

static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size; (void)data;
    uint64_t lo = ~0ull, hi = 0, clo = ~0ull, chi = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type != PT_LOAD) continue;
        uint64_t a = info->dlpi_addr + p->p_vaddr, b = a + p->p_memsz;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
        if (p->p_flags & PF_X) { if (a < clo) clo = a; if (b > chi) chi = b; }
    }
    if (!chi) return 0;
    const char *path = info->dlpi_name ? info->dlpi_name : "";
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    uint64_t me = (uint64_t)(uintptr_t)&phdr_cb;
    uint64_t d3d11 = (uint64_t)(uintptr_t)&D3D11CreateDevice;
    uint64_t dxgi = (uint64_t)(uintptr_t)&CreateDXGIFactory1;
    const char *name = NULL;
    int is_dxvk = 0;
    if (me >= clo && me < chi) name = "libmain";
    else if (d3d11 >= clo && d3d11 < chi) { name = "libdxvk_d3d11.so"; is_dxvk = 1; }
    else if (dxgi >= clo && dxgi < chi) { name = "libdxvk_dxgi.so"; is_dxvk = 1; }
    else if (strstr(base, "libdxvk_")) { name = base; is_dxvk = 1; }
    if (name)
        g_nranges = w64_ranges_add(g_ranges, g_nranges, W64_NATIVE_RANGES_MAX,
                                   clo, chi, lo, hi, name, is_dxvk);
    return 0;
}
static void range_init_once(void)
{
    dl_iterate_phdr(phdr_cb, NULL);
    int own = 0, dxvk = 0;
    for (int i = 0; i < g_nranges; i++) { if (g_ranges[i].is_dxvk) dxvk++; else own++; }
    if (!own) w64_fatal(NULL, "native_call: own image not found");
    /* Sparse, once: the device log proves exactly which libraries
     * the COM bridge recognises before the guest calls into them,
     * and which backend this library is. */
    for (int i = 0; i < g_nranges; i++)
        w64_log_error("[dxvk] com range %s code %#llx-%#llx image %#llx-%#llx",
                      g_ranges[i].name,
                      (unsigned long long)g_ranges[i].code_lo, (unsigned long long)g_ranges[i].code_hi,
                      (unsigned long long)g_ranges[i].img_lo, (unsigned long long)g_ranges[i].img_hi);
#ifndef __ANDROID__
    w64_log_error("[dxvk] host dev build backend=dxvk-native-1.9 com ranges=%d", g_nranges);
    (void)dxvk;
#else
    w64_log_error("[dxvk] dxvk-only-v2 DXVK 2.7.1 com-libs=%d/2 ranges=%d winfg-gipa=1 cache=dxvk271",
                  dxvk, g_nranges);
    if (dxvk < 2)
        w64_log_error("[dxvk] dxvk-only-v2 FAILED com range registration: %d/2 DXVK libraries found; "
                      "guest COM calls into the missing library will not be recognised", dxvk);
#endif
    __atomic_store_n(&g_ranges_ready, 1, __ATOMIC_RELEASE);
}
static void range_init(void) { pthread_once(&g_ranges_once, range_init_once); }
/* gfx/dxvk_modern/hp_platform.cpp: register eagerly at DXVK wiring
 * time, so the ranges are in the log before the guest starts. */
void w64_native_ranges_init(void) { range_init(); }
int w64_native_code(uint64_t va)
{
    if (!__atomic_load_n(&g_ranges_ready, __ATOMIC_ACQUIRE)) range_init();
    /* lifted guest code never shares addresses with a host image */
    return w64_ranges_code(g_ranges, g_nranges, va);
}
int w64_native_image(uint64_t va)
{
    if (!__atomic_load_n(&g_ranges_ready, __ATOMIC_ACQUIRE)) range_init();
    return w64_ranges_image(g_ranges, g_nranges, va);
}

/* ---- method address -> kind, filled on first call ---- */
#define KBITS 14
static struct { uint64_t key; int kind; } g_kinds[1 << KBITS];
static pthread_mutex_t g_kmu = PTHREAD_MUTEX_INITIALIZER;
typedef struct {
    uint64_t ctx;
    uint32_t epoch;
    uint32_t valid;
    uint32_t topo;
    uint32_t stencil_ref;
    uint32_t ib_fmt;
    uint32_t ib_off;
    uint32_t bs_mask;
    uint32_t bs_fac[4];
    uint64_t vs, ps, gs, cs, hs, ds_sh, il, rs, dss, bs, ib;
    uint64_t vs_cb[14];
    uint32_t vs_cb_off[14], vs_cb_cnt[14];
    uint64_t ps_cb[14];
    uint32_t ps_cb_off[14], ps_cb_cnt[14];
    uint64_t gs_cb[14];
    uint32_t gs_cb_off[14], gs_cb_cnt[14];
    uint64_t cs_cb[14];
    uint32_t cs_cb_off[14], cs_cb_cnt[14];
    uint64_t hs_cb[14];
    uint64_t ds_cb[14];
    uint64_t vs_smp[16];
    uint64_t ps_smp[16];
    uint64_t gs_smp[16];
    uint64_t cs_smp[16];
    uint64_t hs_smp[16];
    uint64_t ds_smp[16];
    uint64_t ps_srv[32];
    uint64_t vs_srv[16];
    uint64_t gs_srv[16];
    uint64_t cs_srv[16];
    uint64_t hs_srv[16];
    uint64_t ds_srv[16];
    uint64_t ds_srv_fn, hs_srv_fn;
    uint16_t ds_srv_mask, hs_srv_mask;
    uint64_t vb[16];
    uint32_t vb_stride[16];
    uint32_t vb_off[16];
    uint32_t vp_cnt;
    uint32_t sc_cnt;
    uint32_t om_cnt;
    uint64_t om_dsv;
    uint64_t om_rtv[8];
    uint8_t  vp_data[4 * 24];
    uint8_t  sc_data[4 * 16];
    uint64_t hits, total;
    uint32_t miss[NK_COUNT_MAX];
} d3d_sc_t;

typedef struct {
    struct { uint64_t fn; int kind; } kcache[512]; /* ROTTR CI30: 64 collided among hot COM methods */
    d3d_sc_t sc;
} nc_tls_t;
static __thread nc_tls_t t_nc;
#define t_kcache (t_nc.kcache)
static int kind_of(CPU *c, uint64_t fn)
{
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 13)) & 511u;
    if (__builtin_expect(t_kcache[ci].fn == fn, 1)) return t_kcache[ci].kind;
    uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
    for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
        uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
        if (key == fn) { int kd = g_kinds[h].kind; t_kcache[ci].fn = fn; t_kcache[ci].kind = kd; return kd; }
        if (!key) break;
    }
    /* first call of this method: `this` is the object it is called on */
    int kind = NK_GENERIC;
    void *self = (void *)(uintptr_t)c->rcx;
    if (self && c->rcx > 0x10000 && w64_native_image(rd64(c->rcx))) kind = hp_native_classify(self, fn);
    if (kind <= 0) kind = NK_GENERIC;
    pthread_mutex_lock(&g_kmu);
    h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
    for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
        if (g_kinds[h].key == fn) break;
        if (!g_kinds[h].key) {
            g_kinds[h].kind = kind;
            __atomic_store_n(&g_kinds[h].key, fn, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&g_kmu);
    t_kcache[ci].fn = fn; t_kcache[ci].kind = kind;
    if (kind != NK_GENERIC && w64_trace) w64_log("[native] %#llx kind %d", (unsigned long long)fn, kind);
    return kind;
}

typedef uint64_t (*ncall4_t)(uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall6_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall7_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall8_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*ncall_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                            uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

/* Perf #54: Cache-line isolated epoch + single-TLS D3D11 redundant state filter
 * for BOTH immediate and deferred contexts (13 state setters + CB1 invalidation).
 * Zero cross-core false sharing on g_d3d_epoch; stats flushed only on Present or every 65536 calls. */
static _Atomic(void *) g_d3d11_imm_ctx = NULL;
static _Atomic uint32_t g_d3d_epoch __attribute__((aligned(64))) = 1;
static _Atomic uint64_t g_d3d_cur_ds = 0, g_d3d_cur_hs = 0;
static int w64_no_tess_srv_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("W64_D3D_NO_TESS_SRV"); v = (!e || e[0] != '0') ? 1 : 0; }
    return v;
}
static inline void w64_sc_inval_nonnull(uint64_t *arr, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (arr[i] != 0) arr[i] = ~0ull;
    }
}
static void w64_flush_deferred_srv(uint64_t ctx, uint64_t srv_fn, uint64_t *arr, uint16_t *mask) {
    uint16_t m = *mask;
    if (!m || !srv_fn) { *mask = 0; return; }
    *mask = 0;
    uint64_t tmp[16];
    for (uint32_t k = 0; k < 16; k++) {
        tmp[k] = (arr[k] == ~0ull) ? 0ull : arr[k];
    }
    uint32_t i = 0;
    while (i < 16) {
        if (!(m & (1u << i))) { i++; continue; }
        uint32_t j = i + 1;
        while (j < 16 && (m & (1u << j))) j++;
        ((ncall4_t)(uintptr_t)srv_fn)(ctx, i, j - i, (uint64_t)(uintptr_t)&tmp[i]);
        i = j;
    }
}
static _Atomic uint64_t g_sc_hits __attribute__((aligned(64))) = 0;
static _Atomic uint64_t g_sc_total = 0;
static _Atomic uint64_t g_nk_miss[NK_COUNT_MAX];
static int g_cb1_cache = -1;

static inline int w64_cb1_cache_on(void)
{
    if (__builtin_expect(g_cb1_cache < 0, 0)) {
        const char *e = getenv("W64_D3D_CB1_CACHE");
        g_cb1_cache = (!e || e[0] != '0') ? 1 : 0;
    }
    return g_cb1_cache;
}

static inline void w64_sc_flush_stats(d3d_sc_t *sc)
{
    if (sc->total) {
        atomic_fetch_add_explicit(&g_sc_hits, sc->hits, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_sc_total, sc->total, memory_order_relaxed);
        sc->hits = 0;
        sc->total = 0;
    }
    for (int i = 0; i < NK_COUNT_MAX; i++) {
        uint32_t m = sc->miss[i];
        if (m) {
            atomic_fetch_add_explicit(&g_nk_miss[i], (uint64_t)m, memory_order_relaxed);
            sc->miss[i] = 0;
        }
    }
}


/* Perf #68: Smart OMRT/UAV SRV invalidation.
 * Tracks static read-only texture SRVs (no RTV/DSV/UAV bind flags, non-STAGING) at
 * CreateShaderResourceView time. Per D3D11 spec, binding an RTV/DSV/UAV can NEVER auto-unbind
 * a read-only texture SRV, so keeping those slots warm in the state cache eliminates redundant
 * PSSetShaderResources/VSSetShaderResources/DSSetShaderResources re-binds after OMRT switches.
 * Hash collisions fail-safe to non-static (conservative invalidation). Killswitch: W64_SMART_OMRT=0. */
#define W64_SRV_TAB_SIZE 16384u
#define W64_SRV_TAB_MASK (W64_SRV_TAB_SIZE - 1u)
static _Atomic uint64_t g_srv_static_tab[W64_SRV_TAB_SIZE];
static _Atomic uint64_t g_omrt_kept __attribute__((aligned(64))) = 0;
static _Atomic uint64_t g_omrt_inval = 0;
static int g_smart_omrt = -1;

static inline int w64_smart_omrt_on(void)
{
    if (__builtin_expect(g_smart_omrt < 0, 0)) {
        const char *e = getenv("W64_SMART_OMRT");
        g_smart_omrt = (!e || e[0] != '0') ? 1 : 0;
    }
    return g_smart_omrt;
}

static inline uint32_t w64_srv_slot(uint64_t ptr)
{
    return (uint32_t)((ptr >> 4) ^ (ptr >> 18)) & W64_SRV_TAB_MASK;
}

void w64_srv_register(uint64_t srv, int is_static)
{
    if (!srv) return;
    uint32_t idx = w64_srv_slot(srv);
    if (is_static) {
        atomic_store_explicit(&g_srv_static_tab[idx], srv, memory_order_release);
    } else {
        uint64_t cur = atomic_load_explicit(&g_srv_static_tab[idx], memory_order_relaxed);
        if (cur == srv) {
            atomic_store_explicit(&g_srv_static_tab[idx], 0ull, memory_order_release);
        }
    }
}

static inline int w64_srv_is_static(uint64_t srv)
{
    return atomic_load_explicit(&g_srv_static_tab[w64_srv_slot(srv)], memory_order_acquire) == srv;
}

static inline void w64_sc_inval_rt_alias(uint64_t *arr, uint32_t n)
{
    if (!w64_smart_omrt_on()) {
        w64_sc_inval_nonnull(arr, n);
        return;
    }
    uint64_t kept = 0, inv = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t v = arr[i];
        if (v != 0 && v != ~0ull) {
            if (w64_srv_is_static(v)) {
                kept++;
            } else {
                arr[i] = ~0ull;
                inv++;
            }
        }
    }
    if (kept) atomic_fetch_add_explicit(&g_omrt_kept, kept, memory_order_relaxed);
    if (inv)  atomic_fetch_add_explicit(&g_omrt_inval, inv, memory_order_relaxed);
}

void w64_native_set_imm_ctx(void *ctx)
{
    atomic_store_explicit(&g_d3d11_imm_ctx, ctx, memory_order_release);
}

void w64_native_on_present(void)
{
    atomic_fetch_add_explicit(&g_d3d_epoch, 1, memory_order_relaxed);
    t_nc.sc.valid = 0;
    w64_sc_flush_stats(&t_nc.sc);
}

static inline void w64_sc_reset(d3d_sc_t *sc, uint64_t ctx, uint32_t ep)
{
    sc->ctx = ctx;
    sc->epoch = ep;
    sc->vs = sc->ps = sc->gs = sc->cs = sc->hs = sc->ds_sh = sc->il = sc->rs = sc->dss = sc->bs = sc->ib = ~0ull;
    sc->topo = ~0u;
    sc->stencil_ref = ~0u;
    sc->ib_fmt = ~0u;
    sc->ib_off = ~0u;
    sc->bs_mask = ~0u;
    sc->bs_fac[0] = sc->bs_fac[1] = sc->bs_fac[2] = sc->bs_fac[3] = ~0u;
    memset(sc->vs_cb, 0xff, sizeof(sc->vs_cb));
    memset(sc->vs_cb_off, 0xff, sizeof(sc->vs_cb_off));
    memset(sc->vs_cb_cnt, 0xff, sizeof(sc->vs_cb_cnt));
    memset(sc->ps_cb, 0xff, sizeof(sc->ps_cb));
    memset(sc->ps_cb_off, 0xff, sizeof(sc->ps_cb_off));
    memset(sc->ps_cb_cnt, 0xff, sizeof(sc->ps_cb_cnt));
    memset(sc->gs_cb, 0xff, sizeof(sc->gs_cb));
    memset(sc->gs_cb_off, 0xff, sizeof(sc->gs_cb_off));
    memset(sc->gs_cb_cnt, 0xff, sizeof(sc->gs_cb_cnt));
    memset(sc->cs_cb, 0xff, sizeof(sc->cs_cb));
    memset(sc->cs_cb_off, 0xff, sizeof(sc->cs_cb_off));
    memset(sc->cs_cb_cnt, 0xff, sizeof(sc->cs_cb_cnt));
    memset(sc->hs_cb, 0xff, sizeof(sc->hs_cb));
    memset(sc->ds_cb, 0xff, sizeof(sc->ds_cb));
    memset(sc->vs_smp, 0xff, sizeof(sc->vs_smp));
    memset(sc->ps_smp, 0xff, sizeof(sc->ps_smp));
    memset(sc->gs_smp, 0xff, sizeof(sc->gs_smp));
    memset(sc->cs_smp, 0xff, sizeof(sc->cs_smp));
    memset(sc->hs_smp, 0xff, sizeof(sc->hs_smp));
    memset(sc->ds_smp, 0xff, sizeof(sc->ds_smp));
    memset(sc->ps_srv, 0xff, sizeof(sc->ps_srv));
    memset(sc->vs_srv, 0xff, sizeof(sc->vs_srv));
    memset(sc->gs_srv, 0xff, sizeof(sc->gs_srv));
    memset(sc->cs_srv, 0xff, sizeof(sc->cs_srv)); memset(sc->gs_srv, 0xff, sizeof(sc->gs_srv)); memset(sc->hs_srv, 0xff, sizeof(sc->hs_srv)); memset(sc->ds_srv, 0xff, sizeof(sc->ds_srv));
    memset(sc->hs_srv, 0xff, sizeof(sc->hs_srv));
    memset(sc->ds_srv, 0xff, sizeof(sc->ds_srv));
    sc->ds_srv_mask = 0; sc->hs_srv_mask = 0;
    memset(sc->vb, 0xff, sizeof(sc->vb));
    memset(sc->vb_stride, 0xff, sizeof(sc->vb_stride));
    memset(sc->vb_off, 0xff, sizeof(sc->vb_off));
    sc->vp_cnt = ~0u;
    sc->sc_cnt = ~0u;
    sc->om_cnt = ~0u;
    sc->om_dsv = ~0ull;
    memset(sc->om_rtv, 0xff, sizeof(sc->om_rtv));
    sc->valid = 1;
}

static inline int w64_sc_check_slots(uint64_t *arr, uint32_t cap, uint32_t slot, uint32_t num, const uint64_t *ptrs)
{
    if (__builtin_expect(num == 1 && slot < cap, 1)) {
        uint64_t v = ptrs ? ptrs[0] : 0;
        if (arr[slot] == v) return 1;
        arr[slot] = v;
        return 0;
    }
    if (num == 0) return 1;
    if (slot >= cap || num > cap - slot) return 0;
    if (!ptrs) {
        int same = 1;
        for (uint32_t i = 0; i < num; i++) {
            if (arr[slot + i] != 0) { same = 0; arr[slot + i] = 0; }
        }
        return same;
    }
    int same = 1;
    for (uint32_t i = 0; i < num; i++) {
        uint64_t v = ptrs[i];
        if (arr[slot + i] != v) { same = 0; arr[slot + i] = v; }
    }
    return same;
}

static inline int w64_sc_check_cb(uint64_t *arr, uint32_t *offs, uint32_t *cnts, uint32_t cap,
                                  uint32_t slot, uint32_t num, const uint64_t *ptrs,
                                  const uint32_t *first_c, const uint32_t *num_c)
{
    if (num == 0) return 1;
    if (slot >= cap || num > cap - slot) return 0;
    int same = 1;
    for (uint32_t i = 0; i < num; i++) {
        uint64_t v = ptrs ? ptrs[i] : 0;
        uint32_t o = first_c ? first_c[i] : 0;
        uint32_t n = num_c ? num_c[i] : 0;
        uint32_t idx = slot + i;
        if (arr[idx] != v || offs[idx] != o || cnts[idx] != n) {
            same = 0;
            arr[idx] = v;
            offs[idx] = o;
            cnts[idx] = n;
        }
    }
    return same;
}

static inline int w64_sc_check_cb1(d3d_sc_t *sc, int kind, uint64_t ctx, uint32_t slot, uint32_t num,
                                   const uint64_t *ptrs, const uint32_t *first_c, const uint32_t *num_c)
{
    if (__builtin_expect(!ctx, 0)) return 0;
    uint32_t ep = atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed);
    if (__builtin_expect(!sc->valid || sc->ctx != ctx || sc->epoch != ep, 0)) {
        w64_sc_reset(sc, ctx, ep);
    }
    sc->total++;
    if (__builtin_expect((sc->total & 65535u) == 0, 0)) {
        w64_sc_flush_stats(sc);
    }
    int same = 0;
    if (kind == NK_STATE_VSCB1) same = w64_sc_check_cb(sc->vs_cb, sc->vs_cb_off, sc->vs_cb_cnt, 14, slot, num, ptrs, first_c, num_c);
    else if (kind == NK_STATE_PSCB1) same = w64_sc_check_cb(sc->ps_cb, sc->ps_cb_off, sc->ps_cb_cnt, 14, slot, num, ptrs, first_c, num_c);
    else if (kind == NK_STATE_GSCB1) same = w64_sc_check_cb(sc->gs_cb, sc->gs_cb_off, sc->gs_cb_cnt, 14, slot, num, ptrs, first_c, num_c);
    else if (kind == NK_STATE_CSCB1) same = w64_sc_check_cb(sc->cs_cb, sc->cs_cb_off, sc->cs_cb_cnt, 14, slot, num, ptrs, first_c, num_c);
    if (same) { sc->hits++; return 1; }
    return 0;
}


static inline int w64_sc_check_vb(d3d_sc_t *sc, uint64_t ctx, uint32_t start, uint32_t num,
                                  const uint64_t *bufs, const uint32_t *strides, const uint32_t *offs)
{
    if (__builtin_expect(!ctx, 0)) return 0;
    uint32_t ep = atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed);
    if (__builtin_expect(!sc->valid || sc->ctx != ctx || sc->epoch != ep, 0)) {
        w64_sc_reset(sc, ctx, ep);
    }
    sc->total++;
    if (__builtin_expect((sc->total & 65535u) == 0, 0)) {
        w64_sc_flush_stats(sc);
    }
    if (num == 0) { sc->hits++; return 1; }
    if (start >= 16u || num > 16u - start) return 0;
    int same = 1;
    for (uint32_t i = 0; i < num; i++) {
        uint64_t b = bufs ? bufs[i] : 0;
        uint32_t st = strides ? strides[i] : 0;
        uint32_t of = offs ? offs[i] : 0;
        uint32_t idx = start + i;
        if (sc->vb[idx] != b || sc->vb_stride[idx] != st || sc->vb_off[idx] != of) {
            same = 0;
            sc->vb[idx] = b;
            sc->vb_stride[idx] = st;
            sc->vb_off[idx] = of;
        }
    }
    if (same) { sc->hits++; return 1; }
    return 0;
}

static inline void w64_cb_inval_all(void);

static inline int w64_d3d_state_call(d3d_sc_t *sc, int kind, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t fn, uint64_t *rax_out)
{
    if (__builtin_expect(a0 != 0, 1)) {
        if (__builtin_expect(kind == NK_STATE_CLEAR || kind == NK_STATE_EXEC_CL, 0)) {
            sc->valid = 0;
            w64_cb_inval_all();
            *rax_out = ((ncall4_t)(uintptr_t)fn)(a0, a1, a2, a3);
            return 1;
        }
        uint32_t ep = atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed);
        if (__builtin_expect(!sc->valid || sc->ctx != a0 || sc->epoch != ep, 0)) {
            w64_sc_reset(sc, a0, ep);
        }
        sc->total++;
        if (__builtin_expect((sc->total & 65535u) == 0, 0)) {
            w64_sc_flush_stats(sc);
        }
        switch (kind) {
        case NK_STATE_VS:
            if ((uint32_t)a3 == 0) {
                if (sc->vs == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->vs = a1;
            } else {
                sc->vs = ~0ull;
            }
            break;
        case NK_STATE_PS:
            if ((uint32_t)a3 == 0) {
                if (sc->ps == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->ps = a1;
            } else {
                sc->ps = ~0ull;
            }
            break;
        case NK_STATE_GS:
            if ((uint32_t)a3 == 0) {
                if (sc->gs == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->gs = a1;
            } else {
                sc->gs = ~0ull;
            }
            break;
        case NK_STATE_CS:
            if ((uint32_t)a3 == 0) {
                if (sc->cs == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->cs = a1;
            } else {
                sc->cs = ~0ull;
            }
            break;
        case NK_STATE_HS:
            atomic_store_explicit(&g_d3d_cur_hs, a1, memory_order_release);
            if (a1 != 0) {
                w64_flush_deferred_srv(a0, sc->hs_srv_fn, sc->hs_srv, &sc->hs_srv_mask);
            }
            if ((uint32_t)a3 == 0) {
                if (sc->hs == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->hs = a1;
            } else {
                sc->hs = ~0ull;
            }
            break;
        case NK_STATE_DSS:
            atomic_store_explicit(&g_d3d_cur_ds, a1, memory_order_release);
            if (a1 != 0) {
                w64_flush_deferred_srv(a0, sc->ds_srv_fn, sc->ds_srv, &sc->ds_srv_mask);
            }
            if ((uint32_t)a3 == 0) {
                if (sc->ds_sh == a1) { sc->hits++; *rax_out = 0; return 1; }
                sc->ds_sh = a1;
            } else {
                sc->ds_sh = ~0ull;
            }
            break;
        case NK_STATE_IL:
            if (sc->il == a1) { sc->hits++; *rax_out = 0; return 1; }
            sc->il = a1;
            break;
        case NK_STATE_TOPO:
            if (sc->topo == (uint32_t)a1) { sc->hits++; *rax_out = 0; return 1; }
            sc->topo = (uint32_t)a1;
            break;
        case NK_STATE_RS:
            if (sc->rs == a1) { sc->hits++; *rax_out = 0; return 1; }
            sc->rs = a1;
            break;
        case NK_STATE_DS:
            if (sc->dss == a1 && sc->stencil_ref == (uint32_t)a2) { sc->hits++; *rax_out = 0; return 1; }
            sc->dss = a1;
            sc->stencil_ref = (uint32_t)a2;
            break;
        case NK_STATE_BS: {
            uint32_t bf[4];
            if (a2) {
                memcpy(bf, (const void *)(uintptr_t)a2, 16);
            } else {
                bf[0] = bf[1] = bf[2] = bf[3] = 0x3f800000u; /* 1.0f */
            }
            if (sc->bs == a1 && sc->bs_mask == (uint32_t)a3 &&
                sc->bs_fac[0] == bf[0] && sc->bs_fac[1] == bf[1] &&
                sc->bs_fac[2] == bf[2] && sc->bs_fac[3] == bf[3]) {
                sc->hits++; *rax_out = 0; return 1;
            }
            sc->bs = a1;
            sc->bs_mask = (uint32_t)a3;
            sc->bs_fac[0] = bf[0]; sc->bs_fac[1] = bf[1];
            sc->bs_fac[2] = bf[2]; sc->bs_fac[3] = bf[3];
            break;
        }
        case NK_STATE_IB:
            if (sc->ib == a1 && sc->ib_fmt == (uint32_t)a2 && sc->ib_off == (uint32_t)a3) { sc->hits++; *rax_out = 0; return 1; }
            sc->ib = a1;
            sc->ib_fmt = (uint32_t)a2;
            sc->ib_off = (uint32_t)a3;
            break;
        case NK_STATE_VSCB:
            if (w64_sc_check_cb(sc->vs_cb, sc->vs_cb_off, sc->vs_cb_cnt, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3, NULL, NULL)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_PSCB:
            if (w64_sc_check_cb(sc->ps_cb, sc->ps_cb_off, sc->ps_cb_cnt, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3, NULL, NULL)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_GSCB:
            if (w64_sc_check_cb(sc->gs_cb, sc->gs_cb_off, sc->gs_cb_cnt, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3, NULL, NULL)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_CSCB:
            if (w64_sc_check_cb(sc->cs_cb, sc->cs_cb_off, sc->cs_cb_cnt, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3, NULL, NULL)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_VSSMP:
            if (w64_sc_check_slots(sc->vs_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_PSSMP:
            if (w64_sc_check_slots(sc->ps_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_CSSMP:
            if (w64_sc_check_slots(sc->cs_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_PSSRV:
            if (w64_sc_check_slots(sc->ps_srv, 32, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_VSSRV:
            if (w64_sc_check_slots(sc->vs_srv, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_CSSRV:
            if (w64_sc_check_slots(sc->cs_srv, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_HSCB:
            if (w64_sc_check_slots(sc->hs_cb, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_DSCB:
            if (w64_sc_check_slots(sc->ds_cb, 14, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_GSSMP:
            if (w64_sc_check_slots(sc->gs_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_HSSMP:
            if (w64_sc_check_slots(sc->hs_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_DSSMP:
            if (w64_sc_check_slots(sc->ds_smp, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_GSSRV:
            if (w64_sc_check_slots(sc->gs_srv, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_HSSRV:
            if (w64_sc_check_slots(sc->hs_srv, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            if (w64_no_tess_srv_on() && atomic_load_explicit(&g_d3d_cur_hs, memory_order_acquire) == 0 && (uint32_t)a1 < 16 && (uint32_t)a2 <= 16 - (uint32_t)a1) {
                sc->hs_srv_fn = fn;
                for (uint32_t i = 0; i < (uint32_t)a2; i++) sc->hs_srv_mask |= (uint16_t)(1u << ((uint32_t)a1 + i));
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_DSSRV:
            if (w64_sc_check_slots(sc->ds_srv, 16, (uint32_t)a1, (uint32_t)a2, (const uint64_t *)(uintptr_t)a3)) {
                sc->hits++; *rax_out = 0; return 1;
            }
            if (w64_no_tess_srv_on() && atomic_load_explicit(&g_d3d_cur_ds, memory_order_acquire) == 0 && (uint32_t)a1 < 16 && (uint32_t)a2 <= 16 - (uint32_t)a1) {
                sc->ds_srv_fn = fn;
                for (uint32_t i = 0; i < (uint32_t)a2; i++) sc->ds_srv_mask |= (uint16_t)(1u << ((uint32_t)a1 + i));
                sc->hits++; *rax_out = 0; return 1;
            }
            break;
        case NK_STATE_VP: {
            uint32_t n = (uint32_t)a1;
            if (n <= 4 && (n == 0 || a2 != 0)) {
                size_t bytes = (size_t)n * 24u;
                if (sc->vp_cnt == n && (bytes == 0 || memcmp(sc->vp_data, (const void *)(uintptr_t)a2, bytes) == 0)) {
                    sc->hits++; *rax_out = 0; return 1;
                }
                sc->vp_cnt = n;
                if (bytes) memcpy(sc->vp_data, (const void *)(uintptr_t)a2, bytes);
            } else {
                sc->vp_cnt = ~0u;
            }
            break;
        }
        case NK_STATE_SCISSOR: {
            uint32_t n = (uint32_t)a1;
            if (n <= 4 && (n == 0 || a2 != 0)) {
                size_t bytes = (size_t)n * 16u;
                if (sc->sc_cnt == n && (bytes == 0 || memcmp(sc->sc_data, (const void *)(uintptr_t)a2, bytes) == 0)) {
                    sc->hits++; *rax_out = 0; return 1;
                }
                sc->sc_cnt = n;
                if (bytes) memcpy(sc->sc_data, (const void *)(uintptr_t)a2, bytes);
            } else {
                sc->sc_cnt = ~0u;
            }
            break;
        }
        case NK_STATE_OMRT: {
            uint32_t n = (uint32_t)a1;
            const uint64_t *rtvs = (const uint64_t *)(uintptr_t)a2;
            uint64_t dsv = a3;
            if (n <= 8) {
                int same = (sc->om_cnt == n && sc->om_dsv == dsv);
                if (same && n > 0) {
                    if (!rtvs) {
                        for (uint32_t i = 0; i < n; i++) if (sc->om_rtv[i] != 0) { same = 0; break; }
                    } else {
                        for (uint32_t i = 0; i < n; i++) if (sc->om_rtv[i] != rtvs[i]) { same = 0; break; }
                    }
                }
                if (same) { sc->hits++; *rax_out = 0; return 1; }
                sc->om_cnt = n;
                sc->om_dsv = dsv;
                for (uint32_t i = 0; i < n; i++) sc->om_rtv[i] = rtvs ? rtvs[i] : 0;
            } else {
                sc->om_cnt = ~0u;
            }
            /* D3D11 hazard rule: binding RTV/DSV auto-unbinds aliasing non-NULL SRVs (NULL slots stay NULL). */
            w64_sc_inval_rt_alias(sc->ps_srv, 32);
            w64_sc_inval_rt_alias(sc->vs_srv, 16);
            w64_sc_inval_rt_alias(sc->cs_srv, 16);
            w64_sc_inval_rt_alias(sc->gs_srv, 16);
            w64_sc_inval_rt_alias(sc->hs_srv, 16);
            w64_sc_inval_rt_alias(sc->ds_srv, 16);
            sc->ds_srv_mask = 0;
            sc->hs_srv_mask = 0;
            break;
        }

        default:
            break;
        }
    }
    if ((unsigned)kind < NK_COUNT_MAX) sc->miss[kind]++;
    *rax_out = ((ncall4_t)(uintptr_t)fn)(a0, a1, a2, a3);
    return 1;
}

/* Perf #56b: SIGPROF removed (signals cause EINTR on nanosleep/poll/futex,
 * breaking the 30 FPS frame pacer and stalling Vulkan/load waits). */
void w64_prof_start_render_tid(int tid) { (void)tid; }

static const char *w64_nk_name(int k)
{
    switch (k) {
    case NK_REG4: return "REG4";
    case NK_REG8: return "REG8";
    case NK_CLEAR_DSV: return "ClearDSV";
    case NK_STATE_VS: return "VS";
    case NK_STATE_PS: return "PS";
    case NK_STATE_GS: return "GS";
    case NK_STATE_CS: return "CS";
    case NK_STATE_HS: return "HS";
    case NK_STATE_DSS: return "DS_SH";
    case NK_STATE_IL: return "IL";
    case NK_STATE_TOPO: return "TOPO";
    case NK_STATE_RS: return "RS";
    case NK_STATE_DS: return "DSS";
    case NK_STATE_BS: return "BS";
    case NK_STATE_IB: return "IB";
    case NK_STATE_VSCB: return "VSCB";
    case NK_STATE_PSCB: return "PSCB";
    case NK_STATE_GSCB: return "GSCB";
    case NK_STATE_CSCB: return "CSCB";
    case NK_STATE_VSSMP: return "VSSMP";
    case NK_STATE_PSSMP: return "PSSMP";
    case NK_STATE_CSSMP: return "CSSMP";
    case NK_STATE_PSSRV: return "PSSRV";
    case NK_STATE_VSSRV: return "VSSRV";
    case NK_STATE_CSSRV: return "CSSRV";
    case NK_STATE_VP: return "VP";
    case NK_STATE_SCISSOR: return "SCISSOR";
    case NK_STATE_OMRT: return "OMRT";
    case NK_DRAW_IDX: return "DrawIdx";
    case NK_DRAW: return "Draw";
    case NK_STATE_CLEAR: return "ClearSt";
    case NK_STATE_EXEC_CL: return "ExecCL";
    case NK_STATE_VSCB1: return "VSCB1";
    case NK_STATE_PSCB1: return "PSCB1";
    case NK_STATE_GSCB1: return "GSCB1";
    case NK_STATE_CSCB1: return "CSCB1";
    case NK_STATE_OMRT_UAV: return "OMRT_UAV";
    case NK_STATE_CSUAV: return "CSUAV";
    case NK_DRAW_IDXI: return "DrawIdxI";
    case NK_DRAW_INST: return "DrawInst";
    case NK_STATE_VB: return "VB";
    case NK_UNMAP: return "Unmap";
    case NK_CLEAR_RTV: return "ClearRTV";
    case NK_COPY_RES: return "CopyRes";
    case NK_DISPATCH: return "Dispatch";
    case NK_BEGIN: return "Begin";
    case NK_END: return "End";
    case NK_FLUSH: return "Flush";
    case NK_DISCARD: return "Discard";
    case NK_SETPRED: return "SetPred";
    case NK_STATE_HSCB: return "HSCB";
    case NK_STATE_DSCB: return "DSCB";
    case NK_STATE_GSSMP: return "GSSMP";
    case NK_STATE_HSSMP: return "HSSMP";
    case NK_STATE_DSSMP: return "DSSMP";
    case NK_STATE_GSSRV: return "GSSRV";
    case NK_STATE_HSSRV: return "HSSRV";
    case NK_STATE_DSSRV: return "DSSRV";
    case NK_MAP: return "Map";
    case NK_UPD_SUB: return "UpdSub";
    case NK_UPD_SUB1: return "UpdSub1";
    case NK_GET_DATA: return "GetData";
    default: return "Other";
    }
}

/* Perf #73 + #78: Safe Constant Buffer UpdateSubresource dedup + D3D11 inline fast paths.
 * Only tracks pure DEFAULT-usage, CPUAccessFlags==0, MiscFlags==0, BIND_CONSTANT_BUFFER (<= 4096 B).
 * Invalidated automatically on buffer Release, CopyResource, UpdateSubresource1, ClearState, ExecCL.
 * Killswitches: W64_FAST_D3D73=0 disables #73 paths; W64_FAST_D3D78=0 disables #78 additions. */
static inline int w64_fast73_on(void)
{
    static int s_f73 = -1;
    if (__builtin_expect(s_f73 < 0, 0)) {
        const char *e = getenv("W64_FAST_D3D73");
        s_f73 = (!e || e[0] != '0') ? 1 : 0;
    }
    return s_f73;
}

static inline int w64_fast78_on(void)
{
    static int s_f78 = -1;
    if (__builtin_expect(s_f78 < 0, 0)) {
        const char *e = getenv("W64_FAST_D3D78");
        s_f78 = (!e || e[0] != '0') ? 1 : 0;
    }
    return s_f78;
}

#define W64_CB_META_SLOTS 4096u
#define W64_CB_META_MASK  (W64_CB_META_SLOTS - 1u)
#define W64_CB_MAX_BYTES  4096u
#define W64_CB_TLS_SLOTS  256u
#define W64_CB_TLS_MASK   (W64_CB_TLS_SLOTS - 1u)

typedef struct {
    _Atomic uint64_t buf;
    _Atomic uint64_t meta; /* (uint64_t)gen << 32 | size */
} w64_cb_meta_t;

static w64_cb_meta_t g_cb_meta[W64_CB_META_SLOTS];
static pthread_mutex_t g_cb_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_cb_gen_seq = 1;
static _Atomic uint32_t g_cb_epoch __attribute__((aligned(64))) = 1;
static _Atomic uint64_t g_cb_dedup_hits __attribute__((aligned(64))) = 0;
static _Atomic uint64_t g_cb_dedup_miss = 0;

static inline uint32_t w64_cb_hash(uint64_t buf)
{
    return (uint32_t)((buf * 0x9E3779B97F4A7C15ull) >> 52);
}

static inline void w64_cb_inval_all(void)
{
    atomic_fetch_add_explicit(&g_cb_epoch, 1, memory_order_release);
}

void w64_cb_register(uint64_t buf, uint32_t size)
{
    if (!buf || size == 0 || size > W64_CB_MAX_BYTES) return;
    pthread_mutex_lock(&g_cb_mu);
    uint32_t base = w64_cb_hash(buf) & W64_CB_META_MASK;
    uint32_t empty = W64_CB_META_SLOTS;
    for (uint32_t i = 0; i < 8u; i++) {
        uint32_t idx = (base + i) & W64_CB_META_MASK;
        uint64_t b = atomic_load_explicit(&g_cb_meta[idx].buf, memory_order_relaxed);
        if (b == buf) {
            uint32_t gen = ++g_cb_gen_seq;
            if (!gen) gen = ++g_cb_gen_seq;
            atomic_store_explicit(&g_cb_meta[idx].meta, ((uint64_t)gen << 32) | (uint64_t)size, memory_order_release);
            w64_cb_inval_all();
            pthread_mutex_unlock(&g_cb_mu);
            return;
        }
        if (b == 0 && empty == W64_CB_META_SLOTS) empty = idx;
    }
    if (empty != W64_CB_META_SLOTS) {
        uint32_t gen = ++g_cb_gen_seq;
        if (!gen) gen = ++g_cb_gen_seq;
        atomic_store_explicit(&g_cb_meta[empty].meta, ((uint64_t)gen << 32) | (uint64_t)size, memory_order_relaxed);
        atomic_store_explicit(&g_cb_meta[empty].buf, buf, memory_order_release);
    }
    pthread_mutex_unlock(&g_cb_mu);
}

void w64_cb_unregister(uint64_t buf)
{
    if (!buf) return;
    pthread_mutex_lock(&g_cb_mu);
    uint32_t base = w64_cb_hash(buf) & W64_CB_META_MASK;
    for (uint32_t i = 0; i < 8u; i++) {
        uint32_t idx = (base + i) & W64_CB_META_MASK;
        if (atomic_load_explicit(&g_cb_meta[idx].buf, memory_order_relaxed) == buf) {
            atomic_store_explicit(&g_cb_meta[idx].buf, 0, memory_order_release);
            atomic_store_explicit(&g_cb_meta[idx].meta, 0, memory_order_relaxed);
            w64_cb_inval_all();
            break;
        }
    }
    pthread_mutex_unlock(&g_cb_mu);
}

static inline uint32_t w64_cb_lookup(uint64_t buf, uint32_t *gen_out)
{
    uint32_t base = w64_cb_hash(buf) & W64_CB_META_MASK;
    for (uint32_t i = 0; i < 8u; i++) {
        uint32_t idx = (base + i) & W64_CB_META_MASK;
        if (atomic_load_explicit(&g_cb_meta[idx].buf, memory_order_acquire) == buf) {
            uint64_t m = atomic_load_explicit(&g_cb_meta[idx].meta, memory_order_acquire);
            if (atomic_load_explicit(&g_cb_meta[idx].buf, memory_order_acquire) == buf && m != 0) {
                *gen_out = (uint32_t)(m >> 32);
                return (uint32_t)m;
            }
            return 0;
        }
    }
    return 0;
}

typedef struct {
    uint64_t ctx;
    uint64_t dst;
    uint32_t gen;
    uint32_t epoch;
    uint32_t size;
    uint32_t pad;
    uint8_t  data[W64_CB_MAX_BYTES];
} w64_cb_tls_slot_t;

static __thread w64_cb_tls_slot_t *t_cb_cache = NULL;

static inline int w64_cb_try_dedup(uint64_t ctx, uint64_t dst, uint32_t sub, uint64_t box, uint64_t src)
{
    if (__builtin_expect(sub != 0 || box != 0 || src == 0 || !ctx || !dst, 0)) return 0;
    uint32_t ep = atomic_load_explicit(&g_cb_epoch, memory_order_acquire);
    uint32_t ti = (uint32_t)(((dst >> 5) ^ (dst >> 13)) & W64_CB_TLS_MASK);
    const void *sp = (const void *)(uintptr_t)src;
    /* Perf #78: TLS-first fast path. g_cb_epoch increments on every CB unregister,
     * pointer reuse, CopyResource, UpdateSubresource1, ClearState, and ExecCL,
     * so matching (dst, ctx, epoch) guarantees validity without touching g_cb_meta. */
    if (__builtin_expect(w64_fast78_on() && t_cb_cache != NULL, 1)) {
        w64_cb_tls_slot_t *s = &t_cb_cache[ti];
        if (__builtin_expect(s->dst == dst && s->ctx == ctx && s->epoch == ep && s->size > 0, 1)) {
            if (memcmp(s->data, sp, s->size) == 0) {
                t_nc.sc.hits++;
                t_nc.sc.total++;
                atomic_fetch_add_explicit(&g_cb_dedup_hits, 1, memory_order_relaxed);
                return 1;
            }
            memcpy(s->data, sp, s->size);
            atomic_fetch_add_explicit(&g_cb_dedup_miss, 1, memory_order_relaxed);
            return 0;
        }
    }
    uint32_t gen = 0;
    uint32_t size = w64_cb_lookup(dst, &gen);
    if (__builtin_expect(size == 0 || size > W64_CB_MAX_BYTES, 1)) return 0;
    if (__builtin_expect(!t_cb_cache, 0)) {
        t_cb_cache = (w64_cb_tls_slot_t *)calloc(W64_CB_TLS_SLOTS, sizeof(w64_cb_tls_slot_t));
        if (!t_cb_cache) return 0;
    }
    w64_cb_tls_slot_t *s = &t_cb_cache[ti];
    if (__builtin_expect(s->dst == dst && s->ctx == ctx && s->gen == gen && s->epoch == ep && s->size == size, 0)) {
        if (memcmp(s->data, sp, size) == 0) {
            t_nc.sc.hits++;
            t_nc.sc.total++;
            atomic_fetch_add_explicit(&g_cb_dedup_hits, 1, memory_order_relaxed);
            return 1;
        }
        memcpy(s->data, sp, size);
        atomic_fetch_add_explicit(&g_cb_dedup_miss, 1, memory_order_relaxed);
        return 0;
    }
    s->ctx = ctx;
    s->dst = dst;
    s->gen = gen;
    s->epoch = ep;
    s->size = size;
    memcpy(s->data, sp, size);
    atomic_fetch_add_explicit(&g_cb_dedup_miss, 1, memory_order_relaxed);
    return 0;
}

void w64_prof_dump_and_reset(void)
{
    uint64_t cbh = atomic_exchange_explicit(&g_cb_dedup_hits, 0, memory_order_relaxed);
    uint64_t cbm = atomic_exchange_explicit(&g_cb_dedup_miss, 0, memory_order_relaxed);
    if (cbh + cbm > 0) {
        w64_log_error("[perf78] cb-updsub-skip hits=%llu/%llu (%.1f%%)",
                      (unsigned long long)cbh, (unsigned long long)(cbh + cbm),
                      100.0 * (double)cbh / (double)(cbh + cbm));
    }
    uint64_t sh = atomic_exchange_explicit(&g_sc_hits, 0, memory_order_relaxed);
    uint64_t st = atomic_exchange_explicit(&g_sc_total, 0, memory_order_relaxed);
    if (st > 0) {
        w64_log_error("[perf53] d3d11-state-skip hits=%llu/%llu (%.1f%%)",
                      (unsigned long long)sh, (unsigned long long)st, 100.0 * (double)sh / (double)st);
    }
    uint64_t ok_kept = atomic_exchange_explicit(&g_omrt_kept, 0, memory_order_relaxed);
    uint64_t ok_inv = atomic_exchange_explicit(&g_omrt_inval, 0, memory_order_relaxed);
    if (ok_kept + ok_inv > 0) {
        w64_log_error("[perf68] smart-omrt kept=%llu/%llu (%.1f%%)",
                      (unsigned long long)ok_kept, (unsigned long long)(ok_kept + ok_inv),
                      100.0 * (double)ok_kept / (double)(ok_kept + ok_inv));
    }
    uint64_t cnts[NK_COUNT_MAX];
    uint64_t sum = 0;
    for (int i = 0; i < NK_COUNT_MAX; i++) {
        cnts[i] = atomic_exchange_explicit(&g_nk_miss[i], 0, memory_order_relaxed);
        sum += cnts[i];
    }
    if (sum > 0) {
        int order[NK_COUNT_MAX];
        int n = 0;
        for (int i = 0; i < NK_COUNT_MAX; i++) if (cnts[i] > 0) order[n++] = i;
        for (int i = 0; i < n && i < 10; i++) {
            int best = i;
            for (int j = i + 1; j < n; j++) if (cnts[order[j]] > cnts[order[best]]) best = j;
            int tmp = order[i]; order[i] = order[best]; order[best] = tmp;
        }
        char buf[512];
        int pos = snprintf(buf, sizeof(buf), "[perf61] d3d11-unskipped=%.0f/f top:", (double)sum / 600.0);
        int lim = n < 10 ? n : 10;
        for (int i = 0; i < lim && pos < (int)sizeof(buf) - 32; i++) {
            int k = order[i];
            pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, " %s=%.0f", w64_nk_name(k), (double)cnts[k] / 600.0);
        }
        w64_log_error("%s", buf);
    }
}

/* Zero-copy fast path for hot DXVK COM calls directly on SeCpu.r[16] (NK_REG4 / NK_REG8 / NK_CLEAR_DSV),
 * avoiding 768-byte SeCpu<->CPU + XMM copy on thousands of per-frame D3D11 calls.
 * Perf #50: probe TLS t_kcache FIRST (only verified native COM fn pointers are ever inserted),
 * eliminating the per-call LDAR acquire barrier and PT_LOAD range loop on 99.9% of D3D11 calls. */
int w64_native_call_fast_r(uint64_t *r, const void *xmm, uint64_t fn)
{
    if (__builtin_expect(!fn, 0)) return 0;
    uint32_t ci = (uint32_t)((fn >> 4) ^ (fn >> 13)) & 511u;
    int kind = 0;
    if (__builtin_expect(t_kcache[ci].fn == fn, 1)) {
        kind = t_kcache[ci].kind;
    } else {
        if (__builtin_expect(!__atomic_load_n(&g_ranges_ready, __ATOMIC_ACQUIRE) ||
                             !w64_ranges_code(g_ranges, g_nranges, fn), 0))
            return 0;
        uint32_t h = (uint32_t)((fn * 0x9E3779B97F4A7C15ull) >> (64 - KBITS));
        for (uint32_t k = 0; k < (1u << KBITS); k++, h = (h + 1) & ((1u << KBITS) - 1)) {
            uint64_t key = __atomic_load_n(&g_kinds[h].key, __ATOMIC_ACQUIRE);
            if (key == fn) { kind = g_kinds[h].kind; t_kcache[ci].fn = fn; t_kcache[ci].kind = kind; break; }
            if (!key) return 0; /* first call of this method: classify on full path */
        }
    }
    /* Perf #70a + #71: dedicated inline fast paths for Sekiro's hottest D3D11 calls
     * (PSSRV, UpdSub, VSCB, PSCB, VSSRV, PS, VS). Killswitch for #71 additions: W64_FAST_D3D71=0. */
    if (__builtin_expect(kind == NK_STATE_PSSRV, 0)) {
        uint32_t slot = (uint32_t)r[2], num = (uint32_t)r[8];
        if (__builtin_expect(num >= 1 && num <= 16 && slot + num <= 32 && t_nc.sc.valid && t_nc.sc.ctx == r[1] &&
                             t_nc.sc.epoch == atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed), 1)) {
            t_nc.sc.total++;
            const uint64_t *arr = (const uint64_t *)(uintptr_t)r[9];
            if (__builtin_expect(num == 1, 1)) {
                uint64_t v = arr ? arr[0] : 0;
                if (t_nc.sc.ps_srv[slot] == v) {
                    t_nc.sc.hits++;
                    r[0] = 0;
                    r[4] += 8;
                    return 1;
                }
                t_nc.sc.ps_srv[slot] = v;
            } else {
                int same = 1;
                for (uint32_t i = 0; i < num; i++) {
                    uint64_t v = arr ? arr[i] : 0;
                    if (t_nc.sc.ps_srv[slot + i] != v) {
                        t_nc.sc.ps_srv[slot + i] = v;
                        same = 0;
                    }
                }
                if (same) {
                    t_nc.sc.hits++;
                    r[0] = 0;
                    r[4] += 8;
                    return 1;
                }
            }
            t_nc.sc.miss[NK_STATE_PSSRV]++;
            r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
            r[4] += 8;
            return 1;
        }
        w64_d3d_state_call(&t_nc.sc, NK_STATE_PSSRV, r[1], r[2], r[8], r[9], fn, &r[0]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_UPD_SUB, 0)) {
        uint64_t sp = r[4];
        uint64_t src = rd64(sp + 0x28);
        if (__builtin_expect(w64_fast73_on() && w64_cb_try_dedup(r[1], r[2], (uint32_t)r[8], r[9], src), 0)) {
            r[0] = 0;
            r[4] = sp + 8;
            return 1;
        }
        t_nc.sc.miss[NK_UPD_SUB]++;
        r[0] = ((ncall7_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9],
                                         src, rd64(sp + 0x30), rd64(sp + 0x38));
        r[4] = sp + 8;
        return 1;
    }
    {
        static int s_fast71 = -1;
        if (__builtin_expect(s_fast71 < 0, 0)) {
            const char *e71 = getenv("W64_FAST_D3D71");
            s_fast71 = (!e71 || e71[0] != '0') ? 1 : 0;
        }
        if (__builtin_expect(s_fast71 && (kind == NK_STATE_VSCB || kind == NK_STATE_PSCB ||
                                          kind == NK_STATE_VSSRV || kind == NK_STATE_PS || kind == NK_STATE_VS), 0)) {
            int ctx_ok = t_nc.sc.valid && t_nc.sc.ctx == r[1] &&
                         t_nc.sc.epoch == atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed);
            if (__builtin_expect(ctx_ok, 1)) {
                if (kind == NK_STATE_VSCB || kind == NK_STATE_PSCB) {
                    uint32_t slot = (uint32_t)r[2], num = (uint32_t)r[8];
                    if (__builtin_expect(num >= 1 && num <= 14 && slot + num <= 14 && (num == 1 || w64_fast78_on()), 1)) {
                        uint64_t *arr = (kind == NK_STATE_VSCB) ? t_nc.sc.vs_cb : t_nc.sc.ps_cb;
                        uint32_t *offs = (kind == NK_STATE_VSCB) ? t_nc.sc.vs_cb_off : t_nc.sc.ps_cb_off;
                        uint32_t *cnts = (kind == NK_STATE_VSCB) ? t_nc.sc.vs_cb_cnt : t_nc.sc.ps_cb_cnt;
                        const uint64_t *src_arr = (const uint64_t *)(uintptr_t)r[9];
                        t_nc.sc.total++;
                        if (__builtin_expect(num == 1, 1)) {
                            uint64_t v = src_arr ? src_arr[0] : 0;
                            if (arr[slot] == v && offs[slot] == 0 && cnts[slot] == 0) {
                                t_nc.sc.hits++;
                                r[0] = 0;
                                r[4] += 8;
                                return 1;
                            }
                            arr[slot] = v;
                            offs[slot] = 0;
                            cnts[slot] = 0;
                        } else {
                            int same = 1;
                            for (uint32_t i = 0; i < num; i++) {
                                uint64_t v = src_arr ? src_arr[i] : 0;
                                if (arr[slot + i] != v || offs[slot + i] != 0 || cnts[slot + i] != 0) {
                                    arr[slot + i] = v;
                                    offs[slot + i] = 0;
                                    cnts[slot + i] = 0;
                                    same = 0;
                                }
                            }
                            if (same) {
                                t_nc.sc.hits++;
                                r[0] = 0;
                                r[4] += 8;
                                return 1;
                            }
                        }
                        t_nc.sc.miss[kind]++;
                        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                        r[4] += 8;
                        return 1;
                    }
                } else if (kind == NK_STATE_VSSRV) {
                    uint32_t slot = (uint32_t)r[2], num = (uint32_t)r[8];
                    if (__builtin_expect(num >= 1 && num <= 16 && slot + num <= 16 && (num == 1 || w64_fast78_on()), 1)) {
                        const uint64_t *src_arr = (const uint64_t *)(uintptr_t)r[9];
                        t_nc.sc.total++;
                        if (__builtin_expect(num == 1, 1)) {
                            uint64_t v = src_arr ? src_arr[0] : 0;
                            if (t_nc.sc.vs_srv[slot] == v) {
                                t_nc.sc.hits++;
                                r[0] = 0;
                                r[4] += 8;
                                return 1;
                            }
                            t_nc.sc.vs_srv[slot] = v;
                        } else {
                            int same = 1;
                            for (uint32_t i = 0; i < num; i++) {
                                uint64_t v = src_arr ? src_arr[i] : 0;
                                if (t_nc.sc.vs_srv[slot + i] != v) {
                                    t_nc.sc.vs_srv[slot + i] = v;
                                    same = 0;
                                }
                            }
                            if (same) {
                                t_nc.sc.hits++;
                                r[0] = 0;
                                r[4] += 8;
                                return 1;
                            }
                        }
                        t_nc.sc.miss[NK_STATE_VSSRV]++;
                        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                        r[4] += 8;
                        return 1;
                    }
                } else if (__builtin_expect((uint32_t)r[9] == 0, 1)) {
                    /* NK_STATE_PS / NK_STATE_VS with NumClassInstances == 0 */
                    uint64_t *slot_p = (kind == NK_STATE_PS) ? &t_nc.sc.ps : &t_nc.sc.vs;
                    t_nc.sc.total++;
                    if (*slot_p == r[2]) {
                        t_nc.sc.hits++;
                        r[0] = 0;
                        r[4] += 8;
                        return 1;
                    }
                    *slot_p = r[2];
                    t_nc.sc.miss[kind]++;
                    r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                    r[4] += 8;
                    return 1;
                }
            }
            w64_d3d_state_call(&t_nc.sc, kind, r[1], r[2], r[8], r[9], fn, &r[0]);
            r[4] += 8;
            return 1;
        }
    }
    /* Perf #73: inline fast paths for remaining hot D3D11 calls (DSSRV, VB, IL, IB, DrawIdx).
     * Killswitch: W64_FAST_D3D73=0. */
    if (__builtin_expect(w64_fast73_on() &&
                         (kind == NK_STATE_DSSRV || kind == NK_STATE_VB ||
                          kind == NK_STATE_IL || kind == NK_STATE_IB || kind == NK_DRAW_IDX), 0)) {
        if (kind == NK_DRAW_IDX) {
            if (__builtin_expect((uint32_t)r[2] == 0, 0)) { r[0] = 0; r[4] += 8; return 1; }
            t_nc.sc.miss[NK_DRAW_IDX]++;
            r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
            r[4] += 8;
            return 1;
        }
        int ctx_ok = t_nc.sc.valid && t_nc.sc.ctx == r[1] &&
                     t_nc.sc.epoch == atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed);
        if (__builtin_expect(ctx_ok, 1)) {
            if (kind == NK_STATE_DSSRV) {
                uint32_t slot = (uint32_t)r[2], num = (uint32_t)r[8];
                if (__builtin_expect(num >= 1 && num <= 16 && slot + num <= 16 && (num == 1 || w64_fast78_on()), 1)) {
                    const uint64_t *src_arr = (const uint64_t *)(uintptr_t)r[9];
                    t_nc.sc.total++;
                    if (__builtin_expect(num == 1, 1)) {
                        uint64_t v = src_arr ? src_arr[0] : 0;
                        if (t_nc.sc.ds_srv[slot] == v) {
                            t_nc.sc.hits++;
                            r[0] = 0;
                            r[4] += 8;
                            return 1;
                        }
                        t_nc.sc.ds_srv[slot] = v;
                    } else {
                        int same = 1;
                        for (uint32_t i = 0; i < num; i++) {
                            uint64_t v = src_arr ? src_arr[i] : 0;
                            if (t_nc.sc.ds_srv[slot + i] != v) {
                                t_nc.sc.ds_srv[slot + i] = v;
                                same = 0;
                            }
                        }
                        if (same) {
                            t_nc.sc.hits++;
                            r[0] = 0;
                            r[4] += 8;
                            return 1;
                        }
                    }
                    if (w64_no_tess_srv_on() && atomic_load_explicit(&g_d3d_cur_ds, memory_order_acquire) == 0) {
                        t_nc.sc.ds_srv_fn = fn;
                        for (uint32_t i = 0; i < num; i++) t_nc.sc.ds_srv_mask |= (uint16_t)(1u << (slot + i));
                        t_nc.sc.hits++;
                        r[0] = 0;
                        r[4] += 8;
                        return 1;
                    }
                    t_nc.sc.miss[NK_STATE_DSSRV]++;
                    r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                    r[4] += 8;
                    return 1;
                }
            } else if (kind == NK_STATE_IL) {
                t_nc.sc.total++;
                if (t_nc.sc.il == r[2]) {
                    t_nc.sc.hits++;
                    r[0] = 0;
                    r[4] += 8;
                    return 1;
                }
                t_nc.sc.il = r[2];
                t_nc.sc.miss[NK_STATE_IL]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            } else if (kind == NK_STATE_IB) {
                t_nc.sc.total++;
                if (t_nc.sc.ib == r[2] && t_nc.sc.ib_fmt == (uint32_t)r[8] && t_nc.sc.ib_off == (uint32_t)r[9]) {
                    t_nc.sc.hits++;
                    r[0] = 0;
                    r[4] += 8;
                    return 1;
                }
                t_nc.sc.ib = r[2];
                t_nc.sc.ib_fmt = (uint32_t)r[8];
                t_nc.sc.ib_off = (uint32_t)r[9];
                t_nc.sc.miss[NK_STATE_IB]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            } else if (kind == NK_STATE_VB) {
                uint32_t start = (uint32_t)r[2], num = (uint32_t)r[8];
                if (__builtin_expect(num == 1 && start < 16, 1)) {
                    uint64_t sp = r[4];
                    uint64_t st_raw = rd64(sp + 0x28);
                    uint64_t of_raw = rd64(sp + 0x30);
                    uint64_t b = r[9] ? *(const uint64_t *)(uintptr_t)r[9] : 0;
                    uint32_t st = st_raw ? *(const uint32_t *)(uintptr_t)st_raw : 0;
                    uint32_t of = of_raw ? *(const uint32_t *)(uintptr_t)of_raw : 0;
                    t_nc.sc.total++;
                    if (t_nc.sc.vb[start] == b && t_nc.sc.vb_stride[start] == st && t_nc.sc.vb_off[start] == of) {
                        t_nc.sc.hits++;
                        r[0] = 0;
                        r[4] = sp + 8;
                        return 1;
                    }
                    t_nc.sc.vb[start] = b;
                    t_nc.sc.vb_stride[start] = st;
                    t_nc.sc.vb_off[start] = of;
                    t_nc.sc.miss[NK_STATE_VB]++;
                    r[0] = ((ncall6_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9], st_raw, of_raw);
                    r[4] = sp + 8;
                    return 1;
                }
            }
        }
    }
    /* Perf #78: inline fast paths for remaining frequent state binds (PSSMP, VSSMP, RS, TOPO, DS, BS).
     * Killswitch: W64_FAST_D3D78=0. */
    if (__builtin_expect(w64_fast78_on() &&
                         (kind == NK_STATE_PSSMP || kind == NK_STATE_VSSMP ||
                          kind == NK_STATE_RS || kind == NK_STATE_TOPO ||
                          kind == NK_STATE_DS || kind == NK_STATE_BS), 0)) {
        if (__builtin_expect(t_nc.sc.valid && t_nc.sc.ctx == r[1] &&
                             t_nc.sc.epoch == atomic_load_explicit(&g_d3d_epoch, memory_order_relaxed), 1)) {
            if (kind == NK_STATE_PSSMP || kind == NK_STATE_VSSMP) {
                uint32_t slot = (uint32_t)r[2], num = (uint32_t)r[8];
                if (__builtin_expect(num >= 1 && num <= 16 && slot + num <= 16, 1)) {
                    uint64_t *dst_arr = (kind == NK_STATE_PSSMP) ? t_nc.sc.ps_smp : t_nc.sc.vs_smp;
                    const uint64_t *src_arr = (const uint64_t *)(uintptr_t)r[9];
                    t_nc.sc.total++;
                    int same = 1;
                    for (uint32_t i = 0; i < num; i++) {
                        uint64_t v = src_arr ? src_arr[i] : 0;
                        if (dst_arr[slot + i] != v) { dst_arr[slot + i] = v; same = 0; }
                    }
                    if (same) { t_nc.sc.hits++; r[0] = 0; r[4] += 8; return 1; }
                    t_nc.sc.miss[kind]++;
                    r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                    r[4] += 8;
                    return 1;
                }
            } else if (kind == NK_STATE_RS) {
                t_nc.sc.total++;
                if (t_nc.sc.rs == r[2]) { t_nc.sc.hits++; r[0] = 0; r[4] += 8; return 1; }
                t_nc.sc.rs = r[2];
                t_nc.sc.miss[NK_STATE_RS]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            } else if (kind == NK_STATE_TOPO) {
                t_nc.sc.total++;
                if (t_nc.sc.topo == (uint32_t)r[2]) { t_nc.sc.hits++; r[0] = 0; r[4] += 8; return 1; }
                t_nc.sc.topo = (uint32_t)r[2];
                t_nc.sc.miss[NK_STATE_TOPO]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            } else if (kind == NK_STATE_DS) {
                t_nc.sc.total++;
                if (t_nc.sc.dss == r[2] && t_nc.sc.stencil_ref == (uint32_t)r[8]) {
                    t_nc.sc.hits++; r[0] = 0; r[4] += 8; return 1;
                }
                t_nc.sc.dss = r[2];
                t_nc.sc.stencil_ref = (uint32_t)r[8];
                t_nc.sc.miss[NK_STATE_DS]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            } else if (kind == NK_STATE_BS) {
                uint32_t bf[4];
                if (r[8]) {
                    memcpy(bf, (const void *)(uintptr_t)r[8], 16);
                } else {
                    bf[0] = bf[1] = bf[2] = bf[3] = 0x3f800000u;
                }
                t_nc.sc.total++;
                if (t_nc.sc.bs == r[2] && t_nc.sc.bs_mask == (uint32_t)r[9] &&
                    t_nc.sc.bs_fac[0] == bf[0] && t_nc.sc.bs_fac[1] == bf[1] &&
                    t_nc.sc.bs_fac[2] == bf[2] && t_nc.sc.bs_fac[3] == bf[3]) {
                    t_nc.sc.hits++; r[0] = 0; r[4] += 8; return 1;
                }
                t_nc.sc.bs = r[2];
                t_nc.sc.bs_mask = (uint32_t)r[9];
                t_nc.sc.bs_fac[0] = bf[0]; t_nc.sc.bs_fac[1] = bf[1];
                t_nc.sc.bs_fac[2] = bf[2]; t_nc.sc.bs_fac[3] = bf[3];
                t_nc.sc.miss[NK_STATE_BS]++;
                r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
                r[4] += 8;
                return 1;
            }
        }
    }
    if (__builtin_expect(kind == NK_REG4 || (kind >= NK_UNMAP && kind <= NK_SETPRED), 1)) {
        if (__builtin_expect(kind == NK_COPY_RES, 0)) w64_cb_inval_all();
        t_nc.sc.miss[kind]++;
        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_DRAW_IDX || kind == NK_DRAW, 0)) {
        if (__builtin_expect((uint32_t)r[2] == 0, 0)) { r[0] = 0; r[4] += 8; return 1; }
        t_nc.sc.miss[kind]++;
        r[0] = ((ncall4_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind >= NK_STATE_VS && kind <= NK_STATE_EXEC_CL, 0)) {
        w64_d3d_state_call(&t_nc.sc, kind, r[1], r[2], r[8], r[9], fn, &r[0]);
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_REG8 || (kind >= NK_STATE_VSCB1 && kind <= NK_STATE_VB) || (kind >= NK_MAP && kind <= NK_GET_DATA), 0)) {
        if ((kind == NK_DRAW_IDXI || kind == NK_DRAW_INST) && ((uint32_t)r[2] == 0 || (uint32_t)r[8] == 0)) {
            t_nc.sc.hits++;
            t_nc.sc.total++;
            r[0] = 0;
            r[4] += 8;
            return 1;
        }
        uint64_t sp = r[4];
        if (kind == NK_STATE_VB) {
            if (w64_sc_check_vb(&t_nc.sc, r[1], (uint32_t)r[2], (uint32_t)r[8],
                                (const uint64_t *)(uintptr_t)r[9],
                                (const uint32_t *)(uintptr_t)rd64(sp + 0x28),
                                (const uint32_t *)(uintptr_t)rd64(sp + 0x30))) {
                r[0] = 0;
                r[4] = sp + 8;
                return 1;
            }
        } else if (kind >= NK_STATE_VSCB1 && kind <= NK_STATE_CSCB1) {
            if (w64_cb1_cache_on()) {
                if (w64_sc_check_cb1(&t_nc.sc, kind, r[1], (uint32_t)r[2], (uint32_t)r[8],
                                     (const uint64_t *)(uintptr_t)r[9],
                                     (const uint32_t *)(uintptr_t)rd64(sp + 0x28),
                                     (const uint32_t *)(uintptr_t)rd64(sp + 0x30))) {
                    r[0] = 0;
                    r[4] = sp + 8;
                    return 1;
                }
            } else if (t_nc.sc.valid && t_nc.sc.ctx == r[1]) {
                if (kind == NK_STATE_VSCB1) memset(t_nc.sc.vs_cb, 0xff, sizeof(t_nc.sc.vs_cb));
                else if (kind == NK_STATE_PSCB1) memset(t_nc.sc.ps_cb, 0xff, sizeof(t_nc.sc.ps_cb));
                else if (kind == NK_STATE_GSCB1) memset(t_nc.sc.gs_cb, 0xff, sizeof(t_nc.sc.gs_cb));
                else if (kind == NK_STATE_CSCB1) memset(t_nc.sc.cs_cb, 0xff, sizeof(t_nc.sc.cs_cb));
            }
        } else if (t_nc.sc.valid && t_nc.sc.ctx == r[1]) {
            if (kind == NK_STATE_OMRT_UAV) {
                t_nc.sc.om_cnt = ~0u;
                w64_sc_inval_rt_alias(t_nc.sc.ps_srv, 32);
                w64_sc_inval_rt_alias(t_nc.sc.vs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.cs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.gs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.hs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.ds_srv, 16);
                t_nc.sc.ds_srv_mask = 0;
                t_nc.sc.hs_srv_mask = 0;
            } else if (kind == NK_STATE_CSUAV) {
                w64_sc_inval_rt_alias(t_nc.sc.ps_srv, 32);
                w64_sc_inval_rt_alias(t_nc.sc.vs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.cs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.gs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.hs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.ds_srv, 16);
                t_nc.sc.ds_srv_mask = 0;
                t_nc.sc.hs_srv_mask = 0;
            }
        }
        if (__builtin_expect(kind == NK_UPD_SUB1, 0)) w64_cb_inval_all();
        t_nc.sc.miss[kind]++;
        r[0] = ((ncall8_t)(uintptr_t)fn)(r[1], r[2], r[8], r[9],
                                         rd64(sp + 0x28), rd64(sp + 0x30), rd64(sp + 0x38), rd64(sp + 0x40));
        r[4] += 8;
        return 1;
    }
    if (__builtin_expect(kind == NK_CLEAR_DSV && xmm != NULL, 0)) {
        /* (this, dsv, UINT flags, FLOAT depth in xmm3.f32[0], UINT8 stencil at [rsp+0x28]) */
        uint64_t sp = r[4];
        float depth = ((const float *)xmm)[12];
        t_nc.sc.miss[NK_CLEAR_DSV]++;
        ((void (*)(void *, void *, uint32_t, float, uint8_t))(uintptr_t)fn)(
            (void *)(uintptr_t)r[1], (void *)(uintptr_t)r[2], (uint32_t)r[8], depth, (uint8_t)rd64(sp + 0x28));
        r[4] = sp + 8;
        return 1;
    }
    return 0;
}

void w64_native_call(CPU *c, uint64_t fn)
{
    int kind = kind_of(c, fn);
    if (__builtin_expect(kind == NK_REG4 || (kind >= NK_UNMAP && kind <= NK_SETPRED), 1)) {
        t_nc.sc.miss[kind]++;
        c->rax = ((ncall4_t)(uintptr_t)fn)(c->rcx, c->rdx, c->r8, c->r9);
        c->rsp += 8;
        return;
    }
    if (__builtin_expect(kind == NK_DRAW_IDX || kind == NK_DRAW, 0)) {
        if (__builtin_expect((uint32_t)c->rdx == 0, 0)) { c->rax = 0; c->rsp += 8; return; }
        t_nc.sc.miss[kind]++;
        c->rax = ((ncall4_t)(uintptr_t)fn)(c->rcx, c->rdx, c->r8, c->r9);
        c->rsp += 8;
        return;
    }
    if (__builtin_expect(kind >= NK_STATE_VS && kind <= NK_STATE_EXEC_CL, 0)) {
        w64_d3d_state_call(&t_nc.sc, kind, c->rcx, c->rdx, c->r8, c->r9, fn, &c->rax);
        c->rsp += 8;
        return;
    }
    if (__builtin_expect(kind == NK_REG8 || (kind >= NK_STATE_VSCB1 && kind <= NK_STATE_VB) || (kind >= NK_MAP && kind <= NK_GET_DATA), 0)) {
        if ((kind == NK_DRAW_IDXI || kind == NK_DRAW_INST) && ((uint32_t)c->rdx == 0 || (uint32_t)c->r8 == 0)) {
            t_nc.sc.hits++;
            t_nc.sc.total++;
            c->rax = 0;
            c->rsp += 8;
            return;
        }
        uint64_t sp = c->rsp;
        if (kind == NK_STATE_VB) {
            if (w64_sc_check_vb(&t_nc.sc, c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8,
                                (const uint64_t *)(uintptr_t)c->r9,
                                (const uint32_t *)(uintptr_t)rd64(sp + 0x28),
                                (const uint32_t *)(uintptr_t)rd64(sp + 0x30))) {
                c->rax = 0;
                c->rsp = sp + 8;
                return;
            }
        } else if (kind >= NK_STATE_VSCB1 && kind <= NK_STATE_CSCB1) {
            if (w64_cb1_cache_on()) {
                if (w64_sc_check_cb1(&t_nc.sc, kind, c->rcx, (uint32_t)c->rdx, (uint32_t)c->r8,
                                     (const uint64_t *)(uintptr_t)c->r9,
                                     (const uint32_t *)(uintptr_t)rd64(sp + 0x28),
                                     (const uint32_t *)(uintptr_t)rd64(sp + 0x30))) {
                    c->rax = 0;
                    c->rsp = sp + 8;
                    return;
                }
            } else if (t_nc.sc.valid && t_nc.sc.ctx == c->rcx) {
                if (kind == NK_STATE_VSCB1) memset(t_nc.sc.vs_cb, 0xff, sizeof(t_nc.sc.vs_cb));
                else if (kind == NK_STATE_PSCB1) memset(t_nc.sc.ps_cb, 0xff, sizeof(t_nc.sc.ps_cb));
                else if (kind == NK_STATE_GSCB1) memset(t_nc.sc.gs_cb, 0xff, sizeof(t_nc.sc.gs_cb));
                else if (kind == NK_STATE_CSCB1) memset(t_nc.sc.cs_cb, 0xff, sizeof(t_nc.sc.cs_cb));
            }
        } else if (t_nc.sc.valid && t_nc.sc.ctx == c->rcx) {
            if (kind == NK_STATE_OMRT_UAV) {
                t_nc.sc.om_cnt = ~0u;
                w64_sc_inval_rt_alias(t_nc.sc.ps_srv, 32);
                w64_sc_inval_rt_alias(t_nc.sc.vs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.cs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.gs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.hs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.ds_srv, 16);
                t_nc.sc.ds_srv_mask = 0;
                t_nc.sc.hs_srv_mask = 0;
            } else if (kind == NK_STATE_CSUAV) {
                w64_sc_inval_rt_alias(t_nc.sc.ps_srv, 32);
                w64_sc_inval_rt_alias(t_nc.sc.vs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.cs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.gs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.hs_srv, 16);
                w64_sc_inval_rt_alias(t_nc.sc.ds_srv, 16);
                t_nc.sc.ds_srv_mask = 0;
                t_nc.sc.hs_srv_mask = 0;
            }
        }
        if (__builtin_expect(kind == NK_UPD_SUB || kind == NK_UPD_SUB1, 0)) w64_cb_inval_all();
        t_nc.sc.miss[kind]++;
        c->rax = ((ncall8_t)(uintptr_t)fn)(c->rcx, c->rdx, c->r8, c->r9,
                                           rd64(sp + 0x28), rd64(sp + 0x30), rd64(sp + 0x38), rd64(sp + 0x40));
        c->rsp += 8;
        return;
    }
    switch (kind) {
    case NK_CLEAR_DSV:          /* (this, dsv, UINT flags, FLOAT depth, UINT8 stencil) */
        ((void (*)(void *, void *, uint32_t, float, uint8_t))(uintptr_t)fn)(AP(0), AP(1), AU(2), c->xmm[3].f32[0], (uint8_t)A(4));
        break;
    case NK_SET_MINLOD:         /* (this, resource, FLOAT) */
        ((void (*)(void *, void *, float))(uintptr_t)fn)(AP(0), AP(1), c->xmm[2].f32[0]);
        break;
    case NK_GET_MINLOD: {       /* FLOAT (this, resource) */
        float r = ((float (*)(void *, void *))(uintptr_t)fn)(AP(0), AP(1));
        c->xmm[0].u64[0] = 0; c->xmm[0].u64[1] = 0; c->xmm[0].f32[0] = r;
        break;
    }
    case NK_PRESENT:
    case NK_PRESENT1: {
        int32_t hr = hp_native_present(kind, AP(0), fn, AU(1), AU(2), AP(3));
        /* Gate log: the first Present proves the game got a swap chain and reached its
         * frame loop (vs. hanging in window/device setup). Later presents stay quiet;
         * hp_native_present already logs failures and periodic counts. */
        static int gate;
        if (__atomic_fetch_add(&gate, 1, __ATOMIC_RELAXED) == 0)
            w64_log("[dxgi] Present gate: first Present%s(sync %u, flags %#x) -> %#x",
                    kind == NK_PRESENT1 ? "1" : "", AU(1), AU(2), (uint32_t)hr);
        c->rax = (uint64_t)(uint32_t)hr;
        break;
    }
    case NK_CREATE_SC:          /* (this, device, DXGI_SWAP_CHAIN_DESC*, out) */
        w64_log("[dxgi] CreateSwapChain %ux%u fmt %u, %u buffers, effect %u, flags %#x, windowed %u, hwnd %#llx",
                rd32(A(2)), rd32(A(2) + 4), rd32(A(2) + 16), rd32(A(2) + 40), rd32(A(2) + 64), rd32(A(2) + 68), rd32(A(2) + 56),
                (unsigned long long)rd64(A(2) + 48));
        goto generic;
    case NK_CREATE_SC_HWND:     /* (this, device, hwnd, DXGI_SWAP_CHAIN_DESC1*, fullscreen desc*, output, out) */
        w64_log("[dxgi] CreateSwapChainForHwnd %#llx: %ux%u fmt %u, %u buffers, scaling %u, effect %u, flags %#x, fullscreen desc %s windowed %u",
                (unsigned long long)A(2), rd32(A(3)), rd32(A(3) + 4), rd32(A(3) + 8), rd32(A(3) + 24), rd32(A(3) + 28),
                rd32(A(3) + 32), rd32(A(3) + 40), A(4) ? "yes" : "no", A(4) ? rd32(A(4) + 16) : 1);
        goto generic;
    case NK_RESIZE_BUFFERS:     /* (this, count, w, h, fmt, flags) */
        w64_log("[dxgi] ResizeBuffers(%u, %ux%u, fmt %u, flags %#x)", AU(1), AU(2), AU(3), AU(4), AU(5));
        goto generic;
    generic:
    default:
        if (kind >= 30) {
            uint64_t a[14];
            for (int i = 0; i < 14; i++) a[i] = A(i);
            c->rax = hp_native_trace(kind, fn, a);
            break;
        }
        if (kind >= NK_DESC_FIRST) { c->rax = (uint64_t)(uint32_t)hp_native_desc_call(kind, AP(0), fn, AP(1)); break; }
        c->rax = ((ncall_t)(uintptr_t)fn)(A(0), A(1), A(2), A(3), A(4), A(5), A(6), A(7), A(8), A(9), A(10), A(11), A(12), A(13));
        break;
    }
    c->rsp += 8;
}

/* ---- d3d11.dll / dxgi.dll ---- */
static void D3D11CreateDevice_(CPU *c)
{
    /* (pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
     *  ppDevice, pFeatureLevel, ppImmediateContext) */
    if (AU(3) & 0x800u /* D3D11_CREATE_DEVICE_VIDEO_SUPPORT */) {
        if (AP(7)) *(void **)AP(7) = NULL;
        if (AP(9)) *(void **)AP(9) = NULL;
        w64_log("[d3d11] D3D11CreateDevice(flags=0x%x VIDEO_SUPPORT) -> DXGI_ERROR_UNSUPPORTED", AU(3));
        RET(0x887A0004u);
    }
    int32_t hr = hp_d3d11_create_device(AP(0), AU(1), AU(3), AP(4), AU(5), AU(6), (void **)AP(7), AP(8), (void **)AP(9));
    /* who creates devices (Unity creates more than one): stay strictly below TEB StackBase */
    extern __thread uint8_t *w64_teb;
    uint64_t stack_top = w64_teb ? rd64((uint64_t)(uintptr_t)w64_teb + 8) : (c->rsp + 0x200);
    uint64_t scan_end = c->rsp + 0x1000;
    if (stack_top > c->rsp && stack_top < scan_end) scan_end = stack_top;
    char who[256]; int n = 0, k = 0;
    who[0] = 0;
    for (uint64_t p = c->rsp; k < 8 && p + 8 <= scan_end; p += 8) {
        uint64_t v = rd64(p);
        w64_module_t *m = w64_module_by_va(v);
        if (m && v > m->base + 0x1000) { n += snprintf(who + n, sizeof who - (size_t)n, " %#llx", (unsigned long long)v); k++; }
    }
    w64_log("[d3d11] device created from%s", who);
    RET((uint32_t)hr);
}
static void com_release(void *o)
{
    if (o) ((uint32_t (*)(void *))((void **)*(void **)o)[2])(o);   /* IUnknown::Release */
}
/* D3D11CreateDeviceAndSwapChain(pAdapter, DriverType, Software, Flags, pFeatureLevels,
 * FeatureLevels, SDKVersion, pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel,
 * ppImmediateContext): compose the two calls the game would otherwise make itself -
 * D3D11CreateDevice, then IDXGIFactory::CreateSwapChain(device, desc, ppSwapChain) -
 * instead of failing with E_NOTIMPL, which some titles treat as "no D3D11 at all". */
static void D3D11CreateDeviceAndSwapChain_(CPU *c)
{
    void **pp_sc = (void **)AP(8), **pp_dev = (void **)AP(9), **pp_ctx = (void **)AP(11);
    if (pp_sc) *pp_sc = NULL;
    if (pp_dev) *pp_dev = NULL;
    if (pp_ctx) *pp_ctx = NULL;
    if (!AP(7)) RET(0x80070057u);                                  /* E_INVALIDARG: no swap chain desc */
    if (AU(3) & 0x800u /* D3D11_CREATE_DEVICE_VIDEO_SUPPORT */) {
        w64_log("[d3d11] D3D11CreateDeviceAndSwapChain(flags=0x%x VIDEO_SUPPORT) -> DXGI_ERROR_UNSUPPORTED", AU(3));
        RET(0x887A0004u);
    }
    void *dev = NULL, *ctx = NULL, *sc = NULL, *factory = NULL;
    int32_t hr = hp_d3d11_create_device(AP(0), AU(1), AU(3), AP(4), AU(5), AU(6), &dev, AP(10), &ctx);
    if (hr < 0 || !dev) { com_release(ctx); RET((uint32_t)hr); }
    /* IID_IDXGIFactory {7b7166ec-21c7-44ae-b21a-c9ae321ae369} */
    static const uint8_t iid_factory[16] = { 0xec, 0x66, 0x71, 0x7b, 0xc7, 0x21, 0xae, 0x44,
                                             0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69 };
    hr = hp_dxgi_create_factory(0, iid_factory, &factory);
    if (hr >= 0 && factory) {
        /* IDXGIFactory vtable: IUnknown 0-2, IDXGIObject 3-6, EnumAdapters 7,
         * MakeWindowAssociation 8, GetWindowAssociation 9, CreateSwapChain 10. */
        typedef int32_t (*create_sc_t)(void *, void *, const void *, void **);
        create_sc_t create_sc = (create_sc_t)((void **)*(void **)factory)[10];
        w64_log("[d3d11] D3D11CreateDeviceAndSwapChain: CreateSwapChain %ux%u fmt %u hwnd %#llx",
                rd32(A(7)), rd32(A(7) + 4), rd32(A(7) + 16), (unsigned long long)rd64(A(7) + 48));
        hr = create_sc(factory, dev, AP(7), &sc);
    }
    com_release(factory);
    if (hr < 0 || !sc) {
        w64_log("[d3d11] D3D11CreateDeviceAndSwapChain -> %#x (no swap chain)", (uint32_t)hr);
        com_release(sc); com_release(ctx); com_release(dev);
        RET(hr < 0 ? (uint32_t)hr : 0x80004005u);                /* E_FAIL */
    }
    if (pp_sc) *pp_sc = sc; else com_release(sc);
    if (pp_dev) *pp_dev = dev; else com_release(dev);
    if (pp_ctx) *pp_ctx = ctx; else com_release(ctx);
    w64_log("[d3d11] D3D11CreateDeviceAndSwapChain -> S_OK (device %p, swap chain %p)", dev, sc);
    RET(0);
}
static void CreateDXGIFactory_(CPU *c) { RET((uint32_t)hp_dxgi_create_factory(0, AP(0), (void **)AP(1))); }
static void CreateDXGIFactory2_(CPU *c) { RET((uint32_t)hp_dxgi_create_factory(AU(0), AP(1), (void **)AP(2))); }
static void DXGIGetDebugInterface1_(CPU *c) { RET(0x80004002u); }      /* E_NOINTERFACE */
static void D3DPerf_(CPU *c) { RET(0); }

/* DXVK waitable objects as guest handles (gfx/dxvk/prepare.py) */
uint64_t w64_sem_create(int32_t initial, int32_t max);
void w64_sem_release(uint64_t h);
void *hp_dxvk_sem_create(uint32_t initial, uint32_t max)
{
    uint64_t h = w64_sem_create((int32_t)initial, (int32_t)max);
    w64_log("[dxgi] frame latency waitable object %#llx (initial %u)", (unsigned long long)h, initial);
    return (void *)(uintptr_t)h;
}
void hp_dxvk_sem_release(void *h) { w64_sem_release((uint64_t)(uintptr_t)h); }
void hp_dxvk_event_set(void *h) { w64_sem_release((uint64_t)(uintptr_t)h); }
void hp_dxvk_handle_close(void *h) { w64_handle_close((uint64_t)(uintptr_t)h); }
/* DXVK also writes every line to stderr itself; on Android that goes nowhere, so the runtime log
 * (logcat) gets warnings and errors. */
void hp_dxvk_log(int level, const char *line)
{
#ifdef __ANDROID__
    static int min = -1;
    /* dxvk-only-v2: 2.7.1 device compatibility is Logger::info
     * ("Found device:", "  Skipping: <reason>", "Creating device:",
     * driver/feature dump, swapchain properties) and every info site
     * is one-shot init/presenter state, so the floor is info while
     * the 2.7.1 backend was being device-proven. loggers-off-v1:
     * release floor is error; W64_LOG=1 restores info, HP_DXVK_LOG overrides. */
    if (min < 0) { const char *e = getenv("HP_DXVK_LOG"); const char *v = getenv("W64_LOG");
        min = e && *e ? atoi(e) : (v && *v && strcmp(v, "0") ? 2 : 4); } /* 2=info 3=warn 4=error */
    /* sparse-proof-v1: DXVK device compatibility is info-level and
     * one-shot; without it a release log cannot name an unsupported
     * or skipped driver. Only these three lines, no feature dump. */
    if (level >= min || strstr(line, "Found device:") ||
        strstr(line, "Skipping:") || strstr(line, "Creating device:"))
        w64_log_error("[dxvk] %s", line);
#else
    (void)level; (void)line;
#endif
}

static const w64_export_t d3d_exports[] = {
    { "d3d11.dll", "D3D11CreateDevice", D3D11CreateDevice_ },
    { "d3d11.dll", "D3D11CreateDeviceAndSwapChain", D3D11CreateDeviceAndSwapChain_ },
    { "dxgi.dll", "CreateDXGIFactory", CreateDXGIFactory_ },
    { "dxgi.dll", "CreateDXGIFactory1", CreateDXGIFactory_ },
    { "dxgi.dll", "CreateDXGIFactory2", CreateDXGIFactory2_ },
    { "dxgi.dll", "DXGIGetDebugInterface1", DXGIGetDebugInterface1_ },
    { "d3d9.dll", "D3DPERF_BeginEvent", D3DPerf_ }, { "d3d9.dll", "D3DPERF_EndEvent", D3DPerf_ },
    { 0 }
};
__attribute__((constructor(102))) static void native_call_init(void) { w64_register(d3d_exports); }

/* DXVK (gfx/dxvk/prepare.py): what to do when the game changes render targets.
 *   0 = DXVK's own timer-driven implicit flush, 1 = end the render pass + full barrier,
 *   2 = a submission (Flush). Adreno drivers draw some passes wrongly when several render
 *   passes sharing attachments sit in one command buffer (see trackmania-port-android). */
int hp_rp_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("HP_RP_MODE");
        m = e && *e ? atoi(e) : 0;
        w64_log("[d3d11] render-target change: %s", m == 2 ? "flush" : m == 1 ? "barrier" : "DXVK default");
    }
    return m;
}

const char *hp_userdir(void) { return w64_userdir; }
