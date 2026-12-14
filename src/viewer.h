#ifndef SPLATCALC_VIEWER_H
#define SPLATCALC_VIEWER_H

#include <stddef.h>
#include <stdint.h>

/* Device viewer. It starts on the home view (the scene bbox fitted to the
 * frame). Arrows orbit (yaw/pitch), + / - zoom, OK returns home, 1-6 jump to
 * a test pose, 0 runs the bench (fitted orbit poses, any scene), Toolbox runs
 * the microbenchmarks, EXE toggles the readout (fps, ms, visible / total
 * splats), Back exits. While a navigation
 * key is held, frames render at half resolution; on release, one full frame.
 * scene points at read-only scene.bin data (any alignment). */
void viewer_run(const uint8_t *scene, size_t size);

#endif
