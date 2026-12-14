// Match overlay (game.ovl): flow-state getter and the run-speed adjuster of the locomotion code. Hex offsets.
// Every line leaves its registers as the original does (full 64-bit values, upper 64 bits of the 128-bit registers
// untouched by 32/64-bit writes, HI/LO from mult/div), the frame bytes below sp are the original's.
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
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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

        // mult rd=0: HI/LO from a signed 32x32 product, as the recompiled mult
        void mult(R5900Context *c, int32_t a, int32_t b, int rd = 0)
        {
            const int64_t result = int64_t(a) * int64_t(b);
            c->lo = uint64_t(int64_t(int32_t(result)));
            c->hi = uint64_t(int64_t(int32_t(result >> 32)));
            if (rd) SET_GPR_S32(c, rd, int32_t(result));
        }

        // div as the recompiled code (divisor 0 and INT_MIN / -1 included)
        void div(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor != 0)
            {
                if (divisor == -1 && dividend == INT32_MIN)
                {
                    c->lo = uint64_t(int64_t(INT32_MIN));
                    c->hi = 0;
                }
                else
                {
                    c->lo = uint64_t(int64_t(dividend / divisor));
                    c->hi = uint64_t(int64_t(dividend % divisor));
                }
            }
            else
            {
                c->lo = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        // 9E1C90 (level): the match flow state of one of the levels, a byte table at 0xCBBDE0.
        // 0 = main state (4 = match running), 1 = sub state (1 = open play), 2 = restart state, 3 ...
        Result getFlowState(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, 0xCC0000u + 0xFFFFBDE0u);
            r.s32(v0, r.u32(v0) + r.u32(a0));
            if (!Guest::isPlainRam(r.u32(v0), 1)) return Result::Declined;
            r.ze32(v0, g.read<uint8_t>(r.u32(v0)));
            c->branch_pc = 0x9E1C9C;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // AFB7C0 (player a0, limit a1, step a2): change the player's speed (+0x1C, fixed point, 6400 = 1.0 step unit)
        // by one tick's step, scaled by the tick rate (0x591DF0 per second, 60 base). Above the limit it brakes
        // (steps down, slower for the quick-turn motions 183/1/276, never below 0), else it accelerates (steps up
        // by 6400/step, capped to the limit, with an extra boost loop while the speed stays under the limit).
        Result adjustRunSpeed(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            // frame done; s2 = player, s1 = limit, s0 = step, scaled to the tick rate: step * rate / 60
            r.s32(v0, 0x590000);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.ze32(v0, g.read<uint8_t>(0x591DF0));
            r.u64(s0, r(a2));
            mult(c, int32_t(r.u32(s0)), int32_t(r.u32(v0)), a2);
            r.s32(v0, 0x88880000u);
            r.u64(v0, r(v0) | 0x8889);
            mult(c, int32_t(r.u32(v0)), int32_t(r.u32(a2)));
            r.s32(a1, r.u32(a2) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, g.read<uint32_t>(r.u32(a0) + 28));
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 5));
            r.u64(at, r.s(s1) < r.s(v0));
            r.s32(s0, r.u32(v1) + r.u32(a1));
            if (r(at) != 0)
                goto overLimit;

            // under the limit (or at it): a query decides which way to accelerate
            PES6_CALL(0xA09950, 0xAFB81C);
        afterQuery:
            r.s32(v1, 1);
            if (r(v0) == r(v1))
                goto boost;
        accelerate:
            r.s32(v1, 6400);
            div(c, int32_t(r.u32(v1)), int32_t(r.u32(s0)));
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
            r.u64(a0, c->lo);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint32_t>(r.u32(s2) + 28, r.u32(v1));
        clampToLimit:
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
            r.u64(at, r.s(s1) < r.s(v1));
            if (r(at) == 0)
                goto done;
            g.write<uint32_t>(r.u32(s2) + 28, r.u32(s1));
        loadRa:
            r.u64(ra, g.read<uint64_t>(r.u32(spr) + 48));
            return frame.restoreAndReturn(0xAFBA3C);

        overLimit:
            // above the limit: brake (a helper query may stretch the step by 5/2 ... )
            PES6_CALL(0x288580, 0xAFB868);
        afterBrakeQuery:
            if (r(v0) == 0)
                goto motionCheck;
            r.s32(a0, r.u32(s0) << 2);
            r.s32(v1, 0x66660000u);
            r.s32(a0, r.u32(a0) + r.u32(s0));
            r.u64(v1, r(v1) | 0x6667);
            r.s32(a0, r.u32(a0) << 1);
            r.s32(a0, r.u32(a0) + r.u32(s0));
            mult(c, int32_t(r.u32(v1)), int32_t(r.u32(a0)));
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
            r.s32(s0, r.u32(v1) + r.u32(a0));
        motionCheck:
            r.s32(a0, g.read<uint32_t>(r.u32(s2) + 4));
            r.s32(v1, 183);
            r.ze32(a0, g.read<uint16_t>(r.u32(a0) + 48));
            if (r(a0) == r(v1)) goto brakeStep;
            r.s32(v1, 1);
            if (r(a0) == r(v1)) goto brakeStep;
            r.s32(v1, 276);
            if (r(a0) == r(v1)) goto brakeSlow;
            r.s32(v1, 6400);
            goto brakeDivide;
        brakeSlow:
            r.s32(a0, r.u32(s0) << 1);
            r.s32(v1, 0x66660000u);
            r.s32(a0, r.u32(a0) + r.u32(s0));
            r.u64(v1, r(v1) | 0x6667);
            r.s32(a0, r.u32(a0) << 1);
            mult(c, int32_t(r.u32(v1)), int32_t(r.u32(a0)));
            r.s32(a0, r.u32(a0) >> 31);
            r.u64(v1, c->hi);
            r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
            r.s32(s0, r.u32(v1) + r.u32(a0));
        brakeStep:
            r.s32(v1, 6400);
            div(c, int32_t(r.u32(v1)), int32_t(r.u32(s0)));
            r.u64(a0, c->lo);
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
            goto brakeCompare;
        brakeDivide:
            div(c, int32_t(r.u32(v1)), int32_t(r.u32(s0)));
            r.u64(a0, c->lo);
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
        brakeCompare:
            r.u64(at, r.s(a0) < r.s(v1));
            if (r(at) == 0)
                goto stop;
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
            r.s32(v1, r.u32(v1) - r.u32(a0));
            g.write<uint32_t>(r.u32(s2) + 28, r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(s2) + 28));
            r.u64(at, r.s(v1) < r.s(s1));
            if (r(at) == 0)
                goto done;
            g.write<uint32_t>(r.u32(s2) + 28, r.u32(s1));
            PES6_BACK(0xAFB954, 0xAFB860);
            goto loadRa;
        stop:
            g.write<uint32_t>(r.u32(s2) + 28, 0);
            PES6_BACK(0xAFB95C, 0xAFB860);
            goto loadRa;

        boost:
            // the query answered 1: the speed is raised by a table value (+0x11/+0x12 indices, table 0x592980)
            r.ze32(a2, g.read<uint8_t>(r.u32(s2) + 18));
            r.s32(a0, 0x590000);
            r.ze32(v1, g.read<uint8_t>(r.u32(s2) + 17));
            r.s32(a0, r.u32(a0) + 10624);
            r.s32(a1, 50);
            r.s32(v0, r.u32(a2) << 4);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 4);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(a2) << 3);
            r.s32(a2, r.u32(v0) - r.u32(a2));
            r.s32(v0, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, r.u32(a2) << 8);
            r.s32(v0, r.u32(v0) << 3);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 112));
            r.u64(a0, r(v0) & 127);
            PES6_CALL(0x288670, 0xAFB9AC);
        afterBoostQuery:
            r.s32(v1, 0x66660000u);
            r.u64(v1, r(v1) | 0x6667);
            mult(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
            r.s32(a2, r.u32(v0) >> 31);
            r.u64(a1, c->hi);
            r.s32(v1, 0x590000);
            r.ze32(a0, g.read<uint8_t>(0x5926FC));
            r.s32(v1, 0x590000);
            c->f[0] = std::bit_cast<float>(g.read<uint32_t>(0x5926D8));
            r.s32(v1, uint32_t(int32_t(r.u32(a1)) >> 3));
            r.s32(v1, r.u32(v1) + r.u32(a2));
            r.s32(v1, r.u32(a0) - r.u32(v1));
            c->f[1] = std::bit_cast<float>(r.u32(v1));
            c->f[1] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[1]));
            r.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
            if (!(c->fcr31 & 0x800000))
            {
                PES6_BACK(0xAFB9F8, 0xAFB830);
                goto accelerate;
            }
            r.s32(a1, g.read<uint32_t>(r.u32(s2) + 28));
            r.u64(v1, r.s(a1) < 3072);
            if (r(v1) != 0)
            {
                PES6_BACK(0xAFBA08, 0xAFB830);
                goto accelerate;
            }
            r.s32(v1, r.u32(s0) << 1);
            r.s32(a0, 6400);
            div(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
            r.u64(v1, c->lo);
            r.s32(v1, r.u32(a1) + r.u32(v1));
            g.write<uint32_t>(r.u32(s2) + 28, r.u32(v1));
            PES6_BACK(0xAFBA24, 0xAFB84C);
            goto clampToLimit;

        done:
            r.u64(ra, g.read<uint64_t>(r.u32(spr) + 48));
            return frame.restoreAndReturn(0xAFBA3C);
        }

        // mtc1 / cvt.s.w / mfc1 helpers
        void mtc1(R5900Context *c, int f, uint32_t bits) { c->f[f] = std::bit_cast<float>(bits); }
        void cvtSW(R5900Context *c, int d, int sIdx) { c->f[d] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[sIdx])); }
        void cvtWS(R5900Context *c, int f)
        {
            const int32_t t = FPU_CVT_W_S(c->f[f]);
            c->f[f] = std::bit_cast<float>(t);
        }

        // 99EDE0: the pad's analog sticks, the eight stick entries of the table at CA0000+.. (two axes each, bytes
        // +0x10 of 24-byte records at CB62B0) turned into a dead-zone-filtered direction/strength record per entry:
        // two passes (first four axes at 0xC9A3B0.., results at CB6390: 4 bytes each; the second pass reads the
        // other pair of axes and writes the record at CB6370). Each record: u16 heading (from 9B34C0 atan2),
        // u8 strength (sqrt of the squared axes scaled to 0..8, 1CD9E0 = sqrtf), u8 heading sector 0..7 (table CAA060).
        // Axes inside +-24 give a zero record.
        Result processStickEntries(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 160, 112, 7, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v1, 0xCA0000u);
            r.s32(v0, 0xCA0000u);
            r.u64(s5, 0);
            r.s32(s2, 0xCB0000u);
            r.s32(s1, r.u32(spr) + 128);
            mtc1(c, 1, g.read<uint32_t>(0xC9A3B0));
            r.s32(s2, r.u32(s2) + 25488);
            mtc1(c, 0, g.read<uint32_t>(0xC9A3B4));
            r.s32(v1, 0xCA0000u);
            mtc1(c, 5, g.read<uint32_t>(0xC9A3B8));
            r.s32(v0, 0xCA0000u);
            mtc1(c, 4, g.read<uint32_t>(0xC9A3BC));
            g.write<float>(r.u32(spr) + 128, c->f[1]);
            g.write<float>(r.u32(spr) + 132, c->f[0]);
            r.s32(v1, 0xCA0000u);
            mtc1(c, 3, g.read<uint32_t>(0xC9A3C0));
            r.s32(v0, 0xCA0000u);
            mtc1(c, 2, g.read<uint32_t>(0xC9A3C4));
            g.write<float>(r.u32(spr) + 136, c->f[5]);
            g.write<float>(r.u32(spr) + 140, c->f[4]);
            r.s32(v1, 0xCA0000u);
            r.s32(v0, 0xCA0000u);
            mtc1(c, 1, g.read<uint32_t>(0xC9A3C8));
            mtc1(c, 0, g.read<uint32_t>(0xC9A3CC));
            g.write<float>(r.u32(spr) + 144, c->f[3]);
            g.write<float>(r.u32(spr) + 148, c->f[2]);
            g.write<float>(r.u32(spr) + 152, c->f[1]);
            g.write<float>(r.u32(spr) + 156, c->f[0]);

            // pass 1: entries 0..7 (s5), record at s2 += 4
        pass1:
            r.s32(a0, g.read<uint32_t>(r.u32(spr) + 128));
            r.s32(v0, r.u32(s5) << 1);
            r.s32(v1, r.u32(v0) + r.u32(s5));
            r.s32(v0, 0xCB0000u);
            r.s32(v1, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) + 25264);
            r.s32(v1, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v1) + r.u32(a0));
            r.ze32(s4, g.read<uint8_t>(r.u32(v0) + 16));
            if (r(s4) == 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s1) + 4));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 16));
                r.s32(s4, 0 - r.u32(v0));
            }
            r.s32(v0, g.read<uint32_t>(r.u32(s1) + 8));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.ze32(s3, g.read<uint8_t>(r.u32(v0) + 16));
            if (r(s3) == 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s1) + 12));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 16));
                r.s32(s3, 0 - r.u32(v0));
            }
            mtc1(c, 1, r.u32(s4));
            mtc1(c, 0, r.u32(s3));
            cvtSW(c, 14, 1);
            mtc1(c, 12, 0);
            cvtSW(c, 15, 0);
            c->f[13] = FPU_MOV_S(c->f[12]);
            PES6_CALL(0x9B34C0, 0x99EEEC);
            // v0 = heading (u16), kept in s0; |axis| < 25 on both axes: the dead zone
            if (int32_t(r.u32(s4)) <= 0)
            {
                r.u64(s0, r(v0) & 0xFFFF);
                r.s32(v0, 0 - r.u32(s4));
            }
            else
            {
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(v0, r(s4));
            }
            r.u64(at, r.s(v0) < 25);
            if (r(at) != 0)
            {
                if (int32_t(r.u32(s3)) <= 0)
                    r.s32(v0, 0 - r.u32(s3));
                else
                    r.u64(v0, r(s3));
                r.u64(at, r.s(v0) < 25);
                if (r(at) != 0)
                {
                    g.write<uint16_t>(r.u32(s2), 0);
                    g.write<uint8_t>(r.u32(s2) + 2, 0);
                    g.write<uint8_t>(r.u32(s2) + 3, 0);
                    goto pass1Next;
                }
            }
            mtc1(c, 0, r.u32(s3));
            mtc1(c, 1, r.u32(s4));
            cvtSW(c, 0, 0);
            mtc1(c, 2, 0);
            cvtSW(c, 1, 1);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[1] = FPU_SUB_S(c->f[2], c->f[1]);
            FPU_SET_ACC(c, FPU_MUL_S(c->f[0], c->f[0]));
            c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
            PES6_CALL(0x1CD9E0, 0x99EF60);
            r.s32(v1, 0x41800000u);
            r.s32(v0, 0x4F000000u);
            mtc1(c, 2, r.u32(v1));
            mtc1(c, 1, r.u32(v0));
            if (c->f[2] == 0.0f) c->fcr31 |= 0x100000;
            c->f[0] = FPU_DIV_S(c->f[0], c->f[2]);
            if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                r.s32(v0, 0x80000000u);
                cvtWS(c, 0);
                SET_GPR_U32(c, v1, std::bit_cast<uint32_t>(c->f[0]));
                r.u64(v1, r(v1) | r(v0));
                r.u64(v1, r(v1) & 255);
            }
            else
            {
                cvtWS(c, 0);
                SET_GPR_U32(c, v1, std::bit_cast<uint32_t>(c->f[0]));
                r.u64(v1, r(v1) & 255);
            }
            r.u64(v1, r(v1) & 255);
            r.u64(at, r.s(v1) < 9);
            if (r(at) == 0)
                r.s32(v1, 8);
            g.write<uint16_t>(r.u32(s2), r.u32(s0));
            r.u64(v0, r(s0) & 0xFFFF);
            g.write<uint8_t>(r.u32(s2) + 2, r.u32(v1));
            r.s32(v0, r.u32(v0) + 4096);
            if (int32_t(r.u32(v0)) >= 0)
                r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 13));
            else
            {
                r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 13));
                r.s32(v0, r.u32(v0) + 8191);
                r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 13));
            }
            r.u64(v0, r(v1) & 7);
            if (!(int32_t(r.u32(v1)) >= 0) && r(v0) != 0)
                r.s32(v0, r.u32(v0) + 0xFFFFFFF8u);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(v0, 0xCB0000u);
            r.s32(v0, r.u32(v0) + 0xFFFFA2E0u);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, g.read<uint32_t>(r.u32(v0)));
            g.write<uint8_t>(r.u32(s2) + 3, r.u32(v0));
        pass1Next:
            r.s32(s5, r.u32(s5) + 1);
            r.u64(v0, r.s(s5) < 8);
            r.s32(s2, r.u32(s2) + 4);
            if (r(v0) != 0)
            {
                PES6_BACK(0x99F024, 0x99EE74);
                goto pass1;
            }
            r.s32(s5, 0xCB0000u);
            r.u64(s4, 0);
            r.s32(s1, r.u32(spr) + 128);
            r.s32(s5, r.u32(s5) + 25456);
            r.s32(s6, r.u32(spr) + 144);

            // pass 2: the same on the second axis pair (offsets 20/24/28), records at s5 += 4
        pass2:
            r.s32(a0, g.read<uint32_t>(r.u32(s6)));
            r.s32(v0, r.u32(s4) << 1);
            r.s32(v1, r.u32(v0) + r.u32(s4));
            r.s32(v0, 0xCB0000u);
            r.s32(v1, r.u32(v1) << 3);
            r.s32(v0, r.u32(v0) + 25264);
            r.s32(v1, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v1) + r.u32(a0));
            r.ze32(s3, g.read<uint8_t>(r.u32(v0) + 16));
            if (r(s3) == 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s1) + 20));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 16));
                r.s32(s3, 0 - r.u32(v0));
            }
            r.s32(v0, g.read<uint32_t>(r.u32(s1) + 24));
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.ze32(s2, g.read<uint8_t>(r.u32(v0) + 16));
            if (r(s2) == 0)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s1) + 28));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 16));
                r.s32(s2, 0 - r.u32(v0));
            }
            mtc1(c, 1, r.u32(s3));
            mtc1(c, 0, r.u32(s2));
            cvtSW(c, 14, 1);
            mtc1(c, 12, 0);
            cvtSW(c, 15, 0);
            c->f[13] = FPU_MOV_S(c->f[12]);
            PES6_CALL(0x9B34C0, 0x99F0B8);
            if (int32_t(r.u32(s3)) <= 0)
            {
                r.u64(s0, r(v0) & 0xFFFF);
                r.s32(v1, 0 - r.u32(s3));
            }
            else
            {
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(v1, r(s3));
            }
            r.u64(at, r.s(v1) < 25);
            if (r(at) != 0)
            {
                if (int32_t(r.u32(s2)) <= 0)
                    r.s32(v1, 0 - r.u32(s2));
                else
                    r.u64(v1, r(s2));
                r.u64(at, r.s(v1) < 25);
                if (r(at) != 0)
                {
                    g.write<uint16_t>(r.u32(s5), 0);
                    g.write<uint8_t>(r.u32(s5) + 2, 0);
                    g.write<uint8_t>(r.u32(s5) + 3, 0);
                    goto pass2Next;
                }
            }
            mtc1(c, 0, r.u32(s2));
            mtc1(c, 1, r.u32(s3));
            cvtSW(c, 0, 0);
            mtc1(c, 2, 0);
            cvtSW(c, 1, 1);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[1] = FPU_SUB_S(c->f[2], c->f[1]);
            FPU_SET_ACC(c, FPU_MUL_S(c->f[0], c->f[0]));
            c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
            PES6_CALL(0x1CD9E0, 0x99F12C);
            r.s32(a0, 0x41800000u);
            r.s32(v1, 0x4F000000u);
            mtc1(c, 2, r.u32(a0));
            mtc1(c, 1, r.u32(v1));
            if (c->f[2] == 0.0f) c->fcr31 |= 0x100000;
            c->f[0] = FPU_DIV_S(c->f[0], c->f[2]);
            if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                r.s32(v1, 0x80000000u);
                cvtWS(c, 0);
                SET_GPR_U32(c, a0, std::bit_cast<uint32_t>(c->f[0]));
                r.u64(a0, r(a0) | r(v1));
                r.u64(a0, r(a0) & 255);
            }
            else
            {
                cvtWS(c, 0);
                SET_GPR_U32(c, a0, std::bit_cast<uint32_t>(c->f[0]));
                r.u64(a0, r(a0) & 255);
            }
            r.u64(a0, r(a0) & 255);
            r.u64(at, r.s(a0) < 9);
            if (r(at) == 0)
                r.s32(a0, 8);
            g.write<uint16_t>(r.u32(s5), r.u32(s0));
            r.u64(v1, r(s0) & 0xFFFF);
            g.write<uint8_t>(r.u32(s5) + 2, r.u32(a0));
            r.s32(v1, r.u32(v1) + 4096);
            if (int32_t(r.u32(v1)) >= 0)
                r.s32(a0, uint32_t(int32_t(r.u32(v1)) >> 13));
            else
            {
                r.s32(a0, uint32_t(int32_t(r.u32(v1)) >> 13));
                r.s32(v1, r.u32(v1) + 8191);
                r.s32(a0, uint32_t(int32_t(r.u32(v1)) >> 13));
            }
            r.u64(v1, r(a0) & 7);
            if (!(int32_t(r.u32(a0)) >= 0) && r(v1) != 0)
                r.s32(v1, r.u32(v1) + 0xFFFFFFF8u);
            r.s32(a0, r.u32(v1) << 2);
            r.s32(v1, 0xCB0000u);
            r.s32(v1, r.u32(v1) + 0xFFFFA2E0u);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            g.write<uint8_t>(r.u32(s5) + 3, r.u32(v1));
        pass2Next:
            r.s32(s4, r.u32(s4) + 1);
            r.u64(v1, r.s(s4) < 8);
            r.s32(s5, r.u32(s5) + 4);
            if (r(v1) != 0)
            {
                PES6_BACK(0x99F1F0, 0x99F040);
                goto pass2;
            }
            return frame.restoreAndReturn(0x99F218);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addH4Rewrites()
    {
        auto h4 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h4", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        {
            Rewrite r{.name = "Pes6MatchFlow_GetState", .group = "h4", .addr = 0x9E1C90, .run = getFlowState,
                      .atomic = false, .maxCycles = 8, .maxCheckpoints = 2,
                      .stackBytes = 0, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            add(r);
        }
        h4("Pes6Player_AdjustRunSpeed", 0xAFB7C0, adjustRunSpeed);
        h4("Pes6Pad_QuantizeStickEntries", 0x99EDE0, processStickEntries);
    }
}
