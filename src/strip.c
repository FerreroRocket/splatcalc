#include "strip.h"

#include "budget.h"
#include "platform.h"

static uint16_t strip_buf[SCREEN_W * STRIP_H];
static_assert(sizeof(strip_buf) == BUDGET_STRIP_BUF, "strip_buf must match budget.h");

uint32_t strip_render_frame(strip_draw_fn draw, void *ctx) {
  uint32_t push_ticks = 0;
  platform_frame_begin();
  for (int s = 0; s < STRIP_COUNT; s++) {
    int y0 = s * STRIP_H;
    draw(strip_buf, y0, STRIP_H, ctx);
    uint32_t t0 = platform_ticks();
    platform_push_strip(y0, STRIP_H, strip_buf);
    push_ticks += platform_ticks() - t0;
  }
  platform_frame_end();
  return push_ticks;
}
