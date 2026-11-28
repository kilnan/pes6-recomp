#!/usr/bin/env python3
"""Emulated vs native frames (docs/NATIVE_PORT.md, metric 2): two folders of gs_replay --frames PNGs from two
deterministic runs (same pad script, same start), one with PES6_NATIVE unset and one with PES6_NATIVE=<object>.

usage: native_frame_cmp.py <emulated dir> <native dir> [--prefix frame_|hframe_] [--box N]

Per frame: pixels that differ, their bounding box, the largest channel difference, and whether all differing pixels
fit in a box of N x N pixels (default 48 at x1; the ball is ~5-20 px wide on the wide camera). Summary: identical
frames, frames whose differences stay inside one small box (= only the object), frames with differences elsewhere.
"""
import sys, os, argparse
import numpy as np
from PIL import Image

ap = argparse.ArgumentParser()
ap.add_argument('emu')
ap.add_argument('nat')
ap.add_argument('--prefix', default='frame_')
ap.add_argument('--box', type=int, default=48)
ap.add_argument('--show', type=int, default=8)
a = ap.parse_args()

rows = []
for name in sorted(os.listdir(a.emu)):
    if not (name.startswith(a.prefix) and name.endswith('.png')) or not os.path.exists(os.path.join(a.nat, name)):
        continue
    x = np.asarray(Image.open(os.path.join(a.emu, name)).convert('RGB'), dtype=np.int16)
    y = np.asarray(Image.open(os.path.join(a.nat, name)).convert('RGB'), dtype=np.int16)
    if x.shape != y.shape:
        rows.append((name, -1, None, 255))
        continue
    d = np.abs(x - y).max(axis=2)
    ys, xs = np.nonzero(d)
    if len(xs) == 0:
        rows.append((name, 0, None, 0))
        continue
    box = (int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max()))
    rows.append((name, len(xs), box, int(d.max())))
if not rows:
    sys.exit('no common frames')
ident = [r for r in rows if r[1] == 0]
local = [r for r in rows if r[1] > 0 and r[2] and r[2][2] - r[2][0] < a.box and r[2][3] - r[2][1] < a.box]
spread = [r for r in rows if r[1] != 0 and r not in local]
print(f'frames {len(rows)}: identical {len(ident)}, differences only inside one {a.box}x{a.box} box {len(local)}, '
      f'differences elsewhere {len(spread)}')
if local:
    px = [r[1] for r in local]
    print(f'  local: differing pixels per frame median {int(np.median(px))}, max {max(px)}; largest channel difference '
          f'median {int(np.median([r[3] for r in local]))}, max {max(r[3] for r in local)}')
for r in (spread + local)[:a.show]:
    print(f'  {r[0]}: {r[1]} px, box {r[2]}, max diff {r[3]}')
