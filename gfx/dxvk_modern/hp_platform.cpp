// hp_platform.cpp - Android platform state + modern DXVK wiring
// (libmain side).
//
// The ANativeWindow lifecycle and present gate are the proven
// DXVK-Native 1.9 hp_wsi.cpp code, unchanged in behaviour:
// acquire/release, render-size buffer geometry, surface generation
// on every window change, a stable fake HWND token for the life of
// the process, and a Present gate that waits while paused or
// surface-less. What changed is only who consumes it: instead of
// DXVK code statically linked into libmain, the DXVK 2.7.1 shared
// libraries read this state through the SottrDxvkHost callback
// table (sottr_dxvk_host.h), registered into BOTH libdxvk_dxgi.so
// and libdxvk_d3d11.so because upstream statically links its core
// into each. Both libraries also get the same Win-FG
// vkGetInstanceProcAddr trampoline below (the SOTTR addition over
// the ROTTR original, which forwarded a custom driver entry point
// directly and left System to upstream libvulkan.so loading).
#include "sottr_dxvk_host.h"

#include <android/native_window.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>

extern "C" {
void w64_log_error(const char* fmt, ...);
void hp_dxvk_log(int level, const char* line);
void* hp_dxvk_sem_create(uint32_t initial, uint32_t max);
void hp_dxvk_sem_release(void* h);
void hp_dxvk_event_set(void* h);
void hp_dxvk_handle_close(void* h);
uint64_t w64_qpc(void);
void w64_native_ranges_init(void);  // runtime/src/native_call.c COM bridge ranges
int w64_user32_mode(int i, int* w, int* h);
// Addresses only: dladdr on these finds each DXVK library exactly
// as the linker loaded it (APK path included), no soname hunting.
void D3D11CreateDevice(void);
void CreateDXGIFactory1(void);
}

// ---- Win-FG GIPA trampoline ---------------------------------------
// gfx/winfg/winfg_presenter.cpp, compiled into libmain (CMake),
// checked signature on Android:
//   extern "C" PFN_vkVoidFunction sottr_winfg_gipa(
//       void* real_gipa, VkInstance inst, const char* name);
// PFN_vkVoidFunction is void (*)() and VkInstance a dispatchable
// handle pointer, so the opaque spelling below is the same ABI
// without dragging Vulkan headers into this file. This is exactly
// the hook gfx/dxvk/prepare.py installs in DXVK 1.9 (sottrGipa over
// GetInstanceProcAddrRaw); Off is a pure pass-through inside
// sottr_winfg_gipa itself.
using VkVoidFn = void (*)();
extern "C" VkVoidFn sottr_winfg_gipa(void* real_gipa, void* inst,
                                      const char* name);
// System loader entry (libmain links libvulkan): the raw default,
// so a System/Auto fallback inside the 2.7.1 library still goes
// through Win-FG instead of upstream loading bypassing it.
extern "C" VkVoidFn vkGetInstanceProcAddr(void* inst, const char* name);

namespace {
std::mutex g_mu;
uint32_t g_screen_w = 1280, g_screen_h = 720;
uint32_t g_buf_w = 0, g_buf_h = 0;
void* g_handle = nullptr;
uintptr_t g_generation = 0x1000;
ANativeWindow* g_window = nullptr;
bool g_screen_fixed = false;
std::atomic<uint64_t> g_surface_gen{0};

std::mutex g_gate_mu;
std::condition_variable g_gate_cv;
bool g_paused = false, g_presenting = false;
bool target_now() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_window != nullptr;
}
// upscale-v1: only the surface geometry is panel-sized. Java sets
// SOTTR_SURFACE_SIZE only when an upscaler is on and render < panel;
// game screen, DXGI modes and window size stay internal. Off/unset
// is the exact stock behaviour.
bool surface_size(uint32_t* w, uint32_t* h) {
  const char* e = std::getenv("SOTTR_SURFACE_SIZE");
  unsigned sw = 0, sh = 0;
  if (!e || std::sscanf(e, "%ux%u", &sw, &sh) != 2 || !sw || !sh)
    return false;
  *w = sw; *h = sh;
  return true;
}
void notify_gate() {
  std::lock_guard<std::mutex> l(g_gate_mu);
  g_gate_cv.notify_all();
}
}  // namespace

extern "C" {

void hp_wsi_get_screen(uint32_t* w, uint32_t* h) {
  std::lock_guard<std::mutex> l(g_mu);
  if (w) *w = g_screen_w;
  if (h) *h = g_screen_h;
}
void* hp_wsi_window_handle(void) {
  std::lock_guard<std::mutex> l(g_mu);
  return g_handle;
}
uint64_t hp_wsi_surface_gen(void) {
  return g_surface_gen.load(std::memory_order_acquire);
}
int hp_wsi_has_window(void) {
  std::lock_guard<std::mutex> l(g_mu);
  return g_window != nullptr;
}
// The game's screen (render size): DXGI's output modes and the
// window size come from it, and the surface buffers are given that
// size. Without it the surface could still report the display size
// when the game starts, and the game then rendered into part of a
// bigger back buffer.
void hp_wsi_set_screen(uint32_t w, uint32_t h) {
  std::lock_guard<std::mutex> l(g_mu);
  g_screen_w = w;
  g_screen_h = h;
  g_screen_fixed = true;
  uint32_t gw = w, gh = h;
  surface_size(&gw, &gh);  // upscale-v1 panel surface, internal screen
  if (g_window)
    ANativeWindow_setBuffersGeometry(g_window, (int32_t)gw, (int32_t)gh, 0);
}
void* hp_wsi_set_window(ANativeWindow* window) {
  {
    std::lock_guard<std::mutex> l(g_mu);
    if (window == g_window) return g_handle;
    if (window) {
      ANativeWindow_acquire(window);
      if (g_screen_fixed) {
        uint32_t gw = g_screen_w, gh = g_screen_h;
        surface_size(&gw, &gh);
        int geo = ANativeWindow_setBuffersGeometry(window, (int32_t)gw, (int32_t)gh, 0);
        // proof-v2: baseline (Win-FG/upscale off) is a pure GIPA
        // pass-through, so this host line is its swapchain-geometry
        // proof: DXVK's surface currentExtent comes from these
        // buffers. Sparse, always exported.
        w64_log_error("[wsi] proof-v2 surface buffers=%ux%u screen=%ux%u geometry=%d window=%dx%d",
                      gw, gh, g_screen_w, g_screen_h, geo,
                      ANativeWindow_getWidth(window),
                      ANativeWindow_getHeight(window));
      }
      else {
        g_screen_w = (uint32_t)ANativeWindow_getWidth(window);
        g_screen_h = (uint32_t)ANativeWindow_getHeight(window);
      }
    }
    if (g_window) ANativeWindow_release(g_window);
    g_window = window;
    g_buf_w = g_buf_h = 0;
    g_surface_gen.fetch_add(1, std::memory_order_release);
    // The HWND token stays the same for the life of the process: the
    // swap chain keeps it, and a new surface after a pause must
    // still be "its" window.
    if (window && !g_handle)
      g_handle = reinterpret_cast<void*>(++g_generation);
  }
  if (window) notify_gate();
  return g_handle;
}

// ---- present gate --------------------------------------------------
// While the app is paused or has no surface, the game's Present
// call waits here (with the machine lock released by the caller)
// instead of presenting to a window that is going away.
// hp_wsi_pause(1, ms) returns once no Present is in flight, or
// after ms milliseconds.
void hp_wsi_present_begin(void) {
  std::unique_lock<std::mutex> l(g_gate_mu);
  while (g_paused || !target_now())
    g_gate_cv.wait_for(l, std::chrono::milliseconds(100));
  g_presenting = true;
}
void hp_wsi_present_end(void) {
  std::lock_guard<std::mutex> l(g_gate_mu);
  g_presenting = false;
  g_gate_cv.notify_all();
}
void hp_wsi_pause(int paused, int wait_ms) {
  std::unique_lock<std::mutex> l(g_gate_mu);
  g_paused = paused != 0;
  g_gate_cv.notify_all();
  if (paused && wait_ms > 0)
    g_gate_cv.wait_for(l, std::chrono::milliseconds(wait_ms),
                       [] { return !g_presenting; });
}

}  // extern "C"

namespace {

void cb_runtime_log(const char* line) { const char* v=getenv("W64_LOG"); if (v && *v && strcmp(v,"0")) w64_log_error("%s", line); } // loggers-off-v1
void* cb_native_window() {
  std::lock_guard<std::mutex> l(g_mu);
  return g_window;
}
void cb_window_size(uint32_t* w, uint32_t* h) {
  std::lock_guard<std::mutex> l(g_mu);
  bool ok = g_window != nullptr;
  if (w) *w = ok ? (g_buf_w ? g_buf_w : g_screen_w) : 0;
  if (h) *h = ok ? (g_buf_h ? g_buf_h : g_screen_h) : 0;
}
int cb_resize(uint32_t w, uint32_t h) {
  std::lock_guard<std::mutex> l(g_mu);
  // upscale-v1: DXVK asks internal; record it, keep panel geometry.
  uint32_t gw = w, gh = h;
  surface_size(&gw, &gh);
  if (g_window && ANativeWindow_setBuffersGeometry(
                      g_window, (int32_t)gw, (int32_t)gh, 0) == 0) {
    g_buf_w = w;
    g_buf_h = h;
    return 1;
  }
  return 0;
}

const SottrDxvkHost kHost = {
    1,          hp_dxvk_log,   cb_runtime_log, cb_native_window,
    hp_wsi_has_window, hp_wsi_surface_gen, hp_wsi_get_screen,
    cb_window_size,    cb_resize,     w64_user32_mode,
    hp_dxvk_sem_create, hp_dxvk_sem_release, hp_dxvk_event_set,
    hp_dxvk_handle_close, w64_qpc,
};

struct DxvkLib {
  const char* name;
  void* entry;  // a symbol libmain is DT_NEEDED-linked against
  void (*set_gipa)(void*);
  int registered;
};
DxvkLib g_libs[] = {
    {"libdxvk_dxgi.so", (void*)&CreateDXGIFactory1, nullptr, 0},
    {"libdxvk_d3d11.so", (void*)&D3D11CreateDevice, nullptr, 0},
};
int g_init_done = 0;

// Raw driver entry point under the trampoline: system
// vkGetInstanceProcAddr until android/native/vk_driver.cpp proves a
// custom/Turnip driver and dxvkAndroidSetInstanceProcAddr swaps it.
// Atomic because the trampoline is registered into both DXVK
// libraries BEFORE driver selection (android_main.c), while the
// swap happens after; no DXVK Vulkan call runs in between (init
// only registers tables), so Win-FG first captures the final raw.
//
// Threading, checked against pinned 2.7.1 (c3dd74be6baec53786d4e064a572185b70347a17): the hook
// needs no extra lock of its own. Presenter::acquireNextImage
// (dxvk_presenter.cpp) waits on m_surfaceCond until
// !m_presentPending before acquiring, and Presenter::presentImage
// runs on the single dxvk-submit thread (dxvk_queue.cpp
// submitCmdLists), where vkQueuePresentKHR -- i.e. the Win-FG
// wrap, including its non-blocking spare acquire and generated
// presents -- and DXVK's own immediate next-image acquire both
// complete before m_presentPending is set false and the condition
// notified. So a Win-FG present can never race a DXVK acquire or
// another present; the presenter's own state machine serialises
// the hook (the presenter also holds its g.mu across the wrap). Device
// behaviour of frame generation on 2.7.1 is still unproven.
std::atomic<void*> g_raw_gipa{
    reinterpret_cast<void*>(&vkGetInstanceProcAddr)};

VkVoidFn winfg_gipa_trampoline(void* inst, const char* name) {
  return sottr_winfg_gipa(g_raw_gipa.load(std::memory_order_acquire),
                           inst, name);
}

void* open_lib(DxvkLib& lib) {
  Dl_info info{};
  if (dladdr(lib.entry, &info) && info.dli_fname) {
    if (void* h = dlopen(info.dli_fname, RTLD_NOW | RTLD_LOCAL))
      return h;
  }
  return dlopen(lib.name, RTLD_NOW | RTLD_LOCAL);
}

}  // namespace

extern "C" void sottr_dxvk_modern_init(void) {
  if (g_init_done) return;
  g_init_done = 1;
  // dxvk-modern-v2: register libmain + both DXVK libraries with
  // the guest COM bridge before anything can hand the guest a
  // DXVK interface pointer (ROTTR CI #36 crashed on the first one).
  w64_native_ranges_init();
  // 2.7.1 src/wsi/wsi_platform.cpp: DXVK_WSI_DRIVER is required
  // on non-Win32 and must name a compiled-in bootstrap; the
  // Android WSI registers as "Android".
  setenv("DXVK_WSI_DRIVER", "Android", 0);
  int ok = 0;
  for (DxvkLib& lib : g_libs) {
    void* h = open_lib(lib);
    auto reg = h ? (void (*)(const SottrDxvkHost*))dlsym(
                       h, "sottr_dxvk_register_host")
                 : nullptr;
    lib.set_gipa = h ? (void (*)(void*))dlsym(
                           h, "sottr_dxvk_set_instance_proc_addr")
                     : nullptr;
    if (reg && lib.set_gipa) {
      reg(&kHost);
      // Always the trampoline, never a raw driver entry: upstream's
      // loader then uses it for System and custom drivers alike,
      // and dxvkAndroidSetInstanceProcAddr only swaps the raw
      // underneath. Same trampoline in both libraries, so the two
      // static DXVK cores share one Win-FG state in libmain.
      lib.set_gipa(reinterpret_cast<void*>(&winfg_gipa_trampoline));
      lib.registered = 1;
      ok++;
    } else {
      // Loud, never a silent no-op: without this the WSI has no
      // window and DXVK would fail later with no named cause.
      const char* err = dlerror();
      w64_log_error(
          "[dxvk] dxvk-only-v2 FAILED to wire %s (handle=%p "
          "register=%p gipa=%p err=%s)",
          lib.name, h, (void*)reg, (void*)lib.set_gipa,
          err ? err : "?");
    }
  }
  w64_log_error(
      "[dxvk] dxvk-only-v2 DXVK 2.7.1 libs-wired=%d/2 "
      "winfg-gipa=1 cache=dxvk271",
      ok);
}

// android/native/vk_driver.cpp: custom/Turnip driver entry point.
// Upstream DXVK's loader only tries libvulkan.so, so a proven
// adrenotools vkGetInstanceProcAddr becomes the raw entry under
// the Win-FG trampoline both libraries already hold; System (or a
// failed custom probe) never calls this and the raw stays the
// system vkGetInstanceProcAddr. Same symbol and contract as the
// 1.9 prepare.py hook, so vk_driver.cpp is shared unchanged.
extern "C" void dxvkAndroidSetInstanceProcAddr(void* entry) {
  if (!entry) return;
  g_raw_gipa.store(entry, std::memory_order_release);
  sottr_dxvk_modern_init();  // no-op when android_main.c already wired it
  int n = 0;
  for (DxvkLib& lib : g_libs)
    if (lib.set_gipa) {
      // Re-register the trampoline (idempotent): proves in the log
      // that both libraries resolve Vulkan through it, never raw.
      lib.set_gipa(reinterpret_cast<void*>(&winfg_gipa_trampoline));
      n++;
    }
  w64_log_error("[dxvk] dxvk-only-v2 custom-driver gipa under "
                "winfg-gipa=1 trampoline in %d/2 libraries",
                n);
}
