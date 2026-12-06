// The team AI's threat rating (ThreatRating 0x911160, docs/GAME_AI.md §11.1), rewritten readable: the tuning points a
// mod uses. Group aiteam (part of PES6_REWRITE=aiclassic). With the defaults the rewrite is the original (unit-level
// differential tests, docs/REWRITE.md §29).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // How dangerous each attacker (the team with the ball) is, +0x1D4: 3 dangerous, 2 less, 1 a threat, 0 none [F code].
    // x along the pitch, dir = the attacking team's direction (+1/-1); "line" = the defenders' offside line
    // 0x591E90[side ^ 1], "front" = his own side's most advanced outfielder 0x591E80[side], "back" = 0x591E88[side].
    // The rule set is chosen by the attacking team's phase +0x20D: 4/5 (deep), 2/3 (middle), 0/1 (high).
    struct ThreatTuning
    {
        // defenders (the team without the ball): +0x1D4 counts down by 1 every ticks(3)-th call (0x5926DF); a defender
        // with the ball past 6016 ahead (0x98F410), himself beyond defenderDeepX along dir and |z| < defenderWidth
        // only every ticks(6)-th call (0x5926E2)
        float defenderDeepX = 7961.0f;
        float defenderWidth = 4392.0f;
        // an attacker's predicted x: (aim x + posShare x) / shares + velLead x vx (phases 2-5; 0/1: without vx).
        // posShare's register is reused: in phases 4/5 the ball's z is halved by it, in 2/3 it is also the blend weight
        // and the divisor of the ball's z (see middleWidth)
        float posShare = 2.0f;
        float shares = 3.0f;
        float velLead = 24.0f;
        // a high line (|line| beyond highLine) widens the reach by (|line| - highLine) x deepLineGain / deepLineDiv
        // (phases 4/5) or / middleLineDiv (2/3)
        float highLine = 9241.0f;
        float deepLineGain = 2.0f;
        float deepLineDiv = 3.0f;
        float middleLineDiv = 2.0f;
        float wasThreatMargin = 1024.0f; // + reach for an attacker rated 3 on the last call (marked 255 meanwhile)
        float openLaneMargin = 512.0f;   // phases 4/5: + reach when nobody blocks his lane to goal (0x905270)
        // dangerous (3) when the predicted x is within this (+ the margins) of the line ...
        float deepReach = 1536.0f;   // phases 4/5
        float middleReach = 2048.0f; // phases 2/3, only for an attacker not more than middleBehindBall behind the ball
        float highReach = 2560.0f;   // phases 0/1 (also: within it of his own front), without vx
        float middleBehindBall = 1024.0f;
        // ... and central: |z| < centralWidth (phases 4/5, 0/1); phases 2/3: |blend10(z, -ball z / posShare,
        // posShare)| < middleWidth
        float centralWidth = 5160.0f;
        float middleWidth = 3368.0f;
        // phases 4/5, near the line but wide: 2 when |blend10(z, -ball z / posShare, deepWideBlend)| < deepWideWidth
        float deepWideBlend = 1.0f;
        float deepWideWidth = 5672.0f;
        // phases 4/5: 2 when x * dir > deepAheadBase - (deepAheadGoal - |ball x|) / deepAheadDiv and |z| < deepAheadWidth
        float deepAheadBase = 7449.0f;
        float deepAheadGoal = 13465.0f;
        float deepAheadDiv = 3.0f;
        float deepAheadWidth = 3368.0f;
        // the opponents' tactics value v (0x290B80 on 0x5A216F + 33 / 0x5A2183, by team ^ 1) in steps of v / 14:
        int32_t teamValueStep = 512;  // phases 4/5: 1 when x * dir > deepFlankBase - step x v / 14
        int32_t deepFlankBase = 6544;
        // phases 2/3 and 0/1:
        uint8_t oneTwoDecision = 13;  // 2/3: a man in this decision (the one-two run) ahead of the ball: 3
        float behindBall = 2048.0f;   // "not more than this behind the ball" in the runner, open-lane and ahead tests
        float nearLine = 2048.0f;     // 2/3: 3 within this of the line or of his front (after the open-lane test)
        float middleWideBlend = 1.0f; // 2/3: |blend10(z, -ball z, this)| < centralWidth, ahead of the ball - behindBall
                                      //   and of his back: 2
        int32_t leadFrames = 44;      // where he will be: x + vx x ticks(this) when running forward; past the ball: 2
        // 2/3: 1 when |z - ball z| <= laneWidthBase + step v/14, his x not behind the ball by more than behindStep x
        // v/14, and x * dir > farBase - step x v/14 (0/1: the second test only, with teamValueStep)
        float laneWidthBase = 5120.0f;
        int32_t behindStep = 768;
        int32_t farBase = 3272;
        // restart 2: the man in decision 3 named in the set-piece list (0xBEEA30): ball shallow (x * dir <=
        // freeKickDeep): 3 when within the distance 0x9B33A0 < nearDistance and ahead of the ball - freeKickAhead, 0
        // when near and behind, 1 when far; ball deep: 3 in the list, else 2/3 drop to 1
        float freeKickDeep = 6732.5f;
        uint32_t nearDistance = 0x844001u; // (2944 squared + 1)
        float freeKickAhead = 256.0f;
    };
    ThreatTuning &threatTuning();
}
