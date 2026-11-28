#!/usr/bin/env python3
"""Census of the PS2X_* / PES6_* environment switches: where each one is read (file:line, first reader) and how
often the docs, README and launch scripts mention it. Switches that nobody documents are candidates for removal
or for a line in the docs (docs/NATIVE_ROADMAP.md, "Codice da ripulire").

usage: env_switches.py [--undocumented] [--max-mentions N]
Run from anywhere; paths are relative to the repository root. Reads ext/PS2Recomp (the patched runtime) if present.
"""
import argparse
import collections
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE_DIRS = ['ext/PS2Recomp/ps2xRuntime', 'ext/PS2Recomp/ps2xIOP', 'recomp/runtime', 'recomp/harness', 'recomp/tools']
DOC_FILES = ['README.md', 'recomp/play.sh', 'recomp/app/launcher.sh']
CODE_EXT = ('.cpp', '.h', '.mm', '.inl', '.c')
SWITCH = re.compile(r'"((?:PS2X|PES6)_[A-Z0-9_]+)"')


def walk(rel, exts):
    base = os.path.join(ROOT, rel)
    if os.path.isfile(base):
        yield rel
        return
    for d, _, files in os.walk(base):
        for f in files:
            if f.endswith(exts):
                yield os.path.relpath(os.path.join(d, f), ROOT)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--undocumented', action='store_true', help='only switches with no mention at all')
    ap.add_argument('--max-mentions', type=int, default=None, help='only switches mentioned at most N times')
    args = ap.parse_args()

    readers = collections.defaultdict(list)
    for rel in CODE_DIRS:
        for path in walk(rel, CODE_EXT):
            with open(os.path.join(ROOT, path), errors='replace') as f:
                for n, line in enumerate(f, 1):
                    for name in SWITCH.findall(line):
                        readers[name].append('%s:%d' % (path, n))

    docs = list(DOC_FILES) + ['docs/' + f for f in sorted(os.listdir(os.path.join(ROOT, 'docs'))) if f.endswith('.md')]
    text = ''
    for path in docs:
        p = os.path.join(ROOT, path)
        if os.path.exists(p):
            text += open(p, errors='replace').read()

    rows = []
    for name, where in readers.items():
        mentions = len(re.findall(r'\b%s\b' % re.escape(name), text))
        if args.undocumented and mentions:
            continue
        if args.max_mentions is not None and mentions > args.max_mentions:
            continue
        rows.append((mentions, name, where))
    rows.sort()
    print('%d switches (%d read in code)' % (len(rows), len(readers)))
    for mentions, name, where in rows:
        more = ' (+%d)' % (len(where) - 1) if len(where) > 1 else ''
        print('%3d  %-34s %s%s' % (mentions, name, where[0], more))


if __name__ == '__main__':
    main()
