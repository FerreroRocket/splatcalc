/* Strip renderer: the only way pixels reach the screen.
 *
 * One static SCREEN_W x STRIP_H RGB565 buffer is reused for every strip.
 * For each strip, the draw callback fills the buffer for rows
 * [y0, y0 + height), and then the strip goes to the platform.
 */
#ifndef SPLATCALC_STRIP_H
#define SPLATCALC_STRIP_H

#include <stdint.h>

/* px[(y - y0) * SCREEN_W + x] is the pixel at screen (x, y). */
typedef void (*strip_draw_fn)(uint16_t *px, int y0, int height, void *ctx);

/* Returns the platform_ticks() spent in platform_push_strip(). */
uint32_t strip_render_frame(strip_draw_fn draw, void *ctx);

static inline uint16_t rgb565(unsigned r8, unsigned g8, unsigned b8) {
  return (uint16_t)(((r8 & 0xF8u) << 8) | ((g8 & 0xFCu) << 3) | (b8 >> 3));
}

#endif
