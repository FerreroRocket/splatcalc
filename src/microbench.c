#include "microbench.h"

#include <string.h>

#include "budget.h"
#include "exp_lut.h"
#include "platform.h"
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
  memcpy(lut_ram, EXP_LUT, sizeof(lut_ram));
  t0 = platform_ticks();
  sink = lut_loop(lut_ram, LOOP_ITERS);
  out->lut_ram = tenth_ns(platform_ticks() - t0, LOOP_ITERS);
  t0 = platform_ticks();
  sink = lut_loop(EXP_LUT, LOOP_ITERS);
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
}
