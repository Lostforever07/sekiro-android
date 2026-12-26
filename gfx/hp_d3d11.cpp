#include <fcntl.h>
// hp_d3d11.cpp - Direct3D 11 + DXGI for the recompiled 64-bit guest, backed by DXVK native.
//
// No wrapper objects: the guest is identity-mapped and receives DXVK's own interface pointers
// (runtime/src/native_call.c forwards its vtable calls). This file creates the device and the
// factory, and knows the handful of methods the generic forwarding cannot call:
//   - float arguments / results (ClearDepthStencilView, Set/GetResourceMinLOD),
//   - DXGI descriptions with WCHAR names (DXVK native: 4-byte wchar_t, Windows: 2 bytes).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <sys/stat.h>
#include <sys/mman.h>
#include <dirent.h>
#ifdef __ANDROID__
#include <dlfcn.h>
#include <sched.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <malloc.h>
#include <cerrno>
#endif

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

extern "C" {
extern char w64_userdir[1024];
void w64_log(const char* fmt, ...);
void w64_log_error(const char* fmt, ...);
void w64_srv_register(uint64_t srv, int is_static);
void* hp_wsi_host_open(uint32_t w, uint32_t h);
void* hp_wsi_window_handle(void);
void hp_wsi_present_begin(void);
void hp_wsi_present_end(void);
void w64_sem_release(uint64_t h);
int w64_native_image(uint64_t va);   // runtime/src/native_call.c: game library + DXVK libraries
extern uint64_t w64_image_base, w64_image_size;
uint32_t w64_get_worker_tids(int32_t* out, uint32_t cap, uint32_t* out_gen);
void w64_set_render_info(int32_t tid, unsigned long prime_mask);
int w64_get_vregs(uint64_t* bases, uint64_t* sizes, int max_n);
}

extern "C" HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
    const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID, void**);

extern "C" {
void w64_native_set_imm_ctx(void* ctx);
void w64_native_on_present(void);
void w64_prof_start_render_tid(int tid);
void w64_prof_dump_and_reset(void);
void w64_cb_register(uint64_t buf, uint32_t size);
void w64_cb_unregister(uint64_t buf);
}

namespace {
enum { NK_GENERIC = 1, NK_CLEAR_DSV, NK_SET_MINLOD, NK_GET_MINLOD, NK_PRESENT, NK_PRESENT1, NK_CREATE_SC, NK_CREATE_SC_HWND, NK_RESIZE_BUFFERS, NK_REG4, NK_REG8, NK_DESC_FIRST = 16, NK_ENUM_ADAPTER = 30, NK_ENUM_OUTPUT = 31,
       NK_TR_MAP = 40, NK_TR_UPD, NK_TR_UPD1, NK_TR_DI, NK_TR_D, NK_TR_DII, NK_TR_DIN, NK_TEX2D, NK_TEX1D, NK_TEX3D, NK_BUF, NK_SRV,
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
enum { D_ADAPTER, D_ADAPTER1, D_ADAPTER2, D_ADAPTER3, D_OUTPUT, D_OUTPUT1 };

// vtable index of a virtual method from its pointer-to-member (Itanium C++ ABI; AArch64 uses the
// ARM variant with the virtual flag in the adjustment).
template <class T, class M> int vidx(M T::*pm) {
    struct { uintptr_t ptr; intptr_t adj; } r;
    static_assert(sizeof(pm) == sizeof(r), "pointer to member layout");
    std::memcpy(&r, &pm, sizeof r);
#if defined(__aarch64__) || defined(__arm__)
    return (r.adj & 1) ? int(r.ptr / sizeof(void*)) : -1;
#else
    return (r.ptr & 1) ? int((r.ptr - 1) / sizeof(void*)) : -1;
#endif
}

struct Slot { int idx, kind; };

// Is `self` (exactly) an object of interface T, and fn its method at one of the slots?
template <class T> int probe(void* self, uint64_t fn, const Slot* slots, int n) {
    IUnknown* u = static_cast<IUnknown*>(self);
    void** vt0 = *reinterpret_cast<void***>(self);
    int cand = 0;       // only ask the object (QueryInterface) when fn sits in one of the slots
    // dxvk-modern-v2: a small DXVK vtable (factory) is probed for
    // context-sized slot indexes; never read a slot outside the
    // registered host images, where a shared library's segment
    // may simply end.
    for (int i = 0; i < n; i++)
        if (slots[i].idx >= 0 &&
            w64_native_image(reinterpret_cast<uint64_t>(vt0 + slots[i].idx)) &&
            reinterpret_cast<uint64_t>(vt0[slots[i].idx]) == fn) cand = 1;
    if (!cand) return 0;
    void* p = nullptr;
    if (FAILED(u->QueryInterface(__uuidof(T), &p)) || !p) return 0;
    bool same = p == self;
    static_cast<IUnknown*>(p)->Release();
    if (!same) return 0;
    void** vt = *reinterpret_cast<void***>(self);
    for (int i = 0; i < n; i++)
        if (slots[i].idx >= 0 &&
            w64_native_image(reinterpret_cast<uint64_t>(vt + slots[i].idx)) &&
            reinterpret_cast<uint64_t>(vt[slots[i].idx]) == fn) return slots[i].kind;
    return 0;
}

bool g_logged_slots = false;
}  // namespace

// ---- D3D11 trace (HP_D3DTRACE="first-last" frames): draw parameters and hashes of the data the
// GPU reads, to compare the host (x86-64, lavapipe) with a device draw by draw.
static unsigned long g_frame;
static unsigned g_draw_no;
/* HUD frame stats: real (non-TEST) presents, EMA frame interval, last present time. */
static std::atomic<uint64_t> g_hud_frames{0}, g_hud_interval_us{0}, g_hud_last_ns{0};
static int g_tr_first = -1, g_tr_last = -1;
static bool trace_on() {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("HP_D3DTRACE");
        on = e && std::sscanf(e, "%d-%d", &g_tr_first, &g_tr_last) == 2;
        if (on) w64_log("[trace] D3D11 trace for frames %d-%d", g_tr_first, g_tr_last);
    }
    return on > 0;
}
static bool tr_now() { return trace_on() && (long)g_frame >= g_tr_first && (long)g_frame <= g_tr_last; }
struct Mem { const uint8_t* p = nullptr; size_t n = 0; std::vector<uint8_t> copy; };
static std::mutex g_tr_mu;
static std::unordered_map<void*, Mem> g_mem;      // buffer -> CPU-side contents
static uint64_t fnv(const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
static size_t buf_size(ID3D11Resource* r) {
    D3D11_RESOURCE_DIMENSION d; r->GetType(&d);
    if (d != D3D11_RESOURCE_DIMENSION_BUFFER) return 0;
    D3D11_BUFFER_DESC bd; static_cast<ID3D11Buffer*>(r)->GetDesc(&bd);
    return bd.ByteWidth;
}
static const uint8_t* mem_of(void* buf, size_t* n) {
    auto it = g_mem.find(buf);
    if (it == g_mem.end()) { *n = 0; return nullptr; }
    *n = it->second.n;
    return it->second.copy.empty() ? it->second.p : it->second.copy.data();
}
static void tr_draw(ID3D11DeviceContext* c, const char* what, UINT count, UINT start, INT base, UINT inst) {
    std::lock_guard<std::mutex> l(g_tr_mu);
    ID3D11Buffer* ib = nullptr; DXGI_FORMAT fmt; UINT ioff = 0;
    c->IAGetIndexBuffer(&ib, &fmt, &ioff);
    ID3D11Buffer* vb[2] = {}; UINT st[2] = {}, vo[2] = {};
    c->IAGetVertexBuffers(0, 2, vb, st, vo);
    char line[1024]; int o = 0;
    o += std::snprintf(line + o, sizeof line - o, "[tr] f%lu d%u %s n=%u s=%u b=%d i=%u", g_frame, g_draw_no, what, count, start, base, inst);
    long lo = 0, hi = -1;
    if (ib && (what[0] == 'I')) {
        size_t n; const uint8_t* m = mem_of(ib, &n);
        UINT isz = fmt == DXGI_FORMAT_R16_UINT ? 2 : 4;
        size_t a = ioff + (size_t)start * isz, len = (size_t)count * isz;
        if (m && a + len <= n) {
            lo = 0x7fffffff; hi = -1;
            for (UINT k = 0; k < count; k++) {
                uint32_t v = isz == 2 ? *reinterpret_cast<const uint16_t*>(m + a + k * 2) : *reinterpret_cast<const uint32_t*>(m + a + k * 4);
                if ((long)v < lo) lo = v; if ((long)v > hi) hi = v;
            }
            o += std::snprintf(line + o, sizeof line - o, " ih=%016llx[%ld..%ld]", (unsigned long long)fnv(m + a, len), lo, hi);
        } else o += std::snprintf(line + o, sizeof line - o, " ih=?");
    } else if (what[0] != 'I') { lo = start; hi = (long)start + count - 1; }
    for (int s = 0; s < 2; s++) {
        if (!vb[s]) continue;
        size_t n; const uint8_t* m = mem_of(vb[s], &n);
        long f = lo + (what[0] == 'I' ? base : 0), t = hi + (what[0] == 'I' ? base : 0);
        size_t a = vo[s] + (size_t)(f < 0 ? 0 : f) * st[s], len = (t >= f) ? (size_t)(t - f + 1) * st[s] : 0;
        if (m && len && a + len <= n) o += std::snprintf(line + o, sizeof line - o, " v%d=%016llx/%u", s, (unsigned long long)fnv(m + a, len), st[s]);
        else o += std::snprintf(line + o, sizeof line - o, " v%d=?/%u", s, st[s]);
    }
    ID3D11DeviceContext1* c1 = nullptr;
    c->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&c1));
    for (int stage = 0; stage < 2; stage++) {
        ID3D11Buffer* cb[4] = {}; UINT first[4] = {}, num[4] = {};
        if (c1) { if (stage) c1->PSGetConstantBuffers1(0, 4, cb, first, num); else c1->VSGetConstantBuffers1(0, 4, cb, first, num); }
        for (int k = 0; k < 4; k++) {
            if (!cb[k]) continue;
            size_t n; const uint8_t* m = mem_of(cb[k], &n);
            size_t a = (size_t)first[k] * 16, len = num[k] ? (size_t)num[k] * 16 : n;
            if (m && a < n) { if (a + len > n) len = n - a; o += std::snprintf(line + o, sizeof line - o, " %c%d=%016llx", stage ? 'p' : 'v', k, (unsigned long long)fnv(m + a, len)); }
            else o += std::snprintf(line + o, sizeof line - o, " %c%d=?", stage ? 'p' : 'v', k);
            cb[k]->Release();
        }
    }
    if (c1) c1->Release();
    if (ib) ib->Release();
    for (auto* b : vb) if (b) b->Release();
    w64_log("%s", line);
}

// ---- render target dump (HP_D3DDUMP="frame:first-last" draw numbers within that frame) -------
// After each selected draw the first bound render target is copied to a staging texture and
// written raw to <user dir>/dump/f<frame>_d<draw>.raw (header: w h dxgi-format row-pitch).
extern "C" const char* hp_userdir(void);
static long g_dump_frame = -1, g_dump_a = 0, g_dump_b = -1;
static void dump_rt(ID3D11DeviceContext* c) {
    static int init = 0;
    if (!init) { init = 1; const char* e = getenv("HP_D3DDUMP"); if (e) std::sscanf(e, "%ld:%ld-%ld", &g_dump_frame, &g_dump_a, &g_dump_b); }
    if ((long)g_frame != g_dump_frame || (long)g_draw_no < g_dump_a || (long)g_draw_no > g_dump_b) return;
    ID3D11RenderTargetView* rtv = nullptr;
    c->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv) return;
    ID3D11Resource* res = nullptr; rtv->GetResource(&res);
    D3D11_RENDER_TARGET_VIEW_DESC vd; rtv->GetDesc(&vd);
    rtv->Release();
    ID3D11Texture2D* tex = nullptr;
    if (!res || FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex)))) { if (res) res->Release(); return; }
    res->Release();
    D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d);
    UINT mip = vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D ? vd.Texture2D.MipSlice : 0;
    UINT slice = vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY ? vd.Texture2DArray.FirstArraySlice : 0;
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Width = std::max(1u, d.Width >> mip); sd.Height = std::max(1u, d.Height >> mip);
    sd.MipLevels = 1; sd.ArraySize = 1; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
    ID3D11Device* dev = nullptr; c->GetDevice(&dev);
    ID3D11Texture2D* st = nullptr;
    if (dev && d.SampleDesc.Count == 1 && SUCCEEDED(dev->CreateTexture2D(&sd, nullptr, &st))) {
        c->CopySubresourceRegion(st, 0, 0, 0, 0, tex, D3D11CalcSubresource(mip, slice, d.MipLevels), nullptr);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(c->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            char path[1200];
            std::snprintf(path, sizeof path, "%s/dump", hp_userdir());
            mkdir(path, 0777);
            std::snprintf(path, sizeof path, "%s/dump/f%lu_d%03u.raw", hp_userdir(), g_frame, g_draw_no);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fprintf(f, "%u %u %u %u\n", sd.Width, sd.Height, unsigned(d.Format), m.RowPitch);
                std::fwrite(m.pData, 1, (size_t)m.RowPitch * sd.Height, f);
                std::fclose(f);
                w64_log("[trace] dumped draw %u: %ux%u fmt %u (view fmt %u) mip %u slice %u -> %s", g_draw_no, sd.Width, sd.Height,
                        unsigned(d.Format), unsigned(vd.Format), mip, slice, path);
            }
            c->Unmap(st, 0);
        }
        st->Release();
    }
    if (dev) dev->Release();
    tex->Release();
}

// ---- HP_RESLOG: live D3D11 resource memory by kind ---------------------------------------------
// Every created buffer/texture gets a private-data object whose last Release (when DXVK destroys
// the resource) takes its estimated size off again; hp_reslog_report() logs the totals.
enum { RK_TEX, RK_CUBE, RK_RT, RK_DEPTH, RK_UAVTEX, RK_TEX3D, RK_STAGING, RK_DYNAMIC, RK_VB, RK_IB, RK_CB, RK_SBUF, RK_BUF, RK_N };
static const char* const rk_name[RK_N] = { "tex", "cube", "rt", "depth", "uav-tex", "tex3d", "staging", "dynamic", "vb", "ib", "cb", "sbuf", "buf" };
static std::atomic<int64_t> g_rk_bytes[RK_N], g_rk_count[RK_N], g_rk_peak;
static const GUID HP_RES_GUID = { 0x5e7d0001, 0x48b2, 0x4c1e, { 0x9a, 0x51, 0x68, 0x70, 0x2d, 0x72, 0x65, 0x73 } };
struct ResTrack final : public IUnknown {
    std::atomic<ULONG> ref{ 1 }; int kind = 0; int64_t bytes = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** p) override { if (p) *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref;
        if (!r) { g_rk_bytes[kind] -= bytes; g_rk_count[kind]--; delete this; }
        return r;
    }
};
static const GUID HP_CB_GUID = { 0x5e7d0073, 0x48b2, 0x4c1e, { 0x9a, 0x51, 0x68, 0x70, 0x2d, 0x63, 0x62, 0x37 } };
struct CbCacheTrack final : public IUnknown {
    std::atomic<ULONG> ref{ 1 };
    uint64_t buf = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** p) override { if (p) *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref;
        if (!r) { if (buf) w64_cb_unregister(buf); delete this; }
        return r;
    }
};
static uint32_t fmt_bits(DXGI_FORMAT f, bool* bc) {
    *bc = false;
    switch (f) {
    case DXGI_FORMAT_BC1_TYPELESS: case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM: *bc = true; return 4;
    case DXGI_FORMAT_BC2_TYPELESS: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS: case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS: case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: *bc = true; return 8;
    default: break;
    }
    if (f >= DXGI_FORMAT_R32G32B32A32_TYPELESS && f <= DXGI_FORMAT_R32G32B32A32_SINT) return 128;
    if (f >= DXGI_FORMAT_R32G32B32_TYPELESS && f <= DXGI_FORMAT_R32G32B32_SINT) return 96;
    if (f >= DXGI_FORMAT_R16G16B16A16_TYPELESS && f <= DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) return 64;
    if (f >= DXGI_FORMAT_R10G10B10A2_TYPELESS && f <= DXGI_FORMAT_X24_TYPELESS_G8_UINT) return 32;
    if (f >= DXGI_FORMAT_R8G8_TYPELESS && f <= DXGI_FORMAT_R16_SINT) return 16;
    if (f >= DXGI_FORMAT_R8_TYPELESS && f <= DXGI_FORMAT_A8_UNORM) return 8;
    if (f >= DXGI_FORMAT_B5G6R5_UNORM && f <= DXGI_FORMAT_B5G5R5A1_UNORM) return 16;
    return 32;
}
static int64_t tex_bytes(uint32_t w, uint32_t h, uint32_t d, uint32_t mips, uint32_t arr, DXGI_FORMAT f) {
    bool bc; uint32_t bits = fmt_bits(f, &bc);
    if (!mips) { uint32_t m = std::max(w, std::max(h, d)); mips = 1; while (m > 1) { m >>= 1; mips++; } }
    int64_t t = 0;
    for (uint32_t i = 0; i < mips; i++) {
        uint64_t mw = std::max(1u, w >> i), mh = std::max(1u, h >> i), md = std::max(1u, d >> i);
        t += bc ? (int64_t)((mw + 3) / 4 * ((mh + 3) / 4) * bits * 2 * md) : (int64_t)(mw * mh * md * bits / 8);
    }
    return t * arr;
}
extern "C" void hp_reslog_report(void) {
    char line[1024]; int o = 0; int64_t tot = 0;
    for (int k = 0; k < RK_N; k++) {
        int64_t b = g_rk_bytes[k];
        tot += b;
        if (g_rk_count[k]) o += std::snprintf(line + o, sizeof line - o, " %s %lld MB/%lld", rk_name[k], (long long)(b >> 20), (long long)g_rk_count[k].load());
    }
    if (tot > g_rk_peak) g_rk_peak = tot;
    w64_log("[res] live %lld MB (peak %lld):%s", (long long)(tot >> 20), (long long)(g_rk_peak >> 20), line);
}
static void res_track(uint64_t out, int kind, int64_t bytes) {
    auto* r = out ? *reinterpret_cast<ID3D11Resource**>(out) : nullptr;
    if (!r) return;
    g_rk_bytes[kind] += bytes; g_rk_count[kind]++;
    auto* t = new ResTrack; t->kind = kind; t->bytes = bytes;
    r->SetPrivateDataInterface(HP_RES_GUID, t);
    t->Release();
    static std::atomic<unsigned> n{ 0 };
    if (++n % 2000 == 0 || bytes >= (32 << 20)) {
        if (bytes >= (32 << 20)) w64_log("[res] big %s %lld MB", rk_name[kind], (long long)(bytes >> 20));
        hp_reslog_report();
    }
}
static int tex_kind(UINT usage, UINT bind, UINT misc, bool is3d) {
    if (usage == D3D11_USAGE_STAGING) return RK_STAGING;
    if (bind & D3D11_BIND_DEPTH_STENCIL) return RK_DEPTH;
    if (bind & D3D11_BIND_RENDER_TARGET) return RK_RT;
    if (bind & D3D11_BIND_UNORDERED_ACCESS) return RK_UAVTEX;
    if (is3d) return RK_TEX3D;
    if (misc & D3D11_RESOURCE_MISC_TEXTURECUBE) return RK_CUBE;
    if (usage == D3D11_USAGE_DYNAMIC) return RK_DYNAMIC;
    return RK_TEX;
}

using NFn = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t hp_native_trace(int kind, uint64_t fn, const uint64_t* a) {
    auto call = [&]() { return reinterpret_cast<NFn>(fn)(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]); };
    auto* c = reinterpret_cast<ID3D11DeviceContext*>(a[0]);
    switch (kind) {
    case NK_ENUM_ADAPTER: {     /* IDXGIFactory::EnumAdapters[1](this, index, out**) */
        uint64_t r = call();
        static unsigned n;
        if (n++ < 40) w64_log("[dxgi] EnumAdapters(%u) -> %#x adapter %p", uint32_t(a[1]), uint32_t(r),
                              (a[2] && uint32_t(r) == 0) ? *reinterpret_cast<void**>(a[2]) : nullptr);
        return r;
    }
    case NK_ENUM_OUTPUT: {      /* IDXGIAdapter::EnumOutputs(this, index, out**) */
        uint64_t r = call();
        static unsigned n;
        if (n++ < 40) w64_log("[dxgi] EnumOutputs(%u) -> %#x output %p", uint32_t(a[1]), uint32_t(r),
                              (a[2] && uint32_t(r) == 0) ? *reinterpret_cast<void**>(a[2]) : nullptr);
        return r;
    }
    case NK_TEX2D: {            // (this, desc*, initial data*, out**): HP_TEXLOG / HP_RESLOG / W64_LOW_TEX
        auto* d = reinterpret_cast<const D3D11_TEXTURE2D_DESC*>(a[1]);
        uint64_t a1 = a[1], a2 = a[2];
        static int low_tex_cap = -1;
        static unsigned long low_tex_hits = 0;
        if (low_tex_cap < 0) {
            const char* e = getenv("W64_LOW_TEX");
            low_tex_cap = (e && *e) ? atoi(e) : 0;
        }
        D3D11_TEXTURE2D_DESC low_desc;
        if (low_tex_cap >= 16 && d && a2 &&
            (d->Usage == D3D11_USAGE_IMMUTABLE || d->Usage == D3D11_USAGE_DEFAULT) &&
            d->BindFlags == D3D11_BIND_SHADER_RESOURCE &&
            d->CPUAccessFlags == 0 && d->MiscFlags == 0 &&
            d->ArraySize == 1 && d->SampleDesc.Count == 1 &&
            d->MipLevels >= 3 &&
            (d->Width > (UINT)low_tex_cap || d->Height > (UINT)low_tex_cap)) {
            UINT skip = 0, w = d->Width, h = d->Height;
            while (skip + 1 < d->MipLevels &&
                   (w > (UINT)low_tex_cap || h > (UINT)low_tex_cap) &&
                   w >= 8 && h >= 8 && ((w >> 1) % 4 == 0) && ((h >> 1) % 4 == 0)) {
                w >>= 1; h >>= 1; skip++;
            }
            if (skip > 0) {
                low_desc = *d;
                low_desc.Width = w;
                low_desc.Height = h;
                low_desc.MipLevels = d->MipLevels - skip;
                a1 = reinterpret_cast<uint64_t>(&low_desc);
                a2 = reinterpret_cast<uint64_t>(reinterpret_cast<const D3D11_SUBRESOURCE_DATA*>(a2) + skip);
                d = &low_desc;
                if (++low_tex_hits == 1 || low_tex_hits == 100 || low_tex_hits % 500 == 0)
                    w64_log_error("[tex] W64_LOW_TEX=%d TEX2D-capped #%lu -> %ux%u (mips %u, skipped %u)",
                                  low_tex_cap, low_tex_hits, w, h, low_desc.MipLevels, skip);
            }
        }
        static unsigned long n, bytes;
        if (d && d->Width * d->Height >= 512 * 512 && getenv("HP_TEXLOG")) {
            n++; bytes += (unsigned long)d->Width * d->Height * d->ArraySize / 1024;
            if (n <= 60 || n % 100 == 0)
                w64_log("[tex] #%lu %ux%u mips %u arr %u fmt %u bind %#x  (sum ~%lu MB of px)", n, d->Width, d->Height, d->MipLevels,
                        d->ArraySize, unsigned(d->Format), d->BindFlags, bytes / 1024);
        }
        uint64_t r = reinterpret_cast<NFn>(fn)(a[0], a1, a2, a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
        if (uint32_t(r) == 0 && d) {
            int k = tex_kind(d->Usage, d->BindFlags, d->MiscFlags, false);
            int64_t b = tex_bytes(d->Width, d->Height, 1, d->MipLevels, d->ArraySize, d->Format) * std::max(1u, d->SampleDesc.Count);
            static int verbose = -1;
            if (verbose < 0) { const char* e = getenv("HP_RESLOG"); verbose = e && atoi(e) >= 2; }
            if (verbose && b >= (2 << 20) && k != RK_TEX)
                w64_log("[res] %s %ux%u mips %u arr %u fmt %u ms %u bind %#x misc %#x: %lld KB", rk_name[k], d->Width, d->Height, d->MipLevels,
                        d->ArraySize, unsigned(d->Format), d->SampleDesc.Count, d->BindFlags, d->MiscFlags, (long long)(b >> 10));
            res_track(a[3], k, b);
        }
        return r;
    }
    case NK_SRV: {              // (this, pResource, pDesc, ppSRView): W64_LOW_TEX MostDetailedMip clamp
        static int low_tex_cap = -1;
        static unsigned long srv_seen = 0;
        static unsigned long srv_cap_hits = 0;
        if (low_tex_cap < 0) {
            const char* e = getenv("W64_LOW_TEX");
            low_tex_cap = (e && *e) ? atoi(e) : 0;
            w64_log_error("[tex] NK_SRV active (W64_LOW_TEX=%d)", low_tex_cap);
        }
        uint64_t a2 = a[2];
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd;
        if (low_tex_cap >= 16 && a[1]) {
            auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
            D3D11_RESOURCE_DIMENSION rtype = D3D11_RESOURCE_DIMENSION_UNKNOWN;
            res->GetType(&rtype);
            if (rtype == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                D3D11_TEXTURE2D_DESC td;
                reinterpret_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
                if (srv_seen < 3 && td.MipLevels >= 3 && td.Width >= 256) {
                    int dim = a2 ? (int)reinterpret_cast<const D3D11_SHADER_RESOURCE_VIEW_DESC*>(a2)->ViewDimension : -1;
                    w64_log_error("[tex] SRV sample #%lu %ux%u mips=%u arr=%u bind=0x%x dim=%d",
                                  ++srv_seen, td.Width, td.Height, td.MipLevels, td.ArraySize, td.BindFlags, dim);
                }
                if ((td.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) == 0 &&
                    td.MipLevels >= 3 &&
                    td.SampleDesc.Count == 1 &&
                    (td.Width > (UINT)low_tex_cap || td.Height > (UINT)low_tex_cap)) {
                    UINT skip = 0, w = td.Width, h = td.Height;
                    while (skip + 1 < td.MipLevels && (w > (UINT)low_tex_cap || h > (UINT)low_tex_cap)) {
                        w >>= 1; h >>= 1; skip++;
                    }
                    if (skip > 0) {
                        if (!a2 && (td.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) == 0) {
                            std::memset(&srvd, 0, sizeof(srvd));
                            srvd.Format = td.Format;
                            if (td.ArraySize > 1) {
                                srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
                                srvd.Texture2DArray.MostDetailedMip = skip;
                                srvd.Texture2DArray.MipLevels = td.MipLevels - skip;
                                srvd.Texture2DArray.FirstArraySlice = 0;
                                srvd.Texture2DArray.ArraySize = td.ArraySize;
                            } else {
                                srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                                srvd.Texture2D.MostDetailedMip = skip;
                                srvd.Texture2D.MipLevels = td.MipLevels - skip;
                            }
                            a2 = reinterpret_cast<uint64_t>(&srvd);
                            if (++srv_cap_hits == 1 || srv_cap_hits == 100 || srv_cap_hits % 500 == 0)
                                w64_log_error("[tex] W64_LOW_TEX=%d SRV-capped #%lu -> %ux%u (skip %u/%u mips, default arr=%u)",
                                              low_tex_cap, srv_cap_hits, w, h, skip, td.MipLevels, td.ArraySize);
                        } else if (a2) {
                            srvd = *reinterpret_cast<const D3D11_SHADER_RESOURCE_VIEW_DESC*>(a2);
                            if (srvd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
                                srvd.Texture2D.MostDetailedMip < skip) {
                                UINT delta = skip - srvd.Texture2D.MostDetailedMip;
                                srvd.Texture2D.MostDetailedMip = skip;
                                if (srvd.Texture2D.MipLevels != (UINT)-1) {
                                    srvd.Texture2D.MipLevels = (srvd.Texture2D.MipLevels > delta)
                                        ? (srvd.Texture2D.MipLevels - delta) : 1u;
                                }
                                a2 = reinterpret_cast<uint64_t>(&srvd);
                                if (++srv_cap_hits == 1 || srv_cap_hits == 100 || srv_cap_hits % 500 == 0)
                                    w64_log_error("[tex] W64_LOW_TEX=%d SRV-capped #%lu -> %ux%u (skip %u/%u mips, 2D)",
                                                  low_tex_cap, srv_cap_hits, w, h, skip, td.MipLevels);
                            } else if (srvd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY &&
                                       srvd.Texture2DArray.MostDetailedMip < skip) {
                                UINT delta = skip - srvd.Texture2DArray.MostDetailedMip;
                                srvd.Texture2DArray.MostDetailedMip = skip;
                                if (srvd.Texture2DArray.MipLevels != (UINT)-1) {
                                    srvd.Texture2DArray.MipLevels = (srvd.Texture2DArray.MipLevels > delta)
                                        ? (srvd.Texture2DArray.MipLevels - delta) : 1u;
                                }
                                a2 = reinterpret_cast<uint64_t>(&srvd);
                                if (++srv_cap_hits == 1 || srv_cap_hits == 100 || srv_cap_hits % 500 == 0)
                                    w64_log_error("[tex] W64_LOW_TEX=%d SRV-capped #%lu -> %ux%u (skip %u/%u mips, 2DArray)",
                                                  low_tex_cap, srv_cap_hits, w, h, skip, td.MipLevels);
                            }
                        }
                    }
                }
            }
        }
        uint64_t r = reinterpret_cast<NFn>(fn)(a[0], a[1], a2, a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13]);
        if (uint32_t(r) == 0 && a[3]) {
            void* srv = *reinterpret_cast<void* const*>(a[3]);
            if (srv) {
                int is_static = 0;
                if (a[1]) {
                    auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
                    D3D11_RESOURCE_DIMENSION rtype = D3D11_RESOURCE_DIMENSION_UNKNOWN;
                    res->GetType(&rtype);
                    const UINT kWr = D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS;
                    if (rtype == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                        D3D11_TEXTURE2D_DESC td;
                        reinterpret_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
                        is_static = ((td.BindFlags & kWr) == 0 && td.Usage != D3D11_USAGE_STAGING) ? 1 : 0;
                    } else if (rtype == D3D11_RESOURCE_DIMENSION_TEXTURE1D) {
                        D3D11_TEXTURE1D_DESC td;
                        reinterpret_cast<ID3D11Texture1D*>(res)->GetDesc(&td);
                        is_static = ((td.BindFlags & kWr) == 0 && td.Usage != D3D11_USAGE_STAGING) ? 1 : 0;
                    } else if (rtype == D3D11_RESOURCE_DIMENSION_TEXTURE3D) {
                        D3D11_TEXTURE3D_DESC td;
                        reinterpret_cast<ID3D11Texture3D*>(res)->GetDesc(&td);
                        is_static = ((td.BindFlags & kWr) == 0 && td.Usage != D3D11_USAGE_STAGING) ? 1 : 0;
                    }
                }
                w64_srv_register(reinterpret_cast<uint64_t>(srv), is_static);
            }
        }
        return r;
    }
    case NK_TEX1D: {
        auto* d = reinterpret_cast<const D3D11_TEXTURE1D_DESC*>(a[1]);
        uint64_t r = call();
        if (uint32_t(r) == 0 && d) {
            res_track(a[3], tex_kind(d->Usage, d->BindFlags, d->MiscFlags, false), tex_bytes(d->Width, 1, 1, d->MipLevels, d->ArraySize, d->Format));
        }
        return r;
    }
    case NK_TEX3D: {
        auto* d = reinterpret_cast<const D3D11_TEXTURE3D_DESC*>(a[1]);
        uint64_t r = call();
        if (uint32_t(r) == 0 && d) {
            res_track(a[3], tex_kind(d->Usage, d->BindFlags, d->MiscFlags, true), tex_bytes(d->Width, d->Height, d->Depth, d->MipLevels, 1, d->Format));
        }
        return r;
    }
    case NK_BUF: {
        auto* d = reinterpret_cast<const D3D11_BUFFER_DESC*>(a[1]);
        uint64_t r = call();
        if (uint32_t(r) == 0 && d && a[3]) {
            static int s_reslog = -1;
            if (s_reslog < 0) s_reslog = (getenv("HP_TEXLOG") || getenv("HP_RESLOG") || (getenv("W64_LOW_TEX") && atoi(getenv("W64_LOW_TEX")) >= 16)) ? 1 : 0;
            if (s_reslog) {
                int k = d->Usage == D3D11_USAGE_STAGING ? RK_STAGING : (d->BindFlags & D3D11_BIND_VERTEX_BUFFER) ? RK_VB
                      : (d->BindFlags & D3D11_BIND_INDEX_BUFFER) ? RK_IB : (d->BindFlags & D3D11_BIND_CONSTANT_BUFFER) ? RK_CB
                      : (d->MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || (d->BindFlags & D3D11_BIND_UNORDERED_ACCESS) ? RK_SBUF : RK_BUF;
                res_track(a[3], k, d->ByteWidth);
            }
            if (d->BindFlags == D3D11_BIND_CONSTANT_BUFFER && d->Usage == D3D11_USAGE_DEFAULT &&
                d->CPUAccessFlags == 0 && d->MiscFlags == 0 && d->ByteWidth > 0 && d->ByteWidth <= 4096) {
                auto* b = *reinterpret_cast<ID3D11Buffer**>(a[3]);
                if (b) {
                    uint64_t bva = (uint64_t)(uintptr_t)b;
                    w64_cb_register(bva, d->ByteWidth);
                    auto* ct = new CbCacheTrack;
                    ct->buf = bva;
                    b->SetPrivateDataInterface(HP_CB_GUID, ct);
                    ct->Release();
                }
            }
        }
        return r;
    }
    case NK_TR_MAP: {           // (this, res, sub, type, flags, D3D11_MAPPED_SUBRESOURCE*)
        uint64_t r = call();
        if (uint32_t(r) == 0 && a[5]) {
            auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
            size_t n = buf_size(res);
            if (n) { std::lock_guard<std::mutex> l(g_tr_mu); Mem& m = g_mem[res]; m.p = *reinterpret_cast<uint8_t**>(a[5]); m.n = n; m.copy.clear(); }
        }
        return r;
    }
    case NK_TR_UPD: case NK_TR_UPD1: {  // (this, dst, sub, box, src, rowpitch, depthpitch[, flags])
        auto* res = reinterpret_cast<ID3D11Resource*>(a[1]);
        size_t n = buf_size(res);
        if (n && a[4]) {
            std::lock_guard<std::mutex> l(g_tr_mu);
            Mem& m = g_mem[res];
            if (m.copy.size() != n) { m.copy.assign(n, 0); }
            m.n = n; m.p = nullptr;
            const D3D11_BOX* box = reinterpret_cast<const D3D11_BOX*>(a[3]);
            size_t lo = box ? box->left : 0, hi = box ? box->right : n;
            if (hi > n) hi = n;
            if (hi > lo) std::memcpy(m.copy.data() + lo, reinterpret_cast<const void*>(a[4]), hi - lo);
        }
        return call();
    }
    case NK_TR_DI: case NK_TR_D: case NK_TR_DII: case NK_TR_DIN: {
        static unsigned long last_frame;
        if (g_frame != last_frame) { last_frame = g_frame; g_draw_no = 0; }
        g_draw_no++;
        if (tr_now()) {
            if (kind == NK_TR_DI) tr_draw(c, "IDX", uint32_t(a[1]), uint32_t(a[2]), int32_t(a[3]), 1);
            else if (kind == NK_TR_D) tr_draw(c, "DRW", uint32_t(a[1]), uint32_t(a[2]), 0, 1);
            else if (kind == NK_TR_DII) tr_draw(c, "IDXI", uint32_t(a[1]), uint32_t(a[3]), int32_t(a[4]), uint32_t(a[2]));
            else tr_draw(c, "DRWI", uint32_t(a[1]), uint32_t(a[3]), 0, uint32_t(a[2]));
        }
        uint64_t r = call();
        dump_rt(c);
        return r;
    }
    }
    return call();
}

extern "C" int hp_native_classify(void* self, uint64_t fn) {
    static const Slot ctx[] = {
        { vidx(&ID3D11DeviceContext::ClearDepthStencilView), NK_CLEAR_DSV },
        { vidx(&ID3D11DeviceContext::SetResourceMinLOD), NK_SET_MINLOD },
        { vidx(&ID3D11DeviceContext::GetResourceMinLOD), NK_GET_MINLOD },
    };
    static const Slot adapter[] = {
        { vidx(&IDXGIAdapter::GetDesc), NK_DESC_FIRST + D_ADAPTER },
        { vidx(&IDXGIAdapter1::GetDesc1), NK_DESC_FIRST + D_ADAPTER1 },
        { vidx(&IDXGIAdapter::EnumOutputs), NK_ENUM_OUTPUT },
        { vidx(&IDXGIAdapter2::GetDesc2), NK_DESC_FIRST + D_ADAPTER2 },
        { vidx(&IDXGIAdapter4::GetDesc3), NK_DESC_FIRST + D_ADAPTER3 },
    };
    static const Slot output[] = {
        { vidx(&IDXGIOutput::GetDesc), NK_DESC_FIRST + D_OUTPUT },
        { vidx(&IDXGIOutput6::GetDesc1), NK_DESC_FIRST + D_OUTPUT1 },
    };
    static const Slot swap[] = {
        { vidx(&IDXGISwapChain::Present), NK_PRESENT },
        { vidx(&IDXGISwapChain1::Present1), NK_PRESENT1 },
        { vidx(&IDXGISwapChain::ResizeBuffers), NK_RESIZE_BUFFERS },
    };
    static const Slot factory[] = {
        { vidx(&IDXGIFactory::CreateSwapChain), NK_CREATE_SC },
        { vidx(&IDXGIFactory2::CreateSwapChainForHwnd), NK_CREATE_SC_HWND },
        { vidx(&IDXGIFactory::EnumAdapters), NK_ENUM_ADAPTER },
        { vidx(&IDXGIFactory1::EnumAdapters1), NK_ENUM_ADAPTER },
    };
    if (!g_logged_slots) {
        g_logged_slots = true;
        w64_log("[d3d11] vtable slots: ClearDSV %d MinLOD %d/%d, adapter desc %d/%d/%d/%d, output desc %d/%d",
                ctx[0].idx, ctx[1].idx, ctx[2].idx, adapter[0].idx, adapter[1].idx, adapter[3].idx, adapter[4].idx,
                output[0].idx, output[1].idx);
    }
    int k;
    if ((k = probe<ID3D11DeviceContext>(self, fn, ctx, 3))) return k;
    {
        static const Slot srv_slot[] = {
            { vidx(&ID3D11Device::CreateShaderResourceView), NK_SRV },
            { vidx(&ID3D11Device::CreateBuffer), NK_BUF },
        };
        if ((k = probe<ID3D11Device5>(self, fn, srv_slot, 2))) return k;
        if ((k = probe<ID3D11Device1>(self, fn, srv_slot, 2))) return k;
        if ((k = probe<ID3D11Device>(self, fn, srv_slot, 2))) return k;
    }
    if (getenv("HP_TEXLOG") || getenv("HP_RESLOG") || (getenv("W64_LOW_TEX") && atoi(getenv("W64_LOW_TEX")) >= 16)) {
        static const Slot dev[] = {
            { vidx(&ID3D11Device::CreateTexture2D), NK_TEX2D }, { vidx(&ID3D11Device::CreateTexture1D), NK_TEX1D },
            { vidx(&ID3D11Device::CreateTexture3D), NK_TEX3D }, { vidx(&ID3D11Device::CreateBuffer), NK_BUF },
        };
        if ((k = probe<ID3D11Device5>(self, fn, dev, 4))) return k;
        if ((k = probe<ID3D11Device1>(self, fn, dev, 4))) return k;
        if ((k = probe<ID3D11Device>(self, fn, dev, 4))) return k;
    }
    if (trace_on()) {
        static const Slot tr[] = {
            { vidx(&ID3D11DeviceContext::Map), NK_TR_MAP },
            { vidx(&ID3D11DeviceContext::UpdateSubresource), NK_TR_UPD },
            { vidx(&ID3D11DeviceContext1::UpdateSubresource1), NK_TR_UPD1 },
            { vidx(&ID3D11DeviceContext::DrawIndexed), NK_TR_DI },
            { vidx(&ID3D11DeviceContext::Draw), NK_TR_D },
            { vidx(&ID3D11DeviceContext::DrawIndexedInstanced), NK_TR_DII },
            { vidx(&ID3D11DeviceContext::DrawInstanced), NK_TR_DIN },
        };
        if ((k = probe<ID3D11DeviceContext1>(self, fn, tr, 7))) return k;
    }
    if ((k = probe<IDXGIAdapter4>(self, fn, adapter, 5))) return k;
    if ((k = probe<IDXGIAdapter1>(self, fn, adapter, 3))) return k;
    if ((k = probe<IDXGIOutput6>(self, fn, output, 2))) return k;
    if ((k = probe<IDXGIOutput>(self, fn, output, 1))) return k;
    if ((k = probe<IDXGISwapChain1>(self, fn, swap, 3))) return k;
    if ((k = probe<IDXGISwapChain>(self, fn, swap, 3))) return k;
    if ((k = probe<IDXGIFactory2>(self, fn, factory, 4))) return k;
    if ((k = probe<IDXGIFactory1>(self, fn, factory, 4))) return k;
    if ((k = probe<IDXGIFactory>(self, fn, factory, 3))) return k;
    // Fast register-only dispatch for hot ID3D11DeviceContext1 methods (avoids 10 guest stack reads/call)
    static const Slot ctx_fast[] = {
        { vidx(&ID3D11DeviceContext::VSSetConstantBuffers), NK_STATE_VSCB },
        { vidx(&ID3D11DeviceContext::PSSetShaderResources), NK_STATE_PSSRV },
        { vidx(&ID3D11DeviceContext::PSSetShader), NK_STATE_PS },
        { vidx(&ID3D11DeviceContext::PSSetSamplers), NK_STATE_PSSMP },
        { vidx(&ID3D11DeviceContext::VSSetShader), NK_STATE_VS },
        { vidx(&ID3D11DeviceContext::DrawIndexed), NK_DRAW_IDX },
        { vidx(&ID3D11DeviceContext::Draw), NK_DRAW },
        { vidx(&ID3D11DeviceContext::Unmap), NK_UNMAP },
        { vidx(&ID3D11DeviceContext::PSSetConstantBuffers), NK_STATE_PSCB },
        { vidx(&ID3D11DeviceContext::IASetInputLayout), NK_STATE_IL },
        { vidx(&ID3D11DeviceContext::IASetIndexBuffer), NK_STATE_IB },
        { vidx(&ID3D11DeviceContext::GSSetConstantBuffers), NK_STATE_GSCB },
        { vidx(&ID3D11DeviceContext::GSSetShader), NK_STATE_GS },
        { vidx(&ID3D11DeviceContext::IASetPrimitiveTopology), NK_STATE_TOPO },
        { vidx(&ID3D11DeviceContext::VSSetShaderResources), NK_STATE_VSSRV },
        { vidx(&ID3D11DeviceContext::VSSetSamplers), NK_STATE_VSSMP },
        { vidx(&ID3D11DeviceContext::OMSetRenderTargets), NK_STATE_OMRT },
        { vidx(&ID3D11DeviceContext::OMSetBlendState), NK_STATE_BS },
        { vidx(&ID3D11DeviceContext::OMSetDepthStencilState), NK_STATE_DS },
        { vidx(&ID3D11DeviceContext::RSSetState), NK_STATE_RS },
        { vidx(&ID3D11DeviceContext::RSSetViewports), NK_STATE_VP },
        { vidx(&ID3D11DeviceContext::RSSetScissorRects), NK_STATE_SCISSOR },
        { vidx(&ID3D11DeviceContext::ClearRenderTargetView), NK_CLEAR_RTV },
        { vidx(&ID3D11DeviceContext::CopyResource), NK_COPY_RES },
        { vidx(&ID3D11DeviceContext::Dispatch), NK_DISPATCH },
        { vidx(&ID3D11DeviceContext::Flush), NK_FLUSH },
        { vidx(&ID3D11DeviceContext::CSSetShader), NK_STATE_CS },
        { vidx(&ID3D11DeviceContext::CSSetShaderResources), NK_STATE_CSSRV },
        { vidx(&ID3D11DeviceContext::CSSetConstantBuffers), NK_STATE_CSCB },
        { vidx(&ID3D11DeviceContext::CSSetSamplers), NK_STATE_CSSMP },
        { vidx(&ID3D11DeviceContext::GSSetShaderResources), NK_STATE_GSSRV },
        { vidx(&ID3D11DeviceContext::GSSetSamplers), NK_STATE_GSSMP },
        { vidx(&ID3D11DeviceContext::HSSetShader), NK_STATE_HS },
        { vidx(&ID3D11DeviceContext::HSSetShaderResources), NK_STATE_HSSRV },
        { vidx(&ID3D11DeviceContext::HSSetSamplers), NK_STATE_HSSMP },
        { vidx(&ID3D11DeviceContext::HSSetConstantBuffers), NK_STATE_HSCB },
        { vidx(&ID3D11DeviceContext::DSSetShader), NK_STATE_DSS },
        { vidx(&ID3D11DeviceContext::DSSetShaderResources), NK_STATE_DSSRV },
        { vidx(&ID3D11DeviceContext::DSSetSamplers), NK_STATE_DSSMP },
        { vidx(&ID3D11DeviceContext::DSSetConstantBuffers), NK_STATE_DSCB },
        { vidx(&ID3D11DeviceContext::DrawIndexedInstancedIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DrawInstancedIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::DispatchIndirect), NK_REG4 },
        { vidx(&ID3D11DeviceContext::FinishCommandList), NK_STATE_CLEAR },
        { vidx(&ID3D11DeviceContext::ExecuteCommandList), NK_STATE_EXEC_CL },
        { vidx(&ID3D11DeviceContext1::DiscardView), NK_DISCARD },
        { vidx(&ID3D11DeviceContext1::DiscardResource), NK_DISCARD },
        { vidx(&ID3D11DeviceContext::Begin), NK_BEGIN },
        { vidx(&ID3D11DeviceContext::End), NK_END },
        { vidx(&ID3D11DeviceContext::ClearUnorderedAccessViewUint), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearUnorderedAccessViewFloat), NK_REG4 },
        { vidx(&ID3D11DeviceContext::GenerateMips), NK_REG4 },
        { vidx(&ID3D11DeviceContext::ClearState), NK_STATE_CLEAR },
        { vidx(&ID3D11DeviceContext::SetPredication), NK_SETPRED },
        { vidx(&ID3D11DeviceContext::SOSetTargets), NK_REG4 },
        { vidx(&ID3D11DeviceContext::CopyStructureCount), NK_REG4 },
        { vidx(&ID3D11DeviceContext::Map), NK_MAP },
        { vidx(&ID3D11DeviceContext::IASetVertexBuffers), NK_STATE_VB },
        { vidx(&ID3D11DeviceContext::DrawIndexedInstanced), NK_DRAW_IDXI },
        { vidx(&ID3D11DeviceContext::DrawInstanced), NK_DRAW_INST },
        { vidx(&ID3D11DeviceContext::UpdateSubresource), NK_UPD_SUB },
        { vidx(&ID3D11DeviceContext1::UpdateSubresource1), NK_UPD_SUB1 },
        { vidx(&ID3D11DeviceContext1::VSSetConstantBuffers1), NK_STATE_VSCB1 },
        { vidx(&ID3D11DeviceContext1::PSSetConstantBuffers1), NK_STATE_PSCB1 },
        { vidx(&ID3D11DeviceContext1::CSSetConstantBuffers1), NK_STATE_CSCB1 },
        { vidx(&ID3D11DeviceContext1::GSSetConstantBuffers1), NK_STATE_GSCB1 },
        { vidx(&ID3D11DeviceContext1::HSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::DSSetConstantBuffers1), NK_REG8 },
        { vidx(&ID3D11DeviceContext::CSSetUnorderedAccessViews), NK_STATE_CSUAV },
        { vidx(&ID3D11DeviceContext::OMSetRenderTargetsAndUnorderedAccessViews), NK_STATE_OMRT_UAV },
        { vidx(&ID3D11DeviceContext::GetData), NK_GET_DATA },
        { vidx(&ID3D11DeviceContext::ResolveSubresource), NK_REG8 },
        { vidx(&ID3D11DeviceContext1::ClearView), NK_REG8 },
    };
    if ((k = probe<ID3D11DeviceContext1>(self, fn, ctx_fast, (int)(sizeof ctx_fast / sizeof ctx_fast[0])))) return k;
    return NK_GENERIC;
}

// GetDesc*(this, out): call with a native-layout struct, convert the name to UTF-16.
extern "C" int32_t hp_native_desc_call(int kind, void* self, uint64_t fn, void* out) {
    alignas(16) uint8_t buf[2048];
    std::memset(buf, 0, sizeof buf);
    using F = HRESULT (*)(void*, void*);
    HRESULT hr = reinterpret_cast<F>(fn)(self, out ? buf : nullptr);
    if (FAILED(hr) || !out) return hr;
    size_t nchars = 0, nsize = 0;
    switch (kind - NK_DESC_FIRST) {
    case D_ADAPTER:  nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC); break;
    case D_ADAPTER1: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC1); break;
    case D_ADAPTER2: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC2); break;
    case D_ADAPTER3: nchars = 128; nsize = sizeof(DXGI_ADAPTER_DESC3); break;
    case D_OUTPUT:   nchars = 32;  nsize = sizeof(DXGI_OUTPUT_DESC); break;
    case D_OUTPUT1:  nchars = 32;  nsize = sizeof(DXGI_OUTPUT_DESC1); break;
    default: return hr;
    }
    const WCHAR* name = reinterpret_cast<const WCHAR*>(buf);
    uint16_t* g = static_cast<uint16_t*>(out);
    for (size_t i = 0; i < nchars; i++) g[i] = uint16_t(name[i]);
    std::memcpy(static_cast<uint8_t*>(out) + nchars * 2, buf + nchars * sizeof(WCHAR), nsize - nchars * sizeof(WCHAR));
    /* Adapter diagnostic: DXVK-native's GetAdapterLUID is a stub returning {0,0};
     * titles that match adapters by LUID (or reject a zero LUID as "no adapter")
     * need a stable nonzero one, identical across GetDesc* and D3DKMT. */
    char nm[160]; size_t ni = 0;
    for (size_t i = 0; i < nchars && name[i] && ni + 1 < sizeof nm; i++)
        nm[ni++] = name[i] < 128 ? char(name[i]) : '?';
    nm[ni] = 0;
    static unsigned dn;
    if (kind - NK_DESC_FIRST <= D_ADAPTER3) {
        uint8_t* o = static_cast<uint8_t*>(out);
        uint32_t vendor, device, subsys, rev; uint64_t vram, sysram, shared; uint32_t luid_lo; int32_t luid_hi;
        std::memcpy(&vendor, o + 256, 4); std::memcpy(&device, o + 260, 4);
        std::memcpy(&subsys, o + 264, 4); std::memcpy(&rev, o + 268, 4);
        std::memcpy(&vram, o + 272, 8); std::memcpy(&sysram, o + 280, 8); std::memcpy(&shared, o + 288, 8);
        std::memcpy(&luid_lo, o + 296, 4); std::memcpy(&luid_hi, o + 300, 4);
        if (dn++ < 40)
            w64_log("[dxgi] GetDesc%d '%s' vendor %#x device %#x subsys %#x rev %u vram %lluMB sys %lluMB shared %lluMB luid {%u,%d} -> {%u,1}",
                    kind - NK_DESC_FIRST, nm, vendor, device, subsys, rev,
                    (unsigned long long)(vram >> 20), (unsigned long long)(sysram >> 20),
                    (unsigned long long)(shared >> 20), luid_lo, luid_hi, 0x534f5454u);
        luid_lo = 0x534f5454u; luid_hi = 1;   /* stable nonzero, matches D3DKMT */
        std::memcpy(o + 296, &luid_lo, 4); std::memcpy(o + 300, &luid_hi, 4);
    } else if (dn++ < 40) {
        uint8_t* o = static_cast<uint8_t*>(out);
        int32_t coords[4]; uint32_t attached, rotation;
        std::memcpy(coords, o + 64, 16); std::memcpy(&attached, o + 80, 4); std::memcpy(&rotation, o + 84, 4);
        w64_log("[dxgi] GetOutputDesc%d '%s' rect %d,%d-%d,%d attached %u rotation %u",
                kind - NK_DESC_FIRST - D_OUTPUT, nm, coords[0], coords[1], coords[2], coords[3], attached, rotation);
    }
    return hr;
}

extern "C" int32_t hp_d3d11_create_device(void* adapter, uint32_t driver, uint32_t flags, const void* levels,
                                          uint32_t nlevels, uint32_t sdk, void** device, void* level, void** context) {
#ifndef __ANDROID__
    if (!getenv("DXVK_STATE_CACHE_PATH") && w64_userdir[0]) setenv("DXVK_STATE_CACHE_PATH", w64_userdir, 0);
#else
    // 2.7.1 has no DXVK shader/state-cache env at all (verified in
    // pinned c3dd74b); android_main.c sets only our internal
    // SOTTR_DXVK_CACHE_DIR dxvk271 namespace for logging/config.
#endif
#ifndef __ANDROID__
    // host test: present into an X window (Xvfb), sized like the runtime's screen
    if (!hp_wsi_window_handle()) {
        uint32_t w = 1280, h = 720;
        if (const char* s = getenv("W64_SCREEN")) std::sscanf(s, "%ux%u", &w, &h);
        hp_wsi_host_open(w, h);
    }
#endif
    {   // Once: backend + cache namespace + log level actually in
        // effect, so a device log never has to guess which DXVK ran.
        // 2.7.1 has no on-disk DXVK shader/state cache, no
        // VkPipelineCache and no DXVK_ASYNC (upstream compiler
        // workers); do not log dead knobs as live.
        static int once;
        if (!once) {
            once = 1;
#ifndef __ANDROID__
            w64_log_error("[dxvk] host dev build backend=dxvk-native-1.9 state-cache-path=%s",
                          getenv("DXVK_STATE_CACHE_PATH") ? getenv("DXVK_STATE_CACHE_PATH") : "(unset)");
#else
            w64_log_error("[dxvk] dxvk-only-v2 DXVK 2.7.1 backend=dxvk-2.7.1 winfg-gipa=1 cache=dxvk271 cache-namespace=%s DXVK_LOG_LEVEL=%s",
                          getenv("SOTTR_DXVK_CACHE_DIR") ? getenv("SOTTR_DXVK_CACHE_DIR") : "(unset)",
                          getenv("DXVK_LOG_LEVEL") ? getenv("DXVK_LOG_LEVEL") : "(unset)");
#endif
        }
    }
    flags &= ~uint32_t(D3D11_CREATE_DEVICE_DEBUG);
#ifdef __ANDROID__
    {   // dxvk-modern-v3 (ROTTR): exact guest arguments, sparse
        // (device creation only). ROTTR's failing CI #37 call was
        // the no-output feature-level probe DXVK answers S_FALSE
        // for; prove the output pointers and requested levels
        // instead of inferring them. Arguments pass through unchanged.
        char lv[96] = "-";
        if (levels && nlevels) {
            size_t n = 0;
            for (uint32_t i = 0; i < nlevels && i < 8; i++)
                n += size_t(std::snprintf(lv + n, sizeof lv - n, "%s%#x", i ? "," : "",
                                          unsigned(static_cast<const uint32_t*>(levels)[i])));
        }
        w64_log_error("[d3d11] dxvk-only-v2 create-device adapter=%p driver=%u flags=%#x sdk=%u levels=%u [%s] out-device=%d out-level=%d out-context=%d probe=%d",
                      adapter, driver, flags, sdk, nlevels, lv,
                      device != nullptr, level != nullptr, context != nullptr,
                      !device && !context);
    }
#endif
    HRESULT hr = D3D11CreateDevice(static_cast<IDXGIAdapter*>(adapter), D3D_DRIVER_TYPE(driver), nullptr, flags,
                                   static_cast<const D3D_FEATURE_LEVEL*>(levels), nlevels, sdk,
                                   reinterpret_cast<ID3D11Device**>(device), static_cast<D3D_FEATURE_LEVEL*>(level),
                                   reinterpret_cast<ID3D11DeviceContext**>(context));
    unsigned fl = 0;
    if (device && *device) fl = static_cast<ID3D11Device*>(*device)->GetFeatureLevel();
    if (SUCCEEDED(hr)) {
        if (context && *context) {
            w64_native_set_imm_ctx(*context);
        } else if (device && *device) {
            ID3D11DeviceContext* imm = nullptr;
            static_cast<ID3D11Device*>(*device)->GetImmediateContext(&imm);
            if (imm) {
                w64_native_set_imm_ctx(imm);
                imm->Release();
            }
        }
    }
    w64_log("[d3d11] D3D11CreateDevice(adapter %p, driver %u, flags %#x, %u levels) -> %#x, feature level %#x",
            adapter, driver, flags, nlevels, unsigned(hr), fl);
    // FAILED, not hr != 0: a no-output feature-level probe is
    // answered S_FALSE (1) by DXVK, which is success, not a failure
    // line in every device log.
    if (FAILED(hr))
        w64_log_error("[d3d11] D3D11CreateDevice failed hr=%#x adapter=%p driver=%u flags=%#x levels=%u",
                      unsigned(hr), adapter, driver, flags, nlevels);
    return hr;
}

static std::mutex g_dxgi_factory_mu;
static IDXGIFactory1* g_dxgi_factory = nullptr;

extern "C" int32_t hp_dxgi_create_factory(uint32_t flags, const void* riid, void** out) {
    if (!riid || !out) return E_INVALIDARG;
    std::lock_guard<std::mutex> lk(g_dxgi_factory_mu);
    if (!g_dxgi_factory) {
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&g_dxgi_factory));
        w64_log("[dxgi] CreateDXGIFactory(flags %#x) -> %#x %p", flags, unsigned(hr), g_dxgi_factory);
        // Factory guard: a previous-backend device test crashed
        // here when DXVK skipped the only device and factory
        // creation came back with no factory to QueryInterface on.
        // dxvk-only-v2 has no fallback backend and no launch probe,
        // so this IS the unsupported-driver path: DXVK 2.7.1's info
        // log above says why the device was skipped (in 2.7.1
        // VK_KHR_load_store_op_none is optional, ENABLE_EXT false in
        // src/dxvk/dxvk_device_info.cpp, so that old rejection
        // should not recur -- other requirements still can), and a
        // failed or empty factory is a loud E_FAIL to the guest,
        // never a null dereference and never a silent exit.
        // Residual: the game may exit on that E_FAIL, and a driver
        // that crashes inside its own enumeration still crashes.
        // S_FALSE with a factory is success and passes, as before.
        if (FAILED(hr) || !g_dxgi_factory) {
#ifdef __ANDROID__
            w64_log_error("[dxgi] dxvk-only-v2 FAILED CreateDXGIFactory1 backend=dxvk-2.7.1 driver=%s actual=%s hr=%#x factory=%p flags=%#x; returning E_FAIL, no DXVK-Native fallback, no adapters is not a crash (see DXVK Skipping line above; game may exit on E_FAIL)",
                          getenv("SOTTR_VK_DRIVER") ? getenv("SOTTR_VK_DRIVER") : "(unset)",
                          getenv("SOTTR_VK_DRIVER_ACTUAL") ? getenv("SOTTR_VK_DRIVER_ACTUAL") : "(unset)",
                          unsigned(hr), g_dxgi_factory, flags);
#else
            w64_log_error("[dxgi] FAILED CreateDXGIFactory1 hr=%#x factory=%p flags=%#x; returning E_FAIL",
                          unsigned(hr), g_dxgi_factory, flags);
#endif
            g_dxgi_factory = nullptr;
            *out = nullptr;
            return E_FAIL;
        }
    }
    return g_dxgi_factory->QueryInterface(*static_cast<const IID*>(riid), out);
}

// IDXGISwapChain::Present / IDXGISwapChain1::Present1. Waits while the app has no surface
// (paused), and keeps the frame latency waitable object counting when DXVK skips a present
// (DXGI_STATUS_OCCLUDED, no swap chain): on Windows it is signalled for every Present, and Unity
// waits on it before each frame.
extern "C" void hp_dxvk_save_pipeline_cache(void) __attribute__((weak));
extern "C" void w64_jit_prof_snapshot(uint64_t out[4]) __attribute__((weak));
extern "C" void w64_jit_hot_pc_dump(void) __attribute__((weak));
extern "C" unsigned long hp_present_count(void) { return __atomic_load_n(&g_frame, __ATOMIC_RELAXED); }
static std::atomic<uint32_t> g_st_gp_n{0}, g_st_cp_n{0}, g_st_sp_n{0};
static std::atomic<uint64_t> g_st_gp_us{0}, g_st_cp_us{0}, g_st_sp_us{0};
static int stutter_on() {
    static int on = -1;
    if (on < 0) on = getenv("HP_STUTTER") && atoi(getenv("HP_STUTTER")) != 0 ? 1 : 0;
    return on;
}
extern "C" void hp_stutter_add_pipe(int is_compute, uint64_t us) {
    if (!stutter_on()) return;
    if (is_compute) { g_st_cp_n.fetch_add(1, std::memory_order_relaxed); g_st_cp_us.fetch_add(us, std::memory_order_relaxed); }
    else            { g_st_gp_n.fetch_add(1, std::memory_order_relaxed); g_st_gp_us.fetch_add(us, std::memory_order_relaxed); }
}
extern "C" void hp_stutter_add_susp(uint64_t us) {
    if (!stutter_on()) return;
    g_st_sp_n.fetch_add(1, std::memory_order_relaxed);
    g_st_sp_us.fetch_add(us, std::memory_order_relaxed);
}
static uint64_t mono_ns() {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static uint64_t mono_us() { return mono_ns() / 1000ull; }
/* Precision monotonic frame pacer driven by W64_FPS_CAP (or HP_FPS_LIMIT override; 0 = uncapped).
 * Prevents 120 Hz MAILBOX displays from spinning menus/loading at 150-300 fps and heating the SoC,
 * and locks 30 FPS mode to exact 33.33 ms intervals (4x divider on 120 Hz, 2x on 60 Hz). */
static void pace_frame_if_capped() {
    static int cap = -2;
    if (cap == -2) {
        const char* ovr = getenv("HP_FPS_LIMIT");
        if (ovr && *ovr) {
            cap = atoi(ovr);
        } else {
            const char* e = getenv("W64_FPS_CAP");
            cap = (e && *e) ? atoi(e) : 0;
        }
        if (cap > 0) w64_log("[dxgi] frame pacer active: %d fps (%.2f ms)", cap, 1000.0 / cap);
    }
    if (cap <= 0) return;
    static uint64_t next_ns = 0;
    const uint64_t period_ns = 1000000000ull / (uint64_t)cap;
    uint64_t now = mono_ns();
    if (next_ns == 0 || now > next_ns + period_ns) {
        next_ns = now + period_ns;
        return;
    }
    if (now < next_ns) {
        if (cap <= 30) {
            /* Zero-spin sleep at 30 FPS: avoids waking CPU cores into max-clock busy loops. */
            struct timespec ts;
            ts.tv_sec = (time_t)(next_ns / 1000000000ull);
            ts.tv_nsec = (long)(next_ns % 1000000000ull);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
        } else {
            if (next_ns - now > 250000ull) {
                uint64_t wake = next_ns - 150000ull;
                struct timespec ts;
                ts.tv_sec = (time_t)(wake / 1000000000ull);
                ts.tv_nsec = (long)(wake % 1000000000ull);
                clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            }
            while ((now = mono_ns()) < next_ns) {
#if defined(__aarch64__)
                __asm__ __volatile__("yield" ::: "memory");
#endif
            }
        }
    }
    next_ns += period_ns;
}
extern "C" uint64_t hp_native_present_count(void) {
    return (uint64_t)__atomic_load_n(&g_frame, __ATOMIC_RELAXED);
}
/* HUD: frames presented, EMA frame interval (us), age of last present (ms, -1 = none yet). */
extern "C" void hp_frame_stats(uint64_t* frames, uint64_t* interval_us, int64_t* age_ms) {
    *frames = g_hud_frames.load(std::memory_order_relaxed);
    *interval_us = g_hud_interval_us.load(std::memory_order_relaxed);
    uint64_t last = g_hud_last_ns.load(std::memory_order_relaxed);
    *age_ms = last ? (int64_t)((mono_ns() - last) / 1000000ull) : -1;
}
extern "C" int32_t hp_native_present(int kind, void* self, uint64_t fn, uint32_t sync, uint32_t flags, const void* params) {
    static int sync_ovr = -2;
    if (sync_ovr == -2) { const char* e = getenv("HP_SYNC_INTERVAL"); sync_ovr = e && *e ? atoi(e) : -1; }
    if (sync_ovr >= 0) sync = (uint32_t)sync_ovr;
    int st = stutter_on();
    uint64_t pt0 = st ? mono_us() : 0;
    hp_wsi_present_begin();
    HRESULT hr;
    if (kind == NK_PRESENT1)
        hr = reinterpret_cast<HRESULT (*)(void*, UINT, UINT, const void*)>(fn)(self, sync, flags, params);
    else
        hr = reinterpret_cast<HRESULT (*)(void*, UINT, UINT)>(fn)(self, sync, flags);
    hp_wsi_present_end();
    if (!(flags & DXGI_PRESENT_TEST)) pace_frame_if_capped();
    { /* Persist Vulkan pipeline cache periodically so a kill/crash doesn't lose
       * compiled pipelines (next launch recompiles = stutter). W64_PERF_CACHE only
       * (unset inherits legacy W64_PERF_TWEAKS). */
      static unsigned long save_n = 0;
      const char* pe = getenv("W64_PERF_CACHE");
      if (!pe || !*pe) pe = getenv("W64_PERF_TWEAKS");
      if (!(flags & DXGI_PRESENT_TEST) && !(pe && pe[0] == '0') && ++save_n >= 900) {
          save_n = 0;
          if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
      } }
    uint64_t pt1 = st ? mono_us() : 0;
    static unsigned long n, bad;
    n++;
    __atomic_store_n(&g_frame, n, __ATOMIC_RELAXED);
    // hud-honest-v1: count ONLY a present DXVK actually submitted
    // (S_OK = image acquired + blit/present queued in 2.7.1
    // PresentImage). CI124 counted every non-TEST guest Present call
    // whatever the HRESULT, so occluded/E_FAIL/device-reset calls
    // inflated the HUD. WSI isOccluded/isMinimized are always false,
    // so S_OK is exact; a hang stops the counter and age grows.
    if (hr == S_OK && !(flags & DXGI_PRESENT_TEST)) {
        uint64_t now_ns = mono_ns();
        uint64_t prev_ns = g_hud_last_ns.exchange(now_ns, std::memory_order_relaxed);
        if (prev_ns && now_ns > prev_ns) {
            uint64_t dt_us = (now_ns - prev_ns) / 1000ull;
            uint64_t ema = g_hud_interval_us.load(std::memory_order_relaxed);
            /* Reset EMA after a stall so frame time reflects current cadence, not the hang. */
            ema = (!ema || dt_us > 500000ull) ? dt_us
                  : (uint64_t)((int64_t)ema + ((int64_t)dt_us - (int64_t)ema) / 8);
            g_hud_interval_us.store(ema, std::memory_order_relaxed);
        }
        g_hud_frames.fetch_add(1, std::memory_order_relaxed);
    }
    if (st && !(flags & DXGI_PRESENT_TEST)) {
        static uint64_t prev_t = 0;
        static float dts[150];
        static int dti = 0;
        static uint32_t bkt[6], w_gp_n, w_cp_n, w_sp_n;
        static uint64_t w_gp_us, w_cp_us, w_sp_us;
        static double w_pr_ms = 0.0;
        uint32_t gp_n = g_st_gp_n.exchange(0, std::memory_order_relaxed);
        uint64_t gp_us = g_st_gp_us.exchange(0, std::memory_order_relaxed);
        uint32_t cp_n = g_st_cp_n.exchange(0, std::memory_order_relaxed);
        uint64_t cp_us = g_st_cp_us.exchange(0, std::memory_order_relaxed);
        uint32_t sp_n = g_st_sp_n.exchange(0, std::memory_order_relaxed);
        uint64_t sp_us = g_st_sp_us.exchange(0, std::memory_order_relaxed);
        w_gp_n += gp_n; w_gp_us += gp_us; w_cp_n += cp_n; w_cp_us += cp_us; w_sp_n += sp_n; w_sp_us += sp_us;
        if (prev_t) {
            float dt = (float)(pt1 - prev_t) / 1000.0f;
            float pr = (float)(pt1 - pt0) / 1000.0f;
            int bi = dt < 20 ? 0 : dt < 30 ? 1 : dt < 45 ? 2 : dt < 80 ? 3 : dt < 150 ? 4 : 5;
            bkt[bi]++;
            if (dt >= 45.0f) {
                static int spk = 0;
                if (spk++ < 120)
                    w64_log("[spike] f%lu dt=%.1fms pres=%.1fms sync=%u | gp=%u(%.1fms) cp=%u(%.1fms) susp=%u(%.1fms)",
                            n, dt, pr, sync, gp_n, gp_us / 1000.0, cp_n, cp_us / 1000.0, sp_n, sp_us / 1000.0);
            }
            w_pr_ms += pr;
            dts[dti++] = dt;
            if (dti == 150) {
                std::sort(dts, dts + 150);
                w64_log_error("[stutter] 150f sync=%u p50=%.1f p95=%.1f p99=%.1f max=%.1f avg-pres=%.1fms | <20:%u 20-30:%u 30-45:%u 45-80:%u 80-150:%u >150:%u | gp=%u(%.0fms) cp=%u(%.0fms) susp=%u(%.0fms)",
                        sync, dts[75], dts[142], dts[148], dts[149], w_pr_ms / 150.0, bkt[0], bkt[1], bkt[2], bkt[3], bkt[4], bkt[5],
                        w_gp_n, w_gp_us / 1000.0, w_cp_n, w_cp_us / 1000.0, w_sp_n, w_sp_us / 1000.0);
                {
                    static uint64_t p_wall0 = 0, p_thr0 = 0, p_proc0 = 0;
                    struct timespec ts_t, ts_p;
                    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts_t);
                    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts_p);
                    uint64_t t_now = (uint64_t)ts_t.tv_sec * 1000000ull + (uint64_t)ts_t.tv_nsec / 1000ull;
                    uint64_t p_now = (uint64_t)ts_p.tv_sec * 1000000ull + (uint64_t)ts_p.tv_nsec / 1000ull;
                    uint64_t prof[4] = {0, 0, 0, 0};
                    if (w64_jit_prof_snapshot) w64_jit_prof_snapshot(prof);
                    if (p_wall0 && pt1 > p_wall0) {
                        double wall_ms = (pt1 - p_wall0) / 150000.0;
                        double thr_ms = (t_now - p_thr0) / 150000.0;
                        double proc_ms = (p_now - p_proc0) / 150000.0;
                        long rss_mb = 0;
                        if (FILE* sf = fopen("/proc/self/statm", "r")) {
                            unsigned long sz_p = 0, res_p = 0;
                            if (fscanf(sf, "%lu %lu", &sz_p, &res_p) == 2)
                                rss_mb = (long)((res_p * (unsigned long)sysconf(_SC_PAGESIZE)) >> 20);
                            fclose(sf);
                        }
                        w64_log_error("[prof] 150f wall=%.1fms thr-cpu=%.1fms proc-cpu=%.1fms (%.2fx cores) rss=%ldMB | dir=%.1fk/f ind=%.1fk/f disp=%.1fk/f l1miss=%.1fk/f",
                                wall_ms, thr_ms, proc_ms, wall_ms > 0.1 ? proc_ms / wall_ms : 0.0, rss_mb,
                                prof[0] / 150000.0, prof[1] / 150000.0, prof[2] / 150000.0, prof[3] / 150000.0);
#ifdef __ANDROID__
                        static int s_panvk_purge = -1;
                        if (s_panvk_purge < 0) {
                            const char* pe = getenv("SOTTR_PANVK");
                            s_panvk_purge = (pe && pe[0] == '1') ? 1 : 0;
                        }
                        if (s_panvk_purge && rss_mb >= 1800) {
#ifdef M_PURGE_ALL
                            mallopt(M_PURGE_ALL, 0);
#elif defined(M_PURGE)
                            mallopt(M_PURGE, 0);
#endif
                        }
#endif
                    }
                    p_wall0 = pt1; p_thr0 = t_now; p_proc0 = p_now;
                }
                dti = 0; w_pr_ms = 0.0; std::memset(bkt, 0, sizeof bkt);
                w_gp_n = w_cp_n = w_sp_n = 0; w_gp_us = w_cp_us = w_sp_us = 0;
            }
        }
#ifdef __ANDROID__
        {
            typedef void* (*fn_get_mgr)(void);
            typedef void* (*fn_create)(void*, const int32_t*, size_t, int64_t);
            typedef int   (*fn_report)(void*, int64_t);
            static int perf_init = 0;
            static void* adpf_sess = nullptr;
            using fn_set_threads = int (*)(void*, const int32_t*, size_t);
            static fn_report adpf_report = nullptr;
            static fn_set_threads adpf_set_threads = nullptr;
            static int32_t render_tid = 0;
            static uint32_t last_worker_gen = 0xFFFFFFFFu;
            static int32_t dxvk_cs_tids[4] = {0};
            static int dxvk_cs_cnt = 0;
            static int last_dxvk_cs_cnt = -1;
            if (!perf_init) {
                perf_init = 1;
                int32_t tid = (int32_t)syscall(SYS_gettid);
                render_tid = tid;
                void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
                if (lib) {
                    auto gm = (fn_get_mgr)dlsym(lib, "APerformanceHint_getManager");
                    auto cs = (fn_create)dlsym(lib, "APerformanceHint_createSession");
                    adpf_report = (fn_report)dlsym(lib, "APerformanceHint_reportActualWorkDuration");
                    adpf_set_threads = (fn_set_threads)dlsym(lib, "APerformanceHint_setThreads");
                    if (gm && cs && adpf_report) {
                        void* mgr = gm();
                        prctl(PR_SET_TIMERSLACK, 1000UL, 0, 0, 0);
                        if (mgr) adpf_sess = cs(mgr, &tid, 1, 22000000LL);
                    }
                }
                unsigned long big_mask = 0;
                long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
                if (ncpu > 2 && ncpu <= 64) {
                    long freqs[64] = {0};
                    long min_f = 0, max_f = 0;
                    for (long c = 0; c < ncpu; c++) {
                        char fp[96];
                        snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
                        FILE* f = fopen(fp, "r");
                        if (f) {
                            if (fscanf(f, "%ld", &freqs[c]) == 1 && freqs[c] > 0) {
                                if (!min_f || freqs[c] < min_f) min_f = freqs[c];
                                if (freqs[c] > max_f) max_f = freqs[c];
                            }
                            fclose(f);
                        }
                    }
                    if (max_f > min_f && min_f > 0) {
                        const char* e_pin = getenv("W64_PIN_PRIME");
                        /* Perf #58c: restore #57b prime-core-only (0x80) default for render-tid;
                         * 0xfc slowed menu thr-cpu +55% (4.9->7.6ms) and gameplay +30%. Set W64_PIN_PRIME=0 for cluster. */
                        int pin_prime = (!e_pin || e_pin[0] != '0') ? 1 : 0;
                        int prime_cnt = 0;
                        for (long c = 0; c < ncpu; c++) {
                            if (freqs[c] == max_f) prime_cnt++;
                        }
                        cpu_set_t set;
                        CPU_ZERO(&set);
                        if (pin_prime && prime_cnt >= 1 && prime_cnt <= 2) {
                            for (long c = 0; c < ncpu; c++) {
                                if (freqs[c] == max_f) {
                                    CPU_SET((int)c, &set);
                                    big_mask |= (1UL << c);
                                }
                            }
                        } else {
                            long thresh = (max_f * 75L) / 100L;
                            for (long c = 0; c < ncpu; c++) {
                                if (freqs[c] > min_f && freqs[c] >= thresh) {
                                    CPU_SET((int)c, &set);
                                    big_mask |= (1UL << c);
                                }
                            }
                            if (!big_mask) {
                                for (long c = 0; c < ncpu; c++) {
                                    if (freqs[c] > min_f) {
                                        CPU_SET((int)c, &set);
                                        big_mask |= (1UL << c);
                                    }
                                }
                            }
                        }
                        if (big_mask) sched_setaffinity(0, sizeof(set), &set);
                    }
                }
                w64_set_render_info(tid, big_mask);
                const char* e_so = getenv("W64_SCHED_OPT");
                int sched_opt = (!e_so || e_so[0] != '0') ? 1 : 0;
                int r_nice = 0;
                if (sched_opt) {
                    setpriority(PRIO_PROCESS, (id_t)tid, -8);
                    errno = 0;
                    r_nice = getpriority(PRIO_PROCESS, (id_t)tid);
                }
                w64_log_error("[perf] render-tid=%d adpf=%s big-mask=0x%lx nice=%d sched-opt=%d",
                              tid, adpf_sess ? "ok" : "null", big_mask, r_nice, sched_opt);
                w64_prof_start_render_tid(tid);
            }
            /* Perf #69: isolate dxvk-shader*, dxvk-cs, and early guest workers off the prime core
             * so SDLThread (pinned to big_mask) is never preempted by shader compilation or workers. */
            {
                static uint64_t iso_frame = 0;
                static int32_t iso_tids[64];
                static int iso_cnt = 0;
                static int sched_opt_cached = -1;
                if (sched_opt_cached < 0) {
                    const char* e_so = getenv("W64_SCHED_OPT");
                    sched_opt_cached = (!e_so || e_so[0] != '0') ? 1 : 0;
                }
                if (sched_opt_cached && render_tid > 0 && (iso_frame == 0 || (iso_frame % 150) == 0)) {
                    long ncpu_i = sysconf(_SC_NPROCESSORS_ONLN);
                    cpu_set_t cur_set;
                    CPU_ZERO(&cur_set);
                    if (ncpu_i >= 4 && ncpu_i <= 64 && sched_getaffinity(render_tid, sizeof(cur_set), &cur_set) == 0) {
                        unsigned long rmask = 0;
                        int rcnt = 0;
                        for (long c = 0; c < ncpu_i; c++) {
                            if (CPU_ISSET((int)c, &cur_set)) { rmask |= (1UL << c); rcnt++; }
                        }
                        if (rcnt >= 1 && rcnt <= 2) {
                            cpu_set_t non_prime;
                            CPU_ZERO(&non_prime);
                            unsigned long np_mask = 0;
                            int np_cnt = 0;
                            for (long c = 0; c < ncpu_i; c++) {
                                if (!(rmask & (1UL << c))) {
                                    CPU_SET((int)c, &non_prime);
                                    np_mask |= (1UL << c);
                                    np_cnt++;
                                }
                            }
                            if (np_cnt >= 2) {
                                /* Perf #74: split non-prime cores by max frequency so g_* workers and
                                 * dxvk-cs/dxvk-submit run on fast performance cores (e.g. cpu2-6 = 0x7c),
                                 * while background dxvk-shader* compiles stay on efficiency cores (e.g. cpu0-1 = 0x03).
                                 * Killswitch: W64_WORKER_FAST_CORES=0 reverts to #69 uniform non_prime mask. */
                                static int s_fast_cores = -1;
                                static int s_logged_split = 0;
                                if (s_fast_cores < 0) {
                                    const char* ef = getenv("W64_WORKER_FAST_CORES");
                                    s_fast_cores = (!ef || ef[0] != '0') ? 1 : 0;
                                }
                                cpu_set_t fast_set = non_prime;
                                cpu_set_t slow_set = non_prime;
                                unsigned long fast_mask = np_mask;
                                unsigned long slow_mask = np_mask;
                                if (s_fast_cores && np_cnt >= 4) {
                                    long freqs[64];
                                    long min_f = 0, max_f = 0;
                                    for (long c = 0; c < ncpu_i; c++) {
                                        freqs[c] = 0;
                                        if (!(np_mask & (1UL << c))) continue;
                                        char fp[96];
                                        snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
                                        if (FILE* ff = fopen(fp, "r")) {
                                            long f = 0;
                                            if (fscanf(ff, "%ld", &f) == 1 && f > 0) {
                                                freqs[c] = f;
                                                if (min_f == 0 || f < min_f) min_f = f;
                                                if (f > max_f) max_f = f;
                                            }
                                            fclose(ff);
                                        }
                                    }
                                    if (min_f > 0 && max_f > min_f) {
                                        cpu_set_t fs, ss;
                                        CPU_ZERO(&fs); CPU_ZERO(&ss);
                                        unsigned long fm = 0, sm = 0;
                                        int fc = 0, sc = 0;
                                        for (long c = 0; c < ncpu_i; c++) {
                                            if (!(np_mask & (1UL << c)) || freqs[c] <= 0) continue;
                                            if (freqs[c] > min_f) { CPU_SET((int)c, &fs); fm |= (1UL << c); fc++; }
                                            else { CPU_SET((int)c, &ss); sm |= (1UL << c); sc++; }
                                        }
                                        if (fc >= 2 && sc >= 1) {
                                            fast_set = fs; fast_mask = fm;
                                            slow_set = ss; slow_mask = sm;
                                            if (!s_logged_split) {
                                                s_logged_split = 1;
                                                const char* eg = getenv("W64_GUEST_ALL_NONPRIME");
                                                int g_all = (eg && eg[0] == '1') ? 1 : 0;
                                                w64_log_error("[perf78] worker-affinity fast=0x%lx(%d) guest=0x%lx(%d) slow=0x%lx(%d) min=%ld max=%ld",
                                                              fast_mask, fc, g_all ? np_mask : fast_mask, g_all ? np_cnt : fc, slow_mask, sc, min_f, max_f);
                                            }
                                        }
                                    }
                                }
                                DIR* td = opendir("/proc/self/task");
                                if (td) {
                                    struct dirent* de;
                                    while ((de = readdir(td)) != nullptr) {
                                        int32_t t = atoi(de->d_name);
                                        if (t <= 0 || t == render_tid) continue;
                                        bool seen = false;
                                        for (int k = 0; k < iso_cnt; k++) if (iso_tids[k] == t) { seen = true; break; }
                                        if (seen) continue;
                                        char cp[64], comm[32] = {0};
                                        snprintf(cp, sizeof(cp), "/proc/self/task/%d/comm", t);
                                        FILE* cf = fopen(cp, "r");
                                        if (!cf) continue;
                                        if (fgets(comm, sizeof(comm), cf)) {
                                            size_t l = strlen(comm);
                                            while (l > 0 && (comm[l - 1] == '\n' || comm[l - 1] == '\r')) comm[--l] = 0;
                                        }
                                        fclose(cf);
                                        int is_shader = (strncmp(comm, "dxvk-shader", 11) == 0);
                                        int is_cs = (strncmp(comm, "dxvk-cs", 7) == 0 || strncmp(comm, "dxvk-submit", 11) == 0);
                                        int is_guest = (comm[0] == 'g' && comm[1] == '_');
                                        if (is_shader || is_cs || is_guest) {
                                            static int s_guest_np = -1;
                                            if (s_guest_np < 0) {
                                                const char* eg = getenv("W64_GUEST_ALL_NONPRIME");
                                                s_guest_np = (eg && eg[0] == '1') ? 1 : 0;
                                            }
                                            cpu_set_t* use_set = is_shader ? &slow_set : (is_guest && s_guest_np ? &non_prime : &fast_set);
                                            unsigned long use_mask = is_shader ? slow_mask : (is_guest && s_guest_np ? np_mask : fast_mask);
                                            sched_setaffinity(t, sizeof(*use_set), use_set);
                                            int target_nice = is_shader ? 10 : (is_cs ? -2 : 0);
                                            if (is_shader || is_cs) setpriority(PRIO_PROCESS, (id_t)t, target_nice);
                                            if (iso_cnt < 64) iso_tids[iso_cnt++] = t;
                                            if (is_cs && dxvk_cs_cnt < 4) {
                                                dxvk_cs_tids[dxvk_cs_cnt++] = t;
                                            }
                                            if (is_shader || is_cs) {
                                                w64_log_error("[perf74] isolated %s tid=%d mask=0x%lx nice=%d",
                                                              comm, t, use_mask, target_nice);
                                            }
                                        }
                                    }
                                    closedir(td);
                                }
                            }
                        }
                    }
                }
                iso_frame++;
            }
            /* Perf #48: keep active guest worker TIDs registered in ADPF session so DVFS
             * boosts Sekiro worker cores alongside the render thread (closes wall - thr-cpu gap). */
            if (adpf_sess && adpf_set_threads && render_tid > 0) {
                uint32_t cur_gen = 0;
                w64_get_worker_tids(nullptr, 0, &cur_gen);
                if (cur_gen != last_worker_gen || dxvk_cs_cnt != last_dxvk_cs_cnt) {
                    int32_t wtids[16];
                    uint32_t wn = w64_get_worker_tids(wtids, 15, &cur_gen);
                    int32_t all[20];
                    uint32_t cnt = 0;
                    all[cnt++] = render_tid;
                    /* Perf #78: register dxvk-cs and dxvk-submit in ADPF session so PowerHAL
                     * boosts DXVK command submission alongside SDLThread and guest workers. */
                    const char* e_cs_adpf = getenv("W64_ADPF_DXVK");
                    if (!e_cs_adpf || e_cs_adpf[0] != '0') {
                        for (int ci = 0; ci < dxvk_cs_cnt && cnt < 20; ci++) {
                            if (dxvk_cs_tids[ci] > 0 && dxvk_cs_tids[ci] != render_tid) {
                                all[cnt++] = dxvk_cs_tids[ci];
                            }
                        }
                    }
                    for (uint32_t i = 0; i < wn && cnt < 20; i++) {
                        if (wtids[i] > 0 && wtids[i] != render_tid) all[cnt++] = wtids[i];
                    }
                    if (adpf_set_threads(adpf_sess, all, cnt) == 0) {
                        w64_log_error("[perf78] adpf setThreads count=%u (render=%d dxvk=%d)", cnt, render_tid, dxvk_cs_cnt);
                    }
                    last_dxvk_cs_cnt = dxvk_cs_cnt;
                    /* Perf #58c: worker affinity off by default (forcing 15 workers onto big cores
                     * fought render-tid and spiked proc-cpu to 172ms/4.5x). Set W64_WORKER_AFFINITY=1 to enable. */
                    const char* e_wa = getenv("W64_WORKER_AFFINITY");
                    if (e_wa && e_wa[0] == '1') {
                        long ncpu_w = sysconf(_SC_NPROCESSORS_CONF);
                        if (ncpu_w > 2 && ncpu_w <= 64) {
                            long wf[64] = {0}, wmin = 0, wmax = 0;
                            for (long c = 0; c < ncpu_w; c++) {
                                char fp[96];
                                snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
                                FILE* f = fopen(fp, "r");
                                if (f) {
                                    if (fscanf(f, "%ld", &wf[c]) == 1 && wf[c] > 0) {
                                        if (!wmin || wf[c] < wmin) wmin = wf[c];
                                        if (wf[c] > wmax) wmax = wf[c];
                                    }
                                    fclose(f);
                                }
                            }
                            if (wmax > wmin && wmin > 0) {
                                cpu_set_t wset;
                                CPU_ZERO(&wset);
                                int wcnt = 0;
                                for (long c = 0; c < ncpu_w; c++) {
                                    if (wf[c] > wmin) { CPU_SET((int)c, &wset); wcnt++; }
                                }
                                if (wcnt >= 2) {
                                    for (uint32_t i = 0; i < wn; i++) {
                                        if (wtids[i] > 0 && wtids[i] != render_tid) {
                                            sched_setaffinity((pid_t)wtids[i], sizeof(wset), &wset);
                                        }
                                    }
                                }
                            }
                        }
                    }
                    last_worker_gen = cur_gen;
                }
            }
            if (adpf_sess && adpf_report && prev_t && pt1 > prev_t) {
                int64_t dur_ns = (int64_t)(pt1 - prev_t) * 1000LL;
                if (dur_ns > 0 && dur_ns < 500000000LL) {
                    adpf_report(adpf_sess, dur_ns);
                }
            }
        }
#endif
        prev_t = pt1;
    }
    if (hr != S_OK && !(flags & DXGI_PRESENT_TEST)) {
        if (bad++ < 20) w64_log("[dxgi] Present #%lu (sync %u flags %#x) -> %#x", n, sync, flags, unsigned(hr));
        IDXGISwapChain2* sc2 = nullptr;
        if (SUCCEEDED(static_cast<IUnknown*>(self)->QueryInterface(__uuidof(IDXGISwapChain2), reinterpret_cast<void**>(&sc2))) && sc2) {
            HANDLE h = sc2->GetFrameLatencyWaitableObject();
            if (h) w64_sem_release(reinterpret_cast<uint64_t>(h));
            sc2->Release();
        }
    }
    { /* proof-v2: sparse, ALWAYS exported (w64_log_error, not gated
       * w64_log). CI126 first boot was black with no present line at
       * all, so cold-compile vs never-presented was undecidable.
       * First real present, first S_OK, then one measured summary
       * per 600 S_OK presents; black-screen hang = line 1 absent or
       * summaries stop, slow compile = long gap before first S_OK. */
      static unsigned long ok = 0;
      static uint64_t t_first = 0, t_win = 0;
      if (!(flags & DXGI_PRESENT_TEST)) {
          uint64_t now = mono_ns();
          if (!t_first) {
              t_first = t_win = now;
              w64_log_error("[dxgi] proof-v2 first-present hr=%#x sync=%u flags=%#x render=%s surface=%s winfg=%s upscale=%s",
                            unsigned(hr), sync, flags,
                            getenv("W64_RENDER_SIZE") ? getenv("W64_RENDER_SIZE") : "<unset>",
                            getenv("SOTTR_SURFACE_SIZE") ? getenv("SOTTR_SURFACE_SIZE") : "<render>",
                            getenv("SOTTR_WINFG") ? getenv("SOTTR_WINFG") : "<unset>",
                            getenv("SOTTR_UPSCALE") ? getenv("SOTTR_UPSCALE") : "<unset>");
          }
          if (hr == S_OK && ++ok == 1)
              w64_log_error("[dxgi] proof-v2 first-ok-present after=%.2fs presents=%lu",
                            (now - t_first) / 1e9, n);
          w64_native_on_present();
          if (hr == S_OK && ok && ok % 600 == 0) {
              w64_log_error("[dxgi] proof-v2 summary ok=%lu presents=%lu bad=%lu window-fps=%.1f",
                            ok, n, bad, now > t_win ? 600.0 / ((now - t_win) / 1e9) : 0.0);
              w64_prof_dump_and_reset();
              if (w64_jit_hot_pc_dump) w64_jit_hot_pc_dump();
              t_win = now;
#ifdef __ANDROID__
              if (ok == 1200 || ok == 1800) {
                  struct ThrSnap { int tid; char comm[20]; uint64_t ticks; };
                  static ThrSnap snap0[64];
                  static int nsnap0 = 0;
                  auto read_thr = [](ThrSnap* out, int cap) -> int {
                      int cnt = 0;
                      DIR* d = opendir("/proc/self/task");
                      if (!d) return 0;
                      struct dirent* ent;
                      while ((ent = readdir(d)) != nullptr && cnt < cap) {
                          if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
                          int tid = atoi(ent->d_name);
                          char path[64], line[512];
                          snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
                          FILE* f = fopen(path, "r");
                          if (!f) continue;
                          size_t rd = fread(line, 1, sizeof(line) - 1, f);
                          fclose(f);
                          if (rd == 0) continue;
                          line[rd] = 0;
                          const char* lp = strchr(line, '(');
                          const char* rp = strrchr(line, ')');
                          if (!lp || !rp || rp <= lp) continue;
                          size_t clen = (size_t)(rp - lp - 1);
                          if (clen >= sizeof(out[cnt].comm)) clen = sizeof(out[cnt].comm) - 1;
                          memcpy(out[cnt].comm, lp + 1, clen);
                          out[cnt].comm[clen] = 0;
                          const char* q = rp + 2;
                          int fld = 3;
                          unsigned long long ut = 0, st = 0;
                          while (*q && fld < 14) {
                              while (*q && *q != ' ') q++;
                              while (*q == ' ') q++;
                              fld++;
                          }
                          if (sscanf(q, "%llu %llu", &ut, &st) == 2) {
                              out[cnt].tid = tid;
                              out[cnt].ticks = (uint64_t)(ut + st);
                              cnt++;
                          }
                      }
                      closedir(d);
                      return cnt;
                  };
                  if (ok == 1200) {
                      nsnap0 = read_thr(snap0, 64);
                  } else if (ok == 1800 && nsnap0 > 0) {
                      ThrSnap snap1[64];
                      int nsnap1 = read_thr(snap1, 64);
                      struct Delta { int tid; char comm[20]; double ms; };
                      Delta deltas[64];
                      int nd = 0;
                      long hz = sysconf(_SC_CLK_TCK);
                      if (hz <= 0) hz = 100;
                      for (int i = 0; i < nsnap1 && nd < 64; i++) {
                          uint64_t prev = 0;
                          for (int j = 0; j < nsnap0; j++) {
                              if (snap0[j].tid == snap1[i].tid) { prev = snap0[j].ticks; break; }
                          }
                          if (snap1[i].ticks > prev) {
                              deltas[nd].tid = snap1[i].tid;
                              memcpy(deltas[nd].comm, snap1[i].comm, sizeof(deltas[nd].comm));
                              deltas[nd].ms = ((double)(snap1[i].ticks - prev) * 1000.0 / (double)hz) / 600.0;
                              nd++;
                          }
                      }
                      for (int i = 0; i < nd && i < 8; i++) {
                          int best = i;
                          for (int j = i + 1; j < nd; j++) if (deltas[j].ms > deltas[best].ms) best = j;
                          if (best != i) { Delta t = deltas[i]; deltas[i] = deltas[best]; deltas[best] = t; }
                      }
                      char tbuf[512];
                      int pos = snprintf(tbuf, sizeof(tbuf), "[perf61] top-threads-cpu/f (600f):");
                      int lim = nd < 8 ? nd : 8;
                      for (int i = 0; i < lim && pos < (int)sizeof(tbuf) - 48; i++) {
                          pos += snprintf(tbuf + pos, sizeof(tbuf) - (size_t)pos, " %d(%s)=%.1fms",
                                          deltas[i].tid, deltas[i].comm, deltas[i].ms);
                      }
                      w64_log_error("%s", tbuf);
                  }
              }
#endif
          }
          /* Perf #48: When SHADOWS is turned OFF (W64_GFX_SHADOW_LOW=1), disable Sekiro's
           * global Sun+Above shadow pass in RAM (GXRenderingSystem 0x3f3b490 -> +0x12620 -> +0x30 = 0).
           * GraphicsConfig.xml stays at ShadowQuality=LOW so death/load screens never crash.
           * Strictly verified against sekiro.exe PE TimeDateStamp=0x5fa3e066 / SizeOfImage=0x42d2000. */
          if (hr == S_OK && (ok == 1 || ok % 60 == 0)) {
              static int shd_checked = 0, shd_want = 0, shd_logged = 0;
              if (!shd_checked) {
                  shd_checked = 1;
                  const char* e_shd = getenv("W64_GFX_SHADOW_LOW");
                  int want_shd_off = (e_shd && e_shd[0] == '1') ? 1 : 0;
                  const char* e_pre = getenv("W64_GFX_PRESET");
                  const char* e_cg = getenv("W64_CUSTOM_GFX");
                  if (e_pre && strcmp(e_pre, "custom") == 0 && e_cg && *e_cg) {
                      int cv[13] = {1,1,0,0,0,1,1,1,1,1,1,1,0};
                      if (sscanf(e_cg, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                                 &cv[0],&cv[1],&cv[2],&cv[3],&cv[4],&cv[5],&cv[6],
                                 &cv[7],&cv[8],&cv[9],&cv[10],&cv[11],&cv[12]) == 13) {
                          want_shd_off = (cv[5] == 0) ? 1 : 0;
                      }
                  }
                  if (want_shd_off && w64_image_base && w64_image_size >= 0x42d2000ULL) {
                      const uint8_t* base = reinterpret_cast<const uint8_t*>(w64_image_base);
                      if (base[0] == 'M' && base[1] == 'Z') {
                          uint32_t pe = 0;
                          std::memcpy(&pe, base + 0x3C, 4);
                          if (pe + 0x54 < w64_image_size) {
                              uint32_t ts = 0, img_sz = 0;
                              std::memcpy(&ts, base + pe + 8, 4);
                              std::memcpy(&img_sz, base + pe + 24 + 56, 4);
                              if (ts == 0x5fa3e066u && img_sz == 0x42d2000u) shd_want = 1;
                          }
                      }
                  }
              }
              if (shd_want) {
                  uint64_t gx = *reinterpret_cast<volatile uint64_t*>(w64_image_base + 0x3f3b490ULL);
                  if (gx >= 0x10000ULL && gx < 0x0000800000000000ULL && (gx & 7ULL) == 0) {
                      uint64_t cfg = *reinterpret_cast<volatile uint64_t*>(gx + 0x12620ULL);
                      if (cfg >= 0x10000ULL && cfg < 0x0000800000000000ULL && (cfg & 7ULL) == 0) {
                          volatile uint8_t* flag = reinterpret_cast<volatile uint8_t*>(cfg + 0x30ULL);
                          if (*flag != 0) {
                              *flag = 0;
                              if (!shd_logged) {
                                  shd_logged = 1;
                                  w64_log_error("[sekiro] gx-shadow-off=1 (0x3f3b490->+0x12620->+0x30=0)");
                              }
                          }
                      }
                  }
              }
              /* Perf #65: SoloParamRepo RAM scanner removed after #64 stop-loss (seen=0 across 379k resident pages). */
          }
      } }
    return hr;
}
