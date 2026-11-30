// Phase 4, third group: the culling of models and parts (docs/GAME_CAMERA.md §1-§3, docs/REWRITE.md §8).
//   0x1420F0  the model test: the model's bounding box (8 corners) through each of its matrices (one, or one per bone
//             for skinned models) against the draw context's "screen" frustum and guard band; 1 = culled
//   0x134120  the part test: a part's box (min/max corners) through the part matrix (draw context +0x50); 1 = culled
// (0x142090, the part test's caller, is left to the original: it first waits for VIF1 through a kernel call
// (0x1216F0 -> 0x1024C8), which the differential check cannot run twice.)
// Each function: what it computes, then its footprint (stack, registers as the original leaves them; REWRITE.md §1).
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>

namespace pes6::rewrite
{
    game::Mat4 vu0MulMatrixInline(Guest &g, const game::Mat4 &a, const game::Mat4 &b);

    namespace
    {
        using game::Mat4;
        using game::Vec4;
        using namespace ps2;

        // gp-relative globals of the draw code (gp = 0x3F5... in this ELF: read through the register)
        constexpr int32_t kGpDrawContext = -23412;  // u32: the current draw context (*(gp-0x5B74), GAME_CAMERA.md §1)
        constexpr int32_t kGpModelMatrices = -23424; // u32: the model's matrices (64 bytes each)
        constexpr int32_t kGpSkinned = -23428;       // u32: != 0 when the model is skinned (one matrix per bone)
        constexpr int32_t kGpMatrixCount = -32572;   // s32: how many
        // the model test's verdict bytes (0x4FDF0C..0x4FDF0F): screen all-out, screen any-out, guard all-out, guard any-out
        constexpr uint32_t kModelClip = 0x004FDF0Cu;
        // draw context offsets: +0x00 the model's matrix, +0x50 the part matrix (DrawProjection::parts x model),
        // +0xF0/+0x100 the screen frustum (scale, offset), +0x110/+0x120 the guard band (DrawProjection::guard...)
        constexpr uint32_t kCtxPartMatrix = 0x50u, kCtxScreen = 0xF0u, kCtxGuard = 0x110u;

        __m128 loadVec(Guest &g, uint32_t a) { return load(g.read<Vec4>(a)); }

        // =============================================================================================================
        // 0x134120 (a0 = 4x4 matrix, a1 = box {min, max}): the 8 corners through the matrix, VU0 clip test against w;
        // 1 when every corner is outside one same plane.
        Result partBoxCull(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t mAddr = g.reg(4), boxAddr = g.reg(5);
            __m128 m[4];
            for (int i = 0; i < 4; ++i)
                m[i] = loadVec(g, mAddr + 16u * i);
            const __m128 lo = loadVec(g, boxAddr), hi = loadVec(g, boxAddr + 16u);
            const __m128 one = c->vu0_vf[0];
            uint64_t outside = 63; // planes every corner is outside of
            __m128 q = c->vu0_vf[1], acc = c->vu0_acc;
            for (int corner = 0; corner < 8; ++corner) // x from lo/hi by bit 2, y by bit 1, z by bit 0
            {
                alignas(16) float l[4], h[4], p[4];
                _mm_store_ps(l, lo), _mm_store_ps(h, hi);
                p[0] = (corner & 4) ? h[0] : l[0], p[1] = (corner & 2) ? h[1] : l[1], p[2] = (corner & 1) ? h[2] : l[2], p[3] = l[3];
                q = transformWzyx(m, _mm_load_ps(p), one, &acc);
                c->vu0_clip_flags = clipShift(c->vu0_clip_flags, q);
                outside &= uint64_t(int64_t(int32_t(c->vu0_clip_flags)));
            }
            // footprint: VU0 and the two registers it uses
            for (int i = 0; i < 4; ++i)
                c->vu0_vf[4 + i] = m[i];
            c->vu0_vf[8] = lo, c->vu0_vf[9] = hi, c->vu0_vf[1] = q, c->vu0_acc = acc;
            SET_GPR_S32(c, 3, 63);
            SET_GPR_U64(c, 3, outside);
            SET_GPR_U64(c, 2, outside != 0 ? 1 : 0);
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x1420F0 (a0 = model, a1 = its draw record): for each matrix of the model (stopping at the first that shows
        // something), the 8 box corners through it, then through the screen frustum and the guard band of the draw
        // context, each judged by vclipw. Verdicts in 0x4FDF0C..0F (per-plane bits), the screen bits also OR-ed into
        // record+0x24 (after shifting its previous bits up by 6). Returns 1 = culled (no matrix shows anything).
        Result modelCull(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t model = g.reg(4), record = g.reg(5), gp = g.reg(28);
            const uint32_t sp = g.sp() - 240u;
            if (!Guest::isPlainRam(sp, 240u))
                return Result::Declined;
            // its frame: s0-s8 (sq), ra
            const __m128i saved[9] = {g.reg128(16), g.reg128(17), g.reg128(18), g.reg128(19), g.reg128(20), g.reg128(21),
                                      g.reg128(22), g.reg128(23), g.reg128(30)};
            for (int i = 0; i < 9; ++i)
                g.write128(sp + 16u * i, saved[i]);
            const uint64_t raIn = g.reg64(31);
            g.write64(sp + 144, raIn);
            auto leave = [&](bool culled) {
                for (int i = 0; i < 8; ++i)
                    c->r[16 + i] = saved[i];
                c->r[30] = saved[8];
                SET_GPR_U64(c, 31, raIn);
                if (culled)
                    SET_GPR_S32(c, 2, 1);
                else
                    SET_GPR_U64(c, 2, 0);
                g.ret();
                return Result::Done;
            };

            g.write<uint8_t>(kModelClip + 0, 0), g.write<uint8_t>(kModelClip + 1, 63);
            g.write<uint8_t>(kModelClip + 2, 0), g.write<uint8_t>(kModelClip + 3, 63);
            SET_GPR_S32(c, 3, 63);
            // the record's screen bits of the previous judgements move up by 6 (24 bits kept)
            const uint32_t history = (g.read<uint32_t>(record + 36u) << 6) & 0xFFFFFFu;
            g.write(record + 36u, history);
            const int32_t boxOffset = g.read<int32_t>(model + 0x60u);
            if (boxOffset == 0)
                return leave(false);
            const uint32_t box = model + uint32_t(boxOffset);
            g.write(sp + 160, box);
            if (g.read<uint32_t>(box + 12u) == 0u) // (no box)
                return leave(false);

            const uint32_t drawCtx = g.read<uint32_t>(gp + uint32_t(kGpDrawContext));
            g.inlinedCall(0x00141C70u);
            uint32_t matrices = g.read<uint32_t>(gp + uint32_t(kGpModelMatrices));
            g.inlinedCall(0x00141C50u);
            const bool skinned = g.read<uint32_t>(gp + uint32_t(kGpSkinned)) != 0;
            int32_t count = 1;
            uint32_t frameMatrix = 0; // where the matrices of the test come from
            if (skinned)
            {
                g.inlinedCall(0x00141C60u);
                count = g.read<int32_t>(gp + uint32_t(kGpMatrixCount));
                frameMatrix = sp + 176u; // bone matrix x the model's, made in the frame
            }
            else
                frameMatrix = g.read<uint32_t>(drawCtx); // the model's matrix as it is
            SET_GPR_U64(c, 1, count > 0 ? 1 : 0);
            if (count <= 0)
                return leave(true);

            const __m128 one = c->vu0_vf[0];
            const __m128 screenScale = loadVec(g, drawCtx + kCtxScreen), screenOffset = loadVec(g, drawCtx + kCtxScreen + 16u);
            const __m128 guardScale = loadVec(g, drawCtx + kCtxGuard), guardOffset = loadVec(g, drawCtx + kCtxGuard + 16u);
            __m128 m[4];
            __m128 q{}, onScreen{}, onGuard{};
            uint8_t screenAll = 0, screenAny = 0, guardAll = 0, guardAny = 0;
            for (int32_t i = 0; i < count; ++i, matrices += 64u)
            {
                if (i)
                    g.backEdges(1);
                g.inlinedCall(0x00141C50u);
                if (skinned)
                {
                    const uint32_t modelMatrix = g.read<uint32_t>(g.read<uint32_t>(gp + uint32_t(kGpDrawContext)));
                    const Mat4 mm = vu0MulMatrixInline(g, g.read<Mat4>(matrices), g.read<Mat4>(modelMatrix));
                    g.write(frameMatrix, mm);
                    SET_GPR_S32(c, 4, int32_t(frameMatrix + 64u));
                    SET_GPR_S32(c, 6, int32_t(modelMatrix + 64u));
                    SET_GPR_S32(c, 7, 0);
                }
                for (int r = 0; r < 4; ++r)
                    m[r] = loadVec(g, frameMatrix + 16u * r);
                uint32_t all = 4095, any = 0;
                for (uint32_t k = 0; k < 8; ++k)
                {
                    if (k)
                        g.backEdges(1);
                    q = transformWzyx(m, loadVec(g, box + 16u * k), one);
                    // screen and guard: p' = offset * 1 + scale * p, per component (vmulaw + vmadd)
                    onGuard = vadd(vmul(guardOffset, bc<3>(one)), vmul(guardScale, q));
                    onScreen = vadd(vmul(screenOffset, bc<3>(one)), vmul(screenScale, q));
                    c->vu0_clip_flags = clipShift(c->vu0_clip_flags, onGuard);
                    c->vu0_clip_flags = clipShift(c->vu0_clip_flags, onScreen);
                    const uint64_t flags = uint64_t(int64_t(int32_t(c->vu0_clip_flags))); // screen in bits 0-5, guard 6-11
                    all &= uint32_t(flags), any |= uint32_t(flags);
                }
                screenAll = uint8_t(all & 63u), guardAll = uint8_t((all >> 6) & 63u);
                screenAny = uint8_t(any & 63u), guardAny = uint8_t((any >> 6) & 63u);
                g.write(kModelClip + 0, screenAll), g.write(kModelClip + 1, screenAny);
                g.write(kModelClip + 3, guardAny), g.write(kModelClip + 2, guardAll);
                const int32_t word = g.read<int32_t>(record + 36u);
                g.write(record + 36u, uint32_t(word) | screenAll);

                // footprint of this turn: the registers its last instructions leave
                SET_GPR_S32(c, 4, 8);
                SET_GPR_ZE32(c, 4, screenAll);
                SET_GPR_U64(c, 5, uint64_t(((all >> 6) & 63u)));
                SET_GPR_U64(c, 3, uint64_t(int64_t(word)) | screenAll);
                for (int r = 0; r < 4; ++r)
                    c->vu0_vf[4 + r] = m[r];
                c->vu0_vf[8] = screenScale, c->vu0_vf[9] = screenOffset, c->vu0_vf[10] = guardScale, c->vu0_vf[11] = guardOffset;
                c->vu0_vf[1] = q, c->vu0_vf[2] = onScreen, c->vu0_vf[3] = onGuard;
                c->vu0_acc = vmul(screenOffset, bc<3>(one));
                if (screenAll == 0)
                    return leave(false); // something of the model is on screen
            }
            return leave(true);
        }
    }

    // sceVu0MulMatrix as an inlined call (shared with game_camera.cpp's)
    Mat4 vu0MulMatrixInline(Guest &g, const Mat4 &a, const Mat4 &b)
    {
        g.inlinedCall(0x00103BB8u);
        g.backEdges(3);
        return ps2::mulMatrix(a, b);
    }

    namespace
    {
        uint32_t modelCullCycles(const uint8_t *rdram, const R5900Context *ctx)
        {
            // three getters, then per matrix: one getter, the bone multiply, 7 + 1 backward branches
            const uint32_t gp = uint32_t(_mm_cvtsi128_si32(ctx->r[28]));
            const bool skinned = game::guestRead<uint32_t>(rdram, gp + uint32_t(kGpSkinned)) != 0;
            const int32_t n = skinned ? game::guestRead<int32_t>(rdram, gp + uint32_t(kGpMatrixCount)) : 1;
            return 24u + uint32_t(std::max(n, 0)) * (8u + (skinned ? 104u : 0u) + 8u * 32u);
        }
    }

    void addCullRewrites()
    {
        add({"Pes6Part_BoxCullTest", "cull", 0x00134120u, &partBoxCull, false, 0, 0, 0, 1u << 2, {}});
        Rewrite model{"Pes6Model_CullTest", "cull", game::fn::kModelCull, &modelCull, true, 24 + 64 * (8 + 104 + 256), 2000, 256, 0,
                      {{kModelClip, 4u}}};
        model.cyclesFor = &modelCullCycles;
        model.argOutBytes[1] = 40; // (record+0x24, through a1)
        add(model);
    }
}
