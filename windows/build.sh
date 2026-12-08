#!/bin/bash
# Windows build (Git Bash), llvm-mingw clang 23 (x86_64-w64-windows-gnu, UCRT) + CMake + Ninja.
# usage: build.sh zlib | runtime | harness | all
set -e
ROOT=C:/pes6
W=$ROOT/work/win
MINGW=$W/llvm-mingw-20261202-ucrt-x86_64
export PATH="/c/pes6/work/win/llvm-mingw-20261202-ucrt-x86_64/bin:/c/Program Files/CMake/bin:$(cygpath "$LOCALAPPDATA")/Microsoft/WinGet/Links:$PATH"
J=6
FLAGS="-march=native -include $W/win_compat.h -isystem $W/include"
# runtime: -ffp-contract=off, no fused multiply-add (with -march=native clang contracts a*b+c into FMA, so the software
# GS would round differently from the IEEE-strict D3D12 shader and from the game code, which is -ffp-contract=off too)
COMMON=(-G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

zlib() {
    cmake -S $W/zlib-src -B $W/zlib-build "${COMMON[@]}" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=$W/zlib-install > $W/zlib.log 2>&1 || { tail -30 $W/zlib.log; return 1; }
    ninja -C $W/zlib-build install >> $W/zlib.log 2>&1 || { tail -30 $W/zlib.log; return 1; }
    ls $W/zlib-install/lib
}

runtime() {
    cmake -S $ROOT/ext/PS2Recomp -B $W/ps2runtime-build "${COMMON[@]}" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="-march=native -ffp-contract=off" -DCMAKE_CXX_FLAGS="$FLAGS -ffp-contract=off" \
        -DPS2X_BUILD_RECOMP=OFF -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF \
        -DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_FFMPEG=OFF -DPS2X_ENABLE_SCCACHE=OFF -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF \
        -DZLIB_ROOT=$W/zlib-install -DZLIB_USE_STATIC_LIBS=ON > $W/rt-config.log 2>&1 || { tail -40 $W/rt-config.log; return 1; }
    ninja -C $W/ps2runtime-build -k 0 -j$J ps2_runtime ps2_iop raylib > $W/rt-build.log 2>&1 || { grep -E "error|FAILED" $W/rt-build.log | head -60; return 1; }
    echo runtime ok
}

harness() {
    IMAGES="main;select1;formation;memorycard;enter;title;bootset;result;training_situation;training_free;training_challenge;training_explanation;ending;mc_conv;game;league_common;select;defaultdataset;leaguecup;masterleague;edit;training_common;ime"
    cmake -S $W/harness -B $W/harness-build "${COMMON[@]}" -DCMAKE_BUILD_TYPE=None \
        -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_C_FLAGS="-march=native" "-DPES6_IMAGES=$IMAGES" > $W/h-config.log 2>&1 || { tail -40 $W/h-config.log; return 1; }
    ninja -C $W/harness-build -k 0 -j$J > $W/h-build.log 2>&1 || { grep -E "error|FAILED" $W/h-build.log | head -60; return 1; }
    ls -la $W/harness-build/pes6_headless.exe
}

case "$1" in
zlib) zlib ;; runtime) runtime ;; harness) harness ;;
all) zlib; runtime; harness ;;
*) echo "usage: $0 zlib|runtime|harness|all"; exit 1 ;;
esac
