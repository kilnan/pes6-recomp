#!/usr/bin/env python3
"""Konami PES/WE PS2 data wrapper: 32-byte header
   +0 u8 0, +1 u8 type, +2 u8 compressed(1=zlib), +3 u8 0, +4 u32 packed_size, +8 u32 unpacked_size (0 if raw),
   +12 u32 extra (seen 0x04061701 / 0x04041401 on texture-ish types), payload at +0x20.
   (inferred from the data; verified by inflating every such entry in 0_TEXT/E_TEXT)"""
import struct, zlib

def is_wrapped(b):
    return len(b) >= 0x20 and b[0] == 0 and b[3] == 0 and b[2] in (0, 1) and b[1] < 0x20 and \
        struct.unpack_from("<I", b, 4)[0] <= len(b) - 0x20 + 0x800 and b[16:32] == bytes(16)

def unpack(b):
    typ, comp = b[1], b[2]
    psz, usz = struct.unpack_from("<II", b, 4)
    pay = b[0x20:0x20 + psz]
    if comp:
        out = zlib.decompress(pay)
        assert len(out) == usz, (len(out), usz)
        return typ, out
    return typ, pay
