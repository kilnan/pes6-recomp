#!/usr/bin/env python3
"""Print a few game-state words from a guest RAM dump (PS2X_HEADLESS_RAMDUMP): scene stack, memory regions with the
module loaded in each, boot sub-state, and the sound-upload state machines. usage: pes6_state.py <ram.bin>"""
import struct, sys
r = open(sys.argv[1], 'rb').read()
w = lambda a: struct.unpack_from('<I', r, a)[0]
print('scene stack (id, frames):', [(w(0x510fd0 + 8 * i), w(0x510fd4 + 8 * i)) for i in range(3)])
n, t = w(0x533030), w(0x533034)
for i in range(min(n, 16)):
    b = t + 16 * i
    if w(b + 8) != 0xffffffff:
        print('region %2d base=0x%x size=0x%x module=%d state=%d' % (i, w(b), w(b + 4), w(b + 8), w(b + 12)))
print('boot wait state 0x58d894=%d  sound upload state 0x58c5e8=%d busy 0x58c5fc=%d' % (w(0x58d894), w(0x58c5e8), w(0x58c5fc)))
print('loader channels 1..4 busy:', [w(0x519e20 + 8 * c) != 0 for c in range(1, 5)])
