# Package architecture, memory optimization, and 2-file app guide

This note records how CleverUI evolved from a single-file v1 prototype into a multi-module v2 package and SDK, then into a v3 zero-C ultra-low-RAM dual-backend system, and finally into v4's `appMain` + `UiApp` app-owned window and frame loop. It also documents the Windows compiler package-loader fix, the 316 MB memory profiling investigation, how `clever.lock` audits dependency trust, and how to build a new pure-CleverLang app in two files.

## Evolution from v1 prototype to v4 `appMain` zero-C SDK

Version 1 proved that CleverLang's ownership rules, bit-vector kernel proofs, and a pure-C11 GPU renderer could drive a desktop UI, but fused all layers into one 2,267-line `src/clever_ui.clvr` and one 1,712-line `src/wgpu_ui_host.c` (`build/clever_ui_demo.exe`). Version 2 split the codebase into a reusable `package clever_ui` library (`src/`), a modular C11 `host/` SDK, and two standalone example packages (`examples/studio` and `examples/hello_counter`), each with a 17-line `main.c`. Version 3 removed per-app `main.c` boilerplate and cut live private RAM by 96.8% through a pluggable native Direct3D 11 default backend. Version 4 inverted control into the CleverLang app via `cap class UiApp` ([src/app/app.clvr](../../src/app/app.clvr)), so apps own `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`, open their window, drive `while (app.nextFrame())`, and keep state in normal typed CleverLang variables instead of host-owned `mem[]` arrays.

| Dimension | v1 prototype | v2 modular SDK | v3 zero-C D3D11 host | v4 `appMain` + `UiApp` (current) |
|---|---|---|---|---|
| CleverLang library | 1 file (`2,267` lines) mixing widgets and Studio | Root `clever.toml` + 18 `.clvr` files (`1,919` lines) | Root `clever.toml` + 19 `.clvr` files (`1,945` lines) | Root `clever.toml` + 19 `.clvr` files (`2,130` lines, adding [src/app/app.clvr](../../src/app/app.clvr)) |
| Formal safety laws | 18 `proof by bv` laws inside Studio file | 24 `proof by bv` laws | 24 `proof by bv` laws | **26 `proof by bv` laws** in [src/proofs/laws.clvr](../../src/proofs/laws.clvr) (adds `UiApp` lifecycle laws) |
| Consumer app model | Hardcoded `clever_ui_demo.exe` | 17-line `main.c` per example | Zero `.c` files under `examples/` (host callback `uiConfig` / `uiFrame`) | **Zero `.c` files under `examples/`** — app owns `appMain` + `while (app.nextFrame())` + typed locals |
| GPU host backend | Monolithic `wgpu-native` only | Modular `host/` (`wgpu-native`, `13.9 MB` DLL) | 7-function `cui_backend_*`: **native D3D11 default (0 DLLs)** + `-Backend wgpu` | Native D3D11 default (0 DLLs) + `-Backend wgpu`, step-driven Win32 + headless `--capture` |
| Live private RAM (Studio) | ~316 MB (`wgpu` all-backends) | `316.02 MB` Private / `246.90 MB` WS | `10.14 MB` Private / `21.80 MB` WS (`-96.8%`) | **`11.36 MB` Private / `22.94 MB` WS (`-96.4%`, zero growth)** |
| Avg CPU / GPU frame (Studio) | ~0.5 ms / ~1.1 ms (`wgpu` Vulkan) | `0.535 ms` / `1.099 ms` (`wgpu` Vulkan) | `0.041 ms` / `0.668 ms` (D3D11) | **`0.044 ms` (`12.2x` faster) / `0.677 ms` (D3D11)** |
| Dependency verification | Single-file check only | `clever.lock` (`studio`: 176, `hello`: 158) | `clever.lock` (`studio`: 177, `hello`: 159) | `clever.lock` (`studio`: **200 items**, `hello`: **182 items**) |

## The v2 to v3/v4 memory investigation (`316 MB` to `~11 MB`)

After v2 shipped, live process measurements of `clever_ui_studio.exe` and `clever_ui_hello.exe` showed `~247 MB` Working Set and `~316 MB` Private RAM for small 2D desktop windows. Profiling the v2 host isolated four causes:

1. **Multi-API initialization in `wgpu-native` (~70+ MB).** Creating a default `WGPUInstance` initialized Vulkan, Direct3D 12, and OpenGL backends simultaneously.
2. **Pre-allocated `gpu-allocator` pools in `wgpu-hal` (~192+ MB).** Vulkan and D3D12 sub-allocators reserved 128 MB device and 64 MB host memory blocks plus large descriptor heaps up front regardless of scene size.
3. **Fixed maximum-capacity staging and GPU buffers (~10.5 MB).** v2 statically allocated full `16,384`-quad (`1.5 MiB`), `65,536`-glyph (`3.0 MiB`), and `8,192`-batch (`224 KiB`) buffers on CPU and mirrored them on the GPU.
4. **Retained raw TrueType font files (~2 to 4 MB).** `cui_atlas.c` kept `segoeui.ttf` and `CascadiaMono.ttf` in RAM for per-frame kerning queries.

We resolved all four causes in two coordinated tracks:

- **Track A: Backend-agnostic RAM cuts and optimized `-Backend wgpu`.** [host/src/cui_atlas.c](../../host/src/cui_atlas.c) pre-bakes a 95x95 `int16_t` ASCII kerning table (`~18 KiB` per font) during init and immediately frees both `ttf_data` and `atlas_pixels`. [host/src/cui_capture.c](../../host/src/cui_capture.c) starts CPU staging at `256` quads, `2,048` glyphs, and `256` batches (`~127 KiB`) and grows by doubling. [host/src/cui_wgpu.c](../../host/src/cui_wgpu.c) adds `WGPUInstanceExtras` single-backend selection (`CLEVER_UI_WGPU_BACKEND=vulkan|dx12|gl`), `WGPUNativeLimits{maxNonSamplerBindings = 128}`, `desiredMaximumFrameLatency = 1`, and grow-on-demand GPU storage buffers. That cut Studio `wgpu` private RAM from `316.02 MB` to `231.27 MB` (Vulkan), `236.46 MB` (DX12), and `111.38 MB` (OpenGL).
- **Track B: Native Windows Direct3D 11 default backend.** To remove `wgpu-native`'s allocator floor and its `13.9 MB` external DLL altogether, we abstracted GPU calls behind the 7-function `cui_backend_*` interface in [host/src/cui_internal.h](../../host/src/cui_internal.h) and implemented [host/src/cui_d3d11.c](../../host/src/cui_d3d11.c) plus [host/shaders/ui.hlsl](../../host/shaders/ui.hlsl). Using `D3D11_CREATE_DEVICE_SINGLETHREADED`, dynamic `LoadLibraryA("d3dcompiler_47.dll")` followed by immediate `FreeLibrary` (reclaiming ~4.5 MB before frame 1), `BatchCB : register(b1)` for 0-based `SV_InstanceID` parity, and growable `D3D11_USAGE_DYNAMIC` StructuredBuffers dropped steady-state live RAM to **`~10–11 MB` Private / `~22–23 MB` WS** (`11.36 MB` Private on Studio and `11.17 MB` Private on Hello under the v4 `appMain` runtime), while making CPU submission **12x+ faster** (`0.535 ms` to `0.044 ms` on Studio; `0.234 ms` to `0.019 ms` on Hello).

In v4, replacing v3's `src/core/config.clvr` callback descriptor with `cap class UiApp` in [src/app/app.clvr](../../src/app/app.clvr) and slimming [host/src/cui_entry.c](../../host/src/cui_entry.c) down to a 25-line `main()` trampoline (`cui_host_set_args` -> `appMain`) keeps `examples/` 100% pure CleverLang while giving apps direct ownership of window creation, the frame loop, and typed state variables — and without breaking custom C/C++ embedders using `cui_host_run`.

## The Windows `Clever/Pkg/Load.lean` path-separator fix

Moving `clever_ui` into `src/<module>/*.clvr` exposed a cross-platform path bug in the CleverLang package loader (`Clever/Pkg/Load.lean`) on Windows.

### Root cause

When `srcTree` walks subdirectories under `src/`, it builds logical relative paths with forward slashes (`let r := rel ++ "/" ++ e.fileName`, such as `"src/math"` or `"src/widgets"`). Before entering any directory, `srcTree` calls `realDirBelow dir r` to verify that the module directory is a real directory inside the package rather than a symlink escaping the tree.

On POSIX systems, `base / "src/math"` and `IO.FS.realPath (dir / "src/math")` both use `/` separators, so string equality matched. On Windows, `IO.FS.realPath` returns canonical backslash paths (`F:\Dev\clever-ui\src\math`), whereas Lean's `FilePath` `/` operator joined `base` and `"src/math"` into a mixed-separator path (`F:\Dev\clever-ui\src/math`). As a result, `real == base / rel` evaluated to `false` for every nested submodule below `src/`, causing `srcTree` to skip all nested submodules silently.

### Fix in `Clever/Pkg/Load.lean`

We added `joinRel` to split `/`-delimited logical relative paths and fold each segment with `FilePath`'s native `/` operator, then updated `realDirBelow` and `sourcesOf` to build platform paths through `joinRel`:

```lean
/-- Join a `/`-separated relative path onto `dir` using platform path separators. -/
def joinRel (dir : FilePath) (rel : String) : FilePath :=
	(rel.splitOn "/").foldl (fun acc seg => if seg.isEmpty then acc else acc / seg) dir

/-- `dir / rel` is a directory reached without a symbolic link (a module is a real directory
of the package, never a link out of it). -/
def realDirBelow (dir : FilePath) (rel : String) : IO Bool := do
	let p := joinRel dir rel
	unless ← p.isDir do return false
	let base ← try IO.FS.realPath dir catch _ => pure dir
	let real ← try IO.FS.realPath p catch _ => pure p
	return real == joinRel base rel
```

`sourcesOf` applies the same normalization (`(← srcTree dir).map fun (r, m) => (joinRel dir r, m)`). After rebuilding `clever.exe`, multi-module `src/<module>/` packages, `public import self.<mod>.*`, and external consumer packages with `path = "../.."` resolved natively on Windows.

**Windows packaging rules to remember:**

- Save `clever.toml` and `.clvr` files as UTF-8 without a BOM (avoid PowerShell `Set-Content -Encoding UTF8` in Windows PowerShell 5.1, which writes a BOM).
- Keep all package source files under `src/` with zero `.clvr` files beside `clever.toml` so `srcMode` selects module-tree loading cleanly.

## Cryptographic dependency trust with `clever.lock`

CleverLang packages do not treat local path dependencies as opaque blobs. Each consumer package commits a `clever.lock` file generated by `clever lock <pkg_dir> --accept` that hashes the exact compiler toolchain and every dependency item pulled from `clever_ui`:

- **Toolchain line.** `toolchain clever sha256:fb5582a5d599a7f84a42b3bedea24366505ab187989d643b03901e7109bf5a40`.
- **Capability bindings.** `cap clever_ui::UiApp models clever_ui::UiAppModel` and `cap clever_ui::UiGpu models clever_ui::UiGpuModel`.
- **Definitions (`def`).** Every imported constant, `data` record, function, and monomorphized template carries both `code=sha256:...` and `spec=sha256:...` hashes alongside its exact signature.
- **Laws (`law`).** Every formal `law` referenced from `clever_ui::/proofs::*` is pinned verbatim.

Across the two example apps:

- [examples/studio/clever.lock](../../examples/studio/clever.lock) pins 1 dependency (`clever_ui`) with **200 items**.
- [examples/hello_counter/clever.lock](../../examples/hello_counter/clever.lock) pins 1 dependency (`clever_ui`) with **182 items**.

### Template monomorphization drift detection

During QA verification, editing widget code inside the two `Ui.cardBox` trailing lambdas in [examples/hello_counter/src/hello_counter.clvr](../../examples/hello_counter/src/hello_counter.clvr) without refreshing the lockfile caused `clever lock` to exit `1` and report:

```text
clever_ui: definition clever_ui::Ui$cardBox$tpl0 changed (code)
clever_ui: definition clever_ui::Ui$cardBox$tpl1 changed (code)
```

Because `Ui.cardBox` takes a compile-time template receiver lambda (`(&mut Ui).(&mut UiGpu, &mut LayoutBox) -> Unit`), CleverLang monomorphizes each call site into a specialized function inside the dependency's trust inventory. Running `clever lock <pkg_dir> --accept` after intentional call-site edits updates the recorded hashes, and running `clever lock <pkg_dir>` in CI or `build.ps1` catches unexpected drift immediately.

## Build a new pure-CleverLang app in 2 files

This guide creates a standalone app at `examples\my_app\` using only two source files (`clever.toml` and `src\my_app.clvr`), zero C files, `LayoutBox` auto-layout, and the default Direct3D 11 host SDK (`build\host\cui_entry.o` plus `build\libclever_ui_host.a`).

### Step 1. Create the package manifest

Create `examples\my_app\clever.toml` (UTF-8 without BOM):

```toml
[package]
name = "my_app"

[deps]
clever_ui = { path = "../.." }
```

### Step 2. Write the app module owning `appMain`

Create `examples\my_app\src\my_app.clvr` (UTF-8 without BOM):

```clever
package my_app

import clever_ui.*

export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32 {
	app.openWindow(b"My CleverUI App", 800u32, 500u32)

	var counter: I32 = 0i32

	while (app.nextFrame()) {
		app.frame(gpu, makeTheme(true, ACCENT_EMERALD)) { ui, g ->
			val body = ui.viewportBox(16u32).inset(24u32)
			ui.cardBox(g, body.rect(), 14u32, b"My First CleverUI App") { g2, col ->
				val row = col.takeTop(42u32)
				if (this.button(g2, 100u32, row.x, row.y, 160u32, row.h, BTN_PRIMARY, b"Increment")) {
					counter = counter +% 1i32
				}
				val readout = col.takeTop(24u32)
				this.metricRow(g2, readout.x, readout.y, readout.x +% 120i32, b"Count", counter)
			}
		}
		app.reportStat(9u32, counter)
	}

	app.close()
	0u32
}
```

### Step 3. Lock, compile, link, and test

Run `.\build.ps1` once first so `build\libclever_ui_host.a` and `build\host\cui_entry.o` exist, then run from `F:\Dev\clever-ui`:

```powershell
# 1. Record and verify dependency lockfile
clever lock .\examples\my_app --accept
clever lock .\examples\my_app

# 2. Type-check and generate C + header with host capability ABI
New-Item -ItemType Directory -Force -Path .\build\my_app | Out-Null
clever check .\examples\my_app\src\my_app.clvr
clever c .\examples\my_app\src\my_app.clvr --caps=host --trap=return -o .\build\my_app\my_app.c
clever header .\examples\my_app\src\my_app.clvr --caps=host --trap=return -o .\build\my_app\my_app.h

# 3. Link with cui_entry.o and libclever_ui_host.a (default Direct3D 11, zero external DLLs)
clang -std=c11 -O3 -Wall -Wextra -Wno-unused-parameter `
	-I.\host\include -I.\build\my_app `
	.\build\host\cui_entry.o .\build\my_app\my_app.c .\build\libclever_ui_host.a `
	-ld3d11 -ldxgi -luser32 -lgdi32 -lpsapi -lm -o .\build\my_app.exe

# 4. Run interactively or verify headlessly on GPU
.\build\my_app.exe
.\build\my_app.exe --capture my_app_test.bmp --click 120,90 --frames 20
```

Expected headless output: a single JSON object with `"ok":true`, `"backend":"D3D11"`, `"traps":0`, `"gpu_errors":0`, `"working_set_mb"` around `20 MB`, and `mem[9]` equal to `1`.

To link against the optional `wgpu-native` backend instead, run `.\build.ps1 -Backend wgpu` once and replace `-ld3d11 -ldxgi` with `.\vendor\wgpu-native\lib\libwgpu_native.dll.a`.

### Optional: embedding CleverUI in a custom C or C++ host (`cui_host_run`)

If an existing C or C++ application supplies its own `main()`, omit `build\host\cui_entry.o` from the link line, include [host/include/clever_ui_host.h](../../host/include/clever_ui_host.h) and your generated `my_app.h`, populate a `CuiAppConfig`, and call `cui_host_run`:

```c
#include "clever_ui_host.h"
#include "my_app.h"

int run_embedded_ui(int argc, char **argv) {
	CuiAppConfig cfg = {
		.title       = "Embedded CleverUI",
		.width       = 800,
		.height      = 500,
		.mem_len     = 256,
		.text_len    = 256,
		.shader_path = NULL,
		.init_fn     = uiInit,
		.frame_fn    = uiFrame,
		.reset_fn    = clv_reset,
	};
	return cui_host_run(argc, argv, &cfg);
}
```

Setting `.shader_path = NULL` lets `cui_read_shader_text` locate `host\shaders\ui.hlsl` (or `ui.wgsl` under `-Backend wgpu`) relative to either the current working directory or the executable directory.
