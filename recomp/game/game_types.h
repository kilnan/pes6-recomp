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

    // =================================================================================================================
    // The match players (docs/GAME_PLAYERS.md): Pes6MatchPlayers 0x58E5B0, 23 records of 0x240 bytes; index = id % 23,
    // ids 1-11 home, 12-22 away, record 0 the referee. Only the fields the control code reads are named here.
    // =================================================================================================================
    struct MatchPlayer
    {
        uint8_t  id;            // +0x000 object id (1-22; 0 the referee) [F]
        uint8_t  pad_001[3];
        uint32_t info;          // +0x004 -> its 0x80-byte info record (0x58DA30 + id*0x80): +0x2C != 0 = active this
                                //   tick (0xAD0A20 runs its control only then) [F code]
        uint8_t  pad_008[0x10 - 0x08];
        uint8_t  formationRole; // +0x010 the formation role (8..40 pick the off-ball adjuster of 0x912D50/0x912530 through
                                //   the tables 0x92E420/0x92E390; docs/GAME_AI.md §7) [I code]
        uint8_t  slot;          // +0x011 squad slot (0-10 starters) [F]
        uint8_t  team;          // +0x012 0 home, 1 away (compared with the cursor's +1) [F]
        uint8_t  side;          // +0x013 index of the per-side pairs 0x591E4F/0x591E50 (2 bytes per side) [I]
        int16_t  goalDirection; // +0x014 +1/-1 [F]
        uint8_t  actionClass;   // +0x016 46 = never handed to a pad (0xAD0720) [I]
        uint8_t  pad_017[0x1C - 0x17];
        int32_t  speed;         // +0x01C 1/256 unit per tick, written by the action handlers (GAME_PLAYERS.md §7) [F]
        uint8_t  pad_020[0x24 - 0x20];
        uint8_t  controlState;  // +0x024 0 = on a pad, 1 = kept by the CPU, 2 = handed back to the CPU (0xAD0720) [I]
        uint8_t  pad_025;
        uint16_t heading;       // +0x026 the body's direction (0x10000 = full turn) [I]
        uint16_t moveDir;       // +0x028 the direction of travel, turned towards the wanted one (0x9B32D0/0x9B3220) [I]
        uint8_t  pad_02A[0x47 - 0x2A];
        uint8_t  controller;    // +0x047 pad 0-7, 8 = CPU (0xAD0720 writes it every tick) [F]
        uint8_t  target;        // +0x048 1-22: copied to +0x49 by 0xAD0A20 before the controls [I]
        uint8_t  targetKept;    // +0x049 [I]
        uint8_t  pad_04A[0x6C - 0x4A];
        float    aimX, aimZ;    // +0x06C the point the CPU player runs to (AI_API.md §2.1; 0x9842D0 writes it) [F]
        float    homeX, homeZ;  // +0x074 the off-ball point of the last positioning turn (0x96F290 copies 0xCB531C/20) [F]
        uint8_t  pad_07C[0xE0 - 0x7C];
        float    posX, posY, posZ; // +0x0E0 position (pitch units, ~255 per metre; x along the pitch, z across) [F]
        uint8_t  pad_0EC[0xF0 - 0xEC];
        float    velX;          // +0x0F0 x movement per tick [I: 0x912D50 projects the last defender by velX * stride]
        uint8_t  pad_0F4[0x1D9 - 0xF4];
        uint8_t  unk_1D9;       // +0x1D9 != 0: the off-ball point stays a further 1024 back near the focus (0x912D50) [?]
        uint8_t  pad_1DA[0x203 - 0x1DA];
        uint8_t  beyondLine;    // +0x203 set to 1 by 0x912D50 when the player stands past the offside line [I]
        uint8_t  pad_204[0x20D - 0x204];
        uint8_t  teamPhase;     // +0x20D the team phase for this player, 0..5 (0x989920 writes it, 0x98ED30 reads it) [I]
        uint8_t  pad_20E[0x240 - 0x20E];
    };
    static_assert(sizeof(MatchPlayer) == 0x240);
    static_assert(offsetof(MatchPlayer, info) == 0x04 && offsetof(MatchPlayer, team) == 0x12 && offsetof(MatchPlayer, side) == 0x13);
    static_assert(offsetof(MatchPlayer, actionClass) == 0x16 && offsetof(MatchPlayer, controlState) == 0x24);
    static_assert(offsetof(MatchPlayer, controller) == 0x47 && offsetof(MatchPlayer, target) == 0x48);
    static_assert(offsetof(MatchPlayer, speed) == 0x1C && offsetof(MatchPlayer, heading) == 0x26 && offsetof(MatchPlayer, moveDir) == 0x28);
    static_assert(offsetof(MatchPlayer, formationRole) == 0x10 && offsetof(MatchPlayer, aimX) == 0x6C && offsetof(MatchPlayer, homeX) == 0x74);
    static_assert(offsetof(MatchPlayer, posX) == 0xE0 && offsetof(MatchPlayer, posZ) == 0xE8 && offsetof(MatchPlayer, velX) == 0xF0);
    static_assert(offsetof(MatchPlayer, unk_1D9) == 0x1D9 && offsetof(MatchPlayer, beyondLine) == 0x203 && offsetof(MatchPlayer, teamPhase) == 0x20D);

    // The pads' cursors 0x592800: 8 x 0x28, one per pad slot (built at kick-off by 0x24D1B0 from 0x3AA200)
    struct PadCursor
    {
        uint8_t pad;          // +0x00 the pad (0xFF = slot unused) [F]
        uint8_t team;         // +0x01 0 home, 1 away [F]
        uint8_t pad_02;
        uint8_t mode;         // +0x03 < 2: the pad drives a single player (0xAD0720's "1"), else "2" [I]
        uint8_t pad_04[0x10 - 0x04];
        uint8_t player;       // +0x10 the id under the cursor (0xFF none) [F]
        uint8_t pad_11[0x28 - 0x11];
    };
    static_assert(sizeof(PadCursor) == 0x28 && offsetof(PadCursor, player) == 0x10);
    constexpr uint32_t kPadCursors = 0x00592800u;
    constexpr uint32_t kSetPiece = 0x00591F24u;      // u8: the restart under way (0 in play, 7 kick-off/goal/time) [F]
    constexpr uint32_t kSidePairs = 0x00591E4Fu;     // u8[2][2]: per side two player ids (0x591E4F + 2*side, +1) [I]
    constexpr uint32_t kControlTable = 0x00CAB420u;  // u32[8]: 0xAD0720's jump table by set piece (game.ovl) [F]
    constexpr uint32_t kHumanRestart = 0x00CBCC62u;  // u8: read by 0xAD0720 for the restarts [?]
}
