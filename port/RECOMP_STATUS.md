# Shadow of the Tomb Raider Android — Port Status & Verification Ledger

Last updated: **2026-12-16** (v1.2.0 modern DXVK 2.7.1, on-device precompiled AOT only).

## v1.2.0 (2026-12-16) — modern DXVK 2.7.1 release

**Only DXVK 2.7.1, with no DXVK-Native fallback.** The launcher driver setting chooses the Vulkan driver only. This is still **on-device precompiled AOT only**: your phone precompiles your own legal PC copy before the game starts, with no JIT during gameplay. Clean APK, loggers off, bring your own game — no game files, AOT cache, or saves included. Saves stay in private app storage (`data/data`); in-place updates keep them, uninstalling deletes them.

- Real SOTTR registry Low/Balanced/High presets and individual graphics switches; AA Off/SMAA/TAA, Motion Blur, Depth of Field, resolution scale, actual-pixel render sizes, and 30/60/90/120 frame-rate caps.
- **Win-FG x2** replaces ZeroFG, with an honest measured HUD (successful presents only; real and output FPS measured in the same window, never arithmetic). **SGSR1 / FSR1** spatial upscaling plus Sharpen. No fake FSR2/FSR3 label.
- Language selection, external mouse, launcher gamepad navigation, native/Classic touch, and heavy-actions-only rumble.
- **Issue #2 code fix:** hardware pads no longer mirror buttons to keyboard keys, so B is XInput/WGI only instead of also sending Esc. Android L2/R2 keys and trigger axes are merged independently into XInput/WGI alongside SDL analog triggers. Rappel is LT **or** RT, not an LT+RT chord.
- Device evidence before release (CI #127, Redmi Turbo 4 Pro / Adreno 825, imported Turnip, 1560×720 Balanced/TAA): Win-FG + SGSR1 ACTIVE, 4,800 real input presents → 9,595 output, fallback 0, Lara clean in the tested scenes; screenshots 21→42 FPS at GPU 98% and a heavy scene 12→24 FPS. Real gameplay was roughly 12–25 FPS at those pixels/settings. The author also played the CI #131 input-fix build before this release; no log or settings from that session are claimed here.

**Known issues / unproven:** heat is not solved and the game is GPU-bound. DXVK 2.7.1 on the Qualcomm System driver and the same-scene Win-FG/Upscaling OFF baseline are still unproven, so imported Turnip is the tested route. FSR1 look/cost, other phones/pads/game versions, and long-session stability need reports. AYN Thor confirmation for issue #2 is still pending. A later named AOT miss is possible; report the exported log only, never game files, saves, or caches. Loggers are off in the release (DXVK none, routine proof/diagnostics gated by `W64_LOG=1`; crash/fatal/backtrace, fatal AOT miss, launch identity/diagnostic header and sparse failures kept).

Credits: forked/adapted from **zwaetschge's** `resident-evil-2-android` runtime; **DXVK**; Win-FG by **The412Banner**; **AMD FidelityFX** FSR1; **SnapdragonGameStudios/Qualcomm** SGSR1. Licenses are listed in `THIRD_PARTY_NOTICES.md`.

Historical v1.1.0 ledger below.
 This ledger records only what has been verified for **this game**. Earlier versions of this file contained status/benchmark data inherited from the upstream runtime this project was forked from (a different game); those claims did not apply here and have been removed.

## Target

- **Game:** Shadow of the Tomb Raider (PC Steam, AppID `750920`, DirectX 11, launched with `-nolauncher`)
- **Executable:** `SOTTR.exe`, ~38 MB, x86-64 PE32+, ~88,490 functions (`.pdata`), SSE2/XMM only (no AVX/YMM), ~1,005 imports across 38 DLLs
- **Game data:** `.tiger` bigfile archives; full import ~37.8 GB
- **Package:** `com.sottr.android`

## Test Device

- **Redmi Turbo 4 Pro** (Xiaomi 25053RT47C)
- Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB storage
- Android 17 (API 37)
- Known-good Vulkan selection: custom Turnip v27 A8xx. Bundled Turnip falls back to the system driver on Adreno 825.

## Architecture

- **CPU:** On-device precompiled AOT only (`jit/`/`libsottrjit.a` legacy internal names, cache `sottrjit-v7` in `aot_cache`). The phone harvests and precompiles the user's own copy before guest entry, per-target failure isolation + negative cache, then locks. Execution lookup is cache-only: no lazy JIT, no compile-on-miss, no env/setting toggle; a locked miss is a loud named fatal. Cache survives launches and in-place APK updates (stable signing).
- **Graphics:** Direct3D 11 + DXGI → DXVK-Native 1.9.2b (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`) → Vulkan. DXVK is only the D3D11→Vulkan translation layer; game CPU code runs as native ARM64. No Wine/Box64/emulator. Optional ZeroFG frame generation (Off/x2/x3/x4, off by default) interposes the DXVK Vulkan presenter (`gfx/dxvk/zerofg_presenter.cpp`).
- **Audio:** WASAPI → SDL3 AAudio (working in gameplay; quality still being tuned).
- **Input:** XInput + Windows.Gaming.Input + Win32 raw input; native dynamic touch (`NativePadView.java`, default) + Classic Layout A (`PadView.java`); eclipse launcher with gamepad navigation; heavy-actions-only rumble (`sottr-rumble-v1`, threshold 128). Launcher/native-touch/nav/rumble in the final v1.1.0 APK are device-unproven until the test.
- **Win64 runtime:** Clean-room implementations in `runtime/src/` adapted for this game (kernel32/user32/MSVCP/UCRT, offline-faked Steam with AppID `750920`, EOS offline/no-platform, Bink and other DLL stubs/semantics as needed).

## Verification Ledger

### Verified on device — Redmi Turbo 4 Pro, 2026-12-11

| Milestone | Status | Evidence |
|---|---|---|
| Game import (~37.8 GB) into app storage | PASS | Launcher import on device |
| APK stable signing, in-place update without re-copying game data | PASS | Confirmed on device 2026-12-11 |
| Lara Croft face launcher icon in APK | PASS | Installed on device |
| Historical (v1.0.3 and earlier): Lazy JIT compiled and cached SOTTR functions | PASS (historical) | Cache grew 4,692 → 9,792 → 22,271 functions across runs; persists between launches |
| D3D11 device creation (DXVK-Native 1.9.2b, feature level `0xb000`) | PASS | Device logs |
| DLC/bigfile scan completes | PASS | Device logs after MSVCP stream fixes |
| Display-adapter check passes (SetupDi PCI enumeration) | PASS | `prop=7 -> Display`, HardwareID match, no MessageBox |
| In-game NxApp launcher passed (auto-Enter Play) | PASS | `TR11NxApp launcher window: auto Enter (Play)` |
| Game window + swapchain created | PASS | 2772×1280 native; 960×448 at 540p |
| First DXGI `Present` | PASS | `[dxgi] Present gate: first Present -> 0` |
| Shader / input-layout creation | PASS | 658 `D3DGetInputSignatureBlob` successes in logo-run log |
| libuv init (ntdll symbols, Winsock, `SO_PROTOCOL_INFO`) | PASS | Boot proceeds past previous fatal sites |
| **Opening logos rendered** (Square Enix / Eidos Montréal / Crystal Dynamics / Nixxes) | **PASS** | Device screenshot 2026-12-11 22:56 + log `sottr-log-20261211-225606` (v0.3.9, 540p/low, system Vulkan fallback) |
| Main menu | **PASS** | Device screenshot `docs/screenshots/02-main-menu-22fps.jpg` (2026-12-12) |
| Gameplay | **PASS** | Device screenshots `docs/screenshots/05`–`11` (2026-12-12): climbing, axe climb, town |
| FPS / thermals | **MEASURED** | HUD in screenshots: menu 22 FPS, cutscenes 24–26, gameplay 16–26 FPS; GPU 84–100% (GPU-bound), battery 34–42 °C; stutter/heat at 720p known, 540p/low recommended |
| **ZeroFG frame generation x2** | **PASS** | Log `sottr-log-20261213-153015` (code 1104, 540p/Balanced, 60 FPS cap, system Adreno driver 512.800.75): `ZeroFG ready 960x448 format 37 x2`, generated 1201 @ 3694 presents, skipped 0, zero present-gate failures. Gameplay ~1:1 true x2; 60 FPS menus stall (FIFO saturated) — 30 FPS cap recommended. HUD FPS counts real frames only |
| Performance/graphics switches (5 + 12 individual) | **PASS (applied)** | Same log: all 12 graphics-compression switches applied (scale 100%); per-switch heat/FPS benefit still A/B testing |
| **Layout A right joystick (camera)** | **PASS** | User device-tested 2026-12-13: both joysticks visible, right stick rotates camera (XInput RX/RY), ABXY above right stick; editor drag/resize separate (`RSTICK`) |
| Saves, controls, audio quality | **PARTIAL** | Profile/saves pass, touch overlay + gamepad working; audio quality/long-session stability still being tuned |

### v1.1.0 AOT evidence — Redmi Turbo 4 Pro, 2026-12-15

| Milestone | Status | Evidence |
|---|---|---|
| On-device precompiled AOT, locked, gameplay | PASS | CI #112: 151,829 / 151,836 targets, `locked=1`, fail 7 isolated per target, no AOT miss in gameplay; 540p/low/60 System Vulkan ZeroFG off sample 28 FPS, CPU 43%, GPU 97%, battery 39 °C (GPU-bound, heat unresolved). FPS improvement: smoothness/FPS improved over Lazy JIT; historical gameplay/climbing screenshots 18–26 FPS, different scenes/settings so sample only |
| Clean-cache startup | PASS | Cache cleared from Options, rebuilt, game started (2026-12-15) |
| No lazy JIT path in shipped code | PASS (source) | `w64_jit_init` precompiles+locks unconditionally before guest entry; execution lookup cache-only; `SOTTR_AOT_ONLY` escape hatch deleted; locked miss = loud named fatal in `core.c` |
| Private saves (`data/data`) + migration | PASS (CI #112 gameplay) | Uninstall deletes private saves; updates keep them |
| Physical Y (no duplicate Tab/map) | PASS | Device-tested fixed |
| Eclipse launcher + gamepad nav, native dynamic touch, heavy rumble, real-gamepad touch hide, ZeroFG in AOT build | NOT YET | In v1.1.0 code; final-APK device test pending. ZeroFG was verified in v1.0.2 only |
| Texture/cache fix | NOT CLAIMED | Cold-cache slow texture loading is first-time only; extra DXVK cache work was dropped |

### Boot blockers fixed so far (2026-12-11, in order)

1. Version-info stubs returned failure → NxApp PreInit exit. Real VERSION implementation.
2. PEB `LoaderLock` NULL → CRT crash. Real critical sections.
3. Bigfile `.nfo` scan infinite loop → MSVCP `setstate`/`clear` no-ops, `_Ipfx` always failing, `sgetc`/`snextc` EOF without reading. Real stream semantics (plus batch Win32 fixes: IOCP, threadpool waits, PulseEvent, overlapped results, LoadLibrary coverage, EOS/Steam offline callbacks, registry, window/message handling).
4. `_Schedule_chore` crash → non-polymorphic `_Threadpool_chore` routed to polymorphic handler. Runs `_M_callback` on its own guest thread.
5. "No display adapter installed" exit → SetupDi PCI enumeration empty, then `SPDRP_CLASS` mismatch, then HardwareID mismatch caused by stream formatting printing decimal instead of hex (`setw`/`uppercase` ignored), so the game built the wrong ID itself. All fixed; adapter accepted.
6. In-game launcher bitmap gate → `GetObjectW` stub returned 0. Real BITMAP handling + auto-Enter (Play) on the launcher window only.
7. Steam language NULL → `SteamUtils` slot 23 (`GetSteamUILanguage`) returned NULL into unchecked `strcmp`. Returns `"english"`; string functions made NULL-safe.
8. Shader signature crash → `D3DGetInputSignatureBlob` was an `E_FAIL` stub and the game dereferenced the NULL blob. Real DXBC signature extraction + D3DCompiler batch (blob parts, strip, reflection).
9. libuv fatal errors → missing ntdll entry points (`NtDeviceIoControlFile`, `NtQuery/SetInformationFile`, etc.), missing `INTERNET` permission failing socket creation (`WSAENETDOWN`), and `getsockopt(SO_PROTOCOL_INFO)` returning `WSAENOPROTOOPT`. All fixed.
10. SteamFriends/locale/profile/input blockers fixed in batch; **main menu + gameplay reached 2026-12-12 (v1.0)**.

### Order of work

FPS/heat optimization first, then visual glitches, audio/long-session stability. Performance claims only from device HUD/logs above.

## Screenshot proof (2026-12-12)

Test device: **Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB storage · Android 17 (API 37)**, v1.0 (`com.sottr.android`).

Captures in [`docs/screenshots/`](../docs/screenshots/) (embedded in README.md): `01-launcher.jpg`, `02-main-menu-22fps.jpg`, `03-cutscene-24fps.jpg`, `04-cutscene-26fps.jpg`, `05-gameplay-24fps.jpg`, `06-gameplay-26fps.jpg`, `07-climb-22fps.jpg`, `08-axe-climb-22fps.jpg`, `09-rock-climb-18fps.jpg`, `10-town-16fps.jpg`, `11-town-26fps.jpg`, plus latest v1.1.0 eclipse Graphics launcher `12-v1.1.0-graphics-launcher.jpg` (2026-12-15). HUD shows live FPS/CPU/GPU/battery temperature in each shot.
