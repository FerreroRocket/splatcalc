#!/usr/bin/env python3
"""Convert a 3DGS .ply (SH degree 0-3, DC colour only) into SplatCalc's scene.bin.

Pipeline (see docs/FORMAT.md), printing the splat count before and after each step:
  1. sanity     drop non-finite fields, degenerate scales, zero quaternions
  2. crop       --crop box or sphere, or --auto-crop, in INPUT coordinates
  3. floaters   --min-opacity, --max-scale (fraction of the crop diagonal),
                --min-neighbours (isolated splats, voxel-grid neighbour count)
  4. budget     --reduce prune: keep --max-splats by importance = opacity x
                projected area (--importance area) or volume, best first in
                every voxel cell (--select cells) or globally.
                --reduce merge: k-means into --max-splats clusters, each merged
                into one Gaussian by moment matching
  5. boost      --scale-boost enlarges the survivors to fill pruning holes
  6. frame      recentre on the crop, rotate --up to +y, scale to --size
  7. quantise   scene.bin v3 (docs/FORMAT.md)

Usage:
  python3 tools/convert.py input.ply [-o assets/scene.bin] [--max-splats 4500]
      [--crop X0 Y0 Z0 X1 Y1 Z1 | --crop CX CY CZ R | --auto-crop [PCT]]
      [--up -y] [--min-opacity 0.05] [--max-scale 0.05] [--min-neighbours 3]
      [--select cells|global] [--reduce prune|merge] [--opacity-merge 1.0]
      [--scale-boost 1.0] [--size 4] [--align-to original.ply]
"""
import argparse
import struct
import sys
import time
from pathlib import Path

import numpy as np

from splatlib import (A_MAX, DCUT, HEADER_FMT, MAGIC, Q, SPLAT_DTYPE, VERSION, activate,
                      cov_from6, cov_to6, covariance, read_ply, rgb565_encode)

MAX_FILE_BYTES = 2 * 1024 * 1024
MIN_SCALE = 1e-7       # a splat whose largest axis is smaller than this is degenerate
MAX_SCALE = 1e4
VISIBLE_LIMIT = 4960   # splatlib.TABLE_MAX: more than this per frame are dropped
NEEDED = ["x", "y", "z", "f_dc_0", "f_dc_1", "f_dc_2", "opacity",
          "scale_0", "scale_1", "scale_2", "rot_0", "rot_1", "rot_2", "rot_3"]
SH_DEGREE = {0: 0, 9: 1, 24: 2, 45: 3}   # number of f_rest_* fields -> degree

# --up AXIS: a proper rotation taking that input axis to +y (the orbit's up).
UP_ROT = {
    "y": np.eye(3),
    "-y": np.diag([1.0, -1.0, -1.0]),                          # 180 deg about x
    "z": np.array([[1.0, 0, 0], [0, 0, 1], [0, -1, 0]]),       # -90 deg about x
    "-z": np.array([[1.0, 0, 0], [0, 0, -1], [0, 1, 0]]),      # +90 deg about x
    "x": np.array([[0, -1.0, 0], [1, 0, 0], [0, 0, 1]]),       # +90 deg about z
    "-x": np.array([[0, 1.0, 0], [-1, 0, 0], [0, 0, 1]]),      # -90 deg about z
}
for _name, _rot in UP_ROT.items():
    _axis = np.eye(3)["xyz".index(_name[-1])] * (-1 if _name.startswith("-") else 1)
    assert np.allclose(_rot @ _axis, [0, 1, 0]) and np.isclose(np.linalg.det(_rot), 1)


def add_args(ap, input_optional=False):
    """The pipeline options, shared with tools/preview.py."""
    ap.add_argument("input", nargs="?" if input_optional else None,
                    help="3DGS .ply (binary or ASCII)")
    ap.add_argument("--max-splats", type=int, default=4500,
                    help=f"keep this many (default 4500, under the {VISIBLE_LIMIT} visible limit)")
    crop = ap.add_mutually_exclusive_group()
    crop.add_argument("--crop", type=float, nargs="+", metavar="V",
                      help="box X0 Y0 Z0 X1 Y1 Z1, or sphere CX CY CZ R (input coordinates)")
    crop.add_argument("--auto-crop", type=float, nargs="?", const=80.0, metavar="PCT",
                      help="box holding the central PCT%% (default 80) of the opacity-weighted "
                           "positions per axis, padded by --crop-pad")
    ap.add_argument("--crop-pad", type=float, default=0.15,
                    help="--auto-crop: grow the box by this fraction of its size per side")
    ap.add_argument("--up", choices=sorted(UP_ROT), default="y",
                    help="input axis that points up (3DGS / COLMAP captures are often -y)")
    ap.add_argument("--min-opacity", type=float, default=0.05)
    ap.add_argument("--max-scale", type=float, default=0.05, metavar="FRAC",
                    help="drop splats whose largest sigma exceeds FRAC x the crop diagonal")
    ap.add_argument("--min-neighbours", type=int, default=3,
                    help="drop splats with fewer neighbours within --neighbour-cell (0 = off)")
    ap.add_argument("--neighbour-cell", type=float, default=0.01, metavar="FRAC",
                    help="neighbour search: 3x3x3 voxels of FRAC x the crop diagonal "
                         "(at least 2 median splat sigmas)")
    ap.add_argument("--importance", choices=["area", "volume"], default="area",
                    help="budget score: opacity x sigma1 sigma2 (the two largest axes, keeps "
                         "thin leaves and petals) or opacity x sigma1 sigma2 sigma3 (volume)")
    ap.add_argument("--select", choices=["cells", "global"], default="cells",
                    help="budget: 'global' keeps the top --max-splats by importance; 'cells' "
                         "(default) takes them round-robin over voxel cells, so small-splat "
                         "detail is not all traded for big background splats")
    ap.add_argument("--select-cells", type=float, default=32.0, metavar="N",
                    help="--select cells: cell size = crop diagonal / N")
    ap.add_argument("--reduce", choices=["prune", "merge"], default="prune",
                    help="budget: keep --max-splats of the splats (prune), or cluster them "
                         "into --max-splats clusters and merge each into one Gaussian (merge)")
    ap.add_argument("--opacity-merge", type=float, default=1.0, metavar="F",
                    help="merge: scale each merged opacity (1 - prod(1 - alpha), <= 0.99) by F")
    ap.add_argument("--merge-colour", type=float, default=0.02, metavar="W",
                    help="merge: k-means features are position / crop diagonal and W x RGB")
    ap.add_argument("--kmeans-iters", type=int, default=200,
                    help="merge: mini-batch k-means iterations (batches of 8192)")
    ap.add_argument("--seed", type=int, default=0, help="merge: k-means seed")
    ap.add_argument("--scale-boost", type=float, default=1.0,
                    help="multiply the kept splats' scales (1.0-1.3 fills pruning holes)")
    ap.add_argument("--size", type=float, default=4.0,
                    help="scale the scene so the crop half-diagonal is SIZE units "
                         "(the renderer's near plane is 0.2 units); 0 keeps the input units")


def parse_args(ap, argv=None):
    """ap.parse_args, but "--up -y" also works (argparse alone reads -y as an option)."""
    argv = list(sys.argv[1:] if argv is None else argv)
    for i in range(len(argv) - 1):
        if argv[i] == "--up" and argv[i + 1] in UP_ROT:
            argv[i:i + 2] = [f"--up={argv[i + 1]}", ""]
    return ap.parse_args([a for a in argv if a != ""])


def check_args(args):
    if not 1 <= args.max_splats <= 65535:
        sys.exit("error: --max-splats must be 1..65535 (indices are u16)")
    if args.crop is not None and len(args.crop) not in (4, 6):
        sys.exit("error: --crop takes 6 values (box) or 4 (sphere centre + radius)")
    if args.crop is not None and len(args.crop) == 6 and np.any(np.array(args.crop[3:]) <= args.crop[:3]):
        sys.exit("error: --crop box needs X0 < X1, Y0 < Y1, Z0 < Z1")
    if args.crop is not None and len(args.crop) == 4 and args.crop[3] <= 0:
        sys.exit("error: --crop sphere radius must be > 0")
    if args.auto_crop is not None and not 1 <= args.auto_crop <= 100:
        sys.exit("error: --auto-crop PCT must be 1..100")
    if not 0 < args.opacity_merge <= 1:
        sys.exit("error: --opacity-merge must be in (0, 1]")
    if not 0.25 <= args.scale_boost <= 4:
        sys.exit("error: --scale-boost must be 0.25..4")


def load(path, log=print):
    """Read only the fields the converter needs and activate them."""
    try:
        ply = read_ply(path, fields=NEEDED)
    except (OSError, ValueError) as e:
        sys.exit(f"error: {e}")
    names = ply.pop("_names")
    missing = [f for f in NEEDED if f not in names]
    if missing:
        sys.exit(f"error: {path} is not a 3DGS splat file: missing {', '.join(missing)}")
    n_rest = sum(1 for f in names if f.startswith("f_rest_"))
    degree = SH_DEGREE.get(n_rest)
    # Judge finiteness on the raw fields: activation hides some damage
    # (sigmoid(+inf) = 1 is a "valid" opacity).
    raw_finite = np.all([np.isfinite(ply[f]) for f in NEEDED], axis=0)
    act = activate(ply)
    act["raw_finite"] = raw_finite
    sh = f"SH degree {degree}" if degree is not None else f"{n_rest} f_rest fields (non-standard)"
    log(f"{'input':<14} {len(act['opacity']):>9} splats  {path} ({sh}; DC colour only)")
    act["sh_degree"] = degree
    return act


def weighted_percentile(x, w, q):
    """q in [0, 100]: the smallest x whose cumulative weight reaches q%."""
    order = np.argsort(x, kind="stable")
    cw = np.cumsum(w[order])
    i = np.searchsorted(cw, q / 100.0 * cw[-1])
    return x[order][min(i, len(x) - 1)]


def crop_region(args, pos, opacity):
    """Returns (inside mask, centre, diagonal, description)."""
    if args.crop is not None and len(args.crop) == 6:
        lo, hi = np.array(args.crop[:3]), np.array(args.crop[3:])
        inside = np.all((pos >= lo) & (pos <= hi), axis=1)
        return inside, (lo + hi) / 2, float(np.linalg.norm(hi - lo)), f"box {lo.tolist()} {hi.tolist()}"
    if args.crop is not None:
        c, r = np.array(args.crop[:3]), args.crop[3]
        inside = np.sum((pos - c) ** 2, axis=1) <= r * r
        return inside, c, 2.0 * r, f"sphere {c.tolist()} r {r:g}"
    if args.auto_crop is not None:
        tail = (100.0 - args.auto_crop) / 2
        lo = np.array([weighted_percentile(pos[:, i], opacity, tail) for i in range(3)])
        hi = np.array([weighted_percentile(pos[:, i], opacity, 100 - tail) for i in range(3)])
        pad = (hi - lo) * args.crop_pad
        lo, hi = lo - pad, hi + pad
        inside = np.all((pos >= lo) & (pos <= hi), axis=1)
        return (inside, (lo + hi) / 2, float(np.linalg.norm(hi - lo)),
                f"auto {args.auto_crop:g}%: box {np.round(lo, 3).tolist()} {np.round(hi, 3).tolist()}")
    # No crop given: the 0.1-99.9 percentile box, grown by half its size per
    # side. A hand-cropped scene keeps everything; a few stray splats far
    # away (which would otherwise set the frame, the floater thresholds and
    # the quantisation range) are dropped.
    lo, hi = np.percentile(pos, 0.1, axis=0), np.percentile(pos, 99.9, axis=0)
    pad = 0.5 * np.maximum(hi - lo, 1e-9)
    lo, hi = lo - pad, hi + pad
    inside = np.all((pos >= lo) & (pos <= hi), axis=1)
    lo, hi = pos[inside].min(axis=0), pos[inside].max(axis=0)
    return inside, (lo + hi) / 2, float(np.linalg.norm(hi - lo)), "bounds (no --crop): far outliers only"


def neighbour_counts(points, support, cell):
    """For each point, how many support points lie in its 3x3x3 block of
    voxels of size cell (a cheap stand-in for a radius search, no scipy).
    The points must lie inside the support's bounding box."""
    origin = support.min(axis=0) - cell          # every voxel index >= 1
    dims = np.floor((support.max(axis=0) - origin) / cell).astype(np.int64) + 2

    def encode(p):
        v = np.floor((p - origin) / cell).astype(np.int64)
        return (v[:, 0] * dims[1] + v[:, 1]) * dims[2] + v[:, 2]

    uniq, counts = np.unique(encode(support), return_counts=True)
    kp = encode(points)
    total = np.zeros(len(points), np.int64)
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for dz in (-1, 0, 1):
                k = kp + (dx * dims[1] + dy) * dims[2] + dz
                i = np.clip(np.searchsorted(uniq, k), 0, len(uniq) - 1)
                total += np.where(uniq[i] == k, counts[i], 0)
    return total


def voxel_keys(pos, cell):
    v = np.floor((pos - pos.min(axis=0)) / cell).astype(np.int64)
    dims = v.max(axis=0) + 1
    return (v[:, 0] * dims[1] + v[:, 1]) * dims[2] + v[:, 2]


def cell_round_robin(pos, importance, cell):
    """Selection order: every occupied voxel's most important splat first,
    then every voxel's second, and so on (ties by importance). Plain top-K by
    opacity x area keeps only the biggest splats, which in a capture are the
    background and ground around the subject, and drops the subject (its
    splats are small) entirely; this keeps every region represented."""
    key = voxel_keys(pos, cell)
    order = np.lexsort((-importance, key))          # by cell, best first
    k = key[order]
    start = np.r_[0, np.nonzero(np.diff(k))[0] + 1]
    rank = np.empty(len(pos), np.int64)
    rank[order] = np.arange(len(k)) - np.repeat(start, np.diff(np.r_[start, len(k)]))
    return np.lexsort((-importance, rank))


def _nearest(X, C, C2):
    """Index of the nearest centre for each row of X (squared distance via matmul)."""
    return np.argmin(C2[None, :] - 2.0 * (X @ C.T), axis=1)


def minibatch_kmeans(X, k, iters, rng, batch=8192, log=print):
    """Mini-batch k-means (Sculley 2010; the update sklearn's MiniBatchKMeans
    uses: each centre moves to the running mean of every sample it has won).
    Centres that win nothing for 20 iterations are reseeded on random samples.
    Returns the labels of every row of X (assigned in chunks: X can be 1M rows)."""
    n = len(X)
    k = min(k, n)
    C = X[rng.choice(n, k, replace=False)].copy()
    counts = np.zeros(k)
    last_win = np.zeros(k, np.int64)
    for it in range(iters):
        b = X[rng.integers(0, n, min(batch, n))]
        lab = _nearest(b, C, np.einsum("ij,ij->i", C, C))
        m = np.bincount(lab, minlength=k).astype(np.float64)
        sums = np.zeros_like(C, dtype=np.float64)
        np.add.at(sums, lab, b)
        won = m > 0
        counts[won] += m[won]
        C[won] = C[won] + (sums[won] - m[won, None] * C[won]) / counts[won, None]
        last_win[won] = it
        dead = np.nonzero(it - last_win >= 20)[0]
        if len(dead):
            C[dead] = X[rng.integers(0, n, len(dead))]
            counts[dead] = 0
            last_win[dead] = it
    C2 = np.einsum("ij,ij->i", C, C)
    labels = np.empty(n, np.int64)
    for i in range(0, n, 4096):
        labels[i:i + 4096] = _nearest(X[i:i + 4096], C, C2)
    return labels


_CLUSTERS = {}   # cache: the opacity-merge factor does not change the clustering


def merge_clusters(pos, cov, color, alpha, area, labels, opacity_merge):
    """Moment-matched merge of every cluster into one Gaussian. Weights
    w = alpha x area; mean = sum w mu / W; covariance = sum w (Sigma + d d^T) / W
    with d = mu_i - mean; colour = sum w c / W; opacity = min(1 - prod(1 - alpha),
    0.99) x opacity_merge. Empty clusters are dropped. Returns (pos, cov, color,
    opacity) per cluster."""
    k = int(labels.max()) + 1
    w = alpha * area
    W = np.bincount(labels, w, k)
    live = W > 0
    W = np.where(live, W, 1.0)
    mean = np.stack([np.bincount(labels, w * pos[:, i], k) for i in range(3)], 1) / W[:, None]
    col = np.stack([np.bincount(labels, w * color[:, i], k) for i in range(3)], 1) / W[:, None]
    d = pos - mean[labels]
    out = np.zeros((k, 3, 3))
    for i in range(3):
        for j in range(i, 3):
            v = np.bincount(labels, w * (cov[:, i, j] + d[:, i] * d[:, j]), k) / W
            out[:, i, j] = out[:, j, i] = v
    logt = np.bincount(labels, np.log1p(-np.minimum(alpha, 1 - 1e-7)), k)
    op = np.minimum(1.0 - np.exp(logt), 0.99) * opacity_merge
    return mean[live], out[live], col[live], op[live]


def build(args, log=print, act=None, frame_from=None):
    """Runs the pipeline. Returns a dict with
      blob      the scene.bin bytes
      kept      indices (into the input .ply) of the splats written, file order
      cropped   indices of every sane splat inside the crop (the "full original")
      frame     frame(pos, cov) maps input positions / covariances to the output frame
      act       the activated input (pass it back in to skip reloading the .ply)
      centre, diag  the crop's centre and diagonal (input units)
    frame_from: another build()'s result; its centre and diagonal set this
    build's frame and floater thresholds (to compare captures of one scene)."""
    check_args(args)
    if act is None:
        act = load(args.input, log)
    n_in = len(act["opacity"])

    def step(name, before, after, extra=""):
        log(f"{name:<14} {before:>9} -> {after:<9} ({after - before:+d})"
            + (f"  {extra}" if extra else ""))

    # 1. sanity
    finite = act["raw_finite"].copy()
    for k in ("pos", "color", "scale", "quat"):
        finite &= np.all(np.isfinite(act[k].reshape(n_in, -1)), axis=1)
    finite &= np.isfinite(act["opacity"])
    smax = np.where(finite, act["scale"].max(axis=1), 0)
    sane = finite & (smax >= MIN_SCALE) & (smax <= MAX_SCALE) & (act["quat_norm"] > 1e-8)
    idx = np.nonzero(sane)[0]
    step("sanity", n_in, len(idx), f"{int(np.sum(~finite))} non-finite, "
         f"{int(np.sum(finite & ~sane))} degenerate")
    if len(idx) == 0:
        sys.exit("error: no usable splats")

    # 2. crop
    inside, centre, diag, desc = crop_region(args, act["pos"][idx], act["opacity"][idx])
    if frame_from is not None:
        centre, diag = frame_from["centre"], frame_from["diag"]
        desc += " (frame from the reference)"
    before = len(idx)
    idx = idx[inside]
    step("crop", before, len(idx), desc)
    if len(idx) == 0:
        sys.exit("error: the crop is empty")
    cropped = idx.copy()

    # 3. floaters
    before = len(idx)
    idx = idx[act["opacity"][idx] >= args.min_opacity]
    step("opacity", before, len(idx), f">= {args.min_opacity:g}")
    idx_opaque = idx
    before = len(idx)
    limit = args.max_scale * diag
    idx = idx[act["scale"][idx].max(axis=1) <= limit]
    step("scale", before, len(idx), f"largest sigma <= {limit:.4g} ({args.max_scale:g} x crop diagonal)")
    if args.min_neighbours > 0 and len(idx):
        before = len(idx)
        # Trained splats overlap their neighbours, so the typical spacing is
        # about one splat size: never search less than 2 median sigmas
        # (sparse scenes would lose real surface splats).
        typical = float(np.median(act["scale"][idx_opaque].max(axis=1)))
        cell = max(args.neighbour_cell * diag, 2.0 * typical)
        # Neighbours are counted among the splats that passed the opacity
        # filter (faint haze does not make a floater part of a surface);
        # minus 1 for the splat itself.
        support = act["pos"][idx_opaque]
        counts = neighbour_counts(act["pos"][idx], support, cell) - 1
        idx = idx[counts >= args.min_neighbours]
        step("isolated", before, len(idx), f">= {args.min_neighbours} neighbours in "
             f"3x3x3 voxels of {cell:.4g}")
    if len(idx) == 0:
        sys.exit("error: every splat was filtered out; relax the floater filters")

    # 4. budget
    before = len(idx)
    if args.reduce == "merge":
        return _finish(args, log, act, cropped, centre, diag,
                       *_merge_budget(args, log, act, idx, centre, diag, step))
    # prune: importance = opacity x projected area (the two largest axes) or volume
    s = np.sort(act["scale"][idx], axis=1)
    importance = act["opacity"][idx] * s[:, 2] * s[:, 1]
    if args.importance == "volume":
        importance = importance * s[:, 0]
    score = "opacity x " + args.importance
    if args.select == "global":
        order = np.argsort(-importance, kind="stable")
        desc = f"top {args.max_splats} by {score}"
    else:
        cell = diag / args.select_cells
        order = cell_round_robin(act["pos"][idx], importance, cell)
        desc = (f"top {args.max_splats} by {score}, round-robin over "
                f"{len(np.unique(voxel_keys(act['pos'][idx], cell)))} cells of {cell:.4g}")
    idx = idx[order[:args.max_splats]]
    idx.sort()  # keep the file order stable
    step("budget", before, len(idx), desc)
    kept = idx
    cov = covariance(act["scale"][kept], act["quat"][kept])
    return _finish(args, log, act, cropped, centre, diag, kept, act["pos"][kept], cov,
                   act["color"][kept], act["opacity"][kept])


def _merge_budget(args, log, act, idx, centre, diag, step):
    """--reduce merge: (kept=None, pos, cov, color, opacity) of the merged clusters."""
    t0 = time.time()
    key = (args.input, idx.tobytes().__hash__(), args.max_splats, args.merge_colour,
           args.kmeans_iters, args.seed, tuple(np.round(centre, 9)), round(diag, 9))
    cached = key in _CLUSTERS
    if not cached:
        X = np.concatenate([(act["pos"][idx] - centre) / diag,
                            args.merge_colour * act["color"][idx]], axis=1).astype(np.float32)
        _CLUSTERS[key] = minibatch_kmeans(X, args.max_splats, args.kmeans_iters,
                                          np.random.default_rng(args.seed))
    labels = _CLUSTERS[key]
    s = np.sort(act["scale"][idx], axis=1)
    pos, cov, color, op = merge_clusters(
        act["pos"][idx], covariance(act["scale"][idx], act["quat"][idx]), act["color"][idx],
        act["opacity"][idx], s[:, 2] * s[:, 1], labels, args.opacity_merge)
    sizes = np.bincount(labels)
    sizes = sizes[sizes > 0]
    step("budget", len(idx), len(pos),
         f"merge: k-means into {args.max_splats} clusters (colour weight {args.merge_colour:g}"
         f"{', cached' if cached else f', {time.time() - t0:.0f} s'}), median {np.median(sizes):.0f} "
         f"splats per cluster, opacity x{args.opacity_merge:g}")
    return None, pos, cov, color, op


def _finish(args, log, act, cropped, centre, diag, kept, pos, cov, color, opacity):
    """5-7: scale boost, frame, quantise."""
    R = UP_ROT[args.up]
    k = args.size / (diag / 2) if args.size > 0 else 1.0

    def frame(pos, cov):
        return k * (pos - centre) @ R.T, k * k * (R @ cov @ R.T)

    boost = args.scale_boost
    pos, cov = frame(pos, cov * boost * boost)
    log(f"{'frame':<14} recentre on {np.round(centre, 4).tolist()}, up {args.up} -> +y, "
        f"scale x{k:.4g}" + (f", scale boost x{boost:g}" if boost != 1 else ""))

    blob, bmin, bmax = quantise(pos, cov, color, opacity)
    n = len(pos)
    log(f"{'output':<14} {n:>9} splats, {len(blob)} bytes ({len(blob) / 1024:.1f} KiB), "
        f"bbox {np.round(bmin, 3).tolist()} {np.round(bmax, 3).tolist()}")
    if n > VISIBLE_LIMIT:
        log(f"warning: {n} splats > {VISIBLE_LIMIT}: views that see them all drop the rest")
    if len(blob) > MAX_FILE_BYTES:
        sys.exit(f"error: {len(blob)} bytes > {MAX_FILE_BYTES} (2.0 MB); lower --max-splats")
    return {"blob": blob, "kept": kept, "cropped": cropped, "frame": frame, "act": act,
            "centre": centre, "diag": diag}


def full_original(res):
    """The reference the pruned scene is judged against: every sane splat in
    the crop (floaters included, no budget), unquantised, in the output frame.
    A dict for splatlib.render_original."""
    act, idx = res["act"], res["cropped"]
    pos, cov = res["frame"](act["pos"][idx], covariance(act["scale"][idx], act["quat"][idx]))
    return {"pos": pos, "cov": cov, "color": act["color"][idx], "opacity": act["opacity"][idx]}


def f16_up(x):
    """float16 >= x (x >= 0): round to nearest, then step up if that went down."""
    h = np.asarray(x, np.float64).astype(np.float16)
    low = h.astype(np.float64) < x
    h[low] = np.nextafter(h[low], np.float16(np.inf))
    return h


def quantise(pos, cov, color, opacity):
    """scene.bin v3 bytes from output-frame parameters. Returns (blob, bmin, bmax).

    View-independent work done here, not per frame on the device: one position
    scale for all axes (the device folds it into the camera), covariances as
    float16 (one conversion instruction each), alpha clamped to A_MAX, and r3,
    a bound on the 3D ellipsoid's cutoff radius sqrt(DCUT[alpha] * lambda_max)
    for the device's early cull."""
    n = len(pos)
    cov6 = cov_to6(cov)
    bmin, bmax = pos.min(axis=0), pos.max(axis=0)
    bmin, bmax = bmin.astype(np.float32).astype(np.float64), bmax.astype(np.float32).astype(np.float64)
    offset = ((bmin + bmax) / 2).astype(np.float32).astype(np.float64)
    pos_scale = float(np.float32(max(np.abs(pos - offset).max(), 1e-6) / Q))
    pos_q = np.clip(np.round((pos - offset) / pos_scale), -Q, Q).astype(np.int16)
    # float16 holds up to 65504: scale the largest entry to 2^14.
    cov_scale = float(np.float32(max(np.abs(cov6).max(), 1e-30) / 16384))
    cov_h = (cov6 / cov_scale).astype(np.float16)
    alpha = np.clip(np.round(opacity * 255), 0, A_MAX).astype(np.uint8)
    lam = np.linalg.eigvalsh(cov_from6(cov_h.astype(np.float64) * cov_scale))[:, -1]
    r3 = f16_up(np.sqrt(DCUT[alpha].astype(np.float64) * np.maximum(lam, 0)) * (1 + 2 ** -10))

    splats = np.zeros(n, SPLAT_DTYPE)
    splats["pos"] = pos_q
    splats["cov"] = cov_h
    splats["rgb565"] = rgb565_encode(color)
    splats["alpha"] = alpha
    splats["r3"] = r3
    header = struct.pack(HEADER_FMT, MAGIC, VERSION, n, *bmin, *bmax, cov_scale, *offset, pos_scale)
    return header + splats.tobytes(), bmin, bmax


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_args(ap)
    ap.add_argument("-o", "--output", default="assets/scene.bin")
    ap.add_argument("--align-to", metavar="REF.ply",
                    help="another capture of the same scene (say the original of a retrained "
                         "run): register onto it (tools/align.py), then convert in its frame "
                         "(its default crop; --up is the reference's up axis)")
    args = parse_args(ap)
    if args.align_to:
        import align
        ref_args = parse_args(ap, [args.align_to, f"--up={args.up}"])
        ref = build(ref_args, log=lambda *a: None)
        other = load(args.input)
        T, _ = align.register_acts(other, ref["act"], ref["cropped"])
        res = build(args, act=align.transform_act(other, T), frame_from=ref)
    else:
        res = build(args)
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_bytes(res["blob"])
    print(f"{'wrote':<14} {args.output}")


if __name__ == "__main__":
    main()
