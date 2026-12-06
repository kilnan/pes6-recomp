// The original AI's per-role adjusters of the off-ball point (docs/GAME_AI.md §7.3 point 3, §7.4 point 5), rewritten
// readable: the tuning points a mod uses. Group aipos (part of PES6_REWRITE=aiclassic). With the defaults the rewrites
// are the original (unit-level differential tests, docs/REWRITE.md §29).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // 0x978910 Pes6AiRole_WideAttack: the wide players of the team with the ball (formation roles 15-16 and 22-23),
    // by the team phase +0x20D (where the ball is: 0/1 around halfway, 2/3 the attacking half, 4 wide and deep, 5 deep
    // and central) and the player's "arrow" class (+0x1DC through 0x90B8B0: 0 none, 1 other, 2 for 3/4/5) [F code]
    struct WideAttackTuning
    {
        // phases 0/1: x = 0x591E88[side] / halfwayDiv
        float halfwayDiv = 2.0f;
        // phases 2/3: z this many tenths toward the ball's predicted z (0x5926E2 ticks ahead), then forward by the
        // team level 0x591EEE x levelStep[arrow class]; class 2 first pulls x this many tenths toward the ball's
        // predicted x (0x5926E1 ticks ahead)
        float midBallZTenths = 1.0f;
        float midBallXTenths = 1.0f;
        int32_t levelStep[3] = {192, 384, 512};
        // phase 4 with arrow class 2 (the overlap): x = dir x (overlapDepth - (overlapLevels - level) x overlapStep)
        // below level overlapFullLevel, dir x overlapDepth from it on
        float overlapDepth = 10649.0f;
        int32_t overlapLevels = 4;
        int32_t overlapStep = 1024;
        uint8_t overlapFullLevel = 3;
        // phase 4: the winger on the far side of the focus (role 23 when focus z x dir < 0, role 22 otherwise) tucks z
        // toward the centre by ability / tuckAbilityDiv + tuckBase tenths (ability = squad +0x81 rescaled above
        // tuckAbilityBase); then |x| is kept within maxDepth (whole units, the float truncated)
        uint8_t tuckRoleFocusNeg = 23;
        uint8_t tuckRoleFocusPos = 22;
        int32_t tuckAbilityBase = 40;
        int32_t tuckAbilityDiv = 20;
        int32_t tuckBase = 1;
        float maxDepth = 10649.0f;
        // phase 5: x this many tenths toward the ball; a player not yet past deepHoldX (|x|) holds at dir x deepHold;
        // z toward the centre by ability / tuckAbilityDiv + deepTuckBase tenths
        float deepBallXTenths = 1.0f;
        float deepHoldX = 9241.0f;
        float deepHold = 6169.0f;
        int32_t deepTuckBase = 3;
    };
    WideAttackTuning &wideAttackTuning();

    // 0x976510 Pes6AiRole_Striker: the forwards of the team with the ball (formation roles 29-40), by the team phase
    // (phase 0 with the ball in his attacking zone, 0x98F4A0, counts as 3) and the arrow class (0x90B8B0) [F code]
    struct StrikerTuning
    {
        int32_t arrowWeight[3] = {0, 3, 6}; // per arrow class: the "keenness" k used below (0..10)
        uint8_t targetManRoleLo = 29;       // roles targetManRoleLo..Hi first pull x toward 0x591E88[side] by
        uint8_t targetManRoleHi = 30;       //   targetManTenths[0] (phases 0/1) / [1] (phase 2) tenths
        float targetManTenths[2] = {2.0f, 1.0f};
        // phases 0/1: z x halfwayZScale (the others); then within leadBase + leadPerK x k of the ball (along x) the
        // point goes that far ahead of the ball
        float halfwayZScale[2] = {6.0f, 7.0f}; // numerator, denominator
        int32_t leadBase = 2560;
        int32_t halfwayLeadPerK = 160;
        // phases 2/3/5: z away from the ball's predicted z (toward -z) by awayBase[0] (phase 2) / [1] (3/5) + 2k
        // percent; x depthTenths tenths toward dir x depthTarget; z x centralZScale when |his z| < centralWidth,
        // else x wideZScale
        int32_t awayBase[2] = {15, 5};
        int32_t awayPerK = 2;
        float depthTarget = 9241.0f;
        float depthTenths = 2.0f;
        float centralWidth = 5160.0f;
        float centralZScale[2] = {5.0f, 6.0f};
        float wideZScale[2] = {3.0f, 4.0f};
        // phase 2: within leadBase + 128 k of the ball: x = ball x + x + dir x that (sic, the original adds both);
        // phases 3/5: within deepLeadBase + 128 k: x = ball x + dir x that; then a focus within laneWidth of his z
        // and 0x952420(p, side x 128, coneWidth, coneRange) keep z = his z
        int32_t leadPerK = 128;
        int32_t deepLeadBase = 2048;
        float laneWidth = 3072.0f;
        int32_t coneWidth = 4096;
        int32_t coneRange = 0x240000;
        // phase 4 (the ball wide and deep): x 3 tenths toward the ball's predicted x (0x5926E6 ahead), then k tenths
        // toward dir x boxDepth; z on the focus' side moves boxAwayPercent % toward -(ball z), z halved, the player's
        // own z when he is on the far side and nearer the focus; |z| at most boxWidth (the goal area)
        float boxBallTenths = 3.0f;
        float boxDepth = 12057.0f;
        float boxAwayPercent = 10.0f;
        float boxZDiv = 2.0f;
        float boxWidth = 2344.0f;
    };
    StrikerTuning &strikerTuning();

    // 0x9783E0 Pes6AiRole_CentralMidfield: the central midfielders of the team with the ball (formation roles 17-21);
    // the same code as WideAttack at other addresses, without the tuck-in of phase 4 [F code]
    struct CentralMidfieldTuning
    {
        // phases 0/1: x = (x + 0x591E88[side]) / halfwayDiv; phases 0..3: z toward the ball's predicted z by
        // |z - ball z| / zShiftUnit percent
        float halfwayDiv = 2.0f;
        int32_t zShiftUnit = 512;
        // phases 2/3: as WideAttackTuning
        int32_t levelStep[3] = {192, 384, 512};
        float midBallXTenths = 1.0f;
        // phase 4: every arrow class but 0 goes to the overlap depth (as WideAttackTuning); |x| at most maxDepth
        float overlapDepth = 10649.0f;
        int32_t overlapLevels = 4;
        int32_t overlapStep = 1024;
        uint8_t overlapFullLevel = 3;
        float maxDepth = 10649.0f;
        // phase 5: as WideAttackTuning
        float deepBallXTenths = 1.0f;
        float deepHoldX = 9241.0f;
        float deepHold = 6169.0f;
        int32_t tuckAbilityBase = 40;
        int32_t tuckAbilityDiv = 20;
        int32_t deepTuckBase = 3;
    };
    CentralMidfieldTuning &centralMidfieldTuning();

    // 0x975DE0 Pes6AiRole_FullBackOverlap: the full-backs of the team with the ball (formation roles 8-9) [F code]
    struct FullBackTuning
    {
        // k: per class of 0x90B990 (+0x1DC; class 1 only when 0x98F750 is false) + secondArrowK when 0x90B8B0(p, 1)
        // (+0x1FD) is 2; k = 0 unless the defence outnumbers the opponents' forwards near the own line
        int32_t classK[3] = {0, 1, 2};
        int32_t secondArrowK = 1;
        // only with the ball ahead: dir x ball x > ballAheadBase - ballAheadPerLevel x level
        float ballAheadBase = 1683.125f;
        int32_t ballAheadPerLevel = 768;
        // the point past the ball: ball x + dir x leadUnit x (leadLevelWeight x level + attack), attack = squad
        // +0x81 rescaled above attackBase; x moves k x ballSidePercentPerK % toward it on the ball's side, k x
        // farSidePercentPerK % on the far side
        int32_t attackBase = 40;
        int32_t leadLevelWeight = 10;
        int32_t leadUnit = 24;
        int32_t ballSidePercentPerK = 15;
        int32_t farSidePercentPerK = 10;
        // the far side only with one of the team's manual strategies farStrategy[i] for role farStrategyRole[i];
        // then z = +-farSideWidth (his flank)
        uint8_t farStrategy[2] = {3, 2};
        uint8_t farStrategyRole[2] = {8, 9};
        float farSideWidth = 5160.0f;
        float maxDepth = 9241.0f; // |x| at most
    };
    FullBackTuning &fullBackTuning();

    // 0x975950 Pes6AiRole_BackLine: the defenders of the team with the ball (roles 0-7 and any role outside 8..40)
    // [F code]
    struct BackLineTuning
    {
        // with the task byte 0xCB52BB and the ball held in play: holdBehind behind the ball (ramped down to 0 when his
        // z is 2048..4096 farther across than the ball's), never deeper than maxDeep; his keeper on the ball: z
        // keeperSpreadTenths tenths toward ball z +- keeperSpread (only within keeperSpread of it)
        int32_t holdBehind = 3584;
        float maxDeep = 10649.0f;
        int32_t keeperSpread = 5120;
        float keeperSpreadTenths = 6.0f;
        // nobody on the ball and the point ahead of it: loosePercentBase + cover / looseCoverDiv % from his x toward
        // ball x - dir x looseBehind
        float looseBehind = 1024.0f;
        int32_t loosePercentBase = 30;
        int32_t looseCoverDiv = 3;
        // the line limit (dir x x at most): by role (0 and outside the table: limitDefault; 4; 5; 1-3, 6, 7 by the
        // ball zone: past 6016, past 3008, else), minus limitBase + limitTactic x (limitTacticBase - tactics / 2);
        // with the channel +0x201 below 5 the point within stepMax of his x
        float limitDefault = 0.0f;
        float limitRole4 = -1024.0f;
        float limitRole5 = 768.0f;
        float limitZone[3] = {1024.0f, 512.0f, -1024.0f};
        float limitBase = 980.0f;
        int32_t limitTacticBase = 50;
        int32_t limitTactic = 20;
        int32_t stepMax = 4096;
    };
    BackLineTuning &backLineTuning();

    // 0x974B50 Pes6AiRole_DefendLine: the defenders of the team without the ball (formation roles 1-3, 6-7) [F code]
    struct DefendLineTuning
    {
        float zScale[2] = {4.0f, 5.0f};         // first z x [0] / [1] (narrower)
        // phase 0, nobody on the ball: z looseOwnZTenths toward his own z, x (looseFrontBase - cover / looseCoverDiv)
        // tenths toward the opponents' most advanced man
        float looseOwnZTenths = 2.0f;
        int32_t looseFrontBase = 7;
        int32_t looseCoverDiv = 14;
        // phases 0/1: the radii of the two 0x990750 tests (his side, the other side) around (ball x, focus z)
        int32_t ownNearRadius = 1024;
        int32_t otherNearRadius = 2048;
        // z toward the focus: [0] phases 0/1, [1] phases 2/3; x toward his line: [0] phases 0-2 and the deepest man in
        // phase 3, [1] the others in phase 3 and phases 4/5; z toward the centre: [0] phases 2/3, [1] phases 4/5
        float focusZTenths[2] = {1.0f, 2.0f};
        float lineTenths[2] = {3.0f, 5.0f};
        float centreTenths[2] = {1.0f, 4.0f};
        float behindBall = 768.0f;              // phase 4: x = (x + ball x - dir x behindBall) / 2 first
        float maxDepth = 9241.0f;               // phases 2/3: |x| at most
    };
    DefendLineTuning &defendLineTuning();

    // 0x977330 Pes6AiRole_MidfieldScreen: the midfielders of the team without the ball (formation roles 17-24) [F code]
    struct MidfieldScreenTuning
    {
        int32_t classK[3] = {0, 1, 2};          // k by the class of 0x90B8B0(p, 1) (+0x1FD)
        float levelBallZTenths[2] = {2.0f, 1.0f}; // team level 0 / 1: z toward the ball's predicted z first
        int32_t linePercentBase = 30;           // x (base - perLevel x level) % toward his line
        int32_t linePercentPerLevel = 6;
        float phaseBallZPercent[2] = {10.0f, 15.0f}; // phase 1 / phases 2-3: z toward the ball's predicted z
        float narrowZScale[2] = {5.0f, 6.0f};   // phase 3: then z x [0] / [1]
        float centreTenths = 2.0f;              // phases 4/5: z toward the centre
        // at least lineGap + gapPerK x k ahead of his line, heightGap + gapPerK x k ahead of the line height
        float lineGap = 2048.0f;
        float heightGap = 1024.0f;
        int32_t gapPerK = 768;
        float dropLineTenths = 3.0f;            // with 0xCB52A2: x toward his line, z toward the ball
        float dropBallZTenths = 1.0f;
    };
    MidfieldScreenTuning &midfieldScreenTuning();

    // 0x976280 Pes6AiRole_ForwardOutlet: the forwards of the team without the ball (role 0 and roles 29-40) [F code]
    struct ForwardOutletTuning
    {
        int32_t linePercentBase = 12;           // x (base - perLevel x level) % toward his line
        int32_t linePercentPerLevel = 3;
        float ballZPercent[2] = {10.0f, 5.0f};  // z toward the ball's predicted z: no arrow / an arrow
        float noArrowLineTenths = 1.0f;         // no arrow: then x toward his line
        float onsideGap = 1024.0f;              // at least this behind the opponents' line
    };
    ForwardOutletTuning &forwardOutletTuning();

    // 0x974510 Pes6AiRole_FullBackCover: the full-backs and wing-backs of the team without the ball (formation roles
    // 8-9, 15-16) [F code]
    struct FullBackCoverTuning
    {
        // phase 0: as DefendLineTuning
        float looseOwnZTenths = 2.0f;
        int32_t looseFrontBase = 7;
        int32_t looseCoverDiv = 14;
        int32_t ownNearRadius = 1024;
        int32_t otherNearRadius = 2048;
        // z toward the centre: [0] phases 1/2, [1] phase 3, [2] phases 4/5; toward the focus z: [0] phase 1, [1]
        // phases 2/3; x toward his line: [0] phase 1, [1] phases 2/3, [2] phases 4/5, to the point dir x lineAhead[0]
        // ahead of it (lineAhead[1] for the side's deepest man in phase 3; phase 5 adds lineAhead[1] to him)
        float centreTenths[3] = {1.0f, 2.0f, 4.0f};
        float focusZTenths[2] = {1.0f, 2.0f};
        float lineTenths[3] = {4.0f, 3.0f, 5.0f};
        float lineAhead[2] = {512.0f, 1024.0f};
        float maxDepth = 9241.0f;               // phase 3: |x| at most
        // the wing-backs: dir x x below -wingBackDeep pulls x wingBackTenths toward -wingBackDeep
        uint8_t wingBackRoles[2] = {15, 16};
        float wingBackDeep = 9241.0f;
        float wingBackTenths = 5.0f;
    };
    FullBackCoverTuning &fullBackCoverTuning();

    // 0x9842D0 Pes6AiRole_RunToPoint: the run to the point (the aim +0x6C/+0x70) [F code]
    struct RunToTuning
    {
        uint8_t cpuControl = 7;                 // only players with +0x16 = this
        float maxZ = 8217.0f;                   // |aim z| at most (the touch lines)
        float maxXDead = 13337.0f;              // |aim x| at most out of play,
        float maxXZone = 12441.0f;              //   in play with the ball in his attacking zone,
        float maxXOpen = 12953.0f;              //   in play otherwise
        // standing near the aim (0x9B33A0 below stillDistance): a new jitter rand(jitterSteps) x jitterStep - base
        int32_t stillDistance = 0x10000;
        int32_t jitterSteps = 5;
        int32_t jitterStep = 256;
        int32_t jitterBase = 512;
        uint32_t sprintBit = 0x800;             // +0xB0 bit set when 0x907D30 says so
    };
    RunToTuning &runToTuning();

    // 0x922120 Pes6AiRole_ManualStrategies: the team's 4 manual strategy slots (0xCB52BF + 4 x team) [F code; the
    // strategy names are inferred from what they do]
    struct StrategyTuning
    {
        // 1: z toward the centre by centrePercent[0] with the play in his half, else [1] / [2] / [3] for |ball x|
        // below centreNear / centreMid / beyond
        int32_t centrePercent[4] = {2, 5, 10, 18};
        float centreNear = 4488.33349609375f;
        float centreMid = 6732.5f;
        // 2 / 3 / 4: flankTenths toward +-touchLine; 4 only for a point beyond +-farWide on the far side of the ball
        float touchLine = 8729.0f;
        float flankTenths = 2.0f;
        float farWide = 4364.5f;
        uint8_t mirrorRole = 22;                // 5: roles from this one mirror z
        // 7 / 8: k = keenK[tactics byte 0 / 1 / other]; 7: x (k - pressBackLess) % toward the ball and pressBack back
        // for roles below 10, else x k % and z (k - pressFrontLess) %; 8: x (k + base) % (roles 24-28) or (2k + base) %
        // (29-40) toward the opponents' line minus counterShort; the energy drop 0xA99360(p, energyPerThird x (-k / 3))
        // on his turn when running (speed >= runSpeed - runSpeedFatigue x fatigue)
        int32_t keenK[3] = {20, 15, 10};
        int32_t pressBackLess = 10;
        int32_t pressFrontLess = 5;
        float pressBack = 768.0f;
        float counterShort = 512.0f;
        int32_t counterPercentBase = 10;
        int32_t energyPerThird = 100;
        int32_t runSpeed = 6400;
        int32_t runSpeedFatigue = 12;
    };
    StrategyTuning &strategyTuning();
}
