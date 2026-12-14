#include "microbench.h"

#include "budget.h"
#include "platform.h"
#include "strip.h"

#define ALU_ITERS     20000000u
#define STRIP_PASSES  1500u     /* x 12800 u16 = 19.2 M */
#define STACK_PASSES  37500u    /* x 512 u16 = 19.2 M, as for the strip */
#define FLASH_BYTES   65536u
#define FLASH_PASSES  256u      /* x 16 K words = 4 M reads */

static volatile uint32_t sink;

/* Elapsed ticks per iteration, in tenths of a ns. */
static uint32_t tenth_ns(uint32_t ticks, uint32_t iters) {
  uint64_t tenths = (uint64_t)ticks * 10000000u / platform_ticks_per_ms();
  return (uint32_t)(tenths / iters);
}

void microbench_run(const uint8_t *scene, size_t size, microbench_t *out) {
  /* (a) ALU: a dependent LCG chain, no loads or stores. */
  uint32_t t0 = platform_ticks();
  uint32_t x = 1, y = 2;
  for (uint32_t i = 0; i < ALU_ITERS; i++) {
    x = x * 1664525u + 1013904223u;
    y ^= x >> 7;
  }
  sink = x + y;
  out->alu = tenth_ns(platform_ticks() - t0, ALU_ITERS);

  /* (b) Read-modify-write over the 25.6 KB strip buffer. */
  uint16_t *b = strip_scratch();
  const uint32_t n = SCREEN_W * STRIP_H;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < STRIP_PASSES; p++) {
    for (uint32_t i = 0; i < n; i++) b[i] = (uint16_t)(b[i] * 3u + 1u);
  }
  sink = b[0] + b[n - 1];
  out->strip = tenth_ns(platform_ticks() - t0, STRIP_PASSES * n);

  /* (c) The same on 1 KB on the stack. */
  uint16_t buf[512];
  for (uint32_t i = 0; i < 512; i++) buf[i] = (uint16_t)i;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < STACK_PASSES; p++) {
    for (uint32_t i = 0; i < 512; i++) buf[i] = (uint16_t)(buf[i] * 3u + 1u);
  }
  sink = buf[0] + buf[511];
  out->stack = tenth_ns(platform_ticks() - t0, STACK_PASSES * 512u);

  /* (d) Aligned 32-bit reads over (up to) 64 KB of the scene. */
  uintptr_t pad = (4u - ((uintptr_t)scene & 3u)) & 3u;
  size_t bytes = size > pad ? size - pad : 0;
  if (bytes > FLASH_BYTES) bytes = FLASH_BYTES;
  const uint32_t words = (uint32_t)(bytes / 4);
  const volatile uint32_t *w = (const volatile uint32_t *)(const void *)(scene + pad);
  uint32_t acc = 0;
  t0 = platform_ticks();
  for (uint32_t p = 0; p < FLASH_PASSES; p++) {
    for (uint32_t i = 0; i < words; i++) acc += w[i];
  }
  sink = acc;
  out->flash = words ? tenth_ns(platform_ticks() - t0, FLASH_PASSES * words) : 0;
}
