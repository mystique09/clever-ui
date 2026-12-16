/*
 * CleverUI Host SDK — DPI-Aware Win32 Window & Interactive Loop (cui_win32.c)
 *
 * Creates a native 1:1 physical-pixel Win32 window, pumps mouse/wheel/keyboard
 * events into CleverLang's uiFrame, and displays live FPS, RAM, and GPU
 * telemetry in the window titlebar.
 */

#include "cui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CUI_INPUT_Q_CAP 64u

static bool     g_running = true;
static bool     g_gpu_ready = false;
static HWND     g_hwnd = NULL;
static int32_t  g_mouse_x = 0;
static int32_t  g_mouse_y = 0;
static bool     g_lmb_held = false;
static bool     g_rmb_held = false;
static bool     g_lmb_pressed = false;
static bool     g_lmb_released = false;
static int32_t  g_wheel_accum = 0;

static uint32_t g_key_q[CUI_INPUT_Q_CAP];
static uint32_t g_key_head = 0u, g_key_tail = 0u;
static uint32_t g_char_q[CUI_INPUT_Q_CAP];
static uint32_t g_char_head = 0u, g_char_tail = 0u;

static void reset_input_state(void) {
  g_running = true;
  g_gpu_ready = false;
  g_hwnd = NULL;
  g_mouse_x = 0;
  g_mouse_y = 0;
  g_lmb_held = false;
  g_rmb_held = false;
  g_lmb_pressed = false;
  g_lmb_released = false;
  g_wheel_accum = 0;
  g_key_head = g_key_tail = 0u;
  g_char_head = g_char_tail = 0u;
}

static void push_key(uint32_t k) {
  uint32_t next = (g_key_tail + 1u) % CUI_INPUT_Q_CAP;
  if (next != g_key_head) { g_key_q[g_key_tail] = k; g_key_tail = next; }
}

static uint32_t pop_key(void) {
  if (g_key_head == g_key_tail) return 0u;
  uint32_t v = g_key_q[g_key_head];
  g_key_head = (g_key_head + 1u) % CUI_INPUT_Q_CAP;
  return v;
}

static void push_char(uint32_t c) {
  uint32_t next = (g_char_tail + 1u) % CUI_INPUT_Q_CAP;
  if (next != g_char_head) { g_char_q[g_char_tail] = c; g_char_tail = next; }
}

static uint32_t pop_char(void) {
  if (g_char_head == g_char_tail) return 0u;
  uint32_t v = g_char_q[g_char_head];
  g_char_head = (g_char_head + 1u) % CUI_INPUT_Q_CAP;
  return v;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_DESTROY:
      g_running = false;
      PostQuitMessage(0);
      return 0;

    case WM_SIZE: {
      uint32_t nw = LOWORD(lp), nh = HIWORD(lp);
      if (g_gpu_ready && !g_cui.headless && nw > 0u && nh > 0u &&
          (nw != g_cui.width || nh != g_cui.height)) {
        cui_backend_configure_targets(nw, nh);
      }
      return 0;
    }

    case WM_MOUSEMOVE:
      g_mouse_x = (int32_t)(short)LOWORD(lp);
      g_mouse_y = (int32_t)(short)HIWORD(lp);
      return 0;

    case WM_LBUTTONDOWN:
      g_mouse_x = (int32_t)(short)LOWORD(lp);
      g_mouse_y = (int32_t)(short)HIWORD(lp);
      g_lmb_held = true;
      g_lmb_pressed = true;
      SetCapture(hwnd);
      return 0;

    case WM_LBUTTONUP:
      g_mouse_x = (int32_t)(short)LOWORD(lp);
      g_mouse_y = (int32_t)(short)HIWORD(lp);
      g_lmb_held = false;
      g_lmb_released = true;
      if (GetCapture() == hwnd) ReleaseCapture();
      return 0;

    case WM_RBUTTONDOWN:
      g_mouse_x = (int32_t)(short)LOWORD(lp);
      g_mouse_y = (int32_t)(short)HIWORD(lp);
      g_rmb_held = true;
      return 0;

    case WM_RBUTTONUP:
      g_mouse_x = (int32_t)(short)LOWORD(lp);
      g_mouse_y = (int32_t)(short)HIWORD(lp);
      g_rmb_held = false;
      return 0;

    case WM_MOUSEWHEEL: {
      POINT pt = {(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
      ScreenToClient(hwnd, &pt);
      g_mouse_x = (int32_t)pt.x;
      g_mouse_y = (int32_t)pt.y;
      short zdelta = (short)HIWORD(wp);
      g_wheel_accum += (int32_t)zdelta;
      return 0;
    }

    case WM_KILLFOCUS:
    case WM_CAPTURECHANGED:
      g_lmb_held = false;
      g_rmb_held = false;
      return 0;

    case WM_KEYDOWN:
      if (wp == VK_BACK)        push_key(1u);
      else if (wp == VK_RETURN) push_key(2u);
      else if (wp == VK_ESCAPE) push_key(3u);
      else if (wp == VK_TAB)    push_key(4u);
      return 0;

    case WM_CHAR:
      if (wp >= 32u && wp <= 126u) {
        push_char((uint32_t)wp);
      }
      return 0;

    default:
      return DefWindowProcA(hwnd, msg, wp, lp);
  }
}

static double   g_fps_window_start = 0.0;
static uint32_t g_fps_frames = 0u;
static double   g_frame_ms_accum = 0.0;

bool cui_win32_open(const char *title, uint32_t width, uint32_t height, const char *shader_path) {
  reset_input_state();

  /* Native 1:1 physical pixel rendering on Windows high-DPI displays */
  SetProcessDPIAware();

  HINSTANCE inst = GetModuleHandleA(NULL);
  WNDCLASSA wc = {0};
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = inst;
  wc.lpszClassName = "CleverUIWindowClass";
  wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  RegisterClassA(&wc);

  const char *base_title = (title && title[0] != '\0') ? title : "CleverUI App";
  uint32_t w = (width > 0u) ? width : CUI_DEFAULT_WIN_W;
  uint32_t h = (height > 0u) ? height : CUI_DEFAULT_WIN_H;

  char full_title[384];
  snprintf(full_title, sizeof(full_title), "%s [CleverUI]", base_title);

  RECT r = {0, 0, (LONG)w, (LONG)h};
  AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  g_hwnd = CreateWindowExA(
      0, wc.lpszClassName, full_title,
      WS_OVERLAPPEDWINDOW | WS_VISIBLE,
      CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
      NULL, NULL, inst, NULL);
  if (!g_hwnd) return false;

  if (!cui_host_init_gpu(g_hwnd, w, h, false, shader_path)) {
    MessageBoxA(g_hwnd, "Failed to initialize GPU backend.", base_title, MB_ICONERROR);
    cui_host_shutdown_gpu();
    DestroyWindow(g_hwnd);
    g_hwnd = NULL;
    return false;
  }
  g_gpu_ready = true;
  g_fps_window_start = cui_now_seconds();
  g_fps_frames = 0u;
  g_frame_ms_accum = 0.0;
  return true;
}

bool cui_win32_poll_frame(int32_t *out_mx, int32_t *out_my, uint32_t *out_btns,
                          int32_t *out_wheel, uint32_t *out_key, uint32_t *out_ch) {
  while (g_running) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
    if (!g_running) return false;

    if (g_hwnd && IsIconic(g_hwnd)) {
      Sleep(16);
      continue;
    }

    uint32_t btns = 0u;
    if (g_lmb_held)     btns |= 1u;
    if (g_lmb_pressed)  btns |= 2u;
    if (g_lmb_released) btns |= 4u;
    if (g_rmb_held)     btns |= 8u;
    g_lmb_pressed = false;
    g_lmb_released = false;

    /* Convert Win32 wheel delta (120 per notch) into signed notches */
    int32_t wheel_notches = g_wheel_accum / 120;
    g_wheel_accum -= wheel_notches * 120;

    if (out_mx)    *out_mx = g_mouse_x;
    if (out_my)    *out_my = g_mouse_y;
    if (out_btns)  *out_btns = btns;
    if (out_wheel) *out_wheel = wheel_notches;
    if (out_key)   *out_key = pop_key();
    if (out_ch)    *out_ch = pop_char();
    return true;
  }
  return false;
}

void cui_win32_end_frame(const char *title, double frame_ms, uint32_t trap_count) {
  double t1 = cui_now_seconds();
  g_fps_frames++;
  g_frame_ms_accum += frame_ms;

  double elapsed = t1 - g_fps_window_start;
  if (elapsed >= 0.25 && g_hwnd) {
    double fps = (double)g_fps_frames / elapsed;
    double avg_ms = g_frame_ms_accum / (double)g_fps_frames;
    double ws_mb = 0.0;
    cui_query_memory_mb(&ws_mb, NULL);
    const char *base_title = (title && title[0] != '\0') ? title : "CleverUI App";
    char full_title[384];
    snprintf(full_title, sizeof(full_title),
             "%s [%s/%s] | %.0f FPS (%.2f ms) | %.1f MB | %u quads, %u glyphs, %u batches | Traps %u",
             base_title,
             g_cui.adapter_name, g_cui.backend_name,
             fps, avg_ms, ws_mb,
             g_cui.last_quads, g_cui.last_glyphs, g_cui.last_batches,
             trap_count);
    SetWindowTextA(g_hwnd, full_title);
    g_fps_window_start = t1;
    g_fps_frames = 0u;
    g_frame_ms_accum = 0.0;
  }
}

void cui_win32_close(void) {
  g_gpu_ready = false;
  cui_host_shutdown_gpu();
  if (g_hwnd) {
    DestroyWindow(g_hwnd);
    g_hwnd = NULL;
  }
}

int cui_win32_run(const CuiResolvedConfig *cfg) {
  if (!cui_win32_open(cfg->title, cfg->width, cfg->height, cfg->shader_path)) {
    return 1;
  }

  int32_t *mem = (int32_t *)calloc((size_t)cfg->mem_len, sizeof(int32_t));
  uint8_t *text = (uint8_t *)calloc((size_t)cfg->text_len, sizeof(uint8_t));
  if (!mem || !text) {
    free(mem);
    free(text);
    cui_win32_close();
    return 1;
  }

  uint32_t trap_count = 0u;
  if (cfg->init_fn) {
    if (cfg->init_fn(mem, (uint64_t)cfg->mem_len, text, (uint64_t)cfg->text_len) != 0u) {
      trap_count++;
      if (cfg->reset_fn) cfg->reset_fn();
    }
  }

  int32_t mx = 0, my = 0, wheel = 0;
  uint32_t btns = 0u, key = 0u, ch = 0u;
  while (cui_win32_poll_frame(&mx, &my, &btns, &wheel, &key, &ch)) {
    double t0 = cui_now_seconds();
    uint32_t st = cfg->frame_fn(mem, (uint64_t)cfg->mem_len,
                                text, (uint64_t)cfg->text_len,
                                g_cui.width, g_cui.height,
                                mx, my, btns, wheel, key, ch);
    if (st != 0u) {
      trap_count++;
      if (cfg->reset_fn) cfg->reset_fn();
    }
    double t1 = cui_now_seconds();
    cui_win32_end_frame(cfg->title, (t1 - t0) * 1000.0, trap_count);
  }

  free(mem);
  free(text);
  cui_win32_close();
  return 0;
}
