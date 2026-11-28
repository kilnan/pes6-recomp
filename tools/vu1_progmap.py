#!/usr/bin/env python3
"""VU1 microcode map: rebuilds VU1 code memory from the MPG stream in the ELF and prints, per E-bit segment and per
MSCAL entry, a histogram of the operations that tell what the code computes (CLIP = clipping, DIV/MULq = perspective,
MULA/MADDA chains = matrix transforms / skinning, RSQRT = normalisation, ITOF/FTOI = format conversion, XGKICK = GS
output). Reads the game's ELF; prints only counts and addresses (no game bytes).

usage: vu1_progmap.py <SLES_542.03> [entry hex ...]
       VU1_SHOW=<addr hex>,<pairs> vu1_progmap.py <elf>     listing of mnemonics from addr

Defaults: blob at 0x3BF698 (15,816 bytes, uploaded at boot, PHASE2_STATUS.md session 5) and the MSCAL entries the
game uses in a match (PS2X_VU1_PROGSTATS, session 13): 0x10 0x60 0x70 0x90 0xd0 0xe0 0x130 0x140 0x150.
The reachability walk follows B/BAL/conditional branches (11-bit offsets wrap modulo the 16 KiB code memory) but not
JR/JALR, whose targets come from VU registers loaded from the batch header.
"""
import collections
import os
import struct
import sys

BLOB_VA, BLOB_SIZE = 0x3BF698, 15816


def load_code(elf_path):
    elf = open(elf_path, 'rb').read()
    phoff, = struct.unpack_from('<I', elf, 28)
    phentsize, phnum = struct.unpack_from('<HH', elf, 42)
    off = None
    for i in range(phnum):
        _, p_offset, p_vaddr, _, p_filesz = struct.unpack_from('<5I', elf, phoff + i * phentsize)
        if p_vaddr <= BLOB_VA < p_vaddr + p_filesz:
            off = p_offset + BLOB_VA - p_vaddr
    if off is None:
        sys.exit('microcode blob not in any segment')
    mem = bytearray(16384)
    p, end = off - 4, off + BLOB_SIZE  # the first VIFcode (MPG) sits just before the blob address
    while p < end:
        w, = struct.unpack_from('<I', elf, p)
        cmd = (w >> 24) & 0x7F
        if cmd == 0x4A:  # MPG: num pairs (0 = 256) at addr*8
            num = ((w >> 16) & 0xFF) or 256
            a = (w & 0xFFFF) * 8
            mem[a:a + num * 8] = elf[p + 4:p + 4 + num * 8]
            p += 4 + num * 8
        elif cmd == 0:  # NOP
            p += 4
        else:
            break
    return bytes(mem)


UP = {0x1C: 'MULq', 0x1D: 'MAXi', 0x1E: 'MULi', 0x1F: 'MINIi', 0x20: 'ADDq', 0x21: 'MADDq', 0x22: 'ADDi',
      0x23: 'MADDi', 0x24: 'SUBq', 0x25: 'MSUBq', 0x26: 'SUBi', 0x27: 'MSUBi', 0x28: 'ADD', 0x29: 'MADD', 0x2A: 'MUL',
      0x2B: 'MAX', 0x2C: 'SUB', 0x2D: 'MSUB', 0x2E: 'OPMSUB', 0x2F: 'MINI'}
for base, name in [(0, 'ADDbc'), (4, 'SUBbc'), (8, 'MADDbc'), (12, 'MSUBbc'), (16, 'MAXbc'), (20, 'MINIbc'), (24, 'MULbc')]:
    for j in range(4):
        UP[base + j] = name
US = {0x10: 'ITOF', 0x11: 'ITOF', 0x12: 'ITOF', 0x13: 'ITOF', 0x14: 'FTOI', 0x15: 'FTOI', 0x16: 'FTOI', 0x17: 'FTOI',
      0x1C: 'MULAq', 0x1D: 'ABS', 0x1E: 'MULAi', 0x1F: 'CLIP', 0x20: 'ADDAq', 0x21: 'MADDAq', 0x22: 'ADDAi',
      0x23: 'MADDAi', 0x24: 'SUBAq', 0x25: 'MSUBAq', 0x26: 'SUBAi', 0x27: 'MSUBAi', 0x28: 'ADDA', 0x29: 'MADDA',
      0x2A: 'MULA', 0x2C: 'SUBA', 0x2D: 'MSUBA', 0x2E: 'OPMULA', 0x2F: 'NOP'}
for base, name in [(0, 'ADDAbc'), (4, 'SUBAbc'), (8, 'MADDAbc'), (12, 'MSUBAbc'), (0x18, 'MULAbc')]:
    for j in range(4):
        US[base + j] = name
LO = {0x00: 'LQ', 0x01: 'SQ', 0x04: 'ILW', 0x05: 'ISW', 0x08: 'IADDIU', 0x09: 'ISUBIU', 0x10: 'FCEQ', 0x11: 'FCSET',
      0x12: 'FCAND', 0x13: 'FCOR', 0x14: 'FSEQ', 0x15: 'FSSET', 0x16: 'FSAND', 0x17: 'FSOR', 0x18: 'FMEQ',
      0x1A: 'FMAND', 0x1B: 'FMOR', 0x1C: 'FCGET', 0x20: 'B', 0x21: 'BAL', 0x24: 'JR', 0x25: 'JALR', 0x28: 'IBEQ',
      0x29: 'IBNE', 0x2C: 'IBLTZ', 0x2D: 'IBGTZ', 0x2E: 'IBLEZ', 0x2F: 'IBGEZ'}
T3 = {0: {0x0C: 'MOVE', 0x0D: 'LQI', 0x0E: 'DIV', 0x0F: 'MTIR', 0x10: 'RNEXT', 0x19: 'MFP', 0x1A: 'XTOP',
          0x1B: 'XGKICK', 0x1C: 'ESADD', 0x1D: 'EATANxy', 0x1E: 'ESQRT', 0x1F: 'ESIN'},
      1: {0x0C: 'MR32', 0x0D: 'SQI', 0x0E: 'SQRT', 0x0F: 'MFIR', 0x10: 'RGET', 0x1A: 'XITOP', 0x1C: 'ERSADD',
          0x1D: 'EATANxz', 0x1E: 'ERSQRT', 0x1F: 'EATAN'},
      2: {0x0D: 'LQD', 0x0E: 'RSQRT', 0x0F: 'ILWR', 0x10: 'RINIT', 0x1C: 'ELENG', 0x1D: 'ESUM', 0x1E: 'ERCPR',
          0x1F: 'EEXP'},
      3: {0x0B: 'NOP', 0x0D: 'SQD', 0x0E: 'WAITQ', 0x0F: 'ISWR', 0x10: 'RXOR', 0x1C: 'ERLENG', 0x1E: 'WAITP'}}
BRANCHES = {'B', 'BAL', 'IBEQ', 'IBNE', 'IBLTZ', 'IBGTZ', 'IBLEZ', 'IBGEZ'}
KEYS = ['MULq', 'MADDq', 'CLIP', 'DIV', 'RSQRT', 'ERSQRT', 'ESQRT', 'MULAbc', 'MADDAbc', 'MADDbc', 'OPMULA', 'ITOF',
        'FTOI', 'MAXbc', 'MINIi', 'XGKICK', 'LQ', 'SQ', 'LQI', 'SQI', 'JR', 'JALR', 'BAL']


class Code:
    def __init__(self, mem):
        self.mem = mem
        self.n = len(mem) // 8

    def lo(self, i):
        return struct.unpack_from('<I', self.mem, i * 8)[0]

    def up(self, i):
        return struct.unpack_from('<I', self.mem, i * 8 + 4)[0]

    def upname(self, i):
        w = self.up(i)
        f = w & 0x3F
        if f >= 0x3C:
            k = (w & 3) | ((w >> 4) & 0x7C)
            return US.get(k, 'U?%x' % k)
        return UP.get(f, 'U?%x' % f)

    def loname(self, i):
        if self.up(i) & 0x80000000:
            return 'LOI'
        w = self.lo(i)
        op = w >> 25
        if op == 0x40:
            f = w & 0x3F
            if f >= 0x3C:
                return T3[w & 3].get((w >> 6) & 0x1F, 'L3?')
            return {0x30: 'IADD', 0x31: 'ISUB', 0x32: 'IADDI', 0x34: 'IAND', 0x35: 'IOR'}.get(f, 'L?%x' % f)
        return LO.get(op, 'L?%x' % op)

    def ebit(self, i):
        return bool(self.up(i) & 0x40000000)

    def target(self, i):
        v = self.lo(i) & 0x7FF
        if v & 0x400:
            v -= 0x800
        return (i + 1 + v) % self.n

    def walk(self, entry):
        seen, calls, todo = set(), set(), [entry]
        while todo:
            pc = todo.pop()
            while 0 <= pc < self.n and pc not in seen:
                seen.add(pc)
                name = self.loname(pc)
                if self.ebit(pc):
                    seen.add(pc + 1)
                    break
                if name in BRANCHES:
                    tgt = self.target(pc)
                    todo.append(tgt)
                    if name == 'BAL':
                        calls.add(tgt)
                        todo.append(pc + 2)
                    if name in ('B', 'BAL'):
                        seen.add(pc + 1)
                        break
                if name in ('JR', 'JALR'):
                    seen.add(pc + 1)
                    if name == 'JALR':
                        todo.append(pc + 2)
                    break
                pc += 1
        return seen, calls

    def hist(self, pcs):
        h = collections.Counter()
        for i in pcs:
            h[self.upname(i)] += 1
            h[self.loname(i)] += 1
        return ' '.join('%s=%d' % (k, h[k]) for k in KEYS if h[k])


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    c = Code(load_code(sys.argv[1]))
    if os.environ.get('VU1_SHOW'):
        a, cnt = os.environ['VU1_SHOW'].split(',')
        for i in range(int(a, 16) // 8, int(a, 16) // 8 + int(cnt)):
            print('%04x: %s %-8s %08x | %-8s %08x' % (i * 8, 'E' if c.ebit(i) else ' ', c.upname(i), c.up(i),
                                                       c.loname(i), c.lo(i)))
        return
    print('E-bit segments (start-end in bytes, pairs, operations):')
    start = None
    for i in range(c.n):
        if c.mem[i * 8:i * 8 + 8] == b'\0' * 8:
            continue
        if start is None:
            start = i
        if c.ebit(i):
            if i + 1 - start >= 6:
                print('  %04x-%04x %4d  %s' % (start * 8, (i + 1) * 8, i + 1 - start, c.hist(range(start, i + 2))))
            start = None
    entries = [int(x, 16) for x in sys.argv[2:]] or [0x10, 0x60, 0x70, 0x90, 0xD0, 0xE0, 0x130, 0x140, 0x150]
    print('MSCAL entries (static reachability, JR/JALR not followed):')
    for e in entries:
        seen, calls = c.walk(e // 8)
        print('  0x%-4x %4d pairs %04x-%04x BAL->%s\n         %s' % (
            e, len(seen), min(seen) * 8, max(seen) * 8, ','.join('%x' % (t * 8) for t in sorted(calls)) or '-',
            c.hist(seen)))


if __name__ == '__main__':
    main()
