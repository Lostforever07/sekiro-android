# DXVK only: 2.7.1 for every driver (`dxvk-only-v2`)

## v1.2.0 (2026-12-16) — modern DXVK 2.7.1 release

**Only DXVK 2.7.1, with no DXVK-Native fallback.** The launcher driver setting chooses the Vulkan driver only. This is still **on-device precompiled AOT only**: your phone precompiles your own legal PC copy before the game starts, with no JIT during gameplay. Clean APK, loggers off, bring your own game — no game files, AOT cache, or saves included. Saves stay in private app storage (`data/data`); in-place updates keep them, uninstalling deletes them.

- Real SOTTR registry Low/Balanced/High presets and individual graphics switches; AA Off/SMAA/TAA, Motion Blur, Depth of Field, resolution scale, actual-pixel render sizes, and 30/60/90/120 frame-rate caps.
- **Win-FG x2** replaces ZeroFG, with an honest measured HUD (successful presents only; real and output FPS measured in the same window, never arithmetic). **SGSR1 / FSR1** spatial upscaling plus Sharpen. No fake FSR2/FSR3 label.
- Language selection, external mouse, launcher gamepad navigation, native/Classic touch, and heavy-actions-only rumble.
- **Issue #2 code fix:** hardware pads no longer mirror buttons to keyboard keys, so B is XInput/WGI only instead of also sending Esc. Android L2/R2 keys and trigger axes are merged independently into XInput/WGI alongside SDL analog triggers. Rappel is LT **or** RT, not an LT+RT chord.
- Device evidence before release (CI #127, Redmi Turbo 4 Pro / Adreno 825, imported Turnip, 1560×720 Balanced/TAA): Win-FG + SGSR1 ACTIVE, 4,800 real input presents → 9,595 output, fallback 0, Lara clean in the tested scenes; screenshots 21→42 FPS at GPU 98% and a heavy scene 12→24 FPS. Real gameplay was roughly 12–25 FPS at those pixels/settings. The author also played the CI #131 input-fix build before this release; no log or settings from that session are claimed here.

**Known issues / unproven:** heat is not solved and the game is GPU-bound. DXVK 2.7.1 on the Qualcomm System driver and the same-scene Win-FG/Upscaling OFF baseline are still unproven, so imported Turnip is the tested route. FSR1 look/cost, other phones/pads/game versions, and long-session stability need reports. AYN Thor confirmation for issue #2 is still pending. A later named AOT miss is possible; report the exported log only, never game files, saves, or caches. Loggers are off in the release (DXVK none, routine proof/diagnostics gated by `W64_LOG=1`; crash/fatal/backtrace, fatal AOT miss, launch identity/diagnostic header and sparse failures kept).

Credits: forked/adapted from **zwaetschge's** `resident-evil-2-android` runtime; **DXVK**; Win-FG by **The412Banner**; **AMD FidelityFX** FSR1; **SnapdragonGameStudios/Qualcomm** SGSR1. Licenses are listed in `THIRD_PARTY_NOTICES.md`.

## dxvk-only-v2 history (2026-12-15)

CI #122 (`dxvk-only-v1`, 3.2.1) on System Qualcomm Adreno 825
(driver 0.800.75): logos rendered, then hang at 0 FPS — 8 graphics
pipelines failed `-13` and submissions returned
`VK_ERROR_DEVICE_LOST`. ZeroFG x2 was on (hook active, failures
preceded ZeroFG-ready), so that was not a clean ZeroFG-off test.
Turnip was running per the user; purple-Lara status in CI #122 is
unknown. Per the user ("whichever renders graphics correctly", no
DXVK-Native fallback), this branch is now **only DXVK 2.7.1**
(pinned `c3dd74be6baec53786d4e064a572185b70347a17`, legacy dxbc
compiler; 3.0/3.1 share the 3.x core, no loops). 2.7.1 has **no**
on-disk DXVK shader/state/pipeline cache — `dxvk271` is a per-driver
namespace only. `d3d11.floatControls=False` +
`invariantPosition=False` are written by libmain (option exists in
2.7.1, so no 3.x float patch). `VK_KHR_pipeline_library` is made
optional: System has `khrPipelineLibrary=0`/GPL unsupported, and in
c3dd74b every graphics-library path is GPL-gated while compute uses
no library flag; log marker `dxvk-only-v2 pipeline-library khr=`.
Unproven on device. Test: System ZeroFG OFF same scene, then Turnip
ZeroFG OFF, then ZeroFG only if rendering works.

The v1 text below is history for CI #119-#122.

Branch `modern-dxvk`, a **branch test build, not a release**. The
released v1.1.0 on `main` is DXVK-Native 1.9.2b for every driver, and
nothing here changes that. CI green is not device proof, and
`dxvk-only-v1` itself has never run on a phone yet.

**User correction (2026-12-15), superseding the dual design:** "no fall
back to dxvk native" / "Only dxvk". This branch therefore builds
**only** modern DXVK 3.2.1 (pinned
`83247ae03db742faee609d31619a86dcdbfe0a3e`): one game library,
`libmain.so`, loaded for System / Auto / bundled Turnip / imported
custom drivers alike. The launcher driver setting chooses the Vulkan
driver only. There is no DXVK-Native library, no backend selection, no
launch probe and no experimental System switch in the APK — CI checks
that `libmain19.so` and `libvkpreflight.so` are absent. The Android
build does not fetch or compile DXVK 1.9 at all (the ZeroFG presenter
under `gfx/dxvk/` includes Vulkan + ZeroFG headers only, no 1.9 header
or symbol, and is compiled straight into `libmain`); only the Linux
host dev build still fetches its own 1.9 copy.

## What the evidence actually is

**CI #119 (`dual-dxvk-v1`, `943a2d4`) on the SOTTR test phone:**

- **System driver worked** — but that was DXVK-Native 1.9, ZeroFG x2
  included. **Modern DXVK on the SOTTR System driver is unproven.**
  ROTTR evidence stays ROTTR only, and it is a warning: 3.2.1 renders
  there on an imported Turnip 27 but shows a black scene on the
  Qualcomm System driver of the same phone, after the signed-zero
  float-controls and opaque-present-alpha fixes. System here may be
  black; that is exactly what the first device test settles.
- **Imported n-plus-turnip-V11 (Mesa 26.3.2) crashed on modern**,
  twice: DXVK skipped the only device because
  `VK_KHR_load_store_op_none` was missing, there were no adapters, and
  factory creation crashed on the null factory.
- **Imported Mesa Turnip v27 r2 A8xx renders gameplay on modern**,
  ZeroFG x2 generating, world mostly normal — but **Lara is
  purple/magenta**. Cause unproven (below).

**CI #120 (`dual-dxvk-v2`, superseded)** built fine, DXVK 3.2.1 +
`dxvk-modern-v6` included, and failed only at artifact verify (the
probe's borrowed-driver symbol was not exported). The probe is deleted
now, so that failure mode is gone; v2 never ran on a phone.

No FPS promise. The v1.1.0 device sample is GPU-bound (28 FPS, CPU
43%, GPU 97%, battery 39 °C at 540p/low/60, ZeroFG off), so modern
DXVK cannot repeal the GPU budget, and heat is unresolved either way.
This branch is also not the issue #1 fix: the reporter confirmed the
System-driver glitches are gone on v1.1.0.

## Driver selection and unsupported drivers

Candidate/env resolution is unchanged from v1.1.0/CI #119: the launcher
intent wins and says exactly `custom`, with dir/lib, only when
`VulkanDriverManager.findSelected()` resolved a real import; without
an intent extra the saved selection is resolved the same way; a stale
`custom:<deleted>` pref means Auto. Native code then does what it
always did — Auto picks bundled Turnip only on the known Adreno cases,
a custom/bundled driver must pass the adapter probe, and a failed
probe falls back to the **System driver** (driver fallback, loudly
logged; there is no backend fallback). A custom launch does not query
the System driver first.

An unsupported driver is now DXVK's own loud failure, with no probe in
front of it:

- **`dxvk-modern-v6`** patches DXVK to accept the
  `VK_EXT_load_store_op_none` alias when the KHR name is absent
  (identical semantics; logs `dxvk-modern-v6 load-store-op-none
  choice=...`) and to retry the singleton after a throwing
  construction instead of returning null forever.
- DXVK's info log (temporary, below) says `Found device:` or
  `Skipping: <reason>` / no adapters in the exported log.
- The **factory guard** turns a failed/empty `CreateDXGIFactory1`
  into a loud `E_FAIL` naming backend, selected and actual driver —
  never the CI #119 null crash, never a silent exit.

Residual, stated plainly: the game may still exit on that `E_FAIL`, and
a driver that crashes inside its own enumeration still crashes. That
is the price of DXVK-only; the way out is another driver or v1.1.0.

Every launch logs `[driver] dxvk-only-v1 backend=dxvk-3.2.1
driver=<mode> actual=<key> shader-cache=<path>` (runtime.log and
`last_diag.txt`, shown in the diagnostic header).

## Purple Lara: cause unproven

The only research-backed change in `dxvk-only-v1` is **not writing
`d3d11.relaxedBarriers = True`** in the modern `dxvk.conf`: True was an
RE2-fork/1.9 carryover, the upstream default is False, upstream warns
True can cause rendering issues, there is no SOTTR profile asking for
it, and ROTTR modern runs the default. That removes an unjustified
correctness risk; it is **NOT a claimed purple fix**. `disableMsaa`,
GPL and float controls stay as they are; no swizzle hacks, no toggles.
Test ZeroFG **off**, same scene, first. If purple persists, the next
step is a diagnostic build (GPL off + resource census), not another
guess.

## Caches

Per **actual** driver, set natively after driver resolution (only
native code knows what Auto picked or whether a probe fell back):
`user/dxvk_cache/<key>/dxvk321/`, where key is `system`,
`bundled-turnip` or `custom-<import-id>` (the dual-era custom path, so
that cache survives; re-importing a driver gets a fresh one).
System and Auto-that-picked-System share the System cache because the
same driver ran; a cache is never shared across drivers. That tree is
already counted and wiped by Clear Cache. **The first launch per
driver recompiles shaders/pipelines** — judge smoothness on a second
launch. The Mesa shader cache keeps its existing v1.1.0 behaviour (one
shared `cacheDir/mesa_cache`, set before any driver opens); only the
DXVK cache is per-driver, and no texture/cache fix is claimed.

## Switches and logging

- **Async / cache perf switches are only partial on 3.2.1** (no
  `DXVK_ASYNC`, no state cache, no `VkPipelineCache`; logged loudly at
  launch). Do not A/B-claim them.
- **Info-level DXVK logging is temporary**, because device
  compatibility is `Logger::info` in 3.2.1 and, with no fallback, an
  unsupported driver must explain itself in the exported log. It comes
  back down before any release.
- **ZeroFG** is wired through the DXVK loader GIPA trampoline and
  generated at x2 on the CI #119 Turnip v27 modern launch;
  generated-frame counters are the proof, not feel or HUD alone.

Graphics settings, resolution, AOT-only, saves, touch and rumble are
the same code as v1.1.0; the intended differences are the D3D11→Vulkan
layer, its per-driver cache, and the `relaxedBarriers` default.

## Device test sequence

Same scene and same settings for every step (note them; saved settings
silently override defaults). Return the exported log plus a HUD
screenshot — FPS, CPU, GPU, battery temperature — for each step.

1. **System Vulkan, ZeroFG off** — the new, unproven combination
   (ROTTR was black here). Confirm `dxvk-only-v1 ... driver=system
   actual=system`, `Found device:` and whether the scene renders at
   all. First launch compiles the System cache; measure the second.
2. **Imported Mesa Turnip v27 r2 A8xx, ZeroFG off**, same scene as the
   purple screenshot. Purple gone or not is evidence about
   `relaxedBarriers`, not a promised fix; screenshot + log either way.
3. **Imported n-plus-turnip-V11 (Mesa 26.3.2), ZeroFG off** — the
   CI #119 crash driver. Either it renders (EXT alias, `choice=` line
   in the log) or it fails loudly (`Skipping:` + factory `E_FAIL`, game
   may exit). The null-factory crash means this build failed.
4. **Only if a step renders: that driver, ZeroFG x2** — proof is the
   generated-frame counter, then same-scene HUD numbers.

Until that exists, this branch has no performance or visual claim.

## DXVK version choice (2026-12-15 research)

Keep **3.2.1** for the first SOTTR System test: SOTTR System modern is still untested, and 3.0.2/3.1.1 share the same dxbc-spirv shader compiler and Vulkan 1.4-era requirements as 3.2.1, minus later upload/Turnip fixes, so they would be serial guess builds. If System 3.2.1 is black or materially glitched, the next and only meaningful version step is **2.7.1** (legacy DXBC translator, `d3d11.floatControls` option, load_store_op_none optional; still dynamic rendering and optional GPL, hard-requires `VK_KHR_pipeline_library`, medium patch-port effort). No 3.0/3.1 loops, no DXVK-Native fallback on this branch, and 2.7.1 is not promised correct.
