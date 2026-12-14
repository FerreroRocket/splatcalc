#!/usr/bin/env python3
"""Preview a conversion: run the tools/convert.py pipeline on a 3DGS .ply
(same options, same per-filter splat counts), then render a comparison sheet
at --poses orbit poses: the FULL original (every splat in the crop, float
renderer, exact sort) next to the PRUNED scene as the device renders it
(quantised, splatlib device path), with the PSNR of each pose. The camera is
the device's default: distance fitted to the scene bbox at each yaw.

Usage:
  python3 tools/preview.py capture.ply [convert.py options]
      [--sheet out/preview.png] [--scene-out out/scene.bin] [--poses 4] [--pitch 20]
"""
import argparse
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
    ap.add_argument("--sheet", default="out/preview.png")
    ap.add_argument("--scene-out", help="also write the converted scene.bin here")
    ap.add_argument("--poses", type=int, default=4, help="orbit poses, evenly spaced in yaw")
    ap.add_argument("--pitch", type=float, default=20.0)
    ap.add_argument("--fov", type=float, default=60.0)
    args = convert.parse_args(ap, argv)

    res = convert.build(args)
    if args.scene_out:
        Path(args.scene_out).parent.mkdir(parents=True, exist_ok=True)
        Path(args.scene_out).write_bytes(res["blob"])
        print(f"{'wrote':<14} {args.scene_out}")
    scene = parse_scene(res["blob"])
    full = convert.full_original(res)
    bmin, bmax = scene["bbox_min"], scene["bbox_max"]
    cams = {"fov_y": args.fov}

    print(f"\n{'yaw':>5} {'pitch':>5} {'dist':>5} {'PSNR dB':>8} {'visible':>8} {'dropped':>8}"
          f"   full {len(full['opacity'])} vs pruned {scene['count']} splats")
    rows, results = [], []
    t0 = time.time()
    for k in range(args.poses):
        yaw = round(HOME_YAW + 360.0 * k / args.poses, 2)
        dist = fit_distance(bmin, bmax, yaw, args.pitch, args.fov)
        pose = {"name": f"yaw{yaw:g}", "yaw": yaw, "pitch": args.pitch, "distance": dist}
        st = {}
        pruned = render_quantised(scene, pose, cams, st)
        ref = render_original(full, pose, cams, bmin, bmax)
        p = psnr(pruned, ref)
        results.append(p)
        print(f"{yaw:>5g} {args.pitch:>5g} {dist:>5.2f} {p:>8.2f} {st['visible']:>8} {st['dropped']:>8}")
        rows.append((f"YAW {yaw:g} PITCH {args.pitch:g} DIST {dist:.2f}  PSNR {p:.1f} DB  "
                     f"VISIBLE {st['visible']}", [ref, pruned, abs_diff_x4(pruned, ref)]))
    sheet = compare_sheet([f"FULL ORIGINAL ({len(full['opacity'])})",
                           f"PRUNED, DEVICE ({scene['count']})", "ABS DIFF X4"], rows)
    Path(args.sheet).parent.mkdir(parents=True, exist_ok=True)
    write_png(args.sheet, sheet)
    print(f"{'mean':>17} {np.mean(results):>8.2f}")
    print(f"wrote {args.sheet} ({time.time() - t0:.1f} s)")
    return float(np.mean(results))


if __name__ == "__main__":
    main()
    sys.exit(0)
