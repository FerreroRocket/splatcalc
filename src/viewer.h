#ifndef SPLATCALC_VIEWER_H
#define SPLATCALC_VIEWER_H

#include <stddef.h>
#include <stdint.h>

/* Stage 4 device viewer: keys 1-6 render a pose, 0 runs the bench, EXE tries
 * the DWT cycle counter, Back exits. scene points at read-only scene.bin data. */
void viewer_run(const uint8_t *scene, size_t size);

#endif
