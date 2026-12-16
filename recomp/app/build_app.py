#!/usr/bin/env python3
"""Build "PES 6.app" from your own Pro Evolution Soccer 6 disc image (PAL, Europe, SLES-54203).

    python3 recomp/app/build_app.py [--iso <file.iso>] [--output <folder>] [--jobs N] [--yes]
                                    [--no-vu1-aot] [--iso-link] [--clean-after] [--check-only]

Double-clicking "Build PES6.command" at the top of the repository runs this script with no arguments: it asks for the
disc image in a Finder dialog and for confirmations in the Terminal window.

What it does, in this order (recomp/setup.sh does the work of steps 1-5; each finished step is remembered in
work/app-build/state/, so running the script again after an interruption continues where it stopped):
  0. checks the tools it needs and tells you how to install what is missing (it installs nothing itself)
  1. checks the disc image: the serial in SYSTEM.CNF, then the SHA-1 of the game's main program and of its overlay
     archive against the values this project was made with; reports whether the whole image matches the Redump dump
  2. extracts the small disc files, fetches PS2Recomp and pes6decomp at pinned revisions and applies our patches,
     builds the recompiler and the runtime, recompiles the 27 code images to C++ and compiles the game
  3. a quick self-test, then a 10-minute headless run of the game that records the VU1 microcode it runs and
     compiles it ahead of time (optional, about +9% speed in a match: --no-vu1-aot skips it)
  4. puts everything into "PES 6.app" (default: next to this repository's README), with a generic icon. The app holds
     the recompiled game and your disc image (an APFS clone when possible, so no extra space; --iso-link stores
     only the path to it instead). It is for your own use: do not share it.

Saves: ~/Library/Application Support/PES6 Recomp/mc0/. Log: ~/Library/Logs/PES6 Recomp/play.log.
Nothing from the game is in this repository, and this script never downloads game data.
"""
import argparse, hashlib, json, os, platform, plistlib, re, shlex, shutil, signal, subprocess, sys, threading, time
from pathlib import Path

if sys.version_info < (3, 9):
    sys.exit('Python 3.9 or newer is needed (the one from the Xcode Command Line Tools is fine).')

REPO = Path(__file__).resolve().parents[2]
WORK = REPO / 'work'
STATE = WORK / 'app-build' / 'state'
LOGS = WORK / 'app-build' / 'logs'
VU1AOT = WORK / 'app-build' / 'vu1aot'
IOPAOT = WORK / 'app-build' / 'iopaot'   # the sound modules of the IOP compiled ahead of time (tools/iop_aot.sh)
APP_NAME = 'PES 6'
BUNDLE_ID = 'io.github.kilnan.pes6recomp'
SUPPORT = Path.home() / 'Library/Application Support/PES6 Recomp'
APP_LOGS = Path.home() / 'Library/Logs/PES6 Recomp'

SERIAL = 'SLES-54203'
ELF_NAME = 'SLES_542.03'
ELF_SHA1 = 'ea3bad52bcc53acc5f007d0d286644245946260c'        # the game's main program (docs/PHASE0_REPORT.md)
OVER_SHA1 = '14c351d2805b2072887ea4b044af92419f03bd6d'       # OVER.AFS: the code overlays
REDUMP_MD5 = 'e29479572deaf9e96c63da6db1a7d66e'              # Pro Evolution Soccer 6 (Europe) in the Redump database
NEED_GB = 2.5                                                # free space for a build from scratch (peak about 1.9 GB)
TOOL_PATHS = ['/opt/homebrew/bin', '/usr/local/bin']         # Homebrew (Apple silicon, Intel)
# what the build makes, deleted by --clean-after (only in a checkout where the tool made them: STATE/fresh)
BUILD_OUTPUTS = ('ext', 'elf/' + 'SLES_542.03', 'work/disc', 'work/overlays', 'work/boot', 'work/funcmaps', 'work/dis',
                 'work/main_seg.bin', 'work/gen', 'work/ps2recomp-build', 'work/ps2runtime-build', 'work/harness-build',
                 'work/app-build/vu1aot', 'work/app-build/iopaot', 'work/runs', 'work/app-build/icon')

LOG_FILE = None


def say(msg=''):
    line = f'[{time.strftime("%H:%M:%S")}] {msg}' if msg else ''
    print(line, flush=True)
    if LOG_FILE:
        LOG_FILE.write(line + '\n')
        LOG_FILE.flush()


class BuildError(Exception):
    pass


def ask(question, default=True):
    if not sys.stdin.isatty():
        return default
    hint = '[Y/n]' if default else '[y/N]'
    try:
        a = input(f'{question} {hint} ').strip().lower()
    except EOFError:
        return default
    return default if not a else a.startswith('y')


def minutes(seconds):
    return f'{seconds / 60:.0f} min' if seconds >= 90 else f'{seconds:.0f} s'


# ---------------------------------------------------------------- 0. requirements

def which(name):
    return shutil.which(name)


def check_requirements(jobs):
    problems, notes = [], []
    if platform.system() != 'Darwin':
        problems.append('This tool makes a Mac app; it runs on macOS only. (Linux: see "Regenerate everything" in README.md.)')
        return problems, notes
    arm = subprocess.run(['sysctl', '-n', 'hw.optional.arm64'], capture_output=True, text=True).stdout.strip()
    if arm != '1':
        problems.append('A Mac with Apple silicon (M1 or newer) is needed: the game code and the GPU renderer are built for it.')
    ver = platform.mac_ver()[0]
    try:
        major = int(ver.split('.')[0])
    except ValueError:
        major = 0
    if major and major < 14:
        notes.append(f'macOS {ver}: only tested on macOS 26/27; older versions may fail to build or run.')
    if subprocess.run(['xcode-select', '-p'], capture_output=True).returncode != 0 or not which('clang++'):
        problems.append('Xcode Command Line Tools (compiler, git): run   xcode-select --install   in Terminal, '
                        'follow the dialog, then start this tool again.')
    missing = [t for t in ('cmake', 'ninja') if not which(t)]
    if missing:
        brew = which('brew')
        how = (f'brew install {" ".join(missing)}' if brew else
               f'install Homebrew from https://brew.sh (follow its instructions), then: brew install {" ".join(missing)}')
        problems.append(f'{" and ".join(missing)} (build tools): {how}')
    for t in ('git', 'bsdtar', 'perl', 'python3', 'sips', 'iconutil', 'osascript'):
        if not which(t):
            problems.append(f'{t} is missing (normally part of macOS or of the Command Line Tools)')
    free = shutil.disk_usage(REPO).free / 1e9
    used = folder_gb(WORK) + folder_gb(REPO / 'ext')
    if free + used < NEED_GB:
        problems.append(f'Not enough free disk space: {free:.1f} GB free on the disk of {REPO}, about {NEED_GB:.1f} GB '
                        f'needed for the build (the app itself is small; see --clean-after).')
    try:
        mem = int(subprocess.run(['sysctl', '-n', 'hw.memsize'], capture_output=True, text=True).stdout) / 2**30
        if mem < 8 * 1.05 and jobs > 2:
            notes.append(f'{mem:.0f} GB of memory: consider --jobs 2 if the build runs out of memory.')
    except ValueError:
        pass
    return problems, notes


def folder_gb(path):
    if not path.exists():
        return 0.0
    r = subprocess.run(['du', '-sk', str(path)], capture_output=True, text=True)
    try:
        return int(r.stdout.split()[0]) / 1e6
    except (ValueError, IndexError):
        return 0.0


def check_network():
    """The first build clones PS2Recomp, pes6decomp and PS2Recomp's dependencies (raylib, fmt, ...) from GitHub."""
    r = subprocess.run(['git', 'ls-remote', '--exit-code', 'https://github.com/ran-j/PS2Recomp.git', 'HEAD'],
                       capture_output=True, text=True, timeout=60)
    return r.returncode == 0


# ---------------------------------------------------------------- 1. the disc image

def pick_iso(arg):
    if arg:
        return Path(arg).expanduser().resolve()
    if not sys.stdin.isatty():
        raise BuildError('No disc image given: use --iso <file.iso>.')
    found = sorted((REPO / 'disc').glob('*.iso')) if (REPO / 'disc').is_dir() else []
    if len(found) == 1 and ask(f'Use the disc image {found[0]}?'):
        return found[0].resolve()
    say('Choose your disc image (PAL Pro Evolution Soccer 6, SLES-54203, as an .iso file) in the Finder window...')
    script = ('POSIX path of (choose file with prompt "Choose your Pro Evolution Soccer 6 disc image '
              '(PAL, SLES-54203, .iso)")')
    r = subprocess.run(['osascript', '-e', script], capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip():
        return Path(r.stdout.strip()).resolve()
    try:
        typed = input('No file chosen. Drag the .iso file into this window (or type its path) and press Return: ').strip()
    except EOFError:
        typed = ''
    if not typed:
        raise BuildError('No disc image chosen.')
    parts = shlex.split(typed)
    return Path(parts[0] if parts else typed).expanduser().resolve()


def read_from_iso(iso, name):
    r = subprocess.run(['bsdtar', '-xOf', str(iso), name], capture_output=True)
    return r.stdout if r.returncode == 0 else None


def sha1_from_iso(iso, name):
    h = hashlib.sha1()
    p = subprocess.Popen(['bsdtar', '-xOf', str(iso), name], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    n = 0
    for chunk in iter(lambda: p.stdout.read(1 << 20), b''):
        h.update(chunk)
        n += len(chunk)
    p.wait()
    return h.hexdigest() if p.returncode == 0 and n else None


def check_iso(iso):
    if not iso.is_file():
        raise BuildError(f'{iso} is not a file.')
    size = iso.stat().st_size
    if iso.suffix.lower() in ('.bin', '.cue', '.chd', '.cso', '.zso', '.gz', '.7z', '.zip', '.rar'):
        raise BuildError(f'{iso.name}: this tool needs a plain .iso image (2048-byte sectors). Convert or extract it first.')
    cnf = read_from_iso(iso, 'SYSTEM.CNF')
    if cnf is None:
        raise BuildError(f'{iso.name} is not a readable PS2 DVD image (no SYSTEM.CNF found). '
                         'A plain .iso of the disc is needed.')
    text = cnf.decode('latin-1')
    m = re.search(r'BOOT2\s*=\s*cdrom0:\\?([A-Z]{4})_(\d{3})\.(\d{2})', text)
    serial = f'{m.group(1)}-{m.group(2)}{m.group(3)}' if m else '(none)'
    if serial != SERIAL:
        raise BuildError(f'This disc is {serial}, not the one this project supports. Only the European PAL release of '
                         f'Pro Evolution Soccer 6, {SERIAL}, works: the recompilation is made for its exact code.')
    say(f'   serial {serial} (European PAL release), {size / 1e9:.2f} GB')
    elf = sha1_from_iso(iso, ELF_NAME)
    if elf != ELF_SHA1:
        raise BuildError(f'The main program on this disc ({ELF_NAME}) is different from the one this project was made '
                         f'with (SHA-1 {elf or "unreadable"}, expected {ELF_SHA1}). A damaged or modified image will '
                         'not work. Make a fresh image of your disc.')
    over = sha1_from_iso(iso, 'OVER.AFS')
    if over != OVER_SHA1:
        raise BuildError(f'The code archive OVER.AFS on this disc is different from the expected one (SHA-1 {over}, '
                         f'expected {OVER_SHA1}). A damaged or modified image will not work.')
    say('   game code matches (main program and overlays, SHA-1)')
    say('   checking the whole image against the Redump dump (MD5, informational)...')
    h = hashlib.md5()
    with open(iso, 'rb') as f:
        for chunk in iter(lambda: f.read(8 << 20), b''):
            h.update(chunk)
    if h.hexdigest() == REDUMP_MD5:
        say('   whole image identical to the Redump dump of the European disc')
    else:
        say('   the image differs from the Redump dump outside the game code (a different dump tool, or modified data '
            'such as an option-file or kit patch). The code is right, so it should work; only the Redump image is tested.')
    return dict(path=str(iso), size=size, elf_sha1=elf)


# ---------------------------------------------------------------- 2-3. the pipeline

def fingerprint(iso_info, aot):
    """Changes when the disc's code, our scripts, patches or runtime sources change: then everything is rebuilt
    (the builds themselves are incremental, so that is mostly the recompilation and the VU1 recording)."""
    h = hashlib.sha1()
    h.update(iso_info['elf_sha1'].encode())
    h.update(b'aot' if aot else b'noaot')
    for base in ('recomp', 'tools'):
        for p in sorted((REPO / base).rglob('*')):
            rel = p.relative_to(REPO)
            if (p.is_file() and '__pycache__' not in p.parts and p.suffix != '.pyc' and rel.parts[1:2] != ('app',)
                    and rel.name != 'gamepad_mappings.txt'):
                h.update(str(rel).encode())
                h.update(p.read_bytes())
    return h.hexdigest()


def stamp_ok(step, fp):
    f = STATE / f'{step}.done'
    return f.is_file() and f.read_text().strip() == fp


def stamp(step, fp):
    STATE.mkdir(parents=True, exist_ok=True)
    (STATE / f'{step}.done').write_text(fp + '\n')


def last_progress(log):
    """The last ninja '[n/m]' line of a build log, as (n, m)."""
    try:
        with open(log, 'rb') as f:
            f.seek(max(0, os.path.getsize(log) - 65536))
            tail = f.read().decode('utf-8', 'replace')
    except OSError:
        return None
    found = re.findall(r'^\[(\d+)/(\d+)\]', tail, re.M)
    return (int(found[-1][0]), int(found[-1][1])) if found else None


def run(cmd, log, env=None, progress=None, cwd=None):
    """Run one command with its output in log; every 30 s a line with the elapsed time and, if known, the progress."""
    cmd = [str(c) for c in cmd]
    log.parent.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    with open(log, 'w') as f:
        # own process group: on Ctrl-C (or SIGTERM) the whole step (setup.sh, ninja, compilers, the game) is stopped
        p = subprocess.Popen(cmd, stdout=f, stderr=subprocess.STDOUT, env=env, cwd=cwd or REPO, start_new_session=True)
        try:
            while True:
                try:
                    p.wait(timeout=30)
                    break
                except subprocess.TimeoutExpired:
                    extra = progress() if progress else ''
                    say(f'      ... {minutes(time.time() - t0)}{", " + extra if extra else ""}')
        except BaseException:
            # interrupted: stop the child and everything it started
            for sig, wait in ((signal.SIGTERM, 15), (signal.SIGKILL, 15)):
                try:
                    os.killpg(p.pid, sig)
                except ProcessLookupError:
                    break
                try:
                    p.wait(timeout=wait)
                    break
                except subprocess.TimeoutExpired:
                    pass
            raise
    if p.returncode:
        tail = log.read_text(errors='replace').splitlines()[-30:]
        raise BuildError(f'{Path(cmd[0]).name} {" ".join(cmd[1:3])} failed (exit {p.returncode}). '
                         f'Full output: {log}\n' + '\n'.join('      ' + t for t in tail))
    return time.time() - t0


def ninja_progress(log, what):
    def f():
        pr = last_progress(log)
        return f'{what} {pr[0]}/{pr[1]} ({100 * pr[0] // max(pr[1], 1)}%)' if pr else ''
    return f


def setup_env(iso, jobs):
    env = dict(os.environ)
    env['PES6_ISO'] = str(iso)
    env['PES6_JOBS'] = str(jobs)
    env['PATH'] = os.pathsep.join([env.get('PATH', '')] + [p for p in TOOL_PATHS if p not in env.get('PATH', '').split(os.pathsep)])
    return env


def pinned_revs():
    text = (REPO / 'recomp/setup.sh').read_text()
    return dict(re.findall(r'^(PS2RECOMP_REV|PES6DECOMP_REV)=([0-9a-f]{40})', text, re.M))


def make_writable_and_remove(path):
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        subprocess.run(['chmod', '-R', 'u+w', str(path)])
        shutil.rmtree(path)


def clone_copy(src, dst):
    """APFS clone (no extra space on the same disk), else a normal copy."""
    src, dst = Path(src), Path(dst)
    if subprocess.run(['cp', '-cR' if src.is_dir() else '-c', str(src), str(dst)], capture_output=True).returncode == 0:
        return
    if dst.exists():
        make_writable_and_remove(dst)
    if src.is_dir():
        shutil.copytree(src, dst, symlinks=False)
    else:
        shutil.copy2(src, dst)


def fresh_checkout():
    """True when work/ and ext/ were made by this tool (STATE/fresh): only then does it delete anything there."""
    return (STATE / 'fresh').is_file()


def step_extract(env):
    # an interrupted extraction leaves files behind that setup.sh would take as done: start this step clean
    if fresh_checkout():
        make_writable_and_remove(WORK / 'disc')
        make_writable_and_remove(REPO / 'elf' / ELF_NAME)
    run(['sh', 'recomp/setup.sh', 'extract'], LOGS / 'extract.log', env)
    images = len(list((WORK / 'overlays').glob('*.ovl')))
    say(f'      {images} code overlays extracted')


def step_ext(env):
    revs = pinned_revs()
    for folder, key in (('PS2Recomp', 'PS2RECOMP_REV'), ('pes6decomp', 'PES6DECOMP_REV')):
        d = REPO / 'ext' / folder
        if d.exists():
            head = subprocess.run(['git', '-C', str(d), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
            if head != revs.get(key) and fresh_checkout():
                say(f'      ext/{folder} is not at the pinned revision (an interrupted download?): fetching it again')
                make_writable_and_remove(d)
    run(['sh', 'recomp/setup.sh', 'ext'], LOGS / 'ext.log', env)


def step_tools(env):
    def prog():
        a = ninja_progress(WORK / 'ps2recomp-build.log', 'recompiler')()
        b = ninja_progress(WORK / 'ps2runtime-build.log', 'runtime')()
        return b or a
    run(['nice', '-n', '10', 'sh', 'recomp/setup.sh', 'tools'], LOGS / 'tools.log', env, prog)


def step_recompile(env):
    log = LOGS / 'recompile.log'

    def prog():
        try:
            done = log.read_text(errors='replace').count("{'image'")
        except OSError:
            return ''
        return f'{done}/27 code images'
    run(['nice', '-n', '10', 'sh', 'recomp/setup.sh', 'recompile'], log, env, prog)
    rows = json.loads((WORK / 'gen/recompile_summary.json').read_text())
    bad = [r['image'] for r in rows if r['rc'] != 0]
    if bad:
        raise BuildError(f'The recompiler failed on: {", ".join(bad)} (see work/gen/<image>/run.log)')
    say(f'      {len(rows)} images, {sum(r["functions"] for r in rows):,} functions, '
        f'{sum(r["cpp_mb"] for r in rows):.0f} MB of C++')
    if fresh_checkout():
        # the recompiler is not needed again unless the sources change (then the tools step rebuilds it): free 0.5 GB
        make_writable_and_remove(WORK / 'ps2recomp-build')


def step_harness(env):
    if not fresh_checkout():
        run(['nice', '-n', '10', 'sh', 'recomp/setup.sh', 'harness'], LOGS / 'harness.log', env,
            ninja_progress(WORK / 'harness-build.log', 'game sources compiled'))
    else:
        # setup.sh's harness step in two halves, to free disk space in between: once the unity sources are written
        # (work/gen/<image>/src), the recompiler's raw output (about 0.7 GB) is not needed for the compile. Without it
        # the recompile step has to run again (under a minute) before this one, so its stamp goes.
        log = LOGS / 'harness.log'
        run(['sh', '-c', 'python3 recomp/tools/gen_sdk_bindings.py . && recomp/regen_full.sh'], log, env)
        (STATE / 'recompile.done').unlink(missing_ok=True)
        for raw in (WORK / 'gen').glob('*/raw'):
            make_writable_and_remove(raw)
        jobs = env.get('PES6_JOBS', '3')
        run(['sh', '-c', f'nice -n 10 ninja -C work/harness-build -j{jobs} > work/harness-build.log'],
            LOGS / 'harness-ninja.log', env, ninja_progress(WORK / 'harness-build.log', 'game sources compiled'))
    exe = WORK / 'harness-build/pes6_headless'
    if not exe.is_file():
        raise BuildError(f'{exe} was not built (see {WORK / "harness-build.log"})')


def step_selftest(env):
    log = LOGS / 'selftest.log'
    run([WORK / 'harness-build/pes6_headless', '--selftest', WORK / 'boot' / ELF_NAME, WORK / 'overlays'], log, env)
    if 'PASSED' not in log.read_text(errors='replace'):
        raise BuildError(f'The self-test did not pass: {log}')


def step_vu1aot(env, iso):
    env = dict(env)
    env['PES6_ISO'] = str(iso)
    out = VU1AOT   # its own folder, so a developer's work/vu1aot is left alone
    env['OUT'] = str(out)
    for f in ('vu1_aot.cpp', 'vu1_aot.dylib'):
        (out / f).unlink(missing_ok=True)
    secs = 600
    say(f'      the game now runs on its own, without a window, for {secs // 60} minutes of game time '
        '(menus, the entrance, a match); its VU1 programs are recorded')
    run_log = out / 'emit-run' / 'log.txt'

    def prog():
        try:
            with open(run_log, 'rb') as f:
                f.seek(max(0, os.path.getsize(run_log) - 200000))
                tail = f.read().decode('utf-8', 'replace')
            v = re.findall(r'vblank[s]?[ =:]+(\d+)', tail)
            return f'game time {int(v[-1]) / 50 / 60:.1f} of {secs / 60:.0f} min' if v else ''
        except OSError:
            return ''
    run(['nice', '-n', '10', 'sh', 'recomp/vu1_aot.sh', 'emit', str(secs)], LOGS / 'vu1aot-emit.log', env, prog)
    if not (out / 'vu1_aot.cpp').is_file():
        raise BuildError(f'The recording run wrote no VU1 code; its log: {run_log}')
    run(['nice', '-n', '10', 'sh', 'recomp/vu1_aot.sh', 'build'], LOGS / 'vu1aot-build.log', env)
    text = (LOGS / 'vu1aot-emit.log').read_text(errors='replace').strip()
    if text:
        say(f'      {text.splitlines()[-1].strip()}')
    # where the recording run ended: "[pes6] activations=N active: <code images>" (a match: game, training_free, ...)
    try:
        ends = re.findall(r'\[pes6\] activations=\d+ active: ([^\n]*)', run_log.read_text(errors='replace'))
        if ends:
            say(f'      the recording run ended with these code images loaded: {ends[-1].strip()}')
    except OSError:
        pass


def step_iopaot(env):
    # the IOP's sound modules (AUDIO, LIBSD, SDRDRV, CRI_ADXI from work/disc/IOP) translated to C++ and compiled: the
    # game runs them natively instead of interpreting them, with the same results (docs/IOP_AUDIO.md §11)
    env = dict(env)
    env['OUT'] = str(IOPAOT)
    (IOPAOT / 'iop_aot.dylib').unlink(missing_ok=True)
    run(['nice', '-n', '10', 'sh', 'tools/iop_aot.sh'], LOGS / 'iopaot.log', env)
    if not (IOPAOT / 'iop_aot.dylib').is_file():
        raise BuildError(f'The IOP modules did not compile; log: {LOGS / "iopaot.log"}')


def build_icon(dest_icns):
    tmp = WORK / 'app-build' / 'icon'
    make_writable_and_remove(tmp)
    tmp.mkdir(parents=True)
    exe = tmp / 'make_icon'
    run(['clang', '-O2', REPO / 'recomp/app/make_icon.c', '-framework', 'CoreGraphics', '-framework', 'ImageIO',
         '-framework', 'CoreFoundation', '-o', exe], LOGS / 'icon.log')
    run([exe, tmp / 'icon_1024.png', '1024'], LOGS / 'icon.log')
    iconset = tmp / 'PES6.iconset'
    iconset.mkdir()
    for px in (16, 32, 128, 256, 512):
        for scale in (1, 2):
            name = f'icon_{px}x{px}{"@2x" if scale == 2 else ""}.png'
            subprocess.run(['sips', '-z', str(px * scale), str(px * scale), str(tmp / 'icon_1024.png'), '--out',
                            str(iconset / name)], capture_output=True, check=True)
    subprocess.run(['iconutil', '-c', 'icns', str(iconset), '-o', str(dest_icns)], check=True)


def git_describe():
    r = subprocess.run(['git', '-C', str(REPO), 'describe', '--always', '--dirty'], capture_output=True, text=True)
    return r.stdout.strip() or 'unknown'


def step_app(iso, output, iso_link, has_aot):
    app = output / f'{APP_NAME}.app'
    tmp = output / f'.{APP_NAME}.app.partial'
    make_writable_and_remove(tmp)
    contents = tmp / 'Contents'
    macos, res, fw, game = contents / 'MacOS', contents / 'Resources', contents / 'Frameworks', contents / 'Resources/game'
    for d in (macos, res, fw, game):
        d.mkdir(parents=True)
    shutil.copy2(REPO / 'recomp/app/launcher.sh', macos / 'PES6')
    os.chmod(macos / 'PES6', 0o755)
    if BUNDLE_ID.endswith('.turbo'):
        shutil.copy2(REPO / 'recomp/app/turbo.txt', res / 'profile.txt')
    clone_copy(WORK / 'harness-build/pes6_headless', macos / 'pes6-game')
    # the settings panel shown before the game (launcher.sh); optional: without it the app starts the game directly
    r = subprocess.run(['xcrun', 'swiftc', '-O', '-parse-as-library', str(REPO / 'recomp/app/config_panel.swift'),
                        '-o', str(macos / 'pes6-config')], capture_output=True, text=True)
    if r.returncode != 0:
        (LOGS / 'config-panel.log').write_text(r.stdout + r.stderr)
        say(f'      note: the settings panel did not compile (log: {LOGS / "config-panel.log"}); '
            'the app starts the game directly, with settings.txt')
        (macos / 'pes6-config').unlink(missing_ok=True)
    if has_aot:
        clone_copy(VU1AOT / 'vu1_aot.dylib', fw / 'vu1_aot.dylib')
    has_iop_aot = (IOPAOT / 'iop_aot.dylib').is_file()
    if has_iop_aot:
        clone_copy(IOPAOT / 'iop_aot.dylib', fw / 'iop_aot.dylib')
    clone_copy(WORK / 'boot' / ELF_NAME, game / ELF_NAME)
    clone_copy(WORK / 'disc', game / 'disc')
    subprocess.run(['chmod', '-R', 'u+w', str(game / 'disc')])
    # neural upscaler models (PS2X_PRESENT_FILTER=neural, docs/NEURAL_UPSCALE.md): trained weights, not in the
    # repository; copied when this Mac has them (work/neural/coreml_r3b), otherwise the filter falls back to bilinear
    nn_src = WORK / 'neural/coreml_r3b'
    for name in ('x2_s16x4', 'x2_m32x6', 'x2_xl64x10', 'x4_m32x6'):
        model = nn_src / f'{name}_512x512.mlmodelc'
        if model.is_dir():
            (res / 'neural').mkdir(exist_ok=True)
            clone_copy(model, res / 'neural' / model.name)
    if (REPO / 'recomp/gamepad_mappings.txt').is_file():
        shutil.copy2(REPO / 'recomp/gamepad_mappings.txt', res / 'gamepad_mappings.txt')
    shutil.copy2(REPO / 'LICENSE', res / 'LICENSE.txt')
    build_icon(res / 'PES6.icns')

    # the disc image: an APFS clone costs no space; a copy only if there is room; otherwise just its path
    iso_mode = 'link'
    if not iso_link:
        if subprocess.run(['cp', '-c', str(iso), str(game / 'disc.iso')], capture_output=True).returncode == 0:
            iso_mode = 'clone'
        elif shutil.disk_usage(output).free > iso.stat().st_size + 2e9:
            say('      copying the disc image into the app (it is on another disk, so it cannot be cloned)...')
            shutil.copyfile(iso, game / 'disc.iso')
            iso_mode = 'copy'
    if iso_mode == 'link':
        (game / 'iso-path.txt').write_text(str(iso) + '\n')

    commit = git_describe()
    with open(contents / 'Info.plist', 'wb') as f:
        plistlib.dump({
            'CFBundleName': APP_NAME, 'CFBundleDisplayName': APP_NAME, 'CFBundleIdentifier': BUNDLE_ID,
            'CFBundleExecutable': 'PES6', 'CFBundleIconFile': 'PES6', 'CFBundlePackageType': 'APPL',
            'CFBundleShortVersionString': '0.1', 'CFBundleVersion': commit, 'CFBundleInfoDictionaryVersion': '6.0',
            'LSMinimumSystemVersion': '14.0', 'LSArchitecturePriority': ['arm64'], 'NSHighResolutionCapable': True,
            'LSApplicationCategoryType': 'public.app-category.sports-games', 'NSSupportsAutomaticGraphicsSwitching': True,
            'NSHumanReadableCopyright': 'Recompiled locally from your own disc. For your own use only.',
        }, f)
    (res / 'build-info.txt').write_text(
        f'Built {time.strftime("%Y-%m-%d %H:%M")} from pes6-recomp {commit}\n'
        f'Disc image: {iso} ({iso_mode})\nMain program SHA-1: {ELF_SHA1}\n'
        f'VU1 ahead-of-time module: {"yes" if has_aot else "no"}\n'
        f'IOP sound modules ahead of time: {"yes" if has_iop_aot else "no"}\n'
        f'Saves: {SUPPORT}/mc0\nLog: {APP_LOGS}/play.log\n'
        'This app contains code recompiled from your disc and your disc image: it is for your own use, do not share it.\n')
    if app.exists():
        make_writable_and_remove(app)
    tmp.rename(app)
    subprocess.run(['touch', str(app)])
    return app, iso_mode


# ---------------------------------------------------------------- main

def main():
    global LOG_FILE
    ap = argparse.ArgumentParser(description='Build "PES 6.app" from your own PES 6 disc image (PAL, SLES-54203).')
    ap.add_argument('--iso', help='your disc image (.iso); without it a Finder dialog asks for it')
    ap.add_argument('--output', help='folder for "PES 6.app" (default: the repository folder)')
    ap.add_argument('--jobs', type=int, default=3, help='parallel compile jobs (default 3; each can use several GB of memory)')
    ap.add_argument('--no-vu1-aot', action='store_true', help='skip the 10-minute VU1 recording (the game is ~9%% slower in a match)')
    ap.add_argument('--iso-link', action='store_true', help='store only the path of the disc image in the app, not the image')
    ap.add_argument('--clean-after', action='store_true', help='delete the intermediate build files after a successful build (only those this tool made)')
    ap.add_argument('--yes', '-y', action='store_true', help='do not ask for confirmations')
    ap.add_argument('--check-only', action='store_true', help='check the requirements and the disc image, build nothing')
    args = ap.parse_args()
    interactive = sys.stdin.isatty() and not args.yes

    say(f'PES 6 app builder ({REPO})')
    say('Nothing from the game is downloaded: everything is made from your own disc image, on this Mac.')
    say()
    say('Checking the tools...')
    problems, notes = check_requirements(args.jobs)
    for n in notes:
        say(f'   note: {n}')
    if problems:
        say('Missing before the build can start (nothing has been installed or changed):')
        for p in problems:
            say(f'   - {p}')
        return 1
    say('   all there (clang, cmake, ninja, git, python3)')

    say('Checking the disc image...')
    iso = pick_iso(args.iso)
    say(f'   {iso}')
    iso_info = check_iso(iso)
    if args.check_only:
        say('Everything needed is there and the disc image is the right one (--check-only: nothing built).')
        return 0

    aot = not args.no_vu1_aot
    fp = fingerprint(iso_info, aot)
    output = Path(args.output).expanduser().resolve() if args.output else REPO
    output.mkdir(parents=True, exist_ok=True)
    env = setup_env(iso, args.jobs)
    steps = [
        ('extract', 'Extract the small files from the disc', '1 min', lambda: step_extract(env)),
        ('ext', 'Fetch PS2Recomp and pes6decomp (pinned revisions), apply the patches', '1-2 min', lambda: step_ext(env)),
        ('tools', 'Build the recompiler and the runtime (local and audio patches)', '5-10 min', lambda: step_tools(env)),
        ('recompile', 'Recompile the 27 code images to C++', '3-6 min', lambda: step_recompile(env)),
        ('harness', 'Compile the game (22 offline code images)', '15-25 min', lambda: step_harness(env)),
        ('selftest', 'Self-test', 'a few seconds', lambda: step_selftest(env)),
        ('iopaot', 'Compile the IOP sound modules ahead of time', '2-4 min', lambda: step_iopaot(env)),
    ]
    if aot:
        steps.append(('vu1aot', 'Record and compile the VU1 microcode', '11-15 min', lambda: step_vu1aot(env, iso)))
    todo = [s for s in steps if not stamp_ok(s[0], fp)]
    if todo and todo[0][0] in ('extract', 'ext', 'tools') and not (REPO / 'ext/PS2Recomp').is_dir():
        say('Checking the connection to GitHub (the first build downloads PS2Recomp and its libraries)...')
        try:
            ok = check_network()
        except (subprocess.TimeoutExpired, OSError):
            ok = False
        if not ok:
            say('   GitHub is not reachable. The first build needs internet access; try again when you are online.')
            return 1
    say()
    if len(todo) < len(steps):
        say(f'Resuming: {len(steps) - len(todo)} of {len(steps)} steps were already done.')
    say(f'The build takes about 40-60 minutes ({args.jobs} jobs) and about {NEED_GB:.1f} GB of disk; the Mac is kept '
        'awake meanwhile. You can stop it with Ctrl-C and start this tool again later: it continues where it stopped.')
    if interactive and not ask('Start?'):
        return 1

    if not (REPO / 'ext').exists() and not (WORK / 'gen').exists():
        STATE.mkdir(parents=True, exist_ok=True)
        (STATE / 'fresh').write_text('work/ and ext/ were made by this tool\n')
    (WORK / 'app-build').mkdir(parents=True, exist_ok=True)
    LOG_FILE = open(WORK / 'app-build' / 'build.log', 'a')
    LOG_FILE.write(f'\n==== {time.strftime("%Y-%m-%d %H:%M:%S")} {iso}\n')
    # keep the Mac awake (not the display) while this process lives; caffeinate ends with it
    caf = subprocess.Popen(['caffeinate', '-i', '-w', str(os.getpid())], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t_all = time.time()
    redo = False
    try:
        for i, (name, title, est, fn) in enumerate(steps, 1):
            if not redo and stamp_ok(name, fp):
                say(f'[{i}/{len(steps) + 1}] {title}: already done')
                continue
            redo = True
            (STATE / f'{name}.done').unlink(missing_ok=True)
            say(f'[{i}/{len(steps) + 1}] {title} (about {est})...')
            t0 = time.time()
            fn()
            stamp(name, fp)
            if name == 'harness':
                stamp('recompile', fp)   # its output was used up by the compile (see step_harness)
            say(f'      done in {minutes(time.time() - t0)}')
        say(f'[{len(steps) + 1}/{len(steps) + 1}] Make the app...')
        app, iso_mode = step_app(iso, output, args.iso_link, aot and (VU1AOT / 'vu1_aot.dylib').is_file())
    except KeyboardInterrupt:
        say()
        say('Stopped. Start the tool again to continue from the step that was running.')
        return 130
    except BuildError as e:
        say()
        say(f'The build stopped: {e}')
        say(f'Everything this tool printed is also in {WORK / "app-build/build.log"}. '
            'Start the tool again to retry from this step.')
        return 1
    finally:
        caf.terminate()

    say()
    say(f'Done in {minutes(time.time() - t_all)}: {app}')
    if iso_mode == 'link':
        say(f'   The app uses your disc image where it is now ({iso}): keep it there.')
    say('   Double-click it to play (drag it to Applications if you like). Keyboard and pad controls: README.md, "Play it".')
    say(f'   Saves: {SUPPORT}/mc0   Log: {APP_LOGS}/play.log')
    say('   The app contains the game recompiled from your disc and your disc image: it is for your own use only.')
    left = sum(folder_gb(REPO / d) for d in BUILD_OUTPUTS)
    clean = args.clean_after or (interactive and ask(
        f'Delete the intermediate build files ({left:.1f} GB in work/ and ext/)? The app does not need them; '
        'keeping them makes a rebuild after an update much faster.', default=False))
    if clean:
        if not fresh_checkout():
            say('   not deleted: work/ or ext/ existed before this tool first ran here (a development checkout?), '
                'so it leaves them alone.')
        else:
            for d in BUILD_OUTPUTS:
                make_writable_and_remove(REPO / d)
            for f in STATE.glob('*.done'):
                f.unlink()
            say('   intermediate files deleted')
    return 0


if __name__ == '__main__':
    # Ctrl-C reaches the whole process group; let run() stop its child and report
    signal.signal(signal.SIGINT, signal.default_int_handler)
    signal.signal(signal.SIGTERM, signal.default_int_handler)   # closing the Terminal window: stop the step cleanly
    signal.signal(signal.SIGHUP, signal.default_int_handler)
    try:
        sys.exit(main())
    except BuildError as e:
        say(f'Stopped: {e}')
        sys.exit(1)
    except KeyboardInterrupt:
        say()
        say('Stopped.')
        sys.exit(130)
