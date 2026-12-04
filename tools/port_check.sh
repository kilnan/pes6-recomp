#!/bin/sh
# One command that says whether the port still behaves the same: IDENTICO / DIVERSO (and where).
#
#   tools/port_check.sh ref   [profile...]   record the reference (work/portcheck/ref/<profile>/)
#   tools/port_check.sh check [profile...]   run again and compare with the reference (default)
#   tools/port_check.sh list                 what each profile runs
# Profiles (default: all of them, one after the other; each is a headless run of the game build or a replay):
#   base    PS2X_DETERMINISTIC=1, boot -> menus -> match (mc_to_match_noentrance.txt, intro and entrance skipped),
#           emulated renderer (fast GS), no options: [statehash] of EE/SPR/IOP RAM every 50 vblanks + scene changes
#   user    the same with the user's options of the panel (native layer on the GPU, our renderer with its target, 16:9
#           culling, in-between frames, multitap, VU1 thread/fast, x2): statehash + scenes + 4 pictures of
#           our target and 4 of the GS target (PES6_OT_DUMP, half size, hashed then deleted)
#   wide    the user's options with the wide match made from the game's projection (the default PES6_WIDE, phase 2a,
#           docs/GAME_CAMERA.md §5): 4 pictures of our target (half size, hashed then deleted) + counters (fallbacks to
#           the GS picture, models/parts tested and culled per 250 vblanks, the probe's projection ratios). The game
#           state is not compared: a change in what is drawn moves the emulated time (GAME_CAMERA.md §4)
#   hud     the wide profile with our HUD (PES6_HUD=own, phase 2b, docs/GAME_HUD.md §9) and its checker: 4 pictures of
#           our target (half size, hashed then deleted) + the checker's counters (elements drawn by us identical to the
#           game's, by role; fallbacks; lists left alone). The game state is not compared (the HUD packets differ)
#   menus   the wide profile with the menus drawn into our target (PES6_MENUS=own, phase 2c, docs/GAME_MENUS.md §9): 10
#           pictures of the 2D frames of our target (PES6_MENUS_DUMP, half size, hashed then deleted) + the counters
#           (2D frames shown from our target / fallen back, draws taken / refused, triangles by anchor) and the
#           objects anchored by the game side. The game state is not compared (the packets carry the anchors). The menus'
#           options of GAME_MENUS.md §10 (on by default with PES6_MENUS=own since 1/12) are off here (=game/=off): the
#           profile stays the 2c path as it was
#   menushd the menus profile with those options at their default (texts sharp from the game's glyphs, sprites filtered
#           inside their quads, anchors in frames with 3D): the same 10 pictures + the counters, also the options' line
#           (copies by sampling mode, draws anchored in frames with 3D)
#   noraster (not in the default list) the menus profile with our HUD and the emulated GS not rasterizing what it does
#           not need to (PES6_GS_NORASTER=1, phase 2e, docs/GS_OFF.md): the same 10 pictures of the 2D frames and 4 of our
#           target as without it (hashed then deleted) + the counters ([own:target]/[own:menus] fallbacks, [gs:raster]:
#           what the GS still rasterizes and what it did not). The game state is not compared (as menus)
#   gsoff   the noraster profile with runtime defaults for PES6_GS_NORASTER, PES6_TEX_NATIVE and PES6_TEX_DEDUP
#           (docs/GS_OFF.md §8–10). PES6_NATIVE_NOPACKET at its default as in every profile. It checks the same 10 + 4
#           pictures (hashed then deleted; also compared with the noraster reference's: they must be the same) + the counters
#           (fallbacks, [gs:raster], [gs:stale]: reads of pages the GS did not draw). The other game profiles
#           set the switches to 0 as a baseline, then apply their own settings.
#   native  native layer on the host (PES6_NATIVE=all, no GPU transform) and PES6_LOCK=0:0:9: statehash + scenes +
#           PES6_NATIVE_OUTHASH (one hash per part the native layer emitted)
#   replay  gs_replay of the recorded GS trace work/native/runs/heavy.trace.gz (fast renderer, x1): hash of every picture
#   audio   (not in the default list) SPU2 on, output to a WAV: clip sequence, CRI stream sha, RMS per second
#           (tools/port_check_audio.sh, docs/IOP_AUDIO.md §8); AUDIO_ENV="NAME=value ..." for another path
#   patch   recomp/patches/regen_local_patch.sh --check (the local patch reproduces ext/PS2Recomp) and
#           tools/env_switches.py --check (every switch in the code has its line in tools/switches.tsv)
# NOPACKET=0|1 and ZCLIP=0|1 force PES6_NATIVE_NOPACKET / PES6_NATIVE_ZCLIP (default: on with the GPU transform);
# KEEP=1 keeps the pictures (ot/, mn/) in the run directory instead of deleting them after hashing.
# Binary: work/harness-build/pes6_headless (BIN=... to use another). Runs go to work/portcheck/<ref|run>/<profile>/;
# the memory card is a private copy of work/optsave/cards/good (never the user's card). One run at a time (lock).
# Stops if less than 4 GB are free, or if the user is playing (PES 6.app's game process).
# Exit code: 0 = identical, 1 = different, 2 = could not run.
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MODE="${1:-check}"; [ $# -gt 0 ] && shift
PROFILES="${*:-base user wide hud menus menushd gsoff native replay patch}"
BIN="${BIN:-$ROOT/work/harness-build/pes6_headless}"
REPLAY="${REPLAY:-$ROOT/work/harness-build/gs_replay}"
TRACE="${TRACE:-$ROOT/work/native/runs/heavy.trace.gz}"
EXIT_VB="${EXIT_VB:-5200}"          # the match starts at vb4179 with this script; ~1000 vblanks of play
HASH_EVERY=50
PC="$ROOT/work/portcheck"

case "$MODE" in
ref) OUT="$PC/ref" ;;
check) OUT="$PC/run" ;;
list) sed -n '/^# Profiles/,/^# Binary/p' "$0" | sed '$d'; exit 0 ;;
*) echo "usage: $0 ref|check|list [base user wide hud menus menushd gsoff native replay patch audio noraster]"; exit 2 ;;
esac

mkdir -p "$PC"
LOCK="$PC/.lock"
mkdir "$LOCK" 2>/dev/null || { echo "another port_check holds $LOCK"; exit 2; }
trap 'rmdir "$LOCK" 2>/dev/null' EXIT INT TERM
# one emulator at a time with the phase-4 runs (tools/rewrite_run.sh holds work/portcheck-rewrite/.lock and waits for
# this one): while that lock is held, give ours back and wait (not in rewrite_check.sh's copy, whose own lock it is)
OTHER="$ROOT/work/portcheck-rewrite/.lock"
if [ "$PC" != "$ROOT/work/portcheck-rewrite" ]; then
    while [ -d "$OTHER" ]; do
        rmdir "$LOCK" 2>/dev/null
        sleep 2
        mkdir "$LOCK" 2>/dev/null || { echo "another port_check holds $LOCK"; exit 2; }
    done
fi

# runs <cmd...> in its own process group; kills the whole group after $T seconds
guard() {
    perl -e '$t=shift; $pid=fork; if(!$pid){setpgrp(0,0); exec @ARGV} $SIG{ALRM}=sub{kill -9, -$pid; kill -9, $pid}; alarm $t; waitpid($pid,0); exit($?>>8)' "$T" "$@"
}
preflight() {
    free_kb=$(df -k "$ROOT" | awk 'NR==2{print $4}')
    [ "$free_kb" -lt 4194304 ] && { echo "less than 4 GB free: stop"; exit 2; }
    if ps -axo comm | grep -q 'PES 6.app/Contents/MacOS/pes6-game$'; then echo "the user is playing (PES 6.app): stop"; exit 2; fi
}

game_env() { # common environment of the game runs
    ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
    rm -rf "$D"; mkdir -p "$D"
    cp -R "$ROOT/work/optsave/cards/good" "$D/mc0"
    export PS2X_AUDIO=0 PS2X_MC_ROOT="$D/mc0" PS2X_VBLANK_HZ=50 PS2X_GS_BACKEND=metal PS2X_DETERMINISTIC=1
    export PS2X_STATE_HASH_EVERY=$HASH_EVERY PS2X_EXIT_AT_VB=$EXIT_VB PES6_SCENE_LOG=1 PES6_SKIP_INTRO=1 PES6_SKIP_ENTRANCE=1
    export PS2X_PAD_SCRIPT="$ROOT/recomp/harness/pad/mc_to_match_noentrance.txt"
    export PS2X_VU1_AOT="$ROOT/work/vu1aot/vu1_aot.dylib" PES6_GS_RENDERER=fast PS2X_GS_RENDERER=fast
    # Start with the settings used for the baseline references. Profiles can override these below.
    export PES6_GS_NORASTER=0 PES6_TEX_NATIVE=0 PES6_TEX_DEDUP=0
    # PES6_NATIVE_NOPACKET at its default (on with the GPU transform: user, wide, hud, menus...; off for base, native);
    # NOPACKET=0|1 forces it for every profile. user and wide re-recorded on 4/12 with it on (moved guest time: PORT_STATUS.md
    # §7.7); their =0 references are in work/portcheck/ref_nopacket0/ (copy them to ref/ to check the =0 path)
    unset PES6_NATIVE_NOPACKET; [ -n "${NOPACKET:-}" ] && export PES6_NATIVE_NOPACKET="$NOPACKET"
    # PES6_NATIVE_ZCLIP likewise (on with the GPU transform since 4/12, PORT_STATUS.md §7.9); ZCLIP=0|1 forces it. The
    # references of the profiles it changed with ZCLIP=0 are in work/portcheck/ref_zclip0/
    unset PES6_NATIVE_ZCLIP; [ -n "${ZCLIP:-}" ] && export PES6_NATIVE_ZCLIP="$ZCLIP"
    unset PS2X_REALTIME
}
run_game() {
    T=1500
    (cd "$D" && guard nice -n 5 "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" 100000 "$ROOT/work/disc" > "$D/log.txt" 2>&1)
    grep -q 'PS2X_EXIT_AT_VB: vblank' "$D/log.txt" || { echo "  run did not reach vb$EXIT_VB (see $D/log.txt)"; return 1; }
    grep '^\[statehash\]' "$D/log.txt" > "$D/statehash.txt"
    grep '^\[pes6:scene\]' "$D/log.txt" > "$D/scenes.txt"
}

profile_base() {
    (game_env; run_game)
}
profile_user() {
    (game_env
     # the user's settings panel (30/11), as the launcher expands it; not the presenter's screen pacing or the neural filter,
     # nor PES6_LOAD_TURBO (it leaves a scene that waits for input after 2 s of wall time: not deterministic)
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     # (16:9 the older way, PES6_WIDE_SOURCE=0: it stays behind that switch; the default way is the wide profile)
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_WIDE_SOURCE=0 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     mkdir -p "$D/ot"; export PES6_OT_DUMP="$D/ot" PES6_OT_DUMP_FROM=400 PES6_OT_DUMP_EVERY=150
     run_game || exit 1
     (cd "$D/ot" && for f in $(ls | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/ot"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures of our target (PES6_OT_DUMP)"; exit 1; })
}
profile_wide() {
    (game_env
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     export PES6_GAME_PROBE=cam
     mkdir -p "$D/ot"; export PES6_OT_DUMP="$D/ot" PES6_OT_DUMP_FROM=400 PES6_OT_DUMP_EVERY=150
     run_game || exit 1
     (cd "$D/ot" && for f in $(ls ot_* | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/ot"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures of our target (PES6_OT_DUMP)"; exit 1; }
     { grep -a '^\[own:target\] frames shown' "$D/log.txt" | tail -1 | sed 's/, side triangles.*//'
       grep -a '^\[pes6:cam\].*| models' "$D/log.txt" | sed 's/^\[pes6:cam\] \(vb[0-9]*\).*| models/\1 models/'
       grep -a '^\[pes6:cam\].*ratios' "$D/log.txt" | tail -1 | sed 's/^\[pes6:cam\] \(vb[0-9]*\).*ratios/\1 ratios/'
     } > "$D/counters.txt"
     rm -f "$D/statehash.txt")
}
profile_hud() {
    (game_env
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     export PES6_HUD=own PES6_HUD_CHECK=1
     mkdir -p "$D/ot"; export PES6_OT_DUMP="$D/ot" PES6_OT_DUMP_FROM=400 PES6_OT_DUMP_EVERY=150
     run_game || exit 1
     (cd "$D/ot" && for f in $(ls ot_* | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/ot"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures of our target (PES6_OT_DUMP)"; exit 1; }
     grep -a '^\[pes6:hud\] check vb[0-9]* frames' "$D/log.txt" > "$D/counters.txt"
     [ -s "$D/counters.txt" ] || { echo "  no [pes6:hud] check lines"; exit 1; }
     rm -f "$D/statehash.txt")
}
profile_menus() { # <hd>: with the options of GAME_MENUS.md §10 at their default (menushd), else off
    (game_env
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     export PES6_MENUS=own PES6_MENUS_LOG=1000
     if [ "$1" = hd ]; then unset PES6_MENUS_TEXT PES6_MENUS_FILTER PES6_MENUS_MIXED
     else export PES6_MENUS_TEXT=game PES6_MENUS_FILTER=game PES6_MENUS_MIXED=off; fi
     unset PES6_MENUS_TEX PES6_MENUS_TEX_DUMP
     mkdir -p "$D/mn"; export PES6_MENUS_DUMP="$D/mn" PES6_MENUS_DUMP_FROM=200 PES6_MENUS_DUMP_EVERY=350
     run_game || exit 1
     (cd "$D/mn" && for f in $(ls menu_* | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/mn"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures of the 2D frames (PES6_MENUS_DUMP)"; exit 1; }
     { grep -a '^\[own:menus\] 2D frames' "$D/log.txt"
       grep -a '^\[own:menus\] options' "$D/log.txt"
       grep -a '^\[pes6:menus\] vb[0-9]* scene' "$D/log.txt"
     } > "$D/counters.txt"
     [ -s "$D/counters.txt" ] || { echo "  no [own:menus] lines"; exit 1; }
     rm -f "$D/statehash.txt")
}
profile_noraster() {
    (game_env
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     export PES6_HUD=own PES6_MENUS=own PES6_MENUS_LOG=1000 PES6_GS_NORASTER=1 PES6_GS_RASTER_LOG=1
     export PES6_MENUS_TEXT=game PES6_MENUS_FILTER=game PES6_MENUS_MIXED=off; unset PES6_MENUS_TEX PES6_MENUS_TEX_DUMP
     mkdir -p "$D/mn" "$D/ot"; export PES6_MENUS_DUMP="$D/mn" PES6_MENUS_DUMP_FROM=200 PES6_MENUS_DUMP_EVERY=350
     export PES6_OT_DUMP="$D/ot" PES6_OT_DUMP_FROM=400 PES6_OT_DUMP_EVERY=150
     run_game || exit 1
     (cd "$D" && for f in $(ls mn/menu_* | sort -t_ -k2 -n) $(ls ot/ot_* | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/mn" "$D/ot"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures"; exit 1; }
     { grep -a '^\[own:menus\] 2D frames' "$D/log.txt" | tail -1
       grep -a '^\[own:target\] frames shown' "$D/log.txt" | tail -1 | sed 's/, side triangles.*//'
       grep -a '^\[gs:raster\] frames' "$D/log.txt"
     } > "$D/counters.txt"
     grep -q '^\[gs:raster\]' "$D/counters.txt" || { echo "  no [gs:raster] lines"; exit 1; }
     rm -f "$D/statehash.txt")
}
profile_gsoff() {
    (game_env
     export PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all PES6_RENDERER=own:players:msaa:scene:grain
     export PES6_OWN_TARGET=1 PES6_WIDE=1 PES6_FINAL=1 PES6_PRESENT_FRAME=1 PES6_INTERP=1 PES6_INTERP_NOBACK=1
     export PS2X_GS_SCALE=2 PS2X_VU1_THREAD=1 PS2X_VU1_MODE=fast PS2X_MULTITAP=both PS2X_AA=off PS2X_DEINTERLACE=off
     export PES6_HUD=own PES6_MENUS=own PES6_MENUS_LOG=1000 PES6_GS_RASTER_LOG=1
     unset PES6_GS_NORASTER PES6_TEX_NATIVE PES6_TEX_DEDUP # (their defaults)
     export PES6_MENUS_TEXT=game PES6_MENUS_FILTER=game PES6_MENUS_MIXED=off; unset PES6_MENUS_TEX PES6_MENUS_TEX_DUMP
     mkdir -p "$D/mn" "$D/ot"; export PES6_MENUS_DUMP="$D/mn" PES6_MENUS_DUMP_FROM=200 PES6_MENUS_DUMP_EVERY=350
     export PES6_OT_DUMP="$D/ot" PES6_OT_DUMP_FROM=400 PES6_OT_DUMP_EVERY=150
     run_game || exit 1
     (cd "$D" && for f in $(ls mn/menu_* | sort -t_ -k2 -n) $(ls ot/ot_* | sort -t_ -k2 -n); do printf '%s %s\n' "$f" "$(shasum "$f" | cut -c1-16)"; done) > "$D/pictures.txt"
     [ -n "${KEEP:-}" ] || rm -rf "$D/mn" "$D/ot"
     [ -s "$D/pictures.txt" ] || { echo "  no pictures"; exit 1; }
     { grep -a '^\[own:menus\] 2D frames' "$D/log.txt" | tail -1
       grep -a '^\[own:target\] frames shown' "$D/log.txt" | tail -1 | sed 's/, side triangles.*//'
       grep -a '^\[gs:raster\] frames' "$D/log.txt"
       grep -a '^\[gs:stale\] frames' "$D/log.txt" | tail -1 | sed 's/ (pages marked.*//'
     } > "$D/counters.txt"
     grep -q '^\[gs:stale\]' "$D/counters.txt" || { echo "  no [gs:stale] lines"; exit 1; }
     NR="$PC/ref/noraster/pictures.txt"
     [ -f "$NR" ] && { cmp -s "$NR" "$D/pictures.txt" && echo "  pictures = the noraster reference's" || echo "  pictures differ from the noraster reference's"; }
     rm -f "$D/statehash.txt")
}
profile_native() {
    (game_env
     # native layer on the host (PES6_NATIVE_SKIN off: the parts are transformed by the host and hashed) + one locked pad
     export PES6_NATIVE=all PES6_NATIVE_OUTHASH="$D/outhash.txt" PES6_LOCK=0:0:9
     run_game || exit 1
     [ -s "$D/outhash.txt" ] || { echo "  no PES6_NATIVE_OUTHASH lines"; exit 1; }
     printf '%s parts %s\n' "$(wc -l < "$D/outhash.txt" | tr -d ' ')" "$(shasum "$D/outhash.txt" | cut -c1-16)" > "$D/outhash.sha")
}
profile_replay() {
    rm -rf "$D"; mkdir -p "$D"
    [ -x "$REPLAY" ] || ninja -C "$ROOT/work/harness-build" gs_replay > "$D/build.log" 2>&1 || { echo "  gs_replay does not build"; return 1; }
    T=900
    (unset PS2X_GS_SCALE; export PES6_TEX_NATIVE=0; guard nice -n 5 "$REPLAY" "$TRACE" fast --hashes "$D/hashes.txt" > "$D/log.txt" 2>&1) || { echo "  replay failed (see $D/log.txt)"; return 1; }
}
profile_patch() {
    rm -rf "$D"; mkdir -p "$D"
    "$ROOT/recomp/patches/regen_local_patch.sh" --check > "$D/log.txt" 2>&1
    rc=$?; tail -2 "$D/log.txt"
    python3 "$ROOT/tools/env_switches.py" --check > "$D/switches.txt" 2>&1 || rc=1
    tail -1 "$D/switches.txt"; [ $rc = 0 ] || grep -v '^[0-9]* switches in code' "$D/switches.txt" | head -10
    return $rc
}

# the audio profile (phase 3, docs/IOP_AUDIO.md §8): not in the default list (~2.5 min, it needs PS2X_AUDIO=1)
. "$ROOT/tools/port_check_audio.sh"

# first difference between two line files: "line N: <ref> | <run>"
firstdiff() {
    awk 'NR==FNR{a[FNR]=$0; n=FNR; next} {if (!(FNR in a) || a[FNR]!=$0) {printf "line %d: %s | %s\n", FNR, (FNR in a)?a[FNR]:"(missing)", $0; found=1; exit}} END{if(!found && FNR<n) printf "line %d: %s | (missing)\n", FNR+1, a[FNR+1]}' "$1" "$2"
}
compare() { # <profile>: prints the verdict, returns 1 when different
    R="$PC/ref/$1"; N="$PC/run/$1"; bad=0
    [ -d "$R" ] || { echo "  no reference for $1: run '$0 ref $1' first"; return 1; }
    for f in statehash.txt scenes.txt pictures.txt counters.txt outhash.sha hashes.txt; do
        [ -f "$R/$f" ] || continue
        if ! cmp -s "$R/$f" "$N/$f"; then
            bad=1
            case "$f" in
            outhash.sha) echo "  DIVERSO $f: $(firstdiff "$R/outhash.txt" "$N/outhash.txt" | cut -c1-200)" ;;
            *) echo "  DIVERSO $f: $(firstdiff "$R/$f" "$N/$f" | cut -c1-240)" ;;
            esac
        fi
    done
    [ $bad = 0 ] && echo "  identico ($(cd "$R" && ls statehash.txt scenes.txt pictures.txt counters.txt outhash.sha hashes.txt 2>/dev/null | tr '\n' ' '))"
    return $bad
}

verdict=0
for p in $PROFILES; do
    preflight
    D="$OUT/$p"
    echo "[$p] $(date +%H:%M:%S) $MODE"
    start=$(date +%s)
    case "$p" in
    base) profile_base ;; user) profile_user ;; wide) profile_wide ;; hud) profile_hud ;; menus) profile_menus ;; menushd) profile_menus hd ;; noraster) profile_noraster ;; gsoff) profile_gsoff ;; audio) profile_audio ;; native) profile_native ;; replay) profile_replay ;; patch) profile_patch ;;
    *) echo "  unknown profile $p"; verdict=2; continue ;;
    esac
    rc=$?
    echo "  $(( $(date +%s) - start )) s"
    [ $rc = 0 ] || { echo "  DIVERSO: $p did not complete"; verdict=1; continue; }
    if [ "$MODE" = check ] && [ "$p" != patch ]; then compare "$p" || verdict=1; fi
    # the outhash file is kept only in the reference (to locate a difference) and in a failed run
    [ "$MODE" = check ] && [ $verdict = 0 ] && rm -f "$D/outhash.txt"
done
if [ "$MODE" = check ]; then
    [ $verdict = 0 ] && echo "IDENTICO" || echo "DIVERSO"
fi
exit $verdict
