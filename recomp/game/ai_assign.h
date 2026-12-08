// The team AI's marking assignment (MarkingAssignment 0x90D6F0, docs/GAME_AI.md §11.1), rewritten readable: the tuning
// points a mod uses. Group aiteam (part of PES6_REWRITE=aiclassic). With the defaults the rewrite is the original
// (unit-level differential tests, docs/REWRITE.md §29).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // Who marks whom in the team without the ball (list 1 phase E6, open play only). x along the pitch, dir = the
    // defending team's direction (+1/-1, his first outfielder's +0x14); "line" = a side's offside line 0x591E90[side],
    // "back" = 0x591E88[side]; the dangerous attackers are those ThreatRating (0x911160) rated 3 (+0x1D4).
    struct AssignTuning
    {
        // the ball flank 0xCB52D8 (read by the marking spot code): +-flankWidth when |ball z| is beyond it, else moved
        // flankEase % per call toward the ball's z (0x9835C0); toward 0 when the carrier has room (0xCB5397), the
        // attackers break away (gp-31080) or the defending phase is 4/5
        float flankWidth = 5160.0f;
        float flankEase = 3.0f;
        // the threat list: phase 5 leaves out the dangerous attackers wider than phase5Width, and those on the ball's
        // side, wider than the ball and wider than phase5Wide
        float phase5Width = 5160.0f;
        float phase5Wide = 2344.0f;
        // "all covered" (0x90F270 = 2): the rest runs only every (coveredMask + 1)-th call (counter 0xCB52DC)
        uint8_t coveredMask = 3;
        // who may mark (defenders with +0x1D8 < 2, i.e. not a designated marker): within lineBand of his own line and
        // deeper than his back x or of a role below lineRoleLimit; otherwise only when already in a special marking
        // (decision 39 sub-step 5/7/8/9/10, or marking type +0x1D6 1/4). Roles 4/5 never.
        float lineBand = 6144.0f;
        uint8_t lineRoleLimit = 24;
        // a CPU-kept man (+0x24 = 1) by CPU level 0x591BBC: level 0 releases roles >= cpuRoleLevel0, levels 1 and 2
        // roles >= cpuRoleLevel1 (level 2 only when 0x288670(squad +0x6B & 0x7F, cpuAbilityBase) < cpuAbilityMin)
        uint8_t cpuRoleLevel0 = 10;
        uint8_t cpuRoleLevel1 = 17;
        int32_t cpuAbilityBase = 20;
        int32_t cpuAbilityMin = 60;
        // he keeps his current man (and the man leaves the list) in a special marking, or by the defending phase:
        // 4/5: not more than deepAhead ahead of the man and, when 0xCB5308 is set or his role < deepRole, |dz| <
        // deepWidth; then a role below deepCentralRole (the back line) lets go of a man wider than deepCentral
        float deepAhead = 768.0f;
        float deepWidth = 2560.0f;
        uint8_t deepRole = 10;
        uint8_t deepCentralRole = 8;
        float deepCentral = 5160.0f;
        // 2/3: (0xCB5308 set, or all covered and his role < midRole) not more than midAhead ahead of the man, |dz| <
        // midWidth and the man within midBallWidth of the ball's z (or on the ball's side within midCentral); or he is
        // within midLineBand of his line and |z| < midLineWidth
        float midAhead = 1280.0f;
        float midWidth = 2560.0f;
        float midBallWidth = 3072.0f;
        float midCentral = 5160.0f;
        uint8_t midRole = 10;
        float midLineBand = 1536.0f;
        float midLineWidth = 2344.0f;
        // the order of the threats (ascending): |flank - z| + (|x - ball x| ahead of the ball, else |x - the
        // defenders' line|) << threatDepthShift + (|vx| << threatRunShift when running toward goal)
        uint8_t threatDepthShift = 2;
        uint8_t threatRunShift = 4;
        // the order of the free defenders: |flank - z| (+ |x - ball x| << freeDepthShift for the earlier one ahead
        // of the ball); then two centre-backs (roles 8/9) closer in z than pairBase + 16 x their partnership
        // (0x99F400) are ordered by z
        uint8_t freeDepthShift = 2;
        float pairBase = 512.0f;
        // the cost of defender D on attacker A (the lowest below maxCost wins)
        int32_t maxCost = 26930;
        float zoneReach = 8729.0f;   // |A z - D's zone z (+0x78)| beyond this: not a candidate (unless a breakaway)
        float nearLine = 2048.0f;    // D within this of his line: |A z - (D z + zone z) / zoneShares|
        int32_t lineSlack = 2048;    // ... else + |D x - line| - lineSlack
        float zoneShares = 2.0f;
        float wideZone = 4364.5f;    // |A z - zone z| beyond this: + |wideZone - |A z + zone z||
        int32_t switchCost = 1536;   // D is not on A already (or 0xCB53C5 = 0)
        int32_t keepAll1 = 1024;     // D on A, 0xCB53C5 = 1: cost x 3/4 + this
        int32_t keepAll2 = 512;      // D on A, 0xCB53C5 = 2: cost / 2 + this
        float fullBackWidth = 3752.0f; // roles 1/3/7: phase 4/5 skip a man within it; phase 3 + 2 (|z| - this)
        float fullBackOut = 5160.0f;   // phase 3: ... and skip a man within this
        float centreBackWidth = 2344.0f; // roles 8/9: + (this - |z|) for a man within it
        uint8_t midfieldRole = 17;   // D's role >= this: + midfieldCost unless 0x90B8B0(A) < 2
        int32_t midfieldCost = 1536;
        uint8_t forwardRole = 24;    // >= this: 0x90B8B0(A) 1: + forwardCost; 2: not a candidate
        int32_t forwardCost = 1024;
        uint8_t highRole = 10;       // phases 0-2: + highCost for a role >= highRole
        int32_t highCost = 1024;
        uint32_t coverDistSq = 0x400000u; // 0xCB53C6 = 1 when a dangerous attacker has no marker within 2048
    };
    AssignTuning &assignTuning();
}
