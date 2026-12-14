#!/usr/bin/env python3
"""Render test: render every pose in tests/cameras.json with the desktop C
renderer, with EVERY raster variant (--variants), at full resolution against
tests/golden/<pose>.png and at half resolution (pixel-doubled) against
tests/golden/<pose>_lo.png. Both come from the numpy reference. It PASSES
when every image reaches --min-psnr. Also checks that src/exp_lut.h and
splatlib.TABLE_MAX match the C side, and prints the raster diagnostics and
a per-variant summary.

Usage: python3 tools/check_render.py [--bin build/desktop/splatcalc_desktop]
           [--scene assets/scene.bin] [--cameras tests/cameras.json]
           [--golden tests/golden] [--out out] [--min-psnr 38]
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

from gen_exp_lut import render_header
from splatlib import H, TABLE_MAX, W, load_cameras, psnr, read_png, read_ppm


def variants(args):
    """[(name, gated)]: "(ungated)" variants are reported but cannot fail the test."""
    res = subprocess.run([args.bin, "--variants"], capture_output=True, text=True, check=True)
    return [(l.split()[0], "(ungated)" not in l) for l in res.stdout.splitlines() if l.strip()]


def run(args, pose, fov, scale, variant):
    suffix = "" if scale == 1 else "_lo"
    out = Path(args.out) / variant / f"{pose['name']}{suffix}.ppm"
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [args.bin, "--scene", args.scene, "--out", str(out), "--scale", str(scale),
           "--variant", variant, "--cam",
           str(pose["yaw"]), str(pose["pitch"]), str(pose["distance"]), fov]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        return None, None, res.stderr.strip()
    lines = res.stdout.splitlines()
    st = {k: int(v) for k, v in (kv.split("=") for kv in
                                  next(l for l in lines if l.startswith("stats ")).split()[1:])}
    bufs = next((l for l in lines if l.startswith("buffers ")), "")
    p = psnr(read_ppm(out), read_png(Path(args.golden) / f"{pose['name']}{suffix}.png"))
    return st, p, bufs


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin", default="build/desktop/splatcalc_desktop")
    ap.add_argument("--scene", default="assets/scene.bin")
    ap.add_argument("--cameras", default="tests/cameras.json")
    ap.add_argument("--golden", default="tests/golden")
    ap.add_argument("--out", default="out")
    ap.add_argument("--min-psnr", type=float, default=38.0)
    args = ap.parse_args()

    ok = True
    if Path("src/exp_lut.h").read_text() != render_header():
        print("FAIL    src/exp_lut.h is stale: run python3 tools/gen_exp_lut.py")
        ok = False
    m = re.search(r"#define RENDER_TABLE_MAX\s+(\d+)", Path("src/budget.h").read_text())
    if not m or int(m.group(1)) != TABLE_MAX:
        print(f"FAIL    RENDER_TABLE_MAX in src/budget.h != splatlib.TABLE_MAX ({TABLE_MAX})")
        ok = False

    cams = load_cameras(args.cameras)
    fov = str(cams.get("fov_y", 60.0))
    summary = []
    bufs = ""
    for variant, gated in variants(args):
        print(f"\n== variant {variant}{'' if gated else ' (ungated: reported, not required)'}")
        print(f"{'pose':<10} {'full dB':>8} {'half dB':>8} {'visible':>7} {'drop':>5}"
              f" {'proj':>6} {'sort':>6} {'rast':>6} {'push':>6}  ms (desktop)")
        diag = []
        worst = float("inf")
        for pose in cams["poses"]:
            st, p_full, bufs = run(args, pose, fov, 1, variant)
            st_lo, p_lo, err = run(args, pose, fov, 2, variant)
            if st is None or st_lo is None:
                print(f"{pose['name']:<10} FAIL: {bufs if st is None else err}")
                ok = False
                continue
            bad = gated and (p_full < args.min_psnr or p_lo < args.min_psnr)
            ok &= not bad
            worst = min(worst, p_full, p_lo)
            print(f"{pose['name']:<10} {p_full:>8.2f} {p_lo:>8.2f} {st['visible']:>7} {st['dropped']:>5}"
                  f" {st['project_us'] / 1000:>6.2f} {st['sort_us'] / 1000:>6.2f}"
                  f" {st['raster_us'] / 1000:>6.2f} {st['push_us'] / 1000:>6.2f}"
                  f"{'  < FAIL' if bad else ''}")
            diag.append((pose["name"], st))

        print(f"{'pose':<10} {'overlaps':>8} {'px_eval':>8} {'saturated':>9} {'contribs':>8}"
              f" {'term %':>6} {'ns/px':>6} {'area':>6}   (full res)")
        for name, st in diag:
            ns = st["raster_us"] * 1000 / st["px_evaluated"] if st["px_evaluated"] else 0
            area = st["bbox_area"] / st["visible"] if st["visible"] else 0
            print(f"{name:<10} {st['overlaps']:>8} {st['px_evaluated']:>8} {st['px_saturated']:>9}"
                  f" {st['contribs']:>8} {100 * st['px_terminated'] / (W * H):>6.1f} {ns:>6.1f} {area:>6.0f}")
        if diag:
            px = sum(st["px_evaluated"] for _, st in diag)
            us = sum(st["raster_us"] for _, st in diag)
            summary.append((variant + ("" if gated else "*"), worst, px / len(diag), us / len(diag) / 1000,
                            us * 1000 / px if px else 0))

    print(f"\n{'variant':<10} {'min dB':>7} {'kpx/frame':>10} {'rast ms':>8} {'ns/px':>6}"
          "   (full res, mean over poses)")
    for v, worst, px, ms, ns in summary:
        print(f"{v:<10} {worst:>7.2f} {px / 1000:>10.0f} {ms:>8.2f} {ns:>6.1f}")
    print("* ungated: below --min-psnr is reported, not a failure")
    print(bufs)
    print("timings are desktop wall-clock (ASan/UBSan build unless SANITIZE= is set)")
    print(f"{'PASS' if ok else 'FAIL'}    C renderer vs tests/golden, full and half res (min {args.min_psnr} dB)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
