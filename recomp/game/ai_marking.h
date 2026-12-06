// Decision 39 (0x98C460), man-marking, rewritten readable (docs/GAME_AI.md §13): the tuning points a mod uses. Group
// aibhv (part of PES6_REWRITE=aiclassic). With the defaults the rewrite is the original (unit-level differential tests,
// docs/REWRITE.md §29-§30). The distance and the spot themselves are MarkingTuning (ai_behaviours.h).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // [F code]
    struct ManMarkTuning
    {
        // when the marking (re)starts: +0x1F4 = keenBase + marking ability / keenDiv, at most keenMax (ability = squad
        // +0x6B rescaled above 20 by 0x288670; the field is read by other code [?])
        int32_t keenBase = 40;
        int32_t keenDiv = 2;
        int32_t keenMax = 100;
        // a man rated threat 1 (the widest attacker per flank, 0x911160) is let go, in open play and with loose marking
        // (tactics mode 0/1, not a strict sub-step), by markers whose role is below this
        uint8_t dropRole = 8;
    };
    ManMarkTuning &manMarkTuning();
}
