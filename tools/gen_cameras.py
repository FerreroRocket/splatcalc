#!/usr/bin/env python3
"""Turn tests/cameras.json into a C header (a build step, standard library only).

Usage: python3 tools/gen_cameras.py tests/cameras.json build/gen/cameras.h
"""
import json
import sys
from pathlib import Path


def main():
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    cams = json.loads(src.read_text())
    poses = cams["poses"]
    rows = "\n".join(
        f'  {{"{p["name"]}", {float(p["yaw"])}f, {float(p["pitch"])}f, {float(p["distance"])}f}},'
        for p in poses)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(f"""/* Generated from {src} by tools/gen_cameras.py. Do not edit. */
#ifndef SPLATCALC_CAMERAS_H
#define SPLATCALC_CAMERAS_H

typedef struct {{
  const char *name;
  float yaw_deg, pitch_deg, distance;
}} camera_pose_t;

#define CAMERA_FOV_Y_DEG {float(cams.get("fov_y", 60.0))}f
#define CAMERA_POSE_COUNT {len(poses)}

static const camera_pose_t CAMERA_POSES[CAMERA_POSE_COUNT] = {{
{rows}
}};

#endif
""")
    print(f"wrote {dst}")


if __name__ == "__main__":
    main()
