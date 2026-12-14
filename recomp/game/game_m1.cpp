// Quaternion and rotation math of the animation and skeleton code, and the sine of the look-at code (group "m1").
// The VU0 work is written as the recompiled code does it: every instruction's destination lanes are merged with the
// mask the original uses, so vf4-vf13 and ACC end with the same bits. The stack frame of Pes6Math_Sin is the original's.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Integer registers, written as the recompiled code writes them (SET_GPR_* keep the upper halves the same way).
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.xx.s: the condition goes to FCR31 bit 23
            void compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            }
        };

        // A VU0 instruction's result merged into vf[d] (or ACC) lane by lane: the mask is -1 in the lanes it writes.
        inline __m128i lanes(bool x, bool y, bool z, bool w)
        {
            return _mm_set_epi32(w ? -1 : 0, z ? -1 : 0, y ? -1 : 0, x ? -1 : 0);
        }
        inline void setVf(R5900Context *c, int d, __m128 res, __m128i mask)
        {
            c->vu0_vf[d] = _mm_blendv_ps(c->vu0_vf[d], res, _mm_castsi128_ps(mask));
        }
        inline void setAcc(R5900Context *c, __m128 res, __m128i mask)
        {
            c->vu0_acc = _mm_blendv_ps(c->vu0_acc, res, _mm_castsi128_ps(mask));
        }
        // the .x/.y/.z/.w broadcast of a VU0 operand
        template <int lane>
        inline __m128 bc(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(lane, lane, lane, lane)); }
        // vmr32: (x, y, z, w) -> (y, z, w, x)
        inline __m128 rotate(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)); }
        // the cross-product operands of vopmula/vopmsub: (y, z, x) and (z, x, y) of the first and second operand
        inline __m128 crossA(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
        inline __m128 crossB(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }

        // Frame of a function that calls out: f20 at sp+0, ra at sp+raOffset, the frame below the caller's sp.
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

        // 12BE80, Pes6Math_QuaternionToMatrix(out a0, quat a1): the rotation matrix of a unit quaternion (x, y, z, w) as
        // four rows (row-major, row vectors, translation zero), written as four quadwords at out+0/16/32/48.
        Result quaternionToMatrix(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t quat = g.reg(a1) & ~15u, out = g.reg(a0) & ~15u;
            if (!Guest::isPlainRam(quat, 16) || !Guest::isPlainRam(out, 64)) return Result::Declined;
            auto &vf = c->vu0_vf;

            // vf4 = q; vf8 = (0,0,0,1) built from vf0 (the unit w of the VU0 constant register)
            vf[4] = _mm_castsi128_ps(g.read<__m128i>(quat));
            setVf(c, 8, ps2_vsub(vf[0], vf[0]), lanes(1, 1, 1, 1));  // vsub.xyzw vf8, vf0, vf0
            setVf(c, 8, ps2_vadd(vf[8], vf[0]), lanes(0, 0, 0, 1));  // vadd.w vf8, vf8, vf0
            // vf7, vf6, vf5 = vf8 rotated by one lane each time: the rows of the zero-padded (w,x,y,z) basis
            setVf(c, 7, rotate(vf[8]), lanes(1, 1, 1, 1));              // vmr32.xyzw vf7, vf8
            setVf(c, 6, rotate(vf[7]), lanes(1, 1, 1, 1));              // vmr32.xyzw vf6, vf7
            setVf(c, 5, rotate(vf[6]), lanes(1, 1, 1, 1));              // vmr32.xyzw vf5, vf6

            // doubled quaternion components: vf10 = 2q
            setVf(c, 10, ps2_vadd(vf[4], vf[4]), lanes(1, 1, 1, 1));    // vadd.xyzw vf10, vf4, vf4
            setVf(c, 11, ps2_vmul(vf[10], vf[4]), lanes(1,1,1,0));   // vmul.xyz vf11, vf10, vf4
            // cross products of 2q with q: ACC = (2q)(yzx) * q(zxy)
            setAcc(c, ps2_vmul(crossA(vf[10]), crossB(vf[4])), lanes(1,1,1,0));   // vopmula.xyz ACC, vf10, vf4
            const __m128 w4 = bc<3>(vf[4]);                                            // the w of q
            setVf(c, 12, ps2_vadd(c->vu0_acc, ps2_vmul(vf[10], w4)), lanes(1,1,1,0)); // vmaddw.xyz vf12, vf10, vf4w
            setVf(c, 13, ps2_vsub(c->vu0_acc, ps2_vmul(vf[10], w4)), lanes(1,1,1,0)); // vmsubw.xyz vf13, vf10, vf4w
            // the diagonal and off-diagonal terms of the four rows
            setVf(c, 5, ps2_vsub(vf[5], bc<1>(vf[11])), lanes(1, 0, 0, 0));  // vsuby.x vf5, vf5, vf11y
            setVf(c, 5, ps2_vadd(vf[5], bc<2>(vf[12])), lanes(0, 1, 0, 0));  // vaddz.y vf5, vf5, vf12z
            setVf(c, 5, ps2_vadd(vf[5], bc<1>(vf[13])), lanes(0, 0, 1, 0));  // vaddy.z vf5, vf5, vf13y
            setVf(c, 5, ps2_vsub(vf[5], bc<2>(vf[11])), lanes(1, 0, 0, 0));  // vsubz.x vf5, vf5, vf11z
            setVf(c, 6, ps2_vsub(vf[6], bc<0>(vf[11])), lanes(0, 1, 0, 0));  // vsubx.y vf6, vf6, vf11x
            setVf(c, 6, ps2_vadd(vf[6], bc<2>(vf[13])), lanes(1, 0, 0, 0));  // vaddz.x vf6, vf6, vf13z
            setVf(c, 6, ps2_vadd(vf[6], bc<0>(vf[12])), lanes(0, 0, 1, 0));  // vaddx.z vf6, vf6, vf12x
            setVf(c, 6, ps2_vsub(vf[6], bc<2>(vf[11])), lanes(0, 1, 0, 0));  // vsubz.y vf6, vf6, vf11z
            setVf(c, 7, ps2_vsub(vf[7], bc<0>(vf[11])), lanes(0, 0, 1, 0));  // vsubx.z vf7, vf7, vf11x
            setVf(c, 7, ps2_vadd(vf[7], bc<1>(vf[12])), lanes(1, 0, 0, 0));  // vaddy.x vf7, vf7, vf12y
            setVf(c, 7, ps2_vadd(vf[7], bc<0>(vf[13])), lanes(0, 1, 0, 0));  // vaddx.y vf7, vf7, vf13x
            setVf(c, 7, ps2_vsub(vf[7], bc<1>(vf[11])), lanes(0, 0, 1, 0));  // vsuby.z vf7, vf7, vf11y
            // the four rows to out+0/16/32/48 (sqc2 of vf5..vf8, the last one in the jr delay slot)
            g.write128(out + 0, _mm_castps_si128(vf[5]));
            g.write128(out + 16, _mm_castps_si128(vf[6]));
            g.write128(out + 32, _mm_castps_si128(vf[7]));
            g.write128(out + 48, _mm_castps_si128(vf[8]));

            c->branch_pc = 0x12BEE8;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 12BF70, Pes6Math_RotateVectorByQuaternion(out a0, quat a1, vector a2): rotates the xyz of the vector by the
        // quaternion (v' = v + 2w(q x v) + 2 q x (q x v), as the VU0 code evaluates it), w of the vector kept.
        Result rotateVectorByQuaternion(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t quat = g.reg(a1) & ~15u, vec = g.reg(a2) & ~15u, out = g.reg(a0) & ~15u;
            if (!Guest::isPlainRam(quat, 16) || !Guest::isPlainRam(vec, 16) || !Guest::isPlainRam(out, 16))
                return Result::Declined;
            auto &vf = c->vu0_vf;

            vf[4] = _mm_castsi128_ps(g.read<__m128i>(quat)); // q
            vf[5] = _mm_castsi128_ps(g.read<__m128i>(vec));  // v
            setVf(c, 7, ps2_vmul(vf[4], vf[5]), lanes(1,1,1,0));                   // vmul.xyz vf7, vf4, vf5: q*v (dot terms)
            setVf(c, 8, ps2_vmul(vf[4], bc<3>(vf[4])), lanes(0, 0, 0, 1));           // vmulw.w vf8, vf4, vf4w: w*w
            setAcc(c, ps2_vmul(crossA(vf[5]), crossB(vf[4])), lanes(1,1,1,0));    // vopmula.xyz ACC, vf5, vf4
            setVf(c, 9, ps2_vsub(c->vu0_acc, ps2_vmul(crossA(vf[4]), crossB(vf[5]))), lanes(1,1,1,0)); // vopmsub.xyz vf9, vf4, vf5
            setAcc(c, ps2_vmul(vf[0], bc<0>(vf[7])), lanes(0, 0, 0, 1));             // vmulax.w ACC, vf0, vf7x
            setAcc(c, ps2_vadd(c->vu0_acc, ps2_vmul(vf[0], bc<1>(vf[7]))), lanes(0, 0, 0, 1)); // vmadday.w ACC, vf0, vf7y
            setVf(c, 7, ps2_vadd(c->vu0_acc, ps2_vmul(vf[0], bc<2>(vf[7]))), lanes(0, 0, 0, 1)); // vmaddz.w vf7, vf0, vf7z
            setAcc(c, ps2_vmul(vf[5], bc<3>(vf[8])), lanes(1,1,1,0));             // vmulaw.xyz ACC, vf5, vf8w
            setAcc(c, ps2_vadd(c->vu0_acc, ps2_vmul(vf[4], bc<3>(vf[7]))), lanes(1,1,1,0)); // vmaddaw.xyz ACC, vf4, vf7w
            setVf(c, 10, ps2_vsub(c->vu0_acc, ps2_vmul(vf[9], bc<3>(vf[4]))), lanes(1,1,1,0)); // vmsubw.xyz vf10, vf9, vf4w
            setAcc(c, ps2_vadd(vf[10], vf[10]), lanes(1,1,1,0));                  // vadda.xyz ACC, vf10, vf10
            setVf(c, 10, ps2_vsub(c->vu0_acc, ps2_vmul(vf[5], bc<3>(vf[0]))), lanes(1,1,1,0)); // vmsubw.xyz vf10, vf5, vf0w
            setVf(c, 10, ps2_vmul(vf[5], bc<3>(vf[0])), lanes(0, 0, 0, 1));          // vmulw.w vf10, vf5, vf0w
            g.write128(out, _mm_castps_si128(vf[10]));                               // sqc2 vf10 (jr delay slot)

            c->branch_pc = 0x12BFAC;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 130A50, Pes6Anim_ReadQuaternionPair(bone a0): reads two packed quaternions of four signed shorts from the two
        // animation streams (cursors at 0x3FB788 and 0x3FB78C, 8 bytes each), stores them as floats at bone+0x80 and
        // bone+0x90 scaled by a2 = 1/32768 (0x38000100 bits as 0x3800 << 16 | 0x100 with the 0x100 mask), then
        // normalizes both through VU0.
        Result readQuaternionPair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t bone = g.reg(a0);
            // the stream cursors and the bone's +0x80..+0x9F slots must be plain RAM, else the original runs
            const uint32_t cursorA = g.read<uint32_t>(0x3FB788u), cursorB = g.read<uint32_t>(0x3FB78Cu);
            if (!Guest::isPlainRam(cursorA, 8) || !Guest::isPlainRam(cursorB, 8) || !Guest::isPlainRam(bone + 128, 32) ||
                !Guest::isPlainRam((bone + 128) & ~15u, 48))
                return Result::Declined;

            // scale constant 0x38000100 in a2, the stream cursors in t1 (A) and t0 (B)
            r.s32(v1, 0x400000);
            r.s32(a2, 0x38000000);
            r.u64(a2, r(a2) | 256u);
            r.s32(t1, cursorA);
            r.s32(a1, 0x400000);
            r.s32(v1, 0x400000);
            r.s32(a3, r.u32(t1) + 8);
            r.s32(t0, cursorB);
            g.write<uint32_t>(0x3FB788u, r.u32(a3));  // sw a3: cursor A += 8
            r.s32(v1, 0x400000);
            r.s32(a1, r.u32(t0) + 8);
            g.write<uint32_t>(0x3FB78Cu, r.u32(a1)); // sw a1: cursor B += 8

            // stream A: four shorts to bone+0x80..0x8C as floats (lh, mtc1, cvt.s.w, swc1)
            for (int i = 0; i < 4; ++i)
            {
                r.s32(v1, int32_t(g.read<int16_t>(r.u32(t1) + 2 * i)));
                c->f[0] = std::bit_cast<float>(r.u32(v1));
                c->f[0] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                g.write<uint32_t>(bone + 128 + 4 * i, std::bit_cast<uint32_t>(c->f[0]));
            }
            // stream B: four shorts to bone+0x90..0x9C
            for (int i = 0; i < 4; ++i)
            {
                r.s32(v1, int32_t(g.read<int16_t>(r.u32(t0) + 2 * i)));
                c->f[0] = std::bit_cast<float>(r.u32(v1));
                c->f[0] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                g.write<uint32_t>(bone + 144 + 4 * i, std::bit_cast<uint32_t>(c->f[0]));
            }

            // VU0: the first quaternion times the scale (a2 broadcast to every lane) into bone+0x80
            c->vu0_vf[4] = _mm_castsi128_ps(g.read<__m128i>((bone + 128) & ~15u));
            c->vu0_vf[5] = _mm_castsi128_ps(GPR_VEC(c, a2));                          // qmtc2.ni a2, vf5
            setVf(c, 6, ps2_vmul(c->vu0_vf[4], bc<0>(c->vu0_vf[5])), lanes(1, 1, 1, 1)); // vmulx.xyzw vf6, vf4, vf5x
            g.write128((bone + 128) & ~15u, _mm_castps_si128(c->vu0_vf[6]));              // sqc2 vf6, 0x80(a0)
            // and the second one into bone+0x90 (the last store, in the jr delay slot)
            c->vu0_vf[4] = _mm_castsi128_ps(g.read<__m128i>((bone + 144) & ~15u));
            c->vu0_vf[5] = _mm_castsi128_ps(GPR_VEC(c, a2));
            setVf(c, 6, ps2_vmul(c->vu0_vf[4], bc<0>(c->vu0_vf[5])), lanes(1, 1, 1, 1));
            c->branch_pc = 0x130B3C;
            c->in_delay_slot = false;
            g.write128((bone + 144) & ~15u, _mm_castps_si128(c->vu0_vf[6]));
            g.ret();
            return Result::Done;
        }

        // 152DB0, Pes6Math_Sin(x in f12) -> f0: the angle is brought into [-pi/2, pi/2] by reflecting through +-pi
        // (a guest call of the range helper at 146C70 when it is outside), then the ninth-degree odd polynomial with
        // the coefficients at 0x3C7230 (VU0, the result lane x in f0).
        Result sine(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 0, 1};
            if (!frame.enter()) return Result::Declined;

            // the saved f20 is x; f0 = pi/2 (0x3FC90FDB)
            c->f[20] = FPU_MOV_S(c->f[12]);
            r.s32(v0, 0x3FC90000);
            r.u64(v0, r(v0) | 4059u);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLE_S(c->f[20], c->f[0])); // x <= pi/2 ?
            if (c->fcr31 & 0x800000)
            {
                // taken: the delay slot loads -pi/2 into v0, then the lower bound test
                r.s32(v0, 0xBFC90000);
                goto lowerBound;
            }
            // x > pi/2: reflect through pi. f20 = pi - x is computed in the delay slot, then the helper 146C70 runs
            r.s32(v0, 0x40490000);
            r.s32(a0, 0x3C0000);
            r.u64(v0, r(v0) | 4059u);
            r.s32(a0, r.u32(a0) + 29248);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            c->f[20] = FPU_SUB_S(c->f[0], c->f[20]);
            c->branch_pc = 0x152DEC;
            c->in_delay_slot = false;
            if (!g.call(0x146C70, 0x152DEC)) return Result::Resumed;
            // after the helper: skip the lower bound (b 152E30, delay slot nop)
            goto polynomial;

        lowerBound:
            // -pi/2 in v0 and f0 (152DFC): x < -pi/2 ?
            r.u64(v0, r(v0) | 4059u);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            r.compare(FPU_C_OLT_S(c->f[20], c->f[0]));
            if (!(c->fcr31 & 0x800000)) goto polynomial;
            // x < -pi/2: reflect through -pi, f20 = -pi - x in the delay slot, then the helper
            r.s32(v0, 0xC0490000);
            r.s32(a0, 0x3C0000);
            r.u64(v0, r(v0) | 4059u);
            r.s32(a0, r.u32(a0) + 29264);
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            c->f[20] = FPU_SUB_S(c->f[0], c->f[20]);
            c->branch_pc = 0x152E28;
            c->in_delay_slot = false;
            if (!g.call(0x146C70, 0x152E28)) return Result::Resumed;

        polynomial:
            // coefficient table at 0x3C7230; x (f20 bits) into vf6, squared, then the odd polynomial
            r.s32(v0, 0x3C0000);
            r.s32(v0, r.u32(v0) + 29232);
            SET_GPR_U32(c, t0, std::bit_cast<uint32_t>(c->f[20]));                    // mfc1 t0, f20
            c->vu0_vf[6] = _mm_castsi128_ps(GPR_VEC(c, t0));                          // qmtc2.ni t0, vf6
            c->vu0_vf[5] = _mm_castsi128_ps(g.read<__m128i>(r.u32(v0) & ~15u));       // lqc2 vf5, 0(v0)
            setVf(c, 6, rotate(c->vu0_vf[6]), lanes(0, 0, 0, 1));                     // vmr32.w vf6, vf6
            setVf(c, 4, ps2_vadd(c->vu0_vf[0], bc<0>(c->vu0_vf[6])), lanes(1, 0, 0, 0)); // vaddx.x vf4, vf0, vf6x
            setVf(c, 6, ps2_vmul(c->vu0_vf[6], c->vu0_vf[6]), lanes(1, 0, 0, 0));    // vmul.x vf6, vf6, vf6
            setVf(c, 4, ps2_vmul(c->vu0_vf[4], bc<0>(c->vu0_vf[0])), lanes(0, 1, 1, 1)); // vmulx.yzw vf4, vf4, vf0x
            setVf(c, 7, ps2_vmul(c->vu0_vf[5], bc<0>(c->vu0_vf[6])), lanes(1, 1, 1, 1)); // vmulx.xyzw vf7, vf5, vf6x
            setVf(c, 7, ps2_vmul(c->vu0_vf[7], bc<3>(c->vu0_vf[6])), lanes(1, 1, 1, 1)); // vmulw.xyzw vf7, vf7, vf6w
            setVf(c, 7, ps2_vmul(c->vu0_vf[7], bc<0>(c->vu0_vf[6])), lanes(1,1,1,0)); // vmulx.xyz vf7, vf7, vf6x
            setVf(c, 4, ps2_vadd(c->vu0_vf[4], bc<3>(c->vu0_vf[7])), lanes(1, 0, 0, 0)); // vaddw.x vf4, vf4, vf7w
            setVf(c, 7, ps2_vmul(c->vu0_vf[7], bc<0>(c->vu0_vf[6])), lanes(1,1,0,0)); // vmulx.xy vf7, vf7, vf6x
            setVf(c, 4, ps2_vadd(c->vu0_vf[4], bc<2>(c->vu0_vf[7])), lanes(1, 0, 0, 0)); // vaddz.x vf4, vf4, vf7z
            setVf(c, 7, ps2_vmul(c->vu0_vf[7], bc<0>(c->vu0_vf[6])), lanes(1, 0, 0, 0)); // vmulx.x vf7, vf7, vf6x
            setVf(c, 4, ps2_vadd(c->vu0_vf[4], bc<1>(c->vu0_vf[7])), lanes(1, 0, 0, 0)); // vaddy.x vf4, vf4, vf7y
            setVf(c, 4, ps2_vadd(c->vu0_vf[4], bc<0>(c->vu0_vf[7])), lanes(1, 0, 0, 0)); // vaddx.x vf4, vf4, vf7x
            SET_GPR_VEC(c, t0, _mm_castps_si128(c->vu0_vf[4]));                       // qmfc2.ni t0, vf4
            c->f[0] = std::bit_cast<float>(GPR_U32(c, t0));                           // mtc1 t0, f0

            // return: the frame restored (ra, f20), sp + 32 in the jr delay slot
            return frame.restoreAndReturn(0x152E8C);
        }
    }

    void addM1Rewrites()
    {
        auto m1 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t stackBytes) {
            Rewrite r{.name = name, .group = "m1", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m1("Pes6Math_QuaternionToMatrix", 0x12BE80, quaternionToMatrix, 0, 0);
        m1("Pes6Math_RotateVectorByQuaternion", 0x12BF70, rotateVectorByQuaternion, 0, 0);
        m1("Pes6Anim_ReadQuaternionPair", 0x130A50, readQuaternionPair, 0, 0);
        m1("Pes6Math_Sin", 0x152DB0, sine, 0, 4096);
    }
}
