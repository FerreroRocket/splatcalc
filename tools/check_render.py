#!/usr/bin/env python3
"""Render test: render every pose in tests/cameras.json with the desktop C
renderer at full resolution against tests/golden/<pose>.png and at half
resolution (pixel-doubled) against tests/golden/<pose>_lo.png. Both come from
the numpy reference (splatlib.raster_device, the packed-a spec). It PASSES
when every packed-a image reaches --min-psnr. The desktop-only reference
raster (base, --reference) is rendered too and reported, not gated.
Also checks that src/opacity_lut.h and splatlib.TABLE_MAX match the C side, that
the C fitted camera (--fit) matches splatlib.fit_distance, and prints the
raster diagnostics.

Usage: python3 tools/check_render.py [--bin build/desktop/splatcalc_desktop]
           [--scene assets/scene.bin] [--cameras tests/cameras.json]
           [--golden tests/golden] [--out out] [--min-psnr 38]
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

from gen_opacity_lut import render_header
from splatlib import (H, TABLE_MAX, W, fit_distance, load_cameras, parse_bg, psnr, read_png,
                      read_ppm, read_scene, render_quantised)


# (name, extra desktop flags, gated)
RASTERS = [("packed-a", [], True), ("base", ["--reference"], False)]


def run(args, pose, fov, scale, name, flags):
    suffix = "" if scale == 1 else "_lo"
    out = Path(args.out) / name / f"{pose['name']}{suffix}.ppm"
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [args.bin, "--scene", args.scene, "--out", str(out), "--scale", str(scale),
           *flags, "--cam",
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


def check_bg(args, cams, bg="808080"):
    """--bg: the C renderer vs splatlib (raster_device with bg), one pose, full and half res."""
    scene = read_scene(args.scene)
    pose = cams["poses"][0]
    worst = float("inf")
    for scale in (1, 2):
        out = Path(args.out) / f"bg_{scale}.ppm"
        subprocess.run([args.bin, "--scene", args.scene, "--out", str(out), "--scale", str(scale),
                        "--bg", bg, "--cam", str(pose["yaw"]), str(pose["pitch"]),
                        str(pose["distance"]), str(cams.get("fov_y", 60.0))],
                       capture_output=True, text=True, check=True)
        ref = render_quantised(scene, pose, cams, scale=scale, bg=parse_bg(bg))
        worst = min(worst, psnr(read_ppm(out), ref))
    good = worst >= args.min_psnr
    print(f"{'PASS' if good else 'FAIL'}    background {bg}: C vs splatlib {worst:.2f} dB "
          f"on {pose['name']} (full and half res)")
    return good


def check_fit(args, cams):
    """The device's default camera: C render_fit_distance vs splatlib.fit_distance."""
    scene = read_scene(args.scene)
    fov = cams.get("fov_y", 60.0)
    worst = 0.0
    for yaw, pitch in ((30, 20), (120, 20), (210, -10), (300, 60)):
        res = subprocess.run([args.bin, "--scene", args.scene, "--out", str(Path(args.out) / "fit.ppm"),
                              "--fit", str(yaw), str(pitch), str(fov)],
                             capture_output=True, text=True, check=True)
        line = next(l for l in res.stdout.splitlines() if l.startswith("fit "))
        c = float(line.split("distance=")[1])
        py = fit_distance(scene["bbox_min"], scene["bbox_max"], yaw, pitch, fov)
        worst = max(worst, abs(c - py))
    good = worst < 1e-3
    print(f"{'PASS' if good else 'FAIL'}    fitted camera: C vs splatlib differ by at most {worst:.2e}")
    return good


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin", default="build/desktop/splatcalc_desktop")
    ap.add_argument("--scene", default="assets/scene.bin")
    ap.add_argument("--cameras", default="tests/cameras.json")
    ap.add_argument("--golden", default="tests/golden")
    ap.add_argument("--out", default="out")
    ap.add_argument("--min-psnr", type=float, default=38.0)
    ap.add_argument("--gated-only", action="store_true",
                    help="only the gated raster and the PSNR gate (no base reference, fit or bg checks)")
    args = ap.parse_args()

    ok = True
    if Path("src/opacity_lut.h").read_text() != render_header():
        print("FAIL    src/opacity_lut.h is stale: run python3 tools/gen_opacity_lut.py")
        ok = False
    m = re.search(r"#define RENDER_TABLE_MAX\s+(\d+)", Path("src/budget.h").read_text())
    if not m or int(m.group(1)) != TABLE_MAX:
        print(f"FAIL    RENDER_TABLE_MAX in src/budget.h != splatlib.TABLE_MAX ({TABLE_MAX})")
        ok = False

    cams = load_cameras(args.cameras)
    fov = str(cams.get("fov_y", 60.0))
    summary = []
    bufs = ""
    for name, flags, gated in RASTERS:
        if args.gated_only and not gated:
            continue
        print(f"\n== {name}{'' if gated else ' (desktop reference: reported, not gated)'}")
        print(f"{'pose':<10} {'full dB':>8} {'half dB':>8} {'visible':>7} {'drop':>5}"
              f" {'proj':>6} {'sort':>6} {'rast':>6} {'push':>6}  ms (desktop)")
        diag = []
        worst = float("inf")
        for pose in cams["poses"]:
            st, p_full, bufs = run(args, pose, fov, 1, name, flags)
            st_lo, p_lo, err = run(args, pose, fov, 2, name, flags)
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
              f" {'term %':>6} {'ns/px':>6} {'rows':>6} {'px/row':>6}   (full res)")
        for pname, st in diag:
            ns = st["raster_us"] * 1000 / st["px_evaluated"] if st["px_evaluated"] else 0
            span = st["px_evaluated"] / st["rows"] if st["rows"] else 0
            print(f"{pname:<10} {st['overlaps']:>8} {st['px_evaluated']:>8} {st['px_saturated']:>9}"
                  f" {st['contribs']:>8} {100 * st['px_terminated'] / (W * H):>6.1f} {ns:>6.1f}"
                  f" {st['rows']:>6} {span:>6.1f}")
        if diag:
            px = sum(st["px_evaluated"] for _, st in diag)
            us = sum(st["raster_us"] for _, st in diag)
            summary.append((name + ("" if gated else "*"), worst, px / len(diag), us / len(diag) / 1000,
                            us * 1000 / px if px else 0))

    if not args.gated_only:
        ok &= check_fit(args, cams)
        ok &= check_bg(args, cams)
    print(f"\n{'raster':<10} {'min dB':>7} {'kpx/frame':>10} {'rast ms':>8} {'ns/px':>6}"
          "   (full res, mean over poses)")
    for v, worst, px, ms, ns in summary:
        print(f"{v:<10} {worst:>7.2f} {px / 1000:>10.0f} {ms:>8.2f} {ns:>6.1f}")
    print("* reference (desktop only): reported, not gated")
    print(bufs)
    print("timings are desktop wall-clock (ASan/UBSan build unless SANITIZE= is set)")
    print(f"{'PASS' if ok else 'FAIL'}    C renderer vs {args.golden}, full and half res (min {args.min_psnr} dB)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
