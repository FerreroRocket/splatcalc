/* Platform interface. Core code (app, strip renderer, later the splat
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

/* Microseconds, for profiling only (never drawn). The device only has a ms
 * timer, so its value moves in steps of 1000. */
uint32_t platform_micros(void);

/* True when the user asked to quit (Back key on the device). The desktop
 * backend returns true after one frame. */
bool platform_exit_requested(void);

#endif
