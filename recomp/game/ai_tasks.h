// The team-task bytes -> player decisions (docs/GAME_AI.md §13.1), rewritten readable: the hook a mod uses to change
// which decision a player takes from the team's tasks while the rest of the game's AI keeps running. Group aidec (part
// of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic). With no hook the rewrites are the original (unit
// tests, docs/REWRITE.md §29).
//   0x915EA0  Pes6AiTask_AttackingTasks  (decisions 8..35: the team with the ball)
//   0x916620  Pes6AiTask_DefendingTasks  (decisions 36..54: the defending side)
#pragma once
#include "game_types.h"

#include <cstdint>

namespace pes6::ai
{
    // Called just before either function sets a decision: `source` is the team-task byte that named the player
    // (0xCB52A4..0xCB5310, e.g. 0xCB52AE for the main presser's 51, 0xCB52D4 + k for the k-th directional runner's 17),
    // or 0 when the decision comes from the player's own checks (his marked opponent +0x1D5 -> 39, the tactics test
    // 0x9193D0 -> 43/44, 0x910CE0 -> 27, the decision-8 checks -> 34/32/26/24/29). Return the decision to set instead
    // (or `proposed`).
    using TaskDecisionHook = uint8_t (*)(const game::MatchPlayer &player, uint8_t proposed, uint32_t source, void *user);
    void setTaskDecisionHook(TaskDecisionHook hook, void *user);
}
