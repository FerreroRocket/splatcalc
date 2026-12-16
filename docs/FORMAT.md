# scene.bin format (version 3)

Written by `tools/convert.py`, read by `tools/splatlib.py:read_scene` and by C
through `src/scene_format.h`. The file is little-endian. On the device it is
the app's NWA external data and stays read-only in flash. **It may be at any
alignment** (the installer does not align it). The C side copies the header
with `memcpy` and reads records as 6 aligned words (`splt_read_words()`: all
records share the file's misalignment, so a misaligned file costs one extra
word and funnel shifts, never an unaligned access). The device is also built
with `-mno-unaligned-access`.

Version 1 also stored sort directions and per-direction sort tables. Version 2
dropped them (the device sorts every frame). Version 3 (stage 10) moves
view-independent work into the converter: one position scale for all axes
(folded into the camera), covariances as float16 (one conversion instruction
each on the device), alpha clamped to 252, and `r3`, a per-splat 3D cutoff
radius for an early cull before the covariance is touched.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | `magic` = `"SPLT"` |
| 4 | 2 | `u16 version` = 2 |
| 6 | 2 | `u16 count`: number of splats (at most 65535) |
| 8 | 12 | `f32 bbox_min[3]`: world bounds of the splat centres |
| 20 | 12 | `f32 bbox_max[3]` |
| 32 | 4 | `f32 cov_scale` |
| 36 | 12 | `f32 pos_offset[3]`: the bbox centre |
| 48 | 4 | `f32 pos_scale`: one scale for all three axes |
| 52 | 24·N | splats |

Size: `52 + 24N` bytes. At 4900 splats that is 117,652 bytes. The converter
fails if the file would exceed 2.0 MB.

## Splat record (24 bytes)

| Offset | Type | Field | Dequantise |
|---|---|---|---|
| 0 | `i16[3]` | `pos` | `pos_offset + pos · pos_scale` |
| 6 | `f16[6]` | `cov` (xx xy xz yy yz zz) | `cov · cov_scale` (world units squared; the largest entry is stored as 2^14) |
| 18 | `u16` | `rgb565` | bit replication to 8-bit, then /255 |
| 20 | `u8` | `alpha` | /255 (at most 252) |
| 21 | `u8` | pad (0) | |
| 22 | `f16` | `r3` | world units: at least `sqrt(DCUT[alpha] · λmax(Σ))`, rounded up |

`DCUT[A]` is the Mahalanobis distance (squared) where the device's alpha
rounds to 0 (`src/opacity_lut.h`, from `tools/gen_opacity_lut.py`). Outside
the sphere of radius `r3` around the centre the splat draws nothing, so the
device culls a splat whose sphere misses the view without decoding Σ.

The file order of the splats matters: splats with equal depth keys are drawn
in file order.

## Converter pipeline

`tools/convert.py` (options in the README). The input is a standard 3DGS
`.ply`: `x y z`, `f_dc_0..2`, `opacity`, `scale_0..2`, `rot_0..3`, and any
`f_rest_*` (SH degree 0-3; only the DC term is used).

1. Activation: `opacity = sigmoid(o)`, `scale = exp(s)`, normalised quaternion
   `(rot_0..3) = (w, x, y, z)`, `colour = clamp(0.5 + 0.28209479·f_dc, 0, 1)`.
2. Sanity: drops rows with any non-finite raw field (before activation,
   which hides damage: sigmoid(+inf) = 1), largest scale below 1e-7 or above
   1e4, and zero quaternions.
3. Crop, in input coordinates: a box, a sphere, or `--auto-crop`'s
   opacity-weighted percentile box. With none, the 0.1-99.9 percentile box
   grown by half its size per side (drops only far outliers). Its centre and diagonal set the frame and
   the floater thresholds.
4. Floaters: opacity, largest sigma versus the crop diagonal, and isolation
   (neighbours among the opaque splats in a 3x3x3 voxel block).
5. Budget, `--reduce merge`: mini-batch k-means (numpy; the sklearn MiniBatchKMeans
   update) on [position / crop diagonal, `--merge-colour` · RGB] into `--max-splats`
   clusters. Each cluster becomes one Gaussian with weights w = α·σ₁σ₂:
   μ = Σwμᵢ/W, Σ = Σwᵢ(Σᵢ + (μᵢ−μ)(μᵢ−μ)ᵀ)/W, colour = Σwcᵢ/W, and
   α = min(1 − Π(1−αᵢ), 0.99) · `--opacity-merge`. Empty clusters are dropped.
   Budget, `--reduce prune` (default): importance = opacity · σ₁σ₂ (the two largest axes, `--importance
   area`) or opacity · σ₁σ₂σ₃ (`volume`). Selected
   best-first round-robin over voxel cells (default) or as a global top-K.
   File order is kept.
6. Scale boost, then the frame: `p' = k·R·(p − crop centre)` and
   `Σ' = k²·R Σ Rᵀ`, with R taking `--up` to +y and k = `--size` / (crop
   half-diagonal).
7. `Σ = R S Sᵀ Rᵀ`. `cov_scale = max|Σᵢⱼ| / 16384` over all splats. The
   bbox is the kept splats' centres; `pos_offset` its centre and
   `pos_scale = max|p − pos_offset| / 32767`. Then `r3` from the quantised Σ.

## Reference renderer

`tools/splatlib.py` has two renderers.

- `render()` is the ideal float renderer, used for the ORIGINAL comparison
  renders. It uses an exact per-view depth sort.
- `project_device()` + `raster_device()` is the bit-level specification of
  `src/render.c`, and the golden images come from it:
  - It walks the splats in file order into a table of at most `TABLE_MAX`
    entries (the rest are dropped).
  - It sorts stably by a u16 view-depth key, as the C LSD radix sort does.
  - Each table entry is 16 bytes: 12.4 fixed-point centre, the bfloat16
    conic pre-scaled by `0.5 log2 e` (so alpha is a power of 2 of it), u8
    alpha and u8 row radius `ry`. The first word (y, ry, alpha) is all a
    strip needs to skip an entry.
  - The screen extents are exact for the conic: `sqrt(DCUT · Σ'xx)` and
    `sqrt(DCUT · Σ'yy)`, where alpha rounds to 0.
  - Each pixel is one u32: u8 transmittance plus premultiplied R8G8B8,
    blended front to back with a saturating add (packed-a). Alpha in 1/256
    units is `rint(2^(log2a − dL))`, with dL the scaled Mahalanobis distance
    and `log2a = log2(A · 256/255)`; the blend weight is `(a T + 128) >> 8`.
  - The background (default black) is added at the end: C + (T·bg + 127) / 255
    per channel, clamped to 255.
  - `scale=2` renders at 160x120 with the focal length halved, then
    pixel-doubles (the interactive path).

  See the comment block above `project_device()`.
