#!/bin/sh
# Play PES6 in a window: raylib window, real gamepad (first one raylib/GLFW sees) or keyboard, memory card in mc0/,
# PAL 50 Hz, real-time pacing, GS on the GPU (Metal). Close the window to quit. Log: work/runs/play.log
# usage: recomp/play.sh
#
# Keyboard: arrows = D-pad, Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1, 1/3 = L2/R2, Enter = Start,
# Right Shift = Select. Gamepad: standard layout (south = Cross, east = Circle, west = Square, north = Triangle,
# menu/guide = Start); the left stick is the analog stick (the game switches the pad to analog mode itself).
# Pad: SDL_GameControllerDB mappings in recomp/gamepad_mappings.txt are loaded if present; recomp/pad_calibrate.sh
# writes one for your pad. PS2X_PAD_SOURCE=gc reads the pad through Apple's GameController.framework instead of GLFW.
# PS2X_PAD_DEADZONE=0.12 (stick dead zone), PS2X_PAD_LOG=1 (log what the game reads from the pad).
# Movies are skipped (PES6_PLAY_MOVIES=1 to try them); the match entrance plays unless you press Start.
# GS: Metal by default (docs/GS_METAL.md); PS2X_GS_BACKEND=soft recomp/play.sh = the software renderer (3 raster
# threads). The window shows the newest finished GPU copy of the frame without stopping the game
# (PS2X_PRESENT_SYNC=1 = the old synchronous presentation; PS2X_PRESENT_STATS=1 = timing in the log).
# VU1 microcode compiled ahead of time is used when work/vu1aot/vu1_aot.dylib exists (recomp/vu1_aot.sh;
# PS2X_VU1_AOT= to turn it off). Interlace: PS2X_DEINTERLACE=bob (default) | adaptive | blend | off.
# VIF1/VU1/GS on a second thread (opt-in, exact): PS2X_VU1_THREAD=1. Session-35 GPU shader: PS2X_GS_METAL_REF=1.
# Audio (SPU2 emulation, recomp/patches/ps2recomp-audio.patch): plays through the speakers when the runtime was built
# with that patch. PS2X_AUDIO=0 = silent (no SPU2), PS2X_AUDIO_VOLUME=0..1, PS2X_AUDIO_LATENCY_MS=100 (buffer),
# PS2X_WAV_OUT=<file> also records what the game plays. Other build folders (e.g. the audio test build):
# PES6_RT_BUILD=work/ps2runtime-build-audio PES6_HARNESS_BUILD=work/harness-build-audio recomp/play.sh
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ISO="$(ls "$ROOT"/disc/*.iso | head -1)"
RT_BUILD="$ROOT/${PES6_RT_BUILD:-work/ps2runtime-build}"
HARNESS_BUILD="$ROOT/${PES6_HARNESS_BUILD:-work/harness-build}"
(nice -n 10 ninja -C "$RT_BUILD" -j3 ps2_runtime > "$RT_BUILD/build-inc.log" 2>&1) || { tail -30 "$RT_BUILD/build-inc.log"; exit 1; }
(cd "$HARNESS_BUILD" && nice -n 10 ninja -j3 > build.log 2>&1) || { tail -30 "$HARNESS_BUILD/build.log"; exit 1; }

export PES6_WINDOWED=1
export PS2X_VBLANK_HZ=50
export PS2X_REALTIME=1
export PS2X_MC_ROOT="$ROOT/mc0"
export PS2X_GS_BACKEND="${PS2X_GS_BACKEND-metal}"   # anything but metal/hw = software renderer
export PS2X_GS_THREAD=1                              # software renderer only
export PS2X_GS_BANDS="${PS2X_GS_BANDS:-3}"
[ -z "${PS2X_VU1_AOT+set}" ] && [ -f "$ROOT/work/vu1aot/vu1_aot.dylib" ] && export PS2X_VU1_AOT="$ROOT/work/vu1aot/vu1_aot.dylib"
export PS2X_KEYMAP=pes
export PS2X_ASPECT_43=1
[ -f "$ROOT/recomp/gamepad_mappings.txt" ] && export PS2X_GAMEPAD_MAPPINGS="$ROOT/recomp/gamepad_mappings.txt"
mkdir -p "$ROOT/mc0" "$ROOT/work/runs"
echo "log: $ROOT/work/runs/play.log"
exec "$HARNESS_BUILD/pes6_headless" "$ROOT/work/boot/SLES_542.03" "$ISO" 0 "$ROOT/work/disc" > "$ROOT/work/runs/play.log" 2>&1
