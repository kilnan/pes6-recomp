// Group s10: small match-overlay functions written by hand (docs/REWRITE.md §4): the HUD's pending refresh, the match
// flow's sequence test, the score difference, the tracking record, squad counting and three AI behaviours. Hex offsets. Each function keeps the original's register and stack
// footprint (the scratch registers at the return, the frame bytes below sp, the emulated cycles) and calls the game's
// own functions through the table.
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Integer register access with the R5900 rules: the setters keep the upper 64 bits of the 128-bit register.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.xx.s: the condition goes to bit 23 of FCR31 (the bc1t/bc1f that follow read it)
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The frame of a function with a stack frame: ra as 8 bytes at raOffset, the saved registers and floats above
        // them (none in the small functions of this group). Entry writes the frame, the return restores it.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            // ld ra, the saved registers, sp += size, jr ra (the jr's address is jrPc)
            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A call of a game function through the table: the call site is the jal's address (ra = site + 8). A stop of
        // the scheduler at the call returns Resumed: the original continues at the delay slot's successor.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // A backward branch of the original (site = the branch, head = its target): the cycles so far are charged and it is
        // a checkpoint; Resumed when the scheduler stops there.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Hud_RefreshComponent20IfDirty (0xC7BFF0). The HUD sets a pending-refresh flag (gp-19220) when the
        // component 20 (Pes6Hud_UpdateComponent20, 0xC7C440) needs an update. The flag is always cleared here, and the
        // refresh runs only when it was set. Both the clear and the test happen in the original's order: the flag is
        // read into v1 first, the clear is the branch's delay slot.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kComponent20Refresh = 0xC7C440;
        constexpr int32_t kRefreshPendingOffset = -19220; // gp-19220: 1 = refresh pending
        constexpr int32_t kRefreshPendingClear = -19224;  // gp-19224: cleared every call

        Result refreshComponent20IfDirty(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // 16-byte frame: ra at sp+0 (no saved registers)
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;

            // v1 = the pending flag (lw, sign extended into v1)
            r.s32(v1, g.read<uint32_t>(r.u32(gp) + kRefreshPendingOffset));
            // the delay slot clears the flag whichever way the branch goes
            g.write<uint32_t>(r.u32(gp) + kRefreshPendingClear, 0);
            if (r(v1) != 0)
                PES6_CALL(kComponent20Refresh, 0xC7C004); // jal from 0xC7C004, returns to 0xC7C00C

            // the return path: ld ra, sp += 16, jr ra
            return frame.restoreAndReturn(0xC7C010);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6MatchFlow_IsSequenceMode1 (0xBD9570). True when the match flow's level-1 state (0x9E1C90(1), the byte at
        // 0xCBBDE1) is 12 and its submode (0xBF6280(), the byte at 0xCBD750) is 1. The result is 0 or 1 in v0; the
        // comparisons are 64-bit, as the registers are.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kFlowLevelState = 0x9E1C90;
        constexpr uint32_t kFlowSubmode = 0xBF6280;
        constexpr uint64_t kSequenceState12 = 12;

        Result isSequenceMode1(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;

            // state of level 1: a0 = 1 going in, the byte comes back in v0
            r.s32(a0, 1);
            PES6_CALL(kFlowLevelState, 0xBD9578);
            r.u64(v1, r(v0) & 0xFF); // andi v1, v0, 0xff
            r.u64(v0, kSequenceState12);
            if (r(v1) == r(v0))
            {
                // state 12: the submode decides
                PES6_CALL(kFlowSubmode, 0xBD9598);
                r.s32(v1, 1);
                if (r(v0) != r(v1))
                    r.u64(v0, 0); // not submode 1
                else
                    r.u64(v0, r(v1)); // submode 1: the result is 1
            }
            else
            {
                r.u64(v0, 0); // not state 12
            }
            return frame.restoreAndReturn(0xBD95B4);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_ComputeScoreDifference (0xBDBD60). Signed score difference of a side against the opposing side
        // (side ^ 1). Two variants, chosen by the flags in a1, a2, a3, t0, t1:
        //  - plain (the default): GetTeamScore(side, 1) - GetTeamScore(other, 1), each total with its extra part;
        //  - split (a1, a2, a3 all set, and t1 clear or t0 set): each side's score (GetTeamScore(., 0)) and extra part
        //    (0x2928B0) separately. When the difference is 0, it is replaced by a weighted one: for side != 0 the
        //    side's extra and score weigh 1 and 2, the other side's extra and score weigh 2 and 1; for side 0 the
        //    weights are the other way round.
        // The weighted sum is done with mult/maddu as the original (32-bit wrap, sign-extended into v0).
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kGetTeamScore = 0x2BE490; // (team, withExtra)
        constexpr uint32_t kTeamExtra = 0x2928B0;    // the extra score component of a team

        // sign extension of the low 16 bits (dsll32 16 + dsra32 16)
        inline uint64_t sext16(uint64_t v) { return uint64_t(int64_t(int16_t(uint16_t(v)))); }

        Result computeScoreDifference(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // 80-byte frame: s0..s3 at the base, ra at +64
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s3, r(a0)); // the side, kept for the whole function

            const bool split = r(a1) && r(a2) && r(a3) && (r(t1) == 0 || r(t0) != 0);
            if (!split)
            {
                // plain: the first total of the side (its extra part included)
                r.u64(a0, r(s3) & 0xFF);
                r.s32(a1, 1);
                PES6_CALL(kGetTeamScore, 0xBDBDA4);
                r.u64(s0, sext16(r(v0)));

                // the other side's total
                r.u64(v1, r(s3) ^ 1);
                r.u64(a0, r(v1) & 0xFF);
                r.s32(a1, 1);
                PES6_CALL(kGetTeamScore, 0xBDBDBC);
                r.s32(v0, r.u32(s0) - uint32_t(sext16(r(v0))));
                return frame.restoreAndReturn(0xBDBE90);
            }

            // split: the side's extra part, then its score without the extra part
            r.u64(a0, r(s3));
            PES6_CALL(kTeamExtra, 0xBDBDD8);
            r.u64(s2, sext16(r(v0)));             // extra of the side
            r.u64(a0, r(s3) & 0xFF);
            r.u64(a1, 0);
            PES6_CALL(kGetTeamScore, 0xBDBDEC);
            r.u64(s1, sext16(r(v0)));             // score of the side

            // the other side: its extra part, then its score
            r.u64(a0, r(s3) ^ 1);
            PES6_CALL(kTeamExtra, 0xBDBDFC);
            r.u64(s0, sext16(r(v0)));             // extra of the other side
            r.u64(a1, 0);
            r.u64(v0, r(s3) ^ 1);
            r.u64(a0, r(v0) & 0xFF);
            PES6_CALL(kGetTeamScore, 0xBDBE14);
            r.u64(a3, sext16(r(v0)));             // score of the other side

            // plain difference of the two totals
            r.s32(v1, r.u32(s2) + r.u32(s1));     // side: extra + score
            r.s32(v0, r.u32(s0) + r.u32(a3));     // other side: extra + score
            r.s32(v0, r.u32(v1) - r.u32(v0));
            if (r(v0) != 0)
                return frame.restoreAndReturn(0xBDBE90);

            // tie: the weighted difference. Weights from the side (movn on s3), for the side's extra, the side's score,
            // the other's extra and the other's score: side != 0 gives (1, 2, 2, 1), side 0 gives (2, 1, 1, 2)
            r.s32(v0, 1);
            r.s32(a2, 2);
            r.u64(a0, r(v0));
            r.u64(v1, r(v0));
            r.u64(a1, r(a2));
            if (r(s3) != 0)
            {
                r.u64(a0, r(a2));
                r.u64(v1, r(a2));
                r.u64(a1, r(v0));
                r.u64(a2, r(v0));
            }
            // mult v0, s2, a2; maddu v1, s1, v1; mult1 v0, s0, a0; maddu1 v0, a3, a1; subu v0, v1, v0
            const uint32_t sideWeighted = r.u32(s2) * r.u32(a2) + r.u32(s1) * r.u32(v1);
            r.s32(v1, sideWeighted);
            const uint32_t otherWeighted = r.u32(s0) * r.u32(a0) + r.u32(a3) * r.u32(a1);
            r.s32(v0, otherWeighted);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            // the backward branch to 0xBDBDD0 (b 0xBDBE80) is a checkpoint
            PES6_BACK(0xBDBE74, 0xBDBDD0);
            return frame.restoreAndReturn(0xBDBE90);
        }

        // trunc.w.s f, then mfc1 into dst: the integer bits stay in the FPU register and in the integer register
        void truncate(Regs r, int dst, int fp, float value)
        {
            const int32_t n = ps2::truncToInt(value);
            r.c->f[fp] = std::bit_cast<float>(n);
            r.s32(dst, uint32_t(n));
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Player_UpdateTrackingRecord (0xB3AAC0). The argument is an entry of the tracking table: +0 the player X,
        // +4 his tracking record R. X's zone byte goes to R+78 (0xB3BF40, from X's position). The tracked player O is the
        // slot picked by the current index byte (0xBF6270 -> 0xB2A420). R gets two numbers about X and O:
        //  - R+56 the planar distance from X to O (sqrt of the squares of the x and z differences, truncated);
        //  - R+60 the angle between the bearing from X to O and O's own bearing to his aim point (aimX/aimZ at
        //    O+108/O+112), as the signed heading difference 0x9B3070.
        // The FPU values follow the original's order (sub.s, mula.s, madd.s, the sqrt call, trunc.w.s), and the ACC holds
        // the square of the first difference, as mula.s leaves it.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kTrackingSlotIndex = 0xBF6270;  // a byte, the slot index
        constexpr uint32_t kTrackingSlot = 0xB2A420;       // slot address of an index (23 slots of 8 bytes)
        constexpr uint32_t kPlayerZone = 0xB3BF40;
        constexpr uint32_t kAngleTo = 0x9B3480;            // bearing of an actor toward a point (actor, x, z)
        constexpr uint32_t kSqrt = 0x1CD9E0;
        constexpr uint32_t kBearingBetween = 0x9B33F0;     // the integer bearing from a0 to a1
        constexpr uint32_t kHeadingDifference = 0x9B3070;  // signed heading difference of two bearings

        Result updateTrackingRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s0, r(a0)); // the tracking entry, kept for the function
            PES6_CALL(kTrackingSlotIndex, 0xB3AAD4);
            r.u64(a0, r(v0));
            PES6_CALL(kTrackingSlot, 0xB3AADC);
            r.u64(s1, r(v0)); // the tracked player's slot

            // the zone of X into its record
            r.u64(a0, r(s0));
            PES6_CALL(kPlayerZone, 0xB3AAE8);
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 4)); // R
            g.write<uint8_t>(r.u32(v1) + 78, uint8_t(r(v0)));

            // the bearing from O to his aim point (O+108, O+112)
            r.s32(a0, g.read<uint32_t>(r.u32(s1))); // O
            f[13] = g.read<float>(r.u32(a0) + 112); // aimZ
            f[12] = g.read<float>(r.u32(a0) + 108); // aimX
            PES6_CALL(kAngleTo, 0xB3AB00);
            r.u64(s2, r(v0) & 0xFFFF);

            // the distance between X and O (x at +224, z at +232)
            r.s32(v1, g.read<uint32_t>(r.u32(s0))); // X
            r.s32(v0, g.read<uint32_t>(r.u32(s1))); // O
            f[1] = g.read<float>(r.u32(v1) + 232);
            f[0] = g.read<float>(r.u32(v0) + 232);
            f[3] = g.read<float>(r.u32(v1) + 224);
            f[2] = g.read<float>(r.u32(v0) + 224);
            f[0] = ps2::sub(f[1], f[0]); // dz
            f[2] = ps2::sub(f[3], f[2]); // dx
            c->f_acc = ps2::mul(f[0], f[0]); // mula.s: ACC = dz * dz
            f[12] = ps2::add(c->f_acc, ps2::mul(f[2], f[2])); // madd.s: dz^2 + dx^2
            PES6_CALL(kSqrt, 0xB3AB30);
            truncate(r, v1, 0, f[0]);
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 4)); // R
            g.write<uint32_t>(r.u32(v0) + 56, r.u32(v1)); // distance

            // the bearing from X to O, and the heading difference to the bearing of O's aim
            r.s32(a0, g.read<uint32_t>(r.u32(s0))); // X
            r.s32(a1, g.read<uint32_t>(r.u32(s1))); // O
            PES6_CALL(kBearingBetween, 0xB3AB50);
            r.u64(a1, r(s2));
            r.u64(a0, r(v0) & 0xFFFF);
            PES6_CALL(kHeadingDifference, 0xB3AB5C);
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 4)); // R
            g.write<uint16_t>(r.u32(v1) + 60, uint16_t(r(v0)));

            return frame.restoreAndReturn(0xB3AB7C);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_CountSquadPlayersPassing (0x98F8D0). Counts the players of one side that pass a test. The side's
        // eleven actors are consecutive slots of the actor table (0x58E5B0, 576 bytes each): the first slot is
        // 11 * side (byte) modulo 23, plus one (slots 1..23). Each actor is first checked with the strict roster test
        // (0xBDB8B0); an active one is passed to 0x98F0C0 together with a1, and each success adds one.
        // The result is the count in v0 (a byte).
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kMatchActors = 0x58E5B0;
        constexpr uint32_t kActorStride = 576;
        constexpr uint32_t kStrictRosterTest = 0xBDB8B0;  // an actor is active and in a squad (strict)
        constexpr uint32_t kActorPassesTest = 0x98F0C0;   // the test for an active actor (actor, argument)

        Result countSquadPlayersPassing(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // 80-byte frame: s0..s3 at the base, ra at +64
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(a0, r(a0) & 0xFF);
            r.u64(s2, r(a1));  // the test's argument
            r.u64(s1, 0);      // the count

            // slot = 11 * side, modulo 23 (remainder), plus one; the sentinel value 255 selects slot 1
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            r.s32(a0, r.u32(v1) + r.u32(a0));  // a0 = 11 * side
            r.s32(v1, r.u32(a0) + 1);
            r.u64(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
            }
            else
            {
                r.s32(v0, 23);
                r.s32(v0, r.u32(a0) % 23); // div + mfhi: the remainder
                r.s32(a0, r.u32(v0) + 1);
            }

            // the first actor of the side's eleven
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) + r.u32(a0)); // 9 * slot
            r.s32(v1, r.u32(v1) << 6);        // 576 * slot
            r.s32(v0, kMatchActors);
            r.s32(s3, r.u32(v0) + r.u32(v1));
            r.u64(s0, 0);

            for (;;)
            {
                // the strict roster test of this actor
                r.u64(a0, r(s3));
                PES6_CALL(kStrictRosterTest, 0x98F944);
                if (r(v0) != 0)
                {
                    // an active actor: the test decides whether it counts
                    r.u64(a0, r(s3));
                    r.u64(a1, r(s2));
                    PES6_CALL(kActorPassesTest, 0x98F970);
                    if (r(v0) == 0)
                    {
                        PES6_BACK(0x98F978, 0x98F958); // beqz back to the next actor
                    }
                    else
                    {
                        r.u64(s1, r(s1) + 1);          // the count
                        PES6_BACK(0x98F980, 0x98F958); // b back to the next actor
                    }
                }

                // next actor: 11 in all
                r.u64(s0, r(s0) + 1);
                r.u64(v0, r.s(s0) < 11);
                r.s32(s3, r.u32(s3) + kActorStride); // the delay slot of the loop's branch
                if (r(v0) == 0)
                    break;
                PES6_BACK(0x98F960, 0x98F944);
            }

            // result: the count as a byte
            r.u64(v0, r(s1) & 0xFF);
            return frame.restoreAndReturn(0x98F99C);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_BallLineRun (0xC67AE0), the AI behaviour of decision 10 (table 0xCA9DF0). The player p (a0) acts when
        // his kind byte (+0) is the one the decision code keeps at 0xCB5302; otherwise 0xC6A440 handles him.
        // Then, if the game flags 0x591E4C and 0xCB5397 are set, 0xC5FC80 and 0x915200 accept him, and his speed
        // (halfword +20) against the ball's trajectory sample (ball +16 and +24) puts him on the ball's side: when the
        // ball moves away from him (the signs of the ball's +24 and his z agree) and he is nearer the ball's line than
        // the ball is, 0xC23600 runs. Either way the default step 0xC67C00 (mode 1) closes the function.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kAiKindByte = 0xCB5302;
        constexpr uint32_t kAiOtherHandler = 0xC6A440;
        constexpr uint32_t kAiAcceptA = 0xC5FC80;
        constexpr uint32_t kAiAcceptB = 0x915200;
        constexpr uint32_t kAiBallLineRun = 0xC23600;
        constexpr uint32_t kAiDefaultStep = 0xC67C00;
        constexpr uint32_t kAiFlagA = 0x591E4C;
        constexpr uint32_t kAiFlagB = 0xCB5397;

        Result ballLineRun(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s0, r(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(a0)));       // lbu: the player's kind (+0)
            r.u64(v0, g.read<uint8_t>(kAiKindByte));     // lbu: the kind the decision keeps
            if (r(v0) != r(v1))
            {
                // another kind of player: the other handler, then return
                PES6_CALL(kAiOtherHandler, 0xC67BDC);
                return frame.restoreAndReturn(0xC67BEC);
            }

            PES6_CALL(kAiAcceptA, 0xC67B00);
            if (r(v0) != 0)
                return frame.restoreAndReturn(0xC67BEC);

            // the flags and the acceptance test of 0x915200
            r.u64(v0, g.read<uint8_t>(kAiFlagA));
            if (r(v0) == 0)
                goto defaultStep;
            r.u64(v0, g.read<uint8_t>(kAiFlagB));
            if (r(v0) == 0)
                goto defaultStep;
            r.u64(a0, r(s0));
            PES6_CALL(kAiAcceptB, 0xC67B30);
            if (r(v0) == 0)
                goto defaultStep;

            {
                // speed (signed halfword +20) times the ball's sample +16, against the player's x (+224)
                r.s32(v1, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(s0) + 20)))));
                f[0] = g.read<float>(r.u32(s0) + 224);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252)); // the ball
                f[2] = ps2::fromInt(int32_t(r.u32(v1)));
                f[1] = g.read<float>(r.u32(v0) + 16);
                f[1] = ps2::mul(f[2], f[1]);
                f[0] = ps2::mul(f[0], f[2]);
                if (!r.compare(FPU_C_LT_S(f[1], f[0])))
                    goto defaultStep;

                // the ball's +24 sample: its sign (-1 or 1) in v1, the player's z sign (+232) in v0
                f[1] = g.read<float>(r.u32(v0) + 24);
                f[0] = 0.0f;
                r.s32(v1, r.compare(FPU_C_LT_S(f[1], f[0])) ? uint32_t(-1) : 1u);
                f[2] = g.read<float>(r.u32(s0) + 232);
                f[0] = 0.0f;
                r.s32(v0, r.compare(FPU_C_LT_S(f[2], f[0])) ? uint32_t(-1) : 1u);
                if (r(v0) != r(v1))
                    goto defaultStep;

                // the player's |z| below the ball's |+24| sample: the line run
                f[2] = FPU_ABS_S(f[2]);
                f[0] = FPU_ABS_S(f[1]);
                if (!r.compare(FPU_C_LT_S(f[2], f[0])))
                    goto defaultStep;
                r.u64(a0, r(s0));
                PES6_CALL(kAiBallLineRun, 0xC67BC0);
            }

        defaultStep:
            // the default step of the behaviour, mode 1
            r.u64(a0, r(s0));
            r.s32(a1, 1);
            PES6_CALL(kAiDefaultStep, 0xC67BCC);
            return frame.restoreAndReturn(0xC67BEC);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_FacingRecoveryBehaviour (0xC666C0), the AI behaviour of decision 14 (table 0xCA9DF0). The player p (a0)
        // keeps a state byte at +478 (0 = not started, 1 = running) and a countdown byte at +526. A started behaviour
        // resets its flags and counts down; in the running state it turns to face the target only when his facing
        // (u16 +38, against the heading u16 +288 through 0x9B3070) is more than a quarter turn away, the planar distance
        // to the point given by 0x591E4C's table (0x9B33A0) is large enough, and the player is in the state 4 with
        // 0x591E4C clear; then it sets bits 0x200 of the two words +176/+180. Otherwise the common tail runs
        // (0xA0DD50, then 0xA07B40 when it accepts), and 0xC6A440 handles the player when nothing else does.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kAiPrepare = 0x90BA30;
        constexpr uint32_t kAiRunSection = 0x970590;
        constexpr uint32_t kAiHeadingDifference = 0x9B3070;
        constexpr uint32_t kAiDistanceSqToPoint = 0x9B33A0;
        constexpr uint32_t kAiTailAccept = 0xA0DD50;
        constexpr uint32_t kAiTailCheck = 0xA07B40;
        constexpr uint32_t kAiLastResort = 0xC6A440;

        Result facingRecoveryBehaviour(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s0, r(a0));
            PES6_CALL(kAiPrepare, 0xC666CC);
            r.s32(v0, 4);
            g.write<uint8_t>(r.u32(s0) + 513, uint8_t(r(v0))); // the behaviour's kind: 4

            // not started: set the state to running, clear the countdowns, then count down
            r.u64(v0, g.read<uint8_t>(r.u32(s0) + 478));
            if (r(v0) == 0)
            {
                r.s32(v0, 1);
                g.write<uint8_t>(r.u32(s0) + 478, uint8_t(r(v0)));
                g.write<uint8_t>(r.u32(s0) + 527, 0);
                g.write<uint8_t>(r.u32(s0) + 528, 0);
                g.write<uint8_t>(r.u32(s0) + 526, 0); // the delay slot; v0 stays 1
                PES6_BACK(0xC667DC, 0xC666E8);
            }

            // countdown: one step while it is above zero
            r.u64(v0, g.read<uint8_t>(r.u32(s0) + 526));
            if (int64_t(r(v0)) > 0)
            {
                r.s32(v0, r.u32(v0) - 1);
                g.write<uint8_t>(r.u32(s0) + 526, uint8_t(r(v0)));
            }

            // running (state 1) or not
            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 478));
            r.s32(v0, 1);
            if (r(v1) != r(v0))
            {
                PES6_BACK(0xC667F4, 0xC6679C); // b to the common tail
                goto tail;
            }
            PES6_BACK(0xC667EC, 0xC66700);

            // running: 0x970590 first (its result is not used), then the turn test
            r.u64(a0, r(s0));
            PES6_CALL(kAiRunSection, 0xC66700);
            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 22));
            r.s32(v0, 4);
            if (r(v1) != r(v0))
                goto tail;
            r.s32(v0, g.read<uint8_t>(0x591E4C));
            if (r(v0) != 0)
                goto tail;

            // facing: the heading difference of the player's u16 +38 and +288 must exceed 0x4000 (a quarter turn)
            r.u64(a1, g.read<uint16_t>(r.u32(s0) + 288));
            r.u64(a0, g.read<uint16_t>(r.u32(s0) + 38));
            PES6_CALL(kAiHeadingDifference, 0xC6672C);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, int64_t(r(v0)) < 16385);
            if (r(at) != 0)
                goto tail;

            // distance: the sample of 0xCB5324 times 0x46526400 (the threshold), truncated, as the point's x
            r.s32(v0, 0xCB0000);
            r.s32(v1, 0x46526400);
            f[0] = g.read<float>(r.u32(v0) + 21284);
            f[1] = std::bit_cast<float>(r.u32(v1));
            r.u64(a0, r(s0));
            f[0] = ps2::mul(f[1], f[0]);
            truncate(r, a1, 0, f[0]);
            r.u64(a2, 0);
            PES6_CALL(kAiDistanceSqToPoint, 0xC66768);
            r.s32(at, 0x1440001);
            r.u64(at, r(v0) < r(at)); // sltu: near the point, no flags
            if (r(at) != 0)
                goto tail;

            // far enough and turned away: the two flags
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 176));
            g.write<uint32_t>(r.u32(s0) + 176, r.u32(v0) | 0x200u);
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 180));
            g.write<uint32_t>(r.u32(s0) + 180, r.u32(v0) | 0x200u);

        tail:
            // the common tail: 0xA0DD50 accepts, then 0xA07B40 checks; otherwise the last resort
            r.u64(a0, r(s0));
            PES6_CALL(kAiTailAccept, 0xC6679C);
            if (r(v0) != 0)
            {
                PES6_CALL(kAiTailCheck, 0xC667AC);
                if (r(v0) != 0)
                    return frame.restoreAndReturn(0xC66804);
            }
            r.u64(a0, r(s0));
            PES6_CALL(kAiLastResort, 0xC667BC);
            return frame.restoreAndReturn(0xC66804);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_PickGroundBallTarget (0xB075A0). a1 = a sample index of the ball's trajectory (ball +0x7FC, floats).
        // A ball above -56.0 at that sample gives the sentinel 799. Otherwise the function copies the seven u16 candidate
        // targets of table 0xC9A3E0 into its frame (sp+112), and for each candidate k (0..6) it looks up a zone byte
        // from the player's two cells (+17, +18; a 2-D table at 0x592980 with a stride of 840 and 26880 bytes, +128),
        // asks 0x288670 about that zone (accepted when >= 80, except the candidate 3, which is skipped when refused),
        // and measures the candidate with 0x9B3500 and the height gap between the ball's reference (0x591E70) and the
        // sample. A gap of zero or of candidates 0 and 3 is penalised by 16. The smallest gap wins (255 = none yet);
        // the result is that candidate's u16.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kCandidateTable = 0xC9A3E0;     // 16 bytes: the candidate u16 values
        constexpr uint32_t kZoneGrid = 0x592980;           // zone bytes, +128 offset
        constexpr uint32_t kZoneScore = 0x288670;          // (zone & 0x7F) -> score, accepted when >= 80
        constexpr uint32_t kCandidateCost = 0x9B3500;      // (player, candidate, 0)
        constexpr uint32_t kHeightReference = 0x591E70;    // float: the reference height
        constexpr uint32_t kGroundLevel = 0xC2600000u;     // -56.0f

        Result pickGroundBallTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            // 128-byte frame: s0..s5 at the base, ra at +96; the candidates at +112
            Frame frame{g, 128, 96, 6, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = g.sp();

            // the candidate table into the frame: 4 pairs of halfwords (the loop's branch is its checkpoint)
            r.u64(s4, r(a0));
            r.s32(a3, kCandidateTable);
            r.s32(a2, sp + 112);
            r.s32(a0, 4);
            for (;;)
            {
                r.s32(v1, int32_t(int16_t(g.read<uint16_t>(r.u32(a3)))));
                r.s32(a0, r.u32(a0) - 1);
                r.s32(v0, int32_t(int16_t(g.read<uint16_t>(r.u32(a3) + 2))));
                g.write<uint16_t>(r.u32(a2), uint16_t(r(v1)));
                g.write<uint16_t>(r.u32(a2) + 2, uint16_t(r(v0)));
                r.s32(a3, r.u32(a3) + 4);
                r.s32(a2, r.u32(a2) + 4); // delay slot of bgtz
                if (int64_t(r(a0)) <= 0)
                    break;
                PES6_BACK(0xB075EC, 0xB075D4);
            }

            // the ball's height at sample a1 against -56.0: a high ball gives the sentinel 799
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252)); // the ball
            r.s32(v0, kGroundLevel);
            f[0] = std::bit_cast<float>(uint32_t(kGroundLevel));
            r.s32(s0, r.u32(a1) << 2);
            r.s32(v0, r.u32(s0) + r.u32(v1));
            f[1] = g.read<float>(r.u32(v0) + 2044); // the ball's height at the sample
            if (!r.compare(FPU_C_LE_S(f[1], f[0])))
            {
                r.s32(v0, 799);
                return frame.restoreAndReturn(0xB07748);
            }

            // the candidate search: s3 = candidate k, s2 = the best k (255 = none), s5 = its gap, s1 = the k-th u16
            r.u64(s3, 0);
            r.s32(s2, 255);
            r.u64(s1, sp + 112);
            for (;;)
            {
                // the zone of the player's cells (+18, +17) in the grid, as the table's offset
                r.u64(a2, g.read<uint8_t>(r.u32(s4) + 18));
                r.s32(a0, kZoneGrid);
                r.u64(v1, g.read<uint8_t>(r.u32(s4) + 17));
                r.s32(a1, 40);
                r.s32(v0, r.u32(a2) << 4);
                r.s32(a2, r.u32(v0) - r.u32(a2));  // 15 * a2
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v1, r.u32(v0) - r.u32(v1));  // 15 * v1
                r.s32(v0, r.u32(a2) << 3);
                r.s32(a2, r.u32(v0) - r.u32(a2));  // 105 * a2
                r.s32(v0, r.u32(v1) << 3);
                r.s32(v0, r.u32(v0) - r.u32(v1));  // 105 * v1 (7 * v1 after the shift)
                r.s32(v1, r.u32(a2) << 8);         // 256 * 105 * a2
                r.s32(v0, r.u32(v0) << 3);         // 8 * 105 * v1
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 128));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(kZoneScore, 0xB0766C);

                // refused zones (score < 80) skip candidate 3 only
                r.u64(at, int64_t(r(v0)) < 80);
                bool skip = false;
                if (r(at) != 0)
                {
                    r.s32(v0, 3);
                    if (r(s3) == r(v0))
                        skip = true;
                }

                if (!skip)
                {
                    // the candidate's cost, then the height gap
                    r.u64(a1, g.read<uint16_t>(r.u32(s1)));
                    r.u64(a0, r(s4));
                    r.u64(a2, 0);
                    PES6_CALL(kCandidateCost, 0xB07694);
                    r.s32(v0, 0x590000);
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32252)); // the ball
                    f[0] = g.read<float>(r.u32(v0) + 7792);         // the reference height
                    {
                        const int32_t n = ps2::truncToInt(f[0]);
                        f[0] = ps2::fromInt(n);                     // trunc.w.s then cvt.s.w
                    }
                    r.s32(v0, r.u32(s0) + r.u32(v1));
                    f[1] = g.read<float>(r.u32(v0) + 2044);         // the sample's height
                    f[0] = ps2::sub(f[0], f[1]);
                    const int32_t gap = ps2::truncToInt(f[0]);
                    f[0] = std::bit_cast<float>(gap);
                    r.s32(v1, uint32_t(gap));                        // mfc1
                    if (int64_t(r(v1)) <= 0)
                        r.s32(v1, 0u - r.u32(v1));                   // blezl + negu: the absolute gap

                    // candidates 0 and 3 are penalised by 16
                    bool penalised = r(s3) == 0;
                    if (!penalised)
                    {
                        r.s32(v0, 3);
                        penalised = r(s3) == r(v0);
                    }
                    if (penalised)
                    {
                        r.s32(v1, r.u32(v1) + 16);
                        PES6_BACK(0xB07724, 0xB076E4); // b back to the best check
                    }

                    // the best check: 255 takes any candidate, else a smaller gap does
                    r.s32(v0, 255);
                    bool take = r(s2) == r(v0);
                    if (!take)
                    {
                        r.u64(at, int64_t(r(v1)) < int64_t(r(s5)));
                        take = r(at) != 0;
                    }
                    if (take)
                    {
                        r.u64(s5, r(v1));
                        r.u64(s2, r(s3));
                    }
                }

                // the next candidate: s3 + 1, the u16 pointer s1 + 2 (delay slot of the loop's branch)
                r.s32(s3, r.u32(s3) + 1);
                r.u64(v0, int64_t(r(s3)) < 7);
                r.s32(s1, r.u32(s1) + 2);
                if (r(v0) == 0)
                    break;
                PES6_BACK(0xB0770C, 0xB07624);
            }

            // the best candidate's u16
            r.s32(v0, r.u32(s2) << 1);
            r.s32(v0, r.u32(v0) + sp);
            r.u64(v0, g.read<uint16_t>(r.u32(v0) + 112));
            return frame.restoreAndReturn(0xB07748);
        }

    }

    void addS10Rewrites()
    {
        auto add10 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s10", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        add10("Pes6Hud_RefreshComponent20IfDirty", 0xC7BFF0, refreshComponent20IfDirty);
        // excluded 14/12: the match with a human player diverges with it at vb7.000 (REWRITE.md §47)
        // add10("Pes6MatchFlow_IsSequenceMode1", 0xBD9570, isSequenceMode1, 4);
        add10("Pes6Match_ComputeScoreDifference", 0xBDBD60, computeScoreDifference, 4);
        add10("Pes6Player_UpdateTrackingRecord", 0xB3AAC0, updateTrackingRecord);
        add10("Pes6Match_CountSquadPlayersPassing", 0x98F8D0, countSquadPlayersPassing, 4);
        add10("Pes6Ai_BallLineRun", 0xC67AE0, ballLineRun);
        add10("Pes6Ai_FacingRecoveryBehaviour", 0xC666C0, facingRecoveryBehaviour);
        // excluded 14/12: the match with a human player diverges with it at vb4.650 (REWRITE.md §47)
        // add10("Pes6Ai_PickGroundBallTarget", 0xB075A0, pickGroundBallTarget, 4);
    }
}
