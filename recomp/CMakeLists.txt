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

add_executable(pes6_headless harness/main.cpp runtime/pes6_images.cpp runtime/pes6_overrides.cpp runtime/pes6_hle.cpp runtime/pes6_pacing.cpp runtime/pes6_camera.cpp runtime/pes6_scene.cpp runtime/pes6_input.cpp runtime/pes6_probes.cpp runtime/pes6_iopprobe.cpp runtime/pes6_fileprobe.cpp runtime/pes6_fileservice.cpp runtime/pes6_gameprobe.cpp runtime/pes6_menuprobe.cpp runtime/pes6_hud.cpp runtime/pes6_menus.cpp runtime/pes6_movies.cpp runtime/pes6_iso.cpp runtime/pes6_audio.cpp runtime/pes6_state.cpp runtime/pes6_mtap.cpp runtime/pes6_pad.cpp ${GEN_SOURCES})
# phase 3, IOP and audio (docs/IOP_AUDIO.md): unused modules not loaded, the CRI renderer on the host
target_sources(pes6_headless PRIVATE runtime/pes6_iopmods.cpp runtime/pes6_audio_cri.cpp)
# phase 4 (docs/REWRITE.md): game functions rewritten by hand, opt-in (PES6_REWRITE, PES6_REWRITE_VERIFY)
target_sources(pes6_headless PRIVATE game/rewrite.cpp game/game_camera.cpp game/game_hud.cpp game/game_cull.cpp game/game_2d.cpp game/game_scene.cpp game/game_libm.cpp game/game_ball.cpp game/game_players.cpp game/game_actions.cpp game/game_motion.cpp game/game_anim.cpp game/game_anim2.cpp game/game_fouls.cpp game/cri_adxstm.cpp game/game_class24.cpp game/game_frame.cpp game/game_class7.cpp game/game_class253.cpp game/game_class2.cpp game/game_class43.cpp game/game_class5.cpp game/game_logic1.cpp game/game_native_forecast.cpp game/game_native_order.cpp game/game_native_tables.cpp game/game_native_clock.cpp game/game_class4.cpp game/game_logic2.cpp game/game_class14.cpp game/game_logic3.cpp game/game_class0.cpp game/game_logic4.cpp game/game_class12.cpp game/game_m1.cpp game/game_h4.cpp game/game_h3.cpp game/game_h2.cpp game/game_motion_keys.cpp game/game_sequence_checks.cpp game/game_h5.cpp game/game_h6.cpp game/game_h7.cpp game/game_s1.cpp game/game_s2.cpp game/game_s3.cpp game/game_m2.cpp game/game_s4.cpp game/game_s5.cpp game/game_m3.cpp game/game_s6.cpp game/game_s7.cpp game/game_m4.cpp game/game_m5.cpp game/game_s8.cpp game/game_s9.cpp game/game_m6.cpp game/game_m7.cpp game/game_s10.cpp game/game_m8.cpp game/game_m9.cpp game/game_s11.cpp game/game_s12.cpp game/game_m10.cpp game/game_m11.cpp game/game_s13.cpp game/game_m12.cpp game/game_m13.cpp game/game_w01.cpp game/game_w02.cpp game/game_w03.cpp game/game_w04.cpp game/game_w05.cpp game/game_w06.cpp game/game_w07.cpp game/game_w08.cpp game/game_w09.cpp game/game_w10.cpp game/game_w11.cpp game/game_w12.cpp game/game_w13.cpp game/game_w14.cpp game/game_w15.cpp game/game_w16.cpp game/game_match_metrics.cpp game/game_match_steps.cpp game/game_player_samples.cpp game/game_chaser_pair.cpp game/game_match_followup.cpp game/game_w18.cpp game/game_w19.cpp game/game_w20.cpp game/game_w21.cpp game/game_w22.cpp game/game_w23.cpp game/game_w24.cpp game/game_w25.cpp game/game_w26.cpp game/game_w27.cpp game/game_w28.cpp game/game_w29.cpp game/game_c01.cpp game/game_c02.cpp game/game_c03.cpp game/game_c04.cpp game/game_c05.cpp game/game_c06.cpp game/game_c07.cpp game/game_decide_plan2.cpp game/game_planpick.cpp game/game_plan12.cpp game/game_plan0.cpp game/game_plan14.cpp game/game_plan3.cpp game/game_plan1.cpp game/game_requests.cpp game/game_atoms1.cpp game/game_atoms2.cpp game/game_atoms3.cpp game/game_atoms4.cpp game/game_carriertick.cpp game/game_keeper.cpp game/game_forward.cpp game/game_jobs2.cpp game/game_keeper2.cpp game/game_keeper3.cpp game/game_keeper4.cpp game/game_keeper5.cpp game/game_keeper6.cpp game/game_keeper7.cpp game/game_keeper8.cpp game/game_keeper9.cpp game/game_keeper10.cpp game/game_decide_intervention.cpp game/game_motionstart.cpp game/game_decide_run.cpp game/game_locomotion_finish.cpp game/game_ai.cpp game/game_switch.cpp game/ai_positioning.cpp game/ai_team.cpp game/ai_behaviours.cpp game/ai_decision.cpp game/ai_marking.cpp game/ai_chase.cpp game/ai_jobs.cpp game/ai_roles.cpp game/ai_behaviours2.cpp game/ai_air.cpp game/ai_tasks.cpp game/ai_threat.cpp game/ai_freekick.cpp game/ai_assign.cpp game/unit_test.cpp game/ai_api.cpp game/ai_api_policy.cpp)
set_source_files_properties(game/rewrite.cpp game/game_camera.cpp game/game_hud.cpp game/game_cull.cpp game/game_2d.cpp game/game_scene.cpp game/game_libm.cpp game/game_ball.cpp game/game_players.cpp game/game_actions.cpp game/game_motion.cpp game/game_anim.cpp game/game_anim2.cpp game/game_fouls.cpp game/cri_adxstm.cpp game/game_class24.cpp game/game_frame.cpp game/game_class7.cpp game/game_class253.cpp game/game_class2.cpp game/game_class43.cpp game/game_class5.cpp game/game_logic1.cpp game/game_native_forecast.cpp game/game_native_order.cpp game/game_native_tables.cpp game/game_native_clock.cpp game/game_class4.cpp game/game_logic2.cpp game/game_class14.cpp game/game_logic3.cpp game/game_class0.cpp game/game_logic4.cpp game/game_class12.cpp game/game_m1.cpp game/game_h4.cpp game/game_h3.cpp game/game_h2.cpp game/game_motion_keys.cpp game/game_sequence_checks.cpp game/game_h5.cpp game/game_h6.cpp game/game_h7.cpp game/game_s1.cpp game/game_s2.cpp game/game_s3.cpp game/game_m2.cpp game/game_s4.cpp game/game_s5.cpp game/game_m3.cpp game/game_s6.cpp game/game_s7.cpp game/game_m4.cpp game/game_m5.cpp game/game_s8.cpp game/game_s9.cpp game/game_m6.cpp game/game_m7.cpp game/game_s10.cpp game/game_m8.cpp game/game_m9.cpp game/game_s11.cpp game/game_s12.cpp game/game_m10.cpp game/game_m11.cpp game/game_s13.cpp game/game_m12.cpp game/game_m13.cpp game/game_w01.cpp game/game_w02.cpp game/game_w03.cpp game/game_w04.cpp game/game_w05.cpp game/game_w06.cpp game/game_w07.cpp game/game_w08.cpp game/game_w09.cpp game/game_w10.cpp game/game_w11.cpp game/game_w12.cpp game/game_w13.cpp game/game_w14.cpp game/game_w15.cpp game/game_w16.cpp game/game_match_metrics.cpp game/game_match_steps.cpp game/game_player_samples.cpp game/game_chaser_pair.cpp game/game_match_followup.cpp game/game_w18.cpp game/game_w19.cpp game/game_w20.cpp game/game_w21.cpp game/game_w22.cpp game/game_w23.cpp game/game_w24.cpp game/game_w25.cpp game/game_w26.cpp game/game_w27.cpp game/game_w28.cpp game/game_w29.cpp game/game_c01.cpp game/game_c02.cpp game/game_c03.cpp game/game_c04.cpp game/game_c05.cpp game/game_c06.cpp game/game_c07.cpp game/game_decide_plan2.cpp game/game_planpick.cpp game/game_plan12.cpp game/game_plan0.cpp game/game_plan14.cpp game/game_plan3.cpp game/game_plan1.cpp game/game_requests.cpp game/game_atoms1.cpp game/game_atoms2.cpp game/game_atoms3.cpp game/game_atoms4.cpp game/game_carriertick.cpp game/game_keeper.cpp game/game_forward.cpp game/game_jobs2.cpp game/game_keeper2.cpp game/game_keeper3.cpp game/game_keeper4.cpp game/game_keeper5.cpp game/game_keeper6.cpp game/game_keeper7.cpp game/game_keeper8.cpp game/game_keeper9.cpp game/game_keeper10.cpp game/game_decide_intervention.cpp game/game_motionstart.cpp game/game_decide_run.cpp game/game_locomotion_finish.cpp game/game_ai.cpp game/game_switch.cpp game/ai_positioning.cpp game/ai_team.cpp game/ai_behaviours.cpp game/ai_decision.cpp game/ai_marking.cpp game/ai_chase.cpp game/ai_jobs.cpp game/ai_roles.cpp game/ai_behaviours2.cpp game/ai_air.cpp game/ai_tasks.cpp game/ai_threat.cpp game/ai_freekick.cpp game/ai_assign.cpp game/unit_test.cpp game/ai_api.cpp game/ai_api_policy.cpp PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
# Native rendering layer (docs/NATIVE_PORT.md): built in by default (runtime switch PES6_NATIVE=off turns it off);
# the runtime hooks it needs are in ext (recomp/patches/ps2recomp-local.patch, from native-wip.patch).
option(PES6_NATIVE_LAYER "build the native rendering layer (PES6_ATTRIB / PES6_NATIVE)" ON)
if(PES6_NATIVE_LAYER)
    target_sources(pes6_headless PRIVATE runtime/pes6_native.cpp runtime/pes6_native_objects.cpp)
    target_compile_definitions(pes6_headless PRIVATE PES6_NATIVE_LAYER=1)
    # -ffp-contract=off: the host arithmetic copies the VU's separate multiply and add (no fused multiply-add)
    set_source_files_properties(runtime/pes6_native.cpp runtime/pes6_native_objects.cpp PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
endif()
# StereoView (stereoview/README.md, PES6_STEREOVIEW): the presented picture to a phone VR viewer over USB, head pose back
enable_language(C)
target_sources(pes6_headless PRIVATE runtime/pes6_stereoview.cpp ../stereoview/mac/sv_sender.c ../stereoview/mac/usbmux.c)
target_link_libraries(pes6_headless PRIVATE "-framework VideoToolbox")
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
    "-framework AVFoundation" "-framework CoreMedia" # phase 2d: movies decoded on the Mac (gs_hw_movie.inl)
    z) # zlib: gzip RAM images of pes6_state.cpp (PES6_STATE_RAMDUMP)

# GS trace replayer (session 44, docs/GS_RECORD_REPLAY.md): not built by default; `ninja -C work/harness-build gs_replay`.
add_executable(gs_replay EXCLUDE_FROM_ALL tools/gs_replay.cpp)
target_include_directories(gs_replay PRIVATE
    "${PS2RECOMP}/ps2xRuntime/include"
    "${PS2RECOMP}/ps2xRuntime/src/lib"
    "${PS2RT_BUILD}/_deps/sse2neon-src")
target_compile_definitions(gs_replay PRIVATE USE_SSE2NEON)
target_compile_options(gs_replay PRIVATE -O2)
target_link_libraries(gs_replay PRIVATE
    "${PS2RT_BUILD}/ps2xRuntime/libps2_runtime.a"
    "${PS2RT_BUILD}/ps2xIOP/libps2_iop.a"
    "${PS2RT_BUILD}/_deps/raylib-build/raylib/libraylib.a"
    "-framework Cocoa" "-framework IOKit" "-framework CoreVideo" "-framework OpenGL"
    "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation"
    "-framework Metal" "-framework QuartzCore" "-framework GameController" "-framework Foundation"
    "-framework AVFoundation" "-framework CoreMedia"
    z)
