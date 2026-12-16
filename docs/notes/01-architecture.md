# Architecture of CleverUI

CleverUI is a modular immediate-mode desktop UI library written in CleverLang (`package clever_ui`) and backed by a pure-C11 dual-backend GPU host SDK (`host/`, `build/libclever_ui_host.a`, `build/host/cui_entry.o`). Two standalone consumer packages, [examples/hello_counter](../../examples/hello_counter/src/hello_counter.clvr) and [examples/studio](../../examples/studio/src/studio.clvr), import `clever_ui.*` and run with zero per-app C code. The default Windows Direct3D 11 backend links against system libraries only (`-ld3d11 -ldxgi`) with zero external DLLs, while an optional memory-optimized `wgpu-native` v29.0.1.1 backend remains available through `-Backend wgpu`. The repository contains zero Rust source files and requires no Cargo toolchain.

## Modular multi-package architecture

CleverUI separates reusable UI library code, backend-agnostic host infrastructure, pluggable GPU backends, and pure-CleverLang consumer applications into distinct compilation units with explicit package boundaries.

```mermaid
flowchart LR
	A["examples/* (pure .clvr: hello_counter, studio)"] --> B["clever_ui package (src/*)"]
	B --> C["host/ C11 SDK (libclever_ui_host.a + cui_entry.o)"]
	C --> D1["Direct3D 11 default (cui_d3d11.c + ui.hlsl, 0 DLLs)"]
	C --> D2["wgpu-native v29 optional (cui_wgpu.c + ui.wgsl)"]
```

Four architectural layers make up every built application:

1. **The `clever_ui` library package (`clever.toml` and `src/`).** The root manifest [clever.toml](../../clever.toml) declares `name = "clever_ui"`. The root module [src/clever_ui.clvr](../../src/clever_ui.clvr) re-exports six submodules (`self.math.*`, `self.gpu.*`, `self.theme.*`, `self.core.*`, `self.widgets.*`, `self.app.*`). A seventh submodule, [src/proofs/laws.clvr](../../src/proofs/laws.clvr), holds all 26 machine-checked `proof by bv` laws over the pure math, layout, GPU frame-protocol, and window-lifecycle models. Zero application state or demo chrome lives under `src/`.
2. **Pure-CleverLang consumer packages (`examples/*`).** Each standalone consumer app is an independent CleverLang package containing only `clever.toml` (`clever_ui = { path = "../.." }`), `clever.lock`, and `.clvr` modules under `src/`. Consumer apps own `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32` (just like `egui`/`eframe`) and compile with `clever c --caps=host --trap=return` and `clever header --caps=host --trap=return`. Zero `.c` files live under `examples/`.
3. **The backend-agnostic C11 Host SDK (`host/`).** [host/src/cui_atlas.c](../../host/src/cui_atlas.c), [host/src/cui_win32.c](../../host/src/cui_win32.c), and [host/src/cui_capture.c](../../host/src/cui_capture.c) own font packing, Win32 input, grow-on-demand CPU staging, all 18 `cui_app_*` window/loop exports, all 8 `cui_gpu_*` render exports, `--capture` headless QA, and `<psapi.h>` RAM telemetry without including WebGPU or Direct3D headers. The build archives those three units plus one selected GPU backend object (`cui_d3d11.o` or `cui_wgpu.o`) into `build/libclever_ui_host.a`. [host/src/cui_entry.c](../../host/src/cui_entry.c) compiles separately into `build/host/cui_entry.o` outside the archive.
4. **Pluggable GPU backends (`cui_d3d11.c` or `cui_wgpu.c`).** Each backend implements the exact 7-function `cui_backend_*` interface declared in [host/src/cui_internal.h](../../host/src/cui_internal.h) and pairs with its matching shader ([host/shaders/ui.hlsl](../../host/shaders/ui.hlsl) or [host/shaders/ui.wgsl](../../host/shaders/ui.wgsl)).

## Why immediate mode matches CleverLang

Retained UI frameworks keep long-lived widget trees, parent-child links, and event callbacks inside heap objects. Those graphs conflict with CleverLang's ownership model, whereas top-down immediate mode matches every rule of the language directly.

**Second-class borrows fit a call-stack UI pass.** In CleverLang, `&T` and `&mut T` are parameter modes rather than first-class types. You can pass borrows downward into callees and the compiler checks exclusivity statically, yet you cannot store a borrow inside a `data` record, `enum`, or heap buffer, or return a borrow from a function. Immediate-mode UI runs top-down inside `appMain`'s `while (app.nextFrame())` loop. Each `app.frame` block borrows `app: &mut UiApp`, `gpu: &mut UiGpu`, and the app's own local variables or stack arrays, passes those borrows into widgets, and regains full ownership as each call returns. No lifetime parameters, reference-counted handles, or interior mutability wrappers appear anywhere in UI code.

**Template receiver lambdas compose containers at zero cost.** CleverLang functions that take a function-typed parameter are compile-time templates. Borrowed-receiver lambdas such as `(&mut Ui).(&mut UiGpu) -> Unit` (`Ui.card`, `Ui.panel`), `(&mut Ui).(&mut UiGpu, &mut LayoutBox) -> Unit` (`Ui.cardBox`, `Ui.column`, `Ui.row`), and `(&mut Ui).(&mut UiGpu, U32) -> Unit` (`Ui.scrollArea`) bind `this` inside a trailing block and monomorphize to direct calls with zero closure allocation. Containers scope nested widgets structurally while keeping mutable borrows on the call stack.

**`cap class UiApp` and `cap class UiGpu` isolate host authority and keep proofs pure.** CleverLang rejects ambient global FFI effects. All window, input, and GPU calls enter `appMain` through two affine capability parameters: `cap class UiApp models UiAppModel` ([src/app/app.clvr](../../src/app/app.clvr)) and `cap class UiGpu models UiGpuModel` ([src/gpu/capability.clvr](../../src/gpu/capability.clvr)). In proof mode, `UiAppModel` and `UiGpuModel` track window open/frame state, quad and text counts, clip validity, and protocol errors as pure value records. In compiled C (`--caps=host`), both capability handles disappear from the ABI and each `extern fun` lowers to a direct call to its `@symbol("cui_app_*")` or `@symbol("cui_gpu_*")` C function in `libclever_ui_host.a`.

**Checked arithmetic and `--trap=return` harden the C boundary.** CleverLang arithmetic traps deterministically on overflow, division by zero, and out-of-bounds indexing. Compiling with `--caps=host --trap=return` turns `appMain` into a C function returning a `uint32_t` trap status (`0` for ok, nonzero for trap code). If any boundary check failed, the host would observe a nonzero return value and recover through `clv_reset` instead of executing undefined behavior. Formal proofs (`proof by bv`) checked by CleverLang's kernel rule out arithmetic, clamping, scissor, `LayoutBox`, GPU frame-protocol, and window-lifecycle errors before C code generation.

## Zero-C standalone apps (`cui_entry.o`) vs embeddable SDK (`libclever_ui_host.a`)

CleverUI keeps `main()` in a 25-line standalone object file (`build/host/cui_entry.o`, compiled from [host/src/cui_entry.c](../../host/src/cui_entry.c)) rather than inside `build/libclever_ui_host.a`. That split serves two workflows without duplicating host code:

1. **App-owned Pure-CleverLang standalone apps (`appMain`).** An application writes `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`, calls `app.openWindow(...)`, keeps its own typed local variables, and loops `while (app.nextFrame()) { app.frame(...) { ui, g -> ... } }`. At startup, `cui_entry.c` calls `cui_host_set_args(argc, argv)` and immediately invokes `appMain(&app_rc)`.
2. **Custom C or C++ embedders.** A native application that already defines `main()` omits `cui_entry.o`, includes [host/include/clever_ui_host.h](../../host/include/clever_ui_host.h), links against `build/libclever_ui_host.a`, and calls `cui_host_set_args` + `appMain` (or the optional callback runner `cui_host_run`).

```c
typedef struct CuiAppConfig {
	const char *title;        /* Window title, e.g. "CleverUI Studio" */
	uint32_t    width;        /* Default window width (0 -> 1280) */
	uint32_t    height;       /* Default window height (0 -> 720) */
	uint32_t    mem_len;      /* State slot count (0 -> 256, max 1024) */
	uint32_t    text_len;     /* Text buffer bytes (0 -> 256, max 4096) */
	const char *shader_path;  /* Optional explicit shader path (NULL = auto-search ui.hlsl/ui.wgsl) */
	CuiInitFn   init_fn;      /* CleverLang uiInit (nullable) */
	CuiFrameFn  frame_fn;     /* CleverLang uiFrame (required) */
	CuiResetFn  reset_fn;     /* CleverLang clv_reset (nullable) */
} CuiAppConfig;
```

## Seven-function pluggable GPU backend interface

[host/src/cui_internal.h](../../host/src/cui_internal.h) defines the backend-agnostic state record `CuiHostState g_cui` (owned by [host/src/cui_capture.c](../../host/src/cui_capture.c)) and a 7-function interface implemented by either [host/src/cui_d3d11.c](../../host/src/cui_d3d11.c) or [host/src/cui_wgpu.c](../../host/src/cui_wgpu.c):

```c
bool cui_backend_init(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path);
void cui_backend_configure_targets(uint32_t w, uint32_t h);
bool cui_backend_upload_atlas(const uint8_t *pixels_r8, uint32_t w, uint32_t h);
void cui_backend_flush_frame(void);
void cui_backend_wait_idle(void);
bool cui_backend_save_offscreen_bmp(const char *path);
void cui_backend_shutdown(void);
```

### Host lifecycle and frame data flow

At startup, [host/src/cui_entry.c](../../host/src/cui_entry.c) forwards `argc`/`argv` into `cui_host_set_args` and calls CleverLang's exported `appMain`. Inside `appMain`, `app.openWindow(title, w, h)` scans `argv`: when `--capture` is present, [host/src/cui_capture.c](../../host/src/cui_capture.c) initializes headless offscreen rendering and the scripted action queue; otherwise it opens a DPI-aware interactive Win32 window via `cui_win32_open` in [host/src/cui_win32.c](../../host/src/cui_win32.c). (Custom C/C++ embedders can alternatively call `cui_host_run` with a `CuiAppConfig`.)

Both modes initialize and tear down the GPU through `cui_host_init_gpu` and `cui_host_shutdown_gpu` in a strict four-step order:

1. Zero `g_cui`, set `width`, `height`, `headless`, and `start_sec`, and call `cui_staging_init()` to allocate initial dynamic CPU arrays (`256` quads, `2,048` glyphs, `256` batches).
2. Call `cui_backend_init(hwnd, w, h, headless, shader_path)` to initialize the device, swapchain or offscreen render target, compiled shaders, pipelines, and initial GPU buffers, populating `g_cui.adapter_name` and `g_cui.backend_name`.
3. Call `cui_atlas_init()` to load Windows TrueType fonts temporarily, pre-bake 95x95 ASCII kerning tables, rasterize all 9 sizes into a `1024x1024` `R8` bitmap, free the raw TTF files immediately, invoke `cui_backend_upload_atlas(pixels, 1024, 1024)`, and free the CPU bitmap.
4. On exit (`app.close()`), `cui_host_shutdown_gpu` calls `cui_atlas_shutdown()`, `cui_backend_shutdown()`, and `cui_staging_shutdown()` in reverse order.

Each iteration of `while (app.nextFrame())` executes in six steps:

1. `cui_app_next_frame` polls the Win32 message queue (`cui_win32_poll_frame`) or advances the `--capture` action queue, collecting window dimensions, pointer coordinates, button transition bits, wheel delta, control key code, and typed ASCII character.
2. Inside the loop body, `app.frame(gpu, theme) { ui, g -> ... }` constructs `Ui` from `app.input()`, `app.activeId()`, `app.focusedId()`, `app.hotId()`, and `app.ticks()`, and calls `ui.beginFrame(gpu)`.
3. The CleverLang application evaluates layout (`LayoutBox` or explicit coordinates) and widgets in painter's order, mutating its own normal local variables (`var counter: I32`, `var dark: Bool`, stack arrays) directly inside widget blocks.
4. Each `cui_gpu_*` callback in [host/src/cui_capture.c](../../host/src/cui_capture.c) (and text helpers in [host/src/cui_atlas.c](../../host/src/cui_atlas.c)) appends `QuadInstance` or `GlyphInstance` records into `g_cui`'s grow-on-demand staging arrays and merges adjacent draws that share the same batch kind and scissor rectangle.
5. `app.frame` closes the frame with `ui.endFrame(gpu)` and commits interaction IDs plus quad/text counts back to the host via `cui_app_commit_ui`; the app may optionally report custom telemetry via `app.reportStat` / `app.reportText`.
6. Inside `cui_gpu_end_frame`, the host records frame statistics and calls `cui_backend_flush_frame()`, which grows GPU buffers if needed, uploads active instance slices, replays each `DrawBatch` in one render pass with hardware scissor rects, and presents to the Win32 swapchain (or waits via `cui_backend_wait_idle()` and writes a 32-bit BGRA `.bmp` via `cui_backend_save_offscreen_bmp()` on the final `--capture` frame).

## Pinned C ABI contract

CleverLang and `libclever_ui_host.a` communicate across two narrow C ABI boundaries: 26 host-provided capability symbols called by CleverLang (18 `cui_app_*` window/loop symbols in [src/app/app.clvr](../../src/app/app.clvr) and 8 `cui_gpu_*` render symbols in [src/gpu/capability.clvr](../../src/gpu/capability.clvr)), plus one exported CleverLang entry point (`appMain`) called by [host/src/cui_entry.c](../../host/src/cui_entry.c). Because CleverLang reserves the `clv_` prefix for its own runtime, all host capability symbols use `cui_app_` and `cui_gpu_`.

### Host capability symbols (`cap class UiGpu`)

[src/gpu/capability.clvr](../../src/gpu/capability.clvr) declares `cap class UiGpu models UiGpuModel` with eight external methods:

```clever
cap class UiGpu models UiGpuModel {
	@symbol("cui_gpu_begin_frame")
	extern fun beginFrame(&mut this, winW: U32, winH: U32, clearRgba: U32)

	@symbol("cui_gpu_set_clip")
	extern fun setClip(&mut this, x: U32, y: U32, w: U32, h: U32)

	@symbol("cui_gpu_draw_quad")
	extern fun drawQuad(
		&mut this,
		x: I32, y: I32, w: U32, h: U32,
		radius: U32, borderW: U32,
		fillTopRgba: U32, fillBotRgba: U32, borderRgba: U32,
		shadowBlur: U32, shadowRgba: U32
	)

	@symbol("cui_gpu_draw_text")
	extern fun drawText(&mut this, x: I32, y: I32, fontSize: U32, fontKind: U32, rgba: U32, text: &Bytes)

	@symbol("cui_gpu_draw_text_slice")
	extern fun drawTextSlice(&mut this, x: I32, y: I32, fontSize: U32, fontKind: U32, rgba: U32, text: &Slice<U8>, count: U32)

	@symbol("cui_gpu_measure_text")
	extern fun measureText(&this, fontSize: U32, fontKind: U32, text: &Bytes): U32

	@symbol("cui_gpu_measure_text_slice")
	extern fun measureTextSlice(&this, fontSize: U32, fontKind: U32, text: &Slice<U8>, count: U32): U32

	@symbol("cui_gpu_end_frame")
	extern fun endFrame(&mut this)
}
```

[host/include/clever_ui_host.h](../../host/include/clever_ui_host.h) declares and [host/src/cui_capture.c](../../host/src/cui_capture.c) exports the matching C11 symbols once for both GPU backends. Signed `I32` coordinates cross the extern ABI as two's-complement `uint32_t` values and convert back to `int32_t` in C. Colors use packed `0xRRGGBBAA` integers. Text calls pass `(x, y)` as the top-left of the text line box, `fontSize` in baked pixel sizes (`12..24` px), and `fontKind` as `FONT_SANS` (`0`) or `FONT_MONO` (`1`).

```c
void cui_gpu_begin_frame(uint32_t winW, uint32_t winH, uint32_t clearRgba);
void cui_gpu_set_clip(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void cui_gpu_draw_quad(
	uint32_t x_i32, uint32_t y_i32, uint32_t w, uint32_t h,
	uint32_t radius, uint32_t borderW,
	uint32_t fillTopRgba, uint32_t fillBotRgba, uint32_t borderRgba,
	uint32_t shadowBlur, uint32_t shadowRgba);
void cui_gpu_draw_text(
	uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
	uint32_t rgba, uint8_t *ptr, uint64_t len);
void cui_gpu_draw_text_slice(
	uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
	uint32_t rgba, uint8_t *ptr, uint64_t len, uint32_t count);
uint32_t cui_gpu_measure_text(
	uint32_t fontSize, uint32_t fontKind, uint8_t *ptr, uint64_t len);
uint32_t cui_gpu_measure_text_slice(
	uint32_t fontSize, uint32_t fontKind, uint8_t *ptr, uint64_t len, uint32_t count);
void cui_gpu_end_frame(void);
```

### Consumer application entry point (`appMain` + `cap class UiApp`)

Standalone consumer packages export a single `appMain` function taking both `app: &mut UiApp` ([src/app/app.clvr](../../src/app/app.clvr)) and `gpu: &mut UiGpu` ([src/gpu/capability.clvr](../../src/gpu/capability.clvr)):

```clever
export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32 {
	app.openWindow(b"Hello CleverUI", 960u32, 600u32)
	var counter: I32 = 0i32
	while (app.nextFrame()) {
		app.frame(gpu, makeTheme(true, ACCENT_CYAN)) { ui, g -> ... }
	}
	app.close()
	0u32
}
```

Running `clever header <app.clvr> --caps=host --trap=return` erases both capability parameters and emits a minimal C header matching [host/src/cui_entry.c](../../host/src/cui_entry.c):

```c
uint32_t appMain(uint32_t *clv_out);
uint32_t clv_trap_status(void);
void clv_reset(void);
```

`appMain` returns `0` on clean exit or a nonzero trap status on failure (triggering `clv_reset()`). Custom C/C++ hosts that prefer callback-driven execution can still invoke `cui_host_run(argc, argv, &cfg)` with `uiInit` / `uiFrame` exports.

### Input and telemetry encodings

The host encodes pointer and keyboard events into scalar arguments so the ABI requires no heap allocation or event structs across C and CleverLang:

| Parameter | Encoding |
|---|---|
| `mouseBtns` | Bit 0 (`1`): left button held. Bit 1 (`2`): left button pressed this frame. Bit 2 (`4`): left button released this frame. Bit 3 (`8`): right button held. |
| `wheelDelta` | Signed vertical wheel notches for the current frame (positive up, negative down). |
| `keyCode` | `0`: none, `1`: Backspace, `2`: Enter, `3`: Escape, `4`: Tab. |
| `charCode` | Printable ASCII code (`32..126`) typed this frame, or `0` if none. |

Both example applications follow the host's `mem[0..9]` convention so `--capture` JSON telemetry and the Win32 titlebar inspect live UI metrics uniformly:

| Slot | Field | Meaning |
|---|---|---|
| `mem[0]` | `ticks` | Total rendered frames since `uiInit`. |
| `mem[1]` | `activeTab` | Active workspace tab (`0`..`3` in Studio; `0` in Hello CleverUI). |
| `mem[2]` | `darkTheme` | `1` for Dark Slate theme, `0` for Porcelain Light theme. |
| `mem[3]` | `quadCount` | SDF quads emitted during the frame. |
| `mem[4]` | `textCount` | Text draw calls emitted during the frame. |
| `mem[5]` | `hotId` | Widget ID currently under the pointer. |
| `mem[6]` | `activeId` | Widget ID currently capturing a mouse drag or press. |
| `mem[7]` | `focusedId` | Widget ID currently holding keyboard focus. |
| `mem[8]` | `modalOpen` | `1` when a modal overlay is open, `0` otherwise. |
| `mem[9]` | `clickCounter` | Interactive counter value (`clicks` in Studio, `counter` in Hello CleverUI). |

## Package trust boundaries (`clever.lock`)

In CleverLang's package system, a consumer package does not trust a dependency blindly by name or path. Running `clever lock <app_dir> --accept` writes a `clever.lock` file recording the compiler toolchain SHA-256 and the complete dependency boundary imported from `clever_ui`:

- The capability model bindings (`cap clever_ui::UiApp models clever_ui::UiAppModel` and `cap clever_ui::UiGpu models clever_ui::UiGpuModel`).
- Every imported constant, record, function, and monomorphized template (`def clever_ui::*`) with separate `code=sha256:...` and `spec=sha256:...` hashes plus its typed signature.
- Every referenced library law (`law clever_ui::/proofs::*`) with its exact formal statement.

Currently, [examples/studio/clever.lock](../../examples/studio/clever.lock) pins 200 dependency items and [examples/hello_counter/clever.lock](../../examples/hello_counter/clever.lock) pins 182 dependency items. Running `clever lock <app_dir>` without `--accept` verifies that the live dependency code matches every recorded hash and exits nonzero on any drift. See [05-package-architecture-and-sdk.md](05-package-architecture-and-sdk.md) for details on lockfile auditing and monomorphized template tracking.

## Tradeoffs against retained GPUI

GPUI (the Rust UI framework built for Zed) maintains a retained entity graph, runs a flexbox layout engine (Taffy) over an element tree, caches text shaping and subtrees across frames, and renders primitives through an SDF quad shader and a glyph atlas. CleverUI adopts GPUI's rendering design (SDF rounded rectangles with borders, vertical gradients, Gaussian drop shadows, and a single `R8Unorm` glyph atlas) while keeping the application side immediate mode.

| Dimension | Retained GPUI (Rust) | Immediate-mode CleverUI (CleverLang + C11) |
|---|---|---|
| State ownership | Arena-allocated entities with typed handles and subscriptions | App-owned typed local variables and stack arrays inside `appMain`, passed by `&mut` each frame |
| Layout computation | Multi-pass flexbox tree (Taffy) with intrinsic sizing | Single-pass `LayoutBox` auto-layout and proved unsigned geometry helpers |
| Tree synchronization | Element prepaint and paint lifecycle with entity invalidation | None; UI structure is plain control flow (`if`, `for`, receiver lambdas) |
| Formal verification | External tests only; heap graphs complicate machine proofs | Pure `U32` and `Bool` math plus `UiAppModel` / `UiGpuModel` proved directly via `proof by bv` |
| Runtime footprint | Multi-megabyte Rust binary plus allocator and retained element tree | `214 KB` to `279 KB` standalone exe, `~11.2 MB` Private RAM on native D3D11, `0` external DLLs |
| Toolchain | Rust compiler, Cargo, and crate graph | `clever` compiler, `clang -std=c11`, `llvm-ar`, Windows D3D11 system libs (or optional `wgpu-native`) |
| Scaling limit | Handles tens of thousands of incremental editor nodes via caching | Re-evaluates visible UI each frame; long lists cull explicitly inside `scrollArea` |

For desktop tools, dashboards, inspectors, and verified control panels, this split works well. Immediate mode eliminates stale widget state and tree-sync bugs, keeps every geometry invariant small enough for bit-vector SAT proofs in CleverLang's kernel, and lets a lean C11 Direct3D 11 host run at ~11 MB private RAM with sub-millisecond GPU latency. The tradeoff is intrinsic multi-pass layout (such as shrink-wrapping nested auto-sized flex containers) and dirty-region caching for huge documents, which require explicit measurement or viewport culling.

## Companion documentation

- [02-layout-and-proofs.md](02-layout-and-proofs.md): Modular `src/` layout including `src/app/app.clvr`, `LayoutBox` auto-layout API, complete widget catalog, and all 26 kernel-proved `bv` laws.
- [03-wgpu-sdf-renderer.md](03-wgpu-sdf-renderer.md): Dual-backend SDF and TrueType renderer (`cui_d3d11.c` and `ui.hlsl` default, `cui_wgpu.c` and `ui.wgsl` optional), 316 MB root-cause breakdown, kerning pre-bake, and painter's-order scissor batching.
- [04-verification-and-benchmarks.md](04-verification-and-benchmarks.md): Clean v4 D3D11 and `wgpu` build audit, BEFORE-vs-AFTER live RAM benchmarks (`316 MB` to `~11 MB`), `clever trust` and `clever.lock` verification, all 9 D3D11 captures, 6 `wgpu` comparison captures, and 5 resize stress checks.
- [05-package-architecture-and-sdk.md](05-package-architecture-and-sdk.md): Evolution from v1 prototype to v4 `appMain` + `UiApp` zero-C SDK, the Windows `Clever/Pkg/Load.lean` fix, the memory optimization investigation, and a 2-file new-app guide.
