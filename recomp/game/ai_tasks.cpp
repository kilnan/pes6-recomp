// The team-task bytes -> player decisions (docs/GAME_AI.md §11.1, §13.1), rewritten readable, group aidec (part of the
// "Classic AI, deciphered" variant PES6_REWRITE=aiclassic), both in the training_free overlay and called by the
// decision dispatcher 0x96B070 (ai_decision.cpp, step 5):
//   0x915EA0  Pes6AiTask_AttackingTasks (decisions 8..35: a player of the team with the ball)
//   0x916620  Pes6AiTask_DefendingTasks (decisions 36..54: a player of the defending side)
//
// The team jobs (ai_team.cpp, ai_jobs.cpp) write who should do what as a player id in a task byte (0xCB52A4..0xCB5310);
// these two functions are where a player reads them and switches his own decision. Both return v0 = 1 when they acted
// (a decision set, an order given, or a marking kept), else 0. With setTaskDecisionHook a mod sees (and may change)
// every decision they set, with the task byte that caused it.
//
// How it is written: as ai_decision.cpp. Every call goes through the function table at its own call site, every taken
// backward branch is a real checkpoint, the frame and s0 are the original's at every call. Some callees are small
// (0x9832C0, 0x983260, 0x90BA30, 0x2AE670), so every scratch register the original writes is mirrored ("footprint"
// lines, no game logic).
#include "ai_tasks.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        TaskDecisionHook g_hook = nullptr;
        void *g_hookUser = nullptr;
    }
    void setTaskDecisionHook(TaskDecisionHook hook, void *user)
    {
        g_hook = hook;
        g_hookUser = user;
    }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordStride = 0x240u; // the match players, by id % 23
        constexpr uint32_t kFirstMan = 0x00591E4Fu;     // u8[2][2]: per side the first man to the ball (+ 2 * side)
        constexpr uint32_t kBallOwner = 0x00591E4Cu;    // u8: the id on the ball, 0 = none
        constexpr uint32_t kKeeperHolds = 0x00591F14u;  // u8: the keeper holds the ball (not open play)
        constexpr uint32_t kThreatWarmup = 0x00CB52C8u; // u8: counts up in 0x911160 (the jobs' gate G)
        constexpr uint32_t kThreatWarmupMin = 0x005926ECu; // u8
        constexpr uint32_t kPointDir = 0x00CB5324u;     // float: the player's goal direction (+1/-1) as a float
        constexpr uint32_t kBallPtr = 0x003E7574u;      // *(gp - 32252): the ball object (+0x10 x, +0x5C heading)
        constexpr uint32_t kBreakState = 0x003E7A08u;   // *(gp - 31080): per side breakaway flags [0..1]
        // the team-task bytes (a player id, 0 = nobody) and the decision each one gives (§11.1)
        constexpr uint32_t kTaskPress = 0x00CB52AEu;     // 51: the main presser (0x918D80)
        constexpr uint32_t kTaskDeepRestart = 0x00CB52BEu; // 45: the second man on a deep restart (0x921030)
        constexpr uint32_t kTaskHighPress = 0x00CB52A5u; // 53: a wide player's high press (0x91F2D0)
        constexpr uint32_t kTaskLastMan = 0x00CB52AFu;   // 52: the last man (0x920030)
        constexpr uint32_t kTaskSide16 = 0x00CB52B0u;    // u8[2] by side: 16 [?] (writer not identified)
        constexpr uint32_t kTaskSide16Avoid = 0x00CB52B2u; // u8[2] by side: the player 16 keeps away from (+0x1E0)
        constexpr uint32_t kTaskForward = 0x00CB5309u;   // u8[2] by side: 15, a forward run (0x91C9C0)
        constexpr uint32_t kTaskDirectional = 0x00CB52D4u; // u8[4]: 17, the directional runners (0x920880)
        constexpr uint32_t kTaskEdgeOfBox = 0x00CB52B5u; // 31: the edge-of-box runner (0x91C6F0)
        // the player record's fields
        constexpr uint32_t kRole = 0x10u, kSide = 0x13u, kClass = 0x16u, kHeading = 0x2Au, kX = 0xE0u, kZ = 0xE8u;
        constexpr uint32_t kVelX = 0xF0u, kVelZ = 0xF8u;
        constexpr uint32_t kRunX = 0x6Cu, kRunZ = 0x70u; // a point ahead of him (position + velocity x ticks) [?]
        constexpr uint32_t kMarked = 0x1D5u, kMarkType = 0x1D6u, kDecision = 0x1DDu, kAvoid = 0x1E0u, kMarkTarget = 0x1E8u;
        constexpr uint8_t kOpenClass = 7u; // the class of a player free to take a task

        // the functions they call
        constexpr uint32_t fnSetIfNew = 0x983260u;      // (p, d): the decision d, if it is not already
        constexpr uint32_t fnSet = 0x9832C0u;           // (p, d): the decision d
        constexpr uint32_t fnClearMarked = 0x90BA30u;   // (p): +0x1D5 = 0
        constexpr uint32_t fnInPlay = 0xA07B40u;        // the ball in play
        constexpr uint32_t fnFreeToDrop = 0x910D80u;    // (p): his man no longer needs marking
        constexpr uint32_t fnTactics = 0x9193D0u;       // (p): the tactics bytes 0x5A2021/0x5A2073: 2 -> 44, 1 -> 43
        constexpr uint32_t fnRunVeto = 0xC26720u;       // (p) [?]
        constexpr uint32_t fnTicks = 0x2AE670u;         // (frames): frames -> ticks
        constexpr uint32_t fnMarkCheck = 0x990820u;     // (p, 0x400000) [?]: marking type 4 keeps +0x1E8 only when > 0
        constexpr uint32_t fnRestOrder = 0x9176C0u;     // (p) [?]: decision 36's own order test
        constexpr uint32_t fnOrder12 = 0xC230D0u;       // (p): an order (type 12)
        constexpr uint32_t fnBeforeTasks = 0x920260u;   // (p) [?]: per-role work before the task bytes (result unused)
        constexpr uint32_t fnMayCut27 = 0x910CE0u;      // (p) [?]: the decision-27 test
        constexpr uint32_t fnCheck34 = 0x917F90u, fnCheckOrder = 0x9170F0u, fnCheck32 = 0x917390u,
                           fnCheck26 = 0x916F00u, fnCheck24 = 0x916B10u; // (p): decision 8's own checks [?]
        constexpr uint32_t fnOrderC233D0 = 0xC233D0u;   // (p): the order 0x9170F0 asks for [?]
        constexpr uint32_t fnCountDecision = 0x9051D0u; // (side, d): how many of the side's 11 are in decision d
        constexpr uint32_t fnKeenDice = 0x9041F0u;      // (p): keenness +0x1CA >= 2 and a dice of +0x1CA + 20 %
        constexpr uint32_t fnFlankRunOk = 0x9045F0u;    // (p) [?]: the flank run (29) still makes sense
        constexpr uint32_t fnOverlapEligible = 0x91A380u; // (p): may p make the overlap run (ai_jobs.cpp)
        constexpr uint32_t fnOrderOverlap = 0xC231E0u;  // (p): an order [?] (nobody in 28 and p eligible)
        constexpr uint32_t fnInOpponentBox = 0x98F290u; // (p): dir * x > 9241 and |z| < 5160
        constexpr uint32_t fnHeadingDistance = 0x9B3070u; // (a, b): |a - b| on the circle (u16)
        constexpr uint32_t fnOrderInBox = 0xC22F70u;    // (p): an order [?] (breakaway, both in the box, turned away)
        constexpr uint32_t fnPressure = 0x915200u;      // (p): the pressure test
        constexpr uint32_t fnHasOrder = 0xC23A50u;      // (p, type): p has an order of that type [?]
        constexpr uint32_t fnOrderSupport = 0xC23600u;  // (p): a support order (type 4) [?]

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, s0 = 16, spr = 29, ra = 31
        };
        struct Cpu
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s64(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void fbits(int r, uint32_t bits) { std::memcpy(&c->f[r], &bits, 4); }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        };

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

        // the decision to set, through the mod's hook
        uint32_t decide(Guest &g, uint32_t p, uint8_t proposed, uint32_t source)
        {
            if (!ai::g_hook)
                return proposed;
            const game::MatchPlayer pl = g.read<game::MatchPlayer>(p);
            return ai::g_hook(pl, proposed, source, ai::g_hookUser);
        }

        // =============================================================================================================
        // 0x916620 Pes6AiTask_DefendingTasks (a0 = the player, decision 36..54) -> v0 = 1 acted / 0
        //   Nothing for the side's first man, a player not in class 7, or decisions 55/41/37/14/12. Then in order:
        //   1. 0xCB52AE = him -> 51 (the main presser), 0xCB52BE = him -> 45 (deep restart); his marking cleared;
        //   2. already in 43/44: his marking cleared, stays;
        //   3. the tactics test 0x9193D0: 2 -> 44, 1 -> 43 (+0x1E0 = 0, marking cleared; for 43, unless 0xC26720, the
        //      point +0x6C/+0x70 = position + velocity x 0x2AE670(44));
        //   4. a marked opponent (+0x1D5): unless 0x910D80 frees him or he is already in 39 -> 39, +0x1E8 = the man
        //      (marking type 4: only when 0x990820 says so); returns 1 either way;
        //   5. gate G (open play, the ball in play, 0xCB52C8 >= 0x5926EC) fails: 0;
        //   6. 0xCB52A5 -> 53, 0xCB52AF -> 52, 0xCB52B0[side] -> 16 (+0x1E0 = 0xCB52B2[side]);
        //   7. in 36 and 0x9176C0: the order 0xC230D0 (type 12).
        enum DefPath : int
        {
            D_FirstMan, D_NotOpen, D_Busy, D_Press51, D_Deep45, D_Stay4344, D_Tactics44, D_Tactics43, D_Tactics43Point,
            D_MarkFree, D_MarkAlready, D_Mark39, D_Mark39Type4No, D_GateKeeper, D_GateNotInPlay, D_GateWarmup,
            D_GateFail, D_High53, D_LastMan52, D_Side16, D_RestOrder, D_RestNoOrder, D_Nothing, D_Count
        };
        const char *const kDefNames[D_Count] = {
            "firstMan", "notOpen", "busy", "press51", "deep45", "stay4344", "tactics44", "tactics43", "tactics43Point",
            "markFree", "markAlready", "mark39", "mark39Type4No", "gateKeeper", "gateNotInPlay", "gateWarmup",
            "gateFail", "high53", "lastMan52", "side16", "restOrder", "restNoOrder", "nothing"};
        uint64_t g_defHits[D_Count];
        const Coverage g_defCov{"0x916620 Pes6AiTask_DefendingTasks", kDefNames, g_defHits, D_Count};

        Result defendingTasks(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, kRecordStride))
                return Result::Declined;
            auto hit = [](int path) { ++g_defHits[path]; };
            // footprint: the prologue (ra, s0)
            R.s32(spr, sp);
            R.s32(v0, 0x00590000u);
            g.write64(sp + 16, g.reg64(ra));
            R.s32(v0, kFirstMan);
            g.write128(sp + 0, g.reg128(s0));

            // the epilogue (0x916974)
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x0091697Cu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto done = [&](int path) -> Result {
                hit(path);
                R.u64(v0, 0);
                return finish();
            };
            auto acted = [&]() -> Result {
                R.s32(v0, 1u);
                return finish();
            };

            // who may take a task
            const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + 0x00u);
            const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
            R.ze32(v1, side); // footprint
            R.ze32(a1, id);
            R.s32(v1, 2u * side);
            R.s32(v0, kFirstMan + 2u * side);
            R.ze32(v0, first);
            R.u64(s0, R(a0));
            if (id == first)
                return done(D_FirstMan);
            const uint8_t cls = g.read<uint8_t>(p + kClass);
            R.ze32(v1, cls); // footprint
            R.s32(v0, kOpenClass);
            if (cls != kOpenClass)
                return done(D_NotOpen);
            const uint8_t d = g.read<uint8_t>(p + kDecision);
            R.ze32(v1, d);
            static constexpr uint8_t kBusy[5] = {55u, 41u, 37u, 14u, 12u};
            for (uint8_t busy : kBusy)
            {
                R.s32(v0, busy);
                if (d == busy)
                    return done(D_Busy);
            }

            // 1. the presser and the deep restart's second man
            static constexpr struct
            {
                uint32_t task;
                uint8_t decision;
                uint32_t setSite, clearSite;
                int path;
            } kFirstTasks[2] = {{kTaskPress, 51u, 0x9167D4u, 0x9167DCu, D_Press51},
                                {kTaskDeepRestart, 45u, 0x9167ECu, 0x9167F4u, D_Deep45}};
            for (const auto &t : kFirstTasks)
            {
                R.s32(v0, 0x00CB0000u); // footprint
                const uint8_t who = g.read<uint8_t>(t.task);
                R.ze32(v0, who);
                if (id == who)
                {
                    hit(t.path);
                    R.s32(a1, decide(g, p, t.decision, t.task));
                    PES6_CALL(fnSetIfNew, t.setSite);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnClearMarked, t.clearSite);
                    return acted();
                }
            }

            // 2. already in 43/44: stays
            R.s32(v0, uint32_t(d) - 43u); // footprint
            R.u64(at, R(v0) < 2u ? 1u : 0u);
            if (d == 43u || d == 44u)
            {
                hit(D_Stay4344);
                PES6_CALL(fnClearMarked, 0x916804u);
                return acted();
            }

            // 3. the tactics test
            PES6_CALL(fnTactics, 0x9166D0u);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 2u);
            if (R(v1) == 2u)
            {
                hit(D_Tactics44);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 44u, 0u));
                PES6_CALL(fnSetIfNew, 0x916728u);
                R.u64(a0, R(s0));
                g.write<uint32_t>(p + kAvoid, 0u);
                PES6_CALL(fnClearMarked, 0x916734u);
                return acted();
            }
            R.s32(v0, 1u);
            if (R(v1) == 1u)
            {
                hit(D_Tactics43);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 43u, 0u));
                PES6_CALL(fnSetIfNew, 0x9166FCu);
                R.u64(a0, R(s0));
                g.write<uint32_t>(p + kAvoid, 0u);
                PES6_CALL(fnRunVeto, 0x916708u);
                if (R(v0) == 0u)
                {
                    // the point ahead of him: position + velocity x ticks(44 frames), x then z
                    hit(D_Tactics43Point);
                    R.s32(a0, 44u);
                    PES6_CALL(fnTicks, 0x916814u);
                    R.fbits(0, R.u32(v0));
                    R.s32(a0, 44u);
                    c->f[1] = g.read<float>(p + kX);
                    c->f[3] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                    R.fbits(0, 0u);
                    c->f[2] = g.read<float>(p + kVelX);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                    g.write<float>(p + kRunX, c->f[0]);
                    PES6_CALL(fnTicks, 0x91683Cu);
                    R.fbits(0, R.u32(v0));
                    c->f[1] = g.read<float>(p + kZ);
                    c->f[3] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                    R.fbits(0, 0u);
                    c->f[2] = g.read<float>(p + kVelZ);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                    g.write<float>(p + kRunZ, c->f[0]);
                    PES6_BACK(0x916860u, 0x916718u);
                }
                R.u64(a0, R(s0));
                PES6_CALL(fnClearMarked, 0x916718u);
                return acted();
            }

            // 4. a marked opponent: man-marking
            const uint8_t marked = g.read<uint8_t>(p + kMarked);
            R.ze32(v0, marked);
            if (marked != 0u)
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnFreeToDrop, 0x916868u);
                R.u64(v0, R(v0) & 0xFFu);
                if (R(v0) != 0u)
                {
                    hit(D_MarkFree);
                    return acted();
                }
                const uint8_t now = g.read<uint8_t>(p + kDecision);
                R.ze32(v0, now);
                R.s32(a1, 39u);
                if (now == 39u)
                {
                    hit(D_MarkAlready);
                    return acted();
                }
                hit(D_Mark39);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 39u, 0u));
                PES6_CALL(fnSet, 0x91688Cu);
                const uint8_t type = g.read<uint8_t>(p + kMarkType);
                R.ze32(v1, type);
                R.s32(v0, 4u);
                if (type == 4u)
                {
                    R.u64(a0, R(s0));
                    R.s32(a1, 0x00400000u);
                    PES6_CALL(fnMarkCheck, 0x9168B0u);
                    R.u64(v0, R(v0) & 0xFFu);
                    if (R.s64(v0) <= 0)
                    {
                        hit(D_Mark39Type4No);
                        return acted();
                    }
                }
                const uint8_t man = g.read<uint8_t>(p + kMarked);
                R.ze32(v0, man);
                g.write<uint32_t>(p + kMarkTarget, man);
                return acted();
            }

            // 5. the gate G (the flag in v0, joined at 0x916760)
            R.s32(v0, 0x00590000u); // footprint
            const uint8_t keeperHolds = g.read<uint8_t>(kKeeperHolds);
            R.ze32(v0, keeperHolds);
            if (keeperHolds != 0u)
            {
                hit(D_GateKeeper);
                R.u64(v0, 0);
            }
            else
            {
                PES6_CALL(fnInPlay, 0x9168D4u);
                if (R(v0) == 0u)
                {
                    hit(D_GateNotInPlay);
                    R.u64(v0, 0);
                    PES6_BACK(0x9168E4u, 0x916760u);
                }
                else
                {
                    R.s32(v1, 0x00CB0000u); // footprint
                    R.s32(v0, 0x00590000u);
                    const uint8_t warmup = g.read<uint8_t>(kThreatWarmup), warmupMin = g.read<uint8_t>(kThreatWarmupMin);
                    R.ze32(v1, warmup);
                    R.ze32(v0, warmupMin);
                    R.u64(at, warmup < warmupMin ? 1u : 0u);
                    if (warmup >= warmupMin)
                    {
                        R.u64(v0, 1u);
                        PES6_BACK(0x916900u, 0x916760u);
                    }
                    else
                    {
                        hit(D_GateWarmup);
                        R.u64(v0, 0);
                        PES6_BACK(0x916908u, 0x916760u);
                    }
                }
            }
            R.u64(v0, R(v0) & 0xFFu);
            if (R(v0) == 0u)
                return done(D_GateFail);

            // 6. the defending side's task bytes
            R.s32(v0, 0x00CB0000u); // footprint
            const uint8_t me = g.read<uint8_t>(p + 0x00u);
            R.ze32(a0, me);
            static constexpr struct
            {
                uint32_t task;
                uint8_t decision;
                uint32_t setSite;
                int path;
            } kTasks[2] = {{kTaskHighPress, 53u, 0x916910u, D_High53}, {kTaskLastMan, 52u, 0x916920u, D_LastMan52}};
            for (const auto &t : kTasks)
            {
                const uint8_t who = g.read<uint8_t>(t.task);
                R.ze32(v0, who);
                if (me == who)
                {
                    hit(t.path);
                    R.u64(a0, R(s0));
                    R.s32(a1, decide(g, p, t.decision, t.task));
                    PES6_CALL(fnSetIfNew, t.setSite);
                    return acted();
                }
                R.s32(v0, 0x00CB0000u); // footprint
            }
            {
                const uint8_t sd = g.read<uint8_t>(p + kSide);
                R.ze32(v1, sd); // footprint
                R.s32(v0, kTaskSide16);
                R.s32(v0, kTaskSide16 + sd);
                const uint8_t who = g.read<uint8_t>(kTaskSide16 + sd);
                R.ze32(v0, who);
                if (me == who)
                {
                    hit(D_Side16);
                    R.u64(a0, R(s0));
                    R.s32(a1, decide(g, p, 16u, kTaskSide16 + sd));
                    PES6_CALL(fnSetIfNew, 0x916930u);
                    const uint8_t sd2 = g.read<uint8_t>(p + kSide);
                    R.ze32(a0, sd2); // footprint
                    R.s32(v1, 0x00CB0000u);
                    R.s32(v1, kTaskSide16Avoid);
                    R.s32(v0, 1u);
                    R.s32(v1, kTaskSide16Avoid + sd2);
                    const uint8_t avoid = g.read<uint8_t>(kTaskSide16Avoid + sd2);
                    R.ze32(v1, avoid);
                    g.write<uint32_t>(p + kAvoid, avoid);
                    return finish();
                }
            }

            // 7. the defensive rest's own order
            const uint8_t now = g.read<uint8_t>(p + kDecision);
            R.ze32(v1, now); // footprint
            R.s32(v0, 36u);
            if (now != 36u)
                return done(D_Nothing);
            R.u64(a0, R(s0));
            PES6_CALL(fnRestOrder, 0x916958u);
            if (R(v0) == 0u)
            {
                PES6_BACK(0x916960u, 0x9167BCu);
                return done(D_RestNoOrder);
            }
            hit(D_RestOrder);
            R.u64(a0, R(s0));
            PES6_CALL(fnOrder12, 0x916968u);
            return acted();
        }

        // =============================================================================================================
        // 0x915EA0 Pes6AiTask_AttackingTasks (a0 = the player, decision 8..35) -> v0 = 1 acted / 0
        //   Nothing for decisions 55/41/37/14/12, when the gate G fails, for the side's first man or a player not in
        //   class 7. Then in order:
        //   1. 0xCB52BE = him -> 45 (marking cleared);
        //   2. a marked opponent (+0x1D5): unless 0x910D80 frees him or he is already in 39 -> 39, +0x1E8 = the man;
        //      returns 1 either way;
        //   3. 0x920260 [?], then the task bytes in this priority (each sets its decision unless he is already in it,
        //      and returns 1): 0xCB5301/02/03 -> 9/10/11, 52BD -> 19, 52A4 -> 20, 52AB -> 28, 52AA -> 22, 52AC -> 23,
        //      52B4 -> 13, 5309[side] -> 15, 52D4[0..3] -> 17; 52B5 -> 31; not in 27 and 0x910CE0 -> 27;
        //      52B0[side] -> 16 (+0x1E0 = 0xCB52B2[side]);
        //   4. only from 8: 0x917F90 -> 34, 0x9170F0 -> the order 0xC233D0, 0x917390 -> 32, 0x916F00 -> 26,
        //      0x916B10 -> 24; somebody on the ball, fewer than 2 team-mates in 29, his keenness dice, role 1/2/6-9,
        //      not ahead of the halfway line (x * dir <= 0) and 0x9045F0 -> 29;
        //   5. still in 8 (returns 0): nobody in 28 and he may overlap (0x91A380) -> the order 0xC231E0; a breakaway
        //      with him and the first man in the opponents' box and him turned away (>= 11265 from the ball's heading)
        //      -> the order 0xC22F70 (and stop); a forward (role >= 36) under pressure (0x915200) or more than 2048
        //      behind the ball -> the support order 0xC23600 unless he has one of type 4.
        enum AttPath : int
        {
            A_Busy, A_GateKeeper, A_GateNotInPlay, A_GateWarmup, A_GateFail, A_FirstMan, A_NotOpen, A_Deep45, A_MarkFree,
            A_MarkAlready, A_Mark39, A_Task9, A_Task10, A_Task11, A_Task19, A_Task20, A_Task28, A_Task22, A_Task23,
            A_Task13, A_Task15, A_Task17, A_TaskAlready, A_Task31, A_Own27, A_Own27No, A_Task16, A_NotRest8, A_Own34,
            A_OwnOrder, A_Own32, A_Own26, A_Own24, A_BallFree, A_Flank29Count, A_Flank29Keen, A_Flank29Role,
            A_Flank29Ahead, A_Flank29Veto, A_Own29, A_OverlapNotEligible, A_OverlapOrder, A_OverlapBusy, A_InBoxOrder,
            A_InBoxFacing, A_FirstNone, A_NotForward, A_SupportPressure, A_SupportBehind, A_SupportHas,
            A_SupportOrder, A_Nothing, A_Count
        };
        const char *const kAttNames[A_Count] = {
            "busy", "gateKeeper", "gateNotInPlay", "gateWarmup", "gateFail", "firstMan", "notOpen", "deep45", "markFree",
            "markAlready", "mark39", "task9", "task10", "task11", "task19", "task20", "task28", "task22", "task23",
            "task13", "task15", "task17", "taskAlready", "task31", "own27", "own27No", "task16", "notRest8", "own34",
            "ownOrder", "own32", "own26", "own24", "ballFree", "flank29Count", "flank29Keen", "flank29Role",
            "flank29Ahead", "flank29Veto", "own29", "overlapNotEligible", "overlapOrder", "overlapBusy", "inBoxOrder",
            "inBoxFacing", "firstNone", "notForward", "supportPressure", "supportBehind", "supportHas", "supportOrder",
            "nothing"};
        uint64_t g_attHits[A_Count];
        const Coverage g_attCov{"0x915EA0 Pes6AiTask_AttackingTasks", kAttNames, g_attHits, A_Count};

        Result attackingTasks(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, kRecordStride))
                return Result::Declined;
            auto hit = [](int path) { ++g_attHits[path]; };
            // footprint: the prologue (ra, s0)
            R.s32(spr, sp);
            R.s32(v0, 55u);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));

            // the epilogue (0x916610; 0x916268 reaches it with the same instructions)
            auto finish = [&]() -> Result {
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x00916618u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto done = [&](int path) -> Result {
                hit(path);
                R.u64(v0, 0);
                return finish();
            };
            auto acted = [&]() -> Result {
                R.s32(v0, 1u);
                return finish();
            };

            const uint8_t d = g.read<uint8_t>(p + kDecision);
            R.ze32(v1, d);
            R.u64(s0, R(a0));
            static constexpr uint8_t kBusy[5] = {55u, 41u, 37u, 14u, 12u};
            for (uint8_t busy : kBusy)
            {
                R.s32(v0, busy);
                if (d == busy)
                    return done(A_Busy);
            }

            // the gate G (the flag in v0, joined at 0x915F00)
            R.s32(v0, 0x00590000u); // footprint
            const uint8_t keeperHolds = g.read<uint8_t>(kKeeperHolds);
            R.ze32(v0, keeperHolds);
            if (keeperHolds != 0u)
            {
                hit(A_GateKeeper);
                R.u64(v0, 0);
            }
            else
            {
                PES6_CALL(fnInPlay, 0x91627Cu);
                if (R(v0) == 0u)
                {
                    hit(A_GateNotInPlay);
                    R.u64(v0, 0);
                    PES6_BACK(0x91628Cu, 0x915F00u);
                }
                else
                {
                    R.s32(v1, 0x00CB0000u); // footprint
                    R.s32(v0, 0x00590000u);
                    const uint8_t warmup = g.read<uint8_t>(kThreatWarmup), warmupMin = g.read<uint8_t>(kThreatWarmupMin);
                    R.ze32(v1, warmup);
                    R.ze32(v0, warmupMin);
                    R.u64(at, warmup < warmupMin ? 1u : 0u);
                    if (warmup >= warmupMin)
                    {
                        R.u64(v0, 1u);
                        PES6_BACK(0x9162A8u, 0x915F00u);
                    }
                    else
                    {
                        hit(A_GateWarmup);
                        R.u64(v0, 0);
                        PES6_BACK(0x9162B0u, 0x915F00u);
                    }
                }
            }
            R.u64(v0, R(v0) & 0xFFu);
            if (R(v0) == 0u)
                return done(A_GateFail);

            // who may take a task
            const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + 0x00u);
            const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
            R.ze32(v1, side); // footprint
            R.s32(v0, kFirstMan);
            R.ze32(a0, id);
            R.s32(v1, 2u * side);
            R.s32(v0, kFirstMan + 2u * side);
            R.ze32(v0, first);
            if (id == first)
                return done(A_FirstMan);
            const uint8_t cls = g.read<uint8_t>(p + kClass);
            R.ze32(v1, cls); // footprint
            R.s32(v0, kOpenClass);
            if (cls != kOpenClass)
                return done(A_NotOpen);

            // 1. the deep restart's second man
            R.s32(v0, 0x00CB0000u); // footprint
            const uint8_t deep = g.read<uint8_t>(kTaskDeepRestart);
            R.ze32(v0, deep);
            if (id == deep)
            {
                hit(A_Deep45);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 45u, kTaskDeepRestart));
                PES6_CALL(fnSetIfNew, 0x9162B8u);
                R.u64(a0, R(s0));
                PES6_CALL(fnClearMarked, 0x9162C0u);
                return acted();
            }

            // 2. a marked opponent: man-marking
            const uint8_t marked = g.read<uint8_t>(p + kMarked);
            R.ze32(v0, marked);
            R.u64(a0, R(s0));
            if (marked != 0u)
            {
                PES6_CALL(fnFreeToDrop, 0x915F5Cu);
                R.u64(v0, R(v0) & 0xFFu);
                if (R(v0) != 0u)
                {
                    hit(A_MarkFree);
                    return acted();
                }
                const uint8_t now = g.read<uint8_t>(p + kDecision);
                R.ze32(v0, now);
                R.s32(a1, 39u);
                if (now == 39u)
                {
                    hit(A_MarkAlready);
                    return acted();
                }
                hit(A_Mark39);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 39u, 0u));
                PES6_CALL(fnSet, 0x915F80u);
                const uint8_t man = g.read<uint8_t>(p + kMarked);
                R.ze32(v0, man);
                g.write<uint32_t>(p + kMarkTarget, man);
                return acted();
            }

            // 3. the task bytes of the team with the ball, in priority
            PES6_CALL(fnBeforeTasks, 0x915F98u);
            const uint8_t me = g.read<uint8_t>(p + 0x00u);
            // a task byte names him: its decision unless he is already in it (the set is followed by a backward branch
            // to the shared "return 1")
            auto takeTask = [&](uint32_t task, uint8_t decision, uint32_t setSite, int path) -> Result {
                const uint8_t now = g.read<uint8_t>(p + kDecision);
                R.ze32(v0, now);
                R.s32(a1, decision);
                if (now == decision)
                {
                    hit(A_TaskAlready);
                    return acted();
                }
                hit(path);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, decision, task));
                PES6_CALL(fnSet, setSite);
                PES6_BACK(setSite + 8u, setSite - 8u);
                return acted();
            };
            static constexpr struct
            {
                uint32_t task;
                uint8_t decision;
                uint32_t setSite;
                int path;
            } kTasks[9] = {
                {0x00CB5301u, 9u, 0x9162E4u, A_Task9},   // the manual strategies' runners (0x91B030)
                {0x00CB5302u, 10u, 0x916308u, A_Task10},
                {0x00CB5303u, 11u, 0x91632Cu, A_Task11},
                {0x00CB52BDu, 19u, 0x916350u, A_Task19}, // the late runner (0x921370)
                {0x00CB52A4u, 20u, 0x916374u, A_Task20}, // the midfielder's late run into the box (0x91F2D0)
                {0x00CB52ABu, 28u, 0x916398u, A_Task28}, // the overlap runner (0x918780)
                {0x00CB52AAu, 22u, 0x9163BCu, A_Task22}, // a forward comes short (0x918880)
                {0x00CB52ACu, 23u, 0x9163E0u, A_Task23}, // the behind runner (0x918680)
                {0x00CB52B4u, 13u, 0x916404u, A_Task13}, // the one-two runner (0x91DC30)
            };
            R.ze32(v0, me); // footprint (v0 = his id through the list)
            for (const auto &t : kTasks)
            {
                R.s32(v1, 0x00CB0000u); // footprint
                const uint8_t who = g.read<uint8_t>(t.task);
                R.ze32(v1, who);
                if (me == who)
                    return takeTask(t.task, t.decision, t.setSite, t.path);
            }
            {
                const uint8_t sd = g.read<uint8_t>(p + kSide);
                R.ze32(a0, sd); // footprint
                R.s32(v1, 0x00CB0000u);
                R.s32(v1, kTaskForward);
                R.s32(v1, kTaskForward + sd);
                const uint8_t who = g.read<uint8_t>(kTaskForward + sd);
                R.ze32(v1, who);
                if (me == who)
                    return takeTask(kTaskForward + sd, 15u, 0x916428u, A_Task15);
            }
            // the four directional runners
            R.s32(a0, 0x00CB0000u); // footprint
            R.u64(a1, 0);
            R.s32(a0, 0x00CB52A0u);
            for (uint32_t k = 0;; ++k)
            {
                R.u64(v1, R(a1) & 0xFFu);
                R.s32(v1, 0x00CB52A0u + k);
                const uint8_t who = g.read<uint8_t>(kTaskDirectional + k);
                R.ze32(v1, who);
                if (me == who)
                {
                    const uint8_t now = g.read<uint8_t>(p + kDecision);
                    R.ze32(v0, now);
                    R.s32(a1, 17u);
                    if (now == 17u)
                    {
                        hit(A_TaskAlready);
                        return acted();
                    }
                    hit(A_Task17);
                    R.u64(a0, R(s0));
                    R.s32(a1, decide(g, p, 17u, kTaskDirectional + k));
                    PES6_CALL(fnSet, 0x916438u);
                    PES6_BACK(0x916440u, 0x916080u);
                    return acted();
                }
                R.s32(v1, R.u32(a1) + 1u);
                R.u64(a1, R(v1) & 0xFFu);
                R.u64(v1, R.s64(a1) < 4 ? 1u : 0u);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x916090u, 0x91605Cu);
            }
            R.s32(v1, 0x00CB0000u); // footprint
            const uint8_t edge = g.read<uint8_t>(kTaskEdgeOfBox);
            R.ze32(v1, edge);
            if (me == edge)
            {
                hit(A_Task31);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 31u, kTaskEdgeOfBox));
                PES6_CALL(fnSetIfNew, 0x916448u);
                return acted();
            }
            {
                const uint8_t now = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, now); // footprint
                R.s32(v0, 27u);
                if (now != 27u)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnMayCut27, 0x916458u);
                    if (R(v0) != 0u)
                    {
                        hit(A_Own27);
                        R.u64(a0, R(s0));
                        R.s32(a1, decide(g, p, 27u, 0u));
                        PES6_CALL(fnSetIfNew, 0x91646Cu);
                        return acted();
                    }
                    hit(A_Own27No);
                    PES6_BACK(0x916460u, 0x9160B8u);
                }
            }
            {
                const uint8_t sd = g.read<uint8_t>(p + kSide);
                R.ze32(v1, sd); // footprint
                R.s32(v0, kTaskSide16);
                const uint8_t me2 = g.read<uint8_t>(p + 0x00u);
                R.ze32(a0, me2);
                R.s32(v0, kTaskSide16 + sd);
                const uint8_t who = g.read<uint8_t>(kTaskSide16 + sd);
                R.ze32(v0, who);
                if (me2 == who)
                {
                    hit(A_Task16);
                    R.u64(a0, R(s0));
                    R.s32(a1, decide(g, p, 16u, kTaskSide16 + sd));
                    PES6_CALL(fnSetIfNew, 0x91647Cu);
                    const uint8_t sd2 = g.read<uint8_t>(p + kSide);
                    R.ze32(a0, sd2); // footprint
                    R.s32(v1, 0x00CB0000u);
                    R.s32(v1, kTaskSide16Avoid);
                    R.s32(v0, 1u);
                    R.s32(v1, kTaskSide16Avoid + sd2);
                    const uint8_t avoid = g.read<uint8_t>(kTaskSide16Avoid + sd2);
                    R.ze32(v1, avoid);
                    g.write<uint32_t>(p + kAvoid, avoid);
                    return finish();
                }
            }

            // 4. only from the attacking rest (8): the player's own checks
            const uint8_t now = g.read<uint8_t>(p + kDecision);
            R.ze32(v1, now); // footprint
            R.s32(v0, 8u);
            if (now != 8u)
                return done(A_NotRest8);
            static constexpr struct
            {
                uint32_t check, checkSite;
                uint8_t decision; // 0: the order 0xC233D0 instead
                uint32_t site;
                int path;
            } kOwn[5] = {{fnCheck34, 0x9160E8u, 34u, 0x9164A4u, A_Own34},
                         {fnCheckOrder, 0x9160F8u, 0u, 0x9164B4u, A_OwnOrder},
                         {fnCheck32, 0x916108u, 32u, 0x9164C4u, A_Own32},
                         {fnCheck26, 0x916118u, 26u, 0x9164D4u, A_Own26},
                         {fnCheck24, 0x916128u, 24u, 0x9164E4u, A_Own24}};
            for (const auto &o : kOwn)
            {
                R.u64(a0, R(s0));
                PES6_CALL(o.check, o.checkSite);
                if (R(v0) != 0u)
                {
                    hit(o.path);
                    R.u64(a0, R(s0));
                    if (o.decision == 0u)
                        PES6_CALL(fnOrderC233D0, o.site);
                    else
                    {
                        R.s32(a1, decide(g, p, o.decision, 0u));
                        PES6_CALL(fnSetIfNew, o.site);
                    }
                    return acted();
                }
            }
            // the flank run (29): the flag in v0, joined at 0x91614C
            R.s32(v0, 0x00590000u); // footprint
            const uint8_t owner = g.read<uint8_t>(kBallOwner);
            R.ze32(v0, owner);
            if (owner == 0u)
            {
                hit(A_BallFree);
                R.u64(v0, 0);
            }
            else
            {
                R.ze32(a0, g.read<uint8_t>(p + kSide));
                R.s32(a1, 29u);
                PES6_CALL(fnCountDecision, 0x9164F4u);
                R.u64(v0, R.s64(v0) < 2 ? 1u : 0u);
                if (R(v0) == 0u)
                {
                    hit(A_Flank29Count);
                    R.u64(v0, 0);
                    PES6_BACK(0x916508u, 0x91614Cu);
                }
                else
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnKeenDice, 0x916510u);
                    R.u64(v0, R(v0) & 0xFFu);
                    if (R(v0) == 0u)
                    {
                        hit(A_Flank29Keen);
                        R.u64(v0, 0);
                        PES6_BACK(0x91651Cu, 0x91614Cu);
                    }
                    else
                    {
                        const uint8_t role = g.read<uint8_t>(p + kRole);
                        R.ze32(v1, role);
                        static constexpr uint8_t kFlankRoles[6] = {9u, 8u, 6u, 7u, 2u, 1u};
                        bool flank = false;
                        for (uint8_t r : kFlankRoles)
                        {
                            R.s32(v0, r);
                            if (role == r)
                            {
                                flank = true;
                                break;
                            }
                        }
                        if (!flank)
                        {
                            hit(A_Flank29Role);
                            R.u64(v0, 0);
                            PES6_BACK(0x916570u, 0x91614Cu);
                        }
                        else
                        {
                            // not ahead of halfway: x * dir <= 0
                            R.s32(v0, 0x00CB0000u); // footprint
                            c->f[2] = g.read<float>(p + kX);
                            c->f[1] = g.read<float>(kPointDir);
                            R.fbits(0, 0u);
                            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                            R.fcc(FPU_C_OLE_S(c->f[1], c->f[0]));
                            if (!(c->fcr31 & 0x800000u))
                            {
                                hit(A_Flank29Ahead);
                                R.u64(v0, 0);
                                PES6_BACK(0x91659Cu, 0x91614Cu);
                            }
                            else
                            {
                                R.u64(a0, R(s0));
                                PES6_CALL(fnFlankRunOk, 0x9165A4u);
                                if (R(v0) == 0u)
                                {
                                    hit(A_Flank29Veto);
                                    R.u64(v0, 0);
                                    PES6_BACK(0x9165ACu, 0x91614Cu);
                                }
                                else
                                {
                                    R.u64(v0, 1u);
                                    PES6_BACK(0x9165B4u, 0x91614Cu);
                                }
                            }
                        }
                    }
                }
            }
            if (R(v0) != 0u)
            {
                hit(A_Own29);
                R.u64(a0, R(s0));
                R.s32(a1, decide(g, p, 29u, 0u));
                PES6_CALL(fnSetIfNew, 0x9165BCu);
                return acted();
            }

            // 5. still in 8: orders only. The overlap order when nobody is in 28
            R.ze32(a0, g.read<uint8_t>(p + kSide));
            R.s32(a1, 28u);
            PES6_CALL(fnCountDecision, 0x916158u);
            if (R(v0) == 0u)
            {
                R.u64(a0, R(s0));
                PES6_CALL(fnOverlapEligible, 0x9165CCu);
                if (R(v0) == 0u)
                {
                    hit(A_OverlapNotEligible);
                    PES6_BACK(0x9165D4u, 0x916168u);
                    R.ze32(v1, g.read<uint8_t>(p + kSide));
                }
                else
                {
                    hit(A_OverlapOrder);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnOrderOverlap, 0x9165DCu);
                    R.ze32(v1, g.read<uint8_t>(p + kSide));
                    PES6_BACK(0x9165E4u, 0x91616Cu);
                }
            }
            else
            {
                hit(A_OverlapBusy);
                R.ze32(v1, g.read<uint8_t>(p + kSide));
            }
            // a breakaway with him and the first man in the opponents' box, him turned away from the ball's heading
            {
                const uint32_t breakState = g.read<uint32_t>(kBreakState);
                R.s32(v0, breakState); // footprint
                R.s32(v0, breakState + R.u32(v1));
                const uint8_t breakaway = g.read<uint8_t>(breakState + R.u32(v1));
                R.ze32(v0, breakaway);
                if (breakaway != 0u)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnInOpponentBox, 0x916180u);
                    if (R(v0) != 0u)
                    {
                        const uint8_t sd = g.read<uint8_t>(p + kSide);
                        R.ze32(a0, sd); // footprint
                        R.s32(v1, 0x00590000u);
                        R.s32(v1, kFirstMan);
                        R.s32(v0, 255u);
                        R.s32(a0, 2u * sd);
                        R.s32(v1, kFirstMan + 2u * sd);
                        const uint8_t firstId = g.read<uint8_t>(kFirstMan + 2u * sd);
                        R.ze32(v1, firstId);
                        if (firstId == 255u)
                        {
                            hit(A_FirstNone);
                            R.s32(a0, 1u);
                        }
                        else
                        {
                            R.s32(v0, 23u);
                            c->lo = uint64_t(int64_t(int32_t(firstId) / 23));
                            c->hi = uint64_t(int64_t(int32_t(firstId) % 23));
                            R.u64(a0, c->hi);
                        }
                        const uint32_t slot = R.u32(a0);
                        R.s32(v1, slot << 3); // footprint: the record of the first man
                        R.s32(v0, 0x00590000u);
                        R.s32(v1, R.u32(v1) + slot);
                        R.s32(v0, kRecords);
                        R.s32(v1, R.u32(v1) << 6);
                        R.s32(a0, kRecords + R.u32(v1));
                        PES6_CALL(fnInOpponentBox, 0x9161D4u);
                        if (R(v0) != 0u)
                        {
                            const uint32_t ball = g.read<uint32_t>(kBallPtr);
                            R.s32(v0, ball);
                            R.ze32(a1, g.read<uint16_t>(ball + 0x5Cu));
                            R.ze32(a0, g.read<uint16_t>(p + kHeading));
                            PES6_CALL(fnHeadingDistance, 0x9161ECu);
                            R.u64(v0, R(v0) & 0xFFFFu);
                            R.u64(at, R.s64(v0) < 11265 ? 1u : 0u);
                            if (R(at) == 0u)
                            {
                                hit(A_InBoxOrder);
                                R.u64(a0, R(s0));
                                PES6_CALL(fnOrderInBox, 0x916204u);
                                R.u64(v0, 0);
                                return finish();
                            }
                            hit(A_InBoxFacing);
                        }
                    }
                }
            }
            // a forward under pressure or behind the ball: a support order
            const uint8_t role = g.read<uint8_t>(p + kRole);
            R.ze32(v0, role);
            R.u64(v0, int32_t(role) < 36 ? 1u : 0u);
            if (R(v0) != 0u)
                return done(A_NotForward);
            R.u64(a0, R(s0));
            PES6_CALL(fnPressure, 0x916224u);
            bool support = R(v0) != 0u;
            if (support)
                hit(A_SupportPressure);
            else
            {
                // more than 2048 behind the ball (along his attacking direction)
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v1, ball); // footprint
                R.s32(v0, 0x00CB0000u);
                c->f[3] = g.read<float>(kPointDir);
                c->f[2] = g.read<float>(p + kX);
                c->f[1] = g.read<float>(ball + 0x10u);
                R.s32(v0, 0x45000000u);
                R.fbits(0, 0x45000000u); // 2048.0f
                c->f[2] = FPU_MUL_S(c->f[2], c->f[3]);
                c->f[1] = FPU_MUL_S(c->f[1], c->f[3]);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                R.fcc(FPU_C_OLT_S(c->f[2], c->f[0]));
                support = (c->fcr31 & 0x800000u) != 0u;
                if (support)
                    hit(A_SupportBehind);
            }
            if (!support)
                return done(A_Nothing);
            R.u64(a0, R(s0));
            R.s32(a1, 4u);
            PES6_CALL(fnHasOrder, 0x9165F0u);
            if (R(v0) != 0u)
            {
                hit(A_SupportHas);
                PES6_BACK(0x9165F8u, 0x916268u);
            }
            else
            {
                hit(A_SupportOrder);
                R.u64(a0, R(s0));
                PES6_CALL(fnOrderSupport, 0x916600u);
                PES6_BACK(0x916608u, 0x916268u);
            }
            R.u64(v0, 0);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiTasksRewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
        };
        const Def defs[] = {
            {"Pes6AiTask_DefendingTasks", 0x00916620u, &defendingTasks},
            {"Pes6AiTask_AttackingTasks", 0x00915EA0u, &attackingTasks},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aidec", d.addr, d.fn, false, 4000000, 200000, 1024, 4, {}};
            r.image = "training_free";
            r.wholeRam = true;
            add(r);
        }
    }
}
