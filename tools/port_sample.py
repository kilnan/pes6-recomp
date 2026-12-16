#!/usr/bin/env python3
"""CPU shares and EE rewrite coverage from the call tree of macOS sample.

Usage: python3 tools/port_sample.py work/codex/prof/sample.txt --log work/codex/prof/log --catalog work/codex/prof/catalog.tsv
Match the catalog by image and address, or a registered C++ name. Generic
wrappers may have lost their slot to a tail call. Report them separately.
A stack contributes once to inclusive coverage, including across recursive calls.
"""
import argparse
from collections import Counter
import csv
from functools import lru_cache
from pathlib import Path
import re

FRAME = re.compile(r'^([ +!:|]*)(\d+) (.+)$')
GUEST = re.compile(r'img_(\w+)::func_[\da-fA-F]+_0x([\da-fA-F]+)')
WAIT = re.compile(r'swtch_pri|cthread_yield|start_wqthread|_pthread_cond_wait|__psynch_|__semwait|__ulock_wait|mach_msg|semaphore_(?:timed)?wait|__workq_kernreturn|__wait4|__select|kevent|__sigsuspend')
SLOT = re.compile(r'\bslot<(\d+)>')
REG = re.compile(r'\[rewrite\] 0x([0-9a-fA-F]+) (\S+): rewritten(?: when (\S+) is activated)?')
AREAS = [
    ('emulated', 'SPU2', r'[Ss][Pp][Uu]2'),
    ('translated', 'IOP AOT', r'iop_aot|m_(?:audio|cri_adxi|libsd|sdrdrv)::'),
    ('translated', 'VU1 AOT', r'VU1Aot|vu1_aot'),
    ('emulated', 'VU0/VU1', r'VU[01]|Vu[01]'),
    ('emulated', 'IOP / kernel', r'\biop::|Iop|IOP'),
    ('emulated', 'VIF / DMA', r'[Vv][Ii][Ff][01]?|[Dd][Mm][Aa]'),
    ('emulated', 'GS memory', r'GSMem::|GSCpuBackend|GSLocalMemory|GSAddress|gsMemory|GSOffset|texContentHash'),
    ('native', 'renderer', r'FastRenderer|gsFast|gsHw|gs_fast|ownTexture|ownTarget'),
    ('native', 'Metal / driver', r'AGX|IOGPU|Metal|MTL|IOKit|iokit|objc_|QuartzCore'),
    ('emulated', 'GS frontend', r'\bGS::|GSBackend|GifPath|\bGIF'),
    ('native', 'presentation', r'[Pp]resent|[Ff]rameLatch'),
    ('emulated', 'EE / dispatch', r'PS2Runtime|PS2Memory|EeScheduler|[Cc]heckpoint|ps2x|ps2_|dispatchGuest|translateAddress'),
    ('native', 'native objects', r'pes6::native'),
    ('native', 'other host game code', r'pes6::|\bPes6'),
    ('common', 'logging / writes', r'__write_nocancel|cerror_nocancel|_swrite|std::basic_ostream'),
    ('common', 'memory / containers', r'memcpy|memmove|memcmp|memset|bzero|malloc|free|operator (?:new|delete)|vector<|__hash_table|__tree<'),
]
AREAS = [(group,area,re.compile(pattern)) for group,area,pattern in AREAS]


def rows(path):
    with open(path, errors='replace') as f:
        yield from csv.DictReader((line for line in f if not line.startswith('#')), delimiter='\t')


def samples(lines):
    """Emit the exclusive count left after subtracting all direct children."""
    stack = []
    thread = ''
    for line in lines:
        match = FRAME.match(line)
        if not match:
            if thread and (not line.strip() or line.startswith('Total number')):
                break
            continue
        indent, count, name = match.groups()
        if not thread and not name.startswith('Thread_'):
            continue
        depth = len(indent)
        while stack and stack[-1][0] >= depth:
            _, left, leaf = stack.pop()
            if left < 0:
                raise ValueError(f'negative self time for {leaf}')
            if left:
                yield thread, left, [n for _, _, n in stack] + [leaf]
        if name.startswith('Thread_'):
            thread = name
        if stack:
            stack[-1][1] -= int(count)
        stack.append([depth, int(count), name])
    while stack:
        _, left, leaf = stack.pop()
        if left:
            yield thread, left, [n for _, _, n in stack] + [leaf]


def guest(name, slots, symbols):
    m = GUEST.search(name)
    if m:
        return (m[1], int(m[2], 16))
    m = SLOT.search(name) if 'pes6::rewrite' in name else None
    if m:
        return slots[int(m[1])]
    if 'pes6::rewrite' in name:
        for ident in re.findall(r'::(\w+)\(', name):
            if ident in symbols:
                return symbols[ident]
    return None


def classify(leaf, stack):
    if GUEST.search(leaf):
        return 'translated', 'EE'
    if 'pes6::rewrite' in leaf:
        return 'native', 'rewrites (incl. wrappers)'
    if any('__cxa_throw' in x or '_Unwind_' in x for x in stack):
        return 'emulated', 'EE unwind'
    # Native hooks take a PS2Runtime* argument. Classify their owner before
    # matching runtime names anywhere in the demangled signature.
    if leaf.startswith('pes6::native::'):
        return 'native', 'native objects'
    if leaf.startswith('pes6::frameWait::'):
        return 'native', 'other host game code'
    for group,area,pat in AREAS:
        if pat.search(leaf):
            return group,area
    return 'common', 'other'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sample', type=Path)
    parser.add_argument('--catalog', default='docs/rewrite_catalog.tsv')
    parser.add_argument('--log', required=True, type=Path)
    parser.add_argument('--details', action='store_true')
    args = parser.parse_args()
    registrations = REG.findall(args.log.read_text(errors='replace'))
    slots = [(mod or 'main',int(addr,16)) for addr,_,mod in registrations]
    symbols = {name: key for (_,name,_), key in zip(registrations,slots)}
    # Some training_free functions are catalogued as game. Require a matching
    # name and address to change the overlay, never use the address alone.
    active = set()
    for r in rows(args.catalog):
        if r['status'] != 'active':
            continue
        key = (r['module'], int(r['address'],16))
        alias = symbols.get(r['name'])
        active.add(alias if alias and alias[1] == key[1] else key)
    registered = set(slots)
    if registered != active:
        print(f'{len(active-registered)} catalog entries absent, {len(registered-active)} extra registrations')

    @lru_cache(maxsize=65536)
    def identify(frame):
        return guest(frame,slots,symbols)

    names = {(r['module'],int(r['address'],16)):r['name'] for r in rows(Path(__file__).resolve().parents[1]/'docs/function_names.tsv')}
    # Known hot paths which predate function_names.tsv (§7.4 and IOP_AUDIO).
    for pc, label in {
        0x14AAA0: 'Vblank poll', 0x17B6B0: 'World and model draw',
        0x142090: 'Model culling', 0x144CA0: 'DMA queue', 0x146E90: 'Texture transfer',
        0x15B028: 'ADX stereo', 0x1493F0: 'Texture LRU lookup',
        0x149530: 'Texture cache', 0x145D70: 'Texture cache', 0x1454C0: 'Texture cache',
        0x1435B0: 'Model part packet', 0x144470: 'Model part loop',
        0x143EA0: 'Material', 0x13E310: 'Pes6Display_SendFramePacket',
        0x144920: 'VIF packet copy', 0x146CF0: 'Texture bind',
    }.items():
        names.setdefault(('main', pc), label)
    totals, groups, areas, leaves = Counter(), Counter(), Counter(), Counter()
    direct, inclusive = Counter(), Counter()
    with args.sample.open(errors='replace') as f:
        for thread,count,stack in samples(f):
            totals['all'] += count
            leaf = stack[-1]
            if WAIT.search(leaf):
                totals['wait'] += count
                continue
            group,area = classify(leaf,stack)
            groups[group] += count
            areas[group,area] += count
            leaves[area,leaf.split('  (in ')[0][:92]] += count
            if 'GameThread' not in thread:
                continue
            totals['game'] += count
            path = [key for frame in stack if (key := identify(frame))]
            rewritten = leaf.startswith('pes6::rewrite::')
            wrapper = any(frame.startswith('pes6::rewrite::') for frame in stack)
            if not path and not wrapper:
                continue
            totals['under guest'] += count
            for key in set(path):
                inclusive[key] += count
            has_active = any(k in active for k in path)
            if has_active:
                totals['under active'] += count
            if wrapper or any(k in registered for k in path):
                totals['under installed'] += count
            if not (GUEST.search(leaf) or rewritten):
                continue
            totals['guest self'] += count
            if GUEST.search(leaf):
                totals['img self'] += count
                totals['img active self'] += count * (identify(leaf) in active)
                totals['img active inclusive'] += count * has_active
            if has_active:
                totals['active inclusive guest'] += count
            if wrapper or any(k in registered for k in path):
                totals['installed inclusive guest'] += count
            key = identify(leaf)
            if rewritten and key is None:
                # The template dispatcher's slot identifies the wrapper's
                # owner even in common helpers such as Guest::backEdge.
                key = next((identify(f) for f in reversed(stack)
                            if 'pes6::rewrite' in f and identify(f)), None)
            if key in active:
                totals['active self'] += count
            elif rewritten and key is None:
                totals['unattributed rewrite'] += count
            elif key in registered:
                totals['extra self'] += count
            elif key:
                direct[key] += count
            else:
                raise ValueError(leaf)
    n = sum(groups.values())
    if not n or not totals['guest self']:
        raise SystemExit('empty call tree or no symbolized GameThread guest frames')
    print(f'{len(active)} active, {len(slots)} registered. {n} active CPU samples, {totals["wait"]} waiting.')
    for group,num in sorted(groups.items()):
        print(f'| {group} | {num} | {num/n:.2%} |')
        for (g,area),c in areas.most_common():
            if g == group:
                print(f'| · {area} | {c} | {c/n:.2%} |')
    print(dict(totals))
    for k,d in [('img active self','img self'),('img active inclusive','img self'),('active self','guest self'),('active inclusive guest','guest self'),('under active','under guest'),('installed inclusive guest','guest self'),('under installed','under guest')]:
        print(f'{k} / {d}: {totals[k]}/{totals[d]} = {totals[k]/totals[d]:.2%}')
    print('Self under unregistered EE PCs:',sum(direct.values()))
    assert sum(direct.values()) + sum(totals[k] for k in [
        'active self','unattributed rewrite','extra self']) == totals['guest self']
    print('| Module | PC | Function | Self | % guest self | Inclusive (active stack) |')
    print('|---|---|---|---:|---:|---:|')
    for key,c in direct.most_common(30):
        print(f'| {key[0]} | `0x{key[1]:X}` | {names.get(key,"—")} | {c} | {c/totals["guest self"]:.2%} | {inclusive[key]} |')
    if args.details:
        for (area,symbol),count in leaves.most_common(120):
            print(count,area,symbol)


if __name__ == '__main__':
    main()
