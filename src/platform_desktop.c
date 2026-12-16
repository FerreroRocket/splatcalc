/* Desktop backend: renders one frame and streams it to a binary PPM (P6).
 * No SDL and no full framebuffer: strips go straight to the file in order,
 * as they would on the device.
 *
 * Usage:
 *   splatcalc_desktop [out.ppm]
 *       stage 0 hello frame (default out/frame.ppm)
 *   splatcalc_desktop --scene scene.bin [--cam YAW PITCH DIST FOV | --fit YAW PITCH FOV]
 *                     [--scale 1|2] [--reference] [--out out.ppm] [--microbench]
 *       render a splat scene and print "stats", "fit" and "buffers" lines.
 *       --fit: distance fitted to the scene bbox (the device's default camera).
 *       --reference: the desktop-only reference raster (base) instead of packed-a.
 *       --bg RRGGBB: background colour (packed-a only; default black).
 */
#define _POSIX_C_SOURCE 199309L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "platform.h"
#include "microbench.h"
#include "render.h"

/* Stands in for flash: the scene is read here once and never modified. It is
 * stored at SCENE_OFFSET = 1, so it is misaligned, as NWA external data may be. */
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

uint32_t platform_ticks(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u);
}

uint32_t platform_ticks_per_ms(void) { return 1000u; }

void platform_sleep_ms(uint32_t ms) {
  struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
  nanosleep(&ts, NULL);
}

/* The desktop has no keyboard or status UI: the viewer is device-only, but it
 * is still built here to prove it is platform-agnostic. */
uint32_t platform_keys(void) { return PKEY_BACK; }
void platform_text(int x, int y, const char *text, uint16_t fg, uint16_t bg) {
  (void)x; (void)y; (void)text; (void)fg; (void)bg;
}
void platform_fill(uint16_t color) { (void)color; }

bool platform_exit_requested(void) {
  return frames_done >= 1;
}

#define SCENE_OFFSET 1

static size_t load_scene(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) die("cannot open scene");
  size_t n = fread(flash_stub + SCENE_OFFSET, 1, sizeof(flash_stub) - SCENE_OFFSET, f);
  int extra = fgetc(f);
  fclose(f);
  if (extra != EOF) die("scene larger than the 2 MB flash stub");
  return n;
}

static int render_main(int argc, char *argv[]) {
  const char *scene_path = NULL;
  render_camera_t cam = {30.0f, 20.0f, 2.2f, 60.0f};
  int scale = 1;
  bool micro = false, fit = false;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--scene") && i + 1 < argc) {
      scene_path = argv[++i];
    } else if (!strcmp(argv[i], "--out") && i + 1 < argc) {
      out_path = argv[++i];
    } else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
      scale = atoi(argv[++i]);
    } else if (!strcmp(argv[i], "--bg") && i + 1 < argc) {
      render_set_background((uint32_t)strtoul(argv[++i], NULL, 16));
    } else if (!strcmp(argv[i], "--reference")) {
      render_use_reference(true);
    } else if (!strcmp(argv[i], "--microbench")) {
      micro = true;
    } else if (!strcmp(argv[i], "--cam") && i + 4 < argc) {
      cam.yaw_deg = strtof(argv[++i], NULL);
      cam.pitch_deg = strtof(argv[++i], NULL);
      cam.distance = strtof(argv[++i], NULL);
      cam.fov_y_deg = strtof(argv[++i], NULL);
      fit = false;
    } else if (!strcmp(argv[i], "--fit") && i + 3 < argc) {
      cam.yaw_deg = strtof(argv[++i], NULL);
      cam.pitch_deg = strtof(argv[++i], NULL);
      cam.fov_y_deg = strtof(argv[++i], NULL);
      fit = true;
    } else {
      die("usage: splatcalc_desktop --scene FILE [--cam YAW PITCH DIST FOV | --fit YAW PITCH FOV]"
          " [--scale 1|2] [--reference] [--bg RRGGBB] [--out FILE] [--microbench]");
    }
  }
  if (!scene_path) die("--scene is required");
  if (scale != 1 && scale != 2) die("--scale must be 1 or 2");
  size_t n = load_scene(scene_path);
  size_t expected = 0;
  /* Deliberately misaligned by one byte: reads must not depend on alignment. */
  const uint8_t *data = flash_stub + SCENE_OFFSET;
  render_scene_status_t status = render_set_scene(data, n, &expected);
  if (status != RENDER_SCENE_OK) {
    fprintf(stderr, "splatcalc_desktop: %s (size %zu, header expects %zu)\n",
            render_scene_status_text(status), n, expected);
    return 1;
  }
  if (fit) cam.distance = render_fit_distance(cam.yaw_deg, cam.pitch_deg, cam.fov_y_deg);
  render_stats_t st;
  render_frame(&cam, scale, &st);
  render_buffers_t b;
  render_buffers(&b);
  printf("stats visible=%u dropped=%u project_us=%u sort_us=%u raster_us=%u push_us=%u"
         " overlaps=%u px_evaluated=%u px_saturated=%u contribs=%u px_terminated=%u rows=%u\n",
         (unsigned)st.visible, (unsigned)st.dropped, (unsigned)st.us_project,
         (unsigned)st.us_sort, (unsigned)st.us_raster, (unsigned)st.us_push,
         (unsigned)st.overlaps, (unsigned)st.px_evaluated, (unsigned)st.px_saturated,
         (unsigned)st.contribs, (unsigned)st.px_terminated, (unsigned)st.rows);
  printf("fit count=%u distance=%.6f\n", (unsigned)render_scene_count(), (double)cam.distance);
  printf("buffers table=%p index=%p strip=%p\n", b.table, b.index, b.strip);
  if (micro) {
    microbench_t mb;
    microbench_run(data, n, &mb);
#define T(v) (unsigned)(v) / 10, (unsigned)(v) % 10
    printf("microbench ns/iter alu=%u.%u strip16=%u.%u strip32=%u.%u stack=%u.%u flash=%u.%u"
           " lut_ram=%u.%u lut_flash=%u.%u udiv=%u.%u\n",
           T(mb.alu), T(mb.strip16), T(mb.strip32), T(mb.stack), T(mb.flash), T(mb.lut_ram),
           T(mb.lut_flash), T(mb.udiv));
    printf("raster ns px=%u.%u row=%u.%u skip=%u.%u row_px=%u.%u\n", T(mb.rast_px), T(mb.rast_row),
           T(mb.rast_skip), T(mb.rast_row_px));
#undef T
  }
  return 0;
}

int main(int argc, char *argv[]) {
  if (argc > 1 && !strncmp(argv[1], "--", 2)) return render_main(argc, argv);
  if (argc > 1) out_path = argv[1];
  app_run();
  printf("wrote %s\n", out_path);
  return 0;
}
