#!/bin/sh
# Phase 4 (docs/REWRITE.md §5): one headless run of the private build with the environment of port_check's base profile
# (deterministic, fast GS, no options), for the differential checks on long matches.
#
#   tools/rewrite_run.sh <name> [NAME=value ...]
# The run goes to work/portcheck-rewrite/runs/<name>/ (log.txt, statehash.txt, scenes.txt, rewrite.txt = the
# [rewrite] lines). Environment: BIN (default work/harness-build-rewrite/pes6_headless), PAD (default the base
# profile's mc_to_match_noentrance.txt; e.g. work/native/pads/cpu_vs_cpu.txt), EXIT_VB (5200), T (timeout in s, 1500),
# ENTRANCE (set: the entrance is not skipped).
# One emulator at a time for all the phase-4 runs: it waits for the lock work/portcheck-rewrite/.lock (the one
# tools/rewrite_check.sh's copy of port_check takes). Stops if less than 4 GB are free or the user is playing.
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NAME="$1"; [ -n "$NAME" ] || { echo "usage: $0 <name> [NAME=value ...]"; exit 2; }
shift
BIN="${BIN:-$ROOT/work/harness-build-rewrite/pes6_headless}"
PAD="${PAD:-$ROOT/recomp/harness/pad/mc_to_match_noentrance.txt}"
case "$PAD" in /*) ;; *) PAD="$ROOT/$PAD" ;; esac # (the run starts in its own folder)
EXIT_VB="${EXIT_VB:-5200}"
T="${T:-1500}"
[ -x "$BIN" ] || { echo "no build at $BIN"; exit 2; }
PC="$ROOT/work/portcheck-rewrite"
D="$PC/runs/$NAME"
mkdir -p "$PC/runs"
LOCK="$PC/.lock"
until mkdir "$LOCK" 2>/dev/null; do sleep 10; done
# (and not while tools/port_check.sh itself runs: one emulator at a time)
while [ -d "$ROOT/work/portcheck/.lock" ]; do sleep 10; done
trap 'rmdir "$LOCK" 2>/dev/null' EXIT
trap 'exit 1' INT TERM
free_kb=$(df -k "$ROOT" | awk 'NR==2{print $4}')
[ "$free_kb" -lt 4194304 ] && { echo "less than 4 GB free: stop"; exit 2; }
# the user playing = PES 6.app's game process started from the app (not one of the scripted app runs, which sit under a
# perl timeout guard)
user_playing() {
    for p in $(pgrep -x pes6-game); do
        ps -o command= -p "$(ps -o ppid= -p "$p" | tr -d ' ')" 2>/dev/null | grep -q '^perl' || return 0
    done
    return 1
}
while user_playing; do echo "the user is playing: waiting"; sleep 60; done

ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
rm -rf "$D"; mkdir -p "$D"
cp -R "$ROOT/work/optsave/cards/good" "$D/mc0"
unset PES6_REWRITE PES6_REWRITE_VERIFY PS2X_REALTIME
export PS2X_AUDIO=0 PS2X_MC_ROOT="$D/mc0" PS2X_VBLANK_HZ=50 PS2X_GS_BACKEND=metal PS2X_DETERMINISTIC=1
export PS2X_STATE_HASH_EVERY=50 PS2X_EXIT_AT_VB=$EXIT_VB PES6_SCENE_LOG=1 PES6_SKIP_INTRO=1
# ENTRANCE=1: the players' entrance is played (with a pad script that waits for it, e.g. mc_to_match.txt)
[ -n "$ENTRANCE" ] || export PES6_SKIP_ENTRANCE=1
export PS2X_PAD_SCRIPT="$PAD" PS2X_VU1_AOT="$ROOT/work/vu1aot/vu1_aot.dylib" PES6_GS_RENDERER=fast PS2X_GS_RENDERER=fast
for kv in "$@"; do export "$kv"; done
start=$(date +%s)
# own process group, killed whole after T seconds
(cd "$D" && perl -e '$t=shift; $pid=fork; if(!$pid){setpgrp(0,0); exec @ARGV} $SIG{ALRM}=sub{kill -9, -$pid; kill -9, $pid}; alarm $t; waitpid($pid,0); exit($?>>8)' \
    "$T" nice -n 5 "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" 100000 "$ROOT/work/disc" > "$D/log.txt" 2>&1)
rm -rf "$D/mc0"
grep -a '^\[statehash\]' "$D/log.txt" > "$D/statehash.txt"
grep -a '^\[pes6:scene\]' "$D/log.txt" > "$D/scenes.txt"
grep -a '^\[rewrite' "$D/log.txt" > "$D/rewrite.txt"
echo "$NAME: $(($(date +%s) - start)) s, $(grep -ac . "$D/statehash.txt") hashes, last $(tail -1 "$D/statehash.txt" | cut -c1-60)"
grep -q 'PS2X_EXIT_AT_VB: vblank' "$D/log.txt" || { echo "  run did not reach vb$EXIT_VB (see $D/log.txt)"; exit 1; }
exit 0
