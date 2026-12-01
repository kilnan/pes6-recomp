// Phase 4, the second block of the game logic: who controls each player, once per match tick (docs/GAME_PLAYERS.md,
// docs/REWRITE.md §24). All in game.ovl (installed when the overlay is activated).
//   0xAD0A20  Pes6Players_ControlTick: the targets (+0x48 -> +0x49), the per-player preparation (0x973CA0, 0x973EC0,
//             0x96B4A0), the control of every active player (0xACFAB0, which asks 0xAD0720 for the mode), then
//             0x9B37F0 for all 23 and 0xAFBFD0
//   0xAD0720  Pes6Player_ControlMode: pad or CPU for one player -> the mode 0xACFAB0 dispatches on (0 = the player
//             of a restart, 1..8 = on pad 0..7, 9/10/11 = the CPU, with 9 = a team mate of a human)
// Written in the style of the HUD, scene and ball groups (Regs, every call through the function table, every
// backward branch a real checkpoint): each line leaves a register as the original does (REWRITE.md §1, §11).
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
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, s0 = 16, s1 = 17, spr = 29, ra = 31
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

        using game::MatchPlayer;
        using game::PadCursor;
        constexpr uint32_t kHi59 = 0x00590000u; // (lui 0x59: the address base of the match globals)

        // =============================================================================================================
        // 0xAD0720 (a0 = the player): the control mode.
        //  - ids 1 and 12 (the first player of each team: the one that takes a restart): when the ball is at its feet
        //    (0x591E4C) and the CPU does not keep it (+0x24 != 1) it is handed back (+0x24 = 2). Then the CPU, unless
        //    a cursor points at it: its pad then, and +0x24 = 0 (pad < 8) or 2. Mode 0.
        //  - the others, while the restart under way (0x591F24) is one of the eight: the jump table 0xCAB420 picks how
        //    far the pad may take it (0xCBCC62 and +0x24, then 0xA07A50, then 0x591F14 must be 0): the cursors of its
        //    team (+1) tell whether a pad drives a single player (+3 < 2 -> "1") or not ("2"); a cursor on it -> its pad
        //    (+0x47) and the mode pad + 1.
        //  - otherwise the CPU (+0x47 = 8): the two players of its side pair (0x591E4F + 2*side) or 0xA0D0F0/0x96D040
        //    decide between 11 and the "team" modes: with flow state 12 (0x9E1C90(1)) and 0xBF6280() == 0 -> 11;
        //    action class 46 -> 11; a single-player pad on its team (and +0x24 != 1, 0x591F14 == 0) -> 9; else 10.
        bool controlTargetKnown(uint32_t t) { return t == 0xAD0820u || t == 0xAD083Cu || t == 0xAD085Cu || t == 0xAD08F0u; }

        Result controlMode(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 48u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 48u) || !Guest::isPlainRam(p, sizeof(MatchPlayer)))
                return Result::Declined;
            {
                const uint8_t id = g.read<uint8_t>(p), setPiece = g.read<uint8_t>(game::kSetPiece);
                if (id != 1 && id != 12 && setPiece < 8 && !controlTargetKnown(g.read<uint32_t>(game::kControlTable + 4u * setPiece)))
                    return Result::Declined; // (a table entry the recompiled switch does not know: the original dispatches it)
            }
            R.s32(spr, sp);
            R.s32(v0, 1);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s1, R(a0));
            R.ze32(v1, g.read<uint8_t>(R.u32(a0)));
            R.u64(s0, 0);
            const uint32_t pl = R.u32(s1);
            auto cursor = [&](uint32_t i) { return game::kPadCursors + i * sizeof(PadCursor); };

            enum class At
            {
                L984,
                L9E0,
                L9A0,
                LA00,
                LA04,
                L8F0,
                L95C,
                L888
            };
            At at_;
            if (R(v1) == R(v0) || (R.s32(v0, 12), R(v1) == R(v0)))
            {
                // the first player of a team
                R.s32(v0, kHi59);
                R.ze32(v0, g.read<uint8_t>(game::kMatchFeetOwner));
                if (R(v1) == R(v0))
                {
                    R.ze32(v1, g.read<uint8_t>(pl + offsetof(MatchPlayer, controlState)));
                    R.s32(v0, 1);
                    if (R(v1) != R(v0))
                    {
                        R.s32(v0, 2);
                        g.write<uint8_t>(pl + offsetof(MatchPlayer, controlState), uint8_t(R.u32(v0)));
                    }
                }
                R.s32(v0, 8);
                R.s32(a0, kHi59);
                g.write<uint8_t>(pl + offsetof(MatchPlayer, controller), uint8_t(R.u32(v0)));
                R.u64(a1, 0);
                R.ze32(v1, g.read<uint8_t>(pl));
                R.s32(a0, R.u32(a0) + 0x2800u);
                for (;;)
                {
                    R.ze32(v0, g.read<uint8_t>(R.u32(a0) + offsetof(PadCursor, player)));
                    if (R(v1) == R(v0))
                    {
                        R.s32(v1, R.u32(a1) << 2);
                        R.s32(v0, kHi59);
                        R.s32(v1, R.u32(v1) + R.u32(a1));
                        R.s32(v0, R.u32(v0) + 0x2800u);
                        R.s32(v1, R.u32(v1) << 3);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.ze32(v0, g.read<uint8_t>(R.u32(v0)));
                        g.write<uint8_t>(pl + offsetof(MatchPlayer, controller), uint8_t(R.u32(v0)));
                        R.ze32(v0, g.read<uint8_t>(pl + offsetof(MatchPlayer, controller)));
                        R.u64(at, R.s(v0) < 8 ? 1u : 0u);
                        if (R(at) == 0u)
                        {
                            R.s32(v0, 2);
                            g.write<uint8_t>(pl + offsetof(MatchPlayer, controlState), uint8_t(R.u32(v0)));
                        }
                        else
                            g.write<uint8_t>(pl + offsetof(MatchPlayer, controlState), 0);
                        break;
                    }
                    R.s32(a1, R.u32(a1) + 1u); // (bnel's delay slot)
                    R.u64(v0, R.s(a1) < 8 ? 1u : 0u);
                    R.s32(a0, R.u32(a0) + 40u);
                    if (R(v0) == 0u)
                        break;
                    PES6_BACK(0x00AD07E0u, 0x00AD0790u);
                }
                R.u64(v0, 0);
                at_ = At::LA04;
            }
            else
            {
                at_ = At::L8F0;
                R.s32(v0, kHi59);
                R.ze32(v0, g.read<uint8_t>(game::kSetPiece));
                R.u64(at, R(v0) < 8u ? 1u : 0u);
                if (R(at) != 0u)
                {
                    R.s32(v1, 0x00CB0000u);
                    R.s32(v0, R.u32(v0) << 2);
                    R.s32(v1, R.u32(v1) + 0xFFFFB420u);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0)));
                    const uint32_t target = R.u32(v0); // (jr v0: the recompiled switch)
                    bool toCursors = false;
                    if (target == 0xAD0820u)
                    {
                        R.s32(v0, 0x00CC0000u);
                        R.ze32(v0, g.read<uint8_t>(game::kHumanRestart));
                        if (R(v0) != 0u)
                        {
                            R.ze32(v0, g.read<uint8_t>(pl + offsetof(MatchPlayer, controlState)));
                            if (R(v0) == 0u)
                                toCursors = true; // -> 0xAD083C
                        }
                    }
                    else if (target == 0xAD083Cu || target == 0xAD085Cu)
                        toCursors = true;
                    if (toCursors)
                    {
                        bool check = true;
                        if (target != 0xAD085Cu)
                        {
                            R.s32(v0, 0x00CC0000u);
                            R.ze32(v0, g.read<uint8_t>(game::kHumanRestart));
                            if (R(v0) == 0u)
                            {
                                PES6_CALL(0x00A07A50u, 0x00AD084Cu);
                                check = R(v0) == 0u;
                            }
                        }
                        if (check)
                        {
                            R.s32(v0, kHi59);
                            R.ze32(v0, g.read<uint8_t>(game::kMatchOwnerReady));
                            if (R(v0) == 0u)
                                at_ = At::L888;
                        }
                    }
                }
                if (at_ == At::L888)
                {
                    // the cursors of its team: a pad on it -> that pad; a single-player pad on the team -> s0 = 1
                    R.ze32(a3, g.read<uint8_t>(pl));
                    R.s32(t1, kHi59);
                    R.u64(t0, 0);
                    R.s32(t1, R.u32(t1) + 0x2800u);
                    R.u64(v1, 2);
                    R.u64(a0, 1);
                    R.s32(a2, 255);
                    at_ = At::L8F0;
                    for (;;)
                    {
                        R.ze32(v0, g.read<uint8_t>(R.u32(t1) + offsetof(PadCursor, pad)));
                        if (R(v0) != R(a2))
                        {
                            R.ze32(a1, g.read<uint8_t>(pl + offsetof(MatchPlayer, team)));
                            R.ze32(v0, g.read<uint8_t>(R.u32(t1) + offsetof(PadCursor, team)));
                            if (R(a1) == R(v0))
                            {
                                R.ze32(v0, g.read<uint8_t>(R.u32(t1) + offsetof(PadCursor, mode)));
                                R.u64(at, R(v0) < 2u ? 1u : 0u);
                                if (R(at) == 0u)
                                    R.u64(s0, R(v1));
                                else
                                {
                                    R.u64(v0, R(s0) & 0xFFu);
                                    if (R(v0) == 0u)
                                        R.u64(s0, R(a0));
                                }
                            }
                        }
                        R.ze32(v0, g.read<uint8_t>(R.u32(t1) + offsetof(PadCursor, player)));
                        if (R(a3) == R(v0))
                        {
                            R.s32(v1, R.u32(t0) << 2); // (beql's delay slot)
                            at_ = At::L95C;
                            break;
                        }
                        R.s32(t0, R.u32(t0) + 1u);
                        R.u64(v0, R.s(t0) < 8 ? 1u : 0u);
                        R.s32(t1, R.u32(t1) + 40u);
                        if (R(v0) == 0u)
                            break;
                        PES6_BACK(0x00AD08E4u, 0x00AD0888u);
                    }
                }
                if (at_ == At::L95C)
                {
                    R.s32(v0, kHi59);
                    R.s32(v1, R.u32(v1) + R.u32(t0));
                    R.s32(v0, R.u32(v0) + 0x2800u);
                    R.s32(v1, R.u32(v1) << 3);
                    R.s32(v1, R.u32(v0) + R.u32(v1));
                    R.ze32(v0, g.read<uint8_t>(R.u32(v1)));
                    g.write<uint8_t>(pl + offsetof(MatchPlayer, controller), uint8_t(R.u32(v0)));
                    R.ze32(v0, g.read<uint8_t>(R.u32(v1)));
                    R.s32(v0, R.u32(v0) + 1u);
                    at_ = At::LA04;
                }
                else
                {
                    // 0xAD08F0: the CPU
                    R.s32(v0, 8);
                    g.write<uint8_t>(pl + offsetof(MatchPlayer, controller), uint8_t(R.u32(v0)));
                    R.ze32(a0, g.read<uint8_t>(pl + offsetof(MatchPlayer, side)));
                    R.s32(v0, kHi59);
                    R.s32(v0, R.u32(v0) + 0x1E4Fu);
                    R.ze32(v1, g.read<uint8_t>(pl));
                    R.s32(a0, R.u32(a0) << 1);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    R.ze32(v0, g.read<uint8_t>(R.u32(v0)));
                    at_ = At::L984;
                    if (R(v1) != R(v0))
                    {
                        R.s32(v0, kHi59);
                        R.s32(v0, R.u32(v0) + 0x1E50u);
                        R.s32(v0, R.u32(v0) + R.u32(a0));
                        R.ze32(v0, g.read<uint8_t>(R.u32(v0)));
                        if (R(v1) != R(v0))
                        {
                            R.u64(a0, R(s1));
                            PES6_CALL(0x00A0D0F0u, 0x00AD0934u);
                            if (R(v0) == 0u)
                            {
                                R.u64(a0, R(s1));
                                PES6_CALL(0x0096D040u, 0x00AD0944u);
                                if (R(v0) == 0u)
                                {
                                    R.s32(v0, 11);
                                    at_ = At::LA04;
                                }
                            }
                        }
                    }
                }
            }
            if (at_ == At::L984)
            {
                R.s32(a0, 1);
                PES6_CALL(0x009E1C90u, 0x00AD0984u); // the match flow state, level 1
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(v0, 12);
                if (R(v1) == R(v0))
                {
                    PES6_CALL(0x00BF6280u, 0x00AD09E8u);
                    if (R(v0) == 0u)
                    {
                        PES6_BACK(0x00AD09F0u, 0x00AD09E0u);
                        at_ = At::L9E0;
                    }
                    else
                    {
                        R.ze32(v1, g.read<uint8_t>(pl + offsetof(MatchPlayer, actionClass))); // (b's delay slot)
                        PES6_BACK(0x00AD09F8u, 0x00AD09A0u);
                        at_ = At::L9A0;
                    }
                }
                else
                {
                    R.ze32(v1, g.read<uint8_t>(pl + offsetof(MatchPlayer, actionClass)));
                    at_ = At::L9A0;
                }
                if (at_ == At::L9A0)
                {
                    R.s32(v0, 46);
                    if (R(v1) == R(v0))
                        at_ = At::L9E0;
                    else
                    {
                        at_ = At::LA00;
                        R.u64(v0, R(s0) & 0xFFu);
                        R.s32(v1, 1);
                        if (R(v0) == R(v1))
                        {
                            R.ze32(v0, g.read<uint8_t>(pl + offsetof(MatchPlayer, controlState)));
                            if (R(v0) != R(v1))
                            {
                                R.s32(v0, kHi59);
                                R.ze32(v0, g.read<uint8_t>(game::kMatchOwnerReady));
                                if (R(v0) == 0u)
                                {
                                    R.s32(v0, 9);
                                    at_ = At::LA04;
                                }
                            }
                        }
                    }
                }
                if (at_ == At::L9E0)
                    R.s32(v0, 11);
                else if (at_ == At::LA00)
                    R.s32(v0, 10);
            }
            R.u64(ra, g.read<uint64_t>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 48u);
            c->branch_pc = 0x00AD0A10u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0xAD0A20 (pes6decomp src/overlays/game/func_00AD0A20.c): one tick of the players' control.
        Result controlTick(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 48u;
            if (!Guest::isPlainRam(sp, 48u))
                return Result::Declined;
            R.s32(spr, sp);
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0)); // (the call's delay slot)
            PES6_CALL(0x00989920u, 0x00AD0A2Cu);
            PES6_CALL(0x00BBB260u, 0x00AD0A34u);
            // players 1..21 (records 1..21 from 0x58E7F0): a target 1..22 at +0x48 is kept at +0x49
            R.s32(v1, kHi59);
            R.u64(a0, 0);
            R.s32(v1, R.u32(v1) - 6160u);
            for (;;)
            {
                R.ze32(v0, g.read<uint8_t>(R.u32(v1) + offsetof(MatchPlayer, target)));
                if (R.s(v0) > 0)
                {
                    R.u64(at, R.s(v0) < 23 ? 1u : 0u);
                    if (R(at) != 0u)
                        g.write<uint8_t>(R.u32(v1) + offsetof(MatchPlayer, targetKept), uint8_t(R.u32(v0)));
                }
                R.s32(a0, R.u32(a0) + 1u);
                R.u64(v0, R.s(a0) < 22 ? 1u : 0u);
                R.s32(v1, R.u32(v1) + 576u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00AD0A70u, 0x00AD0A48u);
            }
            PES6_CALL(0x00973CA0u, 0x00AD0A78u);
            // the same 21: 0x973EC0(player, 0) and 0x96B4A0(player)
            R.s32(s0, kHi59);
            R.u64(s1, 0);
            R.s32(s0, R.u32(s0) - 6160u);
            for (;;)
            {
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0x00973EC0u, 0x00AD0A90u);
                R.u64(a0, R(s0));
                PES6_CALL(0x0096B4A0u, 0x00AD0A98u);
                R.s32(s1, R.u32(s1) + 1u);
                R.u64(v0, R.s(s1) < 22 ? 1u : 0u);
                R.s32(s0, R.u32(s0) + 576u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00AD0AA8u, 0x00AD0A8Cu);
            }
            // all 23: the control of the active ones (their info record's +0x2C)
            R.s32(s1, kHi59);
            R.u64(s0, 0);
            R.s32(s1, R.u32(s1) - 6736u);
            for (;;)
            {
                R.s32(v0, g.read<uint32_t>(R.u32(s1) + offsetof(MatchPlayer, info)));
                R.ze32(v0, g.read<uint8_t>(R.u32(v0) + 44u));
                if (R(v0) != 0u)
                {
                    R.u64(a0, R(s1)); // (bnezl's delay slot)
                    PES6_CALL(0x00ACFAB0u, 0x00AD0B18u);
                    PES6_BACK(0x00AD0B20u, 0x00AD0AD0u); // (b back to the loop's count)
                }
                R.s32(s0, R.u32(s0) + 1u);
                R.u64(v0, R.s(s0) < 23 ? 1u : 0u);
                R.s32(s1, R.u32(s1) + 576u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00AD0AD8u, 0x00AD0ABCu);
            }
            // all 23: 0x9B37F0(player), then 0xAFBFD0
            R.s32(s1, kHi59);
            R.u64(s0, 0);
            R.s32(s1, R.u32(s1) - 6736u);
            for (;;)
            {
                R.u64(a0, R(s1));
                PES6_CALL(0x009B37F0u, 0x00AD0AECu);
                R.s32(s0, R.u32(s0) + 1u);
                R.s32(s1, R.u32(s1) + 576u);
                R.u64(v0, R.s(s0) < 23 ? 1u : 0u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00AD0B00u, 0x00AD0AECu);
            }
            PES6_CALL(0x00AFBFD0u, 0x00AD0B08u);
            R.u64(ra, g.read<uint64_t>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 48u);
            c->branch_pc = 0x00AD0B34u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x99E470 (a0 = the player): the commands of the human on its pad (+0x47 < 8), as the player's "intent".
        // The pad's virtual record 0xCB62B0 + 0x18*pad (+0 buttons now, +8 the previous ones) and the stick table
        // 0xCB6370 + 4*pad (+0 the left stick angle u16, +2 its strength), 0xCB6390 + 4*pad (+0 the right stick angle,
        // +2 strength, +3 a button byte). With 0x591DD9 > 0 the "pressed" word is cleared.
        //   +0xB4 the new buttons; +0xB0/+0xB8 now / kept (copied one way or the other by +0x40)
        //   +0xFE / +0xFC the two angles turned by the camera's quarter (0x59274A: 0 -> -0x4000, 0x8000 -> +0x4000)
        //   +0x101 / +0x100 the strengths; direction keys (+0xB0 & 0xF0) from the button byte when none and the pad's
        //   +0x591972 + 36*pad flag is 0
        // then either 0x99E7D0(player) (flow 12 with the camera at 0x4000) or the direction keys turned the same way
        // into 0x591E7C; with 0x591C09 == 5, 0xB29EE0(0x5E3810, player).
        Result padCommands(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(MatchPlayer)))
                return Result::Declined;
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.ze32(v1, g.read<uint8_t>(p + offsetof(MatchPlayer, controller)));
            R.u64(at, R.s(v1) < 8 ? 1u : 0u);
            R.u64(s0, R(a0)); // (beqz's delay slot)
            if (R(at) != 0u)
            {
                constexpr uint32_t kHiCB = 0x00CB0000u;
                R.u64(v1, R(v1) & 0xFFu);
                R.s32(a2, kHiCB);
                R.s32(a0, R.u32(v1) << 1);
                R.s32(a1, kHiCB);
                R.s32(a3, R.u32(a0) + R.u32(v1));
                R.s32(a2, R.u32(a2) + 25272u);
                R.s32(a3, R.u32(a3) << 3);
                R.s32(a1, R.u32(a1) + 25264u);
                R.s32(a2, R.u32(a2) + R.u32(a3));
                R.s32(a1, R.u32(a1) + R.u32(a3));
                R.u64(a0, R.s(v1) < 8 ? 1u : 0u);
                R.s32(t1, g.read<uint32_t>(R.u32(a1)));
                R.s32(t0, g.read<uint32_t>(R.u32(a2))); // (bnez's delay slot)
                // four reads from the pad's stick records, each "0 when pad >= 8"
                auto stickRead = [&](uint32_t lo, bool half, int sizeReg) {
                    R.u64(a0, R.s(v1) < 8 ? 1u : 0u);
                    if (R(a0) == 0u)
                    {
                        R.u64(a0, 0);
                        return;
                    }
                    R.u64(sizeReg, R(v1) & 0xFFu);
                    R.s32(a0, kHiCB);
                    R.s32(a0, R.u32(a0) + lo);
                    R.s32(sizeReg, R.u32(sizeReg) << 2);
                    R.s32(a0, R.u32(a0) + R.u32(sizeReg));
                    R.ze32(a0, half ? g.read<uint16_t>(R.u32(a0)) : g.read<uint8_t>(R.u32(a0)));
                };
                // 0xCB6393 + 4*pad (computed with a1 = pad*4, in the first slot)
                if (R(a0) == 0u)
                    R.u64(a0, 0);
                else
                {
                    R.s32(a0, kHiCB);
                    R.s32(a1, R.u32(v1) << 2);
                    R.s32(a0, R.u32(a0) + 25491u);
                    R.s32(a0, R.u32(a0) + R.u32(a1));
                    R.ze32(a0, g.read<uint8_t>(R.u32(a0)));
                }
                R.u64(a1, R(a0) & 0xFFu);
                stickRead(25488u, true, a2); // 0xCB6390: the right stick angle
                R.u64(a3, R(a0) & 0xFFFFu);
                stickRead(25490u, false, a2); // 0xCB6392: its strength
                R.u64(a2, R(a0) & 0xFFu);
                stickRead(25456u, true, t2); // 0xCB6370: the left stick angle
                R.u64(t2, R.s(v1) < 8 ? 1u : 0u);
                R.u64(a0, R(a0) & 0xFFFFu); // (bnez's delay slot)
                if (R(t2) == 0u)
                    R.u64(v1, 0);
                else
                {
                    R.u64(t2, R(v1) & 0xFFu);
                    R.s32(v1, kHiCB);
                    R.s32(t2, R.u32(t2) << 2);
                    R.s32(v1, R.u32(v1) + 25458u);
                    R.s32(v1, R.u32(v1) + R.u32(t2));
                    R.ze32(v1, g.read<uint8_t>(R.u32(v1))); // 0xCB6372: its strength
                }
                R.s32(t2, kHi59);
                R.ze32(t2, g.read<uint8_t>(0x00591DD9u));
                const bool clearNew = !(R.s(t2) <= 0);
                R.u64(v1, R(v1) & 0xFFu); // (blez's delay slot)
                if (clearNew)
                    R.u64(t1, 0); // (b's delay slot)
                // 0x99E790
                R.ze32(t2, g.read<uint8_t>(p + 0x40u));
                if (R(t2) == 0u)
                {
                    PES6_BACK(0x0099E794u, 0x0099E5C0u);
                    g.write<uint32_t>(p + 0xB0u, R.u32(t0));
                    R.s32(t0, g.read<uint32_t>(p + 0xB0u));
                    g.write<uint32_t>(p + 0xB8u, R.u32(t0));
                }
                else
                {
                    R.s32(t0, g.read<uint32_t>(p + 0xB8u)); // (b's delay slot)
                    PES6_BACK(0x0099E79Cu, 0x0099E5B8u);
                    g.write<uint32_t>(p + 0xB0u, R.u32(t0));
                }
                g.write<uint32_t>(p + 0xB4u, R.u32(t1));
                // the two angles turned by the camera's quarter
                R.u64(t0, 0x8000u);
                R.u64(t1, R(a3) & 0xFFFFu);
                R.s32(a3, kHi59);
                R.ze32(a3, g.read<uint16_t>(0x0059274Au));
                if (R(a3) == R(t0))
                {
                    R.s32(a3, R.u32(t1) + 16384u);
                    R.u64(t1, R(a3) & 0xFFFFu);
                    g.write<uint16_t>(p + 0xFEu, uint16_t(R.u32(t1)));
                }
                else if (R(a3) == 0u)
                {
                    R.s32(a3, R.u32(t1) - 16384u);
                    R.u64(t1, R(a3) & 0xFFFFu);
                    g.write<uint16_t>(p + 0xFEu, uint16_t(R.u32(t1)));
                }
                else
                    g.write<uint16_t>(p + 0xFEu, uint16_t(R.u32(t1)));
                R.u64(a3, R(a0) & 0xFFFFu);
                g.write<uint8_t>(p + 0x101u, uint8_t(R.u32(a2)));
                R.s32(a0, kHi59);
                R.ze32(a2, g.read<uint16_t>(0x0059274Au));
                R.u64(a0, 0x8000u);
                if (R(a2) == R(a0))
                {
                    R.s32(a0, R.u32(a3) + 16384u);
                    R.u64(a3, R(a0) & 0xFFFFu);
                    g.write<uint16_t>(p + 0xFCu, uint16_t(R.u32(a3)));
                }
                else if (R(a2) == 0u)
                {
                    R.s32(a0, R.u32(a3) - 16384u);
                    R.u64(a3, R(a0) & 0xFFFFu);
                    g.write<uint16_t>(p + 0xFCu, uint16_t(R.u32(a3)));
                }
                else
                    g.write<uint16_t>(p + 0xFCu, uint16_t(R.u32(a3)));
                g.write<uint8_t>(p + 0x100u, uint8_t(R.u32(v1)));
                // the direction keys from the button byte when there are none
                R.s32(v1, g.read<uint32_t>(p + 0xB0u));
                R.u64(v1, R(v1) & 0xF0u);
                R.u64(a3, R(v1) & 0xFFFFu);
                if (R(a3) == 0u)
                {
                    R.ze32(a2, g.read<uint8_t>(p + offsetof(MatchPlayer, controller)));
                    R.u64(v1, R.s(a2) < 8 ? 1u : 0u);
                    if (R(v1) == 0u)
                        R.u64(v1, 0);
                    else
                    {
                        R.s32(a0, R.u32(a2) << 3);
                        R.s32(v1, kHi59);
                        R.s32(a0, R.u32(a0) + R.u32(a2));
                        R.s32(v1, R.u32(v1) + 6514u);
                        R.s32(a0, R.u32(a0) << 2);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        R.ze32(v1, g.read<uint8_t>(R.u32(v1)));
                    }
                    if (R(v1) == 0u)
                    {
                        R.s32(v1, g.read<uint32_t>(p + 0xB0u));
                        R.u64(a0, R(a1) & 0xFFu);
                        R.u64(a0, R(a0) & 0xF0u);
                        R.u64(a3, R(a0) & 0xFFFFu);
                        R.u64(v1, R(v1) | R(a3));
                        g.write<uint32_t>(p + 0xB0u, R.u32(v1));
                    }
                }
                R.s32(v1, kHi59);
                R.s32(a0, 12);
                R.ze32(v1, g.read<uint8_t>(0x00592743u));
                bool special = false;
                if (R(v1) == R(a0))
                {
                    R.s32(v1, kHi59);
                    R.s32(a0, 16384);
                    R.ze32(v1, g.read<uint16_t>(0x0059274Au));
                    special = R(v1) == R(a0);
                }
                if (special)
                {
                    R.u64(a0, R(s0)); // (the call's delay slot)
                    PES6_CALL(0x0099E7D0u, 0x0099E6E8u);
                }
                else
                {
                    R.u64(a0, R(a3) & 0xFFFFu);
                    R.s32(v1, kHi59);
                    R.u64(a1, R(a0) & 0xF0u);
                    R.ze32(a0, g.read<uint16_t>(0x0059274Au));
                    R.u64(v1, 0x8000u);
                    const bool half = R(a0) == R(v1);
                    R.u64(a1, R(a1) & 0xFFu); // (beq's delay slot)
                    if (half)
                    {
                        R.u64(v1, R(a1) & 0xFFu);
                        R.u64(a0, R(v1) & 0xE0u);
                        R.u64(v1, R(v1) & 0x10u);
                        R.s32(a0, uint32_t(int32_t(R.u32(a0)) >> 1));
                        R.s32(v1, R.u32(v1) << 3);
                        R.u64(v1, R(a0) | R(v1));
                        R.u64(v1, R(v1) & 0xFFu);
                    }
                    else if (R(a0) == 0u)
                    {
                        R.u64(v1, R(a1) & 0xFFu);
                        R.u64(a0, R(v1) & 0x70u);
                        R.u64(v1, R(v1) & 0x80u);
                        R.s32(a0, R.u32(a0) << 1);
                        R.s32(v1, uint32_t(int32_t(R.u32(v1)) >> 3));
                        R.u64(v1, R(a0) | R(v1));
                        R.u64(v1, R(v1) & 0xFFu);
                    }
                    else
                        R.u64(v1, R(a1) & 0xFFu);
                    R.u64(a0, R(v1) & 0xFFu);
                    R.s32(v1, kHi59);
                    g.write<uint32_t>(0x00591E7Cu, R.u32(a0));
                }
                R.s32(v1, kHi59);
                R.s32(a0, 5);
                R.ze32(v1, g.read<uint8_t>(0x00591C09u));
                if (R(v1) == R(a0))
                {
                    R.s32(a0, 0x005E0000u);
                    R.u64(a1, R(s0));
                    R.s32(a0, R.u32(a0) + 14352u); // (the call's delay slot)
                    PES6_CALL(0x00B29EE0u, 0x0099E7ACu);
                    PES6_BACK(0x0099E7B4u, 0x0099E788u);
                }
            }
            R.u64(ra, g.read<uint64_t>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x0099E7C4u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlayerRewrites()
    {
        // resumable, whole RAM (their callees: the action state machine 0xACFAB0, the AI, the overlay's helpers)
        Rewrite mode{"Pes6Player_ControlMode", "players", 0x00AD0720u, &controlMode, false, 400, 64, 64, 1u << 2, {}};
        mode.image = "game";
        mode.wholeRam = true;
        add(mode);
        // a tick of all 23 costs far more than the fast window: checked with PES6_REWRITE_VERIFY_WINDOW=1
        Rewrite tick{"Pes6Players_ControlTick", "players", 0x00AD0A20u, &controlTick, false, 400000, 20000, 64, 0, {}};
        tick.image = "game";
        tick.wholeRam = true;
        add(tick);
        Rewrite pad{"Pes6Player_PadCommands", "players", 0x0099E470u, &padCommands, false, 400, 64, 64, 0, {}};
        pad.image = "game";
        pad.wholeRam = true;
        add(pad);
    }
}
