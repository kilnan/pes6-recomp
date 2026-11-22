#!/usr/bin/env python3
"""Join: main-ELF overlay table @0x3A88A0 (38 x {file_id, slot}), slot base table @0x3E7300 (14 slots),
MWo3 headers from OVER.AFS, and constant-argument call sites of the overlay manager
(0x1FC840 = async load request -> 0x1FCBE0, 0x1FC830 = install from memory -> 0x1FCB10, 0x1FC800 = query).
usage: module_table.py <main_seg.bin> <OVER.AFS> <main.dis>  -> markdown on stdout"""
import sys, struct, re, os, collections
sys.path.insert(0, os.path.dirname(__file__))
from afs import AFS
seg = open(sys.argv[1], "rb").read()
a = AFS(sys.argv[2])
rd = lambda addr, n: struct.unpack_from("<%dI" % n, seg, addr - 0x100000)
slots = rd(0x3e7300, 14)
tab = [rd(0x3a88a0 + 8 * i, 2) for i in range(38)]
hdr = {}
for i in range(a.n):
    b = a.read(i, 0x40)
    _, oid, addr, tsz, dsz, bsz = struct.unpack_from("<4sIIIII", b, 0)
    hdr[i] = (b[0x20:0x40].split(b"\0")[0].decode(), oid, addr, tsz, dsz, bsz, a.ent[i][1])
pat = re.compile(r"\s*([0-9a-f]+):\t([0-9a-f]{8}) \t(\S+)\t?(.*)")
P = [pat.match(l) for l in open(sys.argv[3], errors="replace")]
sites = collections.defaultdict(lambda: collections.defaultdict(list))
for i, m in enumerate(P):
    if m and m.group(3) == "jal" and m.group(4) in ("0x1fc840", "0x1fc830"):
        for k in (i + 1, i - 1, i - 2, i - 3, i - 4, i - 5):
            q = P[k]
            if q and q.group(3) in ("li", "move") and q.group(4).startswith("a0,"):
                v = q.group(4)[3:]
                if v == "zero": v = "0"
                if v.lstrip("-").isdigit():
                    sites[int(v)][m.group(4)].append(m.group(1))
                break
print("| idx | module | MW id | AFS# (OVER.AFS) | slot | load addr | file bytes | text | data | bss | kind | load-request call sites in main ELF |")
print("|---|---|---|---|---|---|---|---|---|---|---|---|")
for n, (fid, slot) in enumerate(tab):
    if n == 0:
        print("| 0 | (resident ELF SLES_542.03) | - | - | 0 | 0x00100000 | 0x2e9780 | ~0x2728d8 | rest | to 0x61f800 | code | boot |"); continue
    if fid >> 16 != 4:
        nm = "gameanime2_dummy.ovl (no file id; pure BSS reservation 0x1e2800)" if n == 6 else "?"
        print("| %d | %s | 2 | (10, never read) | %d | 0x%08x | - | - | - | - | bss | - |" % (n, nm, slot, slots[slot])); continue
    idx = fid & 0xffff
    name, oid, addr, tsz, dsz, bsz, fsz = hdr[idx]
    assert addr == slots[slot], (name, hex(addr), slot)
    kind = "code" if tsz > 0xc0 else ("data" if dsz else "bss/heap")
    cs = "; ".join("%s: %s" % ("load" if f == "0x1fc840" else "install", ",".join(v)) for f, v in sites.get(n, {}).items()) or "(only non-constant / via overlay code)"
    print("| %d | %s | %d | %d | %d | 0x%08x | 0x%x | 0x%x | 0x%x | 0x%x | %s | %s |" % (n, name, oid, idx, slot, addr, fsz, tsz, dsz, bsz, kind, cs))
