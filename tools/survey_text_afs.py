#!/usr/bin/env python3
"""Survey 0_TEXT/E_TEXT: unwrap Konami 32-byte wrapper (zlib) and histogram inner content. Also flags entries
that look like EE code (jr ra density) or VU microcode. usage: survey_text_afs.py <iso> <member>"""
import sys, os, struct, zlib, collections
sys.path.insert(0, os.path.dirname(__file__))
from afs import AFS
import konami
a = AFS(sys.argv[1], sys.argv[2])
kinds = collections.Counter(); bytes_in = collections.Counter(); bytes_out = collections.Counter()
inner = collections.defaultdict(collections.Counter)
codey = []; bad = 0
for i in range(a.n):
    b = a.read(i)
    if konami.is_wrapped(b):
        try:
            typ, out = konami.unpack(b)
        except Exception as e:
            bad += 1; continue
        k = "wrap type %02x %s" % (typ, "zlib" if b[2] else "raw")
        kinds[k] += 1; bytes_in[k] += len(b); bytes_out[k] += len(out)
        inner[k][out[:4].hex()] += 1
        n = out.count(b"\x08\x00\xe0\x03")
        if n > 20 and n * 400 > len(out): codey.append((i, k, len(out), n))
    else:
        k = "unwrapped " + b[:4].hex(); kinds[k] += 1; bytes_in[k] += len(b); bytes_out[k] += len(b)
print("entries", a.n, "inflate failures", bad)
for k, v in sorted(kinds.items(), key=lambda x: -bytes_in[x[0]]):
    print("%-28s n=%5d packed=%10d unpacked=%10d  inner magics: %s" % (k, v, bytes_in[k], bytes_out[k],
          ", ".join("%s x%d" % kv for kv in inner[k].most_common(4))))
print("entries with MIPS-code-like density:", codey[:20])
