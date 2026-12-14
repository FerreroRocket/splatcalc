/* Device backend (NumWorks EADK). The only file that includes eadk.h. */
#include <eadk.h>

#include "app.h"
#include "platform.h"

const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "SplatCalc";
const uint32_t eadk_api_level __attribute__((section(".rodata.eadk_api_level"))) = 0;

void platform_frame_begin(void) {}

void platform_push_strip(int y0, int height, const uint16_t *pixels) {
  eadk_rect_t rect = {0, (uint16_t)y0, SCREEN_W, (uint16_t)height};
  eadk_display_push_rect(rect, pixels);
}

void platform_frame_end(void) {}

uint32_t platform_millis(void) {
  return (uint32_t)eadk_timing_millis();
}

uint32_t platform_micros(void) {
  return (uint32_t)eadk_timing_millis() * 1000u;
}

bool platform_exit_requested(void) {
  return eadk_keyboard_key_down(eadk_keyboard_scan(), eadk_key_back);
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  app_run();
  return 0;
}
