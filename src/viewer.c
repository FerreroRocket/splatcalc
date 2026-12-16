/* Viewer: interactive orbit, bench, microbenchmarks and diagnostics.
 * Platform-agnostic. Status text and screens go through platform_text() /
 * platform_fill(), and only after a frame is complete (CLAUDE.md rule 3). */
#include "viewer.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "cameras.h"
#include "microbench.h"
#include "platform.h"
#include "render.h"

#define BENCH_RUNS   4      /* frames per pose */
#define BENCH_POSES  6      /* fitted orbit, yaw steps of 360 / BENCH_POSES */
#define HOME_YAW     30.0f  /* default camera: this yaw and pitch, distance fitted */
#define HOME_PITCH   20.0f
#ifndef SPLATCALC_BG
#define SPLATCALC_BG 0x000000 /* background, 0xRRGGBB: make BG=808080 */
#endif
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
#define GREEN  0x07E0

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

/* The default view: the whole scene bbox fills the frame (any scene). */
static orbit_t home_orbit(void) {
  orbit_t o = {HOME_YAW, HOME_PITCH, render_fit_distance(HOME_YAW, HOME_PITCH, CAMERA_FOV_Y_DEG)};
  return o;
}

static uint32_t draw_frame(const orbit_t *o, int scale, render_stats_t *st) {
  render_camera_t cam = {o->yaw, o->pitch, o->dist, CAMERA_FOV_Y_DEG};
  uint32_t t0 = platform_millis();
  render_frame(&cam, scale, st);
  return platform_millis() - t0;
}

/* fps / ms / splats readout in the top-right corner: visible this frame
 * out of the scene's total. */
static void draw_readout(uint32_t frame_ms, int scale, const render_stats_t *st) {
  line_t l = {.len = 0};
  uint32_t ms = frame_ms ? frame_ms : 1;
  put_tenths_w(&l, (10000u + ms / 2) / ms, 1);
  put_s(&l, " fps ");
  put_u(&l, frame_ms);
  put_s(&l, scale == 2 ? " ms lo " : " ms ");
  put_u(&l, st->visible);
  put_s(&l, "/");
  put_u(&l, render_scene_count());
  if (st->dropped) put_s(&l, "!"); /* the visible table overflowed */
  platform_text(SCREEN_W - l.len * PLATFORM_TEXT_W, 0, l.buf, YELLOW, BLACK);
}

/* ---- bench ---------------------------------------------------------------- */

/* BENCH_POSES fitted orbit poses x BENCH_RUNS frames at full resolution. The
 * poses come from the scene's own bbox, so the bench works on any scene.
 * One line per pose, then the means. */
static void run_bench(void) {
  platform_fill(BLACK);
  platform_text(0, 0, "bench: rendering...", YELLOW, BLACK);
  render_stats_t sum = {0};
  struct { orbit_t o; uint32_t visible, dropped, raster_us, px; } rows[BENCH_POSES];
  for (int p = 0; p < BENCH_POSES; p++) {
    const float yaw = HOME_YAW + (360.0f / BENCH_POSES) * (float)p;
    rows[p].o = (orbit_t){yaw, HOME_PITCH, render_fit_distance(yaw, HOME_PITCH, CAMERA_FOV_Y_DEG)};
    rows[p].raster_us = 0;
    for (int r = 0; r < BENCH_RUNS; r++) {
      render_stats_t st;
      draw_frame(&rows[p].o, 1, &st);
      rows[p].visible = st.visible;
      rows[p].dropped = st.dropped;
      rows[p].px = st.px_evaluated;
      rows[p].raster_us += st.us_raster;
      sum.us_project += st.us_project;
      sum.us_sort += st.us_sort;
      sum.us_raster += st.us_raster;
      sum.us_push += st.us_push;
    }
  }
  const uint32_t frames = BENCH_POSES * BENCH_RUNS;

  platform_fill(BLACK);
  int row = 0;
  line_t l = {.len = 0};
  put_s(&l, "scene ");
  put_u(&l, render_scene_count());
  put_s(&l, " splats, ");
  put_u(&l, BENCH_POSES);
  put_s(&l, " fitted poses x ");
  put_u(&l, BENCH_RUNS);
  platform_text(0, text_row(row++), l.buf, YELLOW, BLACK);
  line_reset(&l);
  put_s(&l, " yaw  dist  visible drop  rast ms  kpx ns/px");
  platform_text(0, text_row(row++), l.buf, YELLOW, BLACK);
  for (int p = 0; p < BENCH_POSES; p++) {
    line_reset(&l);
    put_u_w(&l, (uint32_t)(rows[p].o.yaw + 0.5f), 4);
    put_tenths_w(&l, (uint32_t)(rows[p].o.dist * 10.0f + 0.5f), 6);
    put_u_w(&l, rows[p].visible, 9);
    put_u_w(&l, rows[p].dropped, 5);
    put_ms_w(&l, rows[p].raster_us / BENCH_RUNS, 9);
    put_u_w(&l, (rows[p].px + 500) / 1000, 5);
    put_tenths_w(&l, rows[p].px ? (uint32_t)((uint64_t)rows[p].raster_us * 10000u / BENCH_RUNS /
                                             rows[p].px) : 0, 6);
    platform_text(0, text_row(row++), l.buf, rows[p].dropped ? RED : WHITE, BLACK);
  }
  line_reset(&l);
  put_s(&l, "ms/frame proj");
  put_ms_w(&l, sum.us_project / frames, 5);
  put_s(&l, " sort");
  put_ms_w(&l, sum.us_sort / frames, 5);
  put_s(&l, " rast");
  put_ms_w(&l, sum.us_raster / frames, 6);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  const uint32_t frame_us = (sum.us_project + sum.us_sort + sum.us_raster + sum.us_push) / frames;
  line_reset(&l);
  put_s(&l, "push");
  put_ms_w(&l, sum.us_push / frames, 5);
  put_s(&l, " total");
  put_ms_w(&l, frame_us, 6);
  put_s(&l, " ms =");
  put_tenths_w(&l, frame_us ? (10000000u + frame_us / 2) / frame_us : 0, 6);
  put_s(&l, " fps");
  platform_text(0, text_row(row++), l.buf, GREEN, BLACK);
  platform_text(0, SCREEN_H - PLATFORM_TEXT_H, "any key: back to the view", YELLOW, BLACK);
}

/* Microbenchmarks (Toolbox): ns per iteration, then the buffer addresses. */
static void run_microbench(const uint8_t *scene, size_t size) {
  platform_fill(BLACK);
  platform_text(0, 0, "microbenchmarks...", YELLOW, BLACK);
  microbench_t mb;
  microbench_run(scene, size, &mb);

  platform_fill(BLACK);
  int row = 0;
  line_t l = {.len = 0};
  put_s(&l, "ns alu");
  put_tenths_w(&l, mb.alu, 5);
  put_s(&l, " rmw16");
  put_tenths_w(&l, mb.strip16, 5);
  put_s(&l, " rmw32");
  put_tenths_w(&l, mb.strip32, 5);
  put_s(&l, " stk");
  put_tenths_w(&l, mb.stack, 5);
  platform_text(0, text_row(row++), l.buf, YELLOW, BLACK);
  line_reset(&l);
  put_s(&l, "flash");
  put_tenths_w(&l, mb.flash, 5);
  put_s(&l, " lutR");
  put_tenths_w(&l, mb.lut_ram, 5);
  put_s(&l, " lutF");
  put_tenths_w(&l, mb.lut_flash, 5);
  put_s(&l, " udiv");
  put_tenths_w(&l, mb.udiv, 5);
  platform_text(0, text_row(row++), l.buf, YELLOW, BLACK);
  line_reset(&l);
  put_s(&l, "raster ns: px");
  put_tenths_w(&l, mb.rast_px, 5);
  put_s(&l, " row");
  put_tenths_w(&l, mb.rast_row, 6);
  put_s(&l, " skip");
  put_tenths_w(&l, mb.rast_skip, 5);
  platform_text(0, text_row(row++), l.buf, GREEN, BLACK);
  line_reset(&l);
  put_s(&l, "cycles @550: px");
  put_tenths_w(&l, (mb.rast_px * 55u + 50u) / 100u, 5);
  put_s(&l, " row");
  put_tenths_w(&l, (mb.rast_row * 55u + 50u) / 100u, 6);
  put_s(&l, " (");
  put_tenths_w(&l, mb.rast_row_px, 3);
  put_s(&l, " px/row)");
  platform_text(0, text_row(row++), l.buf, GREEN, BLACK);

  render_buffers_t b;
  render_buffers(&b);
  line_reset(&l);
  put_s(&l, "table ");
  put_hex(&l, (uintptr_t)b.table);
  put_s(&l, " index ");
  put_hex(&l, (uintptr_t)b.index);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "strip ");
  put_hex(&l, (uintptr_t)b.strip);
  put_s(&l, " code  ");
  put_hex(&l, (uintptr_t)&run_microbench);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "stack ");
  put_hex(&l, (uintptr_t)&l);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  platform_text(0, SCREEN_H - PLATFORM_TEXT_H, "any key: back to the view", YELLOW, BLACK);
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
  render_set_background(SPLATCALC_BG);
  if (status != RENDER_SCENE_OK) {
    error_screen(status, size, expected);
    return;
  }

  const orbit_t home = home_orbit();
  orbit_t cam = home;
  bool readout = true, moving = false, full_pending = true, on_report = false;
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
    if (on_report) {
      /* A bench or microbench screen stays up until any key is pressed. */
      if (down) {
        on_report = false;
        full_pending = true;
      }
      platform_sleep_ms(10);
      continue;
    }
    if (down & PKEY_OK) {
      cam = home;
      full_pending = true;
    }
    for (int p = 0; p < CAMERA_POSE_COUNT && p < 9; p++) {
      if (down & (PKEY_0 << (p + 1))) {
        cam = pose_orbit(p);
        full_pending = true;
      }
    }
    if (down & (PKEY_0 | PKEY_TOOLBOX)) {
      if (down & PKEY_0) run_bench(); else run_microbench(scene, size);
      moving = false;
      on_report = true;
      prev = platform_keys(); /* keys held while it ran do not dismiss it */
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

      render_stats_t st;
      frame_ms = draw_frame(&cam, 2, &st);
      if (readout) draw_readout(frame_ms, 2, &st);
      moving = true;
      hint = false;
      continue;
    }

    if (moving || full_pending) {
      moving = full_pending = false;
      render_stats_t st;
      frame_ms = draw_frame(&cam, 1, &st);
      if (readout) draw_readout(frame_ms, 1, &st);
      if (hint) {
        platform_text(0, SCREEN_H - PLATFORM_TEXT_H,
                      "arrows+-:move OK:home 1-6:poses 0:bench", YELLOW, BLACK);
      }
      continue;
    }
    platform_sleep_ms(10);
  }
}
