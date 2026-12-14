/* Shared state between render.c (projection, sort, frame) and raster.c
 * (the raster variants). Not part of the public API. */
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

/* Fixed-point d for the integer raster: D = d * LUT_SCALE * 2^16, so the LUT
 * index is D >> 16. */
#define D_FRAC_BITS 16
#define D_SCALE     (LUT_SCALE * 65536.0f)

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
/* u16 variants: transmittance per pixel, carved out of the strip buffer
 * right after the RGB565 pixels. Set by draw_strip for each strip. */
extern uint8_t *render_tbuf;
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

/* A raster variant walks the sorted table for one strip: render rows
 * [y0, y0 + h), row stride render_w. The caller clears the buffers and
 * finalises.
 * u16 variants: RGB565 running average in px, u8 transmittance in render_tbuf.
 * packed variants: one u32 per pixel, T in bits 24..31 and colour
 * R8 G8 B8 in bits 16..23, 8..15, 0..7 (meaning depends on the variant). */
typedef void (*raster_fn)(uint16_t *px, int y0, int h);
typedef void (*raster_packed_fn)(uint32_t *px, int y0, int h);

void raster_base(uint16_t *px, int y0, int h);   /* bbox, float d, divides */
void raster_spans(uint16_t *px, int y0, int h);  /* exact per-row spans, float d */
void raster_fixed(uint16_t *px, int y0, int h);  /* spans + integer inner loop */
/* packed-a: premultiplied colour, C += c * alpha * T (no divide). */
void raster_packed_a(uint32_t *px, int y0, int h);
/* packed-b: running-average colour, one UDIV per contribution. */
void raster_packed_b(uint32_t *px, int y0, int h);

/* ---- helpers shared by the variants (inlined, so the RAM copy calls nothing) */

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

#endif
