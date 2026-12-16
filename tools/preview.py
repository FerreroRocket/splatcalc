#!/usr/bin/env python3
"""Preview a conversion: run the tools/convert.py pipeline on a 3DGS .ply
(same options, same per-filter splat counts), then render a comparison sheet
at --poses orbit poses: the FULL original (every splat in the crop, float
renderer, exact sort) next to the reduced scene as the device renders it
(quantised, splatlib device path), with the PSNR of each pose against the
original on the same background.

The camera orbits the full original's bbox, with the distance fitted to it
at each yaw (as the device's home view is to the scene bbox).

Several configurations can be judged against the same reference renders and
cameras, each giving its own sheet, then a ranking and one --summary sheet
(the original first, then one row per configuration, columns = poses):
  --vary OPTION V1 V2 ...    every combination of the given values (repeatable)
  --config "LABEL: [other.ply] OPTIONS"   one explicit configuration (repeatable)
  --configs FILE             one --config per line (# comments)
Configuration options override the command line's. Another .ply (say a
retrained capture of the same scene, trained in its own coordinate system) is
registered onto the main one (tools/align.py: a similarity fitted by ICP),
moved into its coordinates and converted with its --up and frame, so every row
is seen by the same cameras; its own --up is ignored. If it does not exist yet
its row is a placeholder.

Usage:
  python3 tools/preview.py capture.ply [convert.py options] [--bg 808080]
      [--sheet out/preview.png] [--summary out/summary.png] [--scene-out out/scene.bin]
      [--poses 4] [--pitch 20] [--vary ... | --config ... | --configs FILE]
"""
import argparse
import itertools
import shlex
import sys
import time
from pathlib import Path

import numpy as np

import align
import convert
from splatlib import (H, W, abs_diff_x4, compare_sheet, composite, draw_text, fit_distance,
                      parse_bg, parse_scene, psnr, render_original, render_quantised, write_png)

HOME_YAW = 30.0     # as src/viewer.c


def add_render_args(ap, defaults=True):
    ap.add_argument("--bg", default="000000" if defaults else None,
                    help="background, RRGGBB / black / grey (the device: make BG=...)")


def parse_configs(args, lines, base_vars):
    """[(label, values-for-file-name, namespace or None if the input is missing)]."""
    cp = argparse.ArgumentParser(prog="--config", add_help=False)
    convert.add_args(cp, input_optional=True)
    add_render_args(cp)
    cp.set_defaults(**base_vars)
    out = []
    for line in lines:
        if ":" not in line:
            sys.exit(f"error: --config {line!r}: want 'LABEL: [file.ply] OPTIONS'")
        label, rest = (t.strip() for t in line.split(":", 1))
        tokens = shlex.split(rest)
        c = convert.parse_args(cp, tokens)
        if c.input is None:
            c.input = args.input
        missing = not Path(c.input).exists()
        out.append((label, [label.replace(" ", "_").replace("/", "-")], None if missing else c, c.input))
    return out


def vary_configs(args):
    axes = []
    for opt, *values in args.vary:
        dest = opt.lstrip("-").replace("-", "_")
        if not hasattr(args, dest) or not values:
            sys.exit(f"error: --vary {opt}: unknown option or no values")
        kind = type(getattr(args, dest)) if getattr(args, dest) is not None else str
        axes.append((opt.lstrip("-"), dest, [kind(v) for v in values]))
    out = []
    for values in itertools.product(*[a[2] for a in axes]):
        c = argparse.Namespace(**vars(args))
        for (_, dest, _), v in zip(axes, values):
            setattr(c, dest, v)
        label = " ".join(f"{name} {v:g}" if isinstance(v, float) else f"{name} {v}"
                         for (name, _, _), v in zip(axes, values))
        out.append((label, [f"{v:g}" if isinstance(v, float) else str(v) for v in values], c, c.input))
    return out


def placeholder(text):
    img = np.full((H, W, 3), 48, np.uint8)
    draw_text(img, 8, H // 2 - 10, "NOT FOUND:")
    draw_text(img, 8, H // 2 + 4, text[-50:])
    return img


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    convert.add_args(ap)
    add_render_args(ap)
    ap.add_argument("--sheet", default="out/preview.png",
                    help="sheet path; with several configurations, each appends _<label>")
    ap.add_argument("--summary", help="one sheet with every configuration (rows) at every pose")
    ap.add_argument("--scene-out", help="also write the converted scene.bin here (one configuration)")
    ap.add_argument("--poses", type=int, default=4, help="orbit poses, evenly spaced in yaw")
    ap.add_argument("--pitch", type=float, default=20.0)
    ap.add_argument("--fov", type=float, default=60.0)
    ap.add_argument("--vary", nargs="+", action="append", default=[], metavar="OPTION VALUE",
                    help="convert.py option (without --) and the values to try; repeatable")
    ap.add_argument("--config", action="append", default=[], metavar="'LABEL: [PLY] OPTIONS'")
    ap.add_argument("--configs", metavar="FILE", help="one --config per line")
    args = convert.parse_args(ap, argv)

    lines = list(args.config)
    if args.configs:
        lines += [l.strip() for l in Path(args.configs).read_text().splitlines()
                  if l.strip() and not l.strip().startswith("#")]
    if lines and args.vary:
        sys.exit("error: use --vary or --config, not both")
    base = {k: v for k, v in vars(args).items() if k not in ("config", "configs", "vary", "input")}
    combos = parse_configs(args, lines, base) if lines else vary_configs(args)
    if len(combos) > 1 and args.scene_out:
        sys.exit("error: --scene-out needs a single configuration")

    t0 = time.time()
    # The reference: the main input with the command line's options.
    ref_res = convert.build(args)
    acts = {args.input: ref_res["act"]}
    full = convert.full_original(ref_res)
    bmin, bmax = full["pos"].min(axis=0), full["pos"].max(axis=0)
    cams = {"fov_y": args.fov}
    poses, parts = [], []
    for k in range(args.poses):
        yaw = round(HOME_YAW + 360.0 * k / args.poses, 2)
        poses.append({"name": f"yaw{yaw:g}", "yaw": yaw, "pitch": args.pitch,
                      "distance": fit_distance(bmin, bmax, yaw, args.pitch, args.fov)})
        parts.append(render_original(full, poses[-1], cams, bmin, bmax, parts=True))
    nfull = len(full["opacity"])
    print(f"{'reference':<14} {nfull} splats rendered at {args.poses} poses ({time.time() - t0:.0f} s)")

    summary, rows_all, ref_rows = [], [], {}
    for label, suffix, c, path_in in combos:
        print(f"\n=== {label or 'preview'}")
        bg = parse_bg((c or args).bg)
        bg_name = f"{bg[0]:02X}{bg[1]:02X}{bg[2]:02X}"
        refs = [composite(img, T, bg) for img, T in parts]
        if bg_name not in ref_rows:
            ref_rows[bg_name] = (f"FULL ORIGINAL ({nfull} SPLATS)  BG {bg_name}", refs)
        if c is None:
            print(f"skipped: {path_in} not found (drop it in and re-run)")
            rows_all.append((f"{label}: {path_in} NOT FOUND", [placeholder(path_in)] * len(poses)))
            summary.append((label, None, None, None))
            continue
        if c.input not in acts:
            other = convert.load(c.input)
            T, _ = align.register_acts(other, ref_res["act"], ref_res["cropped"])
            acts[c.input] = align.transform_act(other, T)
        if c.input != args.input:
            c.up = args.up
        res = convert.build(c, act=acts[c.input], frame_from=ref_res)
        if args.scene_out:
            Path(args.scene_out).parent.mkdir(parents=True, exist_ok=True)
            Path(args.scene_out).write_bytes(res["blob"])
            print(f"{'wrote':<14} {args.scene_out}")
        scene = parse_scene(res["blob"])
        cam_scene = dict(scene, bbox_min=bmin, bbox_max=bmax)   # the same cameras for every row
        print(f"{'yaw':>5} {'pitch':>5} {'dist':>5} {'PSNR dB':>8} {'visible':>8} {'dropped':>8}  bg {bg_name}")
        rows, imgs, results = [], [], []
        for pose, ref in zip(poses, refs):
            st = {}
            out = render_quantised(cam_scene, pose, cams, st, bg=bg)
            p = psnr(out, ref)
            results.append(p)
            imgs.append(out)
            print(f"{pose['yaw']:>5g} {pose['pitch']:>5g} {pose['distance']:>5.2f} {p:>8.2f} "
                  f"{st['visible']:>8} {st['dropped']:>8}")
            rows.append((f"YAW {pose['yaw']:g} PITCH {pose['pitch']:g}  PSNR {p:.1f} DB  "
                         f"VISIBLE {st['visible']}" + (f"  {label.upper()}" if label else ""),
                         [ref, out, abs_diff_x4(out, ref)]))
        mean = float(np.mean(results))
        sheet = compare_sheet([f"FULL ORIGINAL ({nfull})", f"DEVICE ({scene['count']})", "ABS DIFF X4"], rows)
        path = Path(args.sheet)
        if len(combos) > 1:
            path = path.with_name(f"{path.stem}_{'_'.join(suffix)}{path.suffix}")
        path.parent.mkdir(parents=True, exist_ok=True)
        write_png(path, sheet)
        print(f"{'mean':>17} {mean:>8.2f}   wrote {path}")
        rows_all.append((f"{label.upper()}  ({scene['count']} SPLATS, BG {bg_name})  MEAN {mean:.2f} DB  "
                         + " ".join(f"{p:.1f}" for p in results), imgs))
        summary.append((label, mean, min(results), path))

    if len(summary) > 1:
        print(f"\n{'configuration':<48} {'mean dB':>8} {'min dB':>7}  sheet")
        for label, mean, worst, path in sorted(summary, key=lambda r: -(r[1] or -1e9)):
            if mean is None:
                print(f"{label:<48} {'-':>8} {'-':>7}  (input not found)")
            else:
                print(f"{label:<48} {mean:>8.2f} {worst:>7.2f}  {path}")
    if args.summary:
        titles = [f"YAW {p['yaw']:g} PITCH {p['pitch']:g}" for p in poses]
        sheet = compare_sheet(titles, list(ref_rows.values()) + rows_all)
        Path(args.summary).parent.mkdir(parents=True, exist_ok=True)
        write_png(args.summary, sheet)
        print(f"wrote {args.summary}")
    print(f"({time.time() - t0:.0f} s)")
    return summary


if __name__ == "__main__":
    main()
