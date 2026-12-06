// The original AI's team tick, rewritten readable (docs/GAME_AI.md §11, docs/REWRITE.md §29), group aiteam:
//   0x989920  Pes6Ai_TeamTick (game.ovl): once per tick, for one team (the two alternate by the tick counter's parity).
//
// What it does, in order (football terms in docs/GAME_AI.md §11):
//   1. stamina: in live play every player's sprint fuel (squad +0xE0) goes down when he sprints or runs and up when he
//      jogs or walks, by his stamina ability; with the fuel low the long-term energy drains too (0xA99360);
//   2. the order tables tick (0xC047D0, 0xC22E20);
//   3. the team's ball target 0x59227C/80: a pass's target, the ball's first reachable point (0x284380, re-predicted every
//      4th tick while the ball flies loose) or its predicted spot;
//   4. the team of this tick: the first and second man to the ball (0x988E10), the two support men (0x983660);
//      the lines (0x907960, 0x907230, 0x906220) and the team phase +0x20D (0x98ED90) when the team has the ball;
//      the "without the ball" clock 0x591F00[side]; four countdowns;
//   5. the time-sliced jobs: two lists of team tasks (who marks whom, who presses, who makes which run), each job on
//      one tick of a cycle (TeamJob in ai_team.h); in between the ball carrier's marker (0x9155D0);
//   6. a float clock 0x5926D8 (to 500), the substitutions (0xC301C0, 0x9A1580, 0x9A0700), the human team's manual
//      strategies (0x984E90, 0x984AD0) and attack/defence level buttons (0x985350), unless mode 5 forbids them.
//
// How it is written: the logic reads as the game does it; every call goes through the function table, every backward
// branch of the original is a real checkpoint (with the registers live at its target set as the original has them),
// the callee-saved registers and the frame are the original's at every call. The scratch registers the original
// leaves (its own writes after its last call) are reproduced at the end: lines marked "footprint", no game logic.
#include "ai_team.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstdio>
#include <cstring>

namespace pes6::ai
{
    namespace
    {
        StaminaTuning g_stamina;
        TeamJobHook g_jobHook = nullptr;
        void *g_jobHookUser = nullptr;
    }
    StaminaTuning &staminaTuning() { return g_stamina; }
    void setTeamJobHook(TeamJobHook hook, void *user)
    {
        g_jobHook = hook;
        g_jobHookUser = user;
    }
}

namespace pes6::rewrite
{
    namespace
    {
        using ai::TeamJob;

        // ---- the data the team tick reads and writes
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordSize = 0x240u; // MatchPlayer[23] by id
        constexpr uint32_t kFirstOutfieldOdd = 0x0058EA30u;  // id 2: team of the odd ticks' first outfield player
        constexpr uint32_t kFirstOutfieldEven = 0x005902F0u; // id 13
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kSquadStaminaAbility = 0x6Du; // & 0x7F
        constexpr uint32_t kSquadSprintFuel = 0xE0u;     // s32: 0..1000 x ticks per second
        constexpr uint32_t kSquadEnergyTick = 0xDCu;     // s32: this tick's energy change (0xA99360 adds to it)
        constexpr uint32_t kRecordB5C = 0x5Cu;           // u8: lowers the sprint threshold (0x287650: from the energy)
        constexpr uint32_t kTicksPerSecond = 0x00591BE4u; // u8
        constexpr uint32_t kGameMode = 0x00591C09u;       // u8: 5 = a mode without the human strategies
        constexpr uint32_t kTickCounter = 0x00591DC4u;    // u32
        constexpr uint32_t kBallOwner = 0x00591E4Cu;      // u8: the id on the ball, 0 = none
        constexpr uint32_t kSidePairs = 0x00591E4Fu;      // u8[2][2]: per side the first and second man to the ball
        constexpr uint32_t kWithoutBall = 0x00591E67u;    // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kWithoutBallTicks = 0x00591F00u; // u16[2] by side: ticks without the ball (to 255)
        constexpr uint32_t kDeadBall = 0x00591F14u;       // u8: != 0 the ball is out of play (restart)
        constexpr uint32_t kPassTargetX = 0x00591F1Cu, kPassTargetZ = 0x00591F20u; // s32
        constexpr uint32_t kLandingX = 0x00591F30u;       // s32: 32767 = no landing spot
        constexpr uint32_t kBallTargetX = 0x0059227Cu, kBallTargetZ = 0x00592280u; // float: the team's ball target
        constexpr uint32_t kFloatClock = 0x005926D8u;     // float: +1 per tick up to 500
        constexpr uint32_t kPhase = 0x005926DCu;          // u8[18]: the jobs' phases (0x5926DC + k)
        constexpr uint32_t kPeriod2 = 0x005926E6u;        // u8: the second list's cycle (also the phase of a job)
        constexpr uint32_t kPredictStep = 0x005926E0u;    // u8: the predicted path's step used as the ball target
        constexpr uint32_t kPeriod1 = 0x005926F0u;        // u8: the first list's cycle
        constexpr uint32_t kBallPtr = 0x003E7574u;        // *(gp - 32252): the ball object
        constexpr uint32_t kBallAction = 0x84u, kBallPassState = 0x6Eu; // u16: 1 = a pass under way, >= 2 its stage
        constexpr uint32_t kBallReachX = 0x1454u, kBallReachZ = 0x145Cu; // float: 0x284380's first reachable point
        constexpr uint32_t kBallPathX = 0x47Cu, kBallPathZ = 0xB7Cu;     // float[224]: the predicted path
        constexpr uint32_t kReachCounter = 0x00CB56A8u;   // u8: ticks since the reachable point was predicted
        constexpr uint32_t kCountdowns[4] = {0x00CB53BDu, 0x00CB53BEu, 0x00CB56B8u, 0x00CB56B9u}; // u8
        constexpr uint32_t kFacingAway = 0x00CB5372u;     // u8[2] by side: the side's first man faces away (> 101 deg)

        // the functions it calls (all through the function table)
        constexpr uint32_t fnFlowState = 0x9E1C90u;    // (1): the match flow's level-1 state, 1 = live play
        constexpr uint32_t fnRescale = 0x288670u;      // (v, base): (v - base) * 100 / (100 - base), 0 at or below
        constexpr uint32_t fnAddEnergy = 0xA99360u;    // (player, amount): the long-term energy (squad +0xD8)
        constexpr uint32_t fnTickOrdersA = 0xC047D0u;  // 10 timed slots at 0xCB56DC
        constexpr uint32_t fnTickOrders = 0xC22E20u;   // the 22 order/marker slots at 0xCB595C
        constexpr uint32_t fnPredictReach = 0x284380u; // (-512, 0): the ball's first reachable point
        constexpr uint32_t fnBallPair = 0x988E10u;     // (first id): first and second man to the ball
        constexpr uint32_t fnSupportPair = 0x983660u;  // (first id): the two support men 0x591F16/17
        constexpr uint32_t fnPossessionChange = 0x907960u; // attack presence, possession-change reset
        constexpr uint32_t fnTeamLines = 0x907230u;    // both teams' lines 0x591E80.. (offside line 0x591E90)
        constexpr uint32_t fnDefLineTarget = 0x906220u; // the defending line height 0xCB530E[side]
        constexpr uint32_t fnTeamPhase = 0x98ED90u;    // +0x20D of every player
        constexpr uint32_t fnTeamRecord = 0x98EC40u;   // (0): a getter, its result unused
        constexpr uint32_t fnCarrierMarker = 0x9155D0u; // a marker on the ball carrier
        constexpr uint32_t fnFacingDistance = 0x9B3070u; // (a, b): the u16 angle between two headings
        constexpr uint32_t fnSubstitutions = 0xC301C0u; // != 0: a substitution happens
        constexpr uint32_t fnSubQueue = 0x9A1580u, fnSubAnnounce = 0x9A0700u;
        constexpr uint32_t fnMode5State = 0xB29E50u, fnMode5FlagA = 0xB29350u, fnMode5FlagB = 0xB29310u;
        constexpr uint32_t fnManualStrategies = 0x984E90u, fnExpireStrategy = 0x984AD0u, fnLevelButtons = 0x985350u;

        // ---- the jobs: (job, function, call site); the group's `b` back to the next test (branch pc, target)
        struct JobCall
        {
            TeamJob job;
            uint32_t fn, site;
        };
        struct JobGroup
        {
            uint8_t phase;        // 0x5926DC + phase
            JobCall calls[4];
            uint8_t count;
            uint32_t backPc, next; // the `b` after the group's calls and its target (the next test)
        };
        const JobGroup kList1[] = {
            {0x00, {{TeamJob::ThreatRating, 0x911160u, 0x98A580u}}, 1, 0x98A588u, 0x989E6Cu},
            {0x02, {{TeamJob::GiveAndGoChaser, 0x91F050u, 0x98A590u}}, 1, 0x98A598u, 0x989E94u},
            {0x04, {{TeamJob::CoverWingers, 0x90CFA0u, 0x98A5A0u}}, 1, 0x98A5A8u, 0x989EBCu},
            {0x06, {{TeamJob::WhoMarksMe, 0x910F70u, 0x98A5B0u}}, 1, 0x98A5B8u, 0x989EE4u},
            {0x08, {{TeamJob::DesignatedMarkers, 0x90F4A0u, 0x98A5C0u}}, 1, 0x98A5C8u, 0x989F0Cu},
            {0x0A, {{TeamJob::MarkingAssignment, 0x90D6F0u, 0x98A5D0u}}, 1, 0x98A5D8u, 0x989F34u},
            {0x0C, {{TeamJob::EmptyJob, 0x9193C0u, 0x98A5E0u}}, 1, 0x98A5E8u, 0x989F5Cu},
            {0x10, {{TeamJob::WhoMarksMe, 0x910F70u, 0x98A5F0u}}, 1, 0x98A5F8u, 0x989F84u},
            {0x12, {{TeamJob::LastManCover, 0x920030u, 0x98A600u}}, 1, 0x98A608u, 0x989FACu},
        };
        const JobGroup kList2[] = {
            {0x00, {{TeamJob::OverlapRunner, 0x918780u, 0x98A610u}}, 1, 0x98A618u, 0x989FECu},
            {0x01,
             {{TeamJob::CoverNeed, 0x904E20u, 0x98A620u},
              {TeamJob::MidfieldRunPress, 0x91F2D0u, 0x98A628u},
              {TeamJob::ForwardRunner, 0x91C9C0u, 0x98A630u}},
             3, 0x98A638u, 0x98A014u},
            {0x02, {{TeamJob::PossessionClock, 0x905AE0u, 0x98A640u}}, 1, 0x98A648u, 0x98A03Cu},
            {0x03, {{TeamJob::CarrierSpace, 0x905600u, 0x98A650u}, {TeamJob::StrategyRunners, 0x91B030u, 0x98A658u}}, 2,
             0x98A6E0u, 0x98A064u}, // (then the facing check of the two sides' first men)
            {0x04, {{TeamJob::BehindRunner, 0x918680u, 0x98A700u}}, 1, 0x98A708u, 0x98A08Cu},
            {0x05, {{TeamJob::SupportCalls, 0x918880u, 0x98A710u}}, 1, 0x98A718u, 0x98A0B4u},
            {0x06,
             {{TeamJob::EdgeOfBoxRunner, 0x91C6F0u, 0x98A720u},
              {TeamJob::MainPresser, 0x918D80u, 0x98A728u},
              {TeamJob::SupportRunners, 0x918350u, 0x98A730u},
              {TeamJob::OccupancyGrid, 0x913F80u, 0x98A738u}},
             4, 0x98A740u, 0x98A0DCu},
            {0x07,
             {{TeamJob::OneTwoRunner, 0x91DC30u, 0x98A748u},
              {TeamJob::DirectionalRunners, 0x920880u, 0x98A750u},
              {TeamJob::GoalLaneBlockers, 0x920ED0u, 0x98A758u}},
             3, 0x98A760u, 0x98A104u},
            {0x08, {{TeamJob::LateRunner, 0x921370u, 0x98A768u}, {TeamJob::FatigueParams, 0x287650u, 0x98A770u}}, 2,
             0x98A778u, 0x98A12Cu},
            {0x09,
             {{TeamJob::FlankRunners, 0x9189D0u, 0x98A780u},
              {TeamJob::TempoTimers, 0x91FDF0u, 0x98A788u},
              {TeamJob::DeepRestartPressure, 0x921030u, 0x98A790u},
              {TeamJob::PeriodicFlags, 0x915120u, 0x98A798u}},
             4, 0x98A7A0u, 0x98A154u},
        };

        // ---- the machine: registers as the generated code writes them
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20, spr = 29,
            ra = 31
        };
        struct Cpu
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        // divu / div as the generated code does them (HI, LO; a zero divisor leaves the dividend in HI)
        void divu(R5900Context *c, uint32_t a, uint32_t b)
        {
            if (b) { c->lo = uint64_t(int64_t(int32_t(a / b))); c->hi = uint64_t(int64_t(int32_t(a % b))); }
            else { c->lo = ~0ull; c->hi = uint64_t(int64_t(int32_t(a))); }
        }
        void divs(R5900Context *c, int32_t a, int32_t b)
        {
            if (b == 0) { c->lo = a < 0 ? 1ull : ~0ull; c->hi = uint64_t(int64_t(a)); }
            else if (b == -1 && a == INT32_MIN) { c->lo = uint64_t(int64_t(INT32_MIN)); c->hi = 0; }
            else { c->lo = uint64_t(int64_t(a / b)); c->hi = uint64_t(int64_t(a % b)); }
        }
        // mult (32 x 32 -> HI/LO, each sign-extended)
        void mult(R5900Context *c, int32_t a, int32_t b)
        {
            const int64_t r = int64_t(a) * int64_t(b);
            c->lo = uint64_t(int64_t(int32_t(r)));
            c->hi = uint64_t(int64_t(int32_t(r >> 32)));
        }

#define PES6_CALL(target, site)                                                                                        \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
#define PES6_BACK(branchPc, head)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return Result::Resumed;                                                                                    \
    } while (0)

        // the paths, counted for the unit tests' coverage line
        enum Path : int
        {
            P_Sprint, P_Run, P_JogFast, P_Jog, P_Walk, P_FuelCapped, P_FuelZero, P_DrainLow, P_DrainVeryLow, P_DrainOk,
            P_BallPass, P_BallLoosePredict, P_BallLooseWait, P_BallSpot, P_OddTeam, P_EvenTeam, P_LineJobs, P_NoBallClock,
            P_NoBallClockFull, P_NoOwner, P_NotLive, P_DeadBall, P_ReducedJobs, P_List1 = 23, P_List2 = P_List1 + 9,
            P_FacingAway = P_List2 + 10, P_ClockBelow500, P_Substitution, P_Mode5, P_Mode5Forbid, P_Mode5Other, P_Mode5FlagA,
            P_Mode5FlagB, P_Strategies, P_LevelButtons, P_PathCount
        };
        const char *const kPathNames[P_PathCount] = {
            "sprint", "run", "jogFast", "jog", "walk", "fuelCapped", "fuelZero", "drainLow", "drainVeryLow", "drainOk",
            "ballPass", "ballLoosePredict", "ballLooseWait", "ballSpot", "oddTeam", "evenTeam", "lineJobs", "noBallClock",
            "noBallClockFull", "noOwner", "notLive", "deadBall", "reducedJobs",
            "list1.DC", "list1.DE", "list1.E0", "list1.E2", "list1.E4", "list1.E6", "list1.E8", "list1.EC", "list1.EE",
            "list2.DC", "list2.DD", "list2.DE", "list2.DF", "list2.E0", "list2.E1", "list2.E2", "list2.E3", "list2.E4",
            "list2.E5", "facingAway", "clockBelow500", "substitution", "mode5", "mode5Forbid", "mode5Other",
            "mode5FlagA", "mode5FlagB", "strategies", "levelButtons"};
        uint64_t g_hits[P_PathCount];
        const Coverage g_coverage{"0x989920 Pes6Ai_TeamTick", kPathNames, g_hits, P_PathCount};
        inline void hit(int path) { ++g_hits[path]; }

        bool hookSkips(TeamJob job, int team)
        {
            return ai::g_jobHook && ai::g_jobHook(job, team, ai::g_jobHookUser);
        }

        // =============================================================================================================
        // 0x989920 Pes6Ai_TeamTick (no arguments)
        Result teamTick(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::StaminaTuning &T = ai::staminaTuning();
            const uint32_t sp = g.sp() - 96u;
            if (!Guest::isPlainRam(sp, 96u))
                return Result::Declined;
            auto squadOf = [&](uint32_t rec) {
                return kSquads + g.read<uint8_t>(rec + 0x12u) * kSquadTeamStride + g.read<uint8_t>(rec + 0x11u) * kSquadPlayerStride;
            };

            // footprint: the prologue (frame of 96: ra, s0-s4 as quadwords)
            R.s32(spr, sp);
            R.s32(a0, 1u);
            g.write64(sp + 80, g.reg64(ra));
            g.write128(sp + 64, g.reg128(s4));
            g.write128(sp + 48, g.reg128(s3));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            PES6_CALL(fnFlowState, 0x98993Cu);

            // ---- 1. stamina, in live play: every record from id 1 to id 22
            if ((R(v0) & 0xFFu) == 1u)
            {
                R.s32(s2, kRecords + kRecordSize);
                R.u64(s1, 0);
                for (;;)
                {
                    const uint32_t rec = R.u32(s2);
                    const uint32_t team = g.read<uint8_t>(rec + 0x12u), slot = g.read<uint8_t>(rec + 0x11u);
                    const uint32_t squad = kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
                    int32_t speed = g.read<int32_t>(rec + 0x1Cu);
                    const uint32_t b5c = g.read<uint8_t>(rec + kRecordB5C);
                    const int32_t sprint = T.sprintBase - int32_t(b5c) * T.sprintPerB5C;
                    // the ability, rescaled above 50 (the call's a2 = team * 105, unused)
                    auto ability = [&](uint32_t site) -> bool {
                        R.s32(a0, g.read<uint8_t>(squad + kSquadStaminaAbility) & 0x7Fu);
                        R.s32(a1, uint32_t(T.abilityBase));
                        R.s32(a2, team * 105u);
                        c->branch_pc = site;
                        c->in_delay_slot = false;
                        return g.call(fnRescale, site);
                    };
                    int32_t delta;
                    uint32_t back = 0; // the backward `b` to the fuel update, if the band's code is out of line
                    R.s32(at, speed < sprint ? 1u : 0u); // footprint (at: slt at the band tests)
                    if (speed >= sprint) // sprinting
                    {
                        hit(P_Sprint);
                        if (!ability(0x98A1F8u))
                            return Result::Resumed;
                        const int32_t r = int32_t(R.u32(v0));
                        delta = (r - 100) / T.sprintDiv - T.sprintCost;
                        back = 0x98A220u;
                    }
                    else
                    {
                        const int32_t x = sprint + (T.runBase - int32_t(b5c) * T.runPerB5C);
                        const int32_t run = x / 2;
                        R.s32(at, speed < run ? 1u : 0u); // footprint
                        if (speed >= run) // running
                        {
                            hit(P_Run);
                            if (!ability(0x98A270u))
                                return Result::Resumed;
                            const int32_t r = int32_t(R.u32(v0));
                            delta = (r - 100) / T.runDiv - T.runCost;
                            back = 0x98A2A0u;
                        }
                        else // recovering: jogging fast, jogging, walking
                        {
                            const int band = speed > T.jogFast ? 0 : speed > T.jogSlow ? 1 : 2;
                            R.s32(at, speed < T.jogFast + 1 ? 1u : 0u); // footprint
                            if (band > 0)
                                R.s32(at, speed < T.jogSlow + 1 ? 1u : 0u);
                            hit(P_JogFast + band);
                            static constexpr uint32_t kSites[3] = {0x98A2F0u, 0x989A14u, 0x989A90u};
                            if (!ability(kSites[band]))
                                return Result::Resumed;
                            const int32_t r = int32_t(R.u32(v0));
                            delta = r / T.recoverDiv[band] + T.recoverBonus[band];
                            back = band == 0 ? 0x98A318u : 0;
                        }
                    }
                    R.s32(v1, uint32_t(delta)); // (live at the fuel update)
                    if (back)
                        PES6_BACK(back, 0x989AC0u);
                    // the fuel: += delta, kept within 0 .. 1000 x ticks per second
                    const int32_t limit = int32_t(g.read<uint8_t>(kTicksPerSecond)) * 1000;
                    int32_t fuel = g.read<int32_t>(squad + kSquadSprintFuel) + delta;
                    g.write<int32_t>(squad + kSquadSprintFuel, fuel);
                    R.s32(at, limit < fuel ? 1u : 0u); // footprint
                    R.s32(a3, squad);
                    if (limit < fuel)
                    {
                        hit(P_FuelCapped);
                        g.write<int32_t>(squad + kSquadSprintFuel, limit);
                        PES6_BACK(0x98A320u, 0x989B38u);
                    }
                    fuel = g.read<int32_t>(squad + kSquadSprintFuel);
                    R.s32(a3, team * 105u); // footprint
                    if (fuel < 0)
                    {
                        hit(P_FuelZero);
                        g.write<int32_t>(squad + kSquadSprintFuel, 0);
                        PES6_BACK(0x98A328u, 0x989B88u);
                    }
                    if (delta < 0) // draining: with the fuel low, the long-term energy drains too
                    {
                        const int32_t pct100 = int32_t(uint32_t(g.read<int32_t>(squad + kSquadSprintFuel)) * 100u);
                        divs(c, pct100, limit);
                        const int32_t pct = int32_t(c->lo);
                        R.u64(s0, c->lo);
                        R.s32(at, pct < T.lowFuelPct ? 1u : 0u); // footprint
                        if (pct < T.lowFuelPct)
                        {
                            hit(P_DrainLow);
                            const int32_t amount = (pct - 100) / T.lowFuelDiv * 100;
                            R.u64(a0, R(s2));
                            R.s32(a1, uint32_t(amount));
                            PES6_CALL(fnAddEnergy, 0x98A3DCu);
                            speed = g.read<int32_t>(rec + 0x1Cu);
                            const int32_t sprintNow = T.sprintBase - int32_t(g.read<uint8_t>(rec + kRecordB5C)) * T.sprintPerB5C;
                            R.s32(at, pct < T.veryLowPct ? 1u : 0u); // footprint
                            if (pct < T.veryLowPct && speed >= sprintNow)
                            {
                                hit(P_DrainVeryLow);
                                const int32_t amount2 = (pct - 50) / T.veryLowDiv * 100;
                                R.u64(a0, R(s2));
                                R.s32(a1, uint32_t(amount2));
                                PES6_CALL(fnAddEnergy, 0x98A450u);
                                PES6_BACK(0x98A458u, 0x989B90u);
                            }
                            else
                                PES6_BACK(pct < T.veryLowPct ? 0x98A408u : 0x98A3E8u, 0x989B90u);
                        }
                        else
                        {
                            hit(P_DrainOk);
                            PES6_BACK(0x98A394u, 0x989B90u);
                        }
                    }
                    // the tick's energy change is cleared; next record
                    g.write<int32_t>(squad + kSquadEnergyTick, 0);
                    R.s32(s1, R.u32(s1) + 1u);
                    R.s32(s2, rec + kRecordSize);
                    if (R.u32(s1) >= 22u)
                        break;
                    PES6_BACK(0x989BDCu, 0x989960u);
                }
            }

            // ---- 2. the order tables
            PES6_CALL(fnTickOrdersA, 0x989BE8u);
            PES6_CALL(fnTickOrders, 0x989BF0u);

            // ---- 3. the team's ball target
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                const bool passing = action == 1u && g.read<uint16_t>(ball + kBallPassState) >= 2u;
                if (action == 1u)
                    R.s32(at, g.read<uint16_t>(ball + kBallPassState) < 2u ? 1u : 0u); // footprint
                if (passing) // a pass under way: its target
                {
                    const float x = FPU_CVT_S_W(g.read<int32_t>(kPassTargetX)), z = FPU_CVT_S_W(g.read<int32_t>(kPassTargetZ));
                    hit(P_BallPass);
                    g.write<uint8_t>(kReachCounter, 0);
                    g.write<float>(kBallTargetX, x);
                    g.write<float>(kBallTargetZ, z);
                }
                else if (g.read<uint8_t>(kBallOwner) == 0u && g.read<int32_t>(kLandingX) != 32767)
                {
                    // the ball flying loose: its first reachable point, predicted again every 4th tick
                    const uint8_t n = g.read<uint8_t>(kReachCounter);
                    if (n == 0u || (n & 3u) == 1u)
                    {
                        hit(P_BallLoosePredict);
                        R.s32(a0, uint32_t(-512));
                        R.u64(a1, 0);
                        PES6_CALL(fnPredictReach, 0x98A508u);
                        const uint32_t b = g.read<uint32_t>(kBallPtr);
                        const float x = g.read<float>(b + kBallReachX), z = g.read<float>(b + kBallReachZ);
                        g.write<float>(kBallTargetX, x);
                        g.write<float>(kBallTargetZ, z);
                        PES6_BACK(0x98A528u, 0x98A4B4u);
                    }
                    if (!(n == 0u || (n & 3u) == 1u))
                        hit(P_BallLooseWait);
                    g.write<uint8_t>(kReachCounter, uint8_t(g.read<uint8_t>(kReachCounter) + 1u));
                    PES6_BACK(0x98A4C4u, 0x989C4Cu);
                }
                else // the ball on a player or on the ground: its predicted spot
                {
                    hit(P_BallSpot);
                    const uint32_t step = g.read<uint8_t>(kPredictStep);
                    const uint32_t b = ball + step * 4u;
                    const float x = g.read<float>(b + kBallPathX), z = g.read<float>(b + kBallPathZ);
                    g.write<float>(kBallTargetX, x);
                    g.write<float>(kBallTargetZ, z);
                    g.write<uint8_t>(kReachCounter, 0);
                    PES6_BACK(0x98A4FCu, 0x989C4Cu);
                }
            }

            // ---- 4. the team of this tick (odd ticks: ids 2..12, even: 13..22)
            const bool odd = (g.read<uint32_t>(kTickCounter) & 1u) != 0u;
            hit(odd ? P_OddTeam : P_EvenTeam);
            R.s32(a0, odd ? 2u : 13u);
            PES6_CALL(fnBallPair, odd ? 0x989C60u : 0x989C7Cu);
            R.s32(a0, odd ? 2u : 13u);
            PES6_CALL(fnSupportPair, odd ? 0x989C68u : 0x989C84u);
            const uint32_t first = odd ? kFirstOutfieldOdd : kFirstOutfieldEven;
            R.s32(s0, first);
            const uint8_t team = g.read<uint8_t>(first + 0x12u);
            {
                const bool sameFlags = g.read<uint8_t>(kWithoutBall) == g.read<uint8_t>(kWithoutBall + 1u);
                if ((sameFlags && (g.read<uint32_t>(kTickCounter) & 1u)) || g.read<uint8_t>(kWithoutBall + team) == 0u)
                {
                    hit(P_LineJobs);
                    PES6_CALL(fnPossessionChange, 0x989CDCu);
                    PES6_CALL(fnTeamLines, 0x989CE4u);
                    PES6_CALL(fnDefLineTarget, 0x989CECu);
                    PES6_CALL(fnTeamPhase, 0x989CF4u);
                }
            }
            if (g.read<uint8_t>(kWithoutBall + team) == 1u) // the "without the ball" clock of the team's side
            {
                const uint8_t side = g.read<uint8_t>(first + 0x13u);
                const uint32_t mine = kWithoutBallTicks + 2u * side;
                const uint16_t t = g.read<uint16_t>(mine);
                hit(t != 255u ? P_NoBallClock : P_NoBallClockFull);
                if (t != 255u)
                {
                    g.write<uint16_t>(mine, uint16_t(t + 1u));
                    PES6_BACK(0x98A530u, 0x989D40u);
                }
                g.write<uint16_t>(kWithoutBallTicks + 2u * (side ^ 1u), 0);
            }
            if (g.read<uint8_t>(kBallOwner) == 0u)
            {
                hit(P_NoOwner);
                R.u64(a0, 0);
                PES6_CALL(fnTeamRecord, 0x98A538u);
                PES6_BACK(0x98A540u, 0x989D6Cu);
            }
            for (uint32_t addr : kCountdowns)
            {
                const uint8_t v = g.read<uint8_t>(addr);
                if (v != 0u)
                {
                    g.write<uint8_t>(addr, uint8_t(v - 1u));
                }
            }

            // ---- 5. the time-sliced jobs
            auto due = [&](uint32_t hi, uint32_t phaseByte, uint32_t period) {
                const uint32_t ph = g.read<uint8_t>(kPhase + phaseByte);
                return hi == ph || (ph == period && hi == g.read<uint8_t>(kPhase));
            };
            R.s32(a0, 1u);
            PES6_CALL(fnFlowState, 0x98A548u);
            const bool live = (R(v0) & 0xFFu) == 1u;
            if (!live)
                hit(P_NotLive);
            else if (g.read<uint8_t>(kDeadBall))
                hit(P_DeadBall);
            if (!live)
                PES6_BACK(0x98A558u, 0x989E2Cu);
            else
            {
                R.s32(v0, 0x00590000u); // (live at the target)
                PES6_BACK(0x98A560u, 0x989DE0u);
            }
            if (live && g.read<uint8_t>(kDeadBall) == 0u)
            {
                // the first list in open play
                const uint32_t period = g.read<uint8_t>(kPeriod1);
                R.ze32(s1, period);
                divu(c, g.read<uint32_t>(kTickCounter), period);
                R.u64(s0, c->hi);
                const uint32_t hi = uint32_t(c->hi);
                for (const JobGroup &j : kList1)
                {
                    if (!due(hi, j.phase, period))
                        continue;
                    hit(P_List1 + int(&j - kList1));
                    for (uint8_t k = 0; k < j.count; ++k)
                        if (!hookSkips(j.calls[k].job, team))
                            PES6_CALL(j.calls[k].fn, j.calls[k].site);
                    PES6_BACK(j.backPc, j.next);
                }
            }
            else
            {
                // out of open play: only the threat rating (a0 = the period) and who marks whom
                const uint32_t period = g.read<uint8_t>(kPeriod1);
                R.ze32(a0, period);
                divu(c, g.read<uint32_t>(kTickCounter), period);
                R.u64(v1, c->hi);
                if (uint32_t(c->hi) == g.read<uint8_t>(kPhase))
                {
                    hit(P_ReducedJobs);
                    if (!hookSkips(TeamJob::ThreatRating, team))
                        PES6_CALL(0x911160u, 0x98A568u);
                    if (!hookSkips(TeamJob::WhoMarksMe, team))
                        PES6_CALL(0x910F70u, 0x98A570u);
                    PES6_BACK(0x98A578u, 0x989FACu);
                }
            }
            PES6_CALL(fnCarrierMarker, 0x989FACu);
            {
                const uint32_t period = g.read<uint8_t>(kPeriod2);
                R.ze32(s2, period);
                divu(c, g.read<uint32_t>(kTickCounter), period);
                R.u64(s1, c->hi);
                const uint32_t hi = uint32_t(c->hi);
                for (const JobGroup &j : kList2)
                {
                    if (!due(hi, j.phase, period))
                        continue;
                    hit(P_List2 + int(&j - kList2));
                    for (uint8_t k = 0; k < j.count; ++k)
                        if (!hookSkips(j.calls[k].job, team))
                            PES6_CALL(j.calls[k].fn, j.calls[k].site);
                    if (j.phase == 0x03)
                    {
                        // the facing check: for each side, does its first man face away from his run (> 101 deg)?
                        R.s32(s4, kSidePairs - 0x4Fu);
                        R.u64(s3, 0);
                        for (;;)
                        {
                            const uint8_t id = g.read<uint8_t>(R.u32(s4) + 0x4Fu);
                            uint32_t idx = 1u;
                            if (id != 255u)
                            {
                                divs(c, id, 23);
                                idx = uint32_t(c->hi);
                            }
                            const uint32_t rec = kRecords + idx * kRecordSize;
                            R.s32(s0, rec);
                            const uint8_t side = g.read<uint8_t>(rec + 0x13u);
                            R.ze32(a0, g.read<uint16_t>(rec + 0x2Au));
                            R.ze32(a1, g.read<uint16_t>(rec + 0x26u));
                            g.write<uint8_t>(kFacingAway + side, 0);
                            PES6_CALL(fnFacingDistance, 0x98A6B8u);
                            const uint32_t angle = R.u32(v0) & 0xFFFFu;
                            R.s32(at, angle < 18433u ? 1u : 0u); // footprint
                            if (angle >= 18433u)
                            {
                                hit(P_FacingAway);
                                const uint8_t side2 = g.read<uint8_t>(rec + 0x13u);
                                g.write<uint8_t>(kFacingAway + side2, 1);
                                PES6_BACK(0x98A6F8u, 0x98A6D0u);
                            }
                            R.s32(s3, R.u32(s3) + 1u);
                            R.s32(s4, R.u32(s4) + 2u);
                            if (R.u32(s3) >= 2u)
                                break;
                            PES6_BACK(0x98A6D8u, 0x98A66Cu);
                        }
                    }
                    PES6_BACK(j.backPc, j.next);
                }
            }

            // ---- 6. the float clock, the substitutions, the human team's strategies and level buttons
            {
                const float clock = g.read<float>(kFloatClock);
                c->f[1] = clock;
                c->f[0] = 500.0f;
                R.s32(v0, 0x00590000u); // footprint
                R.s32(v1, 0x43FA0000u);
                const bool below = FPU_C_OLE_S(clock, 500.0f);
                c->fcr31 = below ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
                if (below)
                {
                    hit(P_ClockBelow500);
                    R.s32(v1, 0x3F800000u); // footprint
                    c->f[0] = FPU_ADD_S(clock, 1.0f);
                    g.write<float>(kFloatClock, c->f[0]);
                    PES6_BACK(0x98A7B8u, 0x98A174u);
                }
            }
            PES6_CALL(fnSubstitutions, 0x98A174u);
            if (R(v0) != 0u)
            {
                hit(P_Substitution);
                PES6_CALL(fnSubQueue, 0x98A7C0u);
                PES6_CALL(fnSubAnnounce, 0x98A7C8u);
                PES6_BACK(0x98A7D0u, 0x98A184u);
            }
            R.s32(v1, 0x00590000u); // footprint
            R.s32(s1, 1u);
            const uint8_t mode = g.read<uint8_t>(kGameMode);
            R.ze32(a0, mode);
            R.s32(v1, 5u);
            R.u64(s0, R(s1));
            if (mode == 5u) // a mode where the state can forbid the human strategies
            {
                hit(P_Mode5);
                PES6_CALL(fnMode5State, 0x98A7D8u);
                const uint64_t st = R(v0);
                R.s32(v1, 2u);
                bool forbid = st == 2u;
                if (!forbid)
                {
                    R.u64(v1, R(s1));
                    forbid = st == R(s1);
                }
                if (forbid)
                {
                    hit(P_Mode5Forbid);
                    R.u64(s1, 0);
                    R.u64(s0, 0);
                    PES6_BACK(0x98A840u, 0x98A19Cu);
                }
                else
                {
                    if (st != 0u)
                        hit(P_Mode5Other);
                    R.s32(v1, 4u);
                    if (st == 4u)
                        PES6_BACK(0x98A7FCu, 0x98A19Cu);
                    else
                    {
                        R.s32(v1, 3u);
                        if (st == 3u)
                            PES6_BACK(0x98A808u, 0x98A19Cu);
                        else if (st != 0u)
                            PES6_BACK(0x98A818u, 0x98A19Cu);
                        else
                        {
                            hit(P_Mode5FlagA);
                            PES6_CALL(fnMode5FlagA, 0x98A820u);
                            if (R(v0) != 0u)
                            {
                                R.u64(s1, 0);
                                R.u64(s0, 0);
                                PES6_BACK(0x98A834u, 0x98A19Cu);
                            }
                            else
                            {
                                hit(P_Mode5FlagB);
                                PES6_CALL(fnMode5FlagB, 0x98A848u);
                                if (R(v0) == 0u)
                                    PES6_BACK(0x98A850u, 0x98A19Cu);
                                else
                                {
                                    R.u64(s1, 0);
                                    PES6_BACK(0x98A858u, 0x98A834u);
                                    R.u64(s0, 0);
                                    PES6_BACK(0x98A834u, 0x98A19Cu);
                                }
                            }
                        }
                    }
                }
            }
            if (R(s1) != 0u)
            {
                hit(P_Strategies);
                PES6_CALL(fnManualStrategies, 0x98A860u);
                PES6_CALL(fnExpireStrategy, 0x98A868u);
                PES6_BACK(0x98A870u, 0x98A1A4u);
            }
            if (R(s0) != 0u)
            {
                hit(P_LevelButtons);
                PES6_CALL(fnLevelButtons, 0x98A878u);
                PES6_BACK(0x98A880u, 0x98A1ACu);
            }

            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 80));
            SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 64));
            SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 96u);
            c->branch_pc = 0x0098A89Cu; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiTeamRewrites()
    {
        Rewrite r{"Pes6Ai_TeamTick", "aiteam", 0x00989920u, &teamTick, false, 4000000, 200000, 1024, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
