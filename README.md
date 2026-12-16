# CleverUI

CleverUI is a modular, formally verified immediate-mode desktop UI library for CleverLang (`package clever_ui`), paired with a pure-C11 dual-backend GPU host SDK (`host/`, `build/libclever_ui_host.a`, `build/host/cui_entry.o`). Standalone consumer applications ([examples/hello_counter](examples/hello_counter/src/hello_counter.clvr) and [examples/studio](examples/studio/src/studio.clvr)) are 100% pure CleverLang with zero per-app `main.c` files. The repository contains zero Rust source files, requires no Cargo toolchain, and ships zero external DLLs on its default Windows Direct3D 11 backend.

![CleverUI Studio default dark overview](screenshots/01_overview_dark.png)

## Highlights

- **App-owned Pure-CleverLang entrypoints (`appMain`, zero `main.c`).** Just like `egui`/`eframe`, a standalone CleverUI app needs only `clever.toml` and `src/*.clvr` exporting `appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`. Your app opens its window via `app.openWindow(...)`, keeps state in normal typed CleverLang variables (zero raw `mem[]` buffers required), and drives `while (app.nextFrame()) { app.frame(...) { ui, g -> ... } }`. Linking `build/host/cui_entry.o` provides a 25-line C `main()` trampoline; C and C++ embedders can omit `cui_entry.o`, link `build/libclever_ui_host.a` alone, and invoke `appMain` or `cui_host_run()` through [host/include/clever_ui_host.h](host/include/clever_ui_host.h).
- **Ultra-low-RAM dual-backend GPU host (`316.0 MB` to `~11 MB` private RAM, `-96.4%`).** The default native Direct3D 11 backend ([host/src/cui_d3d11.c](host/src/cui_d3d11.c), [host/shaders/ui.hlsl](host/shaders/ui.hlsl)) runs live windowed apps at `~22.9 MB` Working Set and `~11.2 MB` Private RAM, compiles into self-contained `279,040`-byte (Studio) and `214,016`-byte (Hello) executables with zero external DLLs, and averages `0.044 ms` CPU and `0.677 ms` synchronous GPU time on Studio (1280x720) and `0.019 ms` CPU and `0.458 ms` GPU on Hello (960x600). The memory-optimized `-Backend wgpu` backend ([host/src/cui_wgpu.c](host/src/cui_wgpu.c), [host/shaders/ui.wgsl](host/shaders/ui.wgsl)) remains supported with single-backend selection via `CLEVER_UI_WGPU_BACKEND=gl|vulkan|dx12`.
- **Reusable CleverLang UI package.** Consumer apps declare `clever_ui = { path = "../.." }` in `clever.toml` and write `import clever_ui.*` (or import individual submodules under `src/math/`, `src/gpu/`, `src/theme/`, `src/core/`, `src/widgets/`, and `src/app/`). Second-class `&mut` borrows and zero-cost template receiver lambdas (`(&mut Ui).(&mut UiGpu, &mut LayoutBox) -> Unit`) compose cards, panels, columns, rows, and scroll areas with zero heap allocation per frame.
- **Verified `LayoutBox` auto-layout.** `ui.viewportBox`, `inset`, `takeTop`, `takeLeft`, `splitH`, `splitV`, `gridCell`, and `ui.cardBox` compute responsive coordinates from pure unsigned layout math instead of hard-coded pixel offsets.
- **26 of 26 machine-checked safety laws.** `clever prove` checks all 26 `proof by bv` laws in [src/proofs/laws.clvr](src/proofs/laws.clvr) through CleverLang's bit-vector SAT and LRAT kernel with zero Lean fallbacks, zero extern axioms, and zero vacuous preconditions.
- **GPUI-style SDF and TrueType rendering.** Both Direct3D 11 and `wgpu-native` backends execute identical analytic signed-distance-field rounded-rect math (1 px anti-aliasing, vertical gradients, Porter-Duff OVER inner borders, Gaussian drop shadows) and a `1024x1024` `R8Unorm` `stb_truetype.h` atlas (`Segoe UI` and `Cascadia Mono`, `2x1` oversampled across 9 baked sizes with pre-baked 95x95 ASCII kerning and immediate TTF release), merged in painter's order with hardware scissor clipping.

## Before and after: v2 (`wgpu-native`) vs current (`appMain` + native D3D11 default)

Measured on AMD Radeon(TM) Graphics (`build.ps1`, zero CleverLang traps, zero GPU errors). Live RAM comes from windowed `Start-Process` steady-state measurements; frame times come from headless synchronous `--capture` telemetry.

| Metric | Studio v2 (`wgpu` Vulkan) | Studio (`appMain` + D3D11) | Hello v2 (`wgpu` Vulkan) | Hello (`appMain` + D3D11) | Change |
|---|---:|---:|---:|---:|---|
| Live Private RAM | `316.02 MB` | **`11.36 MB`** | `315.94 MB` | **`11.17 MB`** | **`-96.4%` (~28x lower)** |
| Live Working Set RAM | `246.90 MB` | **`22.94 MB`** | `246.73 MB` | **`22.85 MB`** | **`-90.7%` (~11x lower)** |
| Avg CPU frame time | `0.535 ms` | **`0.044 ms`** | `0.234 ms` | **`0.019 ms`** | **`12.2x` faster** |
| Avg GPU round-trip time | `1.099 ms` | **`0.677 ms`** | `0.624 ms` | **`0.458 ms`** | **`38%` / `27%` faster** |
| Executable size | `284,672 B` | **`279,040 B`** | `213,504 B` | **`214,016 B`** | Self-contained + **0 DLLs** |
| External runtime DLLs | `1` (`13.9 MB` `wgpu_native.dll`) | **`0`** | `1` (`13.9 MB` `wgpu_native.dll`) | **`0`** | **Zero DLLs** |
| Per-app C boilerplate | `17`-line `main.c` | **`0` lines** | `17`-line `main.c` | **`0` lines** | **100% pure `.clvr`** |

See [docs/notes/04-verification-and-benchmarks.md](docs/notes/04-verification-and-benchmarks.md) for the full live RAM breakdown across cold/warm D3D11 and `wgpu` (`vulkan`, `dx12`, `gl`), plus all 9 hardware captures and 5 resize stress tests.

## Architecture

```mermaid
flowchart LR
	A["examples/* (pure .clvr: hello_counter, studio)"] --> B["clever_ui package (src/*)"]
	B --> C["host/ C11 SDK (libclever_ui_host.a + cui_entry.o)"]
	C --> D1["Direct3D 11 default (cui_d3d11.c + ui.hlsl, 0 DLLs)"]
	C --> D2["wgpu-native v29 optional (cui_wgpu.c + ui.wgsl)"]
```

Consumer apps live in their own CleverLang packages (`clever.toml`, `clever.lock`, and `src/*.clvr`) with zero C source files. The `clever` compiler compiles each app and its imported `clever_ui` modules into C (`--caps=host --trap=return`), and `clang` links that output with `build/host/cui_entry.o` and `build/libclever_ui_host.a`. On the default `d3d11` backend, linking uses only Windows system libraries (`-ld3d11 -ldxgi -luser32 -lgdi32 -lpsapi -lm`).

### Repository layout

| Path | Role | Size |
|---|---|---|
| [clever.toml](clever.toml) | Root CleverLang package manifest (`name = "clever_ui"`) | 2 lines |
| [src/clever_ui.clvr](src/clever_ui.clvr) | Public root module re-exporting `math`, `gpu`, `theme`, `core`, `widgets`, and `app` | 13 lines |
| [src/math/](src/math/layout_math.clvr) | `scalar.clvr`, `rect.clvr`, `color.clvr`, `layout_math.clvr` (verified scalar, scissor, scroll, slider, RGBA, and auto-layout math) | 4 files, 243 lines |
| [src/gpu/capability.clvr](src/gpu/capability.clvr) | `UiGpuModel`, frame-protocol model, and `cap class UiGpu` with all 8 pinned `cui_gpu_*` externs | 122 lines |
| [src/theme/theme.clvr](src/theme/theme.clvr) | `Theme`, `AccentPalette`, `makeTheme`, and 5 live accent palettes (`Cyan` through `Rose`) | 153 lines |
| [src/core/](src/core/layout.clvr) | `format.clvr` (zero-alloc formatters), `context.clvr` (`Ui`, `UiInput`, `UiPersist`, hit-testing, emitters), `layout.clvr` (`LayoutBox` API) | 3 files, 532 lines |
| [src/widgets/](src/widgets/containers.clvr) | `containers.clvr`, `button.clvr`, `controls.clvr`, `text_input.clvr`, `scroll_area.clvr`, `modal.clvr`, `chart.clvr` | 7 files, 715 lines |
| [src/app/app.clvr](src/app/app.clvr) | `UiAppModel`, window-lifecycle protocol model, `cap class UiApp` (`cui_app_*`), and `app.frame` / `app.frameStyled` helpers | 200 lines |
| [src/proofs/laws.clvr](src/proofs/laws.clvr) | All 26 machine-checked `proof by bv` laws verified by CleverLang's kernel | 152 lines (26 laws) |
| [host/include/clever_ui_host.h](host/include/clever_ui_host.h) | Public C11 Host SDK header (`cui_host_set_args`, `cui_app_*`, `cui_gpu_*`, and optional `cui_host_run`) | 106 lines |
| [host/src/](host/src/cui_d3d11.c) | Modular C11 SDK: `cui_internal.h`, `cui_entry.c`, `cui_atlas.c`, `cui_win32.c`, `cui_capture.c`, `cui_d3d11.c`, `cui_wgpu.c` -> `build/libclever_ui_host.a` + `build/host/cui_entry.o` | 7 files, 3,719 lines |
| [host/shaders/](host/shaders/ui.hlsl) | Dual shaders with pixel-exact parity: [ui.hlsl](host/shaders/ui.hlsl) (D3D11 SM 5.0, 200 lines) and [ui.wgsl](host/shaders/ui.wgsl) (`wgpu-native`, 203 lines) | 2 files, 403 lines |
| [examples/hello_counter/](examples/hello_counter/src/hello_counter.clvr) | Pure-CleverLang `appMain` + `LayoutBox` starter package (`clever.toml`, `clever.lock`, `src/hello_counter.clvr`, 0 C files) | 3 files (179-line app) |
| [examples/studio/](examples/studio/src/studio.clvr) | Pure-CleverLang `appMain` 4-tab desktop Studio app (`clever.toml`, `clever.lock`, 6 `.clvr` modules, 0 C files) | 8 files (947-line app) |
| [build.ps1](build.ps1) | 5-stage verification and dual-backend build script (`-Target all \| studio \| hello`, `-Backend d3d11 \| wgpu`) | 152 lines |
| `vendor/wgpu-native/` | `wgpu-native` v29.0.1.1 headers (optional binaries for `-Backend wgpu` go in `vendor/wgpu-native/lib/`, ignored by git) | Optional |
| `vendor/stb/stb_truetype.h` | Single-header TrueType rasterizer and rect packer | Prebuilt |
| [docs/notes/](docs/notes/01-architecture.md) | Engineering documentation covering architecture, proofs, dual-backend renderer, benchmarks, and the package SDK | 5 notes |
| [screenshots/](screenshots/01_overview_dark.png) | Verified hardware Direct3D 11 GPU captures for Studio (7 PNGs) and Hello CleverUI (2 PNGs) | 9 PNGs |

## Quick start: build a pure-CleverLang app in 2 files

Create a package directory (for example `examples/my_app/`) with two files and zero C code.

**1. Declare the dependency in `clever.toml`:**

```toml
[package]
name = "my_app"

[deps]
clever_ui = { path = "../.." }
```

**2. Write the app in `src/my_app.clvr` owning `appMain` and normal local state:**

```clever
package my_app

import clever_ui.*

export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32 {
	app.openWindow(b"My CleverUI App", 960u32, 600u32)

	var counter: I32 = 0i32
	var intensity: U32 = 65u32

	while (app.nextFrame()) {
		app.frame(gpu, makeTheme(true, ACCENT_CYAN)) { ui, g ->
			val root = ui.viewportBox(0u32)
			val (leftCol, rightCol) = root.inset(22u32).splitH(50u32, 18u32)

			ui.cardBox(g, leftCol.rect(), 14u32, b"Interactive Counter") { g2, col ->
				val b0 = col.gridCell(0u32, 3u32, 10u32, 42u32)
				val b1 = col.gridCell(1u32, 3u32, 10u32, 42u32)
				val b2 = col.gridCell(2u32, 3u32, 10u32, 42u32)
				col.space(56u32)
				if (this.button(g2, 200u32, b0.x, b0.y, b0.w, b0.h, BTN_PRIMARY, b"+1")) {
					counter = counter +% 1i32
				}
				if (this.button(g2, 201u32, b1.x, b1.y, b1.w, b1.h, BTN_SECONDARY, b"+5")) {
					counter = counter +% 5i32
				}
				if (this.button(g2, 202u32, b2.x, b2.y, b2.w, b2.h, BTN_DANGER, b"Reset")) {
					counter = 0i32
				}
			}

			ui.cardBox(g, rightCol.rect(), 10u32, b"Controls") { g2, col ->
				val r = col.takeTop(24u32)
				intensity = this.slider(g2, 300u32, r.x, r.y, r.w, r.h, 0u32, 100u32, intensity)
			}
		}
	}

	app.close()
	0u32
}
```

Compile `src/my_app.clvr` with `clever c --caps=host --trap=return` and link it against `build/host/cui_entry.o` and `build/libclever_ui_host.a`. If you are embedding CleverUI inside an existing C or C++ application that supplies its own `main()`, omit `cui_entry.o`, include [host/include/clever_ui_host.h](host/include/clever_ui_host.h), and call `cui_host_set_args` + `appMain` (or `cui_host_run()`).

See [examples/hello_counter/src/hello_counter.clvr](examples/hello_counter/src/hello_counter.clvr) and [docs/notes/05-package-architecture-and-sdk.md](docs/notes/05-package-architecture-and-sdk.md) for the complete runnable project and exact compile and link commands.

## Build and run

Prerequisites on Windows: `clever` CLI on `PATH` (or built in `cleverlang\.lake\build\bin\clever.exe`), `clang` (`x86_64-w64-windows-gnu`), and `llvm-ar`.

Build and verify the `clever_ui` package, compile `build\libclever_ui_host.a` and `build\host\cui_entry.o`, and link both example apps using the default native Direct3D 11 backend (zero external DLLs):

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Build a single target (`studio` or `hello`), or switch to the optional `wgpu-native` backend:

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Target studio
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Target hello
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Backend wgpu
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Target studio -Backend wgpu
```

When built with `-Backend wgpu`, you can pick the single active graphics API at runtime via `CLEVER_UI_WGPU_BACKEND` (`vulkan` default, `dx12`, or `gl`):

```powershell
$env:CLEVER_UI_WGPU_BACKEND = "gl"
.\build\clever_ui_studio.exe
```

Launch either interactive Win32 application:

```powershell
.\build\clever_ui_studio.exe
.\build\clever_ui_hello.exe
```

Run headless hardware GPU captures with scripted inputs and JSON telemetry (including `working_set_mb` and `private_mb`):

```powershell
.\build\clever_ui_studio.exe --capture studio.bmp `
	--click 118,298 --click 454,164 --click 332,164 `
	--drag 502,359,660,359 --click 540,490 `
	--click 449,621 --type " - Verified!" --frames 66

.\build\clever_ui_hello.exe --capture hello.bmp --width 960 --height 600 `
	--click 161,460 --click 106,309 --click 245,309 `
	--drag 750,200,870,200 --click 886,28 `
	--click 713,463 --type "Hi CleverUI!" --frames 66
```

Verify proofs, vacuity, the per-build `clever trust` report, and both dependency lockfiles independently:

```powershell
clever prove .\src\proofs\laws.clvr --verify .\build\clever_ui.proofs.json
clever laws .\src\proofs\laws.clvr --vacuity
clever trust .\src\proofs\laws.clvr --target c --use-proofs .\build\clever_ui.proofs.json --verify
clever lock .\examples\studio
clever lock .\examples\hello_counter
```

## Formal safety proofs

All 26 laws in [src/proofs/laws.clvr](src/proofs/laws.clvr) are verified by CleverLang's SAT and LRAT bit-vector kernel (`proven (clever kernel)`, `[bv]`, `0` extern axioms, `0` vacuous laws):

| Category | Proven laws | Guarantee |
|---|---|---|
| Saturating arithmetic and clamping (5) | `satSub_bounded`, `satSub_add_recover`, `satAddClamped_le_hi`, `clampU32_in_bounds`, `clampU32_idempotent` | Prevents unsigned underflow, overflow past layout ceilings, and repeated clamping drift. |
| Scissor bounds and clip nesting (4) | `clip_x_within_window`, `clip_y_within_window`, `intersect_contained_in_parent`, `intersect_within_window` | Keeps every hardware scissor rectangle inside both parent and render-target bounds without `x + w` overflow. |
| Scroll bounds (2) | `clampScroll_bounded`, `clampScroll_fits_zero` | Bounds scroll offset within `[0, satSub(contentH, viewH)]` and locks to `0` when content fits. |
| Slider math (3) | `sliderPosToVal_in_range`, `sliderPosToVal_endpoints`, `sliderValToPos_in_track` | Keeps dragged values in `[minV, maxV]`, hits exact endpoints, and keeps knobs inside `[0, trackW]`. |
| Color packing (2) | `packRgba_roundtrip`, `withAlpha_preserves_rgb` | Guarantees lossless `0xRRGGBBAA` packing and preserves RGB channels during alpha changes. |
| GPU frame protocol (2) | `gpu_balanced_frame_ok`, `gpu_draw_outside_frame_errors` | Proves `beginFrame -> drawQuad -> endFrame` closes with zero errors and drawing outside an open frame flags an error. |
| Auto-layout `LayoutBox` math (6) | `inset_contained_in_outer`, `splitTwo_sums_to_avail`, `splitFirst_endpoints`, `layoutAdvance_bounded`, `gridCellSpan_bounded`, `gridCellPos_bounded` | Keeps insets contained, pane splits summing to `satSub(total, gap)`, cursor advances monotonic and bounded, and grid cells safe for all column counts including `0`. |
| Window lifecycle protocol (2) | `app_balanced_lifecycle_ok`, `app_frame_outside_window_errors` | Proves `openWindow -> nextFrame -> close` closes cleanly with zero errors and calling `nextFrame` or `close` outside an open window flags an error. |

## Verified screenshots

### CleverUI Studio (1280x720, native Direct3D 11)

| Light theme | Interactive Violet + blinking caret |
|---|---|
| ![Light theme overview](screenshots/02_overview_light.png) | ![Interactive violet controls](screenshots/03_interactive_controls.png) |

| Proof Inspector (26 BV laws) | Hardware scissor clipping |
|---|---|
| ![Proof Inspector tab](screenshots/05_proof_inspector.png) | ![Hardware clipped scroll area](screenshots/06_scroll_clipped.png) |

Additional Studio captures: [Widgets gallery](screenshots/04_widgets_gallery.png) and [Modal dialog overlay](screenshots/07_modal_dialog.png).

### Hello CleverUI starter app (960x600, native Direct3D 11)

| Default Dark (`LayoutBox` auto-layout) | Interactive Light + Violet + typed greeting |
|---|---|
| ![Hello CleverUI dark theme](screenshots/08_hello_counter_dark.png) | ![Hello CleverUI interactive light theme](screenshots/09_hello_counter_interactive.png) |

## Documentation notes

- [docs/notes/01-architecture.md](docs/notes/01-architecture.md): Multi-package architecture, `UiApp` + `appMain` app-owned loop, 7-function pluggable GPU backend interface, `cui_entry.o` vs embeddable `libclever_ui_host.a`, `clever.lock` trust boundaries, and tradeoffs against retained GPUI.
- [docs/notes/02-layout-and-proofs.md](docs/notes/02-layout-and-proofs.md): Modular `src/` layout including `src/app/app.clvr`, `LayoutBox` auto-layout API, complete widget catalog, and all 26 kernel-proved `bv` laws.
- [docs/notes/03-wgpu-sdf-renderer.md](docs/notes/03-wgpu-sdf-renderer.md): Dual-backend SDF and TrueType renderer (native Direct3D 11 default and memory-optimized `wgpu-native` optional), 316 MB root-cause breakdown, `ui.hlsl` and `ui.wgsl` parity, kerning pre-bake, and painter's-order scissor batching.
- [docs/notes/04-verification-and-benchmarks.md](docs/notes/04-verification-and-benchmarks.md): Clean D3D11 and `wgpu` build audit, live BEFORE-vs-AFTER RAM benchmarks (`316 MB` to `~11 MB`), `clever trust` and `clever.lock` verification, all 9 D3D11 captures, 6 `wgpu` comparison captures, and 5 resize stress tests.
- [docs/notes/05-package-architecture-and-sdk.md](docs/notes/05-package-architecture-and-sdk.md): Evolution from v1 single-file prototype -> multi-package SDK -> ultra-low-RAM D3D11 + `appMain` architecture, the Windows `Clever/Pkg/Load.lean` fix, the 316 MB memory investigation, and a 2-file new-app guide.
