#!/usr/bin/env python3
"""Minimal VU lower-instruction disassembler (integer/branch/load-store/flag ops) for reading traces.
usage: vudis.py <vu1code.bin> <start hex> <end hex>"""
import struct, sys

def dest(x):
    d = (x >> 21) & 0xF
    return "".join(c for c, b in zip("xyzw", (8, 4, 2, 1)) if d & b)

def imm11(x):
    v = x & 0x7FF
    return v - 0x800 if v & 0x400 else v

def lower(x, pc):
    op = x >> 25
    it, is_, id_ = (x >> 16) & 31, (x >> 11) & 31, (x >> 6) & 31
    ft, fs = it, is_
    if x == 0x8000033C: return "nop"
    names = {0x00: "LQ", 0x01: "SQ", 0x04: "ILW", 0x05: "ISW"}
    if op in (0, 1):
        return f"{names[op]}.{dest(x)} vf{ft if op==0 else fs}, {imm11(x)}(vi{is_ if op==0 else it})"
    if op in (4, 5):
        return f"{names[op]}.{dest(x)} vi{it}, {imm11(x)}(vi{is_})"
    if op in (8, 9):
        imm = ((x >> 10) & 0x7800) | (x & 0x7FF)
        return f"{'IADDIU' if op==8 else 'ISUBIU'} vi{it}, vi{is_}, 0x{imm:x}"
    if op == 0x10: return f"FCEQ vi1, 0x{x&0xffffff:x}"
    if op == 0x11: return f"FCSET 0x{x&0xffffff:x}"
    if op == 0x12: return f"FCAND vi1, 0x{x&0xffffff:x}"
    if op == 0x13: return f"FCOR vi1, 0x{x&0xffffff:x}"
    if op == 0x1C: return f"FCGET vi{it}"
    if op == 0x14: return f"FSEQ vi{it}"
    if op == 0x16: return f"FSAND vi{it}, 0x{(((x>>21)&1)<<11)|(x&0x7ff):x}"
    if op == 0x1A: return f"FMAND vi{it}, vi{is_}"
    br = {0x20: "B", 0x21: "BAL", 0x24: "JR", 0x25: "JALR", 0x28: "IBEQ", 0x29: "IBNE", 0x2C: "IBLTZ", 0x2D: "IBGTZ", 0x2E: "IBLEZ", 0x2F: "IBGEZ"}
    if op in br:
        tgt = (pc + 8 + imm11(x) * 8) & 0x3FFF
        if op in (0x24, 0x25): return f"{br[op]} vi{is_}" + (f" -> vi{it}" if op == 0x25 else "")
        if op in (0x20,): return f"B 0x{tgt:x}"
        if op == 0x21: return f"BAL vi{it}, 0x{tgt:x}"
        if op in (0x28, 0x29): return f"{br[op]} vi{it}, vi{is_}, 0x{tgt:x}"
        return f"{br[op]} vi{is_}, 0x{tgt:x}"
    if op == 0x40:
        f6 = x & 0x3F
        m6 = {0x30: "IADD", 0x31: "ISUB", 0x32: "IADDI", 0x34: "IAND", 0x35: "IOR"}
        if f6 in m6:
            if f6 == 0x32:
                im = (x >> 6) & 31; im = im - 32 if im & 16 else im
                return f"IADDI vi{it}, vi{is_}, {im}"
            return f"{m6[f6]} vi{id_}, vi{is_}, vi{it}"
        if f6 >= 0x3C:
            sp = (x & 3) | ((x >> 4) & 0x7C)
            m = {0x30: "MOVE", 0x31: "MR32", 0x34: "LQI", 0x35: "SQI", 0x36: "LQD", 0x37: "SQD", 0x38: "DIV", 0x39: "SQRT",
                 0x3A: "RSQRT", 0x3B: "WAITQ", 0x3C: "MTIR", 0x3D: "MFIR", 0x3E: "ILWR", 0x3F: "ISWR", 0x68: "XTOP", 0x69: "XITOP", 0x6C: "XGKICK"}
            n = m.get(sp, f"special{sp:x}")
            if n in ("LQI", "LQD"): return f"{n}.{dest(x)} vf{ft}, (vi{is_})"
            if n in ("SQI", "SQD"): return f"{n}.{dest(x)} vf{fs}, (vi{it})"
            if n in ("ILWR", "ISWR"): return f"{n}.{dest(x)} vi{it}, (vi{is_})"
            if n == "DIV": return f"DIV Q, vf{fs}.{'xyzw'[(x>>21)&3]}, vf{ft}.{'xyzw'[(x>>23)&3]}"
            if n == "MTIR": return f"MTIR vi{it}, vf{fs}.{'xyzw'[(x>>21)&3]}"
            if n == "MFIR": return f"MFIR.{dest(x)} vf{ft}, vi{is_}"
            if n in ("XTOP", "XITOP"): return f"{n} vi{it}"
            if n == "XGKICK": return f"XGKICK vi{is_}"
            return n
    return f"? {x:08x}"

code = open(sys.argv[1], "rb").read()
a, b = int(sys.argv[2], 16), int(sys.argv[3], 16)
for pc in range(a, b, 8):
    lo, up = struct.unpack_from("<II", code, pc)
    flags = "".join(f for f, bit in (("E", 30), ("M", 29), ("D", 28), ("T", 27), ("I", 31)) if up >> bit & 1)
    print(f"{pc:04x}: {lo:08x} {up:08x} {flags:2s} {lower(lo, pc) if not (up >> 31 & 1) else 'LOI'}")
