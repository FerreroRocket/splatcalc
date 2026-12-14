#ifndef SPLATCALC_VIEWER_H
#define SPLATCALC_VIEWER_H

#include <stddef.h>
#include <stdint.h>

/* Device viewer. Arrows orbit (yaw/pitch), + / - zoom, OK resets to the
 * current pose, 1-6 jump to a pose, 0 runs the bench (microbenchmarks and
 * every raster variant), Var cycles the raster variant, EXE toggles the
 * fps readout, Back exits. While a navigation
 * key is held, frames render at half resolution; on release, one full frame.
 * scene points at read-only scene.bin data (any alignment). */
void viewer_run(const uint8_t *scene, size_t size);

#endif
