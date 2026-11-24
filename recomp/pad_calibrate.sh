#!/bin/sh
# Pad calibration (session 37): builds recomp/tools/pad_calibrate.c against the runtime's raylib (with GLFW) and runs
# it. Follow the prompts in the terminal / window; it writes recomp/gamepad_mappings.txt (loaded by play.sh) and the
# report work/runs/padcal.txt.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
RT_BUILD="$ROOT/${PES6_RT_BUILD:-work/ps2runtime-build}"
OUT="$ROOT/work/pad_calibrate"
mkdir -p "$ROOT/work/runs"
cc -O1 -o "$OUT" "$ROOT/recomp/tools/pad_calibrate.c" \
  -I"$RT_BUILD/_deps/raylib-src/src" -I"$RT_BUILD/_deps/raylib-src/src/external/glfw/include" \
  "$RT_BUILD/_deps/raylib-build/raylib/libraylib.a" \
  -framework Cocoa -framework IOKit -framework CoreVideo -framework OpenGL -framework CoreAudio \
  -framework AudioToolbox -framework CoreFoundation
exec "$OUT" "$ROOT"
