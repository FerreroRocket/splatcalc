/* Device backend (NumWorks EADK). The only file that includes eadk.h. */
#include <eadk.h>

#include "platform.h"
#include "viewer.h"

#if SORT_RADIX
const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "Splat Radix";
#else
const char eadk_app_name[] __attribute__((section(".rodata.eadk_app_name"))) = "Splat Insert";
#endif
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

/* ---- profiling clock -------------------------------------------------------
 * Default: the 1 ms EADK timer. platform_try_cycle_counter() enables the
 * Cortex-M7 DWT cycle counter. If the app runs unprivileged, touching these
 * registers may fault, which is why it only runs when the user asks (EXE).
 * It counts as working only if CYCCNT advances, and its rate is calibrated
 * against the ms timer. */
#define DEMCR      (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL   (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)
#define DWT_LAR    (*(volatile uint32_t *)0xE0001FB0u)

static bool use_dwt;
static uint32_t dwt_per_ms;

uint32_t platform_ticks(void) {
  return use_dwt ? DWT_CYCCNT : (uint32_t)eadk_timing_millis();
}

uint32_t platform_ticks_per_ms(void) {
  return use_dwt ? dwt_per_ms : 1u;
}

const char *platform_timer_name(void) {
  return use_dwt ? "DWT" : "ms";
}

bool platform_try_cycle_counter(void) {
  if (use_dwt) return true;
  DEMCR |= 1u << 24;        /* TRCENA */
  DWT_LAR = 0xC5ACCE55u;    /* unlock (Cortex-M7) */
  DWT_CYCCNT = 0;
  DWT_CTRL |= 1u;           /* CYCCNTENA */

  /* Calibrate over ~100 ms, starting on a ms edge. */
  uint64_t m = eadk_timing_millis();
  while (eadk_timing_millis() == m) {}
  uint64_t m0 = eadk_timing_millis();
  uint32_t c0 = DWT_CYCCNT;
  while (eadk_timing_millis() < m0 + 100) {}
  uint32_t c1 = DWT_CYCCNT;
  uint64_t m1 = eadk_timing_millis();
  if (c1 == 0 || c1 == c0 || m1 <= m0) return false;
  dwt_per_ms = (uint32_t)((c1 - c0) / (uint32_t)(m1 - m0));
  if (dwt_per_ms < 1000) return false;
  use_dwt = true;
  return true;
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
  if (eadk_keyboard_key_down(s, eadk_key_back)) k |= PKEY_BACK;
  if (eadk_keyboard_key_down(s, eadk_key_exe)) k |= PKEY_EXE;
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
