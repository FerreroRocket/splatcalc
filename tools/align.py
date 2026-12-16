#!/usr/bin/env python3
"""Register one capture of a scene to another (say a retrained, splat-capped
run to the original), when they were trained in different coordinate systems.

A similarity transform x' = s R x + t is fitted to the splat centres by
symmetric trimmed ICP (Umeyama on nearest-neighbour pairs in both directions,
the worst 10% of pairs dropped; using both directions stops the scale from
shrinking onto a part of the target). ICP needs a start near the answer, so
it is run from 72 rotations (the 24 axis-aligned ones and 48 random) on small samples, the best 5 are
run to convergence, and the winner is polished on bigger ones.

Usage (prints the transform and residual):
  python3 tools/align.py retrained.ply original.ply
"""
import sys
import time

import numpy as np

from splatlib import quat_to_rot


def _nn(A, B, chunk=2048):
    """For each row of A: (index of, squared distance to) the nearest row of B."""
    B2 = np.einsum("ij,ij->i", B, B)
    idx = np.empty(len(A), np.int64)
    d2 = np.empty(len(A))
    for i in range(0, len(A), chunk):
        a = A[i:i + chunk]
        d = B2[None, :] - 2.0 * (a @ B.T)
        j = np.argmin(d, axis=1)
        idx[i:i + chunk] = j
        d2[i:i + chunk] = np.maximum(d[np.arange(len(a)), j] + np.einsum("ij,ij->i", a, a), 0)
    return idx, d2


def umeyama(P, Q):
    """s, R, t minimising sum |s R p + t - q|^2 over the pairs (rows)."""
    mp, mq = P.mean(0), Q.mean(0)
    p, q = P - mp, Q - mq
    U, S, Vt = np.linalg.svd(q.T @ p / len(P))
    D = np.diag([1.0, 1.0, np.sign(np.linalg.det(U @ Vt))])
    R = U @ D @ Vt
    s = float(np.trace(np.diag(S) @ D) / (p ** 2).sum(1).mean())
    return s, R, mq - s * R @ mp


def _apply(T, X):
    s, R, t = T
    return s * X @ R.T + t


def _compose(A, B):
    """A after B."""
    return (A[0] * B[0], A[1] @ B[1], A[0] * A[1] @ B[2] + A[2])


def icp(P, Q, T, iters, keep=0.9, tol=1e-6):
    """Symmetric trimmed ICP from T (it converges slowly: allow ~100 iterations;
    stops early once the transform stops moving). Returns (T, rms of the kept pairs)."""
    for _ in range(iters):
        prev = T
        Pt = _apply(T, P)
        i, dp = _nn(Pt, Q)
        j, dq = _nn(Q, Pt)
        src = np.concatenate([P, P[j]])
        dst = np.concatenate([Q[i], Q])
        d = np.concatenate([dp, dq])
        good = d <= np.quantile(d, keep)
        T = umeyama(src[good], dst[good])
        if (abs(T[0] - prev[0]) < tol and np.abs(T[1] - prev[1]).max() < tol
                and np.abs(T[2] - prev[2]).max() < tol):
            break
    Pt = _apply(T, P)
    d = np.concatenate([_nn(Pt, Q)[1], _nn(Q, Pt)[1]])
    return T, float(np.sqrt(np.mean(np.sort(d)[: int(keep * len(d))])))


def _starts(n_random=48, seed=1):
    """The 24 axis-aligned rotations plus n_random uniform ones (seeded): ICP's
    basin is roughly +-30 degrees, and the 24 alone leave gaps up to 63."""
    out = []
    for perm in ([0, 1, 2], [1, 2, 0], [2, 0, 1], [0, 2, 1], [2, 1, 0], [1, 0, 2]):
        for signs in ([1, 1, 1], [1, -1, -1], [-1, 1, -1], [-1, -1, 1]):
            M = np.zeros((3, 3))
            M[range(3), perm] = signs
            if np.linalg.det(M) < 0:
                M = -M
            out.append(M)
    q = np.random.default_rng(seed).normal(size=(n_random, 4))
    out += list(quat_to_rot(q / np.linalg.norm(q, axis=1, keepdims=True)))
    return out


def _sample(pos, w, n, rng):
    if len(pos) <= n:
        return pos
    return pos[rng.choice(len(pos), n, replace=False, p=w / w.sum())]


def register(src_pos, src_w, dst_pos, dst_w, seed=0, log=print):
    """Similarity (s, R, t) taking src positions onto dst. Weights pick samples."""
    t0 = time.time()
    rng = np.random.default_rng(seed)

    def robust_frame(pos, w):
        c = np.median(pos, axis=0)
        r = np.median(np.linalg.norm(pos - c, axis=1))
        return c, r

    cs, rs = robust_frame(src_pos, src_w)
    cd, rd = robust_frame(dst_pos, dst_w)
    # Work in normalised coordinates: each cloud centred on its median, unit median radius.
    S = (src_pos - cs) / rs
    D = (dst_pos - cd) / rd
    keep_s = np.linalg.norm(S, axis=1) < 4
    keep_d = np.linalg.norm(D, axis=1) < 4
    S, sw = S[keep_s], src_w[keep_s]
    D, dw = D[keep_d], dst_w[keep_d]

    Ps, Qs = _sample(S, sw, 800, rng), _sample(D, dw, 3000, rng)
    coarse = []
    for R0 in _starts():
        T, err = icp(Ps, Qs, (1.0, R0, np.zeros(3)), 10)
        coarse.append((err, T))
    coarse.sort(key=lambda r: r[0])
    Pb, Qb = _sample(S, sw, 1500, rng), _sample(D, dw, 6000, rng)
    refined = sorted((icp(Pb, Qb, T, 150) for _, T in coarse[:5]), key=lambda r: r[1])
    Pf, Qf = _sample(S, sw, 4000, rng), _sample(D, dw, 20000, rng)
    Tn, err = icp(Pf, Qf, refined[0][0], 60)
    # Undo the normalisations: x -> (x - cs)/rs -> Tn -> * rd + cd
    T = _compose((rd, np.eye(3), cd), _compose(Tn, (1 / rs, np.eye(3), -cs / rs)))
    log(f"{'align':<14} similarity: scale {T[0]:.4g}, rotation {np.degrees(np.arccos(np.clip((np.trace(T[1]) - 1) / 2, -1, 1))):.1f} deg, "
        f"residual {err * rd:.4g} ({err * 100:.2f}% of the target's median radius; "
        f"best start {refined[0][1]:.3f} vs next {refined[1][1]:.3f}), {time.time() - t0:.0f} s")
    return T, err


def rot_to_quat(R):
    """3x3 rotation to a (w, x, y, z) quaternion."""
    w = np.sqrt(max(0.0, 1 + R[0, 0] + R[1, 1] + R[2, 2])) / 2
    x = np.copysign(np.sqrt(max(0.0, 1 + R[0, 0] - R[1, 1] - R[2, 2])) / 2, R[2, 1] - R[1, 2])
    y = np.copysign(np.sqrt(max(0.0, 1 - R[0, 0] + R[1, 1] - R[2, 2])) / 2, R[0, 2] - R[2, 0])
    z = np.copysign(np.sqrt(max(0.0, 1 - R[0, 0] - R[1, 1] + R[2, 2])) / 2, R[1, 0] - R[0, 1])
    q = np.array([w, x, y, z])
    return q / np.linalg.norm(q)


def quat_mul(a, b):
    """Hamilton product a * b; a is (4,), b is (N, 4)."""
    w1, x1, y1, z1 = a
    w2, x2, y2, z2 = b.T
    return np.stack([w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2,
                     w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2,
                     w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
                     w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2], -1)


def transform_act(act, T):
    """A copy of an activated capture moved by the similarity T: positions, scales
    and rotations (so every covariance becomes s^2 R Sigma R^T)."""
    s, R, t = T
    out = dict(act)
    out["pos"] = act["pos"] @ (s * R).T + t
    out["scale"] = act["scale"] * s
    q = act["quat"] / np.linalg.norm(act["quat"], axis=1, keepdims=True)
    out["quat"] = quat_mul(rot_to_quat(R), q)
    return out


def register_acts(src, dst, dst_idx=None, log=print):
    """Register capture src onto capture dst (activated, as convert.load gives).
    dst_idx: dst's splats to match (say its crop). Opaque, finite splats only."""
    def pick(act, idx):
        idx = np.arange(len(act["opacity"])) if idx is None else idx
        ok = np.isfinite(act["pos"][idx]).all(1) & (act["opacity"][idx] >= 0.3)
        idx = idx[ok]
        return act["pos"][idx], act["opacity"][idx]
    sp, sw = pick(src, None)
    dp, dw = pick(dst, dst_idx)
    return register(sp, sw, dp, dw, log=log)


if __name__ == "__main__":
    import convert
    src, dst = convert.load(sys.argv[1]), convert.load(sys.argv[2])
    T, _ = register_acts(src, dst)
    np.set_printoptions(precision=5, suppress=True)
    print("s =", T[0]), print("R =\n", T[1]), print("t =", T[2])
