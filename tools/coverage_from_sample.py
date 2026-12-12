#!/usr/bin/env python3
"""Execution coverage of the game's functions from a macOS `sample` call tree (docs/PORT_PLAN.md §4).

    python3 tools/coverage_from_sample.py <sample.txt> [--thread GameThread] [--top 60] [--md out.md]

For every recompiled guest function (img_<module>::func_XXXXXXXX) it sums the samples where the function is on the
game thread's stack (inclusive, counted once per stack even when recursive) and where it is the top recompiled frame
(self). Each function is then marked:
  rewritten   its address appears in recomp/game/*.cpp|h (a rewrite or a named field/function there; approximate);
  documented  its address appears in docs/*.md.
The result is a statistical map: functions shorter than the sampling interval and rarely called may be missing.
"""
import argparse
import collections
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FRAME = re.compile(r'^(?P<indent>[ +!:|]*)(?P<count>\d+) (?P<name>.*?)(?:  \(in [^)]*\))? *(?:\+ \d+)?(?:  \[[^\]]*\])?$')
FUNC = re.compile(r'img_(\w+)::func_([0-9a-f]{8})_0x([0-9a-f]+)')


def thread_block(lines, want):
    start = next((i for i, l in enumerate(lines) if re.match(r'^    \d+ Thread_', l) and want in l), None)
    if start is None:
        sys.exit(f'thread {want!r} not found')
    end = next((i for i in range(start + 1, len(lines)) if re.match(r'^    \d+ Thread_', lines[i]) or not lines[i].strip()),
               len(lines))
    return lines[start + 1:end]


def addresses_in(paths):
    found = set()
    for p in paths:
        try:
            text = open(p, errors='replace').read()
        except OSError:
            continue
        for m in re.finditer(r'0x([0-9A-Fa-f]{5,8})', text):
            found.add(int(m.group(1), 16))
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('sample')
    ap.add_argument('--thread', default='GameThread')
    ap.add_argument('--top', type=int, default=60)
    ap.add_argument('--md')
    a = ap.parse_args()
    lines = open(a.sample, errors='replace').read().splitlines()
    block = thread_block(lines, a.thread)
    total = int(re.match(r'^    (\d+)', next(l for l in lines if re.match(r'^    \d+ Thread_', l) and a.thread in l)).group(1))

    # walk the tree: a node's depth is the position of its count; keep the stack of guest functions above it
    incl = collections.Counter()
    selfc = collections.Counter()
    module = {}
    stack = []  # (depth, guest function or None)
    for line in block:
        m = re.match(r'^([ +!:|]*)(\d+) (.*)$', line)
        if not m:
            continue
        depth, count, name = len(m.group(1)), int(m.group(2)), m.group(3)
        while stack and stack[-1][0] >= depth:
            stack.pop()
        f = FUNC.search(name)
        guest = int(f.group(3), 16) if f else None
        if f:
            module[guest] = f.group(1)
        parent_guests = {g for _, g in stack if g is not None}
        stack.append((depth, guest))
        if guest is not None and guest not in parent_guests:
            incl[guest] += count
        # self (top recompiled frame): count minus the samples of children that are guest functions is not available
        # line by line; approximate with leaves: a guest node whose next line is not deeper
    # self time from the "Sort by top of stack" list
    in_top = False
    for line in lines:
        if line.startswith('Sort by top of stack'):
            in_top = True
            continue
        if in_top:
            m = re.match(r'^\s+(\S.*?)\s+\(in [^)]*\)\s+(\d+)', line)
            if not m:
                if line.strip() == '' and selfc:
                    break
                continue
            f = FUNC.search(m.group(1))
            if f:
                selfc[int(f.group(3), 16)] += int(m.group(2))

    rewritten = addresses_in(glob.glob(os.path.join(ROOT, 'recomp/game/*.cpp')) + glob.glob(os.path.join(ROOT, 'recomp/game/*.h')))
    documented = addresses_in(glob.glob(os.path.join(ROOT, 'docs/*.md')))

    rows = []
    for addr, n in incl.most_common():
        rows.append((addr, module.get(addr, '?'), n, selfc.get(addr, 0), addr in rewritten, addr in documented))
    by_mod = collections.Counter()
    for addr, mod, n, s, rw, dc in rows:
        by_mod[mod] += s
    seen = len(rows)
    rw_n = sum(1 for r in rows if r[4])
    dc_n = sum(1 for r in rows if r[5])
    self_total = sum(selfc.values()) or 1
    self_rw = sum(r[3] for r in rows if r[4])
    self_dc = sum(r[3] for r in rows if r[5] or r[4])
    out = []
    out.append(f'{a.thread}: {total} samples; {seen} guest functions seen on the stack; '
               f'{rw_n} named in recomp/game, {dc_n} in docs')
    out.append(f'self time of guest code: {self_total} samples; in functions named in recomp/game {100*self_rw/self_total:.1f}%, '
               f'named in recomp/game or docs {100*self_dc/self_total:.1f}%')
    out.append('self time by module: ' + ', '.join(f'{m} {100*v/self_total:.1f}%' for m, v in by_mod.most_common(8)))
    out.append('')
    out.append('| function | module | inclusive % | self % | recomp/game | docs |')
    out.append('|---|---|---:|---:|---|---|')
    for addr, mod, n, s, rw, dc in rows[:a.top]:
        out.append(f'| `0x{addr:X}` | {mod} | {100*n/total:.1f} | {100*s/total:.2f} | {"yes" if rw else ""} | {"yes" if dc else ""} |')
    text = '\n'.join(out) + '\n'
    if a.md:
        open(a.md, 'w').write(text)
    print(text)


if __name__ == '__main__':
    main()
