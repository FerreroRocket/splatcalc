/* Gaussian splat renderer (platform-agnostic). It implements the device path
 * specified in tools/splatlib.py (project_device + raster_device).
 *
 * The scene is a scene.bin image (docs/FORMAT.md) in read-only memory, at any
 * alignment. On the device that is flash; on the desktop, a static buffer
 * stands in for it. It is never modified or copied (only the 36-byte header
 * and one splat record at a time are read into RAM).
 */
#ifndef SPLATCALC_RENDER_H
#define SPLATCALC_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  float yaw_deg;    /* orbit around the bbox centre, y up */
  float pitch_deg;
  float distance;   /* multiple of the bbox half-diagonal */
  float fov_y_deg;
} render_camera_t;

typedef struct {
  uint32_t visible;       /* entries in the visible table */
  uint32_t dropped;       /* visible splats that did not fit in the table */
  uint32_t us_project;    /* microseconds, from platform_ticks() */
  uint32_t us_sort;
  uint32_t us_raster;     /* strip drawing, without pushes */
  uint32_t us_push;       /* platform_push_strip(), including 2x upscaling */
  /* Raster diagnostics. */
  uint32_t overlaps;      /* (splat, strip) pairs whose rows intersect */
  uint32_t px_evaluated;  /* pixels the raster inner loop visited, summed over strips */
  uint32_t px_saturated;  /* of those, skipped because the pixel had already terminated */
  uint32_t contribs;      /* blends with alpha >= 1/255 */
  uint32_t px_terminated; /* render pixels that reached T < 0.02 */
  uint32_t bbox_area;     /* sum of screen-clipped bbox areas of visible splats */
} render_stats_t;

typedef enum {
  RENDER_SCENE_OK = 0,
  RENDER_SCENE_MISSING,     /* NULL pointer or size 0 */
  RENDER_SCENE_TOO_SMALL,   /* shorter than the header */
  RENDER_SCENE_BAD_MAGIC,
  RENDER_SCENE_BAD_VERSION,
  RENDER_SCENE_EMPTY,       /* count is 0 */
  RENDER_SCENE_BAD_SIZE,    /* size does not match the header */
} render_scene_status_t;

/* Validates and selects the scene. data must stay valid. On failure nothing
 * is selected, and *expected_size (if not NULL) gets the size the header asks
 * for, or 0 if unknown. */
render_scene_status_t render_set_scene(const uint8_t *data, size_t size, size_t *expected_size);
const char *render_scene_status_text(render_scene_status_t status);

/* Renders one frame through the strip renderer. scale 1 = full resolution,
 * scale 2 = half resolution (160x120, focal length halved), pixel-doubled
 * when pushed. stats may be NULL. */
void render_frame(const render_camera_t *cam, int scale, render_stats_t *stats);

/* Background colour (0xRRGGBB, default black), composited where the splats
 * leave transmittance: C + T * bg, in the strip finalise (not the inner loop). */
void render_set_background(uint32_t rgb);

/* Splats in the selected scene (0 if none). */
uint32_t render_scene_count(void);

/* The default camera: the smallest orbit distance (multiple of the bbox
 * half-diagonal) at which the whole scene bbox fits the full-resolution frame
 * from this yaw / pitch. Matches tools/splatlib.py fit_distance(). */
float render_fit_distance(float yaw_deg, float pitch_deg, float fov_y_deg);

#ifdef SPLATCALC_REFERENCE
/* Desktop only: draw with the reference raster (raster_base) instead of packed-a. */
void render_use_reference(bool on);
#endif

/* Addresses of the big RAM buffers, to see which SRAM region they are in. */
typedef struct {
  const void *table, *index, *strip;
} render_buffers_t;
void render_buffers(render_buffers_t *out);

#endif
