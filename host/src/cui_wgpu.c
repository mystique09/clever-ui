/*
 * CleverUI Host SDK — Memory-Optimized wgpu-native v29 Backend (cui_wgpu.c)
 *
 * Implements the 7-function pluggable GPU backend interface (`cui_backend_*`):
 *   - Single-backend instance selection via WGPUInstanceExtras (avoids loading
 *     Vulkan + DX12 + GL simultaneously; overridable via CLEVER_UI_WGPU_BACKEND)
 *   - Compact WGPUNativeLimits (`maxNonSamplerBindings = 128`) & frame latency 1
 *   - Dynamic grow-on-demand GPU instance storage buffers (`CUI_INIT_*` -> `CUI_MAX_*`)
 *   - Offscreen BGRA readback via shared `cui_write_bgra_bmp()`
 */

#include "cui_internal.h"
#include "webgpu/webgpu.h"
#include "webgpu/wgpu.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  WGPUInstance instance;
  WGPUSurface surface;
  WGPUAdapter adapter;
  WGPUDevice device;
  WGPUQueue queue;
  WGPUTextureFormat color_format;
  bool is_srgb_target;

  WGPUTexture offscreen_tex;
  WGPUTextureView offscreen_view;

  WGPUTexture atlas_tex;
  WGPUTextureView atlas_view;
  WGPUSampler atlas_samp;

  WGPUShaderModule shader;
  WGPUBindGroupLayout ui_bgl;
  WGPURenderPipeline quad_pipeline;
  WGPURenderPipeline glyph_pipeline;

  WGPUBuffer globals_buf;
  WGPUBuffer quad_buf;
  uint32_t gpu_quad_cap;
  WGPUBuffer glyph_buf;
  uint32_t gpu_glyph_cap;
  WGPUBindGroup ui_bg;
} WgpuBackendState;

static WgpuBackendState g_wg;

/* ---- Internal Helpers ---- */

static bool ascii_ieq(const char *a, const char *b) {
  if (!a || !b) return false;
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static bool is_srgb_format(WGPUTextureFormat fmt) {
  return fmt == WGPUTextureFormat_BGRA8UnormSrgb || fmt == WGPUTextureFormat_RGBA8UnormSrgb;
}

static const char *backend_type_str(WGPUBackendType bt) {
  switch (bt) {
    case WGPUBackendType_D3D11:    return "D3D11";
    case WGPUBackendType_D3D12:    return "D3D12";
    case WGPUBackendType_Vulkan:   return "Vulkan";
    case WGPUBackendType_Metal:    return "Metal";
    case WGPUBackendType_OpenGL:   return "OpenGL";
    case WGPUBackendType_OpenGLES: return "OpenGLES";
    case WGPUBackendType_WebGPU:   return "WebGPU";
    default:                       return "Unknown";
  }
}

static WGPUInstanceBackend select_single_backend(bool *out_from_env) {
  const char *env = getenv("CLEVER_UI_WGPU_BACKEND");
  if (env && env[0] != '\0') {
    if (out_from_env) *out_from_env = true;
    if (ascii_ieq(env, "gl") || ascii_ieq(env, "opengl") || ascii_ieq(env, "gles")) {
      return WGPUInstanceBackend_GL;
    }
    if (ascii_ieq(env, "dx12") || ascii_ieq(env, "d3d12")) {
      return WGPUInstanceBackend_DX12;
    }
    if (ascii_ieq(env, "vulkan") || ascii_ieq(env, "vk")) {
      return WGPUInstanceBackend_Vulkan;
    }
  }
  if (out_from_env) *out_from_env = false;
  return WGPUInstanceBackend_Vulkan;
}

/* ---- wgpu-native v29 Async Callbacks ---- */

typedef struct {
  WGPUAdapter adapter;
  bool done;
} AdapterReq;

static void on_adapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView msg, void *u1, void *u2) {
  (void)u2;
  AdapterReq *req = (AdapterReq *)u1;
  if (status == WGPURequestAdapterStatus_Success) {
    req->adapter = adapter;
  } else {
    fprintf(stderr, "wgpu adapter error (%d): %.*s\n", (int)status, (int)msg.length, msg.data ? msg.data : "");
  }
  req->done = true;
}

typedef struct {
  WGPUDevice device;
  bool done;
} DeviceReq;

static void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView msg, void *u1, void *u2) {
  (void)u2;
  DeviceReq *req = (DeviceReq *)u1;
  if (status == WGPURequestDeviceStatus_Success) {
    req->device = device;
  } else {
    fprintf(stderr, "wgpu device error (%d): %.*s\n", (int)status, (int)msg.length, msg.data ? msg.data : "");
  }
  req->done = true;
}

static void on_uncaptured_error(WGPUDevice const *device, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
  (void)device; (void)u1; (void)u2;
  g_cui.gpu_errors++;
  fprintf(stderr, "wgpu error (%d): %.*s\n", (int)type, (int)msg.length, msg.data ? msg.data : "");
}

typedef struct {
  WGPUMapAsyncStatus status;
  bool done;
} MapReq;

static void on_buffer_map(WGPUMapAsyncStatus status, WGPUStringView msg, void *u1, void *u2) {
  (void)msg; (void)u2;
  MapReq *req = (MapReq *)u1;
  req->status = status;
  req->done = true;
}

/* ---- Dynamic Instance Buffer & Bind Group Helpers ---- */

static bool create_instance_buffers(uint32_t quad_cap, uint32_t glyph_cap) {
  if (quad_cap > 0u && (!g_wg.quad_buf || quad_cap != g_wg.gpu_quad_cap)) {
    WGPUBufferDescriptor qbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    qbd.size = (uint64_t)sizeof(QuadInstance) * (uint64_t)quad_cap;
    qbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    WGPUBuffer nb = wgpuDeviceCreateBuffer(g_wg.device, &qbd);
    if (!nb) return false;
    if (g_wg.quad_buf) wgpuBufferRelease(g_wg.quad_buf);
    g_wg.quad_buf = nb;
    g_wg.gpu_quad_cap = quad_cap;
  }

  if (glyph_cap > 0u && (!g_wg.glyph_buf || glyph_cap != g_wg.gpu_glyph_cap)) {
    WGPUBufferDescriptor glbd = WGPU_BUFFER_DESCRIPTOR_INIT;
    glbd.size = (uint64_t)sizeof(GlyphInstance) * (uint64_t)glyph_cap;
    glbd.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst;
    WGPUBuffer nb = wgpuDeviceCreateBuffer(g_wg.device, &glbd);
    if (!nb) return false;
    if (g_wg.glyph_buf) wgpuBufferRelease(g_wg.glyph_buf);
    g_wg.glyph_buf = nb;
    g_wg.gpu_glyph_cap = glyph_cap;
  }
  return true;
}

static bool rebuild_bind_group(void) {
  if (!g_wg.device || !g_wg.ui_bgl || !g_wg.globals_buf || !g_wg.quad_buf ||
      !g_wg.glyph_buf || !g_wg.atlas_view || !g_wg.atlas_samp) {
    return false;
  }

  WGPUBindGroupEntry bg_entries[5] = {
    WGPU_BIND_GROUP_ENTRY_INIT,
    WGPU_BIND_GROUP_ENTRY_INIT,
    WGPU_BIND_GROUP_ENTRY_INIT,
    WGPU_BIND_GROUP_ENTRY_INIT,
    WGPU_BIND_GROUP_ENTRY_INIT
  };
  bg_entries[0].binding = 0; bg_entries[0].buffer = g_wg.globals_buf;
  bg_entries[0].size = sizeof(GlobalsUniform);
  bg_entries[1].binding = 1; bg_entries[1].buffer = g_wg.quad_buf;
  bg_entries[1].size = (uint64_t)sizeof(QuadInstance) * (uint64_t)g_wg.gpu_quad_cap;
  bg_entries[2].binding = 2; bg_entries[2].buffer = g_wg.glyph_buf;
  bg_entries[2].size = (uint64_t)sizeof(GlyphInstance) * (uint64_t)g_wg.gpu_glyph_cap;
  bg_entries[3].binding = 3; bg_entries[3].textureView = g_wg.atlas_view;
  bg_entries[4].binding = 4; bg_entries[4].sampler = g_wg.atlas_samp;

  WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
  bgd.layout = g_wg.ui_bgl;
  bgd.entryCount = 5;
  bgd.entries = bg_entries;
  WGPUBindGroup bg = wgpuDeviceCreateBindGroup(g_wg.device, &bgd);
  if (!bg) return false;
  if (g_wg.ui_bg) wgpuBindGroupRelease(g_wg.ui_bg);
  g_wg.ui_bg = bg;
  return true;
}

static bool create_instance_and_adapter(HWND hwnd, bool headless, WGPUInstanceBackend backend_bit) {
  WGPUInstanceExtras iextras;
  memset(&iextras, 0, sizeof(iextras));
  iextras.chain.next = NULL;
  iextras.chain.sType = (WGPUSType)WGPUSType_InstanceExtras;
  iextras.backends = backend_bit;
  iextras.flags = WGPUInstanceFlag_Empty;
  iextras.dx12ShaderCompiler = WGPUDx12Compiler_Fxc;
  iextras.dx12PresentationSystem = WGPUDx12SwapchainKind_DxgiFromHwnd;

  WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
  idesc.nextInChain = &iextras.chain;
  g_wg.instance = wgpuCreateInstance(&idesc);
  if (!g_wg.instance) return false;

  if (!headless && hwnd) {
    WGPUSurfaceSourceWindowsHWND src = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    src.hinstance = GetModuleHandleA(NULL);
    src.hwnd = hwnd;
    WGPUSurfaceDescriptor sdesc = WGPU_SURFACE_DESCRIPTOR_INIT;
    sdesc.nextInChain = &src.chain;
    g_wg.surface = wgpuInstanceCreateSurface(g_wg.instance, &sdesc);
    if (!g_wg.surface) {
      wgpuInstanceRelease(g_wg.instance);
      g_wg.instance = NULL;
      return false;
    }
  }

  AdapterReq areq = {0};
  WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
  aopts.powerPreference = WGPUPowerPreference_HighPerformance;
  aopts.compatibleSurface = g_wg.surface;
  WGPURequestAdapterCallbackInfo acb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
  acb.mode = WGPUCallbackMode_AllowSpontaneous;
  acb.callback = on_adapter;
  acb.userdata1 = &areq;
  wgpuInstanceRequestAdapter(g_wg.instance, &aopts, acb);
  if (!areq.adapter) {
    if (g_wg.surface) { wgpuSurfaceRelease(g_wg.surface); g_wg.surface = NULL; }
    wgpuInstanceRelease(g_wg.instance);
    g_wg.instance = NULL;
    return false;
  }
  g_wg.adapter = areq.adapter;
  return true;
}

/* ---- Pluggable 7-Function GPU Backend Interface ---- */

void cui_backend_configure_targets(uint32_t w, uint32_t h) {
  if (g_wg.offscreen_view) { wgpuTextureViewRelease(g_wg.offscreen_view); g_wg.offscreen_view = NULL; }
  if (g_wg.offscreen_tex)  { wgpuTextureRelease(g_wg.offscreen_tex); g_wg.offscreen_tex = NULL; }

  g_cui.width = (w > 0u) ? w : 1u;
  g_cui.height = (h > 0u) ? h : 1u;

  if (g_cui.headless) {
    WGPUTextureDescriptor cd = WGPU_TEXTURE_DESCRIPTOR_INIT;
    cd.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    cd.dimension = WGPUTextureDimension_2D;
    cd.size.width = g_cui.width;
    cd.size.height = g_cui.height;
    cd.size.depthOrArrayLayers = 1;
    cd.format = g_wg.color_format;
    cd.mipLevelCount = 1;
    cd.sampleCount = 1;
    g_wg.offscreen_tex = wgpuDeviceCreateTexture(g_wg.device, &cd);
    if (g_wg.offscreen_tex) {
      g_wg.offscreen_view = wgpuTextureCreateView(g_wg.offscreen_tex, NULL);
    }
  } else if (g_wg.surface) {
    WGPUSurfaceConfigurationExtras sc_extras;
    memset(&sc_extras, 0, sizeof(sc_extras));
    sc_extras.chain.next = NULL;
    sc_extras.chain.sType = (WGPUSType)WGPUSType_SurfaceConfigurationExtras;
    sc_extras.desiredMaximumFrameLatency = 1u;

    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.nextInChain = &sc_extras.chain;
    cfg.device = g_wg.device;
    cfg.format = g_wg.color_format;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    cfg.width = g_cui.width;
    cfg.height = g_cui.height;
    cfg.presentMode = WGPUPresentMode_Fifo;
    cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
    wgpuSurfaceConfigure(g_wg.surface, &cfg);
  }
}

bool cui_backend_init(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path) {
  memset(&g_wg, 0, sizeof(g_wg));
  g_cui.headless = headless;
  g_cui.width = (w > 0u) ? w : 1u;
  g_cui.height = (h > 0u) ? h : 1u;

  bool from_env = false;
  WGPUInstanceBackend selected = select_single_backend(&from_env);
  if (!create_instance_and_adapter(hwnd, headless, selected)) {
    /* If default single backend (Vulkan) is unavailable on this machine, fall back to DX12 alone. */
    if (!from_env && selected != WGPUInstanceBackend_DX12) {
      if (!create_instance_and_adapter(hwnd, headless, WGPUInstanceBackend_DX12)) {
        cui_backend_shutdown();
        return false;
      }
    } else {
      cui_backend_shutdown();
      return false;
    }
  }

  WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
  if (wgpuAdapterGetInfo(g_wg.adapter, &info) == WGPUStatus_Success) {
    snprintf(g_cui.adapter_name, sizeof(g_cui.adapter_name), "%.*s",
             (int)info.device.length, info.device.data ? info.device.data : "unknown");
    snprintf(g_cui.backend_name, sizeof(g_cui.backend_name), "%s", backend_type_str(info.backendType));
    wgpuAdapterInfoFreeMembers(info);
  } else {
    snprintf(g_cui.adapter_name, sizeof(g_cui.adapter_name), "unknown");
    snprintf(g_cui.backend_name, sizeof(g_cui.backend_name), "Unknown");
  }

  WGPUNativeLimits native_limits = WGPU_NATIVE_LIMITS_INIT;
  native_limits.maxNonSamplerBindings = 128u;
  WGPULimits req_limits = WGPU_LIMITS_INIT;
  req_limits.nextInChain = &native_limits.chain;

  DeviceReq dreq = {0};
  WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
  ddesc.requiredLimits = &req_limits;
  ddesc.uncapturedErrorCallbackInfo.callback = on_uncaptured_error;
  WGPURequestDeviceCallbackInfo dcb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
  dcb.mode = WGPUCallbackMode_AllowSpontaneous;
  dcb.callback = on_device;
  dcb.userdata1 = &dreq;
  wgpuAdapterRequestDevice(g_wg.adapter, &ddesc, dcb);
  if (!dreq.device) { cui_backend_shutdown(); return false; }
  g_wg.device = dreq.device;
  g_wg.queue = wgpuDeviceGetQueue(g_wg.device);

  if (headless) {
    g_wg.color_format = WGPUTextureFormat_BGRA8Unorm;
  } else {
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    wgpuSurfaceGetCapabilities(g_wg.surface, g_wg.adapter, &caps);
    /* Prefer non-sRGB BGRA8Unorm/RGBA8Unorm so UI sRGB colors match headless captures identically. */
    WGPUTextureFormat chosen = (caps.formatCount > 0) ? caps.formats[0] : WGPUTextureFormat_BGRA8Unorm;
    for (size_t i = 0; i < caps.formatCount; i++) {
      if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) {
        chosen = caps.formats[i];
        break;
      }
    }
    g_wg.color_format = chosen;
    wgpuSurfaceCapabilitiesFreeMembers(caps);
  }
  g_wg.is_srgb_target = is_srgb_format(g_wg.color_format);

  cui_backend_configure_targets(g_cui.width, g_cui.height);

  char *wgsl = cui_read_shader_text(shader_path, "ui.wgsl");
  if (!wgsl) { cui_backend_shutdown(); return false; }
  WGPUShaderSourceWGSL wgsl_src = WGPU_SHADER_SOURCE_WGSL_INIT;
  wgsl_src.code.data = wgsl;
  wgsl_src.code.length = strlen(wgsl);
  WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
  smd.nextInChain = &wgsl_src.chain;
  g_wg.shader = wgpuDeviceCreateShaderModule(g_wg.device, &smd);
  free(wgsl);
  if (!g_wg.shader) { cui_backend_shutdown(); return false; }

  /* Compact initial GPU buffers (24 KB quads + 96 KB glyphs; grow dynamically on demand) */
  WGPUBufferDescriptor gbd = WGPU_BUFFER_DESCRIPTOR_INIT;
  gbd.size = sizeof(GlobalsUniform);
  gbd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
  g_wg.globals_buf = wgpuDeviceCreateBuffer(g_wg.device, &gbd);

  if (!g_wg.globals_buf || !create_instance_buffers(CUI_INIT_QUADS, CUI_INIT_GLYPHS)) {
    cui_backend_shutdown();
    return false;
  }

  WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
  sd.addressModeU = WGPUAddressMode_ClampToEdge;
  sd.addressModeV = WGPUAddressMode_ClampToEdge;
  sd.addressModeW = WGPUAddressMode_ClampToEdge;
  sd.magFilter = WGPUFilterMode_Linear;
  sd.minFilter = WGPUFilterMode_Linear;
  sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
  g_wg.atlas_samp = wgpuDeviceCreateSampler(g_wg.device, &sd);
  if (!g_wg.atlas_samp) { cui_backend_shutdown(); return false; }

  /* Single unified bind group layout shared by both quad and glyph pipelines:
   * 0: Globals uniform, 1: Quads storage, 2: Glyphs storage, 3: Atlas R8 texture, 4: Linear sampler */
  WGPUBindGroupLayoutEntry bgl_entries[5] = {
    WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
    WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
    WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
    WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT,
    WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT
  };
  bgl_entries[0].binding = 0;
  bgl_entries[0].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
  bgl_entries[0].buffer.type = WGPUBufferBindingType_Uniform;

  bgl_entries[1].binding = 1;
  bgl_entries[1].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
  bgl_entries[1].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;

  bgl_entries[2].binding = 2;
  bgl_entries[2].visibility = WGPUShaderStage_Vertex;
  bgl_entries[2].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;

  bgl_entries[3].binding = 3;
  bgl_entries[3].visibility = WGPUShaderStage_Fragment;
  bgl_entries[3].texture.sampleType = WGPUTextureSampleType_Float;
  bgl_entries[3].texture.viewDimension = WGPUTextureViewDimension_2D;

  bgl_entries[4].binding = 4;
  bgl_entries[4].visibility = WGPUShaderStage_Fragment;
  bgl_entries[4].sampler.type = WGPUSamplerBindingType_Filtering;

  WGPUBindGroupLayoutDescriptor bgld = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
  bgld.entryCount = 5;
  bgld.entries = bgl_entries;
  g_wg.ui_bgl = wgpuDeviceCreateBindGroupLayout(g_wg.device, &bgld);
  if (!g_wg.ui_bgl) { cui_backend_shutdown(); return false; }

  WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
  pld.bindGroupLayoutCount = 1;
  pld.bindGroupLayouts = &g_wg.ui_bgl;
  WGPUPipelineLayout pl = wgpuDeviceCreatePipelineLayout(g_wg.device, &pld);
  if (!pl) { cui_backend_shutdown(); return false; }

  /* Premultiplied alpha blending (matches shader premultiplied output) */
  WGPUBlendState premul_blend = WGPU_BLEND_STATE_INIT;
  premul_blend.color.operation = WGPUBlendOperation_Add;
  premul_blend.color.srcFactor = WGPUBlendFactor_One;
  premul_blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
  premul_blend.alpha.operation = WGPUBlendOperation_Add;
  premul_blend.alpha.srcFactor = WGPUBlendFactor_One;
  premul_blend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;

  WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
  ct.format = g_wg.color_format;
  ct.blend = &premul_blend;
  ct.writeMask = WGPUColorWriteMask_All;

  /* Pipeline 1: SDF Rounded-Rect Quads */
  {
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = g_wg.shader;
    fs.entryPoint = (WGPUStringView){"fs_quad", 7};
    fs.targetCount = 1;
    fs.targets = &ct;

    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = pl;
    pd.vertex.module = g_wg.shader;
    pd.vertex.entryPoint = (WGPUStringView){"vs_quad", 7};
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.fragment = &fs;
    g_wg.quad_pipeline = wgpuDeviceCreateRenderPipeline(g_wg.device, &pd);
  }

  /* Pipeline 2: TrueType Glyphs */
  {
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = g_wg.shader;
    fs.entryPoint = (WGPUStringView){"fs_glyph", 8};
    fs.targetCount = 1;
    fs.targets = &ct;

    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.layout = pl;
    pd.vertex.module = g_wg.shader;
    pd.vertex.entryPoint = (WGPUStringView){"vs_glyph", 8};
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.fragment = &fs;
    g_wg.glyph_pipeline = wgpuDeviceCreateRenderPipeline(g_wg.device, &pd);
  }

  wgpuPipelineLayoutRelease(pl);

  if (!g_wg.quad_pipeline || !g_wg.glyph_pipeline) {
    cui_backend_shutdown();
    return false;
  }
  return true;
}

bool cui_backend_upload_atlas(const uint8_t *pixels_r8, uint32_t w, uint32_t h) {
  if (!g_wg.device || !g_wg.queue || !pixels_r8 || w == 0u || h == 0u) return false;

  if (g_wg.atlas_view) { wgpuTextureViewRelease(g_wg.atlas_view); g_wg.atlas_view = NULL; }
  if (g_wg.atlas_tex)  { wgpuTextureRelease(g_wg.atlas_tex); g_wg.atlas_tex = NULL; }

  WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
  td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
  td.dimension = WGPUTextureDimension_2D;
  td.size.width = w;
  td.size.height = h;
  td.size.depthOrArrayLayers = 1;
  td.format = WGPUTextureFormat_R8Unorm;
  td.mipLevelCount = 1;
  td.sampleCount = 1;
  g_wg.atlas_tex = wgpuDeviceCreateTexture(g_wg.device, &td);
  if (!g_wg.atlas_tex) return false;

  WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  dst.texture = g_wg.atlas_tex;
  WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
  layout.bytesPerRow = w;
  layout.rowsPerImage = h;
  WGPUExtent3D ext = {w, h, 1};
  wgpuQueueWriteTexture(g_wg.queue, &dst, pixels_r8, (size_t)w * (size_t)h, &layout, &ext);

  g_wg.atlas_view = wgpuTextureCreateView(g_wg.atlas_tex, NULL);
  if (!g_wg.atlas_view) return false;

  return rebuild_bind_group();
}

void cui_backend_flush_frame(void) {
  if (!g_wg.device || !g_wg.queue || !g_wg.ui_bg) return;

  /* Dynamically grow GPU storage buffers only when frame demand exceeds current GPU capacity. */
  if (g_cui.quad_count > g_wg.gpu_quad_cap || g_cui.glyph_count > g_wg.gpu_glyph_cap) {
    uint32_t new_qcap = g_wg.gpu_quad_cap;
    while (new_qcap < g_cui.quad_count && new_qcap < CUI_MAX_QUADS) {
      new_qcap = (new_qcap > 0u) ? (new_qcap * 2u) : CUI_INIT_QUADS;
      if (new_qcap > CUI_MAX_QUADS) new_qcap = CUI_MAX_QUADS;
    }
    uint32_t new_gcap = g_wg.gpu_glyph_cap;
    while (new_gcap < g_cui.glyph_count && new_gcap < CUI_MAX_GLYPHS) {
      new_gcap = (new_gcap > 0u) ? (new_gcap * 2u) : CUI_INIT_GLYPHS;
      if (new_gcap > CUI_MAX_GLYPHS) new_gcap = CUI_MAX_GLYPHS;
    }
    if (!create_instance_buffers(new_qcap, new_gcap) || !rebuild_bind_group()) {
      g_cui.gpu_errors++;
      return;
    }
  }

  WGPUTextureView target_view = NULL;
  WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
  if (g_cui.headless) {
    target_view = g_wg.offscreen_view;
  } else {
    wgpuSurfaceGetCurrentTexture(g_wg.surface, &st);
    if (st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
        st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
      if (st.texture) wgpuTextureRelease(st.texture);
      cui_backend_configure_targets(g_cui.width, g_cui.height);
      return;
    }
    target_view = wgpuTextureCreateView(st.texture, NULL);
  }
  if (!target_view) return;

  /* Upload globals + active instance slices in contiguous writes */
  GlobalsUniform globals = {0};
  globals.viewport[0] = (float)g_cui.width;
  globals.viewport[1] = (float)g_cui.height;
  globals.inv_viewport[0] = 1.0f / (float)(g_cui.width > 0u ? g_cui.width : 1u);
  globals.inv_viewport[1] = 1.0f / (float)(g_cui.height > 0u ? g_cui.height : 1u);
  globals.flags[0] = g_wg.is_srgb_target ? 1.0f : 0.0f;
  globals.flags[1] = (float)(cui_now_seconds() - g_cui.start_sec);
  wgpuQueueWriteBuffer(g_wg.queue, g_wg.globals_buf, 0, &globals, sizeof(globals));

  if (g_cui.quad_count > 0u) {
    wgpuQueueWriteBuffer(g_wg.queue, g_wg.quad_buf, 0, g_cui.quads,
                         (size_t)g_cui.quad_count * sizeof(QuadInstance));
  }
  if (g_cui.glyph_count > 0u) {
    wgpuQueueWriteBuffer(g_wg.queue, g_wg.glyph_buf, 0, g_cui.glyphs,
                         (size_t)g_cui.glyph_count * sizeof(GlyphInstance));
  }

  float cc[4];
  cui_unpack_rgba(g_cui.clear_rgba, cc);
  double cr = g_wg.is_srgb_target ? cui_srgb_to_linear(cc[0]) : (double)cc[0];
  double cg = g_wg.is_srgb_target ? cui_srgb_to_linear(cc[1]) : (double)cc[1];
  double cb = g_wg.is_srgb_target ? cui_srgb_to_linear(cc[2]) : (double)cc[2];

  WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_wg.device, &ced);

  WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
  ca.view = target_view;
  ca.loadOp = WGPULoadOp_Clear;
  ca.storeOp = WGPUStoreOp_Store;
  ca.clearValue = (WGPUColor){cr, cg, cb, 1.0};

  WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
  rpd.colorAttachmentCount = 1;
  rpd.colorAttachments = &ca;

  WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
  wgpuRenderPassEncoderSetBindGroup(rp, 0, g_wg.ui_bg, 0, NULL);

  int active_kind = -1;
  uint32_t cur_cx = UINT32_MAX, cur_cy = UINT32_MAX, cur_cw = UINT32_MAX, cur_ch = UINT32_MAX;

  for (uint32_t i = 0; i < g_cui.batch_count; i++) {
    const DrawBatch *b = &g_cui.batches[i];
    if (b->count == 0u || b->clip_w == 0u || b->clip_h == 0u) continue;
    if (b->clip_x >= g_cui.width || b->clip_y >= g_cui.height) continue;

    uint32_t cw = (b->clip_w > g_cui.width - b->clip_x) ? (g_cui.width - b->clip_x) : b->clip_w;
    uint32_t ch = (b->clip_h > g_cui.height - b->clip_y) ? (g_cui.height - b->clip_y) : b->clip_h;
    if (cw == 0u || ch == 0u) continue;

    if (b->clip_x != cur_cx || b->clip_y != cur_cy || cw != cur_cw || ch != cur_ch) {
      wgpuRenderPassEncoderSetScissorRect(rp, b->clip_x, b->clip_y, cw, ch);
      cur_cx = b->clip_x; cur_cy = b->clip_y; cur_cw = cw; cur_ch = ch;
    }

    if ((int)b->kind != active_kind) {
      wgpuRenderPassEncoderSetPipeline(rp, b->kind == BATCH_QUAD ? g_wg.quad_pipeline : g_wg.glyph_pipeline);
      active_kind = (int)b->kind;
    }

    wgpuRenderPassEncoderDraw(rp, 6u, b->count, 0u, b->start);
  }

  wgpuRenderPassEncoderEnd(rp);
  wgpuRenderPassEncoderRelease(rp);

  WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
  WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
  wgpuQueueSubmit(g_wg.queue, 1, &cmd);
  wgpuCommandBufferRelease(cmd);
  wgpuCommandEncoderRelease(enc);

  if (!g_cui.headless) {
    wgpuSurfacePresent(g_wg.surface);
    wgpuTextureViewRelease(target_view);
    wgpuTextureRelease(st.texture);
  }
}

void cui_backend_wait_idle(void) {
  if (g_wg.device) {
    wgpuDevicePoll(g_wg.device, WGPU_TRUE, NULL);
  }
}

bool cui_backend_save_offscreen_bmp(const char *path) {
  if (!g_wg.device || !g_wg.queue || !g_wg.offscreen_tex || !path) return false;
  uint32_t w = g_cui.width, h = g_cui.height;
  uint32_t unpadded = w * 4u;
  uint32_t bpr = (unpadded + 255u) & ~255u;
  uint64_t buf_size = (uint64_t)bpr * (uint64_t)h;

  WGPUBufferDescriptor rbd = WGPU_BUFFER_DESCRIPTOR_INIT;
  rbd.size = buf_size;
  rbd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
  WGPUBuffer readback = wgpuDeviceCreateBuffer(g_wg.device, &rbd);
  if (!readback) return false;

  WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
  WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_wg.device, &ced);

  WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
  src.texture = g_wg.offscreen_tex;
  WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
  dst.buffer = readback;
  dst.layout.bytesPerRow = bpr;
  dst.layout.rowsPerImage = h;
  WGPUExtent3D ext = {w, h, 1};
  wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &dst, &ext);

  WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
  WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
  wgpuQueueSubmit(g_wg.queue, 1, &cmd);
  wgpuCommandBufferRelease(cmd);
  wgpuCommandEncoderRelease(enc);

  MapReq mreq = {0};
  WGPUBufferMapCallbackInfo mcb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
  mcb.mode = WGPUCallbackMode_AllowSpontaneous;
  mcb.callback = on_buffer_map;
  mcb.userdata1 = &mreq;
  wgpuBufferMapAsync(readback, WGPUMapMode_Read, 0, (size_t)buf_size, mcb);
  wgpuDevicePoll(g_wg.device, WGPU_TRUE, NULL);

  if (!mreq.done || mreq.status != WGPUMapAsyncStatus_Success) {
    wgpuBufferRelease(readback);
    return false;
  }

  const uint8_t *mapped = (const uint8_t *)wgpuBufferGetConstMappedRange(readback, 0, (size_t)buf_size);
  bool ok = mapped ? cui_write_bgra_bmp(path, mapped, w, h, bpr) : false;

  wgpuBufferUnmap(readback);
  wgpuBufferRelease(readback);
  return ok;
}

void cui_backend_shutdown(void) {
  if (g_wg.ui_bg)          wgpuBindGroupRelease(g_wg.ui_bg);
  if (g_wg.quad_pipeline)  wgpuRenderPipelineRelease(g_wg.quad_pipeline);
  if (g_wg.glyph_pipeline) wgpuRenderPipelineRelease(g_wg.glyph_pipeline);
  if (g_wg.ui_bgl)         wgpuBindGroupLayoutRelease(g_wg.ui_bgl);
  if (g_wg.globals_buf)    wgpuBufferRelease(g_wg.globals_buf);
  if (g_wg.quad_buf)       wgpuBufferRelease(g_wg.quad_buf);
  if (g_wg.glyph_buf)      wgpuBufferRelease(g_wg.glyph_buf);
  if (g_wg.shader)         wgpuShaderModuleRelease(g_wg.shader);
  if (g_wg.atlas_samp)     wgpuSamplerRelease(g_wg.atlas_samp);
  if (g_wg.atlas_view)     wgpuTextureViewRelease(g_wg.atlas_view);
  if (g_wg.atlas_tex)      wgpuTextureRelease(g_wg.atlas_tex);
  if (g_wg.offscreen_view) wgpuTextureViewRelease(g_wg.offscreen_view);
  if (g_wg.offscreen_tex)  wgpuTextureRelease(g_wg.offscreen_tex);
  if (g_wg.queue)          wgpuQueueRelease(g_wg.queue);
  if (g_wg.device)         wgpuDeviceRelease(g_wg.device);
  if (g_wg.adapter)        wgpuAdapterRelease(g_wg.adapter);
  if (g_wg.surface)        wgpuSurfaceRelease(g_wg.surface);
  if (g_wg.instance)       wgpuInstanceRelease(g_wg.instance);
  memset(&g_wg, 0, sizeof(g_wg));
}
