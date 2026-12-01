// Phase 4: the AI of one player, once per tick (docs/GAME_AI.md, docs/REWRITE.md §26). In game.ovl.
//   0x96F290  Pes6Ai_PlayerTick: called by the action state machine 0xACFAB0 for the CPU modes (9, 10) and by the
//             restart taker's kinds 1/2. In order:
//             1. the set-piece hooks: the first of its side pair (0x591E4F + 2*side) runs 0x953400 + 0x944A50; the
//                second, outside action class 7 and closer than 0x400 (+0x114), 0x953400;
//             2. decision 55 (+0x1DD) = nothing more; classes 53 and 253 too; outside classes 16/21/7/43 and the
//                restarts 2/7 (0x591F24): 0x90BA30 and +0x201 = 4;
//             3. the commands (+0xB0, +0xB4) cleared, then 0x96B070 says: 2 = done, 1 = 0xC23BF0, else (class 7)
//                0x90B2F0(p, 255); then the three channels 0x9143D0(p, 1/0/3, 0) (3 not with decision 39);
//             4. every 0x5926F2-th player in turn (id % n == 0x591DC4 % n), while 0xA07B40(): the positioning
//                (0x912D50 or, when the team's 0x591E67 flag is set, 0x912530) and +0x74/+0x78 from 0xCB531C/20;
//             5. class 7 (on the ball): 0xC23AA0 may take over; decision 0 -> 0xC6A440 picks one;
//             6. the decision's behaviour by the jump table 0xCA9DF0 (56 entries; >= 56 and the holes -> 0x9832C0(p, 0)).
// Written in the style of the players group: every call through the function table, every backward branch a real
// checkpoint, each line leaves a register as the original does (REWRITE.md §1, §11).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, s0 = 16, spr = 29, ra = 31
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

        constexpr uint32_t kHi59 = 0x00590000u;
        constexpr uint32_t kDecisionTable = 0x00CA9DF0u; // u32[56] (game.ovl)
        constexpr uint32_t kTableDefault = 0x0096F7D8u, kTableNone = 0x0096F7E4u;
        // the behaviours: the table's targets (each a JAL with a0 = s0 in its delay slot) and what they call
        struct Behaviour
        {
            uint32_t entry, fn;
        };
        constexpr Behaviour kBehaviours[] = {
            {0x96F508u, 0xC661A0u}, {0x96F518u, 0xC66810u}, {0x96F528u, 0xC66F20u}, {0x96F538u, 0xC67430u},
            {0x96F548u, 0xC67520u}, {0x96F558u, 0xC67230u}, {0x96F568u, 0xC666C0u}, {0x96F578u, 0xC61CD0u},
            {0x96F588u, 0xC65E50u}, {0x96F598u, 0xC679C0u}, {0x96F5A8u, 0xC67AE0u}, {0x96F5B8u, 0xC677D0u},
            {0x96F5C8u, 0xC642D0u}, {0x96F5D8u, 0xC61260u}, {0x96F5E8u, 0xC64D40u}, {0x96F5F8u, 0xC64B50u},
            {0x96F608u, 0xC648C0u}, {0x96F618u, 0xC63BD0u}, {0x96F628u, 0xC63120u}, {0x96F638u, 0xC62C50u},
            {0x96F648u, 0xC62630u}, {0x96F658u, 0xC624F0u}, {0x96F668u, 0xC60F70u}, {0x96F678u, 0xC5FEF0u},
            {0x96F688u, 0xC603E0u}, {0x96F698u, 0x98D350u}, {0x96F6A8u, 0x98D930u}, {0x96F6B8u, 0x98E4F0u},
            {0x96F6C8u, 0x98DCD0u}, {0x96F6D8u, 0x98CCF0u}, {0x96F6E8u, 0x98C460u}, {0x96F6F8u, 0x98BE90u},
            {0x96F708u, 0x98B5B0u}, {0x96F718u, 0x98BB00u}, {0x96F728u, 0x98BF30u}, {0x96F738u, 0x98B050u},
            {0x96F748u, 0xC61C50u}, {0x96F758u, 0x98CF40u}, {0x96F768u, 0xC68BF0u}, {0x96F778u, 0xC68B80u},
            {0x96F788u, 0xC69BB0u}, {0x96F798u, 0xC68E00u}, {0x96F7A8u, 0xC68AA0u}, {0x96F7B8u, 0xC65990u},
            {0x96F7C8u, 0xC68AF0u},
        };
        bool knownEntry(uint32_t e)
        {
            if (e == kTableDefault || e == kTableNone)
                return true;
            for (const Behaviour &b : kBehaviours)
                if (b.entry == e)
                    return true;
            return false;
        }

        // div / divu as the recompiled code does them (HI = the remainder; a zero divisor leaves the dividend in HI)
        void divS(R5900Context *c, int32_t n, int32_t d)
        {
            if (d != 0)
            {
                if (d == -1 && n == INT32_MIN)
                    c->lo = uint64_t(int64_t(INT32_MIN)), c->hi = 0;
                else
                    c->lo = uint64_t(int64_t(n / d)), c->hi = uint64_t(int64_t(n % d));
            }
            else
                c->lo = n < 0 ? 1ull : ~0ull, c->hi = uint64_t(int64_t(n));
        }
        void divU(R5900Context *c, uint32_t n, uint32_t d)
        {
            if (d != 0)
                c->lo = uint64_t(int64_t(int32_t(n / d))), c->hi = uint64_t(int64_t(int32_t(n % d)));
            else
                c->lo = ~0ull, c->hi = uint64_t(int64_t(int32_t(n)));
        }

        // =============================================================================================================
        // 0x96F290 (a0 = the player)
        Result aiTick(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 56u; ++i) // (a target the recompiled switch does not know: the original runs)
                if (!knownEntry(g.read<uint32_t>(kDecisionTable + 4u * i)))
                    return Result::Declined;
            R.s32(spr, sp);
            R.s32(v1, kHi59);
            g.write64(sp + 16, g.reg64(ra));
            R.s32(v1, game::kSidePairs);
            g.write128(sp + 0, g.reg128(s0));
            R.ze32(a2, g.read<uint8_t>(p + 0x13u));
            R.ze32(a1, g.read<uint8_t>(p));
            R.s32(a2, R.u32(a2) << 1);
            R.s32(v1, R.u32(v1) + R.u32(a2));
            R.ze32(v1, g.read<uint8_t>(R.u32(v1)));
            const bool first = R(a1) == R(v1);
            R.u64(s0, R(a0)); // (beq's delay slot)

            // ---- 1. the set-piece hooks of the side pair
            if (first)
            {
                PES6_CALL(0x00953400u, 0x0096F7ECu);
                R.u64(a0, R(s0));
                PES6_CALL(0x00944A50u, 0x0096F7F4u);
                R.ze32(a0, g.read<uint8_t>(p + 0x1DDu)); // (b's delay slot)
                PES6_BACK(0x0096F7FCu, 0x0096F304u);
            }
            else
            {
                R.s32(v1, kHi59);
                R.s32(v1, game::kSidePairs + 1u);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.ze32(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1))
                {
                    R.ze32(a1, g.read<uint8_t>(p + 0x16u));
                    R.s32(v1, 7);
                    if (R(a1) != R(v1))
                    {
                        R.s32(v1, g.read<uint32_t>(p + 0x114u));
                        R.u64(at, R(v1) < 1024u ? 1u : 0u);
                        if (R(at) != 0u)
                            PES6_CALL(0x00953400u, 0x0096F2F8u);
                    }
                }
                R.ze32(a0, g.read<uint8_t>(p + 0x1DDu));
            }
            // ---- 2. decision 55, classes 53/253: nothing more
            bool done = false;
            R.s32(v1, 55);
            if (R(a0) == R(v1))
                done = true;
            else
            {
                R.ze32(a1, g.read<uint8_t>(p + 0x16u));
                bool skip = false; // (to 0x96F38C)
                R.s32(v1, 16);
                if (R(a1) == R(v1))
                    skip = true;
                else if (R.s32(v1, 21), R(a1) == R(v1))
                    skip = true;
                else if (R.s32(a0, 7), R(a1) == R(a0))
                    skip = true;
                else if (R.s32(v1, 43), R(a1) == R(v1))
                    skip = true;
                else if (R.s32(v1, 53), R(a1) == R(v1))
                    done = true;
                else if (R.s32(v1, 253), R(a1) == R(v1))
                    done = true;
                else
                {
                    R.s32(v0, kHi59);
                    R.s32(v1, 2);
                    R.ze32(v0, g.read<uint8_t>(game::kSetPiece));
                    if (R(v0) == R(v1) || R(v0) == R(a0))
                        skip = true;
                }
                if (!done && !skip)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(0x0090BA30u, 0x0096F37Cu);
                    R.s32(v0, 4);
                    g.write<uint8_t>(p + 0x201u, 4);
                }
            }
            if (!done)
            {
                // ---- 3. the commands cleared, 0x96B070, the three channels
                R.s32(v0, g.read<uint32_t>(p + 0xB0u));
                if (R(v0) != 0u)
                {
                    g.write<uint32_t>(p + 0xB0u, 0u); // (b's delay slot)
                    PES6_BACK(0x0096F804u, 0x0096F398u);
                }
                R.s32(v0, g.read<uint32_t>(p + 0xB4u));
                if (R(v0) != 0u)
                {
                    g.write<uint32_t>(p + 0xB4u, 0u);
                    PES6_BACK(0x0096F80Cu, 0x0096F3A4u);
                }
                R.u64(a0, R(s0));
                PES6_CALL(0x0096B070u, 0x0096F3A4u);
                R.s32(v1, 2);
                if (R(v0) == R(v1))
                    done = true;
                else
                {
                    R.s32(v1, 1);
                    if (R(v0) == R(v1))
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL(0x00C23BF0u, 0x0096F3CCu);
                        R.u64(a0, R(s0)); // (b's delay slot)
                    }
                    else
                    {
                        R.ze32(v1, g.read<uint8_t>(p + 0x16u)); // (b's delay slot)
                        R.s32(v0, 7);
                        if (R(v1) == R(v0))
                        {
                            R.u64(a0, R(s0));
                            R.s32(a1, 255);
                            PES6_CALL(0x0090B2F0u, 0x0096F3F0u);
                        }
                        R.u64(a0, R(s0));
                    }
                    R.s32(a1, 1);
                    R.u64(a2, 0);
                    PES6_CALL(0x009143D0u, 0x0096F400u);
                    R.u64(a0, R(s0));
                    R.u64(a1, 0);
                    R.u64(a2, 0);
                    PES6_CALL(0x009143D0u, 0x0096F410u);
                    R.ze32(v1, g.read<uint8_t>(p + 0x1DDu));
                    R.s32(v0, 39);
                    if (R(v1) != R(v0))
                    {
                        R.u64(a0, R(s0));
                        R.s32(a1, 3);
                        R.u64(a2, 0);
                        PES6_CALL(0x009143D0u, 0x0096F430u);
                    }
                    // ---- 4. the positioning, one player in n per tick
                    PES6_CALL(0x00A07B40u, 0x0096F814u);
                    if (R(v0) == 0u)
                        PES6_BACK(0x0096F81Cu, 0x0096F4C0u);
                    else
                    {
                        PES6_BACK(0x0096F824u, 0x0096F440u);
                        R.s32(v1, kHi59);
                        R.ze32(a0, g.read<uint8_t>(p));
                        R.ze32(a1, g.read<uint8_t>(0x005926F2u));
                        divS(c, int32_t(R.u32(a0)), int32_t(R.u32(a1)));
                        R.u64(a0, c->hi);
                        R.s32(v1, kHi59);
                        R.s32(v1, g.read<uint32_t>(0x00591DC4u));
                        divU(c, R.u32(v1), R.u32(a1));
                        R.u64(v1, c->hi);
                        if (R(a0) == R(v1))
                        {
                            R.ze32(v1, g.read<uint8_t>(p + 0x12u));
                            R.s32(v0, kHi59);
                            R.s32(v0, 0x00591E67u);
                            R.s32(v0, R.u32(v0) + R.u32(v1));
                            R.ze32(v0, g.read<uint8_t>(R.u32(v0)));
                            R.u64(a0, R(s0));
                            R.u64(a1, 0);
                            if (R(v0) != 0u)
                                PES6_CALL(0x00912530u, 0x0096F4A0u);
                            else
                                PES6_CALL(0x00912D50u, 0x0096F48Cu);
                            R.s32(a0, 0x00CB0000u);
                            R.s32(v1, 0x00CB0000u);
                            c->f[0] = g.read<float>(0x00CB531Cu);
                            g.write<float>(p + 0x74u, c->f[0]);
                            c->f[0] = g.read<float>(0x00CB5320u);
                            g.write<float>(p + 0x78u, c->f[0]);
                        }
                    }
                    // ---- 5. on the ball (class 7): 0xC23AA0 may take over; decision 0: pick one
                    R.ze32(a0, g.read<uint8_t>(p + 0x16u));
                    R.s32(v1, 7);
                    if (R(a0) == R(v1))
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL(0x00C23AA0u, 0x0096F82Cu);
                        if (R(v0) == 0u)
                            PES6_BACK(0x0096F834u, 0x0096F4D0u);
                        else
                            done = true;
                    }
                    if (!done)
                    {
                        R.ze32(v1, g.read<uint8_t>(p + 0x1DDu));
                        if (R(v1) == 0u)
                        {
                            R.u64(a0, R(s0));
                            PES6_CALL(0x00C6A440u, 0x0096F844u);
                            R.ze32(v1, g.read<uint8_t>(p + 0x1DDu)); // (b's delay slot)
                            PES6_BACK(0x0096F84Cu, 0x0096F4E0u);
                        }
                        else
                            R.ze32(v1, g.read<uint8_t>(p + 0x1DDu));
                        // ---- 6. the decision's behaviour
                        R.u64(at, R(v1) < 56u ? 1u : 0u);
                        uint32_t entry = kTableDefault;
                        if (R(at) != 0u)
                        {
                            R.s32(a0, 0x00CB0000u);
                            R.s32(v1, R.u32(v1) << 2);
                            R.s32(a0, kDecisionTable);
                            R.s32(v1, R.u32(v1) + R.u32(a0));
                            R.s32(v1, g.read<uint32_t>(R.u32(v1)));
                            entry = R.u32(v1); // (jr v1: the recompiled switch)
                        }
                        if (entry == kTableDefault)
                        {
                            R.u64(a0, R(s0));
                            R.u64(a1, 0);
                            PES6_CALL(0x009832C0u, 0x0096F7DCu);
                        }
                        else if (entry != kTableNone)
                        {
                            uint32_t fn = 0;
                            for (const Behaviour &b : kBehaviours)
                                if (b.entry == entry)
                                    fn = b.fn;
                            R.u64(a0, R(s0));
                            PES6_CALL(fn, entry);
                        }
                    }
                }
            }
            R.u64(ra, g.read<uint64_t>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x0096F85Cu; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiRewrites()
    {
        Rewrite ai{"Pes6Ai_PlayerTick", "ai", 0x0096F290u, &aiTick, false, 400000, 20000, 64, 0, {}};
        ai.image = "game";
        ai.wholeRam = true;
        add(ai);
    }
}
