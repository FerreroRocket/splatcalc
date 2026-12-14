/* Raster variants (stage 6). Each walks the sorted visible table for one strip
 * and blends into the strip buffer + render_tbuf. render.c chooses one at
 * runtime. raster_base is the specification (tools/splatlib.py raster_device);
 * the others must stay within the make-test threshold of it.
 *
 *   base   square bbox of the stored radius, float d per pixel, divides
 *   spans  per row, only the x-interval where d < d_cut (solved from the
 *          conic): no square-box corners. Same per-pixel maths as base.
 *   fixed  spans + integer inner loop: forward-differenced fixed-point d,
 *          LUT indexed by d >> 16, divide-free alpha/T (div255), and the
 *          running-average blend via a reciprocal LUT and multiply + shift.
 *   packed-a  one u32 per pixel (T + R8G8B8), exactly one load and one
 *          store per blended pixel, no LUT (exp via 2^-y: shift + quadratic),
 *          premultiplied colour C += c * alpha * T with a saturating add.
 *   packed-b  as packed-a, but running-average colour (one UDIV per blend).
 * The u16 variants keep RGB565 + a u8 T buffer carved from the strip buffer.
 */
#include <stdlib.h>

#include "render_internal.h"

/* ---- base ------------------------------------------------------------------ */

static int blend_channel(int cur, int target, int w, int den, int max) {
  int num = (target - cur) * w;
  int step = (abs(num) + den / 2) / den;
  cur += num < 0 ? -step : step;
  return cur < 0 ? 0 : cur > max ? max : cur;
}

/* Per-pixel work shared by base and spans (float d, exact divides). */
static inline __attribute__((always_inline)) void pixel_float(
    uint16_t *row, uint8_t *trow, int x, float dx, float dy, float ca, float cb, float cc,
    unsigned op, int sr, int sg, int sb, uint32_t *saturated, uint32_t *contribs) {
  unsigned t8 = trow[x];
  if (t8 <= T_STOP) { (*saturated)++; return; }
  float d = ca * dx * dx + 2.0f * cb * dx * dy + cc * dy * dy;
  if (d < 0.0f) d = 0.0f;
  const float fi = d * LUT_SCALE;
  if (!(fi < (float)EXP_LUT_SIZE)) return;
  unsigned a8 = (op * EXP_LUT[(int)fi] + 127u) / 255u;
  if (a8 > A_MAX) a8 = A_MAX;
  if (a8 == 0) return;
  (*contribs)++;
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

/* Rows and columns of entry e's box (stored radius) inside the strip. Returns
 * 0 if it misses the strip. */
static inline __attribute__((always_inline)) int entry_box(
    const vis_t *e, int y0, int y1, float *uq, float *vq, int *rx0, int *rx1, int *ry0, int *ry1) {
  *uq = e->x16 * (1.0f / 16.0f);
  *vq = e->y16 * (1.0f / 16.0f);
  const int r = e->radius;
  *ry0 = imax(imax(0, ifloor(*vq - r)), y0);
  *ry1 = imin(imin(render_h, iceil(*vq + r) + 1), y1);
  if (*ry0 >= *ry1) return 0;
  *rx0 = imax(0, ifloor(*uq - r));
  *rx1 = imin(render_w, iceil(*uq + r) + 1);
  return 1;
}

void raster_base(uint16_t *px, int y0, int h) {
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
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;
    uint32_t saturated = 0, contribs = 0;
    for (int py = ry0; py < ry1; py++) {
      const float dy = (float)py + 0.5f - vq;
      uint16_t *row = px + (py - y0) * rw;
      uint8_t *trow = render_tbuf + (py - y0) * rw;
      for (int x = rx0; x < rx1; x++) {
        pixel_float(row, trow, x, (float)x + 0.5f - uq, dy, ca, cb, cc, e->opacity, sr, sg, sb,
                    &saturated, &contribs);
      }
    }
    render_diag.px_saturated += saturated;
    render_diag.contribs += contribs;
  }
}

/* ---- per-row spans ------------------------------------------------------- */

static inline __attribute__((always_inline)) float fclamp(float v, float lo, float hi) {
  return v < lo ? lo : v > hi ? hi : v;
}

/* The x range [*xs, *xe) of row dy where d < dcut, inside [rx0, rx1). It is
 * widened by one pixel each side to absorb float error; the per-pixel test
 * still decides. Returns 0 if the row is empty. */
static inline __attribute__((always_inline)) int row_span(
    float uq, float dy, float ca, float cb, float cc, float inv_a, float dcut,
    int rx0, int rx1, int *xs, int *xe) {
  if (ca <= 0.0f) { *xs = rx0; *xe = rx1; return rx0 < rx1; }
  const float b = cb * dy;
  const float disc = b * b - ca * (cc * dy * dy - dcut);
  if (disc <= 0.0f) return 0;
  const float s = __builtin_sqrtf(disc);
  const float lo = (float)rx0 - 1.0f, hi = (float)rx1 + 1.0f;
  const float xl = fclamp(uq + (-b - s) * inv_a - 0.5f, lo, hi);
  const float xr = fclamp(uq + (-b + s) * inv_a - 0.5f, lo, hi);
  *xs = imax(rx0, ifloor(xl));
  *xe = imin(rx1, iceil(xr) + 1);
  return *xs < *xe;
}

void raster_spans(uint16_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  for (uint32_t n = 0; n < render_table_len; n++) {
    const vis_t *e = &render_table[render_order[n]];
    float uq, vq;
    int rx0, rx1, ry0, ry1;
    if (!entry_box(e, y0, y1, &uq, &vq, &rx0, &rx1, &ry0, &ry1)) continue;
    render_diag.overlaps++;
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    const float inv_a = ca > 0.0f ? 1.0f / ca : 0.0f;
    const float dcut = (float)EXP_CUT[e->opacity] * (9.0f / EXP_LUT_SIZE);
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;
    uint32_t saturated = 0, contribs = 0, evaluated = 0;
    for (int py = ry0; py < ry1; py++) {
      const float dy = (float)py + 0.5f - vq;
      int xs, xe;
      if (!row_span(uq, dy, ca, cb, cc, inv_a, dcut, rx0, rx1, &xs, &xe)) continue;
      evaluated += (uint32_t)(xe - xs);
      uint16_t *row = px + (py - y0) * rw;
      uint8_t *trow = render_tbuf + (py - y0) * rw;
      for (int x = xs; x < xe; x++) {
        pixel_float(row, trow, x, (float)x + 0.5f - uq, dy, ca, cb, cc, e->opacity, sr, sg, sb,
                    &saturated, &contribs);
      }
    }
    render_diag.px_evaluated += evaluated;
    render_diag.px_saturated += saturated;
    render_diag.contribs += contribs;
  }
}

/* ---- integer inner loop -------------------------------------------------- */

/* Blends one pixel with alpha index i < icut. Returns the new t8. No divides:
 * F = w / (255 * o) as a 16-bit fraction via RECIP, then
 * cbar += (c - cbar) * F >> 16 per channel (rounded). */
static inline __attribute__((always_inline)) unsigned pixel_fixed(
    uint16_t *pp, unsigned t8, unsigned i, unsigned op, int sr, int sg, int sb) {
  unsigned a8 = div255(op * EXP_LUT[i] + 127u);
  if (a8 > A_MAX) a8 = A_MAX;
  const unsigned w = a8 * t8;
  const unsigned tn = div255(t8 * (255u - a8) + 127u);
  const int F = (int)((w * RECIP[255u - tn] + 128u) >> 8);
  const uint16_t p = *pp;
  int r5 = p >> 11, g6 = (p >> 5) & 63, b5 = p & 31;
  r5 += ((sr - r5) * F + 32768) >> 16;
  g6 += ((sg - g6) * F + 32768) >> 16;
  b5 += ((sb - b5) * F + 32768) >> 16;
  r5 = r5 < 0 ? 0 : r5 > 31 ? 31 : r5;
  g6 = g6 < 0 ? 0 : g6 > 63 ? 63 : g6;
  b5 = b5 < 0 ? 0 : b5 > 31 ? 31 : b5;
  *pp = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
  return tn;
}

void raster_fixed(uint16_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  for (uint32_t n = 0; n < render_table_len; n++) {
    const vis_t *e = &render_table[render_order[n]];
    float uq, vq;
    int rx0, rx1, ry0, ry1;
    if (!entry_box(e, y0, y1, &uq, &vq, &rx0, &rx1, &ry0, &ry1)) continue;
    render_diag.overlaps++;
    const float ca = bf16_decode(e->conic[0]), cb = bf16_decode(e->conic[1]),
                cc = bf16_decode(e->conic[2]);
    const float inv_a = ca > 0.0f ? 1.0f / ca : 0.0f;
    const unsigned icut = EXP_CUT[e->opacity], op = e->opacity;
    const float dcut = (float)icut * (9.0f / EXP_LUT_SIZE);
    const int32_t ddD = (int32_t)(2.0f * ca * D_SCALE);
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;
    uint32_t saturated = 0, contribs = 0, evaluated = 0;
    for (int py = ry0; py < ry1; py++) {
      const float dy = (float)py + 0.5f - vq;
      int xs, xe;
      if (!row_span(uq, dy, ca, cb, cc, inv_a, dcut, rx0, rx1, &xs, &xe)) continue;
      evaluated += (uint32_t)(xe - xs);
      const float dx0 = (float)xs + 0.5f - uq;
      int32_t D = (int32_t)((ca * dx0 * dx0 + 2.0f * cb * dx0 * dy + cc * dy * dy) * D_SCALE);
      int32_t dD = (int32_t)((ca * (2.0f * dx0 + 1.0f) + 2.0f * cb * dy) * D_SCALE);
      uint16_t *row = px + (py - y0) * rw;
      uint8_t *trow = render_tbuf + (py - y0) * rw;
      for (int x = xs; x < xe; x++, D += dD, dD += ddD) {
        const unsigned t8 = trow[x];
        if (t8 <= T_STOP) { saturated++; continue; }
        const unsigned i = D > 0 ? (unsigned)D >> D_FRAC_BITS : 0u;
        if (i >= icut) continue;
        contribs++;
        trow[x] = (uint8_t)pixel_fixed(&row[x], t8, i, op, sr, sg, sb);
      }
    }
    render_diag.px_evaluated += evaluated;
    render_diag.px_saturated += saturated;
    render_diag.contribs += contribs;
  }
}

/* ---- packed pixel state (stage 7) --------------------------------------- */

/* d is tracked as y = d / 2 * log2(e) in Q16, so exp(-d/2) = 2^-y:
 * n = y >> 16 is a shift, and 2^-f for the fraction f comes from a quadratic
 * 1 - C1 f + C2 f^2 (Q15, exact at f = 0 and 1, max error 0.49 / 255). No LUT. */
#define Y_SCALE (0.5f * 1.44269504f * 65536.0f)
#define EXP2_C1 22025u /* 0.67215 * 2^15 */
#define EXP2_C2 5641u  /* 0.17215 * 2^15 */

/* Hides v from the optimiser: values derived from it are recomputed in the
 * loop (one ALU op each) instead of being hoisted into registers that then
 * spill to the stack, which would cost a memory access per pixel. */
#define REMAT(v) __asm__ volatile("" : "+r"(v)) /* volatile: not hoisted */

/* alpha in 0..255 (not yet clamped to A_MAX) for y >= 0 (Q16). */
static inline __attribute__((always_inline)) uint32_t alpha_alu(uint32_t y, uint32_t op) {
  const uint32_t n = y >> 16, f = y & 0xFFFFu;
  uint32_t c1 = EXP2_C1, c2 = EXP2_C2;
  REMAT(c1); /* movw in the loop, not a register (or a spill) */
  REMAT(c2);
  const uint32_t t = (c2 * f) >> 16;
  const uint32_t q = 32768u - ((f * (c1 - t)) >> 16); /* 2^-f, Q15 */
  return (((op * q) >> n) + 16384u) >> 15;
}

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

/* Everything one splat needs inside the row and pixel loops, copied out of
 * the table once per splat-strip overlap. */
typedef struct {
  float uq, vq, ca, cb, cc, inv_a, dcut;
  int rx0, rx1, ry0, ry1;
  int32_t ddY, ycut;
  uint32_t op, rgb8; /* rgb8: 0x00RRGGBB */
} splat_setup_t;

static inline __attribute__((always_inline)) int packed_setup(
    const vis_t *ep, int y0, int y1, splat_setup_t *s) {
  const vis_t e = *ep; /* one copy; nothing below touches the table again */
  if (!entry_box(&e, y0, y1, &s->uq, &s->vq, &s->rx0, &s->rx1, &s->ry0, &s->ry1)) return 0;
  s->ca = bf16_decode(e.conic[0]);
  s->cb = bf16_decode(e.conic[1]);
  s->cc = bf16_decode(e.conic[2]);
  s->inv_a = s->ca > 0.0f ? 1.0f / s->ca : 0.0f;
  s->op = e.opacity;
  s->dcut = (float)render_exp_cut[e.opacity] * (9.0f / EXP_LUT_SIZE);
  s->ycut = (int32_t)(s->dcut * Y_SCALE);
  s->ddY = (int32_t)(2.0f * s->ca * Y_SCALE);
  const uint32_t r5 = e.rgb565 >> 11, g6 = (e.rgb565 >> 5) & 63u, b5 = e.rgb565 & 31u;
  s->rgb8 = (((r5 << 3) | (r5 >> 2)) << 16) | (((g6 << 2) | (g6 >> 4)) << 8) | ((b5 << 3) | (b5 >> 2));
  return 1;
}

/* Row start: the span [xs, xe) and y, dy at xs (Q16). */
static inline __attribute__((always_inline)) int packed_row(
    const splat_setup_t *s, int py, int *xs, int *xe, int32_t *Y, int32_t *dY) {
  const float dy = (float)py + 0.5f - s->vq;
  if (!row_span(s->uq, dy, s->ca, s->cb, s->cc, s->inv_a, s->dcut, s->rx0, s->rx1, xs, xe))
    return 0;
  const float dx0 = (float)*xs + 0.5f - s->uq;
  *Y = (int32_t)((s->ca * dx0 * dx0 + 2.0f * s->cb * dx0 * dy + s->cc * dy * dy) * Y_SCALE);
  *dY = (int32_t)((s->ca * (2.0f * dx0 + 1.0f) + 2.0f * s->cb * dy) * Y_SCALE);
  return 1;
}

void raster_packed_a(uint32_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  uint32_t overlaps = 0, evaluated = 0;
  for (uint32_t n = 0; n < render_table_len; n++) {
    splat_setup_t s;
    if (!packed_setup(&render_table[render_order[n]], y0, y1, &s)) continue;
    overlaps++;
    uint32_t rgb = s.rgb8;
    const uint32_t op = s.op;
    const int32_t ddY = s.ddY, ycut = s.ycut;
    for (int py = s.ry0; py < s.ry1; py++) {
      int xs, xe;
      int32_t Y, dY;
      if (!packed_row(&s, py, &xs, &xe, &Y, &dY)) continue;
      evaluated += (uint32_t)(xe - xs);
      uint32_t *p = px + (py - y0) * rw + xs;
      uint32_t *const pe = px + (py - y0) * rw + xe;
      for (; p < pe; p++, Y += dY, dY += ddY) {
        const int32_t yc = Y > 0 ? Y : 0;
        if (yc >= ycut) continue;
        uint32_t a = alpha_alu((uint32_t)yc, op);
        if (a == 0) continue;
        if (a > A_MAX) a = A_MAX;
        const uint32_t v = *p;                       /* load 1 */
        const uint32_t T = v >> 24;
        if (T <= T_STOP) continue;
        const uint32_t w = a * T;                    /* alpha * T, 0..64260 */
        const uint32_t w8 = (w * 258u + 32768u) >> 16; /* ~ w / 254: Q8 weight */
        REMAT(rgb);
        /* SWAR colour: R and B lanes in one word, G in another. */
        const uint32_t crb = rgb & 0x00FF00FFu, cg = (rgb >> 8) & 0xFFu;
        const uint32_t tn = div255(T * (255u - a) + 127u);
        const uint32_t c = (((crb * w8 + 0x00800080u) >> 8) & 0x00FF00FFu) |
                           ((cg * w8 + 0x80u) & 0xFF00u);
        *p = (tn << 24) | (uqadd8(v, c) & 0x00FFFFFFu); /* store 1 */
      }
    }
  }
  render_diag.overlaps += overlaps;
  render_diag.px_evaluated += evaluated;
}

void raster_packed_b(uint32_t *px, int y0, int h) {
  const int y1 = y0 + h, rw = render_w;
  uint32_t overlaps = 0, evaluated = 0;
  for (uint32_t n = 0; n < render_table_len; n++) {
    splat_setup_t s;
    if (!packed_setup(&render_table[render_order[n]], y0, y1, &s)) continue;
    overlaps++;
    uint32_t rgb = s.rgb8;
    const uint32_t op = s.op;
    const int32_t ddY = s.ddY, ycut = s.ycut;
    for (int py = s.ry0; py < s.ry1; py++) {
      int xs, xe;
      int32_t Y, dY;
      if (!packed_row(&s, py, &xs, &xe, &Y, &dY)) continue;
      evaluated += (uint32_t)(xe - xs);
      uint32_t *p = px + (py - y0) * rw + xs;
      uint32_t *const pe = px + (py - y0) * rw + xe;
      for (; p < pe; p++, Y += dY, dY += ddY) {
        const int32_t yc = Y > 0 ? Y : 0;
        if (yc >= ycut) continue;
        uint32_t a = alpha_alu((uint32_t)yc, op);
        if (a == 0) continue;
        if (a > A_MAX) a = A_MAX;
        const uint32_t v = *p;                       /* load 1 */
        const uint32_t T = v >> 24;
        if (T <= T_STOP) continue;
        const uint32_t w = a * T;
        const uint32_t tn = div255(T * (255u - a) + 127u);
        /* F = (w / 255) / coverage, Q16, <= 1 (see docs): one UDIV. */
        const int32_t F = (int32_t)((w << 16) / (255u * (255u - tn)));
        REMAT(rgb);
        const int32_t cr = (int32_t)(rgb >> 16), cg = (int32_t)((rgb >> 8) & 0xFFu),
                      cb = (int32_t)(rgb & 0xFFu);
        int32_t r = (int32_t)((v >> 16) & 0xFFu), g = (int32_t)((v >> 8) & 0xFFu),
                b = (int32_t)(v & 0xFFu);
        r += ((cr - r) * F + 32768) >> 16;
        g += ((cg - g) * F + 32768) >> 16;
        b += ((cb - b) * F + 32768) >> 16;
        *p = (tn << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b; /* store 1 */
      }
    }
  }
  render_diag.overlaps += overlaps;
  render_diag.px_evaluated += evaluated;
}
