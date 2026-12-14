#include "strip.h"

#include "budget.h"
#include "platform.h"

static uint16_t strip_buf[SCREEN_W * STRIP_H];
static_assert(sizeof(strip_buf) == BUDGET_STRIP_BUF, "strip_buf must match budget.h");

/* Expands a (SCREEN_W/2) x (STRIP_H/2) image at the start of strip_buf into
 * SCREEN_W x STRIP_H, in place. It walks backwards: each source pixel s is
 * written to indices >= s, and every unread source is < s. */
static void upscale2x(void) {
  const int sw = SCREEN_W / 2, sh = STRIP_H / 2;
  for (int y = sh - 1; y >= 0; y--) {
    for (int x = sw - 1; x >= 0; x--) {
      uint16_t p = strip_buf[y * sw + x];
      uint16_t *d = &strip_buf[(2 * y) * SCREEN_W + 2 * x];
      d[SCREEN_W] = d[SCREEN_W + 1] = p;
      d[0] = d[1] = p;
    }
  }
}

uint32_t strip_render_frame(strip_draw_fn draw, void *ctx, int scale) {
  const int rows = STRIP_H / scale;
  uint32_t push_ticks = 0;
  platform_frame_begin();
  for (int s = 0; s < STRIP_COUNT; s++) {
    draw(strip_buf, s * rows, rows, ctx);
    uint32_t t0 = platform_ticks();
    if (scale == 2) upscale2x();
    platform_push_strip(s * STRIP_H, STRIP_H, strip_buf);
    push_ticks += platform_ticks() - t0;
  }
  platform_frame_end();
  return push_ticks;
}

const uint16_t *strip_buffer(void) {
  return strip_buf;
}

uint16_t *strip_scratch(void) {
  return strip_buf;
}
