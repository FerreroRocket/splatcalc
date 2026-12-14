#!/usr/bin/env python3
"""Generate a synthetic capture-like 3DGS .ply to exercise tools/convert.py
(deterministic). It looks like a real capture where it matters to the
converter, though it is not one:

  - full 3DGS layout: nx ny nz, f_dc_*, f_rest_0..44 (SH degree 3), opacity,
    scale_*, rot_*; unnormalised quaternions
  - COLMAP-style frame: -y is up, arbitrary units (x0.37) and an offset centre
  - the subject (a striped vase and a box on a table) is a small part of the
    file; a wide ground plane and a sky shell of big splats surround it
  - floaters: isolated splats in the air, faint splats (opacity < 0.05) and a
    few huge splats inside the subject's region

Labels (see LABELS) are returned by generate() for tests (tools/test_convert.py).
Usage: python3 tools/make_capture_scene.py [out.ply] [--splats 120000] [--seed N]
"""
import argparse
import math

import numpy as np

from make_test_scene import hsv_to_rgb, logit, quat_from_z_to, quat_mul
from splatlib import SH_C0, write_ply

LABELS = ["vase", "box", "table", "ground", "sky", "floater", "faint", "huge"]
UNIT = 0.37                           # input units per "true" unit
OFFSET = np.array([2.1, -0.6, 3.4])   # where the subject's base sits in the input
Q_FLIP = np.array([[0.0, 1.0, 0.0, 0.0]])   # 180 deg about x: y up -> -y up


def _spin(rng, n):
    a = rng.uniform(0, 2 * math.pi, n)
    return np.stack([np.cos(a / 2), 0 * a, 0 * a, np.sin(a / 2)], 1)


def _random_quat(rng, n):
    q = rng.normal(size=(n, 4))
    return q / np.linalg.norm(q, axis=1, keepdims=True)


def generate(n_total=120000, seed=7):
    """Returns (cols dict for write_ply, labels array of indices into LABELS)."""
    rng = np.random.default_rng(seed)
    share = {"vase": 0.34, "box": 0.12, "table": 0.12, "ground": 0.2, "sky": 0.08,
             "floater": 0.01, "faint": 0.04}
    parts = []  # (label, pos, rgb, opacity, scale, quat), y up, true units

    # Vase: surface of revolution, flat splats tangent to it, hue stripes.
    n = int(n_total * share["vase"])
    h = rng.uniform(0, 1.3, n)
    th = rng.uniform(0, 2 * math.pi, n)
    rad = 0.32 + 0.14 * np.sin(3.2 * h + 0.4)
    drad = 0.14 * 3.2 * np.cos(3.2 * h + 0.4)
    pos = np.stack([rad * np.cos(th), 0.05 + h, rad * np.sin(th)], 1)
    normal = np.stack([np.cos(th), -drad, np.sin(th)], 1)
    normal /= np.linalg.norm(normal, axis=1, keepdims=True)
    stripe = (np.floor(h * 7) % 2) > 0
    rgb = np.where(stripe[:, None], hsv_to_rgb(0.6 + 0.05 * np.sin(th), np.full(n, 0.7), np.full(n, 0.8)),
                   [0.92, 0.88, 0.8])
    sigma = math.sqrt(4 * math.pi * 0.4 * 1.3 / n) * 0.9
    scale = np.stack([rng.uniform(0.8, 1.3, n) * sigma, rng.uniform(0.6, 1.0, n) * sigma,
                      np.full(n, sigma * 0.1)], 1)
    parts.append(("vase", pos, rgb, rng.uniform(0.75, 0.98, n), scale,
                  quat_mul(quat_from_z_to(normal), _spin(rng, n))))

    # Box: 6 faces of a 0.45 cube, one colour per face.
    n = int(n_total * share["box"])
    face = rng.integers(0, 6, n)
    uv = rng.uniform(-0.225, 0.225, (n, 2))
    axis, sign = face // 2, np.where(face % 2, 1.0, -1.0)
    local = np.zeros((n, 3))
    for a in range(3):
        m = axis == a
        others = [b for b in range(3) if b != a]
        local[m, a] = sign[m] * 0.225
        local[m, others[0]], local[m, others[1]] = uv[m, 0], uv[m, 1]
    pos = local + [0.75, 0.05 + 0.225, 0.35]
    normal = np.zeros((n, 3))
    normal[np.arange(n), axis] = sign
    face_rgb = np.array([[0.85, 0.2, 0.15], [0.2, 0.7, 0.25], [0.95, 0.85, 0.2],
                         [0.3, 0.3, 0.35], [0.2, 0.35, 0.85], [0.9, 0.5, 0.15]])
    sigma = math.sqrt(6 * 0.45 ** 2 / n) * 0.9
    scale = np.stack([np.full(n, sigma), np.full(n, sigma), np.full(n, sigma * 0.1)], 1)
    parts.append(("box", pos, face_rgb[face] * rng.uniform(0.9, 1.0, (n, 1)),
                  rng.uniform(0.8, 0.98, n), scale,
                  quat_mul(quat_from_z_to(normal), _spin(rng, n))))

    # Table: a wooden disc at y = 0.05, radius 1.3.
    n = int(n_total * share["table"])
    r = 1.3 * np.sqrt(rng.uniform(0, 1, n))
    th = rng.uniform(0, 2 * math.pi, n)
    pos = np.stack([r * np.cos(th), np.full(n, 0.05), r * np.sin(th)], 1)
    grain = 0.5 + 0.5 * np.sin(pos[:, 0] * 25 + 3 * np.sin(pos[:, 2] * 4))
    rgb = np.array([0.45, 0.28, 0.15]) + grain[:, None] * [0.2, 0.12, 0.05]
    sigma = math.sqrt(math.pi * 1.3 ** 2 / n) * 0.9
    scale = np.stack([np.full(n, sigma), np.full(n, sigma), np.full(n, sigma * 0.1)], 1)
    up = np.tile([0.0, 1.0, 0.0], (n, 1))
    parts.append(("table", pos, rgb, rng.uniform(0.85, 0.98, n), scale,
                  quat_mul(quat_from_z_to(up), _spin(rng, n))))

    # Ground: grass from radius 1.4 to 12, splats growing with distance.
    n = int(n_total * share["ground"])
    r = 1.4 + 10.6 * rng.uniform(0, 1, n) ** 2
    th = rng.uniform(0, 2 * math.pi, n)
    pos = np.stack([r * np.cos(th), np.full(n, -0.6), r * np.sin(th)], 1)
    rgb = np.array([0.25, 0.45, 0.18]) * rng.uniform(0.7, 1.2, (n, 1))
    sigma = 0.04 * r
    scale = np.stack([sigma, sigma * 0.8, sigma * 0.1], 1)
    parts.append(("ground", pos, np.clip(rgb, 0, 1), rng.uniform(0.7, 0.95, n), scale,
                  quat_mul(quat_from_z_to(np.tile([0.0, 1.0, 0.0], (n, 1))), _spin(rng, n))))

    # Sky: a shell of big splats at radius 30.
    n = int(n_total * share["sky"])
    d = rng.normal(size=(n, 3))
    d[:, 1] = np.abs(d[:, 1])
    d /= np.linalg.norm(d, axis=1, keepdims=True)
    rgb = np.array([0.55, 0.7, 0.95]) - d[:, 1:2] * [0.25, 0.25, 0.1]
    parts.append(("sky", 30 * d, rgb, rng.uniform(0.6, 0.95, n),
                  np.tile([1.5, 1.5, 0.3], (n, 1)), quat_from_z_to(d)))

    # Floaters: isolated, fairly opaque splats in the air around the subject.
    n = int(n_total * share["floater"])
    pos = rng.uniform([-1.6, 0.2, -1.6], [1.6, 2.2, 1.6], (n, 3))
    parts.append(("floater", pos, rng.uniform(0, 1, (n, 3)), rng.uniform(0.3, 0.9, n),
                  rng.uniform(0.01, 0.04, (n, 3)), _random_quat(rng, n)))

    # Faint: near-transparent haze hugging the subject.
    n = int(n_total * share["faint"])
    pos = rng.uniform([-1.3, 0.05, -1.3], [1.3, 1.5, 1.3], (n, 3))
    parts.append(("faint", pos, rng.uniform(0.3, 0.7, (n, 3)), rng.uniform(0.003, 0.03, n),
                  rng.uniform(0.01, 0.04, (n, 3)), _random_quat(rng, n)))

    # Huge: a few big blobs over the subject, as badly fitted splats are.
    n = 24
    pos = rng.uniform([-1.0, 0.1, -1.0], [1.0, 1.4, 1.0], (n, 3))
    parts.append(("huge", pos, rng.uniform(0.3, 0.7, (n, 3)), rng.uniform(0.1, 0.3, n),
                  rng.uniform(0.35, 0.7, (n, 3)), _random_quat(rng, n)))

    labels = np.concatenate([np.full(len(p[1]), LABELS.index(p[0])) for p in parts])
    pos, rgb, opac, scale, quat = (np.concatenate(c) for c in zip(*[p[1:] for p in parts]))
    # Shuffle, as a trained capture's order is arbitrary.
    perm = rng.permutation(len(pos))
    labels, pos, rgb, opac, scale, quat = (a[perm] for a in (labels, pos, rgb, opac, scale, quat))

    # To the capture frame: y up -> -y up (180 deg about x), units, offset.
    pos = pos * [1.0, -1.0, -1.0] * UNIT + OFFSET
    scale = scale * UNIT
    quat = quat_mul(np.repeat(Q_FLIP, len(quat), 0), quat)
    quat = quat * rng.uniform(0.5, 2.0, (len(quat), 1))
    n = len(pos)
    fdc = (np.clip(rgb, 0, 1) - 0.5) / SH_C0
    cols = {"x": pos[:, 0], "y": pos[:, 1], "z": pos[:, 2],
            "nx": np.zeros(n), "ny": np.zeros(n), "nz": np.zeros(n),
            "f_dc_0": fdc[:, 0], "f_dc_1": fdc[:, 1], "f_dc_2": fdc[:, 2]}
    rest = rng.normal(0, 0.05, (n, 45)).astype(np.float32)
    for i in range(45):
        cols[f"f_rest_{i}"] = rest[:, i]
    cols["opacity"] = logit(opac)
    for i in range(3):
        cols[f"scale_{i}"] = np.log(scale[:, i])
    for i in range(4):
        cols[f"rot_{i}"] = quat[:, i]
    return cols, labels


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", nargs="?", default="out/capture.ply")
    ap.add_argument("--splats", type=int, default=120000)
    ap.add_argument("--seed", type=int, default=7)
    args = ap.parse_args()
    cols, labels = generate(args.splats, args.seed)
    write_ply(args.out, cols)
    counts = ", ".join(f"{name} {int(np.sum(labels == i))}" for i, name in enumerate(LABELS))
    print(f"wrote {args.out}: {len(labels)} splats ({counts})")


if __name__ == "__main__":
    main()
