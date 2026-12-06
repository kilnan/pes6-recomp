// The original AI's per-player decision dispatcher, rewritten readable (docs/GAME_AI.md §13.1, docs/REWRITE.md §31),
// group aidec:
//   0x96B070  Pes6Ai_DecisionDispatch (game.ovl): run by 0x96F290 for every CPU player every tick (§3 step 3).
//
// It returns 1 when it changed the decision (the caller then clears the player's orders), 2 when the player is skipped
// this tick (the stored command +0xB8 is kept in +0xB0), 0 otherwise. In order:
//   1. the keeper holds the ball (0x591F14 != 0): decision 7 for everybody, stop marking;
//   2. in play, the side's first man to the ball (0x591E4F + 2 * side): 12 when he is on the ball or receiving it
//      (0x967560), else 14 when his team has the ball, else 37 (go for the ball);
//   3. the second man (0x591E50 + 2 * side) or a support man (0xA0D0F0: 0x591F16/17): 0 (re-pick) when his situation
//      changed (0xA17240, 0xA1A5C0); on the defending team 41 (close down) when 0xC5EAB0 says the carrier is close or
//      coming; otherwise like everybody else;
//   4. not his turn (id % 0x5926F2 != the tick counter % 0x5926F2) and nothing new for him (0x9142F0: a decision
//      stride of its own for 39/36/8; the channels 0, 2, 3 of +0x208, 0x914390): skipped this tick;
//   5. by the current decision: 8..35 -> 0x915EA0 (the team with the ball's tasks); then 1..3 (restarts) with an
//      opponent to mark -> 39 (+0x1E8 = the man); 36..54 except 40 -> 0x916620 (the defending team's tasks).
//
// How it is written: as ai_team.cpp. Its callees include leaf functions (0x9142F0, 0x914390, 0xA0D0F0) that leave most
// registers alone, so every scratch write of the original is mirrored ("footprint" lines, no game logic).
#include "ai_decision.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

namespace pes6::ai
{
    namespace
    {
        DecisionHook g_hook = nullptr;
        void *g_hookUser = nullptr;
    }
    void setDecisionHook(DecisionHook hook, void *user)
    {
        g_hook = hook;
        g_hookUser = user;
    }
}

namespace pes6::rewrite
{
    namespace
    {
        using ai::DecisionReason;

        constexpr uint32_t kKeeperHolds = 0x00591F14u; // u8: != 0 the keeper holds the ball
        constexpr uint32_t kFirstMan = 0x00591E4Fu;    // u8[2][2]: per side the first man (+0) and the second (+1)
        constexpr uint32_t kWithoutBall = 0x00591E67u; // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kStride = 0x005926F2u;      // u8: one player in n gets his turn per tick
        constexpr uint32_t kTickCounter = 0x00591DC4u; // u32
        constexpr uint32_t kDecision = 0x1DDu, kMarked = 0x1D5u, kMarkTarget = 0x1E8u, kChannelSet = 0x201u;
        constexpr uint32_t kCommand = 0xB0u, kCommandKept = 0xB8u;

        constexpr uint32_t fnSetIfNew = 0x983260u;     // (p, d): the decision d, if it is not already
        constexpr uint32_t fnSet = 0x9832C0u;          // (p, d): the decision d
        constexpr uint32_t fnClearMarked = 0x90BA30u;  // (p): +0x1D5 = 0
        constexpr uint32_t fnInPlay = 0xA07B40u;
        constexpr uint32_t fnOnOrReceiving = 0x967560u; // (p): on the ball or in a receiving class (2/11/14/19/25/27)
        constexpr uint32_t fnIsSupportMan = 0xA0D0F0u;  // (p): one of the side's two support men 0x591F16/17
        constexpr uint32_t fnRepickA = 0xA17240u, fnRepickB = 0xA1A5C0u; // (p): the ball man's situation changed
        constexpr uint32_t fnCloseDown = 0xC5EAB0u;     // (p): close the carrier down (41)
        constexpr uint32_t fnOwnStride = 0x9142F0u;     // (p): his decision's own turn (39/36/8 strides)
        constexpr uint32_t fnChannel = 0x914390u;       // (p, n): channel n of +0x208
        constexpr uint32_t fnAttackTasks = 0x915EA0u;   // (p): decisions 8..35, the team with the ball's tasks
        constexpr uint32_t fnDefendTasks = 0x916620u;   // (p): decisions 36..54, the defending team's tasks

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, s0 = 16, spr = 29, ra = 31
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

        enum Path : int
        {
            P_KeeperHolds, P_NotInPlay, P_FirstOnBallDef, P_FirstGoToBall, P_FirstOnBall, P_FirstTeamBall, P_SecondMan,
            P_SupportMan, P_NotBallMan, P_OwnStride, P_OwnStrideNo, P_Turn, P_Channel0, P_Channel2, P_Channel3,
            P_Skipped, P_SkippedCopy, P_Repick, P_CloseDown, P_CloseDownNo, P_AttackTasks, P_D40, P_RestartMark,
            P_RestartNoMark, P_DefendTasks, P_Other, P_Count
        };
        const char *const kNames[P_Count] = {
            "keeperHolds", "notInPlay", "firstOnBallDef", "firstGoToBall", "firstOnBall", "firstTeamBall", "secondMan",
            "supportMan", "notBallMan", "ownStride", "ownStrideNo", "turn", "channel0", "channel2", "channel3",
            "skipped", "skippedCopy", "repick", "closeDown", "closeDownNo", "attackTasks", "d40", "restartMark",
            "restartNoMark", "defendTasks", "other"};
        uint64_t g_hits[P_Count];
        const Coverage g_cov{"0x96B070 Pes6Ai_DecisionDispatch", kNames, g_hits, P_Count};
        inline void hit(int p) { ++g_hits[p]; }

        // the decision to give, through the mod's hook
        uint32_t decide(Guest &g, uint32_t p, DecisionReason why, uint8_t proposed)
        {
            if (!ai::g_hook)
                return proposed;
            const game::MatchPlayer pl = g.read<game::MatchPlayer>(p);
            return ai::g_hook(pl, why, proposed, ai::g_hookUser);
        }

        // =============================================================================================================
        // 0x96B070 Pes6Ai_DecisionDispatch (a0 = the player) -> v0 = 0 / 1 changed / 2 skipped
        Result decisionDispatch(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            // footprint: the prologue (ra, s0)
            R.s32(spr, sp);
            R.s32(v0, 0x00590000u);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            const uint8_t keeperHolds = g.read<uint8_t>(kKeeperHolds);
            R.ze32(v0, keeperHolds);
            R.u64(s0, R(a0));
            uint32_t ret = 0;
            // the end of the skip paths: keep the stored command, return 2
            auto skip = [&]() {
                const uint32_t kept = g.read<uint32_t>(p + kCommandKept), cmd = g.read<uint32_t>(p + kCommand);
                R.s32(v1, kept); // footprint
                R.s32(v0, cmd);
                hit(P_Skipped);
                if (cmd != kept)
                {
                    hit(P_SkippedCopy);
                    g.write<uint32_t>(p + kCommand, kept);
                }
                R.s32(v0, 2u);
                ret = 2;
            };
            // the turn: id % stride == tick % stride, or his decision's own stride (0x9142F0)
            auto turnTest = [&](uint32_t site, uint32_t backNo, uint32_t backYes, uint32_t head) -> Result {
                const uint8_t id = g.read<uint8_t>(p + 0x00u), stride = g.read<uint8_t>(kStride);
                R.s32(v0, 0x00590000u); // footprint
                R.ze32(v1, id);
                R.ze32(a0, stride);
                if (stride)
                {
                    c->lo = uint64_t(int64_t(int32_t(id) / int32_t(stride)));
                    c->hi = uint64_t(int64_t(int32_t(id) % int32_t(stride)));
                }
                else
                {
                    c->lo = ~0ull;
                    c->hi = uint64_t(int64_t(int32_t(id)));
                }
                R.u64(v1, c->hi);
                const uint32_t tick = g.read<uint32_t>(kTickCounter);
                R.s32(v0, tick);
                if (stride)
                {
                    c->lo = uint64_t(int64_t(int32_t(tick / stride)));
                    c->hi = uint64_t(int64_t(int32_t(tick % stride)));
                }
                else
                {
                    c->lo = ~0ull;
                    c->hi = uint64_t(int64_t(int32_t(tick)));
                }
                R.u64(v0, c->hi);
                if (R(v1) != R(v0))
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnOwnStride, site);
                    if (R(v0) == 0u)
                    {
                        hit(P_OwnStrideNo);
                        R.u64(v0, 0);
                        PES6_BACK(backNo, head);
                    }
                    else
                    {
                        hit(P_OwnStride);
                        R.s32(v0, 1u);
                        PES6_BACK(backYes, head);
                    }
                }
                else
                {
                    hit(P_Turn);
                    R.s32(v0, 1u);
                }
                return Result::Done;
            };
            bool dispatch = false;
            if (keeperHolds != 0u)
            {
                hit(P_KeeperHolds);
                R.s32(a1, decide(g, p, DecisionReason::KeeperHoldsBall, 7));
                PES6_CALL(fnSetIfNew, 0x96B284u);
                R.u64(a0, R(s0));
                PES6_CALL(fnClearMarked, 0x96B28Cu);
                R.s32(v0, 1u);
                ret = 1;
            }
            else
            {
                PES6_CALL(fnInPlay, 0x96B08Cu);
                if (R(v0) == 0u)
                {
                    hit(P_NotInPlay);
                    dispatch = true;
                }
                else
                {
                    const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
                    const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
                    R.ze32(a0, side); // footprint
                    R.ze32(v1, id);
                    R.s32(a0, 2u * side);
                    R.ze32(v0, first);
                    if (id == first)
                    {
                        // the first man to the ball
                        const uint8_t team = g.read<uint8_t>(p + 0x12u);
                        R.ze32(v1, team); // footprint
                        const uint8_t without = g.read<uint8_t>(kWithoutBall + team);
                        R.ze32(v0, without);
                        R.u64(a0, R(s0));
                        PES6_CALL(fnOnOrReceiving, without ? 0x96B2E8u : 0x96B2B4u);
                        const bool onBall = R(v0) != 0u;
                        R.u64(a0, R(s0));
                        if (onBall)
                        {
                            hit(without ? P_FirstOnBallDef : P_FirstOnBall);
                            R.s32(a1, decide(g, p, DecisionReason::FirstManOnBall, 12));
                            PES6_CALL(fnSetIfNew, without ? 0x96B2FCu : 0x96B2C8u);
                        }
                        else if (without)
                        {
                            hit(P_FirstGoToBall);
                            R.s32(a1, decide(g, p, DecisionReason::FirstManGoToBall, 37));
                            PES6_CALL(fnSetIfNew, 0x96B30Cu);
                        }
                        else
                        {
                            hit(P_FirstTeamBall);
                            R.s32(a1, decide(g, p, DecisionReason::FirstManTeamBall, 14));
                            PES6_CALL(fnSetIfNew, 0x96B2D8u);
                        }
                        R.s32(v0, 1u);
                        ret = 1;
                    }
                    else
                    {
                        const uint8_t second = g.read<uint8_t>(kFirstMan + 1u + 2u * side);
                        R.ze32(v0, second); // footprint
                        bool ballMan = id == second;
                        if (ballMan)
                            hit(P_SecondMan);
                        else
                        {
                            R.u64(a0, R(s0));
                            PES6_CALL(fnIsSupportMan, 0x96B0D8u);
                            ballMan = R(v0) != 0u;
                            if (ballMan)
                                hit(P_SupportMan);
                        }
                        if (!ballMan)
                        {
                            hit(P_NotBallMan);
                            if (turnTest(0x96B390u, 0x96B398u, 0x96B3A0u, 0x96B1ACu) == Result::Resumed)
                                return Result::Resumed;
                            if (R(v0) != 0u)
                                dispatch = true;
                            else
                            {
                                // not his turn: anything new on the channels 0, 2, 3?
                                static constexpr uint32_t kChan[3][2] = {{0u, 0x96B1B8u}, {2u, 0x96B1CCu}, {3u, 0x96B1E0u}};
                                static constexpr int kChanPath[3] = {P_Channel0, P_Channel2, P_Channel3};
                                for (int k = 0; k < 3 && !dispatch; ++k)
                                {
                                    R.u64(a0, R(s0));
                                    if (kChan[k][0] == 0u)
                                        R.u64(a1, 0);
                                    else
                                        R.s32(a1, kChan[k][0]);
                                    PES6_CALL(fnChannel, kChan[k][1]);
                                    if (R(v0) != 0u)
                                    {
                                        hit(kChanPath[k]);
                                        dispatch = true;
                                    }
                                }
                                if (!dispatch)
                                    skip();
                            }
                        }
                        else
                        {
                            // a ball man: re-pick when his situation changed
                            R.u64(a0, R(s0));
                            PES6_CALL(fnRepickA, 0x96B11Cu);
                            bool repick = R(v0) != 0u;
                            if (!repick)
                            {
                                R.u64(a0, R(s0));
                                PES6_CALL(fnRepickB, 0x96B12Cu);
                                repick = R(v0) != 0u;
                            }
                            if (repick)
                            {
                                hit(P_Repick);
                                R.u64(a0, R(s0));
                                const uint32_t d = decide(g, p, DecisionReason::BallManRepick, 0);
                                if (d == 0u)
                                    R.u64(a1, 0);
                                else
                                    R.s32(a1, d);
                                PES6_CALL(fnSetIfNew, 0x96B324u);
                                R.u64(a0, R(s0));
                                PES6_CALL(fnClearMarked, 0x96B32Cu);
                                R.s32(v1, 4u); // footprint
                                R.s32(v0, 1u);
                                g.write<uint8_t>(p + kChannelSet, 4);
                                ret = 1;
                            }
                            else
                            {
                                const uint8_t team = g.read<uint8_t>(p + 0x12u);
                                const uint8_t without = g.read<uint8_t>(kWithoutBall + team);
                                R.ze32(a0, team); // footprint
                                R.s32(v0, 1u);
                                R.ze32(v1, without);
                                bool closeDown = false;
                                if (without == 1u)
                                {
                                    R.u64(a0, R(s0));
                                    PES6_CALL(fnCloseDown, 0x96B344u);
                                    closeDown = R(v0) != 0u;
                                    if (!closeDown)
                                    {
                                        hit(P_CloseDownNo);
                                        PES6_BACK(0x96B34Cu, 0x96B15Cu);
                                    }
                                }
                                if (closeDown)
                                {
                                    hit(P_CloseDown);
                                    R.u64(a0, R(s0));
                                    R.s32(a1, decide(g, p, DecisionReason::BallManCloseDown, 41));
                                    PES6_CALL(fnSetIfNew, 0x96B358u);
                                    R.u64(a0, R(s0));
                                    PES6_CALL(fnClearMarked, 0x96B360u);
                                    R.s32(v1, 4u); // footprint
                                    R.s32(v0, 1u);
                                    g.write<uint8_t>(p + kChannelSet, 4);
                                    ret = 1;
                                }
                                else
                                {
                                    if (turnTest(0x96B378u, 0x96B380u, 0x96B388u, 0x96B18Cu) == Result::Resumed)
                                        return Result::Resumed;
                                    if (R(v0) != 0u)
                                        dispatch = true;
                                    else
                                        skip();
                                }
                            }
                        }
                    }
                }
            }
            if (dispatch)
            {
                // by the current decision
                uint8_t d = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, d); // footprint
                R.s32(v0, d < 8u ? 1u : 0u);
                if (d >= 8u)
                    R.s32(at, d < 36u ? 1u : 0u);
                if (d >= 8u && d < 36u)
                {
                    hit(P_AttackTasks);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnAttackTasks, 0x96B224u);
                }
                d = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, d);
                R.s32(v0, 40u);
                if (d == 40u)
                {
                    hit(P_D40);
                    PES6_BACK(0x96B3B0u, 0x96B27Cu);
                }
                else
                {
                    R.s32(v0, 2u);
                    if (d != 2u)
                        R.s32(v0, 1u);
                    if (d != 2u && d != 1u)
                        R.s32(v0, 3u);
                    if (d >= 1u && d <= 3u)
                    {
                        PES6_BACK(d == 2u ? 0x96B3BCu : d == 1u ? 0x96B3C8u : 0x96B3D4u, 0x96B234u);
                        const uint8_t marked = g.read<uint8_t>(p + kMarked);
                        R.ze32(v0, marked); // footprint
                        if (marked != 0u)
                        {
                            hit(P_RestartMark);
                            R.s32(a1, 39u);
                            R.u64(a0, R(s0));
                            R.s32(a1, decide(g, p, DecisionReason::RestartMarkMan, 39));
                            PES6_CALL(fnSet, 0x96B24Cu);
                            const uint8_t man = g.read<uint8_t>(p + kMarked);
                            R.ze32(v0, man); // footprint
                            g.write<uint32_t>(p + kMarkTarget, man);
                        }
                        else
                            hit(P_RestartNoMark);
                    }
                    else
                    {
                        R.s32(v0, d < 36u ? 1u : 0u);
                        PES6_BACK(0x96B3DCu, 0x96B260u);
                        if (d >= 36u)
                        {
                            R.s32(at, d < 55u ? 1u : 0u); // footprint
                            if (d < 55u)
                            {
                                hit(P_DefendTasks);
                                R.u64(a0, R(s0));
                                PES6_CALL(fnDefendTasks, 0x96B274u);
                            }
                            else
                                hit(P_Other);
                        }
                        else
                            hit(P_Other);
                    }
                }
                R.u64(v0, 0);
                ret = 0;
            }
            (void)ret;
            // footprint: the epilogue
            R.u64(ra, g.read<uint64_t>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x0096B3ECu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiDecisionRewrites()
    {
        Rewrite r{"Pes6Ai_DecisionDispatch", "aidec", 0x0096B070u, &decisionDispatch, false, 4000000, 200000, 1024, 4, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
