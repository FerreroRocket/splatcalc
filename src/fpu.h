/* Float helpers for the projection and raster. On the device (Cortex-M7,
 * FPv5) each conversion is one instruction; the desktop uses the C library
 * equivalents, which give the same results (IEEE float32, round to nearest).
 * FMA is fused on both (VFMA / fmaf), so the desktop build computes exactly
 * what the device does. */
#ifndef SPLATCALC_FPU_H
#define SPLATCALC_FPU_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#if defined(__ARM_FP) && defined(__thumb2__)
#define SPLATCALC_FPV5 1
#endif

#define FMA(a, b, c) __builtin_fmaf((a), (b), (c))

static inline __attribute__((always_inline)) uint32_t f_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
static inline __attribute__((always_inline)) float f_from_bits(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}

#ifdef SPLATCALC_FPV5
/* VCVT{M,P,N}.S32.F32 leave the integer in an S register. */
#define SPLATCALC_CVT(insn, x)                                        \
  __extension__({                                                    \
    float r_;                                                        \
    __asm__(insn ".s32.f32 %0, %1" : "=t"(r_) : "t"(x));             \
    (int32_t)f_bits(r_);                                             \
  })
static inline __attribute__((always_inline)) int32_t f_floor_i(float x) { return SPLATCALC_CVT("vcvtm", x); }
static inline __attribute__((always_inline)) int32_t f_ceil_i(float x) { return SPLATCALC_CVT("vcvtp", x); }
/* Round to nearest, ties to even (as numpy rint). */
static inline __attribute__((always_inline)) int32_t f_rint_i(float x) { return SPLATCALC_CVT("vcvtn", x); }

/* IEEE half (the low or high 16 bits of w) to float: VCVTB / VCVTT. */
static inline __attribute__((always_inline)) float f16_lo(uint32_t w) {
  float r, x = f_from_bits(w);
  __asm__("vcvtb.f32.f16 %0, %1" : "=t"(r) : "t"(x));
  return r;
}
static inline __attribute__((always_inline)) float f16_hi(uint32_t w) {
  float r, x = f_from_bits(w);
  __asm__("vcvtt.f32.f16 %0, %1" : "=t"(r) : "t"(x));
  return r;
}
#else
/* Saturating like VCVT: out-of-range values clamp, NaN gives 0. */
static inline int32_t f_sat_i(float x) {
  if (!(x == x)) return 0;
  if (x >= 2147483648.0f) return INT32_MAX;
  if (x < -2147483648.0f) return INT32_MIN;
  return (int32_t)x;
}
static inline int32_t f_floor_i(float x) { return f_sat_i(floorf(x)); }
static inline int32_t f_ceil_i(float x) { return f_sat_i(ceilf(x)); }
static inline int32_t f_rint_i(float x) { return f_sat_i(rintf(x)); }

static inline float f16_decode(uint32_t h) {
  const uint32_t sign = (h & 0x8000u) << 16, e = (h >> 10) & 31u, m = h & 0x3FFu;
  if (e == 31) return f_from_bits(sign | 0x7F800000u | (m << 13));
  if (e != 0) return f_from_bits(sign | ((e + 112u) << 23) | (m << 13));
  const float f = (float)m * (1.0f / 16777216.0f); /* subnormal: m * 2^-24, exact */
  return sign ? -f : f;
}
static inline float f16_lo(uint32_t w) { return f16_decode(w & 0xFFFFu); }
static inline float f16_hi(uint32_t w) { return f16_decode(w >> 16); }
#endif

/* 2^x for |x| < 126: x = n + f with n = rint(x), f in [-0.5, 0.5], 2^f from a
 * polynomial and n added to the exponent bits. No table, no divide.
 *   exp2_poly   degree 6, relative error 8e-8 (float32's own precision)
 *   exp2_poly5  degree 5, 2e-7
 *   exp2_poly4  degree 4, 3e-6
 * The raster's pixel ratio r is multiplied by k once per pixel, so k needs
 * degree 6 (an error e in k grows as n^2 e / 2 over n pixels); r itself
 * (grows as n e) degree 5; a row's first alpha (used once) degree 4. */
#define SPLATCALC_EXP2_SPLIT(x, n, f) \
  const int32_t n = f_rint_i(x);      \
  const float f = (x) - (float)n
static inline __attribute__((always_inline)) float exp2_scale(float p, int32_t n) {
  return f_from_bits(f_bits(p) + ((uint32_t)n << 23));
}
static inline __attribute__((always_inline)) float exp2_poly(float x) {
  SPLATCALC_EXP2_SPLIT(x, n, f);
  float p = 0.000153375775f;
  p = FMA(p, f, 0.00133998599f);
  p = FMA(p, f, 0.00961851981f);
  p = FMA(p, f, 0.0555032901f);
  p = FMA(p, f, 0.240226462f);
  p = FMA(p, f, 0.693147182f);
  return exp2_scale(FMA(p, f, 1.0f), n);
}
static inline __attribute__((always_inline)) float exp2_poly5(float x) {
  SPLATCALC_EXP2_SPLIT(x, n, f);
  float p = 0.00132669706f;
  p = FMA(p, f, 0.00967545994f);
  p = FMA(p, f, 0.0555074252f);
  p = FMA(p, f, 0.240221217f);
  p = FMA(p, f, 0.693146944f);
  return exp2_scale(FMA(p, f, 1.00000012f), n);
}
static inline __attribute__((always_inline)) float exp2_poly4(float x) {
  SPLATCALC_EXP2_SPLIT(x, n, f);
  float p = 0.00956051052f;
  p = FMA(p, f, 0.0559170395f);
  p = FMA(p, f, 0.240249813f);
  p = FMA(p, f, 0.69312197f);
  return exp2_scale(FMA(p, f, 0.999999166f), n);
}

#endif
