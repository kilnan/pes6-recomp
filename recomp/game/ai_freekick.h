// The original AI's free-kick behaviour (decision 2, docs/GAME_AI.md §13), rewritten readable: the tuning points a mod
// uses. Group aibhv (part of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic). With the defaults the
// rewrite is the original (unit-level differential tests, docs/REWRITE.md §29-§30).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // Decision 2 (0xC68E00), the free kick: the attackers' run patterns and the defenders' line [F code]
    struct FreeKickTuning
    {
        // ---- the attackers (sub-step 1), the run pattern +0x1E0
        // pattern 0 "waiting": a dice rand(100) < attack (squad +0x81, scaled to abilityScale) / 10 + flagBonus for each of
        //   the squad flags +0x7B bit 7 and +0x81 bit 7; on success a man with free-kick job +0x1F0 = 0 starts pattern 3,
        //   a man with job 3 (the runner) starts pattern 1 when no team-mate is already running (decision 2, pattern 1)
        //   and he stands within runnerNearLine of the opponents' offside line
        int32_t abilityScale = 40;
        int32_t flagBonus = 5;
        float runnerNearLine = 2048.0f;
        // pattern 1 "check back": the point dashBack behind his own x; past dashLeave from the offside line -> pattern 2
        float dashBack = 1024.0f;
        float dashLeave = 2048.0f;
        // pattern 2 "on the line": the point on the opponents' offside line; beyond it (offside) back to 0
        // patterns 3..7 "around his man" (the man of +0x1D9, else the nearest opponent): when that man is nearer than
        //   manNearSquared (1280^2), the spot = the man + radius x (sin, cos)(the man's heading + angle); a spot within
        //   acceptSquared (2048^2) of the point is taken, a farther one makes him pick a new pattern 3..7 at random
        uint32_t manNearSquared = 0x190000;
        int32_t patternRadius[5] = {0, 1280, 1280, 1280, 1280};             // patterns 3..7
        uint16_t patternAngle[5] = {0xFFFF, 0x0000, 0x8000, 0x4000, 0xC000}; //   (0x10000 = a full turn)
        int32_t acceptSquared = 0x400000;
        // then, roles 8..28: x blended toward the side's line 0x591E80 by lineStep x tactic byte 0x591EEE percent;
        //   class 7 men in mode 4 draw a jitter rand(jitterChoices) x jitterStep - jitterOffset in x and z
        int32_t lineStep = 5;
        int32_t jitterChoices = 5;
        int32_t jitterStep = 256;
        int32_t jitterOffset = 512;
        float pitchX = 12057.0f; // |x| at most this
        int32_t attackApart = 1536; // kept this far from a nearby player (0x914430)
        // ---- the defenders (sub-steps 2/3)
        // roles from 10: x blended toward their own offside line by (defendLineBase - lineStep x tactic byte) percent;
        // everybody: never deeper than (the line height 0xCB530E + the offside line) / lineDiv
        int32_t defendLineBase = 20;
        float lineDiv = 2.0f;
        float goalLineX = 10649.0f; // the goal-line guard (0xC68C40): x = -this x goal direction, z = 0
        int32_t defendApart = 768;
        // ---- everybody: the distance from the ball, the taker
        int32_t ballArea = 2984;        // nearer the ball than this ...
        int32_t ballKeep = 2856;        // ... the point goes this far from the ball (9.15 m) ...
        int32_t ballKeepWide = 3368;    // ... or this when the point was outside ballFarSquared and the turn is small
        int32_t ballFarSquared = 0x87DE41;
        uint16_t ballTurn = 8192;       // the point's direction turned toward his own by at most this
        uint16_t ballWideTurn = 12288;
        uint32_t takerNearSquared = 0x100000; // nearer the taker than this: 1024 from him, away from the ball
        int32_t takerKeep = 1024;
        // ---- after the kick: the decision ends when the ball or the player is within endX of halfway
        float endX = 6732.5f;
    };
    FreeKickTuning &freeKickTuning();
}
