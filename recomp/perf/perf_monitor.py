#!/usr/bin/env python3
"""Samples a running game every 2 s into a CSV (started by recomp/play.sh, stops when the game exits).

Columns: wall time, seconds since start, macOS thermal state, game CPU % (all threads, 100 = one core), game memory MB,
GPU utilisation % (whole machine, from IOAccelerator), GS images/s and primitives/image from the last [gs:fps] line
of the game log, presented pictures/s from the last [present] line. At the end it writes a short report
(<csv>.txt) that says when the game slowed down and what changed at that moment.
Also, from work/perf_procstat (proc_pid_rusage, no root, no extra load): cpu_ghz = average clock the game's threads
ran at (cycles / CPU time; 4.05 = M3 P-core maximum), ipc, watts = CPU energy of the game / wall time, mcycles_per_frame
= CPU work per GS image in millions of cycles (independent of throttling and frame cap). top_thread_pct = busiest game thread (100 = one core saturated: the game is CPU-bound).
The game draws 50 images/s at full speed (PAL), in menus and in the match; it drops to 25 when it falls behind.
Usage: perf_monitor.py <game pid> <game log> <csv> <thermal helper or ->
"""
import os, re, subprocess, sys, time

pid, log, csv, helper = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
PSTAT = os.path.join(os.path.dirname(helper), 'perf_procstat') if helper != '-' else ''
GSF = re.compile(rb'\[gs:fps\] ([0-9.]+)s frames=(\d+)')
GS = re.compile(rb'\[gs:fps\] [0-9.]+s frames=\d+ \(([0-9.]+)/s\) prims=\d+ \((\d+)/frame\)')
PR = re.compile(rb'\[present\] [0-9.]+s loops=[0-9.]+/s latches=([0-9.]+)/s')


def run(cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=5).stdout
    except Exception:
        return ''


def alive():
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def last(rx, tail):
    m = None
    for m in rx.finditer(tail):
        pass
    return m


rows = []
t0 = time.time()
with open(csv, 'w') as out:
    out.write('time,sec,thermal,lowpower,cpu_pct,mem_mb,gpu_pct,gs_fps,prims_per_frame,present_fps,cpu_ghz,top_thread_pct,ipc,watts,mcycles_per_frame\n')
    prev, prev_t = None, None
    while alive():
        ghz = ipc = watts = mcf = -1
        cyc_per_s = 0.0
        now_t = time.time()
        try:
            cur = list(map(int, run([PSTAT, str(pid)]).split())) if PSTAT else []
        except ValueError:
            cur = []
        if len(cur) == 5 and prev:
            d = [b - a for a, b in zip(prev, cur)]
            if d[0] > 0:
                ghz = round(d[1] / d[0], 2)
                ipc = round(d[2] / max(1, d[1]), 2)
                watts = round(d[3] / 1e9 / (now_t - prev_t), 2)
                cyc_per_s = d[1] / (now_t - prev_t)
        if len(cur) == 5:
            prev, prev_t = cur, now_t
        th = [l.split() for l in run(['ps', '-M', '-p', str(pid)]).splitlines()[1:]]
        tops = []
        for f in th:
            for tok in f:
                try:
                    v = float(tok.replace(',', '.'))
                    if 0 <= v <= 100 and '.' in tok:
                        tops.append(v)
                        break
                except ValueError:
                    pass
        top = max(tops) if tops else -1
        thermal, lowpower = (run([helper]).split() + ['?', '?'])[:2] if helper != '-' else ('?', '?')
        ps = run(['ps', '-o', '%cpu=,rss=', '-p', str(pid)]).split()
        cpu, mem = (float(ps[0]), int(ps[1]) / 1024) if len(ps) == 2 else (0.0, 0.0)
        g = re.search(r'"Device Utilization %"=(\d+)', run(['ioreg', '-r', '-d', '1', '-c', 'IOAccelerator']))
        gpu = int(g.group(1)) if g else -1
        try:
            with open(log, 'rb') as f:
                f.seek(max(0, os.path.getsize(log) - 20000))
                tail = f.read()
        except OSError:
            tail = b''
        gm, pm = last(GS, tail), last(PR, tail)
        if cyc_per_s > 0 and gm and float(gm.group(1)) > 0:
            mcf = round(cyc_per_s / float(gm.group(1)) / 1e6, 1)
        row = (time.strftime('%H:%M:%S'), round(time.time() - t0), thermal, lowpower, cpu, round(mem),
               gpu, float(gm.group(1)) if gm else -1, int(gm.group(2)) if gm else -1, float(pm.group(1)) if pm else -1, ghz, top, ipc, watts, mcf)
        rows.append(row)
        out.write(','.join(str(x) for x in row) + '\n')
        out.flush()
        time.sleep(2)

# report: slow = GS below 45 images/s (full speed 50) while drawing a match-sized scene (more than 1000 primitives)
rep = []
slow = [r for r in rows if 0 <= r[7] < 45 and r[8] > 1000]
match = [r for r in rows if r[8] > 1000]
rep.append(f'{len(rows)} samples over {rows[-1][1] if rows else 0} s; match-like scenes in {len(match)} samples, slow in {len(slow)}.')
states = {}
for r in rows:
    states.setdefault(r[2], []).append(r[1])
for s, ts in states.items():
    rep.append(f'thermal {s}: from {ts[0]} s, {len(ts)} samples')
if slow:
    first = slow[0]
    rep.append(f'first slow sample at {first[1]} s ({first[0]}): GS {first[7]}/s, {first[8]} prims/image, '
               f'CPU {first[4]}%, GPU {first[6]}%, thermal {first[2]}')
    fast = [r for r in match if r[7] >= 45]
    if fast:
        avg = lambda xs: round(sum(xs) / len(xs), 1)
        rep.append(f'match, fast samples: CPU {avg([r[4] for r in fast])}%, GPU {avg([r[6] for r in fast])}%, '
                   f'prims {avg([r[8] for r in fast])}/image')
        rep.append(f'match, slow samples: CPU {avg([r[4] for r in slow])}%, GPU {avg([r[6] for r in slow])}%, '
                   f'prims {avg([r[8] for r in slow])}/image')
if match:
    avg = lambda xs: round(sum(xs) / len(xs), 2) if xs else -1
    g = [r[10] for r in match if r[10] > 0]
    rep.append(f'match: GS {avg([r[7] for r in match])}/s (50 = full speed; the game halves to 25 when it falls behind), busiest thread {avg([r[11] for r in match])}%, '
               f'clock of the game threads {avg(g)} GHz (min {min(g) if g else -1}; 4.05 = M3 maximum), '
               f'power {avg([r[13] for r in match if r[13] > 0])} W, CPU work {avg([r[14] for r in match if r[14] > 0])} Mcycles/image')
with open(csv + '.txt', 'w') as f:
    f.write('\n'.join(rep) + '\n')
