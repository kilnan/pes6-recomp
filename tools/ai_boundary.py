#!/usr/bin/env python3
"""The AI boundary from the measurements (docs/AI_API.md §2-§3).

  tools/ai_boundary.py <map log> <reads file> [--fn 96F290[,C567F0,...]] [--obs] [--verbose]

<map log>    a PES6_AIAPI=map run's log ([aiapi:map] lines: what the watched call changed)
<reads file> a PES6_AIAPI=reads run's PES6_AIAPI_OUT ([aiapi:reads] <guest pc> <context> <R|W> <size> <addr> <count>;
             context = the watched function the access happened in, "out" = none, "stopped" = while one was stopped;
             addr R+0xOFF = a player record's offset, all 23 records together)

--fn with several functions: one decision layer made of several entries (the keeper's, docs/AI_API.md §9): their
changes are added up, and a read in any of their contexts counts as "in".
For every byte the watched call changed: who reads it outside the decision layer (context "out") -> Intent (or a
World output for globals); read only inside -> the decision layer's memory; never read -> written only.
--obs: the observation, i.e. what the decision layer reads (record offsets and global ranges), with counts.
"""
import bisect
import re
import sys
from collections import defaultdict

sys.path.insert(0, __file__.rsplit('/', 1)[0])
from ai_fields import function_starts  # noqa: E402

STARTS = function_starts(('main', 'game'))


def func_of(pc):
    k = bisect.bisect_right(STARTS, pc) - 1
    return f'{STARTS[k]:X}' if k >= 0 else f'{pc:X}'


def load_map(path, fns):
    own, other, ram = defaultdict(int), defaultdict(int), []
    for line in open(path, errors='replace'):
        m = re.match(r'\[aiapi:map\] (\w+) player \+0x([0-9A-F]+) own (\d+) other (\d+)', line)
        if m and m.group(1) in fns:
            o = int(m.group(2), 16)
            own[o] += int(m.group(3))
            other[o] += int(m.group(4))
            continue
        m = re.match(r'\[aiapi:map\] (\w+) ram 0x([0-9A-F]+)\.\.0x([0-9A-F]+) \((\d+) bytes\) calls (\d+)\.\.(\d+)', line)
        if m and m.group(1) in fns:
            ram.append((int(m.group(2), 16), int(m.group(3), 16), int(m.group(6))))
    ram.sort()
    return own, other, ram


def load_reads(path):
    acc = []
    for line in open(path, errors='replace'):
        m = re.match(r'\[aiapi:reads\] ([0-9A-F]+) (\S+) ([RW]) (\d+) (R\+0x[0-9A-F]+|0x[0-9A-F]+) (\d+)', line)
        if not m:
            continue
        fn = func_of(int(m.group(1), 16))
        a = m.group(5)
        rec = a.startswith('R+')
        addr = int(a[4:], 16) if rec else int(a, 16)
        acc.append((fn, m.group(2), m.group(3), int(m.group(4)), rec, addr, int(m.group(6))))
    return acc


def covers(addr, size, byte):
    return addr <= byte < addr + size


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    fn = sys.argv[sys.argv.index('--fn') + 1] if '--fn' in sys.argv else '96F290'
    fns = set(fn.upper().split(','))
    own, other, ram = load_map(sys.argv[1], fns)
    acc = load_reads(sys.argv[2])
    verbose = '--verbose' in sys.argv
    # readers of a record byte / a global byte, by context
    rec_readers = defaultdict(lambda: defaultdict(set))
    glob_readers = defaultdict(lambda: defaultdict(set))
    for f, ctx, rw, size, rec, addr, n in acc:
        if rw != 'R':
            continue
        key = 'in' if ctx.upper() in fns else ('pad' if ctx != 'out' and ctx != 'stopped' else ctx)
        for b in range(addr, addr + size):
            (rec_readers if rec else glob_readers)[b][key].add(f)
    print(f'== {fn}: record bytes it changes (own/other calls) and who reads them')
    for o in sorted(set(own) | set(other)):
        r = rec_readers.get(o, {})
        cls = 'INTENT' if r.get('out') else ('memory' if r.get('in') else 'write-only')
        outs = sorted(r.get('out', ()))
        print(f'+0x{o:03X} own {own.get(o, 0):>7} other {other.get(o, 0):>6}  {cls:10} in {len(r.get("in", ())):>3} '
              f'out {len(outs):>3} pad {len(r.get("pad", ())):>2}' + (f'  out: {" ".join(outs[:12])}' if verbose and outs else ''))
    print(f'== {fn}: other RAM it changes and who reads it')
    for lo, hi, calls in ram:
        if 0x0058E5B0 <= lo < 0x00591A30:
            continue
        ins, outs = set(), set()
        for b in range(lo, hi + 1):
            r = glob_readers.get(b, {})
            ins |= r.get('in', set())
            outs |= r.get('out', set())
        cls = 'WORLD' if outs else ('memory' if ins else 'write-only/unseen')
        print(f'0x{lo:08X}..0x{hi:08X} calls {calls:>7}  {cls:17} in {len(ins):>3} out {len(outs):>3}' +
              (f'  out: {" ".join(sorted(outs)[:12])}' if verbose and outs else ''))
    if '--obs' in sys.argv:
        print(f'== the observation: what {fn} reads')
        recs = defaultdict(int)
        globs = defaultdict(int)
        for f, ctx, rw, size, rec, addr, n in acc:
            if rw == 'R' and ctx.upper() in fns:
                for b in range(addr, addr + size):
                    (recs if rec else globs)[b] += n
        def runs(d):
            ks = sorted(d)
            i = 0
            while i < len(ks):
                j = i
                while j + 1 < len(ks) and ks[j + 1] == ks[j] + 1:
                    j += 1
                yield ks[i], ks[j], max(d[k] for k in ks[i:j + 1])
                i = j + 1
        print('record: ' + ' '.join(f'+0x{a:03X}' + (f'..{b:03X}' if b != a else '') for a, b, _ in runs(recs)))
        for a, b, n in runs(globs):
            print(f'  0x{a:08X}..0x{b:08X} reads {n}')


if __name__ == '__main__':
    main()
