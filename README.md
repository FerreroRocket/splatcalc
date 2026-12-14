# SplatCalc

A Gaussian splat viewer for the NumWorks N0120 calculator, built as a native
NWA app (STM32H725 Cortex-M7 @ 550 MHz, 320x240 RGB565 screen, about 149 KB
of app RAM).

Status: **stage 3** (C renderer on desktop matches the reference). On the device the app still runs the stage 0 demo, which shows a colour gradient, the "SPLATCALC" title
and the frame time, all drawn through the 320x40 strip renderer. Press
**Back** to exit. See [docs/PLAN.md](docs/PLAN.md) for the milestones and
[CLAUDE.md](CLAUDE.md) for the project rules.

## Requirements

- `arm-none-eabi-gcc` with newlib-nano (on Debian/Ubuntu:
  `sudo apt install gcc-arm-none-eabi libnewlib-arm-none-eabi`)
- Node.js and npm. `nwlink@0.0.19` is fetched automatically through `npx`.
- A native C compiler (`cc`) for the desktop build
- Python 3 with numpy, for `tools/`. Either `sudo apt install python3-numpy`, or unpack the
  numpy wheel into `.pydeps/`, which the Makefile picks up automatically.

## Build

```sh
make            # device app: build/device/splatcalc.nwa
make check      # link against EADK through nwlink (catches unresolved symbols)
make desktop    # native build: renders the same frame to out/frame.ppm
make test       # hello frame + C splat renderer vs tests/golden/ (>= 38 dB per pose)
make clean

make scene      # tools: synthetic .ply -> assets/scene.bin
make goldens    # tools: reference renders -> tests/golden/*.png + compare.png
python3 tools/preview.py assets/scene.bin --pose top --ply assets/test_scene.ply
```

The device build prints its static RAM use (`.data + .bss`) and fails if
that exceeds the budget in `src/budget.h`. The desktop build uses ASan and
UBSan by default. Pass `make desktop SANITIZE=` to turn them off.

## Install on the calculator

**Option A: browser (recommended)**

1. Run `make` to build `build/device/splatcalc.nwa`.
2. Connect the calculator over USB and open <https://my.numworks.com/apps>
   in **Chrome** (it needs WebUSB).
3. Select `build/device/splatcalc.nwa` and install it.
4. On the calculator, open **SplatCalc** from the home screen.

**Option B: command line**

```sh
make run        # npx nwlink@0.0.19 install-nwa build/device/splatcalc.nwa
```

This also uses WebUSB from Node. On Linux you may need a udev rule for the
calculator, and under WSL you must pass the USB device through (for
example with `usbipd`).

## Layout

```
src/            C sources
  budget.h        RAM budget table (static_assert, total < 140 KB)
  platform.h      platform interface. Core code includes only this
  platform_eadk.c     device backend
  platform_desktop.c  desktop backend (writes PPM, no SDL)
  strip.c/.h      320x40 strip renderer (the only path to the screen)
  font.c/.h       5x7 bitmap font drawn into strips
  app.c/.h        main loop and the hello-world scene
  render.c/.h     splat renderer (project, insertion sort, strip raster)
  scene_format.h  scene.bin layout; exp_lut.h (generated)
tools/          Python: converter, reference renderer, goldens (see docs/FORMAT.md)
assets/         icon.png, test_scene.ply (synthetic), scene.bin (converted)
tests/          cameras.json (6 orbit poses), golden/ reference frames
docs/           PLAN.md milestones, FORMAT.md scene.bin layout
```
