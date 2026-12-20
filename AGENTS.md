# Project: shadow-of-the-tomb-raider-android

Native Android ARM64 port-in-progress of **Shadow of the Tomb Raider** (PC Steam, AppID `750920`, DirectX 11, `-nolauncher`) for Android ARM64 (`com.sottr.android`), forked from zwaetschge's MIT-licensed `resident-evil-2-android` runtime and adapted for this game.

## Current status (2026-12-16)

## v1.2.0 (2026-12-16) — modern DXVK 2.7.1 release

**Only DXVK 2.7.1, with no DXVK-Native fallback.** The launcher driver setting chooses the Vulkan driver only. This is still **on-device precompiled AOT only**: your phone precompiles your own legal PC copy before the game starts, with no JIT during gameplay. Clean APK, loggers off, bring your own game — no game files, AOT cache, or saves included. Saves stay in private app storage (`data/data`); in-place updates keep them, uninstalling deletes them.

- Real SOTTR registry Low/Balanced/High presets and individual graphics switches; AA Off/SMAA/TAA, Motion Blur, Depth of Field, resolution scale, actual-pixel render sizes, and 30/60/90/120 frame-rate caps.
- **Win-FG x2** replaces ZeroFG, with an honest measured HUD (successful presents only; real and output FPS measured in the same window, never arithmetic). **SGSR1 / FSR1** spatial upscaling plus Sharpen. No fake FSR2/FSR3 label.
- Language selection, external mouse, launcher gamepad navigation, native/Classic touch, and heavy-actions-only rumble.
- **Issue #2 code fix:** hardware pads no longer mirror buttons to keyboard keys, so B is XInput/WGI only instead of also sending Esc. Android L2/R2 keys and trigger axes are merged independently into XInput/WGI alongside SDL analog triggers. Rappel is LT **or** RT, not an LT+RT chord.
- Device evidence before release (CI #127, Redmi Turbo 4 Pro / Adreno 825, imported Turnip, 1560×720 Balanced/TAA): Win-FG + SGSR1 ACTIVE, 4,800 real input presents → 9,595 output, fallback 0, Lara clean in the tested scenes; screenshots 21→42 FPS at GPU 98% and a heavy scene 12→24 FPS. Real gameplay was roughly 12–25 FPS at those pixels/settings. The author also played the CI #131 input-fix build before this release; no log or settings from that session are claimed here.

**Known issues / unproven:** heat is not solved and the game is GPU-bound. DXVK 2.7.1 on the Qualcomm System driver and the same-scene Win-FG/Upscaling OFF baseline are still unproven, so imported Turnip is the tested route. FSR1 look/cost, other phones/pads/game versions, and long-session stability need reports. AYN Thor confirmation for issue #2 is still pending. A later named AOT miss is possible; report the exported log only, never game files, saves, or caches. Loggers are off in the release (DXVK none, routine proof/diagnostics gated by `W64_LOG=1`; crash/fatal/backtrace, fatal AOT miss, launch identity/diagnostic header and sparse failures kept).

Credits: forked/adapted from **zwaetschge's** `resident-evil-2-android` runtime; **DXVK**; Win-FG by **The412Banner**; **AMD FidelityFX** FSR1; **SnapdragonGameStudios/Qualcomm** SGSR1. Licenses are listed in `THIRD_PARTY_NOTICES.md`.

Historical status below describes v1.1.0 and the modern test sequence.

- **v1.1.0: on-device precompiled AOT only — not Lazy JIT anymore, no JIT during gameplay. Released 2026-12-15 (CI #118, code 1118).** CI #112 device evidence: 151,829/151,836 targets locked (`locked=1`, fail 7 isolated per target), gameplay with no AOT miss, clean-cache startup tested; sample 540p/low/60 System Vulkan ZeroFG off = 28 FPS, CPU 43%, GPU 97%, battery 39 °C (GPU-bound, heat unresolved). FPS improvement device-tested: smoothness/FPS improved over Lazy JIT, 28 FPS real gameplay ZeroFG off vs historical 18–26 FPS screenshots (different scenes/settings, sample only). Latest screenshot `docs/screenshots/12-v1.1.0-graphics-launcher.jpg`. Private `data/data` saves + migration (uninstall deletes them), physical Y fixed. In v1.1.0 code but final-APK device-unproven: eclipse launcher (approved title image, never re-typeset) + launcher gamepad nav, native dynamic touch default + Classic Layout A retained, heavy-actions-only rumble `sottr-rumble-v1` (XInput+WGI, threshold 128), real-gamepad touch hide, ZeroFG generation in the AOT build (ZeroFG verified v1.0.2 only: x2, 1201 generated @ 3694 presents). Extra DXVK cache work DROPPED — cold-cache slow textures are first-time only, never claim a texture/cache fix. Historical: v1.0.3 and earlier were Lazy JIT.
- **Test device:** Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12/256 GB · Android 17 (API 37). CI #112 sample ran System Vulkan; custom Turnip v27 A8xx was the earlier known-good selection (bundled Turnip falls back to system driver on Adreno 825).
- Proof screenshots (2026-12-12, historical v1.0 Lazy JIT build, HUD FPS visible: menu 22, cutscenes 24–26, gameplay 16–26 FPS): `docs/screenshots/01-launcher.jpg` … `11-town-26fps.jpg`, embedded in README.md/README.de.md.
- Never claim menu/gameplay/FPS without device evidence. Status/benchmark data inherited from the upstream fork does not apply to this game — do not re-add it to docs.
- **Branch `modern-dxvk` (`dxvk-only-v1`, test only, NOT a release; device-unproven):** user correction 2026-12-15 "no fall back to dxvk native / Only dxvk" supersedes the dual/preflight design — ONE game library `libmain.so` = DXVK 3.2.1 for System/Auto/bundled/imported alike, driver setting chooses the Vulkan driver only, no DXVK-Native/probe/backend selection in the APK (CI checks `libmain19.so`+`libvkpreflight.so` absent; Android build fetches/compiles no 1.9, host dev build fetches its own). Candidate/env resolution unchanged (intent `custom` with dir/lib only / `findSelected`, stale `custom:` → Auto; failed adapter probe = loud System *driver* fallback, never a backend fallback). Unsupported driver = DXVK loud failure: `dxvk-modern-v6` EXT load-store-op-none alias + singleton retry, info `Skipping:` log, factory guard `E_FAIL` (game may exit on it; a driver crashing in its own enumeration still crashes). Shader cache per ACTUAL driver, set natively after resolution (`user/dxvk_cache/system|bundled-turnip|custom-<import>/dxvk321`); Mesa cache existing shared dir. `d3d11.relaxedBarriers` no longer written True (RE2/1.9 carryover, upstream default False + warns rendering issues, no SOTTR profile, ROTTR modern default) — purple-Lara cause UNPROVEN, NOT a claimed fix; test ZeroFG off same scene, then diagnostic GPL-off + resource census if it persists. CI #119 device: System worked on 1.9 only (modern System unproven; ROTTR Qualcomm System was black), n-plus-turnip-V11 Mesa 26.3.2 crashed modern twice (missing `VK_KHR_load_store_op_none`, null factory), Mesa Turnip v27 r2 A8xx renders modern + ZeroFG x2 generated but Lara purple/magenta. CI #120 dual v2 superseded, build OK incl. v6, verify died on the probe's unexported symbol. Async/cache switches partial on 3.2.1; info DXVK log temporary; no FPS promise. Issue #1 reporter: System glitches gone on v1.1.0, so this branch is not that fix. Full doc + test sequence (System modern first → v27 ZeroFG off purple check → n-plus loud-or-render → x2): `docs/DXVK_MODERN.md`. README/CHANGELOG deliberately unchanged until device proof.
- Order of work: FPS/heat → visual glitches → audio/long-session stability.
- Diagnose from device logs + static analysis of `SOTTR.exe`; batch fixes; no guess-commits.

## Architecture

- **CPU**: On-device precompiled AOT only. Rust `iced-x86` + Cranelift ARM64 (`jit/`, `libsottrjit.a`, `W64_LAZY_JIT`, cache `sottrjit-v7` are legacy internal names, not behavior): `w64_jit_init` harvests + precompiles the user's own copy and locks unconditionally before guest entry, execution lookup is cache-only, no compile-on-miss/env toggle/JIT fallback, locked miss = loud named fatal. Do not re-add JIT or an AOT-off switch. `SOTTR.exe` is ~38 MB, SSE2/XMM only.
- **Graphics**: Direct3D 11 + DXGI → DXVK-Native 1.9.2b (`gfx/dxvk/`, `gfx/hp_d3d11.cpp`) → Vulkan. DXVK is only the D3D11→Vulkan layer; CPU code is native ARM64. No Wine/Box64/emulator. Optional ZeroFG frame generation (Off/x2/x3/x4, off by default, hy300leosquizz-ctrl Apache-2.0) interposes the DXVK Vulkan presenter (`gfx/dxvk/zerofg_presenter.cpp`); verified at x2 on device 2026-12-13. Branch `modern-dxvk` is DXVK 2.7.1 only (`dxvk-only-v2`; CI122 3.2.1 System hang -13/DEVICE_LOST, 2.7.1 device-unproven), every driver (`docs/DXVK_MODERN.md`); `main`/released stays 1.9.2b only.
- **Audio**: WASAPI (`runtime/src/wasapi.c`) → SDL3 AAudio.
- **Input**: XInput (`runtime/src/xinput.c`) + WGI + Win32 raw input (`runtime/src/user32.c`) + native dynamic touch (`NativePadView.java`, default) / Classic Layout A (`PadView.java`); launcher gamepad nav; heavy-only rumble `sottr-rumble-v1`.
- **Win64 runtime**: Clean-room implementations in `runtime/src/`, adapted for this game (MSVCP/UCRT semantics, SetupDi display enumeration, D3DCompiler blobs/reflection, libuv ntdll/Winsock surface, offline-faked Steam AppID `750920`, EOS offline).

## Legal & clean-room boundary

- **Zero copyrighted game files** in git or in the APK. Users supply their own legally owned PC copy (`SOTTR.exe` + `.tiger` bigfiles, ~37.8 GB import). No bundled profile: an earlier bundled `profile.dat` seed was removed (2026-12-12); the game now writes its own profile when the user confirms the profile dialog.
- Never commit `build/`, `work/`, `out/`, `third_party/`, `ref/`, `gen/`, `jit/target/`, `.exe`, `.dll`, `.pak`, `.so`, `.apk`, `.keystore`, or private LAN IPs/hostnames.
- Always run `python3 tools/audit_clean_tree.py` before committing.
- APK signing must stay stable (keystore in CI secrets) so updates install in place without re-copying game data. Do not rotate/delete those secrets.

## Build

- CI: GitHub Actions `.github/workflows/build-lazy-apk.yml` (filename legacy on purpose: `versionCode=1000+run_number` must keep increasing) → artifact `shadow-of-the-tomb-raider-android-aot-apk`, `ShadowOfTheTombRaider-Android-AOT-1.2.0.apk`. `versionName 1.2.0`; About reads `BuildConfig`.
- Local Docker: `./build.sh --clean` (`--lazy` = deprecated alias)
- Linux x86-64 host build: `sh tools/build_host_lazy.sh` → `build/host-lazy/sottr-lazy` (legacy internal names; same AOT-only engine)
- Native Android `.so` only: `ANDROID_SDK=/sdk W64_LAZY_JIT=1 sh tools/build_android_so.sh` (`W64_LAZY_JIT` = legacy engine flag name)

## Android localization

- Every launcher, importer, progress, and error string must be localized in both `android/app/src/main/res/values/strings.xml` (English default) and `android/app/src/main/res/values-de/strings.xml` (German).

Repo: https://github.com/Rinto02/shadow-of-the-tomb-raider-android — credits zwaetschge (runtime), DXVK, The412Banner (Win-FG), AMD FidelityFX, SnapdragonGameStudios/Qualcomm.
