/* Desktop-only reference raster (base): a straightforward second opinion on
 * packed-a. Per pixel of the splat's rows and its x extent: float dL,
 * alpha = rint(A 2^-dL) with libm exp2f, divides, and an RGB565
 * running-average colour plus a u8 transmittance buffer, both carved from the
 * strip buffer. Not linked into the device app: `make test` renders it next
 * to packed-a (reported, not gated: its RGB565 accumulation differs from the
 * 8-bit premultiplied goldens by ~38-42 dB). */
#include <math.h>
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
    int lo, hi;
    entry_rows(entry_word0(e), &lo, &hi);
    const int ry0 = imax(lo, y0), ry1 = imin(hi, y1);
    if (ry0 >= ry1) continue;
    const float uq = e->x16 / 16.0f, vq = e->y16 / 16.0f;
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    const unsigned A = e->alpha;
    const float dcut = OPACITY_LUT[A].dcut_l, cdet = fmaf(ca, cc, -cb * cb);
    if (!(ca > 0.0f) || !(cdet > 0.0f)) continue; /* as packed-a */
    const int rxs = (int)ceilf(sqrtf(dcut * cc / cdet)) + 2;
    const int rx0 = imax(0, (int)floorf(uq - (float)rxs)), rx1 = imin(rw, (int)ceilf(uq + (float)rxs) + 1);
    if (rx0 >= rx1) continue;
    render_diag.overlaps++;
    render_diag.px_evaluated += (uint32_t)((rx1 - rx0) * (ry1 - ry0));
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
        const unsigned a8 = (unsigned)lrintf((float)A * exp2f(-d));
        if (a8 == 0) continue;
        const int w = (int)(a8 * t8);
        const unsigned tn = t8 - (a8 * t8 + 127u) / 255u;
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
