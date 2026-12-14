/* Stage 0 hello world: gradient, title and frame time, all drawn through
 * the strip renderer. */
#include "app.h"

#include <stdbool.h>
#include <stdint.h>

#include "budget.h"
#include "font.h"
#include "platform.h"
#include "strip.h"

#define TITLE        "SPLATCALC"
#define TITLE_SCALE  4
/* The title spans rows 100..127, which crosses the strip boundary at y=120.
 * That tests text clipping across strips on every frame. */
#define TITLE_Y      100
#define INFO_SCALE   2
#define INFO_Y       (SCREEN_H - 24)

typedef struct {
  char info[32];
} frame_ctx_t;

/* Writes "FRAME <ms> MS", or "FRAME -- MS" before the first measurement. */
static void format_info(char *out, bool have_ms, uint32_t ms) {
  static const char prefix[] = "FRAME ";
  static const char suffix[] = " MS";
  char digits[10];
  int n = 0, i = 0;

  for (const char *p = prefix; *p; p++) out[i++] = *p;
  if (have_ms) {
    do {
      digits[n++] = (char)('0' + ms % 10);
      ms /= 10;
    } while (ms && n < (int)sizeof(digits));
    while (n) out[i++] = digits[--n];
  } else {
    out[i++] = '-';
    out[i++] = '-';
  }
  for (const char *p = suffix; *p; p++) out[i++] = *p;
  out[i] = '\0';
}

static void draw_text_shadowed(uint16_t *px, int y0, int h, int y, int scale,
                               uint16_t color, const char *text) {
  int x = (SCREEN_W - font_text_width(text, scale)) / 2;
  int off = scale / 2 > 0 ? scale / 2 : 1;
  font_draw_text(px, y0, h, x + off, y + off, scale, 0x0000, text);
  font_draw_text(px, y0, h, x, y, scale, color, text);
}

static void draw_strip(void *buf, int y0, int h, void *vctx) {
  uint16_t *px = buf;
  const frame_ctx_t *ctx = vctx;

  /* Gradient: red rises left to right, blue rises top to bottom, and green
   * peaks along the diagonal. */
  for (int sy = 0; sy < h; sy++) {
    int y = y0 + sy;
    unsigned b = (unsigned)(y * 255 / (SCREEN_H - 1));
    uint16_t *row = px + sy * SCREEN_W;
    for (int x = 0; x < SCREEN_W; x++) {
      unsigned r = (unsigned)(x * 255 / (SCREEN_W - 1));
      int d = x * SCREEN_H / SCREEN_W - y;
      if (d < 0) d = -d;
      unsigned g = d < 120 ? (unsigned)(200 - d * 200 / 120) : 0;
      row[x] = rgb565(r, g, b);
    }
  }

  draw_text_shadowed(px, y0, h, TITLE_Y, TITLE_SCALE, 0xFFFF, TITLE);
  draw_text_shadowed(px, y0, h, INFO_Y, INFO_SCALE, 0xFFFF, ctx->info);
}

void app_run(void) {
  frame_ctx_t ctx;
  bool have_ms = false;
  uint32_t last_ms = 0;

  do {
    uint32_t t0 = platform_millis();
    format_info(ctx.info, have_ms, last_ms);
    strip_render_frame(draw_strip, &ctx, 1);
    last_ms = platform_millis() - t0;
    have_ms = true;
  } while (!platform_exit_requested());
}
