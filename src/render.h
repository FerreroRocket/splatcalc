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

#define RENDER_NO_DIR 0xFFFFFFFFu

typedef struct {
  uint32_t dir;         /* stored sort direction used (RENDER_NO_DIR under radix) */
  uint32_t visible;     /* entries in the visible table */
  uint32_t dropped;     /* visible splats that did not fit in the table */
  uint32_t sort_moves;  /* insertion: element shifts; radix: index writes (2 n) */
  uint32_t us_project;  /* microseconds, from platform_ticks() */
  uint32_t us_sort;
  uint32_t us_raster;   /* strip drawing, without pushes */
  uint32_t us_push;     /* platform_push_strip() */
} render_stats_t;

typedef enum {
  RENDER_SCENE_OK = 0,
  RENDER_SCENE_MISSING,     /* NULL pointer or size 0 */
  RENDER_SCENE_MISALIGNED,  /* not 4-byte aligned */
  RENDER_SCENE_TOO_SMALL,   /* shorter than the header */
  RENDER_SCENE_BAD_MAGIC,
  RENDER_SCENE_BAD_VERSION,
  RENDER_SCENE_EMPTY,       /* count or num_dirs is 0 */
  RENDER_SCENE_BAD_SIZE,    /* size does not match the header */
} render_scene_status_t;

/* Validates and selects the scene. data must stay valid. On failure nothing
 * is selected, and *expected_size (if not NULL) gets the size the header asks
 * for, or 0 if unknown. */
render_scene_status_t render_set_scene(const uint8_t *data, size_t size, size_t *expected_size);
const char *render_scene_status_text(render_scene_status_t status);

/* "insertion" or "radix". */
const char *render_sort_name(void);

/* Renders one frame through the strip renderer. stats may be NULL. */
void render_frame(const render_camera_t *cam, render_stats_t *stats);

#endif
