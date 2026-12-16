#!/usr/bin/env python3
"""Bisect a divergent LOGIC prefix by guest address. A clean prefix still needs both full matches.

Example with a diagnostic binary that registers the parked lots:
    python3 tools/rewrite_bisect.py c12 test21 w21 --until 6700
Use explicit addresses to retest a subset, or a comma-separated list of lots.
A failing pair with two clean halves is reported as an interaction.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
RUNS = ROOT / 'work/portcheck-rewrite/runs'


def selection(items):
    addresses = []
    for item in items.split(','):
        if re.fullmatch('w[0-9]{2}', item):
            source = (ROOT / 'recomp/game' / f'game_{item}.cpp').read_text()
            matches = re.findall(r'^\s*\w+\("Pes6\w+",\s*0x([0-9A-Fa-f]+),', source, re.M)
            if not matches:
                raise ValueError(f'No registrations found in {item}')
            addresses.extend(int(m, 16) for m in matches)
        else:
            addresses.append(int(item, 16))
    return list(dict.fromkeys(addresses))


def check_machine():
    ps = subprocess.check_output(['ps', 'aux'], text=True, errors='replace')
    if 'MacOS/pes6-game' in ps:
        raise SystemExit('Game in use')
    subprocess.run(['df', '-h', str(Path.home())], check=True)
    if shutil.disk_usage(ROOT).free < 6 * 1024**3:
        raise SystemExit('Less than 6 GiB free')


def run(args, label, addresses):
    check_machine()
    name = f'{args.prefix}_{label}'
    dest = RUNS / name
    if dest.exists() or dest.is_symlink():
        raise SystemExit(f'Run {name} already exists, use a fresh prefix')
    pad = 'cpu_vs_cpu' if args.cpu else 'match_cross_long'
    reference = RUNS / ('wz_default3' if args.cpu else 'c2_crossref')
    env = dict(os.environ, JOBS='2', T=str(args.timeout), LOGIC='1', PES6_REPLAY_SKIP='1',
               EXIT_VB=str(args.until), BIN=str(args.binary), PAD=f'work/native/pads/{pad}.txt')
    entries = ','.join(f'{a:X}' for a in addresses)
    print(name, entries, flush=True)
    # rewrite_run.sh owns the slot, watchdog, private card and emulator group.
    result = subprocess.run(['tools/rewrite_run.sh', name, f'PES6_REWRITE={entries}'], cwd=ROOT, env=env)
    if result.returncode:
        raise SystemExit(f'{name} did not complete. Inspect its log before narrowing the selection.')
    report = (dest / 'rewrite.txt').read_text(errors='replace')
    hits = {int(a, 16): int(c) for a, c in re.findall(r'\[rewrite\] end vb\d+ 0x(\w+) \w+: calls (\d+)', report)}
    missing = set(addresses) - hits.keys()
    if missing:
        raise SystemExit('Missing end records for ' + ','.join(map(hex, missing)))
    print('No calls in prefix', [hex(a) for a in addresses if not hits[a]], flush=True)
    observed = (dest / 'statehash.txt').read_bytes().splitlines(keepends=True)
    expected = (reference / 'statehash.txt').read_bytes().splitlines(keepends=True)
    if not observed or len(observed) > len(expected):
        raise SystemExit('Bad prefix length')
    for have, want in zip(observed, expected):
        if have != want:
            print(name, 'DIVERSO', want.split()[1].decode(), flush=True)
            return True
    print(name, 'IDENTICO prefix', len(observed), flush=True)
    return False


def bisect(args, label, addresses):
    if not run(args, label, addresses):
        return False
    if len(addresses) == 1:
        print(f'Culprit 0x{addresses[0]:X}', flush=True)
    else:
        mid = len(addresses) // 2
        left = bisect(args, label + 'l', addresses[:mid])
        right = bisect(args, label + 'r', addresses[mid:])
        if not (left or right):
            print('Interaction in', label, flush=True)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('snapshot')
    parser.add_argument('prefix')
    parser.add_argument('selection')
    parser.add_argument('--cpu', action='store_true')
    parser.add_argument('--until', type=int, default=6700)
    parser.add_argument('--timeout', type=int, default=3600)
    args = parser.parse_args()
    if not all(re.fullmatch(r'[A-Za-z0-9_-]+', x) for x in (args.snapshot, args.prefix)):
        parser.error('Invalid snapshot or run prefix')
    if not 50 < args.until <= (62000 if args.cpu else 32000) or args.timeout < 1:
        parser.error('Invalid prefix length or timeout')
    args.binary = ROOT / 'work/binsnap' / f'pes6_headless_{args.snapshot}'
    bisect(args, 'root', selection(args.selection))


if __name__ == '__main__':
    main()
