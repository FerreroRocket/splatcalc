/* The device raster: packed-a. Walks the sorted visible table for one strip
 * and blends into the strip buffer, one u32 per pixel: T (u8) in bits
 * 24..31, premultiplied R8 G8 B8 below. tools/splatlib.py raster_device() is
 * the specification (stage 10 form).
 *
 * Per strip: one load per listed entry decides if it touches the strip, and
 * entries whose last row is drawn leave the list (render_order is compacted
 * in place, so later strips walk fewer entries).
 *
 * Per splat-strip overlap: one divide (1/ca), one exp2 (the ratio's ratio).
 *
 * Per row: the exact span of pixels with alpha >= 1 (one square root), and
 * the alpha at its first pixel and the ratio to the next one, both as exp2
 * of a few multiply-adds (dL is quadratic in x).
 *
 * Per pixel: alpha = rint(g), then g *= r, r *= k (alpha along a row is a
 * Gaussian: each ratio is the previous one times k = 2^(-2 ca)). Exactly one
 * load and one store; R and B blend in one multiply (0x00FF00FF lanes), G in
 * another; UQADD8 saturates the colour; T drops by subtracting wq << 24 from
 * the packed word. Check with arm-none-eabi-objdump after changes (README).
 */
#include "render_internal.h"

static_assert(SCREEN_W * STRIP_H < 0x10000, "a row-loop count packs px in 16 bits");

uint32_t render_live;

/* Byte-wise unsigned saturating add (UQADD8 on the M7). */
static inline __attribute__((always_inline)) uint32_t uqadd8(uint32_t a, uint32_t b) {
#if defined(__ARM_FEATURE_DSP)
  uint32_t r;
  __asm__("uqadd8 %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
  return r;
#else
  uint32_t r = 0;
  for (int i = 0; i < 32; i += 8) {
    uint32_t s = ((a >> i) & 255u) + ((b >> i) & 255u);
    r |= (s > 255u ? 255u : s) << i;
  }
  return r;
#endif
}

/* c' = (c8 * 256 + 127) / 255 = c8 + (c8 >> 7): 0..256, so (c' * wq) >> 8 is
 * c8 * wq / 255 rounded, and a 16-bit lane holds c' * wq + 128 (<= 64896). */
static inline __attribute__((always_inline)) uint32_t chan_w(uint32_t c8) { return c8 + (c8 >> 7); }

/* One pixel: a = alpha in 1/256 units (0..253). Exactly one load and one store. */
static inline __attribute__((always_inline)) void blend_px(
    uint32_t *p, const uint32_t v, const uint32_t a, const uint32_t crb, const uint32_t cg) {
  if (v >= ((uint32_t)(T_STOP + 1) << 24)) {             /* T > T_STOP */
    const uint32_t wq = (a * (v >> 24) + 128u) >> 8;     /* a T / 256, rounded: <= T */
    const uint32_t c = (((crb * wq + 0x00800080u) >> 8) & 0x00FF00FFu) |
                       ((cg * wq + 0x00800080u) & 0x0000FF00u);
    *p = uqadd8(v, c) - (wq << 24);                      /* store 1; T -= wq */
  }
}

/* Every row of one splat-strip overlap. rw is a compile-time constant at
 * each call (320 or 160): an immediate, not a register. The row and pixel
 * counts share one register (rows << 16 | px: at most 20 rows of 320 px). */
static inline __attribute__((always_inline)) uint32_t splat_rows(
    uint32_t *row, int ry0, int ry1, const int rw, float dy, const float uqm, const float ca,
    const float cb2, const float cc, const float slope, const float inv_a, const float k1,
    const float k2, const float lna, const float k, const uint32_t crb, const uint32_t cg) {
  uint32_t count = 0;
  const float ca2 = 2.0f * ca;
  for (int py = ry0; py < ry1; py++, dy += 1.0f, row += rw) {
    /* ---- per row: pixels with dL <= dcut_l, i.e. alpha >= 1 */
    const float dy2 = dy * dy;
    const float disc = FMA(-k2, dy2, k1);
    if (!(disc > 0.0f)) continue;
    const float half = __builtin_sqrtf(disc) * inv_a;
    const float xc = FMA(slope, dy, uqm);
    const int xs = imax(f_ceil_i(xc - half), 0), xe = imin(f_floor_i(xc + half) + 1, rw);
    if (xs >= xe) continue;
    count += (uint32_t)(xe - xs) + 0x10000u;
    /* Here, not after the pixel loop (where the compiler would sink it): xs
     * and xe die now, which frees the registers the loop needs. */
    __asm__ volatile("" : "+r"(count));
    /* dL at xs: alpha there is 2^(lna - dL). */
    const float dx0 = (float)xs - uqm;
    const float b2 = cb2 * dy;
    float g = exp2_poly4(FMA(-dx0, FMA(ca, dx0, b2), FMA(-cc, dy2, lna)));
    uint32_t *p = row + xs, *const pe = row + xe;
    blend_px(p, *p, (uint32_t)f_rint_i(g), crb, cg);
    if (++p == pe) continue;
    /* Longer spans: alpha(x + 1) / alpha(x) = r, and r(x + 1) / r(x) = k. */
    float r = exp2_poly5(-FMA(ca2, dx0, ca + b2));
    g *= r;
    r *= k;
    do {
      const uint32_t v = *p;                             /* load 1 */
      const uint32_t a = (uint32_t)f_rint_i(g);
      g *= r;
      r *= k;
      blend_px(p, v, a, crb, cg);
    } while (++p < pe);
  }
  return count;
}

/* noinline: inlined into render_frame (LTO), the loops run out of registers
 * and spill to the stack (RAM). */
__attribute__((noinline)) void raster_packed(uint32_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  uint32_t overlaps = 0, rows = 0, evaluated = 0;
  if (y0 == 0) render_live = render_table_len; /* first strip: the whole sorted list */
  const uint32_t live = render_live;
  uint32_t kept = 0;
  for (uint32_t n = 0; n < live; n++) {
    const uint32_t idx = render_order[n];
    const vis_t *e = &render_table[idx];
    const uint32_t w0 = entry_word0(e);
    int lo, hi;
    entry_rows(w0, &lo, &hi);
    if (hi > y1) render_order[kept++] = (uint16_t)idx; /* rows left below this strip */
    if (lo >= y1 || hi <= y0) continue;
    overlaps++;

    /* ---- per overlap: one divide, one exp2 */
    const opacity_lut_t *ol = &OPACITY_LUT[w0 >> 24];
    const float uqm = (float)e->x16 * (1.0f / 16.0f) - 0.5f; /* pixel x has dx = x - uqm */
    const float vq = (float)(int16_t)w0 * (1.0f / 16.0f);
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    /* bf16 products are exact in float32: k2 has the stored determinant's sign. */
    const float k2 = FMA(ca, cc, -cb * cb);
    if (!(ca > 0.0f) || !(k2 > 0.0f)) continue; /* rounded to not positive definite */
    const float inv_a = 1.0f / ca;
    const float slope = -cb * inv_a;                 /* the row's centre moves by slope */
    const float k1 = ca * ol->dcut_l;
    const float k = exp2_poly(-2.0f * ca);
    const uint32_t c565 = e->rgb565;
    const uint32_t r5 = c565 >> 11, g6 = (c565 >> 5) & 63u, b5 = c565 & 31u;
    const uint32_t crb = (chan_w((r5 << 3) | (r5 >> 2)) << 16) | chan_w((b5 << 3) | (b5 >> 2));
    const uint32_t cg = chan_w((g6 << 2) | (g6 >> 4));

    const int ry0 = imax(lo, y0), ry1 = imin(hi, y1);
    uint32_t *row = px + (ry0 - y0) * rw;
    const float dy = (float)ry0 + 0.5f - vq;
    const uint32_t count =
        rw == SCREEN_W
            ? splat_rows(row, ry0, ry1, SCREEN_W, dy, uqm, ca, 2.0f * cb, cc, slope, inv_a, k1, k2,
                         ol->log2a, k, crb, cg)
            : splat_rows(row, ry0, ry1, SCREEN_W / 2, dy, uqm, ca, 2.0f * cb, cc, slope, inv_a, k1,
                         k2, ol->log2a, k, crb, cg);
    rows += count >> 16;
    evaluated += count & 0xFFFFu;
  }
  render_live = kept;
  render_diag.overlaps += overlaps;
  render_diag.rows += rows;
  render_diag.px_evaluated += evaluated;
}
