/* scene.bin layout, version 3. See docs/FORMAT.md. Written by tools/convert.py.
 *
 * The whole file stays read-only in flash and is never copied to RAM
 * (CLAUDE.md rule 5). It may sit at any alignment (NWA external data is not
 * guaranteed to be 4-byte aligned), so it is read only through memcpy:
 * splt_read_header() copies the 52-byte header, and splt_read_words() copies
 * one 24-byte record into six words. All values are little-endian.
 *
 *   splt_header_t                     52 bytes
 *   splats[count]                     24 bytes each
 */
#ifndef SPLATCALC_SCENE_FORMAT_H
#define SPLATCALC_SCENE_FORMAT_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SPLT_MAGIC        "SPLT"
#define SPLT_VERSION      3
#define SPLT_HEADER_BYTES 52
#define SPLT_SPLAT_BYTES  24
#define SPLT_SPLAT_WORDS  6

typedef struct {
  char magic[4];          /* "SPLT" */
  uint16_t version;       /* SPLT_VERSION */
  uint16_t count;         /* number of splats */
  float bbox_min[3];      /* world-space bounds of the splat centres */
  float bbox_max[3];
  float cov_scale;        /* world covariance = float16 cov * cov_scale */
  float pos_offset[3];    /* world position = pos_offset + int16 pos * pos_scale */
  float pos_scale;        /* one scale for all three axes */
} splt_header_t;

static_assert(sizeof(splt_header_t) == SPLT_HEADER_BYTES, "header must be 52 bytes");
static_assert(offsetof(splt_header_t, bbox_min) == 8, "header layout");
static_assert(offsetof(splt_header_t, pos_offset) == 36, "header layout");

/* The 24-byte record as six little-endian words (offsets in bytes):
 *   w0  pos x (i16, bits 0-15), pos y (i16, 16-31)            0
 *   w1  pos z (i16), cov xx (f16)                             4
 *   w2  cov xy, cov xz (f16)                                  8
 *   w3  cov yy, cov yz (f16)                                  12
 *   w4  cov zz (f16), rgb565 (u16)                            16
 *   w5  alpha (u8, 0..252), pad (u8), r3 (f16)                20
 * r3 >= sqrt(DCUT[alpha] * largest eigenvalue of the world covariance): the
 * 3D cutoff radius, for an early cull before the 2D covariance. */

static inline size_t splt_file_size(unsigned count) {
  return SPLT_HEADER_BYTES + (size_t)SPLT_SPLAT_BYTES * count;
}

static inline void splt_read_header(const uint8_t *scene, splt_header_t *out) {
  memcpy(out, scene, SPLT_HEADER_BYTES);
}

/* One aligned word: memcpy from a pointer the compiler knows is 4-aligned,
 * so it is a single LDR (never byte loads, never an unaligned access). */
static inline __attribute__((always_inline)) uint32_t splt_load_word(const uint8_t *p) {
  uint32_t v;
  memcpy(&v, __builtin_assume_aligned(p, 4), 4);
  return v;
}

/* Record i as six words. The header and records are multiples of 4 bytes,
 * so every record shares the scene's misalignment k = scene & 3: aligned
 * loads (6, or 7 when k != 0) shifted together. Only words that hold at
 * least one byte of the record are read. */
static inline __attribute__((always_inline)) void splt_read_words(
    const uint8_t *scene, unsigned i, uint32_t w[SPLT_SPLAT_WORDS]) {
  const uintptr_t addr = (uintptr_t)scene + SPLT_HEADER_BYTES + (uintptr_t)SPLT_SPLAT_BYTES * i;
  const uint8_t *a = scene + ((addr & ~(uintptr_t)3) - (uintptr_t)scene);
  const unsigned sh = 8u * (unsigned)(addr & 3u);
  if (sh == 0) {
    for (int j = 0; j < SPLT_SPLAT_WORDS; j++) w[j] = splt_load_word(a + 4 * j);
  } else {
    uint32_t lo = splt_load_word(a);
    for (int j = 0; j < SPLT_SPLAT_WORDS; j++) {
      const uint32_t hi = splt_load_word(a + 4 * j + 4);
      w[j] = (lo >> sh) | (hi << (32u - sh)); /* sh in 8..24: no undefined shift */
      lo = hi;
    }
  }
}

#endif
