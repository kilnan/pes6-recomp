#!/bin/sh
# Play PES6 in a window: raylib window, real gamepad (first one raylib/GLFW sees) or keyboard, memory card in mc0/,
# PAL 50 Hz, real-time pacing, GS on 3 raster threads. Close the window to quit. Log: work/runs/play.log
# usage: recomp/play.sh
#
# Keyboard: arrows = D-pad, Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1, 1/3 = L2/R2, Enter = Start,
# Right Shift = Select. Gamepad: standard layout (south = Cross, east = Circle, west = Square, north = Triangle).
# Extra SDL_GameControllerDB mappings can be put in recomp/gamepad_mappings.txt (loaded if present).
# Movies are skipped (PES6_PLAY_MOVIES=1 to try them); the match entrance plays unless you press Start.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
(nice -n 10 ninja -C "$ROOT/work/ps2runtime-build" -j3 ps2_runtime > "$ROOT/work/ps2runtime-build/build-inc.log" 2>&1) || { tail -30 "$ROOT/work/ps2runtime-build/build-inc.log"; exit 1; }
(cd "$ROOT/work/harness-build" && nice -n 10 ninja -j3 > build.log 2>&1) || { tail -30 "$ROOT/work/harness-build/build.log"; exit 1; }

export PES6_WINDOWED=1
export PS2X_VBLANK_HZ=50
export PS2X_REALTIME=1
export PS2X_MC_ROOT="$ROOT/mc0"
export PS2X_GS_THREAD=1
export PS2X_GS_BANDS="${PS2X_GS_BANDS:-3}"
export PS2X_KEYMAP=pes
export PS2X_ASPECT_43=1
[ -f "$ROOT/recomp/gamepad_mappings.txt" ] && export PS2X_GAMEPAD_MAPPINGS="$ROOT/recomp/gamepad_mappings.txt"
mkdir -p "$ROOT/mc0" "$ROOT/work/runs"
echo "log: $ROOT/work/runs/play.log"
exec "$ROOT/work/harness-build/pes6_headless" "$ROOT/work/boot/SLES_542.03" "$ISO" 0 "$ROOT/work/disc" > "$ROOT/work/runs/play.log" 2>&1
