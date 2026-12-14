#!/usr/bin/env python3
"""Render every pose in tests/cameras.json from scene.bin into
tests/golden/<pose>.png (full res) and <pose>_lo.png (half res, pixel-doubled), and build tests/golden/compare.png. Each row of the
sheet shows the quantised device render, the original float render, and
their absolute difference x4. Prints PSNR per pose.

Usage: python3 tools/make_golden.py [--scene assets/scene.bin]
                                    [--ply assets/test_scene.ply]
                                    [--cameras tests/cameras.json] [--out tests/golden]
"""
import argparse
from pathlib import Path

import numpy as np

from splatlib import (H, W, activate, draw_text, load_cameras, psnr, read_ply,
                      read_scene, render_original, render_quantised, write_png)

GAP, LABEL = 4, 12


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--scene", default="assets/scene.bin")
    ap.add_argument("--ply", default="assets/test_scene.ply")
    ap.add_argument("--cameras", default="tests/cameras.json")
    ap.add_argument("--out", default="tests/golden")
    args = ap.parse_args()

    cams = load_cameras(args.cameras)
    scene = read_scene(args.scene)
    act = activate(read_ply(args.ply))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    poses = cams["poses"]
    sheet_w = 3 * W + 4 * GAP
    sheet = np.full((LABEL + len(poses) * (H + LABEL + GAP) + GAP, sheet_w, 3), 32, np.uint8)
    for c, title in enumerate(["QUANTISED (DEVICE)", "ORIGINAL (FLOAT)", "ABS DIFF X4"]):
        draw_text(sheet, GAP + c * (W + GAP) + 2, 3, title)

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

        diff = np.clip(np.abs(q.astype(int) - ref.astype(int)) * 4, 0, 255).astype(np.uint8)
        y = LABEL + r * (H + LABEL + GAP) + LABEL
        draw_text(sheet, GAP + 2, y - LABEL + 3,
                  f"{pose['name']}  YAW {pose['yaw']} PITCH {pose['pitch']}  PSNR {p:.1f} DB")
        for c, img in enumerate([q, ref, diff]):
            x = GAP + c * (W + GAP)
            sheet[y:y + H, x:x + W] = img
    write_png(out / "compare.png", sheet)
    print(f"{'mean':<10} {'':>4} {np.mean(results):>8.2f}")
    print(f"wrote {len(poses)} goldens and {out / 'compare.png'}")


if __name__ == "__main__":
    main()
