#!/bin/sh
# VU1 microprograms compiled ahead of time (see ext/PS2Recomp/ps2xRuntime/src/lib/vu/ps2_vu1_fast.cpp).
#
#   recomp/vu1_aot.sh emit [seconds]   headless run (deterministic, mc_cross_all pad script: menus, entrance, match)
#                                      that writes C++ for every VU pair it executes to work/vu1aot/vu1_aot.cpp
#   recomp/vu1_aot.sh build            compiles work/vu1aot/vu1_aot.cpp into work/vu1aot/vu1_aot.dylib
#   recomp/vu1_aot.sh reemit           rewrites work/vu1aot/vu1_aot.cpp from the pair list already in it, with the
#                                      current runtime's emitter (no game run: a few seconds of boot), keeping the old
#                                      file as vu1_aot.cpp.prev. Needed after a change of the VU fast-executor model
#                                      (VU1Fast::kModelVersion); then run 'build'.
#
# Then: PS2X_VU1_AOT=work/vu1aot/vu1_aot.dylib recomp/play.sh
# The generated code is derived from the game's microcode: it stays in work/. A module only runs pairs whose
# instruction words match what it was generated from, and the runtime refuses it if it was built against other
# runtime headers (rebuild it after changing the VU code). Missing pairs simply run on the interpreter.
# Env: BIN (default work/harness-build/pes6_headless), PS2RECOMP (default ext/PS2Recomp), OUT (default work/vu1aot),
# PES6_ISO (default: the first image in disc/). The emit run starts from a copy of mc0/ (an empty card if there is none).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/work/vu1aot}"
PS2RECOMP="${PS2RECOMP:-$ROOT/ext/PS2Recomp}"
mkdir -p "$OUT"
case "$1" in
emit)
    SECS="${2:-600}"
    BIN="${BIN:-$ROOT/work/harness-build/pes6_headless}"
    ISO="${PES6_ISO:-$(ls "$ROOT"/disc/*.iso | head -1)}"
    RUN="$OUT/emit-run"
    rm -rf "$RUN"; mkdir -p "$RUN/mc0"; [ ! -d "$ROOT/mc0" ] || cp -R "$ROOT/mc0/." "$RUN/mc0/"
    cd "$RUN"
    PS2X_VBLANK_HZ=50 PS2X_REALTIME= PS2X_MC_ROOT="$RUN/mc0" PS2X_PAD_SCRIPT="$ROOT/recomp/harness/pad/mc_cross_all.txt" \
    PS2X_GS_BACKEND="${PS2X_GS_BACKEND:-metal}" PS2X_VU1_AOT_EMIT="$OUT/vu1_aot.cpp" \
        perl -e 'alarm shift; exec @ARGV' $((SECS + 60)) "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" "$SECS" "$ROOT/work/disc" \
        > "$RUN/log.txt" 2>&1 || true
    grep -a "PS2X_VU1_AOT_EMIT" "$RUN/log.txt" | tail -1
    ;;
reemit)
    [ -f "$OUT/vu1_aot.cpp" ] || { echo "no $OUT/vu1_aot.cpp: run '$0 emit' first"; exit 1; }
    BIN="${BIN:-$ROOT/work/harness-build/pes6_headless}"
    ISO="${PES6_ISO:-$(ls "$ROOT"/disc/*.iso | head -1)}"
    RUN="$OUT/emit-run"
    rm -rf "$RUN"; mkdir -p "$RUN/mc0"
    cp "$OUT/vu1_aot.cpp" "$OUT/vu1_aot.cpp.prev"
    cd "$RUN"
    PS2X_VBLANK_HZ=50 PS2X_MC_ROOT="$RUN/mc0" PS2X_VU1_AOT= PS2X_VU1_AOT_FROM="$OUT/vu1_aot.cpp.prev" PS2X_VU1_AOT_EMIT="$OUT/vu1_aot.cpp" \
        perl -e 'alarm shift; exec @ARGV' 300 "$BIN" "$ROOT/work/boot/SLES_542.03" "$ISO" 240 "$ROOT/work/disc" \
        > "$RUN/log.txt" 2>&1 || true
    grep -a "VU fast" "$RUN/log.txt" | tail -3
    ;;
build)
    [ -f "$OUT/vu1_aot.cpp" ] || { echo "no $OUT/vu1_aot.cpp: run '$0 emit' first"; exit 1; }
    c++ -std=gnu++20 -O2 -fPIC -shared -arch arm64 -fvisibility=hidden \
        -I"$PS2RECOMP/ps2xRuntime/include" -I"$PS2RECOMP/ps2xRuntime/src/lib/vu" \
        "$OUT/vu1_aot.cpp" -o "$OUT/vu1_aot.dylib.tmp"
    mv "$OUT/vu1_aot.dylib.tmp" "$OUT/vu1_aot.dylib"
    echo "built $OUT/vu1_aot.dylib"
    ;;
*)
    echo "usage: $0 emit [seconds] | reemit | build"; exit 1 ;;
esac
