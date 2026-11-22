#!/usr/bin/env python3
"""Make the copy of SLES_542.03 that the runtime loads: only the first program header is kept.
The other 39 are zero-filesize overlay reservations; one of them (filelist.ovl at 0x03000000, a
development leftover) lies outside the 32 MB of RAM and makes the stock loader reject the file.
usage: mk_boot_elf.py <SLES_542.03> <out.elf>"""
import struct, sys
b = bytearray(open(sys.argv[1], "rb").read())
assert b[:4] == b"\x7fELF" and struct.unpack_from("<H", b, 44)[0] == 40
struct.pack_into("<H", b, 44, 1)
open(sys.argv[2], "wb").write(b)
