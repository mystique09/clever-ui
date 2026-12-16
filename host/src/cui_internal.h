#ifndef CUI_INTERNAL_H
#define CUI_INTERNAL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "stb_truetype.h"

#include "clever_ui_host.h"

#define CUI_DEFAULT_WIN_W    1280u
#define CUI_DEFAULT_WIN_H    720u
#define CUI_DEFAULT_MEM_LEN  256u
#define CUI_MAX_MEM_LEN      1024u
#define CUI_DEFAULT_TEXT_LEN 256u
#define CUI_MAX_TEXT_LEN     4096u

#define CUI_INIT_QUADS       256u
#define CUI_INIT_GLYPHS      2048u
#define CUI_INIT_BATCHES     256u
#define CUI_MAX_QUADS        16384u
#define CUI_MAX_GLYPHS       65536u
#define CUI_MAX_BATCHES      8192u

#define CUI_ATLAS_W          1024u
#define CUI_ATLAS_H          1024u
#define CUI_FONT_KINDS       2u
#define CUI_FONT_SIZE_COUNT  9u
#define CUI_ASCII_FIRST      32
#define CUI_ASCII_COUNT      95
#define CUI_EXTRA_COUNT      8

/* ---- GPU Data Layouts (must match host/shaders/ui.hlsl and ui.wgsl byte-for-byte) ---- */

typedef struct {
  float viewport[2];
  float inv_viewport[2];
  float flags[4]; /* x = is_srgb_target, y = time_sec, z = 0, w = 0 */
} GlobalsUniform;

typedef struct {
  float bounds[4];     /* x, y, w, h */
  float params[4];     /* radius, border_w, shadow_blur, 0 */
  float fill_top[4];   /* r, g, b, a */
  float fill_bot[4];   /* r, g, b, a */
  float border_col[4]; /* r, g, b, a */
  float shadow_col[4]; /* r, g, b, a */
} QuadInstance;

typedef struct {
  float rect[4];  /* x0, y0, x1, y1 */
  float uv[4];    /* u0, v0, u1, v1 */
  float color[4]; /* r, g, b, a */
} GlyphInstance;

typedef enum {
  BATCH_QUAD = 0,
  BATCH_GLYPH = 1,
} BatchKind;

typedef struct {
  BatchKind kind;
  uint32_t clip_x;
  uint32_t clip_y;
  uint32_t clip_w;
  uint32_t clip_h;
  uint32_t start;
  uint32_t count;
} DrawBatch;

/* ---- Font Atlas Structures (zero kept TTF bytes after init) ---- */

typedef struct {
  float size_px;
  float em_scale;
  float cap_height;
  float baseline_off;
  stbtt_packedchar ascii[CUI_ASCII_COUNT];
  stbtt_packedchar extra[CUI_EXTRA_COUNT];
} FontSizeMetrics;

typedef struct {
  bool loaded;
  int16_t kern_ascii[CUI_ASCII_COUNT][CUI_ASCII_COUNT]; /* unscaled font units; 18 KB per font! */
  char path[MAX_PATH];
  FontSizeMetrics sizes[CUI_FONT_SIZE_COUNT];
} UiFont;

/* ---- Shared Backend-Agnostic Host State ---- */

typedef struct {
  bool     headless;
  uint32_t width;
  uint32_t height;
  char     adapter_name[160];
  char     backend_name[32];
  uint32_t gpu_errors;

  float white_u;
  float white_v;
  bool  atlas_oversampled;
  UiFont fonts[CUI_FONT_KINDS];

  QuadInstance  *quads;
  uint32_t       quad_cap;
  uint32_t       quad_count;
  GlyphInstance *glyphs;
  uint32_t       glyph_cap;
  uint32_t       glyph_count;
  DrawBatch     *batches;
  uint32_t       batch_cap;
  uint32_t       batch_count;

  uint32_t text_call_count;
  uint32_t clip_x;
  uint32_t clip_y;
  uint32_t clip_w;
  uint32_t clip_h;
  uint32_t clear_rgba;
  bool     frame_open;
  double   start_sec;

  uint32_t last_quads;
  uint32_t last_glyphs;
  uint32_t last_batches;
  uint32_t last_text_calls;
} CuiHostState;

extern CuiHostState g_cui;

/* Normalized application config with validated defaults */
typedef struct {
  const char *title;
  uint32_t    width;
  uint32_t    height;
  uint32_t    mem_len;
  uint32_t    text_len;
  const char *shader_path;
  CuiInitFn   init_fn;
  CuiFrameFn  frame_fn;
  CuiResetFn  reset_fn;
} CuiResolvedConfig;

/* ---- Shared Backend-Agnostic Staging, IO, BMP & Telemetry Helpers (cui_capture.c) ---- */
double cui_now_seconds(void);
void cui_unpack_rgba(uint32_t rgba, float out[4]);
double cui_srgb_to_linear(double c);
uint8_t *cui_read_entire_file(const char *path, size_t *out_len);
char *cui_read_shader_text(const char *explicit_path, const char *default_filename);
bool cui_staging_init(void);
void cui_staging_shutdown(void);
bool cui_reserve_quad(void);
bool cui_reserve_glyph(void);
bool cui_append_batch_item(BatchKind kind, uint32_t instance_index);
bool cui_write_bgra_bmp(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, uint32_t row_pitch);
void cui_query_memory_mb(double *working_set_mb, double *private_mb);
bool cui_host_init_gpu(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path);
void cui_host_shutdown_gpu(void);

/* ---- Pluggable GPU Backend Interface (implemented by cui_d3d11.c OR cui_wgpu.c) ----
 *
 * Lifecycle order executed by cui_host_init_gpu():
 *   1. g_cui is zeroed and width/height/headless/start_sec are populated.
 *   2. cui_staging_init() allocates dynamic CPU staging buffers in g_cui.
 *   3. cui_backend_init() initializes GPU device/targets/shaders/pipelines
 *      (must NOT memset g_cui; only zero backend-private state and populate
 *       g_cui.adapter_name / g_cui.backend_name / g_cui.width / g_cui.height).
 *   4. cui_atlas_init() packs fonts, frees TTF bytes, and calls cui_backend_upload_atlas().
 *
 * Shutdown order executed by cui_host_shutdown_gpu():
 *   1. cui_atlas_shutdown()
 *   2. cui_backend_shutdown() (must NOT free g_cui.quads/glyphs/batches)
 *   3. cui_staging_shutdown()
 */
bool cui_backend_init(HWND hwnd, uint32_t w, uint32_t h, bool headless, const char *shader_path);
void cui_backend_configure_targets(uint32_t w, uint32_t h);
bool cui_backend_upload_atlas(const uint8_t *pixels_r8, uint32_t w, uint32_t h);
void cui_backend_flush_frame(void);
void cui_backend_wait_idle(void);
bool cui_backend_save_offscreen_bmp(const char *path);
void cui_backend_shutdown(void);

/* ---- cui_atlas.c internal API ---- */
bool cui_atlas_init(void);
void cui_atlas_shutdown(void);
void cui_draw_text_impl(int32_t x, int32_t y, uint32_t fontSize, uint32_t fontKind,
                        uint32_t rgba, const uint8_t *ptr, size_t n);
uint32_t cui_measure_text_impl(uint32_t fontSize, uint32_t fontKind,
                               const uint8_t *ptr, size_t n);

/* ---- cui_win32.c internal API ---- */
bool cui_win32_open(const char *title, uint32_t width, uint32_t height, const char *shader_path);
bool cui_win32_poll_frame(int32_t *out_mx, int32_t *out_my, uint32_t *out_btns,
                          int32_t *out_wheel, uint32_t *out_key, uint32_t *out_ch);
void cui_win32_end_frame(const char *title, double frame_ms, uint32_t trap_count);
void cui_win32_close(void);
int cui_win32_run(const CuiResolvedConfig *cfg);

#endif /* CUI_INTERNAL_H */
