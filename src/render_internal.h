/* Shared state between render.c (projection, sort, frame) and the rasters
 * (raster.c on both targets, raster_ref.c on the desktop only). Not part of
 * the public API. */
#ifndef SPLATCALC_RENDER_INTERNAL_H
#define SPLATCALC_RENDER_INTERNAL_H

#include <stdint.h>
#include <string.h>

#include "budget.h"
#include "exp_lut.h"

#define NEAR_Z     0.2f
#define DILATE     0.3f
#define R_MAX      255
#define LUT_SCALE  ((float)(EXP_LUT_SIZE / 9.0))  /* LUT covers d in [0, 9) */
#define A_MAX      252                             /* 0.99 * 255 */
#define T_STOP     5                               /* t8 <= 5 means T < 0.02 */

/* One visible splat, in render-resolution screen space. 16 bytes. */
typedef struct {
  int16_t x16, y16;     /* centre, 12.4 fixed-point pixels */
  uint16_t conic[3];    /* inverse 2D covariance (a, b, c) as bfloat16 */
  uint16_t key;         /* view depth, 0 = zmin .. 65535 = zmax */
  uint16_t rgb565;
  uint8_t opacity;      /* 0..255 */
  uint8_t radius;       /* cutoff radius in pixels, at most R_MAX */
} vis_t;

extern vis_t render_table[RENDER_TABLE_MAX];
extern uint16_t render_order[RENDER_TABLE_MAX]; /* sorted: front to back */
/* EXP_CUT copied to RAM (no flash tables during a frame). */
extern uint16_t render_exp_cut[256];
extern uint32_t render_table_len;
extern int render_w, render_h;                  /* render resolution */

/* Raster diagnostics for the current frame. */
typedef struct {
  uint32_t overlaps;      /* (splat, strip) pairs whose rows intersect */
  uint32_t px_evaluated;  /* pixels the inner loop visited */
  uint32_t px_saturated;  /* of those, skipped because already terminated */
  uint32_t contribs;      /* blends with alpha >= 1/255 */
  uint32_t px_terminated; /* render pixels that reached T < 0.02 */
} raster_diag_t;
extern raster_diag_t render_diag;

/* The raster walks the sorted table for one strip: render rows [y0, y0 + h),
 * row stride render_w. The caller clears the buffers and finalises. */
/* Device raster (packed-a): one u32 per pixel, T in bits 24..31 and
 * premultiplied R8 G8 B8 in bits 16..23, 8..15, 0..7. */
void raster_packed(uint32_t *px, int y0, int h);
#ifdef SPLATCALC_REFERENCE
/* Desktop-only reference (raster_ref.c): RGB565 running average in px, u8
 * transmittance in tbuf. */
void raster_base(uint16_t *px, uint8_t *tbuf, int y0, int h);
#endif

/* ---- helpers shared by the rasters (inlined) */

static inline __attribute__((always_inline)) int imin(int a, int b) { return a < b ? a : b; }
static inline __attribute__((always_inline)) int imax(int a, int b) { return a > b ? a : b; }

/* floor / ceil for floats in int range, without calling libm. */
static inline __attribute__((always_inline)) int ifloor(float x) {
  int i = (int)x;
  return i - (x < (float)i);
}
static inline __attribute__((always_inline)) int iceil(float x) {
  int i = (int)x;
  return i + (x > (float)i);
}

static inline __attribute__((always_inline)) float bf16_decode(uint16_t h) {
  uint32_t b = (uint32_t)h << 16;
  float f;
  memcpy(&f, &b, 4);
  return f;
}

/* floor(y / 255) for 0 <= y < 65535, without a divide. */
static inline __attribute__((always_inline)) unsigned div255(unsigned y) {
  return (y + 1u + (y >> 8)) >> 8;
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

#endif
