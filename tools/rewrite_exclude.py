#!/usr/bin/env python3
"""Comment out the registration of one rewrite, with the reason, so it is no longer installed.
usage: tools/rewrite_exclude.py <recomp/game/file.cpp> <0xADDR> "<reason>"
"""
import re, sys
path, addr, why = sys.argv[1], sys.argv[2], sys.argv[3]
lines = open(path).read().split('\n')
n = 0
for i, l in enumerate(lines):
    st = l.strip()
    if st.startswith('//'):
        continue
    if re.search(r'"Pes6[A-Za-z0-9_]*",\s*%s\b' % addr, l, re.I) and re.match(r'\s*[a-zA-Z0-9_:]+\(', l):
        ind = l[:len(l) - len(l.lstrip())]
        lines[i] = ind + '// excluded: ' + why + '\n' + ind + '// ' + st
        n += 1
        break
open(path, 'w').write('\n'.join(lines))
print(path, addr, 'excluded' if n else 'NOT FOUND')
