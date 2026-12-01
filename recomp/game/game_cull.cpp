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
#include <cmath>
#include <cstddef>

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


    namespace
    {
        constexpr uint32_t kSceVu0MulMatrix = 0x00103BB8u;
        constexpr uint32_t kGetSkinned = 0x00141C50u; // jr ra; lw v0, gp-23428 (the skinned flag)
        constexpr uint32_t kGfxRing = 0x0043C880u, kGfxRingSize = 0xC0000u; // the packet ring the draw contexts live in
        constexpr uint32_t kEffectCorners = 0x003970B0u; // 8 corners (x, y, z) of the unit cube, 12 bytes each
        // the camera rebuild a getter may run when the module is dirty: 0x12A110's bound, kBuildCycles of game_camera.cpp
        // (14 calls, 15 + 2 + 14 backward branches), plus the getter's call of it and its branch back
        constexpr uint32_t kCameraRebuildCycles = 8 + (14 * 8 + 15 * 32 + 2 * 32 + 14 * 32) + 32;
        bool cameraDirty(const uint8_t *rdram)
        {
            return game::guestRead<int8_t>(rdram, game::kCameraModule + offsetof(game::CameraModule, dirty)) != 0;
        }

        // sceVu0MulMatrix(out = a0, a = a1, b = a2) as the game calls it: out = b x a, 8 cycles + 3 backward branches;
        // its footprint: a0 and a2 past the matrices, a3 = 0, vf4-vf9 and ACC
        Mat4 sdkMulMatrix(Guest &g, uint32_t out, uint32_t a, uint32_t b)
        {
            R5900Context *c = g.ctx();
            Vu0Regs vu;
            const Mat4 m = mulMatrix(g.read<Mat4>(a), g.read<Mat4>(b), &vu);
            g.inlinedCall(kSceVu0MulMatrix);
            g.backEdges(3);
            if ((out & 0xF0000000u) == 0x70000000u) // (the scratchpad: the check restores it whole)
                std::memcpy(const_cast<uint8_t *>(g.scratchpad()) + (out & 0x3FFFu), &m, sizeof(m));
            else
                g.write(out, m);
            SET_GPR_S32(c, 4, int32_t(out + 64u));
            SET_GPR_S32(c, 6, int32_t(b + 64u));
            SET_GPR_S32(c, 7, 0);
            for (int i = 4; i <= 9; ++i)
                c->vu0_vf[i] = vu.vf[i];
            c->vu0_acc = vu.acc;
            return m;
        }
        bool matricesFit(uint32_t addr, uint32_t n)
        {
            if ((addr & 0xF0000000u) == 0x70000000u)
                return (addr & 0x0FFFFFFFu) + 64u * n <= 0x4000u;
            return Guest::isPlainRam(addr, 64u * n);
        }

        // =============================================================================================================
        // 0x1423D0 (a0 = model, a1 = its draw record, a2 = the model's local matrix): the matrices of a model's draw, the
        // part of Pes6Model_Draw (0x142ED0) / 0x1428B0 that computes (their tail sends packets: left to the original).
        //   LV = local x view (view: getter 0x129C60), its column z copied into w; R = record matrix x LV (record+0x1C)
        //   draw context +0x50 = R x context +0x90 (the parts' projection, copied there from DrawProjection::parts)
        //   then for each of the model's n matrices (model+0x0C) into the context's matrix array (*context: the ring, or
        //   the scratchpad 0x70002000): skinned (gp-23428 != 0) bone[i] x local, else bone[i] x LV
        Result modelMatrices(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t model = g.reg(4), record = g.reg(5), local = g.reg(6), gp = g.reg(28);
            const uint32_t sp = g.sp() - 208u;
            if (!Guest::isPlainRam(sp, 208u) || !Guest::isPlainRam(model, 16u) || !Guest::isPlainRam(record, 32u))
                return Result::Declined;
            const uint32_t count = g.read<uint32_t>(model + 12u);
            const uint32_t bones = g.read<uint32_t>(record + 28u);
            const uint32_t drawCtx = g.read<uint32_t>(gp + uint32_t(kGpDrawContext));
            if (count > 1024u || !Guest::isPlainRam(drawCtx, 0xD0u) || !Guest::isPlainRam(bones, 64u * std::max(count, 1u)) ||
                !matricesFit(g.read<uint32_t>(drawCtx), count) || !matricesFit(local, 1u))
                return Result::Declined;
            // its frame: ra, s0-s3
            const __m128i saved[4] = {g.reg128(16), g.reg128(17), g.reg128(18), g.reg128(19)};
            const uint64_t raIn = g.reg64(31);
            g.write64(sp + 64, raIn);
            g.write128(sp + 48, saved[3]);
            g.write128(sp + 32, saved[2]);
            g.write128(sp + 16, saved[1]);
            g.write128(sp + 0, saved[0]);
            SET_GPR_S32(c, 29, int32_t(sp));
            SET_GPR_S32(c, 17, int32_t(count));
            SET_GPR_S32(c, 16, int32_t(bones));
            SET_GPR_U64(c, 18, g.reg64(6));
            if (!g.call(game::fn::kGetView, 0x001423F0u)) // (atomic: cannot stop)
                return Result::Resumed;
            SET_GPR_U64(c, 5, g.reg64(2));
            const Mat4 lv = sdkMulMatrix(g, sp + 144u, g.reg(2), local); // local x view
            SET_GPR_S32(c, 5, int32_t(sp + 144u));
            sdkMulMatrix(g, sp + 80u, sp + 144u, bones); // record matrix x LV
            const uint32_t drawCtxNow = g.read<uint32_t>(gp + uint32_t(kGpDrawContext));
            SET_GPR_S32(c, 2, int32_t(drawCtxNow));
            SET_GPR_S32(c, 5, int32_t(drawCtxNow + 144u));
            sdkMulMatrix(g, drawCtxNow + kCtxPartMatrix, drawCtxNow + 144u, sp + 80u); // the parts' matrix
            // LV's column z into w (row by row)
            for (int r = 0; r < 4; ++r)
                g.write<float>(sp + 156u + 16u * r, lv.m[r][2]);
            c->f[3] = lv.m[0][2], c->f[2] = lv.m[1][2], c->f[1] = lv.m[2][2], c->f[0] = lv.m[3][2];
            g.inlinedCall(kGetSkinned);
            const int32_t skinned = g.read<int32_t>(gp + uint32_t(kGpSkinned));
            SET_GPR_S32(c, 2, skinned);
            SET_GPR_S32(c, 3, int32_t(drawCtxNow));
            uint32_t out = g.read<uint32_t>(drawCtxNow), bone = bones;
            SET_GPR_S32(c, skinned ? 19 : 18, int32_t(out));
            for (uint32_t i = 0; i < count; ++i)
            {
                if (i)
                    g.backEdges(1);
                SET_GPR_U64(c, 4, uint64_t(int64_t(int32_t(out))));
                SET_GPR_U64(c, 6, uint64_t(int64_t(int32_t(bone))));
                if (skinned)
                    SET_GPR_U64(c, 5, g.reg64(18)); // a1 = s2, the local matrix
                else
                    SET_GPR_S32(c, 5, int32_t(sp + 144u));
                sdkMulMatrix(g, out, skinned ? local : sp + 144u, bone);
                out += 64u, bone += 64u;
                SET_GPR_S32(c, skinned ? 19 : 18, int32_t(out));
                SET_GPR_S32(c, 16, int32_t(bone));
                SET_GPR_S32(c, 17, int32_t(count - i - 1u));
            }
            // epilogue
            SET_GPR_U64(c, 31, raIn);
            for (int i = 0; i < 4; ++i)
                c->r[16 + i] = saved[i];
            SET_GPR_S32(c, 29, int32_t(sp + 208u));
            g.ret();
            return Result::Done;
        }
        uint32_t modelMatricesCycles(const uint8_t *rdram, const R5900Context *ctx)
        {
            const uint32_t n = game::guestRead<uint32_t>(rdram, uint32_t(_mm_cvtsi128_si32(ctx->r[4])) + 12u);
            const uint32_t loop = n > 1024u ? 0u : n * 104u + (n ? (n - 1u) * 32u : 0u);
            return 8u + (cameraDirty(rdram) ? kCameraRebuildCycles : 0u) + 3u * 104u + 8u + loop;
        }

        // =============================================================================================================
        // 0x1839A0 (a0 = with radius, a1 = the emitter's point, a2 = the scale mode): an effect emitter's box against
        // the clip volume. The box: 8 corners (the unit cube 0x3970B0 when a0 != 0, else the 8 points after the emitter's
        // point) through S = scale and translation (mode 0: x0.2, 1: x20, 2: x1, with x and, without a radius, y
        // mirrored as below), then view (0x129C60) and clip (0x129B60). A corner is outside a plane when |x| > |w|
        // (CLIP-like bits 1/2 for x, 4/8 y, 16/32 z); 1 = every corner outside one same plane (culled).
        Result effectSphereCull(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t withRadius = g.reg(4), point = g.reg(5), mode = g.reg(6);
            const uint32_t sp = g.sp() - 144u;
            if (!Guest::isPlainRam(sp, 144u) || !Guest::isPlainRam(point, 16u))
                return Result::Declined;
            const uint32_t corners = withRadius ? kEffectCorners : point + 12u;
            if (!Guest::isPlainRam(corners, 96u))
                return Result::Declined;
            g.write64(sp + 16, g.reg64(31));
            const __m128i s0In = g.reg128(16);
            g.write128(sp + 0, s0In);
            SET_GPR_S32(c, 16, int32_t(corners));
            constexpr uint32_t kOne = 0x3F800000u, kFifth = 0x3E4CCCCDu, kMinusFifth = 0xBE4CCCCDu;
            constexpr uint32_t kTwenty = 0x41A00000u, kMinusTwenty = 0xC1A00000u;
            auto bits = [](uint32_t u) {
                float f;
                std::memcpy(&f, &u, 4);
                return f;
            };
            const float px = g.read<float>(point), py = g.read<float>(point + 4u), pz = g.read<float>(point + 8u);
            // the scale (sp+112..120) and the translation (sp+128..136), with the registers of each branch
            if (mode <= 2u)
                SET_GPR_S32(c, 2, mode == 2u ? 2 : 1);
            if (!withRadius)
            {
                if (mode == 2u)
                {
                    g.write(sp + 112, kOne), g.write(sp + 116, kOne), g.write(sp + 120, kOne);
                    g.write(sp + 128, px), g.write(sp + 132, py), g.write(sp + 136, pz);
                }
                else if (mode <= 1u)
                {
                    const bool big = mode == 1u;
                    const float k = bits(big ? kTwenty : kFifth);
                    c->f[3] = k;
                    if (big)
                        SET_GPR_S32(c, 3, int32_t(kTwenty));
                    else
                        SET_GPR_U64(c, 3, uint64_t(int64_t(int32_t(0x3E4C0000))) | 0xCCCDu);
                    g.write(sp + 112, big ? kMinusTwenty : kMinusFifth);
                    g.write(sp + 116, big ? kMinusTwenty : kFifth);
                    g.write(sp + 120, big ? kTwenty : kFifth);
                    g.write(sp + 128, mul(k, neg(px)));
                    g.write(sp + 132, mul(k, big ? neg(py) : py));
                    g.write(sp + 136, mul(k, pz));
                }
            }
            else
            {
                SET_GPR_S32(c, 16, int32_t(kEffectCorners));
                if (mode <= 2u)
                {
                    const float pr = g.read<float>(point + 12u);
                    if (mode == 2u)
                    {
                        g.write(sp + 128, px), g.write(sp + 132, py), g.write(sp + 136, pz), g.write(sp + 112, pr);
                    }
                    else
                    {
                        const bool big = mode == 1u;
                        const float k = bits(big ? kTwenty : kFifth);
                        c->f[4] = k;
                        if (big)
                            SET_GPR_S32(c, 2, int32_t(kTwenty));
                        else
                            SET_GPR_U64(c, 2, uint64_t(int64_t(int32_t(0x3E4C0000))) | 0xCCCDu);
                        g.write(sp + 128, mul(k, neg(px)));
                        g.write(sp + 132, mul(k, big ? neg(py) : py));
                        g.write(sp + 136, mul(k, pz));
                        g.write(sp + 112, mul(k, pr));
                    }
                }
                const uint32_t r = g.read<uint32_t>(sp + 112); // (the same radius on the three axes)
                g.write(sp + 116, r), g.write(sp + 120, r);
            }
            // S in the frame at +48: diag(sx, sy, sz, 1) with the translation in row 3
            const float sx = g.read<float>(sp + 112), sy = g.read<float>(sp + 116), sz = g.read<float>(sp + 120);
            const float tx = g.read<float>(sp + 128), ty = g.read<float>(sp + 132), tz = g.read<float>(sp + 136);
            SET_GPR_S32(c, 2, int32_t(kOne));
            g.write(sp + 108, kOne);
            for (uint32_t o : {52u, 56u, 60u, 64u, 72u, 76u, 80u, 84u, 92u})
                g.write<uint32_t>(sp + o, 0);
            g.write(sp + 48, sx), g.write(sp + 68, sy), g.write(sp + 88, sz);
            g.write(sp + 96, tx), g.write(sp + 100, ty), g.write(sp + 104, tz);
            c->f[5] = sx, c->f[4] = sy, c->f[3] = sz, c->f[2] = tx, c->f[1] = ty, c->f[0] = tz;
            SET_GPR_S32(c, 29, int32_t(sp));
            if (!g.call(game::fn::kGetView, 0x00183BC0u)) // (atomic: cannot stop)
                return Result::Resumed;
            SET_GPR_S32(c, 4, int32_t(sp + 48u));
            SET_GPR_U64(c, 5, g.reg64(2));
            SET_GPR_U64(c, 6, g.reg64(4));
            sdkMulMatrix(g, sp + 48u, g.reg(2), sp + 48u); // S x view
            if (!g.call(game::fn::kGetClip, 0x00183BD8u))
                return Result::Resumed;
            SET_GPR_S32(c, 4, int32_t(sp + 48u));
            SET_GPR_U64(c, 5, g.reg64(2));
            SET_GPR_U64(c, 6, g.reg64(4));
            const Mat4 m = sdkMulMatrix(g, sp + 48u, g.reg(2), sp + 48u); // x clip

            SET_GPR_S32(c, 9, 63);
            SET_GPR_U64(c, 8, 0);
            SET_GPR_S32(c, 7, int32_t(sp + 36u));
            SET_GPR_S32(c, 6, int32_t(sp + 40u));
            SET_GPR_S32(c, 5, int32_t(sp + 44u));
            SET_GPR_S32(c, 4, int32_t(sp + 32u));
            SET_GPR_S32(c, 3, int32_t(sp + 48u));
            __m128 rows[4];
            for (int i = 0; i < 4; ++i)
            {
                rows[i] = _mm_loadu_ps(m.m[i]);
                c->vu0_vf[4 + i] = rows[i];
            }
            const __m128 vf0 = c->vu0_vf[0];
            uint32_t outside = 63; // t1: the planes every corner so far is outside of
            for (uint32_t i = 0;; ++i)
            {
                if (i)
                    g.backEdges(1);
                const uint32_t at = corners + 12u * i;
                SET_GPR_S32(c, 2, int32_t(at));
                const float cx = g.read<float>(at), cy = g.read<float>(at + 4u), cz = g.read<float>(at + 8u);
                g.write(sp + 32, cx), g.write(sp + 36, cy), g.write(sp + 40, cz);
                const __m128 p = load(g.read<Vec4>(sp + 32));
                // vmulax / vmadday / vmaddaz, vmaddw with vf0.w
                __m128 acc = vmul(rows[0], bc<0>(p));
                acc = vadd(acc, vmul(rows[1], bc<1>(p)));
                acc = vadd(acc, vmul(rows[2], bc<2>(p)));
                const __m128 q = vadd(acc, vmul(rows[3], bc<3>(vf0)));
                c->vu0_acc = acc, c->vu0_vf[8] = q;
                g.write(sp + 32, store(q));
                const Vec4 qv = store(q);
                const float aw = std::fabs(qv.w), minusAw = neg(aw);
                g.write(sp + 44, aw);
                uint32_t flags = 0;
                bool anyLe = false, cond = false;
                auto axis = [&](float v, uint32_t lowBit) { // c.le.s v, |w|; then c.lt.s v, -|w|
                    if (v <= aw)
                    {
                        anyLe = true;
                        cond = v < minusAw;
                        if (cond)
                            flags |= lowBit << 1;
                    }
                    else
                    {
                        cond = false;
                        flags |= lowBit;
                    }
                };
                axis(qv.x, 1u), axis(qv.y, 4u), axis(qv.z, 16u);
                c->f[2] = aw, c->f[1] = qv.z, c->f[0] = anyLe ? minusAw : qv.w;
                c->fcr31 = cond ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
                outside &= flags;
                SET_GPR_S32(c, 9, int32_t(outside));
                if (outside == 0)
                {
                    SET_GPR_U64(c, 2, 0);
                    break;
                }
                SET_GPR_S32(c, 8, int32_t(i + 1u));
                if (i + 1u >= 8u)
                {
                    SET_GPR_S32(c, 2, 1);
                    break;
                }
            }
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp + 16));
            c->r[16] = s0In;
            SET_GPR_S32(c, 29, int32_t(sp + 144u));
            g.ret();
            return Result::Done;
        }
        uint32_t effectCullCycles(const uint8_t *rdram, const R5900Context *)
        {
            return 2u * 8u + 2u * 104u + 7u * 32u + (cameraDirty(rdram) ? kCameraRebuildCycles : 0u);
        }
    }

    namespace
    {
        // =============================================================================================================
        // 0x142ED0 Pes6Model_Draw / 0x1428B0 (its twin for the second pass, docs/REWRITE.md §21): the head, up to the first
        // call that sends packets. a0 = model, a1 = draw record, a2 = local matrix, t1 (0x142ED0) or a1 (0x1428B0) =
        // the record passed down.
        //   0x1426C0: the draw context from the packet ring (gp-23412; the ring allocator only reads VIF1_MARK)
        //   context +0x90..+0x140 = DrawProjection (0x4FDFD0..0x4FE078: 10 quadwords and a doubleword)
        //   0x1423D0 the matrices, 0x1420F0 the cull test; culled -> 0x142630 (the context closed), else (0x1428B0:
        //   gp-23408 = 1) 0x142320 and the draw: the rest to the original from the return label of that call.
        // The differential check stops both legs at 0x142630 / 0x142320 (Rewrite::stopAt): the tail kicks DMA.
        constexpr uint32_t kGpBase = 0x003EF370u; // gp in this ELF (0x100198: 0x3F0000 - 3216)
        constexpr uint32_t kDrawProjection = 0x004FDFD0u;
        template <bool kTwin>
        Result modelDrawHead(Guest &g)
        {
            constexpr uint32_t base = kTwin ? 0x001428B0u : 0x00142ED0u;
            constexpr auto at = [](uint32_t off) { return base + off; }; // (the two share the layout up to the branch)
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 80u;
            if (!Guest::isPlainRam(sp, 80u))
                return Result::Declined;
            SET_GPR_S32(c, 29, int32_t(sp));
            g.write64(sp + 64, g.reg64(31));
            g.write128(sp + 48, g.reg128(19));
            g.write128(sp + 32, g.reg128(18));
            SET_GPR_U64(c, 19, g.reg64(6)); // s3 = a2
            g.write128(sp + 16, g.reg128(17));
            SET_GPR_U64(c, 18, g.reg64(4)); // s2 = a0
            g.write128(sp + 0, g.reg128(16));
            SET_GPR_U64(c, 17, g.reg64(5)); // s1 = a1
            c->branch_pc = at(0x24);
            c->in_delay_slot = false;
            SET_GPR_U64(c, 16, g.reg64(kTwin ? 5 : 9)); // (the call's delay slot)
            if (!g.call(0x001426C0u, at(0x24)))
                return Result::Resumed;
            // DrawProjection into the context, in the original's order of loads and stores
            SET_GPR_S32(c, 4, 0x00500000);
            SET_GPR_S32(c, 3, 0x00500000);
            SET_GPR_VEC(c, 24, g.read<__m128i>(kDrawProjection + 0x00));
            SET_GPR_S32(c, 14, 0x00500000);
            SET_GPR_VEC(c, 15, g.read<__m128i>(kDrawProjection + 0x10));
            SET_GPR_S32(c, 13, 0x00500000);
            const uint32_t ctxp = g.read<uint32_t>(g.reg(28) - 23412u);
            SET_GPR_S32(c, 2, int32_t(ctxp));
            for (int r : {12, 11, 10, 9, 8, 7})
                SET_GPR_S32(c, r, 0x00500000);
            SET_GPR_U64(c, 6, g.reg64(19));
            SET_GPR_U64(c, 4, g.reg64(18));
            SET_GPR_U64(c, 5, g.reg64(16));
            SET_GPR_S32(c, 3, 0x00500000);
            if (!Guest::isPlainRam(ctxp, 0x140u)) // (never: the ring; the stores would be I/O otherwise)
                return g.continueInOriginal(at(0x2C));
            g.write128(ctxp + 208, g.reg128(24));
            g.write128(ctxp + 224, g.reg128(15));
            SET_GPR_VEC(c, 14, g.read<__m128i>(kDrawProjection + 0x60));
            SET_GPR_VEC(c, 13, g.read<__m128i>(kDrawProjection + 0x70));
            SET_GPR_VEC(c, 12, g.read<__m128i>(kDrawProjection + 0x80));
            SET_GPR_VEC(c, 11, g.read<__m128i>(kDrawProjection + 0x90));
            g.write128(ctxp + 144, g.reg128(14));
            g.write128(ctxp + 160, g.reg128(13));
            g.write128(ctxp + 176, g.reg128(12));
            g.write128(ctxp + 192, g.reg128(11));
            SET_GPR_VEC(c, 10, g.read<__m128i>(kDrawProjection + 0x20));
            SET_GPR_VEC(c, 9, g.read<__m128i>(kDrawProjection + 0x30));
            g.write128(ctxp + 240, g.reg128(10));
            g.write128(ctxp + 256, g.reg128(9));
            SET_GPR_VEC(c, 8, g.read<__m128i>(kDrawProjection + 0x40));
            SET_GPR_VEC(c, 7, g.read<__m128i>(kDrawProjection + 0x50));
            g.write128(ctxp + 272, g.reg128(8));
            g.write128(ctxp + 288, g.reg128(7));
            SET_GPR_U64(c, 3, g.read<uint64_t>(kDrawProjection + 0xA0));
            c->branch_pc = at(0xBC);
            c->in_delay_slot = false;
            g.write64(ctxp + 312, g.reg64(3)); // (the call's delay slot)
            if (!g.call(0x001423D0u, at(0xBC)))
                return Result::Resumed;
            SET_GPR_U64(c, 4, g.reg64(18));
            c->branch_pc = at(0xC8);
            c->in_delay_slot = false;
            SET_GPR_U64(c, 5, g.reg64(16));
            if (!g.call(0x001420F0u, at(0xC8)))
                return Result::Resumed;
            if (g.reg64(2) != 0u) // culled: the context closed
            {
                constexpr uint32_t site = kTwin ? 0x001429F4u : 0x00143010u;
                if (!g.call(0x00142630u, site))
                    return Result::Resumed;
                return g.continueInOriginal(site + 8u);
            }
            constexpr uint32_t site = at(kTwin ? 0xE4 : 0xDC); // jal 0x142320
            if (kTwin)
            {
                SET_GPR_S32(c, 2, 1);
                SET_GPR_U64(c, 5, g.reg64(16));
                g.write<uint32_t>(g.reg(28) - 23408u, 1u);
            }
            else
                SET_GPR_U64(c, 5, g.reg64(16));
            c->branch_pc = site;
            c->in_delay_slot = false;
            SET_GPR_U64(c, 4, g.reg64(18)); // (the call's delay slot)
            if (!g.call(0x00142320u, site))
                return Result::Resumed;
            return g.continueInOriginal(site + 8u);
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
        const std::vector<Region> camera{{game::kCameraModule, sizeof(game::CameraModule)}};
        Rewrite matrices{"Pes6Model_DrawMatrices", "cull", 0x001423D0u, &modelMatrices, true,
                         8 + kCameraRebuildCycles + 3 * 104 + 8 + 1024 * 136, 3000, 768, 0,
                         {{game::kCameraModule, sizeof(game::CameraModule)}, {kGfxRing, kGfxRingSize}}};
        matrices.cyclesFor = &modelMatricesCycles;
        add(matrices);
        Rewrite effect{"Pes6Effect_BoxCullTest", "cull", 0x001839A0u, &effectSphereCull, true,
                       2 * 8 + 2 * 104 + 7 * 32 + kCameraRebuildCycles, 100, 768, 1u << 2, camera};
        effect.cyclesFor = &effectCullCycles;
        add(effect);
        // the heads of the model draws: resumable (their callees through the table), the check stops at the first call
        // that sends packets. Bound: 0x1426C0 + 0x1423D0 (the matrices: up to ~12k cycles with a skinned model) + 0x1420F0
        for (int twin = 0; twin < 2; ++twin)
        {
            Rewrite head{twin ? "Pes6Model_Draw2_Head" : "Pes6Model_Draw_Head", "drawhead", twin ? 0x001428B0u : 0x00142ED0u,
                         twin ? &modelDrawHead<true> : &modelDrawHead<false>, false, 16000, 4000, 1024, 0,
                         {{kGfxRing, kGfxRingSize}, {0x004FD000u, 0x1100u}, {kGpBase - 23440u, 48u},
                          {game::kCameraModule, sizeof(game::CameraModule)}}};
            head.stopAt = {0x00142630u, 0x00142320u};
            // the draw record the cull test marks (+0x24): t1 for 0x142ED0, a1 for 0x1428B0
            head.regionsFor = twin ? +[](const uint8_t *, const R5900Context *c, std::vector<Region> &out) { out.push_back({GPR_U32(c, 5), 40u}); }
                                   : +[](const uint8_t *, const R5900Context *c, std::vector<Region> &out) { out.push_back({GPR_U32(c, 9), 40u}); };
            add(head);
        }
    }
}
