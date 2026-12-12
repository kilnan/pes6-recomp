#!/bin/sh
# Phase 4 (docs/REWRITE.md §5): one headless run of the private build with the environment of port_check's base profile
# (deterministic, fast GS, no options), for the differential checks on long matches.
#
#   tools/rewrite_run.sh <name> [NAME=value ...]
# The run goes to work/portcheck-rewrite/runs/<name>/ (log.txt, statehash.txt, scenes.txt, rewrite.txt = the
# [rewrite] lines). Environment: BIN (default work/harness-build-rewrite/pes6_headless), PAD (default the base
# profile's mc_to_match_noentrance.txt; e.g. work/native/pads/cpu_vs_cpu.txt), EXIT_VB (5200), T (timeout in s, 1500),
# ENTRANCE (set: the entrance is not skipped).
# One emulator at a time for all the phase-4 runs by default: it waits for the lock work/portcheck-rewrite/.lock (the
# one tools/rewrite_check.sh's copy of port_check takes). JOBS=N (docs/SPEED.md) allows N runs at once, each in its own
# slot (.lock, .lock2, ...). Stops if less than 4 GB are free or the user is playing.
# Speed profiles (docs/SPEED.md), same guest state as the plain run:
#   FAST=1   no real-time pacing (PS2X_UNPACED), VU1 on its own thread in fast mode: statehash ee/spr/iop identical,
#            "more" (VU/GS memories) may differ while the VU1 thread is busy;
#   LOGIC=1  no real-time pacing, frame-wait laps skipped (PES6_SPIN_SKIP), no VU1 and no GS uploads (PS2X_VU1_OFF,
#            PS2X_GS_NO_UPLOAD): no 3D picture; ee/spr/iop identical to a run with the VU1 except the pictures the game
#            reads back from the GS and what it makes of them. XCMP=1 (in both runs of a comparison across profiles)
#            hands the game zeros for every read-back (PS2X_GS_READBACK_ZERO), so the whole EE RAM can be compared.
# The final acceptance of a change stays a run with the VU1 (plain or FAST) compared without exclusions.
#   WALL=1   (with any profile) the timing wall (PS2X_IOP_FRAME_CLOCK, docs/PORT_PLAN.md §5): the IOP runs once per vblank
#            start instead of following the EE's cycles, so a change that makes EE code faster or slower (a native
#            replacement of an SDK boundary) still meets the same IOP state at the same vblank. Compare WALL runs only
#            with WALL runs: it is another timeline than the plain one.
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
JOBS="${JOBS:-1}"
LOCK=""
until [ -n "$LOCK" ]; do
    i=1
    while [ $i -le "$JOBS" ]; do
        l="$PC/.lock"; [ $i -gt 1 ] && l="$PC/.lock$i"
        if mkdir "$l" 2>/dev/null; then LOCK="$l"; break; fi
        i=$((i + 1))
    done
    [ -n "$LOCK" ] || sleep 10
done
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
on() { [ -n "$1" ] && [ "$1" != 0 ]; }
on "$FAST" && on "$LOGIC" && { echo "FAST and LOGIC together: pick one"; exit 2; }
on "$FAST" && export PS2X_UNPACED=1 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast
on "$LOGIC" && export PS2X_UNPACED=1 PS2X_VU1_OFF=1 PS2X_GS_NO_UPLOAD=1 PES6_SPIN_SKIP=1
# XCMP=1: the run is compared with a run of another profile (LOGIC against a run with the VU1): every GS read-back
# gives zeros, in both runs. Not needed between two runs of the same profile.
on "$XCMP" && export PS2X_GS_READBACK_ZERO=1
on "$WALL" && export PS2X_IOP_FRAME_CLOCK=1
for kv in "$@"; do export "$kv"; done
start=$(date +%s)
# own process group, killed whole after T seconds
(cd "$D" && perl -e '$t=shift; $pid=fork; if(!$pid){setpgrp(0,0); exec @ARGV} $SIG{ALRM}=sub{kill -9, -$pid; kill -9, $pid}; alarm $t; waitpid($pid,0); exit($?>>8)' \
    "$T" nice -n 5 "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" 100000 "$ROOT/work/disc" > "$D/log.txt" 2>&1)
rm -rf "$D/mc0"
# (a [statehash] line can follow another thread's unfinished line: take the records wherever they are)
grep -ao '\[statehash\] vb[0-9]* ee [0-9a-f]\{16\} spr [0-9a-f]\{16\} iop [0-9a-f]\{16\} more [0-9a-f]\{16\}' "$D/log.txt" > "$D/statehash.txt"
grep -a '^\[pes6:scene\]' "$D/log.txt" > "$D/scenes.txt"
grep -a '^\[rewrite' "$D/log.txt" > "$D/rewrite.txt"
echo "$NAME: $(($(date +%s) - start)) s, $(grep -ac . "$D/statehash.txt") hashes, last $(tail -1 "$D/statehash.txt" | cut -c1-60)"
grep -q 'PS2X_EXIT_AT_VB: vblank' "$D/log.txt" || { echo "  run did not reach vb$EXIT_VB (see $D/log.txt)"; exit 1; }
# every 50 vblanks from vb50 up to the exit, once each, or the comparison would skip what is missing
expected=$(( (EXIT_VB - 1) / 50 ))
got=$(awk '{print $2}' "$D/statehash.txt" | sort -u | wc -l | tr -d ' ')
lines=$(grep -c . "$D/statehash.txt")
[ "$got" = "$expected" ] && [ "$lines" = "$expected" ] || { echo "  statehash: $lines records, $got distinct vblanks, $expected expected"; exit 1; }
exit 0
