#!/usr/bin/env python3
"""Pitch-geometry census: every place the code (and the data) encodes the pitch (docs/PITCH_MAP.md).

  tools/pitch_constants.py [--images main,game,training_free|all] [--csv out.csv] [--funcs out.csv]
                           [--data out.csv] [--func 0xADDR] [--min-conf low|medium|high] [--quiet]

Static only: reads the ELF images named by work/gen/<image>/config.toml and the function maps work/funcmaps/<image>.csv,
decodes the R5900 words itself (no objdump needed) and reports, per site:
  image, function, its name/category, the site address (the lui, or the immediate's own instruction), the use address,
  the encoding (float lui/ori, float lui only, int li, int compare, int offset, int->float, fixed 8.8, squared,
  reciprocal, render units, metres, data word), the value, the geometry it matches (e.g. "L-128" = goal line - 0.5 m),
  a confidence, and the use read from the next instructions (cmp, |v| cmp, clamp, offset, scale, store +off, ...) with
  the axis guessed from the operand's load offset (ball +0x10/+0x18, player +0xE0/+0xE8, ...).

Geometry (game units, 256 per metre, origin = centre spot, x = along the pitch, z = across, y up negative):
  L 13465 goal line, W 8729 touchline, PA 9241 box line (L-4224), PAW 5160 box half width, GA 12057 goal-area line
  (L-1408), GAW 2344 goal-area half width, SPOT 10649 (L-2816), POSTI/POSTO 939/951 post half widths, BAR 624/640
  crossbar height, NET 13935 back of the net, L/2 6732.5, W/2 4364.5, CIRCLE 2342.4 (9.15 m).
Derived values: any float/int within +-2048 (step 8) of an odd base (L, W, PA, GA, SPOT, NET; +-1024 of L/2, W/2) is
reported as "BASE+d" (nearest base wins). Even bases (PAW, GAW, POST*, BAR, 4224, 1408, 2816) match exactly only.
Confidence: high = odd integer or .5 value (rare in other code), medium = exact even named value, low = generic
values (640, 624, 4224, 1408, 2816, 2344 alone) - a low site is only counted when its function has a medium/high site.

Function category (column "cat", source in "cat_src"): seeds from our docs/rewrites (SEEDS below, and the names of
recomp/game rewrites), address ranges, the resident domains of ext/pes6decomp/config/domains.txt, then the call graph
(nearest seeded root that reaches the function through jal, or a seeded sink it calls). [I] unless the seed is [F].
"""
import bisect
import collections
import csv
import glob
import math
import os
import re
import struct
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
MATCH_IMAGES = ['main', 'game', 'training_free']

# ---------------------------------------------------------------------------------------------- geometry
L, W = 13465.0, 8729.0
NAMED = {  # name: (value, family, confidence when matched exactly)
    'L': (L, 'goal line (half length 52.6 m)', 'high'),
    'W': (W, 'touchline (half width 34.1 m)', 'high'),
    'PA': (9241.0, 'penalty-area line (L-16.5 m)', 'high'),
    'GA': (12057.0, 'goal-area line (L-5.5 m)', 'high'),
    'SPOT': (10649.0, 'penalty spot (L-11 m)', 'high'),
    'NET': (13935.0, 'back of the net (L+1.84 m)', 'high'),
    'L/2': (L / 2, 'quarter line (L/2)', 'high'),
    'W/2': (W / 2, 'half of the half width (W/2)', 'high'),
    '2L': (2 * L, 'pitch length', 'high'),
    '2W': (2 * W, 'pitch width', 'high'),
    'PAW': (5160.0, 'penalty-area half width (20.16 m)', 'medium'),
    'GAW': (2344.0, 'goal-area half width (9.16 m) / corner focus z', 'low'),
    'POSTI': (939.0, 'post, inner half width (3.67 m)', 'medium'),
    'POSTO': (951.0, 'post, outer half width', 'medium'),
    'CIRCLE': (2342.4, 'centre circle / penalty arc radius (9.15 m)', 'medium'),
    'BAR': (624.0, 'crossbar height (2.44 m)', 'low'),
    'BAR2': (640.0, 'crossbar top / goal height', 'low'),
    'PAD': (4224.0, 'box depth (16.5 m)', 'low'),
    'GAD': (1408.0, 'goal-area depth (5.5 m)', 'low'),
    'SPOTD': (2816.0, 'spot distance (11 m)', 'low'),
}
ODD_BASES = ['L', 'W', 'PA', 'GA', 'SPOT', 'NET']   # +-2048 step 8
HALF_BASES = ['L/2', 'W/2']                          # +-1024 step 8 (x.5 values)
DERIVED_RANGE = 2048

# alternative encodings of the main bases (value, label, family, tolerance relative)
ALT = []
for nm in ('L', 'W', 'PA', 'GA', 'SPOT', 'PAW', 'NET', '2L', '2W'):
    v = NAMED[nm][0]
    ALT.append((v * v, nm + '^2', 'squared', 2e-7))
    ALT.append((1.0 / v, '1/' + nm, 'reciprocal', 2e-6))
    ALT.append((v / 5.0, nm + '/5', 'render units', 2e-5))
    ALT.append((v / 256.0, nm + ' m', 'metres', 1e-6))
for nm in ('L', 'W', 'PA', 'GA', 'SPOT', 'PAW', 'NET'):
    v = NAMED[nm][0]
    ALT.append((v * 256.0, nm + '<<8', 'fixed 8', 0))
    ALT.append((v * 4096.0, nm + '<<12', 'fixed 12', 0))
    ALT.append((v * 16.0, nm + '<<4', 'fixed 4', 0))


def f32(bits):
    return struct.unpack('<f', struct.pack('<I', bits & 0xFFFFFFFF))[0]


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def match_value(v, allow_derived=True):
    """-> (label, family, confidence) or None, for the absolute value v (a float)."""
    if not (v == v) or math.isinf(v):
        return None
    a = abs(v)
    for nm, (bv, fam, conf) in NAMED.items():
        if abs(a - bv) < 1e-3 * (1 if nm != 'CIRCLE' else 50):
            return nm, fam, conf
    if allow_derived and a >= 512:
        best = None
        frac = a - math.floor(a)
        for nm in ODD_BASES + HALF_BASES:
            bv = NAMED[nm][0]
            if (nm in HALF_BASES) != (abs(frac - 0.5) < 1e-6):
                continue
            if nm not in HALF_BASES and frac != 0.0:
                continue
            d = a - bv
            lim = 1024 if nm in HALF_BASES else DERIVED_RANGE
            if abs(d) <= lim and abs(d) % 8 == 0 and d != 0:
                if best is None or abs(d) < abs(best[1]):
                    best = (nm, d)
        if best:
            nm, d = best
            lab = '%s%+d' % (nm, d)
            for nm2 in ODD_BASES:                      # ambiguous across axes: 9753 = PA+512 (x) = W+1024 (z)
                d2 = a - NAMED[nm2][0]
                if (nm2 == 'W') != (nm == 'W') and frac == 0.0 and abs(d2) <= DERIVED_RANGE and d2 % 8 == 0:
                    lab += '/%s%+d' % (nm2, d2)
            return lab, NAMED[nm][1], 'high' if abs(d) <= 1024 else 'medium'
    for av, lab, fam, tol in ALT:
        if (tol == 0 and a == av) or (tol and abs(a - av) <= tol * av):
            return lab, fam, 'medium' if fam in ('squared', 'reciprocal', 'render units', 'metres') else 'high'
    return None


def match_int(v, allow_derived=True):
    """Integer immediates are noisier (angles 0x2000, animation ids, screen sizes): exact odd/structural names, fixed
    point and squares only; derived values only in steps of 64 within +-1024, never N*256 or N*256+-1."""
    a = abs(v)
    if a < 900:
        return None
    for nm, (bv, fam, conf) in NAMED.items():
        if bv == a and nm not in ('BAR', 'BAR2', 'POSTI', 'POSTO', 'PAD', 'GAD', 'SPOTD', 'CIRCLE'):
            return nm, fam, conf
    if allow_derived and a % 256 not in (0, 1, 255):
        r = match_value(float(a))
        if r and r[0] not in NAMED and r[1] in [NAMED[n][1] for n in ODD_BASES]:
            d = int(re.match(r'[A-Z/]+([+-]\d+)', r[0]).group(1))
            if d % 64 == 0 and abs(d) <= 1024:
                return r[0], r[1], 'medium'
    for av, lab, fam, tol in ALT:
        if fam.startswith('fixed') and a == av:
            return lab, fam, 'high'
        if fam == 'squared' and a == int(round(av)):
            return lab, fam, 'medium'
    return None


# ---------------------------------------------------------------------------------------------- images
class Image:
    def __init__(self, name):
        self.name = name
        cfg = open(os.path.join(ROOT, 'work/gen', name, 'config.toml')).read()
        self.elf = re.search(r'input\s*=\s*"([^"]+)"', cfg).group(1)
        data = open(self.elf, 'rb').read()
        self.segs = []  # (vaddr, bytes)
        phoff, phentsize, phnum = struct.unpack_from('<IHH', data, 28)[0], *struct.unpack_from('<HH', data, 42)
        for i in range(phnum):
            p_type, p_off, p_vaddr, _, p_filesz, _, _, _ = struct.unpack_from('<8I', data, phoff + i * phentsize)
            if p_type == 1 and p_filesz:
                self.segs.append((p_vaddr, data[p_off:p_off + p_filesz]))
        self.funcs = []
        for row in csv.DictReader(open(os.path.join(ROOT, 'work/funcmaps', name + '.csv'))):
            self.funcs.append((int(row['start'], 16), int(row['end'], 16)))
        self.funcs.sort()
        self.starts = [f[0] for f in self.funcs]

    def word(self, a):
        for va, b in self.segs:
            if va <= a < va + len(b) - 3:
                return struct.unpack_from('<I', b, a - va)[0]
        return None

    def func_of(self, a):
        k = bisect.bisect_right(self.starts, a) - 1
        if k >= 0 and self.funcs[k][0] <= a < self.funcs[k][1]:
            return self.funcs[k][0]
        return None

    def in_text(self, a):
        return self.func_of(a) is not None


# ---------------------------------------------------------------------------------------------- decoder bits
LOADS = {0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37, 0x1A, 0x1B, 0x1E, 0x22, 0x26}
STORES = {0x28: 'sb', 0x29: 'sh', 0x2B: 'sw', 0x3F: 'sd', 0x1F: 'sq', 0x2C: 'sdl', 0x2D: 'sdr', 0x39: 'swc1'}
AXIS = {0x10: 'x', 0x14: 'y', 0x18: 'z', 0x20: 'x', 0x24: 'y', 0x28: 'z', 0xE0: 'x', 0xE4: 'y', 0xE8: 'z',
        0x6C: 'x', 0x70: 'z', 0x74: 'x', 0x78: 'z'}
CALLER_SAVED = list(range(1, 16)) + [24, 25, 31]


def gpr_writes(w):
    op = w >> 26
    rs, rt, rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    if op == 0:
        fn = w & 63
        if fn in (8, 0x0C, 0x0D, 0x0F, 0x11, 0x13, 0x18, 0x19, 0x1A, 0x1B):
            return ()
        return (rd,)
    if op == 3:
        return (31,)
    if 8 <= op <= 15 or op in LOADS:
        return (rt,)
    if op == 0x1C:
        return (rd,)
    if op in (0x11, 0x12) and rs in (0, 1, 2):
        return (rt,)
    return ()


def fpu_info(w):
    """-> (kind, reads, writes) for COP1 words / lwc1 / swc1, else None."""
    op = w >> 26
    rs, ft, fs, fd, fn = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 63
    if op == 0x31:
        return 'lwc1', (), (ft,)
    if op == 0x39:
        return 'swc1', (ft,), ()
    if op != 0x11:
        return None
    if rs == 4:
        return 'mtc1', (), (fs,)
    if rs == 0:
        return 'mfc1', (fs,), ()
    if rs == 0x10:
        names = {0: 'add', 1: 'sub', 2: 'mul', 3: 'div', 4: 'sqrt', 5: 'abs', 6: 'mov', 7: 'neg', 0x16: 'rsqrt',
                 0x18: 'adda', 0x19: 'suba', 0x1A: 'mula', 0x1C: 'madd', 0x1D: 'msub', 0x1E: 'madda', 0x1F: 'msuba',
                 0x24: 'cvt.w', 0x28: 'max', 0x29: 'min', 0x30: 'c.f', 0x32: 'c.eq', 0x34: 'c.lt', 0x36: 'c.le'}
        n = names.get(fn, 'fpu%02x' % fn)
        if n.startswith('c.') or n in ('adda', 'suba', 'mula', 'madda', 'msuba'):
            return n, (fs, ft), ()
        if n in ('sqrt', 'abs', 'mov', 'neg', 'cvt.w', 'rsqrt'):
            return n, ((fs,) if n != 'sqrt' else (ft,)), (fd,)
        return n, (fs, ft), (fd,)
    if rs == 0x14 and fn == 0x20:
        return 'cvt.s.w', (fs,), (fd,)
    return None


USE_NAMES = {'c.lt': 'cmp', 'c.le': 'cmp', 'c.eq': 'cmp==', 'max': 'clamp(max)', 'min': 'clamp(min)',
             'add': 'offset', 'sub': 'offset', 'mul': 'scale', 'div': 'divide', 'madd': 'scale', 'msub': 'scale',
             'mula': 'scale', 'adda': 'offset', 'suba': 'offset', 'madda': 'scale', 'msuba': 'scale', 'neg': 'neg',
             'mov': 'copy', 'swc1': 'store', 'mfc1': 'to int', 'cvt.w': 'to int'}


# ---------------------------------------------------------------------------------------------- scan
Site = collections.namedtuple('Site', 'image func site use enc raw value label family conf use_kind axis')


def scan_function(img, f0, f1, sites, calls, datarefs):
    regs = {}          # gpr -> (value32, lui_addr or None, site_addr, enc)
    fload = {}         # fpr -> (axis or '', abs?)   last load provenance
    n = (f1 - f0) // 4
    words = [img.word(f0 + 4 * i) or 0 for i in range(n)]

    def record(at_site, use_addr, enc, raw, value, m, use_kind='', axis=''):
        label, fam, conf = m
        if '/' in label and axis in ('x', 'z') and not label.startswith(('L/2', 'W/2', '1/')):
            parts = label.split('/')                 # the operand's axis picks the reading: z -> W family, x -> the rest
            parts.sort(key=lambda s: (s.startswith('W') != (axis == 'z')))
            label = '/'.join(parts)
            fam = NAMED[re.match(r'[A-Z]+', parts[0]).group(0)][1]
        sites.append(Site(img.name, f0, at_site, use_addr, enc, raw, value, label, fam, conf, use_kind, axis))

    def float_use(i, fpr):
        """look ahead for the first reader of fpr: -> (use_kind, axis)."""
        for j in range(i + 1, min(n, i + 16)):
            w = words[j]
            info = fpu_info(w)
            if info is None:
                if w >> 26 in (3,) or (w >> 26 == 0 and (w & 63) in (8, 9)):
                    break
                continue
            kind, rd, wr = info
            if fpr in rd:
                other = [r for r in rd if r != fpr]
                ax = ''
                absd = False
                for o in other:
                    if o in fload:
                        ax, absd = fload[o]
                use = USE_NAMES.get(kind, kind)
                if kind == 'swc1':
                    off = s16(w & 0xFFFF)
                    use = 'store %+#x' % off
                    ax = AXIS.get(off, '')
                if use == 'cmp' and absd:
                    use = '|v| cmp'
                if kind == 'cvt.s.w':
                    use = 'int->float'
                return use, ax
            if fpr in wr:
                break
        return '', ''

    for i, w in enumerate(words):
        a = f0 + 4 * i
        op = w >> 26
        rs, rt = (w >> 21) & 31, (w >> 16) & 31
        imm = w & 0xFFFF
        # --- calls
        if op == 3:
            calls.append((f0, ((w & 0x3FFFFFF) << 2) | (a & 0xF0000000), a))
        # --- float provenance
        fi = fpu_info(w)
        if fi:
            kind, rd, wr = fi
            if kind == 'lwc1':
                off = s16(imm)
                fload[rt] = (AXIS.get(off, ''), False)
                if rs in regs and regs[rs][1] is not None:       # lui + lwc1: absolute data load
                    datarefs.append((img.name, f0, a, (regs[rs][0] + off) & 0xFFFFFFFF, 'lwc1'))
            elif kind == 'abs':
                fload[(w >> 6) & 31] = (fload.get((w >> 11) & 31, ('', False))[0], True)
            elif kind == 'mov' or kind == 'neg':
                fload[(w >> 6) & 31] = fload.get((w >> 11) & 31, ('', False))
            elif kind == 'mtc1':
                fs = (w >> 11) & 31
                fload.pop(fs, None)
                if rt in regs:
                    val, lui, site, enc = regs[rt]
                    use, ax = float_use(i, fs)
                    if use == 'int->float':
                        iv = val - (1 << 32) if val & 0x80000000 else val
                        m = match_int(iv)
                        if m:
                            record(site, a, 'int->float', iv, float(iv), m, 'int->float', ax)
                    else:
                        fv = f32(val)
                        m = match_value(fv)
                        if m:
                            record(site, a, 'float lui/ori' if enc.startswith('lui/ori') else 'float lui',
                                   val, fv, m, use, ax)
                    regs[rt] = (val, lui, site, enc + '*')   # mark consumed (still live for reuse)
            else:
                for r in wr:
                    fload.pop(r, None)
        # --- integer constants
        if op == 0x0F:                                          # lui
            regs[rt] = (imm << 16, a, a, 'lui')
            continue
        if op == 0x0D:                                          # ori
            if rs == 0:
                m = match_int(imm)
                regs[rt] = (imm, None, a, 'li')
                if m:
                    record(a, a, 'int li', imm, float(imm), m, int_use(words, i, rt), '')
                continue
            if rs in regs and regs[rs][3].startswith('lui') and regs[rs][1] is not None:
                val = regs[rs][0] | imm
                regs[rt] = (val, regs[rs][1], regs[rs][1], 'lui/ori')
                m = match_int(val, allow_derived=False)
                if m and m[1].startswith(('fixed', 'squared')):
                    record(regs[rs][1], a, 'int ' + m[1], val, float(val), m, int_use(words, i, rt), '')
                continue
        if op == 0x09:                                          # addiu
            v = s16(imm)
            if rs == 0:
                regs[rt] = (v & 0xFFFFFFFF, None, a, 'li')
                m = match_int(v)
                if m:
                    record(a, a, 'int li', v, float(v), m, int_use(words, i, rt), '')
                continue
            if rs in regs and regs[rs][1] is not None and regs[rs][3].startswith('lui'):
                addr = (regs[rs][0] + v) & 0xFFFFFFFF
                datarefs.append((img.name, f0, a, addr, 'addiu'))
                regs[rt] = (addr, regs[rs][1], regs[rs][1], 'addr')
                continue
            m = match_int(v)
            if m and m[2] != 'low':
                record(a, a, 'int offset (%s)' % REGN[rs], v, float(v), m, 'offset', '')
        if op in (0x0A, 0x0B):                                  # slti / sltiu
            m = match_int(s16(imm))
            if m:
                record(a, a, 'int compare', s16(imm), float(s16(imm)), m, 'cmp', '')
        if op in LOADS and rs in regs and regs[rs][1] is not None and regs[rs][3].startswith('lui'):
            datarefs.append((img.name, f0, a, (regs[rs][0] + s16(imm)) & 0xFFFFFFFF, 'load'))
        if op in LOADS and rs == 28 and img.name == 'main':
            datarefs.append((img.name, f0, a, (GP_MAIN + s16(imm)) & 0xFFFFFFFF, 'load gp'))
        if op in STORES and op != 0x39 and rt in regs and regs[rt][3].startswith('lui'):
            val = regs[rt][0]
            m = match_value(f32(val))
            if m:
                record(regs[rt][2], a, 'float stored', val, f32(val), m, 'store %+#x' % s16(imm),
                       AXIS.get(s16(imm), ''))
        for r in gpr_writes(w):
            if r:
                regs.pop(r, None)
        if op == 3:
            for r in CALLER_SAVED:
                regs.pop(r, None)
                fload.clear()


REGN = ['zero', 'at', 'v0', 'v1', 'a0', 'a1', 'a2', 'a3', 't0', 't1', 't2', 't3', 't4', 't5', 't6', 't7', 's0', 's1',
        's2', 's3', 's4', 's5', 's6', 's7', 't8', 't9', 'k0', 'k1', 'gp', 'sp', 'fp', 'ra']
GP_MAIN = 0x003EF370


def int_use(words, i, reg):
    for j in range(i + 1, min(len(words), i + 12)):
        w = words[j]
        op = w >> 26
        rs, rt = (w >> 21) & 31, (w >> 16) & 31
        if op == 0 and reg in (rs, rt):
            fn = w & 63
            return {0x2A: 'cmp', 0x2B: 'cmp', 0x21: 'offset', 0x23: 'offset', 0x18: 'scale', 0x19: 'scale',
                    0x1A: 'divide', 0x1B: 'divide', 0x2D: 'offset', 0x2F: 'offset'}.get(fn, 'alu%02x' % fn)
        if op in (4, 5, 0x14, 0x15) and reg in (rs, rt):
            return 'cmp=='
        if op in STORES and rt == reg:
            return 'store %+#x' % s16(w & 0xFFFF)
        if op == 0x11 and rs == 4 and rt == reg:
            return 'to fpr'
        if op == 0x1C and reg in (rs, rt):
            return 'mmi'
        if reg in gpr_writes(w):
            return ''
    return ''


# ---------------------------------------------------------------------------------------------- data scan
def scan_data(img):
    """float32 / int32 / s16 words in the image's non-code bytes that match the geometry."""
    hits = []
    for va, b in img.segs:
        for off in range(0, len(b) - 3, 2):
            a = va + off
            if img.in_text(a):
                continue
            if off % 4 == 0:
                u = struct.unpack_from('<I', b, off)[0]
                fv = f32(u)
                if u and 1.0 <= abs(fv) < 1e9 or (u and 1e-6 < abs(fv) < 1.0):
                    m = match_value(fv)
                    if m and (m[2] != 'low') and not m[1] in ('metres',):
                        hits.append((a, 'f32', fv, m))
                        continue
                iv = struct.unpack_from('<i', b, off)[0]
                m = match_int(iv) if 512 <= abs(iv) < 1 << 30 else None
                if m and m[2] == 'high' and m[0] in NAMED:
                    hits.append((a, 's32', iv, m))
                    continue
            hv = struct.unpack_from('<h', b, off)[0]
            if abs(hv) in (13465, 8729, 9241, 12057, 10649, 13337, 8601, 13209, 5160):
                hits.append((a, 's16', hv, match_int(hv)))
    return hits


def cluster(hits, gap=0x40):
    out = []
    for h in sorted(hits):
        if out and h[0] - out[-1][-1][0] <= gap:
            out[-1].append(h)
        else:
            out.append([h])
    return out


# ---------------------------------------------------------------------------------------------- categories
CATS = ['rules', 'ball/goal physics', 'AI', 'keeper', 'set pieces', 'players/actions', 'camera', 'rendering/stadium', 'HUD/radar',
        'replay/presentation', 'menus/other modes', 'unknown']

# (address, image or None, category, name, source, role) role: 'root' (spreads to callees), 'sink' (callers inherit),
# 'self' (only itself)
SEEDS = [
    # rules / match flow
    (0x9B21E0, 'game', 'rules', 'BallOutCheck (goal line, from Pes6Ball_Update)', 'GAME_BALL §2, SMALL_SIDED §3.2', 'root'),
    (0x9B20D0, 'game', 'rules', 'GoalLineCrossingPoint', 'SMALL_SIDED §3.2', 'self'),
    (0x9B22D0, 'game', 'rules', 'InsideGoalLine |x|<=L', 'SMALL_SIDED §3.2', 'self'),
    (0x93F720, 'game', 'rules', 'BallFlowCheck (from Pes6Ball_Update)', 'GAME_BALL §2', 'root'),
    (0xC00440, 'game', 'rules', 'Referee_Whistle(event, team)', 'SMALL_SIDED §3.2', 'sink'),
    (0xBFFEF0, 'game', 'rules', 'SetRestartType', 'SMALL_SIDED §3.2', 'sink'),
    (0xBC2630, 'game', 'rules', 'OffsideFreeKick (event 5)', 'SMALL_SIDED §3.2', 'self'),
    (0xBC2C10, 'game', 'rules', 'OffsideDecision? ', 'SMALL_SIDED §3.2 [?]', 'self'),
    (0xBFBB00, 'game', 'rules', 'MatchFlowStep (7-player rule)', 'SMALL_SIDED §1.1', 'self'),
    (0x9E1D30, 'game', 'rules', 'SetFlowState', 'SMALL_SIDED §3.2', 'sink'),
    # ball
    (0x286A60, 'main', 'ball/goal physics', 'Pes6Ball_Update', 'GAME_BALL [F]', 'root'),
    (0x285100, 'main', 'ball/goal physics', 'Pes6Ball_IntegratePhysics', 'GAME_BALL [F]', 'self'),
    (0x9B34C0, 'game', 'ball/goal physics', 'BallAngleToGoal', 'GAME_BALL §2', 'self'),
    (0xBA27F0, 'game', 'players/actions', 'ActionClass 253 handler (post constants)', 'game_actions.cpp kActions [F]', 'root'),
    (0xAA1110, 'game', 'ball/goal physics', 'NetCollision?', 'SMALL_SIDED §3.2 [I]', 'self'),
    # AI
    (0x96F290, 'game', 'AI', 'Pes6Ai_PlayerTick', 'GAME_AI §3 [F]', 'root'),
    (0x989920, 'game', 'AI', 'Pes6Ai_TeamTick', 'GAME_AI §11 [F]', 'root'),
    (0x9E20D0, 'game', 'AI', 'Pes6Ai_FormationPoint', 'GAME_AI §7.2 [F]', 'root'),
    (0x912D50, 'training_free', 'AI', 'Pes6Ai_OffBallPoint', 'GAME_AI §7.3 [F]', 'root'),
    (0x912530, 'training_free', 'AI', 'Pes6Ai_DefensivePoint', 'GAME_AI §7.4 [F]', 'root'),
    (0x907230, 'training_free', 'AI', 'OffsideLine', 'GAME_AI §11', 'root'),
    (0x906220, 'training_free', 'AI', 'DefensiveLineHeight', 'GAME_AI §11', 'root'),
    (0x98ED90, 'game', 'AI', 'TeamPhase', 'GAME_AI §11', 'root'),
    (0xC6A440, 'game', 'AI', 'ChooseRestDecision', 'GAME_AI §8', 'root'),
    (0xC23AA0, 'game', 'AI', 'CarrierChoice (pass/shot/dribble)', 'GAME_AI §12', 'root'),
    (0x9E02F0, 'game', 'keeper', 'KeeperStateMachine / restart step', 'AI_API §9 [F]', 'root'),
    (0xC567F0, 'game', 'keeper', 'KeeperAi', 'AI_API §9 [F]', 'root'),
    (0x9BFEB0, 'game', 'keeper', 'KeeperAsk Stance', 'AI_API §9 [F]', 'root'),
    (0x9DFF20, 'game', 'keeper', 'KeeperAsk Action', 'AI_API §13 [F]', 'root'),
    (0xC51660, 'game', 'keeper', 'KeeperActionSelector', 'AI_API §9', 'root'),
    (0xC3C0D0, 'game', 'keeper', 'KeeperActionSelector', 'AI_API §9', 'root'),
    (0xC443E0, 'game', 'keeper', 'KeeperActionSelector', 'AI_API §9', 'root'),
    (0xC4E110, 'game', 'keeper', 'KeeperActionSelector', 'AI_API §9', 'root'),
    (0x988E10, 'game', 'AI', 'BallMen', 'GAME_AI §12', 'root'),
    (0x983660, 'game', 'AI', 'SupportMen', 'GAME_AI §12', 'root'),
    (0x911160, 'training_free', 'AI', 'Pes6AiJob_ThreatRating', 'GAME_AI §11 [F]', 'root'),
    (0x9842D0, 'game', 'AI', 'Pes6Ai_RunToPoint', 'GAME_AI §15 [F]', 'root'),
    (0x922120, 'training_free', 'AI', 'ManualStrategies', 'GAME_AI §15 [F]', 'root'),
    # set pieces
    (0x953400, 'game', 'set pieces', 'SetPiecePrepare', 'GAME_AI §3', 'root'),
    (0x944A50, 'game', 'set pieces', 'SetPieceExecute', 'GAME_AI §3', 'root'),
    (0xC68E00, 'game', 'set pieces', 'Pes6AiBhv_FreeKick (wall)', 'GAME_AI §2 [F]', 'root'),
    (0xC68B80, 'game', 'set pieces', 'Pes6AiBhv_GoalKick', 'GAME_AI §2 [F]', 'root'),
    # camera
    (0x204D90, 'main', 'camera', 'CameraDispatcher', 'GAME_CAMERA §7', 'root'),
    (0x200080, 'main', 'camera', 'MenuCamera', 'GAME_CAMERA §7', 'root'),
    (0x1FDF00, 'main', 'camera', 'CameraByType', 'GAME_CAMERA §7', 'root'),
    (0x1FE124, 'main', 'camera', 'SideCamera', 'GAME_CAMERA §7', 'root'),
    (0x200120, 'main', 'camera', 'VerticalCamera 6-7', 'GAME_CAMERA §7', 'root'),
    (0x1FF444, 'main', 'camera', 'VerticalCamera 9-11', 'GAME_CAMERA §7', 'root'),
    (0x1FD160, 'main', 'camera', 'PlayerCamera (type 12)', 'GAME_CAMERA §8.1', 'root'),
    (0x2A6B20, 'main', 'camera', 'SetPieceCamera', 'GAME_CAMERA §7', 'root'),
    (0x2049D0, 'main', 'camera', 'CameraPost', 'GAME_CAMERA §7', 'root'),
    (0x203250, 'main', 'camera', 'VerticalCamera', 'SMALL_SIDED §3.2', 'root'),
    (0x2041F0, 'main', 'camera', 'VerticalCamera', 'SMALL_SIDED §3.2', 'root'),
    (0x205960, 'main', 'replay/presentation', 'ReplayAutoCamera', 'SMALL_SIDED §3.2', 'root'),
    (0x206930, 'main', 'replay/presentation', 'ReplayAutoCamera', 'SMALL_SIDED §3.2', 'root'),
    (0x206F80, 'main', 'replay/presentation', 'ReplayAutoCamera', 'SMALL_SIDED §3.2', 'root'),
    (0x206650, 'main', 'replay/presentation', 'ReplayAutoCamera (3 players in frame)', 'GAME_INTERNALS §4.2c', 'root'),
    (0x205BC0, 'main', 'replay/presentation', 'ReplayAutoCamera', 'GAME_INTERNALS §4.2c', 'root'),
    # rendering
    (0x20E3A0, 'main', 'rendering/stadium', 'StadiumPartVisibility', 'GAME_CAMERA §7', 'root'),
    (0x181C90, 'main', 'rendering/stadium', 'StadiumGroups', 'GAME_CAMERA §7', 'root'),
    (0x142ED0, 'main', 'rendering/stadium', 'Pes6Model_Draw', 'GAME_INTERNALS §3', 'sink'),
    # HUD
    (0xC91F90, 'game', 'HUD/radar', 'Radar', 'GAME_HUD §4', 'root'),
    (0xC90B10, 'game', 'HUD/radar', 'Radar', 'GAME_HUD §4', 'root'),
    (0xC916B0, 'game', 'HUD/radar', 'RadarPoints', 'GAME_HUD §4', 'root'),
    (0xC90910, 'game', 'HUD/radar', 'RadarLayout', 'GAME_HUD §4', 'root'),
    # special action classes 46, 50, 51, 70-75, 78, 79, 81, 225, 226: handlers registered by 0xB2A4E0 in the hook
    # table 0x592310.. (JALR from 0xACFAB0; class <- hook offset in game_actions.cpp kActions) [R]
    (0xB6CE80, 'game', 'players/actions', 'ActionClass 73 (hook 0x592310)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB77910, 'game', 'players/actions', 'ActionClass 74 (hook 0x592314)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xC33120, 'game', 'players/actions', 'ActionClass 46 (hook 0x592318)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB4FC20, 'game', 'players/actions', 'ActionClass 50 (hook 0x59231C)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB57A60, 'game', 'players/actions', 'ActionClass 72 (hook 0x592320)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xC1A550, 'game', 'players/actions', 'ActionClass 79 (hook 0x592324)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB3E340, 'game', 'players/actions', 'ActionClass 51 (hook 0x592328)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xBFD930, 'game', 'players/actions', 'ActionClass 70 (hook 0x59232C)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB67060, 'game', 'players/actions', 'ActionClass 71 (hook 0x592330)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xBA5390, 'game', 'players/actions', 'ActionClass 81 (hook 0x592334)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB47740, 'game', 'players/actions', 'ActionClass 225 (hook 0x592338)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xB82510, 'game', 'players/actions', 'ActionClass 75 (hook 0x59233C)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xBEC4F0, 'game', 'players/actions', 'ActionClass 226 (hook 0x592340)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xBDE750, 'game', 'players/actions', 'ActionClass 78 (hook 0x592344)', 'reg. 0xB2A4E0 [R]', 'root'),
    (0xBF5B70, 'game', 'replay/presentation', 'StoppageDirector (hook 0x5922F8; 116-case 0xCBCAD1, look point 0xCBCAD8)',
     'reg. 0xB2A4E0 [R], meaning [I]', 'root'),
    # restart arrangement: per-restart wrappers calling a training_free placer then the team job 0x915000(type) [R]
    (0xB78ED0, 'game', 'set pieces', 'RestartArrange (0x928720)', 'read here [R]', 'root'),
    (0xB78F00, 'game', 'set pieces', 'RestartArrange (0x929860)', 'read here [R]', 'root'),
    (0xB78F30, 'game', 'set pieces', 'RestartArrange (0x92B990)', 'read here [R]', 'root'),
    (0xB78F60, 'game', 'set pieces', 'RestartArrange (0x92A540)', 'read here [R]', 'root'),
    (0xB78E00, 'game', 'set pieces', 'RestartTypeTable {7,2,6,3,1,4}', 'GAME_INTERNALS §9b', 'root'),
    # goal models (resident graphics): goal boxes 0x3974C0 and net profile 0x3CCB00 users [R], meaning [I]
    (0x1A03D0, 'main', 'rendering/stadium', 'GoalNet (net profile table 0x3CCB00)', 'read here [I]', 'root'),
    (0x18C6A0, 'main', 'rendering/stadium', 'GoalBoxes (table 0x3974C0)', 'read here [I]', 'self'),
    # players
    (0xACFAB0, 'game', 'players/actions', 'ActionStateMachine', 'GAME_PLAYERS §8', 'self'),
    (0xAD0720, 'game', 'players/actions', 'Pes6Player_ControlMode', 'GAME_PLAYERS §3', 'self'),
    (0x99E470, 'game', 'players/actions', 'PadCommands', 'GAME_PLAYERS §4', 'root'),
    (0x9983C0, 'game', 'players/actions', 'PlayerSwitch', 'GAME_PLAYERS §9', 'root'),
]
# address ranges (image, lo, hi, category, source)
RANGES = [
    ('game', 0x9B13D0, 0x9B2B30, 'rules', 'ball-out cluster (SMALL_SIDED §3.2)'),
    ('game', 0xC5FEF0, 0xC69C00, 'AI', 'behaviour table 0xCA9DF0 range (GAME_AI §2)'),
    ('game', 0x98B050, 0x98E600, 'AI', 'behaviour table 0xCA9DF0 range (GAME_AI §2)'),
]
DOMAIN_CAT = {'match/ball': 'ball/goal physics', 'match/ai': 'AI', 'match/presentation': 'replay/presentation',
              'graphics': 'rendering/stadium', 'graphics/model': 'rendering/stadium', 'ui': 'HUD/radar',
              'menu': 'menus/other modes', 'menu/options': 'menus/other modes', 'app': 'unknown', 'match': None,
              'data': 'menus/other modes', 'system': 'unknown'}
OTHER_IMAGE_CAT = 'menus/other modes'


def action_seeds():
    """the 66 action-class handlers of 0xACFAB0, from recomp/game/game_actions.cpp kActions [F]"""
    p = os.path.join(ROOT, 'recomp/game/game_actions.cpp')
    out = {}
    if os.path.exists(p):
        for m in re.finditer(r'\{(\d+), 0x[0-9A-Fa-f]+u, 0x([0-9A-Fa-f]+)u, 0\}', open(p).read()):
            out.setdefault(int(m.group(2), 16), []).append(int(m.group(1)))
    return [(a, 'game', 'players/actions', 'ActionClass ' + '/'.join(map(str, sorted(c))), 'GAME_PLAYERS §8 kActions',
             'root') for a, c in out.items()]


def pointer_tables(img, images):
    """runs of function pointers in the image's data -> (table start, end, [targets])"""
    out = []
    for va, b in img.segs:
        run = []
        for off in range(0, len(b) - 3, 4):
            a = va + off
            u = struct.unpack_from('<I', b, off)[0]
            ok = not img.in_text(a) and u and any(im.func_of(u) == u for im in (img, images.get('main')) if im)
            if ok:
                run.append((a, u))
            else:
                if len(run) >= 2:
                    out.append((run[0][0], run[-1][0], [x[1] for x in run]))
                run = []
    return out


def load_domains():
    p = os.path.join(ROOT, 'ext/pes6decomp/config/domains.txt')
    out = []
    if os.path.exists(p):
        for line in open(p):
            m = re.match(r'([0-9a-fA-F]{8})\s+(\S+)', line)
            if m:
                out.append((int(m.group(1), 16), m.group(2)))
    return sorted(out)


def load_names():
    """address -> name from recomp/game rewrites, ext/pes6decomp symbols, and `0xADDR` `Name` pairs in docs;
    address -> docs mentioning it."""
    names, docs = {}, collections.defaultdict(set)
    for p in glob.glob(os.path.join(ROOT, 'recomp/game/*.cpp')):
        for m in re.finditer(r'"(Pes6\w+)"[^"\n]{0,60}?0x([0-9A-Fa-f]{6,8})u', open(p, errors='ignore').read()):
            names.setdefault(int(m.group(2), 16), m.group(1))
    p = os.path.join(ROOT, 'ext/pes6decomp/config/symbol_addrs.txt')
    if os.path.exists(p):
        for m in re.finditer(r'^(\w+) = 0x([0-9A-Fa-f]+); // type:func', open(p).read(), re.M):
            if not m.group(1).startswith('func_'):
                names.setdefault(int(m.group(2), 16), m.group(1))
    for p in glob.glob(os.path.join(ROOT, 'docs/*.md')):
        if p.endswith('PITCH_MAP.md'):
            continue
        t = open(p, errors='ignore').read()
        base = os.path.basename(p)[:-3]
        for m in re.finditer(r'0x([0-9A-Fa-f]{5,7})\b', t):
            docs[int(m.group(1), 16)].add(base)
        for m in re.finditer(r'`0x([0-9A-Fa-f]{5,7})`\s*`?(Pes6\w+)', t):
            names.setdefault(int(m.group(1), 16), m.group(2))
    return names, docs


def classify(funcs_with_hits, calls_by_img, images, datarefs=()):
    """-> {(img, f): (cat, src)}"""
    seed = {}
    for a, im, cat, nm, src, role in SEEDS + action_seeds():
        seed.setdefault((im, a), (cat, nm, src, role))
    # call graph over the match images (+ each other image with main)
    callees = collections.defaultdict(set)
    callers = collections.defaultdict(set)

    def owner(img_name, target):
        if images[img_name].func_of(target) is not None:
            return (img_name, images[img_name].func_of(target))
        if 'main' in images and images['main'].func_of(target) is not None:
            return ('main', images['main'].func_of(target))
        if img_name == 'main' or img_name in MATCH_IMAGES:
            for o in MATCH_IMAGES:
                if o in images and images[o].func_of(target) is not None:
                    return (o, images[o].func_of(target))
        return None

    for im, lst in calls_by_img.items():
        for f, t, _ in lst:
            o = owner(im, t)
            if o:
                callees[(im, f)].add(o)
                callers[o].add((im, f))
    # indirect calls: a function that addresses a table of function pointers "calls" every entry
    for im in MATCH_IMAGES:
        if im not in images:
            continue
        for lo, hi, targets in pointer_tables(images[im], images):
            users = {(i2, f) for i2, f, a, addr, k in datarefs if lo <= addr <= hi and (i2 == im or im == 'main')}
            for u in users:
                for tg in targets:
                    o = owner(u[0], tg)
                    if o and o != u:
                        callees[u].add(o)
                        callers[o].add(u)
    # address taken (lui + addiu of a function start: a callback registered or stored) counts as a call
    for i2, f, a, addr, k in datarefs:
        if k == 'addiu':
            o = owner(i2, addr)
            if o and o[1] == addr and o != (i2, f):
                callees[(i2, f)].add(o)
                callers[o].add((i2, f))
    # BFS from roots (downwards) and from sinks (upwards, 1 level)
    best = {}
    from collections import deque
    for key, (cat, nm, src, role) in seed.items():
        if role != 'root':
            continue
        dq = deque([(key, 0)])
        seen = {key}
        while dq:
            k, d = dq.popleft()
            if d and (k not in best or best[k][1] > d):
                best[k] = (cat, d, '%s 0x%X' % (nm.split(' ')[0], key[1]))
            if d >= 4:
                continue
            for c in callees.get(k, ()):
                if c not in seen and c not in seed:
                    seen.add(c)
                    dq.append((c, d + 1))
    sink_of = {}
    for key, (cat, nm, src, role) in seed.items():
        if role == 'sink':
            for c in callers.get(key, ()):
                sink_of.setdefault(c, (cat, 'calls %s 0x%X' % (nm.split('(')[0], key[1])))
    # functions not reached from a root: the category most of their (transitive) callers have
    def up(key, depth=0, seen=None):
        seen = seen or set()
        votes = collections.Counter()
        for c in callers.get(key, ()):
            if c in seen:
                continue
            seen.add(c)
            if c in seed:
                votes[seed[c][0]] += 1
            elif c in best:
                votes[best[c][0]] += 1
            elif depth < 3:
                votes.update(up(c, depth + 1, seen))
        return votes
    domains = load_domains()
    out = {}
    for key in funcs_with_hits:
        im, f = key
        if key in seed:
            cat, nm, src, role = seed[key]
            out[key] = (cat, 'doc: ' + src)
            continue
        r = next((x for x in RANGES if x[0] == im and x[1] <= f < x[2]), None)
        if r:
            out[key] = (r[3], 'range: ' + r[4])
            continue
        if key in sink_of:
            out[key] = (sink_of[key][0], 'graph: ' + sink_of[key][1])
            continue
        if key in best:
            cat, d, via = best[key]
            out[key] = (cat, 'graph: under %s (depth %d)' % (via, d))
            continue
        v = up(key)
        if v:
            c, n = v.most_common(1)[0]
            out[key] = (c, 'graph: callers (%s)' % ', '.join('%s %d' % x for x in v.most_common(3)))
            continue
        if im == 'main' and domains:
            k = bisect.bisect_right([d[0] for d in domains], f) - 1
            dom = domains[k][1] if k >= 0 else ''
            c = DOMAIN_CAT.get(dom)
            if c and c != 'unknown':
                out[key] = (c, 'domain: ' + dom)
                continue
            out[key] = ('unknown', 'domain: ' + dom)
            continue
        if im not in MATCH_IMAGES:
            out[key] = (OTHER_IMAGE_CAT, 'image: ' + im)
            continue
        out[key] = ('unknown', '')
    return out, callers, callees


# ---------------------------------------------------------------------------------------------- main
def main(argv):
    def opt(name, default=None):
        return argv[argv.index(name) + 1] if name in argv else default
    names_arg = opt('--images', ','.join(MATCH_IMAGES))
    if names_arg == 'all':
        names_arg = ','.join(sorted(os.path.basename(os.path.dirname(p))
                                    for p in glob.glob(os.path.join(ROOT, 'work/gen/*/config.toml'))
                                    if os.path.exists(os.path.join(ROOT, 'work/funcmaps',
                                                                   os.path.basename(os.path.dirname(p)) + '.csv'))))
    minconf = {'low': 0, 'medium': 1, 'high': 2}[opt('--min-conf', 'low')]
    images = {}
    for n in names_arg.split(','):
        images[n] = Image(n)
    for n in MATCH_IMAGES:                     # the call graph always needs the match images
        if n not in images:
            images[n] = Image(n)
    sites, calls_by_img, datarefs = [], collections.defaultdict(list), []
    for n, img in images.items():
        for f0, f1 in img.funcs:
            scan_function(img, f0, f1, sites, calls_by_img[n], datarefs)
    wanted = set(names_arg.split(','))
    sites = [s for s in sites if s.image in wanted]
    # dedupe: one site per (image, site address, value)
    uniq = {}
    for s in sites:
        k = (s.image, s.site, s.raw)
        if k not in uniq:
            uniq[k] = s
        elif not uniq[k].use_kind and s.use_kind:
            uniq[k] = s
    sites = sorted(uniq.values(), key=lambda s: (s.image, s.site))
    # support rule for low-confidence sites
    strong = {(s.image, s.func) for s in sites if s.conf != 'low'}
    sites = [s for s in sites if s.conf != 'low' or (s.image, s.func) in strong]
    rank = {'low': 0, 'medium': 1, 'high': 2}
    sites = [s for s in sites if rank[s.conf] >= minconf]

    names, docs = load_names()
    fkeys = {(s.image, s.func) for s in sites}
    cats, callers, callees = classify(fkeys, calls_by_img, images, datarefs)

    def fname(im, f):
        n = names.get(f, '')
        if not n:
            n = next((x[3] for x in SEEDS + action_seeds() if x[0] == f and x[1] == im), '')
        return n

    # data
    data_rows = []
    for n in sorted(wanted):
        img = images[n]
        for cl in cluster(scan_data(img)):
            lo, hi = cl[0][0], cl[-1][0]
            refs = sorted({(im, f) for im, f, a, addr, k in datarefs
                           if (im == n or im == 'main' or n == 'main') and lo - 0x80 <= addr <= hi})
            if all(k == 's16' for a, k, v, m in cl) and not refs:
                continue                       # lone halfwords nobody addresses: noise
            data_rows.append((n, lo, hi, cl, refs))

    if '--func' in argv:
        fa = int(opt('--func'), 16)
        for s in sites:
            if s.func == fa:
                print('%-14s 0x%06X use 0x%06X %-22s %12.4f %-10s %-6s %-12s %s' % (
                    s.image, s.site, s.use, s.enc, s.value, s.label, s.conf, s.use_kind, s.axis))
        return

    if opt('--csv'):
        with open(opt('--csv'), 'w', newline='') as fh:
            wr = csv.writer(fh)
            wr.writerow(['image', 'function', 'func_name', 'category', 'cat_src', 'site', 'use_addr', 'encoding',
                         'value', 'label', 'meaning', 'confidence', 'use', 'axis'])
            for s in sites:
                c, src = cats[(s.image, s.func)]
                wr.writerow([s.image, '0x%06X' % s.func, fname(s.image, s.func), c, src, '0x%06X' % s.site,
                             '0x%06X' % s.use, s.enc, ('%g' % s.value), s.label, s.family, s.conf, s.use_kind,
                             s.axis])
    if opt('--funcs'):
        per = collections.defaultdict(list)
        for s in sites:
            per[(s.image, s.func)].append(s)
        with open(opt('--funcs'), 'w', newline='') as fh:
            wr = csv.writer(fh)
            wr.writerow(['image', 'function', 'func_name', 'category', 'cat_src', 'sites', 'labels', 'docs'])
            for k in sorted(per, key=lambda k: (-len(per[k]), k)):
                c, src = cats[k]
                labs = collections.Counter(s.label for s in per[k])
                wr.writerow([k[0], '0x%06X' % k[1], fname(*k), c, src, len(per[k]),
                             ' '.join('%s×%d' % (l, n) for l, n in labs.most_common()),
                             ' '.join(sorted(docs.get(k[1], ())))])
    if opt('--data'):
        with open(opt('--data'), 'w', newline='') as fh:
            wr = csv.writer(fh)
            wr.writerow(['image', 'start', 'end', 'count', 'values', 'referenced_by'])
            for n, lo, hi, cl, refs in data_rows:
                wr.writerow([n, '0x%06X' % lo, '0x%06X' % hi, len(cl),
                             ' '.join('%s:%s=%g' % (k, m[0] if m else '?', v) for a, k, v, m in cl),
                             ' '.join('%s:0x%06X' % r for r in refs)])
    if '--quiet' in argv:
        return
    # summary
    print('sites %d in %d functions' % (len(sites), len(fkeys)))
    by_img = collections.Counter(s.image for s in sites)
    fn_img = collections.Counter(k[0] for k in fkeys)
    for im in sorted(by_img):
        print('  %-20s %5d sites %4d functions' % (im, by_img[im], fn_img[im]))
    print('\nby category (functions / sites):')
    cs = collections.Counter()
    cf = collections.Counter()
    for k in fkeys:
        cf[cats[k][0]] += 1
    for s in sites:
        cs[cats[(s.image, s.func)][0]] += 1
    for c in CATS:
        if cf[c]:
            print('  %-22s %4d %5d' % (c, cf[c], cs[c]))
    print('\nby label (top 40):')
    for (lab), n in collections.Counter(s.label for s in sites).most_common(40):
        print('  %-12s %5d' % (lab, n))
    print('\nby encoding:')
    for e, n in collections.Counter(s.enc.split(' (')[0] for s in sites).most_common():
        print('  %-22s %5d' % (e, n))
    print('\nby confidence:', dict(collections.Counter(s.conf for s in sites)))
    print('\ndata clusters: %d' % len(data_rows))
    for n, lo, hi, cl, refs in data_rows[:60]:
        print('  %-14s 0x%06X..0x%06X %3d  %s | refs %s' % (
            n, lo, hi, len(cl), ' '.join('%s=%g' % (k, v) for a, k, v, m in cl[:8]),
            ' '.join('0x%06X' % r[1] for r in refs[:6])))


if __name__ == '__main__':
    main(sys.argv[1:])
