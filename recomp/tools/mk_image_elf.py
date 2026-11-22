#!/usr/bin/env python3
"""Wrap an MWo3 overlay as a minimal MIPS ELF so the stock PS2Recomp recompiler can read it.
The whole overlay file is one PT_LOAD at its load address; sections: .ovlhdr (header, 0x80),
.text [load+0x80, load+0x40+tsz) AX, .data (rest) WA, .shstrtab.
usage: mk_image_elf.py <overlay.ovl> <out.elf>"""
import struct, sys

def wrap(b):
    magic, oid, addr, tsz, dsz, bsz = struct.unpack_from("<4sIIIII", b, 0)
    assert magic == b"MWo3"
    shstr = b"\0.ovlhdr\0.text\0.data\0.shstrtab\0"
    off = 0x1000
    body = b + b"\0" * (-len(b) % 16)
    shoff = off + len(body) + len(shstr)
    shoff += -shoff % 4
    eh = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + bytes(9), 2, 8, 1, addr + 0x80, 52, shoff,
                     0x20924000, 52, 32, 1, 40, 5, 4)
    ph = struct.pack("<IIIIIIII", 1, off, addr, addr, len(b), len(b) + bsz, 7, 0x1000)
    def sh(name, typ, flags, a, o, size, align=16):
        return struct.pack("<IIIIIIIIII", shstr.index(name), typ, flags, a, o, size, 0, 0, align, 0)
    data_start = min(0x40 + tsz, len(b))  # the MWo3 text size counts from load + 0x40 (see tools/funcmaps.py)
    secs = (bytes(40) +
            sh(b".ovlhdr", 1, 2, addr, off, 0x80) +
            sh(b".text", 1, 6, addr + 0x80, off + 0x80, max(0, data_start - 0x80)) +
            sh(b".data", 1, 3, addr + data_start, off + data_start, len(b) - data_start) +
            sh(b".shstrtab", 3, 0, 0, off + len(body), len(shstr), 1))
    out = eh + ph
    out += bytes(off - len(out)) + body + shstr
    out += bytes(shoff - len(out)) + secs
    return out

if __name__ == "__main__":
    open(sys.argv[2], "wb").write(wrap(open(sys.argv[1], "rb").read()))
