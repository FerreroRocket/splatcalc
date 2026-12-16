#!/usr/bin/env python3
"""Render every pose in tests/cameras.json from scene.bin into
tests/golden/<pose>.png (full res) and <pose>_lo.png (half res, pixel-doubled)
with the device-path reference (splatlib, the packed-a spec), and build
tests/golden/compare.png. Each row of the sheet shows the quantised device
render, the original float render, and their absolute difference x4. Prints
PSNR per pose.

The original is the input .ply run through the same tools/convert.py options
that made scene.bin (convert.full_original: every splat in the crop, in the
output frame), which is checked by re-converting and comparing bytes.

With --spec-only, only the device-path renders are written (no original, no
sheet, no re-conversion): for scenes whose .ply is not in git, such as the
plant goldens (make plant-goldens).

Usage: python3 tools/make_golden.py [--scene assets/scene.bin] [--cameras tests/cameras.json]
                                    [--out tests/golden] [--spec-only] -- input.ply [convert.py options]
"""
import argparse
import sys
from pathlib import Path

import numpy as np

import convert

from splatlib import (abs_diff_x4, compare_sheet, load_cameras, psnr, read_scene,
                      render_original, render_quantised, write_png)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--scene", default="assets/scene.bin")
    ap.add_argument("--cameras", default="tests/cameras.json")
    ap.add_argument("--out", default="tests/golden")
    ap.add_argument("--spec-only", action="store_true")
    argv = sys.argv[1:]
    split = argv.index("--") if "--" in argv else len(argv)
    args = ap.parse_args(argv[:split])
    conv_ap = argparse.ArgumentParser(prog="make_golden.py -- (convert.py options)")
    convert.add_args(conv_ap)
    conv_args = convert.parse_args(conv_ap, argv[split + 1:] or ["assets/test_scene.ply"])

    cams = load_cameras(args.cameras)
    scene = read_scene(args.scene)
    if args.spec_only:
        out = Path(args.out)
        out.mkdir(parents=True, exist_ok=True)
        for pose in cams["poses"]:
            st = {}
            write_png(out / f"{pose['name']}.png", render_quantised(scene, pose, cams, st))
            write_png(out / f"{pose['name']}_lo.png", render_quantised(scene, pose, cams, scale=2))
            print(f"{pose['name']:<10} visible {st['visible']} dropped {st['dropped']}")
        print(f"wrote {2 * len(cams['poses'])} goldens to {out}")
        return
    res = convert.build(conv_args, log=lambda *a: None)
    if res["blob"] != Path(args.scene).read_bytes():
        sys.exit(f"error: {args.scene} was not made from {conv_args.input} with these options "
                 "(run make scene first)")
    act = convert.full_original(res)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    poses = cams["poses"]
    rows = []
    print(f"scene {args.scene}: {scene['count']} splats, "
          f"{Path(args.scene).stat().st_size} bytes")
    print(f"{'pose':<10} {'PSNR dB':>8} {'visible':>8} {'dropped':>8}  (PSNR: quantised vs original)")
    results = []
    for r, pose in enumerate(poses):
        st = {}
        q = render_quantised(scene, pose, cams, st)
        # Half-resolution reference (pixel-doubled) for the interactive path.
        write_png(out / f"{pose['name']}_lo.png", render_quantised(scene, pose, cams, scale=2))
        ref = render_original(act, pose, cams, scene["bbox_min"], scene["bbox_max"])
        write_png(out / f"{pose['name']}.png", q)
        p = psnr(q, ref)
        results.append(p)
        print(f"{pose['name']:<10} {p:>8.2f} {st['visible']:>8} {st['dropped']:>8}")

        rows.append((f"{pose['name']}  YAW {pose['yaw']} PITCH {pose['pitch']}  PSNR {p:.1f} DB",
                     [q, ref, abs_diff_x4(q, ref)]))
    sheet = compare_sheet(["QUANTISED (DEVICE)", "ORIGINAL (FLOAT)", "ABS DIFF X4"], rows)
    write_png(out / "compare.png", sheet)
    print(f"{'mean':<10} {'':>4} {np.mean(results):>8.2f}")
    print(f"wrote {len(poses)} goldens and {out / 'compare.png'}")


if __name__ == "__main__":
    main()
