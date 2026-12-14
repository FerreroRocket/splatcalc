/* Desktop backend: renders one frame and streams it to a binary PPM (P6).
 * No SDL and no full framebuffer: strips go straight to the file in order,
 * as they would on the device.
 *
 * Usage: splatcalc_desktop [out.ppm]   (default out/frame.ppm)
 */
#include <stdio.h>
#include <stdlib.h>

#include "app.h"
#include "platform.h"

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

bool platform_exit_requested(void) {
  return frames_done >= 1;
}

int main(int argc, char *argv[]) {
  if (argc > 1) out_path = argv[1];
  app_run();
  printf("wrote %s\n", out_path);
  return 0;
}
