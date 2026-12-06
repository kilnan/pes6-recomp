// The original AI's behaviours, second batch (docs/GAME_AI.md §13), rewritten readable: the tuning points a mod uses.
// Group aibhv (part of the "Classic AI, deciphered" variant: PES6_REWRITE=aiclassic). With the defaults the rewrites
// are the original (unit-level differential tests, docs/REWRITE.md §29-§30).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // Decision 41 (0x98B5B0), close down: the side's second man supports the first man [F code]
    struct CloseDownTuning
    {
        uint16_t facingBelow = 12288;   // break state 10 in his own half: the end tests are skipped while his heading is
                                        //   within this of the ball's direction +0x58 (0x9B3070; 0x10000 = full turn)
        uint32_t nearSquared = 0x100000; // sub-step 1, after the chase: nearer the first man than this (p +0x158[id],
                                        //   a squared distance, 1024^2) -> the cover spot beside him, else ahead of the ball
        uint16_t coverTurn = 8192;      //   the cover spot: the first man's direction to him turned toward his own
                                        //   heading by at most this (45 degrees, 0x9B32D0) ...
        int32_t coverDistance = 1024;   //   ... this far from the first man
        int32_t ballLead = 2048;        //   else the ball + this along his heading
        float passBehind = 2560.0f;     // sub-step 2 (a pass, ball action 7 or 2): x = first man x - this x goal direction
        float passMaxX = 9241.0f;       //   |x| clamped to this
        float landingPull = 5.0f;       //   a ball in the air (0x591F38 != 32767): z = landing z pulled toward his own
                                        //   z by this many tenths (0x983610), else the ball z ...
        float centrePull = 1.0f;        //   ... then pulled toward the middle (z 0) by this many tenths
        int32_t zApart = 1024;          //   and kept at least this far (in z) from the first man
    };
    CloseDownTuning &closeDownTuning();

    // Decision 12 (0xC661A0), on the ball: the dribble heading. The goal direction is 0xCB5386[side] [F code; the
    // meaning of the callees I]
    struct CarryTuning
    {
        uint8_t restrictLevel = 2;      // 0x962BC0 (p) below this: no turning toward goal
        uint8_t skillLevel = 2;         // 0x962BC0 == this: only with the squad +0x72 skill (rescaled above 40) ...
        int32_t skillBelow = 80;        //   ... at least this
        uint32_t spaceRange = 0x100000; // 0x9909D0 (p, this): 0 = the three pressure tests run
        uint16_t pressWidth[3] = {4096, 8192, 16384};         // 0x952420 (p, goal dir, width, range): all three
        uint32_t pressRange[3] = {0x310000, 0x1E4000, 0x100000}; //   true = pressed, no turning toward goal
        uint8_t counterFrom = 4;        // 0xCB5382 at least this: turning only while 0x952A50(0x952910(p)) > 0
        uint32_t receiveRange = 0x100000; // receiving a loose ball: the heading 0xAA3740 (p, goal dir, this) ...
        uint8_t blockedFrom = 99;       //   ... or 0x952760 (p) when its space score 0x952A50 is at least this
        uint16_t receiveTurn = 6145;    //   steer it when it is this far or more from the goal direction
        uint16_t turn45From = 12288;    // on the ball: his heading 0x967760 this far from the goal direction (to
        uint16_t turn45To = 20480;      //   turn45To, inclusive) -> turned toward goal by turn45Step, steered when
        uint16_t turn45Step = 8192;     //   its space score is below blockedFrom
        uint16_t turn90To = 28672;      // from turn45To to below this -> turned by turn90Step, steered when its score
        uint16_t turn90Step = 16384;    //   is below the straight goal direction's score
    };
    CarryTuning &carryTuning();

    // Decision 7 (0xC65990), the keeper holds the ball: everybody takes a shape for the distribution [F code]
    struct KeeperShapeTuning
    {
        uint8_t defenderRole = 10;      // roles below this are defenders (both teams)
        float dropDeep = 4096.0f;       // the keeper's opponents: defenders drop this much deeper than the defensive point
        float linePull = 1.0f;          //   the others: x pulled toward their own offside line by this many tenths ...
        float lineBack = 2048.0f;       //   ... then this much deeper
        float zNarrowMul = 8.0f;        //   z = z * mul / div (narrower)
        float zNarrowDiv = 10.0f;
        float pushUp = 2048.0f;         // the keeper's team: the non-defenders push this much higher than the off-ball point
        float offsideMargin = 512.0f;   //   never closer than this to the opponents' offside line
        float settleUnit = 2048.0f;     // "settled" (sub-step 3 / 5): |x - +0x6C| below this x a factor (0x90B8B0 /
                                        //   0x90B990 by role) ...
        uint32_t settleTime = 0x400000; //   ... and +0x110 at least this ...
        float settleZ = 4364.5f;        //   ... and |z - point z| at most this
    };
    KeeperShapeTuning &keeperShapeTuning();
}
