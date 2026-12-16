#!/usr/bin/env python3
"""Build a temporary driver with the existing aistudy objects and compiler flags."""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess as sp
import tempfile


def guard(root):
    sp.run(['df', '-h', str(Path.home())], check=True)
    if shutil.disk_usage(root).free <= 6 * 1024**3:
        raise SystemExit('Less than 6 GiB free')
    if '/MacOS/' + 'pes6-game' in sp.check_output(['ps', '-A', '-o', 'comm='], text=True):
        raise SystemExit('Game is running')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    tests = parser.add_mutually_exclusive_group()
    tests.add_argument('--native-test', action='store_const', dest='source', const='rewrite_native_test.cpp',
                       help='run the native table, field and clock fixtures')
    tests.add_argument('--forecast-test', action='store_const', dest='source', const='rewrite_forecast_test.cpp',
                       help='compare synthetic forecasts with the translated game code')
    tests.add_argument('--budget-test', action='store_const', dest='source', const='rewrite_budget_test.cpp',
                       help='compare player distance ordering at scheduler deadlines and check realtime model bounds')
    source = parser.parse_args().source or 'rewrite_roster_bench.cpp'
    root = Path(__file__).resolve().parents[1]
    build = root / 'work/harness-build-aistudy'
    guard(root)
    commands = sp.check_output(['ninja', '-t', 'commands', 'pes6_headless'],
                               cwd=build, text=True).splitlines()
    compile_cmd = shlex.split(next(cmd for cmd in commands if cmd.endswith('/game/game_logic1.cpp')))
    link = shlex.split(commands[-1].split('&&')[1])
    link.remove('CMakeFiles/pes6_headless.dir/harness/main.cpp.o')
    with tempfile.TemporaryDirectory(dir=build) as temp:
        obj, exe = Path(temp) / 'bench.o', Path(temp) / 'bench'
        link[link.index('CMakeFiles/pes6_headless.dir/game/rewrite.cpp.o')] = obj
        link[link.index('-o') + 1] = exe
        sp.run(compile_cmd[:compile_cmd.index('-MD')] +
               ['-c', root / 'tools' / source, '-o', obj], check=True, cwd=build)
        sp.run(link, check=True, cwd=build)
        guard(root)
        process = sp.Popen([exe], start_new_session=True)
        try:
            if process.wait(timeout=90):
                raise SystemExit(f'{source} failed')
        finally:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait()


if __name__ == '__main__':
    main()
