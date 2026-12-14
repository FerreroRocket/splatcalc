#!/usr/bin/env python3
"""Reference renderer: render scene.bin as the device will.

It reads only the quantised file (dequantised first) and sorts like the
device (u16 depth key, stable, file order for ties). The output goes through RGB565, as on the screen. With
--ply it also renders the original float scene with an exact per-view sort,
and prints the PSNR.

Usage:
  python3 tools/preview.py assets/scene.bin [--yaw 30 --pitch 20 --distance 2.2]
                           [--pose NAME --cameras tests/cameras.json]
                           [--ply assets/test_scene.ply] [-o out/preview.png]
"""
import argparse
from pathlib import Path

from splatlib import (activate, load_cameras, psnr, read_ply, read_scene,
                      render_original, render_quantised, write_png)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("scene")
    ap.add_argument("--cameras", default="tests/cameras.json")
    ap.add_argument("--pose", help="named pose from --cameras (overrides yaw/pitch/distance)")
    ap.add_argument("--yaw", type=float, default=30.0)
    ap.add_argument("--pitch", type=float, default=20.0)
    ap.add_argument("--distance", type=float, default=2.2, help="multiple of bbox half-diagonal")
    ap.add_argument("--fov", type=float, default=60.0, help="vertical FOV in degrees")
    ap.add_argument("--ply", help="original .ply to render for comparison")
    ap.add_argument("--scale", type=int, choices=(1, 2), default=1,
                    help="2 = half resolution, pixel-doubled (the interactive path)")
    ap.add_argument("-o", "--out", default="out/preview.png")
    args = ap.parse_args()

    if args.pose:
        cams = load_cameras(args.cameras)
        pose = next((p for p in cams["poses"] if p["name"] == args.pose), None)
        if pose is None:
            raise SystemExit(f"error: no pose {args.pose!r} in {args.cameras}")
    else:
        cams = {"fov_y": args.fov}
        pose = {"name": "custom", "yaw": args.yaw, "pitch": args.pitch, "distance": args.distance}

    scene = read_scene(args.scene)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    st = {}
    q = render_quantised(scene, pose, cams, st, scale=args.scale)
    write_png(out, q)
    print(f"{out}: {scene['count']} splats, {st['visible']} visible, {st['dropped']} dropped")

    if args.ply:
        ref = render_original(activate(read_ply(args.ply)), pose, cams,
                              scene["bbox_min"], scene["bbox_max"])
        ref_path = out.with_name(out.stem + "_orig" + out.suffix)
        write_png(ref_path, ref)
        print(f"{ref_path}: original float scene, PSNR {psnr(q, ref):.2f} dB")


if __name__ == "__main__":
    main()
