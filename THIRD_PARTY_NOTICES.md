# Third-Party Notices

This repository contains clean-room runtime, launcher, build tooling, and AOT-compiler glue code licensed under the MIT License (see `LICENSE`). It was forked from zwaetschge's MIT-licensed `resident-evil-2-android` Android recompilation runtime (Copyright (c) 2026 resident-evil-2-android contributors) and adapted for *Shadow of the Tomb Raider*. It contains **no** copyrighted game binaries or game assets.

Performance note (v1.1.0): on-device precompiled AOT improved smoothness and FPS over Lazy JIT on the test phone — real gameplay sample 28 FPS with ZeroFG off (540p/low/60, System Vulkan), versus historical Lazy JIT gameplay/climbing screenshots at 18–26 FPS; different scenes/settings, sample only. Latest launcher screenshot: `docs/screenshots/12-v1.1.0-graphics-launcher.jpg`.

Building the Android APK fetches and links the following open-source third-party projects:

## Cranelift (`cranelift-codegen`, `cranelift-frontend`)
- **Project**: Bytecode Alliance / Wasmtime — <https://github.com/bytecodealliance/wasmtime>
- **License**: Apache License 2.0 with LLVM Exception
- **Usage**: On-device precompiled AOT only: x86-64 → ARM64 / x86-64 code generation before guest entry, no JIT during gameplay (`jit/` is a legacy internal directory name).

## `iced-x86`
- **Project**: <https://github.com/icedland/iced>
- **License**: MIT License
- **Usage**: x86-64 instruction decoding for the on-device AOT compiler in `jit/` (legacy internal name).

## DXVK Native 1.9.2b
- **Project**: <https://github.com/Joshua-Ashton/dxvk-native> (upstream <https://github.com/doitsujin/dxvk>)
- **License**: zlib/libpng License
- **Usage**: Direct3D 11 & DXGI translation layer over Vulkan (with Android WSI in `gfx/dxvk/`). Released `main`/v1.1.0 and the Linux host dev build only: the `modern-dxvk` v1.2.0 release does not fetch, compile or ship it in the Android APK. See `docs/DXVK_MODERN.md`.

## DXVK 2.7.1 (`modern-dxvk` branch only)
- **Project**: <https://github.com/doitsujin/dxvk>, pinned v2.7.1 commit `c3dd74be6baec53786d4e064a572185b70347a17`, fetched at build time with its pinned submodules, never committed
- **License**: zlib/libpng License (Copyright (c) 2017 Philip Rebohle, 2019 Joshua Ashton, 2019 Robin Kertels, 2023 Jeffrey Ellison)
- **Usage**: Direct3D 11, D3D10 and DXGI translation layer over Vulkan, Meson cross-build with this project's Android WSI backend. On the `modern-dxvk` branch (`dxvk-only-v2`) this is the only Android backend, `libmain.so` for every Vulkan driver with no DXVK-Native fallback; it was not in v1.1.0; CI #127 Turnip evidence is in README.md, while Qualcomm System remains unproven.

## libdisplay-info (DXVK submodule, `modern-dxvk` branch only)
- **License**: MIT License (Copyright (c) 2022 The libdisplay-info Contributors)
- **Usage**: EDID/display parsing linked into DXVK's WSI.

## Vulkan-Headers / SPIRV-Headers (DXVK submodules, `modern-dxvk` branch only)
- **License**: Apache License 2.0 OR MIT (Khronos Group); SPIRV-Headers Khronos MIT-style license
- **Usage**: Build-time headers.

## MinGW-w64 DirectX headers (DXVK native headers submodule, `modern-dxvk` branch only)
- **License**: LGPL v2.1+ for the headers themselves (`COPYING.MinGW-w64.txt` / submodule README in the fetched tree; data-structure/macro headers, using them does not make LGPL apply to this project, per LGPLv2.1 section 5)
- **Usage**: Direct3D/DXGI interface headers for the native build.

## SDL3 (3.2.12)
- **Project**: <https://github.com/libsdl-org/SDL>
- **License**: zlib License
- **Usage**: Android Activity/window lifecycle, touch/mouse/gamepad input, and audio playback (`android/`).

## `libadrenotools`
- **Project**: <https://github.com/bylaws/libadrenotools>
- **License**: BSD-2-Clause License
- **Usage**: Custom Vulkan driver loading on Android (bundled Turnip and user-imported `.zip`/`.so` drivers).

## Mesa Turnip (Freedreno Vulkan Driver)
- **Project**: Mesa 3D (<https://gitlab.freedesktop.org/mesa/mesa>) / AdrenoToolsDrivers packaging
- **License**: MIT License
- **Usage**: Optional bundled open-source Vulkan driver (`libvulkan_turnip.so`). Note: on the current test device (Adreno 825) the bundled driver falls back to the system driver; a custom Turnip v27 A8xx build is the known-good selection there.

## `stb_vorbis` / `stb`
- **Project**: <https://github.com/nothings/stb>
- **License**: MIT / Public Domain (Unlicense)
- **Usage**: Optional runtime utility headers.

## ZeroFG
- **Project**: hy300leosquizz-ctrl — <https://github.com/hy300leosquizz-ctrl/ZeroFG>
- **License**: Apache License 2.0 OR GPL-2.0-or-later (used here under Apache-2.0)
- **Usage**: Optional Vulkan frame generation (x2/x3/x4, off by default) in the DXVK presenter hook (`gfx/dxvk/zerofg_presenter.cpp`); fetched pinned at build time into `third_party/ZeroFG`, never committed. Verified generating frames on device (v1.0.2, 2026-12-13, log `sottr-log-20261213-153015`: `ZeroFG ready 960x448 format 37 x2`, 1201 generated frames). ZeroFG is historical and is not shipped in modern v1.2.0.

## Noto Sans SemiBold
- **Project**: Google Noto Fonts
- **License**: SIL Open Font License 1.1 (`android/app/src/main/assets/fonts/NotoSans-OFL.txt`)
- **Usage**: The one bundled font for all dynamic launcher labels (`android/app/src/main/assets/fonts/NotoSans-SemiBold.ttf`).

## Game Trademarks & Copyright
*Shadow of the Tomb Raider*, *Tomb Raider*, and *Lara Croft* are trademarks of Square Enix Limited. This is an independent, unofficial open-source compatibility project and is not affiliated with or endorsed by Square Enix, Eidos Montréal, Crystal Dynamics, or Nixxes. You must own a legal PC copy of the game to supply the game files.

## Screenshots & Test Device

The screenshots in `docs/screenshots/` are the project author's own device captures (2026-12-12) showing the port running on a **Redmi Turbo 4 Pro · Snapdragon 8s Gen 4 (SM8735) · Adreno 825 · 12/256 GB · Android 17**, included as proof of the port working. They depict the game for identification/documentation purposes only; no game assets are distributed in this repository.

## Win-FG / FSR1 / SGSR1 (modern v1.2.0)
- Win-FG frame generation by The412Banner (MIT), Adreno fixes credited to phforner0; replaces ZeroFG in shipped modern-dxvk builds (ZeroFG history above is historical).
- AMD FidelityFX FSR1 (MIT) and SnapdragonGameStudios SGSR1 (BSD-3-Clause); license texts in gfx/upscale/ and APK assets/licenses/.
