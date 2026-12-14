#!/usr/bin/env python3
"""Generate assets/icon.png (55x56, the NumWorks app icon size).

Uses only the standard library: three soft gaussian blobs on a dark background.
Usage: python3 tools/make_icon.py [out.png]
"""
import math
import struct
import sys
import zlib

W, H = 55, 56
BLOBS = [  # (cx, cy, sigma_x, sigma_y, (r, g, b))
    (20, 22, 9, 6, (255, 120, 60)),
    (35, 30, 7, 10, (80, 200, 255)),
    (24, 38, 8, 5, (180, 255, 120)),
]


def pixel(x, y):
    r, g, b = 24.0, 24.0, 40.0
    for cx, cy, sx, sy, (cr, cg, cb) in BLOBS:
        a = 0.95 * math.exp(-0.5 * (((x - cx) / sx) ** 2 + ((y - cy) / sy) ** 2))
        r, g, b = r + a * (cr - r), g + a * (cg - g), b + a * (cb - b)
    return bytes(int(round(c)) for c in (r, g, b))


def chunk(tag, data):
    body = tag + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "assets/icon.png"
    raw = b"".join(b"\x00" + b"".join(pixel(x, y) for x in range(W)) for y in range(H))
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(raw, 9))
           + chunk(b"IEND", b""))
    with open(out, "wb") as f:
        f.write(png)
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
