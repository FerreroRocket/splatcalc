/* Device backend (NumWorks EADK). The only file that includes eadk.h. */
#include <eadk.h>

#include "platform.h"
#include "viewer.h"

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

uint32_t platform_ticks(void) {
  return (uint32_t)eadk_timing_millis();
}

uint32_t platform_ticks_per_ms(void) {
  return 1u;
}

void platform_sleep_ms(uint32_t ms) {
  eadk_timing_msleep(ms);
}

uint32_t platform_keys(void) {
  static const eadk_key_t digits[10] = {
    eadk_key_zero, eadk_key_one, eadk_key_two, eadk_key_three, eadk_key_four,
    eadk_key_five, eadk_key_six, eadk_key_seven, eadk_key_eight, eadk_key_nine};
  eadk_keyboard_state_t s = eadk_keyboard_scan();
  uint32_t k = 0;
  for (int i = 0; i < 10; i++) {
    if (eadk_keyboard_key_down(s, digits[i])) k |= PKEY_0 << i;
  }
  static const struct { eadk_key_t key; uint32_t bit; } map[] = {
    {eadk_key_back, PKEY_BACK}, {eadk_key_exe, PKEY_EXE}, {eadk_key_ok, PKEY_OK},
    {eadk_key_left, PKEY_LEFT}, {eadk_key_right, PKEY_RIGHT}, {eadk_key_up, PKEY_UP},
    {eadk_key_down, PKEY_DOWN}, {eadk_key_plus, PKEY_PLUS}, {eadk_key_minus, PKEY_MINUS},
    {eadk_key_toolbox, PKEY_TOOLBOX}};
  for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
    if (eadk_keyboard_key_down(s, map[i].key)) k |= map[i].bit;
  }
  return k;
}

bool platform_exit_requested(void) {
  return platform_keys() & PKEY_BACK;
}

void platform_text(int x, int y, const char *text, uint16_t fg, uint16_t bg) {
  eadk_display_draw_string(text, (eadk_point_t){(uint16_t)x, (uint16_t)y}, false, fg, bg);
}

void platform_fill(uint16_t color) {
  eadk_display_push_rect_uniform(eadk_screen_rect, color);
}

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  /* The scene stays where nwlink put it, in flash, and is never copied. */
  viewer_run((const uint8_t *)eadk_external_data, eadk_external_data_size);
  return 0;
}
