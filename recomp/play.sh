#!/bin/sh
# Play PES6 in a window: raylib window, gamepads (up to 8) and/or keyboard, memory card in mc0/,
# PAL 50 Hz, real-time pacing, GS on the GPU (Metal). Close the window to quit. Log: work/runs/play.log
# usage: recomp/play.sh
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
# GS: Metal by default (docs/GS_METAL.md); PS2X_GS_BACKEND=soft recomp/play.sh = the software renderer (3 raster
# threads). The window shows the newest finished GPU copy of the frame without stopping the game
# (PS2X_PRESENT_SYNC=1 = the old synchronous presentation; PS2X_PRESENT_STATS=1 = timing in the log).
# VU1 microcode compiled ahead of time is used when work/vu1aot/vu1_aot.dylib exists (recomp/vu1_aot.sh;
# PS2X_VU1_AOT= to turn it off). Picture: the whole progressive frame the game draws (PS2X_DEINTERLACE=off, default
# since session 39; bob | adaptive | blend = the old field-based ways).
# Internal resolution (session 39): PS2X_GS_SCALE=2 recomp/play.sh renders at 2x (1024x896); 3..8 work but are too
# slow for the match on an M3. 60 Hz: choose "Set Video Mode to NTSC(60Hz)" in the game's boot dialog; the runtime
# follows (PS2X_VBLANK_HZ=auto) and the match then draws 30 images/s instead of 25. PES6_FRAME_INTERVAL_MAX=1 draws the
# match at every vblank (50/60 images/s, same game speed) - only if the machine keeps up, otherwise slow motion.
# VIF1/VU1/GS on a second thread (opt-in, exact): PS2X_VU1_THREAD=1. Session-35 GPU shader: PS2X_GS_METAL_REF=1.
# Audio (SPU2 emulation, recomp/patches/ps2recomp-audio.patch): plays through the speakers when the runtime was built
# with that patch. PS2X_AUDIO=0 = silent (no SPU2), PS2X_AUDIO_VOLUME=0..1, PS2X_AUDIO_LATENCY_MS=100 (buffer),
# PS2X_WAV_OUT=<file> also records what the game plays. Other build folders (e.g. the audio test build):
# PES6_RT_BUILD=work/ps2runtime-build-audio PES6_HARNESS_BUILD=work/harness-build-audio recomp/play.sh
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ISO="${PES6_ISO:-$(ls "$ROOT"/disc/*.iso | head -1)}"
RT_BUILD="$ROOT/${PES6_RT_BUILD:-work/ps2runtime-build}"
HARNESS_BUILD="$ROOT/${PES6_HARNESS_BUILD:-work/harness-build}"
(nice -n 10 ninja -C "$RT_BUILD" -j3 ps2_runtime > "$RT_BUILD/build-inc.log" 2>&1) || { tail -30 "$RT_BUILD/build-inc.log"; exit 1; }
(cd "$HARNESS_BUILD" && nice -n 10 ninja -j3 > build.log 2>&1) || { tail -30 "$HARNESS_BUILD/build.log"; exit 1; }

export PES6_WINDOWED=1
export PS2X_VBLANK_HZ="${PS2X_VBLANK_HZ:-auto}"     # follows the game's video mode: PAL 50 Hz, NTSC 59.94 Hz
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
