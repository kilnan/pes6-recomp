// The team AI's jobs (docs/GAME_AI.md §11.1), rewritten readable: the tuning points a mod uses. Group aiteam (part of
// PES6_REWRITE=aiclassic). With the defaults the rewrites are the original (unit-level differential tests,
// docs/REWRITE.md §29).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // The overlap run (OverlapRunner 0x918780 / its test 0x91A380): who of the team with the ball is sent forward
    // past the ball (decision 28, task byte 0xCB52AB) [F code]
    struct OverlapTuning
    {
        // the runner's distance (along x) to his own side's most advanced outfielder 0x591E80[side]: only from
        // frontNear to frontFar (included) the run is likely, chance = keenness +0x1CA / keenDiv ...
        float frontNear = 1536.0f;
        float frontFar = 4096.0f;
        int32_t keenDiv = 5;
        // ... + this with the squad flag +0x7C bit 7, else + this with +0x7D bit 7 ...
        int32_t flag7CBonus = 30;
        int32_t flag7DBonus = 15;
        // ... and + this (at any distance) for the roles midRoleLo..midRoleHi
        uint8_t midRoleLo = 31;
        uint8_t midRoleHi = 35;
        int32_t midRoleBonus = 15;
        // the ball not farther (along x) than ballRange + ballRangeAbility x squad +0x6A (rescaled above
        // abilityBase by 0x288670)
        float ballRange = 6732.5f;
        int32_t ballRangeAbility = 32;
        int32_t abilityBase = 20;
    };
    OverlapTuning &overlapTuning();

    // The main presser (MainPresser 0x918D80): which centre-back of the team without the ball steps out to the ball
    // (decision 51, task byte 0xCB52AE) [F code]
    struct PresserTuning
    {
        // the ball's predicted point (0x5926E6 ticks ahead) must be this central, |z| at most:
        float breakWidth = 5160.0f;   // when the carrier's opponents are flagged as broken through
        float sweeperWidth = 4392.0f; // else, when the team has a player in sweeperRole
        float narrowWidth = 3368.0f;  // else, and only with fewer than coneMax players in the carrier's cone
        uint8_t sweeperRole = 4;
        int32_t coneBase = 1536;      // the cone's reach: |carrier x| / 2 + coneBase
        uint32_t coneMax = 3;
        // the candidates' score (lowest wins): +0x110 (his time to the ball) - d * |d|, d = how far the ball is
        // ahead of him toward the opponents' goal; only below startScore (13465 squared)
        uint32_t startScore = 0x0ACE8370u;
    };
    PresserTuning &presserTuning();
}
