/* scene.bin layout, version 2. See docs/FORMAT.md. Written by tools/convert.py.
 *
 * The whole file stays read-only in flash and is never copied to RAM
 * (CLAUDE.md rule 5). It may sit at any alignment (NWA external data is not
 * guaranteed to be 4-byte aligned), so read it only through memcpy:
 * splt_read_header() copies the 36-byte header, and splt_read_splat() copies
 * one 24-byte record at a time. All values are little-endian.
 *
 *   splt_header_t                     36 bytes
 *   splt_splat_t splats[count]        24 bytes each
 */
#ifndef SPLATCALC_SCENE_FORMAT_H
#define SPLATCALC_SCENE_FORMAT_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SPLT_MAGIC        "SPLT"
#define SPLT_VERSION      2
#define SPLT_Q            32767 /* full scale for pos and cov */
#define SPLT_HEADER_BYTES 36
#define SPLT_SPLAT_BYTES  24

typedef struct {
  char magic[4];          /* "SPLT" */
  uint16_t version;       /* SPLT_VERSION */
  uint16_t count;         /* number of splats */
  float bbox_min[3];      /* world-space bounds of the splat centres */
  float bbox_max[3];
  float cov_scale;        /* world covariance = cov[i] * cov_scale */
} splt_header_t;

typedef struct {
  int16_t pos[3];         /* world = centre + pos / SPLT_Q * half_extent, per axis */
  int16_t cov[6];         /* 3D covariance xx xy xz yy yz zz, times cov_scale */
  uint16_t rgb565;        /* activated DC colour */
  uint8_t opacity;        /* activated opacity, times 255 */
  uint8_t pad[3];         /* 0; brings the record to 24 bytes */
} splt_splat_t;

static_assert(sizeof(splt_header_t) == SPLT_HEADER_BYTES, "header must be 36 bytes");
static_assert(offsetof(splt_header_t, bbox_min) == 8, "header layout");
static_assert(sizeof(splt_splat_t) == SPLT_SPLAT_BYTES, "splat must be 24 bytes");

static inline size_t splt_file_size(unsigned count) {
  return SPLT_HEADER_BYTES + (size_t)SPLT_SPLAT_BYTES * count;
}

static inline void splt_read_header(const uint8_t *scene, splt_header_t *out) {
  memcpy(out, scene, SPLT_HEADER_BYTES);
}

static inline void splt_read_splat(const uint8_t *scene, unsigned i, splt_splat_t *out) {
  memcpy(out, scene + SPLT_HEADER_BYTES + (size_t)SPLT_SPLAT_BYTES * i, SPLT_SPLAT_BYTES);
}

#endif
