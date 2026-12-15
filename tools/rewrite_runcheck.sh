#!/bin/bash
# Compare rewrite runs with a reference run (tools/rewrite_run.sh output dirs).
# usage: tools/rewrite_runcheck.sh <run-name prefix> <reference run dir name>
# prints per run: "ok (N)" (the first N hash lines equal the reference), "DIVERSO da vbX" (first different vblank),
# "in corso" (still running) or "vuoto"; and how many rewrites the run installed (0 = it tested nothing).
cd "$(dirname "$0")/../work/portcheck-rewrite/runs" || exit 2
for d in "$1"*; do
  [ -d "$d" ] || continue
  f=$d/statehash.txt
  if pgrep -f "rewrite_run.sh $d( |$)" >/dev/null; then echo "$d: in corso"; continue; fi
  [ -s "$f" ] || { echo "$d: vuoto"; continue; }
  n=$(wc -l < "$f" | tr -d ' '); k=$(grep -ac '\[rewrite\] end' "$d/log.txt" 2>/dev/null)
  if head -n "$n" "$2/statehash.txt" | cmp -s - "$f"; then echo "$d: ok ($n) installate $k"
  else echo "$d: DIVERSO da $(diff <(head -n "$n" "$2/statehash.txt") "$f" | grep -m1 '^<' | awk '{print $3}') installate $k"; fi
done
