/* Gaussian splat renderer. tools/splatlib.py (project_device, raster_device)
 * is the specification: keep the two in step, including rounding. */
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "budget.h"
#include "exp_lut.h"
#include "platform.h"
#include "scene_format.h"
#include "strip.h"

#define NEAR_Z     0.2f
#define DILATE     0.3f
#define R_MAX      255
#define LUT_SCALE  ((float)(EXP_LUT_SIZE / 9.0))  /* LUT covers d in [0, 9) */
#define A_MAX      252                             /* 0.99 * 255 */
#define T_STOP     5                               /* t8 <= 5 means T < 0.02 */
#define DEG2RAD    0.017453292519943295f

/* One visible splat, in render-resolution screen space. 16 bytes. */
typedef struct {
  int16_t x16, y16;     /* centre, 12.4 fixed-point pixels */
  uint16_t conic[3];    /* inverse 2D covariance (a, b, c) as bfloat16 */
  uint16_t key;         /* view depth, 0 = zmin .. 65535 = zmax */
  uint16_t rgb565;
  uint8_t opacity;      /* 0..255 */
  uint8_t radius;       /* 3 sigma in pixels, at most R_MAX */
} vis_t;

static_assert(sizeof(vis_t) == RENDER_ENTRY_BYTES, "vis_t must be 16 bytes");

static vis_t table[RENDER_TABLE_MAX];
/* Radix ping-pong index arrays. After sorting, idx_a[n] is the n-th entry front to back. */
static uint16_t idx_a[RENDER_TABLE_MAX], idx_b[RENDER_TABLE_MAX];
static uint8_t tbuf[SCREEN_W * STRIP_H];
static_assert(sizeof(table) == BUDGET_SPLAT_TABLE, "table must match budget.h");
static_assert(sizeof(idx_a) + sizeof(idx_b) == BUDGET_SORT_INDEX, "index arrays must match budget.h");
static_assert(sizeof(tbuf) == BUDGET_TRANSMIT, "tbuf must match budget.h");

static const uint8_t *scene;   /* scene.bin in flash, any alignment */
static splt_header_t hdr;      /* RAM copy of its 36-byte header */
static uint32_t table_len;

/* Render resolution for the current frame. */
static int rw = SCREEN_W, rh = SCREEN_H;

/* Raster diagnostics for the current frame. */
static uint32_t d_overlaps, d_px_bbox, d_px_saturated, d_contribs, d_px_terminated;

/* ---- helpers ------------------------------------------------------------ */

static uint16_t bf16_encode(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return (uint16_t)((b + 0x7FFFu + ((b >> 16) & 1u)) >> 16); /* nearest, ties to even */
}

static float bf16_decode(uint16_t h) {
  uint32_t b = (uint32_t)h << 16;
  float f;
  memcpy(&f, &b, 4);
  return f;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

render_scene_status_t render_set_scene(const uint8_t *data, size_t size, size_t *expected_size) {
  splt_header_t h;
  if (expected_size) *expected_size = 0;
  scene = NULL;
  if (!data || size == 0) return RENDER_SCENE_MISSING;
  if (size < SPLT_HEADER_BYTES) return RENDER_SCENE_TOO_SMALL;
  splt_read_header(data, &h);
  if (memcmp(h.magic, SPLT_MAGIC, 4) != 0) return RENDER_SCENE_BAD_MAGIC;
  if (h.version != SPLT_VERSION) return RENDER_SCENE_BAD_VERSION;
  if (h.count == 0) return RENDER_SCENE_EMPTY;
  if (expected_size) *expected_size = splt_file_size(h.count);
  if (splt_file_size(h.count) != size) return RENDER_SCENE_BAD_SIZE;
  hdr = h;
  scene = data;
  return RENDER_SCENE_OK;
}

const char *render_scene_status_text(render_scene_status_t status) {
  switch (status) {
    case RENDER_SCENE_OK: return "ok";
    case RENDER_SCENE_MISSING: return "no scene data";
    case RENDER_SCENE_TOO_SMALL: return "scene data shorter than header";
    case RENDER_SCENE_BAD_MAGIC: return "bad magic (not a SPLT file)";
    case RENDER_SCENE_BAD_VERSION: return "unsupported scene version (need 2)";
    case RENDER_SCENE_EMPTY: return "scene has no splats";
    case RENDER_SCENE_BAD_SIZE: return "scene size does not match header";
  }
  return "unknown error";
}

void render_buffers(render_buffers_t *out) {
  out->table = table;
  out->index = idx_a;
  out->tbuf = tbuf;
  out->strip = strip_buffer();
}

/* ---- camera ------------------------------------------------------------- */

typedef struct {
  float W[3][3];        /* world to camera rows: right, down, forward */
  float campos[3];
  float fx, fy;
  float zmin, zmax;
} cam_t;

static void make_camera(const render_camera_t *rc, cam_t *c) {
  float center[3], diag2 = 0;
  for (int i = 0; i < 3; i++) {
    center[i] = 0.5f * (hdr.bbox_min[i] + hdr.bbox_max[i]);
    float e = hdr.bbox_max[i] - hdr.bbox_min[i];
    diag2 += e * e;
  }
  float radius = 0.5f * sqrtf(diag2);
  float yaw = rc->yaw_deg * DEG2RAD, pitch = rc->pitch_deg * DEG2RAD;
  float off[3] = {cosf(pitch) * sinf(yaw), sinf(pitch), cosf(pitch) * cosf(yaw)};
  float dist = rc->distance * radius;
  float fwd[3] = {-off[0], -off[1], -off[2]};
  float right[3] = {-fwd[2], 0.0f, fwd[0]};           /* fwd x (0,1,0) */
  float rn = sqrtf(right[0] * right[0] + right[2] * right[2]);
  if (rn < 1e-6f) { right[0] = 1.0f; right[2] = 0.0f; rn = 1.0f; }
  right[0] /= rn;
  right[2] /= rn;
  float up[3] = {right[1] * fwd[2] - right[2] * fwd[1],   /* right x fwd */
                 right[2] * fwd[0] - right[0] * fwd[2],
                 right[0] * fwd[1] - right[1] * fwd[0]};
  for (int i = 0; i < 3; i++) {
    c->W[0][i] = right[i];
    c->W[1][i] = -up[i];
    c->W[2][i] = fwd[i];
    c->campos[i] = center[i] + dist * off[i];
  }
  c->fx = c->fy = 0.5f * (float)rh / tanf(0.5f * rc->fov_y_deg * DEG2RAD);
  c->zmin = dist - radius;
  c->zmax = dist + radius;
}

/* ---- projection ---------------------------------------------------------- */

/* Walks the splats in file order and fills the visible table. Returns the
 * sum of the visible splats' screen-clipped bbox areas. */
static uint32_t project(const cam_t *c, uint32_t *dropped) {
  float center[3], hq[3];
  for (int i = 0; i < 3; i++) {
    center[i] = 0.5f * (hdr.bbox_min[i] + hdr.bbox_max[i]);
    hq[i] = 0.5f * (hdr.bbox_max[i] - hdr.bbox_min[i]) / (float)SPLT_Q;
  }
  const float cs = hdr.cov_scale;
  const float zscale = 65535.0f / (c->zmax - c->zmin);
  const unsigned lut0 = EXP_LUT[0];
  const float fw = (float)rw, fh = (float)rh;
  uint32_t area = 0;

  table_len = 0;
  *dropped = 0;
  for (unsigned n = 0; n < hdr.count; n++) {
    splt_splat_t s;
    splt_read_splat(scene, n, &s);
    if ((s.opacity * lut0 + 127u) / 255u == 0) continue;

    float d[3], t[3];
    for (int i = 0; i < 3; i++) d[i] = center[i] + (float)s.pos[i] * hq[i] - c->campos[i];
    for (int r = 0; r < 3; r++) t[r] = c->W[r][0] * d[0] + c->W[r][1] * d[1] + c->W[r][2] * d[2];
    if (t[2] <= NEAR_Z) continue;

    /* M = J W (2x3), then S2 = M Sigma M^T. */
    float iz = 1.0f / t[2];
    float jx = c->fx * iz, jxz = -c->fx * t[0] * iz * iz;
    float jy = c->fy * iz, jyz = -c->fy * t[1] * iz * iz;
    float m0[3], m1[3];
    for (int i = 0; i < 3; i++) {
      m0[i] = jx * c->W[0][i] + jxz * c->W[2][i];
      m1[i] = jy * c->W[1][i] + jyz * c->W[2][i];
    }
    float sxx = s.cov[0] * cs, sxy = s.cov[1] * cs, sxz = s.cov[2] * cs;
    float syy = s.cov[3] * cs, syz = s.cov[4] * cs, szz = s.cov[5] * cs;
    float v0[3] = {sxx * m0[0] + sxy * m0[1] + sxz * m0[2],   /* Sigma m0 */
                   sxy * m0[0] + syy * m0[1] + syz * m0[2],
                   sxz * m0[0] + syz * m0[1] + szz * m0[2]};
    float v1[3] = {sxx * m1[0] + sxy * m1[1] + sxz * m1[2],   /* Sigma m1 */
                   sxy * m1[0] + syy * m1[1] + syz * m1[2],
                   sxz * m1[0] + syz * m1[1] + szz * m1[2]};
    float a = m0[0] * v0[0] + m0[1] * v0[1] + m0[2] * v0[2] + DILATE;
    float b = m0[0] * v1[0] + m0[1] * v1[1] + m0[2] * v1[2];
    float cc = m1[0] * v1[0] + m1[1] * v1[1] + m1[2] * v1[2] + DILATE;
    float det = a * cc - b * b;
    if (det <= 0.0f) continue;

    float mid = 0.5f * (a + cc);
    float lam = mid + sqrtf(fmaxf(0.1f, mid * mid - det));
    float r = fminf(ceilf(3.0f * sqrtf(lam)), (float)R_MAX);
    float u = c->fx * t[0] * iz + 0.5f * fw;
    float v = c->fy * t[1] * iz + 0.5f * fh;
    if (u + r < -1.0f || u - r > fw + 1.0f || v + r < -1.0f || v - r > fh + 1.0f) continue;

    int x16 = (int)floorf(u * 16.0f + 0.5f), y16 = (int)floorf(v * 16.0f + 0.5f);
    float uq = x16 * (1.0f / 16.0f), vq = y16 * (1.0f / 16.0f);
    int bx = imin(rw, (int)ceilf(uq + r) + 1) - imax(0, (int)floorf(uq - r));
    int by = imin(rh, (int)ceilf(vq + r) + 1) - imax(0, (int)floorf(vq - r));
    if (bx <= 0 || by <= 0) continue;

    if (table_len == RENDER_TABLE_MAX) {
      (*dropped)++;
      continue;
    }
    area += (uint32_t)(bx * by);
    float kf = floorf((t[2] - c->zmin) * zscale + 0.5f);
    vis_t *e = &table[table_len++];
    e->x16 = (int16_t)x16;
    e->y16 = (int16_t)y16;
    e->conic[0] = bf16_encode(cc / det);
    e->conic[1] = bf16_encode(-b / det);
    e->conic[2] = bf16_encode(a / det);
    e->key = (uint16_t)(kf < 0.0f ? 0.0f : kf > 65535.0f ? 65535.0f : kf);
    e->rgb565 = s.rgb565;
    e->opacity = s.opacity;
    e->radius = (uint8_t)r;
  }
  return area;
}

/* Stable LSD radix sort of the keys, 2 x 8 bits, into idx_a. Equal keys stay
 * in table (= file) order. */
static void sort_table(void) {
  uint16_t count[256];
  const uint32_t n = table_len;
  /* Pass 1: low byte, from the identity order into idx_b. */
  memset(count, 0, sizeof(count));
  for (uint32_t i = 0; i < n; i++) count[table[i].key & 0xFFu]++;
  for (uint32_t b = 0, sum = 0; b < 256; b++) { uint16_t c = count[b]; count[b] = (uint16_t)sum; sum += c; }
  for (uint32_t i = 0; i < n; i++) idx_b[count[table[i].key & 0xFFu]++] = (uint16_t)i;
  /* Pass 2: high byte, idx_b into idx_a. */
  memset(count, 0, sizeof(count));
  for (uint32_t i = 0; i < n; i++) count[table[i].key >> 8]++;
  for (uint32_t b = 0, sum = 0; b < 256; b++) { uint16_t c = count[b]; count[b] = (uint16_t)sum; sum += c; }
  for (uint32_t j = 0; j < n; j++) {
    uint16_t i = idx_b[j];
    idx_a[count[table[i].key >> 8]++] = i;
  }
}

/* ---- raster -------------------------------------------------------------- */

/* Moves one channel of the running-average colour toward the splat colour
 * by weight w / den, rounding half away from zero. */
static int blend_channel(int cur, int target, int w, int den, int max) {
  int num = (target - cur) * w;
  int step = (abs(num) + den / 2) / den;
  cur += num < 0 ? -step : step;
  return cur < 0 ? 0 : cur > max ? max : cur;
}

/* Draws render rows [y0, y0 + h) into px, with row stride rw. */
static void draw_strip(uint16_t *px, int y0, int h, void *ctx) {
  (void)ctx;
  const int npx = rw * h;
  memset(px, 0, sizeof(uint16_t) * (size_t)npx);
  memset(tbuf, 255, (size_t)npx);
  const int y1 = y0 + h;

  for (uint32_t n = 0; n < table_len; n++) {
    const vis_t *e = &table[idx_a[n]];
    const float uq = e->x16 * (1.0f / 16.0f), vq = e->y16 * (1.0f / 16.0f);
    const int r = e->radius;
    int ry0 = imax(imax(0, (int)floorf(vq - r)), y0);
    int ry1 = imin(imin(rh, (int)ceilf(vq + r) + 1), y1);
    if (ry0 >= ry1) continue;
    int rx0 = imax(0, (int)floorf(uq - r));
    int rx1 = imin(rw, (int)ceilf(uq + r) + 1);
    d_overlaps++;
    d_px_bbox += (uint32_t)((rx1 - rx0) * (ry1 - ry0));

    const float ca = bf16_decode(e->conic[0]);
    const float cb = bf16_decode(e->conic[1]);
    const float cc = bf16_decode(e->conic[2]);
    const unsigned op = e->opacity;
    const int sr = e->rgb565 >> 11, sg = (e->rgb565 >> 5) & 63, sb = e->rgb565 & 31;
    uint32_t saturated = 0, contribs = 0;

    for (int py = ry0; py < ry1; py++) {
      const float dy = (float)py + 0.5f - vq;
      uint16_t *row = px + (py - y0) * rw;
      uint8_t *trow = tbuf + (py - y0) * rw;
      for (int x = rx0; x < rx1; x++) {
        unsigned t8 = trow[x];
        if (t8 <= T_STOP) { saturated++; continue; }
        const float dx = (float)x + 0.5f - uq;
        float d = ca * dx * dx + 2.0f * cb * dx * dy + cc * dy * dy;
        if (d < 0.0f) d = 0.0f;
        const float fi = d * LUT_SCALE;
        if (!(fi < (float)EXP_LUT_SIZE)) continue;
        unsigned a8 = (op * EXP_LUT[(int)fi] + 127u) / 255u;
        if (a8 > A_MAX) a8 = A_MAX;
        if (a8 == 0) continue;

        contribs++;
        const int w = (int)(a8 * t8);
        const unsigned tn = (t8 * (255u - a8) + 127u) / 255u;
        const int den = 255 * imax(255 - (int)tn, 1);
        const uint16_t p = row[x];
        const int r5 = blend_channel(p >> 11, sr, w, den, 31);
        const int g6 = blend_channel((p >> 5) & 63, sg, w, den, 63);
        const int b5 = blend_channel(p & 31, sb, w, den, 31);
        row[x] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
        trow[x] = (uint8_t)tn;
      }
    }
    d_px_saturated += saturated;
    d_contribs += contribs;
  }

  /* Finalise: the strip holds the average colour; scale it by coverage. */
  for (int i = 0; i < npx; i++) {
    const unsigned t8 = tbuf[i];
    if (t8 <= T_STOP) d_px_terminated++;
    const unsigned o = 255u - t8, p = px[i];
    const unsigned r5 = ((p >> 11) * o + 127u) / 255u;
    const unsigned g6 = (((p >> 5) & 63u) * o + 127u) / 255u;
    const unsigned b5 = ((p & 31u) * o + 127u) / 255u;
    px[i] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
  }
}

/* ---- frame --------------------------------------------------------------- */

static uint32_t ticks_to_us(uint32_t ticks) {
  return (uint32_t)((uint64_t)ticks * 1000u / platform_ticks_per_ms());
}

void render_frame(const render_camera_t *rc, int scale, render_stats_t *stats) {
  render_stats_t st = {0};
  if (!scene) return;
  if (scale != 2) scale = 1;
  rw = SCREEN_W / scale;
  rh = SCREEN_H / scale;
  d_overlaps = d_px_bbox = d_px_saturated = d_contribs = d_px_terminated = 0;

  uint32_t t0 = platform_ticks();
  cam_t c;
  make_camera(rc, &c);
  st.bbox_area = project(&c, &st.dropped);
  st.visible = table_len;
  uint32_t t1 = platform_ticks();
  sort_table();
  uint32_t t2 = platform_ticks();
  uint32_t push = strip_render_frame(draw_strip, NULL, scale);
  uint32_t t3 = platform_ticks();

  st.us_project = ticks_to_us(t1 - t0);
  st.us_sort = ticks_to_us(t2 - t1);
  st.us_raster = ticks_to_us(t3 - t2 - push);
  st.us_push = ticks_to_us(push);
  st.overlaps = d_overlaps;
  st.px_bbox = d_px_bbox;
  st.px_saturated = d_px_saturated;
  st.contribs = d_contribs;
  st.px_terminated = d_px_terminated;
  if (stats) *stats = st;
}
