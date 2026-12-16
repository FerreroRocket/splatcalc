#!/usr/bin/env python3
"""Converter + any-scene test (part of make test).

Generates a small synthetic capture (tools/make_capture_scene.py: SH degree 3,
-y up, offset and scaled, background, floaters), converts it with
--auto-crop --up -y, and checks what each filter did with the planted
labels. Then renders the result with the desktop C renderer at the fitted
default camera, and compares it with the splatlib device path (>= --min-psnr).

Usage: python3 tools/test_convert.py [--bin build/desktop/splatcalc_desktop] [--out out/convert_test]
"""
import argparse
import subprocess
import sys
from pathlib import Path

import numpy as np

import convert
import make_capture_scene as mc
from splatlib import (fit_distance, parse_scene, psnr, read_ppm, render_quantised, write_ply)

YAW, PITCH, FOV = 30.0, 20.0, 60.0   # the device's home view (src/viewer.c)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin", default="build/desktop/splatcalc_desktop")
    ap.add_argument("--out", default="out/convert_test")
    ap.add_argument("--min-psnr", type=float, default=38.0)
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    cols, labels = mc.generate(30000, seed=11)
    ply = out / "capture.ply"
    write_ply(ply, cols)
    conv_ap = argparse.ArgumentParser()
    convert.add_args(conv_ap)
    conv = convert.parse_args(conv_ap, [str(ply), "--auto-crop", "--up", "-y", "--max-splats", "2000"])
    log = []
    res = convert.build(conv, log=log.append)
    print("\n".join("        " + line for line in log))
    scene_bin = out / "scene.bin"
    scene_bin.write_bytes(res["blob"])

    ok = True

    def check(cond, what):
        nonlocal ok
        ok &= bool(cond)
        print(f"{'PASS' if cond else 'FAIL'}    {what}")

    lab = {name: i for i, name in enumerate(mc.LABELS)}
    kept_lab = labels[res["kept"]]
    count = {name: int(np.sum(kept_lab == i)) for name, i in lab.items()}
    planted = {name: int(np.sum(labels == i)) for name, i in lab.items()}
    print(f"        kept by label: {count}")
    check(res["act"]["sh_degree"] == 3, "SH degree 3 detected (f_rest_0..44)")
    check(len(res["kept"]) == 2000, "budget: exactly --max-splats kept")
    check(count["sky"] == 0, "crop: no sky splats")
    check(count["faint"] == 0, "opacity: no faint splats")
    check(count["huge"] == 0, "scale: no huge splats")
    check(count["floater"] <= 0.2 * planted["floater"],
          f"isolated: at most 20% of floaters kept ({count['floater']} / {planted['floater']})")
    subject = count["vase"] + count["box"] + count["table"]
    check(min(count["vase"], count["box"], count["table"]) >= 50 and subject >= 0.4 * len(res["kept"]),
          f"budget: the subject keeps its share ({subject} of {len(res['kept'])})")

    # Frame: up is +y (the vase stands above the table, the table above the
    # ground) and the scene is recentred and scaled.
    act = res["act"]
    pos, _ = res["frame"](act["pos"], np.zeros((len(labels), 3, 3)))
    med = {name: float(np.median(pos[res["kept"]][kept_lab == i, 1])) for name, i in lab.items()
           if count[name]}
    check(med["vase"] > med["table"] > med["ground"], "--up -y: vase above table above ground")
    scene = parse_scene(res["blob"])
    half = np.linalg.norm(scene["bbox_max"] - scene["bbox_min"]) / 2
    centre = (scene["bbox_max"] + scene["bbox_min"]) / 2
    check(np.linalg.norm(centre) < 0.3 * half and 2.0 < half < 6.0,
          f"recentred and scaled: bbox centre {np.round(centre, 2).tolist()}, half-diagonal {half:.2f}")

    # The C renderer on this scene at the fitted default camera.
    img = out / "fit.ppm"
    run = subprocess.run([args.bin, "--scene", str(scene_bin), "--out", str(img),
                          "--fit", str(YAW), str(PITCH), str(FOV)],
                         capture_output=True, text=True)
    if run.returncode != 0:
        check(False, f"desktop render: {run.stderr.strip()}")
        return 1
    st = dict(kv.split("=") for kv in next(l for l in run.stdout.splitlines()
                                            if l.startswith("stats ")).split()[1:])
    fit = dict(kv.split("=") for kv in next(l for l in run.stdout.splitlines()
                                             if l.startswith("fit ")).split()[1:])
    dist = fit_distance(scene["bbox_min"], scene["bbox_max"], YAW, PITCH, FOV)
    check(int(fit["count"]) == scene["count"], f"scene count reported: {fit['count']}")
    check(abs(float(fit["distance"]) - dist) < 1e-3, f"fitted distance C {float(fit['distance']):.4f} "
          f"vs splatlib {dist:.4f}")
    check(int(st["visible"]) > 0.5 * scene["count"] and int(st["dropped"]) == 0,
          f"home view sees {st['visible']} of {scene['count']} splats, {st['dropped']} dropped")
    pose = {"yaw": YAW, "pitch": PITCH, "distance": float(fit["distance"])}
    ref = render_quantised(scene, pose, {"fov_y": FOV})
    c_img = read_ppm(img)
    lit = float(np.mean(c_img.max(axis=2) > 8))
    p = psnr(c_img, ref)
    check(p >= args.min_psnr and lit > 0.10,
          f"C vs splatlib at the home view: {p:.2f} dB (min {args.min_psnr}), {100 * lit:.0f}% lit")
    # --reduce merge on the same capture: k-means clusters merged by moment
    # matching, then rendered in C on a grey background against splatlib.
    merge = convert.parse_args(conv_ap, [str(ply), "--auto-crop", "--up", "-y", "--max-splats", "2000",
                                         "--reduce", "merge", "--opacity-merge", "0.85"])
    mres = convert.build(merge, log=lambda *a: None, act=res["act"])
    mscene = parse_scene(mres["blob"])
    (out / "merge.bin").write_bytes(mres["blob"])
    check(1900 <= mscene["count"] <= 2000 and mscene["opacity_u8"].max() <= round(0.99 * 0.85 * 255),
          f"merge: {mscene['count']} clusters of 2000, opacity <= 0.99 x 0.85")
    check(np.allclose(mres["centre"], res["centre"]) and np.isclose(mres["diag"], res["diag"]),
          "merge: same crop and frame as prune")
    run = subprocess.run([args.bin, "--scene", str(out / "merge.bin"), "--out", str(out / "merge.ppm"),
                          "--bg", "808080", "--cam", str(YAW), str(PITCH), str(dist), str(FOV)],
                         capture_output=True, text=True, check=True)
    ref = render_quantised(mscene, {"yaw": YAW, "pitch": PITCH, "distance": dist}, {"fov_y": FOV},
                           bg=(128, 128, 128))
    p = psnr(read_ppm(out / "merge.ppm"), ref)
    check(p >= args.min_psnr, f"merge, grey background: C vs splatlib {p:.2f} dB")
    print(f"{'PASS' if ok else 'FAIL'}    converter + any-scene render")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
