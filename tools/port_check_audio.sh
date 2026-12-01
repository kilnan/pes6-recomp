#!/bin/sh
# The `audio` profile of tools/port_check.sh (phase 3, docs/IOP_AUDIO.md §8). Not hooked in yet: port_check.sh
# sources this file and calls profile_audio like its other profiles (see "How to hook it" below).
#
#   audio   PS2X_DETERMINISTIC=1, boot -> menus -> match (mc_to_match_noentrance.txt) up to vb5400, SPU2 on with the
#           output only to a WAV in the run folder (PS2X_HEADLESS: never the speakers), PES6_AUDIO_CLIPS=1, the CRI
#           stream dumped (PS2X_SPU2_ADMA_DUMP for the emulated renderer, PES6_AUDIO_CRI_DUMP for ours: the same
#           file, only one of the two writes): statehash + scenes + counters.txt = the clip sequence ([pes6:clip]:
#           ADXT_StartAfs/ADXT_Stop and every change of a talk's state, with the vblank) + the sha of the CRI stream +
#           RMS per second of the WAV and of the stream (tools/audio_compare.py summary). WAV and stream are deleted
#           after hashing. AUDIO_ENV="NAME=value ..." adds switches (e.g. "PES6_AUDIO_CRI=native PES6_IOP_MODULES=min")
#           to make a reference of one path and check the same path later.
#   Comparing two different paths (emulated against native) is not an IDENTICO/DIVERSO question: keep both WAVs
#   and streams (AUDIO_KEEP=1) and use tools/audio_compare.py wav|stream|clips.
#
# How to hook it into tools/port_check.sh (three edits):
#   1. after the profile_patch function:     . "$ROOT/tools/port_check_audio.sh"
#   2. in the case of the main loop:         audio) profile_audio ;;
#   3. in the usage line and PROFILES:       add "audio" (it is not in the default list on purpose: it takes ~2.5 min
#                                            and it needs PS2X_AUDIO=1, which the other profiles turn off)
# The profile uses port_check.sh's game_env, run_game, $D, $ROOT and $EXIT_VB.
#
# Standalone use (a run folder of its own, same files): tools/port_check_audio.sh <folder> [seconds]
#   BIN=<pes6_headless> AUDIO_ENV="..." tools/port_check_audio.sh work/iopaudio/runs/pc-audio

profile_audio() {
    (EXIT_VB=${AUDIO_EXIT_VB:-5400}
     game_env
     export PS2X_AUDIO=1 PS2X_HEADLESS=1 PES6_AUDIO_CLIPS=1 PS2X_WAV_OUT="$D/out.wav"
     export PS2X_SPU2_ADMA_DUMP="$D/cri.raw" PES6_AUDIO_CRI_DUMP="$D/cri.raw"
     for kv in $AUDIO_ENV; do export "$kv"; done
     run_game || exit 1
     { grep -ao '\[pes6:clip\] vb.*' "$D/log.txt"
       python3 "$ROOT/tools/audio_compare.py" summary "$D/out.wav" "$D/cri.raw"
     } > "$D/counters.txt" || exit 1
     [ "${AUDIO_KEEP:-0}" = 1 ] || rm -f "$D/out.wav" "$D/cri.raw"
     grep -q '^wav ' "$D/counters.txt" || { echo "  no WAV summary"; exit 1; })
}

# standalone: the same run without port_check.sh (its game_env/run_game, simplified)
if [ "$(basename "$0")" = port_check_audio.sh ]; then
    ROOT="$(cd "$(dirname "$0")/.." && pwd)"
    [ $# -ge 1 ] || { sed -n '2,30p' "$0"; exit 2; }
    D="$(mkdir -p "$1" && cd "$1" && pwd)"
    SECS="${2:-150}"
    BIN="${BIN:-$ROOT/work/harness-build/pes6_headless}"
    free_kb=$(df -k "$ROOT" | awk 'NR==2{print $4}')
    [ "$free_kb" -lt 4194304 ] && { echo "less than 4 GB free: stop"; exit 2; }
    # the user playing = PES 6.app's game process not started by a scripted run (those sit under a perl timeout guard);
    # the same test as tools/rewrite_run.sh (pgrep -f on the path also matched other shells' command lines)
    for p in $(pgrep -x pes6-game); do
        ps -o command= -p "$(ps -o ppid= -p "$p" | tr -d ' ')" 2>/dev/null | grep -q '^perl' || { echo "the user is playing (PES 6.app): stop"; exit 2; }
    done
    EXIT_VB=${AUDIO_EXIT_VB:-5400}
    game_env() {
        ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
        rm -rf "$D"; mkdir -p "$D"
        cp -R "$ROOT/work/optsave/cards/good" "$D/mc0"
        export PS2X_MC_ROOT="$D/mc0" PS2X_VBLANK_HZ=50 PS2X_GS_BACKEND=metal PS2X_DETERMINISTIC=1
        export PS2X_STATE_HASH_EVERY=50 PS2X_EXIT_AT_VB=$EXIT_VB PES6_SCENE_LOG=1 PES6_SKIP_INTRO=1 PES6_SKIP_ENTRANCE=1
        export PS2X_PAD_SCRIPT="$ROOT/recomp/harness/pad/mc_to_match_noentrance.txt"
        export PS2X_VU1_AOT="$ROOT/work/vu1aot/vu1_aot.dylib" PES6_GS_RENDERER=fast PS2X_GS_RENDERER=fast
        unset PS2X_REALTIME
    }
    run_game() {
        (cd "$D" && perl -e '$t=shift; $pid=fork; if(!$pid){setpgrp(0,0); exec @ARGV} $SIG{ALRM}=sub{kill -9, -$pid; kill -9, $pid}; alarm $t; waitpid($pid,0); exit($?>>8)' \
            $((SECS + 120)) nice -n 5 "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" 100000 "$ROOT/work/disc" > "$D/log.txt" 2>&1)
        grep -q 'PS2X_EXIT_AT_VB: vblank' "$D/log.txt" || { echo "  run did not reach vb$EXIT_VB (see $D/log.txt)"; return 1; }
        grep '^\[statehash\]' "$D/log.txt" > "$D/statehash.txt"
        grep '^\[pes6:scene\]' "$D/log.txt" > "$D/scenes.txt"
    }
    profile_audio; rc=$?
    echo "rc=$rc $(wc -l < "$D/counters.txt" 2>/dev/null) counter lines in $D"
    exit $rc
fi
