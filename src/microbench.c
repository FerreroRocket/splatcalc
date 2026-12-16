#include "microbench.h"

#include <string.h>

#include "budget.h"
#include "opacity_lut.h"
#include "platform.h"
#include "render_internal.h"
#include "strip.h"

#define LOOP_ITERS    20000000u /* alu, lut and udiv loops */
#define STRIP_ACCESSES 19200000u
#define STACK_PASSES  37500u    /* x 512 u16 = 19.2 M */
#define FLASH_BYTES   65536u
#define FLASH_PASSES  256u      /* x 16 K words = 4 M reads */

static volatile uint32_t sink;
static uint8_t lut_ram[256];

/* Elapsed ticks per iteration, in tenths of a ns. */
static uint32_t tenth_ns(uint32_t ticks, uint32_t iters) {
  uint64_t tenths = (uint64_t)ticks * 10000000u / platform_ticks_per_ms();
  return (uint32_t)(tenths / iters);
}

#define LCG(x) ((x) * 1664525u + 1013904223u)

/* noinline: each loop is timed on its own, not merged by the optimiser. */
static __attribute__((noinline)) uint32_t lut_loop(const uint8_t *lut, uint32_t n) {
  uint32_t x = 1, acc = 0;
  for (uint32_t i = 0; i < n; i++) {
    x = LCG(x);
    acc += lut[x >> 24];
  }
  return acc;
}

void microbench_run(const uint8_t *scene, size_t size, microbench_t *out) {
  /* ALU: a dependent LCG chain, no loads or stores. */
  uint32_t t0 = platform_ticks();
  uint32_t x = 1, y = 2;
  for (uint32_t i = 0; i < LOOP_ITERS; i++) {
    x = LCG(x);
    y ^= x >> 7;
  }
  sink = x + y;
  out->alu = tenth_ns(platform_ticks() - t0, LOOP_ITERS);

  /* u16 vs u32 read-modify-write over the whole strip buffer: same number
   * of accesses, so equal results mean the cost is per access, not per byte. */
  uint32_t *w32 = strip_scratch();
  uint16_t *w16 = (uint16_t *)(void *)w32;
  const uint32_t n16 = STRIP_BUF_BYTES / 2, n32 = STRIP_BUF_BYTES / 4;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < STRIP_ACCESSES / n16; p++) {
    for (uint32_t i = 0; i < n16; i++) w16[i] = (uint16_t)(w16[i] * 3u + 1u);
  }
  sink = w16[0];
  out->strip16 = tenth_ns(platform_ticks() - t0, STRIP_ACCESSES / n16 * n16);
  t0 = platform_ticks();
  for (uint32_t p = 0; p < STRIP_ACCESSES / n32; p++) {
    for (uint32_t i = 0; i < n32; i++) w32[i] = w32[i] * 3u + 1u;
  }
  sink = w32[0];
  out->strip32 = tenth_ns(platform_ticks() - t0, STRIP_ACCESSES / n32 * n32);

  /* The same u16 RMW on 1 KB on the stack. */
  uint16_t buf[512];
  for (uint32_t i = 0; i < 512; i++) buf[i] = (uint16_t)i;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < STACK_PASSES; p++) {
    for (uint32_t i = 0; i < 512; i++) buf[i] = (uint16_t)(buf[i] * 3u + 1u);
  }
  sink = buf[0] + buf[511];
  out->stack = tenth_ns(platform_ticks() - t0, STACK_PASSES * 512u);

  /* Aligned 32-bit reads over (up to) 64 KB of the scene. */
  uintptr_t pad = (4u - ((uintptr_t)scene & 3u)) & 3u;
  size_t bytes = size > pad ? size - pad : 0;
  if (bytes > FLASH_BYTES) bytes = FLASH_BYTES;
  const uint32_t words = (uint32_t)(bytes / 4);
  const volatile uint32_t *fw = (const volatile uint32_t *)(const void *)(scene + pad);
  uint32_t acc = 0;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < FLASH_PASSES; p++) {
    for (uint32_t i = 0; i < words; i++) acc += fw[i];
  }
  sink = acc;
  out->flash = words ? tenth_ns(platform_ticks() - t0, FLASH_PASSES * words) : 0;

  /* 256-B LUT, random index: RAM copy vs the flash original. */
  const uint8_t *flash_lut = (const uint8_t *)(const void *)OPACITY_LUT;
  memcpy(lut_ram, flash_lut, sizeof(lut_ram));
  t0 = platform_ticks();
  sink = lut_loop(lut_ram, LOOP_ITERS);
  out->lut_ram = tenth_ns(platform_ticks() - t0, LOOP_ITERS);
  t0 = platform_ticks();
  sink = lut_loop(flash_lut, LOOP_ITERS);
  out->lut_flash = tenth_ns(platform_ticks() - t0, LOOP_ITERS);

  /* UDIV throughput (with the LCG to vary the operands). */
  x = 1;
  acc = 0;
  t0 = platform_ticks();
  for (uint32_t i = 0; i < LOOP_ITERS; i++) {
    x = LCG(x);
    acc += x / ((x >> 22) | 1u);
  }
  sink = acc;
  out->udiv = tenth_ns(platform_ticks() - t0, LOOP_ITERS);

  raster_bench(out);
}

/* ---- the real raster on synthetic tables ---------------------------------- */

static uint16_t bf16_trunc(float f) { return (uint16_t)(f_bits(f) >> 16); }

/* n entries centred at (x0 + i * dx, y), alpha A, conic (ca, 0, cc), ry rows. */
static void bench_entries(uint32_t n, float x0, float dx, float y, uint8_t ry, uint8_t A,
                          float ca, float cc) {
  for (uint32_t i = 0; i < n; i++) {
    vis_t *e = &render_table[i];
    e->x16 = (int16_t)((x0 + dx * (float)i) * 16.0f);
    e->y16 = (int16_t)(y * 16.0f);
    e->ry = ry;
    e->alpha = A;
    e->rgb565 = 0x7BEF;
    e->conic[0] = bf16_trunc(ca);
    e->conic[1] = 0;
    e->conic[2] = bf16_trunc(cc);
    e->key = 0;
    render_order[i] = (uint16_t)i;
  }
  render_table_len = n;
}

/* Ticks for `passes` strips (y0 = 0, so the list restarts every pass), each
 * cleared first, minus the clears alone. */
static uint32_t bench_passes(uint32_t passes) {
  uint32_t *buf = strip_scratch();
  const uint32_t npx = SCREEN_W * STRIP_H;
  uint32_t t0 = platform_ticks();
  for (uint32_t p = 0; p < passes; p++) {
    for (uint32_t i = 0; i < npx; i++) buf[i] = 0xFF000000u;
    raster_packed(buf, 0, STRIP_H);
  }
  uint32_t total = platform_ticks() - t0;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < passes; p++) {
    for (uint32_t i = 0; i < npx; i++) buf[i] = 0xFF000000u;
    __asm__ volatile("" ::: "memory");
  }
  const uint32_t clears = platform_ticks() - t0;
  return total > clears ? total - clears : 0;
}

#define BENCH_PASSES 400u

void raster_bench(microbench_t *out) {
  render_w = SCREEN_W;
  render_h = SCREEN_H;
  /* Pixels: one splat 360 px wide (A = 128: dL < 8 within |dx| < 179) over
   * all 20 rows: 6400 px and 20 row setups per pass. */
  bench_entries(1, 160.0f, 0.0f, 10.0f, 15, 128, 2.5e-4f, 0.05f);
  memset(&render_diag, 0, sizeof(render_diag));
  uint32_t ticks = bench_passes(BENCH_PASSES);
  out->rast_px = tenth_ns(ticks, render_diag.px_evaluated);
  const uint32_t px_tenths = out->rast_px;

  /* Rows: 150 tall, thin splats (ca = 8: spans of 1-2 px) over all 20 rows. */
  bench_entries(150, 4.0f, 2.1f, 10.0f, 15, 128, 8.0f, 0.05f);
  memset(&render_diag, 0, sizeof(render_diag));
  ticks = bench_passes(BENCH_PASSES / 4);
  const uint32_t rows = render_diag.rows, px = render_diag.px_evaluated;
  out->rast_row_px = rows ? (px * 10u + rows / 2) / rows : 0; /* tenths of px per row */
  /* Per row: everything but the pixels (per-overlap setup shared by 20 rows). */
  const uint64_t row_tenths = (uint64_t)ticks * 10000000u / platform_ticks_per_ms();
  const uint64_t px_part = (uint64_t)px * px_tenths;
  out->rast_row = rows && row_tenths > px_part ? (uint32_t)((row_tenths - px_part) / rows) : 0;

  /* Skips: 4000 entries below the strip (one load and a test each, kept in the list). */
  bench_entries(4000, 160.0f, 0.0f, 200.0f, 2, 128, 1.0f, 1.0f);
  ticks = bench_passes(BENCH_PASSES / 4);
  out->rast_skip = tenth_ns(ticks, (BENCH_PASSES / 4) * 4000u);
  render_table_len = 0; /* the next frame re-projects */
}
