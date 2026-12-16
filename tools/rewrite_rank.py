#!/usr/bin/env python3
"""Rank uninstalled match logic in a macOS sample, including zero-self callers.

Use the log paired with the sample for slot decoding. A later registry can
exclude work already completed without changing the historical sample.
"""
import argparse
from collections import Counter
import csv
from functools import lru_cache
from pathlib import Path
import sys

from port_sample import GUEST, REG, WAIT, guest, rows, samples

# Inferred from FRAME_MAP, GAME_ANIM_MAP, GAME_HUD and the callers in the
# match sample. Keep resident code on an allowlist. Exclude generic menu task
# walkers, shared math/SDK, light packing, model effects, audio and file code.
RESIDENT = (
    (0x129AD0, 0x12A690), (0x130370, 0x132A20), (0x1A3500, 0x1A5000),
    (0x207360, 0x209F00), (0x270000, 0x2A0000), (0x2BD800, 0x2C8000),
)
EXTRA = {0x1A54C0, 0x1A5F20, 0x1AFD80, 0x1B97C0, 0x1BDB10, 0x1F8860,
         0x20E3A0, 0x20F2F0, 0x210C10, 0x2AE670, 0x2D55B0, 0x2D5850,
         0x2D5870, 0x2D58A0, 0x2DCA30, 0x30DCC0, 0x30FE30}


def logic(key, name):
    image, pc = key
    if name.startswith(('Pes6Draw', 'Pes6Model', 'Pes6Sound', 'Pes6File',
                        'Pes6Tex', 'Pes6Stadium', 'Pes6Light', 'Pes6Effect')):
        return False
    if image == 'main':
        return pc in EXTRA or any(lo <= pc < hi for lo, hi in RESIDENT)
    return image in ('game', 'training_free')


def registrations(path):
    return [((image or 'main', int(pc, 16)), name)
            for pc, name, image in REG.findall(path.read_text(errors='replace'))]


def catalog_key(row):
    image, pc = row['module'], int(row['address'], 16)
    # harvest_rewrite_names uses 'game' for both overlays. Use the range
    # reported for training_free by the match log.
    if image == 'game' and 0x8F6000 <= pc < 0x92ED80:
        image = 'training_free'
    return image, pc


def rank(sample, log, catalog, registry, coverage=None):
    registered = registrations(log)
    slots = [key for key, _ in registered]
    symbols = {name: key for key, name in registered}
    installed = set(slots)
    if registry:
        current = registrations(registry)
        installed.update(key for key, _ in current)
    active = {catalog_key(r) for r in rows(catalog) if r['status'] == 'active'}
    names = {catalog_key(r): r['name']
             for r in rows(Path(__file__).resolve().parents[1] / 'docs/function_names.tsv')}

    @lru_cache(maxsize=65536)
    def identify(frame):
        return guest(frame, slots, symbols)

    own, inclusive = Counter(), Counter()
    with sample.open(errors='replace') as source:
        for thread, count, stack in samples(source):
            if 'GameThread' not in thread or WAIT.search(stack[-1]):
                continue
            leaf = stack[-1]
            owner = identify(leaf)
            path = set(map(identify, stack)) - {None}
            rewritten = leaf.startswith('pes6::rewrite::')
            if rewritten and owner is None:
                # Common helpers belong to the innermost matching rewrite slot.
                owner = next((identify(f) for f in reversed(stack)
                              if 'pes6::rewrite' in f and identify(f)), None)
            if owner and (GUEST.search(leaf) or rewritten):
                own[owner] += count
                if coverage is not None and logic(owner, names.get(owner, '')):
                    coverage['leaves'] += count
                    coverage['self'] += count * (owner in active)
                    coverage['inclusive'] += count * bool(path & active)
            for key in path:
                inclusive[key] += count
    for key in inclusive.keys() - active - installed:
        name = names.get(key, '')
        if logic(key, name):
            yield (*key, name, own[key], inclusive[key])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sample', type=Path)
    parser.add_argument('--log', required=True, type=Path)
    parser.add_argument('--catalog', default='docs/rewrite_catalog.tsv')
    parser.add_argument('--registry', type=Path, help='later all log, for exclusions only')
    parser.add_argument('--order', choices=('self', 'inclusive'), default='self')
    parser.add_argument('--logic-coverage', action='store_true',
                        help='also report active catalog shares for match logic leaves on stderr')
    args = parser.parse_args()
    coverage = Counter() if args.logic_coverage else None
    data = list(rank(args.sample, args.log, args.catalog, args.registry, coverage))
    if coverage is not None:
        total = coverage['leaves']
        if not total:
            raise SystemExit('No symbolized match logic leaves')
        for metric in ('self', 'inclusive'):
            n = coverage[metric]
            print(f'Logic leaves, {metric}: {n}/{total} = {n/total:.2%}', file=sys.stderr)

    def order(i, j):
        return sorted(data, key=lambda row: (-row[i], -row[j], row[:2]))

    by_self, by_inclusive = order(3, 4), order(4, 3)
    ranks = [{row: i for i, row in enumerate(seq, 1)} for seq in (by_self, by_inclusive)]
    out = csv.writer(sys.stdout, delimiter='\t', lineterminator='\n')
    out.writerow(['module', 'address', 'name', 'self', 'inclusive', 'self_rank', 'inclusive_rank'])
    for row in by_self if args.order == 'self' else by_inclusive:
        out.writerow([row[0], f'0x{row[1]:06X}', *row[2:], *(r[row] for r in ranks)])


if __name__ == '__main__':
    main()
