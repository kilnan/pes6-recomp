#!/usr/bin/env python3
"""Repairs the PES6 options save before launch (called by recomp/play.sh; see docs/TODO.md, 25 November).

After a match the game re-saves the options file and one obfuscated byte (offset 0x1712, key byte 0xb3 there) goes
from 0 to 1 (0xb3 -> 0xb2). On the next boot the game then looks for F_SOUND.AFS, which the European disc does not
have, and stops on a black screen after the memory card. This puts the byte back to 0 and corrects the checksum (sum of
32-bit little-endian words, stored at 0x1410). A copy of the file before the repair goes next to it (.before-fix).
Does nothing when the file is missing or already fine.
"""
import shutil, struct, sys

path = sys.argv[1]
try:
    b = bytearray(open(path, 'rb').read())
except OSError:
    sys.exit(0)
if len(b) < 0x1714 or b[0x1713] != 0x7a or b[0x1712] != 0xb2:
    sys.exit(0)
shutil.copy2(path, path + '.before-fix')
b[0x1712] = 0xb3
c = struct.unpack_from('<I', b, 0x1410)[0]
struct.pack_into('<I', b, 0x1410, (c + 0x10000) & 0xffffffff)
open(path, 'wb').write(b)
print(f'[play.sh] options save repaired (commentary language byte 0x1712, checksum {c:#010x} -> {(c + 0x10000) & 0xffffffff:#010x})')
