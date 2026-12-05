// The AI API (docs/AI_API.md): the seam between the game's decision layer (the CPU's 0x96F290 and what it calls; the
// pad's 0x99E470 for humans) and its execution layer (the action state machine 0xACFAB0, motion, ball, switch).
// Opt-in (PES6_AIAPI, docs/SWITCHES.md); nothing is installed without it.
//
//   Observation  what a policy sees each time it is asked: the match, the ball, the 22 players (read from the RAM)
//   Intent       what a policy decides for one player: exactly the fields the game's own decision code hands to the
//                execution layer (measured with PES6_AIAPI=map, docs/AI_API.md §2), typed
//   Policy       decide(Observation, team, due, Intent[11]) per team
// The game's own AI is one Policy ("reference"): its original code runs, its outputs are captured into an Intent,
// all its writes are undone, and the Intent is applied again through the same path as any other policy's.
#pragma once
#include "ps2_runtime.h"

#include <cstdint>

namespace pes6::aiapi
{
    // ---------------------------------------------------------------------------------------------- observation
    struct PlayerObs
    {
        uint8_t id = 0;           // 1..22 (1-11 home, 12-22 away); index in Observation::player
        uint8_t team = 0;         // +0x12 0 home, 1 away
        uint8_t slot = 0;         // +0x11 squad slot (0-10 the starters; the formation's position)
        uint8_t active = 0;       // info+0x2C != 0: on the pitch this tick
        uint8_t controller = 8;   // +0x47 pad 0-7, 8 = CPU
        uint8_t actionClass = 0;  // +0x16 (7 = ball at feet)
        int16_t action = 0;       // +0x18
        int16_t goalDir = 0;      // +0x14 +1/-1: the goal it attacks is at x = 13465 * goalDir
        float pos[3] = {};        // +0xE0 x (long axis), y (negative up), z; ~255 units per metre
        int32_t speed = 0;        // +0x1C 1/256 unit per tick
        uint16_t heading = 0;     // +0x26 body (0x10000 = full turn)
        uint16_t moveDir = 0;     // +0x28 direction of travel
        uint8_t decision = 0;     // +0x1DD the CPU's current decision (0 none)
    };
    struct BallObs
    {
        float pos[3] = {};  // +0x10
        float vy = 0;       // +0x30
        int32_t speed = 0;  // +0x50 horizontal, 1/256 unit per tick
        uint16_t dir = 0;   // +0x58
        uint8_t state = 0;  // +0x62 0 dead, 1 air, 2 rolling, 3 at feet, 4 placed
    };
    struct MatchObs
    {
        uint8_t setPiece = 0;   // 0x591F24 0 = in play, else the restart under way
        uint8_t owner = 0;      // 0x591E18 the player owning the ball (0 none)
        uint8_t feetOwner = 0;  // 0x591E4C the player the ball is attached to
        uint8_t lastTouch = 0;  // 0x591E57
        uint8_t period = 0;     // 0x591DCD 0/1 halves, 2/3 extra time
        int16_t goals[2] = {};  // HUD copies 0xCCBD04/08 (left, right of the screen)
        int16_t minutes = 0, seconds = 0; // HUD clock 0xCCBD0C/10
    };
    struct Observation
    {
        uint64_t tick = 0; // match ticks seen by the API (one per 0xAD0A20 call)
        MatchObs match;
        BallObs ball;
        PlayerObs player[23]; // [0] the referee (unused)
        // the two teams by +0x12, each by squad slot +0x11 (0 = the keeper): the player id, 0 = none. The ids are not
        // fixed per team (measured: the records of the two teams swap between the halves)
        uint8_t member[2][11] = {};
    };

    // ---------------------------------------------------------------------------------------------- intent
    // One player's decision for this tick: the record fields the decision layer writes and the execution layer
    // reads (docs/AI_API.md §2.1). Generated from ai_api_fields.h.
    struct Intent
    {
#define AIAPI_INTENT(type, name, off, what) type name;
#include "ai_api_fields.h"
#undef AIAPI_INTENT
    };

    class Policy
    {
    public:
        virtual ~Policy() = default;
        virtual const char *name() const = 0;
        // `due`: bit i = the team's player in slot i (Observation::member[team][i]) is asked now (the game asks one CPU player at a time, in its own
        // order; a team policy may decide all 11 at the first ask of the tick and the host keeps the rest). Only the
        // `due` entries of `out` are applied; they come in filled with the player's current record (hold = no change).
        virtual void decide(const Observation &obs, int team, uint32_t due, Intent out[11]) = 0;
        // one line of the policy's own counters for the end-of-run report (optional)
        virtual void report(char *buf, size_t n) const { (void)n, buf[0] = 0; }
    };

    // recomp/game/rewrite.cpp calls these: install once at start (before the rewrites' early return), and after an
    // overlay's table entries are written (after the rewrites' own entries, so the API sits on top of them)
    void install(PS2Runtime &runtime);
    void onImageActivated(PS2Runtime &runtime, const char *image);
}
