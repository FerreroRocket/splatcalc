/* Microbenchmarks (stage 6). Results in tenths of a nanosecond per iteration. */
#ifndef SPLATCALC_MICROBENCH_H
#define SPLATCALC_MICROBENCH_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t alu;    /* (a) pure ALU loop, no memory: code fetch + core */
  uint32_t strip;  /* (b) read-modify-write sweep over the strip buffer (u16) */
  uint32_t stack;  /* (c) the same on a 1 KB buffer on the stack */
  uint32_t flash;  /* (d) 32-bit word reads over 64 KB of the scene (flash) */
} microbench_t;

/* Clobbers the strip buffer. */
void microbench_run(const uint8_t *scene, size_t size, microbench_t *out);

#endif
