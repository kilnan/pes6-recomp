#!/usr/bin/env python3
"""Rough R5900 code census for the PES6 main ELF text and each MWo3 overlay.

usage: mips_stats.py <main_elf> <overlay_dir> [--json out.json]

Heuristics only (no symbols): functions = unique in-range jal targets UNION addresses that
follow a `jr ra`+delay slot (skipping nop padding) -- reported separately as well.
"""
import sys, struct, os, json, collections, glob

MAIN_BASE = 0x100000
MAIN_FILE_OFF = 0x800
MAIN_FILE_SZ = 0x2e9780

MMI_SIMPLE = {0x00: "madd", 0x01: "maddu", 0x04: "plzcw", 0x10: "mfhi1", 0x11: "mthi1", 0x12: "mflo1", 0x13: "mtlo1",
              0x18: "mult1", 0x19: "multu1", 0x1a: "div1", 0x1b: "divu1", 0x20: "madd1", 0x21: "maddu1"}


def census(words, base, lo, hi):
    """words: tuple of u32 for [base, ...); analyse [lo,hi)"""
    c = collections.Counter()
    jal_targets = set()
    sysc = collections.Counter()
    vu0_ops = collections.Counter()
    i0, i1 = (lo - base) // 4, (hi - base) // 4
    after_ret = set()
    for i in range(i0, i1):
        w = words[i]
        c["words"] += 1
        if w == 0:
            c["nop_or_zero"] += 1
            continue
        op = w >> 26
        fn = w & 0x3f
        rs = (w >> 21) & 31
        if op == 0:
            if fn == 8:
                if rs == 31:
                    c["jr_ra"] += 1
                    j = i + 2
                    while j < i1 and words[j] == 0:
                        j += 1
                    if j < i1:
                        after_ret.add(base + 4 * j)
                else:
                    c["jr_reg(switch/tailcall)"] += 1
            elif fn == 9:
                c["jalr"] += 1
            elif fn == 0x0c:
                c["syscall"] += 1
                # look back for addiu v1,zero,N  (0x2403NNNN)
                for k in range(1, 4):
                    p = words[i - k]
                    if p >> 16 == 0x2403:
                        n = p & 0xffff
                        sysc[n - 0x10000 if n & 0x8000 else n] += 1
                        break
            elif fn == 0x0d:
                c["break"] += 1
            elif fn in (0x14, 0x16, 0x17, 0x2c, 0x2d, 0x2e, 0x2f, 0x38, 0x3a, 0x3b, 0x3c, 0x3e, 0x3f):
                c["64bit_alu(d*)"] += 1
            elif fn in (0x18, 0x19, 0x1a, 0x1b):
                c["mult/div"] += 1
        elif op == 3:
            c["jal"] += 1
            jal_targets.add((w & 0x3ffffff) << 2)
        elif op == 2:
            c["j"] += 1
        elif op == 0x1c:
            if fn in MMI_SIMPLE:
                c["mmi_scalar(mult1/madd/plzcw..)"] += 1
            else:
                c["mmi_128bit(p*)"] += 1
        elif op == 0x1e:
            c["lq"] += 1
        elif op == 0x1f:
            c["sq"] += 1
        elif op == 0x36:
            c["lqc2"] += 1
        elif op == 0x3e:
            c["sqc2"] += 1
        elif op == 0x12:
            if w & (1 << 25):
                c["cop2_vu0_macro"] += 1
                f = w & 0x3f
                if f == 0x38:
                    c["vcallms"] += 1
                elif f == 0x39:
                    c["vcallmsr"] += 1
            elif rs == 1:
                c["qmfc2"] += 1
            elif rs == 5:
                c["qmtc2"] += 1
            elif rs == 2:
                c["cfc2"] += 1
            elif rs == 6:
                c["ctc2"] += 1
            elif rs == 8:
                c["bc2"] += 1
        elif op == 0x11:
            c["cop1_fpu"] += 1
        elif op in (0x31, 0x39):
            c["fpu_load_store(lwc1/swc1)"] += 1
        elif op == 0x10:
            if w == 0x42000018:
                c["eret"] += 1
            elif w in (0x42000038, 0x42000039):
                c["ei/di"] += 1
            elif rs == 0:
                c["mfc0"] += 1
            elif rs == 4:
                c["mtc0"] += 1
        elif op == 0x2f:
            c["cache_insn"] += 1
        elif op in (0x22, 0x26, 0x2a, 0x2e, 0x1a, 0x1b, 0x2c, 0x2d):
            c["unaligned(lwl/lwr/ldl/ldr..)"] += 1
        elif op in (0x37, 0x3f):
            c["ld/sd"] += 1
        if (w >> 16) == 0x27bd and (w & 0x8000):
            c["prologue(addiu sp,-N)"] += 1
    return c, jal_targets, after_ret, sysc


def main():
    elf, ovdir = sys.argv[1], sys.argv[2]
    out = {}
    d = open(elf, "rb").read()[MAIN_FILE_OFF:MAIN_FILE_OFF + MAIN_FILE_SZ]
    w = struct.unpack("<%dI" % (len(d) // 4), d[:len(d) & ~3])
    # text end: last jr ra + some slack, rounded
    last = max(i for i, x in enumerate(w) if x == 0x03e00008)
    text_hi = MAIN_BASE + 4 * (last + 2)
    mods = [("MAIN", MAIN_BASE, w, MAIN_BASE, text_hi)]
    for p in sorted(glob.glob(os.path.join(ovdir, "*.ovl"))):
        b = open(p, "rb").read()
        _, oid, addr, tsz, dsz, bsz = struct.unpack_from("<4sIIIII", b, 0)
        ww = struct.unpack("<%dI" % (len(b) // 4), b[:len(b) & ~3])
        if tsz <= 0xc0:
            continue  # data/bss-only overlay
        mods.append((os.path.basename(p), addr, ww, addr + 0x40, addr + 0x40 + tsz))
    all_targets = {}
    res = []
    for name, base, ww, lo, hi in mods:
        c, jt, ar, sysc = census(ww, base, lo, hi)
        own = {t for t in jt if lo <= t < hi}
        to_main = {t for t in jt if MAIN_BASE <= t < text_hi} if name != "MAIN" else set()
        other = jt - own - to_main
        funcs = own | {a for a in ar if lo <= a < hi}
        r = dict(name=name, text_lo=lo, text_hi=hi, text_bytes=hi - lo, counts=dict(c),
                 jal_targets_own=len(own), jal_targets_into_main=len(to_main), jal_targets_other=len(other),
                 func_est_union=len(funcs), syscalls={str(k): v for k, v in sorted(sysc.items())},
                 other_targets_sample=["0x%08x" % t for t in sorted(other)[:12]])
        res.append(r)
        all_targets[name] = jt
    # main functions also discovered through overlay calls
    hdr = ["module", "text_KB", "insns", "func_est", "jr_ra", "jal", "jalr", "jr_reg", "fpu", "vu0_macro", "vcallms", "mmi128", "lq/sq",
           "lqc2/sqc2", "syscall", "cache"]
    print("\t".join(hdr))
    tot = collections.Counter()
    for r in res:
        c = collections.Counter(r["counts"])
        row = [r["name"], r["text_bytes"] // 1024, c["words"] - c["nop_or_zero"], r["func_est_union"], c["jr_ra"], c["jal"], c["jalr"],
               c["jr_reg(switch/tailcall)"], c["cop1_fpu"] + c["fpu_load_store(lwc1/swc1)"], c["cop2_vu0_macro"],
               c["vcallms"] + c["vcallmsr"], c["mmi_128bit(p*)"], c["lq"] + c["sq"], c["lqc2"] + c["sqc2"], c["syscall"], c["cache_insn"]]
        for h, v in zip(hdr[1:], row[1:]):
            tot[h] += v
        print("\t".join(str(x) for x in row))
    print("\t".join(["TOTAL"] + [str(tot[h]) for h in hdr[1:]]))
    if "--json" in sys.argv:
        json.dump(res, open(sys.argv[sys.argv.index("--json") + 1], "w"), indent=1)


if __name__ == "__main__":
    main()
