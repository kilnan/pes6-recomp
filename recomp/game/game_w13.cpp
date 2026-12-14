// Wave 13: match-overlay functions (game.ovl), rewritten by hand from the disassembly. Hex offsets.
// Names come from docs/function_names.tsv where known; the others name what the function observably does
// (their role is inferred and says so in the comment).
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

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // A 64-bit product as MULT leaves it: LO and HI get the sign-extended halves, dest the low word.
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        // 9B03C0. Pes6Match_UpdateGoalLineCrossing (docs/function_names.tsv). Role inferred from the code: a0 is a
        // signed crossing flag byte, a1 points at the ball X coordinate. Ball X short of the goal line (13465.0)
        // clears the flag. Otherwise 9B0460 classifies the crossing into sp+30 and its code sets the flag:
        // 4 keeps the old value, 3 and 0 clear it, 2 writes -1, 1 writes 1; any other code leaves the flag alone.
        Result updateGoalLineCrossing(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t goalLineBits = 0x4651F400; // 13465.0f, built as lui + ori
            r.s32(v1, goalLineBits & 0xFFFF0000u);
            r.u64(v1, r(v1) | (goalLineBits & 0xFFFFu));
            c->f[0] = std::bit_cast<float>(r.u32(v1));
            c->f[1] = g.read<float>(r.u32(a1));
            r.s32(s1, int32_t(int8_t(g.read<uint8_t>(r.u32(a0)))));
            const bool belowLine = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
            r.u64(s0, r(a0)); // flag address, in the delay slot of the branch
            if (belowLine)
            {
                g.write<uint8_t>(r.u32(s0), 0);
                return frame.restoreAndReturn(0x9B0450);
            }

            // Ask for the crossing code; the callee writes its details into sp+30.
            r.s32(a0, g.sp() + 0x30);
            PES6_CALL(0x9B0460, 0x9B03F8);
            r.s32(v1, 4);
            if (r(v0) == r(v1))
            {
                g.write<uint8_t>(r.u32(s0), uint8_t(r.u32(s1)));
            }
            else
            {
                r.s32(v1, 3);
                if (r(v0) == r(v1))
                {
                    g.write<uint8_t>(r.u32(s0), 0);
                }
                else
                {
                    r.s32(v1, 2);
                    if (r(v0) == r(v1))
                    {
                        r.s32(v1, -1);
                        g.write<uint8_t>(r.u32(s0), uint8_t(r.u32(v1)));
                    }
                    else
                    {
                        r.s32(v1, 1);
                        if (r(v0) == r(v1))
                            g.write<uint8_t>(r.u32(s0), uint8_t(r.u32(v1)));
                        else if (r(v0) == 0)
                            g.write<uint8_t>(r.u32(s0), 0);
                    }
                }
            }
            return frame.restoreAndReturn(0x9B0450);
        }

        // 9B9BA0. Pes6Player_GetKeeperReactionDelay (docs/function_names.tsv). Two bytes of the player record
        // (+11, +12) pick one row of the squad table at 592980 (26880 bytes per +12 step, 840 per +11 step); the
        // row's byte at +83 is the keeper ability, masked to 7 bits and passed with 20 to 288670. The ability maps
        // to an intervention timing adjustment: below 51 gives 5, below 81 gives 2, below 91 gives 1, below 96
        // gives 0, otherwise -1.
        Result keeperReactionDelay(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t squadTable = 0x592980;
            const uint32_t player = r.u32(a0);
            const uint32_t byte12 = g.read<uint8_t>(player + 0x12);
            const uint32_t byte11 = g.read<uint8_t>(player + 0x11);
            r.u64(a3, byte12);
            r.s32(a1, 20);
            r.s32(a2, squadTable);
            const uint32_t row = squadTable + 26880u * byte12; // (byte12 * 105) << 8
            r.s32(v1, row);
            r.u64(v0, g.read<uint8_t>(row + 840u * byte11 + 0x83));
            r.u64(a0, r(v0) & 127);
            PES6_CALL(0x288670, 0x9B9BF0);

            // Thresholds on the signed ability value (slti chain in the original).
            r.u64(at, r.s(v0) < 51);
            if (r(at))
            {
                r.s32(v0, 5);
            }
            else
            {
                r.u64(at, r.s(v0) < 96);
                if (!r(at))
                {
                    r.s32(v0, -1);
                }
                else
                {
                    r.u64(at, r.s(v0) < 91);
                    if (!r(at))
                    {
                        r.u64(v0, 0);
                    }
                    else
                    {
                        r.u64(at, r.s(v0) < 81);
                        if (r(at)) r.s32(v0, 2);
                        else r.s32(v0, 1);
                    }
                }
            }
            return frame.restoreAndReturn(0x9B9C30);
        }

        // 9F4AC0. Pes6Match_CountStepsWithinLimit (name and role inferred). With the object at [a0+4] and the
        // reference float at gp-7EA4: when the two floats are equal, the result is a table scaling, otherwise it is
        // the number of steps k (k < 255) with (k + 1/2) * f1 <= (float)a1, counted from zero.
        // The equal case takes the byte at 591DF0, multiplies it by a1 (MULT, HI/LO kept) and divides the
        // product by 60.0 with truncation toward zero.
        Result countStepsWithinLimit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, g.read<uint32_t>(r.u32(a0) + 4));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 0x7EA4));
            c->f[1] = g.read<float>(r.u32(v1) + 0x28);
            c->f[0] = g.read<float>(r.u32(v0));
            const bool equal = r.compare(FPU_C_EQ_S(c->f[1], c->f[0]));

            if (equal)
            {
                r.u64(v0, g.read<uint8_t>(0x591DF0));
                product(c, v1, int64_t(int32_t(r.u32(a1))) * int64_t(int32_t(r.u32(v0))));
                c->f[1] = std::bit_cast<float>(r.u32(v1));
                r.s32(v0, 0x42700000); // 60.0f
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                c->branch_pc = 0x9F4B64;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // Counting: f2 = f1 / 2 is the first half step, then each round adds one whole f1 and compares with
            // the limit f0 = (float)a1. The loop stops at 255, and at the first round above the limit.
            r.s32(v1, 0x40000000); // 2.0f
            r.u64(v0, 0);
            c->f[0] = std::bit_cast<float>(r.u32(v1));
            r.s32(a0, 1);
            c->f[2] = g.fdiv(c->f[1], c->f[0]);
            c->f[0] = FPU_CVT_S_W(r.u32(a1));
            for (;;)
            {
                c->f[2] = FPU_ADD_S(c->f[2], c->f[1]);
                const bool withinLimit = r.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                r.u64(v1, withinLimit ? 0 : r(a0)); // the delay slot copies a0 unless the test passed
                r.u64(v1, r(v1) ^ 1);
                if (!r(v1)) break;
                r.s32(v0, r.u32(v0) + 1);
                r.u64(v1, r.s(v0) < 255);
                if (!r(v1)) break;
                PES6_BACK(0x9F4B28, 0x9F4AFC);
            }
            c->branch_pc = 0x9F4B64;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // BD9F80. Pes6MatchFlow_IsCornerRestartPhase16 (docs/function_names.tsv). Probes the flow level with 9E1C90.
        // The chain is: level 4 from a0 = 0, then level 14 from a0 = 1 with the flow bytes 5926FD = 1 and 5926FF = 3,
        // then level 16 from a0 = 2. Returns 1 when the whole chain holds, otherwise 0.
        Result isCornerRestartPhase16(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t flowProbe = 0x9E1C90;
            r.u64(a0, 0);
            PES6_CALL(flowProbe, 0xBD9F88);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 4);
            if (r(v1) != r(v0))
            {
                r.u64(a0, 0);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA028);
            }

            // Level 14. The flow bytes are read after it, with a0 = 1.
            r.s32(a0, 1);
            PES6_CALL(flowProbe, 0xBD9FB8);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 14);
            if (r(v1) != r(v0))
            {
                r.u64(a0, 0);
                PES6_BACK(0xBDA000, 0xBD9FA4);
                r.u64(v0, 0); // the tail after 9FA4 has no a0 match, so the result is 0
                return frame.restoreAndReturn(0xBDA028);
            }
            r.s32(a0, 1);
            r.u64(v0, g.read<uint8_t>(0x5926FD));
            if (r(v0) != r(a0))
            {
                r.u64(a0, 0);
                PES6_BACK(0xBDA000, 0xBD9FA4);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA028);
            }
            r.s32(v1, 3);
            r.u64(v0, g.read<uint8_t>(0x5926FF));
            if (r(v0) != r(v1))
            {
                r.u64(a0, 0);
                PES6_BACK(0xBDA000, 0xBD9FA4);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA028);
            }

            // Both flags match: the backward jump to 9FA8 takes the delay slot's 1, then a0 == v0 selects level 16.
            r.s32(v0, 1);
            PES6_BACK(0xBD9FF8, 0xBD9FA8);
            r.s32(a0, 2);
            PES6_CALL(flowProbe, 0xBDA008);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 16);
            if (r(v1) != r(v0))
            {
                PES6_BACK(0xBDA018, 0xBD9FB0);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA028);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xBDA028);
        }

        // A6D2E0. Pes6Player_ResolveStateFlag (name and role inferred). The player byte at +47 selects one of eight
        // 36-byte rows of two small tables at 591972 and 591974. The first table byte must be set. Then the second
        // table byte decides: when set the answer is whether the byte at +101 is set, when clear it is bit 1 of the
        // word at +B0. HI/LO are not touched; v1 keeps 36 * index once the tables are read.
        Result resolveStateFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const auto finish = [&](uint64_t value) {
                r.u64(v0, value);
                c->branch_pc = 0xA6D380;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const uint32_t player = r.u32(a0);
            r.u64(a1, g.read<uint8_t>(player + 0x47));
            const uint32_t index = r.u32(a1);
            if (index >= 8) return finish(0);
            r.s32(v1, 36 * index);
            r.u64(v0, g.read<uint8_t>(0x591972 + 36 * index));
            if (!r(v0)) return finish(0);
            r.u64(v0, g.read<uint8_t>(0x591974 + 36 * index));
            if (r(v0)) return finish(g.read<uint8_t>(player + 0x101) != 0);
            return finish((g.read<uint32_t>(player + 0xB0) & 2) != 0);
        }

        // B27740. Pes6Match_RefreshTeamSlotLines (name and role inferred). Only in mode 5 (byte 591C09). Picks a team
        // block at 58E5B0 (576 bytes each: block 12 when the byte at +13 of the argument is set, else block 1). For
        // each of its eleven slots with a non-zero byte +2C and a role byte +16 that is not 255, 292F00 maps the
        // slot's byte +10 to its line. Returns 1 on every path.
        Result refreshTeamSlotLines(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(v0, 0x590000);
            r.u64(v1, g.read<uint8_t>(r.u32(v0) + 0x1C09));
            r.s32(v0, 5);
            if (r(v1) != r(v0))
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xB277D8);
            }
            const bool wideBlock = g.read<uint8_t>(r.u32(a0) + 0x13) != 0;
            r.s32(a0, wideBlock ? 12 : 1);
            r.s32(v1, 576 * r.u32(a0));
            r.s32(v0, 0x58E5B0);
            r.s32(s0, 0x58E5B0 + r.u32(v1));
            r.u64(s1, 0);
            for (;;)
            {
                const uint32_t slot = r.u32(s0);
                r.s32(v0, g.read<uint32_t>(slot + 4));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 44));
                if (r(v0))
                {
                    r.u64(v1, g.read<uint8_t>(slot + 0x16));
                    r.s32(v0, 255);
                    if (r(v1) != r(v0))
                    {
                        r.u64(a0, g.read<uint8_t>(slot + 0x10));
                        PES6_CALL(0x292F00, 0xB277B0); // slot role to line
                    }
                }
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v0, r.s(s1) < 11);
                r.s32(s0, r.u32(s0) + 576); // delay slot of the loop branch
                if (!r(v0)) break;
                PES6_BACK(0xB277C0, 0xB27790);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xB277D8);
        }

        // C90C60. Pes6Match_SyncOverlayFlags (name and role inferred). Halfword 591DEE bit 0 chooses the value 64 or
        // 255 for the word at CCD8A4. The word at CCD8A0 gets bits 0 and 1 set, the byte at CCD8AC and the byte at
        // CCD8E0 take their bit 0 from the argument (a0 & 1). When a0 is 1, 916B0 is called after that.
        Result syncOverlayFlags(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t modeFlag = g.read<uint16_t>(0x591DEE) & 1;
            const uint32_t mode = modeFlag ? 255 : 64;
            r.s32(a2, mode);
            g.write<uint32_t>(0xCCD8A4, mode);
            r.s32(a1, g.read<uint32_t>(0xCCD8A0));
            r.u64(a3, g.read<uint8_t>(0xCCD8AC));
            r.u64(t2, r(a0) & 1);
            r.u64(t3, r.s(a1) | 2);
            r.u64(t1, uint64_t(-2));
            r.u64(t0, r(a3) & r(t1));
            r.u64(a3, r(t3) | 1);
            g.write<uint32_t>(0xCCD8A0, r.u32(a3));
            r.u64(v1, r(t0) | r(t2));
            g.write<uint8_t>(0xCCD8AC, uint8_t(r(v1)));
            r.u64(a2, g.read<uint8_t>(0xCCD8E0) & r(t1));
            r.u64(a2, r(a2) | r(t2));
            r.s32(v1, 0xCD0000);
            r.u64(a1, 1);
            g.write<uint8_t>(0xCCD8E0, uint8_t(r(a2)));
            if (r(a0) == r(a1))
                PES6_CALL(0xC916B0, 0xC90CEC);
            return frame.restoreAndReturn(0xC90CF8);
        }

        // C8AFD0. Pes6Match_TickTwoBitCountdownFlag (name and role inferred). Does nothing unless bit 0 of the byte at
        // CCD074 is set. Then it calls the match stage routines (17A670 first, 12 is its "done" code and skips the rest)
        // and, if bits 4-5 of the byte are non-zero, decrements that two-bit count and stores it back. Returns 0.
        Result tickTwoBitCountdownFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t flagByte = 0xCCD074;
            r.u64(v0, g.read<uint8_t>(flagByte) & 1);
            if (!r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xC8B07C);
            }
            r.u64(a0, 0);
            PES6_CALL(0x17A670, 0xC8AFEC);
            r.s32(v1, 12);
            if (r(v0) == r(v1))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xC8B07C);
            }
            PES6_CALL(0xC87770, 0xC8B000);
            r.u64(a0, 0);
            PES6_CALL(0xC8AC90, 0xC8B008);
            r.s32(v0, 0xCD0000);
            r.s32(a0, g.read<uint32_t>(0xCCD088));
            r.s32(a1, 0xC8ADB0);
            PES6_CALL(0x1B9250, 0xC8B01C);
            PES6_CALL(0xC8B570, 0xC8B024);
            PES6_CALL(0xC8BD70, 0xC8B02C);
            PES6_CALL(0xC8C9A0, 0xC8B034);

            // The countdown lives in bits 4-5 and is re-read after the calls, which may have changed it.
            r.u64(v1, g.read<uint8_t>(flagByte));
            r.u64(v0, (r(v1) << 58) >> 62);
            if (r.s(v0) > 0)
            {
                r.s32(a0, r.u32(v0) - 1);
                r.s32(v0, -49);
                r.u64(v1, r(v1) & r(v0));
                r.u64(v0, r(a0) & 3);
                r.s32(a0, r.u32(v0) << 4);
                r.s32(v0, 0xCD0000);
                r.u64(v1, r(v1) | r(a0));
                g.write<uint8_t>(flagByte, uint8_t(r(v1)));
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0xC8B07C);
        }

        // 9A9A90. Pes6Match_IsEitherSideNonPositive (name and role inferred). The argument is a record of four
        // pointers (+00, +04, +08, +0C). 9A9B30 is called on (*+00, *+04, *+00 of the second pair) and returns a float:
        // when it is not positive the answer is 1 at once; otherwise the same call is made on the +08/+0C pair and the
        // answer is 1 when that float is not positive either. a3 carries the caller's a1 throughout.
        Result isEitherSideNonPositive(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s1, r(a1));
            r.u64(s0, r(a0));
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 4));
            r.s32(a2, g.read<uint32_t>(r.u32(s0)));
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 8));
            r.s32(a1, g.read<uint32_t>(r.u32(v1)));
            r.s32(a0, g.read<uint32_t>(r.u32(a2)));
            r.s32(a2, g.read<uint32_t>(r.u32(v0)));
            r.u64(a3, r(s1));
            PES6_CALL(0x9A9B30, 0x9A9AC0);

            c->f[1] = 0.0f;
            const bool firstNonPositive = r.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
            if (firstNonPositive)
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0x9A9B24);
            }

            // Second pair, reached with a0 loaded from +08 (the delay slot of the likely branch).
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 8));
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 4));
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 12));
            r.s32(a0, g.read<uint32_t>(r.u32(a0)));
            r.s32(a1, g.read<uint32_t>(r.u32(v1)));
            r.s32(a2, g.read<uint32_t>(r.u32(v0)));
            r.u64(a3, r(s1));
            PES6_CALL(0x9A9B30, 0x9A9AF8);

            c->f[1] = 0.0f;
            const bool secondNonPositive = r.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
            r.u64(v0, secondNonPositive ? 1 : 0);
            return frame.restoreAndReturn(0x9A9B24);
        }

        // 9A7000. Pes6Match_RunStageCheckAndFlag (name and role inferred). Argument a0 is an int and f12..f14 are
        // floats. For a non-zero a0 the 12 bytes at sp+16 are cleared, then the three floats and a0 are stored there
        // and 9A8760 runs on the object at 0xCB7730 with a0's low byte, the pointer and a0's byte 1 (signed). When the
        // callee returns 1, the byte at 0xCBA91B becomes 1 and bit 1 is set in the byte at 0xCBA9EE. Returns that code.
        Result runStageCheck(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(v0, 0);
            if (!r(a0))
            {
                r.s32(v1, 1);
                r.u64(v0, 0); // compare with 1 fails: the code is 0
                return frame.restoreAndReturn(0x9A709C);
            }

            // Clear the twelve bytes of the frame block; v0 counts them down, v1 walks them.
            const uint32_t block = g.sp() + 16;
            r.s32(v1, block);
            r.s32(v0, 12);
            for (;;)
            {
                g.write<uint8_t>(r.u32(v1), 0);
                r.s32(v0, r.u32(v0) - 1);
                r.s32(v1, r.u32(v1) + 1);
                if (!r(v0)) break;
                PES6_BACK(0x9A7044, 0x9A7030);
            }

            // Store the floats and the int at the block, then call 9A8760 on a fixed object.
            g.write<uint32_t>(g.sp() + 28, r.u32(a0));
            g.write<float>(block, c->f[12]);
            g.write<float>(block + 4, c->f[13]);
            g.write<float>(block + 8, c->f[14]);
            r.u64(a1, g.read<uint8_t>(g.sp() + 28));
            r.s32(a3, int32_t(int8_t(g.read<uint8_t>(g.sp() + 29))));
            r.s32(a2, block);
            r.s32(a0, 0xCB7730);
            PES6_CALL(0x9A8760, 0x9A706C);

            // The callee's code is compared with 1 (v1 is 1 in the delay slot of the loop branch).
            r.s32(v1, 1);
            PES6_BACK(0x9A7074, 0x9A7014);
            if (r(v0) == r(v1))
            {
                r.u64(v0, r(v1));
                r.s32(a0, 0xCBA918);
                g.write<uint8_t>(0xCBA918 + 3, uint8_t(r(v1)));
                r.u64(v1, g.read<uint8_t>(0xCBA918 + 214) | 2);
                g.write<uint8_t>(0xCBA918 + 214, uint8_t(r(v1)));
                return frame.restoreAndReturn(0x9A709C);
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0x9A709C);
        }

        // C13080. Pes6Util_FindLastWordMatch (name and role inferred). Walks 4-byte words from a1 down to a0 and calls
        // the predicate a2 with each address in a0. Returns the highest address whose call returns non-zero, or -1
        // when a2 is null, a bound is -1, the range is empty, or nothing matches. The predicate is an indirect call.
        Result findLastWordMatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t restorePc = 0xC13104;
            r.u64(s0, r(a2));
            r.u64(s1, r(a0));
            const auto notFound = [&]() {
                r.s32(v0, -1);
                return frame.restoreAndReturn(restorePc);
            };
            if (!r(s0)) return notFound();
            r.s32(v0, -1);
            if (r(s1) == r(v0)) return notFound();
            if (r(a1) == r(v0)) return notFound();
            r.u64(v0, r(a1) < r(s1));
            if (r(v0)) return notFound();
            r.u64(s2, r(a1));
            for (;;)
            {
                r.u64(a0, r(s2)); // delay slot of the indirect call
                PES6_CALL(r.u32(s0), 0xC130C0);
                r.u64(v0, uint64_t(0) < r(v0)); // sltu: the predicate's answer as a flag
                r.u64(v0, r(v0) ^ 1);           // xori: 1 when the predicate said no
                if (!r(v0))
                {
                    r.u64(v0, r(s2));
                    return frame.restoreAndReturn(restorePc);
                }
                r.s32(s2, r.u32(s2) - 4);       // delay slot of the likely branch
                r.u64(at, r(s2) < r(s1));
                if (r(at)) return notFound();
                PES6_BACK(0xC130E4, 0xC130C0);
            }
        }

        // C13110. Pes6Util_FindFirstWordMatch (name and role inferred). The ascending twin of the search above:
        // words from a0 up to a1, predicate a2 with each address in a0, the lowest matching address or -1.
        Result findFirstWordMatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t restorePc = 0xC13194;
            r.u64(s0, r(a2));
            r.u64(s1, r(a1));
            const auto notFound = [&]() {
                r.s32(v0, -1);
                return frame.restoreAndReturn(restorePc);
            };
            if (!r(s0)) return notFound();
            r.s32(v0, -1);
            if (r(a0) == r(v0)) return notFound();
            if (r(s1) == r(v0)) return notFound();
            r.u64(at, r(a0) < r(s1));
            if (!r(at)) return notFound();
            r.u64(s2, r(a0));
            for (;;)
            {
                r.u64(a0, r(s2)); // delay slot of the indirect call
                PES6_CALL(r.u32(s0), 0xC13150);
                r.u64(v0, uint64_t(0) < r(v0));
                r.u64(v0, r(v0) ^ 1);
                if (!r(v0))
                {
                    r.u64(v0, r(s2));
                    return frame.restoreAndReturn(restorePc);
                }
                r.s32(s2, r.u32(s2) + 4);
                r.u64(v0, r(s2) < r(s1));
                if (!r(v0)) return notFound();
                PES6_BACK(0xC13174, 0xC13150);
            }
        }

        // 9A2F50. Pes6Replay_UpdatePadHistoryController (docs/function_names.tsv). Runs the controller 9A36A0 when the
        // enable byte 591DD6 is set and either the mode byte 591C09 is not 5, or (mode 5) one of the predicates
        // B29E20, B29B90, B29C80 holds, tested in that order with short-circuit calls. The controller is then
        // called with the word at gp-19552 as its argument.
        Result updatePadHistoryController(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s1, 0);
            r.u64(v1, g.read<uint8_t>(0x591DD6));
            bool run = false;
            if (r(v1))
            {
                r.s32(s0, 1);
                r.u64(a0, g.read<uint8_t>(0x591C09));
                r.s32(v1, 5);
                if (r(a0) != r(v1))
                {
                    run = true;
                }
                else
                {
                    // Mode 5: the xori/sltiu pair leaves 1 here, so the predicate chain always runs.
                    r.u64(v1, (r(a0) ^ 5) < 1);
                    PES6_CALL(0xB29E20, 0x9A2FB0);
                    r.u64(v1, uint64_t(0) < r(v0));
                    if (r(v1))
                    {
                        PES6_CALL(0xB29B90, 0x9A2FC4);
                        r.u64(v1, uint64_t(0) < r(v0));
                    }
                    if (!r(v1))
                    {
                        PES6_CALL(0xB29C80, 0x9A2FD8);
                        r.u64(v1, uint64_t(0) < r(v0));
                    }
                    if (r(v1))
                    {
                        // Non-zero predicate: loop back with s0 = 1, which then sets s1 below.
                        run = true;
                        PES6_BACK(0x9A2FE4, 0x9A2F84);
                    }
                    else
                    {
                        r.u64(s0, 0);
                        PES6_BACK(0x9A2FEC, 0x9A2F84);
                    }
                }
            }

            if (run)
            {
                r.s32(s1, 1);
                r.s32(a0, g.read<uint32_t>(r.u32(gp) - 19552));
                PES6_CALL(0x9A36A0, 0x9A2FF4);
                PES6_BACK(0x9A2FFC, 0x9A2F98);
            }
            return frame.restoreAndReturn(0x9A300C);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addW13Rewrites()
    {
        auto overlay = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w13", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        overlay("Pes6Match_UpdateGoalLineCrossing", 0x9B03C0, updateGoalLineCrossing);
        overlay("Pes6Player_GetKeeperReactionDelay", 0x9B9BA0, keeperReactionDelay, 1u << v0);
        overlay("Pes6Match_CountStepsWithinLimit", 0x9F4AC0, countStepsWithinLimit, 1u << v0);
        overlay("Pes6MatchFlow_IsCornerRestartPhase16", 0xBD9F80, isCornerRestartPhase16, 1u << v0);
        overlay("Pes6Player_ResolveStateFlag", 0xA6D2E0, resolveStateFlag, 1u << v0);
        overlay("Pes6Match_RefreshTeamSlotLines", 0xB27740, refreshTeamSlotLines, 1u << v0);
        overlay("Pes6Match_SyncOverlayFlags", 0xC90C60, syncOverlayFlags);
        overlay("Pes6Match_IsEitherSideNonPositive", 0x9A9A90, isEitherSideNonPositive, 1u << v0);
        overlay("Pes6Match_RunStageCheckAndFlag", 0x9A7000, runStageCheck, 1u << v0);
        overlay("Pes6Util_FindLastWordMatch", 0xC13080, findLastWordMatch, 1u << v0);
        overlay("Pes6Util_FindFirstWordMatch", 0xC13110, findFirstWordMatch, 1u << v0);
        overlay("Pes6Replay_UpdatePadHistoryController", 0x9A2F50, updatePadHistoryController);
        overlay("Pes6Match_TickTwoBitCountdownFlag", 0xC8AFD0, tickTwoBitCountdownFlag, 1u << v0);
    }
}
