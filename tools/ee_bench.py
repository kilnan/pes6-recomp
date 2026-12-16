#!/usr/bin/env python3
r"""Measure a fixed scene-8 window and report exclusive EE sample counts.

Example (from the repository root, after a private harness build)
  LOGIC=1 EXIT_VB=6700 PES6_REPLAY_SKIP=1 PAD=work/native/pads/match_cross_long.txt \
    BIN="$PWD/work/harness-build/pes6_headless" tools/rewrite_run.sh ee01 PES6_EE_BENCH=100 PES6_REWRITE=all
  python3 tools/ee_bench.py work/portcheck-rewrite/runs/ee01/log.txt
  python3 tools/ee_bench.py --sample work/codex/prof/clean/sample.txt

Counters cover the process, including hashing, IOP and rendering. Frames count
game updates. Use a single continuous match outside replay. P-insn-% is the
share of instructions on performance cores. P-CPI and E-CPI are cycles per
instruction on performance and efficiency cores, when counters are available.
"""
import argparse
from collections import Counter, defaultdict
import linecache
from pathlib import Path
import re
import statistics

RECORD = re.compile(r'\[ee:bench\] vb=(\d+) frame=(\d+) tick=(\d+) instructions=(\d+) cycles=(\d+) cpu=([\d.]+)'
                    r'(?: pinstructions=(\d+) pcycles=(\d+))?')
GROUPS = {
    'dispatch': r'dispatchGuestBranch|dispatchCallMissing|lookupFunction',
    'translateAddress': r'PS2Memory::translateAddress',
    'other address / RAM': r'isSpecialAddress|Ps2IsSpecial|Ps2Fast(Read|Write)|PS2Runtime::(Load|Store)\d|pes6::ee::(read|write)(?:Slow)?<',
    'cycle checks': r'[Cc]heckpointDue|advanceEeTimers|Guest::backEdge',
    'FPU helpers': r'\bps2_f\w+|\bps2_(?:to|from)_double',
    'VU0 macro helpers': r'\bps2_v(?:finish|slow|add|sub|mul)\b',
    'FP rounding': r'\bfe(?:get|set)round\b',
}
PATTERNS = [(name, re.compile(pat)) for name, pat in GROUPS.items()]
CHUNK = re.compile(r'\b(\w+)_chunk_([0-9a-f]+)\.cpp:(\d+)\b')
COPY = re.compile(r'memcpy|memmove|memset|bzero|bcopy', re.I)
OPERATIONS = {
    'guest load': r'READ\d+\(|pes6::ee::read<|runtime->Load\d+',
    'guest store': r'WRITE\d+\(|pes6::ee::write<|runtime->Store\d+',
    'checkpoint': r'eeCheckpointDue',
    'dispatch': r'dispatchGuestBranch|lookupFunction',
    'VU0 macro': r'vu0_|PS2_V|->vi\[',
    'MMI/vector': r'GPR_VEC|PS2_P[A-Z]|_mm_',
    'FPU arithmetic': r'FPU_(?:ADD|SUB|MUL|DIV|SQRT|RSQRT|CVT|ROUND|TRUNC)_|ps2_f|pes6::ee::(?:add|sub|mul)\(',
    'FPR/control': r'->f\[|->fcr|FPU_|ee_f\d+',
    'GPR/scalar': r'GPR_|pes6::ee::setLow<|->r\[|ee_g\d+',
    'pc store': r'ctx->pc = ',
}


def source_group(leaf, gen):
    """Approximate inline costs from a matching -gline-tables-only build."""
    m = CHUNK.search(leaf)
    if not m or not int(m[3]):
        return 'unmapped'
    source = gen / m[1] / 'src' / f'{m[1]}_chunk_{m[2]}.cpp'
    line = linecache.getline(str(source), int(m[3]))
    if not line:
        raise ValueError(f'no source at {source}:{m[3]}')
    return next((name for name, pattern in OPERATIONS.items() if re.search(pattern, line)), 'other')


def profile(path, gen, catalog):
    from port_sample import GUEST, WAIT, rows, samples

    counts = Counter()
    inline = Counter()
    copies = Counter()
    hot = defaultdict(Counter)
    excluded = {(r['module'], int(r['address'], 16)) for r in rows(catalog)
                if r['status'] == 'active'} if catalog else set()
    active = 0
    with path.open(errors='replace') as stream:
        for thread, weight, stack in samples(stream):
            leaf = stack[-1]
            if WAIT.search(leaf):
                continue
            active += weight
            if COPY.search(leaf):
                caller = next((name for name in reversed(stack[:-1])
                               if not COPY.search(name) and not name.startswith(('std::', 'operator'))), '?')
                copies[caller.split(' (in ')[0].strip()] += weight
            if 'GameThread' not in thread:
                continue
            counts['game'] += weight
            if guest := GUEST.search(leaf):
                counts['generated (incl. inline)'] += weight
                if gen:
                    group = source_group(leaf, gen)
                    key = guest[1], int(guest[2], 16)
                    if key not in excluded:
                        hot[key][group] += weight
                        inline[group] += weight
            else:
                for name, pat in PATTERNS:
                    if pat.search(leaf):
                        counts[name] += weight
                        break
    if not counts['game']:
        raise ValueError(f'{path}: no active GameThread samples')
    print(f'{path}: active process {active}, active GameThread {counts["game"]}')
    print('Exclusive GameThread leaves. Inlined operations remain in their caller.')
    for group in [*GROUPS, 'generated (incl. inline)']:
        print(f'{group:26s} {counts[group]:7d} {100*counts[group]/active:6.2f}% of active process')
    print(f'Copy/fill leaves across all threads: {sum(copies.values())}. Nearest non-library caller:')
    for caller, n in copies.most_common(12):
        print(f'  {n:7d} {caller}')
    if gen:
        print('Generated leaves by source line (approximate, memory first). Active catalog entries excluded:', bool(catalog))
        for group, n in inline.most_common():
            print(f'  {group:24s} {n:7d} {100*n/active:6.2f}% of active process')
        for (im, pc), groups in sorted(hot.items(), key=lambda row: -sum(row[1].values()))[:20]:
            print(f'  {im} {pc:08x} {sum(groups.values()):5d}', dict(groups))


def core_split(rows):
    """Use one process snapshot per endpoint. Preserve totals for old logs."""
    missing = [None, None, None]
    if not rows[0][3] or not rows[0][4] or any(r[6] is None for r in rows):
        return missing
    if not rows[-1][6] and not rows[-1][7]:
        return missing  # unavailable, indistinguishable from an all-E process
    for a, b in zip(rows, rows[1:]):
        if not (0 <= b[6]-a[6] <= b[3]-a[3] and 0 <= b[7]-a[7] <= b[4]-a[4]):
            return missing
    insns, cycles, pi, pc = (rows[-1][k] - rows[0][k] for k in (3, 4, 6, 7))
    if not insns or not cycles:
        return missing
    return [100 * pi / insns, pc / pi if pi else None,
            (cycles - pc) / (insns - pi) if pi < insns else None]


def window(path, start, end):
    rows = []
    with path.open(errors='replace') as stream:
        for line in stream:
            if m := RECORD.search(line):
                rows.append((*map(int, m.groups()[:5]), float(m[6]),
                             int(m[7]) if m[7] else None, int(m[8]) if m[8] else None))
    if any(b[1] <= a[1] for a, b in zip(rows, rows[1:])):
        raise ValueError(f'{path}: duplicate frame or multiple matches')
    rows = [r for r in rows if start <= r[1] <= end]
    if not rows or rows[0][1] != start or rows[-1][1] != end:
        raise ValueError(f'{path}: missing frame {start} or {end}')
    for a, b in zip(rows, rows[1:]):
        if not (a[0] <= b[0] and 0 <= b[2]-a[2] <= 2*(b[1]-a[1]) and
                a[3] <= b[3] and a[4] <= b[4] and 0 <= a[5] <= b[5]):
            raise ValueError(f'{path}: counter discontinuity at frame {b[1]}')
    vb, frames, ticks, insns, cycles, cpu = (y-x for x, y in zip(rows[0][:6], rows[-1][:6]))
    if not ticks:
        raise ValueError(f'{path}: no match ticks in window')
    # A missing hardware counter is logged as zero. Never mix a partial
    # interval or an unsupported platform into a hardware-counter median.
    if not rows[0][3]:
        insns = 0
    if not rows[0][4]:
        cycles = 0
    rates = [insns/ticks/1e6, cycles/ticks/1e6, insns/frames/1e6, cycles/frames/1e6, cpu/frames*1000]
    rates = [v or None for v in rates] + core_split(rows)
    return (rows[0][:3], rows[-1][:3], vb, frames, ticks), rates


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('logs', nargs='*', type=Path)
    parser.add_argument('--start', type=int, default=400)
    parser.add_argument('--end', type=int, default=2200)
    parser.add_argument('--sample', type=Path)
    parser.add_argument('--gen', type=Path, help='matching work/gen for a sample with source locations')
    parser.add_argument('--catalog', type=Path, help='exclude active rewrites from --gen tables')
    args = parser.parse_args()
    if not args.logs and not args.sample:
        parser.error('pass log files or --sample')
    if args.sample:
        profile(args.sample, args.gen, args.catalog)
    if not args.logs:
        return
    if not 0 <= args.start < args.end:
        parser.error('expected 0 <= start < end')
    print('Minsn/tick Mcycles/tick Minsn/frame Mcycles/frame CPU-ms/frame    P-insn-%       P-CPI       E-CPI  log')
    def show(label, values):
        print(' '.join(f'{v:11.3f}' if v is not None else '        n/a' for v in values), label)
    results = []
    expected = None
    for log in args.logs:
        markers, values = window(log, args.start, args.end)
        if expected is None:
            expected = markers
        if markers != expected:
            parser.error(f'{log}: window does not match the first run ({markers} vs {expected})')
        results.append(values)
        show(log, values)
    print(f'{expected[0]} -> {expected[1]} (vb, frame, tick), deltas {expected[2:]}')
    if len(results) > 1:
        show('median', [statistics.median(column) if None not in column else None for column in zip(*results)])


if __name__ == '__main__':
    try:
        main()
    except ValueError as exc:
        raise SystemExit(str(exc))
