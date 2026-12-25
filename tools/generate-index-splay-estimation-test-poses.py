#!/usr/bin/env python3
"""Synthetic 31-bone rig for native solver integration tests, not Valve artwork."""
import argparse
import json
import math
import struct
from pathlib import Path


def glb(path, count, kind):
    nodes = [{"name": "SyntheticScene"}] + [{"name": "REF:Root" if i == 0 else f"synthetic-{i}"} for i in range(31)]
    for i in range(31):
        n = nodes[i+1]
        n["rotation"] = [0,0,0,1]
        t = [0,0,0]
        if i == 2:
            t = [-0.035,0.015,0]
        elif 3 <= i <= 5:
            t = [-0.012,0.018,0]
        elif 6 <= i <= 25:
            f, j = divmod(i-6,5)
            t = [(-0.027+0.018*f),0.025,0] if j == 0 else [0,0.02 if j <= 2 else 0.013,0]
        n["translation"] = t
    binary = bytearray()
    accessors, views = [], []
    def add(data, typ, width):
        o = len(binary)
        binary.extend(struct.pack(f"<{len(data)}f", *data))
        views.append({"buffer":0, "byteOffset":o,"byteLength":len(data)*4})
        accessors.append({"bufferView":len(views)-1,"componentType":5126,"count":len(data)//width,"type":typ})
        return len(accessors)-1
    time = add([i/100 for i in range(count)], "SCALAR", 1)
    samplers, channels = [], []
    for bone in range(2,26):
        rotations = []
        for f in range(count):
            if kind == "glove":
                c = 0 if f == 0 else 0.55 if f == 1 else 0.85 if f == 30 or f == 35 else 0.4
            elif kind == "close":
                c = f/(count-1)
            else:
                c = 0 if f == 0 else 0.1
            q = c*(0.6 if bone == 4 else 0.85)*0.5
            rotations.extend([math.sin(q),0,0,math.cos(q)])
        o = add(rotations,"VEC4",4)
        channels.append({"sampler":len(samplers),"target":{"node":bone+1,"path":"rotation"}})
        samplers.append({"input":time,"output":o})
    meta = {"asset":{"version":"2.0"},"nodes":nodes,"buffers":[{"byteLength":len(binary)}],
            "bufferViews":views,"accessors":accessors,"animations":[{"samplers":samplers,"channels":channels}]}
    j = json.dumps(meta,separators=(",",":")).encode()
    j += b" "*(-len(j)%4)
    chunk = struct.pack("<II",len(j),0x4e4f534a)+j+struct.pack("<II",len(binary),0x004e4942)+binary
    path.write_bytes(struct.pack("<III",0x46546c67,2,len(chunk)+12)+chunk)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("output",type=Path)
    a = p.parse_args()
    a.output.mkdir(parents=True,exist_ok=True)
    for name,count,kind in [("vr_glove_right_poses.glb",38,"glove"),("hand_right_poses.glb",15,"rest"),
                            ("hand_right_closeanim.glb",16,"close"),("indexcontroller_anim_closesqueeze.glb",16,"close")]:
        glb(a.output/name,count,kind)
