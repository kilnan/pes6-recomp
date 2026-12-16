#!/usr/bin/env python3
"""Static recompilation of IOP modules (IRX, MIPS R3000) to C++ (docs/IOP_AUDIO.md §11).

    tools/iop_aot.py [--stats] -o work/iopaot/iop_aot.cpp work/disc/IOP/AUDIO.IRX [work/disc/IOP/LIBSD.IRX ...]

Writes one C++ file with a module provider for each IRX (ABI: ext/PS2Recomp/ps2xIOP/include/ps2x/iop/iop_aot.h). The
output is derived from the game's modules: it stays in work/, like work/gen. Build it with tools/iop_aot.sh.

How the code is made:
- the IRX is relocatable; the code keeps offsets from the load base (B, known at attach). jal/j targets and branch
  targets are labels; ra = B + offset; dynamic jumps (jr, jalr) go through a switch on pc - B;
- the immediates the loader relocates (HI16/LO16) are read from IOP RAM at attach (after the loader wrote them), so the
  generated code uses exactly what the interpreter would execute; attach() also checks every other text word against
  the IRX and refuses the module on any difference;
- the instruction semantics copy the interpreter (ps2xIOP/src/emulator/core/iop_cpu_exec.inl), quirks included
  (jalr with rd = 0 writes ra; ra written before the target register is read);
- loads complete at once: the interpreter's load delay (the value lands after the next instruction) only differs if
  the next instruction reads the loaded register; the generator checks that no such pair exists (--stats lists them)
  and fails if one does;
- each label checks that the instructions up to the next check point (the next label, or the branch and its delay
  slot) fit in what is left of max_instructions; else it returns to the interpreter there. So the code never runs past
  the slice budget or a due DMA completion, exactly as the interpreter, instruction for instruction. Long straight runs
  get a check point (and an entry) every CHECK_EVERY instructions;
- import stubs, syscall, break and unknown words end a segment and go back to the interpreter.
"""
import argparse, re, struct, sys
from pathlib import Path

R_MIPS_32, R_MIPS_26, R_MIPS_HI16, R_MIPS_LO16 = 2, 4, 5, 6
CHECK_EVERY = 8  # instructions between two check points in a straight run
REG = ['zero', 'at', 'v0', 'v1', 'a0', 'a1', 'a2', 'a3', 't0', 't1', 't2', 't3', 't4', 't5', 't6', 't7',
       's0', 's1', 's2', 's3', 's4', 's5', 's6', 's7', 't8', 't9', 'k0', 'k1', 'gp', 'sp', 'fp', 'ra']


def fnv1a(data):
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


class Irx:
    def __init__(self, path):
        self.path = Path(path)
        self.data = d = self.path.read_bytes()
        if d[:4] != b'\x7fELF':
            raise SystemExit(f'{path}: not an ELF')
        self.etype, = struct.unpack_from('<H', d, 16)
        self.entry, phoff, shoff = struct.unpack_from('<III', d, 24)
        phentsize, phnum, shentsize, shnum, shstrndx = struct.unpack_from('<HHHHH', d, 42)
        self.secs = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
        strtab = self.secs[shstrndx]
        self.names = [d[strtab[4] + s[0]:].split(b'\0')[0].decode() for s in self.secs]
        loads = [struct.unpack_from('<8I', d, phoff + i * phentsize) for i in range(phnum)]
        loads = [p for p in loads if p[0] == 1 and p[5]]
        if len(loads) != 1 or loads[0][2] != 0:
            raise SystemExit(f'{path}: expected one PT_LOAD at vaddr 0')
        text = [s for n, s in zip(self.names, self.secs) if n == '.text']
        if len(text) != 1 or text[0][3] != 0:
            raise SystemExit(f'{path}: expected .text at 0')
        self.text_off, self.text_size = text[0][4], text[0][5]
        self.words = list(struct.unpack_from(f'<{self.text_size // 4}I', d, self.text_off))
        # relocations, in file order (the loader's order: HI16s pair with the next LO16)
        self.text_rel = {}      # text offset -> type
        self.ptrs = set()       # R_MIPS_32 values anywhere (jump tables, function pointers)
        self.hilo = []          # full values of HI16/LO16 pairs (addresses the code builds)
        load_off = loads[0][1]
        for n, s in zip(self.names, self.secs):
            if s[1] != 9:  # SHT_REL
                continue
            target = self.names[s[7]]
            pend = []
            for o in range(0, s[5], 8):
                off, info = struct.unpack_from('<II', d, s[4] + o)
                typ = info & 0xFF
                if info >> 8:
                    raise SystemExit(f'{path}: relocation with a symbol')
                word, = struct.unpack_from('<I', d, load_off + off)
                if target == '.text':
                    if off in self.text_rel:
                        raise SystemExit(f'{path}: two relocations at {off:#x}')
                    self.text_rel[off] = typ
                if typ == R_MIPS_32:
                    self.ptrs.add(word)
                elif typ == R_MIPS_HI16:
                    pend.append(word)
                elif typ == R_MIPS_LO16:
                    lo = (word & 0xFFFF) - ((word & 0x8000) << 1)
                    for hw in pend:
                        self.hilo.append(((hw & 0xFFFF) << 16) + lo & 0xFFFFFFFF)
                    pend = []
                elif typ != R_MIPS_26:
                    raise SystemExit(f'{path}: relocation type {typ} at {off:#x}')


def decode(w):
    """(kind, info) for one instruction. kind: 'alu', 'load', 'store', 'branch', 'jump', 'jr', 'stop'."""
    op, rs, rt, rd, sa, fn, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 63, w & 0xFFFF
    return op, rs, rt, rd, sa, fn, imm


class Ins:
    __slots__ = ('off', 'w', 'kind', 'reads', 'writes', 'targets', 'call', 'link')

    def __init__(self, off, w):
        self.off, self.w = off, w
        op, rs, rt, rd, sa, fn, imm = decode(w)
        self.reads, self.writes, self.targets, self.call, self.link = set(), set(), [], False, None
        simm = imm - ((imm & 0x8000) << 1)
        btarget = off + 4 + (simm << 2)
        k = 'stop'
        if op == 0:
            if fn in (0, 2, 3):
                k, self.reads, self.writes = 'alu', {rt}, {rd}
            elif fn in (4, 6, 7):
                k, self.reads, self.writes = 'alu', {rs, rt}, {rd}
            elif fn == 8:
                k, self.reads = 'jr', {rs}
            elif fn == 9:
                k, self.reads, self.writes, self.call = 'jr', {rs}, {rd or 31}, True
                self.link = off + 8
            elif fn in (0x10, 0x12):
                k, self.writes = 'alu', {rd}
            elif fn in (0x11, 0x13):
                k, self.reads = 'alu', {rs}
            elif fn in (0x18, 0x19, 0x1A, 0x1B):
                k, self.reads = 'alu', {rs, rt}
            elif fn in (0x21, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B):
                k, self.reads, self.writes = 'alu', {rs, rt}, {rd}
            # 0x20 add / 0x22 sub (overflow traps), syscall, break: back to the interpreter
        elif op == 1 and rt in (0, 1, 0x10, 0x11):
            k, self.reads, self.targets = 'branch', {rs}, [btarget, off + 8]
            if rt & 0x10:
                self.writes = {31}
                self.link = off + 8
        elif op in (2, 3):
            k = 'jump'
            self.targets = [(w & 0x03FFFFFF) << 2]
            if op == 3:
                self.writes, self.call, self.link = {31}, True, off + 8
        elif op in (4, 5):
            k, self.reads, self.targets = 'branch', {rs, rt}, [btarget, off + 8]
            if op == 4 and rs == rt:  # b: always
                self.targets = [btarget]
        elif op in (6, 7):
            k, self.reads, self.targets = 'branch', {rs}, [btarget, off + 8]
        elif op in (9, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E):
            k, self.reads, self.writes = 'alu', {rs}, {rt}
        elif op == 0x0F:
            k, self.writes = 'alu', {rt}
        elif op in (0x20, 0x21, 0x23, 0x24, 0x25):
            k, self.reads, self.writes = 'load', {rs}, {rt}
        elif op in (0x28, 0x29, 0x2B):
            k, self.reads = 'store', {rs, rt}
        # 0x08 addi (overflow trap), cop0, lwl/lwr/swl/swr and the rest: back to the interpreter
        self.kind = k
        self.reads.discard(0)
        self.writes.discard(0)


class Module:
    def __init__(self, irx, tag):
        self.irx, self.tag = irx, tag
        w = irx.words
        n = len(w)
        # import stub tables (magic 0x41E00000): header 5 words (magic, 0, version, name 8 bytes), then stub pairs
        # `jr ra` + `addiu zero, zero, ordinal` up to a 0,0 pair. Export tables (0x41C00000) are data.
        self.stub = set()
        self.data = set()
        i = 0
        while i < n:
            if w[i] == 0x41E00000 and i + 5 < n:
                j = i + 5
                for k in range(i, j):
                    self.data.add(k * 4)
                while j + 1 < n and not (w[j] == 0 and w[j + 1] == 0):
                    if w[j] != 0x03E00008 or (w[j + 1] >> 16) != 0x2400:
                        raise SystemExit(f'{irx.path}: odd import stub at {j * 4:#x}')
                    self.stub.add(j * 4)
                    self.data.update((j * 4, j * 4 + 4))
                    j += 2
                self.data.update((j * 4, j * 4 + 4))
                i = j + 2
                continue
            if w[i] == 0x41C00000:
                j = i + 5
                for k in range(i, j):
                    self.data.add(k * 4)
                while j < n and w[j] != 0:
                    self.data.add(j * 4)
                    j += 1
                self.data.add(j * 4)
                i = j + 1
                continue
            i += 1
        size = irx.text_size
        intext = lambda a: 0 <= a < size and a % 4 == 0 and a not in self.data
        roots = {irx.entry} | {p for p in irx.ptrs if intext(p)} | {p for p in irx.hilo if intext(p)}
        self.roots = sorted(r for r in roots if intext(r))
        # code reachable from the roots
        self.ins = {}
        labels = set(self.roots)
        todo = list(self.roots)
        while todo:
            a = todo.pop()
            while intext(a) and a not in self.ins:
                ins = Ins(a, w[a // 4])
                self.ins[a] = ins
                if ins.kind == 'stop':
                    labels.add(a + 4)
                    todo.append(a + 4)
                    break
                if ins.kind in ('branch', 'jump', 'jr'):
                    d = Ins(a + 4, w[a // 4 + 1]) if intext(a + 4) else None
                    if d is None or d.kind in ('branch', 'jump', 'jr'):
                        raise SystemExit(f'{irx.path}: no usable delay slot at {a + 4:#x}')
                    self.ins[a + 4] = d
                    for t in ins.targets:
                        if t in self.stub:
                            continue
                        if intext(t):
                            labels.add(t)
                            todo.append(t)
                    if ins.link is not None:
                        labels.add(ins.link)
                        todo.append(ins.link)
                    break
                a += 4
        labels = {l for l in labels if l in self.ins}
        # check points inside long straight runs, every CHECK_EVERY instructions: a run longer than what is left of
        # the slice budget could otherwise never start (a 256-instruction slice), and the interpreter would take it
        for l in sorted(labels):
            a, k = l, 0
            while True:
                ins = self.ins.get(a)
                if ins is None or ins.kind in ('stop', 'branch', 'jump', 'jr'):
                    break
                if k and k % CHECK_EVERY == 0:
                    labels.add(a)
                k += 1
                a += 4
        self.labels = sorted(labels)
        # from every label, the instructions up to the next check point (the next label in straight line, or the
        # end of the segment: a branch and its delay slot). A label only checks that much: the next one checks again.
        self.seglen = {}
        for l in self.labels:
            a, cnt = l, 0
            while True:
                ins = self.ins.get(a)
                if ins is None or ins.kind == 'stop' or (cnt and a in labels):
                    break
                if ins.kind in ('branch', 'jump', 'jr'):
                    cnt += 2
                    break
                cnt += 1
                a += 4
            self.seglen[l] = cnt
        # load-delay hazards: a load whose next executed instruction reads the loaded register
        self.hazards = []
        for a, ins in self.ins.items():
            if ins.kind != 'load' or not ins.writes:
                continue
            r = next(iter(ins.writes))
            prev = self.ins.get(a - 4)
            if prev is not None and prev.kind in ('branch', 'jump', 'jr'):  # a delay slot
                nexts = [t for t in prev.targets if t in self.ins]
            else:
                nexts = [a + 4] if a + 4 in self.ins else []
            for nx in nexts:
                if r in self.ins[nx].reads:
                    self.hazards.append((a, nx, r))

    # ---- C++ ----
    def emit(self, out):
        irx, B = self.irx, 'B'
        rel_index = {off: i for i, off in enumerate(sorted(o for o, t in irx.text_rel.items() if t in (R_MIPS_HI16, R_MIPS_LO16)))}
        lab = set(self.labels)

        def R(r):
            return '0u' if r == 0 else f'r{r}'

        def imm16(a, ins, signed=True):
            """the immediate the interpreter will see (relocated ones come from RAM at attach)"""
            if a in rel_index:
                v = f'g_rel[{rel_index[a]}]'
                return f'(uint32_t)(int32_t)(int16_t){v}' if signed else f'({v} & 0xFFFFu)'
            imm = ins.w & 0xFFFF
            if signed:
                return f'0x{(imm - ((imm & 0x8000) << 1)) & 0xFFFFFFFF:X}u'
            return f'0x{imm:X}u'

        def go(t, stopvar=None):
            """continue at text offset t (static)"""
            pre = f'if ({stopvar}) {{ pc = B + 0x{t:X}u; goto out; }} ' if stopvar else ''
            if t in lab:
                return pre + f'goto L_{t:X};'
            return pre + f'pc = B + 0x{t:X}u; goto out;'

        def body(ins, a, in_delay):
            """C++ for a non-control instruction; returns (code, is_store)"""
            op, rs, rt, rd, sa, fn, imm = decode(ins.w)
            W = lambda r, e: f'{R(r)} = {e};' if r else f'(void)({e});'
            if ins.kind == 'alu':
                if op == 0:
                    s, t = R(rs), R(rt)
                    return {
                        0: W(rd, f'{t} << {sa}'), 2: W(rd, f'{t} >> {sa}'), 3: W(rd, f'(uint32_t)((int32_t){t} >> {sa})'),
                        4: W(rd, f'{t} << ({s} & 31u)'), 6: W(rd, f'{t} >> ({s} & 31u)'),
                        7: W(rd, f'(uint32_t)((int32_t){t} >> ({s} & 31u))'),
                        0x10: W(rd, 'hi'), 0x12: W(rd, 'lo'), 0x11: f'hi = {s};', 0x13: f'lo = {s};',
                        0x18: f'{{ const int64_t m = (int64_t)(int32_t){s} * (int64_t)(int32_t){t}; lo = (uint32_t)m; hi = (uint32_t)((uint64_t)m >> 32); }}',
                        0x19: f'{{ const uint64_t m = (uint64_t){s} * {t}; lo = (uint32_t)m; hi = (uint32_t)(m >> 32); }}',
                        0x1A: f'DIV({s}, {t}, hi, lo);', 0x1B: f'DIVU({s}, {t}, hi, lo);',
                        0x21: W(rd, f'{s} + {t}'), 0x23: W(rd, f'{s} - {t}'), 0x24: W(rd, f'{s} & {t}'),
                        0x25: W(rd, f'{s} | {t}'), 0x26: W(rd, f'{s} ^ {t}'), 0x27: W(rd, f'~({s} | {t})'),
                        0x2A: W(rd, f'(int32_t){s} < (int32_t){t} ? 1u : 0u'), 0x2B: W(rd, f'{s} < {t} ? 1u : 0u'),
                    }[fn], False
                s = R(rs)
                if op == 9:
                    return W(rt, f'{s} + {imm16(a, ins)}'), False
                if op == 0x0A:
                    return W(rt, f'(int32_t){s} < (int32_t){imm16(a, ins)} ? 1u : 0u'), False
                if op == 0x0B:
                    return W(rt, f'{s} < {imm16(a, ins)} ? 1u : 0u'), False
                if op in (0x0C, 0x0D, 0x0E):
                    o = {0x0C: '&', 0x0D: '|', 0x0E: '^'}[op]
                    return W(rt, f'{s} {o} {imm16(a, ins, False)}'), False
                if op == 0x0F:
                    return W(rt, f'{imm16(a, ins, False)} << 16'), False
            addr = f'{R(rs)} + {imm16(a, ins)}'
            if ins.kind == 'load':
                e = {0x20: f'(uint32_t)(int32_t)(int8_t)LB(c, {addr})', 0x24: f'LB(c, {addr})',
                     0x21: f'(uint32_t)(int32_t)(int16_t)LH(c, {addr})', 0x25: f'LH(c, {addr})',
                     0x23: f'LW(c, {addr})'}[op]
                return W(rt, e), False
            if ins.kind == 'store':
                f = {0x28: 'SB', 0x29: 'SH', 0x2B: 'SW'}[op]
                return f'{f}(c, {addr}, {R(rt)}, n)', True
            raise AssertionError(hex(ins.w))

        o = []
        P = o.append
        # Handwritten worker stages share the AOT's registers, instruction
        # budget and imports. Only this verified binary has these offsets.
        worker = len(irx.data) == 66864 and fnv1a(irx.data) == 0x117DCD96CAD6B28F
        entries = {0x94E8, 0x9560, 0x9574, 0x95C8, 0x96CC,
                   0x2F80, 0x2FE8, 0x3134, 0x31F0, 0x3244, 0x3298,
                   0x2DC4, 0x23E4, 0x2A68, 0x2490, 0x25A8,
                   0x2480, 0x2a2c, 0x29d8, 0x2630, 0x26e0, 0x2718, 0x2708, 0x2740, 0x25d8,
                   0x2750, 0x27a0, 0x27f4, 0x284c, 0x2888, 0x28b8, 0x28d4, 0x2918, 0x2984}
        if worker:
            runtime = Path(__file__).resolve().parents[1] / 'recomp/runtime'
            service = (runtime / 'pes6_audio_service.inl').read_text()
            service_entries = {int(pc, 16) for pc in re.findall(r'\bcase (0x[0-9a-fA-F]+):', service)}
            assert (entries | service_entries) <= lab, (entries | service_entries) - lab
            source = (runtime / 'pes6_audio_worker.inl').read_text()
            P(source.replace('#include "pes6_audio_service.inl"', service))
        P(f'namespace {self.tag} {{')
        P(f'constexpr uint32_t kTextSize = 0x{irx.text_size:X}u;')
        words = ', '.join(f'0x{x:08X}u' for x in irx.words)
        P(f'const uint32_t kText[{len(irx.words)}] = {{{words}}};')
        rel = sorted(irx.text_rel.items())
        P(f'const uint32_t kRelOff[{max(1, len(rel))}] = {{{", ".join(f"0x{o_:X}u" for o_, t in rel) or "0"}}};')
        P(f'const uint8_t kRelType[{max(1, len(rel))}] = {{{", ".join(str(t) for o_, t in rel) or "0"}}};')
        P(f'constexpr uint32_t kRelCount = {len(rel)}u;')
        P(f'uint32_t g_rel[{max(1, len(rel_index))}];')
        P('uint32_t g_base = 0;')
        P('bool g_attached = false;')
        P('''
int attach(uint32_t base, const uint8_t *ram)
{
    g_attached = false;
    if (base + kTextSize > 0x200000u)
        return 0;
    uint32_t ri = 0, k = 0;
    for (uint32_t i = 0; i < kTextSize / 4u; ++i)
    {
        uint32_t live;
        std::memcpy(&live, ram + base + i * 4u, 4);
        const uint32_t orig = kText[i];
        const uint32_t off = i * 4u;
        while (k < kRelCount && kRelOff[k] < off)
            ++k;
        const int type = (k < kRelCount && kRelOff[k] == off) ? kRelType[k] : 0;
        if (type == 0 && live != orig)
            return 0;
        if ((type == 5 || type == 6) && (live & 0xFFFF0000u) != (orig & 0xFFFF0000u))
            return 0;
        if (type == 4 && live != ((orig & 0xFC000000u) | ((((orig & 0x03FFFFFFu) << 2) + base) >> 2 & 0x03FFFFFFu)))
            return 0;
        if (type == 2 && live != orig + base)
            return 0;
        if (type == 5 || type == 6)
            g_rel[ri++] = live & 0xFFFFu;
    }
    g_base = base;
    g_attached = true;
    return 1;
}

void detach() { g_attached = false; }

int verify(const uint8_t *ram)
{
    if (!g_attached)
        return 0;
    uint32_t ri = 0, k = 0;
    for (uint32_t i = 0; i < kTextSize / 4u; ++i)
    {
        uint32_t live;
        std::memcpy(&live, ram + g_base + i * 4u, 4);
        const uint32_t off = i * 4u;
        while (k < kRelCount && kRelOff[k] < off)
            ++k;
        const int type = (k < kRelCount && kRelOff[k] == off) ? kRelType[k] : 0;
        if (type == 0 && live != kText[i])
            return 0;
        if ((type == 5 || type == 6) && live != ((kText[i] & 0xFFFF0000u) | g_rel[ri++]))
            return 0;
    }
    return 1;
}
''')
        P('uint64_t run(ps2x_iop_aot_ctx *c)')
        P('{')
        P('    const uint32_t B = g_base;')
        P('    ' + ' '.join(f'uint32_t r{i} = c->gpr[{i}];' for i in range(1, 32)))
        P('    uint32_t hi = c->hi, lo = c->lo;')
        P('    const uint64_t maxN = c->max_instructions;')
        P('    uint64_t n = 0;')
        P('    uint32_t pc = c->pc;')
        P('    bool stop = false;')
        if worker:
            P('    static const bool service = pes6_audio::serviceEnabled();')
            P('    static const bool native = service || pes6_audio::enabled();')
            # One entry per basic block. Keep one copy of the large service dispatch.
            P('    auto stage = [&](unsigned off) __attribute__((noinline)) {')
            P('        static pes6_audio::Counters stats;')
            P('        pes6_audio::Worker w{c, B, n, r1, r2, r3, r4, r5, r6, r7, r8, r9, r16, r17, r18, r19, r21, r22, r29, r31, hi, lo, stats};')
            P('        const unsigned next = service ? w.service(off, r20, r23, r30) : w.step(off);')
            P('        if (service && !next) ++stats.declined;')
            P('        if (next) pc = B + next;')
            P('        return next != 0;')
            P('    };')
        P('dispatch:')
        P('    switch (pc - B)')
        P('    {')
        for l in self.labels:
            P(f'    case 0x{l:X}u: goto L_{l:X};')
        P('    default: goto out;')
        P('    }')
        # straight code in address order
        addrs = sorted(self.ins)
        prev_end = None
        for a in addrs:
            ins = self.ins[a]
            prevI = self.ins.get(a - 4)
            if prevI is not None and prevI.kind in ('branch', 'jump', 'jr') and a not in lab:
                continue  # delay slot: emitted with its branch (and on its own only when something jumps to it)
            if prev_end is not None and prev_end != a:
                P(f'    // gap')
            if a in lab:
                P(f'L_{a:X}: if (n + {self.seglen[a]}u > maxN) {{ pc = B + 0x{a:X}u; goto out; }}')
                if worker and a in entries:
                    P(f'    if (native && stage(0x{a:X}u)) goto dispatch;')
                elif worker and a in service_entries:
                    P(f'    if (service && stage(0x{a:X}u)) goto dispatch;')
            if ins.kind == 'stop':
                P(f'    pc = B + 0x{a:X}u; goto out; // {ins.w:08X}: interpreter')
                prev_end = None
                continue
            if ins.kind in ('alu', 'load', 'store'):
                code, st = body(ins, a, False)
                if st:
                    P(f'    if ({code}) {{ ++n; pc = B + 0x{a + 4:X}u; goto out; }} ++n; // {a:X}')
                else:
                    P(f'    {code} ++n; // {a:X}')
                # falls into the next instruction; if that is not code, back to the interpreter
                if a + 4 not in self.ins:
                    P(f'    pc = B + 0x{a + 4:X}u; goto out;')
                prev_end = a + 4
                continue
            # control transfer + delay slot
            d = self.ins[a + 4]
            op, rs, rt, rd, sa, fn, imm = decode(ins.w)
            if d.kind == 'stop':
                # delay slot the generator does not compile: let the interpreter take the branch too
                P(f'    pc = B + 0x{a:X}u; goto out; // delay slot {d.w:08X}: interpreter')
                prev_end = None
                continue
            dcode, dst = body(d, a + 4, True)
            dline = f'stop = {dcode};' if dst else dcode
            sv = 'stop' if dst else None
            P(f'    {{ // {a:X}')
            if ins.kind == 'branch':
                s, t = R(rs), R(rt)
                if op == 1:
                    if rt & 0x10:
                        P(f'        r31 = B + 0x{a + 8:X}u;')
                    cond = f'(int32_t){s} < 0' if (rt & 1) == 0 else f'(int32_t){s} >= 0'
                else:
                    cond = {4: f'{s} == {t}', 5: f'{s} != {t}', 6: f'(int32_t){s} <= 0', 7: f'(int32_t){s} > 0'}[op]
                tgt = ins.targets[0]
                P(f'        const bool taken = {cond}; ++n;')
                P(f'        {dline} ++n;')
                if len(ins.targets) == 1:
                    P(f'        {go(tgt, sv)}')
                else:
                    P(f'        if (taken) {{ {go(tgt, sv)} }}')
                    P(f'        {go(a + 8, sv)}')
            elif ins.kind == 'jump':
                tgt = ins.targets[0]
                if op == 3:
                    P(f'        r31 = B + 0x{a + 8:X}u;')
                P(f'        ++n; {dline} ++n;')
                if a not in irx.text_rel:
                    P(f'        pc = 0x{(ins.w & 0x03FFFFFF) << 2:X}u; goto out; // not relocated: absolute')
                elif tgt in self.stub or tgt not in self.ins:
                    P(f'        pc = B + 0x{tgt:X}u; goto out;')
                else:
                    P(f'        {go(tgt, sv)}')
            else:  # jr / jalr: ra first, then the target (the interpreter's order)
                if fn == 9:
                    P(f'        r{rd or 31} = B + 0x{a + 8:X}u;')
                P(f'        const uint32_t target = {R(rs)}; ++n;')
                P(f'        {dline} ++n;')
                P(f'        pc = target; {"if (stop) goto out; " if dst else ""}goto dispatch;')
            P('    }')
            prev_end = None
        P('out:')
        P('    ' + ' '.join(f'c->gpr[{i}] = r{i};' for i in range(1, 32)))
        P('    c->hi = hi; c->lo = lo; c->pc = pc; c->executed = n;')
        P('    return n;')
        P('}')
        name = irx.path.name
        P(f'const ps2x_iop_aot_module kModule = {{PS2X_IOP_AOT_ABI, "{name}", {len(irx.data)}u, 0x{fnv1a(irx.data):016X}ull, 0u, kTextSize, attach, detach, verify, run}};')
        P(f'}} // namespace {self.tag}')
        out.write('\n'.join(o) + '\n')


HEADER = r'''// Generated by tools/iop_aot.py from the game's IOP modules: derived from the disc, do not commit or share.
#include "ps2x/iop/iop_aot.h"
#include <cstdint>
#include <cstring>

namespace {
constexpr uint32_t kRam = 0x200000u;
inline uint32_t LB(ps2x_iop_aot_ctx *c, uint32_t a)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if (p < kRam) [[likely]]
        return c->ram[p];
    return c->read8(c->impl, a) & 0xFFu;
}
inline uint32_t LH(ps2x_iop_aot_ctx *c, uint32_t a)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if (p + 1u < kRam) [[likely]]
    {
        uint16_t v;
        std::memcpy(&v, c->ram + p, 2);
        return v;
    }
    return c->read16(c->impl, a) & 0xFFFFu;
}
inline uint32_t LW(ps2x_iop_aot_ctx *c, uint32_t a)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if ((p & 3u) == 0u && p + 3u < kRam) [[likely]]
    {
        uint32_t v;
        std::memcpy(&v, c->ram + p, 4);
        return v;
    }
    return c->read32(c->impl, a);
}
// stores: true when the store left RAM (the caller returns to the interpreter right after it)
inline bool SB(ps2x_iop_aot_ctx *c, uint32_t a, uint32_t v, uint64_t n)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if (p < kRam) [[likely]]
    {
        c->ram[p] = (uint8_t)v;
        c->owned[p] = 1u;
        return false;
    }
    c->write8(c->impl, a, v & 0xFFu, n);
    return true;
}
inline bool SH(ps2x_iop_aot_ctx *c, uint32_t a, uint32_t v, uint64_t n)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if (p + 1u < kRam) [[likely]]
    {
        const uint16_t h = (uint16_t)v;
        std::memcpy(c->ram + p, &h, 2);
        c->owned[p] = 1u;
        c->owned[p + 1u] = 1u;
        return false;
    }
    c->write16(c->impl, a, v & 0xFFFFu, n);
    return true;
}
inline bool SW(ps2x_iop_aot_ctx *c, uint32_t a, uint32_t v, uint64_t n)
{
    const uint32_t p = a & 0x1FFFFFFFu;
    if ((p & 3u) == 0u && p + 3u < kRam) [[likely]]
    {
        std::memcpy(c->ram + p, &v, 4);
        std::memset(c->owned + p, 1, 4);
        return false;
    }
    c->write32(c->impl, a, v, n);
    return true;
}
#define DIV(s, t, hi, lo)                                                                                              \
    do {                                                                                                               \
        const int32_t l_ = (int32_t)(s), r_ = (int32_t)(t);                                                            \
        if (r_ == 0) { lo = l_ >= 0 ? 0xFFFFFFFFu : 1u; hi = (uint32_t)l_; }                                           \
        else if (l_ == INT32_MIN && r_ == -1) { lo = (uint32_t)l_; hi = 0u; }                                          \
        else { lo = (uint32_t)(l_ / r_); hi = (uint32_t)(l_ % r_); }                                                   \
    } while (0)
#define DIVU(s, t, hi, lo)                                                                                             \
    do {                                                                                                               \
        const uint32_t l_ = (s), r_ = (t);                                                                             \
        if (r_ == 0u) { lo = 0xFFFFFFFFu; hi = l_; }                                                                   \
        else { lo = l_ / r_; hi = l_ % r_; }                                                                           \
    } while (0)
} // namespace
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-o', '--output', required=True)
    ap.add_argument('--stats', action='store_true')
    ap.add_argument('irx', nargs='+')
    a = ap.parse_args()
    mods = []
    for i, p in enumerate(a.irx):
        irx = Irx(p)
        tag = 'm_' + ''.join(ch if ch.isalnum() else '_' for ch in Path(p).stem.lower())
        m = Module(irx, tag)
        nstop = sum(1 for x in m.ins.values() if x.kind == 'stop')
        print(f'{Path(p).name}: text {irx.text_size:#x}, {len(m.ins)} instructions reached '
              f'({len(m.ins) * 4 * 100 // irx.text_size}% of the text), {len(m.labels)} labels, {len(m.roots)} roots, '
              f'{len(m.stub)} import stubs, {nstop} left to the interpreter, {len(m.hazards)} load-delay hazards')
        if a.stats:
            for x in sorted(m.ins.values(), key=lambda x: x.off):
                if x.kind == 'stop':
                    print(f'  interpreter: {x.off:#x} {x.w:08x}')
            for h in m.hazards:
                print(f'  hazard: load {h[0]:#x} -> {h[1]:#x} reads {REG[h[2]]}')
        if m.hazards:
            raise SystemExit(f'{p}: load-delay hazards, the generated code would differ from the interpreter')
        mods.append(m)
    with open(a.output + '.tmp', 'w') as f:
        f.write(HEADER)
        for m in mods:
            m.emit(f)
        f.write('\nextern "C" __attribute__((visibility("default"))) const ps2x_iop_aot_module *const *'
                'ps2x_iop_aot_modules(uint32_t *count)\n{\n')
        f.write('    static const ps2x_iop_aot_module *const list[] = {' + ', '.join(f'&{m.tag}::kModule' for m in mods) + '};\n')
        f.write(f'    *count = {len(mods)}u;\n    return list;\n}}\n')
    Path(a.output + '.tmp').replace(a.output)
    print(f'wrote {a.output}')


if __name__ == '__main__':
    main()
