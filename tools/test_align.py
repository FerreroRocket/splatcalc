#!/usr/bin/env python3
"""tools/align.py: a capture moved by a known similarity is registered back
(scale, rotation and translation recovered), and transform_act moves every
covariance to s^2 R Sigma R^T."""
import sys

import numpy as np

import align
from splatlib import covariance


def main():
    rng = np.random.default_rng(0)
    ok = True

    def check(cond, msg):
        nonlocal ok
        ok &= bool(cond)
        print(f"{'PASS' if cond else 'FAIL'}    {msg}")

    R = np.linalg.qr(rng.normal(size=(3, 3)))[0]
    R *= np.sign(np.linalg.det(R))
    T = (1.7, R, np.array([1.0, 2.0, 3.0]))

    n = 40
    act = {"pos": rng.normal(size=(n, 3)), "scale": rng.uniform(0.1, 1, (n, 3)),
           "quat": rng.normal(size=(n, 4)), "opacity": np.ones(n)}
    moved = align.transform_act(act, T)
    q = act["quat"] / np.linalg.norm(act["quat"], axis=1, keepdims=True)
    check(np.allclose(covariance(moved["scale"], moved["quat"]),
                      T[0] ** 2 * R @ covariance(act["scale"], q) @ R.T)
          and np.allclose(moved["pos"], align._apply(T, act["pos"])),
          "transform_act: positions and covariances")

    # An asymmetric cloud (a body, a head and an arm), moved, shuffled and jittered.
    P = np.concatenate([rng.normal(size=(1500, 3)) * [1, 0.3, 0.5],
                        rng.normal(size=(500, 3)) * 0.2 + [0, 1.5, 0],
                        rng.normal(size=(250, 3)) * 0.1 + [0.8, 0, 0.4]])
    Q = align._apply(T, P[rng.permutation(len(P))]) + rng.normal(size=P.shape) * 0.01
    T2, _ = align.register(P, np.ones(len(P)), Q, np.ones(len(Q)), log=lambda *a: None)
    err = (abs(T2[0] - T[0]), np.abs(T2[1] - R).max(), np.abs(T2[2] - T[2]).max())
    check(err[0] < 0.01 and err[1] < 0.01 and err[2] < 0.02,
          f"register: scale off {err[0]:.1e}, rotation {err[1]:.1e}, translation {err[2]:.1e}")
    print(f"{'PASS' if ok else 'FAIL'}    capture registration")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
