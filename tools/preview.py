#!/usr/bin/env python3
"""Preview a conversion: run the tools/convert.py pipeline on a 3DGS .ply
(same options, same per-filter splat counts), then render a comparison sheet
at --poses orbit poses: the FULL original (every splat in the crop, float
renderer, exact sort) next to the PRUNED scene as the device renders it
(quantised, splatlib device path), with the PSNR of each pose.

The camera orbits the full original's bbox, with the distance fitted to it
at each yaw (as the device's home view is to the scene bbox). With --vary,
every combination of the given option values is converted and judged against
the same reference renders and cameras; one sheet per combination, then a
summary table.

Usage:
  python3 tools/preview.py capture.ply [convert.py options]
      [--sheet out/preview.png] [--scene-out out/scene.bin] [--poses 4] [--pitch 20]
      [--vary max-splats 2000 3500 4900 --vary scale-boost 1.0 1.2 ...]
"""
import argparse
import itertools
import sys
import time
from pathlib import Path

import numpy as np

import convert
from splatlib import (abs_diff_x4, compare_sheet, fit_distance, parse_scene, psnr,
                      render_original, render_quantised, write_png)

HOME_YAW = 30.0     # as src/viewer.c


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    convert.add_args(ap)
    ap.add_argument("--sheet", default="out/preview.png",
                    help="sheet path; with --vary, each combination appends _<values>")
    ap.add_argument("--scene-out", help="also write the converted scene.bin here (not with --vary)")
    ap.add_argument("--poses", type=int, default=4, help="orbit poses, evenly spaced in yaw")
    ap.add_argument("--pitch", type=float, default=20.0)
    ap.add_argument("--fov", type=float, default=60.0)
    ap.add_argument("--vary", nargs="+", action="append", default=[], metavar="OPTION VALUE",
                    help="convert.py option (without --) and the values to try; repeatable")
    args = convert.parse_args(ap, argv)

    # Expand --vary into a list of (label, values, args) combinations.
    axes = []
    for opt, *values in args.vary:
        dest = opt.lstrip("-").replace("-", "_")
        if not hasattr(args, dest) or not values:
            sys.exit(f"error: --vary {opt}: unknown option or no values")
        kind = type(getattr(args, dest)) if getattr(args, dest) is not None else str
        axes.append((opt.lstrip("-"), dest, [kind(v) for v in values]))
    if args.vary and args.scene_out:
        sys.exit("error: --scene-out cannot be used with --vary")
    combos = []
    for values in itertools.product(*[a[2] for a in axes]):
        c = argparse.Namespace(**vars(args))
        for (_, dest, _), v in zip(axes, values):
            setattr(c, dest, v)
        label = " ".join(f"{name} {v:g}" if isinstance(v, float) else f"{name} {v}"
                         for (name, _, _), v in zip(axes, values))
        combos.append((label, values, c))

    act = refs = None
    cams = {"fov_y": args.fov}
    summary = []
    t0 = time.time()
    for label, values, c in combos:
        if label:
            print(f"\n=== {label}")
        res = convert.build(c, act=act)
        act = res["act"]
        if args.scene_out:
            Path(args.scene_out).parent.mkdir(parents=True, exist_ok=True)
            Path(args.scene_out).write_bytes(res["blob"])
            print(f"{'wrote':<14} {args.scene_out}")
        scene = parse_scene(res["blob"])
        if refs is None:   # the crop and frame do not depend on the budget options
            full = convert.full_original(res)
            bmin, bmax = full["pos"].min(axis=0), full["pos"].max(axis=0)
            refs = []
            for k in range(args.poses):
                yaw = round(HOME_YAW + 360.0 * k / args.poses, 2)
                dist = fit_distance(bmin, bmax, yaw, args.pitch, args.fov)
                pose = {"name": f"yaw{yaw:g}", "yaw": yaw, "pitch": args.pitch, "distance": dist}
                refs.append((pose, render_original(full, pose, cams, bmin, bmax)))
            print(f"{'reference':<14} {len(full['opacity'])} splats rendered at {args.poses} poses "
                  f"({time.time() - t0:.0f} s)")
        cam_scene = dict(scene, bbox_min=bmin, bbox_max=bmax)   # same cameras for every combination
        print(f"{'yaw':>5} {'pitch':>5} {'dist':>5} {'PSNR dB':>8} {'visible':>8} {'dropped':>8}")
        rows, results = [], []
        for pose, ref in refs:
            st = {}
            pruned = render_quantised(cam_scene, pose, cams, st)
            p = psnr(pruned, ref)
            results.append(p)
            print(f"{pose['yaw']:>5g} {pose['pitch']:>5g} {pose['distance']:>5.2f} {p:>8.2f} "
                  f"{st['visible']:>8} {st['dropped']:>8}")
            rows.append((f"YAW {pose['yaw']:g} PITCH {pose['pitch']:g}  PSNR {p:.1f} DB  "
                         f"VISIBLE {st['visible']}" + (f"  {label.upper()}" if label else ""),
                         [ref, pruned, abs_diff_x4(pruned, ref)]))
        sheet = compare_sheet([f"FULL ORIGINAL ({len(full['opacity'])})",
                               f"PRUNED, DEVICE ({scene['count']})", "ABS DIFF X4"], rows)
        path = Path(args.sheet)
        if label:
            suffix = "_".join(f"{v:g}" if isinstance(v, float) else str(v) for v in values)
            path = path.with_name(f"{path.stem}_{suffix}{path.suffix}")
        path.parent.mkdir(parents=True, exist_ok=True)
        write_png(path, sheet)
        mean = float(np.mean(results))
        print(f"{'mean':>17} {mean:>8.2f}   wrote {path}")
        summary.append((label, mean, min(results), path))

    if len(summary) > 1:
        print(f"\n{'combination':<44} {'mean dB':>8} {'min dB':>7}  sheet")
        for label, mean, worst, path in sorted(summary, key=lambda r: -r[1]):
            print(f"{label:<44} {mean:>8.2f} {worst:>7.2f}  {path}")
    print(f"({time.time() - t0:.0f} s)")
    return summary


if __name__ == "__main__":
    main()
