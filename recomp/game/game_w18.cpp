// Match overlay: record predicates and small match helpers (group "w18").
// Hex offsets. Every rewrite here reproduces the registers the original leaves behind (scratch registers
// included, full 128-bit values), the FPU compare flag of FCR31 and the emulated cycles of the original.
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
            // c.xx.s: the condition goes to FCR31 bit 23 (the bc1t/bc1f that follow read it)
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Stack frame of a function that calls out: the return address at sp+raOffset (sd), the saved
        // registers below it (sq, s0 first), the floats at the bottom (swc1). Written on entry, read back on return.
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

        // HI/LO of a 32-bit DIV (quotient in LO, remainder in HI, both sign-extended as the R5900 writes them).
        void divide32(R5900Context *c, int32_t value, int32_t divisor)
        {
            c->lo = int64_t(int32_t(value / divisor));
            c->hi = int64_t(int32_t(value % divisor));
        }

        // The index into the 576-byte records at 0x58E5B0 for a table entry: 255 means "none" and gives record 1,
        // any other entry is reduced modulo 23 (the DIV sets HI/LO).
        uint32_t recordIndex(R5900Context *c, uint64_t entry)
        {
            if (entry == 255) return 1;
            divide32(c, int32_t(entry), 23);
            return uint32_t(c->hi);
        }

        // a09230. Role inferred: a0 is a record whose byte +0 is an id, and byte +19 a slot. Two tables of bytes at
        // 0x591E4F and 0x591E50 (two per slot) list ids the record may match: a match answers 1. Otherwise the first
        // table entry picks a 576-byte record at 0x58E5B0 that the guest function 0x997EB0 tests (its result is the
        // answer, 0 ends the test); if that fails, the second entry picks another record and its result is the answer.
        Result testSlotIdentity(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const auto answer = [&](bool value) {
                r.u64(v0, value ? 1 : 0);
                return frame.restoreAndReturn(0xA09320);
            };

            const uint32_t rec = r.u32(a0);
            r.u64(s0, r(a0));
            const uint32_t slot = g.read<uint8_t>(rec + 19);
            r.u64(a1, slot << 1);
            r.u64(v1, g.read<uint8_t>(rec));
            r.u64(a0, g.read<uint8_t>(0x591E4Fu + (slot << 1)));
            if (r(v1) == r(a0)) return answer(true);
            r.u64(v0, g.read<uint8_t>(0x591E50u + (slot << 1)));
            if (r(v1) == r(v0)) return answer(true);

            // first record test
            const uint32_t index1 = recordIndex(c, r(a0));
            r.s32(v1, 576 * index1);
            r.s32(v0, 0x58E5B0);
            r.s32(a0, 0x58E5B0 + 576 * index1);
            c->branch_pc = 0xA092A8;
            c->in_delay_slot = false;
            if (!g.call(0x997EB0, 0xA092A8)) return Result::Resumed;
            if (r(v0) == 0) return answer(false);

            // second record test: the slot is read again (the callee may have changed it)
            const uint32_t slot2 = g.read<uint8_t>(r.u32(s0) + 19);
            r.u64(a0, slot2 << 1);
            r.u64(v1, g.read<uint8_t>(0x591E50u + (slot2 << 1)));
            const uint32_t index2 = recordIndex(c, r(v1));
            r.s32(v1, 576 * index2);
            r.s32(v0, 0x58E5B0);
            r.s32(a0, 0x58E5B0 + 576 * index2);
            c->branch_pc = 0xA09300;
            c->in_delay_slot = false;
            if (!g.call(0x997EB0, 0xA09300)) return Result::Resumed;
            return answer(r(v0) != 0);
        }

        // b64fd0. Role inferred: a0 is a handle P whose first word is a state record S. Calls 0xB2ACF0 on P, then
        // clamps the word S+28 into the band [s1-512, s1+512] around the value s1 it had before that call (a
        // position/scroll-style limit). It then runs 0x207D10 and 0x208610 on S+4; if 0x207D10 returns 0 it
        // returns. Otherwise it reads the byte 0x591F24: 5, 3, 6 or 2 makes it call 0xB64040 on P and, if that
        // returns 0, set S+22 = 253 and S+24 = 5; any other value sets S+22 = 253 and S+24 = 0. Both loops
        // back to the common exit are backward branches (checkpoints), and the clamp branch is one too.
        Result refreshClampedField(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            const auto finish = [&] { return frame.restoreAndReturn(0xB650D8); };

            const uint32_t handle = r.u32(a0);
            const uint32_t record = g.read<uint32_t>(handle);
            r.s32(v0, record);
            r.s32(s1, g.read<int32_t>(record + 28)); // the reference value
            r.u64(s0, r(a0));
            c->branch_pc = 0xB64FE8;
            c->in_delay_slot = false;
            if (!g.call(0xB2ACF0, 0xB64FE8)) return Result::Resumed;

            // clamp the field to [reference - 512, reference + 512]
            const uint32_t record2 = g.read<uint32_t>(r.u32(s0));
            const uint32_t field = record2 + 28;
            r.s32(v1, record2);
            r.s32(v0, r.u32(s1) + 512);
            r.s32(a0, field);
            const int32_t value = g.read<int32_t>(field);
            r.s32(v1, value);
            r.u64(at, r.s(v0) < r.s(v1));
            if (r(at))
            {
                g.write<uint32_t>(field, r.u32(v0));
                c->branch_pc = 0xB6503C;
                c->in_delay_slot = false;
                if (g.backEdge(0xB65020)) return Result::Resumed;
            }
            else
            {
                r.s32(v0, r.u32(s1) - 512);
                r.u64(at, r.s(v1) < r.s(v0));
                if (r(at)) g.write<uint32_t>(field, r.u32(v0));
            }

            // the common part: 0x207D10 on the record's +4 word
            r.s32(v0, g.read<int32_t>(r.u32(s0)));
            r.s32(a0, g.read<int32_t>(r.u32(v0) + 4));
            c->branch_pc = 0xB65024;
            c->in_delay_slot = false;
            if (!g.call(0x207D10, 0xB65024)) return Result::Resumed;
            if (!r(v0)) return finish();

            // 0x208610 on the same word
            r.s32(v0, g.read<int32_t>(r.u32(s0)));
            r.s32(a0, g.read<int32_t>(r.u32(v0) + 4));
            c->branch_pc = 0xB65048;
            c->in_delay_slot = false;
            if (!g.call(0x208610, 0xB65048)) return Result::Resumed;

            // the state byte decides which handler runs
            const uint8_t mode = g.read<uint8_t>(0x591F24u);
            r.u64(a1, mode);
            uint32_t lastV1 = 0x590000u;
            bool matched = mode == 5;
            if (!matched) { lastV1 = 3; matched = mode == 3; }
            if (!matched) { lastV1 = 6; matched = mode == 6; }
            if (!matched) { lastV1 = 2; matched = mode == 2; }
            if (!matched)
            {
                r.s32(v1, g.read<int32_t>(r.u32(s0)));
                r.s32(a0, 253);
                g.write<uint8_t>(r.u32(v1) + 22, uint8_t(r.u32(a0)));
                r.s32(v1, g.read<int32_t>(r.u32(s0)));
                g.write<uint16_t>(r.u32(v1) + 24, 0); // sh zero (delay slot of the backward b)
                c->branch_pc = 0xB65098;
                c->in_delay_slot = false;
                if (g.backEdge(0xB65034)) return Result::Resumed;
                return finish();
            }

            r.s32(v1, lastV1);
            r.u64(a0, r(s0));
            c->branch_pc = 0xB650A0;
            c->in_delay_slot = false;
            if (!g.call(0xB64040, 0xB650A0)) return Result::Resumed;
            if (r(v0)) return finish();

            r.s32(v1, g.read<int32_t>(r.u32(s0)));
            r.u64(a1, 253);
            r.s32(a0, 5);
            g.write<uint8_t>(r.u32(v1) + 22, 253);
            r.s32(v1, g.read<int32_t>(r.u32(s0)));
            g.write<uint16_t>(r.u32(v1) + 24, 5);
            c->branch_pc = 0xB650C4;
            c->in_delay_slot = false;
            if (g.backEdge(0xB65034)) return Result::Resumed;
            return finish();
        }

        // bfb3b0. Role inferred: a setup/phase step with three counters (s4 = 46 step limit, s3 and s1, and s2 = 23).
        // It asks 0xBF65B0; if that is true it sends codes 7, 8, 9 to 0xC010E0, reloads the counters (s4 = 10,
        // s3 = byte 0xCBD269, s1 = 1) and continues. The mode byte 0x591C09 selects a check (0xB29C50, only when
        // the mode is 5), then while the step is below 46 it calls 0xC01540 with the counters; finally 0xC01090
        // with 10, and when that is nonzero it calls 0xC00D60 and 0xBFA810 with the low byte of the result.
        // Returns the step in v0 (s4), or the result of the last check.
        Result advanceSetupPhase(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(s4, 46);
            r.s32(s3, 23);
            r.u64(s2, r(s3));
            r.s32(s1, 12);
            r.s32(s0, 6);
            c->branch_pc = 0xBFB3DC;
            c->in_delay_slot = false;
            if (!g.call(0xBF65B0, 0xBFB3DC)) return Result::Resumed;

            if (r(v0))
            {
                // codes 7, 8, 9 to 0xC010E0, then the counters are reloaded and the head runs again
                r.s32(a0, 7);
                c->branch_pc = 0xBFB43C;
                if (!g.call(0xC010E0, 0xBFB43C)) return Result::Resumed;
                r.s32(a0, 8);
                c->branch_pc = 0xBFB444;
                if (!g.call(0xC010E0, 0xBFB444)) return Result::Resumed;
                r.s32(a0, 9);
                c->branch_pc = 0xBFB44C;
                if (!g.call(0xC010E0, 0xBFB44C)) return Result::Resumed;
                r.s32(s4, 10);
                r.u64(s3, g.read<uint8_t>(0xCBD269u));
                r.s32(s1, 1);
                c->branch_pc = 0xBFB460;
                if (g.backEdge(0xBFB3EC)) return Result::Resumed;
            }

            // the head: the mode byte (v0 = byte, v1 = 5)
            const uint8_t mode = g.read<uint8_t>(0x591C09u);
            r.u64(v0, mode);
            r.s32(v1, 5);
            bool toL3 = false;
            if (mode == 5)
            {
                c->branch_pc = 0xBFB468;
                if (!g.call(0xB29C50, 0xBFB468)) return Result::Resumed;
                if (!r(v0))
                {
                    c->branch_pc = 0xBFB470;
                    if (g.backEdge(0xBFB424)) return Result::Resumed;
                    toL3 = true;
                }
                else
                {
                    r.u64(at, r.s(s4) < 46); // slti in the delay slot of the backward b
                    c->branch_pc = 0xBFB478;
                    if (g.backEdge(0xBFB404)) return Result::Resumed;
                }
            }
            else
            {
                r.u64(at, r.s(s4) < 46);
            }

            // the step loop body: 0xC01540 with the counters while the step is below 46
            if (!toL3 && r(at))
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                r.u64(a2, r(s2));
                r.u64(a3, r(s1));
                r.u64(t0, r(s0));
                c->branch_pc = 0xBFB41C;
                if (!g.call(0xC01540, 0xBFB41C)) return Result::Resumed;
            }

            // 0xC01090 with 10; a nonzero answer goes on to the two final calls
            r.s32(a0, 10);
            c->branch_pc = 0xBFB424;
            if (!g.call(0xC01090, 0xBFB424)) return Result::Resumed;
            if (r(v0))
            {
                r.s32(a0, 10);
                c->branch_pc = 0xBFB480;
                if (!g.call(0xC00D60, 0xBFB480)) return Result::Resumed;
                r.u64(a0, r(v0) & 0xFF);
                r.s32(a1, 1);
                c->branch_pc = 0xBFB48C;
                if (!g.call(0xBFA810, 0xBFB48C)) return Result::Resumed;
                c->branch_pc = 0xBFB494;
                if (g.backEdge(0xBFB434)) return Result::Resumed;
            }

            r.u64(v0, r(s4));
            return frame.restoreAndReturn(0xBFB4B4);
        }

        // bbbc10. Pes6Cam_UpdateSequenceMode (docs/function_names.tsv). The mode byte 0x5E24B0 (1..5) selects a
        // camera-sequence step: modes 1 calls 0xBBCC90 alone; modes 2, 3, 4 call 0x2A6B20; mode 5 calls 0x295D40
        // and then 0x2A6B20. Modes 2 to 5 then add 1.0 to the float sequence counter at 0x5E24BC. Other modes do nothing.
        Result updateSequenceMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            const uint8_t mode = g.read<uint8_t>(0x5E24B0u);
            r.u64(a0, mode);
            // the frame counter: f0 = counter + 1.0, stored back (lui v1 and a0 leave 0x5E0000 and 1.0's bits behind)
            const auto advanceCounter = [&] {
                c->f[1] = g.read<float>(0x5E24BCu);
                c->f[0] = std::bit_cast<float>(0x3F800000u);
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                g.write<float>(0x5E24BCu, c->f[0]);
                r.s32(v1, 0x5E0000);
                r.s32(a0, 0x3F800000);
            };
            const auto callStep = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };

            switch (mode)
            {
            case 5:
                r.s32(v1, 5);
                if (!callStep(0x295D40, 0xBBBCF8)) return Result::Resumed;
                if (!callStep(0x2A6B20, 0xBBBD00)) return Result::Resumed;
                advanceCounter();
                break;
            case 4:
            case 3:
            case 2:
                r.s32(v1, mode);
                if (!callStep(0x2A6B20, mode == 4 ? 0xBBBCCC : mode == 3 ? 0xBBBCA0 : 0xBBBC74)) return Result::Resumed;
                advanceCounter();
                break;
            case 1:
                r.s32(v1, 1);
                if (!callStep(0xBBCC90, 0xBBBC64)) return Result::Resumed;
                break;
            default:
                r.s32(v1, 1);
                break;
            }
            return frame.restoreAndReturn(0xBBBD2C);
        }

        // The window test of c679c0 (role inferred): the entity's +20 halfword times the float at +16 of the block
        // that gp-32252 points to must be below the entity's float +224 (else false). Then the signs of the block's
        // float +24 and of the entity's float +232 must agree, and |+232| < |block +24| for true. Returns the last
        // FCR31 compare, as the branch of the original reads it.
        bool entityWindowTest(Guest &g, R5900Context *c, uint32_t entity)
        {
            Regs r{c};
            r.s32(v1, g.read<int16_t>(entity + 20));
            c->f[0] = g.read<float>(entity + 224);
            r.s32(v0, g.read<int32_t>(r.u32(gp) - 32252));
            const uint32_t block = r.u32(v0);
            c->f[2] = ps2::fromInt(int32_t(r.u32(v1)));
            c->f[1] = g.read<float>(block + 16);
            c->f[1] = ps2::mul(c->f[2], c->f[1]);
            c->f[0] = ps2::mul(c->f[0], c->f[2]);
            if (!r.compare(FPU_C_LT_S(c->f[1], c->f[0]))) return false;

            c->f[1] = g.read<float>(block + 24);
            c->f[0] = std::bit_cast<float>(0u);
            const bool negativeA = r.compare(FPU_C_LT_S(c->f[1], c->f[0]));
            r.s32(v1, negativeA ? -1 : 1);
            c->f[2] = g.read<float>(entity + 232);
            c->f[0] = std::bit_cast<float>(0u);
            const bool negativeB = r.compare(FPU_C_LT_S(c->f[2], c->f[0]));
            r.s32(v0, negativeB ? -1 : 1);
            if (r(v0) != r(v1)) return false;

            c->f[2] = FPU_ABS_S(c->f[2]);
            c->f[0] = FPU_ABS_S(c->f[1]);
            return r.compare(FPU_C_LT_S(c->f[2], c->f[0]));
        }

        // c679c0. Role inferred: an entity record P whose byte +0 must equal the table byte 0xCB5301; then the
        // guest function 0xC5FC80 runs and, if it returns 0 and the flag 0x591E4C and the byte 0xCB5397 are set,
        // 0x915200 runs and the window test above decides whether 0xC23600 runs; 0xC67C00(P, 0) always ends the
        // update. A nonmatching kind goes to 0xC6A440 instead.
        Result updateOnKindMatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t entity = r.u32(a0);
            r.u64(v1, g.read<uint8_t>(entity));
            r.u64(v0, g.read<uint8_t>(0xCB5301u));
            r.u64(s0, r(a0));
            if (r(v0) != r(v1))
            {
                c->branch_pc = 0xC67ABC;
                c->in_delay_slot = false;
                if (!g.call(0xC6A440, 0xC67ABC)) return Result::Resumed;
                return frame.restoreAndReturn(0xC67ACC);
            }

            c->branch_pc = 0xC679E0;
            c->in_delay_slot = false;
            if (!g.call(0xC5FC80, 0xC679E0)) return Result::Resumed;
            if (r(v0)) return frame.restoreAndReturn(0xC67ACC);

            r.u64(v0, g.read<uint8_t>(0x591E4Cu));
            bool proceed = r(v0) != 0;
            if (proceed)
            {
                r.u64(v0, g.read<uint8_t>(0xCB5397u));
                proceed = r(v0) != 0;
            }
            if (proceed)
            {
                r.u64(a0, r(s0));
                c->branch_pc = 0xC67A10;
                c->in_delay_slot = false;
                if (!g.call(0x915200, 0xC67A10)) return Result::Resumed;
                proceed = r(v0) != 0;
            }
            if (proceed && entityWindowTest(g, c, entity))
            {
                r.u64(a0, r(s0));
                c->branch_pc = 0xC67AA0;
                c->in_delay_slot = false;
                if (!g.call(0xC23600, 0xC67AA0)) return Result::Resumed;
            }

            // 0xC67AA8: the final update of the entity
            r.u64(a0, r(s0));
            r.u64(a1, 0);
            c->branch_pc = 0xC67AAC;
            c->in_delay_slot = false;
            if (!g.call(0xC67C00, 0xC67AAC)) return Result::Resumed;
            return frame.restoreAndReturn(0xC67ACC);
        }

        // c8ab20. Role inferred: a step counter H (halfword at gp-19168) with a derived byte B (gp-19172). The guest
        // function 0x17A670 answers 12 when the step is done (then the result is 1 and nothing changes). Otherwise, while
        // H < 62, B = 255 - ((4H) & 255) or 0 when 4H >= 256, and H counts up. At H = 62 the guest functions 0x2DCA30
        // and (if that is 0) 0x1B9250 run and B = 255, H counts up. The halfword 0xCCD07C takes B each time.
        // Returns 1, or 0 when H < 62 (the step is still running).
        Result stepIndicatorCounter(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t counterAddr = r.u32(gp) - 19168;
            const uint32_t byteAddr = r.u32(gp) - 19172;
            const auto publish = [&] {
                // the common tail: the byte goes to 0xCCD07C
                r.u64(a0, g.read<uint8_t>(byteAddr));
                r.s32(v1, 0xCD0000);
                r.u64(v0, r(s0));
                g.write<uint16_t>(0xCCD07Cu, uint16_t(r.u32(a0)));
                return frame.restoreAndReturn(0xC8AC0C);
            };

            r.s32(s0, 1);
            r.u64(a0, 0);
            c->branch_pc = 0xC8AB30;
            c->in_delay_slot = false;
            if (!g.call(0x17A670, 0xC8AB30)) return Result::Resumed;
            r.s32(v1, 12);
            if (r(v0) == 12)
            {
                r.u64(v0, r(s0));
                return frame.restoreAndReturn(0xC8AC0C);
            }

            r.s32(v1, g.read<int16_t>(counterAddr));
            r.u64(at, r.s(v1) < 62);
            if (r(at))
            {
                // H < 62: the byte from 4H, then the count goes up
                r.s32(v0, uint32_t(r.s(v1)) << 2);
                r.u64(at, r.s(v0) < 256);
                if (r(at))
                {
                    r.u64(v1, r(v0) & 0xFF);
                    r.u64(v0, 255);
                    r.s32(v0, 255u - r.u32(v1));
                    g.write<uint8_t>(byteAddr, uint8_t(r.u32(v0)));
                }
                else
                {
                    g.write<uint8_t>(byteAddr, 0);
                }
                r.s32(v0, g.read<int16_t>(counterAddr));
                r.u64(s0, 0);
                r.s32(v0, r.s(v0) + 1);
                g.write<uint16_t>(counterAddr, uint16_t(r.u32(v0)));
                return publish();
            }

            // H >= 62
            r.u64(v0, 62);
            if (r.s(v1) != 62) return publish();

            c->branch_pc = 0xC8AB94;
            c->in_delay_slot = false;
            if (!g.call(0x2DCA30, 0xC8AB94)) return Result::Resumed;
            if (!r(v0))
            {
                // the guest function 0x1B9250 with a byte of 0xCCD074 masked by 0xFB
                const uint8_t flags = g.read<uint8_t>(0xCCD074u);
                r.u64(v1, 0);
                r.u64(a2, uint64_t(flags & 0xFB));
                r.s32(a3, 0);
                r.s32(a1, 0xC8B2C0);
                r.s32(a0, g.read<int32_t>(0xCCD088u));
                r.u64(v0, r(a2) | r(a3));
                r.s32(v1, 0xCD0000);
                g.write<uint8_t>(0xCCD074u, uint8_t(r.u32(v0)));
                c->branch_pc = 0xC8ABD4;
                c->in_delay_slot = false;
                if (!g.call(0x1B9250, 0xC8ABD4)) return Result::Resumed;
            }

            // B = 255, s0 = 1 and H = H + 1, then the common tail
            r.s32(v1, g.read<int16_t>(counterAddr));
            r.u64(v0, 255);
            g.write<uint8_t>(byteAddr, 255);
            r.s32(s0, 1);
            r.s32(v0, r.s(v1) + 1);
            g.write<uint16_t>(counterAddr, uint16_t(r.u32(v0)));
            return publish();
        }

        // b54990. Role inferred: the same clamp of the word S+28 into [s1-512, s1+512] as bfb3b0's neighbour b64fd0,
        // then a counter byte at S+78. While it is nonzero, 0x207D80 is asked with the byte of the second-level
        // record (2 * that byte as its second argument); if it says yes, a float (2 * a byte) is stored at that
        // record's +56 and the counter byte goes down by one (a backward branch). Otherwise (or after) 0x207D10 runs
        // on S+4, and when it returns nonzero 0xBA8570 and 0xB53A10 run on the handle, then the update is checked again.
        Result clampAndDecrementCounter(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            const auto finish = [&] { return frame.restoreAndReturn(0xB54A94); };

            const uint32_t handle = r.u32(a0);
            const uint32_t record = g.read<uint32_t>(handle);
            r.s32(v0, record);
            r.s32(s1, g.read<int32_t>(record + 28));
            r.u64(s0, r(a0));
            c->branch_pc = 0xB549A8;
            c->in_delay_slot = false;
            if (!g.call(0xB2ACF0, 0xB549A8)) return Result::Resumed;

            // the clamp of the word at +28
            const uint32_t record2 = g.read<uint32_t>(r.u32(s0));
            const uint32_t field = record2 + 28;
            r.s32(v1, record2);
            r.s32(v0, r.u32(s1) + 512);
            r.s32(a0, field);
            r.s32(v1, g.read<int32_t>(field));
            r.u64(at, r.s(v0) < r.s(v1));
            if (r(at))
            {
                g.write<uint32_t>(field, r.u32(v0));
            }
            else
            {
                r.s32(v0, r.u32(s1) - 512);
                r.u64(at, r.s(v1) < r.s(v0));
                if (r(at)) g.write<uint32_t>(field, r.u32(v0));
            }

            // the counter byte at +78 of the record
            const uint32_t record3 = g.read<uint32_t>(r.u32(s0));
            r.s32(v1, record3);
            const uint8_t count = g.read<uint8_t>(record3 + 78);
            r.u64(v0, count);
            bool zeroBlock = count == 0;
            if (!zeroBlock)
            {
                const uint32_t second = g.read<uint32_t>(record3 + 4);
                r.s32(a0, second);
                const uint32_t third = g.read<uint32_t>(second + 4);
                r.s32(v0, third);
                const uint8_t flags = g.read<uint8_t>(third + 2);
                r.u64(v0, flags);
                r.s32(a1, uint32_t(flags) << 1);
                c->branch_pc = 0xB549FC;
                c->in_delay_slot = false;
                if (!g.call(0x207D80, 0xB549FC)) return Result::Resumed;
                zeroBlock = !r(v0);
            }
            if (!zeroBlock)
            {
                // a float (2 * byte of the record at +4 of +4) into the record at +56 of +4
                const uint32_t s3 = g.read<uint32_t>(r.u32(s0));
                r.s32(v1, s3);
                const uint32_t target = g.read<uint32_t>(s3 + 4);
                r.s32(a0, target);
                const uint32_t inner = g.read<uint32_t>(target + 4);
                r.s32(v1, inner);
                r.u64(v1, g.read<uint8_t>(inner + 1));
                r.s32(v1, uint32_t(r.u32(v1)) << 1);
                c->f[0] = ps2::fromInt(int32_t(r.u32(v1)));
                g.write<float>(target + 56, c->f[0]);

                // the counter: decrement while nonzero, then the backward step to the exit
                const uint32_t s4 = g.read<uint32_t>(r.u32(s0));
                r.s32(v1, s4);
                r.s32(a0, s4 + 78);
                const uint8_t left = g.read<uint8_t>(s4 + 78);
                r.u64(v1, left);
                if (left != 0)
                {
                    r.s32(v1, int32_t(left) - 1);
                    g.write<uint8_t>(s4 + 78, uint8_t(r.u32(v1)));
                    c->branch_pc = 0xB54A4C;
                    c->in_delay_slot = false;
                    if (g.backEdge(0xB54A44)) return Result::Resumed;
                }
                return finish();
            }

            // 0xB54A54: 0x207D10 on the record's +4 word; nonzero notifies the handle twice
            r.s32(v0, g.read<int32_t>(r.u32(s0)));
            r.s32(a0, g.read<int32_t>(r.u32(v0) + 4));
            c->branch_pc = 0xB54A58;
            c->in_delay_slot = false;
            if (!g.call(0x207D10, 0xB54A58)) return Result::Resumed;
            if (!r(v0)) return finish();

            r.u64(a0, r(s0));
            c->branch_pc = 0xB54A70;
            c->in_delay_slot = false;
            if (!g.call(0xBA8570, 0xB54A70)) return Result::Resumed;
            r.u64(a0, r(s0));
            c->branch_pc = 0xB54A78;
            c->in_delay_slot = false;
            if (!g.call(0xB53A10, 0xB54A78)) return Result::Resumed;
            c->branch_pc = 0xB54A80;
            c->in_delay_slot = false;
            if (g.backEdge(0xB54A68)) return Result::Resumed;
            return finish();
        }

        // 967560. Role inferred from the data: a predicate on a record P (a0). P+36 must be nonzero (active).
        // The global byte 0x591E4C is a mode. Mode nonzero: the answer is whether P+0 equals the mode.
        // Mode zero: P+22 is a class; class 27 looks up 0x591E67[P+18], and an unset entry checks the word
        // P+276 below 1536 and then two floats of a block at gp-32252 (|value at +48| < 3000, or value at +2044
        // above -256). Other classes answer 1 for 11, 2, 14, 25, 19. Returns 0/1 in v0.
        Result classifyRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t rec = r.u32(a0);
            const auto answer = [&](bool value) {
                r.u64(v0, value ? 1 : 0);
                c->branch_pc = 0x96767C;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            if (!g.read<uint8_t>(rec + 36)) return answer(false);

            const uint8_t mode = g.read<uint8_t>(0x591E4Cu);
            r.u64(a1, mode);
            if (mode)
            {
                const uint8_t side = g.read<uint8_t>(rec);
                r.u64(v1, side);
                return answer(side == mode);
            }

            r.u64(v1, g.read<uint8_t>(rec + 22));
            if (r.u32(v1) != 27)
            {
                switch (r.u32(v1))
                {
                case 11: case 2: case 14: case 25: case 19:
                    return answer(true);
                default:
                    return answer(false);
                }
            }

            r.u64(v1, g.read<uint8_t>(rec + 18));
            const uint8_t entry = g.read<uint8_t>(0x591E67u + r.u32(v1));
            r.u64(v0, entry);
            if (entry) return answer(false);

            r.s32(v0, g.read<int32_t>(rec + 276));
            r.u64(at, r(v0) < 1536);
            if (!r(at)) return answer(false);

            // the block pointer at gp-32252 and its two floats
            r.s32(v1, g.read<int32_t>(r.u32(gp) - 32252));
            const uint32_t block = r.u32(v1);
            c->f[0] = std::bit_cast<float>(0xC3800000u); // -256.0
            c->f[1] = g.read<float>(block + 2044);
            if (r.compare(FPU_C_LE_S(c->f[1], c->f[0]))) return answer(false);

            c->f[0] = g.read<float>(block + 48);
            c->f[1] = FPU_ABS_S(c->f[0]);
            c->f[0] = std::bit_cast<float>(0x453C0000u); // 3000.0
            return answer(r.compare(FPU_C_LT_S(c->f[1], c->f[0])));
        }
    }

    void addW18Rewrites()
    {
        auto w18 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w18", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        w18("Pes6Player_ClassifyRecord", 0x967560, classifyRecord, 1u << v0);
        w18("Pes6Player_TestSlotIdentity", 0xA09230, testSlotIdentity, 1u << v0);
        w18("Pes6Match_ClampAndRefreshRecord", 0xB64FD0, refreshClampedField);
        w18("Pes6Obj_ClampAndDecrementCounter", 0xB54990, clampAndDecrementCounter);
        w18("Pes6Match_AdvanceSetupPhase", 0xBFB3B0, advanceSetupPhase, 1u << v0);
        w18("Pes6Player_UpdateOnKindMatch", 0xC679C0, updateOnKindMatch);
        w18("Pes6Hud_StepCounter", 0xC8AB20, stepIndicatorCounter, 1u << v0);
        w18("Pes6Cam_UpdateSequenceMode", 0xBBBC10, updateSequenceMode);
    }
}
