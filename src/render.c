/* Gaussian splat renderer. tools/splatlib.py (project_device, raster_device)
 * is the specification: keep the two in step, including rounding. The
 * raster itself is in raster.c (packed-a). */
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "budget.h"
#include "exp_lut.h"
#include "platform.h"
#include "render_internal.h"
#include "scene_format.h"
#include "strip.h"

#define DEG2RAD    0.017453292519943295f

static_assert(sizeof(vis_t) == RENDER_ENTRY_BYTES, "vis_t must be 16 bytes");

vis_t render_table[RENDER_TABLE_MAX];
/* Radix ping-pong index arrays. After sorting, render_order[n] is the n-th entry front to back. */
uint16_t render_order[RENDER_TABLE_MAX];
static uint16_t idx_tmp[RENDER_TABLE_MAX];
uint16_t render_exp_cut[256];
static_assert(sizeof(render_table) == BUDGET_SPLAT_TABLE, "table must match budget.h");
static_assert(sizeof(render_order) + sizeof(idx_tmp) == BUDGET_SORT_INDEX,
              "index arrays must match budget.h");
#ifdef SPLATCALC_REFERENCE
/* Desktop reference raster: RGB565 pixels, then u8 T, inside the strip buffer. */
static_assert(SCREEN_W * STRIP_H * 3 <= STRIP_BUF_BYTES, "raster_base needs 3 bytes per px");
static bool use_reference;
void render_use_reference(bool on) { use_reference = on; }
#endif

uint32_t render_table_len;
int render_w = SCREEN_W, render_h = SCREEN_H;
raster_diag_t render_diag;

static const uint8_t *scene;   /* scene.bin in flash, any alignment */
static splt_header_t hdr;      /* RAM copy of its 36-byte header */

/* ---- helpers ------------------------------------------------------------ */

static uint16_t bf16_encode(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return (uint16_t)((b + 0x7FFFu + ((b >> 16) & 1u)) >> 16); /* nearest, ties to even */
}

render_scene_status_t render_set_scene(const uint8_t *data, size_t size, size_t *expected_size) {
  splt_header_t h;
  if (expected_size) *expected_size = 0;
  scene = NULL;
  memcpy(render_exp_cut, EXP_CUT, sizeof(render_exp_cut)); /* flash -> RAM, once */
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
  out->table = render_table;
  out->index = render_order;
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
  c->fx = c->fy = 0.5f * (float)render_h / tanf(0.5f * rc->fov_y_deg * DEG2RAD);
  c->zmin = dist - radius;
  c->zmax = dist + radius;
}

/* Smallest orbit distance at which all 8 bbox corners are in front of the
 * camera and inside FIT_MARGIN of the full-resolution frame. Bisection, the
 * same loop as tools/splatlib.py fit_distance(). */
#define FIT_MARGIN 0.92f
#define FIT_MIN    0.5f
#define FIT_MAX    8.0f

static bool corners_fit(float yaw, float pitch, float dist, float fov) {
  const render_camera_t rc = {yaw, pitch, dist, fov};
  cam_t c;
  make_camera(&rc, &c);
  const float hw = FIT_MARGIN * 0.5f * (float)SCREEN_W, hh = FIT_MARGIN * 0.5f * (float)SCREEN_H;
  for (int k = 0; k < 8; k++) {
    float d[3], t[3];
    for (int i = 0; i < 3; i++)
      d[i] = ((k >> i) & 1 ? hdr.bbox_max[i] : hdr.bbox_min[i]) - c.campos[i];
    for (int r = 0; r < 3; r++) t[r] = c.W[r][0] * d[0] + c.W[r][1] * d[1] + c.W[r][2] * d[2];
    if (t[2] <= 1e-6f) return false;
    if (fabsf(c.fx * t[0] / t[2]) > hw || fabsf(c.fy * t[1] / t[2]) > hh) return false;
  }
  return true;
}

float render_fit_distance(float yaw_deg, float pitch_deg, float fov_y_deg) {
  if (!scene) return 2.0f;
  const int saved_h = render_h;
  render_h = SCREEN_H; /* fit the full-resolution frame */
  float lo = FIT_MIN, hi = FIT_MAX;
  if (corners_fit(yaw_deg, pitch_deg, lo, fov_y_deg)) {
    hi = lo;
  } else if (corners_fit(yaw_deg, pitch_deg, hi, fov_y_deg)) {
    for (int i = 0; i < 24; i++) {
      const float mid = 0.5f * (lo + hi);
      if (corners_fit(yaw_deg, pitch_deg, mid, fov_y_deg)) hi = mid; else lo = mid;
    }
  }
  render_h = saved_h;
  return hi;
}

uint32_t render_scene_count(void) { return scene ? hdr.count : 0; }

/* Background seen through the splats' remaining transmittance (0xRRGGBB). */
static unsigned bg_r, bg_g, bg_b;
void render_set_background(uint32_t rgb) {
  bg_r = (rgb >> 16) & 255u;
  bg_g = (rgb >> 8) & 255u;
  bg_b = rgb & 255u;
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
  const float fw = (float)render_w, fh = (float)render_h;
  uint32_t area = 0;

  render_table_len = 0;
  *dropped = 0;
  for (unsigned n = 0; n < hdr.count; n++) {
    splt_splat_t s;
    splt_read_splat(scene, n, &s);
    const unsigned icut = render_exp_cut[s.opacity];
    if (icut == 0) continue;  /* alpha rounds to 0 even at the centre */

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
    float r;
    if (icut < EXP_LUT_SIZE) {
      /* Alpha rounds to 0 for LUT index >= icut, i.e. d >= icut * 9 / 256. */
      r = fminf(ceilf(sqrtf((float)icut * (9.0f / EXP_LUT_SIZE) * lam)), (float)R_MAX);
    } else {
      r = fminf(ceilf(3.0f * sqrtf(lam)), (float)R_MAX);
    }
    float u = c->fx * t[0] * iz + 0.5f * fw;
    float v = c->fy * t[1] * iz + 0.5f * fh;
    if (u + r < -1.0f || u - r > fw + 1.0f || v + r < -1.0f || v - r > fh + 1.0f) continue;

    int x16 = (int)floorf(u * 16.0f + 0.5f), y16 = (int)floorf(v * 16.0f + 0.5f);
    float uq = x16 * (1.0f / 16.0f), vq = y16 * (1.0f / 16.0f);
    int bx = imin(render_w, (int)ceilf(uq + r) + 1) - imax(0, (int)floorf(uq - r));
    int by = imin(render_h, (int)ceilf(vq + r) + 1) - imax(0, (int)floorf(vq - r));
    if (bx <= 0 || by <= 0) continue;

    if (render_table_len == RENDER_TABLE_MAX) {
      (*dropped)++;
      continue;
    }
    area += (uint32_t)(bx * by);
    float kf = floorf((t[2] - c->zmin) * zscale + 0.5f);
    vis_t *e = &render_table[render_table_len++];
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

/* Stable LSD radix sort of the keys, 2 x 8 bits, into render_order. Equal
 * keys stay in table (= file) order. */
static void sort_table(void) {
  uint16_t count[256];
  const uint32_t n = render_table_len;
  const vis_t *t = render_table;
  /* Pass 1: low byte, from the identity order into idx_tmp. */
  memset(count, 0, sizeof(count));
  for (uint32_t i = 0; i < n; i++) count[t[i].key & 0xFFu]++;
  for (uint32_t b = 0, sum = 0; b < 256; b++) { uint16_t c = count[b]; count[b] = (uint16_t)sum; sum += c; }
  for (uint32_t i = 0; i < n; i++) idx_tmp[count[t[i].key & 0xFFu]++] = (uint16_t)i;
  /* Pass 2: high byte, idx_tmp into render_order. */
  memset(count, 0, sizeof(count));
  for (uint32_t i = 0; i < n; i++) count[t[i].key >> 8]++;
  for (uint32_t b = 0, sum = 0; b < 256; b++) { uint16_t c = count[b]; count[b] = (uint16_t)sum; sum += c; }
  for (uint32_t j = 0; j < n; j++) {
    uint16_t i = idx_tmp[j];
    render_order[count[t[i].key >> 8]++] = i;
  }
}

/* ---- strip --------------------------------------------------------------- */

static inline unsigned to5(unsigned c8) { return div255(c8 * 31u + 127u); }
static inline unsigned to6(unsigned c8) { return div255(c8 * 63u + 127u); }

/* Clears the strip, runs the raster, then finalises into RGB565 at the start
 * of the buffer. */
static void draw_strip(void *buf, int y0, int h, void *ctx) {
  (void)ctx;
  const int npx = render_w * h;
  uint32_t terminated = 0;
#ifdef SPLATCALC_REFERENCE
  if (use_reference) {
    /* RGB565 running average, scaled by coverage here. */
    uint16_t *px = buf;
    uint8_t *tbuf = (uint8_t *)buf + SCREEN_W * STRIP_H * 2;
    memset(px, 0, sizeof(uint16_t) * (size_t)npx);
    memset(tbuf, 255, (size_t)npx);
    raster_base(px, tbuf, y0, h);
    for (int i = 0; i < npx; i++) {
      const unsigned t8 = tbuf[i];
      terminated += t8 <= T_STOP;
      const unsigned o = 255u - t8, p = px[i];
      const unsigned r5 = div255((p >> 11) * o + 127u);
      const unsigned g6 = div255(((p >> 5) & 63u) * o + 127u);
      const unsigned b5 = div255((p & 31u) * o + 127u);
      px[i] = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
    }
    render_diag.px_terminated += terminated;
    return;
  }
#endif
  uint32_t *pk = buf;
  for (int i = 0; i < npx; i++) pk[i] = 0xFF000000u; /* T = 255, colour 0 */
  raster_packed(pk, y0, h);
  /* u32 -> RGB565 in place, forwards: out[i] (bytes 2i, 2i+1) never
   * overwrites an unread in[j] (bytes 4j.., j > i). */
  uint16_t *out = buf;
  for (int i = 0; i < npx; i++) {
    const uint32_t p = pk[i];
    const unsigned t8 = p >> 24;
    terminated += t8 <= T_STOP;
    unsigned r = (p >> 16) & 255u, g = (p >> 8) & 255u, b = p & 255u;
    if (bg_r | bg_g | bg_b) { /* C += T * bg, as splatlib raster_device */
      r += div255(t8 * bg_r + 127u);
      g += div255(t8 * bg_g + 127u);
      b += div255(t8 * bg_b + 127u);
      r = r > 255u ? 255u : r;
      g = g > 255u ? 255u : g;
      b = b > 255u ? 255u : b;
    }
    out[i] = (uint16_t)((to5(r) << 11) | (to6(g) << 5) | to5(b));
  }
  render_diag.px_terminated += terminated;
}

/* ---- frame --------------------------------------------------------------- */

static uint32_t ticks_to_us(uint32_t ticks) {
  return (uint32_t)((uint64_t)ticks * 1000u / platform_ticks_per_ms());
}

void render_frame(const render_camera_t *rc, int scale, render_stats_t *stats) {
  render_stats_t st = {0};
  if (!scene) return;
  if (scale != 2) scale = 1;
  render_w = SCREEN_W / scale;
  render_h = SCREEN_H / scale;
  memset(&render_diag, 0, sizeof(render_diag));

  uint32_t t0 = platform_ticks();
  cam_t c;
  make_camera(rc, &c);
  st.bbox_area = project(&c, &st.dropped);
  st.visible = render_table_len;
  uint32_t t1 = platform_ticks();
  sort_table();
  uint32_t t2 = platform_ticks();
  uint32_t push = strip_render_frame(draw_strip, NULL, scale);
  uint32_t t3 = platform_ticks();

  st.us_project = ticks_to_us(t1 - t0);
  st.us_sort = ticks_to_us(t2 - t1);
  st.us_raster = ticks_to_us(t3 - t2 - push);
  st.us_push = ticks_to_us(push);
  st.overlaps = render_diag.overlaps;
  st.px_evaluated = render_diag.px_evaluated;
  st.px_saturated = render_diag.px_saturated;
  st.contribs = render_diag.contribs;
  st.px_terminated = render_diag.px_terminated;
  if (stats) *stats = st;
}
