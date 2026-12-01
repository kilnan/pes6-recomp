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
            if (!Guest::isPlainRam(frame - 256u, 352u + 256u))
                return Result::Declined;

            // the projection distance: given (mode 0), or from a field of view (modes 1/2: 320/tan(fovX/2) or
            // 240/tan(fovY/2), tanf of the game's libm 0x11D550 through the table, stored back as the focal). The
            // registers at the call are the original's: the camera fields it has loaded into s0-s5/f24/f25 (tanf's
            // frame may save them), the mode, the constants; afterwards the callee-saved ones are its own again.
            float distance = cam.focal;
            if (cam.focalMode == 1 || cam.focalMode == 2)
            {
                R5900Context *c = g.ctx();
                const __m128i savedS[6] = {g.reg128(16), g.reg128(17), g.reg128(18), g.reg128(19), g.reg128(20), g.reg128(21)};
                const float savedF23 = c->f[23], savedF24 = c->f[24], savedF25 = c->f[25];
                const uint64_t raIn = g.reg64(31);
                const bool fovX = cam.focalMode == 1;
                SET_GPR_S32(c, 29, int32_t(frame));
                SET_GPR_S32(c, 16, cam.clipH);                                                  // s0 0x3FB108
                c->f[25] = g.read<float>(0x003FB10Cu);
                SET_GPR_S32(c, 21, cam.viewportW); // s5
                SET_GPR_S32(c, 20, cam.viewportH); // s4
                SET_GPR_S32(c, 19, cam.zMin); // s3
                SET_GPR_S32(c, 18, cam.zMax); // s2
                SET_GPR_S32(c, 17, cam.clipW); // s1
                SET_GPR_S32(c, 4, int8_t(cam.focalMode));
                c->f[24] = add(1024.0f, g.read<float>(0x003FB110u));
                SET_GPR_S32(c, 2, 0x00400000);
                SET_GPR_S32(c, 3, 0x40000000);
                c->f[0] = fovX ? cam.fovX : cam.fovY;
                c->f[1] = 2.0f;
                c->f[12] = g.fdiv(c->f[0], c->f[1]);
                const uint32_t site = fovX ? 0x0012A1E8u : 0x0012A234u;
                c->branch_pc = site; // (a nop in the delay slot: as the recompiled code leaves it, harmless)
                c->in_delay_slot = false;
                if (!g.call(0x0011D550u, site)) // (atomic: cannot stop)
                    return Result::Resumed;
                SET_GPR_S32(c, 3, fovX ? 0x43A00000 : 0x43700000);
                SET_GPR_S32(c, 2, 0x00400000);
                c->f[1] = fovX ? 320.0f : 240.0f;
                distance = g.fdiv(c->f[1], c->f[0]);
                g.write(kCam + offsetof(CameraModule, focal), distance); // (f23 holds it in the original, restored at the end)
                for (int i = 0; i < 6; ++i)
                    c->r[16 + i] = savedS[i];
                c->f[23] = savedF23, c->f[24] = savedF24, c->f[25] = savedF25;
                SET_GPR_U64(c, 31, raIn);
                SET_GPR_S32(c, 29, int32_t(sp));
            }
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
            // (Until 1/12 logf never returned here: the function map split it at 0x1199C0, so it returned through the
            // scheduler and the original finished 0x142B80. tools/funcmaps.py now keeps it whole: REWRITE.md §10.)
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
            const uint64_t kField = uint64_t(uint32_t(k & 0xFFF)) << 32;
            const uint64_t tex1 = kField | (uint64_t(l) << 6);
            g.write(game::kDrawProjection + offsetof(DrawProjection, tex1), tex1);
            // footprint of the tail (0x142D34..): the constants' registers, f0 = the truncated K, f1 = -log2, f2 = 1/ln 2
            SET_GPR_U64(c, 4, tex1);
            SET_GPR_U64(c, 5, kField);
            SET_GPR_S32(c, 3, 0x00500000);
            std::memcpy(&c->f[0], &k, 4);
            c->f[1] = neg(log2d);
            c->f[2] = std::bit_cast<float>(0x3FB8AA3Bu);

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
        constexpr uint32_t kTanfCycles = 8 + 2000; // the FOV modes: tanf (kernel, or rem_pio2f + kernel), a bound
        uint32_t buildCycles(const uint8_t *rdram, const R5900Context *)
        {
            const uint8_t mode = game::guestRead<uint8_t>(rdram, kCam + offsetof(CameraModule, focalMode));
            const uint32_t fov = (mode == 1 || mode == 2) ? kTanfCycles : 0u;
            return fov + (game::guestRead<uint8_t>(rdram, kCam + offsetof(CameraModule, viewAxisOn)) ? kBuildCycles - 14 * 32 : kBuildCycles);
        }
        // a getter: its own cost, and the rebuild when the camera is dirty (with tanf in the FOV modes)
        uint32_t getterCycles(const uint8_t *rdram, const R5900Context *ctx)
        {
            const bool dirty = game::guestRead<int8_t>(rdram, kCam + offsetof(CameraModule, dirty)) != 0;
            return 8 + 32 + (dirty ? 8 + buildCycles(rdram, ctx) : 0);
        }
        uint32_t drawProjectionCycles(const uint8_t *rdram, const R5900Context *ctx) { return 8 + 64 + getterCycles(rdram, ctx); }
        uint32_t nodeCullCycles(const uint8_t *rdram, const R5900Context *ctx)
        {
            // 3 x sceVu0MulMatrix, 2 getter calls, 7 turns of the corner loop, and one rebuild when the camera is dirty
            const bool dirty = game::guestRead<int8_t>(rdram, kCam + offsetof(CameraModule, dirty)) != 0;
            return 3 * (8 + 3 * 32) + 2 * 8 + 7 * 32 + (dirty ? 8 + buildCycles(rdram, ctx) + 32 : 0);
        }
    }

    // =================================================================================================================
    // Fourth group (docs/REWRITE.md §11.2): the camera per frame. 0x1A4150 (Pes6Camera_UpdateFrame) moves the working
    // camera (CameraWork 0x520570) into one of two buffers, 0x1A3940 gives the newest buffer to the camera module through
    // its setters (0x129DD0..0x12A0D0), and 0x1AFDD0 projects the scene nodes to the screen (+0x1CC, read by the HUD).
    namespace
    {
        using game::CameraWork;
        constexpr uint32_t kDirty = kCam + offsetof(CameraModule, dirty);
        constexpr int32_t kCamHi = 0x00400000; // (lui 0x40: the setters' address base)
        constexpr uint32_t kPitchDepthOn = 0x00520564u; // u32: 0x1A3940 derives pitchDepth from the camera's pitch
        constexpr uint32_t kPitchDepth = 0x00520568u;   // f32: (near + 40..90 by pitch) / focal, 0 when off [?: its reader]

        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ret();
            return Result::Done;
        }
        void writeF(Guest &g, uint32_t addr, int f) { g.write<float>(addr, g.ctx()->f[f]); } // swc1 (the bits)

        // ------------------------------------------------------------------------------------------------- setters
        // 0x129DD0 (a0 = Vec4*): axisScale; the only setter that leaves the matrices clean (0x12A110 reads it anyway)
        Result camSetAxisScale(Guest &g)
        {
            R5900Context *c = g.ctx();
            const __m128i v = g.read<__m128i>(g.reg(4) & ~0xFu); // lq
            c->r[4] = v;
            SET_GPR_S32(c, 3, kCamHi);
            g.write128(kCam + offsetof(CameraModule, axisScale), v);
            return leafReturn(g, 0x00129DD8u);
        }
        // two s32 arguments, dirty: 0x129DE0 clipW/clipH, 0x129E30 zMin/zMax, 0x129E90 viewportW/viewportH
        template <uint32_t kField, uint32_t kJr>
        Result camSetPair(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t a = g.reg(4), b = g.reg(5);
            SET_GPR_S32(c, 7, 1);
            SET_GPR_S32(c, 3, kCamHi);
            g.write<uint8_t>(kDirty, 1);
            SET_GPR_S32(c, 6, kCamHi);
            g.write<uint32_t>(kCam + kField, a);
            g.write<uint32_t>(kCam + kField + 4u, b);
            return leafReturn(g, kJr);
        }
        // one float in f12, dirty: 0x129E50 zFar, 0x129E70 zNear
        template <uint32_t kField, uint32_t kJr>
        Result camSetFloat(Guest &g)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, 3, kCamHi);
            SET_GPR_S32(c, 5, 1);
            SET_GPR_S32(c, 4, kCamHi);
            g.write<uint8_t>(kDirty, 1);
            writeF(g, kCam + kField, 12);
            return leafReturn(g, kJr);
        }
        // 0x129EB0 (f12): the projection distance; focal mode 0 (given, not from a field of view), dirty
        Result camSetFocal(Guest &g)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, 3, kCamHi);
            SET_GPR_S32(c, 5, 1);
            writeF(g, kCam + offsetof(CameraModule, focal), 12);
            SET_GPR_S32(c, 4, kCamHi);
            g.write<uint8_t>(kDirty, 1);
            g.write<uint8_t>(kCam + offsetof(CameraModule, focalMode), 0);
            return leafReturn(g, 0x00129EC8u);
        }
        // three floats f12-f14, not dirty: 0x129E00 unk_030 (w = 1.0), 0x12A0B0 unk_000
        template <uint32_t kField, bool kWOne, uint32_t kJr>
        Result camSetTriple(Guest &g)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, 3, kCamHi);
            if (kWOne)
                SET_GPR_S32(c, 4, 0x3F800000);
            for (int i = 0; i < 3; ++i)
                writeF(g, kCam + kField + 4u * uint32_t(i), 12 + i);
            if (kWOne)
                g.write<uint32_t>(kCam + kField + 12u, 0x3F800000u);
            return leafReturn(g, kJr);
        }
        // 0x12A0D0 (a0 = Mat4*): the world -> view matrix, dirty
        Result camSetMatrix(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t src = g.reg(4);
            __m128i rows[4];
            for (uint32_t i = 0; i < 4; ++i)
                rows[i] = g.read<__m128i>((src + 16u * i) & ~0xFu);
            SET_GPR_S32(c, 5, 1);
            g.write<uint8_t>(kDirty, 1);
            for (uint32_t i = 0; i < 4; ++i)
                g.write128(kCam + offsetof(CameraModule, camera) + 16u * i, rows[i]);
            c->r[10] = rows[0], c->r[9] = rows[1], c->r[8] = rows[2], c->r[4] = rows[3]; // t2, t1, t0, a0
            for (int r : {7, 6, 5, 3})
                SET_GPR_S32(c, r, kCamHi);
            return leafReturn(g, 0x0012A108u);
        }

        // ------------------------------------------------------------------------------------------------- 0x1A3940
        // CameraWork (the newest buffer, *0x5203B4) -> the camera module, when 0x520560 is set: near, far, focal, axis
        // scale and the matrix through the setters (through the table), then pitchDepth from the pitch p (radians):
        //   t = 1 + p/(pi/2) for p < 0, p/(pi/4) for 0 <= p < pi/4, 1 above;  lift = 40*t (p < 0) or 90t + 40(1-t)
        //   pitchDepth = (near + lift) / focal
        Result cameraApplyWork(Guest &g)
        {
            const uint32_t sp = g.sp() - 32u;
            if (!Guest::isPlainRam(sp, 32u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            g.write64(sp + 16, g.reg64(31));
            g.write128(sp + 0, g.reg128(16));
            SET_GPR_S32(c, 29, int32_t(sp));
            const uint32_t enabled = g.read<uint32_t>(game::kCameraEnabled);
            SET_GPR_S32(c, 3, int32_t(enabled));
            if (enabled)
            {
                SET_GPR_S32(c, 2, 0x00520000);
                const uint32_t work = g.read<uint32_t>(game::kCameraCurrent);
                SET_GPR_S32(c, 16, int32_t(work));
                c->f[12] = g.read<float>(work + offsetof(CameraWork, zNear));
                if (!g.call(0x00129E70u, 0x001A3964u))
                    return Result::Resumed;
                c->f[12] = g.read<float>(work + offsetof(CameraWork, zFar));
                if (!g.call(0x00129E50u, 0x001A396Cu))
                    return Result::Resumed;
                c->f[12] = g.read<float>(work + offsetof(CameraWork, focal));
                if (!g.call(0x00129EB0u, 0x001A3974u))
                    return Result::Resumed;
                SET_GPR_S32(c, 4, int32_t(work + offsetof(CameraWork, axisScale)));
                if (!g.call(0x00129DD0u, 0x001A397Cu))
                    return Result::Resumed;
                SET_GPR_S32(c, 4, int32_t(work + offsetof(CameraWork, matrix)));
                if (!g.call(game::fn::kCameraSetMatrix, 0x001A3984u))
                    return Result::Resumed;

                const uint32_t on = g.read<uint32_t>(kPitchDepthOn);
                SET_GPR_S32(c, 3, int32_t(on));
                if (!on)
                {
                    SET_GPR_S32(c, 3, 0x00520000);
                    g.write<uint32_t>(kPitchDepth, 0);
                }
                else
                {
                    auto bitsF = [](uint32_t b) { return std::bit_cast<float>(b); };
                    auto cond = [&](bool t) { c->fcr31 = t ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }; // c.lt.s
                    const float pitch = g.read<float>(work + offsetof(CameraWork, pitch));
                    c->f[2] = pitch;
                    c->f[0] = bitsF(0); // mtc1 zero
                    cond(pitch < c->f[0]);
                    if (pitch < c->f[0]) // looking up: t = 1 + p/(pi/2), lift = 40t
                    {
                        SET_GPR_S32(c, 3, 0x3FC90000);
                        SET_GPR_S32(c, 4, 0x3F800000);
                        SET_GPR_S32(c, 5, 0x3FC90FDB);
                        c->f[1] = bitsF(0x3FC90FDBu); // pi/2
                        SET_GPR_S32(c, 3, 0x42200000);
                        c->f[0] = 1.0f;
                        c->f[1] = g.fdiv(c->f[2], c->f[1]);
                        c->f[1] = add(c->f[0], c->f[1]);
                        c->f[0] = 40.0f;
                        c->f[2] = mul(c->f[0], c->f[1]);
                        if (g.backEdge(0x001A3A14u)) // (its "b" back to the common tail)
                            return Result::Resumed;
                    }
                    else // t = p/(pi/4) up to 1: lift = 90t + 40(1-t)
                    {
                        SET_GPR_S32(c, 3, 0x3F490FDB);
                        c->f[0] = bitsF(0x3F490FDBu); // pi/4
                        cond(c->f[2] < c->f[0]);
                        if (c->f[2] < c->f[0])
                            c->f[3] = g.fdiv(c->f[2], c->f[0]);
                        else
                        {
                            SET_GPR_S32(c, 3, 0x3F800000);
                            c->f[3] = 1.0f;
                        }
                        SET_GPR_S32(c, 3, 0x42200000);
                        SET_GPR_S32(c, 4, 0x3F800000);
                        c->f[2] = 40.0f;
                        c->f[1] = 1.0f;
                        SET_GPR_S32(c, 3, 0x42B40000);
                        c->f[0] = 90.0f;
                        c->f[1] = sub(c->f[1], c->f[3]);
                        c->f_acc = mul(c->f[0], c->f[3]);           // mula.s
                        c->f[2] = add(c->f_acc, mul(c->f[2], c->f[1])); // madd.s
                    }
                    c->f[1] = g.read<float>(work + offsetof(CameraWork, zNear));
                    SET_GPR_S32(c, 3, 0x00520000);
                    c->f[0] = g.read<float>(work + offsetof(CameraWork, focal));
                    c->f[1] = add(c->f[1], c->f[2]);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    writeF(g, kPitchDepth, 0);
                }
            }
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp + 16));
            c->r[16] = g.read<__m128i>(sp);
            SET_GPR_S32(c, 29, int32_t(sp + 32u));
            c->branch_pc = 0x001A3A78u;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------- 0x1A4150
        // Pes6Camera_UpdateFrame: the camera's behaviour (0x1A3C90: angles, 0x1A3AC0: matrix), then when 0x520560 is set
        // the working camera is copied into the next of the two buffers (index 0x5203B0, 0..1; pointer 0x5203B4 =
        // 0x5203C0 + 0xD0*index), and 0x1A3940 applies the newest buffer.
        Result cameraUpdateFrame(Guest &g)
        {
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            g.write64(sp, g.reg64(31));
            SET_GPR_S32(c, 29, int32_t(sp));
            if (!g.call(0x001A3C90u, 0x001A4158u))
                return Result::Resumed;
            if (!g.call(0x001A3AC0u, 0x001A4160u))
                return Result::Resumed;
            const uint32_t enabled = g.read<uint32_t>(game::kCameraEnabled);
            SET_GPR_S32(c, 2, int32_t(enabled));
            if (enabled)
            {
                const uint32_t next = g.read<uint32_t>(game::kCameraBufferIndex) + 1u;
                SET_GPR_S32(c, 3, int32_t(next));
                g.write<uint32_t>(game::kCameraBufferIndex, next);
                const bool inRange = uint64_t(int64_t(int32_t(next))) < 2u; // sltu
                SET_GPR_U64(c, 2, inRange ? 1u : 0u);
                if (!inRange)
                    g.write<uint32_t>(game::kCameraBufferIndex, 0);
                const uint32_t index = g.read<uint32_t>(game::kCameraBufferIndex);
                SET_GPR_S32(c, 7, int32_t(index));
                SET_GPR_S32(c, 6, int32_t(index * uint32_t(sizeof(CameraWork))));
                uint32_t src = game::kCameraWork, dst = game::kCameraBuffers + index * uint32_t(sizeof(CameraWork));
                SET_GPR_S32(c, 2, 0x00520000);
                g.write<uint32_t>(game::kCameraCurrent, dst);
                // the copy, 13 quadwords; its backward branch is a checkpoint (resumed at 0x1A41E0 with v0/v1/a0/a1)
                for (int32_t left = 13; left > 0;)
                {
                    const __m128i q = g.read<__m128i>(src & ~0xFu);
                    c->r[2] = q;
                    --left;
                    SET_GPR_S32(c, 3, left);
                    g.write128(dst & ~0xFu, q);
                    src += 16u, dst += 16u;
                    SET_GPR_S32(c, 4, int32_t(src));
                    SET_GPR_S32(c, 5, int32_t(dst));
                    if (left > 0 && g.backEdge(0x001A41E0u))
                        return Result::Resumed;
                }
            }
            if (!g.call(0x001A3940u, 0x001A41FCu))
                return Result::Resumed;
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp));
            SET_GPR_S32(c, 29, int32_t(sp + 16u));
            c->branch_pc = 0x001A4208u;
            g.ret();
            return Result::Done;
        }

        // ------------------------------------------------------------------------------------------------- 0x1AFDD0
        // The scene nodes (list *(gp-23260), next at +36) projected to the screen once per frame, with what follows
        // from it. Per node n with a draw object o = *(n+16):
        //   o->visible (+0) = !n->hidden (+3)
        //   p = o->position (+208) with p.y += -0.512 * n->lift (+57, u8)
        //   q = p x worldScreen (the copy at 0x3FB060 made from the getter 0x129C20), q.xyz /= q.w, through 12.4 fixed
        //   point (vftoi4 / vitof4) as the GS gets it;  n+0x1CC = q.x - 2048, n+0x1D0 = q.y - 2048,
        //   n+0x1D4 = q.z * zScale (zScale = 1 / 0x1A5660())
        //   for a shown node: 0x1AADC0(n) decides it stays (else n->hidden = 1, o->visible = 0); a counter per kind
        //   (n+0x1BA) in the frame; 0x1AA4D0(n); o+276 = the fade by depth 2(2 - depth) clamped by the camera-angle fade
        //   (-1350 - min(angle 0x1A3820, angle 0x1A55A0)) / 500 when both angles are above -1849; o+280 = a lerp of the
        //   table *(gp-23196)+140 by depth.
        // Then for every shown node: o+228 = -(angle n+496 + 16384) * pi/32768 (s16 units -> radians), o+208 =
        // (-0.2 x, 0.2 y, 0.2 z, 1) of *(n+472), o+80 = the Y rotation of the identity (0x1040A0) and o+128 = o+208 with w 1.
        // Resumable: all its calls are made through the table, its four loops' backward branches are checkpoints.
        Result nodeScreenUpdate(Guest &g)
        {
            const uint32_t entrySp = g.sp(), sp = entrySp - 192u;
            if (!Guest::isPlainRam(sp, 192u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            auto fbits = [&](int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); };     // mtc1
            auto fint = [&](int f) { int32_t v; std::memcpy(&v, &c->f[f], 4); return v; };
            auto cond = [&](bool t) { c->fcr31 = t ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }; // c.lt.s
            auto loadF = [&](int f, uint32_t addr) { c->f[f] = g.read<float>(addr); };
            const uint32_t gp = g.reg(28);

            // its frame: ra, s0-s3, f20-f27 (f25 and f20 saved before they change)
            SET_GPR_S32(c, 2, 0x3F800000);
            g.write64(sp + 96, g.reg64(31));
            g.write128(sp + 80, g.reg128(19));
            g.write128(sp + 64, g.reg128(18));
            g.write128(sp + 48, g.reg128(17));
            g.write128(sp + 32, g.reg128(16));
            for (int i = 0; i < 8; ++i)
                writeF(g, sp + 4u * uint32_t(i), 20 + i);
            SET_GPR_S32(c, 29, int32_t(sp));
            c->f[25] = 1.0f;
            if (!g.call(0x001A5660u, 0x001AFE0Cu)) // the depth range
                return Result::Resumed;
            SET_GPR_S32(c, 2, 0x3F800000);
            SET_GPR_S32(c, 3, int32_t(sp + 144u));
            c->f[1] = 1.0f;
            c->f[27] = g.fdiv(c->f[1], c->f[0]); // zScale
            // the counters per kind (10 x s32 at +144), cleared byte by byte
            SET_GPR_S32(c, 2, 40);
            for (;;)
            {
                g.write<uint8_t>(g.reg(3), 0);
                SET_GPR_S32(c, 2, int32_t(g.reg(2) - 1u));
                SET_GPR_S32(c, 3, int32_t(g.reg(3) + 1u));
                if (g.reg64(2) == 0)
                    break;
                if (g.backEdge(0x001AFE3Cu))
                    return Result::Resumed;
            }
            if (!g.call(0x0017E140u, 0x001AFE58u))
                return Result::Resumed;
            if (g.reg64(2) != 0)
            {
                if (!g.call(game::fn::kGetWorldScreen, 0x001AFE68u))
                    return Result::Resumed;
                const uint32_t ws = g.reg(2);
                __m128i rows[4];
                for (uint32_t i = 0; i < 4; ++i)
                    rows[i] = g.read<__m128i>((ws + 16u * i) & ~0xFu);
                c->r[9] = rows[0], c->r[8] = rows[1], c->r[7] = rows[2], c->r[6] = rows[3]; // t1, t0, a3, a2
                for (int r : {5, 4, 3, 2})
                    SET_GPR_S32(c, r, kCamHi);
                constexpr uint32_t kWorldScreenCopy = 0x003FB060u;
                for (uint32_t i = 0; i < 4; ++i)
                    g.write128(kWorldScreenCopy + 16u * i, rows[i]);
                if (!g.call(0x001A6B10u, 0x001AFE9Cu)) // (the skinned nodes' pre-test, 0x143040 per node)
                    return Result::Resumed;
                if (!g.call(0x001A3820u, 0x001AFEA4u))
                    return Result::Resumed;
                // the two camera angles in s16 units (radians * 32768 / pi)
                SET_GPR_S32(c, 3, 0x47000000);
                SET_GPR_S32(c, 2, 0x40490FDB);
                c->f[2] = 32768.0f;
                fbits(1, 0x40490FDBu); // pi
                c->f[0] = mul(c->f[2], c->f[0]);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                fbits(0, uint32_t(truncToInt(c->f[0])));
                SET_GPR_U32(c, 2, uint32_t(fint(0)));
                SET_GPR_U64(c, 16, g.reg64(2) << 48);
                SET_GPR_U64(c, 16, uint64_t(int64_t(g.reg64(16)) >> 48));
                if (!g.call(0x001A55A0u, 0x001AFEDCu))
                    return Result::Resumed;
                fbits(0, uint32_t(truncToInt(c->f[0])));
                SET_GPR_S32(c, 3, 0x3F800000);
                SET_GPR_U64(c, 6, uint64_t(int64_t(g.reg64(16) << 48) >> 48));
                const int64_t angleA = int64_t(g.reg64(6));
                SET_GPR_U64(c, 1, angleA < -1849 ? 1u : 0u);
                SET_GPR_U32(c, 4, uint32_t(fint(0)));
                c->f[26] = 1.0f; // the angle fade: 1 unless both angles are above -1849
                SET_GPR_U64(c, 3, g.reg64(4) << 48);
                SET_GPR_U64(c, 3, uint64_t(int64_t(g.reg64(3)) >> 48));
                if (angleA >= -1849)
                {
                    SET_GPR_U64(c, 5, uint64_t(int64_t(g.reg64(3) << 48) >> 48));
                    const int64_t angleB = int64_t(g.reg64(5));
                    SET_GPR_U64(c, 1, angleB < -1849 ? 1u : 0u);
                    if (angleB >= -1849)
                    {
                        SET_GPR_U64(c, 1, angleB < angleA ? 1u : 0u);
                        SET_GPR_S32(c, 4, -1350);
                        SET_GPR_S32(c, 3, 0x43FA0000);
                        SET_GPR_S32(c, 4, int32_t(g.reg(4) - (angleB < angleA ? g.reg(5) : g.reg(6)))); // -1350 - min
                        fbits(1, g.reg(4));
                        c->f[0] = 500.0f;
                        c->f[1] = fromInt(fint(1));
                        c->f[26] = g.fdiv(c->f[1], c->f[0]);
                    }
                }

                // the nodes, counted first (the count is not used: only the loop's checkpoints remain)
                const uint32_t head = g.read<uint32_t>(gp - 23260u);
                SET_GPR_S32(c, 19, int32_t(head));
                SET_GPR_U64(c, 3, g.reg64(19));
                while (g.reg64(3) != 0)
                {
                    SET_GPR_S32(c, 3, int32_t(g.read<uint32_t>(g.reg(3) + 36u)));
                    if (g.reg64(3) != 0 && g.backEdge(0x001AFF84u))
                        return Result::Resumed;
                }
                if (g.reg64(19) != 0)
                {
                    SET_GPR_S32(c, 3, int32_t(0xBF030000u));
                    SET_GPR_S32(c, 18, int32_t(sp + 132u)); // &p.y
                    SET_GPR_U64(c, 4, g.reg64(3) | 0x126Fu);
                    SET_GPR_S32(c, 17, int32_t(sp + 140u)); // &p.w
                    SET_GPR_S32(c, 3, 0x45000000);
                    c->f[23] = 2048.0f;
                    fbits(24, g.reg(4)); // -0.512
                    SET_GPR_S32(c, 3, 0x40000000);
                    c->f[22] = 2.0f;
                    fbits(20, 0);
                    SET_GPR_S32(c, 3, 0x3F800000);
                    c->f[21] = 1.0f;
                    for (;;)
                    {
                        const uint32_t n = g.reg(19);
                        SET_GPR_S32(c, 16, int32_t(g.read<uint32_t>(n + 16u)));
                        const uint32_t o = g.reg(16);
                        if (g.reg64(16) != 0)
                        {
                            SET_GPR_ZE32(c, 3, g.read<uint8_t>(n + 3u));
                            SET_GPR_U64(c, 3, (g.reg64(3) != 0 ? 1u : 0u) ^ 1u);
                            g.write<uint8_t>(o, uint8_t(g.reg(3))); // visible = !hidden
                            c->r[4] = g.read<__m128i>((o + 208u) & ~0xFu);
                            SET_GPR_ZE32(c, 3, g.read<uint8_t>(n + 57u));
                            g.write128(sp + 128u, c->r[4]);
                            fbits(0, g.reg(3));
                            c->f[2] = fromInt(fint(0));
                            loadF(1, sp + 132u);
                            SET_GPR_S32(c, 4, int32_t(kWorldScreenCopy));
                            fbits(0, 0);
                            SET_GPR_S32(c, 3, int32_t(sp + 128u));
                            SET_GPR_S32(c, 5, int32_t(sp + 112u));
                            SET_GPR_S32(c, 6, 0);
                            c->f_acc = add(c->f[0], c->f[1]);                      // adda.s
                            c->f[0] = add(c->f_acc, mul(c->f[24], c->f[2]));       // madd.s: y - 0.512 * lift
                            writeF(g, sp + 132u, 0);
                            // VU0: the projection
                            __m128 *vf = c->vu0_vf;
                            vf[8] = _mm_castsi128_ps(g.read<__m128i>(sp + 128u));
                            for (uint32_t i = 0; i < 4; ++i)
                                vf[4 + i] = _mm_castsi128_ps(g.read<__m128i>(kWorldScreenCopy + 16u * i));
                            __m128 acc = vmul(vf[4], bc<0>(vf[8]));
                            acc = vadd(acc, vmul(vf[5], bc<1>(vf[8])));
                            acc = vadd(acc, vmul(vf[6], bc<2>(vf[8])));
                            c->vu0_acc = acc;
                            vf[8] = vadd(acc, vmul(vf[7], bc<3>(vf[8])));
                            const float fs = _mm_cvtss_f32(bc<3>(vf[0])), ft = _mm_cvtss_f32(bc<3>(vf[8]));
                            c->vu0_q = ft != 0.0f ? fs / ft : 0.0f; // vdiv as the runtime does it
                            vf[8] = keepW(vf[8], vmul(vf[8], _mm_set1_ps(c->vu0_q)));
                            vf[9] = _mm_castsi128_ps(_mm_cvttps_epi32(_mm_mul_ps(vf[8], _mm_set1_ps(16.0f)))); // vftoi4
                            g.write128(sp + 112u, _mm_castps_si128(vf[9]));
                            SET_GPR_S32(c, 3, int32_t(sp + 112u));
                            SET_GPR_S32(c, 4, int32_t(sp + 128u));
                            vf[4] = vf[9];
                            vf[5] = _mm_mul_ps(_mm_cvtepi32_ps(_mm_castps_si128(vf[4])), _mm_set1_ps(0.0625f)); // vitof4
                            g.write128(sp + 128u, _mm_castps_si128(vf[5]));
                            loadF(2, sp + 128u);
                            loadF(1, sp + 132u);
                            loadF(0, sp + 140u);
                            c->f[2] = sub(c->f[2], c->f[23]);
                            c->f[1] = sub(c->f[1], c->f[23]);
                            writeF(g, n + 0x1CCu, 2);
                            c->f[0] = mul(c->f[0], c->f[27]);
                            writeF(g, n + 0x1D0u, 1);
                            writeF(g, n + 0x1D4u, 0);

                            SET_GPR_ZE32(c, 3, g.read<uint8_t>(n + 3u));
                            if (g.reg64(3) == 0)
                            {
                                SET_GPR_U64(c, 4, g.reg64(19));
                                if (!g.call(0x001AADC0u, 0x001B00D8u))
                                    return Result::Resumed;
                                if (g.reg64(2) == 0)
                                {
                                    SET_GPR_S32(c, 3, 1);
                                    g.write<uint8_t>(n + 3u, 1);
                                    g.write<uint8_t>(o, 0);
                                }
                                else
                                {
                                    SET_GPR_ZE32(c, 2, g.read<uint8_t>(n + 0x1BAu));
                                    SET_GPR_U64(c, 4, g.reg64(19));
                                    SET_GPR_S32(c, 2, int32_t(g.reg(2) << 2));
                                    SET_GPR_S32(c, 3, int32_t(g.reg(2) + sp));
                                    SET_GPR_S32(c, 2, int32_t(g.read<uint32_t>(g.reg(3) + 144u) + 1u));
                                    g.write<uint32_t>(g.reg(3) + 144u, g.reg(2));
                                    if (!g.call(0x001AA4D0u, 0x001B0110u))
                                        return Result::Resumed;
                                    // the fade by depth, clamped by the angle fade and at 0
                                    loadF(0, n + 0x1D4u);
                                    c->f[0] = sub(c->f[22], c->f[0]);
                                    c->f[0] = mul(c->f[22], c->f[0]);
                                    cond(c->f[0] < c->f[21]);
                                    if (c->f[0] < c->f[21])
                                    {
                                        cond(c->f[26] < c->f[21]);
                                        if (c->f[26] < c->f[21])
                                        {
                                            cond(c->f[0] < c->f[26]);
                                            writeF(g, o + 276u, c->f[0] < c->f[26] ? 26 : 0);
                                            loadF(0, o + 276u);
                                            cond(c->f[0] < c->f[20]);
                                            if (c->f[0] < c->f[20])
                                                writeF(g, o + 276u, 20);
                                        }
                                    }
                                    // o+280 from the table by depth
                                    SET_GPR_S32(c, 4, int32_t(g.read<uint32_t>(gp - 23196u)));
                                    const uint32_t t = g.reg(4);
                                    loadF(1, n + 0x1D4u);
                                    loadF(2, t + 152u);
                                    cond(c->f[2] < c->f[1]);
                                    SET_GPR_S32(c, 3, int32_t(t + 140u));
                                    const uint32_t row = g.reg(3);
                                    if (!(c->f[2] < c->f[1]))
                                        loadF(0, row + 8u);
                                    else
                                    {
                                        loadF(0, row + 16u);
                                        cond(c->f[1] < c->f[0]);
                                        if (!(c->f[1] < c->f[0]))
                                            loadF(0, row + 20u);
                                        else
                                        {
                                            c->f[1] = sub(c->f[1], c->f[0]);
                                            c->f[0] = sub(c->f[2], c->f[0]);
                                            c->f[3] = g.fdiv(c->f[1], c->f[0]);
                                            loadF(0, row + 8u);
                                            loadF(2, row + 20u);
                                            c->f[1] = sub(c->f[21], c->f[3]);
                                            c->f_acc = mul(c->f[0], c->f[3]);
                                            c->f[0] = add(c->f_acc, mul(c->f[2], c->f[1]));
                                        }
                                    }
                                    writeF(g, o + 280u, 0);
                                }
                            }
                        }
                        SET_GPR_S32(c, 19, int32_t(g.read<uint32_t>(n + 36u)));
                        if (g.reg64(19) == 0)
                            break;
                        if (g.backEdge(0x001AFFD8u))
                            return Result::Resumed;
                    }
                }

                // the shown nodes' orientation and position
                SET_GPR_S32(c, 17, int32_t(g.read<uint32_t>(gp - 23260u)));
                if (g.reg64(17) != 0)
                {
                    SET_GPR_S32(c, 4, 0x38C90FDB);
                    SET_GPR_S32(c, 3, 0x3E4CCCCD);
                    fbits(21, 0x38C90FDBu); // pi / 32768
                    fbits(20, 0x3E4CCCCDu); // 0.2
                    for (;;)
                    {
                        const uint32_t n = g.reg(17);
                        SET_GPR_ZE32(c, 3, g.read<uint8_t>(n + 3u));
                        SET_GPR_S32(c, 16, int32_t(g.read<uint32_t>(n + 16u)));
                        const uint32_t o = g.reg(16);
                        if (g.reg64(3) == 0)
                        {
                            SET_GPR_S32(c, 2, int32_t(g.read<int16_t>(n + 496u)));
                            SET_GPR_S32(c, 2, int32_t(g.reg(2) + 16384u));
                            SET_GPR_U64(c, 2, g.reg64(2) << 48);
                            SET_GPR_U64(c, 2, uint64_t(int64_t(g.reg64(2)) >> 48));
                            fbits(0, g.reg(2));
                            c->f[0] = fromInt(fint(0));
                            c->f[0] = mul(c->f[21], c->f[0]);
                            c->f[0] = neg(c->f[0]);
                            writeF(g, o + 228u, 0);
                            SET_GPR_S32(c, 2, int32_t(g.read<uint32_t>(n + 472u)));
                            __m128 *vf = c->vu0_vf;
                            vf[4] = _mm_castsi128_ps(g.read<__m128i>(g.reg(2) & ~0xFu));
                            uint32_t b20;
                            std::memcpy(&b20, &c->f[20], 4);
                            SET_GPR_U32(c, 2, b20);
                            vf[5] = _mm_castsi128_ps(c->r[2]); // qmtc2 (all 128 bits of v0)
                            vf[6] = keepW(vf[6], vmul(vf[4], bc<0>(vf[5])));
                            const __m128 w = vadd(vf[0], bc<0>(vf[0]));
                            vf[6] = _mm_blend_ps(vf[6], w, 0x8);
                            const __m128 x = vsub(vf[0], bc<0>(vf[6]));
                            vf[6] = _mm_blend_ps(vf[6], x, 0x1);
                            g.write128((o + 208u) & ~0xFu, _mm_castps_si128(vf[6]));
                            SET_GPR_S32(c, 5, 0x00370000);
                            SET_GPR_S32(c, 4, int32_t(o + 80u));
                            loadF(12, o + 228u);
                            SET_GPR_S32(c, 5, int32_t(kIdentityConst));
                            if (!g.call(0x001040A0u, 0x001B0278u)) // the Y rotation of the identity
                                return Result::Resumed;
                            for (uint32_t i = 0; i < 3; ++i)
                            {
                                loadF(0, o + 208u + 4u * i);
                                writeF(g, o + 128u + 4u * i, 0);
                            }
                            writeF(g, o + 140u, 25);
                        }
                        SET_GPR_S32(c, 17, int32_t(g.read<uint32_t>(n + 36u)));
                        if (g.reg64(17) == 0)
                            break;
                        if (g.backEdge(0x001B0214u))
                            return Result::Resumed;
                    }
                }
            }
            // epilogue
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp + 96));
            c->r[19] = g.read<__m128i>(sp + 80);
            c->r[18] = g.read<__m128i>(sp + 64);
            c->r[17] = g.read<__m128i>(sp + 48);
            c->r[16] = g.read<__m128i>(sp + 32);
            for (int i = 0; i < 8; ++i)
                loadF(20 + i, sp + 4u * uint32_t(i));
            SET_GPR_S32(c, 29, int32_t(entrySp));
            c->branch_pc = 0x001B02E4u;
            g.ret();
            return Result::Done;
        }
    }

    namespace
    {
        // 0x1AFDD0's cost from the state at entry (measured on the base run: exact or the largest seen per case):
        // nothing to do when *0x511614 (0x17E140) is 0; ~5k cycles before the match (no node of kind 2 alive);
        // 20-35k with the players (0x1A6B10 pre-tests each skinned node with 0x143040): longer than the scheduler's
        // fast-path window, those calls are never compared (the gate) and are checked by the state hash instead
        uint32_t nodeScreenCycles(const uint8_t *rdram, const R5900Context *ctx)
        {
            if (game::guestRead<uint32_t>(rdram, 0x00511614u) == 0)
                return 1264;
            const uint32_t gp = uint32_t(_mm_cvtsi128_si32(ctx->r[28]));
            uint32_t n = game::guestRead<uint32_t>(rdram, gp - 23260u);
            for (int guard = 0; n && guard < 256; ++guard, n = game::guestRead<uint32_t>(rdram, n + 36u))
                if (game::guestRead<uint8_t>(rdram, n + 2u) != 0 && game::guestRead<uint8_t>(rdram, n + 1u) == 2)
                    return 40000;
            return 5600;
        }
    }

    void addCameraRewrites()
    {
        const std::vector<Region> camera{{kCam, sizeof(CameraModule)}};
        add({"Pes6Camera_UpdateMatrices", "camera", game::fn::kCameraBuild, &cameraUpdateMatrices, true, kBuildCycles, 64, 768, 0, camera,
             &buildCycles});
        constexpr uint32_t kGetterCycles = 8 + kBuildCycles + 32, kGetterCheckpoints = 66;
        add({"Pes6Camera_GetClipMatrix", "camera", game::fn::kGetClip, &cameraGet<game::fn::kGetClip, 0x003FB330u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera, &getterCycles});
        add({"Pes6Camera_GetViewScreenMatrix", "camera", game::fn::kGetViewScreen, &cameraGet<game::fn::kGetViewScreen, 0x003FB1B0u>,
             false, kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera, &getterCycles});
        add({"Pes6Camera_GetInverseMatrix", "camera", game::fn::kGetInverse, &cameraGet<game::fn::kGetInverse, 0x003FB3B0u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera, &getterCycles});
        add({"Pes6Camera_GetWorldScreenMatrix", "camera", game::fn::kGetWorldScreen,
             &cameraGet<game::fn::kGetWorldScreen, 0x003FB2B0u>, false, kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera, &getterCycles});
        add({"Pes6Camera_GetViewMatrix", "camera", game::fn::kGetView, &cameraGet<game::fn::kGetView, 0x003FB270u>, false,
             kGetterCycles, kGetterCheckpoints, 528, 1u << 2, camera, &getterCycles});
        add({"Pes6Draw_BuildProjection", "camera", game::fn::kDrawProjectionBuild, &drawProjectionBuild, false, 8 + kGetterCycles + 64,
             kGetterCheckpoints + 200, 1024, 0, {{kCam, sizeof(CameraModule)}, {game::kDrawProjection, sizeof(DrawProjection)}}, &drawProjectionCycles});
        add({"Pes6Node_CullTest", "camera", game::fn::kNodeCull, &nodeCullTest, true, 3 * 104 + 2 * (8 + kGetterCycles) + 7 * 32,
             3 * 4 + 2 * (1 + kGetterCheckpoints) + 7, 640, 1u << 2, camera, &nodeCullCycles});

        // the camera per frame (group "camframe"): leaves without checkpoints, then the two resumable callers
        auto leaf = [&](const char *name, uint32_t addr, RewriteFn fn) { add({name, "camframe", addr, fn, false, 8, 1, 0, 0, camera}); };
        leaf("Pes6Camera_SetAxisScale", 0x00129DD0u, &camSetAxisScale);
        leaf("Pes6Camera_SetClipSize", 0x00129DE0u, &camSetPair<offsetof(CameraModule, clipW), 0x00129DF8u>);
        leaf("Pes6Camera_SetUnk030", 0x00129E00u, &camSetTriple<offsetof(CameraModule, unk_030), true, 0x00129E20u>);
        leaf("Pes6Camera_SetZRange", 0x00129E30u, &camSetPair<offsetof(CameraModule, zMin), 0x00129E48u>);
        leaf("Pes6Camera_SetFar", 0x00129E50u, &camSetFloat<offsetof(CameraModule, zFar), 0x00129E60u>);
        leaf("Pes6Camera_SetNear", 0x00129E70u, &camSetFloat<offsetof(CameraModule, zNear), 0x00129E80u>);
        leaf("Pes6Camera_SetViewport", 0x00129E90u, &camSetPair<offsetof(CameraModule, viewportW), 0x00129EA8u>);
        leaf("Pes6Camera_SetFocal", 0x00129EB0u, &camSetFocal);
        leaf("Pes6Camera_SetUnk000", 0x0012A0B0u, &camSetTriple<offsetof(CameraModule, unk_000), false, 0x0012A0C4u>);
        leaf("Pes6Camera_SetMatrix", game::fn::kCameraSetMatrix, &camSetMatrix);
        add({"Pes6Camera_ApplyWork", "camframe", 0x001A3940u, &cameraApplyWork, false, 5 * 8 + 32, 6, 32, 0,
             {{kCam, sizeof(CameraModule)}, {kPitchDepth, 4}}});
        Rewrite frame{"Pes6Camera_UpdateFrame", "camframe", 0x001A4150u, &cameraUpdateFrame, false, 6000, 300, 1024, 0,
                      {{game::kCameraBufferIndex, 0x1B0u}, {kCam, sizeof(CameraModule)}, {kPitchDepth, 4}}};
        frame.wholeRam = true; // (0x1A3C90 and 0x1A3AC0 write the working camera and more: the check restores all of it)
        add(frame);
        Rewrite nodes{"Pes6Node_ScreenUpdate", "camframe", 0x001AFDD0u, &nodeScreenUpdate, false, 40000, 1500, 1024, 0, {}, &nodeScreenCycles};
        nodes.wholeRam = true; // (its callees write the nodes, the draw objects and more)
        add(nodes);
    }
}
