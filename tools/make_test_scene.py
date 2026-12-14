#!/usr/bin/env python3
"""Generate a synthetic 3DGS-style .ply test scene (deterministic).

The scene, with y up:
  - a coloured sphere shell of flat splats tangent to the surface
  - a cube of small isotropic splats coloured by position (an RGB cube)
  - a flat checkered ground disc
  - a few junk splats (near-zero opacity, degenerate scale) that the
    converter must prune

Fields: x y z nx ny nz f_dc_0..2 opacity(logit) scale_0..2(log) rot_0..3 (w,x,y,z).
Usage: python3 tools/make_test_scene.py [out.ply] [--seed N]
"""
import argparse
import math

import numpy as np

from splatlib import SH_C0, write_ply


def quat_from_z_to(n):
    """Quaternions (w,x,y,z) rotating +z onto unit vectors n (N,3)."""
    z = np.array([0.0, 0.0, 1.0])
    axis = np.cross(z, n)
    w = 1.0 + n @ z
    q = np.concatenate([w[:, None], axis], 1)
    flip = w < 1e-6  # n == -z: rotate 180 degrees about x
    q[flip] = [0.0, 1.0, 0.0, 0.0]
    return q / np.linalg.norm(q, axis=1, keepdims=True)


def quat_mul(a, b):
    aw, ax, ay, az = a.T
    bw, bx, by, bz = b.T
    return np.stack([aw * bw - ax * bx - ay * by - az * bz,
                     aw * bx + ax * bw + ay * bz - az * by,
                     aw * by - ax * bz + ay * bw + az * bx,
                     aw * bz + ax * by - ay * bx + az * bw], 1)


def hsv_to_rgb(h, s, v):
    i = np.floor(h * 6).astype(int) % 6
    f = h * 6 - np.floor(h * 6)
    p, q, t = v * (1 - s), v * (1 - f * s), v * (1 - (1 - f) * s)
    table = np.stack([np.stack(c, 1) for c in
                      [(v, t, p), (q, v, p), (p, v, t), (p, q, v), (t, p, v), (v, p, q)]], 1)
    return table[np.arange(len(h)), i]


def logit(p):
    return np.log(p / (1 - p))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", nargs="?", default="assets/test_scene.ply")
    ap.add_argument("--seed", type=int, default=1234)
    args = ap.parse_args()
    rng = np.random.default_rng(args.seed)

    parts = []  # (pos, rgb, opacity, scale, quat)

    # Sphere shell: flat splats tangent to the surface, hue from longitude.
    n = 1400
    i = np.arange(n) + 0.5
    yy = 1 - 2 * i / n
    rr = np.sqrt(1 - yy * yy)
    phi = i * math.pi * (3 - math.sqrt(5))
    normal = np.stack([np.cos(phi) * rr, yy, np.sin(phi) * rr], 1)
    pos = np.array([0.0, 1.3, 0.0]) + 0.9 * normal
    hue = (np.arctan2(normal[:, 2], normal[:, 0]) / (2 * math.pi)) % 1.0
    rgb = hsv_to_rgb(hue, 0.85 - 0.3 * np.abs(yy), np.full(n, 0.95))
    spin = rng.uniform(0, 2 * math.pi, n)
    qspin = np.stack([np.cos(spin / 2), 0 * spin, 0 * spin, np.sin(spin / 2)], 1)
    quat = quat_mul(quat_from_z_to(normal), qspin)
    scale = np.stack([rng.uniform(0.06, 0.09, n), rng.uniform(0.04, 0.07, n),
                      np.full(n, 0.008)], 1)
    parts.append((pos, rgb, rng.uniform(0.8, 0.97, n), scale, quat))

    # Cube: an 8x8x8 grid of small isotropic splats, coloured by position.
    g = (np.arange(8) + 0.5) / 8
    cube = np.stack(np.meshgrid(g, g, g, indexing="ij"), -1).reshape(-1, 3)
    n = len(cube)
    pos = np.array([1.3, 0.05, 0.9]) + 0.7 * cube + rng.normal(0, 0.004, (n, 3))
    q = rng.normal(size=(n, 4))
    parts.append((pos, cube, rng.uniform(0.6, 0.9, n), np.full((n, 3), 0.035),
                  q / np.linalg.norm(q, axis=1, keepdims=True)))

    # Ground disc: flat splats in the xz plane, in a checkerboard.
    n = 1080
    r = 2.6 * np.sqrt(rng.uniform(0, 1, n))
    th = rng.uniform(0, 2 * math.pi, n)
    pos = np.stack([r * np.cos(th), np.zeros(n), r * np.sin(th)], 1)
    check = (np.floor(pos[:, 0] / 0.5) + np.floor(pos[:, 2] / 0.5)) % 2
    rgb = np.where(check[:, None] > 0, [0.75, 0.72, 0.65], [0.22, 0.24, 0.3])
    rgb = rgb * rng.uniform(0.9, 1.0, (n, 1))
    up = np.tile([0.0, 1.0, 0.0], (n, 1))
    spin = rng.uniform(0, 2 * math.pi, n)
    qspin = np.stack([np.cos(spin / 2), 0 * spin, 0 * spin, np.sin(spin / 2)], 1)
    scale = np.stack([rng.uniform(0.09, 0.14, n), rng.uniform(0.07, 0.11, n),
                      np.full(n, 0.005)], 1)
    parts.append((pos, rgb, rng.uniform(0.85, 0.98, n), scale,
                  quat_mul(quat_from_z_to(up), qspin)))

    # Junk the converter must prune: 12 nearly transparent, 4 with degenerate scale.
    n = 16
    pos = rng.uniform(-1, 1, (n, 3)) + [0, 1, 0]
    opac = np.where(np.arange(n) < 12, 0.001, 0.9)
    scale = np.where((np.arange(n) < 12)[:, None], 0.05, 1e-12) * np.ones((n, 3))
    parts.append((pos, rng.uniform(0, 1, (n, 3)), opac, scale, np.tile([1.0, 0, 0, 0], (n, 1))))

    pos, rgb, opac, scale, quat = (np.concatenate(c) for c in zip(*parts))
    # Store unnormalised quaternions, as real 3DGS files do.
    quat = quat * rng.uniform(0.5, 2.0, (len(quat), 1))
    fdc = (rgb - 0.5) / SH_C0
    cols = {"x": pos[:, 0], "y": pos[:, 1], "z": pos[:, 2],
            "nx": 0 * pos[:, 0], "ny": 0 * pos[:, 0], "nz": 0 * pos[:, 0],
            "f_dc_0": fdc[:, 0], "f_dc_1": fdc[:, 1], "f_dc_2": fdc[:, 2],
            "opacity": logit(opac),
            "scale_0": np.log(scale[:, 0]), "scale_1": np.log(scale[:, 1]),
            "scale_2": np.log(scale[:, 2]),
            "rot_0": quat[:, 0], "rot_1": quat[:, 1], "rot_2": quat[:, 2], "rot_3": quat[:, 3]}
    write_ply(args.out, cols)
    print(f"wrote {args.out}: {len(pos)} splats")


if __name__ == "__main__":
    main()
