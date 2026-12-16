/*
 * CleverUI Host SDK — Backend-Agnostic Core, Dynamic Staging, Pinned C ABI,
 * Headless Capture CLI & Live Memory Telemetry (cui_capture.c)
 *
 * Owns the shared CuiHostState `g_cui`, grow-on-demand CPU staging buffers,
 * shader/file discovery, BGRA BMP writer, Process RAM telemetry, all 8 pinned
 * `cui_gpu_*` exports, the scripted `--capture` QA harness, and `cui_host_run()`.
 */

#include "cui_internal.h"

#include <ctype.h>
#include <math.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CUI_MAX_ACTIONS 256u

CuiHostState g_cui;

/* ---- Timing, Color, Memory & File IO Helpers ---- */

double cui_now_seconds(void) {
  static LARGE_INTEGER freq = {0};
  if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart / (double)freq.QuadPart;
}

void cui_unpack_rgba(uint32_t rgba, float out[4]) {
  out[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f;
  out[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f;
  out[2] = (float)((rgba >> 8)  & 0xFFu) / 255.0f;
  out[3] = (float)(rgba & 0xFFu) / 255.0f;
}

double cui_srgb_to_linear(double c) {
  if (c <= 0.04045) return c / 12.92;
  return pow((c + 0.055) / 1.055, 2.4);
}

void cui_query_memory_mb(double *working_set_mb, double *private_mb) {
  double ws = 0.0;
  double priv = 0.0;
  PROCESS_MEMORY_COUNTERS_EX pmc;
  memset(&pmc, 0, sizeof(pmc));
  pmc.cb = (DWORD)sizeof(pmc);
  if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, (DWORD)sizeof(pmc))) {
    ws = (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
    priv = (double)pmc.PrivateUsage / (1024.0 * 1024.0);
  }
  if (working_set_mb) *working_set_mb = ws;
  if (private_mb) *private_mb = priv;
}

uint8_t *cui_read_entire_file(const char *path, size_t *out_len) {
  if (!path || path[0] == '\0') return NULL;
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz <= 0) { fclose(f); return NULL; }
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
  if (!buf) { fclose(f); return NULL; }
  size_t n = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  buf[n] = '\0';
  if (out_len) *out_len = n;
  return buf;
}

char *cui_read_shader_text(const char *explicit_path, const char *default_filename) {
  if (explicit_path && explicit_path[0] != '\0') {
    uint8_t *data = cui_read_entire_file(explicit_path, NULL);
    if (data) return (char *)data;
  }

  const char *fname = (default_filename && default_filename[0] != '\0') ? default_filename : "ui.hlsl";
  char path_buf[1024];

  static const char *const cwd_prefixes[] = {
    "host/shaders/",
    "../host/shaders/",
    "../../host/shaders/",
    "../../../host/shaders/",
    "shaders/",
    "../shaders/",
    ""
  };
  const size_t cwd_count = sizeof(cwd_prefixes) / sizeof(cwd_prefixes[0]);
  for (size_t i = 0; i < cwd_count; i++) {
    snprintf(path_buf, sizeof(path_buf), "%s%s", cwd_prefixes[i], fname);
    uint8_t *data = cui_read_entire_file(path_buf, NULL);
    if (data) return (char *)data;
  }

  char exe_path[512];
  DWORD len = GetModuleFileNameA(NULL, exe_path, (DWORD)sizeof(exe_path));
  if (len > 0u && len < (DWORD)sizeof(exe_path)) {
    char *slash = strrchr(exe_path, '\\');
    char *fslash = strrchr(exe_path, '/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (slash) {
      *slash = '\0';
      static const char *const exe_prefixes[] = {
        "host\\shaders\\",
        "..\\host\\shaders\\",
        "..\\..\\host\\shaders\\",
        "..\\..\\..\\host\\shaders\\",
        "shaders\\",
        "..\\shaders\\",
        ""
      };
      const size_t exe_count = sizeof(exe_prefixes) / sizeof(exe_prefixes[0]);
      for (size_t i = 0; i < exe_count; i++) {
        snprintf(path_buf, sizeof(path_buf), "%s\\%s%s", exe_path, exe_prefixes[i], fname);
        uint8_t *data = cui_read_entire_file(path_buf, NULL);
        if (data) return (char *)data;
      }
    }
  }

  if (explicit_path && explicit_path[0] != '\0') {
    fprintf(stderr, "CleverUI: Could not open shader '%s' or host/shaders/%s\n", explicit_path, fname);
  } else {
    fprintf(stderr, "CleverUI: Could not open host/shaders/%s\n", fname);
  }
  return NULL;
}

bool cui_write_bgra_bmp(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, uint32_t row_pitch) {
  if (!path || !bgra || w == 0u || h == 0u || row_pitch < w * 4u) {
    return false;
  }
  FILE *f = fopen(path, "wb");
  if (!f) return false;

  uint32_t img_bytes = w * h * 4u;
  uint32_t file_size = 54u + img_bytes;
  uint8_t hdr[54] = {0};
  hdr[0] = 'B'; hdr[1] = 'M';
  memcpy(hdr + 2, &file_size, 4);
  uint32_t off = 54u; memcpy(hdr + 10, &off, 4);
  uint32_t dib = 40u; memcpy(hdr + 14, &dib, 4);
  int32_t bw = (int32_t)w, bh = -(int32_t)h; /* top-down DIB */
  memcpy(hdr + 18, &bw, 4);
  memcpy(hdr + 22, &bh, 4);
  uint16_t planes = 1u, bpp = 32u;
  memcpy(hdr + 26, &planes, 2);
  memcpy(hdr + 28, &bpp, 2);
  memcpy(hdr + 34, &img_bytes, 4);

  bool ok = (fwrite(hdr, 1, 54, f) == 54u);
  const size_t row_bytes = (size_t)w * 4u;
  for (uint32_t y = 0; y < h && ok; y++) {
    if (fwrite(bgra + (size_t)y * (size_t)row_pitch, 1, row_bytes, f) != row_bytes) {
      ok = false;
    }
  }
  if (fclose(f) != 0) ok = false;
  return ok;
}

/* ---- Dynamic Grow-on-Demand CPU Staging Buffers ---- */

bool cui_staging_init(void) {
  g_cui.quads = (QuadInstance *)malloc(sizeof(QuadInstance) * CUI_INIT_QUADS);
  g_cui.glyphs = (GlyphInstance *)malloc(sizeof(GlyphInstance) * CUI_INIT_GLYPHS);
  g_cui.batches = (DrawBatch *)malloc(sizeof(DrawBatch) * CUI_INIT_BATCHES);
  if (!g_cui.quads || !g_cui.glyphs || !g_cui.batches) {
    cui_staging_shutdown();
    return false;
  }
  g_cui.quad_cap = CUI_INIT_QUADS;
  g_cui.glyph_cap = CUI_INIT_GLYPHS;
  g_cui.batch_cap = CUI_INIT_BATCHES;
  g_cui.quad_count = 0u;
  g_cui.glyph_count = 0u;
  g_cui.batch_count = 0u;
  return true;
}

void cui_staging_shutdown(void) {
  free(g_cui.quads);
  free(g_cui.glyphs);
  free(g_cui.batches);
  g_cui.quads = NULL;
  g_cui.glyphs = NULL;
  g_cui.batches = NULL;
  g_cui.quad_cap = 0u;
  g_cui.glyph_cap = 0u;
  g_cui.batch_cap = 0u;
  g_cui.quad_count = 0u;
  g_cui.glyph_count = 0u;
  g_cui.batch_count = 0u;
}

bool cui_reserve_quad(void) {
  if (g_cui.quad_count < g_cui.quad_cap) return true;
  if (g_cui.quad_cap >= CUI_MAX_QUADS) return false;
  uint32_t new_cap = (g_cui.quad_cap > 0u) ? (g_cui.quad_cap * 2u) : CUI_INIT_QUADS;
  if (new_cap > CUI_MAX_QUADS) new_cap = CUI_MAX_QUADS;
  QuadInstance *p = (QuadInstance *)realloc(g_cui.quads, (size_t)new_cap * sizeof(QuadInstance));
  if (!p) return false;
  g_cui.quads = p;
  g_cui.quad_cap = new_cap;
  return true;
}

bool cui_reserve_glyph(void) {
  if (g_cui.glyph_count < g_cui.glyph_cap) return true;
  if (g_cui.glyph_cap >= CUI_MAX_GLYPHS) return false;
  uint32_t new_cap = (g_cui.glyph_cap > 0u) ? (g_cui.glyph_cap * 2u) : CUI_INIT_GLYPHS;
  if (new_cap > CUI_MAX_GLYPHS) new_cap = CUI_MAX_GLYPHS;
  GlyphInstance *p = (GlyphInstance *)realloc(g_cui.glyphs, (size_t)new_cap * sizeof(GlyphInstance));
  if (!p) return false;
  g_cui.glyphs = p;
  g_cui.glyph_cap = new_cap;
  return true;
}

bool cui_append_batch_item(BatchKind kind, uint32_t instance_index) {
  if (g_cui.batch_count > 0u) {
    DrawBatch *b = &g_cui.batches[g_cui.batch_count - 1u];
    if (b->kind == kind &&
        b->clip_x == g_cui.clip_x && b->clip_y == g_cui.clip_y &&
        b->clip_w == g_cui.clip_w && b->clip_h == g_cui.clip_h &&
        b->start + b->count == instance_index) {
      b->count++;
      return true;
    }
  }
  if (g_cui.batch_count >= g_cui.batch_cap) {
    if (g_cui.batch_cap >= CUI_MAX_BATCHES) return false;
    uint32_t new_cap = (g_cui.batch_cap > 0u) ? (g_cui.batch_cap * 2u) : CUI_INIT_BATCHES;
    if (new_cap > CUI_MAX_BATCHES) new_cap = CUI_MAX_BATCHES;
    DrawBatch *p = (DrawBatch *)realloc(g_cui.batches, (size_t)new_cap * sizeof(DrawBatch));
    if (!p) return false;
    g_cui.batches = p;
    g_cui.batch_cap = new_cap;
  }
  DrawBatch *b = &g_cui.batches[g_cui.batch_count++];
  b->kind = kind;
  b->clip_x = g_cui.clip_x;
  b->clip_y = g_cui.clip_y;
  b->clip_w = g_cui.clip_w;
  b->clip_h = g_cui.clip_h;
  b->start = instance_index;
  b->count = 1u;
  return true;
}

/* ---- Host GPU Lifecycle Orchestration ---- */

bool cui_host_init_gpu(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path) {
  memset(&g_cui, 0, sizeof(g_cui));
  g_cui.headless = headless;
  g_cui.width = (w > 0u) ? w : 1u;
  g_cui.height = (h > 0u) ? h : 1u;
  g_cui.start_sec = cui_now_seconds();

  if (!cui_staging_init()) {
    cui_host_shutdown_gpu();
    return false;
  }
  if (!cui_backend_init(hwnd, g_cui.width, g_cui.height, headless, shader_path)) {
    cui_host_shutdown_gpu();
    return false;
  }
  if (!cui_atlas_init()) {
    cui_host_shutdown_gpu();
    return false;
  }
  return true;
}

void cui_host_shutdown_gpu(void) {
  cui_atlas_shutdown();
  cui_backend_shutdown();
  cui_staging_shutdown();
  memset(&g_cui, 0, sizeof(g_cui));
}

/* ---- Pinned C ABI Host Symbols (called by CleverLang `cap class UiGpu`) ---- */

void cui_gpu_begin_frame(uint32_t winW, uint32_t winH, uint32_t clearRgba) {
  (void)winW; (void)winH;
  g_cui.clear_rgba = clearRgba;
  g_cui.quad_count = 0u;
  g_cui.glyph_count = 0u;
  g_cui.batch_count = 0u;
  g_cui.text_call_count = 0u;
  g_cui.clip_x = 0u;
  g_cui.clip_y = 0u;
  g_cui.clip_w = g_cui.width;
  g_cui.clip_h = g_cui.height;
  g_cui.frame_open = true;
}

void cui_gpu_set_clip(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  if (!g_cui.frame_open) return;
  uint32_t rw = g_cui.width;
  uint32_t rh = g_cui.height;
  if (x >= rw || y >= rh || w == 0u || h == 0u) {
    g_cui.clip_x = 0u; g_cui.clip_y = 0u;
    g_cui.clip_w = 0u; g_cui.clip_h = 0u;
    return;
  }
  uint32_t max_w = rw - x;
  uint32_t max_h = rh - y;
  g_cui.clip_x = x;
  g_cui.clip_y = y;
  g_cui.clip_w = (w > max_w) ? max_w : w;
  g_cui.clip_h = (h > max_h) ? max_h : h;
}

void cui_gpu_draw_quad(
    uint32_t x_i32, uint32_t y_i32, uint32_t w, uint32_t h,
    uint32_t radius, uint32_t borderW,
    uint32_t fillTopRgba, uint32_t fillBotRgba, uint32_t borderRgba,
    uint32_t shadowBlur, uint32_t shadowRgba) {
  if (!g_cui.frame_open || w == 0u || h == 0u) return;
  if (g_cui.clip_w == 0u || g_cui.clip_h == 0u) return;
  if (!cui_reserve_quad()) return;

  uint32_t idx = g_cui.quad_count;
  if (!cui_append_batch_item(BATCH_QUAD, idx)) return;

  QuadInstance *q = &g_cui.quads[g_cui.quad_count++];
  q->bounds[0] = (float)(int32_t)x_i32;
  q->bounds[1] = (float)(int32_t)y_i32;
  q->bounds[2] = (float)w;
  q->bounds[3] = (float)h;
  q->params[0] = (float)radius;
  q->params[1] = (float)borderW;
  q->params[2] = (float)shadowBlur;
  q->params[3] = 0.0f;
  cui_unpack_rgba(fillTopRgba, q->fill_top);
  cui_unpack_rgba(fillBotRgba, q->fill_bot);
  cui_unpack_rgba(borderRgba, q->border_col);
  cui_unpack_rgba(shadowRgba, q->shadow_col);
}

void cui_gpu_draw_text(
    uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
    uint32_t rgba, uint8_t *ptr, uint64_t len) {
  cui_draw_text_impl((int32_t)x_i32, (int32_t)y_i32, fontSize, fontKind, rgba, ptr, (size_t)len);
}

void cui_gpu_draw_text_slice(
    uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
    uint32_t rgba, uint8_t *ptr, uint64_t len, uint32_t count) {
  size_t n = ((uint64_t)count < len) ? (size_t)count : (size_t)len;
  cui_draw_text_impl((int32_t)x_i32, (int32_t)y_i32, fontSize, fontKind, rgba, ptr, n);
}

uint32_t cui_gpu_measure_text(uint32_t fontSize, uint32_t fontKind, uint8_t *ptr, uint64_t len) {
  return cui_measure_text_impl(fontSize, fontKind, ptr, (size_t)len);
}

uint32_t cui_gpu_measure_text_slice(uint32_t fontSize, uint32_t fontKind, uint8_t *ptr, uint64_t len, uint32_t count) {
  size_t n = ((uint64_t)count < len) ? (size_t)count : (size_t)len;
  return cui_measure_text_impl(fontSize, fontKind, ptr, n);
}

void cui_gpu_end_frame(void) {
  if (!g_cui.frame_open) return;
  g_cui.frame_open = false;

  g_cui.last_quads = g_cui.quad_count;
  g_cui.last_glyphs = g_cui.glyph_count;
  g_cui.last_batches = g_cui.batch_count;
  g_cui.last_text_calls = g_cui.text_call_count;

  cui_backend_flush_frame();
}

/* ---- Scripted Headless Capture Harness (--capture) ---- */

typedef enum {
  ACT_MOVE = 0,
  ACT_CLICK,
  ACT_DRAG,
  ACT_WHEEL,
  ACT_TYPE,
  ACT_KEY,
} ActionKind;

typedef struct {
  ActionKind kind;
  int32_t x1, y1, x2, y2;
  int32_t delta;
  bool has_pos;
  uint32_t key_code;
  const char *text;
} ScriptAction;

static bool ascii_ieq(const char *a, const char *b) {
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static uint32_t parse_key_arg(const char *s) {
  if (!s || !*s) return 0u;
  if (ascii_ieq(s, "backspace") || ascii_ieq(s, "bs") || ascii_ieq(s, "back")) return 1u;
  if (ascii_ieq(s, "enter") || ascii_ieq(s, "return")) return 2u;
  if (ascii_ieq(s, "esc") || ascii_ieq(s, "escape")) return 3u;
  if (ascii_ieq(s, "tab")) return 4u;
  return (uint32_t)atoi(s);
}

static void print_json_escaped(const char *s, size_t len) {
  putchar('"');
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '\0') break;
    if (c == '"' || c == '\\') { putchar('\\'); putchar((char)c); }
    else if (c >= 32 && c <= 126) putchar((char)c);
    else printf("\\u%04x", (unsigned)c);
  }
  putchar('"');
}

typedef struct {
  const CuiResolvedConfig *cfg;
  int32_t *mem;
  uint8_t *text;
  uint32_t frames;
  uint32_t traps;
  double total_cpu_ms;
  double total_gpu_ms;
  int32_t cur_mx;
  int32_t cur_my;
} CaptureRunner;

static void capture_step_frame(CaptureRunner *r, int32_t mx, int32_t my,
                               uint32_t btns, int32_t wheel, uint32_t key, uint32_t ch) {
  r->cur_mx = mx;
  r->cur_my = my;
  double t0 = cui_now_seconds();
  uint32_t st = r->cfg->frame_fn(r->mem, (uint64_t)r->cfg->mem_len,
                                 r->text, (uint64_t)r->cfg->text_len,
                                 g_cui.width, g_cui.height,
                                 mx, my, btns, wheel, key, ch);
  double t1 = cui_now_seconds();
  if (st != 0u) {
    r->traps++;
    if (r->cfg->reset_fn) r->cfg->reset_fn();
  }
  cui_backend_wait_idle();
  double t2 = cui_now_seconds();
  r->total_cpu_ms += (t1 - t0) * 1000.0;
  r->total_gpu_ms += (t2 - t0) * 1000.0;
  r->frames++;
}

static int run_capture_cli(int argc, char **argv, const CuiResolvedConfig *cfg) {
  const char *out_bmp = NULL;
  const char *shader_path = cfg->shader_path;
  uint32_t cap_w = cfg->width;
  uint32_t cap_h = cfg->height;
  uint32_t min_frames = 6u;
  ScriptAction actions[CUI_MAX_ACTIONS];
  uint32_t action_count = 0u;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
      out_bmp = argv[++i];
    } else if (strcmp(argv[i], "--shader") == 0 && i + 1 < argc) {
      shader_path = argv[++i];
    } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
      int v = atoi(argv[++i]);
      if (v > 0) cap_w = (uint32_t)v;
    } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
      int v = atoi(argv[++i]);
      if (v > 0) cap_h = (uint32_t)v;
    } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
      int n = atoi(argv[++i]);
      if (n > 0) min_frames = (uint32_t)n;
    } else if (strcmp(argv[i], "--move") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_MOVE;
      sscanf(argv[++i], "%d,%d", &a->x1, &a->y1);
    } else if (strcmp(argv[i], "--click") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_CLICK;
      sscanf(argv[++i], "%d,%d", &a->x1, &a->y1);
    } else if (strcmp(argv[i], "--drag") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_DRAG;
      sscanf(argv[++i], "%d,%d,%d,%d", &a->x1, &a->y1, &a->x2, &a->y2);
    } else if (strcmp(argv[i], "--wheel") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_WHEEL;
      const char *arg = argv[++i];
      if (sscanf(arg, "%d,%d,%d", &a->x1, &a->y1, &a->delta) == 3) {
        a->has_pos = true;
      } else {
        a->delta = atoi(arg);
      }
    } else if (strcmp(argv[i], "--type") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_TYPE;
      a->text = argv[++i];
    } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_KEY;
      a->key_code = parse_key_arg(argv[++i]);
    }
  }

  if (!out_bmp) {
    const char *prog = (argc > 0 && argv[0]) ? argv[0] : "app.exe";
    fprintf(stderr,
            "Usage: %s --capture <out.bmp> [--width W] [--height H] [--move X,Y] "
            "[--click X,Y]... [--drag X1,Y1,X2,Y2] [--wheel [X,Y,]D] [--type \"text\"] "
            "[--key K] [--frames N]\n",
            prog);
    return 1;
  }

  if (!cui_host_init_gpu(NULL, cap_w, cap_h, true, shader_path)) {
    fprintf(stderr, "CleverUI: Failed to initialize headless GPU backend\n");
    return 1;
  }

  int32_t *mem = (int32_t *)calloc((size_t)cfg->mem_len, sizeof(int32_t));
  uint8_t *text = (uint8_t *)calloc((size_t)cfg->text_len, sizeof(uint8_t));
  if (!mem || !text) {
    free(mem);
    free(text);
    cui_host_shutdown_gpu();
    return 1;
  }

  CaptureRunner runner = {0};
  runner.cfg = cfg;
  runner.mem = mem;
  runner.text = text;
  runner.cur_mx = (int32_t)(cap_w / 2u);
  runner.cur_my = (int32_t)(cap_h / 2u);

  if (cfg->init_fn) {
    if (cfg->init_fn(mem, (uint64_t)cfg->mem_len, text, (uint64_t)cfg->text_len) != 0u) {
      runner.traps++;
      if (cfg->reset_fn) cfg->reset_fn();
    }
  }

  /* Initial warmup frames */
  for (uint32_t f = 0; f < 3u; f++) {
    capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, 0u, 0u);
  }

  /* Execute scripted actions in exact CLI order */
  for (uint32_t ai = 0; ai < action_count; ai++) {
    const ScriptAction *a = &actions[ai];
    switch (a->kind) {
      case ACT_MOVE:
        capture_step_frame(&runner, a->x1, a->y1, 0u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x1, a->y1, 0u, 0, 0u, 0u);
        break;
      case ACT_CLICK:
        capture_step_frame(&runner, a->x1, a->y1, 0u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x1, a->y1, 1u | 2u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x1, a->y1, 4u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x1, a->y1, 0u, 0, 0u, 0u);
        break;
      case ACT_DRAG: {
        capture_step_frame(&runner, a->x1, a->y1, 0u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x1, a->y1, 1u | 2u, 0, 0u, 0u);
        const int steps = 8;
        for (int s = 1; s <= steps; s++) {
          int32_t ix = a->x1 + ((a->x2 - a->x1) * s) / steps;
          int32_t iy = a->y1 + ((a->y2 - a->y1) * s) / steps;
          capture_step_frame(&runner, ix, iy, 1u, 0, 0u, 0u);
        }
        capture_step_frame(&runner, a->x2, a->y2, 4u, 0, 0u, 0u);
        capture_step_frame(&runner, a->x2, a->y2, 0u, 0, 0u, 0u);
        break;
      }
      case ACT_WHEEL: {
        int32_t wx = a->has_pos ? a->x1 : runner.cur_mx;
        int32_t wy = a->has_pos ? a->y1 : runner.cur_my;
        capture_step_frame(&runner, wx, wy, 0u, a->delta, 0u, 0u);
        capture_step_frame(&runner, wx, wy, 0u, 0, 0u, 0u);
        break;
      }
      case ACT_TYPE:
        if (a->text) {
          for (const char *p = a->text; *p; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch >= 32u && ch <= 126u) {
              capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, 0u, (uint32_t)ch);
            }
          }
          capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, 0u, 0u);
        }
        break;
      case ACT_KEY:
        capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, a->key_code, 0u);
        capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, 0u, 0u);
        break;
    }
  }

  /* Trailing frames so animations & layout settle cleanly */
  uint32_t settle = 2u;
  while (runner.frames < min_frames || settle > 0u) {
    capture_step_frame(&runner, runner.cur_mx, runner.cur_my, 0u, 0, 0u, 0u);
    if (settle > 0u) settle--;
  }

  bool ok = cui_backend_save_offscreen_bmp(out_bmp);
  double avg_cpu = runner.frames > 0u ? (runner.total_cpu_ms / (double)runner.frames) : 0.0;
  double avg_gpu = runner.frames > 0u ? (runner.total_gpu_ms / (double)runner.frames) : 0.0;
  double ws_mb = 0.0, priv_mb = 0.0;
  cui_query_memory_mb(&ws_mb, &priv_mb);

  printf("{\"ok\":%s,\"out\":", ok ? "true" : "false");
  print_json_escaped(out_bmp, strlen(out_bmp));
  printf(",\"width\":%u,\"height\":%u,\"adapter\":", g_cui.width, g_cui.height);
  print_json_escaped(g_cui.adapter_name, strlen(g_cui.adapter_name));
  printf(",\"backend\":");
  print_json_escaped(g_cui.backend_name, strlen(g_cui.backend_name));
  printf(",\"atlas_oversampled\":%s,\"frames\":%u,\"traps\":%u,\"gpu_errors\":%u,"
         "\"batches\":%u,\"quads\":%u,\"glyphs\":%u,\"text_calls\":%u,"
         "\"avg_cpu_ms\":%.3f,\"avg_gpu_ms\":%.3f,"
         "\"working_set_mb\":%.2f,\"private_mb\":%.2f,\"mem\":[",
         g_cui.atlas_oversampled ? "true" : "false",
         runner.frames, runner.traps, g_cui.gpu_errors,
         g_cui.last_batches, g_cui.last_quads, g_cui.last_glyphs, g_cui.last_text_calls,
         avg_cpu, avg_gpu, ws_mb, priv_mb);
  uint32_t mem_dump = cfg->mem_len < 10u ? cfg->mem_len : 10u;
  for (uint32_t i = 0; i < mem_dump; i++) {
    printf("%s%d", i == 0u ? "" : ",", mem[i]);
  }
  printf("],\"text\":");
  print_json_escaped((const char *)text, (size_t)cfg->text_len);
  printf("}\n");

  bool pass = ok && runner.traps == 0u && g_cui.gpu_errors == 0u;
  free(mem);
  free(text);
  cui_host_shutdown_gpu();
  return pass ? 0 : 1;
}

/* ---- Public Host SDK Entrypoint ---- */

static bool resolve_config(const CuiAppConfig *in, CuiResolvedConfig *out) {
  if (!in || !in->frame_fn) {
    fprintf(stderr, "CleverUI: cui_host_run requires a valid CuiAppConfig with frame_fn set\n");
    return false;
  }
  out->title = (in->title && in->title[0] != '\0') ? in->title : "CleverUI App";
  out->width = (in->width > 0u) ? in->width : CUI_DEFAULT_WIN_W;
  out->height = (in->height > 0u) ? in->height : CUI_DEFAULT_WIN_H;
  if (in->mem_len == 0u) {
    out->mem_len = CUI_DEFAULT_MEM_LEN;
  } else if (in->mem_len > CUI_MAX_MEM_LEN) {
    out->mem_len = CUI_MAX_MEM_LEN;
  } else {
    out->mem_len = in->mem_len;
  }
  if (in->text_len == 0u) {
    out->text_len = CUI_DEFAULT_TEXT_LEN;
  } else if (in->text_len > CUI_MAX_TEXT_LEN) {
    out->text_len = CUI_MAX_TEXT_LEN;
  } else {
    out->text_len = in->text_len;
  }
  out->shader_path = in->shader_path;
  out->init_fn = in->init_fn;
  out->frame_fn = in->frame_fn;
  out->reset_fn = in->reset_fn;
  return true;
}

int cui_host_run(int argc, char **argv, const CuiAppConfig *cfg) {
  CuiResolvedConfig resolved;
  if (!resolve_config(cfg, &resolved)) {
    return 1;
  }

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--capture") == 0) {
      return run_capture_cli(argc, argv, &resolved);
    }
  }

  return cui_win32_run(&resolved);
}

/* ============================================================================
 * App-Owned Window & Frame-Loop Capability (`cap class UiApp` -> `cui_app_*`)
 * ============================================================================ */

typedef struct {
  int32_t  mx;
  int32_t  my;
  uint32_t btns;
  int32_t  wheel;
  uint32_t key;
  uint32_t ch;
} CaptureStep;

typedef struct {
  int          argc;
  char       **argv;
  int          exit_code;

  bool         open;
  bool         capture_mode;
  char         title[160];
  const char  *capture_out_bmp;

  /* Current frame input + persistent immediate-mode IDs */
  int32_t      mouse_x;
  int32_t      mouse_y;
  uint32_t     mouse_btns;
  int32_t      wheel_delta;
  uint32_t     key_code;
  uint32_t     char_code;
  uint32_t     ticks;
  uint32_t     hot_id;
  uint32_t     active_id;
  uint32_t     focused_id;
  double       frame_t0;

  /* Capture schedule & timing */
  CaptureStep *steps;
  uint32_t     step_count;
  uint32_t     step_cap;
  uint32_t     step_idx;
  uint32_t     frames_done;
  double       total_cpu_ms;
  double       total_gpu_ms;

  /* App-reported telemetry snapshot (for --capture JSON) */
  int32_t      stats[10];
  char         text[256];
  uint32_t     text_len;
} CuiAppRuntime;

static CuiAppRuntime g_app;

void cui_host_set_args(int argc, char **argv) {
  g_app.argc = argc;
  g_app.argv = argv;
  g_app.exit_code = 0;
}

int cui_host_exit_code(void) {
  return g_app.exit_code;
}

static void app_push_step(int32_t mx, int32_t my, uint32_t btns,
                          int32_t wheel, uint32_t key, uint32_t ch) {
  if (g_app.step_count >= g_app.step_cap) {
    uint32_t new_cap = (g_app.step_cap > 0u) ? (g_app.step_cap * 2u) : 64u;
    CaptureStep *p = (CaptureStep *)realloc(g_app.steps, (size_t)new_cap * sizeof(CaptureStep));
    if (!p) return;
    g_app.steps = p;
    g_app.step_cap = new_cap;
  }
  CaptureStep *s = &g_app.steps[g_app.step_count++];
  s->mx = mx;
  s->my = my;
  s->btns = btns;
  s->wheel = wheel;
  s->key = key;
  s->ch = ch;
}

static bool app_prepare_capture(uint32_t default_w, uint32_t default_h) {
  const char *out_bmp = NULL;
  const char *shader_path = NULL;
  uint32_t cap_w = (default_w > 0u) ? default_w : CUI_DEFAULT_WIN_W;
  uint32_t cap_h = (default_h > 0u) ? default_h : CUI_DEFAULT_WIN_H;
  uint32_t min_frames = 6u;
  ScriptAction actions[CUI_MAX_ACTIONS];
  uint32_t action_count = 0u;

  for (int i = 1; i < g_app.argc; i++) {
    const char *arg = g_app.argv[i];
    if (strcmp(arg, "--capture") == 0 && i + 1 < g_app.argc) {
      out_bmp = g_app.argv[++i];
    } else if (strcmp(arg, "--shader") == 0 && i + 1 < g_app.argc) {
      shader_path = g_app.argv[++i];
    } else if (strcmp(arg, "--width") == 0 && i + 1 < g_app.argc) {
      int v = atoi(g_app.argv[++i]);
      if (v > 0) cap_w = (uint32_t)v;
    } else if (strcmp(arg, "--height") == 0 && i + 1 < g_app.argc) {
      int v = atoi(g_app.argv[++i]);
      if (v > 0) cap_h = (uint32_t)v;
    } else if (strcmp(arg, "--frames") == 0 && i + 1 < g_app.argc) {
      int n = atoi(g_app.argv[++i]);
      if (n > 0) min_frames = (uint32_t)n;
    } else if (strcmp(arg, "--move") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_MOVE;
      sscanf(g_app.argv[++i], "%d,%d", &a->x1, &a->y1);
    } else if (strcmp(arg, "--click") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_CLICK;
      sscanf(g_app.argv[++i], "%d,%d", &a->x1, &a->y1);
    } else if (strcmp(arg, "--drag") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_DRAG;
      sscanf(g_app.argv[++i], "%d,%d,%d,%d", &a->x1, &a->y1, &a->x2, &a->y2);
    } else if (strcmp(arg, "--wheel") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_WHEEL;
      const char *val = g_app.argv[++i];
      if (sscanf(val, "%d,%d,%d", &a->x1, &a->y1, &a->delta) == 3) {
        a->has_pos = true;
      } else {
        a->delta = atoi(val);
      }
    } else if (strcmp(arg, "--type") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_TYPE;
      a->text = g_app.argv[++i];
    } else if (strcmp(arg, "--key") == 0 && i + 1 < g_app.argc && action_count < CUI_MAX_ACTIONS) {
      ScriptAction *a = &actions[action_count++];
      memset(a, 0, sizeof(*a));
      a->kind = ACT_KEY;
      a->key_code = parse_key_arg(g_app.argv[++i]);
    }
  }

  if (!out_bmp) {
    fprintf(stderr, "CleverUI: --capture requires an output .bmp path\n");
    g_app.exit_code = 1;
    return false;
  }

  if (!cui_host_init_gpu(NULL, cap_w, cap_h, true, shader_path)) {
    fprintf(stderr, "CleverUI: Failed to initialize headless GPU backend\n");
    g_app.exit_code = 1;
    return false;
  }

  g_app.capture_out_bmp = out_bmp;
  int32_t cur_mx = (int32_t)(cap_w / 2u);
  int32_t cur_my = (int32_t)(cap_h / 2u);

  for (uint32_t f = 0; f < 3u; f++) {
    app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
  }
  for (uint32_t ai = 0; ai < action_count; ai++) {
    const ScriptAction *a = &actions[ai];
    switch (a->kind) {
      case ACT_MOVE:
        cur_mx = a->x1; cur_my = a->y1;
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        break;
      case ACT_CLICK:
        cur_mx = a->x1; cur_my = a->y1;
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        app_push_step(cur_mx, cur_my, 1u | 2u, 0, 0u, 0u);
        app_push_step(cur_mx, cur_my, 4u, 0, 0u, 0u);
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        break;
      case ACT_DRAG: {
        app_push_step(a->x1, a->y1, 0u, 0, 0u, 0u);
        app_push_step(a->x1, a->y1, 1u | 2u, 0, 0u, 0u);
        const int steps = 8;
        for (int s = 1; s <= steps; s++) {
          int32_t ix = a->x1 + ((a->x2 - a->x1) * s) / steps;
          int32_t iy = a->y1 + ((a->y2 - a->y1) * s) / steps;
          app_push_step(ix, iy, 1u, 0, 0u, 0u);
        }
        cur_mx = a->x2; cur_my = a->y2;
        app_push_step(cur_mx, cur_my, 4u, 0, 0u, 0u);
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        break;
      }
      case ACT_WHEEL:
        if (a->has_pos) { cur_mx = a->x1; cur_my = a->y1; }
        app_push_step(cur_mx, cur_my, 0u, a->delta, 0u, 0u);
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        break;
      case ACT_TYPE:
        if (a->text) {
          for (const char *p = a->text; *p; p++) {
            unsigned char ch = (unsigned char)*p;
            if (ch >= 32u && ch <= 126u) {
              app_push_step(cur_mx, cur_my, 0u, 0, 0u, (uint32_t)ch);
            }
          }
          app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        }
        break;
      case ACT_KEY:
        app_push_step(cur_mx, cur_my, 0u, 0, a->key_code, 0u);
        app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
        break;
    }
  }
  uint32_t settle = 2u;
  while (g_app.step_count < min_frames || settle > 0u) {
    app_push_step(cur_mx, cur_my, 0u, 0, 0u, 0u);
    if (settle > 0u) settle--;
  }
  return true;
}

void cui_app_open_window(uint8_t *title, uint64_t title_len, uint32_t width, uint32_t height) {
  int saved_argc = g_app.argc;
  char **saved_argv = g_app.argv;
  free(g_app.steps);
  memset(&g_app, 0, sizeof(g_app));
  g_app.argc = saved_argc;
  g_app.argv = saved_argv;

  size_t n = (title && title_len > 0u) ? (size_t)title_len : 0u;
  if (n >= sizeof(g_app.title)) n = sizeof(g_app.title) - 1u;
  if (n > 0u) {
    memcpy(g_app.title, title, n);
    g_app.title[n] = '\0';
  } else {
    snprintf(g_app.title, sizeof(g_app.title), "CleverUI App");
  }

  const char *shader_path = NULL;
  bool wants_capture = false;
  for (int i = 1; i < g_app.argc; i++) {
    if (strcmp(g_app.argv[i], "--capture") == 0) wants_capture = true;
    else if (strcmp(g_app.argv[i], "--shader") == 0 && i + 1 < g_app.argc) {
      shader_path = g_app.argv[++i];
    }
  }

  g_app.capture_mode = wants_capture;
  if (wants_capture) {
    g_app.open = app_prepare_capture(width, height);
  } else {
    g_app.open = cui_win32_open(g_app.title, width, height, shader_path);
    if (!g_app.open) g_app.exit_code = 1;
  }
}

bool cui_app_next_frame(void) {
  if (!g_app.open) return false;

  if (g_app.capture_mode) {
    if (g_app.step_idx >= g_app.step_count) {
      bool ok = cui_backend_save_offscreen_bmp(g_app.capture_out_bmp);
      double avg_cpu = g_app.frames_done > 0u ? (g_app.total_cpu_ms / (double)g_app.frames_done) : 0.0;
      double avg_gpu = g_app.frames_done > 0u ? (g_app.total_gpu_ms / (double)g_app.frames_done) : 0.0;
      double ws_mb = 0.0, priv_mb = 0.0;
      cui_query_memory_mb(&ws_mb, &priv_mb);

      printf("{\"ok\":%s,\"out\":", ok ? "true" : "false");
      print_json_escaped(g_app.capture_out_bmp, strlen(g_app.capture_out_bmp));
      printf(",\"width\":%u,\"height\":%u,\"adapter\":", g_cui.width, g_cui.height);
      print_json_escaped(g_cui.adapter_name, strlen(g_cui.adapter_name));
      printf(",\"backend\":");
      print_json_escaped(g_cui.backend_name, strlen(g_cui.backend_name));
      printf(",\"atlas_oversampled\":%s,\"frames\":%u,\"traps\":0,\"gpu_errors\":%u,"
             "\"batches\":%u,\"quads\":%u,\"glyphs\":%u,\"text_calls\":%u,"
             "\"avg_cpu_ms\":%.3f,\"avg_gpu_ms\":%.3f,"
             "\"working_set_mb\":%.2f,\"private_mb\":%.2f,\"mem\":[",
             g_cui.atlas_oversampled ? "true" : "false",
             g_app.frames_done, g_cui.gpu_errors,
             g_cui.last_batches, g_cui.last_quads, g_cui.last_glyphs, g_cui.last_text_calls,
             avg_cpu, avg_gpu, ws_mb, priv_mb);
      for (uint32_t i = 0; i < 10u; i++) {
        printf("%s%d", i == 0u ? "" : ",", g_app.stats[i]);
      }
      printf("],\"text\":");
      print_json_escaped(g_app.text, g_app.text_len);
      printf("}\n");
      fflush(stdout);

      g_app.exit_code = (ok && g_cui.gpu_errors == 0u) ? 0 : 1;
      return false;
    }

    const CaptureStep *s = &g_app.steps[g_app.step_idx++];
    g_app.mouse_x = s->mx;
    g_app.mouse_y = s->my;
    g_app.mouse_btns = s->btns;
    g_app.wheel_delta = s->wheel;
    g_app.key_code = s->key;
    g_app.char_code = s->ch;
    g_app.ticks++;
    g_app.stats[0] = (int32_t)g_app.ticks;
    g_app.frame_t0 = cui_now_seconds();
    return true;
  }

  if (!cui_win32_poll_frame(&g_app.mouse_x, &g_app.mouse_y, &g_app.mouse_btns,
                            &g_app.wheel_delta, &g_app.key_code, &g_app.char_code)) {
    return false;
  }
  g_app.ticks++;
  g_app.stats[0] = (int32_t)g_app.ticks;
  g_app.frame_t0 = cui_now_seconds();
  return true;
}

void cui_app_commit_ui(uint32_t hotId, uint32_t activeId, uint32_t focusedId,
                       uint32_t quads, uint32_t texts) {
  g_app.hot_id = hotId;
  g_app.active_id = activeId;
  g_app.focused_id = focusedId;
  g_app.stats[3] = (int32_t)quads;
  g_app.stats[4] = (int32_t)texts;
  g_app.stats[5] = (int32_t)hotId;
  g_app.stats[6] = (int32_t)activeId;
  g_app.stats[7] = (int32_t)focusedId;

  double t1 = cui_now_seconds();
  if (g_app.capture_mode) {
    cui_backend_wait_idle();
    double t2 = cui_now_seconds();
    g_app.total_cpu_ms += (t1 - g_app.frame_t0) * 1000.0;
    g_app.total_gpu_ms += (t2 - g_app.frame_t0) * 1000.0;
    g_app.frames_done++;
  } else {
    cui_win32_end_frame(g_app.title, (t1 - g_app.frame_t0) * 1000.0, 0u);
  }
}

void cui_app_report_stat(uint32_t slot, uint32_t value_i32) {
  if (slot < 10u) {
    g_app.stats[slot] = (int32_t)value_i32;
  }
}

void cui_app_report_text(uint8_t *ptr, uint64_t len, uint32_t count) {
  size_t n = ((uint64_t)count < len) ? (size_t)count : (size_t)len;
  if (n >= sizeof(g_app.text)) n = sizeof(g_app.text) - 1u;
  if (ptr && n > 0u) {
    memcpy(g_app.text, ptr, n);
  }
  g_app.text[n] = '\0';
  g_app.text_len = (uint32_t)n;
}

void cui_app_close(void) {
  if (g_app.open) {
    if (g_app.capture_mode) {
      cui_host_shutdown_gpu();
    } else {
      cui_win32_close();
    }
    g_app.open = false;
  }
  free(g_app.steps);
  g_app.steps = NULL;
  g_app.step_count = 0u;
  g_app.step_cap = 0u;
  g_app.step_idx = 0u;
}

uint32_t cui_app_win_w(void)       { return g_cui.width; }
uint32_t cui_app_win_h(void)       { return g_cui.height; }
uint32_t cui_app_mouse_x(void)     { return (uint32_t)g_app.mouse_x; }
uint32_t cui_app_mouse_y(void)     { return (uint32_t)g_app.mouse_y; }
uint32_t cui_app_mouse_btns(void)  { return g_app.mouse_btns; }
uint32_t cui_app_wheel_delta(void) { return (uint32_t)g_app.wheel_delta; }
uint32_t cui_app_key_code(void)    { return g_app.key_code; }
uint32_t cui_app_char_code(void)   { return g_app.char_code; }
uint32_t cui_app_ticks(void)       { return g_app.ticks; }
uint32_t cui_app_active_id(void)   { return g_app.active_id; }
uint32_t cui_app_focused_id(void)  { return g_app.focused_id; }
uint32_t cui_app_hot_id(void)      { return g_app.hot_id; }
