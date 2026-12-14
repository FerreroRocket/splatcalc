# SplatCalc

A Gaussian splat viewer for the NumWorks N0120 calculator, built as a native
NWA app (STM32H725 Cortex-M7 @ 550 MHz, 320x240 RGB565 screen, about 149 KB
of app RAM).

Status: **stage 4** (static frames and profiling on the device). The device
app is a viewer that renders the 6 test poses:

| Key | Action |
|---|---|
| 1-6 | render that pose once, with an overlay of stats and times |
| 0 | bench: each pose 10 times, then a table of mean ms per stage |
| EXE | try the DWT cycle counter for cycle-accurate timing (see below) |
| Back | quit |

There are two builds that differ only in the sort, "Splat Insert" and
"Splat Radix" (see `docs/PLAN.md`). See [docs/PLAN.md](docs/PLAN.md) for the
milestones and [CLAUDE.md](CLAUDE.md) for the project rules.

## Requirements

- `arm-none-eabi-gcc` with newlib-nano (on Debian/Ubuntu:
  `sudo apt install gcc-arm-none-eabi libnewlib-arm-none-eabi`)
- Node.js and npm. `nwlink@0.0.19` is fetched automatically through `npx`.
- A native C compiler (`cc`) for the desktop build
- Python 3 with numpy, for `tools/`. Either `sudo apt install python3-numpy`, or unpack the
  numpy wheel into `.pydeps/`, which the Makefile picks up automatically.

## Build

```sh
make            # both device variants: target/splatcalc_insertion.nwa, target/splatcalc_radix.nwa
make nwa SORT=radix          # one variant (SORT=insertion is the default)
make check      # link with EADK + the scene as external data (catches unresolved symbols)
make desktop    # native build: hello frame to out/frame.ppm
make test       # both variants: hello frame + C renderer vs tests/golden/ (>= 38 dB per pose)
make clean

make scene      # tools: synthetic .ply -> assets/scene.bin
make goldens    # tools: reference renders -> tests/golden/*.png + compare.png
python3 tools/preview.py assets/scene.bin --pose top --ply assets/test_scene.ply
```

The device build checks the linked `.data + .bss` plus the 16 KB stack
reserve against the 140 KB limit. It also links once with the scene as
external data and fails if the scene would not be 4-byte aligned. The desktop
build uses ASan and UBSan by default. Pass `make desktop SANITIZE=` to turn
them off.

## Install on the calculator

The scene is not inside the `.nwa`. It is the app's **external data**, which
the installer links into flash next to the app, and the app reads it there
without copying it. Install the app *together with* `assets/scene.bin`. If
the app starts without valid scene data, it shows an error screen saying
what is wrong.

**Option A: browser**

1. Run `make` to build `target/splatcalc_insertion.nwa` and `target/splatcalc_radix.nwa`.
2. Connect the calculator over USB and open <https://my.numworks.com/apps>
   in **Chrome** (it needs WebUSB).
3. Add the `.nwa`. The page should ask for its external data, because the
   app needs some. Give it `assets/scene.bin`, then install.
4. On the calculator, open **Splat Insert** or **Splat Radix**.

**Option B: command line**

```sh
make run SORT=insertion   # npx nwlink@0.0.19 install-nwa -d assets/scene.bin target/splatcalc_insertion.nwa
```

This also uses WebUSB from Node. On Linux you may need a udev rule for the
calculator, and under WSL you must pass the USB device through (for
example with `usbipd`).

## Timing on the device

Times start on the 1 ms EADK timer. Single frames are therefore only
accurate to about 1 ms per stage, while the bench averages 10 frames. **EXE**
tries to switch to the Cortex-M7 DWT cycle counter and calibrates it against
the ms timer; the footer then shows `timer DWT <MHz>`. If the counter does
not count, the app keeps the ms timer and says so. If the OS runs apps
unprivileged, touching the DWT registers may instead fault and restart the
calculator. That is why it only happens when you press EXE.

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
  viewer.c/.h     device viewer: poses, overlay, bench (platform-agnostic)
  render.c/.h     splat renderer (project, sort, strip raster)
  scene_format.h  scene.bin layout; exp_lut.h (generated)
tools/          Python: converter, reference renderer, goldens (see docs/FORMAT.md)
assets/         icon.png, test_scene.ply (synthetic), scene.bin (converted)
tests/          cameras.json (6 orbit poses; becomes build/gen/cameras.h), golden/ reference frames
target/         built .nwa files (not committed)
docs/           PLAN.md milestones, FORMAT.md scene.bin layout
```
