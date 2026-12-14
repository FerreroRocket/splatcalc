/* Gaussian splat renderer (platform-agnostic). It implements the device path
 * specified in tools/splatlib.py (project_device + raster_device).
 *
 * The scene is a scene.bin image (docs/FORMAT.md) in read-only memory. On the
 * device that is flash; on the desktop, a static buffer stands in for it.
 * It is never modified or copied.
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
  uint32_t dir;         /* stored sort direction used */
  uint32_t visible;     /* entries in the visible table */
  uint32_t dropped;     /* visible splats that did not fit in the table */
  uint32_t sort_moves;  /* insertion-sort element shifts */
  uint32_t us_project;  /* timings from platform_micros(), for profiling only */
  uint32_t us_sort;
  uint32_t us_raster;
} render_stats_t;

/* Validates and selects the scene. data must be 4-byte aligned and stay
 * valid. Returns false (and selects nothing) when the image is malformed. */
bool render_set_scene(const uint8_t *data, size_t size);

/* Renders one frame through the strip renderer. stats may be NULL. */
void render_frame(const render_camera_t *cam, render_stats_t *stats);

#endif
