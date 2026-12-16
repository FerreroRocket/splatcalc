/* Shared state between render.c (projection, sort, frame) and the rasters
 * (raster.c on both targets, raster_ref.c on the desktop only). Not part of
 * the public API. */
#ifndef SPLATCALC_RENDER_INTERNAL_H
#define SPLATCALC_RENDER_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "budget.h"
#include "fpu.h"
#include "opacity_lut.h"

#define NEAR_Z     0.2f
#define DILATE     0.3f
#define R_MAX      255
#define A_MAX      252                             /* 0.99 * 255; the converter clamps */
#define T_STOP     5                               /* t8 <= 5 means T < 0.02 */

/* One visible splat, in render-resolution screen space. 16 bytes, 4-aligned.
 * The first word alone decides whether the splat touches a strip. */
typedef struct {
  int16_t y16;          /* centre y, 12.4 fixed-point pixels */
  uint8_t ry;           /* rows: ceil of the half-height, at most R_MAX */
  uint8_t alpha;        /* A, 1..A_MAX */
  int16_t x16;          /* centre x, 12.4 fixed point */
  uint16_t rgb565;
  uint16_t conic[3];    /* inverse 2D covariance x LOG2E_HALF (a, b, c) as bfloat16 */
  uint16_t key;         /* view depth, 0 = zmin .. 65535 = zmax */
} vis_t;
static_assert(sizeof(vis_t) == 16 && offsetof(vis_t, x16) == 4 && offsetof(vis_t, conic) == 8 &&
                  offsetof(vis_t, key) == 14,
              "render.c writes vis_t as 4 little-endian words");

extern vis_t render_table[RENDER_TABLE_MAX];
extern uint16_t render_order[RENDER_TABLE_MAX]; /* sorted: front to back */
extern uint32_t render_table_len;
extern int render_w, render_h;                  /* render resolution */

/* Raster diagnostics for the current frame. */
typedef struct {
  uint32_t overlaps;      /* (splat, strip) pairs whose rows intersect */
  uint32_t rows;          /* non-empty row spans the raster set up */
  uint32_t px_evaluated;  /* pixels the inner loop visited */
  uint32_t px_saturated;  /* of those, skipped because already terminated */
  uint32_t contribs;      /* blends with alpha >= 1/255 */
  uint32_t px_terminated; /* render pixels that reached T < 0.02 */
} raster_diag_t;
extern raster_diag_t render_diag;

/* The raster walks the sorted table for one strip: render rows [y0, y0 + h),
 * row stride render_w. Strips must come top to bottom, starting at 0, once
 * per frame: raster_packed drops entries from render_order once their last
 * row is drawn. The caller clears the buffer and finalises. */
/* Device raster (packed-a): one u32 per pixel, T in bits 24..31 and
 * premultiplied R8 G8 B8 in bits 16..23, 8..15, 0..7. */
void raster_packed(uint32_t *px, int y0, int h);
/* Entries still listed in render_order for the next strip (raster_packed). */
extern uint32_t render_live;
#ifdef SPLATCALC_REFERENCE
/* Desktop-only reference (raster_ref.c): RGB565 running average in px, u8
 * transmittance in tbuf. Does not touch render_order. */
void raster_base(uint16_t *px, uint8_t *tbuf, int y0, int h);
#endif

/* ---- helpers shared by the rasters (inlined) */

static inline __attribute__((always_inline)) int imin(int a, int b) { return a < b ? a : b; }
static inline __attribute__((always_inline)) int imax(int a, int b) { return a > b ? a : b; }

static inline __attribute__((always_inline)) float bf16_decode(uint16_t h) {
  return f_from_bits((uint32_t)h << 16);
}

/* floor(y / 255) for 0 <= y < 65535, without a divide. */
static inline __attribute__((always_inline)) unsigned div255(unsigned y) {
  return (y + 1u + (y >> 8)) >> 8;
}

/* The first word of an entry: y16 (bits 0-15), ry (16-23), alpha (24-31). */
static inline __attribute__((always_inline)) uint32_t entry_word0(const vis_t *e) {
  uint32_t w;
  memcpy(&w, __builtin_assume_aligned(e, 4), 4);
  return w;
}

/* Rows [*lo, *hi) the entry covers (unclipped): floor(vq - ry) .. ceil(vq + ry),
 * from the 12.4 centre with integer arithmetic only. */
static inline __attribute__((always_inline)) void entry_rows(uint32_t w0, int *lo, int *hi) {
  const int y16 = (int16_t)w0, r16 = (int)((w0 >> 16) & 0xFFu) << 4;
  *lo = (y16 - r16) >> 4;          /* arithmetic shift: floor */
  *hi = ((y16 + r16 + 15) >> 4) + 1;
}

#endif
