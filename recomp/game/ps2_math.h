// The PS2's arithmetic as the recompiled code does it, for the rewrites (docs/REWRITE.md §4): the FPU through the
// runtime's ps2_fadd/ps2_fmul/... (no denormals, no Inf/NaN: the results are bit for bit the recompiled ones) and the
// VU0 macro instructions through ps2_vadd/ps2_vmul. Each helper says which instruction or SDK routine it stands for.
// Matrices are row vectors, row-major (pes6_game_types.h): p' = p * M.
#pragma once
#include "pes6_game_types.h"
#include "ps2_runtime_macros.h"

namespace pes6::rewrite::ps2
{
    using game::Mat4;
    using game::Vec4;

    inline float add(float a, float b) { return ps2_fadd(a, b); } // add.s
    inline float sub(float a, float b) { return ps2_fsub(a, b); } // sub.s
    inline float mul(float a, float b) { return ps2_fmul(a, b); } // mul.s
    inline float neg(float a) { return -a; }                      // neg.s
    inline float fromInt(int32_t v) { return float(v); }          // mtc1 + cvt.s.w
    inline int32_t truncToInt(float v) { return ps2_cvt_w_s(v); } // trunc.w.s / cvt.w.s
    // (div.s is Guest::fdiv: it also raises the divide-by-zero flag)

    // VU0 vectors
    inline __m128 load(const Vec4 &v) { return _mm_loadu_ps(&v.x); }
    inline Vec4 store(__m128 v)
    {
        Vec4 r;
        _mm_storeu_ps(&r.x, v);
        return r;
    }
    template <int lane>
    inline __m128 bc(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(lane, lane, lane, lane)); } // the .x/.y/.z/.w broadcast field
    inline __m128 vmul(__m128 a, __m128 b) { return ps2_vmul(a, b); }
    inline __m128 vadd(__m128 a, __m128 b) { return ps2_vadd(a, b); }
    inline __m128 vsub(__m128 a, __m128 b) { return ps2_vsub(a, b); }
    // dest.xyz = v.xyz, dest.w kept (a .xyz field mask)
    inline __m128 keepW(__m128 dest, __m128 v) { return _mm_blend_ps(v, dest, 0x8); }

    // What a VU0 routine leaves in the VU0 registers (vf4-vf9, ACC): no game code reads them after the call, but they
    // reach RAM when a caller saves a register later, so a rewrite leaves them as the original does (REWRITE.md §1).
    struct Vu0Regs
    {
        __m128 vf[10]; // vf4..vf9 at [4]..[9]
        __m128 acc;
    };

    // sceVu0MulMatrix(out, a, b) (0x103BB8): out[i] = b[i].x*a[0] + b[i].y*a[1] + b[i].z*a[2] + b[i].w*a[3], i.e.
    // out = b * a with row vectors; summed in VU0 order (ACC = a0*x, ACC += a1*y, ACC += a2*z, out = ACC + a3*w).
    // out may be a or b (both are read first, as the VU0 code loads a into vf4-vf7 and reads b row by row).
    inline Mat4 mulMatrix(const Mat4 &a, const Mat4 &b, Vu0Regs *regs = nullptr)
    {
        const __m128 a0 = _mm_loadu_ps(a.m[0]), a1 = _mm_loadu_ps(a.m[1]), a2 = _mm_loadu_ps(a.m[2]), a3 = _mm_loadu_ps(a.m[3]);
        Mat4 out;
        __m128 r = a0, acc = a0;
        for (int i = 0; i < 4; ++i)
        {
            r = _mm_loadu_ps(b.m[i]);
            acc = vmul(a0, bc<0>(r));
            acc = vadd(acc, vmul(a1, bc<1>(r)));
            acc = vadd(acc, vmul(a2, bc<2>(r)));
            _mm_storeu_ps(out.m[i], vadd(acc, vmul(a3, bc<3>(r))));
        }
        if (regs)
        {
            regs->vf[4] = a0, regs->vf[5] = a1, regs->vf[6] = a2, regs->vf[7] = a3;
            regs->vf[8] = r, regs->vf[9] = _mm_loadu_ps(out.m[3]), regs->acc = acc;
        }
        return out;
    }

    // vclipw.xyz q, q.w: the 6 CLIP judgement bits (-x, +x, -y, +y, -z, +z outside |w|... as the runtime: q > w, q < -w)
    inline uint32_t clipBits(__m128 q)
    {
        const __m128 w = bc<3>(q), negW = _mm_xor_ps(w, _mm_castsi128_ps(_mm_set1_epi32(int(0x80000000u))));
        const uint32_t gt = uint32_t(_mm_movemask_ps(_mm_cmpgt_ps(q, w))), lt = uint32_t(_mm_movemask_ps(_mm_cmplt_ps(q, negW)));
        return (lt & 1u) | ((gt & 1u) << 1) | ((lt & 2u) << 1) | ((gt & 2u) << 2) | ((lt & 4u) << 2) | ((gt & 4u) << 3);
    }
    // the CLIP flag register after one more vclipw (it keeps the last 4 judgements, 24 bits)
    inline uint32_t clipShift(uint32_t clipFlags, __m128 q) { return ((clipFlags << 6) | clipBits(q)) & 0xFFFFFFu; }
    // a point through a matrix as the culling code does it: ACC = m3*1, += m2*z, += m1*y, out = ACC + m0*x
    // (vmulaw/vmaddaz/vmadday/vmaddx); accOut = ACC after the third step
    inline __m128 transformWzyx(const __m128 m[4], __m128 p, __m128 one, __m128 *accOut = nullptr)
    {
        __m128 acc = vmul(m[3], bc<3>(one));
        acc = vadd(acc, vmul(m[2], bc<2>(p)));
        acc = vadd(acc, vmul(m[1], bc<1>(p)));
        if (accOut)
            *accOut = acc;
        return vadd(acc, vmul(m[0], bc<0>(p)));
    }

    // sceVu0UnitMatrix (0x103EB0): the identity, made from vf0 = (0,0,0,1)
    inline Mat4 unitMatrix()
    {
        Mat4 m{};
        m.m[0][0] = m.m[1][1] = m.m[2][2] = m.m[3][3] = 1.0f;
        return m;
    }

    // sceVu0InversMatrix (0x103CD0) for a rigid transform: the 3x3 part transposed, row 3 = -(t * R^T), w of row 3 kept.
    // Its registers: the transposed rows in t0-t2 (as 128-bit words), t3-t7 the steps of the transposition (pextlw,
    // pextuw), vf4-vf9 and ACC.xyz (ACC.w is the caller's: pass accIn).
    struct InverseRegs
    {
        __m128i t[8];
        Vu0Regs vu;
    };
    inline Mat4 inverseRigid(const Mat4 &m, InverseRegs *regs = nullptr, __m128 accIn = _mm_setzero_ps())
    {
        const __m128 t = _mm_loadu_ps(m.m[3]);
        const __m128 zero = keepW(t, vsub(t, t)); // vsub.xyz vf4, vf4, vf4: (0, 0, 0, t.w)
        Mat4 out;
        alignas(16) float z[4];
        _mm_store_ps(z, zero);
        for (int c = 0; c < 3; ++c) // the transposed rows; their w is zero's x/y/z (pextlw/pcpyld)
        {
            out.m[c][0] = m.m[0][c];
            out.m[c][1] = m.m[1][c];
            out.m[c][2] = m.m[2][c];
            out.m[c][3] = z[c];
        }
        const __m128 r0 = _mm_loadu_ps(out.m[0]), r1 = _mm_loadu_ps(out.m[1]), r2 = _mm_loadu_ps(out.m[2]);
        __m128 acc = keepW(accIn, vmul(r0, bc<0>(t))); // vmulax.xyz / vmadday.xyz: ACC.w untouched
        acc = keepW(accIn, vadd(acc, vmul(r1, bc<1>(t))));
        const __m128 rt = vadd(acc, vmul(r2, bc<2>(t)));
        const __m128 row3 = keepW(zero, vsub(zero, keepW(zero, rt)));
        _mm_storeu_ps(out.m[3], row3);
        if (regs)
        {
            auto w = [](float x, float y, float zz, float ww) { return _mm_castps_si128(_mm_setr_ps(x, y, zz, ww)); };
            regs->t[0] = _mm_castps_si128(r0), regs->t[1] = _mm_castps_si128(r1), regs->t[2] = _mm_castps_si128(r2);
            regs->t[3] = _mm_castps_si128(zero);
            regs->t[4] = w(m.m[0][0], m.m[1][0], m.m[0][1], m.m[1][1]); // pextlw t1, t0
            regs->t[5] = w(m.m[0][2], m.m[1][2], m.m[0][3], m.m[1][3]); // pextuw t1, t0
            regs->t[6] = w(m.m[2][0], z[0], m.m[2][1], z[1]);           // pextlw t3, t2
            regs->t[7] = w(m.m[2][2], z[2], m.m[2][3], z[3]);           // pextuw t3, t2
            regs->vu.vf[4] = row3, regs->vu.vf[5] = t, regs->vu.vf[6] = r0, regs->vu.vf[7] = r1, regs->vu.vf[8] = r2;
            regs->vu.vf[9] = zero, regs->vu.acc = acc;
        }
        return out;
    }
}
