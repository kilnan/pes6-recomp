// Group c03: ten functions of the match overlay (image "game"), all reached from the ball carrier's tick 0x957640
// (docs/GAME_AI.md §16). Written by hand from the generated code and the disassembly. Names are inferred from what
// each function observably does (the role is not documented unless the name says so); the comments give the table
// addresses and the thresholds as read from the code.
//
// Contract (docs/REWRITE.md §1): the result registers, the frame bytes, every scratch register as the original leaves
// it (values and upper halves, via SET_GPR_*), FCR31, and the cycles: 8 per guest call (charged by Guest::call), 32 per
// backward branch (Guest::backEdge, a real checkpoint with the target as its resume label).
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
            void zext32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            // FCR31 bit 23 (the condition of bc1t/bc1f), as the compare instructions set it
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Frame of a function that calls others: ra at raOffset, saved s-registers in 16-byte slots below it
        // (s0 at the bottom), floats (f20 upward) at the bottom. Written at entry, restored on return.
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

        // A guest call from the original's call site: the callee's result is the caller's next input.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
        // A taken backward branch of the original: a checkpoint at the loop head.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        Result finish(Guest &g)
        {
            g.ret();
            return Result::Done;
        }

        float floatBits(uint32_t bits) { return std::bit_cast<float>(bits); }

        // 0xBDBB60. Leaf. Role inferred: a lateral side test. The first test is |f13| < 4624.0 (a dead zone on the
        // other axis); then |f12| must exceed 9224.0. v0 = 1 when f12 is positive, -1 when it is not, 0 when a test
        // fails. FCR31 keeps the last comparison made, f0/f1 keep the constants read on the way.
        Result lateralSideSign(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            c->f[13] = FPU_ABS_S(c->f[13]);
            r.u64(v0, 0);
            r.s32(v1, 0x45A14000u); // 4624.0
            c->f[0] = floatBits(r.u32(v1));
            if (!r.compare(FPU_C_OLT_S(c->f[13], c->f[0])))
                return finish(g);
            c->f[1] = FPU_ABS_S(FPU_MOV_S(c->f[12]));
            r.s32(v1, 0x46106400u); // 9224.0
            c->f[0] = floatBits(r.u32(v1));
            if (!r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                return finish(g);
            c->f[0] = floatBits(0); // mtc1 $zero
            // bc1fl: the delay slot (v0 = -1) runs only when the test fails
            r.s32(v0, r.compare(FPU_C_OLT_S(c->f[0], c->f[12])) ? 1u : 0xFFFFFFFFu);
            return finish(g);
        }

        // 0x952FE0. Leaf with one loop. Role inferred: scans the byte list at a0 (at most a1 & 255 bytes, a 255 ends it
        // early). The first byte b whose entry 0xCB5374[b] is above a3 & 255 gives the halfword at 0xCA9950 + 2b.
        // A 255 in the list, or no such byte, gives 0xFFFF. The checkpoint is the loop's backward branch.
        Result firstListEntryAboveThreshold(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t list = r.u32(a0);
            const uint32_t count = r.u32(a1) & 255u;
            const uint32_t threshold = r.u32(a2) & 255u;
            r.u64(t0, count);
            r.u64(a3, threshold);
            r.u64(t1, 0);
            r.s32(v1, 0xCB52A0u); // table base; the byte entries sit at +212
            r.s32(a1, 255);
            uint32_t i = 0;
            for (;;)
            {
                r.u64(v0, i < count ? 1u : 0u);
                if (!(i < count))
                {
                    r.u64(v0, 0xFFFF);
                    return finish(g);
                }
                const uint32_t at_i = list + i;
                r.s32(v0, at_i);
                const uint8_t b = g.read<uint8_t>(at_i);
                r.zext32(a2, b);
                if (b == 255)
                {
                    r.u64(v0, 0xFFFF);
                    return finish(g);
                }
                r.s32(v0, r.u32(v1) + b);
                const uint8_t entry = g.read<uint8_t>(r.u32(v0) + 212u);
                r.zext32(v0, entry);
                const bool above = threshold < entry;
                r.u64(at, above ? 1u : 0u);
                if (!above)
                {
                    // the halfword table at 0xCA9950 + 2b
                    r.s32(v1, uint32_t(b) << 1);
                    r.zext32(v0, g.read<uint16_t>(0xCA9950u + (uint32_t(b) << 1)));
                    return finish(g);
                }
                // next byte: t1 += 1 is the delay slot of the loop's branch, then the checkpoint
                ++i;
                r.s32(t1, i);
                PES6_BACK(0x95302C, 0x952FF8);
            }
        }

        // 0x99DEC0. Leaf with a 16-byte frame and two loops. Role inferred: copies four pairs of halfwords from the
        // table at 0xC9A3D0 into the frame, then looks a0 up among the eight words at 0xCAA2E0 and returns the frame
        // halfword at the same index, or 0xFFFF when a0 is not there. sp is lowered for the loops and restored on return.
        Result pairedHalfwordLookup(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 16;
            if (!Guest::isPlainRam(frame, 16))
                return Result::Declined;
            r.s32(spr, frame);
            auto leave = [&]() {
                r.s32(spr, frame + 16);
                g.ret();
                return Result::Done;
            };
            // loop 1: four pairs (two halfwords each) copied to the frame
            uint32_t src = 0xC9A3D0u, dst = frame;
            r.s32(a3, src);
            r.s32(a2, dst);
            r.s32(a1, 4);
            for (;;)
            {
                const uint16_t lo = g.read<uint16_t>(src);
                const uint16_t hi = g.read<uint16_t>(src + 2);
                r.s32(v1, int32_t(int16_t(lo)));
                r.s32(a1, r.u32(a1) - 1);
                r.s32(v0, int32_t(int16_t(hi)));
                g.write<uint16_t>(dst, lo);
                g.write<uint16_t>(dst + 2, hi);
                src += 4;
                dst += 4;
                r.s32(a3, src); // delay slot of the bgtz: a2 and a3 step before the branch
                r.s32(a2, dst);
                if (r.s(a1) <= 0)
                    break;
                PES6_BACK(0x99DEEC, 0x99DED4);
            }
            // loop 2: search the eight words for a0
            r.s32(v1, 0xCAA2E0u);
            r.u64(a1, 0);
            uint32_t k = 0;
            uint32_t p = 0xCAA2E0u;
            for (;;)
            {
                const uint32_t word = g.read<uint32_t>(p);
                r.s32(v0, word);
                if (r(a0) == uint64_t(int64_t(int32_t(word))))
                {
                    // found at index k: frame halfword k
                    r.zext32(v0, g.read<uint16_t>(frame + 2 * k));
                    return leave();
                }
                ++k;
                r.s32(a1, k);
                r.u64(v0, k < 8 ? 1u : 0u);
                p += 4;
                r.s32(v1, p); // delay slot of the bnez
                if (k >= 8)
                {
                    r.u64(v0, 0xFFFF);
                    return leave();
                }
                PES6_BACK(0x99DF20, 0x99DF00);
            }
        }

        // 0x959290. Framed, calls two guest functions. Role inferred: tries to apply an option to the player in a0.
        // Refused (0) when the flag at 0xCB53BD[side] is set, or when the word at gp-31080 gives a table entry for the
        // side that is set. Otherwise asks 0x959320 for a code; a code of 255 is refused, any other code is passed to
        // 0x961C80(player, code, 1, 1) and the answer is 1.
        Result tryApplyOption(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint64_t obj64 = r(a0);
            const uint32_t obj = uint32_t(obj64);
            const uint8_t side = g.read<uint8_t>(obj + 19);
            r.zext32(v1, side);
            const uint8_t flagA = g.read<uint8_t>(0xCB53BDu + side);
            r.zext32(v0, flagA);
            r.u64(s0, obj64);
            if (flagA != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x959314);
            }
            const uint32_t table = g.read<uint32_t>(r.u32(gp) - 31080u);
            const uint8_t flagB = g.read<uint8_t>(table + side);
            r.zext32(v0, flagB);
            if (flagB != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x959314);
            }
            r.s32(v0, table);
            PES6_CALL(0x959320, 0x9592DC);
            const uint32_t code = r.u32(v0) & 255u;
            r.u64(a1, code);
            r.s32(v0, 255);
            if (code == 255)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x959314);
            }
            r.s32(a2, 1); // delay slot of the taken bnel
            r.u64(a0, r(s0));
            r.u64(a3, r(a2)); // delay slot of the jal
            PES6_CALL(0x961C80, 0x959300);
            r.s32(v0, 1);
            return frame.restoreAndReturn(0x959314);
        }

        // 0x962900. Leaf with a loop over three rows. Role inferred: row = 360 * byte18 of the table at 0x5A2020; the
        // entry k matches when its halfword (row + 2k + 340) equals byte17 and its byte (row + k + 346) equals a1 & 255;
        // then the result is the byte at 0x5A217D + 360 * byte18 + k. No match gives 0.
        Result rowSlotLookup(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t rec = r.u32(a0);
            const uint8_t b18 = g.read<uint8_t>(rec + 18);
            r.zext32(a2, b18);
            r.u64(a1, r(a1) & 255u);
            r.u64(t0, 0);
            const uint32_t rowOffset = 360u * uint32_t(b18); // 45 * b18, shifted left by 3
            r.s32(a3, rowOffset);
            const uint32_t rowBase = 0x5A2020u + rowOffset;
            r.s32(a2, rowBase);
            const uint8_t b17 = g.read<uint8_t>(rec + 17);
            r.zext32(a0, b17);
            const uint32_t wanted = uint32_t(r(a1));
            for (uint32_t k = 0;;)
            {
                r.u64(v1, k);
                const uint16_t key = g.read<uint16_t>(rowBase + 2 * k + 340);
                if (uint32_t(b17) == key)
                {
                    const uint8_t b = g.read<uint8_t>(rowBase + k + 346);
                    if (wanted == b)
                    {
                        r.zext32(v0, g.read<uint8_t>(0x5A217Du + rowOffset + k));
                        return finish(g);
                    }
                }
                const uint32_t next = k + 1;
                r.s32(v0, next);
                r.u64(t0, next & 255u);
                r.u64(v0, next < 3 ? 1u : 0u);
                if (next >= 3)
                {
                    r.u64(v0, 0);
                    return finish(g);
                }
                PES6_BACK(0x96297C, 0x962930);
                k = next;
            }
        }

        // The shape shared by 0x98F410 (threshold 6016) and 0x98F370 (threshold 8729): a call of 0x98EAD0 writes the play
        // reference point (x at sp+44, z at sp+40). For side 0 the test is x > +L, for side 1 x < -L, for any other side 0.
        struct LineTest
        {
            uint32_t callSite;         // the jal to 0x98EAD0
            uint32_t jrPc;             // the return of the function
            uint32_t posBits, negBits; // +L and -L
            uint32_t farSite, farHead; // side 0, x > +L: the backward bc1f, and the `b` it lands on (returns 1)
            uint32_t nearSite, nearHead; // side 0, x <= +L: the backward `b` to the bne (returns 0)
        };

        Result beyondLine(Guest &g, const LineTest &t)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = g.sp();
            r.s32(a1, sp + 44);
            r.s32(a2, sp + 40);
            r.u64(s0, r(a0));
            PES6_CALL(0x98EAD0, t.callSite);
            const uint8_t side = g.read<uint8_t>(r.u32(s0) + 19);
            r.zext32(v1, side);
            if (side == 0)
            {
                c->f[1] = g.read<float>(sp + 44);
                r.s32(v0, t.posBits);
                c->f[0] = floatBits(t.posBits);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    // x <= +L: the `b` (with v0 = 1 in its delay slot) goes back to the bne, which fails: result 0
                    r.s32(v0, 1);
                    PES6_BACK(t.nearSite, t.nearHead);
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(t.jrPc);
                }
                // x > +L: the backward bc1f lands on the `b` with v0 = 1: result 1
                PES6_BACK(t.farSite, t.farHead);
                r.s32(v0, 1);
                return frame.restoreAndReturn(t.jrPc);
            }
            if (side == 1)
            {
                c->f[1] = g.read<float>(sp + 44);
                r.s32(v0, t.negBits);
                c->f[0] = floatBits(t.negBits);
                const bool beyond = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.u64(v0, beyond ? 1u : 0u);
                return frame.restoreAndReturn(t.jrPc);
            }
            r.u64(v0, 0); // any other side: the bne to 0x98F488
            return frame.restoreAndReturn(t.jrPc);
        }

        // 0x98F410. Framed, one guest call. Role inferred: whether the play reference point of the player in a0 is
        // beyond the line x = +6016 (side 0) or x = -6016 (side 1), in the side's attacking direction.
        Result playBeyondMidAttackLine(Guest &g)
        {
            static constexpr LineTest kTest{0x98F424, 0x98F494, 0x45BC0000u, 0xC5BC0000u,
                                            0x98F478, 0x98F460, 0x98F480, 0x98F43C};
            return beyondLine(g, kTest);
        }

        // 0x98F370. Framed, one guest call. Role inferred: the same test with the lines x = +8729 / x = -8729
        // (the penalty-area lines of the pitch, by the thresholds).
        Result playBeyondPenaltyLine(Guest &g)
        {
            static constexpr LineTest kTest{0x98F384, 0x98F3FC, 0x46086400u, 0xC6086400u,
                                            0x98F3E0, 0x98F3C4, 0x98F3E8, 0x98F39C};
            return beyondLine(g, kTest);
        }

        // 0x964DA0. Framed, two guest calls. Role inferred: 0 when the zone test 0x98F750 on the player in a0 passes,
        // or when the side's flag (0xCB5372[side]) is set; otherwise 1 when the distance 0x9B3070(player's halfword at
        // +42, a1) is at least 18433 (as a 16-bit value), else 0.
        Result farFromTargetOutsideZone(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s1, r(a0));
            r.u64(s0, r(a1)); // delay slot of the jal: runs before the callee
            PES6_CALL(0x98F750, 0x964DB4);
            if (r(v0) == 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x964E0C);
            }
            const uint8_t side = g.read<uint8_t>(r.u32(s1) + 19);
            r.zext32(v1, side);
            const uint8_t flag = g.read<uint8_t>(0xCB5372u + side);
            r.zext32(v0, flag);
            if (flag != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x964E0C);
            }
            r.zext32(a0, g.read<uint16_t>(r.u32(s1) + 42));
            r.u64(a1, r(s0)); // delay slot of the jal
            PES6_CALL(0x9B3070, 0x964DE8);
            const uint64_t dist = r(v0) & 0xFFFFu;
            r.u64(v0, dist >= 18433u ? 1u : 0u);
            return frame.restoreAndReturn(0x964E0C);
        }

        // 0x990A30. Leaf. Role inferred: compares two lanes of the 5-byte rows at 0x591E00 + 5k (k = a0 & 255) and
        // 0x591E00 + 5(k ^ 1). A = bytes 2..6 of the first row, B = bytes 2..6 of the second. Result 0 when A - B >= 51,
        // 2 when |A - B| < 51, 1 when A - B <= -51. The register finals are the last values the sums leave.
        Result compareLaneSums(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t k = r.u32(a0) & 255u;
            r.u64(v1, k);
            const uint32_t row1 = 0x591E00u + 5u * k;
            const uint32_t row2 = 0x591E00u + 5u * (k ^ 1u);
            const int32_t b2 = g.read<int8_t>(row1 + 2), b3 = g.read<int8_t>(row1 + 3), b4 = g.read<int8_t>(row1 + 4);
            const int32_t b5 = g.read<int8_t>(row1 + 5), b6 = g.read<int8_t>(row1 + 6);
            const int32_t c2 = g.read<int8_t>(row2 + 2), c3 = g.read<int8_t>(row2 + 3), c4 = g.read<int8_t>(row2 + 4);
            const int32_t c5 = g.read<int8_t>(row2 + 5), c6 = g.read<int8_t>(row2 + 6);
            const int32_t partial1 = b4 + b2 + b3; // left in t1
            const int32_t partial0 = b5 + partial1; // left in t0
            const int32_t sumA = b6 + partial0;
            const int32_t a1v = c2 + c3;
            const int32_t sumB = c6 + (c5 + (c4 + a1v));
            r.s32(t1, uint32_t(partial1));
            r.s32(t0, uint32_t(partial0));
            r.s32(a3, uint32_t(sumA));
            r.s32(a2, uint32_t(c2));
            r.s32(a1, uint32_t(a1v));
            r.s32(a0, uint32_t(c4 + a1v));
            r.s32(v1, uint32_t(sumB));
            const int32_t d = sumA - sumB;
            r.u64(at, d < 51 ? 1u : 0u);
            if (!(d < 51))
            {
                r.u64(v0, 0);
                return finish(g);
            }
            const int32_t back = sumB - sumA;
            r.s32(v0, uint32_t(back));
            const bool close = back < 51;
            r.u64(at, close ? 1u : 0u);
            r.u64(v0, close ? 2u : 1u);
            return finish(g);
        }

        // 0xBC2B50. Framed, one guest call (0xAFBAB0 on the byte at +0 of the record in a0). Role inferred: true when the
        // record's byte at +19 equals 0xCBD2A6[a2] and the bit (record byte - the call's result & 255) of the halfword
        // table at 0xCBD2A8 + 4 a1 + 2 a2 is set. Used as the "is this slot on the pitch" test of the match.
        Result recordTeamBit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t rec = r.u32(a0);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.zext32(a0, g.read<uint8_t>(rec));
            r.u64(s0, r(a2)); // delay slot of the jal
            PES6_CALL(0xAFBAB0, 0xBC2B70);
            const uint32_t code = r.u32(v0) & 255u;
            r.u64(a1, code);
            const uint32_t m = r.u32(s0);
            const uint8_t tbl = g.read<uint8_t>(0xCBD2A6u + m);
            const uint8_t p0 = g.read<uint8_t>(rec);
            r.zext32(a0, p0);
            const uint8_t q = g.read<uint8_t>(rec + 19);
            r.zext32(v1, tbl);
            const bool same = (uint32_t(tbl) ^ uint32_t(q)) == 0;
            r.u64(v0, same ? 1u : 0u);
            if (!same)
                return frame.restoreAndReturn(0xBC2BE4);
            const int32_t k = int32_t(p0) - int32_t(code); // subu a2
            r.s32(a2, uint32_t(k));
            const uint32_t lane = uint32_t(k) & 31u;
            r.s32(a0, 0xCBD2A8u);
            r.s32(v0, 1);
            r.s32(a1, r.u32(s1) << 2);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v1, r.u32(s0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, uint32_t(1u) << lane); // sllv
            const uint16_t h = g.read<uint16_t>(r.u32(v1));
            r.zext32(v1, h);
            const uint64_t masked = r(v1) & r(v0);
            r.s32(v0, uint32_t(int32_t(uint32_t(masked)) >> lane)); // srav
            r.u64(v0, r(v0) != 0 ? 1u : 0u);                         // sltu v0,$zero,v0
            return frame.restoreAndReturn(0xBC2BE4);
        }

        void registerC03(const char *name, uint32_t addr, RewriteFn fn, bool wholeRam)
        {
            Rewrite r{.name = name, .group = "cr03", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 20000, .maxCheckpoints = 64,
                      .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            r.wholeRam = wholeRam;
            add(r);
        }
    }

#undef PES6_CALL
#undef PES6_BACK

    void addC03Rewrites()
    {
        registerC03("Pes6Field_LateralSideSign", 0xBDBB60, lateralSideSign, false);
        registerC03("Pes6Util_FirstListEntryAboveThreshold", 0x952FE0, firstListEntryAboveThreshold, false);
        registerC03("Pes6Player_FarFromTargetOutsideZone", 0x964DA0, farFromTargetOutsideZone, true);
        registerC03("Pes6Match_LookupPairedHalfword", 0x99DEC0, pairedHalfwordLookup, false);
        registerC03("Pes6Player_TryApplyOption", 0x959290, tryApplyOption, true);
        registerC03("Pes6Tactic_RowSlotLookup", 0x962900, rowSlotLookup, false);
        registerC03("Pes6Ai_IsPlayBeyondMidAttackLine", 0x98F410, playBeyondMidAttackLine, true);
        registerC03("Pes6Ai_IsPlayBeyondPenaltyLine", 0x98F370, playBeyondPenaltyLine, true);
        registerC03("Pes6Ai_CompareLaneSums", 0x990A30, compareLaneSums, false);
        registerC03("Pes6Match_TestRecordTeamBit", 0xBC2B50, recordTeamBit, true);
    }
}
