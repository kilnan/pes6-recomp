#!/usr/bin/env python3
"""Who references a global address range (docs/AI_API.md §3): static scan of a disassembly (lui + offset / addiu, the
register's last lui in the same function), split by the call census of an AI API map run like tools/ai_fields.py.

  tools/ai_globals.py <log with [aiapi:census] lines> <lo>-<hi>[,<lo>-<hi>...] [--dis main|game] [--list]

Loads, stores and address computations (addiu: a pointer into the range, e.g. a table base) are counted per function.
[I]: a reference through a computed pointer (a table walked with a register) is only seen at its base.
"""
import bisect
import re
import sys

sys.path.insert(0, __file__.rsplit('/', 1)[0])
from ai_fields import ROOT, census, function_starts, LOADS, STORES  # noqa: E402


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    cen = census(sys.argv[1])
    ranges = []
    for r in sys.argv[2].split(','):
        lo, hi = r.split('-')
        ranges.append((int(lo, 16), int(hi, 16)))
    dis = 'game'
    if '--dis' in sys.argv:
        dis = sys.argv[sys.argv.index('--dis') + 1]
    starts = function_starts() if dis == 'game' else []
    fin, fout = {}, {}
    for a, (i, o) in cen.items():
        k = bisect.bisect_right(starts, a) - 1
        if k >= 0:
            fin[starts[k]] = fin.get(starts[k], 0) + i
            fout[starts[k]] = fout.get(starts[k], 0) + o

    def cls(f):
        i, o = fin.get(f, 0), fout.get(f, 0)
        return 'both' if i and o else 'ai' if i else 'exec' if o else 'idle'

    lui = {}
    cur = None
    rx = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\w+)\s+(.*)$')
    hits = {}
    for line in open(f'{ROOT}/work/dis/{dis}.dis'):
        m = rx.match(line)
        if not m:
            continue
        a = int(m.group(1), 16)
        op, args = m.group(2), m.group(3)
        if starts:
            k = bisect.bisect_right(starts, a) - 1
            f = starts[k] if k >= 0 else 0
        else:
            f = 0
        if f != cur:
            cur, lui = f, {}
        parts = [p.strip() for p in args.split(',')]
        if op == 'lui' and len(parts) == 2:
            lui[parts[0]] = int(parts[1], 16) << 16
            continue
        ea, kind = None, None
        mm = re.match(r'(-?\d+)\((\w+)\)', parts[-1]) if parts else None
        if mm and (op in LOADS or op in STORES) and mm.group(2) in lui:
            ea = (lui[mm.group(2)] + int(mm.group(1))) & 0xFFFFFFFF
            kind = 'load' if op in LOADS else 'store'
        elif op == 'addiu' and len(parts) == 3 and parts[1] in lui:
            ea = (lui[parts[1]] + int(parts[2])) & 0xFFFFFFFF
            kind = 'addr'
        if parts and parts[0] in lui and op not in STORES and not (op == 'addiu' and parts[0] == parts[1]):
            # (the destination is overwritten: forget its lui; addiu r,r keeps the pointer in r)
            if op not in ('sw', 'sb', 'sh', 'sd', 'sq', 'swc1'):
                lui.pop(parts[0], None)
        if op == 'addiu' and len(parts) == 3 and parts[0] == parts[1] and ea is not None:
            lui[parts[0]] = ea
        if ea is None:
            continue
        for lo, hi in ranges:
            if lo <= ea < hi:
                hits.setdefault((lo, hi), {}).setdefault(f, {}).setdefault(kind, 0)
                hits[(lo, hi)][f][kind] += 1
    for r in ranges:
        fs = hits.get(r, {})
        groups = {}
        for f, kinds in fs.items():
            groups.setdefault(cls(f) if starts else 'main', []).append((f, kinds))
        print(f'0x{r[0]:08X}..0x{r[1]:08X}: ' + ', '.join(f'{g} {len(v)}' for g, v in sorted(groups.items())))
        if '--list' in sys.argv:
            for g, v in sorted(groups.items()):
                print(f'   {g}: ' + ' '.join(f'{f:X}(' + '/'.join(f'{k}{n}' for k, n in sorted(kd.items())) + ')' for f, kd in v[:30]))


if __name__ == '__main__':
    main()
