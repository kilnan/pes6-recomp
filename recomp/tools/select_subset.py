#!/usr/bin/env python3
"""Choose which functions of an image to compile: direct-call (jal/j) closure from seed addresses.
usage: select_subset.py <project_root> <image> <out.txt> [--seeds FILE] [--depth N] [seed_hex ...]
The resident image's entry point 0x100008 and the overlay manager are always seeds for `main`."""
import sys, os, json, struct, bisect, argparse
ap = argparse.ArgumentParser()
ap.add_argument("root"); ap.add_argument("image"); ap.add_argument("out")
ap.add_argument("--seeds"); ap.add_argument("--depth", type=int, default=None); ap.add_argument("extra", nargs="*")
a = ap.parse_args()
root = os.path.abspath(a.root)
im = [x for x in json.load(open(os.path.join(root, "work/funcmaps/images.json")))["images"] if x["name"] == a.image][0]
if a.image == "main":
    b = open(os.path.join(root, "elf/SLES_542.03"), "rb").read()[0x800:0x800 + 0x2e9780]
else:
    b = open(os.path.join(root, "work/overlays", "%02d_%s.ovl" % (im["mw_id"], a.image)), "rb").read()
w = struct.unpack("<%dI" % (len(b) // 4), b[:len(b) & ~3])
fs = []
for l in open(os.path.join(root, "work/funcmaps", a.image + ".csv")).read().split("\n")[1:]:
    if l:
        f = l.split(","); fs.append((int(f[1], 16), int(f[2], 16)))
starts = [s for s, _ in fs]
lo, hi = im["text"]
def owner(t):
    k = bisect.bisect_right(starts, t) - 1
    return starts[k] if k >= 0 else None
g = {}
for s, e in fs:
    t = set()
    for i in range((s - im["load"]) // 4, (e - im["load"]) // 4):
        x = w[i]
        op = x >> 26
        if op in (2, 3):
            tg = (x & 0x3ffffff) << 2
            if lo <= tg < hi:
                t.add(owner(tg))
        elif op in (1, 4, 5, 6, 7, 20, 21, 22, 23) or (op in (0x11, 0x12) and ((x >> 21) & 31) == 8):
            # conditional branch leaving the function (shared tails): the target's owner is needed too
            off = x & 0xffff
            tg = im["load"] + 4 * i + 4 + 4 * (off - 0x10000 if off & 0x8000 else off)
            if lo <= tg < hi and not (s <= tg < e):
                t.add(owner(tg))
    # fall-through into the next function (last instruction pair is not an unconditional transfer)
    k = (e - im["load"]) // 4
    if k >= 2 and not (w[k - 2] == 0x03e00008 or w[k - 2] >> 26 == 2 or (w[k - 2] & 0xfc1f07ff) == 0x00000008 or w[k - 2] >> 16 == 0x1000):
        nxt = owner(e) if e < hi else None
        nk = bisect.bisect_right(starts, s)
        if nk < len(starts):
            t.add(starts[nk])
    if True:
        pass
    g[s] = t
seeds = {int(x, 16) for x in a.extra}
if a.seeds and os.path.exists(a.seeds):
    for l in open(a.seeds):
        l = l.split("#")[0].strip()
        if not l:
            continue
        if "-" in l:  # address range: every function starting inside it
            x, y = (int(v, 16) for v in l.split("-"))
            seeds |= {s for s in starts if x <= s < y}
        else:
            seeds.add(int(l, 16))
if a.image == "main":
    seeds |= {0x100008, 0x1fcee0, 0x1fc850, 0x1fcb10, 0x1fcbe0, 0x1fcde0}
seen = {owner(s) for s in seeds if lo <= s < hi} - {None}
fr, d = list(seen), 0
while fr and (a.depth is None or d < a.depth):
    nx = []
    for s in fr:
        for t in g.get(s, ()):
            if t not in seen:
                seen.add(t); nx.append(t)
    fr = nx; d += 1
open(a.out, "w").write("".join("%x\n" % s for s in sorted(seen)))
print("%s: %d of %d functions selected (%d KB of %d KB)" % (a.image, len(seen), len(fs), sum(e - s for s, e in fs if s in seen) // 1024, sum(e - s for s, e in fs) // 1024))
