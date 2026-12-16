#ifndef CLEVER_UI_HOST_H
#define CLEVER_UI_HOST_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * CleverUI Reusable Pure-C11 GPU Host SDK (Win32 + D3D11 / wgpu-native + stb_truetype)
 *
 * Primary app-owned model (matching egui/eframe ergonomics):
 *   Standalone CleverLang apps write `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`,
 *   open their window via `app.openWindow(...)`, hold state in normal typed CleverLang variables,
 *   and drive `while (app.nextFrame()) { app.frame(...) { ui, g -> ... } }`.
 *   Linking `build/host/cui_entry.o` provides a 10-line C `main()` trampoline calling `appMain`.
 *
 * Custom C/C++ embedders can omit `cui_entry.o`, link `build/libclever_ui_host.a` alone,
 * and either call `cui_host_set_args` + `appMain` or use the callback runner `cui_host_run()`.
 *
 * Input bitflags (`cui_app_mouse_btns` / `CuiFrameFn`):
 *   mouse_btns: bit 0 (1) = LMB held, bit 1 (2) = LMB pressed,
 *               bit 2 (4) = LMB released, bit 3 (8) = RMB held.
 *   wheel_delta: signed mouse wheel notches (positive = up, negative = down).
 *   key_code:    0 = none, 1 = Backspace, 2 = Enter, 3 = Escape, 4 = Tab.
 *   char_code:   printable ASCII 32..126 typed this frame (0 if none).
 */

/* Store process CLI arguments so `cui_app_open_window` can enter `--capture` QA mode. */
void cui_host_set_args(int argc, char **argv);
/* Exit code computed by the host (0 on success, non-zero if capture/GPU failed). */
int cui_host_exit_code(void);

/* Optional callback-based runner for custom C/C++ hosts embedding CleverUI. */
typedef uint32_t (*CuiInitFn)(int32_t *mem, uint64_t mem_len,
                              uint8_t *text_buf, uint64_t text_len);
typedef uint32_t (*CuiFrameFn)(int32_t *mem, uint64_t mem_len,
                               uint8_t *text_buf, uint64_t text_len,
                               uint32_t win_w, uint32_t win_h,
                               int32_t mouse_x, int32_t mouse_y,
                               uint32_t mouse_btns, int32_t wheel_delta,
                               uint32_t key_code, uint32_t char_code);
typedef void (*CuiResetFn)(void);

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

int cui_host_run(int argc, char **argv, const CuiAppConfig *cfg);

/*
 * Pinned C ABI symbols exported by the host SDK for CleverLang `cap class UiApp`.
 */
void cui_app_open_window(uint8_t *title, uint64_t title_len, uint32_t width, uint32_t height);
bool cui_app_next_frame(void);
void cui_app_close(void);
uint32_t cui_app_win_w(void);
uint32_t cui_app_win_h(void);
uint32_t cui_app_mouse_x(void);
uint32_t cui_app_mouse_y(void);
uint32_t cui_app_mouse_btns(void);
uint32_t cui_app_wheel_delta(void);
uint32_t cui_app_key_code(void);
uint32_t cui_app_char_code(void);
uint32_t cui_app_ticks(void);
uint32_t cui_app_active_id(void);
uint32_t cui_app_focused_id(void);
uint32_t cui_app_hot_id(void);
void cui_app_commit_ui(uint32_t hotId, uint32_t activeId, uint32_t focusedId,
                       uint32_t quads, uint32_t texts);
void cui_app_report_stat(uint32_t slot, uint32_t value_i32);
void cui_app_report_text(uint8_t *ptr, uint64_t len, uint32_t count);

/*
 * Pinned C ABI symbols exported by the host SDK for CleverLang `cap class UiGpu`.
 */
void cui_gpu_begin_frame(uint32_t winW, uint32_t winH, uint32_t clearRgba);
void cui_gpu_set_clip(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void cui_gpu_draw_quad(uint32_t x_i32, uint32_t y_i32, uint32_t w, uint32_t h,
                       uint32_t radius, uint32_t borderW,
                       uint32_t fillTopRgba, uint32_t fillBotRgba, uint32_t borderRgba,
                       uint32_t shadowBlur, uint32_t shadowRgba);
void cui_gpu_draw_text(uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
                       uint32_t rgba, uint8_t *ptr, uint64_t len);
void cui_gpu_draw_text_slice(uint32_t x_i32, uint32_t y_i32, uint32_t fontSize, uint32_t fontKind,
                             uint32_t rgba, uint8_t *ptr, uint64_t len, uint32_t count);
uint32_t cui_gpu_measure_text(uint32_t fontSize, uint32_t fontKind, uint8_t *ptr, uint64_t len);
uint32_t cui_gpu_measure_text_slice(uint32_t fontSize, uint32_t fontKind,
                                    uint8_t *ptr, uint64_t len, uint32_t count);
void cui_gpu_end_frame(void);

#ifdef __cplusplus
}
#endif

#endif /* CLEVER_UI_HOST_H */
