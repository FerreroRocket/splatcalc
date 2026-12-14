/* Stage 5 viewer: interactive orbit, bench and raster diagnostics.
 * Platform-agnostic. Status text and screens go through platform_text() /
 * platform_fill(), and only after a frame is complete (CLAUDE.md rule 3). */
#include "viewer.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "cameras.h"
#include "platform.h"
#include "render.h"

#define BENCH_RUNS   10
#define YAW_RATE     90.0f  /* degrees per second */
#define PITCH_RATE   60.0f
#define ZOOM_RATE    0.8f   /* distance *= exp(-+ZOOM_RATE * seconds) */
#define PITCH_LIMIT  85.0f
#define DIST_MIN     0.3f
#define DIST_MAX     8.0f
#define DT_FIRST_MS  33u    /* step for the first frame of a key hold */
#define DT_MAX_MS    200u
#define NAV_KEYS (PKEY_LEFT | PKEY_RIGHT | PKEY_UP | PKEY_DOWN | PKEY_PLUS | PKEY_MINUS)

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

static void pad_to(line_t *l, int col) {
  while (l->len < col) put_s(l, " ");
}

/* Right-aligns v in a field of width w. */
static void put_u_w(line_t *l, uint32_t v, int w) {
  line_t t = {.len = 0};
  put_u(&t, v);
  pad_to(l, l->len + w - t.len);
  put_s(l, t.buf);
}

/* Value in tenths, as "12.3", right-aligned in width w. */
static void put_tenths_w(line_t *l, uint32_t tenths, int w) {
  line_t t = {.len = 0};
  put_u(&t, tenths / 10);
  put_s(&t, ".");
  put_u(&t, tenths % 10);
  pad_to(l, l->len + w - t.len);
  put_s(l, t.buf);
}

static void put_ms_w(line_t *l, uint32_t us, int w) {
  put_tenths_w(l, (us + 50) / 100, w);
}

static void put_hex(line_t *l, uintptr_t v) {
  static const char digits[] = "0123456789ABCDEF";
  put_s(l, "0x");
  for (int shift = 28; shift >= 0; shift -= 4) {
    char c[2] = {digits[(v >> shift) & 0xFu], '\0'};
    put_s(l, c);
  }
}

static void line_reset(line_t *l) {
  l->len = 0;
  l->buf[0] = '\0';
}

static int text_row(int row) { return row * PLATFORM_TEXT_H; }

/* ---- camera state ------------------------------------------------------- */

typedef struct {
  float yaw, pitch, dist;
} orbit_t;

static orbit_t pose_orbit(int p) {
  orbit_t o = {CAMERA_POSES[p].yaw_deg, CAMERA_POSES[p].pitch_deg, CAMERA_POSES[p].distance};
  return o;
}

static uint32_t draw_frame(const orbit_t *o, int scale, render_stats_t *st) {
  render_camera_t cam = {o->yaw, o->pitch, o->dist, CAMERA_FOV_Y_DEG};
  uint32_t t0 = platform_millis();
  render_frame(&cam, scale, st);
  return platform_millis() - t0;
}

/* fps / ms readout in the top-right corner. */
static void draw_readout(uint32_t frame_ms, int scale) {
  line_t l = {.len = 0};
  uint32_t ms = frame_ms ? frame_ms : 1;
  put_tenths_w(&l, (10000u + ms / 2) / ms, 1);
  put_s(&l, " fps ");
  put_u(&l, frame_ms);
  put_s(&l, scale == 2 ? " ms lo" : " ms");
  platform_text(SCREEN_W - l.len * PLATFORM_TEXT_W, 0, l.buf, YELLOW, BLACK);
}

/* ---- bench ---------------------------------------------------------------- */

typedef struct {
  uint32_t us[5];     /* project, sort, raster, push, total */
  render_stats_t last;
} bench_row_t;

static void run_bench(void) {
  static bench_row_t rows[CAMERA_POSE_COUNT]; /* static: keeps the stack small */
  memset(rows, 0, sizeof(rows));
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    orbit_t o = pose_orbit(p);
    for (int r = 0; r < BENCH_RUNS; r++) {
      render_stats_t st;
      draw_frame(&o, 1, &st);
      rows[p].us[0] += st.us_project;
      rows[p].us[1] += st.us_sort;
      rows[p].us[2] += st.us_raster;
      rows[p].us[3] += st.us_push;
      rows[p].us[4] += st.us_project + st.us_sort + st.us_raster + st.us_push;
      rows[p].last = st; /* the diagnostics are the same for every run */
    }
  }

  platform_fill(BLACK);
  line_t l = {.len = 0};
  put_s(&l, "pose       proj  sort  rast  push total");
  platform_text(0, text_row(0), l.buf, YELLOW, BLACK);
  uint32_t all = 0;
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    line_reset(&l);
    put_s(&l, CAMERA_POSES[p].name);
    pad_to(&l, 9);
    for (int s = 0; s < 5; s++) put_ms_w(&l, rows[p].us[s] / BENCH_RUNS, 6);
    platform_text(0, text_row(1 + p), l.buf, WHITE, BLACK);
    all += rows[p].us[4];
  }
  uint32_t mean_us = all / (BENCH_RUNS * CAMERA_POSE_COUNT);
  line_reset(&l);
  put_s(&l, "mean");
  put_ms_w(&l, mean_us, 6);
  put_s(&l, " ms =");
  put_tenths_w(&l, mean_us ? (10000000u + mean_us / 2) / mean_us : 0, 5);
  put_s(&l, " fps, ms timer x");
  put_u(&l, BENCH_RUNS);
  platform_text(0, text_row(7), l.buf, WHITE, BLACK);

  /* Raster diagnostics. bbox = pixels evaluated (inside bboxes, per strip),
   * cont = contributions (alpha >= 1/255), term = % of pixels early-terminated,
   * ns/px = raster time per pixel evaluated, area = mean bbox px per splat. */
  line_reset(&l);
  put_s(&l, "#  vis  ovlp bboxK contK term% ns/px area");
  platform_text(0, text_row(8), l.buf, YELLOW, BLACK);
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    const render_stats_t *st = &rows[p].last;
    uint32_t raster_ns = rows[p].us[2] / BENCH_RUNS * 1000u;
    line_reset(&l);
    put_u(&l, (uint32_t)p + 1);
    put_u_w(&l, st->visible, 6);
    put_u_w(&l, st->overlaps, 6);
    put_u_w(&l, (st->px_bbox + 500) / 1000, 6);
    put_u_w(&l, (st->contribs + 500) / 1000, 6);
    put_u_w(&l, (st->px_terminated * 100u + SCREEN_W * SCREEN_H / 2) / (SCREEN_W * SCREEN_H), 5);
    put_u_w(&l, st->px_bbox ? raster_ns / st->px_bbox : 0, 6);
    put_u_w(&l, st->visible ? st->bbox_area / st->visible : 0, 5);
    platform_text(0, text_row(9 + p), l.buf, WHITE, BLACK);
  }

  render_buffers_t b;
  render_buffers(&b);
  line_reset(&l);
  put_s(&l, "table ");
  put_hex(&l, (uintptr_t)b.table);
  put_s(&l, " index ");
  put_hex(&l, (uintptr_t)b.index);
  platform_text(0, text_row(15), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "tbuf  ");
  put_hex(&l, (uintptr_t)b.tbuf);
  put_s(&l, " strip ");
  put_hex(&l, (uintptr_t)b.strip);
  platform_text(0, text_row(16), l.buf, WHITE, BLACK);
}

/* ---- error screen ------------------------------------------------------- */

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

/* ---- main loop ------------------------------------------------------------ */

void viewer_run(const uint8_t *scene, size_t size) {
  size_t expected = 0;
  render_scene_status_t status = render_set_scene(scene, size, &expected);
  if (status != RENDER_SCENE_OK) {
    error_screen(status, size, expected);
    return;
  }

  int pose = 0;
  orbit_t cam = pose_orbit(pose);
  bool readout = true, moving = false, full_pending = true;
  uint32_t frame_ms = 0, last_step = 0;
  uint32_t prev = platform_keys(); /* ignore keys held at launch */
  bool hint = true;

  for (;;) {
    uint32_t keys = platform_keys();
    uint32_t down = keys & ~prev;
    prev = keys;

    if (down & PKEY_BACK) return;
    if (down & PKEY_EXE) {
      readout = !readout;
      full_pending = true;
    }
    if (down & PKEY_OK) {
      cam = pose_orbit(pose);
      full_pending = true;
    }
    for (int p = 0; p < CAMERA_POSE_COUNT && p < 9; p++) {
      if (down & (PKEY_0 << (p + 1))) {
        pose = p;
        cam = pose_orbit(pose);
        full_pending = true;
      }
    }
    if (down & PKEY_0) {
      run_bench();
      moving = false;
      full_pending = false; /* keep the bench table on screen until the camera changes */
      continue;
    }

    if (keys & NAV_KEYS) {
      /* Motion is scaled by the time since the last step, so speed does not
       * depend on the frame rate. */
      uint32_t now = platform_millis();
      uint32_t dt = moving ? now - last_step : DT_FIRST_MS;
      if (dt > DT_MAX_MS) dt = DT_MAX_MS;
      last_step = now;
      float s = (float)dt * 0.001f;
      if (keys & PKEY_LEFT) cam.yaw -= YAW_RATE * s;
      if (keys & PKEY_RIGHT) cam.yaw += YAW_RATE * s;
      if (keys & PKEY_UP) cam.pitch += PITCH_RATE * s;
      if (keys & PKEY_DOWN) cam.pitch -= PITCH_RATE * s;
      if (keys & PKEY_PLUS) cam.dist *= expf(-ZOOM_RATE * s);
      if (keys & PKEY_MINUS) cam.dist *= expf(ZOOM_RATE * s);
      if (cam.yaw > 360.0f) cam.yaw -= 360.0f;
      if (cam.yaw < 0.0f) cam.yaw += 360.0f;
      cam.pitch = fminf(PITCH_LIMIT, fmaxf(-PITCH_LIMIT, cam.pitch));
      cam.dist = fminf(DIST_MAX, fmaxf(DIST_MIN, cam.dist));

      frame_ms = draw_frame(&cam, 2, NULL);
      if (readout) draw_readout(frame_ms, 2);
      moving = true;
      hint = false;
      continue;
    }

    if (moving || full_pending) {
      moving = full_pending = false;
      frame_ms = draw_frame(&cam, 1, NULL);
      if (readout) draw_readout(frame_ms, 1);
      if (hint) {
        platform_text(0, SCREEN_H - PLATFORM_TEXT_H,
                      "arrows/+-:move OK:reset 1-6 0:bench EXE:fps", YELLOW, BLACK);
      }
      continue;
    }
    platform_sleep_ms(10);
  }
}
