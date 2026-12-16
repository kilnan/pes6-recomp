#!/usr/bin/env python3
"""Measure two rewrite selections on the same headless executable (macOS PS2X_BENCH).

Run from the repo root, with a new output directory. The two selectors are
explicit to support both pre-promotion and post-promotion binaries.
"""
import argparse
import contextlib
import csv
import hashlib
import os
from pathlib import Path
import re
import shutil
import signal
from statistics import median
import subprocess as sp
import time

ROOT = Path(__file__).resolve().parents[1]
SLOTS = ROOT / 'work/portcheck-rewrite'
ORDER = (0, 1, 1, 0, 0, 1)
WINDOWS = {'logic': (5000, 10000), 'gpu': (5000, 7000)}


def guard():
    commands = sp.check_output(['ps', '-A', '-o', 'comm='], text=True).splitlines()
    if any(c.endswith('/MacOS/pes6-game') for c in commands):
        raise SystemExit('Game is running')
    if shutil.disk_usage(ROOT).free <= 6 * 1024**3:
        raise SystemExit('Less than 6 GiB free')
    return sum(bool(re.search(r'/(?:pes6_headless[^/]*|gs_replay|b3snapshot|b3Replay)$', c))
               for c in commands)


@contextlib.contextmanager
def exclusive():
    lock = SLOTS / '.lock'
    until = time.monotonic() + 14400
    while time.monotonic() < until:
        if guard() < 3 and not (SLOTS / '.lock2').exists() and not (ROOT / 'work/portcheck/.lock').exists():
            try:
                lock.mkdir()
            except FileExistsError:
                pass
            else:
                break
        time.sleep(2)
    else:
        raise SystemExit('Timed out waiting for rewrite slot')
    identity = lock.stat()
    try:
        if (SLOTS / '.lock2').exists() or (ROOT / 'work/portcheck/.lock').exists():
            raise SystemExit('Concurrent control started')
        yield
    finally:
        if lock.is_dir() and os.path.samestat(identity, lock.stat()):
            lock.rmdir()


def run(binary, dest, mode, selector, offscreen):
    start, end = WINDOWS[mode]
    dest.mkdir()
    card = dest / 'mc0'
    shutil.copytree(ROOT / 'work/optsave/cards/good', card)
    opts = dict(PS2X_MC_ROOT=card, PS2X_HEADLESS=1, PS2X_AUDIO=0, PS2X_VBLANK_HZ=50,
                PS2X_DETERMINISTIC=1, PS2X_UNPACED=1, PS2X_EXIT_AT_VB=end + 50,
                PS2X_BENCH=f'{start}:{end}', PS2X_STATE_HASH_EVERY=0,
                PS2X_PAD_SCRIPT=ROOT / 'work/native/pads/match_cross_long.txt',
                PS2X_VU1_AOT=ROOT / 'work/vu1aot/vu1_aot.dylib',
                PS2X_GS_BACKEND='metal', PS2X_GS_RENDERER='fast', PES6_GS_RENDERER='fast',
                PES6_SKIP_ENTRANCE=1, PES6_SKIP_INTRO=1, PES6_REPLAY_SKIP=1,
                PES6_SCENE_LOG=1, PES6_REWRITE=selector, PES6_REWRITE_EVERY=1000000)
    if mode == 'logic':
        opts.update(PS2X_VU1_OFF=1, PS2X_GS_NO_UPLOAD=1, PES6_SPIN_SKIP=1)
    else:
        if not offscreen:
            opts.update(PS2X_HEADLESS_PRESENT=1, PS2X_PRESENT_STATS=1)
        opts.update(PS2X_GS_SCALE=2, PS2X_VU1_THREAD=1, PS2X_VU1_MODE='fast',
                    PS2X_MULTITAP='both', PS2X_AA='off', PS2X_DEINTERLACE='off',
                    PES6_NATIVE='all', PES6_NATIVE_SKIN='all', PES6_NATIVE_GPU='all',
                    PES6_OWN_TARGET=1, PES6_RENDERER='own:players:msaa:scene:grain',
                    PES6_WIDE=1, PES6_FINAL=1, PES6_PRESENT_FRAME=1, PES6_OT_MSAA=2,
                    PES6_HUD='own', PES6_MENUS='own')
    env = {k: v for k, v in os.environ.items() if not k.startswith(('PES6_', 'PS2X_'))}
    env.update({k: str(v) for k, v in opts.items()})
    (dest / 'env').write_text(''.join(f'{k}={v}\n' for k, v in sorted(opts.items())))
    cmd = [binary, ROOT / 'work/boot/SLES_542.03', next(ROOT.glob('disc/*.iso')),
           '100000', ROOT / 'work/disc']
    sp.run(['df', '-h', Path.home()], check=True)
    if guard() >= 3:
        raise SystemExit('No machine slot')
    with (dest / 'log').open('wb') as log:
        proc = sp.Popen(cmd, cwd=dest, env=env, stdout=log, stderr=sp.STDOUT, start_new_session=True)
        try:
            until = time.monotonic() + 1500
            while proc.poll() is None:
                if time.monotonic() > until:
                    raise TimeoutError(dest)
                try:
                    proc.wait(timeout=10)
                except sp.TimeoutExpired:
                    guard()
        finally:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
    shutil.rmtree(card)
    if proc.returncode:
        raise SystemExit(f'{dest} exited {proc.returncode}')
    log = (dest / 'log').read_text(errors='replace')
    if 'not installed' in log or '[rewrite:diff]' in log:
        raise SystemExit(f'Check {dest}/log')
    if mode == 'gpu' and ('[own:target] our scene target: ready' not in log or
                          (not offscreen and '[present]' not in log)):
        raise SystemExit(f'Missing renderer or presenter in {dest}/log')
    scenes = [(int(vb), int(scene)) for vb, scene in re.findall(r'\[pes6:scene\] vb(\d+) scene (\d+)/', log)]
    if not scenes or scenes[-1][1] != 8 or scenes[-1][0] >= start:
        raise SystemExit(f'{mode} window outside match')
    thread = re.search(r'\[bench\] game thread: Mcycles/vblank ([\d.]+) +Minstr/vblank ([\d.]+)', log)
    proc = re.search(rf'\[bench\] vblanks {start}-{end}: Mcycles/vblank ([\d.]+) +Minstr/vblank ([\d.]+).*wall ([\d.]+) s', log)
    state = re.search(r'\[bench\] state ee (\w+) spr (\w+) iop (\w+)', log)
    if not thread or not proc or not state:
        raise SystemExit(f'Missing counters in {dest}/log')
    return [*map(float, proc.groups()), *map(float, thread.groups())], state.groups(), scenes


def interrupted(*_):
    raise KeyboardInterrupt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('dest', type=Path)
    parser.add_argument('baseline')
    parser.add_argument('candidate')
    parser.add_argument('--reverse', action='store_true',
                        help='swap trial positions for a second, counterbalanced series')
    parser.add_argument('--mode', choices=list(WINDOWS), help='restrict to one measurement window')
    parser.add_argument('--offscreen', action='store_true',
                        help='render the same Metal target without the asynchronous display loop')
    args = parser.parse_args()
    binary, dest = args.binary.resolve(), args.dest.resolve()
    if args.baseline == args.candidate:
        parser.error('Choose two different selectors')
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, interrupted)
    dest.mkdir()
    with binary.open('rb') as exe:
        digest = hashlib.file_digest(exe, 'sha256').hexdigest()
    (dest / 'binary').write_text(f'{digest}  {binary}\n')
    metrics = ('process_Mcycles', 'process_Minstr', 'wall_s', 'thread_Mcycles', 'thread_Minstr')
    with exclusive(), (dest / 'runs.tsv').open('w') as stream:
        writer = csv.writer(stream, delimiter='\t', lineterminator='\n')
        writer.writerow(['mode', 'trial', 'candidate', *metrics, 'ee', 'spr', 'iop'])
        for mode in ([args.mode] if args.mode else WINDOWS):
            trials = [[], []]
            reference = None
            for i, setting in enumerate(ORDER):
                if args.reverse:
                    setting = 1 - setting
                selector = (args.baseline, args.candidate)[setting]
                data, state, scenes = run(binary, dest / f'{mode}{i}', mode, selector, args.offscreen)
                writer.writerow([mode, i, setting, *data, *state])
                stream.flush()
                if reference is None:
                    reference = (state, scenes)
                elif (state, scenes) != reference:
                    raise SystemExit(f'Different final state or scenes in {mode}{i}')
                trials[setting].append(data)
                print(mode, i, setting, data, flush=True)
            print(mode, 'matching scenes and final EE/SPR/IOP', *state)
            for key, old, new in zip(metrics, *[map(median, zip(*group)) for group in trials]):
                print(f'{key}: {old:.3f} -> {new:.3f} ({new / old - 1:+.2%})', flush=True)


if __name__ == '__main__':
    main()
