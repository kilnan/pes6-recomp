#!/usr/bin/env python3
"""Extract MWo3 (Metrowerks CodeWarrior PS2 overlay) modules from OVER.AFS -> work/overlays/, write module table."""
import sys, struct, os
sys.path.insert(0, os.path.dirname(__file__))
from afs import AFS
src, out = sys.argv[1], sys.argv[2]
a = AFS(src)
os.makedirs(out, exist_ok=True)
rows = []
for i in range(a.n):
    b = a.read(i)
    magic, oid, addr, tsz, dsz, bsz, si, sie = struct.unpack_from("<4sIIIIIII", b, 0)
    assert magic == b"MWo3"
    name = b[0x20:0x40].split(b"\0")[0].decode()
    open(os.path.join(out, "%02d_%s" % (oid, name)), "wb").write(b)
    rows.append((oid, name, i, addr, len(b), tsz, dsz, bsz, addr + len(b) + bsz, si, sie))
rows.sort()
with open(os.path.join(out, "modules.tsv"), "w") as o:
    o.write("id\tname\tafs_idx\tload_addr\tfile_size\ttext\tdata\tbss\tend_addr\tstatic_init\tstatic_init_end\n")
    for r in rows:
        o.write("%d\t%s\t%d\t0x%08x\t0x%x\t0x%x\t0x%x\t0x%x\t0x%08x\t0x%08x\t0x%08x\n" % r)
        print("%2d %-26s afs#%2d load=0x%08x file=0x%06x text=0x%06x data=0x%06x bss=0x%06x end=0x%08x" % r[:9])
