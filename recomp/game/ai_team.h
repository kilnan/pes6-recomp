// The original AI's team tick 0x989920, rewritten readable (docs/GAME_AI.md §11): the tuning points and the hook a
// mod uses to change one piece while the rest of the game's AI keeps running. Group aiteam (part of the "Classic AI,
// deciphered" variant: PES6_REWRITE=aiclassic, or aiteam alone).
//
// They act only where the rewrite runs. With the defaults below and no hook the rewrite is the original (unit-level
// differential tests on real captured states, docs/REWRITE.md §29).
#pragma once
#include <cstdint>

namespace pes6::ai
{
    // The stamina step at the top of the team tick (every player, every tick, in live play). Speeds in 1/256 unit per
    // tick (MatchPlayer::speed); "fuel" = squad int +0xE0, 0..1000 x ticks per second (0x591BE4); "ability" = squad
    // byte +0x6D (& 0x7F) rescaled above abilityBase (0..100). [F code]
    struct StaminaTuning
    {
        // sprinting: speed >= sprintBase - sprintPerB5C * record byte +0x5C
        int32_t sprintBase = 7342, sprintPerB5C = 16;
        // running: speed >= (sprint threshold + runBase - runPerB5C * byte +0x5C) / 2
        int32_t runBase = 6400, runPerB5C = 12;
        // jogging bands of the recovery: > jogFast, > jogSlow, else walking
        int32_t jogFast = 5120, jogSlow = 2560;
        int32_t abilityBase = 50;
        // the fuel change per tick: sprint (ability - 100) / sprintDiv - sprintCost, run (ability - 100) / runDiv -
        // runCost; recovery ability / div + bonus for the jog-fast, jog-slow, walk bands
        int32_t sprintDiv = 6, sprintCost = 39, runDiv = 14, runCost = 13;
        int32_t recoverDiv[3] = {25, 20, 10}, recoverBonus[3] = {1, 5, 10};
        // with the fuel below lowFuelPct % while draining: the long-term energy (0xA99360) loses
        // 100 * ((pct - 100) / lowFuelDiv); below veryLowPct % and sprinting another 100 * ((pct - 50) / veryLowDiv)
        int32_t lowFuelPct = 91, lowFuelDiv = 11, veryLowPct = 41, veryLowDiv = 10;
    };
    StaminaTuning &staminaTuning();

    // The team tick's time-sliced jobs (0x989920): the team's AI is spread over a cycle of `period` ticks
    // (0x5926F0 for the first list, 0x5926E6 for the second); each job runs on the tick whose counter % period is its
    // phase byte. Names: docs/GAME_AI.md §11.
    enum class TeamJob : uint8_t
    {
        // first list (period 0x5926F0; only ThreatRating + WhoMarksMe outside open play)
        ThreatRating,       // 0x911160: +0x1D4 on the attackers (3 dangerous, 2 less, 1 widest, 0 none)
        GiveAndGoChaser,    // 0x91F050: a defender sent after an unmarked runner (order type 14; holder byte 0xCB52AD)
        CoverWingers,       // 0x90CFA0: a defender on each attacking winger (+0x1D5 target, +0x1D6 = 4/1)
        WhoMarksMe,         // 0x910F70: +0x1D9 = the decision-39 man-marker of each player (runs twice per cycle)
        DesignatedMarkers,  // 0x90F4A0: the tactics' man-markers (+0x1D7 target, +0x1D8 mode)
        MarkingAssignment,  // 0x90D6F0: man/zonal marking of the dangerous attackers (+0x1D5, 0xCB5348[])
        EmptyJob,           // 0x9193C0: empty in this build
        LastManCover,       // 0x920030: decision 52 (the deepest defender), byte 0xCB52AF
        // second list (period 0x5926E6)
        OverlapRunner,      // 0x918780: decision 28, byte 0xCB52AB
        CoverNeed,          // 0x904E20: 0xCB530B[team], the defensive cover value
        MidfieldRunPress,   // 0x91F2D0: decisions 20 (late run, 0xCB52A4) and 53 (high press, 0xCB52A5)
        ForwardRunner,      // 0x91C9C0: decision 15 per side (0xCB5309+side)
        PossessionClock,    // 0x905AE0: 0xCB5300 possession age, breakaway flags
        CarrierSpace,       // 0x905600: 0xCB5397 "the carrier has space"
        StrategyRunners,    // 0x91B030: decisions 9, 10, 11 (0xCB5301..03) from the manual strategies
        BehindRunner,       // 0x918680: decision 23 (forward's run in behind), 0xCB52AC
        SupportCalls,       // 0x918880: support events (type 6) and decision 22 (0xCB52AA)
        EdgeOfBoxRunner,    // 0x91C6F0: decision 31, 0xCB52B5
        MainPresser,        // 0x918D80: decision 51, 0xCB52AE
        SupportRunners,     // 0x918350: support-run events (type 4)
        OccupancyGrid,      // 0x913F80: the 27 x 17 grid of both teams (0xCB5462, +0x204/+0x205)
        OneTwoRunner,       // 0x91DC30: decision 13, 0xCB52B4
        DirectionalRunners, // 0x920880: decision 17 (4 quadrants at 0xCB52D4)
        GoalLaneBlockers,   // 0x920ED0: the two players between the ball and the goal (0x591E53/54)
        LateRunner,         // 0x921370: decision 19, 0xCB52BD
        FatigueParams,      // 0x287650: record +0x58/+0x5C/+0x5E from the energy
        FlankRunners,       // 0x9189D0: decision 29 per flank (0xCB5304/05)
        TempoTimers,        // 0x91FDF0: 0xCB52BB/BC timers, 0xCB52C9 meter
        DeepRestartPressure,// 0x921030: decision 45 (0xCB52BE) and the pressure counter 0xCB52BB
        PeriodicFlags,      // 0x915120: 0xCB5353/55 + team
        Count
    };
    // The replacement point of a job: called on the tick a job is due, before it runs. Return true to skip the
    // original job (the hook did the work), false to let it run. team = the team the tick is for (0/1).
    using TeamJobHook = bool (*)(TeamJob job, int team, void *user);
    void setTeamJobHook(TeamJobHook hook, void *user);
}
