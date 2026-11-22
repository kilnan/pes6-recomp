#!/usr/bin/env python3
"""Find VU microcode blobs: 64-bit (lower,upper) instruction pairs. Heuristic: runs where the upper word is
frequently the VU upper NOP (0x000002ff, optionally with E/I/M/D/T flag bits) and all uppers have reserved bit pattern ok.
usage: scan_vu.py base_addr file [file...]   (base may be 0)"""
import sys, struct

def vu_regions(b, align_try=(0, 4)):
    out = []
    for al in align_try:
        n = (len(b) - al) // 8
        if n <= 0: continue
        w = struct.unpack_from("<%dI" % (2 * n), b, al)
        up = w[1::2]
        isnop = [(u & 0x07ffffff) == 0x2ff and (u >> 27) in (0, 8, 16, 1, 2, 4, 24) for u in up]
        i = 0
        while i < n:
            if isnop[i]:
                # grow region: allow gaps up to 24 pairs between nop-uppers
                s = e = i; cnt = 1; j = i + 1
                while j < n and j - e <= 24:
                    if isnop[j]: e = j; cnt += 1
                    j += 1
                if cnt >= 6 and (e - s) >= 8:
                    ebits = sum(1 for k in range(s, e + 1) if (up[k] >> 30) & 1 and (up[k] >> 31) == 0)
                    out.append((al + 8 * s, (e - s + 1), cnt, ebits))
                i = e + 1
            else:
                i += 1
    return out

if __name__ == "__main__":
    base = int(sys.argv[1], 16)
    for p in sys.argv[2:]:
        b = open(p, "rb").read()
        r = vu_regions(b)
        tot = sum(x[1] for x in r)
        print("%s: %d regions, %d instr pairs, %d E-bit ends" % (p.split("/")[-1], len(r), tot, sum(x[3] for x in r)))
        for off, n, cnt, eb in r:
            print("   @0x%08x len=%5d pairs (%6d bytes) nop_uppers=%d E-bits=%d" % (base + off, n, n * 8, cnt, eb))
