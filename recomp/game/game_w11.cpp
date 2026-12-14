// Match overlay helpers: action codes of a player record, squad counts, table search, team slot clearing,
// zone and speed band tests, a fixed-point table lookup, a step solver, a phase gate, a player flag, a team float
// gate and the HUD instance updater. Hex offsets. Function names are inferred from what each routine observably
// does unless the name table gives one. The original's temporaries are reproduced as the generated code leaves
// them (see the footprint notes in each function).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cmath>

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
            // c.xx.s: the condition bit of FCR31 (bit 23) holds the result until the next compare
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Saves ra at sp+raOffset, the callee-saved s registers below it (s0 at the lowest slot when
        // saved = 1, s0..s(saved-1) upward otherwise), and f20.. at sp. Restored on return only.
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

        // A jal at `site`: the delay slot has already run, ra = site + 8 on return.
        bool callGuest(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at `site` to `head`: charged, then a real checkpoint.
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // Leaf return through the jr at jrPc.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 64-bit mult: LO and HI get the sign-extended halves, rd (when not zero) the low word.
        void product(R5900Context *c, int dest, int64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        float bitsToFloat(uint32_t bits) { return std::bit_cast<float>(bits); }

        // AB38D0. Action code of a player record: the byte at +16 is returned when it is one of
        // the seven codes {65, 10, 9, 8, 4, 6, 5}; otherwise the halfword at +1A under the same test;
        // otherwise the byte is returned unchanged. The codes are left in t3..a1 as the search goes.
        Result pickActionCode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            static constexpr uint32_t codes[] = {65, 10, 9, 8, 4, 6, 5};
            static constexpr int codeRegs[] = {t3, t2, t1, t0, a3, a2, a1};
            const uint32_t rec = r.u32(a0);

            r.u64(v0, g.read<uint8_t>(rec + 22));
            for (size_t i = 0; i < 7; ++i)
            {
                r.s32(codeRegs[i], codes[i]);
                if (r(v0) == codes[i])
                {
                    r.u64(v0, r(v0) & 0xFF);
                    return leafReturn(g, 0xAB3980);
                }
            }
            r.u64(v1, g.read<uint16_t>(rec + 26));
            for (size_t i = 0; i < 7; ++i)
            {
                if (r(v1) == codes[i])
                {
                    r.u64(v0, r(v1) & 0xFFFF);
                    return leafReturn(g, 0xAB3980);
                }
            }
            return leafReturn(g, 0xAB3980); // v0 keeps the byte
        }

        // B27650. Counts the on-pitch players of one side. The side is 2 (slots 2..11) or 13
        // (slots 13..22) of the match player table at 58E5B0, chosen by a0 != 0. A slot counts when its
        // +2C flag is set and its +16 id is not 255. Role inferred.
        Result countSideActivePlayers(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t roster = game::kMatchPlayers, playerSize = game::kMatchPlayerSize;
            constexpr uint32_t emptyId = 255;

            r.u64(v0, 0);
            const int32_t firstSlot = r(a0) != 0 ? 13 : 2;
            r.s32(a2, firstSlot);
            r.s32(a1, roster + uint32_t(firstSlot) * playerSize);
            r.s32(a0, emptyId);
            r.s32(a2, 1);
            for (;;)
            {
                // Ten records: a2 runs 1..10, a1 steps through the records.
                r.s32(v1, g.read<uint32_t>(r.u32(a1) + 4));          // record's pointer at +4
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + 44));          // +2C active flag
                if (r(v1) != 0)
                {
                    r.u64(v1, g.read<uint8_t>(r.u32(a1) + 22));      // +16 id
                    if (r(v1) != r(a0)) r.s32(v0, r.u32(v0) + 1);
                }
                r.s32(a2, r.u32(a2) + 1);
                r.u64(v1, r.s(a2) < 11);
                r.s32(a1, r.u32(a1) + int32_t(playerSize));
                if (!r(v1)) break;
                if (loopBack(g, 0xB276C0, 0xB27698)) return Result::Resumed;
            }
            return leafReturn(g, 0xB276C8);
        }

        // C13640. Searches the 4-byte records from a0 + 4 up to the end pointer of the table at CBFAA0
        // (its size is the halfword at CCACC2, times 4). A record matches when its byte at +2 equals one
        // of the a2 key bytes at a1 (checked from the last one down). Returns the record address, or -1.
        // Role inferred (keyed record lookup).
        Result findKeyedRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};

            r.s32(v0, uint32_t(-1));
            if (r(a0) == r(v0) || r(a1) == 0) return leafReturn(g, 0xC136CC); // v0 = -1

            r.s32(v1, 0xCC0000);
            r.s32(v0, 0x10000);
            r.s32(v1, r.u32(v1) - 1376);                       // table base CBFAA0
            r.s32(a0, r.u32(a0) + 4);                          // first record
            r.s32(v0, r.u32(v1) + r.u32(v0));                  // CCFAA0
            r.u64(v0, g.read<uint16_t>(r.u32(v0) - 19934));    // record count at CCACC2
            r.s32(v0, r.u32(v0) << 2);
            r.s32(a3, r.u32(v1) + r.u32(v0));                  // end of records
            r.u64(at, r(a0) < r(a3));
            if (!r(at))
            {
                r.s32(v0, uint32_t(-1));
                return leafReturn(g, 0xC136CC);
            }
            for (;;)
            {
                // Record byte at +2 is the key of this record.
                r.u64(v0, g.read<uint8_t>(r.u32(a0) + 2));
                r.u64(t0, r(a2));
                if (r(a2) != 0)
                {
                    r.u64(v1, r(v0) & 0xFF);
                    for (;;)
                    {
                        r.s32(t0, r.u32(t0) - 1);
                        r.s32(v0, r.u32(a1) + r.u32(t0));
                        r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                        if (r(v1) == r(v0))
                        {
                            r.u64(v0, r(a0));
                            return leafReturn(g, 0xC136CC);
                        }
                        if (!r(t0)) break;
                        if (loopBack(g, 0xC136AC, 0xC13690)) return Result::Resumed;
                    }
                }
                r.s32(a0, r.u32(a0) + 4);
                r.u64(v0, r(a0) < r(a3));
                if (!r(v0))
                {
                    r.s32(v0, uint32_t(-1));
                    return leafReturn(g, 0xC136CC);
                }
                if (loopBack(g, 0xC136C0, 0xC13680)) return Result::Resumed;
            }
        }

        // C23BF0. Walks the 22 team blocks (64 bytes each, from CB52A0). A block whose byte at +6CC equals
        // the first byte of the argument has its 64 bytes from +6BC cleared. Role inferred.
        Result clearMatchingTeamSlots(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            constexpr uint32_t teamBlocks = 0xCB52A0, blockSize = 64, blockCount = 22;
            r.u64(s2, r(a0));
            r.u64(s1, 0);
            r.s32(s0, teamBlocks);
            for (;;)
            {
                r.u64(a0, g.read<uint8_t>(r.u32(s0) + 1740));
                r.u64(v1, g.read<uint8_t>(r.u32(s2)));
                if (r(a0) == r(v1))
                {
                    r.s32(a0, r.u32(s0) + 1724);      // +6BC, the block to clear
                    r.u64(a1, 0);
                    r.s32(a2, blockSize);
                    if (!callGuest(g, 0x1C48E8, 0xC23C44)) return Result::Resumed; // memset
                    if (loopBack(g, 0xC23C4C, 0xC23C28)) return Result::Resumed;
                }
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v1, r.s(s1) < blockCount);
                r.s32(s0, r.u32(s0) + blockSize);    // delay slot: runs before the test below
                if (!r(v1)) break;
                if (loopBack(g, 0xC23C30, 0xC23C14)) return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC23C68);
        }

        // 98F0C0. Two-bound band test. The float at +E8 must satisfy |x| <= C_A (bits 45A14000), else the
        // result is 0. Then the byte in a1 picks the second test on the float at +E0: nonzero requires it to be
        // below C_B (bits C6106400) and returns 1 when it is; zero requires it to be <= C_C (bits 46106400) and
        // returns 0 when it is, 1 otherwise. Role inferred (speed or distance band).
        Result testSideSpeedBand(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            c->f[0] = g.read<float>(r.u32(a0) + 232);
            c->f[1] = std::fabs(c->f[0]);
            c->f[0] = bitsToFloat(0x45A14000u);
            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                r.u64(v0, 0);
                return leafReturn(g, 0x98F140);
            }
            r.u64(v0, r(a1) & 0xFF);
            c->f[1] = g.read<float>(r.u32(a0) + 224);
            if (r(v0) != 0)
            {
                c->f[0] = bitsToFloat(0xC6106400u);
                r.s32(v0, 0xC6106400u);
                r.u64(v0, r.compare(FPU_C_OLT_S(c->f[1], c->f[0])) ? 1 : 0);
                return leafReturn(g, 0x98F140);
            }
            c->f[0] = bitsToFloat(0x46106400u);
            r.s32(v0, 0x46106400u);
            r.u64(v0, r.compare(FPU_C_OLE_S(c->f[1], c->f[0])) ? 0 : 1);
            return leafReturn(g, 0x98F140);
        }

        // 9F42B0. Scaled table lookup. Bytes +17 (y) and +18 (x) of the record index a 2-D table at 592980: the
        // element is at 592980 + 105*256*x + 840*y, and its byte at +140 gives m = (byte >> 2) + 148. Then
        // LO/HI take the product a1 * m (rd = a0 gets its low word), a second product m * low word sets LO/HI
        // again, and the result is ((HI + low) >> 7) plus the sign bit of low. Role inferred.
        Result lookup2DScaled(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t table = 0x592980;

            r.u64(a2, g.read<uint8_t>(r.u32(a0) + 18));      // x
            r.u64(v1, g.read<uint8_t>(r.u32(a0) + 17));      // y
            r.s32(a2, r.u32(a2) * 15);                       // x*16 - x
            r.s32(a0, table);
            r.s32(v1, r.u32(v1) * 15);                       // y*16 - y
            r.s32(a2, r.u32(a2) * 7);                        // 105x
            r.s32(v0, r.u32(v1) * 7);                        // 105y
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);                       // 840y
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 140));
            r.s32(v0, (r.u32(v0) >> 2) + 148);               // m

            const int64_t firstProduct = int64_t(GPR_S32(c, a1)) * int32_t(r.u32(v0));
            product(c, a0, firstProduct);                    // a0 = low word, LO/HI set
            const int64_t secondProduct = int64_t(int32_t(r.u32(v0))) * int64_t(GPR_S32(c, a0));
            product(c, 0, secondProduct);                    // LO/HI again, rd untouched

            const uint32_t sign = r.u32(a0) >> 31;
            r.u64(v1, sign);
            const int32_t hi = int32_t(c->hi);
            const int32_t sum = int32_t(uint32_t(hi) + r.u32(a0));
            r.s32(v0, uint32_t(sum >> 7));
            r.s32(v0, r.u32(v0) + sign);
            return leafReturn(g, 0x9F4324);
        }

        // 9F4DC0. f2 is the float behind the pointer at gp-7EA4 and f12 the input. When f12 == f2 the result is
        // trunc((float(a0) + f2/2) / f2). Otherwise it counts steps of f12 (from 1, up to 255) while the running
        // sum stays at or below float(a0) - f2/2. Role inferred (step count / rounded quotient).
        Result solveStepCount(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            c->f[2] = g.read<float>(r.u32(v0));
            const bool equal = r.compare(FPU_C_EQ_S(c->f[12], c->f[2]));
            if (equal)
            {
                r.s32(v0, 0x40000000u);                                 // delay slot of the likely branch
                c->f[0] = bitsToFloat(0x40000000u);                     // 2.0
                c->f[1] = ps2::fromInt(int32_t(r.u32(a0)));
                c->f[0] = g.fdiv(c->f[2], c->f[0]);
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                c->f[0] = g.fdiv(c->f[0], c->f[2]);
                r.s32(v0, FPU_CVT_W_S(c->f[0]));
                return leafReturn(g, 0x9F4E44);
            }

            r.s32(v1, 0x40000000u);
            r.s32(v0, 1);
            c->f[1] = ps2::fromInt(int32_t(r.u32(a0)));
            c->f[0] = bitsToFloat(0x40000000u);
            c->f[0] = g.fdiv(c->f[2], c->f[0]);
            c->f[0] = ps2::sub(c->f[1], c->f[0]);
            c->f[3] = 0.0f;
            for (;;)
            {
                c->f[3] = ps2::add(c->f[3], c->f[12]);
                if (!r.compare(FPU_C_OLE_S(c->f[3], c->f[0]))) break;
                r.s32(v0, r.u32(v0) + 1);
                r.u64(v1, r.s(v0) < 255);
                if (!r(v1)) break;
            }
            return leafReturn(g, 0x9F4E44);
        }

        // BCC4E0. Phase gate. If the byte at 591C09 is 5 the gate is open (returns 1). Otherwise
        // 29A0A0 is asked: 2 closes it (0), 0 asks 9E1C90 with a0 = 1 and opens it when that returns 8,
        // any other answer opens it (1). Role inferred.
        Result phaseGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(v1, g.read<uint8_t>(0x591C09));
            r.s32(v0, 5);
            if (r(v1) == 5)
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xBCC564);
            }
            if (!callGuest(g, 0x29A0A0, 0xBCC504)) return Result::Resumed;
            r.s32(v1, 2);
            if (r(v0) == 2)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBCC564);
            }
            if (r(v0) != 0)
            {
                r.s32(v1, 4);
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xBCC564);
            }
            r.s32(a0, 1);
            if (!callGuest(g, 0x9E1C90, 0xBCC534)) return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 8);
            r.u64(v0, r(v1) == r(v0) ? 1 : 0);
            return frame.restoreAndReturn(0xBCC564);
        }

        // Shared body of 98F4A0, 98F6C0 and 98F750. 98EAD0 writes two floats of a player (the first one, at
        // sp+44, is x). The byte at +13 selects one of two tests on x: flag 0 and flag 1 each compare x with a
        // bound (lt = x < bound, otherwise x <= bound) and return ifTrue or ifFalse. Any other flag returns 0.
        struct ZoneTest
        {
            bool lessThan;
            uint32_t bound;
            int ifTrue, ifFalse;
        };

        Result pitchZone(Guest &g, const ZoneTest &flag0, const ZoneTest &flag1, uint32_t jrPc)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s0, r(a0));
            r.s32(a1, r.u32(spr) + 44);
            r.s32(a2, r.u32(spr) + 40);
            if (!callGuest(g, 0x98EAD0, 0x98F4B4)) return Result::Resumed;
            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 19));
            const ZoneTest *test = nullptr;
            if (r(v1) == 0) test = &flag0;
            else if (r(v1) == 1) test = &flag1;
            if (!test)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(jrPc);
            }
            c->f[1] = g.read<float>(r.u32(spr) + 44);
            c->f[0] = bitsToFloat(test->bound);
            const bool holds = test->lessThan ? r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))
                                              : r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
            r.s32(v0, holds ? test->ifTrue : test->ifFalse);
            return frame.restoreAndReturn(jrPc);
        }

        // 98F4A0. Flag 0: x <= bits 453C0000 gives 0, else 1. Flag 1: x < bits C53C0000 gives 1, else 0.
        Result pitchZoneA(Guest &g)
        {
            return pitchZone(g, ZoneTest{false, 0x453C0000u, 0, 1}, ZoneTest{true, 0xC53C0000u, 1, 0}, 0x98F524);
        }

        // 98F6C0. Flag 0: x < bits C5BC0000 gives 1, else 0. Flag 1: x <= bits 45BC0000 gives 0, else 1.
        Result pitchZoneB(Guest &g)
        {
            return pitchZone(g, ZoneTest{true, 0xC5BC0000u, 1, 0}, ZoneTest{false, 0x45BC0000u, 0, 1}, 0x98F744);
        }

        // 98F750. Flag 0: x < bits C53C0000 gives 1, else 0. Flag 1: x <= bits 453C0000 gives 0, else 1.
        Result pitchZoneC(Guest &g)
        {
            return pitchZone(g, ZoneTest{true, 0xC53C0000u, 1, 0}, ZoneTest{false, 0x453C0000u, 0, 1}, 0x98F7D4);
        }

        // 9D8B80. Action flag of the player at a0: 0 when the byte equals the one at 591E4C, else the slot
        // number from 997E10 (255 = none) selects a 40-byte record at 592803; that record's first byte
        // below 2 gives 1, otherwise the byte at 592804 + the offset decides. Role inferred.
        Result hasActionFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(v1, g.read<uint8_t>(r.u32(a0)));
            r.u64(v0, g.read<uint8_t>(0x591E4C));
            if (r(v1) == r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x9D8C04);
            }
            if (!callGuest(g, 0x997E10, 0x9D8BA4)) return Result::Resumed;
            r.u64(a0, r(v0) & 0xFF);
            r.s32(v0, 255);
            if (r(a0) == r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x9D8C04);
            }
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));           // 5 * slot
            r.s32(v0, r.u32(v0) + 10243);               // 592803
            r.s32(v1, r.u32(v1) << 3);                  // 40 * slot
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            r.u64(at, r(v0) < 2);
            if (r(at))
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0x9D8C04);
            }
            r.s32(v0, 0x590000);
            r.s32(v0, r.u32(v0) + 10244);               // 592804
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            r.u64(v0, 0 < r(v0) ? 1 : 0);
            return frame.restoreAndReturn(0x9D8C04);
        }

        // B35AA0. Two calls to 27D0B0 (a1 = 12, then 13) on the pointer in a0. The float at 591E70 is taken
        // before the second call (f20) and tested against bits C3000000 (-128.0), then a fresh load of the same
        // float is tested too. The result is 1 when both are below it, else 0. Role inferred.
        Result teamFloatGate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 2, 1};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0));
            r.s32(a1, 12);
            r.u64(s0, 0);
            r.s32(a0, g.read<uint32_t>(r.u32(s1)));
            if (!callGuest(g, 0x27D0B0, 0xB35AC0)) return Result::Resumed;

            r.s32(v0, 0x590000);
            r.s32(a0, g.read<uint32_t>(r.u32(s1)));
            c->f[20] = g.read<float>(0x591E70);
            r.s32(a1, 13);
            if (!callGuest(g, 0x27D0B0, 0xB35AD4)) return Result::Resumed;

            r.s32(v0, 0x590000);
            r.s32(v1, 0xC3000000u);
            c->f[0] = bitsToFloat(0xC3000000u);                  // -128.0
            const bool firstBelow = r.compare(FPU_C_OLT_S(c->f[20], c->f[0]));
            c->f[1] = g.read<float>(0x591E70);                   // delay slot: always runs
            if (firstBelow && r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))) r.s32(s0, 1);
            r.u64(v0, r(s0));
            return frame.restoreAndReturn(0xB35B1C);
        }

        // C6F390. Two HUD instances: pointers at CCBBF0 and records at CCBC00 (stride 64). Each pass stores the
        // pass index at gp-0x4B5C (in the delay slot, so on every pass) and, for a live pointer whose byte +21
        // has bit 1 or bit 2 set, calls the component updater C6E900 with that byte as a0. Name from the table.
        Result updateTwoInstances(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            constexpr uint32_t pointers = 0xCCBBF0, records = 0xCCBC00;
            r.u64(s2, 0);
            r.s32(s1, pointers);
            r.s32(s0, records);
            for (;;)
            {
                r.s32(v1, g.read<uint32_t>(r.u32(s1)));
                g.write<uint32_t>(r.u32(gp) - 19292, r.u32(s2));       // delay slot of the test below
                if (r(v1) != 0)
                {
                    r.u64(a0, g.read<uint8_t>(r.u32(s0) + 33));
                    r.u64(v1, (r(a0) >> 1) & 1);
                    bool update = r(v1) != 0;
                    if (!update)
                    {
                        r.u64(v1, (r(a0) >> 2) & 1);
                        update = r(v1) != 0;
                    }
                    if (update && !callGuest(g, 0xC6E900, 0xC6F3E8)) return Result::Resumed;
                }
                r.s32(s2, r.u32(s2) + 1);
                r.u64(v1, r.s(s2) < 2);
                r.s32(s1, r.u32(s1) + 4);
                r.s32(s0, r.u32(s0) + 64);                             // delay slot
                if (!r(v1)) break;
                if (loopBack(g, 0xC6F3FC, 0xC6F3B8)) return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC6F414);
        }
    }

    void addW11Rewrites()
    {
        auto w11 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t stackBytes, bool wholeRam) {
            Rewrite r{.name = name, .group = "w11", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        // leaves (no guest calls, no stack): stackBytes 0; functions that call write their frames
        w11("Pes6Player_PickActionCode", 0xAB38D0, pickActionCode, 1u << v0, 0, false);
        w11("Pes6Match_CountSideActivePlayers", 0xB27650, countSideActivePlayers, 1u << v0, 0, false);
        w11("Pes6Table_FindKeyedRecord", 0xC13640, findKeyedRecord, 1u << v0, 0, false);
        w11("Pes6Team_ClearMatchingSlotBlocks", 0xC23BF0, clearMatchingTeamSlots, 0, 4096, true);
        w11("Pes6Player_TestSideSpeedBand", 0x98F0C0, testSideSpeedBand, 1u << v0, 0, false);
        // excluded 14/12: the windowed differential check finds a difference
        // w11("Pes6Table_Lookup2DScaled", 0x9F42B0, lookup2DScaled, 1u << v0, 0, false);
        // excluded 14/12: the match with a human player diverges with it alone (bisection to vb5200, 14/12)
        // w11("Pes6Ai_SolveStepCount", 0x9F4DC0, solveStepCount, 1u << v0, 0, false);
        w11("Pes6Match_CheckPhaseGate", 0xBCC4E0, phaseGate, 1u << v0, 4096, true);
        // excluded 14/12: the match with a human player diverges with it alone (bisection, 14/12)
        // w11("Pes6Player_TestPitchZoneA", 0x98F4A0, pitchZoneA, 1u << v0, 4096, true);
        // excluded 14/12: the shared helper calls 0x98EAD0 with zone A call site 0x98F4B4 (windowed check: stack byte differs)
        // w11("Pes6Player_TestPitchZoneB", 0x98F6C0, pitchZoneB, 1u << v0, 4096, true);
        // excluded 14/12: same shared-helper call-site bug as 0x98F6C0
        // w11("Pes6Player_TestPitchZoneC", 0x98F750, pitchZoneC, 1u << v0, 4096, true);
        w11("Pes6Player_HasActionFlag", 0x9D8B80, hasActionFlag, 1u << v0, 4096, true);
        w11("Pes6Team_CheckFloatGate", 0xB35AA0, teamFloatGate, 1u << v0, 4096, true);
        w11("Pes6Hud_UpdateComponent26Instances", 0xC6F390, updateTwoInstances, 0, 4096, true);
    }
}
