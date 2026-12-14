/* Platform interface. Core code (app, viewer, strip renderer, splat
 * renderer) includes only this header and never eadk.h.
 *
 * Backends:
 *   platform_eadk.c     NumWorks device (EADK)
 *   platform_desktop.c  native PC: writes a PPM, for golden-image tests
 *
 * Pixels are RGB565 (uint16_t). Strips are SCREEN_W pixels wide and arrive
 * top to bottom inside one frame_begin/frame_end pair.
 */
#ifndef SPLATCALC_PLATFORM_H
#define SPLATCALC_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#include "budget.h"

void platform_frame_begin(void);
void platform_push_strip(int y0, int height, const uint16_t *pixels);
void platform_frame_end(void);

/* Milliseconds since an arbitrary epoch. The desktop clock is frozen so its
 * output stays deterministic. */
uint32_t platform_millis(void);

/* Profiling clock: platform_ticks() counts at platform_ticks_per_ms().
 * The device starts on the 1 ms EADK timer. platform_try_cycle_counter()
 * tries to switch it to the DWT cycle counter and returns whether that worked
 * (it calibrates the rate against the ms timer). The desktop uses a us clock. */
uint32_t platform_ticks(void);
uint32_t platform_ticks_per_ms(void);
const char *platform_timer_name(void);
bool platform_try_cycle_counter(void);

void platform_sleep_ms(uint32_t ms);

/* Keys, as a bitmask of PKEY_* (currently held down). */
#define PKEY_0    (1u << 0) /* PKEY_0 << n is the digit n */
#define PKEY_BACK (1u << 10)
#define PKEY_EXE  (1u << 11)
uint32_t platform_keys(void);

/* Status UI drawn straight to the screen, outside the strip renderer: only
 * for overlays and text screens after a frame is complete (CLAUDE.md rule 3).
 * The desktop backend ignores these. */
#define PLATFORM_TEXT_H 14 /* small-font line height */
#define PLATFORM_TEXT_W 7  /* small-font glyph advance */
void platform_text(int x, int y, const char *text, uint16_t fg, uint16_t bg);
void platform_fill(uint16_t color);

/* True when the user asked to quit (Back key on the device). The desktop
 * backend returns true after one frame. */
bool platform_exit_requested(void);

#endif
