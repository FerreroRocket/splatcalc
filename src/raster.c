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
 *   skip   fixed + saturation tracking: per row, the leftmost and rightmost
 *          live pixel clip the spans; finished rows are skipped; a fully
 *          saturated strip stops walking splats.
 *   blocks skip + a per-row mask of finished 8-pixel blocks, which the inner
 *          loop jumps over (D and dD advanced in closed form).
 *   blocks-ram  blocks, with the code copied to RAM (.data) by the loader.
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

/* ---- saturation tracking (two copies: flash and RAM) -------------------- */

/* Per strip row: the live column range (lo in the low half of live, hi in
 * the high half; finished rows hold lo = 1, hi = 0) and, for the blocks
 * variants, a mask of finished 8-pixel blocks (bit b = pixels 8b..8b+7).
 * One array, so the init loop is not all zeros: a zero-fill loop would
 * become a memset call, which the RAM copy cannot reach. */
typedef struct {
  uint64_t blocks;
  uint32_t live;
} row_state_t;
static row_state_t rows[STRIP_H];
static_assert(SCREEN_W / 8 <= 64, "one u64 block mask per row");

#if PLATFORM_DEVICE
/* Code in .data: the startup code copies it to RAM. It must call nothing in
 * flash (a BL cannot reach), so everything it uses is inlined. */
/* nwlink's linker script copies only .data and .data.* to RAM, and the
 * assembler insists those sections are "aw" (it warns about GCC's "ax"). The
 * trailing @ comments out the flags GCC appends. The ELF x flag does not
 * matter on Cortex-M: only the MPU decides whether RAM is executable. */
#define RAMFUNC __attribute__((section(".data.raster_ram,\"aw\",%progbits @"), noinline))
#else
#define RAMFUNC __attribute__((noinline)) /* desktop: .data is not executable */
#endif

#define RASTER_SKIP_NAME raster_skip
#define RASTER_SKIP_ATTR
#define RASTER_SKIP_BLOCKS 0
#include "raster_skip.inc"
#undef RASTER_SKIP_NAME
#undef RASTER_SKIP_BLOCKS

#define RASTER_SKIP_NAME raster_blocks
#define RASTER_SKIP_BLOCKS 1
#include "raster_skip.inc"
#undef RASTER_SKIP_NAME
#undef RASTER_SKIP_ATTR

#define RASTER_SKIP_NAME raster_blocks_ram
#define RASTER_SKIP_ATTR RAMFUNC
#include "raster_skip.inc"
