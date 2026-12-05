#!/usr/bin/env python3
"""Who reads / writes a struct offset (docs/AI_API.md §3): static scan of game.ovl's disassembly, split by the dynamic
call census of an AI API map run (PES6_AIAPI=map PES6_AIAPI_CENSUS=lo-hi: [aiapi:census] <addr> in <n> out <m>).

  tools/ai_fields.py <log with [aiapi:census] lines> <hex offset>[,<hex offset>...] [--stores] [--list]

For each offset: the functions of game.ovl with a load (or, --stores, a store) of OFF(base) (base not sp/gp), grouped as
  ai    dispatched only inside the watched calls (the decision layer's call tree)
  exec  dispatched only outside them
  both  dispatched inside and outside
  idle  never dispatched in the run
The offset is matched on any base register, so other structs with a field at the same offset show up too: [I], a lead
to read, not a proof.
"""
import bisect
import re
import sys

ROOT = __file__.rsplit('/tools/', 1)[0]
LOADS = {'lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld', 'lq', 'lwc1', 'ldl', 'ldr', 'lwl', 'lwr'}
STORES = {'sb', 'sh', 'sw', 'sd', 'sq', 'swc1', 'sdl', 'sdr', 'swl', 'swr'}


def function_starts(images=('game',)):
    starts = set()
    for line in (l for im in images for l in open(f'{ROOT}/work/gen/{im}/src/{im}_entries.cpp')):
        m = re.search(r'func_([0-9a-f]{8})_', line)
        if m:
            starts.add(int(m.group(1), 16))
    return sorted(starts)


def census(path):
    c = {}
    for line in open(path, errors='replace'):
        m = re.match(r'\[aiapi:census\] ([0-9A-F]+) in (\d+) out (\d+)', line)
        if m:
            c[int(m.group(1), 16)] = (int(m.group(2)), int(m.group(3)))
    return c


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    cen = census(sys.argv[1])
    offs = [int(x, 16) for x in sys.argv[2].split(',')]
    ops = STORES if '--stores' in sys.argv else LOADS
    starts = function_starts()
    # a function's class: by the dispatches of its entry (labels inside it count for it too)
    fin, fout = {}, {}
    for a, (i, o) in cen.items():
        k = bisect.bisect_right(starts, a) - 1
        if k >= 0:
            f = starts[k]
            fin[f] = fin.get(f, 0) + i
            fout[f] = fout.get(f, 0) + o

    def cls(f):
        i, o = fin.get(f, 0), fout.get(f, 0)
        return 'both' if i and o else 'ai' if i else 'exec' if o else 'idle'

    hits = {o: {} for o in offs}
    ops_seen = {}
    rx = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\w+)\s+([^,]+),(-?\d+)\((\w+)\)')
    for line in open(f'{ROOT}/work/dis/game.dis'):
        m = rx.match(line)
        if not m or m.group(2) not in ops:
            continue
        off, base = int(m.group(4)), m.group(5)
        if off not in hits or base in ('sp', 'gp'):
            continue
        a = int(m.group(1), 16)
        k = bisect.bisect_right(starts, a) - 1
        f = starts[k] if k >= 0 else 0
        hits[off].setdefault(f, []).append(a)
        ops_seen.setdefault(off, {}).setdefault(m.group(2), 0)
        ops_seen[off][m.group(2)] += 1
    for o in offs:
        groups = {'ai': [], 'exec': [], 'both': [], 'idle': []}
        for f, sites in sorted(hits[o].items()):
            groups[cls(f)].append((f, len(sites)))
        kinds = ' '.join(f'{k}:{n}' for k, n in sorted(ops_seen.get(o, {}).items()))
        print(f'+0x{o:03X} {"stores" if ops is STORES else "loads"}: ' + ', '.join(f'{g} {len(v)}' for g, v in groups.items()) + f'  [{kinds}]')
        if '--list' in sys.argv:
            for g in ('ai', 'both', 'exec'):
                if groups[g]:
                    print(f'   {g}: ' + ' '.join(f'{f:X}({n})' for f, n in groups[g][:40]) + (' ...' if len(groups[g]) > 40 else ''))


if __name__ == '__main__':
    main()
