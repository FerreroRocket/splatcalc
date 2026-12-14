/* Desktop backend: renders one frame and streams it to a binary PPM (P6).
 * No SDL and no full framebuffer: strips go straight to the file in order,
 * as they would on the device.
 *
 * Usage:
 *   splatcalc_desktop [out.ppm]
 *       stage 0 hello frame (default out/frame.ppm)
 *   splatcalc_desktop --scene scene.bin --cam YAW PITCH DIST FOV [--out out.ppm]
 *       render a splat scene and print one "stats" line
 */
#define _POSIX_C_SOURCE 199309L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "platform.h"
#include "render.h"

/* Stands in for flash: the scene is read here once and never modified. */
#define FLASH_STUB_BYTES (2 * 1024 * 1024)
static uint8_t flash_stub[FLASH_STUB_BYTES] __attribute__((aligned(4)));

static const char *out_path = "out/frame.ppm";
static FILE *out;
static int next_y;
static int frames_done;

static void die(const char *msg) {
  fprintf(stderr, "splatcalc_desktop: %s\n", msg);
  exit(1);
}

void platform_frame_begin(void) {
  out = fopen(out_path, "wb");
  if (!out) die("cannot open output file");
  fprintf(out, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
  next_y = 0;
}

void platform_push_strip(int y0, int height, const uint16_t *pixels) {
  if (!out) die("push_strip outside frame");
  if (y0 != next_y || height <= 0 || y0 + height > SCREEN_H) die("strips out of order");
  for (int i = 0; i < SCREEN_W * height; i++) {
    uint16_t p = pixels[i];
    unsigned r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
    /* Expand 565 to 888 by bit replication, as the LCD does. */
    unsigned char rgb[3] = {
      (unsigned char)((r << 3) | (r >> 2)),
      (unsigned char)((g << 2) | (g >> 4)),
      (unsigned char)((b << 3) | (b >> 2)),
    };
    fwrite(rgb, 1, 3, out);
  }
  next_y += height;
}

void platform_frame_end(void) {
  if (next_y != SCREEN_H) die("frame incomplete");
  if (fclose(out) != 0) die("write failed");
  out = NULL;
  frames_done++;
}

uint32_t platform_millis(void) {
  return 0; /* frozen, so the output is deterministic */
}

uint32_t platform_micros(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u);
}

bool platform_exit_requested(void) {
  return frames_done >= 1;
}

static size_t load_scene(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) die("cannot open scene");
  size_t n = fread(flash_stub, 1, sizeof(flash_stub), f);
  int extra = fgetc(f);
  fclose(f);
  if (extra != EOF) die("scene larger than the 2 MB flash stub");
  return n;
}

static int render_main(int argc, char *argv[]) {
  const char *scene_path = NULL;
  render_camera_t cam = {30.0f, 20.0f, 2.2f, 60.0f};
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--scene") && i + 1 < argc) {
      scene_path = argv[++i];
    } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
      out_path = argv[++i];
    } else if (!strcmp(argv[i], "--cam") && i + 4 < argc) {
      cam.yaw_deg = strtof(argv[++i], NULL);
      cam.pitch_deg = strtof(argv[++i], NULL);
      cam.distance = strtof(argv[++i], NULL);
      cam.fov_y_deg = strtof(argv[++i], NULL);
    } else {
      die("usage: splatcalc_desktop --scene FILE [--cam YAW PITCH DIST FOV] [--out FILE]");
    }
  }
  if (!scene_path) die("--scene is required");
  size_t n = load_scene(scene_path);
  if (!render_set_scene(flash_stub, n)) die("invalid scene file");
  render_stats_t st;
  render_frame(&cam, &st);
  printf("stats dir=%u visible=%u dropped=%u moves=%u project_us=%u sort_us=%u raster_us=%u\n",
         (unsigned)st.dir, (unsigned)st.visible, (unsigned)st.dropped, (unsigned)st.sort_moves,
         (unsigned)st.us_project, (unsigned)st.us_sort, (unsigned)st.us_raster);
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc > 1 && !strncmp(argv[1], "--", 2)) return render_main(argc, argv);
  if (argc > 1) out_path = argv[1];
  app_run();
  printf("wrote %s\n", out_path);
  return 0;
}
