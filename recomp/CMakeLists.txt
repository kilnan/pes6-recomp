# Headless harness build. Generated sources come from work/gen/<image>/src (never committed).
cmake_minimum_required(VERSION 3.21)
project(pes6_recomp CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PES6_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." CACHE PATH "project root")
set(PS2RECOMP "${PES6_ROOT}/ext/PS2Recomp" CACHE PATH "PS2Recomp checkout (runtime headers)")
set(PS2RT_BUILD "${PES6_ROOT}/work/ps2runtime-build" CACHE PATH "runtime library build folder")
set(PES6_IMAGES "main;bootset;mc_conv" CACHE STRING "images whose generated sources are linked in")

set(GEN_SOURCES "")
foreach(img IN LISTS PES6_IMAGES)
    file(GLOB img_src CONFIGURE_DEPENDS "${PES6_ROOT}/work/gen/${img}/src/*.cpp")
    list(APPEND GEN_SOURCES ${img_src})
    include_directories("${PES6_ROOT}/work/gen/${img}/src")
endforeach()

add_executable(pes6_headless harness/main.cpp runtime/pes6_images.cpp runtime/pes6_overrides.cpp runtime/pes6_iso.cpp runtime/pes6_audio.cpp runtime/pes6_state.cpp runtime/pes6_mtap.cpp ${GEN_SOURCES})
target_include_directories(pes6_headless PRIVATE
    runtime
    "${PES6_ROOT}/work/gen"
    "${PS2RECOMP}/ps2xRuntime/include"
    "${PS2RECOMP}/ps2xRuntime/src/lib/Kernel"
    "${PS2RECOMP}/ps2xIOP/include"
    "${PS2RT_BUILD}/_deps/sse2neon-src"
    "${PS2RT_BUILD}/_deps/raylib-src/src")
target_compile_definitions(pes6_headless PRIVATE USE_SSE2NEON PS2_RUNTIME_LOGS=1 PS2X_ENABLE_IOP_RPC_TRACE=1)
# generated code: optimise lightly, it is huge
target_compile_options(pes6_headless PRIVATE -O1 -w)
target_link_libraries(pes6_headless PRIVATE
    "${PS2RT_BUILD}/ps2xRuntime/libps2_runtime.a"
    "${PS2RT_BUILD}/ps2xIOP/libps2_iop.a"
    "${PS2RT_BUILD}/_deps/raylib-build/raylib/libraylib.a"
    "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework OpenGL"
    "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation"
    "-framework Metal" "-framework QuartzCore" "-framework GameController" "-framework Foundation"
    z) # zlib: gzip RAM images of pes6_state.cpp (PES6_STATE_RAMDUMP)
