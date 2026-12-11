#!/bin/bash
# Web build (Emscripten, docs/WEB_PORT.md). Run from the project root on the Mac.
# usage: web/build.sh runtime | harness [images] | all
# Output in work/web/ (never committed). The emsdk lives in work/emsdk.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
W=$ROOT/work/web
mkdir -p "$W"
source "$ROOT/work/emsdk/emsdk_env.sh" > /dev/null 2>&1
J=${J:-6}
# SSE intrinsics of the runtime and the generated code map to WebAssembly SIMD; no fused multiply-add (WebAssembly has
# none in scalar code anyway); pthreads; native WebAssembly exceptions (the EE dispatcher throws ~55 times/s).
FLAGS="-msimd128 -msse4.1 -mssse3 -pthread -fwasm-exceptions -ffp-contract=off -isystem $ROOT/web/include"
COMMON=(-G Ninja -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

runtime() {
    embuilder build zlib > /dev/null 2>&1
    local SYS=$(em-config CACHE)/sysroot
    emcmake cmake -S "$ROOT/ext/PS2Recomp" -B "$W/ps2runtime-build" "${COMMON[@]}" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS" -DPLATFORM=Web \
        -DZLIB_LIBRARY=$SYS/lib/wasm32-emscripten/libz.a -DZLIB_INCLUDE_DIR=$SYS/include \
        -DPS2X_BUILD_RECOMP=OFF -DPS2X_BUILD_ANALYZER=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF \
        -DPS2X_ENABLE_DEBUG_UI=OFF -DPS2X_ENABLE_FFMPEG=OFF -DPS2X_ENABLE_SCCACHE=OFF -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF \
        > "$W/rt-config.log" 2>&1 || { tail -40 "$W/rt-config.log"; return 1; }
    ninja -C "$W/ps2runtime-build" -k 0 -j$J ps2_runtime ps2_iop raylib > "$W/rt-build.log" 2>&1 \
        || { grep -E "error|FAILED" "$W/rt-build.log" | head -60; return 1; }
    echo runtime ok
}

harness() {
    IMAGES=${1:-"main;select1;formation;memorycard;enter;title;bootset;result;training_situation;training_free;training_challenge;training_explanation;ending;mc_conv;game;league_common;select;defaultdataset;leaguecup;masterleague;edit;training_common;ime"}
    emcmake cmake -S "$ROOT/web/harness" -B "$W/harness-build" "${COMMON[@]}" -DCMAKE_BUILD_TYPE=None \
        -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_C_FLAGS="$FLAGS" "-DPES6_IMAGES=$IMAGES" \
        > "$W/h-config.log" 2>&1 || { tail -40 "$W/h-config.log"; return 1; }
    ninja -C "$W/harness-build" -k 0 -j$J > "$W/h-build.log" 2>&1 \
        || { grep -E "error|FAILED" "$W/h-build.log" | head -60; return 1; }
    # the WGSL pixel pipeline of the WebGPU GS device, generated from the runtime's shader header (served by serve.py)
    python3 "$ROOT/web/tools/gs_wgsl.py" "$ROOT/ext/PS2Recomp" "$W/harness-build/gs_common.wgsl"
    python3 "$ROOT/web/tools/gs_wgsl.py" "$ROOT/ext/PS2Recomp" "$W/harness-build/gs_common_topleft.wgsl" --topleft
    ls -la "$W/harness-build"/pes6_headless.*
}

case "$1" in
runtime) runtime ;; harness) harness "$2" ;;
all) runtime; harness ;;
*) echo "usage: $0 runtime|harness [images]|all"; exit 1 ;;
esac
