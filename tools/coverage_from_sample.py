#!/usr/bin/env python3
"""Execution coverage of the game's functions from a macOS `sample` call tree (docs/PORT_PLAN.md §4).

    python3 tools/coverage_from_sample.py <sample.txt> [--thread GameThread] [--top 60] [--md out.md]
    python3 tools/coverage_from_sample.py <sample.txt> --tree 0.5 [--names]   # guest-only call tree, nodes >= 0.5%
    python3 tools/coverage_from_sample.py <sample.txt> --context 400 [--by self|incl]
        # the N heaviest functions still without a name, each with its unit (ext/pes6decomp), top callers and callees:
        # the input of a naming round (docs/FRAME_MAP.md)

For every recompiled guest function (img_<module>::func_XXXXXXXX) it sums the samples where the function is on the
game thread's stack (inclusive, counted once per stack even when recursive) and where it is the top recompiled frame
(self). Each function is then marked:
  rewritten   its address appears in recomp/game/*.cpp|h (a rewrite or a named field/function there; approximate);
  documented  its address appears in docs/*.md or has a row in docs/function_names.tsv.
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


def table_names():
    """address -> (name, role) from docs/function_names.tsv"""
    names = {}
    path = os.path.join(ROOT, 'docs/function_names.tsv')
    if os.path.exists(path):
        for line in open(path, errors='replace'):
            c = line.rstrip('\n').split('\t')
            if len(c) >= 5 and c[0].startswith('0x'):
                names[int(c[0], 16)] = (c[2], c[4])
    return names


def first_mentions():
    """address -> (file, text): its name and role in docs/function_names.tsv, else the shortest line of docs/*.md or
    recomp/game/*.cpp that mentions it"""
    best = {}
    for p in sorted(glob.glob(os.path.join(ROOT, 'docs/*.md')) + glob.glob(os.path.join(ROOT, 'recomp/game/*.cpp'))):
        for line in open(p, errors='replace'):
            for m in re.finditer(r'0x([0-9A-Fa-f]{5,8})', line):
                addr = int(m.group(1), 16)
                text = ' '.join(line.split())
                if addr not in best or len(text) < len(best[addr][1]):
                    best[addr] = (os.path.basename(p), text)
    for addr, (name, role) in table_names().items():
        best[addr] = ('names', f'{name}: {role}')
    return best


def print_tree(tree, total, module, threshold, names):
    # a guest frame's samples are counted once per sample line; nested identical frames of the same function in a
    # path (recursion through host code) stay separate nodes
    mentions = first_mentions() if names else {}
    children = collections.defaultdict(list)
    for path, n in tree.items():
        children[path[:-1]].append((n, path))

    def walk(path, depth):
        for n, child in sorted(children[path], reverse=True):
            pct = 100 * n / total
            if pct < threshold:
                continue
            addr = child[-1]
            note = ''
            if names and addr in mentions:
                f, t = mentions[addr]
                note = f'   [{f}] {t[:110]}'
            print(f'{"  " * depth}{pct:5.1f}  0x{addr:X} {module.get(addr, "?")}{note}')
            walk(child, depth + 1)
    walk((), 0)


def print_context(incl, selfc, edges, module, total, known, n, by):
    import bisect
    units, syms = [], {}
    cfg = os.path.join(ROOT, 'ext/pes6decomp/config')
    if os.path.exists(os.path.join(cfg, 'units.txt')):
        for line in open(os.path.join(cfg, 'units.txt')):
            m = re.match(r'([0-9a-f]{8})\s+(\S+)', line)
            if m:
                units.append((int(m.group(1), 16), m.group(2)))
        for line in open(os.path.join(cfg, 'symbol_addrs.txt')):
            m = re.match(r'\s*(\w+)\s*=\s*0x([0-9A-Fa-f]+);', line)
            if m:
                syms[int(m.group(2), 16)] = m.group(1)
    units.sort()
    starts = [u[0] for u in units]
    mentions = first_mentions()
    callers, callees = collections.defaultdict(list), collections.defaultdict(list)
    for (p, c), k in edges.items():
        callers[c].append((k, p))
        callees[p].append((k, c))

    def label(x):
        if x in syms:
            return f'0x{x:X} {syms[x]}'
        if x in mentions:
            return f'0x{x:X} [{mentions[x][1][:70]}]'
        return f'0x{x:X}'
    weight = selfc if by == 'self' else incl
    todo = [x for x, _ in weight.most_common() if x not in known][:n]
    for x in todo:
        unit = units[bisect.bisect_right(starts, x) - 1][1] if x < 0x400000 and units else 'overlay ' + module.get(x, '?')
        head = (f'## 0x{x:X}  module={module.get(x, "?")} unit={unit} incl={100 * incl[x] / total:.2f}% '
                f'self={100 * selfc.get(x, 0) / total:.2f}%')
        if x in syms:
            head += f' decomp_name={syms[x]}'
        print(head)
        print('  callers: ' + '; '.join(f'{label(p)} ({100 * k / total:.2f}%)' for k, p in sorted(callers[x], reverse=True)[:4]))
        print('  callees: ' + '; '.join(f'{label(c)} ({100 * k / total:.2f}%)' for k, c in sorted(callees[x], reverse=True)[:6]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('sample')
    ap.add_argument('--thread', default='GameThread')
    ap.add_argument('--top', type=int, default=60)
    ap.add_argument('--md')
    ap.add_argument('--tree', type=float, help='print the guest-only call tree, nodes at or above this inclusive %%')
    ap.add_argument('--names', action='store_true', help='with --tree: append the first docs line naming each address')
    ap.add_argument('--context', type=int, help='print naming context for the N heaviest unnamed functions')
    ap.add_argument('--by', choices=('self', 'incl'), default='self', help='with --context: order by self or inclusive time')
    a = ap.parse_args()
    lines = open(a.sample, errors='replace').read().splitlines()
    block = thread_block(lines, a.thread)
    total = int(re.match(r'^    (\d+)', next(l for l in lines if re.match(r'^    \d+ Thread_', l) and a.thread in l)).group(1))

    # walk the tree: a node's depth is the position of its count; keep the stack of guest functions above it
    incl = collections.Counter()
    selfc = collections.Counter()
    module = {}
    stack = []  # (depth, guest function or None)
    tree = collections.Counter()  # path of guest functions (tuple) -> samples
    edges = collections.Counter()  # (nearest guest caller, guest callee) -> samples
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
        if guest is not None:
            tree[tuple(g for _, g in stack if g is not None)] += count
            parent = next((g for _, g in reversed(stack[:-1]) if g is not None), None)
            if parent is not None and parent != guest:
                edges[(parent, guest)] += count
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

    if a.tree is not None:
        print_tree(tree, total, module, a.tree, a.names)
        return

    rewritten = addresses_in(glob.glob(os.path.join(ROOT, 'recomp/game/*.cpp')) + glob.glob(os.path.join(ROOT, 'recomp/game/*.h')))
    if a.context:
        known = rewritten | addresses_in(glob.glob(os.path.join(ROOT, 'docs/*.md'))) | set(table_names())
        print_context(incl, selfc, edges, module, total, known, a.context, a.by)
        return
    documented = addresses_in(glob.glob(os.path.join(ROOT, 'docs/*.md'))) | set(table_names())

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
