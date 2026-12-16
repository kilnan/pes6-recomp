// Game-specific overrides for SLES-54203, split by topic (30/11). Addresses are for this exact ELF only.
// installOverrides (pes6_overrides.cpp) calls the modules in a fixed order: the order in which overrides of the same
// guest function are installed decides which wrapper runs first.
//   pes6_hle.cpp      platform HLE: no BIOS kernel, no network adapter, movies, SDK bindings, ISO file search, multitap
//   pes6_pacing.cpp   frame interval of the main loop, load turbo
//   pes6_camera.cpp   camera and visibility: the wide match (PES6_WIDE), projection widened at the source
//   pes6_scene.cpp    scene dispatcher 0x17A3C0: one hook, modules subscribe to its per-frame event
//   pes6_input.cpp    scripted input: intro skip (PES6_SKIP_INTRO), one player per pad (PES6_LOCK)
//   pes6_probes.cpp   diagnostics: PES6_PROBE
//   pes6_gameprobe.cpp diagnostics: PES6_GAME_PROBE (camera, 2D draw lists, HUD data; types in pes6_game_types.h)
//   pes6_hud.cpp      the match HUD drawn by us from the game's data (PES6_HUD), its checker
#pragma once
#include "ps2_runtime.h"

#include <cstdint>
#include <iosfwd>

namespace pes6
{
    // what the scene dispatcher sees at the start of each main-loop frame
    struct SceneTick
    {
        uint8_t *rdram;
        PS2Runtime *rt;
        uint64_t vb;     // current vblank
        uint32_t st[6];  // scene stack 0x510FD0: {id, frames} for levels 0, 1, 2
    };
    using SceneHandler = void (*)(const SceneTick &);

    // pes6_hle.cpp
    void ret0(uint8_t *, R5900Context *ctx, PS2Runtime *);
    void installPlatformHle(PS2Runtime &runtime);  // kernel scan, dev9, movie loop
    void installSdkBindings(PS2Runtime &runtime);  // generated SDK bindings, sceCdSearchFile, libmtap
    void dumpSdkCalls(std::ostream &os);

    // pes6_pacing.cpp
    void installFrameInterval(PS2Runtime &runtime); // PES6_FRAME_INTERVAL_MAX / _LOG
    void installSpinSkip(PS2Runtime &runtime);      // PES6_SPIN_SKIP (docs/SPEED.md)
    SceneHandler loadTurboHandler();                 // PES6_LOAD_TURBO (nullptr when off)
    SceneHandler videoModeHandler();                 // PES6_HZ, initial bootset choice

    // pes6_camera.cpp
    void installWideCulling(PS2Runtime &runtime);   // PES6_WIDE with PES6_OWN_TARGET: culling margin (+ the older way's frustums)
    void installWideSource(PS2Runtime &runtime);    // PES6_WIDE: the projection widened at the source (PES6_WIDE_SOURCE=0: off)
    SceneHandler wideSourceHandler();                // ... switched on in the pre-match and the match (nullptr when off)
    void installMatchCamera(PS2Runtime &runtime);    // PES6_CAM / the camera menu: superwide and the close cameras (player3rd, player1st)
    void installMatchCameraGame(PS2Runtime &runtime); // pes6_camera.cpp: its hooks in game.ovl, at each activation

    // pes6_scene.cpp
    void installSceneEvents(PS2Runtime &runtime);

    // pes6_input.cpp
    SceneHandler skipIntroHandler();                 // PES6_SKIP_INTRO (nullptr when off)
    void installLock(PS2Runtime &runtime);           // PES6_LOCK, when game.ovl is activated (pes6_images.cpp)
    int lockFollowPlayer(const uint8_t *rdram, float ballX, float ballZ); // the locked player for the close cameras (-1 none)
    int lockPad();                                   // the first lock's pad (-1 none)

    // pes6_probes.cpp
    void installProbes(PS2Runtime &runtime);         // PES6_PROBE=hexaddr,hexaddr,...
    void dumpProbes(std::ostream &os);

    // pes6_gameprobe.cpp
    void installGameProbe(PS2Runtime &runtime);      // PES6_GAME_PROBE=cam,2d,2d+,hud
    SceneHandler gameProbeHandler();                 // its per-frame report (nullptr when off)

    // pes6_hud.cpp
    void installHud(PS2Runtime &runtime);            // PES6_HUD=own, PES6_HUD_CHECK, PES6_HUD_DUMP
    SceneHandler hudHandler();                       // ... its snapshot at the start of each match frame (nullptr when off)

    // pes6_menus.cpp
    void installMenus(PS2Runtime &runtime);          // PES6_MENUS=own: anchors of the menus' 2D objects (phase 2c)

    // pes6_movies.cpp
    void installMovies(PS2Runtime &runtime);         // PES6_MOVIES=mac: movies decoded on the Mac (phase 2d)
}
