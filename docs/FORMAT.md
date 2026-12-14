# scene.bin format (version 1)

Written by `tools/convert.py`, read by `tools/splatlib.py:read_scene` and, from
stage 3, by C through `src/scene_format.h`. The file is little-endian and every
section starts on a 4-byte boundary. On the device the whole file stays
read-only in flash.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `magic` = `"SPLT"` |
| 4 | 2 | `u16 version` = 1 |
| 6 | 2 | `u16 count`: number of splats (at most 65535) |
| 8 | 2 | `u16 num_dirs`: number of sort directions |
| 10 | 2 | `u16 reserved` = 0 |
| 12 | 12 | `f32 bbox_min[3]`: world bounds of the splat centres |
| 24 | 12 | `f32 bbox_max[3]` |
| 36 | 4 | `f32 cov_scale` |
| 40 | 12·D | `f32 dirs[D][3]`: unit directions, Fibonacci sphere |
| 40+12D | 24·N | splats |
| 40+12D+24N | 2·D·N | `u16 order[D][N]` |

## Splat record (24 bytes)

| Offset | Type | Field | Dequantise |
|---|---|---|---|
| 0 | `i16[3]` | `pos` | `c + pos/32767 · h` per axis, where `c = (min+max)/2` and `h = (max−min)/2` |
| 6 | `i16[6]` | `cov` (xx xy xz yy yz zz) | `cov · cov_scale` (world units squared) |
| 18 | `u16` | `rgb565` | bit replication to 8-bit, then /255 |
| 20 | `u8` | `opacity` | /255 |
| 21 | `u8[3]` | pad (0) | |

## Sort tables

`order[d]` lists all N splat indices sorted **front to back** for a camera
looking along `dirs[d]`, so ascending `dot(pos, dirs[d])` over the
*dequantised* positions. At render time the device uses the `d` with the
largest `dot(dirs[d], view_forward)`.

## Converter pipeline

1. Activation: `opacity = sigmoid(o)`, `scale = exp(s)`, normalised quaternion
   `(rot_0..3) = (w, x, y, z)`, `colour = clamp(0.5 + 0.28209479·f_dc, 0, 1)`.
2. Pruning: drops splats with non-finite fields, `opacity < 1/255`, largest
   scale below 1e-6 or above 1e4, or a zero quaternion. Then keeps the top
   `--max-splats` by `opacity · sx·sy·sz` (file order is kept).
3. `Σ = R S Sᵀ Rᵀ`. `cov_scale = max|Σᵢⱼ| / 32767` over all splats.
4. Fails if the file would exceed 2.0 MB (2,097,152 bytes).

Size: `40 + 12D + 24N + 2DN` bytes. At the defaults (N = 8000, D = 26) that is
608,352 bytes.

## Reference renderer

`tools/splatlib.py` has two renderers.

- `render()` is the ideal float renderer, used for the ORIGINAL comparison renders.
- `project_device()` + `raster_device()` is the bit-level specification of
  `src/render.c`, and the golden images come from it. It takes the nearest stored
  order and refines it with a stable insertion sort on a u16 view-depth key. Each
  table entry is 16 bytes (12.4 fixed-point centre, bfloat16 conic, u8 radius).
  The Gaussian falloff comes from a 256-entry u8 exp LUT, and transmittance is u8.
  The strip holds the running *average* colour in RGB565, which is scaled by
  coverage at the end. See the comment block above `project_device()`.
