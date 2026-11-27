#!/usr/bin/env python3
"""Inspect the cs-capture shared frame buffer; optionally save frame[latest] as PNG (needs ffmpeg)."""
import mmap, struct, subprocess, sys, time

path = sys.argv[1] if len(sys.argv) > 1 else "/dev/shm/clickshare-frame"
out = sys.argv[2] if len(sys.argv) > 2 else None
with open(path, "rb") as f:
    m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)

def header():
    magic, ver, w, h, stride, fmt, nbuf, latest, count, ts = struct.unpack_from("<8I2Q", m, 0)
    seqs = struct.unpack_from("<3Q", m, 48)
    return dict(magic=hex(magic), version=ver, width=w, height=h, stride=stride, format=fmt,
                nbuf=nbuf, latest=latest, frame_count=count, timestamp_ns=ts, buf_seq=seqs)

h1 = header(); time.sleep(1); h2 = header()
print(h2)
print(f"frames/s over 1s: {h2['frame_count'] - h1['frame_count']}")
if out:
    i, size = h2["latest"], h2["stride"] * h2["height"]
    data = m[4096 + i * size: 4096 + (i + 1) * size]
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgr0",
                    "-s", f"{h2['width']}x{h2['height']}", "-i", "-", "-frames:v", "1", out],
                   input=data, check=True)
    print("saved", out)
