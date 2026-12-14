/* Desktop-only reference raster (base, stages 5-6): the square box of the
 * stored radius, float d per pixel, EXP_LUT alpha, divides, and an RGB565
 * running-average colour plus a u8 transmittance buffer, both carved from the
 * strip buffer. Not linked into the device app: `make test` renders it as a
 * second opinion next to packed-a (reported, not gated: its RGB565
 * accumulation differs from the 8-bit premultiplied goldens by ~38-42 dB). */
#include <stdlib.h>

#include "render_internal.h"

#ifndef SPLATCALC_REFERENCE
#error "raster_ref.c is desktop-only (build with -DSPLATCALC_REFERENCE)"
#endif

static int blend_channel(int cur, int target, int w, int den, int max) {
  int num = (target - cur) * w;
  int step = (abs(num) + den / 2) / den;
  cur += num < 0 ? -step : step;
  return cur < 0 ? 0 : cur > max ? max : cur;
}

void raster_base(uint16_t *px, uint8_t *tbuf, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  for (uint32_t n = 0; n < render_table_len; n++) {
    const vis_t *e = &render_table[render_order[n]];
    float uq, vq;
    int rx0, rx1, ry0, ry1;
    if (!entry_box(e, y0, y1, &uq, &vq, &rx0, &rx1, &ry0, &ry1)) continue;
    render_diag.overlaps++;
    render_diag.px_evaluated += (uint32_t)((rx1 - rx0) * (ry1 - ry0));
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    const unsigned op = e->opacity;
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;
    for (int py = ry0; py < ry1; py++) {
      const float dy = (float)py + 0.5f - vq;
      uint16_t *row = px + (py - y0) * rw;
      uint8_t *trow = tbuf + (py - y0) * rw;
      for (int x = rx0; x < rx1; x++) {
        const unsigned t8 = trow[x];
        if (t8 <= T_STOP) continue;
        const float dx = (float)x + 0.5f - uq;
        float d = ca * dx * dx + 2.0f * cb * dx * dy + cc * dy * dy;
        if (d < 0.0f) d = 0.0f;
        const float fi = d * LUT_SCALE;
        if (!(fi < (float)EXP_LUT_SIZE)) continue;
        unsigned a8 = (op * EXP_LUT[(int)fi] + 127u) / 255u;
        if (a8 > A_MAX) a8 = A_MAX;
        if (a8 == 0) continue;
        const int w = (int)(a8 * t8);
        const unsigned tn = (t8 * (255u - a8) + 127u) / 255u;
        const int den = 255 * imax(255 - (int)tn, 1);
        const uint16_t p = row[x];
        const int r5 = blend_channel(p >> 11, sr, w, den, 31);
        const int g6 = blend_channel((p >> 5) & 63, sg, w, den, 63);
        const int b5 = blend_channel(p & 31, sb, w, den, 31);
        row[x] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
        trow[x] = (uint8_t)tn;
      }
    }
  }
}
