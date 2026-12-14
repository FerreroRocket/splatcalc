#include "strip.h"

#include "budget.h"
#include "platform.h"

static uint16_t strip_buf[SCREEN_W * STRIP_H];
static_assert(sizeof(strip_buf) == BUDGET_STRIP_BUF, "strip_buf must match budget.h");

void strip_render_frame(strip_draw_fn draw, void *ctx) {
  platform_frame_begin();
  for (int s = 0; s < STRIP_COUNT; s++) {
    int y0 = s * STRIP_H;
    draw(strip_buf, y0, STRIP_H, ctx);
    platform_push_strip(y0, STRIP_H, strip_buf);
  }
  platform_frame_end();
}
