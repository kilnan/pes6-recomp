// Stadium collision: the ball's motion segment against one packed collision quad (main ELF, 0x187800).
// The quad is four signed-16-bit XYZ vertices (+0x00..+0x16) and a Q12 normal (+0x18..+0x1C). The quad can only be
// hit from the side its normal points away from (facing test). Its two triangles (V0 V1 V2, then V3 V1 V2) are tested
// against the motion ray (origin 0x520060, direction 0x520070) by the triangle routine 0x12B220; the first impact
// inside the segment (ray parameter t <= 1) gives the impact point and the reflected direction of the motion vector
// stored at 0x520038..40. Names are the roles read from the code; the layout of the 0x520xxx block is the one the
// caller 0x187570 uses.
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

        // The frame: f20..f22 at sp+0..8, s0..s7 as 128-bit saves at sp+16..128, ra at sp+144. Restored on return only;
        // a scheduler stop leaves it live.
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

            Result leaveTo(uint32_t jrPc) const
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

        // A call through the function table: the delay slot has already run, the callee returns to site + 8.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        constexpr uint32_t stadiumBlock = 0x520000;     // the collision scratch block
        constexpr uint32_t facingVec = 0x52002C;        // x, y, z: the facing test (dot with the normal)
        constexpr uint32_t motionVec = 0x520038;        // x, y, z: the motion vector that gets reflected
        constexpr uint32_t impactPoint = 0x520044;      // x, y, z: where the segment meets the quad
        constexpr uint32_t reflected = 0x520050;        // x, y, z: reflected unit-speed direction
        constexpr uint32_t rayOrigin = 0x520060;
        constexpr uint32_t rayDir = 0x520070;
        constexpr uint32_t triangleRoutine = 0x12B220;  // ray/triangle intersection (Möller-Trumbore)
        constexpr uint32_t kOneBits = 0x3F800000u, kMinusOneBits = 0xBF800000u, kTwoBits = 0x40000000u;
        constexpr float kInv4096 = 0.000244140625f;     // the VU0 vitof12 scale: the Q12 normal to floats

        // Frame offsets (relative to the new sp): the normal as integer words, the three vertices, the normal as floats,
        // and the outputs of the triangle routine: t (+0xF4), v (+0xF8), u (+0xFC).
        constexpr uint32_t normalWords = 0xA0, vertex2 = 0xB0, vertex1 = 0xC0, vertex0 = 0xD0, normalVec = 0xE0;
        constexpr uint32_t outT = 0xF4, outV = 0xF8, outU = 0xFC;

        // Stores one quad vertex (three signed shorts at quad+off) as three floats; the w lane is 1.0 when asked for.
        void storeVertex(Guest &g, uint32_t dst, uint32_t quad, uint32_t off, bool withW)
        {
            for (int k = 0; k < 3; ++k)
                g.write<float>(dst + 4 * k, ps2::fromInt(g.read<int16_t>(quad + off + 2 * k)));
            if (withW)
                g.write<uint32_t>(dst + 12, kOneBits);
        }

        // 187800. Motion segment against the quad, returns 1 and writes the impact and the reflection on a hit.
        Result intersectCollisionQuad(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 256, 144, 8, 3};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            const uint32_t quad = r.u32(a0);

            // The Q12 normal: integer words at sp+0xA0 (x, y, z, and 1 as the w word), VU0 vf4 holds them and vf5
            // the scaled copy, which is stored at sp+0xE0 and read back as the float normal (x, y, z) in f20..f22.
            const int32_t nx = g.read<int16_t>(quad + 0x18);
            const int32_t ny = g.read<int16_t>(quad + 0x1A);
            const int32_t nz = g.read<int16_t>(quad + 0x1C);
            g.write<int32_t>(sp + normalWords, nx);
            g.write<int32_t>(sp + normalWords + 4, ny);
            g.write<int32_t>(sp + normalWords + 8, nz);
            g.write<uint32_t>(sp + normalWords + 12, 1);
            const __m128i words = _mm_setr_epi32(nx, ny, nz, 1);
            c->vu0_vf[4] = _mm_castsi128_ps(words);
            c->vu0_vf[5] = _mm_mul_ps(_mm_cvtepi32_ps(words), _mm_set1_ps(kInv4096));
            g.write128(sp + normalVec, _mm_castps_si128(c->vu0_vf[5]));
            f[21] = g.read<float>(sp + normalVec + 4);
            f[20] = g.read<float>(sp + normalVec);
            f[22] = g.read<float>(sp + normalVec + 8);
            r.s32(v1, sp + normalVec);
            r.s32(a2, uint32_t(nx));
            r.s32(a1, uint32_t(ny));
            r.s32(a0, uint32_t(nz));

            // Facing test: the normal dotted with the facing vector. Only dot <= 0 can be hit.
            f[3] = g.read<float>(facingVec + 8);
            f[1] = 0.0f;
            f[2] = g.read<float>(facingVec);
            f[0] = g.read<float>(facingVec + 4);
            c->f_acc = FPU_MUL_S(f[0], f[21]);
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[2], f[20]));
            f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[3], f[22]));
            if (!r.compare(FPU_C_OLE_S(f[0], f[1])))
            {
                r.u64(v0, 0);
                return frame.leaveTo(0x187BA4);
            }

            // The vertices as floats with w = 1: V0 at +0xD0, V1 at +0xC0, V2 at +0xB0.
            storeVertex(g, sp + vertex0, quad, 0x00, true);
            storeVertex(g, sp + vertex1, quad, 0x06, true);
            storeVertex(g, sp + vertex2, quad, 0x0C, true);
            r.s32(v1, kOneBits);

            // First triangle (V0, V1, V2). The routine returns 1 on a hit and writes u, v and t.
            r.s32(a0, rayOrigin);
            r.s32(a1, rayDir);
            r.s32(a2, sp + vertex0);
            r.s32(a3, sp + vertex1);
            r.s32(t0, sp + vertex2);
            r.s32(t1, sp + outU);
            r.s32(t2, sp + outV);
            r.s32(t3, sp + outT);
            const int16_t v2z = g.read<int16_t>(quad + 0x10);
            r.s32(v0, uint32_t(int32_t(v2z)));
            f[0] = ps2::fromInt(v2z);
            PES6_CALL(triangleRoutine, 0x1879A4);

            bool inSegment = false;
            if (r(v0) != 0)
            {
                // Hit: the ray parameter must not pass the segment end (t <= 1).
                f[1] = g.read<float>(sp + outT);
                r.s32(v0, kOneBits);
                f[0] = std::bit_cast<float>(kOneBits);
                inSegment = r.compare(FPU_C_OLE_S(f[1], f[0]));
            }

            // Second triangle (V3, V1, V2): V3 takes V0's slot at +0xD0..0xD8, the w lane stays 1.0.
            if (!inSegment)
            {
                storeVertex(g, sp + vertex0, quad, 0x12, false);
                r.s32(a0, rayOrigin);
                r.s32(a1, rayDir);
                r.s32(a2, sp + vertex0);
                r.s32(a3, sp + vertex1);
                r.s32(t0, sp + vertex2);
                r.s32(t1, sp + outU);
                r.s32(t2, sp + outV);
                r.s32(t3, sp + outT);
                const int16_t v3z = g.read<int16_t>(quad + 0x16);
                r.s32(v0, uint32_t(int32_t(v3z)));
                f[0] = ps2::fromInt(v3z);
                PES6_CALL(triangleRoutine, 0x187A3C);

                if (r(v0) != 0)
                {
                    f[1] = g.read<float>(sp + outT);
                    r.s32(v0, kOneBits);
                    f[0] = std::bit_cast<float>(kOneBits);
                    inSegment = r.compare(FPU_C_OLE_S(f[1], f[0]));
                }
            }
            if (!inSegment)
            {
                r.u64(v0, 0);
                return frame.leaveTo(0x187BA4);
            }

            // Impact point: P0 + u (P1 - P0) + v (P2 - P0), P0 being the hit triangle's first vertex (the slot at +0xD0).
            // Each component accumulates in the FPU ACC as the original does (adda, madda, madd).
            f[11] = g.read<float>(sp + vertex0);       // P0.x
            f[5] = g.read<float>(sp + vertex0 + 4);    // P0.y
            f[2] = g.read<float>(sp + vertex0 + 8);    // P0.z
            f[6] = g.read<float>(sp + vertex1);        // P1.x
            f[8] = g.read<float>(sp + vertex2);        // P2.x
            f[3] = g.read<float>(sp + vertex1 + 4);    // P1.y
            f[4] = g.read<float>(sp + vertex2 + 4);    // P2.y
            f[1] = g.read<float>(sp + vertex2 + 8);    // P2.z
            f[0] = g.read<float>(sp + vertex1 + 8);    // P1.z
            f[9] = g.read<float>(sp + outU);           // u
            f[10] = g.read<float>(sp + outV);          // v
            f[7] = 0.0f;

            f[6] = FPU_SUB_S(f[6], f[11]);             // P1.x - P0.x
            f[8] = FPU_SUB_S(f[8], f[11]);             // P2.x - P0.x
            c->f_acc = FPU_ADD_S(f[7], f[11]);
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[9], f[6]));
            f[6] = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[10], f[8]));
            const float impactX = f[6];

            f[3] = FPU_SUB_S(f[3], f[5]);              // P1.y - P0.y
            c->f_acc = FPU_ADD_S(f[7], f[5]);
            f[4] = FPU_SUB_S(f[4], f[5]);              // P2.y - P0.y
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[9], f[3]));
            f[3] = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[10], f[4]));
            const float impactY = f[3];
            g.write<float>(impactPoint + 4, impactY);

            f[1] = FPU_SUB_S(f[1], f[2]);              // P2.z - P0.z
            f[0] = FPU_SUB_S(f[0], f[2]);              // P1.z - P0.z
            c->f_acc = FPU_ADD_S(f[7], f[2]);
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[9], f[0]));
            f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[10], f[1]));
            const float impactZ = f[0];
            g.write<float>(impactPoint + 8, impactZ);

            // Reflection of the motion vector w = -(motion): out = 2 (w . N) N - w, the direction after the bounce.
            // f5 holds -1.0 (it turns the motion into w).
            f[5] = std::bit_cast<float>(kMinusOneBits);
            f[3] = g.read<float>(motionVec);           // motion x
            f[2] = g.read<float>(motionVec + 4);       // motion y
            f[4] = FPU_MUL_S(f[5], f[3]);              // wx
            f[3] = FPU_MUL_S(f[5], f[2]);              // wy
            f[1] = g.read<float>(motionVec + 8);       // motion z
            c->f_acc = FPU_MUL_S(f[3], f[21]);         // wy N.y
            f[0] = std::bit_cast<float>(kTwoBits);     // 2.0
            c->f_acc = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[4], f[20]));  // + wx N.x
            g.write<float>(impactPoint, impactX);
            f[2] = FPU_MUL_S(f[5], f[1]);              // wz
            f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(f[2], f[22]));      // w . N
            f[1] = FPU_MUL_S(f[1], f[0]);              // 2 (w . N)
            f[0] = FPU_MUL_S(f[20], f[1]);
            f[0] = FPU_SUB_S(f[0], f[4]);              // 2(w.N) Nx - wx
            g.write<float>(reflected, f[0]);
            f[0] = FPU_MUL_S(f[21], f[1]);
            f[0] = FPU_SUB_S(f[0], f[3]);              // 2(w.N) Ny - wy
            g.write<float>(reflected + 4, f[0]);
            f[0] = FPU_MUL_S(f[22], f[1]);
            f[0] = FPU_SUB_S(f[0], f[2]);              // 2(w.N) Nz - wz
            g.write<float>(reflected + 8, f[0]);

            // Scratch registers as the original leaves them on a hit: the block base in the argument and the
            // temporaries, the constants 2.0 and -1.0 in t4 and t5, and v0 = 1.
            r.s32(v1, stadiumBlock);
            r.s32(a0, stadiumBlock);
            r.s32(a1, stadiumBlock);
            r.s32(a2, stadiumBlock);
            r.s32(a3, stadiumBlock);
            r.s32(t0, stadiumBlock);
            r.s32(t1, stadiumBlock);
            r.s32(t2, stadiumBlock);
            r.s32(t3, stadiumBlock);
            r.s32(t4, kTwoBits);
            r.s32(t5, kMinusOneBits);
            r.s32(v0, 1);
            return frame.leaveTo(0x187BA4);
        }
    }

    // Group h6: the functions of the sixth batch (docs/REWRITE.md). Main ELF functions, so no image.
    void addH6Rewrites()
    {
        auto stadium = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h6", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 4000, .maxCheckpoints = 256,
                      .stackBytes = 1024, .returns = returns, .writes = {{0x520044, 0x18}}};
            r.image = nullptr;
            add(r);
        };
        // excluded 14/12: the whole match diverges with it at vb8.400 (REWRITE.md §47)
        (void)stadium; (void)&intersectCollisionQuad;
    }
}
