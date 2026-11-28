#!/usr/bin/env python3
# Compare two folders of gs_replay --frames PNGs (session 45, docs/GS_RECORD_REPLAY.md): per frame the share of pixels
# that differ, of pixels differing by more than 8 levels, and the PSNR; then a summary.
# usage: gs_frame_diff.py <reference dir> <test dir> [--worst <n>]
import sys, os, math
import numpy as np
from PIL import Image

ref, test = sys.argv[1], sys.argv[2]
worst = int(sys.argv[sys.argv.index('--worst') + 1]) if '--worst' in sys.argv else 5
rows = []
for name in sorted(os.listdir(ref)):
    if not name.endswith('.png') or not os.path.exists(os.path.join(test, name)):
        continue
    a = np.asarray(Image.open(os.path.join(ref, name)).convert('RGB'), dtype=np.int16)
    b = np.asarray(Image.open(os.path.join(test, name)).convert('RGB'), dtype=np.int16)
    if a.shape != b.shape:
        rows.append((name, 1.0, 1.0, 0.0))
        continue
    d = np.abs(a - b).max(axis=2)
    mse = float(((a - b).astype(np.float64) ** 2).mean())
    psnr = 99.0 if mse == 0 else 10 * math.log10(255 * 255 / mse)
    rows.append((name, float((d > 0).mean()), float((d > 8).mean()), psnr))
if not rows:
    sys.exit('no common frames')
exact = sum(1 for r in rows if r[1] == 0)
print(f'frames {len(rows)}  identical {exact}  mean differing px {100*np.mean([r[1] for r in rows]):.3f}%  '
      f'mean >8 levels {100*np.mean([r[2] for r in rows]):.3f}%  median PSNR {np.median([r[3] for r in rows]):.1f} dB  '
      f'min PSNR {min(r[3] for r in rows):.1f} dB')
for r in sorted(rows, key=lambda r: r[3])[:worst]:
    print(f'  {r[0]}: {100*r[1]:.3f}% px differ, {100*r[2]:.3f}% by >8, PSNR {r[3]:.1f} dB')
