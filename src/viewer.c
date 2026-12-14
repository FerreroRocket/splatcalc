/* Stage 4 viewer: static frames and on-device profiling. Platform-agnostic:
 * status text and screens go through platform_text()/platform_fill(), and only
 * after a frame is complete. */
#include "viewer.h"

#include <stdbool.h>
#include <string.h>

#include "cameras.h"
#include "platform.h"
#include "render.h"

#define BENCH_RUNS 10
#define WHITE  0xFFFF
#define BLACK  0x0000
#define YELLOW 0xFFE0
#define RED    0xF800

/* ---- tiny string builder (no printf: keeps the binary small) -------------- */

typedef struct {
  char buf[64];
  int len;
} line_t;

static void put_s(line_t *l, const char *s) {
  while (*s && l->len < (int)sizeof(l->buf) - 1) l->buf[l->len++] = *s++;
  l->buf[l->len] = '\0';
}

static void put_u(line_t *l, uint32_t v) {
  char tmp[11];
  int n = 0;
  do {
    tmp[n++] = (char)('0' + v % 10);
    v /= 10;
  } while (v);
  while (n && l->len < (int)sizeof(l->buf) - 1) l->buf[l->len++] = tmp[--n];
  l->buf[l->len] = '\0';
}

/* Microseconds as milliseconds with one decimal, right-aligned in width w. */
static void put_ms_w(line_t *l, uint32_t us, int w) {
  uint32_t tenths = (us + 50) / 100;
  line_t t = {.len = 0};
  put_u(&t, tenths / 10);
  put_s(&t, ".");
  put_u(&t, tenths % 10);
  for (int i = t.len; i < w; i++) put_s(l, " ");
  put_s(l, t.buf);
}

static void line_reset(line_t *l) {
  l->len = 0;
  l->buf[0] = '\0';
}

/* ---- screens -------------------------------------------------------------- */

static int text_row(int row) { return row * PLATFORM_TEXT_H; }

static void put_timer(line_t *l) {
  put_s(l, "timer ");
  put_s(l, platform_timer_name());
  if (platform_ticks_per_ms() > 1000) {
    put_s(l, " ");
    put_u(l, (platform_ticks_per_ms() + 500) / 1000);
    put_s(l, " MHz");
  }
}

static void draw_footer(void) {
  line_t l = {.len = 0};
  put_s(&l, "1-6 pose  0 bench  EXE try DWT  Back quit");
  platform_text(0, SCREEN_H - 2 * PLATFORM_TEXT_H, l.buf, YELLOW, BLACK);
  line_reset(&l);
  put_s(&l, "sort ");
  put_s(&l, render_sort_name());
  put_s(&l, "  ");
  put_timer(&l);
  platform_text(0, SCREEN_H - PLATFORM_TEXT_H, l.buf, YELLOW, BLACK);
}

static void draw_overlay(int pose, const render_stats_t *st) {
  line_t l = {.len = 0};
  put_u(&l, (uint32_t)pose + 1);
  put_s(&l, " ");
  put_s(&l, CAMERA_POSES[pose].name);
  if (st->dir != RENDER_NO_DIR) {
    put_s(&l, "  dir ");
    put_u(&l, st->dir);
  }
  platform_text(0, text_row(0), l.buf, WHITE, BLACK);

  line_reset(&l);
  put_s(&l, "vis ");
  put_u(&l, st->visible);
  put_s(&l, " drop ");
  put_u(&l, st->dropped);
  put_s(&l, " moves ");
  put_u(&l, st->sort_moves);
  platform_text(0, text_row(1), l.buf, WHITE, BLACK);

  line_reset(&l);
  put_s(&l, "proj");
  put_ms_w(&l, st->us_project, 6);
  put_s(&l, " sort");
  put_ms_w(&l, st->us_sort, 6);
  put_s(&l, " rast");
  put_ms_w(&l, st->us_raster, 7);
  platform_text(0, text_row(2), l.buf, WHITE, BLACK);

  line_reset(&l);
  put_s(&l, "push");
  put_ms_w(&l, st->us_push, 6);
  put_s(&l, " total");
  put_ms_w(&l, st->us_project + st->us_sort + st->us_raster + st->us_push, 7);
  put_s(&l, " ms");
  platform_text(0, text_row(3), l.buf, WHITE, BLACK);
  draw_footer();
}

static void render_pose(int pose, render_stats_t *st) {
  const camera_pose_t *p = &CAMERA_POSES[pose];
  render_camera_t cam = {p->yaw_deg, p->pitch_deg, p->distance, CAMERA_FOV_Y_DEG};
  render_frame(&cam, st);
}

static void run_bench(void) {
  uint32_t sum[CAMERA_POSE_COUNT][5];
  memset(sum, 0, sizeof(sum));
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    for (int r = 0; r < BENCH_RUNS; r++) {
      render_stats_t st;
      render_pose(p, &st);
      sum[p][0] += st.us_project;
      sum[p][1] += st.us_sort;
      sum[p][2] += st.us_raster;
      sum[p][3] += st.us_push;
      sum[p][4] += st.us_project + st.us_sort + st.us_raster + st.us_push;
    }
  }

  platform_fill(BLACK);
  line_t l = {.len = 0};
  put_s(&l, "bench: mean ms over ");
  put_u(&l, BENCH_RUNS);
  put_s(&l, " frames, sort ");
  put_s(&l, render_sort_name());
  platform_text(0, text_row(0), l.buf, YELLOW, BLACK);
  line_reset(&l);
  put_s(&l, "pose        proj  sort  rast  push total");
  platform_text(0, text_row(2), l.buf, WHITE, BLACK);
  uint32_t all = 0;
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    line_reset(&l);
    put_s(&l, CAMERA_POSES[p].name);
    for (int i = l.len; i < 10; i++) put_s(&l, " ");
    for (int s = 0; s < 5; s++) put_ms_w(&l, sum[p][s] / BENCH_RUNS, 6);
    platform_text(0, text_row(3 + p), l.buf, WHITE, BLACK);
    all += sum[p][4];
  }
  line_reset(&l);
  put_s(&l, "mean frame ");
  put_ms_w(&l, all / (BENCH_RUNS * CAMERA_POSE_COUNT), 1);
  put_s(&l, " ms = ");
  uint32_t mean_us = all / (BENCH_RUNS * CAMERA_POSE_COUNT);
  put_u(&l, mean_us ? (10000000u / mean_us + 5) / 10 : 0);
  put_s(&l, " fps");
  platform_text(0, text_row(4 + CAMERA_POSE_COUNT), l.buf, WHITE, BLACK);
  draw_footer();
}

static void error_screen(render_scene_status_t status, size_t size, size_t expected) {
  platform_fill(BLACK);
  line_t l = {.len = 0};
  put_s(&l, "SplatCalc: cannot load scene");
  platform_text(0, text_row(1), l.buf, RED, BLACK);
  line_reset(&l);
  put_s(&l, render_scene_status_text(status));
  platform_text(0, text_row(3), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "data size ");
  put_u(&l, (uint32_t)size);
  if (expected) {
    put_s(&l, ", header expects ");
    put_u(&l, (uint32_t)expected);
  }
  platform_text(0, text_row(4), l.buf, WHITE, BLACK);
  platform_text(0, text_row(6), "Install the app with assets/scene.bin", WHITE, BLACK);
  platform_text(0, text_row(7), "as its external data (see README).", WHITE, BLACK);
  platform_text(0, text_row(9), "Press Back to quit.", YELLOW, BLACK);
  while (!(platform_keys() & PKEY_BACK)) platform_sleep_ms(20);
}

/* Waits until a key is newly pressed and returns its PKEY_ bit. */
static uint32_t wait_key(void) {
  uint32_t prev = platform_keys();
  for (;;) {
    platform_sleep_ms(10);
    uint32_t now = platform_keys();
    uint32_t down = now & ~prev;
    prev = now;
    if (down) return down & (~down + 1); /* lowest newly pressed key */
  }
}

void viewer_run(const uint8_t *scene, size_t size) {
  size_t expected = 0;
  render_scene_status_t status = render_set_scene(scene, size, &expected);
  if (status != RENDER_SCENE_OK) {
    error_screen(status, size, expected);
    return;
  }

  int pose = 0;
  render_stats_t st;
  render_pose(pose, &st);
  draw_overlay(pose, &st);
  for (;;) {
    uint32_t k = wait_key();
    if (k & PKEY_BACK) return;
    if (k & PKEY_EXE) {
      bool ok = platform_try_cycle_counter();
      render_pose(pose, &st);
      draw_overlay(pose, &st);
      platform_text(0, text_row(5), ok ? "DWT cycle counter enabled"
                                       : "DWT unavailable: using ms timer",
                    ok ? YELLOW : RED, BLACK);
    } else if (k == PKEY_0) {
      run_bench();
    } else {
      for (int p = 0; p < CAMERA_POSE_COUNT && p < 9; p++) {
        if (k == (PKEY_0 << (p + 1))) {
          pose = p;
          render_pose(pose, &st);
          draw_overlay(pose, &st);
        }
      }
    }
  }
}
