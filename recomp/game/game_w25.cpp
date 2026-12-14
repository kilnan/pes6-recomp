// Match overlay, sweep w25 (docs/REWRITE.md §4). Hand-written rewrites: the logic is in named locals; the scratch
// registers the original leaves (temporaries, HI/LO, a0-a3) are set at the points where it leaves them, so the
// machine state matches the original bit for bit. Roles marked [inferred] come from the arithmetic only.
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

        // Register access with the PS2's semantics: a 32-bit result is sign-extended into the low 64 bits, the upper
        // 64 bits of the register are kept (SET_GPR_*).
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The frame of a function that calls others: ra at raOffset, the saved s registers below it in 16-byte slots
        // (the last one at raOffset - 16), the saved f20.. floats at the bottom of the frame. A scheduler stop leaves
        // the frame live; restoreAndReturn undoes it on return.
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

        // A jal to a guest function through the table, at `site` (its delay slot has run). false: stop, resume there.
        bool callGuest(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A backward branch at `site` to `head` (its delay slot has run): a checkpoint. true: stop, resume at head.
        bool backEdgeAt(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // HI and LO after a 32 x 32 multiply: each half of the 64-bit product, sign-extended to 64 bits.
        void setMultiplyResult(R5900Context *c, int64_t product)
        {
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
        }

        // 32-bit signed divide: LO = quotient, HI = remainder. A zero divisor gives LO = 1 or -1 and HI = dividend.
        void divideWord(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = dividend < 0 ? 1 : ~uint64_t(0);
                c->hi = uint64_t(int64_t(dividend));
                return;
            }
            c->lo = uint64_t(int64_t(int32_t(int64_t(dividend) / divisor)));
            c->hi = uint64_t(int64_t(int64_t(dividend) % divisor));
        }

        // 0xA15300 Pes6Match_StoreIndexedRecordA15300 [inferred]. a0 points at a flag byte p; when it is set, 0xAFBAB0
        // is asked about the flag and its low byte A comes back in v0. The index is d = p[0] - A and the record of 36
        // bytes at 0x591F44 + 36*d + 396*p[0x12] gets: byte 0 cleared, the floats f12/f13/f14 at +0x10/+0x14/+0x18 and
        // the halfword a2 at +0x1E.
        Result storeIndexedRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 0x30, 2, 3};
            if (!frame.enter())
                return Result::Declined;

            // the arguments: s1 = p, s0 = id; the three floats are kept in f20-f22 (saved by the frame)
            const uint32_t slot = r.u32(a0);
            const uint32_t id = r.u32(a2);
            r.u64(s1, r(a0));
            r.u64(s0, r(a2));
            c->f[22] = c->f[12];
            c->f[21] = c->f[13];
            c->f[20] = c->f[14];

            const uint8_t flag = g.read<uint8_t>(slot);
            r.u64(a0, flag);
            if (flag == 0)
                return frame.restoreAndReturn(0xA1544C);

            if (!callGuest(g, 0xAFBAB0, 0xA15338))
                return Result::Resumed;

            // back from 0xAFBAB0: the flag and the team byte are read again
            const uint32_t answer = GPR_U32(c, v0) & 0xFFu;
            const uint32_t b0 = g.read<uint8_t>(slot);
            const uint32_t b1 = g.read<uint8_t>(slot + 0x12);
            const uint32_t d = b0 - answer;                       // row offset, 32-bit
            const uint32_t rec = 0x591F44u + 36u * d + 396u * b1; // the record (rows of 36 bytes, 11 per team byte)

            g.write<uint8_t>(rec, 0);
            g.write<float>(rec + 0x10, c->f[22]);
            g.write<float>(rec + 0x14, c->f[21]);
            g.write<float>(rec + 0x18, c->f[20]);
            g.write<uint16_t>(rec + 0x1E, uint16_t(id));

            // the scratch registers the stores left behind (address steps)
            r.s32(t3, 9u * d);
            r.s32(t2, 33u * b1);
            r.s32(t1, 33u * b1);
            r.s32(t0, 33u * b1);
            r.s32(a3, 33u * b1);
            r.s32(a2, 33u * b1);
            r.s32(a1, 396u * b1);
            r.s32(a0, 0x591F62u + 396u * b1);
            r.s32(v1, rec + 0x1E);
            return frame.restoreAndReturn(0xA1544C);
        }

        // 0xAFB490 Pes6Player_ApproachMotionSpeed (name from docs/function_names.tsv). The player's motion speed
        // (+0x20, int32) moves towards the requested speed T (a1, 64 bit). The step divisor is
        //   q = (a2 * tickRate) / 60,   tickRate = byte 0x591DF0, /60 by the magic 0x88888889 (+ sign bit of the product).
        // Below the target: speed += T / q, clamped to T. Above it: the deceleration is 3q/2, checked by 0x288580
        // (called with a0 = q); when that answers nonzero the step is (11 * step) / 10 (magic 0x66666667), and the
        // speed drops by (6400 - 12 * (+0x5C)) / step, clamped to T or set to 0. A negative speed is set to T [inferred].
        Result approachMotionSpeed(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 0x30, 3, 0};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t player = r.u32(a0);
            const int64_t target = r.s(a1);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));

            // scaled = a2 * tickRate (its low word goes to a3); scaled / 60 by the magic constant (HI = high word)
            const int64_t tickRate = g.read<uint8_t>(0x591DF0u);
            const int32_t scaled = int32_t(int64_t(GPR_S32(c, a2)) * tickRate);
            const int64_t magic = int64_t(int32_t(0x88888889u)) * int64_t(scaled);
            const int32_t magicHi = int32_t(magic >> 32);
            const uint32_t signBit = uint32_t(scaled) >> 31;
            int32_t q = int32_t(uint32_t(magicHi) + uint32_t(scaled)) >> 5;
            q = int32_t(uint32_t(q) + signBit);
            setMultiplyResult(c, magic);
            r.u64(a1, uint64_t(int64_t(magicHi)));
            r.s32(a2, signBit);
            r.s32(a3, uint32_t(scaled));
            r.s32(a0, uint32_t(q));

            const int32_t speed = g.read<int32_t>(player + 0x20);
            r.s32(v1, uint32_t(speed));
            if (speed < 0)
            {
                // a negative speed is replaced by the target
                g.write<uint32_t>(player + 0x20, uint32_t(target));
                return frame.restoreAndReturn(0xAFB5F4);
            }

            const bool decelerating = target < int64_t(speed);
            r.u64(at, decelerating ? 1 : 0);

            if (!decelerating)
            {
                // accelerate by target / q (32-bit signed divide), clamped to the target
                divideWord(c, int32_t(target), q);
                r.u64(a0, c->lo);
                const int32_t next = int32_t(uint32_t(speed) + uint32_t(c->lo));
                g.write<uint32_t>(player + 0x20, uint32_t(next));
                r.s32(v1, uint32_t(next));
                const bool overshoot = target < int64_t(next);
                r.u64(at, overshoot ? 1 : 0);
                if (overshoot)
                    g.write<uint32_t>(player + 0x20, uint32_t(target));
                return frame.restoreAndReturn(0xAFB5F4);
            }

            // decelerate: the first step is trunc(3q / 2), with v0 = 3q (+1 when negative) at the call
            const int32_t triple = int32_t(uint32_t(q) * 3u);
            const int32_t atCall = int32_t(uint32_t(triple) + (triple < 0 ? 1u : 0u));
            int32_t step = atCall >> 1;
            r.s32(v0, uint32_t(atCall));
            r.s32(s0, uint32_t(step));
            if (!callGuest(g, 0x288580, 0xAFB544))
                return Result::Resumed;

            if (GPR_U64(c, v0) != 0)
            {
                // the check answered: step = (11 * step) / 10 by the magic 0x66666667
                const uint32_t eleven = 11u * uint32_t(step);
                const int64_t tenthMagic = int64_t(0x66666667) * int64_t(int32_t(eleven));
                setMultiplyResult(c, tenthMagic);
                const uint32_t sign = eleven >> 31;
                const int32_t tenth = int32_t(tenthMagic >> 32) >> 2;
                step = int32_t(uint32_t(tenth) + sign);
                r.s32(v1, uint32_t(tenth));
                r.s32(a0, sign);
                r.s32(s0, uint32_t(step));
            }

            // the stop line 6400 - 12 * (+0x5C), divided by the step; the speed drops by the quotient
            const uint32_t bias = g.read<uint8_t>(player + 0x5C);
            r.u64(a1, bias);
            const int32_t line = int32_t(6400u - 12u * bias);
            r.s32(a0, 12u * bias);
            r.s32(v1, uint32_t(line));
            divideWord(c, line, step);
            const int32_t current = g.read<int32_t>(player + 0x20);
            r.s32(v1, uint32_t(current));
            r.u64(a0, c->lo);
            const bool stepBelowSpeed = int64_t(int32_t(c->lo)) < int64_t(current);
            r.u64(at, stepBelowSpeed ? 1 : 0);
            if (!stepBelowSpeed)
            {
                // the step is not below the speed: the speed is cleared (a checkpoint on the way out)
                g.write<uint32_t>(player + 0x20, 0);
                if (backEdgeAt(g, 0xAFB5DC, 0xAFB51C))
                    return Result::Resumed;
                return frame.restoreAndReturn(0xAFB5F4);
            }

            // speed -= step; if that is still above the target, the target is taken
            const int32_t after = int32_t(uint32_t(current) - uint32_t(c->lo));
            r.s32(v1, uint32_t(after));
            g.write<uint32_t>(player + 0x20, uint32_t(after));
            const bool belowTarget = int64_t(after) < target;
            r.u64(at, belowTarget ? 1 : 0);
            if (belowTarget)
            {
                g.write<uint32_t>(player + 0x20, uint32_t(target));
                if (backEdgeAt(g, 0xAFB5D4, 0xAFB51C))
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(0xAFB5F4);
        }
        constexpr float kTen = 10.0f; // the bit pattern 0x41200000 the original loads into f2 and f0

        // 0x9B3560 Pes6Match_InterpolateTenths9B3560 (role inferred). x = f12 is taken in tenths: n = trunc(10 x),
        // rem = n % 10 (HI of the divide, kept in s0). 0x9B36C0 runs twice with the entry arguments (a0, a1; a3 and t0
        // from the entry a2 and a3), the first with a2 = trunc(x), the second with a2 = trunc(x + tick), tick being the
        // frame-scale float (pointer at gp-32420). When rem is 0 that is all. Otherwise the floats at 0x591E70, 0x591E6C
        // and 0x591E74 move rem/10 of the way from their values before the second call to their values after it.
        Result interpolateTenths(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 5, 4};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t entryA0 = r.u32(a0), entryA1 = r.u32(a1), entryA2 = r.u32(a2), entryA3 = r.u32(a3);
            r.u64(s4, r(a0));
            r.u64(s3, r(a1));
            r.u64(s2, r(a2));
            r.u64(s1, r(a3));
            c->f[23] = c->f[12];
            const float x = c->f[23];

            // n = trunc(10 x) in v1; n / 10 by div: LO = quotient, HI = remainder
            const int32_t n = ps2::truncToInt(ps2::mul(kTen, x));
            c->f[0] = std::bit_cast<float>(uint32_t(n));
            r.s32(v1, uint32_t(n));
            r.s32(v0, 10);
            divideWord(c, n, 10);
            r.u64(s0, c->hi);

            // first call: a2 = trunc(x)
            const int32_t first = ps2::truncToInt(x);
            c->f[0] = std::bit_cast<float>(uint32_t(first));
            r.s32(a2, uint32_t(first));
            r.s32(a3, entryA2);
            r.s32(t0, entryA3);
            if (!callGuest(g, 0x9B36C0, 0x9B35CC))
                return Result::Resumed;
            if (GPR_U64(c, s0) == 0)
                return frame.restoreAndReturn(0x9B36B4);

            // second call: the three floats are read before it, a2 = trunc(x + tick)
            const uint32_t tickPtr = g.read<uint32_t>(r.u32(gp) - 32420u);
            const float tick = g.read<float>(tickPtr);
            const float pre70 = g.read<float>(0x591E70u);
            const float pre6C = g.read<float>(0x591E6Cu);
            const float pre74 = g.read<float>(0x591E74u);
            c->f[21] = pre70;
            c->f[22] = pre6C;
            c->f[20] = pre74;
            c->f[0] = ps2::add(x, tick);
            const int32_t second = ps2::truncToInt(c->f[0]);
            c->f[0] = std::bit_cast<float>(uint32_t(second));
            r.s32(v0, 0x590000u);
            r.s32(v1, tickPtr);
            r.s32(a0, entryA0);
            r.s32(a1, entryA1);
            r.s32(a2, uint32_t(second));
            r.s32(a3, entryA2);
            r.s32(t0, entryA3);
            if (!callGuest(g, 0x9B36C0, 0x9B3614))
                return Result::Resumed;

            // blend: rem/10 of the way from the values before the second call to the values after it
            const int32_t tenths = GPR_S32(c, s0);
            c->f[0] = std::bit_cast<float>(uint32_t(tenths));
            c->f[3] = ps2::fromInt(tenths);
            c->f[2] = kTen;
            c->f[5] = g.read<float>(0x591E70u);
            c->f[4] = g.read<float>(0x591E74u);
            const float post6C = g.read<float>(0x591E6Cu);
            const float blendA = ps2::add(pre70, g.fdiv(ps2::mul(c->f[3], ps2::sub(c->f[5], pre70)), kTen));
            const float blendB = ps2::add(pre6C, g.fdiv(ps2::mul(c->f[3], ps2::sub(post6C, pre6C)), kTen));
            const float blendC = ps2::add(pre74, g.fdiv(ps2::mul(c->f[3], ps2::sub(c->f[4], pre74)), kTen));
            c->f[1] = blendB;
            c->f[0] = blendC;
            g.write<float>(0x591E70u, blendA);
            g.write<float>(0x591E6Cu, blendB);
            g.write<float>(0x591E74u, blendC);

            // the registers the sequence leaves: the 0x590000 / 0x41200000 constants of the blend
            r.s32(a0, 0x590000u);
            r.s32(a1, 0x590000u);
            r.s32(a2, 0x590000u);
            r.s32(a3, 0x41200000u);
            r.s32(v1, 0x590000u);
            return frame.restoreAndReturn(0x9B36B4);
        }
    }

    void addW25Rewrites()
    {
        auto w25 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w25", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        w25("Pes6Match_StoreIndexedRecordA15300", 0xA15300, storeIndexedRecord);
        w25("Pes6Player_ApproachMotionSpeed", 0xAFB490, approachMotionSpeed);
        w25("Pes6Match_InterpolateTenths9B3560", 0x9B3560, interpolateTenths);
    }
}
