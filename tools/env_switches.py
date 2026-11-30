#!/usr/bin/env python3
"""Census of the PS2X_* / PES6_* environment switches: where each one is read (file:line, first reader) and how
often the docs, README and launch scripts mention it. Switches that nobody documents are candidates for removal
or for a line in the docs (docs/NATIVE_ROADMAP.md, "Codice da ripulire").

usage: env_switches.py [--undocumented] [--max-mentions N]
       env_switches.py --check        every switch read in code has a line in tools/switches.tsv and vice versa,
                                      and docs/SWITCHES.md is up to date
       env_switches.py --write-doc    writes docs/SWITCHES.md from tools/switches.tsv + the readers found in code
Run from anywhere; paths are relative to the repository root. Reads ext/PS2Recomp (the patched runtime) if present.
"""
import argparse
import collections
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE_DIRS = ['ext/PS2Recomp/ps2xRuntime', 'ext/PS2Recomp/ps2xIOP', 'recomp/runtime', 'recomp/game', 'recomp/harness', 'recomp/tools']
DOC_FILES = ['README.md', 'recomp/play.sh', 'recomp/app/launcher.sh']
CODE_EXT = ('.cpp', '.h', '.mm', '.inl', '.c')
SWITCH = re.compile(r'"((?:PS2X|PES6)_[A-Z0-9_]+)"')
# launch, panel and build scripts: names are not quoted there, any mention counts as a reader
SCRIPT_FILES = ['recomp/app/launcher.sh', 'recomp/play.sh', 'recomp/app/config_panel.swift', 'recomp/setup.sh',
                'recomp/app/build_app.py', 'recomp/run_headless.sh', 'recomp/vu1_aot.sh']
SCRIPT_SWITCH = re.compile(r'\b((?:PS2X|PES6)_[A-Z0-9_]*[A-Z0-9])\b')


def walk(rel, exts):
    base = os.path.join(ROOT, rel)
    if os.path.isfile(base):
        yield rel
        return
    for d, _, files in os.walk(base):
        for f in files:
            if f.endswith(exts):
                yield os.path.relpath(os.path.join(d, f), ROOT)


CATALOGUE = os.path.join(ROOT, 'tools', 'switches.tsv')
DOC = os.path.join(ROOT, 'docs', 'SWITCHES.md')
STATES = ('utente', 'prova', 'diagnostica', 'interno', 'da rimuovere')


def find_readers():
    readers = collections.defaultdict(list)
    for rel in CODE_DIRS:
        for path in walk(rel, CODE_EXT):
            with open(os.path.join(ROOT, path), errors='replace') as f:
                for n, line in enumerate(f, 1):
                    for name in SWITCH.findall(line):
                        readers[name].append('%s:%d' % (path, n))
    for path in SCRIPT_FILES:
        p = os.path.join(ROOT, path)
        if not os.path.exists(p):
            continue
        with open(p, errors='replace') as f:
            for n, line in enumerate(f, 1):
                for name in SCRIPT_SWITCH.findall(line):
                    if name not in readers or not any(w.startswith(path + ':') for w in readers[name]):
                        readers[name].append('%s:%d' % (path, n))
    return readers


def load_catalogue():
    rows, errors = {}, []
    with open(CATALOGUE, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            parts = line.split('\t')
            if len(parts) != 4:
                errors.append('switches.tsv:%d: %d fields, 4 wanted' % (n, len(parts)))
                continue
            name, state, default, purpose = parts
            if state not in STATES:
                errors.append('switches.tsv:%d: %s: state "%s" (one of %s)' % (n, name, state, ', '.join(STATES)))
            if name in rows:
                errors.append('switches.tsv:%d: %s twice' % (n, name))
            rows[name] = (state, default, purpose)
    return rows, errors


def check(readers):
    rows, errors = load_catalogue()
    for name in sorted(set(readers) - set(rows)):
        errors.append('%s: read in code (%s) but not in tools/switches.tsv' % (name, readers[name][0]))
    for name in sorted(set(rows) - set(readers)):
        errors.append('%s: in tools/switches.tsv but no longer read in code' % name)
    if not errors:
        current = open(DOC, encoding='utf-8').read() if os.path.exists(DOC) else ''
        if current != doc_text(readers, rows):
            errors.append('docs/SWITCHES.md is not up to date: run tools/env_switches.py --write-doc')
    for e in errors:
        print(e)
    counts = collections.Counter(r[0] for r in rows.values())
    print('%d switches in code, %d in the catalogue (%s): %s' % (len(readers), len(rows),
          ', '.join('%s %d' % (st, counts[st]) for st in STATES), 'ok' if not errors else '%d problem(s)' % len(errors)))
    return 1 if errors else 0


def doc_text(readers, rows):
    out = ['# Interruttori (variabili d\'ambiente `PS2X_*` e `PES6_*`)', '',
           'Generato da `tools/env_switches.py --write-doc` a partire da `tools/switches.tsv` (scopo, default, stato) e dal',
           'codice (dove la variabile viene letta). Non modificare a mano: si cambia `switches.tsv` e si rigenera.',
           '`tools/env_switches.py --check` (anche in `tools/port_check.sh`) segnala uno switch nuovo senza riga o una riga',
           'di uno switch che il codice non legge più.', '',
           'Stato:',
           '- **utente**: impostazione per chi gioca (pannello `pes6-config`, `settings.txt`, `launcher.sh`, `play.sh`);',
           '- **prova**: funzione sperimentale o percorso alternativo, solo su richiesta;',
           '- **diagnostica**: log, dump, contatori, misure, strumenti di test; sempre opt-in;',
           '- **interno**: impostata dal programma o dagli script, non a mano;',
           '- **da rimuovere**: superata o morta, da togliere alla prossima occasione con una verifica.', '']
    counts = collections.Counter(r[0] for r in rows.values())
    out.append('Totale %d: %s.' % (len(rows), ', '.join('%s %d' % (st, counts[st]) for st in STATES)))
    for st in STATES:
        names = sorted(n for n in rows if rows[n][0] == st)
        if not names:
            continue
        out += ['', '## %s (%d)' % (st, len(names)), '', '| Switch | Default | Scopo | Letto in |', '|---|---|---|---|']
        for name in names:
            _, default, purpose = rows[name]
            where = readers[name][0].rsplit(':', 1)[0]  # file only: line numbers would make the doc stale at every edit
            short = where.replace('ext/PS2Recomp/ps2xRuntime/src/lib/', 'rt/').replace('ext/PS2Recomp/', '')
            files = sorted({w.rsplit(':', 1)[0] for w in readers[name]})
            more = ' (+%d)' % (len(files) - 1) if len(files) > 1 else ''
            out.append('| `%s` | %s | %s | `%s`%s |' % (name, default, purpose, short, more))
    out.append('')
    out.append('`rt/` = `ext/PS2Recomp/ps2xRuntime/src/lib/` (il runtime con le nostre patch, `recomp/patches/ps2recomp-local.patch`).')
    return '\n'.join(out) + '\n'


def write_doc(readers):
    rows, errors = load_catalogue()
    if errors or set(rows) != set(readers):
        print('the catalogue does not match the code: run --check first')
        return 1
    with open(DOC, 'w', encoding='utf-8') as f:
        f.write(doc_text(readers, rows))
    print('wrote %s (%d switches)' % (os.path.relpath(DOC, ROOT), len(rows)))
    return 0


def main():
    if '--check' in sys.argv[1:]:
        sys.exit(check(find_readers()))
    if '--write-doc' in sys.argv[1:]:
        sys.exit(write_doc(find_readers()))
    ap = argparse.ArgumentParser()
    ap.add_argument('--undocumented', action='store_true', help='only switches with no mention at all')
    ap.add_argument('--max-mentions', type=int, default=None, help='only switches mentioned at most N times')
    args = ap.parse_args()

    readers = find_readers()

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
