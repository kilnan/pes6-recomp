#!/usr/bin/env python3
"""Check both complete LOGIC matches, installation and per-address coverage.

Run names are relative to work/portcheck-rewrite/runs. Supply the expected
number of distinct addresses in the targeted runs, before adding --all.
With --windows, every selected function must have at least one successful
comparison. Use RUN=ADDR,ADDR to limit a diagnostic window to the versions
that survived. Never mix results for different implementations of a function.
"""
import argparse
from pathlib import Path
import re
import subprocess

RUNS = Path(__file__).resolve().parents[1] / 'work/portcheck-rewrite/runs'
END = re.compile(r'\[rewrite\] end vb(\d+) 0x([0-9A-Fa-f]+) (\w+): calls (\d+)(.*)')
MATCH = re.compile(r', rewritten (\d+), declined (\d+), gate (\d+), resumed (\d+)')
WINDOW = re.compile(r' \| verify: compared (\d+) \(whole RAM (\d+), where both stopped (\d+)\),'
                    r' identical (\d+), different (\d+)')


def records(run):
    log = (RUNS / run / 'log.txt').read_text(errors='replace')
    matches = END.findall(log)
    if not matches or len(matches) != log.count('[rewrite] end '):
        raise SystemExit(f'{run} missing or malformed end records')
    for vb, addr, name, calls, detail in matches:
        yield int(vb), int(addr, 16), name, int(calls), detail


def match(run, reference, limit, focus=None):
    for filename in ('statehash.txt', 'scenes.txt'):
        expected = RUNS / reference / filename
        if not expected.stat().st_size:
            raise SystemExit(f'Empty reference {expected}')
        if subprocess.run(['cmp', expected, RUNS / run / filename]).returncode:
            raise SystemExit(f'{run} DIVERSO against {reference}')
    result = {}
    for vb, addr, name, calls, detail in records(run):
        if focus is not None and addr not in focus:
            continue
        counters = MATCH.match(detail)
        if vb != limit or not counters or addr in result:
            raise SystemExit(f'{run} unexpected end record for {addr:06X} at {vb}')
        values = tuple(map(int, counters.groups()))
        if not calls or not values[0] or calls != sum(values):
            raise SystemExit(f'{run} {addr:06X} {name} has {calls} calls{detail}')
        result[addr] = (name, calls, *values)
    print(f'{run} IDENTICO against {reference}, {len(result)} selected addresses with rewrites')
    return result


def windows(specs, selection):
    best = {}
    for spec in specs:
        run, _, subset = spec.partition('=')
        wanted = {int(a, 16) for a in subset.split(',')} if subset else set(selection)
        found = set()
        for vb, addr, name, calls, detail in records(run):
            if addr not in wanted:
                continue
            check = WINDOW.match(detail)
            if addr not in selection or name != selection[addr][0] or not check or addr in found:
                raise SystemExit(f'{run} unexpected verification record for {addr:06X}')
            found.add(addr)
            compared, whole, stopped, identical, different = map(int, check.groups())
            if different or compared != identical or compared > calls:
                raise SystemExit(f'{run} {addr:06X} DIVERSO at or before vb{vb}{detail}')
            if compared and (addr not in best or compared > best[addr][0]):
                best[addr] = (compared, whole, stopped, run)
        if not found or (subset and found != wanted):
            raise SystemExit(f'{spec} missing requested verification records')
    if specs and selection.keys() != best.keys():
        missing = ' '.join(f'{a:06X}' for a in sorted(selection.keys() - best.keys()))
        raise SystemExit(f'No differential coverage for {missing}')
    return best


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('human')
    parser.add_argument('cpu')
    parser.add_argument('--expect', type=int, required=True, help='expected targeted address count')
    parser.add_argument('--all', nargs=2, metavar=('HUMAN', 'CPU'), help='also check the two full registry runs')
    parser.add_argument('--windows', nargs='+', default=[], metavar='RUN[=HEX,...]')
    args = parser.parse_args()
    human = match(args.human, 'c2_crossref', 32000)
    cpu = match(args.cpu, 'wz_default3', 62000)
    if len(human) != args.expect or human.keys() != cpu.keys():
        raise SystemExit('Check selection size and installed addresses on both pads')
    if args.all:
        for run, ref, vb, target in [(args.all[0], 'c2_crossref', 32000, human),
                                     (args.all[1], 'wz_default3', 62000, cpu)]:
            if match(run, ref, vb, target) != target:
                raise SystemExit(f'{run} selected end counters differ from the targeted match')
    verified = windows(args.windows, human)
    print('address\tname\thuman calls/rewritten\tCPU calls/rewritten\tidentical\twhole RAM\tboth stopped\twindow')
    for addr, (name, calls, done, *_) in sorted(human.items()):
        other, cpu_calls, cpu_done, *_ = cpu[addr]
        if name != other:
            raise SystemExit(f'Different function names at {addr:06X}')
        print(f'{addr:06X}', name, f'{calls}/{done}', f'{cpu_calls}/{cpu_done}',
              *verified.get(addr, ('-',) * 4), sep='\t')
    if verified:
        print(sum(row[0] for row in verified.values()), 'identical comparisons in one window per address')


if __name__ == '__main__':
    main()
