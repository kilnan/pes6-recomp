#!/bin/sh
# Build (incrementally) and run the headless harness with a hard wall-clock guard. usage: run_headless.sh <log> [seconds]
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG="$1"; SECS="${2:-20}"
ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
export PS2X_VBLANK_HZ="${PS2X_VBLANK_HZ:-50}"     # PAL game: 50 vblanks per second
export PS2X_REALTIME="${PS2X_REALTIME-1}"        # guest time follows the host clock when the guest is slower (set empty to disable)
export PS2X_MC_ROOT="${PS2X_MC_ROOT:-$ROOT/mc0}"   # memory card 1 = mc0/, card 2 = mc1/ (host folders)   # any name; the first image in disc/
(nice -n 10 ninja -C "$ROOT/work/ps2runtime-build" -j3 ps2_runtime > "$ROOT/work/ps2runtime-build/build-inc.log" 2>&1) || { tail -30 "$ROOT/work/ps2runtime-build/build-inc.log"; exit 1; }
(cd "$ROOT/work/harness-build" && nice -n 10 ninja -j3 > build.log 2>&1) || { tail -30 "$ROOT/work/harness-build/build.log"; exit 1; }
set +e
perl -e 'alarm shift; exec @ARGV' $((SECS + 30)) "$ROOT/work/harness-build/pes6_headless" "$ROOT/work/boot/SLES_542.03" \
    "$ISO" "$SECS" "$ROOT/work/disc" 2>&1 | head -c 20000000 > "$LOG"
echo "rc=$? lines=$(wc -l < "$LOG")"
