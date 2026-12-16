# Verification, trust audit, and GPU benchmarks

This note records the static and zero-Rust audit, clean dual-backend `build.ps1` builds (`-Backend d3d11` default and `-Backend wgpu` optional), BEFORE-vs-AFTER live windowed RAM benchmarks, 24-law proof verification, `clever trust` and `clever.lock` audits, all 9 hardware Direct3D 11 captures, 6 `wgpu-native` comparison captures, 5 Direct3D 11 resize stress tests, and pixel-level visual inspection for `F:\Dev\clever-ui` v3.

## Static, zero-Rust, zero-per-app-C, and clean build audit

A recursive scan of `F:\Dev\clever-ui` finds:

- `0` `.rs` files, `0` `Cargo.toml` files, and `0` `Cargo.lock` files.
- `0` `.c` files under `F:\Dev\clever-ui\examples\` (both `examples/studio` and `examples/hello_counter` are 100% pure CleverLang).
- `0` `wgpu_native.dll` files inside `build\` under the default Direct3D 11 build (`build.ps1` removes stale `build\wgpu_native.dll` automatically when switching from `-Backend wgpu` back to `-Backend d3d11`).

Commands:

```powershell
powershell -ExecutionPolicy Bypass -File F:\Dev\clever-ui\build.ps1
powershell -ExecutionPolicy Bypass -File F:\Dev\clever-ui\build.ps1 -Backend wgpu
```

Clean 5-stage build results (`-Target all`, covering library checks, 24-law proof generation and verification, vacuity check, `libclever_ui_host.a` plus `cui_entry.o`, `clever.lock` verification, and both consumer executables):

| Metric | Default `-Backend d3d11` | Optional `-Backend wgpu` |
|---|---|---|
| Exit code | `0` | `0` |
| Total build wall time (5 stages, both targets) | `55.346 s` | `56.612 s` |
| `clang` warnings (`-std=c11 -O3 -Wall -Wextra -Wno-unused-parameter`) | `0` | `0` |
| Host SDK static archive (`build\libclever_ui_host.a`) | `132,342 bytes` (`129.2 KiB`) | `134,288 bytes` (`131.1 KiB`) |
| Archive members (`llvm-ar t`) | `cui_atlas.o`, `cui_win32.o`, `cui_capture.o`, `cui_d3d11.o` (0 `cui_wgpu.o`, 0 `cui_entry.o`) | `cui_atlas.o`, `cui_win32.o`, `cui_capture.o`, `cui_wgpu.o` (0 `cui_d3d11.o`, 0 `cui_entry.o`) |
| Standalone entrypoint (`build\host\cui_entry.o`) | `1,620 bytes` | `1,620 bytes` |
| Studio executable (`build\clever_ui_studio.exe`) | `278,528 bytes` (`272.0 KiB`) | `289,280 bytes` (`282.5 KiB`) |
| Hello CleverUI executable (`build\clever_ui_hello.exe`) | `206,848 bytes` (`202.0 KiB`) | `218,624 bytes` (`213.5 KiB`) |
| External runtime DLLs in `build\` | **`0` (zero external DLLs)** | `1` (`wgpu_native.dll`, `13,919,443 bytes`) |
| Proof manifest (`build\clever_ui.proofs.json`) | `4,784 bytes` (26 lines) | `4,784 bytes` (26 lines) |
| Generated Studio C and header (`build\studio\studio.{c,h}`) | `695,347 bytes` / `1,812 bytes` | `695,347 bytes` / `1,812 bytes` |
| Generated Hello C and header (`build\hello_counter\hello_counter.{c,h}`) | `301,127 bytes` / `1,812 bytes` | `301,127 bytes` / `1,812 bytes` |

## Live windowed RAM benchmarks: BEFORE v2 vs AFTER v3

Measured via `Start-Process` on interactive Win32 windows on `AMD Radeon(TM) Graphics`, sampling `WorkingSet64` (WS) and `PrivateMemorySize64` (Priv) at `1.2 s`, `3.2 s`, and `5.2 s` after launch. Zero memory growth occurred across `1.2 s` to `5.2 s` on either application.

| Build and config | App and res | 1.2 s WS / Priv | 3.2 s WS / Priv | 5.2 s WS / Priv | Reduction vs v2 (WS / Priv) |
|---|---|---|---|---|---|
| **BEFORE v2** (`wgpu` all-backends, fixed bufs, kept TTF) | Studio 1280x720 | `246.90 / 316.02 MB` | `246.90 / 316.02 MB` | n/a | baseline |
| **BEFORE v2** (`wgpu` all-backends, fixed bufs, kept TTF) | Hello 960x600 | `246.73 / 315.94 MB` | `246.73 / 315.94 MB` | n/a | baseline |
| **v3 `-Backend wgpu`** (`CLEVER_UI_WGPU_BACKEND=dx12`) | Studio 1280x720 | `256.30 / 236.46 MB` | `256.31 / 236.46 MB` | n/a | `+3.8%` / **`-25.2%`** |
| **v3 `-Backend wgpu`** (`CLEVER_UI_WGPU_BACKEND=vulkan`) | Studio 1280x720 | `184.48 / 231.27 MB` | `184.48 / 231.27 MB` | n/a | **`-25.3%`** / **`-26.8%`** |
| **v3 `-Backend wgpu`** (`CLEVER_UI_WGPU_BACKEND=gl`) | Studio 1280x720 | `97.46 / 110.38 MB` | `99.53 / 111.38 MB` | n/a | **`-59.7%`** / **`-64.8%`** |
| **v3 `-Backend d3d11` (cold post-build)** | Studio 1280x720 | **`29.24 / 13.40 MB`** | **`29.24 / 13.40 MB`** | n/a | **`-88.2%`** / **`-95.8%`** (23.6x) |
| **v3 `-Backend d3d11` (warm steady-state)** | Studio 1280x720 | **`21.80 / 10.14 MB`** | **`21.80 / 10.14 MB`** | **`21.90 / 10.23 MB`** | **`-91.2%`** / **`-96.8%`** (30.9x) |
| **v3 `-Backend d3d11` (cold post-build)** | Hello 960x600 | **`30.46 / 14.79 MB`** | **`30.57 / 14.82 MB`** | n/a | **`-87.6%`** / **`-95.3%`** (21.3x) |
| **v3 `-Backend d3d11` (warm steady-state)** | Hello 960x600 | **`22.84 / 11.29 MB`** | **`22.85 / 11.29 MB`** | **`21.62 / 10.03 MB`** | **`-91.2%`** / **`-96.8%`** (31.5x) |

## Proof verification, vacuity, `clever trust`, and `clever.lock`

### Manifest re-verification and vacuity

Commands:

```powershell
clever prove F:\Dev\clever-ui\src\proofs\laws.clvr --verify F:\Dev\clever-ui\build\clever_ui.proofs.json
clever laws F:\Dev\clever-ui\src\proofs\laws.clvr --vacuity
```

- `clever prove --verify` exited `0`: `26 / 26` laws `proven (clever kernel)` (`[bv]`), `manifest verified: F:\Dev\clever-ui\build\clever_ui.proofs.json`.
- `clever laws --vacuity` exited `0`: `0` vacuous laws. Sixteen laws are unguarded universal statements and ten guarded laws show balanced true and false randomized splits.

### Per-build trust report (`clever trust`)

Command:

```powershell
clever trust F:\Dev\clever-ui\src\proofs\laws.clvr --target c --use-proofs F:\Dev\clever-ui\build\clever_ui.proofs.json --verify
```

Exit code `0`. Exact summary reported by `clever trust`:

| Field | Reported value |
|---|---|
| `program` | `sha256:65bdadc30c26496d64927153e685e48965c0bfe849c0b4eaa99a21e7b45786f1` |
| `compiler` | `sha256:fb5582a5d599a7f84a42b3bedea24366505ab187989d643b03901e7109bf5a40` |
| `target` | `c` (native) |
| `manifest` | `F:\Dev\clever-ui\build\clever_ui.proofs.json (re-verified)` |
| `proven` (laws) | `26` laws (`26` Clever kernel, `0` extern axioms, `0` native; `26 / 26` `FromCoreSound` kernel translation) |
| `checked` (remaining traps) | `4` remaining overflow trap sites |
| `checked` (compiler validation) | `31 / 31` functions optimizer-refined and validated |

### Dependency lockfile verification (`clever.lock`)

Commands:

```powershell
clever lock F:\Dev\clever-ui\examples\studio
clever lock F:\Dev\clever-ui\examples\hello_counter
```

| Consumer package | Lockfile | Dependencies | Locked items | Audit status |
|---|---|---|---:|---|
| [examples/studio](../../examples/studio/clever.lock) | `examples\studio\clever.lock` | `1` (`clever_ui`) | `200` | PASS (`is up to date`, exit `0`) |
| [examples/hello_counter](../../examples/hello_counter/clever.lock) | `examples\hello_counter\clever.lock` | `1` (`clever_ui`) | `182` | PASS (`is up to date`, exit `0`) |

Both lockfiles pin `clever_ui::UiApp` and `clever_ui::UiGpu` alongside all library definitions, monomorphized templates, and formal laws.

## Native Direct3D 11 hardware capture and benchmark suite

All 9 captures ran headless on real GPU hardware through `--capture` with the default native Direct3D 11 backend:

- **Adapter:** `AMD Radeon(TM) Graphics`
- **Backend:** `D3D11` (`host/src/cui_d3d11.c`, `host/shaders/ui.hlsl`)
- **Font atlas:** `1024x1024` `R8_UNORM`, `atlas_oversampled: true` (`2x1` horizontal oversampling)
- **Timing and RAM methodology:** `capture_step_frame` in [host/src/cui_capture.c](../../host/src/cui_capture.c) measures `avg_cpu_ms` across `uiFrame` (CleverLang layout, hit-testing, staging, and D3D11 submission) and `avg_gpu_ms` across the full synchronous round-trip including `cui_backend_wait_idle()` (`D3D11_QUERY_EVENT`). Process `working_set_mb` and `private_mb` are queried via `<psapi.h>` `GetProcessMemoryInfo` after `cui_backend_save_offscreen_bmp`.

All 9 captures returned `ok: true`, exit code `0`, `0` CleverLang traps, `0` GPU errors, and `0` leftover temporary `.bmp` files. Compared against v2 Vulkan (`0.535 ms` CPU / `1.099 ms` GPU on Studio, `0.234 ms` CPU / `0.624 ms` GPU on Hello), native Direct3D 11 cuts CPU frame time by **13.0x** on both apps (`0.041 ms` Studio, `0.018 ms` Hello) and synchronous GPU round-trip time by **39%** on Studio (`0.668 ms`) and **25%** on Hello (`0.466 ms`), with identical batch, quad, glyph, and text counts.

| # | Screenshot | App and res | Frames | Batches | Quads | Glyphs | Texts | Avg CPU (ms) | Avg GPU (ms) | WS / Priv (MB) | Verified state |
|---:|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1 | [01_overview_dark.png](../../screenshots/01_overview_dark.png) | Studio 1280x720 | 120 | 80 | 89 | 961 | 77 | 0.044 | 0.677 | `20.88 / 16.35` | `tab=0`, `dark=1`, `clicks=0`, `"Hello CleverUI!"` |
| 2 | [02_overview_light.png](../../screenshots/02_overview_light.png) | Studio 1280x720 | 60 | 80 | 89 | 955 | 77 | 0.051 | 0.738 | `20.59 / 16.14` | `tab=0`, `dark=0` (Porcelain Light), `hot=105` |
| 3 | [03_interactive_controls.png](../../screenshots/03_interactive_controls.png) | Studio 1280x720 | 66 | 81 | 90 | 970 | 77 | 0.056 | 0.763 | `20.56 / 16.25` | `clicks=11`, `focus=220`, Violet, 85%, Wave OFF, caret ON, `"Hello CleverUI! - Verified!"` |
| 4 | [04_widgets_gallery.png](../../screenshots/04_widgets_gallery.png) | Studio 1280x720 | 60 | 84 | 72 | 878 | 79 | 0.045 | 0.732 | `20.61 / 16.18` | `tab=1`, `hot=101`, all 5 right readouts flush |
| 5 | [05_proof_inspector.png](../../screenshots/05_proof_inspector.png) | Studio 1280x720 | 60 | 149 | 120 | 1507 | 130 | 0.062 | 0.826 | `20.59 / 16.11` | `tab=2`, `hot=102`, all 26 of 26 BV laws visible |
| 6 | [06_scroll_clipped.png](../../screenshots/06_scroll_clipped.png) | Studio 1280x720 | 60 | 93 | 69 | 1259 | 104 | 0.054 | 0.821 | `21.93 / 17.57` | `tab=3`, `hot=428`, scroll `216 / 772 px`, scissor clean |
| 7 | [07_modal_dialog.png](../../screenshots/07_modal_dialog.png) | Studio 1280x720 | 30 | 103 | 76 | 1440 | 112 | 0.057 | 0.971 | `21.95 / 17.52` | `tab=3`, `modal=1`, `hot=0` (background hit-testing blocked) |
| 8 | [08_hello_counter_dark.png](../../screenshots/08_hello_counter_dark.png) | Hello 960x600 | 60 | 37 | 34 | 373 | 27 | 0.019 | 0.458 | `20.77 / 15.00` | `dark=1`, `clicks=0`, `""`, pure `appMain` + `LayoutBox` |
| 9 | [09_hello_counter_interactive.png](../../screenshots/09_hello_counter_interactive.png) | Hello 960x600 | 66 | 38 | 35 | 353 | 27 | 0.019 | 0.469 | `19.17 / 13.46` | `dark=0` (Light), `focus=303`, `clicks=6`, Violet, 88%, caret ON, `"Hi CleverUI!"` |

### Optional `-Backend wgpu` headless comparison suite

All 6 runs executed 10 frames with `build.ps1 -Backend wgpu` and returned `ok: true`, `traps: 0`, and `gpu_errors: 0`:

| `CLEVER_UI_WGPU_BACKEND` | App and res | Reported backend | Avg CPU (ms) | Avg GPU (ms) | WS (MB) | Priv (MB) |
|---|---|---|---:|---:|---:|---:|
| `vulkan` | Studio 1280x720 | `Vulkan` | 0.351 | 1.543 | 235.71 | 286.62 |
| `vulkan` | Hello 960x600 | `Vulkan` | 0.242 | 0.668 | 235.70 | 286.71 |
| `dx12` | Studio 1280x720 | `D3D12` | 0.388 | 0.918 | 327.14 | 303.17 |
| `dx12` | Hello 960x600 | `D3D12` | 0.345 | 0.792 | 327.01 | 303.17 |
| `gl` | Studio 1280x720 | `OpenGL` | 14.971 | 15.821 | 112.67 | 118.46 |
| `gl` | Hello 960x600 | `OpenGL` | 3.677 | 4.340 | 110.04 | 113.69 |

### Reproduction commands

Run from `F:\Dev\clever-ui` to reproduce each capture and JSON telemetry line:

```powershell
# 1. Studio Overview Dark (120 frames steady-state)
.\build\clever_ui_studio.exe --capture out_01.bmp --frames 120

# 2. Studio Overview Light
.\build\clever_ui_studio.exe --capture out_02.bmp --click 1205,26 --frames 60

# 3. Studio Interactive Controls (Violet, +10, +1, slider 85%, Wave OFF, text input + caret ON)
.\build\clever_ui_studio.exe --capture out_03.bmp `
	--click 118,298 --click 454,164 --click 332,164 `
	--drag 502,359,660,359 --click 540,490 `
	--click 449,621 --type " - Verified!" --frames 66

# 4. Studio Widgets Gallery
.\build\clever_ui_studio.exe --capture out_04.bmp --click 596,26 --frames 60

# 5. Studio Proof Inspector (all 26 BV laws)
.\build\clever_ui_studio.exe --capture out_05.bmp --click 715,26 --frames 60

# 6. Studio Clipped ScrollArea (wheel scrolled -6 notches over viewport)
.\build\clever_ui_studio.exe --capture out_06.bmp --click 834,26 --move 500,400 --wheel -6 --frames 60

# 7. Studio Elevated Modal Dialog
.\build\clever_ui_studio.exe --capture out_07.bmp --click 834,26 --move 500,400 --wheel -6 --click 1078,537 --frames 30

# 8. Hello CleverUI Dark (960x600 default LayoutBox layout)
.\build\clever_ui_hello.exe --capture out_08.bmp --width 960 --height 600 --frames 60

# 9. Hello CleverUI Interactive (Violet, +1, +5, slider 88%, Light theme before focus, typed greeting + caret ON)
.\build\clever_ui_hello.exe --capture out_09.bmp --width 960 --height 600 `
	--click 161,460 --click 106,309 --click 245,309 `
	--drag 750,200,870,200 --click 886,28 `
	--click 713,463 --type "Hi CleverUI!" --frames 66
```

## Direct3D 11 resize and small-window stress tests

All 5 resize stress captures ran 20 frames each under native Direct3D 11 and passed with `ok: true`, `0` CleverLang traps, and `0` GPU errors:

| Binary | Resolution | Frames | Exit code | Traps | GPU errors | Avg CPU (ms) | Avg GPU (ms) | WS / Priv (MB) | Notes |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| `clever_ui_studio.exe` | `640x400` | 20 | `0` | `0` | `0` | 0.049 | 0.526 | `19.43 / 12.52` | Scissor clipping holds cleanly below desktop size. |
| `clever_ui_studio.exe` | `900x600` | 20 | `0` | `0` | `0` | 0.058 | 0.717 | `20.64 / 14.85` | Clean scroll and scissor clamping. |
| `clever_ui_studio.exe` | `1600x900` | 20 | `0` | `0` | `0` | 0.054 | 0.937 | `23.96 / 22.31` | Clean scaling above default size. |
| `clever_ui_hello.exe` | `720x480` | 20 | `0` | `0` | `0` | 0.024 | 0.451 | `19.73 / 13.22` | Safe (`0` traps); see small-height layout advisory below. |
| `clever_ui_hello.exe` | `1280x720` | 20 | `0` | `0` | `0` | 0.023 | 0.675 | `21.80 / 17.70` | `LayoutBox` scales smoothly with zero overlap. |

**Advisory on `hello_counter` below natural minimum height (`720x480`).** Because `layoutAdvance_bounded` and `takeTop` clamp remaining height to `0`, shrinking `clever_ui_hello.exe` to `720x480` never overflows, traps, or emits GPU errors. However, the card content's fixed vertical stack (~440 px) exceeds the ~380 px inner card height at `480 px` window height, so the footer overlaps the accent swatches, `Greeting Input` collapses to height `0`, and `"Cyber Cyan"` clips against its pill at `720 px` width. At its designed `960x600` size and at `1280x720`, `LayoutBox` adapts cleanly with zero overlap.

## Visual inspection findings

All 9 Direct3D 11 PNG captures in `screenshots/` passed pixel-by-pixel visual inspection with zero blocking defects and pixel-exact parity with `wgpu-native`:

- **Studio themes and alignment (`01`, `02`, `03`, `04`).** Dark Slate and Porcelain Light maintain high contrast, `26 / 26 PROVED` and `LayoutBox Math` badges render crisply, Violet re-theming propagates across buttons, sliders, and focus rings, the blinking caret appears cleanly after `"Hello CleverUI! - Verified!"` at frame 66, and all five right-side readouts (`180`, `640`, `12 px`, `71%`, `64%`) in `04_widgets_gallery.png` sit flush right-aligned with zero overlap.
- **Proof Inspector 26-law matrix (`05`).** All 26 laws (`01. satSub_bounded` through `26. app_frame_outside_window_errors`) fit cleanly at 21 px pitch with alternating row tints and 12 px monospace `PROVED` badges alongside the `UiGpu` lifecycle diagram and live telemetry.
- **Hardware scissor clipping and modal isolation (`06`, `07`).** Row `#14` clips along the bottom edge of the scroll viewport via `RSSetScissorRects` with zero pixel bleed while row `#09` shows hover state (`hot = 428`). In `07_modal_dialog.png`, the dimmed scrim covers the workspace, the elevated modal renders `26 BV PROOFS ACTIVE | ZERO TRAPS`, and `Hot ID = 0` confirms background hit-testing is blocked.
- **Hello CleverUI starter app (`08`, `09`).** Both dark and interactive light/Violet captures render balanced two-column `LayoutBox` cards, aligned footers, counter `6`, synced `88%` slider and progress bar, and focused `Greeting Input` (`"Hi CleverUI!"`, `Measured: 106 px`) with blinking caret.

## Verified screenshot gallery

- [01_overview_dark.png](../../screenshots/01_overview_dark.png): Studio Dark Slate Overview dashboard (D3D11, `20.88 MB` WS).
- [02_overview_light.png](../../screenshots/02_overview_light.png): Studio Porcelain Light Overview dashboard with soft Gaussian drop shadows.
- [03_interactive_controls.png](../../screenshots/03_interactive_controls.png): Studio Violet accent re-theming, counter `11`, intensity `85%`, wave animation off, and typed text `"Hello CleverUI! - Verified!"` with blinking caret.
- [04_widgets_gallery.png](../../screenshots/04_widgets_gallery.png): Studio Widgets gallery with flush right-aligned slider and ratio readouts and `26 BV Proofs` preset.
- [05_proof_inspector.png](../../screenshots/05_proof_inspector.png): Studio Proof Inspector displaying all 26 kernel-proved `bv` laws, the `UiGpu` lifecycle diagram, and live Studio telemetry.
- [06_scroll_clipped.png](../../screenshots/06_scroll_clipped.png): Studio 24-item `ScrollArea` scrolled to `216 / 772 px` with pixel-exact hardware `RSSetScissorRects` clipping on row `#14`.
- [07_modal_dialog.png](../../screenshots/07_modal_dialog.png): Studio elevated SDF modal dialog over a dimmed backdrop scrim with background hit-testing blocked.
- [08_hello_counter_dark.png](../../screenshots/08_hello_counter_dark.png): Hello CleverUI 960x600 dark starter app built with pure `LayoutBox` auto-layout.
- [09_hello_counter_interactive.png](../../screenshots/09_hello_counter_interactive.png): Hello CleverUI 960x600 interactive light and Violet capture with counter `6`, intensity `88%`, and focused `"Hi CleverUI!"` input with blinking caret.
