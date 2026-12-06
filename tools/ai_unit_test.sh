#!/bin/sh
# Unit-level differential tests of the rewrites (docs/REWRITE.md §29): replays the samples captured with
# PES6_UNIT_CAPTURE (a normal headless run) through the differential check, offline (no emulator loop, seconds).
#
#   tools/ai_unit_test.sh [<samples dir>] [<rewrite list: group(s) or hex addresses; default aiclassic>] [cases]
# With "cases" it also replays every hand-made edge case of tools/ai_unit_cases.txt whose rewrite is in the list (the
# same samples with some RAM poked before both legs, to reach branches the captured states do not).
# Environment: BIN (default work/harness-build/pes6_headless; a private build: work/harness-build-*/...), T (timeout s,
# 600). Exit 0 = every comparison identical, 1 = some differed, 2 = nothing compared / error.
# The samples contain game RAM: they live under work/ and are never committed. Capture example (docs/REWRITE.md §29):
#   BIN=$PWD/work/harness-build-x/pes6_headless PAD=recomp/harness/pad/cpu_vs_cpu_full.txt EXIT_VB=16000 \
#     tools/rewrite_run.sh unit_cap PES6_UNIT_CAPTURE=989920 PES6_UNIT_DIR=$PWD/work/unit/s1 PES6_UNIT_FROM_VB=6000
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIR="${1:-$ROOT/work/unit/s1}"
LIST="${2:-aiclassic}"
BIN="${BIN:-$ROOT/work/harness-build/pes6_headless}"
T="${T:-600}"
[ -x "$BIN" ] || { echo "no build at $BIN"; exit 2; }
[ -f "$DIR/base.ram.gz" ] || { echo "no samples in $DIR"; exit 2; }
OUT=$(mktemp -t ai_unit)
run() { # <label> [pokes]
    PES6_REWRITE_VERIFY_POKE="$2" perl -e '$t=shift; $pid=fork; if(!$pid){setpgrp(0,0); exec @ARGV} $SIG{ALRM}=sub{kill -9, -$pid; kill -9, $pid}; alarm $t; waitpid($pid,0); exit($?>>8)' \
        "$T" "$BIN" --unit "$ROOT/work/boot/SLES_542.03" "$DIR" "$LIST" > "$OUT" 2>&1
    r=$?
    echo "== $1"
    grep -a '^\[unit\]\|^\[rewrite' "$OUT" | grep -v 'when .* is activated'
    [ $r -le 2 ] || tail -5 "$OUT"
    [ $r -gt $rc ] && rc=$r
}
rc=0
run samples ""
if [ "$3" = cases ]; then
    grep -v '^#' "$ROOT/tools/ai_unit_cases.txt" | while IFS='|' read -r name lst pokes; do
        case ",$LIST," in *",$lst,"*|*",aiclassic,"*) echo "$name|$pokes" ;; esac
    done > "$OUT.cases"
    while IFS='|' read -r name pokes; do run "$name" "$pokes"; done < "$OUT.cases"
    rm -f "$OUT.cases"
fi
rm -f "$OUT"
echo "== result: $([ $rc -eq 0 ] && echo IDENTICAL || echo "FAILED ($rc)")"
exit $rc
