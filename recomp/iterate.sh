#!/bin/sh
# Demand-driven loop: run the harness; if it stops on a function of the resident image that is not in the
# subset, add it to recomp/harness/seeds_main.txt, regenerate, rebuild, run again. usage: iterate.sh [max] [seconds]
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MAX="${1:-10}"; SECS="${2:-15}"
i=0
while [ $i -lt $MAX ]; do
  i=$((i+1))
  N=$(ls "$ROOT/work/runs" | wc -l | tr -d ' ')
  LOG="$ROOT/work/runs/iter_$(printf %03d $N).log"
  "$ROOT/recomp/run_headless.sh" "$LOG" "$SECS" || exit 1
  T=$(grep -o "missing-target\] kind=[A-Za-z]* op=[A-Za-z ]* source=0x[0-9a-f]* target=0x[0-9a-f]*" "$LOG" | head -1 | sed 's/.*target=0x//')
  [ -z "$T" ] && { echo "no missing target in $LOG"; break; }
  V=$((0x$T))
  if [ $V -lt 1048576 ] || [ $V -ge 3608960 ]; then echo "missing target 0x$T is outside the resident text: stop ($LOG)"; break; fi
  if grep -qi "^$T\b" "$ROOT/recomp/harness/seeds_main.txt"; then echo "0x$T already a seed: stop ($LOG)"; break; fi
  echo "$T" >> "$ROOT/recomp/harness/seeds_main.txt"
  echo "iteration $i: added 0x$T"
  "$ROOT/recomp/regen_subset.sh" | head -2
done
