#!/usr/bin/env python3
"""Extract Index 0x0700 proximity records from a .lhraw (wired or Doorman).
Export regular finger inputs, not raw electrodes or device identifiers.
Watchman wireless packets need the native decoder.
"""
import argparse
import csv
import gzip
import struct
from pathlib import Path
from collections import Counter

MAGIC = b"LHRAW001"
FIELDS = ["seconds", "endpoint", "transport", "index", "middle", "ring", "pinky",
          "trigger", "trigger_touch", "a_touch", "b_touch", "stick_touch", "grip_force"]


def exact(f, n):
    b = f.read(n)
    if len(b) != n:
        raise ValueError("truncated capture")
    return b


def skip_string(f):
    n, = struct.unpack("<I", exact(f, 4))
    if n > 64*1024*1024:
        raise ValueError("invalid string size")
    exact(f, n)


def rows(path):
    with path.open("rb") as probe:
        compressed = probe.read(2) == b"\x1f\x8b"
    with (gzip.open(path, "rb") if compressed else path.open("rb")) as f:
        if exact(f, 8) != MAGIC:
            raise ValueError("not LHRAW001")
        eps, start = {}, None
        while tag := f.read(1):
            if tag == b"L":
                if tag + exact(f, 7) != MAGIC:
                    raise ValueError("invalid segment magic")
                eps.clear()
            elif tag == b"\x01":
                ep, vid, pid, iface, kind = struct.unpack("<HHHBB", exact(f, 8))
                skip_string(f)
                exact(f, 2)
                skip_string(f)
                eps[ep] = (vid, kind)
            elif tag == b"\x02":
                t, ep, last, n = struct.unpack("<dHBH", exact(f, 13))
                data = exact(f, n)
                if start is None:
                    start = t
                vid, kind = eps.get(ep, (0, -1))
                if kind != 3 or len(data) < 28 or data[:3] != b"\x01\x00\x07" or data[20] != 0xA1:
                    continue
                flags = data[21]
                yield [round(t-start, 6), ep, "doorman" if vid == 0x6767 else "wired_or_other",
                       data[25], data[22], data[23], data[24], data[12],
                       int(bool(flags & 1)), int(bool(flags & 0x10)),
                       int(bool(flags & 0x20)), int(bool(flags & 0x40)), data[26]]
            else:
                raise ValueError("unrecognized LHRAW record tag")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("capture", type=Path)
    p.add_argument("csv", type=Path, help="new output CSV; existing files are not overwritten")
    a = p.parse_args()
    counts = Counter()
    try:
        # Validate before creating output; iterate twice to avoid saving a truncated CSV.
        for r in rows(a.capture):
            counts[r[1], r[2]] += 1
        if not counts:
            p.exit(2, "No Index 0x0700 records found. Watchman-only capture is not decoded by this script.\n")
        with a.csv.open("x", newline="") as out:
            w = csv.writer(out)
            w.writerow(FIELDS)
            w.writerows(rows(a.capture))
    except (OSError, ValueError) as e:
        p.exit(1, f"{e}\n")
    for (ep, transport), n in sorted(counts.items()):
        print(f"endpoint {ep} ({transport}): {n} proximity reports")
    print("All sensor columns are 0..255; flags are 0/1. This is not a measurement of splay.")


if __name__ == "__main__":
    main()
