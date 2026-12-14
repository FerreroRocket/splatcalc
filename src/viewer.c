/* Viewer: interactive orbit, raster variants, bench and diagnostics.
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

#define BENCH_RUNS   4      /* frames per pose per variant */
#define MAX_VARIANTS 8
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

static uint32_t draw_frame(const orbit_t *o, int scale, render_stats_t *st) {
  render_camera_t cam = {o->yaw, o->pitch, o->dist, CAMERA_FOV_Y_DEG};
  uint32_t t0 = platform_millis();
  render_frame(&cam, scale, st);
  return platform_millis() - t0;
}

/* fps / ms / raster variant readout in the top-right corner. */
static void draw_readout(uint32_t frame_ms, int scale) {
  line_t l = {.len = 0};
  uint32_t ms = frame_ms ? frame_ms : 1;
  put_tenths_w(&l, (10000u + ms / 2) / ms, 1);
  put_s(&l, " fps ");
  put_u(&l, frame_ms);
  put_s(&l, scale == 2 ? " ms lo " : " ms ");
  put_s(&l, render_variant_name(render_get_variant()));
  platform_text(SCREEN_W - l.len * PLATFORM_TEXT_W, 0, l.buf, YELLOW, BLACK);
}

/* ---- bench ---------------------------------------------------------------- */

typedef struct {
  uint32_t raster_us[CAMERA_POSE_COUNT]; /* sums over BENCH_RUNS */
  uint32_t total_us;                      /* sum over poses and runs */
  uint32_t px_evaluated;                  /* sum over poses (one run each) */
} variant_row_t;

/* Microbenchmarks, then every bench variant x every pose x BENCH_RUNS.
 * The results fit one screen (17 text rows). */
static void run_bench(const uint8_t *scene, size_t size) {
  static variant_row_t rows[MAX_VARIANTS]; /* static: keeps the stack small */
  memset(rows, 0, sizeof(rows));
  platform_fill(BLACK);
  platform_text(0, 0, "bench: microbenchmarks...", YELLOW, BLACK);
  microbench_t mb;
  microbench_run(scene, size, &mb);

  const int saved = render_get_variant();
  const int nv = render_variant_count() < MAX_VARIANTS ? render_variant_count() : MAX_VARIANTS;
  uint32_t proj = 0, sort = 0, push = 0, frames = 0;
  for (int v = 0; v < nv; v++) {
        render_set_variant(v);
    for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
      orbit_t o = pose_orbit(p);
      for (int r = 0; r < BENCH_RUNS; r++) {
        render_stats_t st;
        draw_frame(&o, 1, &st);
        rows[v].raster_us[p] += st.us_raster;
        rows[v].total_us += st.us_project + st.us_sort + st.us_raster + st.us_push;
        if (r == 0) rows[v].px_evaluated += st.px_evaluated;
        proj += st.us_project;
        sort += st.us_sort;
        push += st.us_push;
        frames++;
      }
    }
  }
  render_set_variant(saved);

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

  /* One line per variant: raster ms per pose, kpx evaluated per frame,
   * ns per evaluated pixel. */
  line_reset(&l);
  put_s(&l, "rast ms  ");
  for (int p = 0; p < CAMERA_POSE_COUNT; p++) {
    char name[4];
    int i = 0;
    for (; i < 3 && CAMERA_POSES[p].name[i]; i++) name[i] = CAMERA_POSES[p].name[i];
    name[i] = '\0';
    pad_to(&l, l.len + 4 - i);
    put_s(&l, name);
  }
  put_s(&l, "  kpx ns/px");
  platform_text(0, text_row(row++), l.buf, YELLOW, BLACK);
  int best = -1;
  for (int v = 0; v < nv; v++) {
        uint32_t raster = 0;
    for (int p = 0; p < CAMERA_POSE_COUNT; p++) raster += rows[v].raster_us[p];
    const uint32_t px = rows[v].px_evaluated; /* one run per pose */
    line_reset(&l);
    put_s(&l, render_variant_name(v));
    pad_to(&l, 9);
    for (int p = 0; p < CAMERA_POSE_COUNT; p++)
      put_u_w(&l, (rows[v].raster_us[p] / BENCH_RUNS + 500) / 1000, 4);
    put_u_w(&l, (px / CAMERA_POSE_COUNT + 500) / 1000, 5);
    put_tenths_w(&l, px ? (uint32_t)((uint64_t)raster * 10000u / BENCH_RUNS / px) : 0, 6);
    platform_text(0, text_row(row++), l.buf, v == saved ? GREEN : WHITE, BLACK);
    if (best < 0 || rows[v].total_us < rows[best].total_us) best = v;
  }

  line_reset(&l);
  put_s(&l, "+ proj");
  put_ms_w(&l, frames ? proj / frames : 0, 5);
  put_s(&l, " sort");
  put_ms_w(&l, frames ? sort / frames : 0, 5);
  put_s(&l, " push");
  put_ms_w(&l, frames ? push / frames : 0, 5);
  put_s(&l, " ms/frame");
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  if (best >= 0) {
    const uint32_t frame_us = rows[best].total_us / (CAMERA_POSE_COUNT * BENCH_RUNS);
    line_reset(&l);
    put_s(&l, "best ");
    put_s(&l, render_variant_name(best));
    put_ms_w(&l, frame_us, 7);
    put_s(&l, " ms/frame");
    put_tenths_w(&l, frame_us ? (10000000u + frame_us / 2) / frame_us : 0, 6);
    put_s(&l, " fps");
    platform_text(0, text_row(row++), l.buf, GREEN, BLACK);
  }

  render_buffers_t b;
  render_buffers(&b);
  line_reset(&l);
  put_s(&l, "table ");
  put_hex(&l, (uintptr_t)b.table);
  put_s(&l, " index ");
  put_hex(&l, (uintptr_t)b.index);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "tbuf  ");
  put_hex(&l, (uintptr_t)b.tbuf);
  put_s(&l, " strip ");
  put_hex(&l, (uintptr_t)b.strip);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
  line_reset(&l);
  put_s(&l, "code  ");
  put_hex(&l, (uintptr_t)&run_bench);
  put_s(&l, " stack ");
  put_hex(&l, (uintptr_t)&l);
  platform_text(0, text_row(row++), l.buf, WHITE, BLACK);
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
    if (down & PKEY_VAR) {
      render_set_variant((render_get_variant() + 1) % render_variant_count());
      readout = true;
      full_pending = true;
    }
    if (down & PKEY_0) {
      run_bench(scene, size);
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
                      "arrows+-:move OK:reset 0:bench Var:raster", YELLOW, BLACK);
      }
      continue;
    }
    platform_sleep_ms(10);
  }
}
