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

## 4. Static frame on device (done)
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

## 5. Interactive orbit (done)
- Radix sort only. Scene format v2 has no direction tables; the visible table
  is 4320 entries.
- Arrows control yaw and pitch, + / - zoom, and OK resets. Motion is scaled by
  frame time.
- Frames render at 160x120 while a key is held, and at full resolution on release.
- Scene reads are alignment-proof (memcpy, `-mno-unaligned-access`). DWT is
  removed (it faults for unprivileged apps).
- The bench shows raster diagnostics: overlaps, bbox px, contributions,
  terminated px, ns/px, bbox area, and buffer addresses.

## 6. Raster performance (done)
- Raster variants can be switched at runtime (Var key), and the bench measures
  them all in one run: base, cutoff, spans, fixed, skip and blocks, plus
  blocks-ram on request. See the README.
- Microbenchmarks: ALU, strip RMW, stack RMW, and flash reads.
- Desktop, mean over 6 poses at full resolution: pixels evaluated per frame
  drop from 1.35 M (base) to 0.50 M (spans) and 0.37 M (blocks).
  - Every variant scores at least 60 dB against the goldens.
  - On x86, `fixed` is the fastest at about 2x base. The skip variants' extra
    checks cost more there than they save.
  - The M7 numbers decide which variant becomes the default.
- `cutoff` alone changes nothing in this scene. With the LUT ending at d = 9,
  alpha only rounds to 0 there for opacity < 43/255.
- Next: per-strip binning (projection appends each splat to the strips it
  touches) and fixed-point projection, then decide based on the device bench.
- Baseline frame time is 9-10ms, for an empty scene

## 7. Memory accesses per pixel (built, awaiting device bench)
- Device microbenchmarks (stage 6): RAM ~28 ns per RMW (the same for 1 KB and
  25 KB, so it behaves uncached), flash ~54 ns, ALU ~7 ns per iteration.
  RAM code faults, so it was removed. skip and blocks were removed too: their
  checks cost more reads than they save.
- One 25.6 KB strip buffer of u32 (320x20); tbuf is gone. The visible table
  grows to 4960.
- packed-a and packed-b: T + R8G8B8 in one word, and exp as 2^-y (shift +
  quadratic). Inner loop: 1 ldr + 1 str per blended pixel, 0 for pixels past
  the cutoff, nothing re-read from the table.
- Gate: packed-b passes (38.34 dB min). packed-a is 37.97 on `close`. Both are
  3-3.5 dB closer to the float original than the goldens, which accumulate
  in RGB565.

## 8. Cleanup, then a real scene (built, awaiting a real capture and the device bench)
- The goldens now come from an 8-bit premultiplied front-to-back reference in
  splatlib (packed-a's encoding), and the gate is back at >= 38 dB. packed-a
  scores 53-71 dB, and the quantised scene is 42-47 dB from the float
  original (it was 38-46).
- packed-a is the only device raster, and the runtime switch is gone. fixed,
  packed-b, spans and cutoff were deleted. `base` is a desktop-only reference
  (`raster_ref.c`), reported by `make test` but not gated. `raster_packed` is
  `noinline`: with one raster, LTO inlined it into render_frame, and the
  pixel loop started reloading two values from the stack. The disassembly now
  matches stage 7 exactly (1 ldr + 1 str).
- The bench renders 6 fitted orbit poses, so it works on any scene. The
  microbenchmarks moved to the Toolbox key. The readout shows visible / total
  splats.
- The default camera is fitted to the scene bounds (`render_fit_distance`,
  matched by `splatlib.fit_distance`).
- Converter for real captures: crop (box, sphere or auto), `--up`, recentre
  and scale, floater filters, and a budget by opacity x area. A global top-K
  deleted the subject of the synthetic capture, so the default takes the
  budget round-robin over voxel cells. Plus `--scale-boost`, `preview.py`
  sheets, and `make capture`.
- `make test` also runs `tools/test_convert.py`: a synthetic capture-like
  scene is converted, each filter is checked against planted labels, and the
  C render at the fitted camera is checked against splatlib.
- Next: a real capture, then the device bench on it.

## 8b. First real scene: Plant.ply (built, awaiting the device bench)
- `assets/Plant.ply` (LichtFeld export, hand-cropped in SuperSplat): 1,053,563 splats, SH
  degree 3, already normalised quaternions, opacity pre-pruned at ~0.04, no NaNs, no huge
  splats. Up axis is -y (with +y the plant hangs upside down).
- Counts: sanity 1,051,613 (-1,950 collapsed, sigma < 1e-7), bounds 1,051,613, opacity
  1,042,319, scale 1,042,319, isolated 1,042,289, budget 4,900.
- `--importance area|volume` (area = the existing score, opacity x sigma1 sigma2; volume
  adds sigma3, as before stage 8). Sweep with `preview.py --vary`, mean PSNR vs the full
  original over 4 poses:

  | importance | max-splats | boost 1.0 | boost 1.2 |
  |---|---|---|---|
  | area | 2000 | 22.35 | 22.58 |
  | area | 3500 | 22.92 | 23.18 |
  | area | 4900 | 23.29 | **23.57** |
  | volume | 2000 | 22.00 | 22.17 |
  | volume | 3500 | 22.55 | 22.74 |
  | volume | 4900 | 22.87 | 23.08 |

  Area wins at every point and looks better too (solid leaves, a denser pot). Device scene:
  area, 4900, x1.2 (`assets/plant.bin`, `make plant`). All 12 renders are dim and
  see-through next to the original: 0.5% of the splats, median sigma 0.004, leave gaps.
- The real file broke nothing, but a probe of PLY variants did. Fixed: big-endian, ASCII
  and CRLF headers (tracebacks before); far outlier positions with no --crop (they set the
  frame and collapsed the quantisation; now a padded percentile box drops them); +inf
  opacity logits passed as opacity 1 (finiteness is now judged on raw fields); load errors
  are clean `error:` messages. Covered by `tools/test_ply_inputs.py` in make test.
- Next: the device bench on plant.bin; then fill the gaps (larger boosts, opacity
  compensation, or merging neighbours instead of dropping them).

## 9a. Quality without retraining (built, awaiting the device bench)
- `--reduce merge` (prune stays the default): numpy mini-batch k-means, since there is
  no sklearn here, on position / crop diagonal plus 0.02 x RGB, into 4900 clusters
  (median 206 splats each, 35 s for the plant). Then moment matching: w = alpha x
  sigma1 sigma2, mean, covariance (members' covariance plus spread), colour, and
  opacity = min(1 - prod(1 - alpha), 0.99) x `--opacity-merge`. Deterministic (seeded).
- `--bg`: background composited where transmittance remains (C + T x bg), in splatlib's
  spec and in the C strip finalise. The packed inner loop is untouched. `make BG=RRGGBB`
  for the device, `--bg` for the desktop binary and preview.py. Default black: the
  goldens are unchanged.
- `preview.py --config/--configs`: explicit configurations, other .ply files converted in
  the reference's frame (`build(frame_from=...)`, after `tools/align.py` registers them onto
  it: a retrained run has its own coordinates), placeholders for missing files, and
  one `--summary` sheet. `make sweep-plant` runs `tools/sweeps/plant.txt`.
- Plant.ply at 4900 splats, mean PSNR vs the full original over 4 poses (each background
  against the original on the same background):

  | configuration | black | grey |
  |---|---|---|
  | prune (8b: area, x1.2) | 23.57 | 24.44 |
  | merge, opacity x0.7 | 28.16 | 27.90 |
  | merge, opacity x0.85 | 28.78 | 28.58 |
  | merge, opacity x1.0 | **29.26** | 29.07 |
  | retrained, 4900 cap (assets/plant4900.ply) | 25.65 | 24.14 |
  | retrained, 10k cap, merged to 4900 | 25.59 | |
  | retrained, 10k cap, pruned to 4900 | 24.92 | |

  Merge is +5.7 dB, and visibly so: solid leaves and pot instead of speckle. Grey helps
  prune (its holes are in the bright leaves) but not merge. Merge's remaining gaps are in
  the dark pot, where grey shows see-through holes that black hides. Device scene:
  merge, opacity 1.0, black. It is also cheaper to draw: about 230 k pixels evaluated
  per frame on the desktop, against 396 k for prune.
- Next: the device bench; the retrained capped captures in the same sweep. Opacity-merge
  above 1 would only hit the 0.99 clamp, so the next knobs are the cluster count per
  region and the colour weight.
- Retrained 4900-splat run (LichtFeld, "mrnf", 30k iterations): trained in another
  coordinate system (up is -x there; `tools/align.py` finds scale 0.96 and a 94 degree rotation,
  best start 0.066 vs 0.140 for the next). Registered, it lines up with the original (the
  difference image is edge outlines only). Sharpest leaves of any 4900-splat scene, but the pot
  is soft and see-through, and the white paper under the pot is missing. It also costs about
  20% more raster time than the merge. Merge stays the device scene.
- Retrained 10k run: registered the same way (scale 0.96, 50 degrees). Merging it to 4900 (median 2
  splats per cluster) beats pruning it, but neither beats merging the full capture. Both
  retrained runs ship as alternative device scenes (`make plant-retrained`,
  `convert.py --align-to`); plant.bin stays the default.

## 10. Speed on the real scene (built, awaiting the device bench)
Bench scene: `assets/plant4900.bin`. Device before (stage 9, v2): projection ~10 ms
(~1,100 cycles per splat), raster 76-97 ms, 160-185 ns/px, 400-600 kpx/frame.

- Format v3 (`docs/FORMAT.md`): one position scale (folded into the camera), float16
  covariances (`vcvtb/vcvtt`), alpha <= 252, and `r3` (3D cutoff radius) per splat.
  Records are read as 6 aligned words with funnel shifts (no memcpy to the stack),
  with a prefetch 4 records ahead.
- Projection: all view constants folded before the loop; per kept splat 242
  instructions, 2 divides (1/z, 1/det), 1 sqrt, no eigenvalues. The screen extents are
  the conic's exact box, sqrt(dcut a) and sqrt(dcut c). An off-screen splat is culled
  from r3 before Σ is decoded. The entry goes out as 4 word stores, and the table
  length lives in a register (it used to be a RAM store per splat). Estimate ~350-450
  cycles per splat with flash, so ~2-3 ms for 4900; target < 4 ms.
- Raster pixel loop: **24 instructions** (stage 9: ~47), 1 load + 1 store, no stack.
  Alpha follows a float recurrence along the row (g *= r, r *= k). R and B are blended
  in one multiply under 0x00FF00FF, G in another, with UQADD8 and T -= wq in one
  sub. The weight is (a T + 128) >> 8, with alpha in 1/256 units, so no divide by 255.
- Per row span: ~85 instructions besides its pixels (23 for the exact span: one
  vsqrt, vcvtm/vcvtp; 32 for the first alpha: degree-4 exp2; 24 for the recurrence
  when the span is longer than 1 px; 5 for the loop), about 100 cycles. The microbench
  screen measures it on the device (`raster ns: px / row / skip`, and in cycles).
- Strips: each strip compacts the sorted list in place (an entry is kept while it has
  rows below), and an entry is skipped on its first word alone.
- Cutoff: the raster stops where alpha falls below 2/256 (1/256 moves a channel at most
  one level). Spans are ~10% shorter, and against the old goldens PSNR goes up
  (41.3 -> 43.1 dB). Entries whose bfloat16 conic rounds to not positive definite
  are skipped (spec and C agree; one needle per plant pose drew a streak before).
- Gate: C vs the stage 9 goldens min 43.11 dB (kept as a fixed reference); new
  `tests/golden/plant/` (two poses of plant4900.bin from the spec, `make plant-goldens`):
  C vs spec 66.5-81.3 dB.
- Desktop counters, 6 bench poses (yaw 30 + 60k, pitch 20, fitted), plant4900:
  px evaluated 527 k -> 449 k (-15%), overlaps 9165 -> 8454, 60 k row spans/frame
  (7.4 px each). Desktop x86 times barely move (caches, fast float): the device bench decides.
- Device bench: `out/bench/splatcalc_before.nwa` with `out/bench/plant4900_v2.bin`
  vs `make run DEVICE_SCENE=assets/plant4900.bin`.
