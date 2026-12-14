#!/usr/bin/env python3
"""Convert a 3DGS .ply into SplatCalc's scene.bin (see docs/FORMAT.md).

Usage: python3 tools/convert.py input.ply [-o assets/scene.bin]
                                [--max-splats 8000] [--dirs 48]
"""
import argparse
import struct
import sys
from pathlib import Path

import numpy as np

from splatlib import (HEADER_FMT, MAGIC, Q, SPLAT_DTYPE, VERSION, activate,
                      cov_to6, covariance, fibonacci_dirs, read_ply, rgb565_encode)

MAX_FILE_BYTES = 2 * 1024 * 1024
MIN_OPACITY = 1.0 / 255.0
MIN_SCALE = 1e-6       # a splat whose largest axis is smaller than this is degenerate
MAX_SCALE = 1e4


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input")
    ap.add_argument("-o", "--output", default="assets/scene.bin")
    ap.add_argument("--max-splats", type=int, default=8000)
    ap.add_argument("--dirs", type=int, default=48)
    args = ap.parse_args()
    if not 1 <= args.max_splats <= 65535:
        sys.exit("error: --max-splats must be 1..65535 (indices are u16)")
    if not 1 <= args.dirs <= 65535:
        sys.exit("error: --dirs must be 1..65535")

    ply = read_ply(args.input)
    act = activate(ply)
    n_in = len(act["opacity"])

    # ---- prune
    finite = np.ones(n_in, bool)
    for k in ("pos", "color", "scale", "quat"):
        v = act[k]
        finite &= np.all(np.isfinite(v.reshape(n_in, -1)), axis=1)
    finite &= np.isfinite(act["opacity"])
    smax = np.where(finite, act["scale"].max(axis=1), 0)
    ok_opacity = act["opacity"] >= MIN_OPACITY
    ok_scale = (smax >= MIN_SCALE) & (smax <= MAX_SCALE) & (act["quat_norm"] > 1e-8)
    keep = finite & ok_opacity & ok_scale
    n_low_op = int(np.sum(finite & ~ok_opacity))
    n_degen = int(np.sum(finite & ok_opacity & ~ok_scale))
    n_nonfinite = int(np.sum(~finite))
    idx = np.nonzero(keep)[0]
    importance = act["opacity"][idx] * np.prod(act["scale"][idx], axis=1)
    idx = idx[np.argsort(-importance, kind="stable")[:args.max_splats]]
    idx.sort()  # keep the file order stable
    n = len(idx)
    if n == 0:
        sys.exit("error: no splats left after pruning")

    pos = act["pos"][idx]
    color = act["color"][idx]
    opacity = act["opacity"][idx]
    cov6 = cov_to6(covariance(act["scale"][idx], act["quat"][idx]))

    # ---- quantise
    bmin, bmax = pos.min(axis=0), pos.max(axis=0)
    bmin, bmax = bmin.astype(np.float32).astype(np.float64), bmax.astype(np.float32).astype(np.float64)
    center = (bmin + bmax) / 2
    half = np.maximum((bmax - bmin) / 2, 1e-6)
    pos_q = np.clip(np.round((pos - center) / half * Q), -Q, Q).astype(np.int16)
    cov_scale = float(np.float32(max(np.abs(cov6).max(), 1e-30) / Q))
    cov_q = np.clip(np.round(cov6 / cov_scale), -Q, Q).astype(np.int16)

    splats = np.zeros(n, SPLAT_DTYPE)
    splats["pos"] = pos_q
    splats["cov"] = cov_q
    splats["rgb565"] = rgb565_encode(color)
    splats["opacity"] = np.clip(np.round(opacity * 255), 0, 255).astype(np.uint8)

    # ---- sort orders, from the stored (dequantised) positions
    dirs = fibonacci_dirs(args.dirs).astype(np.float32)
    pos_dq = center + pos_q.astype(np.float64) / Q * half
    depth = pos_dq @ dirs.astype(np.float64).T          # (n, dirs)
    order = np.argsort(depth, axis=0, kind="stable").T.astype("<u2")  # front to back

    header = struct.pack(HEADER_FMT, MAGIC, VERSION, n, args.dirs, 0,
                         *bmin, *bmax, cov_scale)
    blob = header + dirs.astype("<f4").tobytes() + splats.tobytes() + order.tobytes()

    # ---- report
    sizes = [("header", len(header)), ("directions", dirs.nbytes),
             ("splats", splats.nbytes), ("sort tables", order.nbytes)]
    print(f"input        {args.input}: {n_in} splats")
    print(f"pruned       {n_low_op} low opacity, {n_degen} degenerate, "
          f"{n_nonfinite} non-finite, {len(np.nonzero(keep)[0]) - n} over --max-splats")
    print(f"kept         {n} splats, {args.dirs} directions")
    print(f"bbox         min {np.round(bmin, 4).tolist()}  max {np.round(bmax, 4).tolist()}")
    print(f"cov_scale    {cov_scale:.4g}")
    for name, sz in sizes:
        print(f"  {name:<11} {sz:>9} bytes")
    print(f"  {'total':<11} {len(blob):>9} bytes ({len(blob) / 1024:.1f} KiB), "
          f"limit {MAX_FILE_BYTES}")
    if len(blob) > MAX_FILE_BYTES:
        sys.exit(f"error: {len(blob)} bytes > {MAX_FILE_BYTES} (2.0 MB); "
                 "lower --max-splats or --dirs")
    Path(args.output).parent.mkdir(parents=True, exist_ok=True)
    Path(args.output).write_bytes(blob)
    print(f"wrote        {args.output}")


if __name__ == "__main__":
    main()
