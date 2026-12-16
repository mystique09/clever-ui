# Dual-backend SDF and TrueType renderer (Direct3D 11 default and `wgpu-native` optional)

CleverUI's rendering stack is a reusable pure-C11 host SDK under `host/` (3,405 lines of C11 and headers plus 403 lines of HLSL and WGSL). Version 3 splits the renderer behind a 7-function pluggable backend interface (`cui_backend_*`), making native Windows Direct3D 11 ([host/src/cui_d3d11.c](../../host/src/cui_d3d11.c), [host/shaders/ui.hlsl](../../host/shaders/ui.hlsl)) the default with zero external DLLs and ~10.1 MB live private RAM, while preserving a memory-optimized `wgpu-native` v29.0.1.1 backend ([host/src/cui_wgpu.c](../../host/src/cui_wgpu.c), [host/shaders/ui.wgsl](../../host/shaders/ui.wgsl)) behind `-Backend wgpu`.

## Modular `host/` SDK layout

| File | Lines | Responsibility |
|---|---:|---|
| [host/include/clever_ui_host.h](../../host/include/clever_ui_host.h) | 106 | Public SDK header: `cui_host_set_args`, `cui_host_exit_code`, 18 `cui_app_*` window/loop exports, 8 `cui_gpu_*` render exports, and optional `CuiAppConfig`/`cui_host_run`. |
| [host/src/cui_internal.h](../../host/src/cui_internal.h) | 205 | Pinned internal contract: `CUI_INIT_*` and `CUI_MAX_*` capacities, GPU structs (`GlobalsUniform`, `QuadInstance`, `GlyphInstance`, `DrawBatch`), `UiFont` (`int16_t kern_ascii[95][95]`), `CuiHostState g_cui`, shared helpers, and the 7 `cui_backend_*` declarations (zero WebGPU or Direct3D includes). |
| [host/src/cui_entry.c](../../host/src/cui_entry.c) | 25 | Minimal 25-line standalone entrypoint passing CLI args via `cui_host_set_args` and invoking CleverLang's `appMain`. Compiled separately as `build/host/cui_entry.o`, outside `libclever_ui_host.a`. |
| [host/src/cui_atlas.c](../../host/src/cui_atlas.c) | 415 | `STB_TRUETYPE_IMPLEMENTATION`, temporary TTF loading, 95x95 ASCII kerning pre-bake, immediate `free(ttf_data)`, `1024x1024` `R8Unorm` packing, `cui_backend_upload_atlas`, immediate `free(atlas_pixels)`, UTF-8 decoding, `cui_draw_text_impl`, and `cui_measure_text_impl`. |
| [host/src/cui_win32.c](../../host/src/cui_win32.c) | 320 | Backend-agnostic DPI-aware Win32 window driver (`cui_win32_open`, `cui_win32_poll_frame`, `cui_win32_end_frame`, `cui_win32_close`, plus `cui_win32_run`), mouse and wheel capture, 64-entry key/char ring buffers, resize handling, and live FPS plus `%.1f MB` titlebar telemetry. |
| [host/src/cui_capture.c](../../host/src/cui_capture.c) | 1,091 | Owns `g_cui` and `CuiAppRuntime`, grow-on-demand CPU staging, `cui_read_shader_text`, `cui_write_bgra_bmp`, `<psapi.h>` `cui_query_memory_mb`, all 18 `cui_app_*` exports (interactive Win32 and scripted `--capture` schedule), all 8 `cui_gpu_*` exports, and `cui_host_run`. |
| [host/src/cui_d3d11.c](../../host/src/cui_d3d11.c) | 929 | Default pure-C11 (`COBJMACROS`) Direct3D 11 backend implementing all 7 `cui_backend_*` functions using only `<d3d11.h>` and `<dxgi.h>`, local COM IIDs, dynamic `d3dcompiler_47.dll` load and unload, `BatchCB` instance offsetting, and dynamic StructuredBuffers. |
| [host/src/cui_wgpu.c](../../host/src/cui_wgpu.c) | 734 | Optional memory-optimized `wgpu-native` v29 backend implementing all 7 `cui_backend_*` functions with single-backend `WGPUInstanceExtras`, compact `WGPUNativeLimits`, frame latency 1, and dynamic GPU buffer growth. |
| [host/shaders/ui.hlsl](../../host/shaders/ui.hlsl) | 200 | Direct3D 11 Shader Model 5.0 shader (`vs_quad`, `ps_quad`, `vs_glyph`, `ps_glyph`) with pixel-exact parity to `ui.wgsl`. |
| [host/shaders/ui.wgsl](../../host/shaders/ui.wgsl) | 203 | Unified WGSL shader for `wgpu-native` (`vs_quad`, `fs_quad`, `vs_glyph`, `fs_glyph`). |

[build.ps1](../../build.ps1) compiles the three backend-agnostic units (`cui_atlas.c`, `cui_win32.c`, `cui_capture.c`) plus the selected backend (`cui_d3d11.c` or `cui_wgpu.c`) into `build/libclever_ui_host.a` (`132,342 bytes` on D3D11, `134,288 bytes` on `wgpu`), deleting any prior archive first so both backends never mix.

## Why v2 (`wgpu-native`) used 316 MB private RAM

Profiling live windowed v2 executables (`clever_ui_studio.exe` at `246.90 MB` Working Set / `316.02 MB` Private RAM; `clever_ui_hello.exe` at `246.73 MB` Working Set / `315.94 MB` Private RAM) exposed four distinct memory costs:

1. **Multi-API `wgpu-native` instance initialization (~70+ MB).** Calling `wgpuCreateInstance` with default flags enabled `WGPUInstanceBackend_All`, loading Vulkan, Direct3D 12, and OpenGL driver stacks into the same process before choosing one adapter.
2. **Hardcoded `gpu-allocator` memory pools inside `wgpu-native` (~192+ MB).** `wgpu-hal` allocates large Vulkan and Direct3D 12 sub-allocation blocks (defaulting to 128 MB device and 64 MB host pools plus descriptor heaps and staging rings) up front even for a 34-quad UI.
3. **Fixed maximum-capacity staging and GPU buffers (~10.5 MB).** v2 allocated `16,384` `QuadInstance` records (`1.5 MiB`), `65,536` `GlyphInstance` records (`3.0 MiB`), and `8,192` `DrawBatch` records (`224 KiB`) statically on CPU and mirrored them in GPU storage buffers at startup, plus retained atlas staging overhead.
4. **Retained raw TrueType files in RAM (~2 to 4 MB).** v2 kept the entire `segoeui.ttf` and `CascadiaMono.ttf` buffers allocated for the lifetime of the process solely to call `stbtt_GetCodepointKernAdvance` during frame text emission.

## How v3 cuts RAM by more than 95%

Version 3 eliminates every one of those costs across both shared host code and the native Direct3D 11 backend, reducing live windowed Studio private RAM from `316.02 MB` to `10.14 MB` (`-96.8%`, `30.9x` lower) and Hello private RAM from `315.94 MB` to `10.03 MB` (`-96.8%`, `31.5x` lower).

### Shared host optimizations (`cui_atlas.c` and `cui_capture.c`)

- **Pre-baked 95x95 ASCII kerning and immediate `free(ttf_data)`.** During `cui_atlas_init`, `load_temp_font` reads each `.ttf` file into a temporary `TempFontData` struct, resolves glyph indices for ASCII `32..126`, populates `int16_t kern_ascii[95][95]` (`18,050 bytes`, ~18 KiB per font), and packs all 9 sizes into `atlas_pixels`. Immediately after `pack_all_fonts`, `cui_atlas_init` calls `free(temps[k].ttf_data)` for both faces, uploads the atlas through `cui_backend_upload_atlas`, and calls `free(atlas_pixels)`. Zero raw font bytes remain resident after initialization.
- **Grow-on-demand CPU staging buffers (`~127 KiB` initial).** `cui_staging_init` in [host/src/cui_capture.c](../../host/src/cui_capture.c) starts at `CUI_INIT_QUADS = 256` (`24 KiB`), `CUI_INIT_GLYPHS = 2,048` (`96 KiB`), and `CUI_INIT_BATCHES = 256` (`7 KiB`). Typical frames for both Studio (89 quads, 962 glyphs, 80 batches) and Hello (34 quads, 373 glyphs, 37 batches) fit inside the initial allocation with zero growth. Larger frames double capacities via `realloc` in `cui_reserve_quad`, `cui_reserve_glyph`, and `cui_append_batch_item` up to `CUI_MAX_QUADS = 16,384`, `CUI_MAX_GLYPHS = 65,536`, and `CUI_MAX_BATCHES = 8,192`.

### Native Direct3D 11 default backend (`host/src/cui_d3d11.c` and `host/shaders/ui.hlsl`)

- **Zero external DLLs and minimal system link dependencies.** `cui_d3d11.c` compiles as pure C11 with `#define COBJMACROS`, includes only `<d3d11.h>` and `<dxgi.h>`, and defines the three required COM IIDs (`kIID_ID3D11Texture2D`, `kIID_IDXGIDevice`, `kIID_IDXGIFactory`) locally. Linking requires only `-ld3d11 -ldxgi` (plus Win32 `-luser32 -lgdi32 -lpsapi -lm`), avoiding `-ld3dcompiler`, `-ldxguid`, `-luuid`, and the `13.9 MB` `wgpu_native.dll`.
- **Single-threaded device creation.** `cui_backend_init` creates the D3D11 device with `D3D11_CREATE_DEVICE_SINGLETHREADED` at `D3D_FEATURE_LEVEL_11_0` on `D3D_DRIVER_TYPE_HARDWARE` (with automatic `D3D_DRIVER_TYPE_WARP` fallback on systems without a hardware GPU), eliminating driver thread-lock overhead.
- **Dynamic `d3dcompiler_47.dll` load and immediate `FreeLibrary`.** `create_shaders` loads `d3dcompiler_47.dll` via `LoadLibraryA` (falling back to `d3dcompiler_46.dll`), looks up `D3DCompile` via `GetProcAddress`, compiles all four SM 5.0 entry points (`vs_quad`, `ps_quad`, `vs_glyph`, `ps_glyph`) with `ENABLE_STRICTNESS | OPTIMIZATION_LEVEL3`, creates the D3D11 shader objects, releases every `ID3DBlob`, frees the HLSL text buffer, and immediately calls `FreeLibrary(h_compiler)`. Unloading `d3dcompiler_47.dll` reclaims ~4.5 MB before frame 1 renders (`GetModuleHandleA("d3dcompiler_47.dll") == NULL`).
- **D3D11 `SV_InstanceID` parity via `BatchCB : register(b1)`.** In WebGPU WGSL, `@builtin(instance_index)` includes the draw call's `first_instance` offset. In Direct3D 11 Shader Model 5.0, `SV_InstanceID` is always `0`-based and excludes `StartInstanceLocation`. `ui.hlsl` declares a 16-byte constant buffer `cbuffer BatchCB : register(b1) { uint g_start_instance; uint3 g_batch_pad; };` and indexes structured buffers with `uint inst_idx = g_start_instance + inst_id;`. During `cui_backend_flush_frame`, the host updates `batch_cb` via `D3D11_MAP_WRITE_DISCARD` whenever `b->start` changes and issues `DrawInstanced(6u, b->count, 0u, 0u)`.
- **Growable `D3D11_USAGE_DYNAMIC` StructuredBuffers and immutable atlas.** `ensure_structured_buffer` starts `quad_buf` at `256` elements (`24 KiB`) and `glyph_buf` at `2,048` elements (`96 KiB`), growing on demand only if a frame exceeds `gpu_quad_cap` or `gpu_glyph_cap`. Per-frame uploads map with `D3D11_MAP_WRITE_DISCARD` so the driver renames pages without CPU stalls. `cui_backend_upload_atlas` creates a `D3D11_USAGE_IMMUTABLE` `DXGI_FORMAT_R8_UNORM` texture directly from `D3D11_SUBRESOURCE_DATA`.
- **Lean swapchain and on-demand headless readback.** Interactive windows create a 2-buffer `DXGI_FORMAT_B8G8R8A8_UNORM` swapchain with `DXGI_SWAP_EFFECT_FLIP_DISCARD` (falling back to `DXGI_SWAP_EFFECT_DISCARD`) and present with VSync (`Present(1, 0)`). Headless captures render to a `D3D11_USAGE_DEFAULT` offscreen `B8G8R8A8_UNORM` texture, wait for true GPU completion via a `D3D11_QUERY_EVENT` query in `cui_backend_wait_idle`, and allocate a `D3D11_USAGE_STAGING` texture only inside `cui_backend_save_offscreen_bmp`, releasing it immediately after `cui_write_bgra_bmp`.

### Memory-optimized optional `-Backend wgpu` (`host/src/cui_wgpu.c`)

When built with `build.ps1 -Backend wgpu`, `cui_wgpu.c` applies four optimizations over v2:

1. **Single-backend `WGPUInstanceExtras` selection.** `select_single_backend` reads `CLEVER_UI_WGPU_BACKEND` (`vulkan`, `dx12`, or `gl`, defaulting to `WGPUInstanceBackend_Vulkan` with single-backend fallback to `DX12` when unset) and sets `iextras.flags = WGPUInstanceFlag_Empty`, preventing `wgpu-native` from initializing all three APIs at once.
2. **Compact native device limits.** `cui_backend_init` chains `WGPUNativeLimits { maxNonSamplerBindings = 128 }` onto `WGPULimits` to keep descriptor-heap reservations small.
3. **Minimum swapchain latency.** `cui_backend_configure_targets` chains `WGPUSurfaceConfigurationExtras { desiredMaximumFrameLatency = 1 }`.
4. **Grow-on-demand GPU storage buffers.** `quad_buf` and `glyph_buf` start at `CUI_INIT_QUADS` (`24 KiB`) and `CUI_INIT_GLYPHS` (`96 KiB`) and grow by doubling in `cui_backend_flush_frame`, calling `rebuild_bind_group()` only when a buffer grows.

Even with all four optimizations, `wgpu-native`'s internal allocator pools keep Vulkan and DX12 around `231` to `236 MB` private RAM (and OpenGL around `111 MB` private RAM), which is why native Direct3D 11 (`10.1 MB` private RAM) is the default Windows backend.

## Automatic shader path discovery (`cui_read_shader_text`)

Because executables live in `build/` while users may launch them from the repository root, an example folder, or another directory, `cui_read_shader_text(explicit_path, default_filename)` in [host/src/cui_capture.c](../../host/src/cui_capture.c) resolves `ui.hlsl` (for D3D11) or `ui.wgsl` (for `wgpu`) in three ordered stages:

1. Explicit `cfg->shader_path` (or `--shader <path>` in `--capture` mode) when non-null and non-empty.
2. Working-directory-relative candidates: `host/shaders/<name>`, `../host/shaders/<name>`, `../../host/shaders/<name>`, `../../../host/shaders/<name>`, `shaders/<name>`, `../shaders/<name>`, and `<name>`.
3. Executable-directory-relative candidates resolved via Win32 `GetModuleFileNameA`: `<exe_dir>\host\shaders\<name>`, `..\host\shaders\<name>`, `..\..\host\shaders\<name>`, `..\..\..\host\shaders\<name>`, `shaders\<name>`, `..\shaders\<name>`, and `<name>`.

## Unified GPU resource layout

Both backends share identical C data layouts (`_Static_assert`-checked in `cui_d3d11.c`: `GlobalsUniform` = 32 B, `D3D11BatchCB` = 16 B, `QuadInstance` = 96 B, `GlyphInstance` = 48 B) and bind resources once per frame before replaying batches:

| Resource | D3D11 register (`ui.hlsl`) | `wgpu` `@group(0)` binding (`ui.wgsl`) | C struct and dynamic capacity |
|---|---|---|---|
| Frame globals | `cbuffer Globals : register(b0)` | `@binding(0) var<uniform> globals` | `GlobalsUniform` (32 bytes) |
| Batch offset | `cbuffer BatchCB : register(b1)` | Native `@builtin(instance_index)` | `D3D11BatchCB` (16 bytes, D3D11 only) |
| Quad instances | `StructuredBuffer<QuadInstance> g_quads : register(t0)` | `@binding(1) var<storage, read> quads` | `QuadInstance` (96 B x `256`..`16,384`, 24 KiB to 1.5 MiB) |
| Glyph instances | `StructuredBuffer<GlyphInstance> g_glyphs : register(t1)` | `@binding(2) var<storage, read> glyphs` | `GlyphInstance` (48 B x `2,048`..`65,536`, 96 KiB to 3.0 MiB) |
| Font atlas | `Texture2D<float> g_atlas : register(t2)` | `@binding(3) var atlas_tex` | `1024x1024` `R8_UNORM` (`R8Unorm`, 1 MiB) |
| Atlas sampler | `SamplerState g_samp : register(s0)` | `@binding(4) var atlas_samp` | Linear filtering, clamp to edge |

Neither backend uses vertex buffers or input layouts. Vertex shaders emit two triangles (6 vertices) per instance from `SV_VertexID` or `@builtin(vertex_index)` and pull geometry directly from the instance buffer.

## SDF rounded-rectangle shader math (`ui.hlsl` and `ui.wgsl`)

`vs_quad` and `ps_quad` (`fs_quad` in WGSL) render cards, panels, buttons, pills, slider tracks, knobs, sparkline bars, and modal shadows in one shader pass with identical math across both backends.

### Shadow-aware vertex expansion

Each `QuadInstance` packs pixel bounds `(x, y, w, h)`, parameters `(radius, border_w, shadow_blur, 0)`, top and bottom fill colors, border color, and shadow color. When `shadow_blur > 0.0` and `shadow_col.a > 0.0`, `vs_quad` expands the rasterized quad outward on all four sides (`pad = blur * 2.5 + 4.0`, otherwise `2.0`) so soft drop shadows never clip against the box boundary. Both Direct3D 11 and WebGPU use `+Y` up in clip space, so `px_to_ndc` is identical in `ui.hlsl` and `ui.wgsl`.

### Analytic signed distance, borders, gradients, and shadows

Inside `ps_quad` / `fs_quad`, each fragment evaluates five steps in pixel units:

1. **Rounded-box SDF and 1 px anti-aliasing.** `sd_rounded_box(p, b, r)` clamps `rad = clamp(r, 0.0, min(b.x, b.y))`, computes `q = abs(p) - (b - float2(rad, rad))`, and returns `length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad`. `ui.wgsl` evaluates `smoothstep(0.5, -0.5, d)`; `ui.hlsl` evaluates the algebraically equivalent monotonic cubic Hermite `sdf_aa_coverage(d)` (`t = saturate(0.5 - d); t * t * (3.0 - 2.0 * t)`) to avoid HLSL descending-edge `smoothstep` quirks.
2. **Vertical linear gradient fill.** `grad_t = saturate((local_p.y + half_size.y) / max(q.bounds.w, 1.0))` interpolates `fill_top` to `fill_bot`, applies `target_color`, and premultiplies RGB by alpha into `box_pm`.
3. **Porter-Duff OVER inner border.** When `border_w > 0.0` and `border_col.a > 0.0`, inner edge coverage is `inner_cov = sdf_aa_coverage(d + border_w)`. The border alpha `border_a = bcol.a * (1.0 - inner_cov)` composites over `box_pm` (`border_pm + box_pm * (1.0 - border_a)`), then `box_pm` scales by `outer_cov`. Premultiplied compositing handles opaque fills, translucent surfaces, and hollow rings without dark edge halos.
4. **Gaussian CDF drop shadow.** When shadow rendering is active, the shader evaluates `sd_rounded_box` shifted downward by `(0.0, blur * 0.25)` and computes falloff through a `tanh` approximation of the Gaussian cumulative distribution function:

```hlsl
float gaussian_shadow_alpha(float dist, float blur) {
	float sigma = max(blur * 0.45, 0.5);
	float t = clamp(dist / sigma, -6.0, 6.0);
	float u = 0.79788456 * (t + 0.044715 * t * t * t);
	return 0.5 * (1.0 - tanh(u));
}
```

5. **Premultiplied output and blend state.** The fragment composites the foreground box over its shadow (`out_pm = box_pm + shadow_pm * (1.0 - box_pm.a)`), discards near-zero alpha (`out_pm.a <= 0.0005`), and blends into the color target with `Src = ONE`, `Dst = INV_SRC_ALPHA` (`OneMinusSrcAlpha`) for both color and alpha.

### Color-space consistency across window and headless targets

Direct3D 11 uses `DXGI_FORMAT_B8G8R8A8_UNORM` (`flags.x = 0.0`) for both interactive swapchains and headless captures. In `cui_wgpu.c`, headless captures render to `WGPUTextureFormat_BGRA8Unorm` and windowed mode prefers `BGRA8Unorm` or `RGBA8Unorm` from `wgpuSurfaceGetCapabilities`, enabling piecewise sRGB-to-linear conversion (`flags.x = 1.0`) only if a surface exposes sRGB formats exclusively.

## TrueType font atlas pipeline (`host/src/cui_atlas.c`)

At startup, `cui_atlas_init` loads two Windows TrueType faces through `load_temp_font` fallback chains, pre-bakes 95x95 ASCII kerning, packs both faces into a `1024x1024` `R8` bitmap, frees the TTF buffers, uploads the texture via `cui_backend_upload_atlas`, and frees the CPU bitmap:

- **`FONT_SANS` (`0`):** `C:\Windows\Fonts\segoeui.ttf`, falling back to `arial.ttf` and `calibri.ttf`.
- **`FONT_MONO` (`1`):** `C:\Windows\Fonts\CascadiaMono.ttf`, falling back to `consola.ttf`, `lucon.ttf`, and finally the loaded sans-serif face.

`pack_all_fonts` reserves the bottom 8 rows (`1016` px usable height) and paints a `4x4` solid-white patch at `x = 4..7, y = 1018..1021` (`white_u = 6/1024`, `white_v = 1020/1024`) for missing-glyph tofu boxes. It packs 9 em-pixel sizes (`12, 13, 14, 15, 16, 18, 20, 22, 24` px via `STBTT_POINT_SIZE`) covering printable ASCII `32..126` (95 codepoints) plus 8 UI symbols (`U+00B7`, `U+00D7`, `U+2013`, `U+2014`, `U+2022`, `U+2026`, `U+2192`, `U+2713`). `2x1` horizontal oversampling fits inside the single atlas on Windows (`atlas_oversampled: true`), with automatic `1x1` fallback.

`cui_draw_text_impl` and `cui_measure_text_impl` share identical UTF-8 decoding, baked-size selection, pre-baked `kern_ascii` lookup scaled by `fm->em_scale`, punctuation fallbacks, and tofu width accounting. Because both sum the same advances, `cui_gpu_measure_text_slice` returns exact pixel widths for right-aligned readouts and blinking text-input carets.

## Painter's-order batching and hardware scissor clipping

UI elements interleave cards, borders, text labels, clipped scroll rows, and modal overlays, so draw order must match CleverLang call order. [host/src/cui_capture.c](../../host/src/cui_capture.c) records batches once in backend-agnostic code:

1. `cui_gpu_draw_quad` calls `cui_reserve_quad()`, writes `g_cui.quads[quad_count++]`, and calls `cui_append_batch_item(BATCH_QUAD, idx)`.
2. `emit_glyph_rect` in [host/src/cui_atlas.c](../../host/src/cui_atlas.c) calls `cui_reserve_glyph()`, writes `g_cui.glyphs[glyph_count++]`, and calls `cui_append_batch_item(BATCH_GLYPH, idx)`.
3. `cui_append_batch_item` merges into the previous `DrawBatch` whenever `b->kind == kind`, all four clip coordinates match, and `b->start + b->count == instance_index`. Any kind switch or `cui_gpu_set_clip` change starts a new batch.
4. `cui_gpu_end_frame` calls `cui_backend_flush_frame()`. Both backends defensively clamp `(clip_x, clip_y, clip_w, clip_h)` against `(g_cui.width, g_cui.height)`, update hardware scissor state (`RSSetScissorRects` on D3D11 or `wgpuRenderPassEncoderSetScissorRect` on `wgpu`) only on change, switch quad/glyph shaders or pipelines only on change, and issue one instanced draw per batch.

CleverLang proves scissor containment statically in [src/proofs/laws.clvr](../../src/proofs/laws.clvr) (`clip_x_within_window`, `clip_y_within_window`, `intersect_contained_in_parent`, `intersect_within_window`). The host clamp adds defense in depth during live window resizes.

## Interactive Win32 host and `--capture` harness

Interactive mode (`cui_win32_run` in [host/src/cui_win32.c](../../host/src/cui_win32.c)) calls `SetProcessDPIAware()`, creates a resizable Win32 window sized to `cfg->width x cfg->height`, tracks mouse drags via `SetCapture`/`ReleaseCapture`, accumulates `WM_MOUSEWHEEL` in 120-unit notches, queues `WM_KEYDOWN` and printable `WM_CHAR` (`32..126`) events in 64-entry ring buffers, and updates the window title every 250 ms with `cfg->title`, adapter, backend (`D3D11`, `Vulkan`, `D3D12`, or `OpenGL`), FPS, average frame time, live Working Set RAM (`%.1f MB` via `cui_query_memory_mb`), quad/glyph/batch counts, and CleverLang trap count.

Headless mode (`run_capture_cli` in [host/src/cui_capture.c](../../host/src/cui_capture.c)) activates whenever `--capture <out.bmp>` appears in `argv`. It initializes the active GPU backend offscreen, runs `cfg->init_fn` plus 3 warmup frames, replays scripted CLI flags in exact order (`--width`, `--height`, `--shader`, `--move X,Y`, `--click X,Y`, `--drag X1,Y1,X2,Y2`, `--wheel [X,Y,]D`, `--type "text"`, `--key backspace|enter|esc|tab`, `--frames N`), calls `cui_backend_wait_idle()` every frame to measure honest `avg_cpu_ms` and `avg_gpu_ms`, saves `<out.bmp>` through `cui_backend_save_offscreen_bmp`, queries `working_set_mb` and `private_mb` via Windows `GetProcessMemoryInfo` (`<psapi.h>`), and emits one JSON telemetry line on stdout. Exit code `0` requires BMP write success, `traps == 0`, and `gpu_errors == 0`.
