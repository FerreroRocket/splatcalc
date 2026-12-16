# SplatCalc

A Gaussian splat viewer for the NumWorks N0120 calculator, built as a native
NWA app (STM32H725 Cortex-M7 @ 550 MHz, 320x240 RGB565 screen, about 149 KB
of app RAM).

Status: **stage 8** (one device raster, packed-a; a converter for real 3DGS
captures). The device app is a viewer for the scene. It opens on the home
view, with the camera distance fitted so the scene's bounds fill the frame:

| Key | Action |
|---|---|
| arrows | orbit: yaw and pitch (half resolution while held) |
| + / − | zoom in / out |
| OK | back to the home view |
| 1-6 | jump to a test pose (`tests/cameras.json`) |
| 0 | bench: 6 fitted orbit poses x 4 frames (works on any scene) |
| Toolbox | microbenchmarks and buffer addresses |
| EXE | toggle the readout: fps, ms, visible / total splats (`!` = table overflow) |
| Back | quit (any key leaves a bench screen) |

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
make test       # hello frame + C renderer vs tests/golden/ (full and half res, >= 38 dB) + converter test
make clean

make scene      # tools: synthetic test .ply -> assets/scene.bin
make goldens    # tools: reference renders -> tests/golden/*.png + compare.png
make capture    # tools: synthetic capture-like .ply -> convert -> out/capture_preview.png
```

## Converting a real capture

`tools/convert.py` takes a standard 3DGS `.ply` (binary little-endian, SH
degree 0-3; only the DC colour is used) and prints the splat count before and
after every step:

```sh
python3 tools/convert.py point_cloud.ply --auto-crop --up -y --scale-boost 1.15 -o assets/scene.bin
```

| Step | Options |
|---|---|
| crop (input coordinates) | `--crop X0 Y0 Z0 X1 Y1 Z1` (box), `--crop CX CY CZ R` (sphere), or `--auto-crop [PCT]`: the box holding the central PCT% (default 80) of the opacity-weighted positions per axis, grown by `--crop-pad` (0.15) per side |
| floaters | `--min-opacity` (0.05); `--max-scale` (0.05: drop splats whose largest sigma exceeds 5% of the crop diagonal); `--min-neighbours` (3, 0 = off): neighbours among the opaque splats in a 3x3x3 block of voxels of `--neighbour-cell` x the crop diagonal (0.01, at least 2 median sigmas) |
| budget | `--max-splats` (4500, under the 4,960 visible limit) by importance: `--importance area` (default: opacity x σ₁σ₂, the two largest axes, which keeps thin leaves) or `volume` (opacity x σ₁σ₂σ₃). `--select cells` (default) takes them best-first round-robin over voxel cells (diagonal / `--select-cells`, 32); `--select global` is a plain top-K |
| reduce | `--reduce prune` (default) keeps `--max-splats` of the splats, as in the budget row. `--reduce merge` clusters them instead (mini-batch k-means on position / crop diagonal plus `--merge-colour` (0.02) x RGB, into `--max-splats` clusters), then merges each cluster into one Gaussian by moment matching. The weights are w = opacity x σ₁σ₂, and opacity = min(1 − Π(1 − αᵢ), 0.99) x `--opacity-merge` (1.0) |
| fill | `--scale-boost` (1.0; 1.0-1.3 enlarges the survivors to fill pruning holes) |
| bounds | with no crop, splats outside the 0.1-99.9 percentile box (grown by half its size per side) are dropped as far outliers |
| frame | recentre on the crop, `--up x\|y\|z\|-x\|-y\|-z` (the input axis that points up; COLMAP-based captures are often `-y`) rotated to +y, scaled so the crop half-diagonal is `--size` (4) units |

Why `--select cells`: in a capture, splats grow away from the subject. A
global top-K by opacity x area then keeps only the big ground and background
splats, and the subject disappears. On the synthetic capture (`make capture`)
global top-K keeps no vase, box or table splats at all (18.0 dB against the
full original), and cells keeps all three (19.9 dB).

`tools/preview.py` takes the same options, runs the same pipeline, and writes
a comparison sheet: the full original (every splat in the crop, float
renderer) next to the pruned scene as the device renders it, at 4 orbit poses
from the fitted home distance, with the PSNR of each pose. The original keeps
its floaters, so their removal counts against the PSNR (the diff column shows
where).

```sh
python3 tools/preview.py point_cloud.ply --auto-crop --up -y --bg grey --sheet out/preview.png --scene-out out/scene.bin
# explicit configurations (a file of "LABEL: [other.ply] OPTIONS" lines) and one summary sheet;
# other .ply files (retrained runs, in their own coordinates) are registered onto the main one
# by tools/align.py, then converted in its frame; missing ones become placeholders
make sweep-plant   # tools/sweeps/plant.txt -> out/plant9a/summary.png
# sweep: one sheet per combination, the same reference renders and cameras, then a ranking
python3 tools/preview.py assets/Plant.ply --up -y --sheet out/plant/sheet.png \
    --vary importance area volume --vary max-splats 2000 3500 4900 --vary scale-boost 1.0 1.2
```

The reader takes binary PLY (either endianness) or ASCII, with LF or CRLF
headers. It ignores extra properties, comments and elements after the vertices.
Rows with any non-finite raw field are dropped. `make test` covers these cases
(`tools/test_ply_inputs.py`).

## The device scene

The app ships with `assets/plant.bin`: a real capture (`assets/Plant.ply`,
1,053,563 splats, hand-cropped in SuperSplat, not in git), merged down to 4900
Gaussians with `make plant` (`--up -y --reduce merge --max-splats 4900
--opacity-merge 1.0`), shown on black. `make BG=808080` builds the app with
another background colour, and the desktop binary and `preview.py` take `--bg`. `make`,
`make check` and `make run` use `DEVICE_SCENE` (default `assets/plant.bin`).
The tests keep the synthetic `assets/scene.bin`.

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
make run        # npx nwlink@0.0.19 install-nwa -d assets/plant.bin target/splatcalc.nwa
```

This also uses WebUSB from Node. On Linux you may need a udev rule for the
calculator, and under WSL you must pass the USB device through (for
example with `usbipd`).

## Timing on the device

The only timer apps can use is the 1 ms EADK timer. The DWT cycle counter
faults because apps run unprivileged. Single frames are therefore accurate to
about 1 ms per stage, and the bench averages 4 frames per pose.

## Layout

```
src/            C sources
  budget.h        RAM budget table (static_assert, total < 140 KB)
  platform.h      platform interface. Core code includes only this
  platform_eadk.c     device backend
  platform_desktop.c  desktop backend (writes PPM, no SDL)
  strip.c/.h      320x20 strip renderer, one u32 per pixel (the only path to the screen)
  font.c/.h       5x7 bitmap font drawn into strips
  app.c/.h        stage 0 hello-world scene (desktop test only)
  viewer.c/.h     device viewer: orbit, bench, diagnostics (platform-agnostic)
  render.c/.h     splat renderer (project, radix sort, strip frame, camera fit)
  raster.c        the device raster (packed-a)
  raster_ref.c    desktop-only reference raster (base), reported by make test
  scene_format.h  scene.bin layout (v3) and the record reader
  fpu.h           VFP conversions, exp2 polynomials; opacity_lut.h (generated)
tools/          Python: converter, preview, reference renderer, goldens, tests (see docs/FORMAT.md)
assets/         icon.png, test_scene.ply (synthetic), scene.bin (converted)
tests/          cameras.json (6 orbit poses; becomes build/gen/cameras.h), golden/ reference frames
target/         built .nwa files (not committed)
docs/           PLAN.md milestones, FORMAT.md scene.bin layout
```

## Raster

The device has one raster, **packed-a**: one u32 per pixel (T + R8G8B8
premultiplied), one load and one store per blended pixel, 24 instructions per
pixel. Each row of a splat gets its exact span (one sqrt) and its first alpha
from an exp2 polynomial; along the row alpha follows a float recurrence
(g *= r, r *= k: two multiplies, no exp per pixel). The colour blend is R and B
in one multiply under the 0x00FF00FF mask, G in another, a UQADD8 saturating
add, and one multiply for the weight (a T + 128) >> 8.
`tools/splatlib.py` (`raster_device`) is its bit-level specification. The
goldens in `tests/golden/` are the stage 9 renders, kept as a fixed reference:
`make test` needs >= 38 dB against them (it gets 41.3-44.9), and against
`tests/golden/plant/` (two poses of plant4900.bin from the current spec). The
stage 5-6 `base` raster (RGB565 running average, float d, divides) stays as a
desktop-only reference, rendered and reported by `make test` but not gated.

Bench screen (0): the scene's splat count, then one line per fitted orbit pose
(yaw, distance, visible and dropped splats, raster ms, kpx evaluated, ns per
evaluated pixel), then the mean projection, sort, raster and push times and
the fps. The poses come from the scene's own bounds, so it works on any scene.

Microbenchmark screen (Toolbox), in ns per iteration:
- alu: an LCG loop with no memory access
- rmw16 / rmw32: u16 / u32 read-modify-write over the strip buffer, per access
- stk: u16 read-modify-write over 1 KB on the stack
- flash: 32-bit reads over 64 KB of the scene
- lutR / lutF: the LCG plus one byte from a 256-B table in RAM / in flash
- udiv: the LCG plus one UDIV
- raster ns: px / row / skip: the real raster on synthetic tables: per pixel
  of a 360-px-wide splat, per row span of tall 1-2 px splats (without its
  pixels), and per table entry that misses the strip. Then the same in cycles
  at 550 MHz, with the mean span length of the row test.

Then the buffer addresses.
