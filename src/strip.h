/* Strip renderer: the only way pixels reach the screen.
 *
 * One static buffer of SCREEN_W x STRIP_H 32-bit words (25.6 KB) is reused
 * for every strip. The draw callback may use all of it as scratch (the
 * splat renderer keeps packed colour + transmittance per pixel there), but it
 * must return with RGB565 pixels at the start of it, as uint16_t:
 * px[(y - y0) * width + x] for render coordinates (x, y), width =
 * SCREEN_W / scale. At scale 1 that is SCREEN_W x STRIP_H pixels for rows
 * [y0, y0 + height). At scale 2 the frame is rendered at half resolution:
 * (SCREEN_W/2) x (STRIP_H/2) pixels in half-resolution coordinates, which
 * are pixel-doubled in place before the push. That needs no extra RAM.
 */
#ifndef SPLATCALC_STRIP_H
#define SPLATCALC_STRIP_H

#include <stdint.h>

#include "budget.h"

/* buf: the strip buffer, 4-byte aligned, STRIP_BUF_BYTES long. */
typedef void (*strip_draw_fn)(void *buf, int y0, int height, void *ctx);
#define STRIP_BUF_BYTES (SCREEN_W * STRIP_H * 4)

/* Draws and pushes a whole frame. Returns the platform_ticks() spent pushing
 * (including the 2x upscale). */
uint32_t strip_render_frame(strip_draw_fn draw, void *ctx, int scale);

/* The strip buffer, for diagnostics only. */
const void *strip_buffer(void);
/* The strip buffer as scratch memory (microbenchmarks). Never during a frame. */
uint32_t *strip_scratch(void);

static inline uint16_t rgb565(unsigned r8, unsigned g8, unsigned b8) {
  return (uint16_t)(((r8 & 0xF8u) << 8) | ((g8 & 0xFCu) << 3) | (b8 >> 3));
}

#endif
