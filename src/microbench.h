/* Microbenchmarks. Results in tenths of a nanosecond per iteration. */
#ifndef SPLATCALC_MICROBENCH_H
#define SPLATCALC_MICROBENCH_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t alu;       /* pure ALU loop (LCG), no memory: code fetch + core */
  uint32_t strip16;   /* u16 read-modify-write over the 25.6 KB strip buffer, per access */
  uint32_t strip32;   /* u32 read-modify-write over the same buffer, per access */
  uint32_t stack;     /* u16 read-modify-write over 1 KB on the stack */
  uint32_t flash;     /* aligned 32-bit reads over 64 KB of the scene */
  uint32_t lut_ram;   /* LCG + one byte from a 256-B table in RAM */
  uint32_t lut_flash; /* LCG + one byte from a 256-B table in flash (OPACITY_LUT) */
  uint32_t udiv;      /* LCG + one UDIV */
  /* raster_packed on synthetic tables (render_table is overwritten). */
  uint32_t rast_px;     /* per pixel, full-width spans */
  uint32_t rast_row;    /* per row span, without its pixels (incl. 1/20 of an overlap setup) */
  uint32_t rast_row_px; /* pixels per row in that test, in tenths */
  uint32_t rast_skip;   /* per table entry that misses the strip */
} microbench_t;

void raster_bench(microbench_t *out);

/* Clobbers the strip buffer. */
void microbench_run(const uint8_t *scene, size_t size, microbench_t *out);

#endif
