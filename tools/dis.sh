#!/bin/sh
# dis.sh <disfile> <start_hex> <end_hex>  -- print a slice of an objdump listing
python3 - "$@" <<'P'
import sys,re
f,lo,hi=sys.argv[1],int(sys.argv[2],16),int(sys.argv[3],16)
for l in open(f,errors='replace'):
    m=re.match(r'\s*([0-9a-f]+):\t',l)
    if m:
        a=int(m.group(1),16)
        if a>=hi: break
        if a>=lo: print(l.rstrip().replace('\t',' ')[:64])
P
