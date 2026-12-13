# Windows variant of recomp/CMakeLists.txt (from work/linux/harness/CMakeLists.txt). Built with llvm-mingw
# (clang 23, x86_64-w64-windows-gnu, UCRT, libc++) + lld. See WINDOWS_NOTES.md.
# Differences from the Mac file: no sse2neon (x86: -msse4.1 -mssse3 from CMAKE_CXX_FLAGS), no Apple frameworks,
# StereoView replaced by a stub, static libraries linked as a group, Windows system libraries for raylib/GLFW,
# static zlib from work/win/zlib-install.
cmake_minimum_required(VERSION 3.21)
project(pes6_recomp_win CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PES6_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." CACHE PATH "project root")
set(PES6_RECOMP "${PES6_ROOT}/recomp" CACHE PATH "recomp/")
set(PS2RECOMP "${PES6_ROOT}/ext/PS2Recomp" CACHE PATH "PS2Recomp tree (runtime headers)")
set(PS2RT_BUILD "${PES6_ROOT}/work/win/ps2runtime-build" CACHE PATH "runtime library build folder")
set(ZLIB_LIB "${PES6_ROOT}/work/win/zlib-install/lib/libzlibstatic.a" CACHE FILEPATH "static zlib")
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
add_executable(pes6_headless "${PES6_RECOMP}/harness/main.cpp" ${HARNESS_RT} ${GAME_SRC} ${GEN_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/pes6_stereoview_stub.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/apple_stubs.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/win_diag.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/win_math.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gs_d3d12_device.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/gs_fast_d3d12.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/win_recorder.cpp")
# Direct3D 12 GS device (PS2X_GS_BACKEND=hw): needs the private GS hardware headers of the runtime
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/gs_d3d12_device.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/gs_fast_d3d12.cpp" PROPERTIES
    INCLUDE_DIRECTORIES "${PS2RECOMP}/ps2xRuntime/src/lib/gs/hw" COMPILE_OPTIONS "-O2")
set_source_files_properties(${GAME_SRC} "${PES6_RECOMP}/runtime/pes6_native.cpp" "${PES6_RECOMP}/runtime/pes6_native_objects.cpp"
    PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
target_include_directories(pes6_headless PRIVATE
    "${PES6_RECOMP}/runtime"
    "${PES6_ROOT}/work/gen"
    "${PS2RECOMP}/ps2xRuntime/include"
    "${PS2RECOMP}/ps2xRuntime/src/lib/Kernel"
    "${PS2RECOMP}/ps2xIOP/include"
    "${PS2RT_BUILD}/_deps/raylib-src/src"
    "${PES6_ROOT}/work/win/zlib-install/include")
target_compile_definitions(pes6_headless PRIVATE PS2_RUNTIME_LOGS=1 PS2X_ENABLE_IOP_RPC_TRACE=1 PES6_NATIVE_LAYER=1
    _USE_MATH_DEFINES)
# generated code: optimise lightly, it is huge
target_compile_options(pes6_headless PRIVATE -O1 -w)
target_link_libraries(pes6_headless PRIVATE
    -Wl,--start-group
    "${PS2RT_BUILD}/ps2xRuntime/libps2_runtime.a"
    "${PS2RT_BUILD}/ps2xIOP/libps2_iop.a"
    "${PS2RT_BUILD}/_deps/raylib-build/raylib/libraylib.a"
    "${ZLIB_LIB}"
    -Wl,--end-group
    -static d3d12 dxgi d3dcompiler winmm gdi32 user32 shell32 opengl32 ole32 advapi32 ws2_32 pthread)
# Windows' default 1 MB main-thread stack is far below macOS/Linux (8 MB): give the game 64 MB
target_link_options(pes6_headless PRIVATE "-Wl,--stack,67108864" -fuse-ld=lld)
