/*
 * CleverUI Host SDK — Native Windows Direct3D 11 GPU Backend (cui_d3d11.c)
 *
 * Ultra-lightweight pure-C11 (COBJMACROS) D3D11 renderer with ZERO external
 * DLLs (`-ld3d11 -ldxgi` only). Dynamically loads `d3dcompiler_47.dll` at init
 * to compile `host/shaders/ui.hlsl` and immediately unloads it before frame 1.
 *
 * Implements the exact 7-function pluggable backend contract in cui_internal.h:
 *   cui_backend_init, cui_backend_configure_targets, cui_backend_upload_atlas,
 *   cui_backend_flush_frame, cui_backend_wait_idle,
 *   cui_backend_save_offscreen_bmp, cui_backend_shutdown.
 */

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "cui_internal.h"

#include <d3d11.h>
#include <dxgi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Local COM IIDs (avoids -ldxguid / -luuid link dependencies) ---- */

static const GUID kIID_ID3D11Texture2D = {
  0x6f15aaf2u, 0xd208u, 0x4e89u,
  { 0x9au, 0xb4u, 0x48u, 0x95u, 0x35u, 0xd3u, 0x4fu, 0x9cu }
};
static const GUID kIID_IDXGIDevice = {
  0x54ec77fau, 0x1377u, 0x44e6u,
  { 0x8cu, 0x32u, 0x88u, 0xfdu, 0x5fu, 0x44u, 0xc8u, 0x4cu }
};
static const GUID kIID_IDXGIFactory = {
  0x7b7166ecu, 0x21c7u, 0x44aeu,
  { 0xb2u, 0x1au, 0xc9u, 0xaeu, 0x32u, 0x1au, 0xe3u, 0x69u }
};

/* ---- Dynamic d3dcompiler_47.dll Entry Point ---- */

#define CUI_D3DCOMPILE_ENABLE_STRICTNESS   0x00000800u
#define CUI_D3DCOMPILE_OPTIMIZATION_LEVEL3 0x00008000u

typedef HRESULT (WINAPI *CuiD3DCompileFn)(
  const void *src_data,
  SIZE_T src_data_size,
  const char *source_name,
  const D3D_SHADER_MACRO *defines,
  ID3DInclude *include,
  const char *entrypoint,
  const char *target,
  UINT flags1,
  UINT flags2,
  ID3DBlob **code,
  ID3DBlob **error_msgs
);

/* ---- Batch Constant Buffer (fixes D3D11 0-based SV_InstanceID) ---- */

typedef struct {
  uint32_t start_instance;
  uint32_t pad[3];
} D3D11BatchCB;

_Static_assert(sizeof(GlobalsUniform) == 32u, "GlobalsUniform must be 32 bytes");
_Static_assert(sizeof(D3D11BatchCB) == 16u,   "D3D11BatchCB must be 16 bytes");
_Static_assert(sizeof(QuadInstance) == 96u,   "QuadInstance must be 96 bytes");
_Static_assert(sizeof(GlyphInstance) == 48u,  "GlyphInstance must be 48 bytes");

#define SAFE_RELEASE(iface, ptr) do { \
  if ((ptr) != NULL) {                \
    iface##_Release(ptr);             \
    (ptr) = NULL;                     \
  }                                   \
} while (0)

/* ---- Backend-Private Direct3D 11 State ---- */

typedef struct {
  ID3D11Device             *device;
  ID3D11DeviceContext      *ctx;
  IDXGISwapChain           *swapchain;
  uint32_t                  sc_width;
  uint32_t                  sc_height;

  ID3D11Texture2D          *offscreen_tex; /* headless only */
  ID3D11RenderTargetView   *rtv;

  ID3D11VertexShader       *vs_quad;
  ID3D11PixelShader        *ps_quad;
  ID3D11VertexShader       *vs_glyph;
  ID3D11PixelShader        *ps_glyph;

  ID3D11Buffer             *globals_cb;
  ID3D11Buffer             *batch_cb;

  ID3D11Buffer             *quad_buf;
  ID3D11ShaderResourceView *quad_srv;
  uint32_t                  gpu_quad_cap;

  ID3D11Buffer             *glyph_buf;
  ID3D11ShaderResourceView *glyph_srv;
  uint32_t                  gpu_glyph_cap;

  ID3D11Texture2D          *atlas_tex;
  ID3D11ShaderResourceView *atlas_srv;
  ID3D11SamplerState       *atlas_samp;

  ID3D11BlendState         *blend_state;
  ID3D11RasterizerState    *rast_state;
  ID3D11DepthStencilState  *ds_state;
  ID3D11Query              *fence_query;
} D3D11State;

static D3D11State g_d3d;

/* ---- Shader Compilation (load d3dcompiler_47.dll, compile, immediately FreeLibrary) ---- */

static ID3DBlob *compile_hlsl_entry(
    CuiD3DCompileFn compile_fn,
    const char *src,
    size_t src_len,
    const char *entry,
    const char *target) {
  ID3DBlob *bytecode = NULL;
  ID3DBlob *errors = NULL;
  UINT flags = CUI_D3DCOMPILE_ENABLE_STRICTNESS | CUI_D3DCOMPILE_OPTIMIZATION_LEVEL3;

  HRESULT hr = compile_fn(src, (SIZE_T)src_len, "ui.hlsl", NULL, NULL,
                          entry, target, flags, 0u, &bytecode, &errors);
  if (FAILED(hr) || !bytecode) {
    const char *msg = (errors != NULL)
      ? (const char *)ID3D10Blob_GetBufferPointer(errors)
      : "unknown compiler error";
    fprintf(stderr, "CleverUI D3D11: HLSL compile failed (%s / %s, hr=0x%08lx):\n%s\n",
            entry, target, (unsigned long)hr, msg);
    SAFE_RELEASE(ID3D10Blob, errors);
    SAFE_RELEASE(ID3D10Blob, bytecode);
    return NULL;
  }
  SAFE_RELEASE(ID3D10Blob, errors);
  return bytecode;
}

static bool create_shaders(const char *shader_path) {
  char *hlsl = cui_read_shader_text(shader_path, "ui.hlsl");
  if (!hlsl) {
    return false;
  }
  size_t hlsl_len = strlen(hlsl);

  HMODULE h_compiler = LoadLibraryA("d3dcompiler_47.dll");
  if (!h_compiler) {
    h_compiler = LoadLibraryA("d3dcompiler_46.dll");
  }
  if (!h_compiler) {
    free(hlsl);
    fprintf(stderr, "CleverUI D3D11: Failed to load d3dcompiler_47.dll\n");
    return false;
  }

  FARPROC sym = GetProcAddress(h_compiler, "D3DCompile");
  CuiD3DCompileFn compile_fn = NULL;
  memcpy(&compile_fn, &sym, sizeof(compile_fn));
  if (!compile_fn) {
    FreeLibrary(h_compiler);
    free(hlsl);
    fprintf(stderr, "CleverUI D3D11: GetProcAddress(D3DCompile) failed\n");
    return false;
  }

  bool ok = true;
  ID3DBlob *blob = NULL;

  blob = compile_hlsl_entry(compile_fn, hlsl, hlsl_len, "vs_quad", "vs_5_0");
  if (!blob || FAILED(ID3D11Device_CreateVertexShader(
        g_d3d.device,
        ID3D10Blob_GetBufferPointer(blob),
        ID3D10Blob_GetBufferSize(blob),
        NULL,
        &g_d3d.vs_quad))) {
    ok = false;
  }
  SAFE_RELEASE(ID3D10Blob, blob);

  if (ok) {
    blob = compile_hlsl_entry(compile_fn, hlsl, hlsl_len, "ps_quad", "ps_5_0");
    if (!blob || FAILED(ID3D11Device_CreatePixelShader(
          g_d3d.device,
          ID3D10Blob_GetBufferPointer(blob),
          ID3D10Blob_GetBufferSize(blob),
          NULL,
          &g_d3d.ps_quad))) {
      ok = false;
    }
    SAFE_RELEASE(ID3D10Blob, blob);
  }

  if (ok) {
    blob = compile_hlsl_entry(compile_fn, hlsl, hlsl_len, "vs_glyph", "vs_5_0");
    if (!blob || FAILED(ID3D11Device_CreateVertexShader(
          g_d3d.device,
          ID3D10Blob_GetBufferPointer(blob),
          ID3D10Blob_GetBufferSize(blob),
          NULL,
          &g_d3d.vs_glyph))) {
      ok = false;
    }
    SAFE_RELEASE(ID3D10Blob, blob);
  }

  if (ok) {
    blob = compile_hlsl_entry(compile_fn, hlsl, hlsl_len, "ps_glyph", "ps_5_0");
    if (!blob || FAILED(ID3D11Device_CreatePixelShader(
          g_d3d.device,
          ID3D10Blob_GetBufferPointer(blob),
          ID3D10Blob_GetBufferSize(blob),
          NULL,
          &g_d3d.ps_glyph))) {
      ok = false;
    }
    SAFE_RELEASE(ID3D10Blob, blob);
  }

  /* Release compiler DLL (~4.5 MB) and HLSL source before frame 1 renders */
  FreeLibrary(h_compiler);
  free(hlsl);

  if (!ok) {
    fprintf(stderr, "CleverUI D3D11: Failed to create D3D11 shader objects\n");
  }
  return ok;
}

/* ---- Dynamic Constant & Structured Buffer Helpers ---- */

static ID3D11Buffer *create_dynamic_cb(uint32_t byte_width) {
  D3D11_BUFFER_DESC bd;
  memset(&bd, 0, sizeof(bd));
  bd.ByteWidth = byte_width;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

  ID3D11Buffer *buf = NULL;
  HRESULT hr = ID3D11Device_CreateBuffer(g_d3d.device, &bd, NULL, &buf);
  if (FAILED(hr) || !buf) {
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateBuffer(cb, %u) failed (hr=0x%08lx)\n",
            byte_width, (unsigned long)hr);
    return NULL;
  }
  return buf;
}

static bool ensure_structured_buffer(
    ID3D11Buffer **out_buf,
    ID3D11ShaderResourceView **out_srv,
    uint32_t *cur_cap,
    uint32_t needed,
    uint32_t init_cap,
    uint32_t max_cap,
    uint32_t stride) {
  if (*out_buf && *out_srv && needed <= *cur_cap) {
    return true;
  }
  if (needed > max_cap) {
    needed = max_cap;
  }

  uint32_t new_cap = (*cur_cap > 0u) ? *cur_cap : init_cap;
  while (new_cap < needed && new_cap < max_cap) {
    uint32_t doubled = new_cap * 2u;
    new_cap = (doubled > max_cap || doubled < new_cap) ? max_cap : doubled;
  }
  if (new_cap == 0u) {
    new_cap = 1u;
  }

  D3D11_BUFFER_DESC bd;
  memset(&bd, 0, sizeof(bd));
  bd.ByteWidth = new_cap * stride;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  bd.StructureByteStride = stride;

  ID3D11Buffer *buf = NULL;
  HRESULT hr = ID3D11Device_CreateBuffer(g_d3d.device, &bd, NULL, &buf);
  if (FAILED(hr) || !buf) {
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateBuffer(structured %ux%u) failed (hr=0x%08lx)\n",
            new_cap, stride, (unsigned long)hr);
    return false;
  }

  D3D11_SHADER_RESOURCE_VIEW_DESC srvd;
  memset(&srvd, 0, sizeof(srvd));
  srvd.Format = DXGI_FORMAT_UNKNOWN;
  srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
  srvd.Buffer.FirstElement = 0u;
  srvd.Buffer.NumElements = new_cap;

  ID3D11ShaderResourceView *srv = NULL;
  hr = ID3D11Device_CreateShaderResourceView(g_d3d.device, (ID3D11Resource *)buf, &srvd, &srv);
  if (FAILED(hr) || !srv) {
    ID3D11Buffer_Release(buf);
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateShaderResourceView(structured) failed (hr=0x%08lx)\n",
            (unsigned long)hr);
    return false;
  }

  SAFE_RELEASE(ID3D11ShaderResourceView, *out_srv);
  SAFE_RELEASE(ID3D11Buffer, *out_buf);
  *out_buf = buf;
  *out_srv = srv;
  *cur_cap = new_cap;
  return true;
}

static bool create_pipeline_states(void) {
  /* Premultiplied-alpha blend state matching ui.hlsl / ui.wgsl */
  D3D11_BLEND_DESC bld;
  memset(&bld, 0, sizeof(bld));
  bld.AlphaToCoverageEnable = FALSE;
  bld.IndependentBlendEnable = FALSE;
  bld.RenderTarget[0].BlendEnable = TRUE;
  bld.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
  bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

  HRESULT hr = ID3D11Device_CreateBlendState(g_d3d.device, &bld, &g_d3d.blend_state);
  if (FAILED(hr) || !g_d3d.blend_state) {
    fprintf(stderr, "CleverUI D3D11: CreateBlendState failed (hr=0x%08lx)\n", (unsigned long)hr);
    return false;
  }

  /* Solid, no-cull rasterizer with hardware scissor clipping enabled */
  D3D11_RASTERIZER_DESC rd;
  memset(&rd, 0, sizeof(rd));
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.FrontCounterClockwise = FALSE;
  rd.DepthClipEnable = TRUE;
  rd.ScissorEnable = TRUE;

  hr = ID3D11Device_CreateRasterizerState(g_d3d.device, &rd, &g_d3d.rast_state);
  if (FAILED(hr) || !g_d3d.rast_state) {
    fprintf(stderr, "CleverUI D3D11: CreateRasterizerState failed (hr=0x%08lx)\n", (unsigned long)hr);
    return false;
  }

  /* Depth/stencil disabled (pure 2D painter's order) */
  D3D11_DEPTH_STENCIL_DESC dsd;
  memset(&dsd, 0, sizeof(dsd));
  dsd.DepthEnable = FALSE;
  dsd.StencilEnable = FALSE;

  hr = ID3D11Device_CreateDepthStencilState(g_d3d.device, &dsd, &g_d3d.ds_state);
  if (FAILED(hr) || !g_d3d.ds_state) {
    fprintf(stderr, "CleverUI D3D11: CreateDepthStencilState failed (hr=0x%08lx)\n", (unsigned long)hr);
    return false;
  }

  /* Linear clamp sampler for R8 font atlas */
  D3D11_SAMPLER_DESC sd;
  memset(&sd, 0, sizeof(sd));
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sd.MinLOD = 0.0f;
  sd.MaxLOD = D3D11_FLOAT32_MAX;

  hr = ID3D11Device_CreateSamplerState(g_d3d.device, &sd, &g_d3d.atlas_samp);
  if (FAILED(hr) || !g_d3d.atlas_samp) {
    fprintf(stderr, "CleverUI D3D11: CreateSamplerState failed (hr=0x%08lx)\n", (unsigned long)hr);
    return false;
  }

  /* Lightweight event query for honest GPU completion waits in headless benchmarks */
  D3D11_QUERY_DESC qd;
  memset(&qd, 0, sizeof(qd));
  qd.Query = D3D11_QUERY_EVENT;
  ID3D11Device_CreateQuery(g_d3d.device, &qd, &g_d3d.fence_query);

  return true;
}

/* ---- Pluggable Backend API (7 Functions) ---- */

void cui_backend_configure_targets(uint32_t w, uint32_t h) {
  if (!g_d3d.device || !g_d3d.ctx) {
    return;
  }

  g_cui.width = (w > 0u) ? w : 1u;
  g_cui.height = (h > 0u) ? h : 1u;

  ID3D11DeviceContext_OMSetRenderTargets(g_d3d.ctx, 0u, NULL, NULL);
  SAFE_RELEASE(ID3D11RenderTargetView, g_d3d.rtv);
  SAFE_RELEASE(ID3D11Texture2D, g_d3d.offscreen_tex);

  if (g_cui.headless) {
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = g_cui.width;
    td.Height = g_cui.height;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1u;
    td.SampleDesc.Quality = 0u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    HRESULT hr = ID3D11Device_CreateTexture2D(g_d3d.device, &td, NULL, &g_d3d.offscreen_tex);
    if (FAILED(hr) || !g_d3d.offscreen_tex) {
      g_cui.gpu_errors++;
      fprintf(stderr, "CleverUI D3D11: CreateTexture2D(offscreen %ux%u) failed (hr=0x%08lx)\n",
              g_cui.width, g_cui.height, (unsigned long)hr);
      return;
    }

    hr = ID3D11Device_CreateRenderTargetView(g_d3d.device, (ID3D11Resource *)g_d3d.offscreen_tex,
                                             NULL, &g_d3d.rtv);
    if (FAILED(hr) || !g_d3d.rtv) {
      g_cui.gpu_errors++;
      fprintf(stderr, "CleverUI D3D11: CreateRenderTargetView(offscreen) failed (hr=0x%08lx)\n",
              (unsigned long)hr);
    }
  } else if (g_d3d.swapchain) {
    if (g_cui.width != g_d3d.sc_width || g_cui.height != g_d3d.sc_height) {
      ID3D11DeviceContext_ClearState(g_d3d.ctx);
      ID3D11DeviceContext_Flush(g_d3d.ctx);

      HRESULT hr = IDXGISwapChain_ResizeBuffers(g_d3d.swapchain, 0u, g_cui.width, g_cui.height,
                                                DXGI_FORMAT_UNKNOWN, 0u);
      if (FAILED(hr)) {
        g_cui.gpu_errors++;
        fprintf(stderr, "CleverUI D3D11: ResizeBuffers(%ux%u) failed (hr=0x%08lx)\n",
                g_cui.width, g_cui.height, (unsigned long)hr);
        return;
      }
      g_d3d.sc_width = g_cui.width;
      g_d3d.sc_height = g_cui.height;
    }

    ID3D11Texture2D *backbuf = NULL;
    HRESULT hr = IDXGISwapChain_GetBuffer(g_d3d.swapchain, 0u, &kIID_ID3D11Texture2D, (void **)&backbuf);
    if (FAILED(hr) || !backbuf) {
      g_cui.gpu_errors++;
      fprintf(stderr, "CleverUI D3D11: GetBuffer(0) failed (hr=0x%08lx)\n", (unsigned long)hr);
      return;
    }

    hr = ID3D11Device_CreateRenderTargetView(g_d3d.device, (ID3D11Resource *)backbuf, NULL, &g_d3d.rtv);
    ID3D11Texture2D_Release(backbuf);
    if (FAILED(hr) || !g_d3d.rtv) {
      g_cui.gpu_errors++;
      fprintf(stderr, "CleverUI D3D11: CreateRenderTargetView(backbuffer) failed (hr=0x%08lx)\n",
              (unsigned long)hr);
    }
  }
}

bool cui_backend_init(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path) {
  memset(&g_d3d, 0, sizeof(g_d3d));

  g_cui.headless = headless;
  g_cui.width = (w > 0u) ? w : 1u;
  g_cui.height = (h > 0u) ? h : 1u;
  snprintf(g_cui.adapter_name, sizeof(g_cui.adapter_name), "unknown");
  snprintf(g_cui.backend_name, sizeof(g_cui.backend_name), "D3D11");

  const D3D_FEATURE_LEVEL levels[1] = { D3D_FEATURE_LEVEL_11_0 };
  D3D_FEATURE_LEVEL actual_level = D3D_FEATURE_LEVEL_11_0;
  UINT flags = D3D11_CREATE_DEVICE_SINGLETHREADED;

  HRESULT hr = D3D11CreateDevice(
    NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags,
    levels, 1u, D3D11_SDK_VERSION,
    &g_d3d.device, &actual_level, &g_d3d.ctx);
  if (FAILED(hr) || !g_d3d.device || !g_d3d.ctx) {
    /* Fallback to WARP software rasterizer on headless systems without a hardware GPU */
    hr = D3D11CreateDevice(
      NULL, D3D_DRIVER_TYPE_WARP, NULL, flags,
      levels, 1u, D3D11_SDK_VERSION,
      &g_d3d.device, &actual_level, &g_d3d.ctx);
  }
  if (FAILED(hr) || !g_d3d.device || !g_d3d.ctx) {
    fprintf(stderr, "CleverUI D3D11: D3D11CreateDevice failed (hr=0x%08lx)\n", (unsigned long)hr);
    cui_backend_shutdown();
    return false;
  }

  /* Query adapter name and (for windowed mode) parent DXGI factory */
  IDXGIDevice *dxgi_dev = NULL;
  IDXGIAdapter *adapter = NULL;
  IDXGIFactory *factory = NULL;
  if (SUCCEEDED(ID3D11Device_QueryInterface(g_d3d.device, &kIID_IDXGIDevice, (void **)&dxgi_dev)) && dxgi_dev) {
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi_dev, &adapter)) && adapter) {
      DXGI_ADAPTER_DESC adesc;
      memset(&adesc, 0, sizeof(adesc));
      if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &adesc))) {
        int n = WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1,
                                    g_cui.adapter_name, (int)sizeof(g_cui.adapter_name),
                                    NULL, NULL);
        if (n <= 0) {
          snprintf(g_cui.adapter_name, sizeof(g_cui.adapter_name), "D3D11 Adapter");
        }
      }
      if (!headless && hwnd) {
        IDXGIAdapter_GetParent(adapter, &kIID_IDXGIFactory, (void **)&factory);
      }
      IDXGIAdapter_Release(adapter);
    }
    IDXGIDevice_Release(dxgi_dev);
  }

  if (!headless && hwnd) {
    if (!factory) {
      fprintf(stderr, "CleverUI D3D11: Failed to acquire IDXGIFactory for swapchain\n");
      cui_backend_shutdown();
      return false;
    }

    DXGI_SWAP_CHAIN_DESC scd;
    memset(&scd, 0, sizeof(scd));
    scd.BufferDesc.Width = g_cui.width;
    scd.BufferDesc.Height = g_cui.height;
    scd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1u;
    scd.SampleDesc.Quality = 0u;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2u;
    scd.OutputWindow = hwnd;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)g_d3d.device, &scd, &g_d3d.swapchain);
    if (FAILED(hr) || !g_d3d.swapchain) {
      scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
      hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)g_d3d.device, &scd, &g_d3d.swapchain);
    }
    if (SUCCEEDED(hr) && g_d3d.swapchain) {
      IDXGIFactory_MakeWindowAssociation(factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
      g_d3d.sc_width = g_cui.width;
      g_d3d.sc_height = g_cui.height;
    }
    IDXGIFactory_Release(factory);

    if (FAILED(hr) || !g_d3d.swapchain) {
      fprintf(stderr, "CleverUI D3D11: CreateSwapChain failed (hr=0x%08lx)\n", (unsigned long)hr);
      cui_backend_shutdown();
      return false;
    }
  } else if (factory) {
    IDXGIFactory_Release(factory);
  }

  cui_backend_configure_targets(g_cui.width, g_cui.height);
  if (!g_d3d.rtv) {
    cui_backend_shutdown();
    return false;
  }

  if (!create_shaders(shader_path)) {
    cui_backend_shutdown();
    return false;
  }

  if (!create_pipeline_states()) {
    cui_backend_shutdown();
    return false;
  }

  g_d3d.globals_cb = create_dynamic_cb((uint32_t)sizeof(GlobalsUniform));
  g_d3d.batch_cb   = create_dynamic_cb((uint32_t)sizeof(D3D11BatchCB));
  if (!g_d3d.globals_cb || !g_d3d.batch_cb) {
    cui_backend_shutdown();
    return false;
  }

  /* Grow-on-demand structured buffers start tiny (24 KB quads + 96 KB glyphs) */
  if (!ensure_structured_buffer(&g_d3d.quad_buf, &g_d3d.quad_srv, &g_d3d.gpu_quad_cap,
                                CUI_INIT_QUADS, CUI_INIT_QUADS, CUI_MAX_QUADS,
                                (uint32_t)sizeof(QuadInstance)) ||
      !ensure_structured_buffer(&g_d3d.glyph_buf, &g_d3d.glyph_srv, &g_d3d.gpu_glyph_cap,
                                CUI_INIT_GLYPHS, CUI_INIT_GLYPHS, CUI_MAX_GLYPHS,
                                (uint32_t)sizeof(GlyphInstance))) {
    cui_backend_shutdown();
    return false;
  }

  return true;
}

bool cui_backend_upload_atlas(const uint8_t *pixels_r8, uint32_t w, uint32_t h) {
  if (!g_d3d.device || !pixels_r8 || w == 0u || h == 0u) {
    return false;
  }

  SAFE_RELEASE(ID3D11ShaderResourceView, g_d3d.atlas_srv);
  SAFE_RELEASE(ID3D11Texture2D, g_d3d.atlas_tex);

  D3D11_TEXTURE2D_DESC td;
  memset(&td, 0, sizeof(td));
  td.Width = w;
  td.Height = h;
  td.MipLevels = 1u;
  td.ArraySize = 1u;
  td.Format = DXGI_FORMAT_R8_UNORM;
  td.SampleDesc.Count = 1u;
  td.SampleDesc.Quality = 0u;
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

  D3D11_SUBRESOURCE_DATA srd;
  memset(&srd, 0, sizeof(srd));
  srd.pSysMem = pixels_r8;
  srd.SysMemPitch = w;
  srd.SysMemSlicePitch = w * h;

  HRESULT hr = ID3D11Device_CreateTexture2D(g_d3d.device, &td, &srd, &g_d3d.atlas_tex);
  if (FAILED(hr) || !g_d3d.atlas_tex) {
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateTexture2D(atlas %ux%u) failed (hr=0x%08lx)\n",
            w, h, (unsigned long)hr);
    return false;
  }

  D3D11_SHADER_RESOURCE_VIEW_DESC srvd;
  memset(&srvd, 0, sizeof(srvd));
  srvd.Format = DXGI_FORMAT_R8_UNORM;
  srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srvd.Texture2D.MostDetailedMip = 0u;
  srvd.Texture2D.MipLevels = 1u;

  hr = ID3D11Device_CreateShaderResourceView(g_d3d.device, (ID3D11Resource *)g_d3d.atlas_tex,
                                             &srvd, &g_d3d.atlas_srv);
  if (FAILED(hr) || !g_d3d.atlas_srv) {
    SAFE_RELEASE(ID3D11Texture2D, g_d3d.atlas_tex);
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateShaderResourceView(atlas) failed (hr=0x%08lx)\n",
            (unsigned long)hr);
    return false;
  }

  return true;
}

void cui_backend_flush_frame(void) {
  if (!g_d3d.device || !g_d3d.ctx || !g_d3d.rtv) {
    return;
  }

  /* Grow GPU structured buffers on demand if this frame exceeds current capacity */
  if (g_cui.quad_count > g_d3d.gpu_quad_cap) {
    if (!ensure_structured_buffer(&g_d3d.quad_buf, &g_d3d.quad_srv, &g_d3d.gpu_quad_cap,
                                  g_cui.quad_count, CUI_INIT_QUADS, CUI_MAX_QUADS,
                                  (uint32_t)sizeof(QuadInstance))) {
      return;
    }
  }
  if (g_cui.glyph_count > g_d3d.gpu_glyph_cap) {
    if (!ensure_structured_buffer(&g_d3d.glyph_buf, &g_d3d.glyph_srv, &g_d3d.gpu_glyph_cap,
                                  g_cui.glyph_count, CUI_INIT_GLYPHS, CUI_MAX_GLYPHS,
                                  (uint32_t)sizeof(GlyphInstance))) {
      return;
    }
  }

  /* Upload per-frame globals constant buffer */
  D3D11_MAPPED_SUBRESOURCE mapped;
  GlobalsUniform globals;
  memset(&globals, 0, sizeof(globals));
  globals.viewport[0] = (float)g_cui.width;
  globals.viewport[1] = (float)g_cui.height;
  globals.inv_viewport[0] = 1.0f / (float)(g_cui.width > 0u ? g_cui.width : 1u);
  globals.inv_viewport[1] = 1.0f / (float)(g_cui.height > 0u ? g_cui.height : 1u);
  globals.flags[0] = 0.0f; /* DXGI_FORMAT_B8G8R8A8_UNORM is non-sRGB, matching BGRA8Unorm in wgpu */
  globals.flags[1] = (float)(cui_now_seconds() - g_cui.start_sec);

  if (SUCCEEDED(ID3D11DeviceContext_Map(g_d3d.ctx, (ID3D11Resource *)g_d3d.globals_cb, 0u,
                                        D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    memcpy(mapped.pData, &globals, sizeof(globals));
    ID3D11DeviceContext_Unmap(g_d3d.ctx, (ID3D11Resource *)g_d3d.globals_cb, 0u);
  }

  /* Upload active quad & glyph instance arrays via WRITE_DISCARD */
  if (g_cui.quad_count > 0u && g_cui.quads && g_d3d.quad_buf) {
    uint32_t n = (g_cui.quad_count <= g_d3d.gpu_quad_cap) ? g_cui.quad_count : g_d3d.gpu_quad_cap;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_d3d.ctx, (ID3D11Resource *)g_d3d.quad_buf, 0u,
                                          D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      memcpy(mapped.pData, g_cui.quads, (size_t)n * sizeof(QuadInstance));
      ID3D11DeviceContext_Unmap(g_d3d.ctx, (ID3D11Resource *)g_d3d.quad_buf, 0u);
    }
  }
  if (g_cui.glyph_count > 0u && g_cui.glyphs && g_d3d.glyph_buf) {
    uint32_t n = (g_cui.glyph_count <= g_d3d.gpu_glyph_cap) ? g_cui.glyph_count : g_d3d.gpu_glyph_cap;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_d3d.ctx, (ID3D11Resource *)g_d3d.glyph_buf, 0u,
                                          D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      memcpy(mapped.pData, g_cui.glyphs, (size_t)n * sizeof(GlyphInstance));
      ID3D11DeviceContext_Unmap(g_d3d.ctx, (ID3D11Resource *)g_d3d.glyph_buf, 0u);
    }
  }

  /* Rebind RTV every frame (required by DXGI_SWAP_EFFECT_FLIP_DISCARD) and clear */
  float clear_col[4];
  cui_unpack_rgba(g_cui.clear_rgba, clear_col);
  clear_col[3] = 1.0f;

  ID3D11DeviceContext_OMSetRenderTargets(g_d3d.ctx, 1u, &g_d3d.rtv, NULL);
  ID3D11DeviceContext_ClearRenderTargetView(g_d3d.ctx, g_d3d.rtv, clear_col);

  /* Bind shared pipeline state & shader resources */
  D3D11_VIEWPORT vp;
  vp.TopLeftX = 0.0f;
  vp.TopLeftY = 0.0f;
  vp.Width = (float)g_cui.width;
  vp.Height = (float)g_cui.height;
  vp.MinDepth = 0.0f;
  vp.MaxDepth = 1.0f;
  ID3D11DeviceContext_RSSetViewports(g_d3d.ctx, 1u, &vp);
  ID3D11DeviceContext_RSSetState(g_d3d.ctx, g_d3d.rast_state);

  const float blend_factor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
  ID3D11DeviceContext_OMSetBlendState(g_d3d.ctx, g_d3d.blend_state, blend_factor, 0xFFFFFFFFu);
  ID3D11DeviceContext_OMSetDepthStencilState(g_d3d.ctx, g_d3d.ds_state, 0u);

  ID3D11DeviceContext_IASetInputLayout(g_d3d.ctx, NULL);
  ID3D11DeviceContext_IASetPrimitiveTopology(g_d3d.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

  ID3D11Buffer *vs_cbs[2] = { g_d3d.globals_cb, g_d3d.batch_cb };
  ID3D11DeviceContext_VSSetConstantBuffers(g_d3d.ctx, 0u, 2u, vs_cbs);
  ID3D11DeviceContext_PSSetConstantBuffers(g_d3d.ctx, 0u, 1u, &g_d3d.globals_cb);

  ID3D11ShaderResourceView *vs_srvs[2] = { g_d3d.quad_srv, g_d3d.glyph_srv };
  ID3D11DeviceContext_VSSetShaderResources(g_d3d.ctx, 0u, 2u, vs_srvs);

  ID3D11ShaderResourceView *ps_srvs[3] = { g_d3d.quad_srv, g_d3d.glyph_srv, g_d3d.atlas_srv };
  ID3D11DeviceContext_PSSetShaderResources(g_d3d.ctx, 0u, 3u, ps_srvs);
  ID3D11DeviceContext_PSSetSamplers(g_d3d.ctx, 0u, 1u, &g_d3d.atlas_samp);

  /* Execute painter's-order batches with hardware scissor clipping */
  int active_kind = -1;
  uint32_t cur_cx = UINT32_MAX, cur_cy = UINT32_MAX, cur_cw = UINT32_MAX, cur_ch = UINT32_MAX;
  uint32_t cur_start = UINT32_MAX;

  for (uint32_t i = 0u; i < g_cui.batch_count; i++) {
    const DrawBatch *b = &g_cui.batches[i];
    if (b->count == 0u || b->clip_w == 0u || b->clip_h == 0u) continue;
    if (b->clip_x >= g_cui.width || b->clip_y >= g_cui.height) continue;
    if (b->kind == BATCH_GLYPH && !g_d3d.atlas_srv) continue;

    uint32_t cw = (b->clip_w > g_cui.width - b->clip_x) ? (g_cui.width - b->clip_x) : b->clip_w;
    uint32_t ch = (b->clip_h > g_cui.height - b->clip_y) ? (g_cui.height - b->clip_y) : b->clip_h;
    if (cw == 0u || ch == 0u) continue;

    if (b->clip_x != cur_cx || b->clip_y != cur_cy || cw != cur_cw || ch != cur_ch) {
      D3D11_RECT sc;
      sc.left   = (LONG)b->clip_x;
      sc.top    = (LONG)b->clip_y;
      sc.right  = (LONG)(b->clip_x + cw);
      sc.bottom = (LONG)(b->clip_y + ch);
      ID3D11DeviceContext_RSSetScissorRects(g_d3d.ctx, 1u, &sc);
      cur_cx = b->clip_x;
      cur_cy = b->clip_y;
      cur_cw = cw;
      cur_ch = ch;
    }

    if ((int)b->kind != active_kind) {
      if (b->kind == BATCH_QUAD) {
        ID3D11DeviceContext_VSSetShader(g_d3d.ctx, g_d3d.vs_quad, NULL, 0u);
        ID3D11DeviceContext_PSSetShader(g_d3d.ctx, g_d3d.ps_quad, NULL, 0u);
      } else {
        ID3D11DeviceContext_VSSetShader(g_d3d.ctx, g_d3d.vs_glyph, NULL, 0u);
        ID3D11DeviceContext_PSSetShader(g_d3d.ctx, g_d3d.ps_glyph, NULL, 0u);
      }
      active_kind = (int)b->kind;
    }

    if (b->start != cur_start) {
      if (SUCCEEDED(ID3D11DeviceContext_Map(g_d3d.ctx, (ID3D11Resource *)g_d3d.batch_cb, 0u,
                                            D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
        D3D11BatchCB bcb = { b->start, { 0u, 0u, 0u } };
        memcpy(mapped.pData, &bcb, sizeof(bcb));
        ID3D11DeviceContext_Unmap(g_d3d.ctx, (ID3D11Resource *)g_d3d.batch_cb, 0u);
        cur_start = b->start;
      }
    }

    ID3D11DeviceContext_DrawInstanced(g_d3d.ctx, 6u, b->count, 0u, 0u);
  }

  if (!g_cui.headless && g_d3d.swapchain) {
    HRESULT hr = IDXGISwapChain_Present(g_d3d.swapchain, 1u, 0u);
    if (FAILED(hr)) {
      g_cui.gpu_errors++;
      fprintf(stderr, "CleverUI D3D11: Present failed (hr=0x%08lx)\n", (unsigned long)hr);
    }
  }
}

void cui_backend_wait_idle(void) {
  if (!g_d3d.ctx) {
    return;
  }
  if (!g_d3d.fence_query) {
    ID3D11DeviceContext_Flush(g_d3d.ctx);
    return;
  }

  ID3D11DeviceContext_End(g_d3d.ctx, (ID3D11Asynchronous *)g_d3d.fence_query);
  ID3D11DeviceContext_Flush(g_d3d.ctx);

  BOOL completed = FALSE;
  for (;;) {
    HRESULT hr = ID3D11DeviceContext_GetData(
      g_d3d.ctx, (ID3D11Asynchronous *)g_d3d.fence_query,
      &completed, (UINT)sizeof(completed), 0u);
    if (hr == S_OK && completed) {
      break;
    }
    if (hr != S_FALSE && FAILED(hr)) {
      break;
    }
    Sleep(0);
  }
}

bool cui_backend_save_offscreen_bmp(const char *path) {
  if (!g_d3d.device || !g_d3d.ctx || !g_d3d.offscreen_tex ||
      !path || g_cui.width == 0u || g_cui.height == 0u) {
    return false;
  }

  /* Allocate CPU-readable staging texture on demand and immediately release after readback */
  D3D11_TEXTURE2D_DESC sd;
  memset(&sd, 0, sizeof(sd));
  sd.Width = g_cui.width;
  sd.Height = g_cui.height;
  sd.MipLevels = 1u;
  sd.ArraySize = 1u;
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1u;
  sd.SampleDesc.Quality = 0u;
  sd.Usage = D3D11_USAGE_STAGING;
  sd.BindFlags = 0u;
  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

  ID3D11Texture2D *staging = NULL;
  HRESULT hr = ID3D11Device_CreateTexture2D(g_d3d.device, &sd, NULL, &staging);
  if (FAILED(hr) || !staging) {
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: CreateTexture2D(staging %ux%u) failed (hr=0x%08lx)\n",
            g_cui.width, g_cui.height, (unsigned long)hr);
    return false;
  }

  ID3D11DeviceContext_CopyResource(g_d3d.ctx, (ID3D11Resource *)staging,
                                   (ID3D11Resource *)g_d3d.offscreen_tex);

  D3D11_MAPPED_SUBRESOURCE mapped;
  memset(&mapped, 0, sizeof(mapped));
  hr = ID3D11DeviceContext_Map(g_d3d.ctx, (ID3D11Resource *)staging, 0u, D3D11_MAP_READ, 0u, &mapped);
  if (FAILED(hr) || !mapped.pData) {
    ID3D11Texture2D_Release(staging);
    g_cui.gpu_errors++;
    fprintf(stderr, "CleverUI D3D11: Map(staging) failed (hr=0x%08lx)\n", (unsigned long)hr);
    return false;
  }

  bool ok = cui_write_bgra_bmp(path, (const uint8_t *)mapped.pData,
                               g_cui.width, g_cui.height, mapped.RowPitch);
  ID3D11DeviceContext_Unmap(g_d3d.ctx, (ID3D11Resource *)staging, 0u);
  ID3D11Texture2D_Release(staging);
  return ok;
}

void cui_backend_shutdown(void) {
  if (g_d3d.ctx) {
    ID3D11DeviceContext_ClearState(g_d3d.ctx);
    ID3D11DeviceContext_Flush(g_d3d.ctx);
  }

  SAFE_RELEASE(ID3D11Query, g_d3d.fence_query);
  SAFE_RELEASE(ID3D11DepthStencilState, g_d3d.ds_state);
  SAFE_RELEASE(ID3D11RasterizerState, g_d3d.rast_state);
  SAFE_RELEASE(ID3D11BlendState, g_d3d.blend_state);

  SAFE_RELEASE(ID3D11SamplerState, g_d3d.atlas_samp);
  SAFE_RELEASE(ID3D11ShaderResourceView, g_d3d.atlas_srv);
  SAFE_RELEASE(ID3D11Texture2D, g_d3d.atlas_tex);

  SAFE_RELEASE(ID3D11ShaderResourceView, g_d3d.glyph_srv);
  SAFE_RELEASE(ID3D11Buffer, g_d3d.glyph_buf);
  SAFE_RELEASE(ID3D11ShaderResourceView, g_d3d.quad_srv);
  SAFE_RELEASE(ID3D11Buffer, g_d3d.quad_buf);

  SAFE_RELEASE(ID3D11Buffer, g_d3d.batch_cb);
  SAFE_RELEASE(ID3D11Buffer, g_d3d.globals_cb);

  SAFE_RELEASE(ID3D11PixelShader, g_d3d.ps_glyph);
  SAFE_RELEASE(ID3D11VertexShader, g_d3d.vs_glyph);
  SAFE_RELEASE(ID3D11PixelShader, g_d3d.ps_quad);
  SAFE_RELEASE(ID3D11VertexShader, g_d3d.vs_quad);

  SAFE_RELEASE(ID3D11RenderTargetView, g_d3d.rtv);
  SAFE_RELEASE(ID3D11Texture2D, g_d3d.offscreen_tex);
  SAFE_RELEASE(IDXGISwapChain, g_d3d.swapchain);
  SAFE_RELEASE(ID3D11DeviceContext, g_d3d.ctx);
  SAFE_RELEASE(ID3D11Device, g_d3d.device);

  memset(&g_d3d, 0, sizeof(g_d3d));
}
