// The original AI's off-ball positioning, rewritten readable (docs/GAME_AI.md §7): the tuning points and the
// replacement hook a mod uses to change one piece while the rest of the game's AI keeps running.
//
// They act only where the rewrite runs (PES6_REWRITE=aipos or all). With the defaults below and no hook the rewrite
// is bit for bit the original (checked with PES6_REWRITE_VERIFY on a full CPU-vs-CPU match, GAME_AI.md §7.5).
// Units: pitch units (~255 per metre); "forward" = the player's attacking direction (MatchPlayer::goalDirection).
#pragma once
#include "game_types.h"

#include <cstdint>

namespace pes6::ai
{
    // 0x912D50 Pes6Ai_OffBallPoint: the constants of the original, by what they do in game terms.
    struct OffBallTuning
    {
        // 1. the formation point (0x9E20D0) is pushed this far forward before anything else [F code: 2304]
        float pushForward = 2304.0f;
        // 2. then pulled towards the side's reference x (0x591E80[side]) by level * pullPerLevel percent, level =
        //    the team's 0x591EEE byte (0..4) [F code: 8]
        int32_t pullPerLevel = 8;
        // 3. the depth kept behind the opponents' last line (the offside line), by team phase (MatchPlayer::teamPhase
        //    0..5): base - weight * attr, attr = the squad byte +0x6A rescaled above 20 (0..100) [F code]
        float lineMarginBase[6] = {1024.0f, 512.0f, 384.0f, 384.0f, 256.0f, 256.0f};
        int32_t lineMarginWeight[6] = {3, 3, 3, 3, 2, 2};
        // 4. near the team's focus point (the ball as the team sees it, 0xCB5328): within nearFocus of it the margin
        //    is replaced by -nearAttrWeight * attr (squad byte +0x81 rescaled above 40), or nearFlagMargin when the squad
        //    flag (+0x7B bit 7) is set; a further extraBack back within veryNearFocus (or when +0x1D9 is set);
        //    inBoxMargin when the player is in the opponents' penalty area (0x98F290) [F code]
        float nearFocus = 4096.0f, veryNearFocus = 2048.0f;
        float nearFlagMargin = -1024.0f, nearAttrWeight = 5.0f, extraBack = 1024.0f, inBoxMargin = 256.0f;
        // 5. never deeper than this towards the opponents' goal (46 m from the centre) [F code: 11769]
        float maxDepth = 11769.0f;
        // 6. a player already past the line: point 16 behind it, or a 272 step back when that is under 256 away
        //    from him; then the line is projected by the last defender's x speed times the positioning stride and the
        //    point's z halved towards his own [F code]
        float pastLineSlack = 1024.0f, pastLineBack = 16.0f, stepBackNear = 256.0f, stepBack = 272.0f;
    };
    OffBallTuning &offBallTuning();

    // 0x9E20D0 Pes6Ai_FormationPoint: the team's focus point and the formation shape that slides with it.
    struct FormationTuning
    {
        // the slot's forward depth = its grid cell + depthSlideCells (one cell = 1/15 of a 3847-unit band) [F code: 40]
        int32_t depthSlideCells = 40;
        // the slot's lateral range: width -/+ lateralShift [F code: 2048]
        int32_t lateralShift = 2048;
        // the focus point's normalisers: x slides fully between back and forward depth over -focusNormX..focusNormX,
        // z over the width range over -focusNormZ..focusNormZ [F code]
        float focusNormX = 13465.0f, focusNormZ = 10777.0f;
        // the focus for the restarts: kick-off (x * goal direction, z = 0), corners (towards the ball's corner)
        float kickoffFocusX = -6732.5f, cornerFocusX = 12057.0f, cornerFocusZ = 2344.0f;
        // in play: a pass under way, a defending team's focus this far back from its target; a carrier's focus ahead of
        // him by speed / 4 + carrierLeadBase along his heading [F code]
        float defendingFocusBack = 1536.0f;
        int32_t carrierLeadBase = 1024;
        // a focus that moved less than focusStick since the side's last call stays put [F code: 1536]
        float focusStick = 1536.0f;
        // the focus and the point are kept on the pitch [F code]
        float focusMaxX = 13465.0f, focusMaxZ = 8729.0f, maxX = 13337.0f, maxZ = 8601.0f;
    };
    FormationTuning &formationTuning();

    // 0x912530 Pes6Ai_DefensivePoint: the team without the ball.
    struct DefensiveTuning
    {
        // x pulled back towards the own line start (0x591E90[side]) by pullBase - pullPerLevel * level percent (level =
        // the team's 0x591EEE byte; halved for a CPU-kept player while 0x591BBC < 3) [F code: 20, 5]
        float pullBase = 20.0f, pullPerLevel = 5.0f;
        // the squeeze factor by role group: roles 8-9, 10-16, 17-28, 29-40, the rest [F code]: how far the line drops
        // towards the own goal in percent when the play is in the own half
        float roleSqueeze[5] = {36.0f, 26.0f, 22.0f, 18.0f, 38.0f};
        // the play in the own half: the focus's z drawn to the middle by (|ball x| - deepZone[2]) / deepDiv percent,
        // deepDiv by zone (|ball x| > deepZone[0], > deepZone[1], > deepZone[2]) [F code]
        float deepZone[3] = {9241.0f, 8976.6669921875f, 6732.5f};
        float deepDiv[3] = {64.0f, 128.0f, 256.0f};
        // the line drops towards -goalLineX * dir [F code: 13465]
        float goalLineX = 13465.0f;
        // never beyond this either way [F code: 11545]
        float maxX = 11545.0f;
    };
    DefensiveTuning &defensiveTuning();

    // What the positioning worked out, in game terms, handed to the hook (and to the log of PES6_AI_TUNE=log=N).
    struct OffBallPoint
    {
        uint8_t player;      // the player's id
        uint8_t phase;       // MatchPlayer::teamPhase
        bool nearFocus;      // within OffBallTuning::nearFocus of the team's focus point
        bool beyondLine;     // stands past the opponents' line (MatchPlayer::beyondLine set)
        bool defending;      // computed by 0x912530 (the team without the ball): only player, x, z are filled
        float formationX;    // the point after the formation, the pull and the role adjuster (before the line)
        float line;          // the opponents' last line (x), from 0x591E90 and their 10 outfield players
        float margin;        // the depth kept behind it
        float x, z;          // the result (0xCB531C / 0xCB5320): the hook may change them
    };
    // The replacement point: called after the original has computed the point (0x912D50, or 0x912530 with
    // defending = true) and before it is used (the caller
    // copies it to MatchPlayer::homeX/homeZ, 0x9842D0 runs to it). nullptr = the original's point.
    using OffBallHook = void (*)(const game::MatchPlayer &player, OffBallPoint &point, void *user);
    void setOffBallHook(OffBallHook hook, void *user);
}
