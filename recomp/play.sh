#!/bin/sh
# Play PES6 in a window: raylib window, gamepads (up to 8) and/or keyboard, memory card in work/boot/mc0/,
# PAL 50 Hz, real-time pacing, GS on the GPU (Metal). Close the window to quit. Log: work/runs/play.log
# usage: recomp/play.sh [--config | --no-config]
#   Settings: work/settings.txt (NAME=value lines, PS2X_*/PES6_* only) is applied when it exists; variables already set
#   in the environment win over it. --config first opens the settings panel (recomp/app/config_panel.swift, compiled
#   into work/config-panel/ on first use), which writes work/settings.txt; "Quit" there = no game.
#   --no-config ignores work/settings.txt (only the environment and the defaults below).
#
# Keyboard: arrows = D-pad, Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1, 1/3 = L2/R2, Enter = Start,
# Right Shift = Select. Gamepad: standard layout (south = Cross, east = Circle, west = Square, north = Triangle,
# menu/guide = Start); the left stick is the analog stick (the game switches the pad to analog mode itself).
# Pad: SDL_GameControllerDB mappings in recomp/gamepad_mappings.txt are loaded if present; recomp/pad_calibrate.sh
# writes one for your pad. PS2X_PAD_SOURCE=gc reads the pad through Apple's GameController.framework instead of GLFW.
# PS2X_PAD_DEADZONE=0.12 (stick dead zone), PS2X_PAD_LOG=1 (log what the game reads from the pad).
# Several players (session 41): every gamepad that is connected (also while the game runs) becomes the next free
# controller in PES6's order 1-8 (1 = port 1, 2 = port 2, 3-5 = multitap on port 1, 6-8 = multitap on port 2); a pad
# that is reconnected gets its old number back. The log says which pad is which ("[pad] controller N ... <- ...").
# PS2X_PAD_KEYBOARD=shared (default: the keyboard also drives controller 1) | <1-8> (the keyboard is a controller of
# its own) | off. PS2X_MULTITAP=both (default) | 1 | 2 | none. In the game, each player moves their pad icon to a side
# on the Player Settings screen (Master League: all on the left = your team).
# Movies are skipped (PES6_PLAY_MOVIES=1 to try them); the match entrance plays unless you press Start.
# PES6_SKIP_INTRO=1 answers the PAL 50/60 Hz dialog with "Start Game" (PAL 50 Hz) and cuts the KONAMI/JFA logos short
# (the game then waits on a black screen until the title is loaded); PES6_SKIP_INTRO=title also presses Start on the
# title screen, to the main menu. Settings panel: "Start-up". The memory card loading (~8 s) stays.
# Scripted runs in the window: PS2X_PAD_SCRIPT=recomp/harness/pad/<script>.txt recomp/play.sh plays a headless pad script
# (same format, vblank numbers from boot) in the window; PS2X_PAD_SCRIPT_RELEASE=<vblanks> (default 100) after its last
# press the real pads/keyboard take over again. Don't combine it with PES6_SKIP_INTRO (the scripts answer the dialog
# themselves). E.g. PES6_SKIP_ENTRANCE=1 PS2X_PAD_SCRIPT=recomp/harness/pad/mc_to_match_noentrance.txt recomp/play.sh
# GS: Metal by default (docs/GS_METAL.md); PS2X_GS_BACKEND=soft recomp/play.sh = the software renderer (3 raster
# threads). The window shows the newest finished GPU copy of the frame without stopping the game
# (PS2X_PRESENT_SYNC=1 = the old synchronous presentation; PS2X_PRESENT_STATS=1 = timing in the log).
# VU1 microcode compiled ahead of time is used when work/vu1aot/vu1_aot.dylib exists (recomp/vu1_aot.sh;
# PS2X_VU1_AOT= to turn it off). Picture: the whole progressive frame the game draws (PS2X_DEINTERLACE=off, default
# since session 39; bob | adaptive | blend = the old field-based ways).
# Internal resolution (session 39): PS2X_GS_SCALE=2 recomp/play.sh renders at 2x (1024x896); 3..8 work but are too
# slow for the match on an M3. Fast renderer (PES6_GS_RENDERER=fast, sessions 45-46): same pictures, less GPU, also at
# PS2X_GS_SCALE=2/3; its presentation is asynchronous too (PS2X_PRESENT_SYNC=1 = synchronous). 60 Hz: choose "Set Video Mode to NTSC(60Hz)" in the game's boot dialog; the runtime
# follows (PS2X_VBLANK_HZ=auto) and the match then draws 30 images/s instead of 25. PES6_FRAME_INTERVAL_MAX=1 draws the
# match at every vblank (50/60 images/s, same game speed) - only if the machine keeps up, otherwise slow motion.
# VIF1/VU1/GS on a second thread (opt-in, exact): PS2X_VU1_THREAD=1. Session-35 GPU shader: PS2X_GS_METAL_REF=1.
# Audio (SPU2 emulation, recomp/patches/ps2recomp-audio.patch): plays through the speakers when the runtime was built
# with that patch. PS2X_AUDIO=0 = silent (no SPU2), PS2X_AUDIO_VOLUME=0..1, PS2X_AUDIO_LATENCY_MS=100 (buffer),
# PS2X_WAV_OUT=<file> also records what the game plays. Other build folders (e.g. the audio test build):
# PES6_RT_BUILD=work/ps2runtime-build-audio PES6_HARNESS_BUILD=work/harness-build-audio recomp/play.sh
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONFIG=apply
case "${1-}" in
--config) CONFIG=panel ;;
--no-config) CONFIG=none ;;
"") ;;
*) echo "usage: recomp/play.sh [--config | --no-config]" >&2; exit 2 ;;
esac
SETTINGS="$ROOT/work/settings.txt"
if [ "$CONFIG" = panel ]; then
    PANEL="$ROOT/work/config-panel/pes6-config"
    SRC="$ROOT/recomp/app/config_panel.swift"
    if [ ! -x "$PANEL" ] || [ "$SRC" -nt "$PANEL" ]; then
        mkdir -p "$ROOT/work/config-panel"
        echo "compiling the settings panel..."
        xcrun swiftc -O -parse-as-library "$SRC" -o "$PANEL" > "$ROOT/work/config-panel/build.log" 2>&1 \
            || { tail -20 "$ROOT/work/config-panel/build.log"; exit 1; }
    fi
    rc=0; "$PANEL" --settings "$SETTINGS" --force || rc=$?
    [ "$rc" = 1 ] && exit 0
    [ "$rc" = 0 ] || echo "settings panel failed (exit $rc); starting with $SETTINGS as it is"
fi
if [ "$CONFIG" != none ] && [ -f "$SETTINGS" ]; then
    # same rules as recomp/app/launcher.sh: only PS2X_*/PES6_* names, never evaluated as shell code; the environment wins
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in
        PS2X_*=* | PES6_*=*)
            k="${line%%=*}"; v="${line#*=}"
            case "$k" in *[!A-Z0-9_]*) continue ;; esac
            eval "[ -n \"\${$k+set}\" ]" || export "$k=$v"
            ;;
        esac
    done < "$SETTINGS"
    echo "settings: $SETTINGS"
fi
ISO="${PES6_ISO:-$(ls "$ROOT"/disc/*.iso | head -1)}"
RT_BUILD="$ROOT/${PES6_RT_BUILD:-work/ps2runtime-build}"
HARNESS_BUILD="$ROOT/${PES6_HARNESS_BUILD:-work/harness-build}"
(nice -n 10 ninja -C "$RT_BUILD" -j3 ps2_runtime > "$RT_BUILD/build-inc.log" 2>&1) || { tail -30 "$RT_BUILD/build-inc.log"; exit 1; }
(cd "$HARNESS_BUILD" && nice -n 10 ninja -j3 > build.log 2>&1) || { tail -30 "$HARNESS_BUILD/build.log"; exit 1; }

export PES6_WINDOWED=1
export PS2X_VBLANK_HZ="${PS2X_VBLANK_HZ:-auto}"     # follows the game's video mode: PAL 50 Hz, NTSC 59.94 Hz
export PS2X_REALTIME=1
# memory card 1 (card 2 = sibling mc1). The game has always used work/boot/mc0 (next to the ELF): PS2X_MC_ROOT had no
# effect until 25 November, so that stays the default; set PS2X_MC_ROOT=<dir> to play on another card folder.
export PS2X_MC_ROOT="${PS2X_MC_ROOT:-$ROOT/work/boot/mc0}"
export PS2X_GS_BACKEND="${PS2X_GS_BACKEND-metal}"   # anything but metal/hw = software renderer
export PS2X_GS_THREAD=1                              # software renderer only
export PS2X_GS_BANDS="${PS2X_GS_BANDS:-3}"
[ -z "${PS2X_VU1_AOT+set}" ] && [ -f "$ROOT/work/vu1aot/vu1_aot.dylib" ] && export PS2X_VU1_AOT="$ROOT/work/vu1aot/vu1_aot.dylib"
# Defaults since session 47 (all exact, checked with PS2X_VU1_VERIFY / gs_replay): VIF1/VU1/GS on a second thread, the VU1
# fast mode, the fast renderer. The settings panel writes PES6_GS_RENDERER=exact / PS2X_VU1_THREAD=0 /
# PS2X_VU1_MODE=accurate to turn each one off; the environment wins as everywhere.
export PS2X_VU1_THREAD="${PS2X_VU1_THREAD-1}" PS2X_VU1_MODE="${PS2X_VU1_MODE-fast}" PES6_GS_RENDERER="${PES6_GS_RENDERER-fast}"
# Native rendering (docs/NATIVE_PORT.md; default since 26/11): players, ball, shadows, pitch and stadium computed by the
# host instead of the emulated VU1, bit for bit the same pictures. PES6_NATIVE=off = the emulated path for everything.
export PES6_NATIVE="${PES6_NATIVE-all}"
# in-between frames (docs/NATIVE_PORT.md 2.19): need the GPU transform of every model and direct GPU drawing
if [ "${PES6_INTERP:-}" = 1 ]; then export PES6_NATIVE_SKIN="${PES6_NATIVE_SKIN:-all}" PES6_NATIVE_GPU=all; fi
# our renderer (docs/NATIVE_PORT.md 3.1): the players' parts transformed on the GPU, drawn directly
case "${PES6_RENDERER:-}" in own*) export PES6_NATIVE_SKIN="${PES6_NATIVE_SKIN:-all}" PES6_NATIVE_GPU=all ;; esac
export PS2X_KEYMAP=pes
export PS2X_ASPECT_43=1
# Neural upscaler (session 43, docs/NEURAL_UPSCALE.md): PS2X_PRESENT_FILTER=neural (F1/F4 in game). The models are
# trained weights kept out of the repository (work/neural/coreml_r3b/); PES6_NEURAL_SIZE=small (x2_s16x4, ~2 ms) |
# medium (default, x2_m32x6, ~3 ms) | large (x2_xl64x10, ~13 ms: can slow the match on a MacBook Air) picks the x2 model,
# neural4 uses x4_m32x6. PS2X_NEURAL_MODEL / PS2X_NEURAL4_MODEL (paths) win; a missing model = bilinear + a log line.
NN_DIR="$ROOT/work/neural/coreml_r3b"
case "${PES6_NEURAL_SIZE:-medium}" in
small) NN_X2=x2_s16x4 ;;
large) NN_X2=x2_xl64x10 ;;
*) NN_X2=x2_m32x6 ;;
esac
[ -z "${PS2X_NEURAL_MODEL+set}" ] && [ -d "$NN_DIR/${NN_X2}_512x512.mlmodelc" ] && export PS2X_NEURAL_MODEL="$NN_DIR/${NN_X2}_512x512.mlmodelc"
[ -z "${PS2X_NEURAL4_MODEL+set}" ] && [ -d "$NN_DIR/x4_m32x6_512x512.mlmodelc" ] && export PS2X_NEURAL4_MODEL="$NN_DIR/x4_m32x6_512x512.mlmodelc"
[ -f "$ROOT/recomp/gamepad_mappings.txt" ] && export PS2X_GAMEPAD_MAPPINGS="$ROOT/recomp/gamepad_mappings.txt"
mkdir -p "$PS2X_MC_ROOT" "$ROOT/work/runs"
# The options save can come back from a match with a byte that makes the next boot hang (docs/TODO.md, 25 November):
# checked and repaired here (safety net; the cause is fixed in the runtime, see docs/OPTIONS_SAVE_BUG.md).
python3 "$ROOT/recomp/fix_options_save.py" "$PS2X_MC_ROOT/BESLES-54203PES6OPT/BESLES-54203PES6OPT" || true
echo "log: $ROOT/work/runs/play.log"
# Performance tracking (on by default, PES6_PERF=0 turns it off): GS images/s and presentation timing in the log, and
# recomp/perf/perf_monitor.py sampling thermal state, CPU, memory and GPU every 2 s into work/runs/perf.csv, with a
# short report in work/runs/perf.csv.txt when the game exits. The thermal helper is compiled once into work/.
if [ "${PES6_PERF:-1}" != 0 ]; then
    export PS2X_GS_OPSTATS="${PS2X_GS_OPSTATS-fps}" PS2X_PRESENT_STATS="${PS2X_PRESENT_STATS-1}"
    [ -x "$ROOT/work/perf_thermal" ] || xcrun swiftc -O "$ROOT/recomp/perf/thermal.swift" -o "$ROOT/work/perf_thermal" > /dev/null 2>&1
    [ -x "$ROOT/work/perf_procstat" ] || clang -O2 "$ROOT/recomp/perf/procstat.c" -o "$ROOT/work/perf_procstat" > /dev/null 2>&1
    TH="$ROOT/work/perf_thermal"; [ -x "$TH" ] || TH=-
    nohup python3 "$ROOT/recomp/perf/perf_monitor.py" $$ "$ROOT/work/runs/play.log" "$ROOT/work/runs/perf.csv" "$TH" \
        > /dev/null 2>&1 &
fi
exec "$HARNESS_BUILD/pes6_headless" "$ROOT/work/boot/SLES_542.03" "$ISO" 0 "$ROOT/work/disc" > "$ROOT/work/runs/play.log" 2>&1
