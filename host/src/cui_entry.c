/*
 * CleverUI Host SDK — Minimal Standalone Entrypoint (cui_entry.c)
 *
 * Compiled separately as build/host/cui_entry.o (NOT archived into
 * libclever_ui_host.a). Hands control directly to CleverLang's
 * `export partial fun appMain(app: &mut UiApp, gpu: &mut UiGpu): U32`,
 * which owns the window lifecycle and frame loop (like egui / eframe).
 */

#include "clever_ui_host.h"
#include <stdint.h>

extern uint32_t appMain(uint32_t *clv_out);
extern void clv_reset(void);

int main(int argc, char **argv) {
  cui_host_set_args(argc, argv);
  uint32_t app_rc = 0u;
  if (appMain(&app_rc) != 0u) {
    clv_reset();
    return 1;
  }
  int host_rc = cui_host_exit_code();
  return (host_rc != 0) ? host_rc : (int)app_rc;
}
