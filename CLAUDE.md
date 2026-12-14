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
   goes through the strip renderer (320x40 strips, `src/strip.c`), and each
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

## Layout

- `src/`: C sources: core, strip renderer, font, platform backends, budget, `viewer.c`
  (the device UI), `render.c` (projection, sort and frame, which follow `tools/splatlib.py`
  exactly), `raster.c` + `raster_skip.inc` (the raster variants, which can be switched at
  runtime; `raster_base` is the reference, and the others must pass `make test`),
  `microbench.c`, and `exp_lut.h` (generated: EXP_LUT, EXP_CUT, RECIP).
- `tools/`: Python tooling. `splatlib.py` holds the shared code, and its `render()` is the
  reference algorithm the C renderer must match. Also `convert.py`, `preview.py`,
  `make_test_scene.py` and `make_golden.py`.
- `assets/`: icon, `test_scene.ply` (synthetic), `scene.bin` (converted, see `docs/FORMAT.md`).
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
  renders all poses in C with every raster variant at full and half resolution (from a deliberately misaligned
  scene buffer) and needs >= 38 dB against `tests/golden/`. It also prints the raster
  diagnostics.
- `python3 tools/gen_exp_lut.py`: regenerate `src/exp_lut.h` after changing the LUT in splatlib.
- Code in RAM: `raster_blocks_ram` lives in `.data` (nwlink's linker script copies only
  `.data` / `.data.*`). It must not call anything: a BL from RAM cannot reach flash, so the
  link fails with "relocation truncated". Its size is checked against `BUDGET_RAM_CODE`.
- `make run`: install on a USB-connected calculator, with `assets/scene.bin` as external data.
- `make headers`: compile the standalone headers on both targets.
- `make scene` / `make goldens`: Python pipeline (needs numpy; the Makefile adds
  `.pydeps/` to PYTHONPATH when it exists).
