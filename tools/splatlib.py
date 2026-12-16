"""Shared SplatCalc tooling: PLY I/O, parameter activation, the scene.bin
format, the orbit camera, the reference rasteriser and PNG output.

The rasteriser in this file is the specification for the C renderer. Change
both together.
"""
import json
import math
import re
import struct
import zlib
from pathlib import Path

import numpy as np

SH_C0 = 0.28209479177387814
W, H = 320, 240

# ---------------------------------------------------------------- PLY ------

_PLY_TYPES = {
    "char": "i1", "int8": "i1", "uchar": "u1", "uint8": "u1",
    "short": "i2", "int16": "i2", "ushort": "u2", "uint16": "u2",
    "int": "i4", "int32": "i4", "uint": "u4", "uint32": "u4",
    "float": "f4", "float32": "f4", "double": "f8", "float64": "f8",
}

GS_FIELDS = ["x", "y", "z", "nx", "ny", "nz", "f_dc_0", "f_dc_1", "f_dc_2",
             "opacity", "scale_0", "scale_1", "scale_2",
             "rot_0", "rot_1", "rot_2", "rot_3"]


_PLY_FORMATS = {"binary_little_endian": "<", "binary_big_endian": ">", "ascii": None}


def read_ply(path, fields=None):
    """Read the vertex element of a PLY into a dict of float64 arrays.
    Binary (either endianness) or ASCII; LF or CRLF header. The vertex element
    must come first, as it does in 3DGS output; later elements are ignored.
    fields: names to convert (default all); the others are listed in the
    returned dict's "_names" entry but not loaded."""
    data = Path(path).read_bytes()
    m = re.search(rb"end_header\r?\n", data[:65536])
    if not data.startswith(b"ply") or not m:
        raise ValueError(f"{path}: not a PLY file")
    header = data[:m.start()].decode("ascii", "replace").splitlines()
    fmt = next((l.split()[1] for l in header if l.startswith("format ")), None)
    if fmt not in _PLY_FORMATS:
        raise ValueError(f"{path}: unsupported PLY format {fmt!r}")
    endian = _PLY_FORMATS[fmt] or "<"
    wanted = None if fields is None else set(fields)
    count, props, in_vertex = None, [], False
    for line in header:
        parts = line.split()
        if parts[:1] == ["element"]:
            if count is not None and not in_vertex:
                break
            in_vertex = parts[1] == "vertex"
            if in_vertex:
                count = int(parts[2])
            elif count is None:
                raise ValueError(f"{path}: vertex must be the first element")
        elif parts[:1] == ["property"] and in_vertex:
            if parts[1] == "list":
                raise ValueError(f"{path}: list properties in vertex not supported")
            if parts[1] not in _PLY_TYPES:
                raise ValueError(f"{path}: unknown property type {parts[1]!r}")
            props.append((parts[2], endian + _PLY_TYPES[parts[1]]))
    if count is None:
        raise ValueError(f"{path}: no vertex element")
    if fmt == "ascii":
        nf = len(props)
        tokens = data[m.end():].split(None, count * nf)[:count * nf]
        if len(tokens) < count * nf:
            raise ValueError(f"{path}: truncated ASCII vertex data")
        table = np.array(tokens, dtype=np.float64).reshape(count, nf)
        cols = {name: table[:, k] for k, (name, _) in enumerate(props)}
    else:
        dt = np.dtype(props)
        if len(data) - m.end() < count * dt.itemsize:
            raise ValueError(f"{path}: truncated: {count} vertices need {count * dt.itemsize} bytes")
        arr = np.frombuffer(data, dtype=dt, count=count, offset=m.end())
        cols = {name: arr[name] for name, _ in props}
    out = {name: np.asarray(v, dtype=np.float64) for name, v in cols.items()
           if wanted is None or name in wanted}
    out["_names"] = [name for name, _ in props]
    return out


def write_ply(path, cols):
    """Write a dict of equal-length arrays as float32 binary PLY vertices."""
    names = list(cols)
    n = len(cols[names[0]])
    arr = np.empty(n, dtype=[(k, "<f4") for k in names])
    for k in names:
        arr[k] = cols[k]
    head = ["ply", "format binary_little_endian 1.0", f"element vertex {n}"]
    head += [f"property float {k}" for k in names] + ["end_header", ""]
    Path(path).write_bytes("\n".join(head).encode("ascii") + arr.tobytes())


# ----------------------------------------------------------- activation ----

def quat_to_rot(q):
    """(N,4) normalised quaternions (w, x, y, z), as in 3DGS rot_0..3, to (N,3,3)."""
    w, x, y, z = q[:, 0], q[:, 1], q[:, 2], q[:, 3]
    return np.stack([
        np.stack([1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)], -1),
        np.stack([2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)], -1),
        np.stack([2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)], -1),
    ], -2)


def activate(ply):
    """Turn raw 3DGS fields into render-space parameters (float64)."""
    pos = np.stack([ply["x"], ply["y"], ply["z"]], -1)
    color = np.clip(0.5 + SH_C0 * np.stack([ply[f"f_dc_{i}"] for i in range(3)], -1), 0, 1)
    with np.errstate(over="ignore"):
        opacity = 1.0 / (1.0 + np.exp(-ply["opacity"]))
        scale = np.exp(np.stack([ply[f"scale_{i}"] for i in range(3)], -1))
    q = np.stack([ply[f"rot_{i}"] for i in range(4)], -1)
    qn = np.linalg.norm(q, axis=1, keepdims=True)
    quat = q / np.where(qn > 0, qn, 1)
    return {"pos": pos, "color": color, "opacity": opacity, "scale": scale,
            "quat": quat, "quat_norm": qn[:, 0]}


def covariance(scale, quat):
    """Sigma = R S S^T R^T, returned as (N,3,3)."""
    m = quat_to_rot(quat) * scale[:, None, :]  # R @ diag(s)
    return m @ np.swapaxes(m, 1, 2)


COV_IDX = [(0, 0), (0, 1), (0, 2), (1, 1), (1, 2), (2, 2)]  # xx xy xz yy yz zz


def cov_to6(cov):
    return np.stack([cov[:, i, j] for i, j in COV_IDX], -1)


def cov_from6(c6):
    xx, xy, xz, yy, yz, zz = (c6[:, i] for i in range(6))
    return np.stack([np.stack([xx, xy, xz], -1),
                     np.stack([xy, yy, yz], -1),
                     np.stack([xz, yz, zz], -1)], -2)


# ------------------------------------------------------------ scene.bin ----

MAGIC = b"SPLT"
VERSION = 2
HEADER_FMT = "<4sHH3f3ff"            # 36 bytes, then the splats
SPLAT_DTYPE = np.dtype([("pos", "<i2", 3), ("cov", "<i2", 6),
                        ("rgb565", "<u2"), ("opacity", "u1"), ("pad", "u1", 3)])
assert struct.calcsize(HEADER_FMT) == 36 and SPLAT_DTYPE.itemsize == 24

Q = 32767


def rgb565_encode(rgb):
    """float [0,1] (N,3) to uint16 RGB565 (round to nearest)."""
    r = np.round(np.clip(rgb[:, 0], 0, 1) * 31).astype(np.uint16)
    g = np.round(np.clip(rgb[:, 1], 0, 1) * 63).astype(np.uint16)
    b = np.round(np.clip(rgb[:, 2], 0, 1) * 31).astype(np.uint16)
    return (r << 11) | (g << 5) | b


def rgb565_decode(v):
    """uint16 RGB565 to 8-bit by bit replication, as the LCD does: (...,3) uint8."""
    v = np.asarray(v, dtype=np.uint32)
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)


def read_scene(path):
    """Read scene.bin and return the dequantised scene (float64)."""
    return parse_scene(Path(path).read_bytes(), path)


def parse_scene(data, path="scene.bin"):
    """Dequantise scene.bin bytes (float64)."""
    magic, ver, count, *rest = struct.unpack_from(HEADER_FMT, data, 0)
    if magic != MAGIC or ver != VERSION:
        raise ValueError(f"{path}: bad magic/version {magic!r} {ver}")
    bmin, bmax, cov_scale = np.array(rest[0:3]), np.array(rest[3:6]), rest[6]
    off = struct.calcsize(HEADER_FMT)
    sp = np.frombuffer(data, SPLAT_DTYPE, count, off)
    off += count * SPLAT_DTYPE.itemsize
    if off != len(data):
        raise ValueError(f"{path}: size mismatch ({off} expected, {len(data)} found)")
    center, half = (bmin + bmax) / 2, (bmax - bmin) / 2
    return {
        "count": count, "bbox_min": bmin, "bbox_max": bmax, "cov_scale": cov_scale,
        "pos": center + sp["pos"].astype(np.float64) / Q * half,
        "cov": cov_from6(sp["cov"].astype(np.float64) * cov_scale),
        "color": rgb565_decode(sp["rgb565"]).astype(np.float64) / 255.0,
        "opacity": sp["opacity"].astype(np.float64) / 255.0,
        "rgb565": sp["rgb565"].astype(np.int64),
        "opacity_u8": sp["opacity"].astype(np.int64),
    }


# --------------------------------------------------------------- camera ----

def load_cameras(path):
    return json.loads(Path(path).read_text())


def orbit_camera(bmin, bmax, yaw_deg, pitch_deg, distance, fov_y_deg, height=H):
    """Orbit around the bbox centre with y up. distance is a multiple of the
    bbox half-diagonal. Camera space is x right, y down, z forward.
    Returns (W 3x3 world-to-camera rotation, campos, forward, fx, fy, zmin, zmax),
    where [zmin, zmax] bounds the view depth of anything inside the bbox."""
    center = (bmin + bmax) / 2
    radius = np.linalg.norm(bmax - bmin) / 2
    yaw, pitch = math.radians(yaw_deg), math.radians(pitch_deg)
    offset = np.array([math.cos(pitch) * math.sin(yaw), math.sin(pitch),
                       math.cos(pitch) * math.cos(yaw)])
    campos = center + distance * radius * offset
    fwd = -offset
    right = np.cross(fwd, [0.0, 1.0, 0.0])
    right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    Wm = np.stack([right, -up, fwd])
    f = 0.5 * height / math.tan(math.radians(fov_y_deg) / 2)
    D = distance * radius
    return Wm, campos, fwd, f, f, D - radius, D + radius


FIT_MARGIN = 0.92    # the bbox corners fill at most 92% of the half-width / half-height
FIT_MIN, FIT_MAX = 0.5, 8.0


def fit_distance(bmin, bmax, yaw_deg, pitch_deg, fov_y_deg):
    """Smallest orbit distance (multiple of the bbox half-diagonal) at which all
    8 bbox corners are in front of the camera and inside FIT_MARGIN of the
    320x240 frame. Bisection, 24 steps: the same loop as render_fit_distance()
    in src/render.c, so device and tools agree."""
    corners = np.array([[(bmin, bmax)[(k >> i) & 1][i] for i in range(3)] for k in range(8)])

    def fits(dist):
        Wm, campos, _, fx, fy, _, _ = orbit_camera(bmin, bmax, yaw_deg, pitch_deg, dist, fov_y_deg)
        t = (corners - campos) @ Wm.T
        if np.any(t[:, 2] <= 1e-6):
            return False
        return bool(np.all(np.abs(fx * t[:, 0] / t[:, 2]) <= FIT_MARGIN * W / 2) and
                    np.all(np.abs(fy * t[:, 1] / t[:, 2]) <= FIT_MARGIN * H / 2))

    lo, hi = FIT_MIN, FIT_MAX
    if fits(lo):
        return lo
    if not fits(hi):
        return hi
    for _ in range(24):
        mid = 0.5 * (lo + hi)
        lo, hi = (lo, mid) if fits(mid) else (mid, hi)
    return hi


def camera_for(pose, cams, bmin, bmax, height=H):
    return orbit_camera(bmin, bmax, pose["yaw"], pose["pitch"], pose["distance"],
                        cams.get("fov_y", 60.0), height)


# ----------------------------------------------------------- rasteriser ----

NEAR = 0.2
DILATE = 0.3
ALPHA_MAX = 0.99
ALPHA_MIN = 1.0 / 255.0
T_MIN = 0.02


def project_float(pos, cov, cam, w=W, h=H):
    """Vectorised float projection for render(): returns (ok, u, v, conic (N,3), r)."""
    Wm, campos, _, fx, fy = cam[:5]
    t = (pos - campos) @ Wm.T
    x, y, z = t[:, 0], t[:, 1], t[:, 2]
    ok = z > NEAR
    z = np.where(ok, z, 1.0)
    covc = Wm @ cov @ Wm.T
    J = np.zeros((len(pos), 2, 3))
    J[:, 0, 0], J[:, 0, 2] = fx / z, -fx * x / (z * z)
    J[:, 1, 1], J[:, 1, 2] = fy / z, -fy * y / (z * z)
    s2 = J @ covc @ np.swapaxes(J, 1, 2)
    a, b, c = s2[:, 0, 0] + DILATE, s2[:, 0, 1], s2[:, 1, 1] + DILATE
    det = a * c - b * b
    ok &= det > 0
    det = np.where(ok, det, 1.0)
    mid = 0.5 * (a + c)
    lam = mid + np.sqrt(np.maximum(0.1, mid * mid - det))
    r = np.ceil(3 * np.sqrt(lam))
    u, v = fx * x / z + w / 2, fy * y / z + h / 2
    return ok, u, v, np.stack([c / det, -b / det, a / det], 1), r


def render(pos, cov, color, opacity, order, cam, parts=False):
    """Ideal float rasteriser, used for the ORIGINAL reference renders.
    Splats are drawn in the given front-to-back order. Returns float RGB (H,W,3)
    in [0,1] on a black background; with parts=True, (premultiplied colour,
    final transmittance T) so any background can be composited later
    (composite()). The device path is project_device() plus
    raster_device() below, which quantise this algorithm:
      t = W (p - campos); skip if t.z <= NEAR
      J = [[fx/z, 0, -fx x/z^2], [0, fy/z, -fy y/z^2]]
      S2 = J W Sigma W^T J^T + DILATE * I; conic = inverse(S2), skip if det <= 0
      radius = ceil(3 sqrt(lambda_max)); skip if the bbox is off-screen
      pixel (px,py) samples at (px+0.5, py+0.5); centre u = fx x/z + W/2
      alpha = min(ALPHA_MAX, opacity exp(-0.5 d^T conic d)); skip if < ALPHA_MIN
      C += T alpha c; T *= 1 - alpha; a pixel stops taking splats once T < T_MIN
    """
    ok, U, V, conic, R = project_float(pos, cov, cam)
    img = np.zeros((H, W, 3))
    T = np.ones((H, W))
    for i in order:
        if not ok[i]:
            continue
        u, v, r = U[i], V[i], R[i]
        x0, x1 = max(0, int(math.floor(u - r))), min(W, int(math.ceil(u + r)) + 1)
        y0, y1 = max(0, int(math.floor(v - r))), min(H, int(math.ceil(v + r)) + 1)
        if x0 >= x1 or y0 >= y1:
            continue
        ca, cb, cc = conic[i]
        dx = (np.arange(x0, x1) + 0.5 - u)[None, :]
        dy = (np.arange(y0, y1) + 0.5 - v)[:, None]
        d = ca * dx * dx + 2 * cb * dx * dy + cc * dy * dy
        alpha = np.minimum(ALPHA_MAX, opacity[i] * np.exp(-0.5 * d))
        Tw = T[y0:y1, x0:x1]
        live = (alpha >= ALPHA_MIN) & (Tw >= T_MIN)
        wgt = np.where(live, alpha * Tw, 0.0)
        img[y0:y1, x0:x1] += wgt[..., None] * color[i]
        T[y0:y1, x0:x1] = np.where(live, Tw * (1 - alpha), Tw)
    if parts:
        return img, T
    return np.clip(img, 0, 1)


def parse_bg(text):
    """Background colour: RRGGBB hex (optionally #), "black" or "grey" (808080)."""
    named = {"black": "000000", "grey": "808080", "gray": "808080", "white": "ffffff"}
    t = named.get(str(text).lower(), str(text).lstrip("#"))
    if len(t) != 6:
        raise ValueError(f"bad background colour {text!r} (want RRGGBB)")
    v = int(t, 16)
    return (v >> 16) & 255, (v >> 8) & 255, v & 255


def composite(img, T, bg=(0, 0, 0)):
    """Float premultiplied colour + transmittance over a background, to rgb8."""
    return to_rgb8(img + T[..., None] * (np.asarray(bg, np.float64) / 255.0))


def to_device_rgb8(img):
    """Float image to 8-bit, through RGB565 as the device shows it."""
    flat = rgb565_encode(img.reshape(-1, 3))
    return rgb565_decode(flat).reshape(img.shape)


def to_rgb8(img):
    return np.round(np.clip(img, 0, 1) * 255).astype(np.uint8)


# ------------------------------------------------------------- device path ----
#
# Bit-level specification of src/render.c + src/raster.c (raster_packed_a).
# The C renderer must make the same decisions, with float32 where C uses
# float. The render resolution is (w, h) = (W, H) / scale with scale 1 or 2;
# the focal length scales with h.
#
# 1. Camera: orbit_camera(..., height=h).
# 2. Project, walking the splats in FILE order (dequantised position and covariance):
#      cull if icut = EXP_CUT[opacity_u8] == 0 (alpha rounds to 0 everywhere)
#      t = W (p - campos); cull if t.z <= NEAR
#      S2 = J W Sigma W^T J^T; a,c += DILATE; det = a c - b^2; cull if det <= 0
#      conic = (c, -b, a) / det, each stored as bfloat16 (round to nearest even)
#      lam = mid + sqrt(max(0.1, mid^2 - det))
#      r = ceil(sqrt(icut * 9/256 * lam)) if icut < 256 else ceil(3 sqrt(lam)); r = min(r, R_MAX)
#      u = fx x/z + w/2, v = fy y/z + h/2; cull if u+r < -1, u-r > w+1 (same for v)
#      x16 = floor(u*16 + 0.5), y16 likewise (12.4 fixed point)
#      bbox from uq = x16/16: x0 = max(0, floor(uq - r)), x1 = min(w, ceil(uq + r) + 1)
#      cull if the bbox is empty
#      key = clamp(floor((z - zmin) * 65535 / (zmax - zmin) + 0.5), 0, 65535)
#      with zmin, zmax = D -/+ R (D = camera distance, R = bbox half-diagonal)
#    Visible splats go into the table in file order. After TABLE_MAX entries
#    the rest are dropped and counted.
# 3. Stable sort by key: equal keys stay in file order (C: LSD radix, 2 x 8 bits).
# 4. Raster. Each pixel is one u32: T (u8, starts at 255) and premultiplied
#    R8 G8 B8 (start at 0). Front to back, for each pixel of the bbox:
#      dx = px + 0.5 - uq, dy = py + 0.5 - vq
#      d = ca*dx*dx + 2*cb*dx*dy + cc*dy*dy (float32; C forward-differences it in Q16)
#      y = trunc(d * Y_SCALE) (Q16 of d/2 log2 e, so exp(-d/2) = 2^-y), y = max(y, 0)
#      skip if y >= ycut = trunc(icut * 9/256 * Y_SCALE)
#      a = alpha_q(y, op) (2^-y as shift + quadratic); skip if a == 0; a = min(a, A_MAX)
#      skip if T <= T_STOP (T < 0.02)
#      w8 = (a * T * 258 + 32768) >> 16                (~ a T / 255^2, Q8)
#      per channel: C = min(255, C + ((c8 * w8 + 128) >> 8))   (c8: RGB565 bit-replicated)
#      T = (T * (255 - a) + 127) // 255
#    Background (bg8, black by default): per channel C = min(255, C + (T * bg8 + 127) // 255).
#    Output: RGB565 with r5 = (R * 31 + 127) // 255, g6 = (G * 63 + 127) // 255, b5 likewise.
# 5. scale 2: each pixel is pushed as a 2x2 block.

TABLE_MAX = 4960     # must equal RENDER_TABLE_MAX in src/budget.h
R_MAX = 255
D_MAX = 9.0
LUT_SIZE = 256
LUT_SCALE = np.float32(LUT_SIZE / D_MAX)
A_MAX = 252          # 0.99 * 255
T_STOP = 5           # t8 <= 5 means T < 0.02
EXP_LUT = np.array([round(255 * math.exp(-0.5 * (i + 0.5) * D_MAX / LUT_SIZE))
                    for i in range(LUT_SIZE)], dtype=np.int64)


def _exp_cut():
    """EXP_CUT[op]: first LUT index where (op * EXP_LUT[i] + 127) // 255 == 0
    (LUT_SIZE = never). Defines how far a splat of opacity op reaches."""
    cut = []
    for op in range(256):
        i = 0
        while i < LUT_SIZE and (op * int(EXP_LUT[i]) + 127) // 255 > 0:
            i += 1
        cut.append(i)
    return np.array(cut, dtype=np.int64)


EXP_CUT = _exp_cut()
Y_SCALE = np.float32(np.float32(0.5) * np.float32(1.44269504) * np.float32(65536.0))
EXP2_C1, EXP2_C2 = 22025, 5641   # 2^-f ~ 1 - C1 f + C2 f^2 (Q15)


def alpha_q(y, op):
    """alpha in 0..255 (before the A_MAX clamp) for y >= 0 in Q16: op * 2^-(y/65536)."""
    n, f = y >> 16, y & 0xFFFF
    t = (EXP2_C2 * f) >> 16
    q = 32768 - ((f * (EXP2_C1 - t)) >> 16)
    return (((op * q) >> n) + 16384) >> 15


def bf16_encode(x):
    b = np.asarray(x, dtype=np.float32).view(np.uint32).astype(np.uint64)
    return ((b + 0x7FFF + ((b >> 16) & 1)) >> 16).astype(np.uint16)


def bf16_decode(h):
    return (np.asarray(h, dtype=np.uint32) << 16).view(np.float32)


def project_device(scene, cam, w=W, h=H):
    """Steps 2 and 3. Returns (table dict of arrays in sorted order, stats)."""
    Wm, campos, _, fx, fy, zmin, zmax = cam
    pos, cov = scene["pos"], scene["cov"]
    op = scene["opacity_u8"]
    icut = EXP_CUT[op]
    t = (pos - campos) @ Wm.T
    x, y, z = t[:, 0], t[:, 1], t[:, 2]
    ok = (icut > 0) & (z > NEAR)
    z = np.where(ok, z, 1.0)
    covc = Wm @ cov @ Wm.T
    J = np.zeros((len(pos), 2, 3))
    J[:, 0, 0] = fx / z
    J[:, 0, 2] = -fx * x / (z * z)
    J[:, 1, 1] = fy / z
    J[:, 1, 2] = -fy * y / (z * z)
    s2 = J @ covc @ np.swapaxes(J, 1, 2)
    a, b, c = s2[:, 0, 0] + DILATE, s2[:, 0, 1], s2[:, 1, 1] + DILATE
    det = a * c - b * b
    ok &= det > 0
    det = np.where(ok, det, 1.0)
    conic = bf16_encode(np.stack([c / det, -b / det, a / det], 1))
    mid = 0.5 * (a + c)
    lam = mid + np.sqrt(np.maximum(0.1, mid * mid - det))
    r_cut = np.ceil(np.sqrt(icut * (D_MAX / LUT_SIZE) * lam))
    r = np.minimum(np.where(icut < LUT_SIZE, r_cut, np.ceil(3 * np.sqrt(lam))), R_MAX)
    u, v = fx * x / z + w / 2, fy * y / z + h / 2
    ok &= (u + r >= -1) & (u - r <= w + 1) & (v + r >= -1) & (v - r <= h + 1)
    u, v = np.where(ok, u, 0), np.where(ok, v, 0)
    x16, y16 = np.floor(u * 16 + 0.5), np.floor(v * 16 + 0.5)
    uq, vq = x16 / 16, y16 / 16
    ok &= (np.minimum(w, np.ceil(uq + r) + 1) > np.maximum(0, np.floor(uq - r)))
    ok &= (np.minimum(h, np.ceil(vq + r) + 1) > np.maximum(0, np.floor(vq - r)))
    key = np.clip(np.floor((t[:, 2] - zmin) * 65535 / (zmax - zmin) + 0.5), 0, 65535)

    vis = np.nonzero(ok)[0]
    dropped = max(0, len(vis) - TABLE_MAX)
    vis = vis[:TABLE_MAX]
    table = {"x16": x16[vis].astype(np.int64), "y16": y16[vis].astype(np.int64),
             "r": r[vis].astype(np.int64), "conic": conic[vis], "key": key[vis].astype(np.int64),
             "rgb565": scene["rgb565"][vis], "op": op[vis]}
    idx = np.argsort(table["key"], kind="stable")
    table = {name: arr[idx] for name, arr in table.items()}
    return table, {"visible": len(vis), "dropped": dropped}


def raster_device(table, w=W, h=H, bg=(0, 0, 0)):
    """Step 4. Returns the RGB565 frame (h,w) as uint16."""
    C = np.zeros((h, w, 3), np.int64)          # premultiplied colour, 8 bits per channel
    T8 = np.full((h, w), 255, np.int64)
    conic = bf16_decode(table["conic"])
    half, two = np.float32(0.5), np.float32(2)
    ystep = np.float32(D_MAX / LUT_SIZE)
    rgb8 = rgb565_decode(table["rgb565"]).astype(np.int64)
    for n in range(len(table["key"])):
        uq, vq = np.float32(table["x16"][n] / 16), np.float32(table["y16"][n] / 16)
        r = int(table["r"][n])
        x0, x1 = max(0, math.floor(uq - r)), min(w, math.ceil(uq + r) + 1)
        y0, y1 = max(0, math.floor(vq - r)), min(h, math.ceil(vq + r) + 1)
        dx = (np.arange(x0, x1).astype(np.float32) + half - uq)[None, :]
        dy = (np.arange(y0, y1).astype(np.float32) + half - vq)[:, None]
        ca, cb, cc = conic[n]
        d = ca * dx * dx + two * cb * dx * dy + cc * dy * dy
        op = int(table["op"][n])
        ycut = int(np.float32(np.float32(EXP_CUT[op]) * ystep) * Y_SCALE)
        y = np.maximum(np.trunc(np.minimum(d * Y_SCALE, np.float32(2 ** 30))).astype(np.int64), 0)
        inside = y < ycut
        a = np.minimum(alpha_q(np.minimum(y, ycut), op), A_MAX)
        t8 = T8[y0:y1, x0:x1]
        live = inside & (a > 0) & (t8 > T_STOP)
        w8 = (a * t8 * 258 + 32768) >> 16
        Cw = C[y0:y1, x0:x1]
        add = (rgb8[n][None, None, :] * w8[..., None] + 128) >> 8
        Cw[...] = np.where(live[..., None], np.minimum(Cw + add, 255), Cw)
        T8[y0:y1, x0:x1] = np.where(live, (t8 * (255 - a) + 127) // 255, t8)
    C = np.minimum(255, C + (T8[..., None] * np.asarray(bg, np.int64) + 127) // 255)
    r5 = (C[..., 0] * 31 + 127) // 255
    g6 = (C[..., 1] * 63 + 127) // 255
    b5 = (C[..., 2] * 31 + 127) // 255
    return ((r5 << 11) | (g6 << 5) | b5).astype(np.uint16)


def render_quantised(scene, pose, cams, stats=None, scale=1, bg=(0, 0, 0)):
    """Device path: quantised data, file order + stable depth sort, integer
    blending into RGB565. scale 2 renders at half resolution and pixel-doubles.
    Returns the 320x240 rgb8 image."""
    w, h = W // scale, H // scale
    cam = camera_for(pose, cams, scene["bbox_min"], scene["bbox_max"], height=h)
    table, st = project_device(scene, cam, w, h)
    if stats is not None:
        stats.update(st)
    img = rgb565_decode(raster_device(table, w, h, bg))
    return img.repeat(scale, axis=0).repeat(scale, axis=1)


def render_original(act, pose, cams, bmin, bmax, parts=False):
    """Reference path: float parameters, exact per-view depth sort, 8-bit output
    on black. Uses the same bbox as the quantised file so the camera matches.
    parts=True returns render()'s (colour, T) for composite()."""
    cam = camera_for(pose, cams, bmin, bmax)
    Wm, campos = cam[0], cam[1]
    depth = (act["pos"] - campos) @ Wm[2]
    order = np.argsort(depth, kind="stable")
    cov = act["cov"] if "cov" in act else covariance(act["scale"], act["quat"])
    out = render(act["pos"], cov, act["color"], act["opacity"], order, cam, parts=parts)
    return out if parts else to_rgb8(out)


def psnr(a, b):
    mse = np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2)
    return float("inf") if mse == 0 else 10 * math.log10(255.0 ** 2 / mse)


# ------------------------------------------------------------------ PNG ----

def write_png(path, rgb8):
    h, w, _ = rgb8.shape
    raw = b"".join(b"\x00" + rgb8[y].tobytes() for y in range(h))

    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n"
                           + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def read_png(path):
    """Read an 8-bit RGB PNG written by write_png (filter type 0 only)."""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    pos, idat, w, h = 8, b"", None, None
    while pos < len(data):
        n, tag = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + n]
        if tag == b"IHDR":
            w, h, depth, ctype = struct.unpack_from(">IIBB", body)
            if (depth, ctype) != (8, 2):
                raise ValueError(f"{path}: only 8-bit RGB PNG is supported")
        elif tag == b"IDAT":
            idat += body
        pos += 12 + n
    raw = np.frombuffer(zlib.decompress(idat), np.uint8).reshape(h, 1 + w * 3)
    if np.any(raw[:, 0] != 0):
        raise ValueError(f"{path}: only PNG filter type 0 is supported")
    return raw[:, 1:].reshape(h, w, 3).copy()


def read_ppm(path):
    """Read a binary P6 PPM with maxval 255."""
    data = Path(path).read_bytes()
    parts = data.split(maxsplit=4)
    if parts[0] != b"P6" or int(parts[3]) != 255:
        raise ValueError(f"{path}: not an 8-bit P6 PPM")
    w, h = int(parts[1]), int(parts[2])
    return np.frombuffer(parts[4][:w * h * 3], np.uint8).reshape(h, w, 3).copy()


# ------------------------------------------------------ comparison sheet ----

SHEET_GAP, SHEET_LABEL = 4, 12


def compare_sheet(titles, rows):
    """rows: [(label, [320x240 rgb8 images, one per title])]. Returns the sheet:
    column titles on top, then one labelled row of images per entry."""
    cols = len(titles)
    sheet = np.full((SHEET_LABEL + len(rows) * (H + SHEET_LABEL + SHEET_GAP) + SHEET_GAP,
                     cols * W + (cols + 1) * SHEET_GAP, 3), 32, np.uint8)
    for c, title in enumerate(titles):
        draw_text(sheet, SHEET_GAP + c * (W + SHEET_GAP) + 2, 3, title)
    for r, (label, imgs) in enumerate(rows):
        y = SHEET_LABEL + r * (H + SHEET_LABEL + SHEET_GAP) + SHEET_LABEL
        draw_text(sheet, SHEET_GAP + 2, y - SHEET_LABEL + 3, label)
        for c, img in enumerate(imgs):
            x = SHEET_GAP + c * (W + SHEET_GAP)
            sheet[y:y + H, x:x + W] = img
    return sheet


def abs_diff_x4(a, b):
    return np.clip(np.abs(a.astype(int) - b.astype(int)) * 4, 0, 255).astype(np.uint8)


# ------------------------------------------- labels (reuses src/font.c) ----

_FONT = None


def _font():
    global _FONT
    if _FONT is None:
        src = (Path(__file__).resolve().parent.parent / "src" / "font.c").read_text()
        _FONT = {m.group(1): [int(v, 16) for v in m.group(2).split(",")]
                 for m in re.finditer(r"\['(.)' - FONT_FIRST\] = \{([^}]*)\}", src)}
    return _FONT


def draw_text(img, x, y, text, scale=1, color=(255, 255, 255)):
    font = _font()
    for ch in text.upper():
        rows = font.get(ch)
        if rows:
            for r, bits in enumerate(rows):
                for c in range(5):
                    if bits & (0x10 >> c):
                        img[y + r * scale:y + (r + 1) * scale, x + c * scale:x + (c + 1) * scale] = color
        x += 6 * scale
