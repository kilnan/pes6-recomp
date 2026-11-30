// Phase 4, first group: the camera module and the projection (docs/GAME_CAMERA.md, docs/REWRITE.md §7).
// Hand-written replacements of the recompiled 0x12A110 (all the matrices of the camera module), its five getters,
// 0x142B80 (the per-camera draw constants of the VU1 kernels and of the culling) and 0x143040 (the skinned nodes'
// visibility pre-test). Sources: work/dis/main.dis, ext/pes6decomp (Pes6Camera_UpdateMatrices.c, func_00142B80.c,
// func_00143040.c: lifted, not readable), the types of pes6_game_types.h.
//
// Each function is written in two parts: what it computes (the game's logic, with names) and its "guest footprint"
// (the stack bytes the original and its SDK callees leave, the cycles and calls it charges), which keeps the
// emulated machine bit for bit the same (docs/REWRITE.md §1).
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstdio>

namespace pes6::rewrite
{
    namespace
    {
        using game::CameraModule;
        using game::DrawProjection;
        using game::Mat4;
        using game::Vec4;
        using namespace ps2;

        constexpr uint32_t kCam = game::kCameraModule;
        constexpr uint32_t kIdentityConst = 0x00375B30u; // .rodata: the 4 rows 0x12A110 copies onto its stack (lq)

        // SDK routines the rewrites do themselves (they are pure arithmetic): addresses for the dispatch history
        constexpr uint32_t kSceVu0ViewScreenMatrix = 0x00104398u;
        constexpr uint32_t kSceVu0UnitMatrix = 0x00103EB0u;
        constexpr uint32_t kSceVu0MulMatrix = 0x00103BB8u;
        constexpr uint32_t kSceVu0InversMatrix = 0x00103CD0u;
        constexpr uint32_t kMemset = 0x001C48E8u;
        constexpr uint32_t kLogf = 0x0011D640u; // (a libm wrapper of 0x119770; called through the table)

        // sceVu0MulMatrix as the game calls it: 8 cycles for the call, 3 backward branches of its 4-row loop
        Mat4 vu0MulMatrix(Guest &g, const Mat4 &a, const Mat4 &b, Vu0Regs *regs = nullptr)
        {
            g.inlinedCall(kSceVu0MulMatrix);
            g.backEdges(3);
            return mulMatrix(a, b, regs);
        }
        void memset64(Guest &g)
        {
            g.inlinedCall(kMemset);
            g.backEdges(1); // (64 bytes: two 16-byte stores per turn of its 32-byte loop)
        }

        // =============================================================================================================
        // sceVu0ViewScreenMatrix (0x104398), as the camera builder calls it: the perspective of the view-screen matrix
        //   out = P * S, P = [[d,0,0,0],[0,d,0,0],[0,0,0,1],[0,0,1,0]] (d = the projection distance),
        //   S = scale (ax, ay, depth) and offset (cx, cy, z offset)
        // with the depth mapping view z in [near, far] to [zmax, zmin]. The SDK routine's stack frame (160 bytes, below
        // the caller's) is part of its footprint: saved f20-f26, s0, ra, and its local matrix S.
        struct ViewScreenArgs
        {
            float distance, ax, ay, cx, cy, zmin, zmax, nearz, farz;
        };
        struct ViewScreenLeft // what it leaves in the argument registers
        {
            float f17, f19;
        };
        Mat4 viewScreenMatrix(Guest &g, const ViewScreenArgs &a, uint32_t frame, uint32_t returnAddr, ViewScreenLeft &left)
        {
            g.inlinedCall(kSceVu0ViewScreenMatrix);
            // depth: z' = (nearz*farz*(zmax-zmin)/(farz-nearz)) / z + (zmin*farz - zmax*nearz)/(farz-nearz)
            const float range = add(neg(a.zmin), a.zmax);
            float zScale = mul(a.farz, a.nearz);
            float zOffset = mul(neg(a.zmax), a.nearz);
            const float zminFar = mul(a.zmin, a.farz);
            const float depth = add(neg(a.nearz), a.farz);
            zScale = mul(zScale, range);
            zOffset = add(zOffset, zminFar);
            zScale = g.fdiv(zScale, depth);
            zOffset = g.fdiv(zOffset, depth);

            Mat4 p = unitMatrix(); // (its own call: 8 cycles)
            g.inlinedCall(kSceVu0UnitMatrix);
            p.m[0][0] = p.m[1][1] = a.distance;
            p.m[2][2] = 0.0f, p.m[3][3] = 0.0f;
            p.m[2][3] = 1.0f, p.m[3][2] = 1.0f;
            Mat4 s = unitMatrix();
            g.inlinedCall(kSceVu0UnitMatrix);
            s.m[0][0] = a.ax;
            s.m[1][1] = a.ay;
            s.m[2][2] = zScale;
            s.m[3][0] = a.cx;
            s.m[3][1] = a.cy;
            s.m[3][2] = zOffset;
            const Mat4 out = vu0MulMatrix(g, s, p);

            // footprint: the frame of the SDK routine (the caller's f20-f26 at the call are the builder's locals below)
            g.write(frame + 0, s);
            g.write64(frame + 64, uint64_t(int64_t(int32_t(g.read<uint32_t>(kCam + offsetof(CameraModule, clipH))))));
            g.write64(frame + 80, uint64_t(int64_t(int32_t(returnAddr))));
            left = {zminFar, depth};
            return out;
        }

        // =============================================================================================================
        // Pes6Camera_UpdateMatrices (0x12A110): every matrix of the camera module from its parameters; run lazily by the
        // getters when the dirty byte is set (docs/GAME_CAMERA.md §2).
        //   viewScreen   = diag(1/axis) x VSM(distance, W/512, 640H/(480*512), 2048+centre, z range, near, far+1024)
        //   viewScreen0  = the same VSM with the centre without 2048 (and without the axis scale)
        //   view         = camera, its rows scaled by viewAxis when viewAxisOn
        //   worldScreen  = view x viewScreen, worldScreen0 = view x viewScreen0
        //   clip         = view -> clip for the |x|,|y| <= w tests: 2d/clipW, 2d*640H/(480W*clipH), (F+N)/(F-N), -2FN/(F-N)
        //   viewport     = NDC -> screen
        //   cameraInverse = the inverse of the camera matrix
        Result cameraUpdateMatrices(Guest &g)
        {
            const CameraModule cam = g.read<CameraModule>(kCam);
            const uint32_t sp = g.sp(), frame = sp - 352u;
            if (cam.focalMode == 1 || cam.focalMode == 2) // the projection distance from a field of view: tan() of the
                return Result::Declined;                  // game's libm (0x11D550), left to the original (unused in play)
            if (!Guest::isPlainRam(frame - 160u, 352u + 160u))
                return Result::Declined;

            const float distance = cam.focal;
            const float farClip = add(1024.0f, cam.zFar); // the far plane 1024 past zFar
            const float W = fromInt(cam.viewportW), H = fromInt(cam.viewportH);
            const float ax = g.fdiv(W, 512.0f);                                // x: the 512-column buffer to the display
            const float ay = mul(ax, g.fdiv(mul(640.0f, H), mul(480.0f, W))); // y: square pixels of a 640x480 display
            ViewScreenArgs vsa{distance, ax, ay, add(2048.0f, cam.centerX), add(2048.0f, cam.centerY),
                               fromInt(cam.zMin), fromInt(cam.zMax), cam.zNear, farClip};
            ViewScreenLeft left;
            const Mat4 vsm = viewScreenMatrix(g, vsa, frame - 160u, 0x0012A2ECu, left);
            vsa.cx = cam.centerX, vsa.cy = cam.centerY;
            const Mat4 viewScreen0 = viewScreenMatrix(g, vsa, frame - 160u, 0x0012A32Cu, left);

            // the axis scale (an identity from .rodata with the inverse axis on its diagonal)
            const Mat4 identity = g.read<Mat4>(kIdentityConst);
            Mat4 axisInv = identity;
            axisInv.m[0][0] = g.fdiv(1.0f, cam.axisScale.x);
            axisInv.m[1][1] = g.fdiv(1.0f, cam.axisScale.y);
            axisInv.m[2][2] = g.fdiv(1.0f, cam.axisScale.z);
            const Mat4 viewScreen = vu0MulMatrix(g, vsm, axisInv);

            Mat4 view = cam.camera;
            if (cam.viewAxisOn)
            {
                const __m128 axis = load(cam.viewAxis);
                for (int i = 0; i < 4; ++i)
                {
                    const __m128 lane = i == 0 ? bc<0>(axis) : i == 1 ? bc<1>(axis) : i == 2 ? bc<2>(axis) : bc<3>(axis);
                    _mm_storeu_ps(view.m[i], vmul(_mm_loadu_ps(cam.camera.m[i]), lane));
                }
            }
            else
                g.backEdges(2 * 7); // (copied by two 8-turn loops, then once more with lq/sq)
            const Mat4 worldScreen = vu0MulMatrix(g, viewScreen, view);
            Vu0Regs mulRegs;
            const Mat4 worldScreen0 = vu0MulMatrix(g, viewScreen0, view, &mulRegs);

            Mat4 clip{};
            memset64(g);
            const float twoD = mul(2.0f, distance);
            const float clipH = fromInt(cam.clipH);
            clip.m[1][1] = g.fdiv(twoD, g.fdiv(mul(clipH, mul(480.0f, W)), mul(640.0f, H)));
            clip.m[0][0] = g.fdiv(twoD, fromInt(cam.clipW));
            const float farNear = sub(farClip, cam.zNear);
            clip.m[2][2] = g.fdiv(add(farClip, cam.zNear), farNear);
            clip.m[3][2] = g.fdiv(mul(mul(-2.0f, farClip), cam.zNear), farNear);
            clip.m[2][3] = 1.0f;

            Mat4 viewport{};
            memset64(g);
            viewport.m[0][0] = g.fdiv(fromInt(cam.clipW), 2.0f);
            viewport.m[2][2] = g.fdiv(fromInt(int32_t(uint32_t(cam.zMin) - uint32_t(cam.zMax))), 2.0f);
            viewport.m[1][1] = g.fdiv(clipH, 2.0f);
            viewport.m[3][2] = g.fdiv(fromInt(int32_t(uint32_t(cam.zMin) + uint32_t(cam.zMax))), 2.0f);
            viewport.m[3][0] = add(2048.0f, cam.centerX);
            viewport.m[3][1] = add(2048.0f, cam.centerY);
            viewport.m[3][3] = 1.0f;

            g.inlinedCall(kSceVu0InversMatrix);
            InverseRegs invRegs;
            const Mat4 cameraInverse = inverseRigid(cam.camera, &invRegs, mulRegs.acc);

            // the results
            g.write<uint8_t>(kCam + offsetof(CameraModule, dirty), 0);
            g.write(kCam + offsetof(CameraModule, viewScreen), viewScreen);
            g.write(kCam + offsetof(CameraModule, viewScreen0), viewScreen0);
            g.write(kCam + offsetof(CameraModule, view), view);
            g.write(kCam + offsetof(CameraModule, worldScreen), worldScreen);
            g.write(kCam + offsetof(CameraModule, worldScreen0), worldScreen0);
            g.write(kCam + offsetof(CameraModule, clip), clip);
            g.write(kCam + offsetof(CameraModule, viewport), viewport);
            g.write(kCam + offsetof(CameraModule, cameraInverse), cameraInverse);

            // footprint: its frame (352 bytes): the far plane as the 9th argument, the saved f20-f26, s0-s5 and ra, and
            // three copies of the identity rows, the last one with the inverse axis on its diagonal
            const R5900Context &c = *g.ctx();
            g.write(frame + 0, farClip);
            for (int i = 0; i < 7; ++i)
                g.write(frame + 16 + 4 * i, c.f[20 + i]);
            for (int i = 0; i < 6; ++i)
                g.write128(frame + 48 + 16 * i, g.reg128(16 + i));
            g.write64(frame + 144, g.reg64(31));
            g.write(frame + 160, identity);
            g.write(frame + 224, identity);
            g.write(frame + 288, axisInv);
            // and the SDK routine's saved f20-f26: the builder's locals at the call
            const float locals[7] = {640.0f, 480.0f, ax, distance, farClip, cam.zNear, ay};
            for (int i = 0; i < 7; ++i)
                g.write(frame - 160u + 96 + 8 * i, locals[i]);

            // footprint: the registers as the original leaves them (its last address loads, sceVu0InversMatrix's
            // t0-t7 and VU0 registers, the second sceVu0ViewScreenMatrix's arguments, its last float temporaries)
            R5900Context *r = g.ctx();
            SET_GPR_S32(r, 1, 0x3F800000);             // at: sceVu0ViewScreenMatrix's 1.0
            SET_GPR_S32(r, 2, 0x00400000);
            r->r[3] = _mm_setzero_si128(); // v1: memset's pcpyh of a zero pattern, then the address base
            SET_GPR_S32(r, 3, 0x00400000);
            SET_GPR_S32(r, 4, int32_t(kCam + offsetof(CameraModule, cameraInverse)));
            SET_GPR_S32(r, 5, int32_t(kCam + offsetof(CameraModule, camera)));
            // a2/a3 keep the upper halves of the last 128-bit loads into them: the camera rows 3/2 of the lq copy, or
            // the .rodata row 2 when viewAxisOn
            if (!cam.viewAxisOn)
                std::memcpy(&r->r[6], cam.camera.m[3], 16);
            std::memcpy(&r->r[7], cam.viewAxisOn ? identity.m[2] : cam.camera.m[2], 16);
            SET_GPR_S32(r, 6, 0x00400000);
            SET_GPR_S32(r, 7, 0x00400000);
            for (int i = 0; i < 8; ++i)
                r->r[8 + i] = invRegs.t[i];
            for (int i = 4; i <= 9; ++i)
                r->vu0_vf[i] = invRegs.vu.vf[i];
            r->vu0_acc = invRegs.vu.acc;
            const float fLeft[20] = {viewport.m[3][1], viewport.m[3][0], 2048.0f, 2.0f, clip.m[0][0], twoD, r->f[6], r->f[7], r->f[8], r->f[9],
                                     r->f[10], r->f[11], distance, ax, ay, cam.centerX, cam.centerY, left.f17, vsa.zmax, left.f19};
            for (int i = 0; i < 20; ++i)
                r->f[i] = fLeft[i];
            r->branch_pc = 0x0012A6BCu; // (its jr ra)
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // The getters (0x129B60 clip, 0x129BA0 viewScreen, 0x129BE0 cameraInverse, 0x129C20 worldScreen, 0x129C60 view):
        // rebuild when dirty, return the matrix's address. The rebuild goes through the function table (0x12A110 may be
        // rewritten, widened by PES6_WIDE, probed by PES6_GAME_PROBE).
        template <uint32_t kGetter, uint32_t kMatrix>
        Result cameraGet(Guest &g)
        {
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            g.write64(sp, g.reg64(31)); // its frame: ra
            if (g.read<int8_t>(kCam + offsetof(CameraModule, dirty)) != 0)
            {
                SET_GPR_U32(c, 29, sp);
                if (!g.call(game::fn::kCameraBuild, kGetter + 0x24u))
                    return Result::Resumed;
                if (g.backEdge(kGetter + 0x18u)) // (the original's "b" back to its return path)
                    return Result::Resumed;
                SET_GPR_U32(c, 29, sp + 16u);
            }
            SET_GPR_S32(c, 2, int32_t(kMatrix));
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp));
            SET_GPR_S32(c, 29, int32_t(sp + 16u));
            c->branch_pc = kGetter + 0x38u; // (its jr ra)
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x142B80: the per-camera draw constants (DrawProjection 0x4FDFD0) from viewScreen and the camera module: the
        // projection of the VU1 kernels, the "screen" frustum of the model test and the full-clip kernel, the guard
        // band of the clipping kernels, the part test's clip matrix, and TEX1 (mipmap K from the projection distance).
        Result drawProjectionBuild(Guest &g)
        {
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            g.write64(sp, g.reg64(31));
            SET_GPR_U32(c, 29, sp);
            if (!g.call(game::fn::kGetViewScreen, 0x00142B88u))
                return Result::Resumed;
            const uint32_t vsAddr = g.reg(2);
            const Mat4 vs = g.read<Mat4>(vsAddr);
            const CameraModule cam = g.read<CameraModule>(kCam);

            const float farPlusNear = add(cam.zFar, cam.zNear), farMinusNear = sub(cam.zFar, cam.zNear);
            const float depthScale = g.fdiv(farPlusNear, farMinusNear);                                   // (F+N)/(F-N)
            const float depthOffset = g.fdiv(mul(-2.0f, mul(cam.zFar, cam.zNear)), farMinusNear);        // -2FN/(F-N)
            const float W = fromInt(cam.viewportW), H = fromInt(cam.viewportH);
            const float screenX = g.fdiv(mul(2.0f, vs.m[0][0]), W); // the frustum: 2*vs00/W
            const float screenY = g.fdiv(mul(2.0f, vs.m[1][1]), H);
            const float guardX = g.fdiv(mul(2.0f, vs.m[0][0]), 4080.0f); // the guard band: 2*vs00/4080
            const float guardY = g.fdiv(mul(2.0f, vs.m[1][1]), 4080.0f);

            DrawProjection dp = g.read<DrawProjection>(game::kDrawProjection);
            dp.vs00 = vs.m[0][0], dp.vs11 = vs.m[1][1], dp.vs32 = vs.m[3][2], dp.fogB = cam.fogB;
            dp.cx = vs.m[2][0], dp.cy = vs.m[2][1], dp.vs22 = vs.m[2][2], dp.fogA = cam.fogA;
            dp.screen = {screenX, screenY, depthScale, 1.0f};
            dp.screenT = {0.0f, 0.0f, depthOffset, 0.0f};
            dp.guard = {guardX, guardY, depthScale, 1.0f};
            dp.guardT = {0.0f, 0.0f, depthOffset, 0.0f};
            dp.parts = Mat4{};
            dp.parts.m[0][0] = screenX, dp.parts.m[1][1] = screenY, dp.parts.m[2][2] = depthScale, dp.parts.m[2][3] = 1.0f;
            dp.parts.m[3][2] = depthOffset;
            // (written up to TEX1: the original stores all of it before calling logf)
            g.write(game::kDrawProjection, dp.vs00), g.write(game::kDrawProjection + 4, dp.vs11);
            g.write(game::kDrawProjection + 8, dp.vs32), g.write(game::kDrawProjection + 12, dp.fogB);
            g.write(game::kDrawProjection + 16, dp.cx), g.write(game::kDrawProjection + 20, dp.cy);
            g.write(game::kDrawProjection + 24, dp.vs22), g.write(game::kDrawProjection + 28, dp.fogA);
            g.write(game::kDrawProjection + offsetof(DrawProjection, screen), dp.screen);
            g.write(game::kDrawProjection + offsetof(DrawProjection, screenT), dp.screenT);
            g.write(game::kDrawProjection + offsetof(DrawProjection, guard), dp.guard);
            g.write(game::kDrawProjection + offsetof(DrawProjection, guardT), dp.guardT);
            g.write(game::kDrawProjection + offsetof(DrawProjection, parts), dp.parts);

            // TEX1's mipmap K = -16 * log2(distance) (4.4 fixed point, 12 bits), L from the global at gp-32568.
            // In this build logf never returns here: the recompiler split it at 0x1199C0, so it returns through the
            // scheduler and the original finishes 0x142B80 from 0x142D34 (counted as "resumed"; same state, same time).
            // The lines after the call are the rest of the function for when it does (verified then by the check).
            c->f[12] = mul(1.0f, cam.focal);
            // the registers as the original has them at the call (logf keeps most; the rest of the function runs in the
            // original from here): its address bases and float temporaries
            SET_GPR_S32(c, 3, 0x00400000);
            for (int i : {4, 5, 6, 7, 8, 9, 10})
                SET_GPR_S32(c, i, 0x00500000);
            SET_GPR_S32(c, 11, 0x457F0000); // t3: 4080.0
            SET_GPR_S32(c, 12, int32_t(game::kDrawProjection + offsetof(DrawProjection, guard)));
            SET_GPR_S32(c, 13, 0x3F800000); // t5: 1.0
            SET_GPR_S32(c, 14, int32_t(game::kDrawProjection + offsetof(DrawProjection, screen)));
            SET_GPR_S32(c, 15, int32_t(game::kDrawProjection + offsetof(DrawProjection, parts)));
            const float fAtCall[12] = {guardY, 4080.0f, screenX, depthOffset, depthScale, vs.m[2][0], H, W, 2.0f, cam.fogA, cam.fogB, vs.m[3][2]};
            for (int i = 0; i < 12; ++i)
                c->f[i] = fAtCall[i];
            c->f[13] = cam.zNear;
            if (!g.call(kLogf, 0x00142D2Cu))
                return Result::Resumed;
            const float log2d = mul(1.0f, mul(std::bit_cast<float>(0x3FB8AA3Bu), c->f[0])); // ln -> log2 (1/ln 2)
            const int32_t k = truncToInt(mul(16.0f, neg(log2d)));
            const int64_t l = int64_t(int32_t(g.read<uint32_t>(g.reg(28) - 32568u)));
            const uint64_t tex1 = (uint64_t(uint32_t(k & 0xFFF)) << 32) | (uint64_t(l) << 6);
            g.write(game::kDrawProjection + offsetof(DrawProjection, tex1), tex1);

            SET_GPR_U64(c, 31, g.read<uint64_t>(sp));
            SET_GPR_U32(c, 29, sp + 16u);
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x143040: the visibility pre-test of a skinned node (players): its bounding box (8 corners) through
        //   M = local x object x view x clip  (local = [a1+0x1C], object = a2, view 0x3FB270, clip 0x3FB330)
        // and the VU0 clip test |x|,|y|,|z| <= w per corner. 1 = culled (every corner outside the same plane), 0 = seen
        // or no box. a0 = the node: *(a0+0x60) = offset of its box (8 Vec4); a zero w in the first corner = no box.
        Result nodeCullTest(Guest &g)
        {
            const uint32_t node = g.reg(4), model = g.reg(5), object = g.reg(6);
            const uint32_t sp = g.sp() - 96u;
            if (!Guest::isPlainRam(sp, 96u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            // its frame: s0, ra, the matrix M at +32
            g.write128(sp + 0, g.reg128(16));
            g.write64(sp + 16, g.reg64(31));
            const __m128i s0In = g.reg128(16);
            const uint64_t raIn = g.reg64(31);
            SET_GPR_U64(c, 3, g.reg64(5)); // (v1 = a1, the model, in the first branch's delay slot)
            auto leave = [&](bool culled) {
                SET_GPR_U64(c, 31, raIn);
                c->r[16] = s0In;
                if (culled)
                    SET_GPR_S32(c, 2, 1);
                else
                    SET_GPR_U64(c, 2, 0);
                SET_GPR_S32(c, 29, int32_t(sp + 96u));
                c->branch_pc = 0x0014312Cu; // (its jr ra)
                g.ret();
                return Result::Done;
            };
            const int32_t boxOffset = g.read<int32_t>(node + 0x60u);
            if (boxOffset == 0)
                return leave(false);
            const uint32_t box = node + uint32_t(boxOffset);
            if (g.read<uint32_t>(box + 12u) == 0u)
                return leave(false);

            // M = local x object x view x clip, in the frame at +32; each sceVu0MulMatrix leaves its registers (a0 and
            // a2 past the matrices, a3 = 0, VU0) as they are at the next call
            SET_GPR_U64(c, 5, g.reg64(6)); // (a1 = a2 in the second branch's delay slot)
            Vu0Regs vu;
            auto mulInFrame = [&](const Mat4 &a, const Mat4 &b, uint32_t bAddr) {
                const Mat4 m = vu0MulMatrix(g, a, b, &vu);
                g.write(sp + 32, m);
                SET_GPR_S32(c, 4, int32_t(sp + 32u + 64u));
                SET_GPR_S32(c, 6, int32_t(bAddr + 64u));
                SET_GPR_S32(c, 7, 0);
                for (int i = 4; i <= 9; ++i)
                    c->vu0_vf[i] = vu.vf[i];
                c->vu0_acc = vu.acc;
                return m;
            };
            const uint32_t localAddr = g.read<uint32_t>(model + 0x1Cu);
            Mat4 m = mulInFrame(g.read<Mat4>(object), g.read<Mat4>(localAddr), localAddr);
            // the camera matrices through the getters (the guest state at each call is the original's: frame, sp, s0)
            SET_GPR_S32(c, 29, int32_t(sp));
            SET_GPR_S32(c, 16, int32_t(box));
            if (!g.call(game::fn::kGetView, 0x00143084u))
                return Result::Resumed;
            SET_GPR_U64(c, 5, g.reg64(2)); // a1 = v0, the matrix
            m = mulInFrame(g.read<Mat4>(g.reg(2)), m, sp + 32u);
            if (!g.call(game::fn::kGetClip, 0x0014309Cu))
                return Result::Resumed;
            SET_GPR_U64(c, 5, g.reg64(2));
            m = mulInFrame(g.read<Mat4>(g.reg(2)), m, sp + 32u);

            // the corners: VU0 order w, z, y, x (vmulaw/vmaddaz/vmadday/vmaddx), then vclipw.xyz into the CLIP flags
            const __m128 r0 = _mm_loadu_ps(m.m[0]), r1 = _mm_loadu_ps(m.m[1]), r2 = _mm_loadu_ps(m.m[2]), r3 = _mm_loadu_ps(m.m[3]);
            c->vu0_vf[4] = r0, c->vu0_vf[5] = r1, c->vu0_vf[6] = r2, c->vu0_vf[7] = r3;
            const __m128 vf0 = c->vu0_vf[0];
            uint64_t outside = 63; // the planes every corner so far is outside of
            uint32_t passed = 0;
            SET_GPR_U64(c, 3, 0);
            for (uint32_t i = 0; i < 8; ++i)
            {
                if (i)
                    g.backEdges(1);
                const __m128 p = load(g.read<Vec4>(box + 16u * i));
                __m128 acc = vmul(r3, bc<3>(vf0));
                acc = vadd(acc, vmul(r2, bc<2>(p)));
                acc = vadd(acc, vmul(r1, bc<1>(p)));
                const __m128 q = vadd(acc, vmul(r0, bc<0>(p)));
                c->vu0_acc = acc, c->vu0_vf[8] = q;
                const __m128 w = bc<3>(q), negW = _mm_xor_ps(w, _mm_castsi128_ps(_mm_set1_epi32(int(0x80000000u))));
                const uint32_t gt = uint32_t(_mm_movemask_ps(_mm_cmpgt_ps(q, w))), lt = uint32_t(_mm_movemask_ps(_mm_cmplt_ps(q, negW)));
                const uint32_t flags = (lt & 1u) | ((gt & 1u) << 1) | ((lt & 2u) << 1) | ((gt & 2u) << 2) | ((lt & 4u) << 2) | ((gt & 4u) << 3);
                c->vu0_clip_flags = ((c->vu0_clip_flags << 6) | (flags & 0x3Fu)) & 0xFFFFFFu;
                outside &= uint64_t(int64_t(int32_t(c->vu0_clip_flags & 0xFFFFFFu)));
                SET_GPR_U64(c, 4, outside);
                if (outside == 0)
                    return leave(false);
                SET_GPR_S32(c, 3, int32_t(++passed));
            }
            return leave(true);
        }
    }

    namespace
    {
        // the emulated cycles of one call from the state at entry (rewrite.h, Rewrite::cyclesFor)
        constexpr uint32_t kBuildCycles = 14 * 8 + 15 * 32 + 2 * 32 + 14 * 32; // calls, sceVu0MulMatrix, memset, copy loops
        uint32_t buildCycles(const uint8_t *rdram, const R5900Context *)
        {
            return game::guestRead<uint8_t>(rdram, kCam + offsetof(CameraModule, viewAxisOn)) ? kBuildCycles - 14 * 32 : kBuildCycles;
        }
        uint32_t nodeCullCycles(const uint8_t *rdram, const R5900Context *)
        {
            // 3 x sceVu0MulMatrix, 2 getter calls, 7 turns of the corner loop, and one rebuild when the camera is dirty
            const bool dirty = game::guestRead<int8_t>(rdram, kCam + offsetof(CameraModule, dirty)) != 0;
            return 3 * (8 + 3 * 32) + 2 * 8 + 7 * 32 + (dirty ? 8 + kBuildCycles + 32 : 0);
        }
    }

    void addCameraRewrites()
    {
        const std::vector<Region> camera{{kCam, sizeof(CameraModule)}};
        add({"Pes6Camera_UpdateMatrices", "camera", game::fn::kCameraBuild, &cameraUpdateMatrices, true, kBuildCycles, 64, 512, 0, camera,
             &buildCycles});
        constexpr uint32_t kGetterCycles = 8 + kBuildCycles + 32, kGetterCheckpoints = 66;
        add({"Pes6Camera_GetClipMatrix", "camera", game::fn::kGetClip, &cameraGet<game::fn::kGetClip, 0x003FB330u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera});
        add({"Pes6Camera_GetViewScreenMatrix", "camera", game::fn::kGetViewScreen, &cameraGet<game::fn::kGetViewScreen, 0x003FB1B0u>,
             false, kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera});
        add({"Pes6Camera_GetInverseMatrix", "camera", game::fn::kGetInverse, &cameraGet<game::fn::kGetInverse, 0x003FB3B0u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera});
        add({"Pes6Camera_GetWorldScreenMatrix", "camera", game::fn::kGetWorldScreen,
             &cameraGet<game::fn::kGetWorldScreen, 0x003FB2B0u>, false, kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera});
        add({"Pes6Camera_GetViewMatrix", "camera", game::fn::kGetView, &cameraGet<game::fn::kGetView, 0x003FB270u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera});
        add({"Pes6Draw_BuildProjection", "camera", game::fn::kDrawProjectionBuild, &drawProjectionBuild, false, 8 + kGetterCycles + 4000,
             kGetterCheckpoints + 200, 1024, 0, {{kCam, sizeof(CameraModule)}, {game::kDrawProjection, sizeof(DrawProjection)}}});
        add({"Pes6Node_CullTest", "camera", game::fn::kNodeCull, &nodeCullTest, true, 3 * 104 + 2 * (8 + kGetterCycles) + 7 * 32,
             3 * 4 + 2 * (1 + kGetterCheckpoints) + 7, 640, 1u << 2, camera, &nodeCullCycles});
    }
}
