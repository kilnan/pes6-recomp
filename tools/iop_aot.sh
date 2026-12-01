#!/bin/sh
# IOP modules recompiled ahead of time (docs/IOP_AUDIO.md §11): the sound modules: AUDIO.IRX (Konami's driver), LIBSD.IRX,
# SDRDRV.IRX and CRI_ADXI.IRX (the last one only runs with the emulated CRI renderer, PES6_AUDIO_CRI unset).
#
#   tools/iop_aot.sh            generates work/iopaot/iop_aot.cpp from work/disc/IOP/{AUDIO,LIBSD,SDRDRV,CRI_ADXI}.IRX with
#                               tools/iop_aot.py and compiles it into work/iopaot/iop_aot.dylib (~2 minutes)
#
# Then: PES6_IOP_AUDIO_AOT=1 (looks for iop_aot.dylib next to the program, in ../Frameworks and in ../iopaot) or
# PES6_IOP_AUDIO_AOT=<path of the dylib>. The generated code is derived from the game's modules: it stays in work/.
# The runtime only attaches a module whose IRX matches (size and hash) and whose relocated text in IOP RAM is what the
# generator expects; anything else stays interpreted.
# Env: OUT (default work/iopaot), IRX_DIR (default work/disc/IOP), PS2RECOMP (default ext/PS2Recomp).
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/work/iopaot}"
IRX_DIR="${IRX_DIR:-$ROOT/work/disc/IOP}"
PS2RECOMP="${PS2RECOMP:-$ROOT/ext/PS2Recomp}"
mkdir -p "$OUT"
python3 "$ROOT/tools/iop_aot.py" -o "$OUT/iop_aot.cpp" "$IRX_DIR/AUDIO.IRX" "$IRX_DIR/LIBSD.IRX" \
    "$IRX_DIR/SDRDRV.IRX" "$IRX_DIR/CRI_ADXI.IRX"
# -Wno-unused-label: every possible entry has a label, many are only reached through the dispatch switch
c++ -std=gnu++20 -O2 -fPIC -shared -arch arm64 -fvisibility=hidden -Wno-unused-label \
    -I"$PS2RECOMP/ps2xIOP/include" "$OUT/iop_aot.cpp" -o "$OUT/iop_aot.dylib.tmp"
mv "$OUT/iop_aot.dylib.tmp" "$OUT/iop_aot.dylib"
echo "built $OUT/iop_aot.dylib"
