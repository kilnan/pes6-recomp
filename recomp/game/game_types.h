// Phase 4: the game logic's own data as C++ types (the first block: the ball, docs/GAME_BALL.md).
// Same rules as recomp/runtime/pes6_game_types.h: byte-for-byte mirrors of guest memory, offsets checked with
// static_assert, unknown fields kept as unk_/pad_, each field with who writes/reads it and how sure we are
// ([F] verified by code and a check run, [I] inferred, [?] open). Names follow ext/pes6decomp (include/pes6/ball.h,
// docs/ball_physics.md) where it has them.
#pragma once
#include "pes6_game_types.h"

#include <cstddef>
#include <cstdint>

namespace pes6::game
{
    // =================================================================================================================
    // The ball (match object 0x1B): *(Pes6Ball **)0x3E7574 (gp-32252), 0x5A0B90 in practice.
    // Written each tick by Pes6Ball_Update (0x286A60) and Pes6Ball_IntegratePhysics (0x285100); kicks by overlay code.
    // Units: ~255 per metre (radius 28), height is -y (resting y = -28); speeds in 1/256 unit per tick.
    // =================================================================================================================
    enum class BallState : uint8_t
    {
        Dead = 0,    // speed, vy cleared, y = -28 every tick
        Air = 1,     // integrated with gravity, spin lift, drag, wind above y < -64, bounces
        Rolling = 2, // ground drag; stops (-> 0) under speed 0x100
        AtFeet = 3,  // follows the owning player's contact point
        Placed = 4,  // set down by a restart: becomes 1 (vy != 0 or y < -36) or 2 at the next step
    };

    struct Pes6Ball
    {
        uint32_t model;            // +0x000 the ball's model/node (its matrix at +0x40 gets the spin rotation) [F: 0x285100]
        uint8_t  pad_004[0x0C];
        float    pos[3];           // +0x010 x, y (negative = up), z (W: integrate, R: everyone) [F]
        float    unk_01C;
        float    prevPos[3];       // +0x020 last tick's position (W: Pes6Ball_Update) [F]
        float    unk_02C;          // +0x02C cleared by Pes6Ball_PlaceAtRest [I]
        float    vy;               // +0x030 vertical speed, 1/256 unit per tick, negative = up [F]
        float    unk_034;          // +0x034 cleared by Pes6Ball_PlaceAtRest [I]
        uint8_t  pad_038[0x18];
        int32_t  speed;            // +0x050 horizontal speed, 1/256 unit per tick [F]
        uint8_t  pad_054[4];
        uint16_t dir;              // +0x058 direction of travel, 0x10000 = full turn [F]
        uint16_t prevDir;          // +0x05A (W: Pes6Ball_Update) [F]
        int16_t  goalAngle;        // +0x05C 0x9B34C0's result: towards the goal line of the last toucher's side [I]
        uint8_t  pad_05E[4];
        BallState state;           // +0x062 [F]
        BallState prevState;       // +0x063 (W: Pes6Ball_Update) [F]
        uint8_t  pad_064;
        uint8_t  unk_065;          // +0x065 a countdown, -1 per tick while != 0 [F]
        uint8_t  atFeetBlend;      // +0x066 ticks at a player's feet (max 32): the contact point blend weight [I: state 3]
        uint8_t  unk_067;          // +0x067 a countdown; 0x282F80 runs when it is 0 [F]
        uint8_t  pad_068[2];
        uint16_t curl;             // +0x06A curl counter (0 = none) [F]
        uint8_t  curlDir;          // +0x06C 0 = one way, else the other [F]
        uint8_t  pad_06D;
        uint16_t unk_06E;          // +0x06E a countdown held at 1 unless action is 1 or 2 [F]
        uint8_t  pad_070[4];
        int32_t  spin;             // +0x074 sign = top/back spin [F]
        uint8_t  pad_078[0x08];
        int32_t  unk_080;          // +0x080 != 0: placed ball spins its model [I: state 4]
        uint16_t action;           // +0x084 [I]
        uint8_t  pad_086[2];
        int32_t  actionFrames;     // +0x088 +1 per tick (W: Pes6Ball_Update) [F]
        uint8_t  pad_08C[0xF8 - 0x8C];
        float    rollResist;       // +0x0F8 rolling resistance (state 2) [I]
        uint8_t  pad_0FC[0x47C - 0xFC];
        float    unk_47C;          // +0x47C first argument of 0x9B34C0 [?]
        uint8_t  pad_480[0xB7C - 0x480];
        float    unk_B7C;          // +0xB7C second argument of 0x9B34C0 [?]
    };
    static_assert(offsetof(Pes6Ball, pos) == 0x10 && offsetof(Pes6Ball, prevPos) == 0x20 && offsetof(Pes6Ball, vy) == 0x30);
    static_assert(offsetof(Pes6Ball, speed) == 0x50 && offsetof(Pes6Ball, dir) == 0x58 && offsetof(Pes6Ball, goalAngle) == 0x5C);
    static_assert(offsetof(Pes6Ball, state) == 0x62 && offsetof(Pes6Ball, unk_065) == 0x65 && offsetof(Pes6Ball, unk_067) == 0x67);
    static_assert(offsetof(Pes6Ball, curl) == 0x6A && offsetof(Pes6Ball, curlDir) == 0x6C && offsetof(Pes6Ball, unk_06E) == 0x6E);
    static_assert(offsetof(Pes6Ball, spin) == 0x74 && offsetof(Pes6Ball, unk_080) == 0x80 && offsetof(Pes6Ball, action) == 0x84);
    static_assert(offsetof(Pes6Ball, actionFrames) == 0x88 && offsetof(Pes6Ball, rollResist) == 0xF8);
    static_assert(offsetof(Pes6Ball, unk_47C) == 0x47C && offsetof(Pes6Ball, unk_B7C) == 0xB7C);

    constexpr uint32_t kBallPtr = 0x003E7574u;   // Pes6Ball * (gp-32252)
    constexpr uint32_t kTickScalePtr = 0x003E74CCu; // float * (gp-32420): dt, 1.2 on PAL (60/50)

    // The match's ball/touch state block at 0x591E18 (Pes6MatchState_Current in pes6decomp).
    constexpr uint32_t kMatchOwner = 0x00591E18u;      // u8: the player who owns the ball (0 none, 0xFF = player 1)
    constexpr uint32_t kMatchTouchActors = 0x00591E19u; // u8[10]: the last touchers, newest first
    constexpr uint32_t kMatchTouchFrames = 0x00591E24u; // s32[10]: [0] = ticks since the last touch
    constexpr uint32_t kMatchFeetOwner = 0x00591E4Cu;  // u8: the player the ball is attached to (state 3)
    constexpr uint32_t kMatchLastTouch = 0x00591E57u;  // u8
    constexpr uint32_t kMatchLastSide = 0x00591E64u;   // u8[3]
    constexpr uint32_t kMatchContact = 0x00591E6Cu;    // float[3]: the owning player's contact point (state 3)
    constexpr uint32_t kMatchOwnerReady = 0x00591F14u; // u8: the owner stands (+0x10 == 0) with +0x16 >= 0x80
    constexpr uint32_t kMatchPlayers = 0x0058E5B0u;    // Pes6MatchPlayers: 0x240 bytes each, id % 23 (0xFF -> 1)
    constexpr uint32_t kMatchPlayerSize = 0x240u;
    constexpr uint32_t kTouchSuppress = 0x005926FDu;   // u8: != 0 = last touch not updated this tick
    constexpr uint32_t kTouchReference = 0x005924B1u;  // u8
    constexpr uint32_t kAirDrag = 0x00591BF8u;         // float: 4551266 (quadratic drag divisor)
    constexpr uint32_t kSpinLift = 0x00591C00u;        // float: the spin lift divisor
    constexpr uint32_t kTicksPerSecond = 0x00591BE4u;  // u8
}
