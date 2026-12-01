// Phase 4, the game's libm (newlib 1.10, float, compiled with ee-gcc): logf 0x119770 (ef_log.c) and tanf 0x11D550 with
// its kernel 0x11C2B8 (docs/REWRITE.md §20). Pure FPU leaves: the arithmetic goes through ps2_math.h in the original's
// order (the PS2 FPU has no denormals, no infinities), and each function leaves every register it touches as the
// original does (the integer temporaries of its bit tests, at with the last constant made by lui/ori, f0-f12).
// logf became a whole function on 1/12: tools/funcmaps.py used to split it at 0x1199C0 (REWRITE.md §10).
#include "ps2_math.h"
#include "ps2_runtime_macros.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        using namespace ps2;

        inline float fbits(uint32_t b)
        {
            float f;
            std::memcpy(&f, &b, 4);
            return f;
        }
        inline uint32_t bitsOf(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6
        };
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // lui + ori into at, then mtc1 into f: a float constant as the compiler makes it
            float konst(int f, uint32_t bits)
            {
                s32(at, bits & 0xFFFF0000u);
                if (bits & 0xFFFFu)
                    u64(at, (*this)(at) | (bits & 0xFFFFu));
                c->f[f] = fbits(bits);
                return c->f[f];
            }
        };

        // the constants of ef_log.c
        constexpr uint32_t kLn2Hi = 0x3F317180u, kLn2Lo = 0x3717F7D1u;
        constexpr uint32_t kLg1 = 0x3F2AAAAAu, kLg2 = 0x3ECCCCCCu, kLg3 = 0x3E924925u, kLg4 = 0x3E638E29u;
        constexpr uint32_t kLg5 = 0x3E3A3324u, kLg6 = 0x3E1CD04Eu, kLg7 = 0x3E178896u;

        // =============================================================================================================
        // 0x119770 logf(x) (f12 -> f0), newlib's __ieee754_logf with no denormals and the largest exponent normal:
        //   x = 2^k (1 + f), f in [sqrt(2)/2 - 1, sqrt(2) - 1]
        //   f tiny (|f| < 2^-20 of the mantissa): k ln2 - (f - f^2 (1/2 - f/3))
        //   else s = f/(2+f), R = s^2 (Lg1 + s^4 (Lg3 + s^4 (Lg5 + s^4 Lg7))) + s^4 (Lg2 + s^4 (Lg4 + s^4 Lg6)),
        //   with the 1/2 f^2 correction when the mantissa is above 1.5 (as fdlibm's i = (ix - 0x6147a) | (0x6b851 - ix))
        //   zero and denormals: the word at 0x3C49B4 (-HUGE); negative: (x - x)/0 (the divide-by-zero flag)
        Result logfLeaf(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            auto done = [&](uint32_t jrPc) {
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            const uint32_t hx = bitsOf(c->f[12]);
            R.s32(v1, hx);
            R.u64(a1, R(v1));
            R.s32(v0, 0x7FFF0000u);
            R.s32(a2, 0x007F0000u);
            R.u64(v0, R(v0) | 0xFFFFu);
            R.u64(a2, R(a2) | 0xFFFFu);
            R.u64(v0, R(a1) & R(v0));
            const bool notZero = int64_t(R(a2)) < int64_t(R(v0));
            R.u64(v0, notZero ? 1u : 0u);
            R.s32(v0, 0x003C0000u);
            if (!notZero) // zero or denormal
            {
                c->f[0] = g.read<float>(0x003C49B4u);
                return done(0x00119798u);
            }
            R.s32(a0, uint32_t(int32_t(R.u32(a1)) >> 23));
            if (int32_t(R.u32(a1)) < 0) // negative
            {
                c->f[1] = sub(c->f[12], c->f[12]);
                c->f[0] = fbits(0);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                return done(0x001197BCu);
            }
            R.u64(a1, R(a1) & R(a2)); // the mantissa
            R.s32(v1, 0x004A0000u);
            R.u64(v1, R(v1) | 0xFB20u);
            R.s32(v1, R.u32(v1) + R.u32(a1));
            R.s32(v0, 0x00800000u);
            R.u64(v1, R(v1) & R(v0)); // i: mantissa >= sqrt(2)
            R.s32(a0, R.u32(a0) - 127u);
            R.s32(v0, 0x3F800000u);
            R.u64(v0, R(v1) ^ R(v0));
            R.u64(v0, R(a1) | R(v0)); // x normalised into [sqrt(2)/2, sqrt(2)]
            c->f[12] = fbits(R.u32(v0));
            R.s32(v1, uint32_t(int32_t(R.u32(v1)) >> 23));
            const float one = R.konst(0, 0x3F800000u);
            R.s32(v0, R.u32(a1) + 15u);
            R.s32(a0, R.u32(a0) + R.u32(v1)); // k
            R.u64(v0, R(v0) & R(a2));
            R.u64(v0, int64_t(R(v0)) < 16 ? 1u : 0u);
            c->f[12] = sub(c->f[12], one); // f
            const int32_t k = int32_t(R.u32(a0));
            if (R(v0) != 0u) // |f| < 2^-20
            {
                c->f[0] = fbits(0);
                const bool fZero = FPU_C_EQ_S(c->f[12], c->f[0]);
                c->fcr31 = fZero ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
                if (fZero)
                {
                    if (k == 0)
                        return done(0x00119A48u); // log(1) = 0
                    c->f[9] = fromInt(k);
                    R.konst(1, kLn2Hi);
                    R.konst(0, kLn2Lo);
                    c->f[1] = mul(c->f[9], c->f[1]);
                    c->f[0] = mul(c->f[9], c->f[0]);
                    c->f[0] = add(c->f[1], c->f[0]);
                    return done(0x00119858u);
                }
                c->f[2] = mul(c->f[12], c->f[12]);
                R.konst(0, 0x3EAAAAAAu); // 1/3
                R.konst(1, 0x3F000000u); // 1/2
                c->f[0] = mul(c->f[12], c->f[0]);
                c->f[1] = sub(c->f[1], c->f[0]);
                c->f[2] = mul(c->f[2], c->f[1]); // R = f^2 (1/2 - f/3)
                if (k == 0)
                {
                    c->f[0] = sub(c->f[12], c->f[2]);
                    return done(0x00119884u);
                }
                c->f[9] = fromInt(k);
                R.konst(0, kLn2Lo);
                R.konst(1, kLn2Hi);
                c->f[0] = mul(c->f[9], c->f[0]);
                c->f[1] = mul(c->f[9], c->f[1]);
                c->f[0] = sub(c->f[2], c->f[0]);
                c->f[0] = sub(c->f[0], c->f[12]);
                c->f[0] = sub(c->f[1], c->f[0]);
                return done(0x001198C0u);
            }
            // s = f/(2+f), the polynomial
            const float two = R.konst(0, 0x40000000u);
            R.s32(v1, 0xFFCF0000u);
            R.konst(1, kLg7);
            R.s32(v0, 0x00350000u);
            c->f[0] = add(c->f[12], two);
            R.konst(8, kLg5);
            R.konst(2, kLg6);
            R.u64(v1, R(v1) | 0x5C30u);
            R.konst(5, kLg4);
            R.u64(v0, R(v0) | 0xC288u);
            R.konst(6, kLg3);
            R.s32(v0, R.u32(v0) - R.u32(a1));
            c->f[10] = g.fdiv(c->f[12], c->f[0]); // s
            R.konst(4, kLg2);
            R.konst(7, kLg1);
            R.s32(v1, R.u32(a1) + R.u32(v1));
            R.u64(v1, R(v1) | R(v0));
            c->f[9] = fromInt(k);
            c->f[3] = mul(c->f[10], c->f[10]); // z = s^2
            c->f[0] = mul(c->f[3], c->f[3]);   // w = z^2
            c->f[1] = mul(c->f[0], c->f[1]);
            c->f[2] = mul(c->f[0], c->f[2]);
            c->f[1] = add(c->f[1], c->f[8]);
            c->f[2] = add(c->f[2], c->f[5]);
            c->f[1] = mul(c->f[0], c->f[1]);
            c->f[2] = mul(c->f[0], c->f[2]);
            c->f[1] = add(c->f[1], c->f[6]);
            c->f[2] = add(c->f[2], c->f[4]);
            c->f[1] = mul(c->f[0], c->f[1]);
            c->f[0] = mul(c->f[0], c->f[2]); // t2
            c->f[1] = add(c->f[1], c->f[7]);
            c->f[3] = mul(c->f[3], c->f[1]); // t1
            c->f[2] = add(c->f[3], c->f[0]); // R
            if (int32_t(R.u32(v1)) > 0)      // the mantissa above 1.5: hfsq = f^2/2
            {
                R.konst(0, 0x3F000000u);
                c->f[0] = mul(c->f[12], c->f[0]);
                c->f[4] = mul(c->f[0], c->f[12]);
                if (k == 0)
                {
                    c->f[0] = add(c->f[4], c->f[2]);
                    c->f[0] = mul(c->f[10], c->f[0]);
                    c->f[0] = sub(c->f[4], c->f[0]);
                    c->f[0] = sub(c->f[12], c->f[0]);
                    return done(0x001199B8u);
                }
                c->f[0] = add(c->f[4], c->f[2]);
                R.konst(2, kLn2Hi);
                R.konst(1, kLn2Lo);
                c->f[2] = mul(c->f[9], c->f[2]);
                c->f[1] = mul(c->f[9], c->f[1]);
                c->f[0] = mul(c->f[10], c->f[0]);
                c->f[0] = add(c->f[0], c->f[1]);
                c->f[0] = sub(c->f[4], c->f[0]);
                c->f[0] = sub(c->f[0], c->f[12]);
                c->f[0] = sub(c->f[2], c->f[0]);
                return done(0x001199F4u);
            }
            c->f[0] = sub(c->f[12], c->f[2]);
            if (k == 0)
            {
                c->f[0] = mul(c->f[10], c->f[0]);
                c->f[0] = sub(c->f[12], c->f[0]);
                return done(0x00119A0Cu);
            }
            R.konst(2, kLn2Hi);
            R.konst(1, kLn2Lo);
            c->f[2] = mul(c->f[9], c->f[2]);
            c->f[1] = mul(c->f[9], c->f[1]);
            c->f[0] = mul(c->f[10], c->f[0]);
            c->f[0] = sub(c->f[0], c->f[1]);
            c->f[0] = sub(c->f[0], c->f[12]);
            c->f[0] = sub(c->f[2], c->f[0]);
            return done(0x00119A48u);
        }

        // =============================================================================================================
        // 0x11C2B8 __kernel_tanf(x = f12, y = f13, iy = a0): tan(x + y) on [-pi/4, pi/4] (iy = 1) or -1/tan (iy = -1),
        // newlib kf_tan.c: |x| >= 0.6744 is folded to pi/4 - |x|; the odd polynomial T[0..12] (the table 0x3C4FC0);
        // for iy = -1 the reciprocal with the low part (t, the high 20 bits of w). |x| < 2^-28 returns x, -1/x or (with
        // x = 0 and iy = -1) 1/fabsf(x), calling fabsf 0x11D210 through the table.
        constexpr uint32_t kTanTable = 0x003C4FC0u;
        Result kernelTanf(Guest &g)
        {
            const uint32_t sp = g.sp() - 32u;
            if (!Guest::isPlainRam(sp, 32u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            auto done = [&]() { // (c530/c534: ld ra, jr ra, sp += 32)
                R.u64(31, g.read<uint64_t>(sp + 16));
                SET_GPR_S32(c, 29, int32_t(sp + 32u));
                c->branch_pc = 0x0011C534u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            SET_GPR_S32(c, 29, int32_t(sp));
            c->f[16] = c->f[12];
            R.s32(a2, bitsOf(c->f[16]));
            R.s32(v1, 0x7FFF0000u);
            R.s32(v0, 0x317F0000u);
            R.u64(v1, R(v1) | 0xFFFFu);
            R.u64(v0, R(v0) | 0xFFFFu);
            R.u64(a1, R(a2) & R(v1)); // ix
            R.u64(v0, int64_t(R(v0)) < int64_t(R(a1)) ? 1u : 0u);
            g.write64(sp + 16, g.reg64(31));
            bool tiny = R(v0) == 0u;
            if (tiny) // |x| < 2^-28
            {
                const int32_t t = truncToInt(c->f[16]);
                std::memcpy(&c->f[0], &t, 4);
                R.s32(v0, uint32_t(t));
                const bool truncZero = R(v0) == 0u;
                R.s32(v0, 0x3F2C0000u);
                if (truncZero)
                {
                    R.s32(v0, R.u32(a0) + 1u);
                    R.u64(v0, R(a1) | R(v0));
                    if (R(v0) == 0u) // x = 0, iy = -1: 1/fabsf(x)
                    {
                        c->branch_pc = 0x0011C304u;
                        c->in_delay_slot = false;
                        if (!g.call(0x0011D210u, 0x0011C304u))
                            return Result::Resumed;
                        const float one = R.konst(1, 0x3F800000u);
                        c->f[0] = g.fdiv(one, c->f[0]);
                        return done();
                    }
                    R.s32(v0, 1);
                    if (R(a0) == R(v0)) // iy = 1: x
                    {
                        c->f[0] = c->f[16];
                        return done();
                    }
                    const float minusOne = R.konst(0, 0xBF800000u); // -1/x
                    c->f[0] = g.fdiv(minusOne, c->f[16]);
                    return done();
                }
                tiny = false; // ((int)x != 0: never for |x| < 2^-28; the general path, lui already done)
            }
            else
                R.s32(v0, 0x3F2C0000u);
            R.u64(v0, R(v0) | 0xA13Fu);
            R.u64(v0, int64_t(R(v0)) < int64_t(R(a1)) ? 1u : 0u);
            if (R(v0) != 0u) // |x| >= 0.6744: x = pi/4 - |x| + (pio4lo - y)
            {
                if (int32_t(R.u32(a2)) < 0)
                {
                    c->f[16] = neg(c->f[16]);
                    c->f[13] = neg(c->f[13]);
                }
                const float pio4 = R.konst(0, 0x3F490FDAu);
                const float pio4lo = R.konst(1, 0x33222167u);
                c->f[15] = sub(pio4, c->f[16]);
                c->f[14] = sub(pio4lo, c->f[13]);
                c->f[13] = fbits(0);
                c->f[16] = add(c->f[15], c->f[14]);
            }
            c->f[15] = mul(c->f[16], c->f[16]); // z
            R.s32(v0, 0x003C0000u);
            R.s32(v0, kTanTable);
            R.s32(v1, 0x3F2C0000u);
            auto T = [&](int i) { return g.read<float>(kTanTable + 4u * uint32_t(i)); };
            c->f[8] = T(12);
            R.u64(v1, R(v1) | 0xA13Fu);
            c->f[9] = T(11);
            R.u64(v1, int64_t(R(v1)) < int64_t(R(a1)) ? 1u : 0u);
            c->f[14] = mul(c->f[15], c->f[15]); // w
            c->f[0] = T(10);
            c->f[1] = T(9);
            c->f[12] = mul(c->f[15], c->f[16]); // s
            c->f[2] = T(8);
            c->f[3] = T(7);
            c->f[8] = mul(c->f[14], c->f[8]);
            c->f[5] = T(6);
            c->f[9] = mul(c->f[14], c->f[9]);
            c->f[4] = T(5);
            c->f[6] = T(4);
            c->f[7] = T(3);
            c->f[0] = add(c->f[0], c->f[8]);
            c->f[8] = T(0);
            c->f[1] = add(c->f[1], c->f[9]);
            c->f[10] = T(2);
            c->f[11] = T(1);
            c->f[8] = mul(c->f[8], c->f[12]);
            c->f[0] = mul(c->f[14], c->f[0]);
            c->f[1] = mul(c->f[14], c->f[1]);
            c->f[2] = add(c->f[2], c->f[0]);
            c->f[3] = add(c->f[3], c->f[1]);
            c->f[2] = mul(c->f[14], c->f[2]);
            c->f[3] = mul(c->f[14], c->f[3]);
            c->f[5] = add(c->f[5], c->f[2]);
            c->f[4] = add(c->f[4], c->f[3]);
            c->f[5] = mul(c->f[14], c->f[5]);
            c->f[4] = mul(c->f[14], c->f[4]);
            c->f[6] = add(c->f[6], c->f[5]);
            c->f[7] = add(c->f[7], c->f[4]);
            c->f[6] = mul(c->f[14], c->f[6]);
            c->f[7] = mul(c->f[14], c->f[7]);
            c->f[10] = add(c->f[10], c->f[6]);
            c->f[3] = add(c->f[11], c->f[7]);
            c->f[5] = mul(c->f[15], c->f[10]);
            c->f[0] = add(c->f[3], c->f[5]);
            c->f[0] = mul(c->f[12], c->f[0]);
            c->f[0] = add(c->f[0], c->f[13]);
            c->f[0] = mul(c->f[15], c->f[0]);
            c->f[3] = add(c->f[13], c->f[0]);
            c->f[3] = add(c->f[3], c->f[8]); // r
            c->f[14] = add(c->f[16], c->f[3]); // w = x + r
            if (R(v1) != 0u) // folded: v = iy; (1 - ((hx >> 30) & 2)) * (v - 2 (x - (w*w/(w + v) - r)))
            {
                c->f[5] = fromInt(int32_t(R.u32(a0)));
                R.s32(v1, uint32_t(int32_t(R.u32(a2)) >> 30));
                c->f[0] = mul(c->f[14], c->f[14]);
                R.u64(v1, R(v1) & 2u);
                R.s32(v0, 1);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                c->f[1] = add(c->f[14], c->f[5]);
                c->f[2] = fromInt(int32_t(R.u32(v0)));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = sub(c->f[0], c->f[3]);
                c->f[0] = sub(c->f[16], c->f[0]);
                c->f[0] = add(c->f[0], c->f[0]);
                c->f[0] = sub(c->f[5], c->f[0]);
                c->f[0] = mul(c->f[2], c->f[0]);
                return done();
            }
            R.s32(v0, 1);
            c->f[0] = c->f[14];
            if (R(a0) == R(v0)) // iy = 1: w
                return done();
            // iy = -1: -1/w with the low part, t = -1/w and z = w truncated to its high 20 bits
            R.s32(v1, bitsOf(c->f[14]));
            R.u64(v0, R(v1));
            R.s32(v1, 0xFFFFF000u);
            R.u64(v0, R(v0) & R(v1));
            c->f[15] = fbits(R.u32(v0));
            c->f[1] = sub(c->f[15], c->f[16]);
            const float minusOne = R.konst(0, 0xBF800000u);
            c->f[0] = g.fdiv(minusOne, c->f[14]);
            c->f[5] = sub(c->f[3], c->f[1]);
            c->f[1] = c->f[0];
            g.write<float>(sp + 0, c->f[1]);
            R.s32(v0, g.read<uint32_t>(sp + 0));
            R.u64(v0, R(v0) & R(v1));
            c->f[3] = fbits(R.u32(v0));
            c->f[4] = mul(c->f[3], c->f[15]);
            const float one = R.konst(2, 0x3F800000u);
            c->f[1] = mul(c->f[3], c->f[5]);
            c->f[12] = add(c->f[4], one);
            c->f[1] = add(c->f[12], c->f[1]);
            c->f[0] = mul(c->f[0], c->f[1]);
            c->f[0] = add(c->f[3], c->f[0]);
            return done();
        }

        // =============================================================================================================
        // 0x11D550 tanf(x): |x| <= pi/4 -> __kernel_tanf(x, 0, 1); else __ieee754_rem_pio2f (0x11A318, left to the
        // original, through the table) to n and y[2], then __kernel_tanf(y0, y1, 1 - 2 (n & 1)).
        Result tanfCall(Guest &g)
        {
            const uint32_t sp = g.sp() - 48u;
            if (!Guest::isPlainRam(sp, 48u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            SET_GPR_S32(c, 29, int32_t(sp));
            c->f[0] = c->f[12];
            g.write64(sp + 32, g.reg64(31));
            g.write<float>(sp + 16, c->f[0]);
            R.s32(v1, 0x7FFF0000u);
            c->f[13] = fbits(0);
            R.s32(a1, g.read<uint32_t>(sp + 16));
            R.u64(v1, R(v1) | 0xFFFFu);
            R.s32(v0, 0x3F490000u);
            R.u64(v1, R(a1) & R(v1));
            R.u64(v0, R(v0) | 0x0FDAu);
            R.u64(v0, int64_t(R(v0)) < int64_t(R(v1)) ? 1u : 0u);
            R.u64(a0, R(29));
            if (R(v0) == 0u) // |x| <= pi/4
            {
                R.s32(a0, 1);
                c->branch_pc = 0x0011D588u;
                c->in_delay_slot = false;
                if (!g.call(0x0011C2B8u, 0x0011D588u))
                    return Result::Resumed;
            }
            else
            {
                if (!g.call(0x0011A318u, 0x0011D598u)) // n = rem_pio2f(x, y) (branch_pc: a nop delay slot)
                    return Result::Resumed;
                R.s32(a0, 1);
                R.u64(v0, R(v0) & 1u);
                c->f[12] = g.read<float>(sp + 0);
                R.s32(v0, R.u32(v0) << 1);
                c->f[13] = g.read<float>(sp + 4);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                c->branch_pc = 0x0011D5B4u;
                c->in_delay_slot = false;
                if (!g.call(0x0011C2B8u, 0x0011D5B4u))
                    return Result::Resumed;
            }
            R.u64(31, g.read<uint64_t>(sp + 32));
            SET_GPR_S32(c, 29, int32_t(sp + 48u));
            c->branch_pc = 0x0011D5C0u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    void addLibmRewrites()
    {
        add({"Pes6Libm_logf", "libm", 0x00119770u, &logfLeaf, false, 8, 1, 0, 0, {}});
        // tanf and its kernel are written but NOT registered: no run so far calls them (0 calls on the base run; the
        // callers are the camera's FOV modes 0x12A1E8/0x12A234 and 0x1A4304), so they are unverified. Register them
        // (group "libm") once a run that calls tan exists, and check them there first.
        (void)&kernelTanf;
        (void)&tanfCall;
        // add({"Pes6Libm_kernel_tanf", "libm", 0x0011C2B8u, &kernelTanf, false, 64, 4, 32, 0, {}});
        // Rewrite tan{"Pes6Libm_tanf", "libm", 0x0011D550u, &tanfCall, false, 4000, 200, 256, 0, {}};
        // tan.wholeRam = true; // (rem_pio2f, the original, writes y[] in its frame and below)
        // add(tan);
    }
}
