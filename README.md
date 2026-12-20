<p align="center">
  <img src="docs/icon_512.png" width="128" alt="Shadow of the Tomb Raider Android Icon" />
</p>

# Shadow of the Tomb Raider — Android ARM64 (AOT)

**[Deutsch (README.de.md)](README.de.md)**

A native Android ARM64 port-in-progress of **Shadow of the Tomb Raider** (PC Steam, AppID `750920`, DirectX 11) built on **on-device precompiled AOT only** (x86-64 → ARM64 Cranelift, compiled on your phone from your own copy before the game starts — **not Lazy JIT, no JIT during gameplay**) plus a clean-room Win64 runtime and DXVK 2.7.1. No Wine, no Box64, no x86 emulator, and **zero copyrighted game files** in this repository or the APK — you supply your own legally owned PC copy.

> **Legal Notice:** Bring your own legal PC copy of *Shadow of the Tomb Raider*. The clean APK contains only open-source runtime/AOT-compiler code: on first launch your phone precompiles your own `SOTTR.exe`, locks the local AOT cache, and only then starts the game. No game files, AOT cache, or saves are included or shared. The game is launched with `-nolauncher` and DX11 forced in config.

## v1.2.0 (2026-12-16) — modern DXVK 2.7.1 release

**Only DXVK 2.7.1, with no DXVK-Native fallback.** The launcher driver setting chooses the Vulkan driver only. This is still **on-device precompiled AOT only**: your phone precompiles your own legal PC copy before the game starts, with no JIT during gameplay. Clean APK, loggers off, bring your own game — no game files, AOT cache, or saves included. Saves stay in private app storage (`data/data`); in-place updates keep them, uninstalling deletes them.

- Real SOTTR registry Low/Balanced/High presets and individual graphics switches; AA Off/SMAA/TAA, Motion Blur, Depth of Field, resolution scale, actual-pixel render sizes, and 30/60/90/120 frame-rate caps.
- **Win-FG x2** replaces ZeroFG, with an honest measured HUD (successful presents only; real and output FPS measured in the same window, never arithmetic). **SGSR1 / FSR1** spatial upscaling plus Sharpen. No fake FSR2/FSR3 label.
- Language selection, external mouse, launcher gamepad navigation, native/Classic touch, and heavy-actions-only rumble.
- **Issue #2 code fix:** hardware pads no longer mirror buttons to keyboard keys, so B is XInput/WGI only instead of also sending Esc. Android L2/R2 keys and trigger axes are merged independently into XInput/WGI alongside SDL analog triggers. Rappel is LT **or** RT, not an LT+RT chord.
- Device evidence before release (CI #127, Redmi Turbo 4 Pro / Adreno 825, imported Turnip, 1560×720 Balanced/TAA): Win-FG + SGSR1 ACTIVE, 4,800 real input presents → 9,595 output, fallback 0, Lara clean in the tested scenes; screenshots 21→42 FPS at GPU 98% and a heavy scene 12→24 FPS. Real gameplay was roughly 12–25 FPS at those pixels/settings. The author also played the CI #131 input-fix build before this release; no log or settings from that session are claimed here.

**Known issues / unproven:** heat is not solved and the game is GPU-bound. DXVK 2.7.1 on the Qualcomm System driver and the same-scene Win-FG/Upscaling OFF baseline are still unproven, so imported Turnip is the tested route. FSR1 look/cost, other phones/pads/game versions, and long-session stability need reports. AYN Thor confirmation for issue #2 is still pending. A later named AOT miss is possible; report the exported log only, never game files, saves, or caches. Loggers are off in the release (DXVK none, routine proof/diagnostics gated by `W64_LOG=1`; crash/fatal/backtrace, fatal AOT miss, launch identity/diagnostic header and sparse failures kept).

Credits: forked/adapted from **zwaetschge's** `resident-evil-2-android` runtime; **DXVK**; Win-FG by **The412Banner**; **AMD FidelityFX** FSR1; **SnapdragonGameStudios/Qualcomm** SGSR1. Licenses are listed in `THIRD_PARTY_NOTICES.md`.

## Historical v1.1.0 status (2026-12-15) — ON-DEVICE PRECOMPILED AOT ONLY

**v1.1.0 is a major change: Lazy JIT is gone.** On first launch the phone harvests and precompiles your own imported `SOTTR.exe` to ARM64, locks the cache, and only then enters the game. Execution-time lookup is cache-only — there is no compile-on-miss, no JIT fallback, and no env/setting that can re-enable one; an unharvested target fails loudly by name (`AOT miss: unharvested guest target …`). First-launch precompile takes a while and the phone will get warm: keep it plugged in, with free storage and RAM. Later launches load from cache. Cold shader/pipeline caches can still make the very first gameplay session load textures slowly; that is first-time only, and v1.1.0 does not claim a texture/cache fix.

### Verified on device

- **Device:** Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB storage · Android 17 (API 37)
- **AOT (CI #112, 2026-12-15):** 151,829 / 151,836 targets compiled and locked (`locked=1`), 7 bad/false targets isolated per target instead of crashing precompile, no AOT miss in gameplay; clean-cache startup also tested (cache cleared from Options, rebuilt, game started). Sample, not a guarantee for other phones: 540p/low/60, System Vulkan, ZeroFG off — 28 FPS gameplay screenshot, CPU 43%, GPU 97%, battery 39 °C. The GPU is the main limiter now; heat is still unresolved. **FPS improvement (v1.1.0 AOT vs Lazy JIT, device-tested):** smoothness and FPS all improved on the test phone; real gameplay sample 28 FPS with ZeroFG off (540p/low/60, System Vulkan, CPU 43%, GPU 97%, battery 39 °C), above the historical Lazy JIT gameplay/climbing screenshots at 18–26 FPS. Scene and settings differ, so this is a device sample, not a guarantee for every phone.
- **Saves/profile:** private app storage (`data/data`), migrated automatically from the old location. Note: uninstalling the app deletes these private saves; in-place updates keep them
- **Physical Y fixed:** Y is gamepad-only, no duplicate Tab/map
- **Frame generation:** ZeroFG (Off / x2 / x3 / x4, off by default, hy300leosquizz-ctrl, Apache-2.0) verified generating frames on device in v1.0.2 (log `sottr-log-20261213-153015`: `ZeroFG ready 960x448 format 37 x2`, 1201 generated @ 3694 presents, skipped 0; 30 FPS cap recommended, HUD FPS counts real frames only). Not yet re-verified in the AOT build
- **Performance/graphics switches:** 5 performance + 12 graphics-compression individual switches; defaults 540p + 30 FPS cap. Loggers off (errors only)

### New in v1.1.0

- **Eclipse launcher:** jungle/gold eclipse design with the approved title image (never re-typeset), one bundled font everywhere, Start / Graphics / Controls / Options / Exit, and **launcher gamepad navigation** (D-pad/stick, A confirm, B back, left/right change values, LB/RB switch screens)
- **Native dynamic touch controls** (default, for players without a gamepad): NAV / GAME / AIM / WEAPON states that show only what fits the moment — arc cluster around the camera stick, weapon chip/bar, HERBS wheel held for real (HEAL/ENDURANCE/FOCUS/PERCEPTION), full editor tabs. **Classic Layout A is retained.** Touch stays on and hides only for a real external gamepad
- **Heavy-actions-only rumble** (`sottr-rumble-v1`): XInput + Windows.Gaming.Input motors to the phone vibrator, weak effects below threshold 128 ignored completely. Which values the game itself sends is unproven until a device log shows them
- **Not yet proven:** launcher/native-touch/gamepad-nav feel and rumble in the final v1.1.0 APK, real-gamepad touch hide, ZeroFG generation in the AOT build, other phones and other game versions/store builds (the same Steam build is safest). A later AOT miss is still possible; if it happens, export the log from Download and report it.

Historical note: v1.0.3 and earlier really were Lazy JIT builds; old changelog/status entries that say so are historical, not current.

## Screenshots — proof on device

### Latest: v1.1.0 eclipse Graphics launcher (2026-12-15)

Real device screenshot from the v1.1.0 test (540p / Low / 60 FPS / ZeroFG x2 shown). The released build also adds the gold touch **← Back** button in Graphics, Controls, and Options.

![v1.1.0 eclipse Graphics launcher](docs/screenshots/12-v1.1.0-graphics-launcher.jpg)

### Historical gameplay proof (2026-12-12)

**Test device: Redmi Turbo 4 Pro (Xiaomi 25053RT47C) · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12 GB RAM / 256 GB storage · Android 17 (API 37).**

Real captures from that device (historical v1.0 Lazy JIT build, `com.sottr.android`). The HUD in each shot shows live FPS / CPU / GPU / battery temperature: main menu 22 FPS, cutscenes 24–26 FPS, gameplay/climbing 18–26 FPS (GPU 84–100%, GPU-bound, battery 34–42 °C), town vista 16 FPS. Stutter and heat at 720p are known issues being worked on; 540p/low is the recommended preset.

| Launcher | Main menu (22 FPS) |
|---|---|
| ![Launcher](docs/screenshots/01-launcher.jpg) | ![Main menu](docs/screenshots/02-main-menu-22fps.jpg) |
| Cutscene (24 FPS) | Cutscene (26 FPS) |
| ![Cutscene](docs/screenshots/03-cutscene-24fps.jpg) | ![Cutscene](docs/screenshots/04-cutscene-26fps.jpg) |
| Gameplay (24 FPS) | Gameplay (26 FPS) |
| ![Gameplay](docs/screenshots/05-gameplay-24fps.jpg) | ![Gameplay](docs/screenshots/06-gameplay-26fps.jpg) |
| Climb (22 FPS) | Axe climb (22 FPS) |
| ![Climb](docs/screenshots/07-climb-22fps.jpg) | ![Axe climb](docs/screenshots/08-axe-climb-22fps.jpg) |
| Rock climb (18 FPS) | Town vista (16 FPS) |
| ![Rock climb](docs/screenshots/09-rock-climb-18fps.jpg) | ![Town](docs/screenshots/10-town-16fps.jpg) |
| Town gameplay (26 FPS) | |
| ![Town gameplay](docs/screenshots/11-town-26fps.jpg) | |

### Boot progress timeline (2026-12-11 → 2026-12-12, historical Lazy JIT era)

Each step was found from device logs + static analysis of `SOTTR.exe`, fixed, and re-tested on the device above:

1. Version-info check (`GetFileVersionInfo`/`VerQueryValue`) — real VERSION implementation
2. PEB LoaderLock NULL crash — real critical sections
3. D3D11 device created via DXVK-Native 1.9.2b
4. DLC/bigfile scan hang — MSVCP stream `setstate`/`clear`, `_Ipfx`, `sgetc`/`snextc` semantics
5. `_Schedule_chore` PPL task crash — non-polymorphic `_Threadpool_chore` handling
6. "No display adapter installed" exit — SetupDi PCI enumeration (`SPDRP_CLASS=Display`, exact HardwareID match) and hex stream formatting (`setw`/`uppercase`) so the game constructs the correct adapter ID
7. In-game NxApp launcher bitmap gate — real `GetObjectW` + auto-Enter (Play)
8. Game window + swapchain created; Steam language NULL crash fixed (`SteamUtils` returns `"english"`)
9. Shader crash — real `D3DGetInputSignatureBlob` + D3DCompiler batch (blob parts, strip, reflection)
10. libuv fatal errors — missing ntdll entry points, `INTERNET` permission, `SO_PROTOCOL_INFO` getsockopt
11. Opening logos rendered; SteamFriends/locale/profile-dialog blockers fixed in batch
12. Input: window-activation gate (`WM_NCACTIVATE`) was dropping raw keyboard input; original Xbox controller enumeration (XUSB/HID/WGI/XInput) completed
13. Profile: correct SteamID folder, Android/media save routing, stream-read (`xsgetn`) fix so `profile.dat` actually loads
14. **Main menu and gameplay reached (2026-12-12)** — v1.0 with redesigned launcher, customizable touch controller, and package `com.sottr.android`

## Architecture

- **CPU:** On-device precompiled AOT only (`jit/` and `libsottrjit.a` are legacy internal names; cache `sottrjit-v7` in `aot_cache`). Rust `iced-x86` + Cranelift: complete target harvest (logical functions, entry/exports/TLS, direct closure, jump tables, blind RVA dispatch runs, EH/SEH, vtable/RTTI/data pointers, mid-function targets), per-target panic/failure isolation with a negative cache, then the cache locks before guest entry. No lazy JIT, no compile-on-miss, no JIT fallback during gameplay; a locked miss is a loud named fatal. `SOTTR.exe` is ~38 MB, SSE2/XMM only (no AVX)
- **Graphics (v1.2.0):** Direct3D 11 + DXGI → only DXVK 2.7.1 → Vulkan, no DXVK-Native fallback. Win-FG x2 and SGSR1/FSR1 are in the presenter; ZeroFG is not shipped.
- **Audio:** WASAPI → SDL3 AAudio (working in gameplay; quality still being tuned).
- **Input:** XInput + Windows.Gaming.Input + Win32 raw input; native dynamic touch (`NativePadView.java`, default) + Classic Layout A (`PadView.java`); launcher gamepad navigation; heavy-actions-only rumble (`sottr-rumble-v1`, threshold 128, device-unproven). Touch hides only for a real external gamepad
- **Win64 runtime:** Clean-room implementations in `runtime/src/` (kernel32/user32/MSVCP/UCRT/Steam/EOS-offline/Bink stubs and semantics as needed by this game). Steam is faked offline (AppID `750920`); EOS runs offline/no-platform.
- **Launcher:** Eclipse jungle/gold design, approved title image, Start / Graphics / Controls / Options / Exit; import game folder/ZIP, resolution/preset/FPS/HUD, Vulkan driver selection + custom driver import, touch-controller editor, log export, gamepad navigation. APKs are stable-signed so updates install in place without re-copying game data

## Required PC Files

Your own PC install folder containing at minimum:
- `SOTTR.exe` (~38 MB, x86-64)
- The `.tiger` bigfile archives (full import is ~37.8 GB)

## Game data, saves and storage

- **Import copies your game into app storage** (`Android/data/com.sottr.android/files/game` on internal storage or SD card — the mounted volume with the most free space is chosen) and checks every copied file at its expected size before reporting success. The game runs from that imported copy, not from the folder/ZIP you picked.
- **After "Import complete" / "Ready to play" you can delete the original folder outside app storage** to free space; you do not need two copies. Do not delete the imported copy itself. A ZIP chosen in the launcher is removed automatically after successful extraction (the launcher says so; if removal fails it tells you to delete it yourself). If you instead copy the folder directly via USB/SD into the app folder or OBB folder, that direct copy *is* the game data — do not delete it.
- **Saves/profile are in private app storage** (`data/data`), separate from the imported game data. Config overlay and the AOT cache live in the app's external `user` folder.
- **Uninstalling deletes the imported game data, config/AOT cache and private saves** — you would need to import again after reinstalling. In-place updates keep all of them.

## Building from Source

CI builds the clean AOT APK via GitHub Actions (`.github/workflows/build-lazy-apk.yml` — the filename is legacy on purpose, because `versionCode = 1000 + run_number` must keep increasing) and uploads it as the `shadow-of-the-tomb-raider-android-aot-apk` artifact (`ShadowOfTheTombRaider-Android-AOT-1.2.0.apk`). Local Docker build:

```sh
./build.sh --clean
```

Run the clean-tree check before committing:

```sh
python3 tools/audit_clean_tree.py
```

## License

Original runtime, AOT compiler glue, Android launcher, and tools are licensed under the [MIT License](LICENSE). Forked/adapted from **zwaetschge's** `resident-evil-2-android` runtime; graphics via DXVK 2.7.1; Win-FG by The412Banner, AMD FidelityFX FSR1, and SnapdragonGameStudios/Qualcomm SGSR1. Third-party dependencies retain their licenses (`DXVK`, `SDL3`, `libadrenotools`, `Mesa Turnip`, `Cranelift`, `iced-x86`) retain their respective open-source licenses. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

See [port/RECOMP_STATUS.md](port/RECOMP_STATUS.md) for the verification ledger.

https://github.com/Rinto02/shadow-of-the-tomb-raider-android
