# scene.bin format (version 2)

Written by `tools/convert.py`, read by `tools/splatlib.py:read_scene` and by C
through `src/scene_format.h`. The file is little-endian. On the device it is
the app's NWA external data and stays read-only in flash. **It may be at any
alignment** (the installer does not align it), so the C side reads it only
with `memcpy`: `splt_read_header()` copies the header and `splt_read_splat()`
copies one record. The device is also built with `-mno-unaligned-access`.

Version 1 also stored sort directions and per-direction sort tables. Version 2
drops them, because the device sorts every frame with a radix sort.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `magic` = `"SPLT"` |
| 4 | 2 | `u16 version` = 2 |
| 6 | 2 | `u16 count`: number of splats (at most 65535) |
| 8 | 12 | `f32 bbox_min[3]`: world bounds of the splat centres |
| 20 | 12 | `f32 bbox_max[3]` |
| 32 | 4 | `f32 cov_scale` |
| 36 | 24·N | splats |

Size: `36 + 24N` bytes. At the default `--max-splats 8000` that is 192,036
bytes. The converter fails if the file would exceed 2.0 MB.

## Splat record (24 bytes)

| Offset | Type | Field | Dequantise |
|---|---|---|---|
| 0 | `i16[3]` | `pos` | `c + pos/32767 · h` per axis, where `c = (min+max)/2` and `h = (max−min)/2` |
| 6 | `i16[6]` | `cov` (xx xy xz yy yz zz) | `cov · cov_scale` (world units squared) |
| 18 | `u16` | `rgb565` | bit replication to 8-bit, then /255 |
| 20 | `u8` | `opacity` | /255 |
| 21 | `u8[3]` | pad (0) | |

The file order of the splats matters: splats with equal depth keys are drawn
in file order.

## Converter pipeline

1. Activation: `opacity = sigmoid(o)`, `scale = exp(s)`, normalised quaternion
   `(rot_0..3) = (w, x, y, z)`, `colour = clamp(0.5 + 0.28209479·f_dc, 0, 1)`.
2. Pruning: drops splats with non-finite fields, `opacity < 1/255`, largest
   scale below 1e-6 or above 1e4, or a zero quaternion. Then keeps the top
   `--max-splats` by `opacity · sx·sy·sz` (file order is kept).
3. `Σ = R S Sᵀ Rᵀ`. `cov_scale = max|Σᵢⱼ| / 32767` over all splats.

## Reference renderer

`tools/splatlib.py` has two renderers.

- `render()` is the ideal float renderer, used for the ORIGINAL comparison
  renders. It uses an exact per-view depth sort.
- `project_device()` + `raster_device()` is the bit-level specification of
  `src/render.c`, and the golden images come from it:
  - It walks the splats in file order into a table of at most `TABLE_MAX`
    entries (the rest are dropped).
  - It sorts stably by a u16 view-depth key, as the C LSD radix sort does.
  - Each table entry is 16 bytes: 12.4 fixed-point centre, bfloat16 conic and
    u8 radius.
  - The Gaussian falloff comes from a 256-entry u8 exp LUT, and transmittance is u8.
  - The strip holds the running *average* colour in RGB565, which is scaled by
    coverage at the end.
  - `scale=2` renders at 160x120 with the focal length halved, then
    pixel-doubles (the interactive path).

  See the comment block above `project_device()`.
