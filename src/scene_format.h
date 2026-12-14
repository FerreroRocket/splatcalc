/* scene.bin layout, version 1. See docs/FORMAT.md. Written by tools/convert.py.
 *
 * The whole file stays read-only in flash. Access it through these const
 * views and never copy it to RAM (CLAUDE.md rule 5). All values are little-endian.
 *
 *   splt_header_t                     40 bytes
 *   float dirs[num_dirs][3]           unit view directions (Fibonacci sphere)
 *   splt_splat_t splats[count]        24 bytes each
 *   uint16_t order[num_dirs][count]   splat indices, front to back along dirs[d]
 */
#ifndef SPLATCALC_SCENE_FORMAT_H
#define SPLATCALC_SCENE_FORMAT_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#define SPLT_MAGIC   "SPLT"
#define SPLT_VERSION 1
#define SPLT_Q       32767 /* full scale for pos and cov */

typedef struct {
  char magic[4];          /* "SPLT" */
  uint16_t version;       /* SPLT_VERSION */
  uint16_t count;         /* number of splats */
  uint16_t num_dirs;      /* number of sort directions */
  uint16_t reserved;      /* 0 */
  float bbox_min[3];      /* world-space bounds of the splat centres */
  float bbox_max[3];
  float cov_scale;        /* world covariance = cov[i] * cov_scale */
} splt_header_t;

typedef struct {
  int16_t pos[3];         /* world = centre + pos / SPLT_Q * half_extent, per axis */
  int16_t cov[6];         /* 3D covariance xx xy xz yy yz zz, times cov_scale */
  uint16_t rgb565;        /* activated DC colour */
  uint8_t opacity;        /* activated opacity, times 255 */
  uint8_t pad[3];         /* 0; brings the record to 24 bytes (4-aligned) */
} splt_splat_t;

static_assert(sizeof(splt_header_t) == 40, "header must be 40 bytes");
static_assert(offsetof(splt_header_t, bbox_min) == 12, "header layout");
static_assert(sizeof(splt_splat_t) == 24, "splat must be 24 bytes");

static inline const float *splt_dirs(const splt_header_t *h) {
  return (const float *)(h + 1);
}

static inline const splt_splat_t *splt_splats(const splt_header_t *h) {
  return (const splt_splat_t *)(splt_dirs(h) + 3 * (size_t)h->num_dirs);
}

/* Front-to-back order for direction d: count indices into splt_splats(). */
static inline const uint16_t *splt_order(const splt_header_t *h, unsigned d) {
  return (const uint16_t *)(splt_splats(h) + h->count) + (size_t)d * h->count;
}

static inline size_t splt_file_size(const splt_header_t *h) {
  return sizeof(*h) + 12u * h->num_dirs + sizeof(splt_splat_t) * h->count
         + 2u * (size_t)h->num_dirs * h->count;
}

#endif
