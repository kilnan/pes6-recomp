// The original AI's per-player decision dispatcher 0x96B070, rewritten readable (docs/GAME_AI.md §13.1): the hook a mod
// uses to change who does what while the rest of the game's AI keeps running. Group aidec (part of the "Classic AI,
// deciphered" variant: PES6_REWRITE=aiclassic). With no hook the rewrite is the original (unit tests, REWRITE.md §31).
#pragma once
#include "game_types.h"

#include <cstdint>

namespace pes6::ai
{
    // Why the dispatcher gives a decision (the decision it gives by default in brackets)
    enum class DecisionReason : uint8_t
    {
        KeeperHoldsBall,   // the keeper holds the ball (0x591F14): everybody [7]
        FirstManOnBall,    // the side's first man to the ball, on it or receiving it (0x967560) [12]
        FirstManTeamBall,  // the first man, his team has the ball, he is not on it [14]
        FirstManGoToBall,  // the first man, his team does not have the ball: go for it [37]
        BallManRepick,     // a second or support man whose situation changed (0xA17240 / 0xA1A5C0): re-pick [0]
        BallManCloseDown,  // a second or support man of the defending team, the carrier close or coming (0xC5EAB0) [41]
        RestartMarkMan,    // a restart decision (1..3) with an opponent to mark (+0x1D5) [39]
    };
    // Called just before the dispatcher sets the decision; return the decision to give instead (or `proposed`).
    using DecisionHook = uint8_t (*)(const game::MatchPlayer &player, DecisionReason reason, uint8_t proposed, void *user);
    void setDecisionHook(DecisionHook hook, void *user);
}
