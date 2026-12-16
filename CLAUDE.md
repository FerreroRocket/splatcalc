# SplatCalc: project rules

Gaussian splat viewer, built as a native NWA app for the NumWorks N0120
(STM32H725 Cortex-M7 @ 550 MHz, single-precision FPU, 320x240 RGB565 LCD).

Hard limits: about 149 KB RAM for the app and about 2.5 MB flash for app plus data.

## Permanent rules

1. **C only.** Build with the official NWA/EADK SDK through `nwlink`, following
   numworks/epsilon-sample-app-c. Pin **`nwlink@0.0.19`** and use
   **`eadk-cflags-device`** / `eadk-ldflags-device`. Do not vendor `eadk.h`;
   it comes from nwlink.
2. **No malloc and no heap.** Every buffer is static. The RAM budget table lives
   in `src/budget.h` and is enforced with `static_assert`: the total must stay
   **under 140 KB**, which leaves headroom below the ~149 KB limit. Each static
   buffer must also `static_assert` that its `sizeof` matches its budget entry.
   `make` also checks the linked `.data + .bss` against the same limit.
3. **No full framebuffer, ever.** 320x240x2 = 150 KB does not fit. All drawing
   goes through the strip renderer (320x20 strips, one u32 per pixel, `src/strip.c`), and each
   strip is pushed with `eadk_display_push_rect`. Do not draw text or shapes
   straight to the screen with EADK calls; draw them into the strip.
   *Exception:* status UI (stats overlays, bench tables, error screens) may use
   `platform_text()` / `platform_fill()` (EADK `draw_string` / `push_rect_uniform`),
   but only after a frame is complete, and never as part of a rendered frame.
4. **Platform-agnostic core.** Renderer and app code include only
   `src/platform.h`, never `eadk.h`. There are two backends:
   - `src/platform_eadk.c`: the device.
   - `src/platform_desktop.c`: native PC build that writes PPM files (no SDL),
     used for golden-image tests.
5. **Splat data is read-only in flash.** Access it through `const` pointers.
   Never copy it to RAM. It may be at any alignment, so read it only through
   `memcpy` (`splt_read_header` and `splt_read_splat` in `src/scene_format.h`):
   one header and one record at a time, never the whole scene.
6. **Definition of done for each stage:** it builds clean with no warnings
   (`make` and `make desktop`), the budget asserts pass, the desktop output has
   been checked (`make test` against `tests/golden/`), and the work is committed.

## Hardware facts (measured)

Measured on the N0120 (bench mode, `src/microbench.c`). Design around these numbers.

- The app runs unprivileged: no DWT or SCB access, and code cannot execute from RAM.
- App SRAM (0x24xxxxxx) behaves uncached: ~26-28 ns per read-modify-write, whatever the
  buffer size. Minimise loads and stores per pixel.
- Flash (0x90xxxxxx) is cached for small hot data: a small LUT costs ~13 ns, cold
  streaming ~58 ns. Put small read-only tables in flash, not RAM.
- ALU: ~1 instruction per cycle at 550 MHz. UDIV: ~37 ns.
- Display push: ~5.5 ms per frame. Radix sort: < 1 ms. Projection (stage 9, v2 format):
  ~10 ms for 4900 splats.
- Inner loop (packed-a, stage 10): 1 load + 1 store, 24 instructions per pixel, no stack
  traffic (stage 9: ~47). Spans average ~6-13 px, so the per-row setup (one sqrt, two exp2
  polynomials) matters as much as the pixels; the viewer's microbench screen measures
  both (`raster ns: px / row / skip`).
- VFP: `vcvtm/vcvtp/vcvtn` give floor/ceil/rint to int in one instruction, `vcvtb/vcvtt`
  decode float16; `src/fpu.h` wraps them (with exact C equivalents on the desktop).
  Use `FMA()` (`__builtin_fmaf`): the desktop then rounds exactly like the device.

## Layout

- `src/`: C sources: core, strip renderer, font, platform backends, budget, `viewer.c`
  (the device UI), `render.c` (projection, sort, frame and camera fit, which follow
  `tools/splatlib.py` exactly), `raster.c` (packed-a, the only device raster; `noinline`),
  `raster_ref.c` (`base`, a desktop-only reference built with `-DSPLATCALC_REFERENCE`,
  never linked into the device app), `microbench.c`, `fpu.h` (VFP conversions, exp2
  polynomials), and `opacity_lut.h` (generated: per-alpha cutoff and log2).
  The packed inner loop is held to one load and one store per pixel (see Hardware facts;
  check with arm-none-eabi-objdump).
- `tools/`: Python tooling. `splatlib.py` holds the shared code: `render()` is the float
  original, and `project_device()` + `raster_device()` are the bit-level spec the C renderer
  must match (the goldens come from them). `convert.py` is the converter pipeline (also
  imported by `preview.py`, `make_golden.py` and `test_convert.py`). Also
  `make_test_scene.py` and `make_capture_scene.py` (synthetic capture-like .ply).
- `assets/`: icon, `test_scene.ply` (synthetic), `scene.bin` (the test scene, converted with
  the Makefile's `SCENE_ARGS`, see `docs/FORMAT.md`), `plant.bin` (the device scene, from
  `Plant.ply` with `PLANT_ARGS`). Real `.ply` captures are git-ignored: never commit them.
- `tests/golden/`: `hello.ppm` (desktop frame), `<pose>.png` and `<pose>_lo.png` (half res,
  pixel-doubled) reference renders of `tests/cameras.json`, `compare.png` (quantised vs original).
- `docs/PLAN.md`: milestones. `docs/FORMAT.md`: scene.bin layout.

## Commands

- `make`: device build, giving `target/splatcalc.nwa`. Fails if linked `.data + .bss`
  plus the stack reserve exceed 140 KB. Warns if the scene would not be 4-byte aligned
  as external data (harmless: reads go through memcpy).
- `make check`: link against the EADK symbols (scene as external data) through `nwlink nwa-bin`.
- `make desktop`: native build, which runs and writes `out/frame.ppm`.
- `make test`: the desktop build checks `hello.ppm` byte for byte, then `tools/check_render.py`
  renders all poses in C with packed-a at full and half resolution (from a deliberately misaligned
  scene buffer) and needs >= 38 dB against `tests/golden/`. It reports the `base` reference
  (not gated), checks the C camera fit and a grey background against splatlib, and prints the
  raster diagnostics.
  Then `tools/test_convert.py` converts a synthetic capture and checks the filters, the frame
  and the C render at the fitted camera, and `tools/test_ply_inputs.py` checks PLY variants
  and damage (endianness, ASCII, CRLF, extra fields, SH degree, NaN/inf, outliers, errors).
- `python3 tools/gen_opacity_lut.py`: regenerate `src/opacity_lut.h` after changing the
  opacity constants in splatlib (DCUT, DCUT_L, LOG2A).
- Code in RAM is not possible: executing from RAM faults on the device (stage 6).
- `make run`: install on a USB-connected calculator, with `DEVICE_SCENE` (`assets/plant.bin`)
  as external data. `make` and `make check` link with the same.
- `make plant`: `assets/Plant.ply` -> `assets/plant.bin` (merge, about 70 s; the .ply is not in git).
- `make BG=RRGGBB`: background colour baked into the device app (default 000000). The
  renderer composites it in the strip finalise (C + T x bg), never in the inner loop.
- `make sweep-plant`: `tools/sweeps/plant.txt` configurations through `preview.py` ->
  `out/plant9a/summary.png` (about 5 minutes). Retrained captures (`assets/plant4900.ply`,
  `assets/plant10k.ply`, not in git) come from their own training run, in other coordinates:
  `tools/align.py` registers them onto Plant.ply (similarity, trimmed ICP from 72 starts, ~80 s)
  before conversion. Missing ones are placeholder rows.
- `make plant-retrained`: those two -> `assets/plant4900.bin`, `assets/plant10k.bin` (via
  `convert.py --align-to assets/Plant.ply`: upright, framed as plant.bin). Install one with
  `make run DEVICE_SCENE=assets/plant10k.bin`; the app relinks when DEVICE_SCENE changes.
- `make headers`: compile the standalone headers on both targets.
- `make scene` / `make goldens`: Python pipeline (needs numpy; the Makefile adds
  `.pydeps/` to PYTHONPATH when it exists). Run them in that order: `make goldens` re-converts
  the test scene with `SCENE_ARGS` and refuses a scene.bin that does not match.
- `make capture`: synthetic capture -> converter -> `out/capture_preview.png`.
- Desktop binary: `--scene F --cam YAW PITCH DIST FOV | --fit YAW PITCH FOV`, `--reference`
  (base raster), `--scale 2`, `--bg RRGGBB`, `--microbench`.
- No scikit-learn here (numpy only): `convert.minibatch_kmeans` is a numpy MiniBatchKMeans.
