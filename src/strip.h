/* Strip renderer: the only way pixels reach the screen.
 *
 * One static SCREEN_W x STRIP_H RGB565 buffer is reused for every strip.
 * At scale 1 the draw callback fills SCREEN_W x STRIP_H pixels for rows
 * [y0, y0 + height). At scale 2 the frame is rendered at half resolution:
 * the callback fills (SCREEN_W/2) x (STRIP_H/2) pixels at the start of the
 * same buffer, in half-resolution coordinates, and the strip is pixel-doubled
 * in place before it is pushed. That needs no extra RAM.
 */
#ifndef SPLATCALC_STRIP_H
#define SPLATCALC_STRIP_H

#include <stdint.h>

/* px[(y - y0) * width + x] is the pixel at render coordinates (x, y), where
 * width = SCREEN_W / scale. */
typedef void (*strip_draw_fn)(uint16_t *px, int y0, int height, void *ctx);

/* Draws and pushes a whole frame. Returns the platform_ticks() spent pushing
 * (including the 2x upscale). */
uint32_t strip_render_frame(strip_draw_fn draw, void *ctx, int scale);

/* The strip buffer, for diagnostics only. */
const uint16_t *strip_buffer(void);
/* The strip buffer as scratch memory (microbenchmarks). Never during a frame. */
uint16_t *strip_scratch(void);

static inline uint16_t rgb565(unsigned r8, unsigned g8, unsigned b8) {
  return (uint16_t)(((r8 & 0xF8u) << 8) | ((g8 & 0xFCu) << 3) | (b8 >> 3));
}

#endif
