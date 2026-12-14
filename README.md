# SplatCalc

A Gaussian splat viewer for the NumWorks N0120 calculator, built as a native
NWA app (STM32H725 Cortex-M7 @ 550 MHz, 320x240 RGB565 screen, about 149 KB
of app RAM).

Status: **stage 6** (raster performance: runtime-switchable raster variants). The device app is a
viewer for the scene:

| Key | Action |
|---|---|
| arrows | orbit: yaw and pitch (half resolution while held) |
| + / − | zoom in / out |
| OK | reset to the current pose |
| 1-6 | jump to a test pose |
| 0 | bench: microbenchmarks, then every raster variant x every pose x 4 runs |
| Var | cycle the raster variant (name shown in the readout) |
| EXE | toggle the fps / ms readout |
| Back | quit |

See [docs/PLAN.md](docs/PLAN.md) for the milestones and [CLAUDE.md](CLAUDE.md)
for the project rules.

## Requirements

- `arm-none-eabi-gcc` with newlib-nano (on Debian/Ubuntu:
  `sudo apt install gcc-arm-none-eabi libnewlib-arm-none-eabi`)
- Node.js and npm. `nwlink@0.0.19` is fetched automatically through `npx`.
- A native C compiler (`cc`) for the desktop build
- Python 3 with numpy, for `tools/`. Either `sudo apt install python3-numpy`, or unpack the
  numpy wheel into `.pydeps/`, which the Makefile picks up automatically.

## Build

```sh
make            # device app: target/splatcalc.nwa
make check      # link with EADK + the scene as external data (catches unresolved symbols)
make desktop    # native build: hello frame to out/frame.ppm
make test       # hello frame + C renderer vs tests/golden/ (every raster variant, full and half res, >= 38 dB)
make clean

make scene      # tools: synthetic .ply -> assets/scene.bin
make goldens    # tools: reference renders -> tests/golden/*.png + compare.png
python3 tools/preview.py assets/scene.bin --pose top --ply assets/test_scene.ply
```

The device build checks the linked `.data + .bss` plus the 16 KB stack
reserve against the 140 KB limit. It also links once with the scene as
external data and reports where it lands. Alignment does not matter: the scene
is read through memcpy. The desktop
build uses ASan and UBSan by default. Pass `make desktop SANITIZE=` to turn
them off.

## Install on the calculator

The scene is not inside the `.nwa`. It is the app's **external data**, which
the installer links into flash next to the app, and the app reads it there
without copying it. Install the app *together with* `assets/scene.bin`. If
the app starts without valid scene data, it shows an error screen saying
what is wrong.

**Option A: browser**

1. Run `make` to build `target/splatcalc.nwa`.
2. Connect the calculator over USB and open <https://my.numworks.com/apps>
   in **Chrome** (it needs WebUSB).
3. Add the `.nwa`. The page should ask for its external data, because the
   app needs some. Give it `assets/scene.bin`, then install.
4. On the calculator, open **SplatCalc**.

**Option B: command line**

```sh
make run        # npx nwlink@0.0.19 install-nwa -d assets/scene.bin target/splatcalc.nwa
```

This also uses WebUSB from Node. On Linux you may need a udev rule for the
calculator, and under WSL you must pass the USB device through (for
example with `usbipd`).

## Timing on the device

The only timer apps can use is the 1 ms EADK timer. The DWT cycle counter
faults because apps run unprivileged. Single frames are therefore accurate to
about 1 ms per stage, and the bench averages 10 frames per pose.

## Layout

```
src/            C sources
  budget.h        RAM budget table (static_assert, total < 140 KB)
  platform.h      platform interface. Core code includes only this
  platform_eadk.c     device backend
  platform_desktop.c  desktop backend (writes PPM, no SDL)
  strip.c/.h      320x40 strip renderer (the only path to the screen)
  font.c/.h       5x7 bitmap font drawn into strips
  app.c/.h        stage 0 hello-world scene (desktop test only)
  viewer.c/.h     device viewer: orbit, bench, diagnostics (platform-agnostic)
  render.c/.h     splat renderer (project, radix sort, strip raster)
  scene_format.h  scene.bin layout; exp_lut.h (generated)
tools/          Python: converter, reference renderer, goldens (see docs/FORMAT.md)
assets/         icon.png, test_scene.ply (synthetic), scene.bin (converted)
tests/          cameras.json (6 orbit poses; becomes build/gen/cameras.h), golden/ reference frames
target/         built .nwa files (not committed)
docs/           PLAN.md milestones, FORMAT.md scene.bin layout
```

## Raster variants

All variants are in the same .nwa. **Var** cycles through them, and the bench (0)
measures each one. `make test` checks every variant against the goldens.

| Variant | What it adds |
|---|---|
| base | the stage 5 raster: square 3 sigma box, float d per pixel, divides |
| cutoff | radius where alpha rounds to 0 for this opacity (`EXP_CUT`); drops splats with opacity < 1/255 |
| spans | per row, only the x interval where d < cutoff (solved from the conic) |
| fixed | integer inner loop: forward-differenced fixed-point d, LUT index = d >> 16, divide-free blend (`RECIP` LUT) |
| skip | per-row live range (leftmost / rightmost unsaturated pixel), finished rows skipped, the strip stops when every row is finished |
| blocks | skip + a mask of finished 8-pixel blocks that the inner loop jumps over (default) |
| blocks-ram | blocks, executed from RAM (`.data`). It is opt-in and only benched when selected, because it may fault |

Bench screen: the microbenchmarks in ns per iteration are
- alu: an ALU loop with no memory access
- strip: read-modify-write over the strip buffer
- stk: the same over 1 KB on the stack
- flash: 32-bit reads over 64 KB of the scene

After that comes one line per variant: raster ms per pose, kpx evaluated per frame, and ns per evaluated pixel. The screen ends with the mean projection, sort and push time, the best variant's fps, and the buffer addresses.
