// The original AI's man-marking spot and header chase, rewritten readable (docs/GAME_AI.md §13): the tuning points a
// mod uses. Group aibhv (part of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic). With the defaults the
// rewrites are the original (unit-level differential tests, docs/REWRITE.md §29-§30).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // 0x90BD80, the goal-side marking spot of decision 39 (called by 0x912460 Pes6AiMark_Spot) [F code]. x along the
    // pitch, dir = the marker's attacking direction (+1/-1): "goal-side" = -dir.
    struct GoalSideTuning
    {
        float ballManX = -13465.0f;   // the opponents' first man to the ball: x blended toward this * dir ...
        float ballManBlend = 2.0f;    //   ... by this / 10 (0x983610), z = his z
        float atGoalAimShare = 3.0f;  // a man coming at goal (aim behind him, or in the box he attacks):
        float atGoalShares = 4.0f;    //   x = (x + 3 x') / 4 - d * dir (x' = his aim kept within speed/8 in class 7)
        float aimShare = 7.0f;        // else x = (x' + 7 x) / 8 - d * dir (the weight of his position, of 8)
        float shares = 8.0f;
        float inFront = 256.0f;       // decision 39 sub-step 6 ("in front"): x = (x' + 7 x) / 8 + this * dir
        float clampWide = 12569.0f;   // |x| limits: team phase 4 ...
        float clampNarrow = 12057.0f; //   ... else (and the last clamp toward his own goal)
        float runnerBallX = 9241.0f;  // a runner (task 0xCB5301..03): his z blend +50 % when |ball x| is beyond this
        float leadVz = 32.0f;         // threat 1/2 (and threat 3 coming inside): z = his z + this * vz
        float goalSide = 256.0f;      // threat 1/2: x = his x - this * dir ...
        float goalSideRun = 1024.0f;  //   ... from his aim kept within this of him when he runs at goal
        int32_t leadFrames = 48;      //   ... ahead of a man running at goal by vx * ticks(this)
        float passGoalSide = 768.0f;  // a ball played to him (or a breakaway): at least this goal-side of him
        float deepBallX = 13081.0f;   // ball beyond |x| 12057: |x| <= (this + |ball x|) / 2
    };
    GoalSideTuning &goalSideTuning();

    // 0x970F70, the header / aerial-duel state machine of the ball chase (+0x210) [F code]
    struct AirChaseTuning
    {
        float attackX = 6732.0f;        // state 0: attacking (7) beyond x * dir > this, or within this of 0x591E80[side]
                                        //   in the attacking half; else defensive (1)
        int32_t turnLimit = 20480;      // state 7 header: turned more than this from the ball (+0x10C) ...
        int32_t turnPaceBase = 4352;    //   ... and faster than this - 12 x his +0x5C: no header
        uint16_t noHeaderMotion = 569;  // no header while his motion (info +0x30) is this
        float highPath = -256.0f;       // the ball's path now above this (y grows down): header at once ...
        int32_t nearLift = 1504;        //   ... else only when |ball +0x30| is at least this
        int32_t reachBase = 4096;       // state 2 (class 27) in a breakaway: within ((+0x86 bit 0) << 10 + 10 x
                                        //   0x288670(+0x7A, 30) + this)^2 (+0x124)
        uint32_t closeDistance = 0x2400000u; // state 2: +0x124 below this and the turn below closeTurn: state 5
        int32_t closeTurn = 6144;
        float highBall = -336.0f;       // state 2: the ball above this: 0x9F42B0(p, 336) into +0x90
        uint8_t spaceBelow = 60;        // state 2 in a breakaway: steer toward +0x120 when 0x952A50 is below this
    };
    AirChaseTuning &airChaseTuning();
}
