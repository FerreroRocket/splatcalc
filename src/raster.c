/* The device raster: packed-a (stage 7, the only device variant since stage 8).
 * Walks the sorted visible table for one strip and blends into the strip
 * buffer, one u32 per pixel: T (u8) in bits 24..31, premultiplied R8 G8 B8
 * below. tools/splatlib.py raster_device() is the specification.
 *
 * Per splat-strip overlap: per row, only the x interval where d < the
 * opacity's cutoff (solved from the conic). Per pixel: exactly one load and
 * one store, no LUT (exp via 2^-y: shift + quadratic), C += c * alpha * T
 * with a saturating add. Check with arm-none-eabi-objdump after changes.
 */
#include "render_internal.h"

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

/* noinline: inlined into render_frame (LTO), the loop runs out of registers
 * and reloads op and the row end from the stack on every pixel. */
__attribute__((noinline)) void raster_packed(uint32_t *px, int y0, int h) {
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
