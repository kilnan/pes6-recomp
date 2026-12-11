# Web variant of recomp/CMakeLists.txt (from windows/harness/CMakeLists.txt), built with Emscripten (emcmake).
# Phase 0 (docs/WEB_PORT.md): the headless harness with the software GS, run in Node to measure size and speed.
# Differences from the Mac file: x86 SSE intrinsics through Emscripten's SSE-on-WASM-SIMD headers (-msimd128 -msse4.1
# -mssse3, from CMAKE_CXX_FLAGS), no Apple frameworks, StereoView and the Metal-only functions replaced by the Windows
# stubs, pthreads (the game runs on its own thread), native WebAssembly exceptions (the EE dispatcher throws).
cmake_minimum_required(VERSION 3.21)
project(pes6_recomp_web CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PES6_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "project root")
set(PES6_RECOMP "${PES6_ROOT}/recomp" CACHE PATH "recomp/")
set(PS2RECOMP "${PES6_ROOT}/ext/PS2Recomp" CACHE PATH "PS2Recomp tree (runtime headers)")
set(PS2RT_BUILD "${PES6_ROOT}/work/web/ps2runtime-build" CACHE PATH "runtime library build folder")
set(PES6_IMAGES "main;bootset;mc_conv" CACHE STRING "images whose generated sources are linked in")

set(GEN_SOURCES "")
foreach(img IN LISTS PES6_IMAGES)
    file(GLOB img_src CONFIGURE_DEPENDS "${PES6_ROOT}/work/gen/${img}/src/*.cpp")
    list(APPEND GEN_SOURCES ${img_src})
    include_directories("${PES6_ROOT}/work/gen/${img}/src")
endforeach()

file(GLOB HARNESS_RT CONFIGURE_DEPENDS "${PES6_RECOMP}/runtime/*.cpp")
list(FILTER HARNESS_RT EXCLUDE REGEX "pes6_stereoview\\.cpp$")
file(GLOB GAME_SRC CONFIGURE_DEPENDS "${PES6_RECOMP}/game/*.cpp")
set(WIN_HARNESS "${PES6_ROOT}/windows/harness")
# Everything but the entry point in one object library, shared by the two executables below (the generated code is
# compiled once).
add_library(pes6_objs OBJECT ${HARNESS_RT} ${GAME_SRC} ${GEN_SOURCES}
    "${WIN_HARNESS}/pes6_stereoview_stub.cpp" "${WIN_HARNESS}/apple_stubs.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/web_stubs.cpp")
set_source_files_properties(${GAME_SRC} "${PES6_RECOMP}/runtime/pes6_native.cpp" "${PES6_RECOMP}/runtime/pes6_native_objects.cpp"
    PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
set(PES6_INCLUDES
    "${PES6_RECOMP}/runtime"
    "${PES6_ROOT}/work/gen"
    "${PS2RECOMP}/ps2xRuntime/include"
    "${PS2RECOMP}/ps2xRuntime/src/lib/Kernel"
    "${PS2RECOMP}/ps2xIOP/include"
    "${PS2RT_BUILD}/_deps/raylib-src/src")
set(PES6_DEFS PS2_RUNTIME_LOGS=1 PS2X_ENABLE_IOP_RPC_TRACE=1 PES6_NATIVE_LAYER=1)
set(PES6_LIBS
    -Wl,--start-group
    "${PS2RT_BUILD}/ps2xRuntime/libps2_runtime.a"
    "${PS2RT_BUILD}/ps2xIOP/libps2_iop.a"
    "${PS2RT_BUILD}/_deps/raylib-build/raylib/libraylib.a"
    -Wl,--end-group)
# pthreads with a pool ready at start (a pthread cannot start while the main thread blocks), big stacks (the game
# thread recurses deeply; Windows needed 64 MB), memory that grows, zlib from Emscripten's ports.
set(PES6_LINK -pthread -fwasm-exceptions -sUSE_ZLIB=1 -sUSE_GLFW=3
    -sPTHREAD_POOL_SIZE=16 -sSTACK_SIZE=67108864 -sDEFAULT_PTHREAD_STACK_SIZE=33554432
    -sINITIAL_MEMORY=1073741824 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4294967296)
target_include_directories(pes6_objs PRIVATE ${PES6_INCLUDES})
target_compile_definitions(pes6_objs PRIVATE ${PES6_DEFS})
# generated code: optimise lightly, it is huge
target_compile_options(pes6_objs PRIVATE -O1 -w)

# 1. Node (phase 0, tests): the real file system (NODERAWFS: disc/, elf/, mc0/ as in the native builds), the process
#    environment copied into getenv (node_env.js).
add_executable(pes6_headless "${PES6_RECOMP}/harness/main.cpp" $<TARGET_OBJECTS:pes6_objs>)
target_include_directories(pes6_headless PRIVATE ${PES6_INCLUDES})
target_compile_definitions(pes6_headless PRIVATE ${PES6_DEFS})
target_compile_options(pes6_headless PRIVATE -O1 -w)
target_link_libraries(pes6_headless PRIVATE ${PES6_LIBS})
target_link_options(pes6_headless PRIVATE ${PES6_LINK} -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sNODERAWFS=1
    "SHELL:--pre-js ${CMAKE_CURRENT_SOURCE_DIR}/node_env.js")

# 2. Browser page (phase 1, web/page/): main() in a pthread, files in OPFS through WasmFS, picture and pad through
#    shared memory (web_main.cpp, web_post.js).
add_executable(pes6_web "${PES6_RECOMP}/harness/main.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/web_main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gs_webgpu_device.cpp" $<TARGET_OBJECTS:pes6_objs>)
# WebGPU GS device (PS2X_GS_BACKEND=hw): the runtime's private GS hardware headers
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/gs_webgpu_device.cpp" PROPERTIES
    INCLUDE_DIRECTORIES "${PS2RECOMP}/ps2xRuntime/src/lib/gs/hw" COMPILE_OPTIONS "-O2")
target_include_directories(pes6_web PRIVATE ${PES6_INCLUDES})
target_compile_definitions(pes6_web PRIVATE ${PES6_DEFS} PES6_WEB_PAGE=1)
target_compile_options(pes6_web PRIVATE -O1 -w)
target_link_libraries(pes6_web PRIVATE ${PES6_LIBS})
# -O2 at link: wasm-opt on the whole module (about 1 minute, 3.7 GB; 243 -> 216 MB; same CPU time in the menus)
target_link_options(pes6_web PRIVATE ${PES6_LINK} -O2 -sENVIRONMENT=web,worker -sPROXY_TO_PTHREAD=1 -sWASMFS=1
    -sEXIT_RUNTIME=0 -sMODULARIZE=1 -sEXPORT_NAME=createPes6
    "-sEXPORTED_RUNTIME_METHODS=['HEAPU8','HEAPU32']"
    "-sEXPORTED_FUNCTIONS=['_main','_pes6_web_shared','_pes6_web_layout','_pes6_web_audio','_pes6_web_audio_ring','_free']"
    "SHELL:--post-js ${CMAKE_CURRENT_SOURCE_DIR}/web_post.js")
