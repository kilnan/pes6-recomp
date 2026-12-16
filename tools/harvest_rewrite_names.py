#!/usr/bin/env python3
"""Collect the names and roles of game functions in recomp/game/*.cpp and *.inc.

Writes docs/rewrite_catalog.tsv (every registered rewrite: active, excluded or parked, with the role text of the
comment that describes it) and adds to docs/function_names.tsv the active rewrites that have no row there yet
(confidence V = behaviour verified exact by the differential checks, name descriptive).
Pass --check-log a PES6_REWRITE=all log to check the registry before writing either TSV.
"""
import argparse
import glob
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = os.path.join(ROOT, 'recomp', 'game')
REG = re.compile(r'"((?:Pes6|PrimElement_|adxstmf?_)\w+)",\s*'
                 r'(?:(?:\.group\s*=\s*)?"\w+",\s*)?(?:\.addr\s*=\s*)?'
                 r'(0x[0-9A-Fa-f]{5,8}|game::fn::\w+)u?\b'
                 r'(?:\s*,\s*(?:\.run\s*=\s*)?&?([A-Za-z_][\w:]*))?')
NAMED = re.compile(r'\bRewrite\s+(\w+)\s*\{\s*\.name\s*=')
# The two model draw heads use the same selector for name, address and function.
CHOICE = re.compile(r'\b(\w+)\s*\?\s*("[\w]+"|0x[\da-fA-F]+u?)\s*:\s*("[\w]+"|0x[\da-fA-F]+u?)')

def addresses():
    with open(os.path.join(ROOT, 'recomp', 'runtime', 'pes6_game_types.h')) as f:
        return {'game::fn::' + key: int(value, 16) for key, value in
                re.findall(r'constexpr\s+uint32_t\s+(\w+)\s*=\s*(0x[\da-fA-F]+)', f.read())}

def registrations(lines, constants):
    for i, line in enumerate(lines):
        if '"' not in line:
            continue
        excluded = line.lstrip().startswith('//') or '(void)' in line
        # A designated initializer can be kept for diagnostics without add().
        named = NAMED.search(line)
        if named:
            var = named.group(1)
            for other in lines[i + 1:]:
                code = other.partition('//')[0].strip()
                if code == '}' or NAMED.search(code):
                    break
                if re.fullmatch(r'\(void\)\s*' + var + r'\s*;', code):
                    excluded = True
                    break
                if re.fullmatch(r'add\(\s*' + var + r'\s*\);', code):
                    break
        variants = [line]
        if CHOICE.search(line):
            variants = [CHOICE.sub(r'\2', line), CHOICE.sub(r'\3', line)]
        for variant in variants:
            for name, key, ident in REG.findall(variant):
                addr = int(key, 16) if key.startswith('0x') else constants[key]
                yield name, addr, ident, excluded

def module_for(addr):
    # Match overlay range in the runtime image map. Historical catalogs
    # grouped the free-training AI jobs with the game overlay.
    if 0x8F6000 <= addr < 0x92ED80:
        return 'training_free'
    return 'game' if addr >= 0x61F800 else 'main'

def check_registry(rows, path):
    from port_sample import REG as installed

    with open(path, errors='replace') as f:
        entries = {(int(addr, 16), image or 'main', name)
                   for addr, name, image in installed.findall(f.read())}
    if not entries:
        raise SystemExit(f'No rewrite registrations in {path}')
    # A PC may have several registered aliases. The catalog keeps one of them.
    active = {(addr, module_for(addr), name) for addr, (name, _, status, _) in rows.items()
              if status == 'active'}
    known = {(addr, image) for addr, image, _ in active}
    missing = {entry for entry in entries if entry[:2] not in known}
    stale = active - entries
    if missing or stale:
        lines = [f'{label} 0x{addr:06X} {image} {name}'
                 for label, diff in [('missing from catalog', missing), ('missing from log', stale)]
                 for addr, image, name in sorted(diff)]
        raise SystemExit('\n'.join(lines))
    print(f'{len(known)} active addresses match {path}')

def parked_files():
    src = open(os.path.join(GAME, 'rewrite.cpp')).read()
    out = set()
    for m in re.finditer(r'//\s*(add\w+Rewrites)\(\);\s*//\s*parked', src):
        out.add(m.group(1))
    return out

def comment_above(lines, ident):
    if not ident:
        return ''
    ident = ident.split('::')[-1]
    d = re.compile(r'^\s*(?:static\s+|inline\s+)*[A-Za-z_][\w:<>]*\s+%s\s*\(' % re.escape(ident))
    for i, l in enumerate(lines):
        if d.match(l) and ';' not in l:
            k = i - 1
            block = []
            while k >= 0 and lines[k].strip().startswith('//'):
                block.insert(0, lines[k].strip().lstrip('/ ').strip())
                k -= 1
            if block:
                r = ' '.join(block)
                r = re.sub(r'^(0x)?[0-9A-Fa-f]{6}[.:]?\s*(\([^)]*\))?[:.]?\s*', '', r)
                return re.sub(r'\s+', ' ', r)[:400]
    return ''

def role_for(lines, addr, ident=None):
    r = comment_above(lines, ident)
    if r:
        return r
    pat = re.compile(r'(0x)?0*%X\b' % addr, re.I)
    for i, l in enumerate(lines):
        s = l.strip()
        if s.startswith('//') and pat.search(s) and not re.search(r'excluded|parked', s):
            text = [s.lstrip('/ ').strip()]
            for k in range(i + 1, min(i + 6, len(lines))):
                t = lines[k].strip()
                if not t.startswith('//') or re.search(r'0x[0-9A-Fa-f]{6}\s*\(?Pes6', t):
                    break
                text.append(t.lstrip('/ ').strip())
            r = ' '.join(text)
            r = re.sub(r'^0x[0-9A-Fa-f]+\s*(\([^)]*\))?[:.]?\s*', '', r)
            return re.sub(r'\s+', ' ', r)[:400]
    return ''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check-log', metavar='PATH', help='require agreement with a PES6_REWRITE=all log')
    args = parser.parse_args()
    parked = parked_files()
    constants = addresses()
    rows = {}
    for path in sorted(glob.glob(os.path.join(GAME, '*.cpp')) + glob.glob(os.path.join(GAME, '*.inc'))):
        fname = os.path.basename(path)
        src = open(path, errors='replace').read()
        lines = src.split('\n')
        regfn = re.search(r'void\s+(?:pes6::rewrite::)?(add\w+Rewrites)\s*\(\s*\)\s*\{', src)
        lot_parked = bool(regfn and regfn.group(1) in parked)
        for name, addr, ident, excluded in registrations(lines, constants):
            status = 'excluded' if excluded else 'parked' if lot_parked else 'active'
            prev = rows.get(addr)
            if prev and prev[2] == 'active':
                continue
            rows[addr] = (name, fname, status, role_for(lines, addr, ident).rstrip())
    if args.check_log:
        check_registry(rows, args.check_log)
    out = os.path.join(ROOT, 'docs', 'rewrite_catalog.tsv')
    with open(out, 'w') as f:
        f.write('# Every game function rewritten in recomp/game (generated by tools/harvest_rewrite_names.py; do not edit).\n')
        f.write('# status: active = installed by PES6_REWRITE=all and verified exact; excluded = registration commented out\n')
        f.write('# (the reason is beside it in the file); parked = its lot is not installed. Roles marked "inferred" in the\n')
        f.write('# role text are readings, not confirmed meanings.\n')
        f.write('address\tmodule\tname\tstatus\tfile\trole\n')
        for addr in sorted(rows):
            name, fname, status, role = rows[addr]
            mod = module_for(addr)
            f.write('0x%06X\t%s\t%s\t%s\t%s\t%s\n' % (addr, mod, name, status, fname, role))
    names = os.path.join(ROOT, 'docs', 'function_names.tsv')
    have = set()
    for l in open(names):
        p = l.split('\t')
        if p and p[0].startswith('0x'):
            have.add(int(p[0], 16))
    added = 0
    with open(names, 'a') as f:
        for addr in sorted(rows):
            name, fname, status, role = rows[addr]
            if status != 'active' or addr in have:
                continue
            mod = module_for(addr)
            f.write('0x%06X\t%s\t%s\tV\t%s\trewrite in recomp/game/%s (verified exact)\n'
                    % (addr, mod, name, role.replace('\t', ' ') or 'see the rewrite', fname))
            added += 1
    counts = {}
    for v in rows.values():
        counts[v[2]] = counts.get(v[2], 0) + 1
    print('catalog:', len(rows), counts, '| added to function_names.tsv:', added)

if __name__ == '__main__':
    main()
