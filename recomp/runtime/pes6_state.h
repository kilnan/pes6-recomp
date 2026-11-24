// Match state reader for SLES-54203 (recomp/runtime/pes6_state.cpp). Field addresses and confidence levels are
// documented in docs/MEMORY_MAP.md; this module is the code form of that map.
#pragma once

#include <cstdint>
#include <ostream>

class PS2Runtime;

namespace pes6
{
    // Hooks the game's frame start (0x1210E0, once per game frame, before the scene update) and, depending on the
    // environment:
    //   PES6_STATE_DUMP=<file>        one JSON object per game frame (JSON lines) with the decoded match state
    //   PES6_STATE_EVERY=<n>          only every n-th game frame (default 1)
    //   PES6_STATE_ALL=1              also outside a match (default: only while game.ovl's match is live)
    //   PES6_STATE_RAMDUMP=<dir>,<vb from>,<vb to>,<every vb>[,<burst>]
    //                                 raw 32 MiB RAM images (<dir>/ram_vb<vblank>_f<frame>.bin) at the first <burst>
    //                                 (default 1) frame starts, gzip-compressed (.bin.gz), after each of from, from + every, ... up to <to>
    //   PES6_STATE_LOG=<vb from>,<vb to>  a "[pes6:state] frame N vb T" line per frame start in that window
    //                                 (to line up with "[gs:snap]" lines from PS2X_GS_SNAP)
    //   PES6_STATE_POKE=<vb from>:<vb to>:<hex addr>:<1|2|4|f>:<value>[;...]  write a value at each frame start in
    //                                 the window (verification experiments)
    //   PES6_STATE_MATCHREL=1         the windows above count frame starts since the match scene began (one per vblank
    //                                 in a match) instead of vblanks
    // Nothing is installed when none of these is set.
    void installState(PS2Runtime &runtime);
    void shutdownState();

    // Decoded match state (field addresses and confidence: docs/MEMORY_MAP.md).
    // Game ("logic") units: about 255 per metre, x along the pitch (goal lines at +-13465), z across, y vertical with
    // NEGATIVE = up (the ball resting on the grass has y = -28). Render units = (-x, y, z) / 5.
    struct Vec3 { float x, y, z; };

    struct PlayerState
    {
        uint8_t  id;         // match object id 1..22 (record 0x58E5B0 + id * 0x240)
        uint8_t  team;       // squad 0 = home, 1 = away (+0x12)
        uint8_t  slot;       // squad slot (+0x11), 0..10 on the pitch at kick-off
        uint8_t  shirt;      // shirt number (squad record +0x10, plus 1)
        uint16_t dbId;       // player id in the option-file database (squad record +0x46)
        Vec3     pos;        // +0xE0 (game units)
        Vec3     vel;        // game units per 50 Hz tick, from speed (+0x1C, 1/256 unit, x dt 1.2) and direction (+0x28)
        uint16_t moveDir;    // +0x28, 0x10000 = full turn, angle = atan2(-dz, dx)
        uint16_t heading;    // +0x26
        int32_t  speed;      // +0x1C, 1/256 unit per tick (before the 1.2 PAL step factor)
        uint8_t  controller; // +0x47: pad 0..7 controlling this player, 8 = none (AI)
        float    energy;     // squad record +0xD8 as 16.16 fixed point; falls while on the pitch [I: stamina]
        uint32_t model;      // model object (instance) in RAM: root matrix at +0x50, pose layers at +0x140
    };

    struct BallState
    {
        Vec3     pos;        // ball +0x10
        Vec3     vel;        // game units per tick, from speed (+0x50), direction (+0x58), vertical (+0x30)
        int32_t  speed;      // +0x50, 1/256 unit per tick
        uint16_t dir;        // +0x58
        float    vy;         // +0x30, 1/256 unit per tick, negative = up
        int32_t  spin;       // +0x74
        uint8_t  state;      // +0x62: 0 dead, 1 in the air, 2 rolling, 3 at feet, 4 placed
        uint8_t  lastTouch;  // +0x96: id of the last player to touch it (0xFF none)
    };

    struct CameraState
    {
        float worldToView[4][4];   // 0x3FB230, render units, row vectors
        float worldToScreen[4][4]; // 0x3FB2B0: [x y z 1] * M -> (X/W, Y/W) in GS primitive coordinates (2048-centred)
        Vec3  eye, target;         // 0x520590 / 0x5205A0, game units
        float focal;               // 0x3FB0F0: projection distance in pixels (horizontal); vertical = focal * 4/3
    };

    struct MatchState
    {
        bool     live;          // scene stack level 0 == 8 (match)
        uint32_t frame;         // our frame-start counter (one per vblank in the match)
        uint64_t vblank;
        uint32_t scene;         // Pes6SceneStack[0].id (0x510FD0)
        uint32_t matchFrame;    // 0x591DC4
        uint8_t  half;          // 0x591DCD
        uint32_t clockRemaining;// 0x591E0C, ticks of the half left (counts down in play only)
        int16_t  clockExtra;    // 0x591E10, stoppage time ticks
        uint8_t  score[2];      // 0x591EF8[team]
        uint16_t teamId[2];     // 0x591BB0 / 0x591BB2
        uint8_t  padPlayer[8];  // 0x592800 + pad * 0x28 + 0x10: player id under each pad's cursor (0xFF none)
        PlayerState players[22];
        BallState ball;
        CameraState camera;
    };

    // Reads the state from guest RAM (any thread; no locking, values may tear between frames).
    void readState(const uint8_t *rdram, MatchState &out);
    void writeStateJson(std::ostream &os, const MatchState &s);
}
