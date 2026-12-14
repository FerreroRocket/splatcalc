#!/usr/bin/env python3
"""Stage 3 test: render every pose in tests/cameras.json with the desktop C
renderer and compare it with tests/golden/<pose>.png (the numpy reference).
It PASSES when every pose reaches --min-psnr. Also checks that src/exp_lut.h
matches splatlib.

Usage: python3 tools/check_render.py [--bin build/desktop/splatcalc_desktop]
           [--scene assets/scene.bin] [--cameras tests/cameras.json]
           [--golden tests/golden] [--out out] [--min-psnr 38]
"""
import argparse
import subprocess
import sys
from pathlib import Path

from gen_exp_lut import render_header
from splatlib import load_cameras, psnr, read_png, read_ppm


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

    cams = load_cameras(args.cameras)
    fov = str(cams.get("fov_y", 60.0))
    Path(args.out).mkdir(parents=True, exist_ok=True)
    print(f"{'pose':<10} {'PSNR dB':>8} {'dir':>4} {'visible':>8} {'dropped':>8} {'moves':>8}"
          f" {'proj ms':>8} {'sort ms':>8} {'rast ms':>8} {'push ms':>8}")
    sort_name = "?"
    for pose in cams["poses"]:
        out = Path(args.out) / f"{pose['name']}.ppm"
        cmd = [args.bin, "--scene", args.scene, "--out", str(out), "--cam",
               str(pose["yaw"]), str(pose["pitch"]), str(pose["distance"]), fov]
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            print(f"{pose['name']:<10} FAIL: {res.stderr.strip()}")
            ok = False
            continue
        line = next(l for l in res.stdout.splitlines() if l.startswith("stats "))
        st = {k: (v if k == "sort" else int(v)) for k, v in (kv.split("=") for kv in line.split()[1:])}
        sort_name = st["sort"]
        p = psnr(read_ppm(out), read_png(Path(args.golden) / f"{pose['name']}.png"))
        flag = "" if p >= args.min_psnr else "  < FAIL"
        ok &= p >= args.min_psnr
        d = "-" if st["dir"] < 0 else st["dir"]
        print(f"{pose['name']:<10} {p:>8.2f} {d:>4} {st['visible']:>8} {st['dropped']:>8}"
              f" {st['moves']:>8} {st['project_us'] / 1000:>8.2f} {st['sort_us'] / 1000:>8.2f}"
              f" {st['raster_us'] / 1000:>8.2f} {st['push_us'] / 1000:>8.2f}{flag}")
    print("timings are desktop wall-clock (ASan/UBSan build unless SANITIZE= is set)")
    print(f"{'PASS' if ok else 'FAIL'}    C renderer, sort {sort_name}, vs tests/golden (min {args.min_psnr} dB)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
