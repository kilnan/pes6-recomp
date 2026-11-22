#!/usr/bin/env python3
"""Heuristic function map (name,start,end,size CSV, the format PS2Recomp's `ghidra_output` reads) for the main ELF.
Starts = jal targets inside text + first non-zero word after each `jr ra`+delay slot. A Ghidra export or the
pes6decomp inventories are better; this is only good enough for a smoke test."""
import struct, sys
elf, out = sys.argv[1], sys.argv[2]
BASE, OFF, SZ = 0x100000, 0x800, 0x2e9780
d = open(elf, "rb").read()[OFF:OFF + SZ]
w = struct.unpack("<%dI" % (len(d) // 4), d[:len(d) & ~3])
hi = max(i for i, x in enumerate(w) if x == 0x03e00008) + 2
starts = {2}  # entry 0x100008
for i in range(hi):
    x = w[i]
    if x == 0x03e00008:
        j = i + 2
        while j < hi and w[j] == 0: j += 1
        if j < hi: starts.add(j)
    elif x >> 26 == 3:
        t = ((x & 0x3ffffff) << 2) - BASE
        if 0 <= t < hi * 4: starts.add(t // 4)
s = sorted(starts)
with open(out, "w") as o:
    o.write("name,start,end,size\n")
    for a, b in zip(s, s[1:] + [hi]):
        e = b
        while e > a and w[e - 1] == 0: e -= 1
        o.write("func_%08x,0x%08x,0x%08x,%d\n" % (BASE + 4 * a, BASE + 4 * a, BASE + 4 * e, 4 * (e - a)))
print(len(s), "functions")
