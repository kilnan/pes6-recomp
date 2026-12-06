// The original AI's behaviours (one per decision +0x1DD), rewritten readable (docs/GAME_AI.md §13): the tuning points a
// mod uses. Group aibhv (part of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic). With the defaults the
// rewrites are the original (unit-level differential tests, docs/REWRITE.md §29-§30).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // Decision 8 (0xC66F20), the attacking rest. When the team has just lost the ball a forward may stay up the pitch
    // instead of tracking back [F code]:
    struct HoldShapeTuning
    {
        float stayUpDepth = 7961.0f;  // only beyond this, goal direction * x (about 31 m from halfway)
        float stayUpWidth = 4392.0f;  // and centrally: |z| below this
        int32_t stayUpDiceBase = 50;  // dice: rand(base - attack / attackDiv + 5 * flag) < below, attack = squad
        int32_t stayUpAttackDiv = 5;  //   +0x81 rescaled above 40 (0..100), flag = squad +0x7E bit 7; the squad flag
        int32_t stayUpDiceBelow = 25; //   +0x7A bit 7 skips the dice
        int32_t keepApart = 2048;     // 0x914430: the point kept this far from a nearby player
    };
    HoldShapeTuning &holdShapeTuning();

    // Decision 36 (0x98D350), the defensive rest [F code]:
    struct DefensiveRestTuning
    {
        int32_t keepApart = 1024;     // 0x914430: the point kept this far from a nearby player
        uint8_t midfieldRole = 10;    // roles from here on (midfielders, forwards) never stand deeper than the line height
        uint8_t wideRole = 8;         // defenders below this role pull their z toward the ball early in the possession
        float ballZPull = 6.0f;       //   by this many tenths (0x983610: lerp by f14 / 10)
        float squeezeDiv = 3.0f;      // sub-step 3: z = (z + ball z) / squeezeDiv
    };
    DefensiveRestTuning &defensiveRestTuning();

    // Man-marking (decision 39): the distance kept goal-side of the marked man, 0x90CDF0 [F code]
    struct MarkingTuning
    {
        int32_t openPlay = 768;       // in open play and at corners (restarts 0 and 3): 3 m
        int32_t setPiece = 896;       // at throw-ins and free kicks (restarts 2 and 1)
        int32_t freeKickAbility = 2;  // free kicks: minus this x the marking ability (squad +0x6B rescaled above 20)
        int32_t ballBehindDiv = 2;    // set pieces with the ball nearer his goal than the marker: + |dx| / this
        int32_t tightBase = 128;      // when 0x98F220 says so: (distance + this) / 2 (tighter)
    };
    MarkingTuning &markingTuning();

    // Decision 4 (0xC68B80, the goal kick): after the kick the decision ends when the sub-step reaches this [F code: 4,
    // i.e. three ticks]
    constexpr uint8_t kShortWaitTicks = 4;
}
