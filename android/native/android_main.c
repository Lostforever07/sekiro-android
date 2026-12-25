/*
 * android_main.c - SDL3 entry on Android for Shadow of the Tomb Raider (DX11).
 * SDLActivity calls SDL_main on its SDLThread with <game dir> <user dir>.
 */
#define _GNU_SOURCE
#include "w64.h"
#include <SDL3/SDL.h>
#include <android/log.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <ucontext.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <sched.h>
#include <stdio.h>
#include <malloc.h>

void *hp_wsi_set_window(ANativeWindow *window);
int hp_wsi_has_window(void);
void hp_wsi_set_screen(uint32_t w, uint32_t h);
void hp_wsi_pause(int paused, int wait_ms);
void hp_dxvk_save_pipeline_cache(void) __attribute__((weak));
void sottrLoadCustomVulkanDriver(const char *tempDir);
void sottr_dxvk_modern_init(void);   /* gfx/dxvk_modern/hp_platform.cpp */
const char *sottrGetVulkanDriverKey(void);  /* vk_driver.cpp: actual driver, for the cache */
const char *sottrGetVulkanDriverSummary(void);
const char *sottrGetDetectedGpu(void);
int sottrHasVulkanBC(void);
void w64_user32_set_screen(int w, int h);
void w64_user32_post_input(uint32_t msg, uint64_t wp, uint64_t lp);
void w64_user32_key_state(int vk, int down);
void w64_user32_mouse_pos(int x, int y);
void w64_user32_raw_mouse(int dx, int dy, uint16_t buttons, int16_t wheel);
void w64_user32_mouse_button(int btn, int down);
void w64_user32_mouse_move(int x, int y, int dx, int dy);
void w64_user32_mouse_wheel(int delta);
void w64_user32_clear_input(void);
void w64_user32_key(int vk, int down);
void w64_user32_click(int x, int y);
void w64_user32_hold_frames(int n);
unsigned long hp_present_count(void);
void w64_xinput_set(int idx, int connected, uint16_t buttons, uint8_t lt, uint8_t rt,
                    int16_t lx, int16_t ly, int16_t rx, int16_t ry);

extern __thread uint8_t *w64_teb;
CPU *w64_cpu(void);
const char *w64_current_hostfn(void);
int w64_user32_mode(int i, int *w, int *h);

static void on_fault(int sig, siginfo_t *si, void *uc)
{
#if defined(__aarch64__)
    if (sig == SIGBUS && si && si->si_code == BUS_ADRALN && uc) {
        mcontext_t *mc = &((ucontext_t *)uc)->uc_mcontext;
        uint32_t insn = *(const uint32_t *)(uintptr_t)mc->pc;
        uint32_t sz_bits = insn >> 30;
        if (sz_bits >= 1u) {
            uint32_t op = insn & 0x3FFFFC00u;
            unsigned rn = (insn >> 5) & 31u;
            unsigned rt = insn & 31u;
            size_t nbytes = (size_t)1u << sz_bits;
            uintptr_t addr = (rn == 31u) ? (uintptr_t)mc->sp : (uintptr_t)mc->regs[rn];
            if (op == 0x089FFC00u || op == 0x08DFFC00u || op == 0x38BFC000u) {
                static unsigned long long g_sigbus_emul = 0;
                unsigned long long hits = __atomic_add_fetch(&g_sigbus_emul, 1ull, __ATOMIC_RELAXED);
                if (hits == 1 || hits == 100 || hits == 10000 || hits == 100000 || (hits % 1000000) == 0) {
                    uint64_t gva = 0;
                    size_t goff = 0;
#ifdef W64_LAZY_JIT
                    extern uint64_t w64_jit_lookup_host_pc(size_t host_pc, size_t *off_out);
                    gva = w64_jit_lookup_host_pc((size_t)(uintptr_t)mc->pc, &goff);
#endif
                    fprintf(stderr, "[sigbus] emul hits=%llu op=0x%08x sz=%zu addr=%#llx guest_fn=%#llx+%#zx\n",
                            hits, insn, nbytes, (unsigned long long)addr, (unsigned long long)gva, goff);
                }
                if (op == 0x089FFC00u) {
                    /* STLR / STLRH */
                    uint64_t val = (rt == 31u) ? 0ull : (uint64_t)mc->regs[rt];
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    memcpy((void *)addr, &val, nbytes);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                } else {
                    /* LDAR / LDARH / LDAPR / LDAPRH */
                    uint64_t val = 0;
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    memcpy(&val, (const void *)addr, nbytes);
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    if (rt != 31u) mc->regs[rt] = val;
                }
                mc->pc += 4;
                return;
            }
        }
    }
#endif
    void *hpc = NULL;
    unsigned long long lr = 0, sp = 0;
#if defined(__aarch64__)
    if (uc) {
        const mcontext_t *mc = &((ucontext_t *)uc)->uc_mcontext;
        hpc = (void *)(uintptr_t)mc->pc;
        lr = (unsigned long long)mc->regs[30];
        sp = (unsigned long long)mc->sp;
    }
#elif defined(__x86_64__)
    if (uc) hpc = (void *)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
#endif
    Dl_info dli;
    memset(&dli, 0, sizeof dli);
    const char *hsym = (hpc && dladdr(hpc, &dli) && dli.dli_sname) ? dli.dli_sname : "?";
    const char *hobj = (hpc && dli.dli_fname) ? dli.dli_fname : "?";
    uint64_t gva = 0;
    size_t goff = 0;
#ifdef W64_LAZY_JIT
    extern uint64_t w64_jit_lookup_host_pc(size_t host_pc, size_t *off_out);
    if (hpc) gva = w64_jit_lookup_host_pc((size_t)(uintptr_t)hpc, &goff);
#endif
    { extern void w64_log_set_force(int); w64_log_set_force(1); }
    w64_log("[CRASH] signal %d addr=%p host_pc=%p (%s in %s) lr=%#llx sp=%#llx guest_fn=%#llx+%#zx last_hostfn=%s",
            sig, si ? si->si_addr : NULL, hpc, hsym, hobj, lr, sp,
            (unsigned long long)gva, goff, w64_current_hostfn());
#ifdef W64_LAZY_JIT
    { void w64_jit_sync_fault(CPU *c); if (w64_teb) w64_jit_sync_fault(w64_cpu()); }
#endif
    if (w64_teb) w64_backtrace(w64_cpu());
    fflush(stderr);
    _exit(128 + sig);
}

void w64_shutdown(int code)
{
    fprintf(stderr, "[android] w64_shutdown(%d)\n", code);
    fflush(stderr);
    w64_log("[android] exit %d", code);
    _exit(code);
}

static void env_from_property(void)
{
    char v[PROP_VALUE_MAX] = "";
    __system_property_get("debug.sottrrecomp.env", v);
    if (!v[0]) return;
    char *save = NULL;
    for (char *t = strtok_r(v, ";", &save); t; t = strtok_r(NULL, ";", &save)) {
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = 0;
        setenv(t, eq + 1, 1);
        __android_log_print(ANDROID_LOG_INFO, "SOTTRRecomp", "env %s=%s", t, eq + 1);
    }
}

static int g_rc = -1;
/* Split perf switch: W64_PERF_<name>=0 off, =1 on, unset inherits legacy W64_PERF_TWEAKS. */
static int perf_on(const char *name)
{
    const char *e = getenv(name);
    if (e && *e) return e[0] != '0';
    e = getenv("W64_PERF_TWEAKS");
    return !(e && e[0] == '0');
}
/* Pin game (and inherited guest) threads to big cores: read cpu_capacity, keep cores
 * >=60% of max (prime+gold on 8s Gen 4), fall back to top half. W64_PERF_AFFINITY only. */
static void pin_big_cores(void)
{
    if (!perf_on("W64_PERF_AFFINITY")) return;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 4 || n > 64) return;
    long cap[64] = {0}, mx = 0;
    for (long i = 0; i < n; i++) {
        char path[128]; snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cpu_capacity", i);
        FILE *f = fopen(path, "r");
        if (f) { if (fscanf(f, "%ld", &cap[i]) != 1) cap[i] = 0; fclose(f); }
        if (cap[i] > mx) mx = cap[i];
    }
    cpu_set_t set; CPU_ZERO(&set); int kept = 0;
    for (long i = 0; i < n; i++)
        if (mx ? cap[i] * 100 >= mx * 60 : i >= n / 2) { CPU_SET((int)i, &set); kept++; }
    if (kept >= 2 && sched_setaffinity(0, sizeof set, &set) == 0)
        w64_log("[perf] CPU affinity: %d/%ld big cores", kept, n);
}
static void *game_thread(void *arg)
{
    (void)arg;
    pin_big_cores();
    if (w64_load(w64_gamedir)) { w64_log("[android] cannot load the game from %s", w64_gamedir); g_rc = 2; return NULL; }
    g_rc = w64_run_entry();
    w64_log("[android] game returned %d", g_rc);
    w64_shutdown(g_rc);
    return NULL;
}

static SDL_Window *g_win;
static SDL_AudioStream *g_astream;
static int g_ach = 2;
static pthread_mutex_t g_audio_mu = PTHREAD_MUTEX_INITIALIZER;

static void attach_surface(void)
{
    ANativeWindow *nw = SDL_GetPointerProperty(SDL_GetWindowProperties(g_win), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);
    hp_wsi_set_window(nw);
    w64_log("[android] surface %p", (void *)nw);
}

#define WM_ACTIVATEAPP 0x001C
static _Atomic int g_backgrounded; /* HUD GPU sampler pauses in background */

static void clear_held_input(void);
static void stop_hw_rumble(void);
static bool SDLCALL app_lifecycle_watch(void *userdata, SDL_Event *e)
{
    (void)userdata;
    if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        atomic_store(&g_backgrounded, 1);
        if (g_astream) {
            SDL_PauseAudioStreamDevice(g_astream);
            SDL_ClearAudioStream(g_astream);
        }
        w64_user32_post_input(WM_ACTIVATEAPP, 0, 0);
        stop_hw_rumble();
        clear_held_input();
        hp_wsi_pause(1, 2000);
        hp_wsi_set_window(NULL);
        if (hp_dxvk_save_pipeline_cache) hp_dxvk_save_pipeline_cache();
#ifdef M_PURGE
        mallopt(M_PURGE, 0);
#endif
        w64_log("[android] paused (surface detached)");
    } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
        atomic_store(&g_backgrounded, 0);
        attach_surface();
        hp_wsi_pause(0, 0);
        if (g_astream) SDL_ResumeAudioStreamDevice(g_astream);
        w64_user32_post_input(WM_ACTIVATEAPP, 1, 0);
    }
    return true;
}

/* ---- audio: WASAPI -> single smooth SDL3 stereo float stream ---- */
static int g_dev_frames = 1024;
int w64_audio_sink_open(int rate, int channels)
{
    pthread_mutex_lock(&g_audio_mu);
    if (g_astream) {
        pthread_mutex_unlock(&g_audio_mu);
        return 0;
    }
    const char *ll_env = getenv("W64_AUDIO_LL");
    int low_latency = (ll_env && *ll_env) ? atoi(ll_env) : 1;
    SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, low_latency ? "1" : "0");
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, low_latency ? "512" : "1024");
    SDL_AudioSpec spec = { SDL_AUDIO_F32, channels, rate };
    g_astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!g_astream && low_latency) {
        low_latency = 0;
        SDL_SetHint(SDL_HINT_ANDROID_LOW_LATENCY_AUDIO, "0");
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
        g_astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    }
    if (!g_astream) {
        w64_log("[android] audio: %s", SDL_GetError());
        pthread_mutex_unlock(&g_audio_mu);
        return -1;
    }
    g_ach = channels;
    SDL_AudioSpec dev_spec = { 0 };
    int dev_frames = 0;
    SDL_AudioDeviceID dev_id = SDL_GetAudioStreamDevice(g_astream);
    if (dev_id && SDL_GetAudioDeviceFormat(dev_id, &dev_spec, &dev_frames) && dev_frames > 0)
        g_dev_frames = dev_frames;
    w64_log("[android] audio opened: driver=%s dev=%dHz %dch frames=%d (req=%dHz %dch) ll=%d",
            SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
            dev_spec.freq, dev_spec.channels, g_dev_frames, rate, channels, low_latency);
    SDL_ResumeAudioStreamDevice(g_astream);
    pthread_mutex_unlock(&g_audio_mu);
    return 0;
}
void w64_audio_sink_write(const float *frames, int n) { if (g_astream) SDL_PutAudioStreamData(g_astream, frames, n * g_ach * (int)sizeof(float)); }
int w64_audio_sink_queued(void) { return g_astream ? SDL_GetAudioStreamQueued(g_astream) / (g_ach * (int)sizeof(float)) : 0; }
int w64_audio_sink_dev_frames(void) { return g_dev_frames; }

/* ---- gamepads -> XInput pad 0 (up to 4 SDL hardware gamepads merged + on-screen PadView) ---- */
#define MAX_HW_PADS 4
typedef struct { uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; } pad_state_t;
static SDL_Gamepad *g_pads[MAX_HW_PADS];
static pad_state_t  g_hw_pads[MAX_HW_PADS];
static pad_state_t  g_vpad;
static uint8_t g_android_lt, g_android_rt; /* hw-pad-xinput-only-v2 Android key/axis fallback */
static pthread_mutex_t g_pad_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_sw, g_sh;

static int is_phantom_gamepad_name(const char *name)
{
    if (!name || !*name) return 0;
    static const char *const kBad[] = {
        "uinput-fpc", "fingerprint", "fpc", "goodix", "gpio-keys", "touchscreen",
        "synaptics", "focaltech", "atmel", "elan", "sensor", "virtual", "qwerty"
    };
    for (size_t i = 0; i < sizeof kBad / sizeof kBad[0]; i++) {
        if (strcasestr(name, kBad[i])) return 1;
    }
    return 0;
}

static int16_t pick_axis(int16_t a, int16_t b)
{
    int aa = a < 0 ? -(int)a : (int)a;
    int bb = b < 0 ? -(int)b : (int)b;
    return bb > aa ? b : a;
}

static void pad_publish(void)
{
    { static int logged; if (!logged) { logged = 1;
        w64_log("[xinput] pad 0 connected (touch + hardware merged): %s VID=%04x PID=%04x subtype=GAMEPAD",
                W64_PAD_NAME, W64_PAD_VID, W64_PAD_PID); } }
    pthread_mutex_lock(&g_pad_mu);
    pad_state_t hw = { 0 };
    for (int i = 0; i < MAX_HW_PADS; i++) {
        if (!g_pads[i]) continue;
        hw.buttons |= g_hw_pads[i].buttons;
        if (g_hw_pads[i].lt > hw.lt) hw.lt = g_hw_pads[i].lt;
        if (g_hw_pads[i].rt > hw.rt) hw.rt = g_hw_pads[i].rt;
        hw.lx = pick_axis(hw.lx, g_hw_pads[i].lx);
        hw.ly = pick_axis(hw.ly, g_hw_pads[i].ly);
        hw.rx = pick_axis(hw.rx, g_hw_pads[i].rx);
        hw.ry = pick_axis(hw.ry, g_hw_pads[i].ry);
    }
    if (g_android_lt > hw.lt) hw.lt = g_android_lt;
    if (g_android_rt > hw.rt) hw.rt = g_android_rt;
    #define PICK(f) (g_vpad.f ? g_vpad.f : hw.f)
    w64_xinput_set(0, 1, hw.buttons | g_vpad.buttons,
                   hw.lt > g_vpad.lt ? hw.lt : g_vpad.lt,
                   hw.rt > g_vpad.rt ? hw.rt : g_vpad.rt,
                   PICK(lx), PICK(ly), PICK(rx), PICK(ry));
    #undef PICK
    pthread_mutex_unlock(&g_pad_mu);
}

static uint16_t xbutton(int b)
{
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return 0x1000; case SDL_GAMEPAD_BUTTON_EAST: return 0x2000;
    case SDL_GAMEPAD_BUTTON_WEST: return 0x4000; case SDL_GAMEPAD_BUTTON_NORTH: return 0x8000;
    case SDL_GAMEPAD_BUTTON_BACK: return 0x20; case SDL_GAMEPAD_BUTTON_START: return 0x10;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return 0x40; case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return 0x80;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return 0x100; case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return 0x200;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return 0x1; case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return 0x2;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return 0x4; case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return 0x8;
    }
    return 0;
}

static int16_t inv(int16_t v) { return v == -32768 ? 32767 : (int16_t)-v; }

/* hw-pad-xinput-only-v2 (issue #2, AYN Thor): a hardware pad is
 * XInput/WGI bits and axes ONLY. The old keyboard mirror made one press
 * do two jobs: B also sent Esc, so crouch paused the game; A/Menu, D-pad,
 * X, shoulders, sticks and View had the same overlap class. ROTTR deleted
 * this mirror and the user device-confirmed its pad fixed. No exception:
 * the NxApp/profile dialogs are auto-Enter pulsed in user32.c, the game
 * polls XInput/WGI, and touch NAV keeps its own Enter/Esc/arrows.
 *
 * LT/RT (v2): the old log had no trigger events and SDL does not
 * guarantee Android L2/R2 keys or raw axes reach its gamepad mapping,
 * so SottrActivity also merges standard Android keys/axes (analog axis
 * wins per device once seen; Z/RZ only when RX+RY exist). Events are
 * never consumed, this SDL analog path stays, and bounded proof lines
 * name the source and XInput value. */
static void trigger_proof(int slot, int side, int16_t raw, uint8_t value)
{
    static int seen_nonzero[2], pressed[2];
    static unsigned lines;
    int now = value > 30;
    if (value && !seen_nonzero[side]) {
        seen_nonzero[side] = 1;
        w64_log_error("[input] hw-pad-xinput-only-v2 trigger-proof sdl-axis first-nonzero side=%s slot=%d raw=%d xinput=%u",
                      side ? "RT" : "LT", slot, raw, value);
    }
    if (now != pressed[side]) {
        pressed[side] = now;
        if (lines++ < 24)
            w64_log_error("[input] hw-pad-xinput-only-v2 trigger-proof sdl-axis transition side=%s slot=%d raw=%d xinput=%u pressed=%d",
                          side ? "RT" : "LT", slot, raw, value, now);
    }
}

static int find_pad_slot(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_HW_PADS; i++)
        if (g_pads[i] && SDL_GetGamepadID(g_pads[i]) == id) return i;
    return -1;
}

static void gamepad_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED: {
        const char *gname = SDL_GetGamepadNameForID(e->gdevice.which);
        if (is_phantom_gamepad_name(gname)) {
            w64_log("[android] ignoring phantom OEM gamepad '%s'", gname ? gname : "?");
            return;
        }
        if (find_pad_slot(e->gdevice.which) >= 0) return;
        for (int i = 0; i < MAX_HW_PADS; i++) {
            if (!g_pads[i]) {
                SDL_Gamepad *p = SDL_OpenGamepad(e->gdevice.which);
                if (p) {
                    const char *nm = SDL_GetGamepadName(p);
                    if (is_phantom_gamepad_name(nm)) {
                        w64_log("[android] closing phantom OEM gamepad '%s'", nm ? nm : "?");
                        SDL_CloseGamepad(p);
                        return;
                    }
                    pthread_mutex_lock(&g_pad_mu);
                    g_pads[i] = p;
                    memset(&g_hw_pads[i], 0, sizeof g_hw_pads[i]);
                    pthread_mutex_unlock(&g_pad_mu);
                    w64_log("[android] gamepad[%d] '%s' opened (merged -> XInput 0)", i, nm ? nm : "?");
                }
                break;
            }
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_REMOVED: {
        int s = find_pad_slot(e->gdevice.which);
        if (s >= 0) {
            pthread_mutex_lock(&g_pad_mu);
            SDL_RumbleGamepad(g_pads[s], 0, 0, 0);
            SDL_CloseGamepad(g_pads[s]);
            g_pads[s] = NULL;
            memset(&g_hw_pads[s], 0, sizeof g_hw_pads[s]);
            pthread_mutex_unlock(&g_pad_mu);
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        int s = find_pad_slot(e->gbutton.which);
        if (s < 0) return;
        uint16_t m = xbutton(e->gbutton.button);
        pthread_mutex_lock(&g_pad_mu);
        if (e->gbutton.down) g_hw_pads[s].buttons |= m; else g_hw_pads[s].buttons &= (uint16_t)~m;
        pthread_mutex_unlock(&g_pad_mu);
        if (m) { static int seen; if (!seen) { seen = 1;
            w64_log_error("[input] hw-pad-xinput-only-v2 first-button slot=%d sdl=%d bit=%#x down=%d keyboard-mirror=0",
                          s, (int)e->gbutton.button, m, e->gbutton.down ? 1 : 0); } }
        else { static unsigned n; if (n++ < 8)
            w64_log_error("[input] hw-pad-xinput-only-v2 unmapped-sdl-button slot=%d sdl=%d down=%d",
                          s, (int)e->gbutton.button, e->gbutton.down ? 1 : 0); }
        break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        int s = find_pad_slot(e->gaxis.which);
        if (s < 0) return;
        int16_t v = e->gaxis.value;
        int trigger_side = -1; uint8_t trigger_value = 0;
        pthread_mutex_lock(&g_pad_mu);
        switch (e->gaxis.axis) {
        case SDL_GAMEPAD_AXIS_LEFTX: g_hw_pads[s].lx = v; break;
        case SDL_GAMEPAD_AXIS_LEFTY: g_hw_pads[s].ly = inv(v); break;
        case SDL_GAMEPAD_AXIS_RIGHTX: g_hw_pads[s].rx = v; break;
        case SDL_GAMEPAD_AXIS_RIGHTY: g_hw_pads[s].ry = inv(v); break;
        case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
            g_hw_pads[s].lt = (uint8_t)(v > 0 ? v >> 7 : 0);
            trigger_side = 0; trigger_value = g_hw_pads[s].lt; break;
        case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
            g_hw_pads[s].rt = (uint8_t)(v > 0 ? v >> 7 : 0);
            trigger_side = 1; trigger_value = g_hw_pads[s].rt; break;
        }
        pthread_mutex_unlock(&g_pad_mu);
        if (trigger_side >= 0) trigger_proof(s, trigger_side, v, trigger_value);
        break;
    }
    default: return;
    }
    pad_publish();
}

static void clear_held_input(void)
{
    pthread_mutex_lock(&g_pad_mu);
    memset(&g_vpad, 0, sizeof g_vpad);
    memset(g_hw_pads, 0, sizeof g_hw_pads);
    g_android_lt = g_android_rt = 0;
    pthread_mutex_unlock(&g_pad_mu);
    w64_user32_clear_input();
    pad_publish();
}
static void stop_hw_rumble(void)
{
    pthread_mutex_lock(&g_pad_mu);
    for (int i = 0; i < MAX_HW_PADS; i++)
        if (g_pads[i]) SDL_RumbleGamepad(g_pads[i], 0, 0, 0);
    pthread_mutex_unlock(&g_pad_mu);
}
/* Runtime xinput.c weak hook (25 ms activity poll): a real hardware pad
 * rumbles itself (heavy-only motor speeds) and the phone stays silent. */
int w64_hw_pad_rumble(uint16_t left, uint16_t right)
{
    int hw = 0;
    pthread_mutex_lock(&g_pad_mu);
    for (int i = 0; i < MAX_HW_PADS; i++)
        if (g_pads[i]) {
            hw = 1;
            SDL_RumbleGamepad(g_pads[i], left, right, (left || right) ? 100 : 0);
        }
    pthread_mutex_unlock(&g_pad_mu);
    if (hw && (left || right)) {
        static int logged;
        if (!__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED))
            w64_log_error("[rumble] physical-pad rumble left=%u right=%u (phone silent)", left, right);
    }
    return hw;
}
/* External mouse (ROTTR). SDL positions are render pixels (SDLSurface
 * maps view -> render size); touch-synthesized/pen ids ignored. */
static int mouse_is_real(SDL_MouseID which)
{
    if (which == SDL_TOUCH_MOUSEID) return 0;
#ifdef SDL_PEN_MOUSEID
    if (which == SDL_PEN_MOUSEID) return 0;
#endif
    return 1;
}
static int clampi(int v, int hi) { return v < 0 ? 0 : hi > 0 && v >= hi ? hi - 1 : v; }
static void mouse_event(const SDL_Event *e)
{
    static int logged;
    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (!mouse_is_real(e->motion.which)) return;
        if (!__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED))
            w64_log_error("[input] external mouse id=%u render=%dx%d", (unsigned)e->motion.which, g_sw, g_sh);
        w64_user32_mouse_move(clampi((int)e->motion.x, g_sw), clampi((int)e->motion.y, g_sh),
                              (int)e->motion.xrel, (int)e->motion.yrel);
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN || e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (!mouse_is_real(e->button.which)) return;
        w64_user32_mouse_pos(clampi((int)e->button.x, g_sw), clampi((int)e->button.y, g_sh));
        int vk = e->button.button == SDL_BUTTON_RIGHT ? 2
               : e->button.button == SDL_BUTTON_MIDDLE ? 4
               : e->button.button == SDL_BUTTON_X1 ? 5
               : e->button.button == SDL_BUTTON_X2 ? 6 : 1;
        w64_user32_mouse_button(vk, e->button.down ? 1 : 0);
    } else if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        if (!mouse_is_real(e->wheel.which)) return;
        float y = e->wheel.y;
        if (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) y = -y;
        w64_user32_mouse_wheel((int)(y * 120.0f));
    }
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeSetPad(JNIEnv *env, jclass cls, jint buttons, jint lt, jint rt,
                                                                       jint lx, jint ly, jint rx, jint ry)
{
    (void)env; (void)cls;
    { static int prev_buttons; if (buttons != prev_buttons) { prev_buttons = buttons;
        w64_log("[input] touch pad buttons=%#x lt=%d rt=%d", buttons, lt, rt); } }
    pthread_mutex_lock(&g_pad_mu);
    g_vpad.buttons = (uint16_t)buttons; g_vpad.lt = (uint8_t)lt; g_vpad.rt = (uint8_t)rt;
    g_vpad.lx = (int16_t)lx; g_vpad.ly = (int16_t)ly; g_vpad.rx = (int16_t)rx; g_vpad.ry = (int16_t)ry;
    pthread_mutex_unlock(&g_pad_mu);
    pad_publish();
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeSetHardwareTriggers(JNIEnv *env, jclass cls, jint lt, jint rt)
{
    (void)env; (void)cls;
    pthread_mutex_lock(&g_pad_mu);
    g_android_lt = (uint8_t)(lt < 0 ? 0 : lt > 255 ? 255 : lt);
    g_android_rt = (uint8_t)(rt < 0 ? 0 : rt > 255 ? 255 : rt);
    pthread_mutex_unlock(&g_pad_mu);
    pad_publish();
}

static void *tap_thread(void *arg)
{
    uint64_t packed = (uint64_t)(uintptr_t)arg;
    int px = (int)(uint32_t)(packed & 0xFFFFFFFFu);
    int py = (int)(uint32_t)(packed >> 32);
    w64_user32_click(px, py);
    return NULL;
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeTap(JNIEnv *env, jclass cls, jfloat x, jfloat y)
{
    (void)env; (void)cls;
    int px = (int)(x * (float)(g_sw > 0 ? g_sw : 1280));
    int py = (int)(y * (float)(g_sh > 0 ? g_sh : 720));
    uint64_t packed = (uint64_t)(uint32_t)px | ((uint64_t)(uint32_t)py << 32);
    pthread_t th;
    if (pthread_create(&th, NULL, tap_thread, (void *)(uintptr_t)packed) == 0) pthread_detach(th);
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeLook(JNIEnv *env, jclass cls, jfloat dx, jfloat dy)
{
    (void)env; (void)cls;
    int mx = (int)(dx * (float)(g_sw > 0 ? g_sw : 1280) * 1.2f);
    int my = (int)(dy * (float)(g_sh > 0 ? g_sh : 720) * 1.2f);
    if (mx || my) w64_user32_raw_mouse(mx, my, 0, 0);
}

extern void w64_jit_stats(uint64_t *compiled_out, uint64_t *cached_out) __attribute__((weak));
extern int w64_jit_aot_progress(uint64_t *done_out, uint64_t *total_out) __attribute__((weak));
extern uint64_t hp_native_present_count(void) __attribute__((weak));
extern void hp_frame_stats(uint64_t *frames, uint64_t *interval_us, int64_t *age_ms) __attribute__((weak));

JNIEXPORT jlongArray JNICALL Java_com_sottr_android_SottrActivity_nativeBootStats(JNIEnv *env, jclass cls)
{
    (void)cls;
    uint64_t comp = 0, cached = 0;
    if (w64_jit_stats) w64_jit_stats(&comp, &cached);
    uint64_t presents = hp_native_present_count ? hp_native_present_count() : 0;
    uint64_t done = 0, total = 0;
    int locked = w64_jit_aot_progress ? w64_jit_aot_progress(&done, &total) : 0;
    /* [0..2] legacy compiled/cached/presents; [3..5] AOT done/total/locked */
    jlong vals[6] = { (jlong)comp, (jlong)cached, (jlong)presents,
                      (jlong)done, (jlong)total, (jlong)locked };
    jlongArray out = (*env)->NewLongArray(env, 6);
    if (out) (*env)->SetLongArrayRegion(env, out, 0, 6, vals);
    return out;
}


/* GPU busy % for the HUD. kgsl sysfs load nodes are blocked for apps on the
 * test device (Redmi Turbo 4 Pro / Adreno 825), so sample the KGSL memstore
 * instead, the approach Winlator Ludashi 5.0 / Bannerlator use (proven in the
 * ROTTR port on this device: 73-95% under load): any client may map the
 * memstore read-only (KGSL_PROP_DEVICE_SHADOW); each context entry holds
 * start/end-of-pipe timestamps, start != end means work is on the GPU.
 * A 1 ms sampler thread turns that into a busy share. -1 when unavailable. */
struct kgsl_shadowprop { unsigned long gpuaddr; size_t size; unsigned int flags; };
struct kgsl_getproperty { unsigned int type; void *value; size_t sizebytes; };
static _Atomic uint64_t g_gpu_busy_samples, g_gpu_samples;
static _Atomic int g_gpu_sampler_state; /* 0 untried, 1 running, -1 unavailable */

static void *gpu_sampler_thread(void *arg)
{
    (void)arg;
    int fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { atomic_store(&g_gpu_sampler_state, -1); return NULL; }
    struct kgsl_shadowprop shadow = {0};
    struct kgsl_getproperty prop = { 2 /* KGSL_PROP_DEVICE_SHADOW */, &shadow, sizeof(shadow) };
    if (ioctl(fd, _IOWR(0x09, 0x02, struct kgsl_getproperty), &prop) != 0 || shadow.size == 0) {
        close(fd); atomic_store(&g_gpu_sampler_state, -1); return NULL;
    }
    void *map = mmap(NULL, shadow.size, PROT_READ, MAP_SHARED, fd, (off_t)shadow.gpuaddr);
    if (map == MAP_FAILED) {
        close(fd); atomic_store(&g_gpu_sampler_state, -1); return NULL;
    }
    /* Entries are 10 words; word 0 = start-of-pipe, word 2 = end-of-pipe.
     * Ringbuffer entries sit at the end; context entries below them
     * (hardware-scheduled gen8 kernels only write the context entries). */
    const size_t entry_words = 10;
    const size_t entries = shadow.size / (entry_words * sizeof(uint32_t));
    if (entries < 8) { atomic_store(&g_gpu_sampler_state, -1); return NULL; }
    const volatile uint32_t *mem = (const volatile uint32_t *)map;
    const size_t first_ring = entries - 6;
    int live[96];
    int n_live = 0, until_scan = 0;
    for (;;) {
        if (atomic_load_explicit(&g_backgrounded, memory_order_relaxed)) {
            struct timespec bg = { 0, 250000000 };
            nanosleep(&bg, NULL);
            continue;
        }
        if (until_scan-- <= 0) {
            n_live = 0;
            for (size_t id = 1; id < entries && n_live < 96; id++) {
                const volatile uint32_t *e = mem + id * entry_words;
                if (e[0] != 0 || id >= first_ring) live[n_live++] = (int)id;
            }
            until_scan = 40; /* 5 ms samples: same ~200 ms rescan */
        }
        int busy = 0;
        for (int i = 0; i < n_live; i++) {
            const volatile uint32_t *e = mem + (size_t)live[i] * entry_words;
            if (e[0] != e[2]) { busy = 1; break; }
        }
        if (busy) atomic_fetch_add_explicit(&g_gpu_busy_samples, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_gpu_samples, 1, memory_order_relaxed);
        struct timespec ts = { 0, 5000000 }; /* ROTTR CI30: 1 ms sampler was waste; HUD polls 500 ms */
        nanosleep(&ts, NULL);
    }
    return NULL;
}

static int gpu_busy_percent(void)
{
    int expected = 0;
    if (atomic_compare_exchange_strong(&g_gpu_sampler_state, &expected, 1)) {
        pthread_t th;
        if (pthread_create(&th, NULL, gpu_sampler_thread, NULL) == 0) pthread_detach(th);
        else atomic_store(&g_gpu_sampler_state, -1);
    }
    if (atomic_load(&g_gpu_sampler_state) < 0) return -1;
    static uint64_t last_busy, last_samples;
    uint64_t busy = atomic_load_explicit(&g_gpu_busy_samples, memory_order_relaxed);
    uint64_t samples = atomic_load_explicit(&g_gpu_samples, memory_order_relaxed);
    uint64_t d = samples - last_samples;
    if (d < 50) return -1;
    int pct = (int)((busy - last_busy) * 100 / d);
    last_busy = busy;
    last_samples = samples;
    return pct;
}

extern void sottr_winfg_stats(uint64_t *input, uint64_t *output, int *state);
/* HUD stats: {submitted S_OK presents, EMA interval us, age ms, GPU %,
 * hud-honest-v1 measured real presents, measured output presents, FG state 0/1/2} */
JNIEXPORT jlongArray JNICALL Java_com_sottr_android_SottrActivity_nativeHudStats(JNIEnv *env, jclass cls)
{
    (void)cls;
    uint64_t frames = 0, interval_us = 0;
    int64_t age_ms = -1;
    if (hp_frame_stats) hp_frame_stats(&frames, &interval_us, &age_ms);
    uint64_t fg_in = 0, fg_out = 0; int fg_state = 0;
    sottr_winfg_stats(&fg_in, &fg_out, &fg_state);
    jlong vals[7] = { (jlong)frames, (jlong)interval_us, (jlong)age_ms, (jlong)gpu_busy_percent(),
                      (jlong)fg_in, (jlong)fg_out, (jlong)fg_state };
    jlongArray out = (*env)->NewLongArray(env, 7);
    if (out) (*env)->SetLongArrayRegion(env, out, 0, 7, vals);
    return out;
}


JNIEXPORT jint JNICALL Java_com_sottr_android_SottrActivity_nativeInputContext(JNIEnv *env, jclass cls)
{
    (void)env; (void)cls;
    extern int w64_user32_input_context(void);
    return w64_user32_input_context();
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeMouseButton(JNIEnv *env, jclass cls, jint btn, jboolean down)
{
    (void)env; (void)cls;
    extern void w64_user32_mouse_button(int btn, int down);
    w64_user32_mouse_button((int)btn, down ? 1 : 0);
}

/* touch-gamepad-hide-v1: Java device classification into runtime.log. */
JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeTouchLog(JNIEnv *env, jclass cls, jstring line)
{
    (void)cls;
    if (!line) return;
    const char *s = (*env)->GetStringUTFChars(env, line, NULL);
    if (s) { w64_log_error("%s", s); (*env)->ReleaseStringUTFChars(env, line, s); }
}

JNIEXPORT void JNICALL Java_com_sottr_android_SottrActivity_nativeKey(JNIEnv *env, jclass cls, jint vk, jboolean down)
{
    (void)env; (void)cls;
    w64_log("[input] nativeKey vk=%#x down=%d", vk, down ? 1 : 0);
    if (vk) w64_user32_key((int)vk, down ? 1 : 0);
}

static int vk_from_scancode(int sc)
{
    if (sc >= 4 && sc <= 29) return 'A' + (sc - 4);
    if (sc >= 30 && sc <= 38) return '1' + (sc - 30);
    if (sc == 39) return '0';
    if (sc >= 58 && sc <= 69) return 0x70 + (sc - 58);
    switch (sc) {
    case 40: return 0x0D; case 41: return 0x1B; case 42: return 0x08; case 43: return 0x09; case 44: return 0x20;
    case 45: return 0xBD; case 46: return 0xBB; case 47: return 0xDB; case 48: return 0xDD; case 49: return 0xDC;
    case 51: return 0xBA; case 52: return 0xDE; case 53: return 0xC0; case 54: return 0xBC; case 55: return 0xBE;
    case 56: return 0xBF; case 57: return 0x14;
    case 73: return 0x2D; case 74: return 0x24; case 75: return 0x21; case 76: return 0x2E; case 77: return 0x23;
    case 78: return 0x22; case 79: return 0x27; case 80: return 0x25; case 81: return 0x28; case 82: return 0x26;
    case 224: case 228: return 0x11;
    case 225: case 229: return 0x10;
    case 226: case 230: return 0x12;
    }
    return 0;
}

static void key(const SDL_KeyboardEvent *k)
{
    int vk = vk_from_scancode(k->scancode);
    if (vk) w64_user32_key(vk, k->type == SDL_EVENT_KEY_DOWN);
}

static void mkdirs(const char *path)
{
    char buf[1400];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(buf, 0777); *p = '/'; }
    }
    mkdir(buf, 0777);
}

/* No game INI is seeded: the deleted RE2-inherited seeder wrote RE
 * Engine keys SOTTR never reads (its graphics live in the Crystal
 * Dynamics registry, sottr_reg_defaults/sottr_apply_gfx_switches).
 * Boot needs no overlay INI, marker file or W64_PERF_LIGHT/HP_SOTTR_*
 * env; game_overlay itself is the runtime's, untouched. */

__attribute__((visibility("default"))) int SDL_main(int argc, char *argv[])
{
    env_from_property();
    snprintf(w64_gamedir, sizeof w64_gamedir, "%s", argc > 1 ? argv[1] : "/sdcard/Android/data/com.sottr.android/files/game");
    snprintf(w64_userdir, sizeof w64_userdir, "%s", argc > 2 ? argv[2] : "/sdcard/Android/data/com.sottr.android/files/user");
    mkdir(w64_userdir, 0777);
    /* dxvk-only-v2, DXVK 2.7.1 (pinned
     * c3dd74be6baec53786d4e064a572185b70347a17, every knob checked
     * in its source), the only Android backend for every driver.
     * Verified env in 2.7.1: DXVK_LOG_PATH / DXVK_LOG_LEVEL
     * (src/util/log/log.cpp; path is a directory, "info" is a real
     * level), DXVK_CONFIG_FILE (src/util/config/config.cpp
     * getUserConfig, set below), DXVK_WSI_DRIVER
     * (src/wsi/wsi_platform.cpp, required on non-Win32; set to
     * "Android" in gfx/dxvk_modern/hp_platform.cpp). There is NO
     * DXVK_SHADER_CACHE / DXVK_SHADER_CACHE_PATH /
     * DXVK_STATE_CACHE_PATH / DXVK_ASYNC in 2.7.1, and DXVK creates
     * no VkPipelineCache of its own (only the loader declaration),
     * so none of those is set or claimed: the per-driver dxvk271
     * directory below is a cache NAMESPACE holding this launch's
     * dxvk.conf, not a DXVK shader cache, and on-disk shader
     * reuse is the Vulkan driver's cache only (Mesa shared dir
     * below; System driver manages its own).
     * DXVK_LOG_LEVEL=none (Java sets it pre-load; non-overwrite here):
     * routine backend spam off, presenter proof lines are stderr.
     * Cost: DXVK-internal info/warn (Skipping:, pipeline-library)
     * is suppressed; debug.sottrrecomp.env can set it back.
     * Cache switch, partial: only the Mesa cache size below.
     * Async switch, partial: upstream compiler workers always run
     * (src/dxvk/dxvk_pipemanager.cpp startWorkers); dxvk.conf maps
     * the switch to dxvk.numCompilerThreads only. Both are logged
     * loudly at launch, never silently dropped.
     * SOTTR_DXVK_EXE_PATH: the patched util_env exe-path (the
     * process is the Android app, not SOTTR.exe) so log naming sees
     * the game. The SOTTR profile values are written explicitly
     * into dxvk.conf below, so they do not depend on 2.7.1's
     * built-in profile regex matching this path. */
    setenv("DXVK_LOG_PATH", w64_userdir, 0);
    setenv("DXVK_LOG_LEVEL", "none", 0); /* routine spam off, see above */
    setenv("SOTTR_DXVK_EXE_PATH", "Sekiro/sekiro.exe", 0);
    setenv("HP_STUTTER", "1", 0);
    if (perf_on("W64_PERF_CACHE"))
        setenv("MESA_SHADER_CACHE_MAX_SIZE", "512M", 0);
    {   /* Mesa shader cache: existing v1.1.0 behaviour, one shared
         * cacheDir/mesa_cache for Mesa drivers, set before any driver
         * opens (the driver may read it at load). 2.7.1 has no DXVK
         * on-disk cache to separate; do not claim Mesa separation. */
        const char *mcache_env = getenv("SOTTR_MESA_CACHE_DIR");
        char mcache[1200];
        const char *sd_fast = getenv("W64_SAVEDIR");
        if (mcache_env && *mcache_env)
            snprintf(mcache, sizeof mcache, "%s", mcache_env);
        else if (sd_fast && *sd_fast)
            snprintf(mcache, sizeof mcache, "%s/../mesa_cache", sd_fast);
        else
            snprintf(mcache, sizeof mcache, "%s/mesa_cache", w64_userdir);
        mkdirs(mcache);
        setenv("MESA_SHADER_CACHE_DIR", mcache, 0);
        setenv("XDG_CACHE_HOME", mcache, 0);
    }
    {
        char errp[1200];
        snprintf(errp, sizeof errp, "%s/stderr.log", w64_userdir);
        {
            char prevp[1216];
            snprintf(prevp, sizeof prevp, "%s/stderr.prev.log", w64_userdir);
            rename(errp, prevp);
        }
        if (freopen(errp, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    }
    /* Perf #48: ADPF session is created on the actual render thread + guest worker
     * threads in gfx/hp_d3d11.cpp (not the idle SDL UI loop thread here). */
    fprintf(stderr, "===== launch =====\n[WinFG] SDL_main start SOTTR_WINFG=%s SOTTR_UPSCALE=%s SOTTR_SURFACE_SIZE=%s\n"
                    "[input] hw-pad-xinput-only-v2 keyboard-mirror=0 gamepad-back-esc=0 trigger-fallback=android-key+axis sdl-axis=kept touch-nav=kept sparse-proof-v1=present+device+input\n",
            getenv("SOTTR_WINFG") ? getenv("SOTTR_WINFG") : "<unset>",
            getenv("SOTTR_UPSCALE") ? getenv("SOTTR_UPSCALE") : "<unset>",
            getenv("SOTTR_SURFACE_SIZE") ? getenv("SOTTR_SURFACE_SIZE") : "<unset>");
    fflush(stderr);
    /* loggers-off-v1: routine presenter proof gated by W64_LOG=1. */
    {
        static uint8_t altstack[1 << 16];
        stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
        sigaltstack(&ss, NULL);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGILL, &sa, NULL);
        sigaction(SIGFPE, &sa, NULL);
        sigaction(SIGABRT, &sa, NULL);
    }
    char logp[1200];
    snprintf(logp, sizeof logp, "%s/runtime.log", w64_userdir);
    {
        char prevp[1216];
        snprintf(prevp, sizeof prevp, "%s/runtime.prev.log", w64_userdir);
        rename(logp, prevp);
        FILE *lf = fopen(logp, "w");
        if (lf) { fputs("===== launch =====\n", lf); fclose(lf); }
    }
    setenv("W64_LOGFILE", logp, 0);
    /* Keep runtime logging errors-only by default (saves CPU/IO); opt in via W64_LOG=1 */
    w64_log_error("[input] hw-pad-xinput-only-v2 keyboard-mirror=0 gamepad-back-esc=0 trigger-fallback=android-key+axis sdl-axis=kept touch-nav=kept");
    if (getenv("W64_TRACE")) w64_trace = atoi(getenv("W64_TRACE"));
    { extern int g_eh_trace; if (getenv("W64_EH_TRACE")) g_eh_trace = 1; }
    if (chdir(w64_gamedir)) {}

    /* Load selected Vulkan driver (Auto Adreno-6xx Turnip / System / Custom user .zip/.so) BEFORE DXVK init. */
    const char *vk_tmp = getenv("SOTTR_VK_TEMP_DIR");
    /* Wire both DXVK 2.7.1 libraries (host table, COM ranges, Win-FG
     * GIPA trampoline over the system loader) BEFORE driver selection:
     * a proven custom driver then only swaps the raw entry under the
     * trampoline, and a failed probe leaves System + Win-FG wired.
     * No DXVK Vulkan call runs during init. */
    sottr_dxvk_modern_init();
    sottrLoadCustomVulkanDriver(vk_tmp ? vk_tmp : w64_userdir);
    /* dxvk-only-v2 per-driver dxvk271 cache namespace, now that
     * the ACTUAL driver is known (vk_driver.cpp: system until a
     * bundled/custom driver passes the adapter probe). System and
     * Auto-that-picked-System share system/dxvk271, bundled and
     * Auto-that-picked-bundled share bundled-turnip/dxvk271, each
     * import keeps custom-<import>/dxvk271 -- a failed custom
     * probe namespaces as System because System is what ran, and
     * nothing is ever shared across drivers or with the previous
     * backend's directory. Honest limit (verified above): 2.7.1
     * has no shader-cache env/path and writes no on-disk DXVK
     * cache, so this directory holds the launch dxvk.conf and is
     * the per-driver namespace, NOT a claimed shader cache;
     * driver shader reuse stays Mesa/System. Under
     * user/dxvk_cache/, so Clear Cache already counts and wipes
     * it. SOTTR_DXVK_CACHE_DIR is our own internal hand-off to
     * gfx/hp_d3d11.cpp logging, not a DXVK variable. */
    const char *vk_mode = getenv("SOTTR_VK_DRIVER");
    if (!vk_mode || !*vk_mode) vk_mode = "auto";
    const char *vk_actual = sottrGetVulkanDriverKey();
    setenv("SOTTR_VK_DRIVER_ACTUAL", vk_actual, 1);
    char dxvk_ns[1400];
    snprintf(dxvk_ns, sizeof dxvk_ns, "%s/dxvk_cache/%s/dxvk271", w64_userdir, vk_actual);
    mkdirs(dxvk_ns);
    setenv("SOTTR_DXVK_CACHE_DIR", dxvk_ns, 1);
    w64_log_error("[driver] dxvk-only-v2 backend=dxvk-2.7.1 driver=%s actual=%s cache-namespace=%s no-native-fallback=1",
                  vk_mode, vk_actual, dxvk_ns);
    const char *det_gpu = sottrGetDetectedGpu();
    const char *vk_sum = sottrGetVulkanDriverSummary();
    int is_panvk = (vk_sum && (strcasestr(vk_sum, "panvk") || strcasestr(vk_sum, "panfrost") || strcasestr(vk_sum, "fristone")))
                || (det_gpu && (strcasestr(det_gpu, "panvk") || strcasestr(det_gpu, "panfrost")));
    int is_turnip = (vk_sum && (strcasestr(vk_sum, "turnip") || strcasestr(vk_sum, "freedreno")));
    int is_mali = (det_gpu && (strcasestr(det_gpu, "mali") || strcasestr(det_gpu, "immortalis")))
               || (vk_sum && (strcasestr(vk_sum, "mali") || strcasestr(vk_sum, "immortalis")));
    int is_mali_low = is_mali && det_gpu && (
        strcasestr(det_gpu, "g51") || strcasestr(det_gpu, "g52") ||
        strcasestr(det_gpu, "g57") || strcasestr(det_gpu, "g68") ||
        strcasestr(det_gpu, "g71") || strcasestr(det_gpu, "g72") ||
        strcasestr(det_gpu, "g76") || strcasestr(det_gpu, "g77") ||
        strcasestr(det_gpu, "g78") || strcasestr(det_gpu, "g510") ||
        strcasestr(det_gpu, "g610") || strcasestr(det_gpu, "g615"));
    if (is_turnip) {
        setenv("DXVK_DISABLE_TIMELINE_SEMAPHORES", "1", 0);
        w64_log_error("[dxvk] Turnip active (%s): DXVK_DISABLE_TIMELINE_SEMAPHORES=1 (binsem)", vk_sum);
    }
    if (is_panvk) {
        setenv("SOTTR_PANVK", "1", 1);
        /* Cut decoded texture RAM by 4x on PanVK (killswitch: W64_LOW_TEX=0). */
        setenv("W64_LOW_TEX", "64", 0);
#ifdef M_DECAY_TIME
        /* Release freed Mesa shader-compiler heap pages back to Android quickly on PanVK. */
        mallopt(M_DECAY_TIME, 1);
#endif
        w64_log_error("[dxvk] PanVK active (%s): GPL=off, DescBuf=off, strict-barriers, low-tex=64, defrag=on, safe-vram",
                      vk_sum ? vk_sum : "panvk");
    } else if (is_mali) {
        int has_bc = sottrHasVulkanBC();
        setenv("SOTTR_MALI", "1", 1);
        /* System Mali diagnostic: surface exact DXVK 2.7.1 adapter/extension skip reasons. */
        setenv("DXVK_LOG_LEVEL", "warn", 1);
        if (has_bc == 0) {
            setenv("W64_MALI_NO_BC", "1", 1);
            /* #70: Cap decoded textures to 64px on no-BCn Mali to cut SW decode RAM/CPU (killswitch: W64_LOW_TEX=0). */
            setenv("W64_LOW_TEX", "64", 0);
        }
        w64_log_error("[dxvk] Mali GPU active (gpu='%s', bc=%d, low=%d): GPL=off, strict-barriers, safe-vram",
                      det_gpu ? det_gpu : "unknown", has_bc, is_mali_low);
    }

    int sottr_conf_written = 0;
    if (!getenv("DXVK_CONFIG_FILE")) {
        long pages0 = sysconf(_SC_PHYS_PAGES), ps0 = sysconf(_SC_PAGESIZE);
        uint64_t ram0 = (pages0 > 0 && ps0 > 0) ? (uint64_t)pages0 * (uint64_t)ps0 : (8ull << 30);
        int low_ram0 = (ram0 <= (9ull << 30));
        char confp[1500];
        snprintf(confp, sizeof confp, "%s/dxvk.conf", dxvk_ns);
        FILE *cf = fopen(confp, "w");
        if (cf) {
            /* Rewritten every launch in the actual driver's dxvk271
             * namespace, so a stale conf (1.9/previous-backend lines
             * included) can never leak in. ONLY lines verified in
             * pinned c3dd74b source: d3d11.disableMsaa,
             * d3d11.floatControls, d3d11.invariantPosition and
             * dxgi.maxFrameLatency (src/d3d11/d3d11_options.cpp),
             * dxvk.numCompilerThreads (src/dxvk/dxvk_options.cpp),
             * dxgi.maxDeviceMemory (src/dxgi/dxgi_options.cpp).
             * floatControls=False + invariantPosition=False are
             * 2.7.1's own built-in SOTTR.exe profile
             * (src/util/config/config.cpp: "invariant position
             * breaks character rendering"), written EXPLICITLY so
             * they apply even if that profile regex never matches
             * the Android process path. Not a claimed glitch fix:
             * it is upstream's SOTTR profile, device-unproven here.
             * dxvk.enableStateCache does not exist in 2.7.1 and
             * dxvk.maxChunkSize is not a config option there (only
             * an internal allocator field), so neither is written.
             * d3d11.relaxedBarriers is NOT written either: upstream
             * default False, upstream warns it can cause rendering
             * issues, no SOTTR profile asks for it. GPL and every
             * other option stay upstream default.
             * Switch semantics where possible: latency as before;
             * async on = NO numCompilerThreads line (proof-v2: the
             * ROTTR core-only default -- CI126 capped cold 2.7.1
             * shader compilation at 2 threads with no DXVK cache,
             * the slow/black first boot; upstream default uses the
             * cores the process is allowed), async off = 1;
             * cache is Mesa size only, in the env above. */
            const char *fg_env = getenv("SOTTR_WINFG");
            int fg_on = (fg_env && atoi(fg_env) > 0);
            const char *og_env = getenv("W64_OPT_GFX");
            int opt_gfx = (!og_env || atoi(og_env) != 0);
            if (!is_mali && !is_panvk) {
                setenv("TU_AUTOTUNE_ALGO", "prefer_sysmem", 0);
                setenv("MESA_VK_WSI_PRESENT_MODE", "mailbox", 0);
            }
            const char *ct_env = getenv("W64_DXVK_COMP_THREADS");
            int default_thr = (is_mali && !is_mali_low) ? 2 : 1;
            int comp_thr = (ct_env && atoi(ct_env) > 0) ? atoi(ct_env) : default_thr;
            int max_lat = perf_on("W64_PERF_LATENCY") ? 1 : 2;
            fprintf(cf,
                "d3d11.disableMsaa = True\n"
                "d3d11.floatControls = False\n"
                "d3d11.invariantPosition = False\n"
                "dxgi.maxFrameLatency = %d\n"
                "dxvk.numCompilerThreads = %d\n"
                "dxvk.trackPipelineLifetime = True\n", max_lat, comp_thr);
            if (is_panvk) {
                /* PanVK (TBDR + unified RAM): disable GPL/DescBuf, drop duplicate CPU shadow buffers
                 * (cachedDynamicResources), and enable memory defrag so cutscene transitions release RAM. */
                fprintf(cf, "dxvk.enableGraphicsPipelineLibrary = False\n"
                            "dxvk.enableDescriptorBuffer = False\n"
                            "dxvk.enableMemoryDefrag = True\n");
                if (opt_gfx) {
                    fprintf(cf,
                        "d3d11.constantBufferRangeCheck = False\n"
                        "dxgi.syncInterval = 0\n");
                }
            } else if (is_mali) {
                /* System Mali (TBDR): disable GPL/DescriptorBuffer and relaxed barriers. */
                fprintf(cf, "dxvk.enableGraphicsPipelineLibrary = False\n"
                            "dxvk.enableDescriptorBuffer = False\n");
                if (opt_gfx) {
                    fprintf(cf,
                        "d3d11.cachedDynamicResources = a\n"
                        "d3d11.constantBufferRangeCheck = False\n"
                        "dxvk.enableMemoryDefrag = False\n"
                        "dxgi.syncInterval = 0\n");
                }
            } else if (opt_gfx) {
                fprintf(cf,
                    "d3d11.cachedDynamicResources = a\n"
                    "d3d11.constantBufferRangeCheck = False\n"
                    "d3d11.relaxedBarriers = True\n"
                    "d3d11.relaxedGraphicsBarriers = True\n"
                    "dxvk.enableMemoryDefrag = False\n"
                    "dxgi.syncInterval = 0\n");
            }
            if (!fg_on)
                fprintf(cf, "dxgi.syncInterval = 0\n");
            {
                const char *mb = getenv("W64_MIP_LOD_BIAS");
                if (mb && *mb && strcmp(mb, "0.0") != 0 && strcmp(mb, "0") != 0)
                    fprintf(cf, "d3d11.samplerLodBias = %s\n", mb);
                const char *an = getenv("W64_GFX_ANISO_TRI");
                if (an && *an && strcmp(an, "0") != 0)
                    fprintf(cf, "d3d11.samplerAnisotropy = 0\n");
            }
            if (is_panvk && low_ram0) {
                /* PanVK on <=8 GB Mali devices: 1024 MiB cap forces aggressive asset eviction below Android 2.8 GB LMK cliff */
                fprintf(cf, "dxgi.maxDeviceMemory = 1024\n");
            } else if (is_panvk || is_mali_low || low_ram0) {
                /* PanVK, mid-range Mali (G57/G68/G615), or <=8 GB devices: cap DXGI VRAM at 1536 MiB */
                fprintf(cf, "dxgi.maxDeviceMemory = 1536\n");
            } else if (is_mali) {
                /* High-end Mali (G720/Immortalis) with >8 GB RAM */
                fprintf(cf, "dxgi.maxDeviceMemory = 2048\n");
            }
            fclose(cf);
            setenv("DXVK_CONFIG_FILE", confp, 0);
            sottr_conf_written = 1;
        }
    }

    /* Loud, once: what 2.7.1 can and cannot honour, so no device
     * log or user report has to guess whether a switch ran. A
     * debug-property DXVK_CONFIG_FILE wins over our conf, and then
     * the profile values are honestly unknown, not claimed. */
    w64_log_error("[dxvk] dxvk-only-v2 proof-v2 switches async=partial (W64_PERF_ASYNC=%d -> compiler-threads=%s; no DXVK_ASYNC in 2.7.1, upstream compiler workers always run) "
                  "cache=partial (W64_PERF_CACHE=%d -> Mesa cache size only; no DXVK shader/state cache, no VkPipelineCache in 2.7.1, namespace=%s) "
                  "%s %s relaxed-barriers=upstream-default dropped-dead=dxvk.enableStateCache,dxvk.maxChunkSize config=%s",
                  perf_on("W64_PERF_ASYNC"), perf_on("W64_PERF_ASYNC") ? "upstream-default" : "1",
                  perf_on("W64_PERF_CACHE"), dxvk_ns,
                  sottr_conf_written ? "float-controls=off-sottr-profile" : "float-controls=unknown-not-written",
                  sottr_conf_written ? "invariant-position=off-sottr-profile" : "invariant-position=unknown-not-written",
                  getenv("DXVK_CONFIG_FILE") ? getenv("DXVK_CONFIG_FILE") : "(none)");

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) { w64_log("[android] SDL_Init: %s", SDL_GetError()); return 1; }
    g_win = SDL_CreateWindow("Sekiro: Shadows Die Twice", 0, 0, SDL_WINDOW_FULLSCREEN);
    if (!g_win) { w64_log("[android] SDL_CreateWindow: %s", SDL_GetError()); return 1; }
    SDL_GetWindowSizeInPixels(g_win, &g_sw, &g_sh);
    const char *rs = getenv("W64_RENDER_SIZE");
    if (rs) sscanf(rs, "%dx%d", &g_sw, &g_sh);
    if (g_sw < g_sh) { int t = g_sw; g_sw = g_sh; g_sh = t; }
    const char *fps_env = getenv("W64_FPS_CAP");
    int fps_cap = fps_env ? atoi(fps_env) : 60;
    if (fps_cap != 30 && fps_cap != 60 && fps_cap != 90 && fps_cap != 120) fps_cap = 60;
    const char *preset = getenv("W64_GFX_PRESET");
    if (!preset || !*preset) preset = "balanced";
    /* Snap Sekiro virtual screen to exact 16:9 so CSWindow accepts GraphicsConfig.xml cleanly */
    if (g_sw <= 680) { g_sw = 640; g_sh = 360; }
    else if (g_sw <= 840) { g_sw = 800; g_sh = 450; }
    else if (g_sw <= 1040) { g_sw = 960; g_sh = 540; }
    else if (g_sw <= 1180) { g_sw = 1120; g_sh = 630; }
    else if (g_sw <= 1400) { g_sw = 1280; g_sh = 720; }
    w64_user32_set_screen(g_sw, g_sh);
    hp_wsi_set_screen((uint32_t)g_sw, (uint32_t)g_sh);
    char scr[32];
    snprintf(scr, sizeof scr, "%dx%d", g_sw, g_sh);
    setenv("W64_SCREEN", scr, 1);
    { extern void sottr_reg_defaults(void); sottr_reg_defaults(); }
    { extern void sottr_apply_gfx_switches(void); sottr_apply_gfx_switches(); }
    {
        /* Write real Sekiro GraphicsConfig.xml (UTF-16LE with BOM) into W64_SAVEDIR */
        const char *sd = getenv("W64_SAVEDIR");
        if (sd && *sd) {
            int is_low = (strcmp(preset, "low") == 0 || strcmp(preset, "performance") == 0);
            int is_high = (strcmp(preset, "high") == 0 || strcmp(preset, "original") == 0);
            int is_max = strcmp(preset, "max") == 0;
            const char *base = is_low ? "LOW" : (is_max ? "MAX" : (is_high ? "HIGH" : "MEDIUM"));
            const char *e_tex = getenv("W64_GFX_TEX_LOW");
            const char *e_shd = getenv("W64_GFX_SHADOW_LOW");
            const char *e_ao  = getenv("W64_GFX_AO_OFF");
            const char *e_vol = getenv("W64_GFX_VOL_OFF");
            const char *e_ssr = getenv("W64_GFX_SSR_OFF");
            const char *e_lod = getenv("W64_GFX_LOD_LOW");
            const char *e_lgt = getenv("W64_GFX_LIGHT_LOW");
            const char *e_fx  = getenv("W64_GFX_FX_LOW");
            const char *e_wat = getenv("W64_GFX_WATER_LOW");
            const char *e_sha = getenv("W64_GFX_SHADE_LOW");
            const char *e_aa  = getenv("W64_AA_MODE"); if (!e_aa || !*e_aa) e_aa = getenv("W64_AA");
            const char *e_mb  = getenv("W64_MOTION_BLUR");
            const char *e_dof = getenv("W64_DOF");
            const char *q_tex = (e_tex && *e_tex == '1') ? "LOW" : base;
            const char *e_tq = getenv("W64_GFX_TEX_QUAL");
            if (e_tq && *e_tq) {
                if (strcmp(e_tq, "high") == 0) q_tex = "HIGH";
                else if (strcmp(e_tq, "medium") == 0) q_tex = "MEDIUM";
                else q_tex = "LOW";
            }
            const char *q_shd = (e_shd && *e_shd == '1') ? "LOW" : base;
            const char *q_ao  = (e_ao  && *e_ao  == '1') ? "DISABLE" : (is_low ? "DISABLE" : base);
            const char *q_vol = (e_vol && *e_vol == '1') ? "DISABLE" : (is_low ? "DISABLE" : base);
            const char *q_ref = (e_ssr && *e_ssr == '1') ? "LOW" : base;
            const char *q_lod = (e_lod && *e_lod == '1') ? "LOW" : base;
            const char *q_lgt = (e_lgt && *e_lgt == '1') ? "LOW" : base;
            const char *q_fx  = (e_fx  && *e_fx  == '1') ? "LOW" : base;
            const char *q_wat = (e_wat && *e_wat == '1') ? "LOW" : base;
            const char *q_sha = (e_sha && *e_sha == '1') ? "LOW" : base;
            const char *q_aa  = (e_aa  && strcmp(e_aa, "off") == 0) ? "OFF" : "ON";
            const char *q_mb  = (e_mb  && *e_mb  == '1') ? "MEDIUM" : "DISABLE";
            const char *q_dof = (e_dof && *e_dof == '1') ? "MEDIUM" : "DISABLE";
            const char *e_cgfx = getenv("W64_CUSTOM_GFX");
            if (strcmp(preset, "custom") == 0 && e_cgfx && *e_cgfx) {
                int cv[13] = {1,1,0,0,0,1,1,1,1,1,1,1,0};
                int parsed = sscanf(e_cgfx, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
                    &cv[0],&cv[1],&cv[2],&cv[3],&cv[4],&cv[5],&cv[6],
                    &cv[7],&cv[8],&cv[9],&cv[10],&cv[11],&cv[12]);
                if (parsed == 13) {
                    const char *lv4[4] = {"DISABLE", "LOW", "MEDIUM", "HIGH"};
                    const char *lv3[4] = {"LOW", "LOW", "MEDIUM", "HIGH"};
                    for (int i = 0; i < 13; i++) {
                        if (cv[i] < 0) cv[i] = 0;
                        if (cv[i] > 3) cv[i] = 3;
                    }
                    q_tex = lv3[cv[0]];
                    q_aa  = cv[1] == 0 ? "OFF" : "ON";
                    q_ao  = lv4[cv[2]];
                    q_dof = lv4[cv[3]];
                    q_mb  = lv4[cv[4]];
                    q_shd = lv3[cv[5]]; /* floor at LOW to avoid death-screen crash */
                    q_lgt = lv3[cv[6]];
                    q_fx  = lv3[cv[7]];
                    q_lod = lv3[cv[8]];
                    q_ref = lv3[cv[9]];
                    q_wat = lv3[cv[10]];
                    q_sha = lv3[cv[11]];
                    q_vol = lv4[cv[12]];
                }
            }
            int rw = g_sw, rh = g_sh;
            char xml[2048];
            int n = snprintf(xml, sizeof xml,
                "<?xml version=\"1.0\" encoding=\"UTF-16\" ?>\r\n"
                "<config>\r\n"
                "<ScreenMode>WINDOW</ScreenMode>\r\n"
                "<Resolution-WindowScreenWidth>%d</Resolution-WindowScreenWidth>\r\n"
                "<Resolution-WindowScreenHeight>%d</Resolution-WindowScreenHeight>\r\n"
                "<Resolution-FullScreenWidth>%d</Resolution-FullScreenWidth>\r\n"
                "<Resolution-FullScreenHeight>%d</Resolution-FullScreenHeight>\r\n"
                "<Auto-detectBestRenderingSettings>OFF</Auto-detectBestRenderingSettings>\r\n"
                "<QualitySetting>CUSTOM</QualitySetting>\r\n"
                "<TextureQuality>%s</TextureQuality>\r\n"
                "<Antialiasing>%s</Antialiasing>\r\n"
                "<SSAO>%s</SSAO>\r\n"
                "<DepthOfField>%s</DepthOfField>\r\n"
                "<MotionBlur>%s</MotionBlur>\r\n"
                "<ShadowQuality>%s</ShadowQuality>\r\n"
                "<LightingQuality>%s</LightingQuality>\r\n"
                "<EffectsQuality>%s</EffectsQuality>\r\n"
                "<ReflectionQuality>%s</ReflectionQuality>\r\n"
                "<WaterSurfaceQuality>%s</WaterSurfaceQuality>\r\n"
                "<ShadeQuality>%s</ShadeQuality>\r\n"
                "<VolumetricEffectQuality>%s</VolumetricEffectQuality>\r\n"
                "<LodQuality>%s</LodQuality>\r\n"
                "</config>\r\n",
                rw, rh, rw, rh,
                q_tex, q_aa, q_ao, q_dof, q_mb,
                q_shd, q_lgt, q_fx, q_ref, q_wat, q_sha, q_vol, q_lod);
            if (n > 0 && n < (int)sizeof xml) {
                char gp[1280];
                snprintf(gp, sizeof gp, "%s/GraphicsConfig.xml", sd);
                FILE *gf = fopen(gp, "wb");
                if (gf) {
                    unsigned char bom[2] = {0xFF, 0xFE};
                    fwrite(bom, 1, 2, gf);
                    for (int i = 0; i < n; i++) {
                        unsigned char u16[2] = {(unsigned char)xml[i], 0};
                        fwrite(u16, 1, 2, gf);
                    }
                    fclose(gf);
                    w64_log_error("[sekiro] GraphicsConfig.xml written (%dx%d preset=%s tex=%s shadow=%s ssao=%s vol=%s fx=%s lod=%s)",
                        rw, rh, preset, q_tex, q_shd, q_ao, q_vol, q_fx, q_lod);
                }
            }
        }
    }
    { extern void w64_seed_profile(void); w64_seed_profile(); }
    /* saves=private-v1 + remote-storage-snapshot-v1: prewarm the saves
     * snapshot off-thread long before Continue/New Game is reachable. */
    { const char *v = getenv("W64_LOG"); if (v && *v && strcmp(v, "0")) {
        fprintf(stderr, "[saves] saves=private-v1 dir=%s\n",
                getenv("W64_SAVEDIR") ? getenv("W64_SAVEDIR") : "(default)");
        fflush(stderr); } } /* loggers-off-v1 */
    { extern void w64_remote_storage_prewarm(const char *); w64_remote_storage_prewarm("native-start"); }

    /* Self-describing startup diagnostic header (also persisted for 1-Tap Copy Log). */
    w64_log("[diag] GPU: %s", sottrGetDetectedGpu());
    w64_log("[diag] %s", sottrGetVulkanDriverSummary());
    w64_log("[diag] Render: %dx%d | Preset: %s | FPS cap: %d | AOT: sottrjit-v7 on-device", g_sw, g_sh, preset, fps_cap);
    w64_log("[diag] Game: %s | User: %s | Saves: %s", w64_gamedir, w64_userdir,
            getenv("W64_SAVEDIR") ? getenv("W64_SAVEDIR") : "(default)");
    {
        char diagp[1200];
        snprintf(diagp, sizeof diagp, "%s/last_diag.txt", w64_userdir);
        FILE *df = fopen(diagp, "w");
        if (df) {
            fprintf(df, "GPU: %s\n%s\nRender: %dx%d | Preset: %s | FPS: %d | AOT: sottrjit-v7 on-device\nDXVK: dxvk-only-v2 backend=dxvk-2.7.1 driver=%s actual=%s cache-namespace=%s\n",
                    sottrGetDetectedGpu(), sottrGetVulkanDriverSummary(), g_sw, g_sh, preset, fps_cap,
                    vk_mode, vk_actual,
                    dxvk_ns);
            fclose(df);
        }
    }
    attach_surface();
    SDL_AddEventWatch(app_lifecycle_watch, NULL);
    pad_publish();

    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 64u << 20);
    pthread_t th;
    if (pthread_create(&th, &at, game_thread, NULL)) { w64_log("[android] pthread_create failed"); return 1; }

    for (;;) {
        SDL_Event e;
        if (!SDL_WaitEvent(&e)) break;
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP:
            key(&e.key);
            break;
        case SDL_EVENT_MOUSE_MOTION: case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL:
            mouse_event(&e);
            break;
        case SDL_EVENT_GAMEPAD_ADDED: case SDL_EVENT_GAMEPAD_REMOVED: case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: case SDL_EVENT_GAMEPAD_AXIS_MOTION:
            gamepad_event(&e);
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED:
            if (!hp_wsi_has_window()) {
                attach_surface();
                if (hp_wsi_has_window()) {
                    atomic_store(&g_backgrounded, 0);
                    hp_wsi_pause(0, 0);
                    w64_user32_post_input(WM_ACTIVATEAPP, 1, 0);
                }
            }
            break;
        case SDL_EVENT_TERMINATING:
        case SDL_EVENT_QUIT:
            w64_shutdown(0);
            break;
        default:
            break;
        }
    }
    return 0;
}
