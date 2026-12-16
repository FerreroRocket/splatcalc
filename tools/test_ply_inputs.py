#!/usr/bin/env python3
"""Converter input test (part of make test): PLY variants real exporters
produce, and the damage real captures carry.

  - the same splats as binary little-endian, big-endian, ASCII and with a
    CRLF header must convert to identical scene.bin bytes
  - extra properties (uchar red/green/blue, double x/y/z), comment and
    obj_info lines, a face element after the vertices: accepted, ignored
  - SH degree from the f_rest_* count (0, 1, 3; 15 fields = non-standard)
  - NaN / inf rows and collapsed scales: dropped by the sanity step
  - far outlier positions (no --crop): dropped, and they must not set the
    frame (the output bbox stays the scene's)
  - huge splats: dropped by --max-scale
  - missing fields, truncated data, unknown format: a clean "error:" exit

Usage: python3 tools/test_ply_inputs.py [--out out/ply_inputs]
"""
import argparse
import subprocess
import sys
from pathlib import Path

import numpy as np

import convert
from splatlib import parse_scene

N = 600
TYPES = {"float": "f4", "double": "f8", "uchar": "u1"}


def splats(rng, n=N):
    """A 2x2x2 cube of splats, float32-exact values (so ASCII round-trips)."""
    c = {k: rng.uniform(-1, 1, n) for k in ("x", "y", "z")}
    for i in range(3):
        c[f"f_dc_{i}"] = rng.normal(0, 1, n)
    c["opacity"] = rng.normal(2, 0.5, n)
    for i in range(3):
        c[f"scale_{i}"] = np.log(rng.uniform(0.03, 0.06, n))
    for i in range(4):
        c[f"rot_{i}"] = rng.normal(0, 1, n)
    return {k: v.astype(np.float32).astype(np.float64) for k, v in c.items()}


def write(path, cols, fmt="binary_little_endian", types=None, header_extra=(), faces=False,
          eol="\n"):
    types = types or {}
    names = list(cols)
    n = len(cols[names[0]])
    head = ["ply", f"format {fmt} 1.0", *header_extra, f"element vertex {n}"]
    head += [f"property {types.get(k, 'float')} {k}" for k in names]
    if faces:
        head += ["element face 1", "property list uchar int vertex_indices"]
    head.append("end_header")
    if fmt == "ascii":
        body = "".join(" ".join(repr(float(cols[k][i])) for k in names) + "\n"
                       for i in range(n)).encode()
        if faces:
            body += b"3 0 1 2\n"
    else:
        e = "<" if fmt == "binary_little_endian" else ">"
        arr = np.empty(n, [(k, e + TYPES[types.get(k, "float")]) for k in names])
        for k in names:
            arr[k] = cols[k]
        body = arr.tobytes()
        if faces:
            body += b"\x03" + np.array([0, 1, 2], e + "i4").tobytes()
    Path(path).write_bytes((eol.join(head) + eol).encode() + body)


def convert_file(path, *opts):
    ap = argparse.ArgumentParser()
    convert.add_args(ap)
    args = convert.parse_args(ap, [str(path), *opts])
    lines = []
    res = convert.build(args, log=lines.append)
    return res, lines


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default="out/ply_inputs")
    out = Path(ap.parse_args().out)
    out.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(5)
    ok = True

    def check(cond, what):
        nonlocal ok
        ok &= bool(cond)
        print(f"{'PASS' if cond else 'FAIL'}    {what}")

    base = splats(rng)
    plain = ["--min-neighbours", "0"]   # a sparse random cube: keep every splat

    # Encodings: identical output.
    blobs = {}
    for name, kw in [("le", {}), ("be", {"fmt": "binary_big_endian"}), ("ascii", {"fmt": "ascii"}),
                     ("crlf", {"eol": "\r\n"})]:
        write(out / f"{name}.ply", base, **kw)
        blobs[name] = convert_file(out / f"{name}.ply", *plain)[0]["blob"]
    check(all(b == blobs["le"] for b in blobs.values()),
          "little-endian, big-endian, ASCII and CRLF header: identical scene.bin")

    # Extra fields, comments, a face element.
    extra = dict(base, red=rng.integers(0, 256, N), green=rng.integers(0, 256, N),
                 blue=rng.integers(0, 256, N))
    write(out / "extra.ply", extra, types={"red": "uchar", "green": "uchar", "blue": "uchar",
                                           "x": "double", "y": "double", "z": "double"},
          header_extra=["comment exported by a test", "obj_info nothing"], faces=True)
    check(convert_file(out / "extra.ply", *plain)[0]["blob"] == blobs["le"],
          "extra uchar/double properties, comments, trailing face element: ignored")

    # SH degree.
    for k, want in ((0, 0), (9, 1), (45, 3), (15, None)):
        cols = dict(base, **{f"f_rest_{i}": np.zeros(N) for i in range(k)})
        write(out / f"sh{k}.ply", cols)
        res, lines = convert_file(out / f"sh{k}.ply", *plain)
        check(res["act"]["sh_degree"] == want and res["blob"] == blobs["le"],
              f"{k} f_rest fields: SH degree {want}, DC colour only ({lines[0].split('(')[1][:-1]})")

    # Damage: NaN / inf, collapsed scales, far outliers, huge splats.
    bad = {k: v.copy() for k, v in base.items()}
    bad["x"][:5] = np.nan
    bad["opacity"][5:10] = np.inf
    bad["rot_2"][10:15] = np.nan
    bad["scale_0"][15:20] = bad["scale_1"][15:20] = bad["scale_2"][15:20] = -30.0   # sigma 1e-13
    bad["x"][20], bad["y"][21], bad["z"][22] = 5e5, -3e4, 1e3                       # far away
    bad["scale_1"][30:33] = np.log(3.0)                                              # sigma 3 in a 2-cube
    write(out / "damaged.ply", bad)
    res, lines = convert_file(out / "damaged.ply", *plain)
    scene = parse_scene(res["blob"])
    kept = set(res["kept"].tolist())
    print("        " + "\n        ".join(lines[1:5]))
    check(not kept & set(range(0, 15)), "NaN / inf rows dropped")
    check(not kept & set(range(15, 20)), "collapsed scales dropped")
    check(not kept & {20, 21, 22}, "far outlier positions dropped (no --crop)")
    check(not kept & {30, 31, 32}, "huge splats dropped (--max-scale)")
    half = np.linalg.norm(scene["bbox_max"] - scene["bbox_min"]) / 2
    check(scene["count"] == N - 26 and abs(half - 4.0) < 0.5,
          f"{scene['count']} kept, frame set by the scene (half-diagonal {half:.2f}, --size 4)")

    # Clean errors.
    missing = {k: v for k, v in base.items() if k != "rot_3"}
    write(out / "missing.ply", missing)
    raw = (out / "le.ply").read_bytes()
    (out / "truncated.ply").write_bytes(raw[:len(raw) - 100])
    (out / "unknown.ply").write_bytes(raw.replace(b"binary_little_endian", b"binary_middle_endian", 1))
    (out / "notply.ply").write_bytes(b"hello\n")
    for name, want in (("missing", "missing rot_3"), ("truncated", "truncated"),
                       ("unknown", "unsupported PLY format"), ("notply", "not a PLY file")):
        r = subprocess.run([sys.executable, str(Path(__file__).with_name("convert.py")),
                            str(out / f"{name}.ply"), "-o", str(out / f"{name}.bin")],
                           capture_output=True, text=True)
        msg = r.stderr.strip().splitlines()[-1] if r.stderr.strip() else ""
        check(r.returncode == 1 and msg.startswith("error:") and want in msg
              and "Traceback" not in r.stderr, f"{name}: {msg}")

    print(f"{'PASS' if ok else 'FAIL'}    converter PLY inputs")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
