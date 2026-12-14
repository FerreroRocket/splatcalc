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


def read_ply(path):
    """Read the vertex element of a binary little-endian PLY into a dict of
    float64 arrays. The vertex element must come first, as it does in 3DGS output."""
    data = Path(path).read_bytes()
    end = data.find(b"end_header\n")
    if not data.startswith(b"ply\n") or end < 0:
        raise ValueError(f"{path}: not a PLY file")
    header = data[:end].decode("ascii").splitlines()
    if "format binary_little_endian 1.0" not in header:
        raise ValueError(f"{path}: only binary_little_endian PLY is supported")
    count, fields, in_vertex = None, [], False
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
            fields.append((parts[2], "<" + _PLY_TYPES[parts[1]]))
    arr = np.frombuffer(data, dtype=np.dtype(fields), count=count,
                        offset=end + len(b"end_header\n"))
    return {name: arr[name].astype(np.float64) for name, _ in fields}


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


def fibonacci_dirs(n):
    i = np.arange(n) + 0.5
    y = 1 - 2 * i / n
    r = np.sqrt(1 - y * y)
    phi = i * math.pi * (3 - math.sqrt(5))
    return np.stack([np.cos(phi) * r, y, np.sin(phi) * r], -1)


# ------------------------------------------------------------ scene.bin ----

MAGIC = b"SPLT"
VERSION = 1
HEADER_FMT = "<4sHHHH3f3ff"          # 40 bytes, then f32 dirs[num_dirs][3]
SPLAT_DTYPE = np.dtype([("pos", "<i2", 3), ("cov", "<i2", 6),
                        ("rgb565", "<u2"), ("opacity", "u1"), ("pad", "u1", 3)])
assert struct.calcsize(HEADER_FMT) == 40 and SPLAT_DTYPE.itemsize == 24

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
    data = Path(path).read_bytes()
    magic, ver, count, nd, _, *rest = struct.unpack_from(HEADER_FMT, data, 0)
    if magic != MAGIC or ver != VERSION:
        raise ValueError(f"{path}: bad magic/version {magic!r} {ver}")
    bmin, bmax, cov_scale = np.array(rest[0:3]), np.array(rest[3:6]), rest[6]
    off = 40
    dirs = np.frombuffer(data, "<f4", nd * 3, off).reshape(nd, 3).astype(np.float64)
    off += nd * 12
    sp = np.frombuffer(data, SPLAT_DTYPE, count, off)
    off += count * SPLAT_DTYPE.itemsize
    order = np.frombuffer(data, "<u2", nd * count, off).reshape(nd, count)
    off += nd * count * 2
    if off != len(data):
        raise ValueError(f"{path}: size mismatch ({off} expected, {len(data)} found)")
    center, half = (bmin + bmax) / 2, (bmax - bmin) / 2
    return {
        "count": count, "num_dirs": nd, "bbox_min": bmin, "bbox_max": bmax,
        "cov_scale": cov_scale, "dirs": dirs, "order": order.astype(np.int64),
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


def orbit_camera(bmin, bmax, yaw_deg, pitch_deg, distance, fov_y_deg):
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
    f = 0.5 * H / math.tan(math.radians(fov_y_deg) / 2)
    D = distance * radius
    return Wm, campos, fwd, f, f, D - radius, D + radius


def camera_for(pose, cams, bmin, bmax):
    return orbit_camera(bmin, bmax, pose["yaw"], pose["pitch"], pose["distance"],
                        cams.get("fov_y", 60.0))


# ----------------------------------------------------------- rasteriser ----

NEAR = 0.2
DILATE = 0.3
ALPHA_MAX = 0.99
ALPHA_MIN = 1.0 / 255.0
T_MIN = 0.02


def nearest_dir(dirs, fwd):
    return int(np.argmax(dirs @ fwd))


def render(pos, cov, color, opacity, order, cam):
    """Ideal float rasteriser, used for the ORIGINAL reference renders.
    Splats are drawn in the given front-to-back order. Returns float RGB (H,W,3)
    in [0,1] on a black background. The device path is project_device() plus
    raster_device() below, which quantise this algorithm:
      t = W (p - campos); skip if t.z <= NEAR
      J = [[fx/z, 0, -fx x/z^2], [0, fy/z, -fy y/z^2]]
      S2 = J W Sigma W^T J^T + DILATE * I; conic = inverse(S2), skip if det <= 0
      radius = ceil(3 sqrt(lambda_max)); skip if the bbox is off-screen
      pixel (px,py) samples at (px+0.5, py+0.5); centre u = fx x/z + W/2
      alpha = min(ALPHA_MAX, opacity exp(-0.5 d^T conic d)); skip if < ALPHA_MIN
      C += T alpha c; T *= 1 - alpha; a pixel stops taking splats once T < T_MIN
    """
    Wm, campos, _, fx, fy = cam[:5]
    img = np.zeros((H, W, 3))
    T = np.ones((H, W))
    t = (pos - campos) @ Wm.T
    covc = Wm @ cov @ Wm.T                     # (N,3,3) camera-space covariance
    for i in order:
        x, y, z = t[i]
        if z <= NEAR:
            continue
        J = np.array([[fx / z, 0, -fx * x / (z * z)], [0, fy / z, -fy * y / (z * z)]])
        s2 = J @ covc[i] @ J.T
        a, b, c = s2[0, 0] + DILATE, s2[0, 1], s2[1, 1] + DILATE
        det = a * c - b * b
        if det <= 0:
            continue
        ca, cb, cc = c / det, -b / det, a / det
        mid = 0.5 * (a + c)
        lam = mid + math.sqrt(max(0.1, mid * mid - det))
        r = math.ceil(3 * math.sqrt(lam))
        u, v = fx * x / z + W / 2, fy * y / z + H / 2
        x0, x1 = max(0, int(math.floor(u - r))), min(W, int(math.ceil(u + r)) + 1)
        y0, y1 = max(0, int(math.floor(v - r))), min(H, int(math.ceil(v + r)) + 1)
        if x0 >= x1 or y0 >= y1:
            continue
        dx = (np.arange(x0, x1) + 0.5 - u)[None, :]
        dy = (np.arange(y0, y1) + 0.5 - v)[:, None]
        d = ca * dx * dx + 2 * cb * dx * dy + cc * dy * dy
        alpha = np.minimum(ALPHA_MAX, opacity[i] * np.exp(-0.5 * d))
        Tw = T[y0:y1, x0:x1]
        live = (alpha >= ALPHA_MIN) & (Tw >= T_MIN)
        wgt = np.where(live, alpha * Tw, 0.0)
        img[y0:y1, x0:x1] += wgt[..., None] * color[i]
        T[y0:y1, x0:x1] = np.where(live, Tw * (1 - alpha), Tw)
    return np.clip(img, 0, 1)


def to_device_rgb8(img):
    """Float image to 8-bit, through RGB565 as the device shows it."""
    flat = rgb565_encode(img.reshape(-1, 3))
    return rgb565_decode(flat).reshape(img.shape)


def to_rgb8(img):
    return np.round(np.clip(img, 0, 1) * 255).astype(np.uint8)


# ------------------------------------------------- device path (stage 3) ----
#
# Bit-level specification of src/render.c. The C renderer must make the same
# decisions, with float32 where C uses float. Steps:
#
# 1. Camera: orbit_camera(). Sort direction k = argmax(dirs . forward).
# 2. Project, walking order[k] (dequantised position and covariance):
#      t = W (p - campos); cull if t.z <= NEAR
#      S2 = J W Sigma W^T J^T; a,c += DILATE; det = a c - b^2; cull if det <= 0
#      conic = (c, -b, a) / det, each stored as bfloat16 (round to nearest even)
#      lam = mid + sqrt(max(0.1, mid^2 - det)); r = min(ceil(3 sqrt(lam)), R_MAX)
#      u = fx x/z + W/2, v = fy y/z + H/2; cull if u+r < -1, u-r > W+1 (same for v)
#      x16 = floor(u*16 + 0.5), y16 likewise (12.4 fixed point)
#      bbox from uq = x16/16: x0 = max(0, floor(uq - r)), x1 = min(W, ceil(uq + r) + 1)
#      cull if the bbox is empty, or if (opacity_u8 * LUT[0] + 127) / 255 == 0
#      key = clamp(floor((z - zmin) * 65535 / (zmax - zmin) + 0.5), 0, 65535)
#      with zmin, zmax = D -/+ R (D = camera distance, R = bbox half-diagonal)
#    Visible splats go into the table in walk order. After TABLE_MAX entries
#    the rest are dropped and counted.
# 3. Stable insertion sort of the table by key. Moves = element shifts.
# 4. Raster, all integer except d (float32):
#      dx = px + 0.5 - uq, dy = py + 0.5 - vq
#      d = ca*dx*dx + 2*cb*dx*dy + cc*dy*dy (evaluated left to right)
#      skip unless 0 <= ... : i = int(max(d, 0) * LUT_SCALE); skip if i >= LUT_SIZE
#      a8 = min((opacity_u8 * LUT[i] + 127) / 255, A_MAX); skip if a8 == 0
#      skip if t8 <= T_STOP (T < 0.02); t8 starts at 255
#      w = a8 * t8; t8' = (t8 * (255 - a8) + 127) / 255
#    The strip holds the running AVERAGE colour of what has been blended so far
#    (adding each contribution straight into RGB565 loses ~10 dB to rounding):
#      den = 255 * max(255 - t8', 1)
#      per channel: num = (c - cbar) * w; cbar += sign(num) * ((|num| + den/2) / den),
#      clamped to the channel range
#    After the last splat, per pixel: ch = (cbar * (255 - t8) + 127) / 255.

TABLE_MAX = 5000
R_MAX = 255
D_MAX = 9.0
LUT_SIZE = 256
LUT_SCALE = np.float32(LUT_SIZE / D_MAX)
A_MAX = 252          # 0.99 * 255
T_STOP = 5           # t8 <= 5 means T < 0.02
EXP_LUT = np.array([round(255 * math.exp(-0.5 * (i + 0.5) * D_MAX / LUT_SIZE))
                    for i in range(LUT_SIZE)], dtype=np.int64)


def bf16_encode(x):
    b = np.asarray(x, dtype=np.float32).view(np.uint32).astype(np.uint64)
    return ((b + 0x7FFF + ((b >> 16) & 1)) >> 16).astype(np.uint16)


def bf16_decode(h):
    return (np.asarray(h, dtype=np.uint32) << 16).view(np.float32)


def project_device(scene, cam, order):
    """Steps 2 and 3. Returns (table dict of arrays in sorted order, stats)."""
    Wm, campos, _, fx, fy, zmin, zmax = cam
    pos, cov = scene["pos"][order], scene["cov"][order]
    t = (pos - campos) @ Wm.T
    x, y, z = t[:, 0], t[:, 1], t[:, 2]
    ok = z > NEAR
    z = np.where(ok, z, 1.0)
    covc = Wm @ cov @ Wm.T
    J = np.zeros((len(order), 2, 3))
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
    r = np.minimum(np.ceil(3 * np.sqrt(lam)), R_MAX)
    u, v = fx * x / z + W / 2, fy * y / z + H / 2
    ok &= (u + r >= -1) & (u - r <= W + 1) & (v + r >= -1) & (v - r <= H + 1)
    u, v = np.where(ok, u, 0), np.where(ok, v, 0)
    x16, y16 = np.floor(u * 16 + 0.5), np.floor(v * 16 + 0.5)
    uq, vq = x16 / 16, y16 / 16
    ok &= (np.minimum(W, np.ceil(uq + r) + 1) > np.maximum(0, np.floor(uq - r)))
    ok &= (np.minimum(H, np.ceil(vq + r) + 1) > np.maximum(0, np.floor(vq - r)))
    op = scene["opacity_u8"][order]
    ok &= (op * EXP_LUT[0] + 127) // 255 > 0
    key = np.clip(np.floor((t[:, 2] - zmin) * 65535 / (zmax - zmin) + 0.5), 0, 65535)

    vis = np.nonzero(ok)[0]
    dropped = max(0, len(vis) - TABLE_MAX)
    vis = vis[:TABLE_MAX]
    table = {"x16": x16[vis].astype(np.int64), "y16": y16[vis].astype(np.int64),
             "r": r[vis].astype(np.int64), "conic": conic[vis], "key": key[vis].astype(np.int64),
             "rgb565": scene["rgb565"][order][vis], "op": op[vis]}

    # Stable insertion sort by key, counting element shifts (as the C does).
    keys = table["key"].tolist()
    idx = list(range(len(keys)))
    moves = 0
    for i in range(1, len(keys)):
        k, j0 = keys[i], idx[i]
        j = i
        while j > 0 and keys[j - 1] > k:
            keys[j] = keys[j - 1]
            idx[j] = idx[j - 1]
            j -= 1
        moves += i - j
        keys[j], idx[j] = k, j0
    table = {name: arr[idx] for name, arr in table.items()}
    return table, {"visible": len(vis), "dropped": dropped, "moves": moves}


def raster_device(table):
    """Step 4. Returns the RGB565 frame (H,W) as uint16."""
    C = np.zeros((H, W, 3), np.int64)          # running-average colour, RGB565 channels
    T8 = np.full((H, W), 255, np.int64)
    conic = bf16_decode(table["conic"])
    half, two = np.float32(0.5), np.float32(2)
    for n in range(len(table["key"])):
        uq, vq = np.float32(table["x16"][n] / 16), np.float32(table["y16"][n] / 16)
        r = int(table["r"][n])
        x0, x1 = max(0, math.floor(uq - r)), min(W, math.ceil(uq + r) + 1)
        y0, y1 = max(0, math.floor(vq - r)), min(H, math.ceil(vq + r) + 1)
        dx = (np.arange(x0, x1).astype(np.float32) + half - uq)[None, :]
        dy = (np.arange(y0, y1).astype(np.float32) + half - vq)[:, None]
        ca, cb, cc = conic[n]
        d = ca * dx * dx + two * cb * dx * dy + cc * dy * dy
        i = (np.maximum(d, np.float32(0)) * LUT_SCALE).astype(np.int64)
        inside = i < LUT_SIZE
        a8 = np.minimum((table["op"][n] * EXP_LUT[np.minimum(i, LUT_SIZE - 1)] + 127) // 255, A_MAX)
        t8 = T8[y0:y1, x0:x1]
        live = inside & (a8 > 0) & (t8 > T_STOP)
        w = np.where(live, a8 * t8, 0)
        tn = np.where(live, (t8 * (255 - a8) + 127) // 255, t8)
        den = 255 * np.maximum(255 - tn, 1)
        p = int(table["rgb565"][n])
        Cw = C[y0:y1, x0:x1]
        for ch, val, mx in ((0, p >> 11, 31), (1, (p >> 5) & 63, 63), (2, p & 31, 31)):
            num = (val - Cw[..., ch]) * w
            step = (np.abs(num) + den // 2) // den       # round half away from zero
            Cw[..., ch] = np.clip(Cw[..., ch] + np.sign(num) * step, 0, mx)
        T8[y0:y1, x0:x1] = tn
    o = 255 - T8
    C = (C * o[..., None] + 127) // 255             # finalise: scale by coverage
    return ((C[..., 0] << 11) | (C[..., 1] << 5) | C[..., 2]).astype(np.uint16)


def render_quantised(scene, pose, cams, stats=None):
    """Device path: quantised data, nearest stored order refined per view,
    integer blending into RGB565. Returns (rgb8 image, direction index)."""
    cam = camera_for(pose, cams, scene["bbox_min"], scene["bbox_max"])
    k = nearest_dir(scene["dirs"], cam[2])
    table, st = project_device(scene, cam, scene["order"][k])
    if stats is not None:
        stats.update(st, dir=k)
    return rgb565_decode(raster_device(table)), k


def render_original(act, pose, cams, bmin, bmax):
    """Reference path: float parameters, exact per-view depth sort, 8-bit output.
    Uses the same bbox as the quantised file so the camera matches."""
    cam = camera_for(pose, cams, bmin, bmax)
    Wm, campos = cam[0], cam[1]
    depth = (act["pos"] - campos) @ Wm[2]
    order = np.argsort(depth, kind="stable")
    cov = covariance(act["scale"], act["quat"])
    return to_rgb8(render(act["pos"], cov, act["color"], act["opacity"], order, cam))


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
