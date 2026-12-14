// Match overlay, group w09: small match-state predicates and short wrappers around the restart flags, the
// interception cache, the replay dispatch and the per-player tables. Hex offsets. Every function here keeps its
// temporaries (the scratch registers are part of the contract, docs/REWRITE.md §1), and the guest calls and backward
// branches are the original's checkpoints, in the same order.
#include "game_types.h"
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

        // The match-flow state reader (inferred from its callers): v0 = the state byte for the level in a0.
        constexpr uint32_t kMatchFlowState = 0x9E1C90u;
        // The restart flags of the running match (the sound and whistle cues read them too).
        constexpr uint32_t kRestartFlagA = 0x5926FDu, kRestartFlagB = 0x5926FFu, kRestartFlagC = 0x5926FEu;

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
        // Restore explicitly only on return. A scheduler stop leaves the frame live.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A frameless return: the jr at jrPc takes ra.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // A JAL at `site` whose delay slot has already run. False = the callee or the scheduler stopped: return Resumed.
        bool jal(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at `site` to `head` (a checkpoint). True = the scheduler stopped: return Resumed.
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // C.cond.S: sets or clears the FPU condition bit of FCR31, as the recompiled code does
        bool fpCompare(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            return condition;
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBD9D90. Pes6MatchFlow_IsThrowInArmed (role inferred): the level-0 state (0x9E1C90 with a0 = 0) is 4 and
        // both restart flags 0x5926FD and 0x5926FF are 1. Returns 1 or 0.
        Result throwInArmed(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            SET_GPR_U64(c, a0, 0);
            if (!jal(g, kMatchFlowState, 0xBD9D98))
                return Result::Resumed;
            const uint64_t state = GPR_U64(c, v0) & 0xFF;
            SET_GPR_U64(c, v1, state);
            if (state != 4)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9DE4);
            }
            SET_GPR_S32(c, v0, 1);
            const uint64_t flagA = g.read<uint8_t>(kRestartFlagA);
            SET_GPR_U64(c, v1, flagA);
            if (flagA != 1)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9DE4);
            }
            const uint64_t flagB = g.read<uint8_t>(kRestartFlagB);
            SET_GPR_U64(c, v1, flagB);
            if (flagB != 1)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9DE4);
            }
            return frame.restoreAndReturn(0xBD9DE4); // v0 = 1
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC047D0. Pes6Match_AdvanceSlotTimers (role inferred): ten 64-byte records from 0xCB52A0. A record whose
        // +0x43C word is set counts +0x44C up once per turn and runs its +0x448 countdown down while it is not zero.
        Result advanceSlotTimers(Guest &g)
        {
            auto *c = g.ctx();
            uint32_t rec = 0x00CB52A0u; // a0
            uint32_t i = 0;             // a1
            SET_GPR_U64(c, a1, 0);
            for (;;)
            {
                // loop head 0xC047DC
                const int32_t active = g.read<int32_t>(rec + 0x43C);
                SET_GPR_S32(c, v1, active);
                if (active != 0)
                {
                    const int32_t countdown = g.read<int32_t>(rec + 0x448);
                    SET_GPR_S32(c, v1, countdown);
                    if (countdown != 0)
                    {
                        // 0xC047F0 .. 0xC04824: one tick off the countdown, stored, then a checkpoint to 0xC047F8
                        const uint32_t left = uint32_t(countdown) - 1u;
                        SET_GPR_S32(c, v1, int32_t(left));
                        g.write<uint32_t>(rec + 0x448, left);
                        if (loopBack(g, 0xC04820, 0xC047F8))
                            return Result::Resumed;
                    }
                    // 0xC047F8: the record's counter goes up
                    const uint32_t counter = uint32_t(g.read<int32_t>(rec + 0x44C)) + 1u;
                    SET_GPR_S32(c, v1, int32_t(counter));
                    g.write<uint32_t>(rec + 0x44C, counter);
                }
                // 0xC04808: next record (the delay slot moves a0 on before the branch, taken or not)
                ++i;
                SET_GPR_S32(c, a1, int32_t(i));
                const bool more = int64_t(i) < 10;
                SET_GPR_U64(c, v1, more ? 1 : 0);
                rec += 0x40u;
                SET_GPR_S32(c, a0, int32_t(rec));
                if (!more)
                    break;
                if (loopBack(g, 0xC04810, 0xC047DC))
                    return Result::Resumed;
            }
            return leafReturn(g, 0xC04828);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0x997EF0. Pes6Player_IsFirstChaserOrSelected: true when the player (a0) is his side's first ball chaser
        // (table 0x591E4F + 2*side) or is one of the eight cursor records at 0x592800 (stride 40, id at +0x10).
        Result isFirstChaserOrSelected(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = g.reg(a0);
            const uint8_t side = g.read<uint8_t>(player + 0x13);
            SET_GPR_U64(c, v1, side);
            SET_GPR_S32(c, v1, int32_t(uint32_t(side) << 1));
            const uint8_t id = g.read<uint8_t>(player);
            SET_GPR_U64(c, a1, id);
            const uint8_t firstChaser = g.read<uint8_t>(0x591E4Fu + uint32_t(side) * 2u);
            SET_GPR_U64(c, v0, firstChaser);
            if (id == firstChaser)
            {
                SET_GPR_S32(c, v0, 1);
                return leafReturn(g, 0x997F44);
            }
            SET_GPR_U64(c, a0, 0);
            uint32_t rec = 0x592800u; // v1
            uint32_t i = 0;           // a0
            for (;;)
            {
                // loop head 0x997F20
                SET_GPR_S32(c, v1, int32_t(rec));
                const uint8_t cursor = g.read<uint8_t>(rec + 0x10);
                SET_GPR_U64(c, v0, cursor);
                if (id == cursor)
                {
                    SET_GPR_S32(c, v0, 1);
                    SET_GPR_U64(c, a0, i);
                    return leafReturn(g, 0x997F44);
                }
                ++i;
                SET_GPR_U64(c, a0, i);
                const bool more = int32_t(i) < 8;
                SET_GPR_S32(c, v0, more ? 1 : 0);
                rec += 40u;
                SET_GPR_S32(c, v1, int32_t(rec));
                if (!more)
                    break;
                if (loopBack(g, 0x997F38, 0x997F20))
                    return Result::Resumed;
            }
            SET_GPR_U64(c, v0, 0);
            return leafReturn(g, 0x997F44);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBD9E70. Pes6MatchFlow_IsCornerRestartArmed (role inferred): the level-0 state (0x9E1C90 with a0 = 0) is 4,
        // 0x5926FD is 1 and 0x5926FF is 2 (corner or goal kick). Returns 1 or 0.
        Result cornerRestartArmed(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            SET_GPR_U64(c, a0, 0);
            if (!jal(g, kMatchFlowState, 0xBD9E78))
                return Result::Resumed;
            const uint64_t state = GPR_U64(c, v0) & 0xFF;
            SET_GPR_U64(c, v1, state);
            if (state != 4)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9EC8);
            }
            SET_GPR_S32(c, v0, 1);
            const uint64_t flagA = g.read<uint8_t>(kRestartFlagA);
            SET_GPR_U64(c, v1, flagA);
            if (flagA != 1)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9EC8);
            }
            SET_GPR_S32(c, a0, 2);
            const uint64_t flagB = g.read<uint8_t>(kRestartFlagB);
            SET_GPR_U64(c, v1, flagB);
            if (flagB != 2)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9EC8);
            }
            return frame.restoreAndReturn(0xBD9EC8); // v0 = 1
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC76C90. Pes6Match_IsTrackedFlagSet (role inferred): the two words at 0xCCBDE8 and 0xCCBDE4 are not -1, and
        // the pointer at 0xCCBDF0 is set and its byte +0x2C is 1. Returns 1 or 0. Leaf.
        Result trackedFlagSet(Guest &g)
        {
            auto *c = g.ctx();
            const int32_t first = g.read<int32_t>(0xCCBDE8u);
            SET_GPR_S32(c, v1, first);
            SET_GPR_S32(c, a0, -1);
            SET_GPR_U64(c, v0, 0);
            SET_GPR_U64(c, a2, 0);
            SET_GPR_S32(c, a1, 0xCCBDE0);
            bool bothSet = false;
            if (first != -1)
            {
                const int32_t second = g.read<int32_t>(0xCCBDE4u);
                SET_GPR_S32(c, v1, second);
                bothSet = second != -1;
                if (bothSet)
                    SET_GPR_U64(c, a2, 1);
            }
            SET_GPR_S32(c, v1, 1);
            if (!bothSet)
            {
                SET_GPR_U64(c, v0, 0);
                return leafReturn(g, 0xC76CEC);
            }
            const int32_t holder = g.read<int32_t>(0xCCBDF0u);
            SET_GPR_S32(c, v1, holder);
            SET_GPR_U64(c, v0, 0);
            if (holder == 0)
                return leafReturn(g, 0xC76CEC);
            const uint8_t flag = g.read<uint8_t>(uint32_t(holder) + 0x2Cu);
            SET_GPR_U64(c, v0, flag == 1 ? 1 : 0);
            return leafReturn(g, 0xC76CEC);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0x98F290. Pes6Player_IsInFoulDistanceBand (role inferred): the player's halfword at +0x14 times the float at
        // +0xE0 is above 9000 (0x46106400), and |float at +0xE8| is below 0x45A14000. Returns 1 or 0. Leaf.
        Result isInFoulDistanceBand(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = g.reg(a0);
            const int32_t scale = int32_t(g.read<int16_t>(player + 0x14));
            SET_GPR_S32(c, v1, scale);
            const uint32_t limitBits = 0x46106400u;
            SET_GPR_S32(c, v0, int32_t(limitBits));
            c->f[1] = g.read<float>(player + 0xE0);
            c->f[0] = std::bit_cast<float>(limitBits);
            c->f[2] = ps2::fromInt(scale);
            c->f[1] = ps2::mul(c->f[2], c->f[1]);
            if (fpCompare(c, FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                SET_GPR_U64(c, v0, 0);
                return leafReturn(g, 0x98F2F0);
            }
            c->f[0] = g.read<float>(player + 0xE8);
            c->f[1] = std::bit_cast<float>(std::bit_cast<uint32_t>(c->f[0]) & 0x7FFFFFFFu); // abs.s
            c->f[0] = std::bit_cast<float>(0x45A14000u);
            const bool inside = fpCompare(c, FPU_C_OLT_S(c->f[1], c->f[0]));
            SET_GPR_U64(c, v0, inside ? 1 : 0);
            return leafReturn(g, 0x98F2F0);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xAABCE0. Pes6Ball_RefreshInterceptIfNeeded: the player (a0) is recomputed through 0xAABA00 (its intercept
        // prediction, a2 = 1) when 0xA14EC0 finds no ball control for him, or when he has control and his height
        // word +0x114 is below 289. Otherwise nothing is written.
        Result refreshIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            SET_GPR_U64(c, s1, g.reg64(a0)); // the player
            SET_GPR_U64(c, s0, g.reg64(a1)); // the caller's second argument
            SET_GPR_U64(c, a1, g.reg64(s1));
            if (!jal(g, 0xA14EC0, 0xAABCF8))
                return Result::Resumed;
            bool recompute = GPR_U64(c, v0) == 0;
            if (!recompute)
            {
                const int32_t height = g.read<int32_t>(g.reg(s1) + 0x114u);
                SET_GPR_S32(c, v1, height);
                const uint64_t heightU = uint64_t(int64_t(height));
                SET_GPR_U64(c, at, heightU < 289 ? 1 : 0);
                recompute = GPR_U64(c, at) != 0;
                if (!recompute)
                    return frame.restoreAndReturn(0xAABD40);
            }
            SET_GPR_U64(c, a0, g.reg64(s1));
            SET_GPR_U64(c, a1, g.reg64(s0));
            SET_GPR_U64(c, a2, 1);
            if (!jal(g, 0xAABA00, 0xAABD28))
                return Result::Resumed;
            if (loopBack(g, 0xAABD30, 0xAABD18))
                return Result::Resumed;
            return frame.restoreAndReturn(0xAABD40);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xAB3870. Pes6Player_ResolveDistanceValue (role inferred): for a1 >= 2049 returns the word at +0x58; for
        // 513 <= a1 < 2049 recomputes through 0xA1FE80 with 6400 - 12 * (byte at +0x5C) and returns that; below 513
        // returns the caller's default a2.
        Result resolveDistanceValue(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t self = g.reg(a0);
            const int64_t range = GPR_S64(c, a1);
            SET_GPR_U64(c, at, range < 2049 ? 1 : 0);
            if (!(range < 2049))
            {
                SET_GPR_S32(c, v0, g.read<int32_t>(self + 0x58));
                return frame.restoreAndReturn(0xAB38C4);
            }
            SET_GPR_U64(c, at, range < 513 ? 1 : 0);
            if (range < 513)
            {
                SET_GPR_U64(c, v0, GPR_U64(c, a2));
                return frame.restoreAndReturn(0xAB38C4);
            }
            // 513 <= a1 < 2049: the byte at +0x5C replaces a1, and the cell is scaled by it
            const uint8_t band = g.read<uint8_t>(self + 0x5C);
            SET_GPR_U64(c, a1, band);
            SET_GPR_S32(c, v0, 6400);
            const uint32_t twelveBand = (uint32_t(band) * 3u) << 2;
            SET_GPR_S32(c, v1, int32_t(twelveBand));
            SET_GPR_U64(c, a0, GPR_U64(c, a2));
            SET_GPR_S32(c, a1, int32_t(6400u - twelveBand));
            if (!jal(g, 0xA1FE80, 0xAB38B0))
                return Result::Resumed;
            SET_GPR_U64(c, a2, GPR_U64(c, v0));
            if (loopBack(g, 0xAB38B8, 0xAB388C))
                return Result::Resumed;
            SET_GPR_U64(c, v0, GPR_U64(c, a2));
            return frame.restoreAndReturn(0xAB38C4);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBC6E90. Pes6Replay_DispatchByMode (role inferred): mode byte 0x591F24 == 6 runs 0xBC6F00 (then a checkpoint
        // back to 0xBC6ED8); otherwise, when the byte at 0xCBD5D1 is set, the highlight is captured through
        // 0xBC71E0 (Pes6Replay_CaptureHighlight) with the arguments 255, 255, 20, 2 and 0.
        Result replayDispatchByMode(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint8_t mode = g.read<uint8_t>(0x591F24u);
            SET_GPR_U64(c, a0, mode);
            SET_GPR_S32(c, v1, 6);
            if (mode == 6)
            {
                if (!jal(g, 0xBC6F00, 0xBC6EE0))
                    return Result::Resumed;
                if (loopBack(g, 0xBC6EE8, 0xBC6ED8))
                    return Result::Resumed;
                return frame.restoreAndReturn(0xBC6EF4);
            }
            const uint8_t armed = g.read<uint8_t>(0xCBD5D1u);
            SET_GPR_U64(c, v1, armed);
            if (armed == 0)
                return frame.restoreAndReturn(0xBC6EF4);
            SET_GPR_S32(c, a0, g.read<int32_t>(g.reg(gp) - 32228u));
            SET_GPR_S32(c, a1, 255);
            SET_GPR_U64(c, a2, GPR_U64(c, a1));
            SET_GPR_S32(c, a3, 20);
            SET_GPR_S32(c, t0, 2);
            SET_GPR_U64(c, t1, 0);
            if (!jal(g, 0xBC71E0, 0xBC6ED0))
                return Result::Resumed;
            return frame.restoreAndReturn(0xBC6EF4);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBD96F0. Pes6MatchFlow_IsSetPieceReady (role inferred): the state (0x9E1C90 with a0 = 1) is 12, then the
        // state with a0 = 3 is not 0, 0xBF6280 returns 2, and the halfword at 0xCBCB34 has bit 4. Returns 1 or 0.
        Result setPieceReady(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            SET_GPR_S32(c, a0, 1);
            if (!jal(g, kMatchFlowState, 0xBD96F8))
                return Result::Resumed;
            const uint64_t state = GPR_U64(c, v0) & 0xFF;
            SET_GPR_U64(c, v1, state);
            SET_GPR_S32(c, v0, 12);
            if (state != 12)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD975C);
            }
            SET_GPR_S32(c, a0, 3);
            if (!jal(g, kMatchFlowState, 0xBD9718))
                return Result::Resumed;
            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFF);
            if (GPR_U64(c, v0) == 0)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD975C);
            }
            if (!jal(g, 0xBF6280, 0xBD972C))
                return Result::Resumed;
            SET_GPR_S32(c, v1, 2);
            if (GPR_U64(c, v0) != 2)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD975C);
            }
            const uint16_t bits = g.read<uint16_t>(0xCBCB34u);
            SET_GPR_U64(c, v0, uint64_t(bits & 0x10u));
            if ((bits & 0x10u) == 0)
                return frame.restoreAndReturn(0xBD975C);
            SET_GPR_S32(c, v0, 1);
            return frame.restoreAndReturn(0xBD975C);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC820D0. Pes6Hud_SyncModeByte (role inferred): when the flag word at gp-19188 is 1 it is cleared and two
        // resets run (0xC82DB0, 0xC82300). Then the byte at 0x591DCC is copied to 0xCCCC00 when they differ, after
        // 0x2DCA30 (and 0xC84530 if that returns non-zero).
        Result syncModeByte(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t flagWord = g.reg(gp) - 19188u;
            SET_GPR_S32(c, v1, 1);
            SET_GPR_S32(c, a0, g.read<int32_t>(flagWord));
            if (GPR_S64(c, a0) == 1)
            {
                g.write<uint32_t>(flagWord, 0);
                if (!jal(g, 0xC82DB0, 0xC820E8))
                    return Result::Resumed;
                if (!jal(g, 0xC82300, 0xC820F0))
                    return Result::Resumed;
            }
            const uint8_t shown = g.read<uint8_t>(0xCCCC00u);
            SET_GPR_U64(c, a0, shown);
            const uint8_t source = g.read<uint8_t>(0x591DCCu);
            SET_GPR_U64(c, v1, source);
            if (shown == source)
                return frame.restoreAndReturn(0xC8213C);
            if (!jal(g, 0x2DCA30, 0xC82110))
                return Result::Resumed;
            if (GPR_U64(c, v0) != 0 && !jal(g, 0xC84530, 0xC82120))
                return Result::Resumed;
            const uint8_t copy = g.read<uint8_t>(0x591DCCu);
            SET_GPR_U64(c, a0, copy);
            SET_GPR_S32(c, v1, 0xCD0000);
            g.write<uint8_t>(0xCCCC00u, copy);
            return frame.restoreAndReturn(0xC8213C);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0x993860. Pes6Squad_IsSlotRoleFlagged (role inferred): the byte at 0x591E4C selects a row of the 576-byte
        // table at 0x58E5B0 by (byte mod 23), or row 1 for byte 255 (LO/HI are set by the division for the others).
        // Returns 1 when the row's byte +0x16 is 3 or 25, else 0. Leaf.
        Result slotRoleFlagged(Guest &g)
        {
            auto *c = g.ctx();
            const uint8_t raw = g.read<uint8_t>(0x591E4Cu);
            SET_GPR_U64(c, v0, raw);
            if (raw == 0)
            {
                SET_GPR_U64(c, v0, 0);
                return leafReturn(g, 0x9938D0);
            }
            SET_GPR_U64(c, v1, raw);
            SET_GPR_S32(c, v0, 255);
            uint32_t index = 1;
            if (raw == 255)
            {
                SET_GPR_S32(c, a0, 1);
            }
            else
            {
                SET_GPR_S32(c, v0, 23);
                index = uint32_t(raw) % 23u;
                c->lo = uint64_t(int64_t(int32_t(uint32_t(raw) / 23u)));
                c->hi = uint64_t(int64_t(index));
                SET_GPR_U64(c, a0, c->hi); // mfhi
            }
            const uint32_t row = 0x58E5B0u + index * 576u;
            SET_GPR_S32(c, a0, int32_t(index * 576u));
            SET_GPR_S32(c, v0, int32_t(index << 3)); // scratch from the index scaling, overwritten below
            SET_GPR_S32(c, v0, 3);
            const uint8_t role = g.read<uint8_t>(row + 0x16u);
            SET_GPR_U64(c, v1, role);
            if (role == 3)
            {
                SET_GPR_S32(c, v0, 1);
                return leafReturn(g, 0x9938D0);
            }
            SET_GPR_S32(c, v0, 25);
            if (role == 25)
            {
                SET_GPR_S32(c, v0, 1);
                return leafReturn(g, 0x9938D0);
            }
            SET_GPR_U64(c, v0, 0);
            return leafReturn(g, 0x9938D0);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xBD9C30. Pes6MatchFlow_IsOffsideFreeKick: the state (0x9E1C90 with a0 = 0) is 4, 0x5926FD is 1,
        // 0x5926FF is 4 and 0x5926FE is 5 (running whistle, offside as the cause, free kick as the restart). Returns 1 or 0.
        Result offsideFreeKick(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            SET_GPR_U64(c, a0, 0);
            if (!jal(g, kMatchFlowState, 0xBD9C38))
                return Result::Resumed;
            const uint64_t state = GPR_U64(c, v0) & 0xFF;
            SET_GPR_U64(c, v0, state);
            SET_GPR_S32(c, a0, 4);
            if (state != 4)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9C98);
            }
            SET_GPR_S32(c, v0, 1);
            const uint64_t flagA = g.read<uint8_t>(kRestartFlagA);
            SET_GPR_U64(c, v1, flagA);
            if (flagA != 1)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9C98);
            }
            const uint64_t flagB = g.read<uint8_t>(kRestartFlagB);
            SET_GPR_U64(c, v1, flagB);
            if (flagB != 4)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9C98);
            }
            SET_GPR_S32(c, a0, 5);
            const uint64_t flagC = g.read<uint8_t>(kRestartFlagC);
            SET_GPR_U64(c, v1, flagC);
            if (flagC != 5)
            {
                SET_GPR_U64(c, v0, 0);
                return frame.restoreAndReturn(0xBD9C98);
            }
            return frame.restoreAndReturn(0xBD9C98); // v0 = 1
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC10410. Pes6Stats_CountCellEvent (role inferred): x = a0 & 0xFF selects a 756-byte row of the table at
        // 0xCBD8E0 whose word +0x20 counts the events of the row; for y = a1 & 0xFF below 18, the cell at row + 40*y
        // counts them at +0x44. Leaf with one checkpoint (the taken backward branch to 0xC10440).
        Result countCellEvent(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t x = g.reg(a0) & 0xFFu;
            const uint32_t y = g.reg(a1) & 0xFFu;
            SET_GPR_U64(c, a0, y);
            const uint32_t table = 0xCBD8E0u;
            const uint32_t row = table + x * 756u;
            SET_GPR_S32(c, a2, int32_t(row));
            SET_GPR_S32(c, v1, int32_t(x * 64u));
            SET_GPR_S32(c, a3, int32_t(x * 63u));
            SET_GPR_S32(c, a1, int32_t(table));
            const bool inRange = int32_t(y) < 18;
            SET_GPR_U64(c, v1, inRange ? 1 : 0);
            if (!inRange)
                return leafReturn(g, 0xC10474);
            const int32_t count = g.read<int32_t>(row + 0x20);
            SET_GPR_S32(c, a1, count);
            const uint32_t cell = row + 40u * y;
            SET_GPR_S32(c, a0, int32_t(cell));
            const uint32_t newCount = uint32_t(count) + 1u;
            SET_GPR_S32(c, v1, int32_t(newCount));
            g.write<uint32_t>(row + 0x20, newCount);
            const uint32_t hits = uint32_t(g.read<int32_t>(cell + 0x44)) + 1u;
            SET_GPR_S32(c, v1, int32_t(hits));
            g.write<uint32_t>(cell + 0x44, hits);
            if (loopBack(g, 0xC1046C, 0xC10440))
                return Result::Resumed;
            return leafReturn(g, 0xC10474);
        }
    }

    void addW09Rewrites()
    {
        auto w09 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w09", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        w09("Pes6MatchFlow_IsThrowInArmed", 0xBD9D90, throwInArmed, 1u << v0);
        w09("Pes6Match_AdvanceSlotTimers", 0xC047D0, advanceSlotTimers);
        w09("Pes6Player_IsFirstChaserOrSelected", 0x997EF0, isFirstChaserOrSelected, 1u << v0);
        w09("Pes6MatchFlow_IsCornerRestartArmed", 0xBD9E70, cornerRestartArmed, 1u << v0);
        w09("Pes6Match_IsTrackedFlagSet", 0xC76C90, trackedFlagSet, 1u << v0);
        w09("Pes6Player_IsInFoulDistanceBand", 0x98F290, isInFoulDistanceBand, 1u << v0);
        w09("Pes6Ball_RefreshInterceptIfNeeded", 0xAABCE0, refreshIntercept);
        w09("Pes6Player_ResolveDistanceValue", 0xAB3870, resolveDistanceValue, 1u << v0);
        w09("Pes6Replay_DispatchByMode", 0xBC6E90, replayDispatchByMode);
        w09("Pes6MatchFlow_IsSetPieceReady", 0xBD96F0, setPieceReady, 1u << v0);
        w09("Pes6Hud_SyncModeByte", 0xC820D0, syncModeByte);
        w09("Pes6Squad_IsSlotRoleFlagged", 0x993860, slotRoleFlagged, 1u << v0);
        w09("Pes6MatchFlow_IsOffsideFreeKick", 0xBD9C30, offsideFreeKick, 1u << v0);
        w09("Pes6Stats_CountCellEvent", 0xC10410, countCellEvent);
    }
}
