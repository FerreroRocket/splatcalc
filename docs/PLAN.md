# SplatCalc plan

Each milestone ends with a clean build, passing budget asserts, checked desktop
output, and a commit. See `CLAUDE.md`.

## 1. Hello-world NWA on device (done)
- Repo scaffold, Makefile (`make`, `make desktop`, `make run`), RAM budget table.
- Strip renderer (320x40) proven on device and desktop: gradient, "SPLATCALC"
  text, and frame time in ms. The Back key exits.
- Desktop backend writes `out/frame.ppm`. The first golden image is in `tests/golden/`.

## 2. Python converter and numpy preview (done)
- `tools/`: `.ply` to quantised binary (positions, scales/covariance, colour,
  opacity) laid out for direct `const` access from flash.
- Precomputed per-direction sort orders, so the device never sorts at runtime.
- A numpy reference renderer that previews the quantised data and produces the
  golden images.

## 3. C renderer on desktop matching golden images (done)
- Platform-agnostic C splat rasteriser running through the strip renderer.
- The desktop build matches the numpy goldens within a stated tolerance.

## 4. Static frame on device (built, awaiting device check)
- Converted scene embedded in flash. One correct frame on the calculator
  within the RAM budget.
- The scene is installed as NWA external data and read in place. Keys 1-6 pick
  a pose, 0 runs the bench, and EXE tries the DWT cycle counter.
- Sort experiment, `SORT=insertion|radix`:
  - insertion: the nearest stored order, refined by in-place insertion sort
    (5000-entry table).
  - radix: file order with an LSD radix sort, 2 x 8 bits, over u16 index arrays
    (4000-entry table plus 2 x 8 KB).

  Both use 118,413 B of static RAM.

## 5. Interactive orbit
- Arrow keys orbit the camera and pick the nearest precomputed sort order.

## 6. 5–10 fps
- Profile on device and optimise: fixed point where it helps, culling per
  strip, and tile/strip binning.
- Baseline frame time is 9-10ms, for an empty scene
