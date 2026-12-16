// Camera and visibility for the wide match (PES6_WIDE with PES6_OWN_TARGET). Two ways, docs/GAME_CAMERA.md §5:
//   - from the game's projection (phase 2a, PES6_WIDE_SOURCE, default): the x scale of the projection is multiplied
//     by k = 4/3 / aspect where the game builds it (0x12A110), in the pre-match and the match; the game derives its
//     culling, clipping, guard band and screen tests from it, the renderer stretches the 3D by 1/k;
//   - the older one (PES6_WIDE_SOURCE=0): the renderer widens the 4:3 projection in clip space and the game's culling
//     is patched where it is used (0x142B80 frustums, 0x143040 players' pre-test).
// Both keep a culling margin past the picture's sides (PES6_WIDE_CULL_MARGIN), on the culling only. Measuring tools:
// PES6_WIDE_CULL_LOG, PES6_WIDE_NOCULL, PES6_WIDE_*_AB.
#include "pes6_game_types.h"
#include "../game/game_types.h" // MatchPlayer, PadCursor, the ball (read by the close cameras)
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#endif
#include <iostream>
#include <string>

void gsHwSetWideSource(float k); // gs_fast_metal.mm (runtime, private header gs_hw_present.h)
int gsHwStereoMode();             // PES6_STEREO (gs_fast_metal.mm): 0 off, 1 side by side, 2 red-cyan
void gsHwSetStereo(float vs00, float vs22, float vs32, float e, float wc);
namespace pes6
{
    void installStereoview();                               // pes6_stereoview.cpp (PES6_STEREOVIEW, §10)
    bool stereoviewHeadLook(float *yaw, float *pitch);      // the phone's head pose, radians
}

// 16:9/wide culling (30/11): the margin past the picture's sides by default (PES6_WIDE_CULL_MARGIN), and the current
// culling x factor (set when the override is installed)
static constexpr float kWideCullMarginDefault = 0.15f; // (30/11: +4% player parts, +35% stadium parts, no measurable GPU cost)
static float (*s_wideCullXs)(PS2Runtime *) = nullptr;

namespace
{
    bool envOn(const char *name)
    {
        const char *e = std::getenv(name);
        return e && *e && std::strcmp(e, "0") != 0;
    }
    // the picture's factor as the renderer's (gs_fast_metal.mm pes6WideXs): 4/3 / the wide aspect (PES6_WIDE_ASPECT =
    // 16:9 default | 16:10 | auto | <w>:<h> | <ratio>; PES6_WIDE_XS overrides it)
    float wideFactor()
    {
        static const float f = [] {
            const char *e = std::getenv("PES6_WIDE_XS");
            const float xs = e ? float(std::atof(e)) : 0.0f;
            if (xs > 0.0f)
                return xs;
            const char *a = std::getenv("PES6_WIDE_ASPECT");
            double v = 16.0 / 9.0, x = 0.0, y = 0.0;
            if (a && *a)
            {
                if (std::strcmp(a, "auto") == 0)
                {
#ifdef __APPLE__ // elsewhere "auto" stays 16:9
                    const CGDirectDisplayID d = CGMainDisplayID();
                    const size_t w = CGDisplayPixelsWide(d), h = CGDisplayPixelsHigh(d);
                    if (w && h)
                        v = double(w) / double(h);
#endif
                }
                else if (std::sscanf(a, "%lf:%lf", &x, &y) == 2 && x > 0.0 && y > 0.0)
                    v = x / y;
                else if (std::atof(a) > 0.0)
                    v = std::atof(a);
            }
            v = std::min(std::max(v, 4.0 / 3.0), 3.0);
            return float((4.0 / 3.0) / v);
        }();
        return f;
    }
    // the culling margin past the picture's sides, a fraction of the half width (0 = exactly the picture)
    float wideMargin()
    {
        static const float m = [] {
            const char *e = std::getenv("PES6_WIDE_CULL_MARGIN");
            return e && *e ? std::max(0.0f, float(std::atof(e))) : kWideCullMarginDefault;
        }();
        return m;
    }
    // the wide match: PES6_WIDE with our target (the one place the renderer draws it)
    bool wideOn()
    {
        return envOn("PES6_WIDE") && envOn("PES6_OWN_TARGET");
    }
    // ... made from the game's projection (phase 2a): the default; PES6_WIDE_SOURCE=0 keeps the older way
    bool wideSourceOn()
    {
        const char *e = std::getenv("PES6_WIDE_SOURCE");
        return wideOn() && !(e && std::strcmp(e, "0") == 0);
    }
    // phase 2a: the game's projection is widened now (pre-match 9 and match 8, level 0 of the scene stack)
    bool g_wideSourceActive = false;
    // PES6_WIDE_SOURCE_AB=<vblanks> (measure): in the pre-match and the match, the projection widened at the source and
    // the older way in turn, so many vblanks each, in one run (both ways' overrides installed; "[pes6:srcab]" lines)
    uint64_t wideSourceAb()
    {
        static const uint64_t ab = std::getenv("PES6_WIDE_SOURCE_AB") ? std::strtoull(std::getenv("PES6_WIDE_SOURCE_AB"), nullptr, 10) : 0u;
        return ab;
    }
    bool wideSourceScene(uint32_t scene0)
    {
        return scene0 == 8u || scene0 == 9u;
    }
}

namespace pes6
{
    static bool resumeCulling()
    {
        const char *v = std::getenv("PES6_WIDE_CULL_RESUME");
        return v && !std::strcmp(v, "1");
    }

    void installWideCulling(PS2Runtime &runtime)
    {
        // 16:9 (PES6_WIDE=1, docs/NATIVE_PORT.md §3.8): the renderer shows 4/3 more width, but the game culls whole models
        // and parts against the 4:3 frustum. 0x142B80 (per camera) builds the cull/clip matrices from the view-to-screen
        // matrix 0x3FB1B0: x scale 2*focal/width into 0x4FDFF0 (model block 0x4FDF00 +0xF0, the "screen" frustum of the
        // model test 0x1420F0 and of the full-clipping kernels) and 0x4FE030 (the part test 0x142090 -> 0x134120,
        // vclipw on box corners). Scaling those two x entries by PES6_WIDE_XS (0.75) widens culling and clipping to
        // 16:9; the projection itself (0x4FDFD0, 0x3FB1B0) and the guard band (0x4FE010) are left as they are.
        // PES6_WIDE_CULL=0 keeps the game's 4:3 culling (to compare).
        // Only with the own target (PES6_OWN_TARGET), the one place the renderer draws 16:9.
        // From the game's projection (phase 2a) the frustums already cover the picture: only the margin is added here,
        // and the players' pre-test needs nothing (the clip matrix is widened with the projection, installWideSource).
        const bool src = wideSourceOn() && !wideSourceAb(); // (A/B: both ways, chosen per frame)
        if (wideOn() && runtime.hasFunction(0x00142B80u) && !(std::getenv("PES6_WIDE_CULL") && std::string(std::getenv("PES6_WIDE_CULL")) == "0"))
        {
            static PS2Runtime::RecompiledFunction s_cullOrig = runtime.lookupFunction(0x00142B80u);
            // the picture's factor (wideFactor) and the culling margin past its sides (wideMargin), so the in-between
            // frames, whose camera moves on from the tick's, find the models at the edges already there. From the
            // game's projection the picture's factor is in the frustums already: 1 here.
            static float s_pictureFactor = 1.0f, s_margin = 0.0f;
            s_pictureFactor = src ? 1.0f : wideFactor();
            s_margin = wideMargin();
            s_wideCullXs = [](PS2Runtime *rt) -> float {
                // PES6_WIDE_CULL_MARGIN_AB=<vblanks> (measure): the margin and none in turn ("WIDE" = with the margin)
                static const uint64_t ab = std::getenv("PES6_WIDE_CULL_MARGIN_AB") ? std::strtoull(std::getenv("PES6_WIDE_CULL_MARGIN_AB"), nullptr, 10) : 0u;
                // (the picture's factor is in the frustums already while the projection is widened at the source)
                const float proj = g_wideSourceActive ? 1.0f : s_pictureFactor;
                if (!ab)
                    return proj / (1.0f + s_margin);
                const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                const int on = int((vb / ab) % 2u == 0u);
                static int last = -1;
                if (on != last)
                {
                    std::fprintf(stderr, "[pes6:marginab] culling margin %s from vb %llu\n", on ? "WIDE" : "4:3", (unsigned long long)vb);
                    last = on;
                }
                return on ? proj / (1.0f + s_margin) : proj;
            };
            // Both JALs in 142B80 can yield. At the first one the frustums
            // have not been built yet, at the second both are already stored.
            // Apply the margin once, when this frame actually returns.
            static const bool resumeCull = resumeCulling() &&
                runtime.hasFunction(0x142B90) && runtime.hasFunction(0x142D34);
            // A rewrite replaces the entry only. Calling it for a return PC
            // would push another frame and repeat the JAL that just yielded.
            static const auto afterView = resumeCull ? runtime.lookupFunction(0x142B90) : nullptr;
            static const auto afterLog = resumeCull ? runtime.lookupFunction(0x142D34) : nullptr;
            auto buildFrustums = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                const uint32_t entry = ctx->pc;
                const bool resumed = resumeCull && (entry == 0x142B90 || entry == 0x142D34);
                const uint32_t callerSp = GPR_U32(ctx, 29) + (resumed ? 16u : 0u);
                const auto handler = resumed ? (entry == 0x142B90 ? afterView : afterLog) : s_cullOrig;
                handler(rdram, ctx, rt);
                if (resumeCull && GPR_U32(ctx, 29) != callerSp)
                    return;
                if (resumeCull && resumed)
                    std::fprintf(stderr, "[pes6:cull] resumed %x at vb%llu\n", entry,
                                 (unsigned long long)rt->eeScheduler().currentVSyncTick());
                const float xs = s_wideCullXs(rt);
                for (uint32_t a : {0x004FDFF0u, 0x004FE030u})
                {
                    float x = 0.0f;
                    std::memcpy(&x, rdram + a, 4);
                    x *= xs;
                    std::memcpy(rdram + a, &x, 4);
                }
            };
            runtime.replaceFunction(0x142B80, buildFrustums);
            if (resumeCull)
            {
                runtime.replaceFunction(0x142B90, buildFrustums);
                runtime.replaceFunction(0x142D34, buildFrustums);
            }
            const float s_proj = s_pictureFactor;
            std::cerr << "[pes6] override 0x142B80: culling frustum widened (PES6_WIDE" << (src ? " from the game's projection" : "")
                      << ", picture factor " << s_proj << ", margin " << s_margin << ", x scale " << s_proj / (1.0f + s_margin) << ")" << std::endl;
            // the players (and other skinned models) have a pre-test of their own (29/11): 0x1AFDD0 -> 0x1A6B10 hides a
            // node when 0x143040 finds its bounding box outside one plane of node+0x50 x [a1+0x1c] x view 0x3FB270 x
            // clip 0x3FB330 (|x| <= w); 0x17B2C0 then skips the model. 0x3FB330 (m00 = 2*focal/width) is built by
            // 0x12A110, lazily through the accessors 0x129B60/0x129C60 (dirty byte 0x3FB402). It is widened only
            // while 0x143040 runs: widening it for good (also read by 0x183BD8, 0x19A154, 0x19B1EC) once measured ~40% of the
            // frame rate (one pair of sessions; not reproduced on 30/11: those readers are effect-emitter tests, all culled
            // in a match either way, docs/GAME_CAMERA.md §4). Before the test the matrix is brought up to date (accessor called with the arguments kept),
            // so nothing rebuilds it inside and the exact value is put back after. PES6_WIDE_PLAYERS=0: 4:3 test.
            const char *wp = std::getenv("PES6_WIDE_PLAYERS");
            if (!src && runtime.hasFunction(0x00143040u) && runtime.hasFunction(0x00129B60u) && !(wp && std::strcmp(wp, "0") == 0))
            {
                static PS2Runtime::RecompiledFunction s_testOrig = runtime.lookupFunction(0x00143040u);
                static PS2Runtime::RecompiledFunction s_clipAcc = runtime.lookupFunction(0x00129B60u);
                runtime.replaceFunction(0x00143040u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                    if (g_wideSourceActive) // (PES6_WIDE_SOURCE_AB: the clip matrix is widened with the projection)
                    {
                        s_testOrig(rdram, ctx, rt);
                        return;
                    }
                    // PES6_WIDE_PLAYERS_AB=<vblanks> (measure): widened and 4:3 in turn, so many vblanks each, in one run
                    static const uint64_t ab = std::getenv("PES6_WIDE_PLAYERS_AB") ? std::strtoull(std::getenv("PES6_WIDE_PLAYERS_AB"), nullptr, 10) : 0u;
                    if (ab)
                    {
                        const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                        const int on = int((vb / ab) % 2u == 0u);
                        static int last = -1;
                        if (on != last)
                        {
                            std::fprintf(stderr, "[pes6:wideab] players' pre-test %s from vb %llu\n", on ? "WIDE" : "4:3", (unsigned long long)vb);
                            last = on;
                        }
                        if (!on)
                        {
                            s_testOrig(rdram, ctx, rt);
                            return;
                        }
                    }
                    if (rdram[0x003FB402u] != 0)
                    {
                        __m128i keep[4];
                        for (int k = 0; k < 4; ++k)
                            keep[k] = ctx->r[4 + k];
                        const __m128i ra = ctx->r[31];
                        const uint32_t pc = ctx->pc;
                        s_clipAcc(rdram, ctx, rt);
                        for (int k = 0; k < 4; ++k)
                            ctx->r[4 + k] = keep[k];
                        ctx->r[31] = ra;
                        ctx->pc = pc;
                    }
                    if (rdram[0x003FB402u] != 0) // (still dirty: test as the game does)
                    {
                        s_testOrig(rdram, ctx, rt);
                        return;
                    }
                    float m00 = 0.0f;
                    std::memcpy(&m00, rdram + 0x003FB330u, 4);
                    const float wide = m00 * s_wideCullXs(rt);
                    std::memcpy(rdram + 0x003FB330u, &wide, 4);
                    s_testOrig(rdram, ctx, rt);
                    std::memcpy(rdram + 0x003FB330u, &m00, 4);
                });
                std::cerr << "[pes6] override 0x143040: players' pre-test frustum (0x3FB330) widened as the culling (PES6_WIDE)" << std::endl;
            }
            // PES6_WIDE_NOCULL=1 (diagnostic): the model and part tests always say "visible" (after running, for their
            // side effects): shows whether something other than these two tests hides objects at the sides
            if (std::getenv("PES6_WIDE_NOCULL") && runtime.hasFunction(0x001420F0u) && runtime.hasFunction(0x00142090u))
            {
                static PS2Runtime::RecompiledFunction s_m = runtime.lookupFunction(0x001420F0u), s_p = runtime.lookupFunction(0x00142090u);
                runtime.replaceFunction(0x001420F0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                    s_m(rdram, ctx, rt);
                    SET_GPR_U64(ctx, 2, 0);
                });
                runtime.replaceFunction(0x00142090u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                    s_p(rdram, ctx, rt);
                    SET_GPR_U64(ctx, 2, 0);
                });
                std::cerr << "[pes6] PES6_WIDE_NOCULL: model/part culling tests disabled (diagnostic)" << std::endl;
            }
            // PES6_WIDE_CULL_LOG=1 (diagnostic): the model test 0x1420F0 run twice, with the 4:3 and the 16:9 screen x
            // scale (the draw context *(gp-0x5B74) +0xF0, copied from 0x4FDFF0 by 0x142ED0/0x1428B0), counting the
            // models the game culls at 4:3 that are in the 16:9 view
            if (std::getenv("PES6_WIDE_CULL_LOG") && runtime.hasFunction(0x001420F0u))
            {
                static PS2Runtime::RecompiledFunction s_testOrig = runtime.lookupFunction(0x001420F0u);
                runtime.replaceFunction(0x001420F0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                    static uint64_t tests = 0, cull43 = 0, cullW = 0, saved = 0, lastVb = 0;
                    uint32_t dc = 0;
                    std::memcpy(&dc, rdram + ((GPR_U32(ctx, 28) - 0x5B74u) & 0x01FFFFFFu), 4);
                    dc &= 0x01FFFFFFu;
                    float xw = 0.0f;
                    std::memcpy(&xw, rdram + dc + 0xF0u, 4);
                    const R5900Context in = *ctx;
                    const float x43 = xw / s_wideCullXs(rt);
                    std::memcpy(rdram + dc + 0xF0u, &x43, 4);
                    s_testOrig(rdram, ctx, rt);
                    const bool c43 = GPR_U32(ctx, 2) != 0u;
                    *ctx = in;
                    std::memcpy(rdram + dc + 0xF0u, &xw, 4);
                    s_testOrig(rdram, ctx, rt);
                    const bool cw = GPR_U32(ctx, 2) != 0u;
                    ++tests;
                    cull43 += c43;
                    cullW += cw;
                    saved += c43 && !cw;
                    const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                    if (vb >= lastVb + 250u)
                    {
                        std::fprintf(stderr, "[pes6:widecull] vb%llu model tests %llu: culled at 4:3 %llu, at 16:9 %llu, drawn only with 16:9 %llu\n",
                                     (unsigned long long)vb, (unsigned long long)tests, (unsigned long long)cull43,
                                     (unsigned long long)cullW, (unsigned long long)saved);
                        tests = cull43 = cullW = saved = 0;
                        lastVb = vb;
                    }
                });
            }
            // and the part test 0x142090 (-> 0x134120, the 8 box corners through ctx+0x50 = the part matrix 0x4FE030 x the
            // model's): the 4:3 run with the x of the four rows of ctx+0x50 scaled back (clip x = their x components)
            if (std::getenv("PES6_WIDE_CULL_LOG") && runtime.hasFunction(0x00142090u))
            {
                static PS2Runtime::RecompiledFunction s_partOrig = runtime.lookupFunction(0x00142090u);
                runtime.replaceFunction(0x00142090u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                    static uint64_t tests = 0, cull43 = 0, cullW = 0, saved = 0, lastVb = 0;
                    uint32_t dc = 0;
                    std::memcpy(&dc, rdram + ((GPR_U32(ctx, 28) - 0x5B74u) & 0x01FFFFFFu), 4);
                    dc &= 0x01FFFFFFu;
                    float xw[4];
                    for (int r = 0; r < 4; ++r)
                        std::memcpy(&xw[r], rdram + dc + 0x50u + 16u * r, 4);
                    const R5900Context in = *ctx;
                    for (int r = 0; r < 4; ++r)
                    {
                        const float x43 = xw[r] / s_wideCullXs(rt);
                        std::memcpy(rdram + dc + 0x50u + 16u * r, &x43, 4);
                    }
                    s_partOrig(rdram, ctx, rt);
                    const bool c43 = GPR_U32(ctx, 2) != 0u;
                    *ctx = in;
                    for (int r = 0; r < 4; ++r)
                        std::memcpy(rdram + dc + 0x50u + 16u * r, &xw[r], 4);
                    s_partOrig(rdram, ctx, rt);
                    const bool cw = GPR_U32(ctx, 2) != 0u;
                    ++tests;
                    cull43 += c43;
                    cullW += cw;
                    saved += c43 && !cw;
                    const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                    if (vb >= lastVb + 250u)
                    {
                        std::fprintf(stderr, "[pes6:widecull] vb%llu part tests %llu: culled at 4:3 %llu, at 16:9 %llu, drawn only with 16:9 %llu\n",
                                     (unsigned long long)vb, (unsigned long long)tests, (unsigned long long)cull43,
                                     (unsigned long long)cullW, (unsigned long long)saved);
                        tests = cull43 = cullW = saved = 0;
                        lastVb = vb;
                    }
                });
            }
        }
    }
}

namespace pes6
{
    void installWideSource(PS2Runtime &runtime)
    {
        // The wide picture from the game's projection (phase 2a, docs/GAME_CAMERA.md §5): after the camera builder
        // 0x12A110 the x scale of the view-screen matrices (0x3FB1B0, 0x3FB1F0), of the world-screen matrices made from
        // them (0x3FB2B0, 0x3FB2F0) and of the clip matrix (0x3FB330) is multiplied by k = 4/3 / aspect. Everything the
        // game derives from them follows by itself: the VU1 projection constants and the culling/clipping frustums of
        // 0x142B80 (2*vs00/width), the guard band, the screen positions of the nodes (player markers), the players'
        // pre-test and the effects' tests (0x3FB330), and every screen-space test of the game code (replay framing,
        // actors' +-128), because they see the same squeezed screen. The game's 512 columns then hold the whole wide
        // view, 3D squeezed by k, 2D unchanged; the renderer stretches the 3D by 1/k and keeps the 2D's 4:3 size.
        // Only in the pre-match and the match (scene 9 and 8; menus stay 4:3): the scene handler below switches it,
        // marks the camera module dirty so the matrices are rebuilt at once, and tells the renderer.
        // The culling margin (PES6_WIDE_CULL_MARGIN) is on the clip matrix here (visibility tests only) and on the
        // frustums in installWideCulling, never on the projection.
        if (!wideSourceOn() || !runtime.hasFunction(game::fn::kCameraBuild))
            return;
        static float s_k = 1.0f, s_clipK = 1.0f;
        s_k = wideFactor();
        const char *wc = std::getenv("PES6_WIDE_CULL");
        s_clipK = s_k / (wc && std::strcmp(wc, "0") == 0 ? 1.0f : 1.0f + wideMargin());
        static PS2Runtime::RecompiledFunction s_build = runtime.lookupFunction(game::fn::kCameraBuild);
        // A suspension inside the builder may precede the store of the
        // player clip matrix even if the screen projection is already valid.
        // Match only the aliases of this builder, including its loop headers.
        static constexpr uint32_t resumes[] = {
            0x12A1F0, 0x12A23C, 0x12A2EC, 0x12A32C, 0x12A3CC, 0x12A440,
            0x12A474, 0x12A4F0, 0x12A50C, 0x12A520, 0x12A5CC, 0x12A684
        };
        // The continuations must agree with each other. The entry may have
        // been replaced independently by the camera rewrite.
        static const auto resumeHandler = resumeCulling() && runtime.hasFunction(resumes[0])
            ? runtime.lookupFunction(resumes[0]) : nullptr;
        static bool resumeBuild;
        resumeBuild = resumeHandler != nullptr;
        for (auto pc : resumes)
            resumeBuild = resumeBuild && runtime.hasFunction(pc) && runtime.lookupFunction(pc) == resumeHandler;
        auto buildCamera = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            const uint32_t entry = ctx->pc;
            const bool resumed = resumeBuild && entry != game::fn::kCameraBuild;
            const uint32_t callerSp = GPR_U32(ctx, 29) + (resumed ? 0x160u : 0u);
            (resumed ? resumeHandler : s_build)(rdram, ctx, rt);
            if (!g_wideSourceActive || (resumeBuild && GPR_U32(ctx, 29) != callerSp))
                return;
            if (resumed)
                std::fprintf(stderr, "[pes6:cull] camera resumed %x at vb%llu\n", entry,
                             (unsigned long long)rt->eeScheduler().currentVSyncTick());
            using game::Mat4;
            const Mat4 view = game::guestRead<Mat4>(rdram, 0x003FB270u);
            // one view-screen matrix S and its world-screen P = view x S: P[i][0] = sum_j view[i][j] * S[j][0], so
            // scaling S[0][0] changes P[i][0] by view[i][0] * (new - old)
            for (const auto [vs, ws] : {std::pair<uint32_t, uint32_t>{0x003FB1B0u, 0x003FB2B0u}, {0x003FB1F0u, 0x003FB2F0u}})
            {
                Mat4 S = game::guestRead<Mat4>(rdram, vs), P = game::guestRead<Mat4>(rdram, ws);
                const float d = S.m[0][0] * (s_k - 1.0f);
                S.m[0][0] *= s_k;
                for (int i = 0; i < 4; ++i)
                    P.m[i][0] += view.m[i][0] * d;
                game::guestWrite(rdram, vs, S);
                game::guestWrite(rdram, ws, P);
            }
            const float m00 = game::guestRead<float>(rdram, 0x003FB330u);
            game::guestWrite(rdram, 0x003FB330u, m00 * s_clipK);
        };
        runtime.replaceFunction(game::fn::kCameraBuild, buildCamera);
        if (resumeBuild)
            for (auto pc : resumes)
                runtime.replaceFunction(pc, buildCamera);
        std::cerr << "[pes6] override 0x12A110: projection widened at the source in the pre-match and the match (PES6_WIDE, x scale "
                  << s_k << ", clip matrix " << s_clipK << ")" << std::endl;
    }

    SceneHandler wideSourceHandler()
    {
        if (!wideSourceOn())
            return nullptr;
        return [](const SceneTick &t) {
            bool on = wideSourceScene(t.st[0]);
            if (const uint64_t ab = wideSourceAb())
            {
                const bool phase = (t.vb / ab) % 2u == 0u;
                static int last = -1;
                if (on && int(phase) != last)
                {
                    std::fprintf(stderr, "[pes6:srcab] wide picture %s from vb %llu\n", phase ? "SOURCE" : "OLD", (unsigned long long)t.vb);
                    last = int(phase);
                }
                on = on && phase;
            }
            if (on == g_wideSourceActive)
                return;
            g_wideSourceActive = on;
            t.rdram[0x003FB402u] = 1; // (the camera module's dirty byte: the next getter rebuilds every matrix)
            gsHwSetWideSource(on ? wideFactor() : 0.0f);
            std::fprintf(stderr, "[pes6] vb%llu wide projection %s (scene %u)\n", (unsigned long long)t.vb, on ? "on" : "off", t.st[0]);
        };
    }
}

// =====================================================================================================================
// =====================================================================================================================
// Our match cameras (docs/GAME_CAMERA.md §7-§8): PES6_CAM=superwide|player3rd|player1st|off, or the entries 13-15 of
// the game's own camera menu (PES6_CAM_MENU, on by default; GAME_MENUS.md §11.5).
// - superwide (§7): the game's own camera keeps tracking the ball (0x204D90 -> 0x200080 -> the mode of the camera menu
//   0x592743 writes eye and target into CameraWork 0x520570, smoothed); only its output is scaled where it reaches the
//   camera module: after 0x1A3940 has handed the newest CameraWork copy to the module (matrix 0x3FB230, focal
//   0x3FB0F0, far 0x3FB110), the eye is moved away from the target (horizontal distance x PES6_CAM_DIST, height above it
//   x PES6_CAM_HEIGHT), the camera turned to look at the same target, and the focal divided by PES6_CAM_FOV.
// - player3rd / player1st (§8): close cameras. The pose is ours, made from the controlled player (pad cursor 0x592800),
//   the ball and the team's attacking direction (MatchPlayer +0x14): one pose (eye, target, focal, near) computed in
//   one place (closePose), written into the module by one function (applyPose) that also takes a per-eye offset
//   along the camera's x axis (the way to stereo, §8.6). The stick follows the view (camera quarter 0x59274A at the
//   pad commands 0x99E470, as the game's Vertical cameras do).
// CameraWork, and so the game's tracking, is never written: no feedback into the game's smoothing. Everything drawn and
// culled follows from the module (0x12A110, 0x142B80, the native layer reads 0x3FB230 / 0x4FDFD0), so culling,
// clipping, node screen positions (player marker, names) and the texture mip K follow by themselves.
// Only while the game's menu camera drives the view (0x200080 ran for this frame: kick-off, open play, the set pieces
// that keep the menu camera, and the pause, where the camera is frozen); replays, close-ups, cutscenes and the
// set-piece cameras of their own stay the game's. The stadium parts the game hides by its camera's direction stay
// shown meanwhile (0x20E3A0, PES6_CAM_STADIUM).
// =====================================================================================================================
namespace
{
    namespace game = pes6::game;
    struct V3
    {
        float x, y, z;
    };
    V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
    float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
    float len(V3 a) { return std::sqrt(dot(a, a)); }
    V3 norm(V3 a, V3 fallback)
    {
        const float l = len(a);
        return l > 1e-6f && std::isfinite(l) ? a * (1.0f / l) : fallback;
    }
    // game units -> the module's render units (-0.2 x, 0.2 y, 0.2 z), as 0x1AFDD0 converts the node positions
    V3 toRender(V3 p) { return {-0.2f * p.x, 0.2f * p.y, 0.2f * p.z}; }
    constexpr float kPi = 3.14159265f;
    float rad(float deg) { return deg * kPi / 180.0f; }

    enum CamMode : int
    {
        kModeGame = 0,
        kModeSuperwide = 1,
        kModePlayer3rd = 2,
        kModePlayer1st = 3,
    };
    const char *modeName(int m)
    {
        static const char *const n[] = {"game", "superwide", "player3rd", "player1st"};
        return m >= 0 && m <= 3 ? n[m] : "?";
    }
    // PES6_CAM value: 1..3 a mode, -1 off/game, 0 unset or unknown
    int modeFromName(const char *s)
    {
        if (!s || !*s)
            return 0;
        for (int m = 1; m <= 3; ++m)
            if (!std::strcmp(s, modeName(m)))
                return m;
        return !std::strcmp(s, "off") || !std::strcmp(s, "game") ? -1 : 0;
    }

    struct MatchCam
    {
        float dist = 1.0f, height = 1.0f, fov = 1.0f, ramp = 0.0f;
        int log = 0;
    };
    MatchCam g_cam;
    uint32_t g_camMenuSeen = 0; // ApplyWork calls left for which the menu camera (0x200080) counts as driving the view
    float g_camBlend = 0.0f;    // 0 = the game's camera, 1 = ours
    int g_camStadium = 1;       // PES6_CAM_STADIUM
    bool g_inStadium = false;   // inside 0x20E3A0 with our camera on
    uint64_t g_stadiumSkipped = 0;
    int g_gameType = -1;        // PES6_CAM_GAMETYPE (debug): the game's own camera type forced, -1 = no

    float envF(const char *name, float def, float lo, float hi)
    {
        const char *e = std::getenv(name);
        if (!e || !*e)
            return def;
        const float v = float(std::atof(e));
        return v > 0.0f ? std::min(std::max(v, lo), hi) : def;
    }
    // as envF, 0 allowed
    float envF0(const char *name, float def, float lo, float hi)
    {
        const char *e = std::getenv(name);
        if (!e || !*e)
            return def;
        return std::min(std::max(float(std::atof(e)), lo), hi);
    }

    // the module's camera (world -> view, row vectors: v = p * M, M = [R 0; t 1], the columns of R the camera's axes in
    // world coordinates) re-made from a moved eye: rotation that takes the old view direction onto the new, applied to
    // the axes (keeps the roll), then t = -eye * R'
    void scaleModuleCamera(uint8_t *rdram, float s)
    {
        using game::CameraModule;
        using game::CameraWork;
        using game::Mat4;
        const uint32_t work = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
        if ((work & 0x01FFFFFFu) < 0x00100000u)
            return;
        const game::Vec4 te = game::guestRead<game::Vec4>(rdram, work + offsetof(CameraWork, target));
        const uint32_t camAddr = game::kCameraModule + offsetof(CameraModule, camera);
        Mat4 M = game::guestRead<Mat4>(rdram, camAddr);
        V3 ax[3]; // the camera's axes in world coordinates (columns of R)
        for (int c = 0; c < 3; ++c)
            ax[c] = {M.m[0][c], M.m[1][c], M.m[2][c]};
        const V3 t{M.m[3][0], M.m[3][1], M.m[3][2]};
        // eye = -t * R^T: eye_k = -sum_c t_c * ax[c]_k
        const V3 e{-(t.x * ax[0].x + t.y * ax[1].x + t.z * ax[2].x), -(t.x * ax[0].y + t.y * ax[1].y + t.z * ax[2].y),
                   -(t.x * ax[0].z + t.y * ax[1].z + t.z * ax[2].z)};
        // CameraWork is in game units; the module (and the scene) in render units [F: module eye = this of the work eye,
        // PES6_CAM_LOG=3]
        const V3 T = toRender({te.x, te.y, te.z});
        if (g_cam.log > 1)
        {
            const game::Vec4 we = game::guestRead<game::Vec4>(rdram, work + offsetof(CameraWork, eye));
            const V3 tv{dot(T, ax[0]) + t.x, dot(T, ax[1]) + t.y, dot(T, ax[2]) + t.z};
            std::fprintf(stderr, "[pes6:matchcam] M eye %.0f %.0f %.0f (work %.0f %.0f %.0f) target in view %.1f %.1f %.1f axes x %.2f %.2f %.2f y %.2f %.2f %.2f z %.2f %.2f %.2f\n",
                         e.x, e.y, e.z, we.x, we.y, we.z, tv.x, tv.y, tv.z, ax[0].x, ax[0].y, ax[0].z, ax[1].x, ax[1].y, ax[1].z, ax[2].x, ax[2].y, ax[2].z);
        }
        const V3 d = e - T;
        const float dl = len(d);
        if (!(dl > 1.0f) || !std::isfinite(dl))
            return;
        const float kd = 1.0f + (g_cam.dist - 1.0f) * s, kh = 1.0f + (g_cam.height - 1.0f) * s; // (y is the vertical)
        const V3 d2{d.x * kd, d.y * kh, d.z * kd};
        const V3 e2 = T + d2;
        // rotation taking f = -d/|d| onto f2 = -d2/|d2| (Rodrigues)
        const V3 f = d * (-1.0f / dl), f2 = d2 * (-1.0f / len(d2));
        const V3 k = cross(f, f2);
        const float sn = len(k), cs = dot(f, f2);
        V3 nax[3] = {ax[0], ax[1], ax[2]};
        if (sn > 1e-6f)
        {
            const V3 u = k * (1.0f / sn);
            for (int c = 0; c < 3; ++c)
            {
                const V3 v = ax[c];
                nax[c] = v * cs + cross(u, v) * sn + u * (dot(u, v) * (1.0f - cs));
            }
        }
        for (int c = 0; c < 3; ++c)
        {
            M.m[0][c] = nax[c].x, M.m[1][c] = nax[c].y, M.m[2][c] = nax[c].z;
            M.m[3][c] = -dot(e2, nax[c]);
        }
        game::guestWrite(rdram, camAddr, M);
        // the far plane: as much farther as the eye moved back (the far stand stays inside)
        const uint32_t farAddr = game::kCameraModule + offsetof(CameraModule, zFar);
        const float zf = game::guestRead<float>(rdram, farAddr);
        game::guestWrite(rdram, farAddr, zf + std::max(0.0f, len(d2) - dl));
        const uint32_t focAddr = game::kCameraModule + offsetof(CameraModule, focal);
        const float foc = game::guestRead<float>(rdram, focAddr);
        game::guestWrite(rdram, focAddr, foc / (1.0f + (g_cam.fov - 1.0f) * s));
        rdram[game::kCameraModule + offsetof(CameraModule, dirty)] = 1;
    }

    // ---- the close cameras (player3rd / player1st, docs/GAME_CAMERA.md §8) -----------------------------------------
    // Game units: ~255 per metre, x along the pitch, z across, y vertical with up = negative. Angles in degrees.
    struct CloseTune
    {
        // player3rd: behind the player, looking towards the goal the team attacks
        float dist3 = 900.0f;    // PES6_CAM_P3_DIST   eye behind the player (3.5 m)
        float height3 = 430.0f;  // PES6_CAM_P3_HEIGHT eye height (1.7 m)
        float ahead3 = 1400.0f;  // PES6_CAM_P3_AHEAD  look-ahead in the attacking direction (5.5 m)
        float ball3 = 0.35f;     // PES6_CAM_P3_BALL   how much the look point is pulled towards the ball (0..1)
        float yaw3 = 35.0f;      // (the view turns at most this much off the attacking direction)
        float back3 = 2500.0f;   // (with the ball behind the player the eye backs off up to this much to keep it in view)
        float fov3 = 60.0f;      // PES6_CAM_P3_FOV    horizontal field of view in 4:3
        float lag3 = 0.30f;      // PES6_CAM_P3_LAG    smoothing time constant (s) (the fixed camera of PES6_CAM_P3_ORBIT=0)
        // player3rd orbit camera (§11.6, default): the right stick turns it around the player and zooms
        bool orbit = true;       // PES6_CAM_P3_ORBIT  =0: the fixed camera towards the goal attacked (§8.2)
        float zDist0 = 2.5f, zHigh0 = 1.6f;  // PES6_CAM_P3_ZOOM_MIN <metres behind>:<metres high> at the closest
        float zDist1 = 15.0f, zHigh1 = 8.0f; // PES6_CAM_P3_ZOOM_MAX ... at the farthest
        float zoom0 = 0.25f;     // PES6_CAM_P3_ZOOM   start zoom (0 closest .. 1 farthest; kept for the match)
        float zoomTime = 1.5f;   // PES6_CAM_P3_ZOOM_TIME seconds of full stick for the whole zoom range
        float orbitSpeed = 180.0f; // PES6_CAM_P3_ORBIT_SPEED degrees per second at full stick
        float followDelay = 1.5f;  // PES6_CAM_P3_FOLLOW_DELAY s after the right stick is released before the camera follows
        float followTurn = 0.8f;   // PES6_CAM_P3_FOLLOW_TURN time constant (s) of the follow turn
        float ballTime = 1.0f;     // PES6_CAM_P3_BALL_TIME s the ball may stay off screen before the camera turns to it (0 = never)
        // player1st: the controlled player's eyes
        float height1 = 440.0f;  // PES6_CAM_P1_HEIGHT eye height (1.73 m)
        float fwd1 = 25.0f;      // (eye in front of the body's centre)
        float head1 = 0.0f;      // PES6_CAM_P1_HEAD   the head turns towards the ball at most this much off the view's direction
                                 // (0 = never, the default since 6/12: a camera that moves by itself is hard to play, §11.5)
        float dead1 = 20.0f;     // PES6_CAM_P1_DEADBAND the view's yaw ignores body-direction changes below this (degrees)
        float turn1 = 0.4f;      // PES6_CAM_P1_TURN   time constant (s) of the view turning to a new running direction
        float rsYaw = 100.0f;    // PES6_CAM_P1_LOOK   right stick: look this far left/right (degrees; 0 = the right stick stays the game's)
        float rsPitch = 35.0f;   // PES6_CAM_P1_LOOK_PITCH right stick: look this far up/down (degrees)
        float rsLag = 0.12f;     // PES6_CAM_P1_LOOK_LAG time constant (s) of the look following the stick and springing back
        float fov1 = 75.0f;      // PES6_CAM_P1_FOV    horizontal field of view in 4:3
        float lag1 = 0.15f;      // PES6_CAM_P1_LAG    smoothing time constant of the look (s)
        float near1 = 12.0f;     // PES6_CAM_P1_NEAR   near plane, render units (12 = 60 game units, ~24 cm; the game's 50)
        // both
        float eyeOffset = 0.0f;  // PES6_CAM_EYE_OFFSET per-eye offset along the camera's x axis, game units (stereo, §8.6)
        bool stick = true;       // PES6_CAM_STICK=0: the stick stays in the game's camera frame
        bool stickPlayer = true; // first person: stick up = where the player faces (PES6_CAM_STICK=goal: towards the goal, §11.1)
        float stickSteer = 0.0f; // PES6_CAM_STICK_STEER: time constant (s) of the frame following the view while the stick is
                                 // held near "up" (steering); 0 = the frame stays as it was when the stick was pushed
    };
    // PES6_STEREOVIEW head-look in first person (§11.2): view yaw = body + f(head yaw), f = soft-limited
    // gain x (|yaw| - dead zone); pitch = head pitch x pitchGain - 8 degrees
    struct HeadTune
    {
        int mode = 1;          // PES6_HEADLOOK: 0 off (the view ignores the head), 1 comfort (default), 2 free (1:1)
        float gain = 0.5f;     // PES6_HEADLOOK_GAIN    the view turns this fraction of the head's yaw (past the dead zone)
        float dead = 5.0f;     // PES6_HEADLOOK_DEADZONE degrees of head yaw that do nothing
        float max = 45.0f;     // PES6_HEADLOOK_MAX     the view turns at most this far off the body (soft limit), degrees
        float pitch = 1.0f;    // PES6_HEADLOOK_PITCH   gain on the head's pitch
        float recenter = 0.0f; // PES6_HEADLOOK_RECENTER seconds: the head's straight-ahead drifts to where it points (0 = no)
    };
    HeadTune g_head;
    CloseTune g_close;
    struct ClosePose // the one camera pose of a close camera: everything the module needs
    {
        V3 eye, target;   // game units
        float focal;      // the module's focal (320 / tan(horizontal fov / 2), as 0x12A110's field-of-view mode)
        float zNear;      // render units, 0 = the game's
    };
    struct CloseState
    {
        bool valid = false;
        int player = -1;
        V3 eye{}, target{}; // smoothed
        V3 face{1, 0, 0};   // body direction (horizontal, unit)
        V3 prevPos{};
        uint64_t vb = 0;
        ClosePose pose{};   // the last pose (re-applied while the camera is frozen)
        int quarter = -1;   // the camera quarter to give the pad commands (-1 none)
        float baseYaw = 0;  // the attacking direction's yaw (the stick's frame is turned from it)
        float viewYaw = 0;  // first person: the view's base yaw (slow, dead band) = the stick's "up" (§11.5)
        float heading = 0;  // ... the body's slow heading it follows (the movement direction averaged over ~0.5 s)
        bool turning = false;
        int mode = 0;       // the close mode of the last pose
        float frameYaw = 0; // the left stick's "up" (first person: viewYaw; orbit: the camera's yaw)
    };
    // the player3rd orbit camera (§11.6)
    struct Orbit
    {
        bool init = false;
        float yaw = 0.0f, zoom = 0.25f; // the camera's horizontal look direction; zoom 0..1
        float rsX = 0.0f, rsY = 0.0f;   // the right stick, this tick (-1..1, right / up positive)
        double lastStick = -1e9;        // when the right stick was last used (s)
        float still = 0.0f, ballOff = 0.0f, speed = 0.0f; // seconds standing, seconds with the ball off screen, smoothed speed (units/s)
        int why = 0;                    // what the follow aims at: 0 none, 1 the run, 2 player and ball, 3 the ball off screen
        bool ballHold = false;          // turned to the ball: stay on it while it is behind the run (no hunting)
    };
    Orbit g_orb;
    double nowSeconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    CloseState g_cs;
    bool g_closeOn = false;  // a close pose is in the module this frame
    bool g_closeInstalled = false; // installMatchCamera ran its hooks
    bool g_fullClip = true;        // PES6_CAM_FULLCLIP
    uint64_t g_fullClipObjects = 0;
    uint64_t g_closeFrames = 0, g_closePoses = 0, g_quarterSet = 0, g_padCmdCalls = 0;

    constexpr uint32_t kMatchPlayers = 0x0058E5B0u, kMatchPlayerSize = 0x240u;
    constexpr uint32_t kCameraQuarter = 0x0059274Au; // u16: 0 / 0x4000 / 0x8000, the stick's frame (GAME_PLAYERS.md §4)

    float wrapAngleF(float a)
    {
        while (a > 3.14159265f)
            a -= 6.2831853f;
        while (a < -3.14159265f)
            a += 6.2831853f;
        return a;
    }
    V3 playerPos(uint8_t *rdram, int id)
    {
        const uint32_t p = kMatchPlayers + uint32_t(id % 23) * kMatchPlayerSize;
        return {game::guestRead<float>(rdram, p + offsetof(game::MatchPlayer, posX)), game::guestRead<float>(rdram, p + offsetof(game::MatchPlayer, posY)),
                game::guestRead<float>(rdram, p + offsetof(game::MatchPlayer, posZ))};
    }
    bool playerActive(uint8_t *rdram, int id)
    {
        const uint32_t info = game::guestRead<uint32_t>(rdram, kMatchPlayers + uint32_t(id % 23) * kMatchPlayerSize + 4u) & 0x01FFFFFFu;
        return info >= 0x00100000u && info < 0x01FF0000u && game::guestRead<uint32_t>(rdram, info + 0x2Cu) != 0u;
    }
    // the game's body direction +0x26 (u16, 0x10000 = a turn) as our yaw: the game's angles run against ours (world
    // angle = atan2(-dz, dx), §11.1)
    constexpr bool kBodyDirKnown = true;
    float bodyYaw(uint8_t *rdram, int id)
    {
        const uint16_t a = game::guestRead<uint16_t>(rdram, kMatchPlayers + uint32_t(id % 23) * kMatchPlayerSize + 0x26u);
        return wrapAngleF(-float(a) * (3.14159265f / 32768.0f));
    }
    bool ballPos(uint8_t *rdram, V3 &b)
    {
        const uint32_t ball = game::guestRead<uint32_t>(rdram, game::kBallPtr) & 0x01FFFFFFu;
        if (ball < 0x00100000u || ball >= 0x01FF0000u)
            return false;
        b = {game::guestRead<float>(rdram, ball + 0x10u), game::guestRead<float>(rdram, ball + 0x14u), game::guestRead<float>(rdram, ball + 0x18u)};
        return std::isfinite(b.x) && std::isfinite(b.y) && std::isfinite(b.z) && std::fabs(b.x) < 1e6f && std::fabs(b.z) < 1e6f;
    }
    // the player to follow: the first pad cursor with a player under it (as the game's Player camera 0x1FD160 picks it);
    // else (CPU against CPU) the active player nearest the ball, kept unless another is clearly nearer
    bool g_followPad = false; // the followed player is under a pad's cursor (else: nearest the ball)
    bool g_followLock = false; // ... the locked player of PES6_LOCK (§11.3)
    int followedPlayer(uint8_t *rdram, V3 ball)
    {
        g_followPad = true;
        g_followLock = false;
        if (const int l = pes6::lockFollowPlayer(rdram, ball.x, ball.z); l >= 1 && l <= 22)
        {
            g_followLock = true;
            return l;
        }
        for (int i = 0; i < 8; ++i)
        {
            const auto c = game::guestRead<game::PadCursor>(rdram, game::kPadCursors + uint32_t(i) * sizeof(game::PadCursor));
            if (c.pad != 0xFFu && c.pad != 8u && c.player >= 1u && c.player <= 22u)
                return c.player;
        }
        g_followPad = false;
        int best = -1;
        float bestD = 1e30f, curD = 1e30f;
        for (int id = 1; id <= 22; ++id)
        {
            if (!playerActive(rdram, id))
                continue;
            const V3 d = playerPos(rdram, id) - ball;
            const float dd = d.x * d.x + d.z * d.z;
            if (id == g_cs.player)
                curD = dd;
            if (dd < bestD)
                bestD = dd, best = id;
        }
        if (g_cs.player >= 1 && curD < 1e29f && std::sqrt(curD) < std::sqrt(bestD) + 300.0f)
            return g_cs.player;
        return best;
    }
    float yawOf(V3 d) { return std::atan2(d.z, d.x); }
    V3 dirOf(float yaw) { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }
    float wrapAngle(float a)
    {
        while (a > kPi)
            a -= 2.0f * kPi;
        while (a < -kPi)
            a += 2.0f * kPi;
        return a;
    }
    float focalOf(float hfovDeg) { return 320.0f / std::tan(rad(std::min(std::max(hfovDeg, 20.0f), 120.0f)) * 0.5f); }

    // The one place where a close camera's pose is made (eye, target, focal, near). dt = seconds since the last pose.
    bool closePose(uint8_t *rdram, int mode, float dt, ClosePose &out)
    {
        V3 B;
        if (!ballPos(rdram, B))
            return false;
        const int id = followedPlayer(rdram, B);
        if (id < 1)
            return false;
        const V3 P = playerPos(rdram, id);
        if (!std::isfinite(P.x) || !std::isfinite(P.z) || std::fabs(P.x) > 1e6f || std::fabs(P.z) > 1e6f)
            return false;
        const int16_t gd = game::guestRead<int16_t>(rdram, kMatchPlayers + uint32_t(id % 23) * kMatchPlayerSize + offsetof(game::MatchPlayer, goalDirection));
        const V3 base{gd < 0 ? -1.0f : 1.0f, 0.0f, 0.0f}; // the attacking direction of the player's team
        const bool reset = !g_cs.valid || g_cs.player != id;
        if (reset)
        {
            // facing the attack; in a set piece (a taker's view) towards a point 27 m out from the goal attacked, so a
            // throw-in or corner taker looks into the pitch (the kick-off: the same as the attack)
            g_cs.face = base;
            if (rdram[0x00591F24u] != 0u)
                g_cs.face = norm(V3{base.x * 7000.0f - P.x, 0.0f, -P.z}, base);
            else if (kBodyDirKnown) // (open play, e.g. a player switch: the new player's own body direction)
                g_cs.face = dirOf(bodyYaw(rdram, id));
            g_cs.prevPos = P;
            g_cs.viewYaw = g_cs.heading = yawOf(g_cs.face);
            g_cs.turning = false;
        }
        // the body's direction: from its movement (kept while it stands)
        {
            V3 mv = P - g_cs.prevPos;
            mv.y = 0.0f;
            const float ml = len(mv);
            if (dt > 0.0f && ml < 400.0f) // (the orbit camera's "standing" test, units/s smoothed 0.3 s)
                g_orb.speed += (ml / dt - g_orb.speed) * (1.0f - std::exp(-dt / 0.3f));
            if (ml > 3.0f && ml < 400.0f)
            {
                const float a = 1.0f - std::exp(-dt / 0.12f);
                g_cs.face = norm(g_cs.face + (mv * (1.0f / ml) - g_cs.face) * a, g_cs.face);
            }
            g_cs.prevPos = P;
            // first person: the view's base yaw follows the body with a dead band and hysteresis: wobble below dead1
            // (dribbling, animation, small corrections) leaves it still; past it, it turns all the way to the new running
            // direction with time constant turn1, then rests again (§11.5)
            g_cs.heading = wrapAngle(g_cs.heading + wrapAngle(yawOf(g_cs.face) - g_cs.heading) * (1.0f - std::exp(-dt / 0.5f)));
            const float e = wrapAngle(g_cs.heading - g_cs.viewYaw);
            if (!g_cs.turning && std::fabs(e) > rad(g_close.dead1))
                g_cs.turning = true;
            if (g_cs.turning)
            {
                g_cs.viewYaw = wrapAngle(g_cs.viewYaw + e * (1.0f - std::exp(-dt / std::max(g_close.turn1, 0.01f))));
                if (std::fabs(e) < rad(2.0f))
                    g_cs.turning = false;
            }
        }
        V3 toBall = B - P;
        toBall.y = 0.0f;
        g_cs.frameYaw = g_cs.viewYaw;
        V3 eye, target;
        float lag;
        if (mode == kModePlayer3rd && g_close.orbit)
        {
            // the orbit camera (§11.6): the right stick turns it (X) and zooms (Y, distance and height on one curve);
            // idle for followDelay, it eases behind the run (the calm heading of §11.5), towards player and ball when
            // standing, towards the ball when it was off screen for ballTime
            if (!g_orb.init)
                g_orb.init = true, g_orb.zoom = g_close.zoom0, g_orb.yaw = yawOf(g_cs.face);
            if (reset) // (a switch or a cut back to ours: behind the new player, the zoom kept)
                g_orb.yaw = yawOf(g_cs.face), g_orb.lastStick = -1e9, g_orb.still = g_orb.ballOff = 0.0f, g_orb.ballHold = false;
            const double now = nowSeconds();
            const float sx = g_orb.rsX, sy = g_orb.rsY;
            if (std::fabs(sx) > 0.05f || std::fabs(sy) > 0.05f)
                g_orb.lastStick = now, g_orb.ballHold = false;
            g_orb.yaw = wrapAngle(g_orb.yaw + sx * rad(g_close.orbitSpeed) * dt);
            g_orb.zoom = std::min(1.0f, std::max(0.0f, g_orb.zoom - sy * dt / std::max(g_close.zoomTime, 0.1f)));
            const float zc = g_orb.zoom;
            const float dist = (g_close.zDist0 + (g_close.zDist1 - g_close.zDist0) * zc) * 255.0f;
            const float high = (g_close.zHigh0 + (g_close.zHigh1 - g_close.zHigh0) * zc) * 255.0f;
            // the ball on screen? (horizontal angle from the camera's look direction, against half the field of view)
            const V3 eyeNow = P - dirOf(g_orb.yaw) * dist;
            const float ballAng = std::fabs(wrapAngle(yawOf(B - eyeNow) - g_orb.yaw));
            const bool ballOff = ballAng > rad(g_close.fov3 * 0.5f * 1.1f);
            g_orb.ballOff = ballOff ? g_orb.ballOff + dt : 0.0f;
            g_orb.still = g_orb.speed < 150.0f ? g_orb.still + dt : 0.0f;
            g_orb.why = 0;
            if (now - g_orb.lastStick > g_close.followDelay)
            {
                float want = g_orb.yaw;
                const float bd = len(toBall);
                if (g_orb.ballHold && std::fabs(wrapAngle(yawOf(toBall) - g_cs.viewYaw)) < rad(100.0f))
                    g_orb.ballHold = false; // (the ball is ahead of the run again: the run rule keeps it in the picture)
                if (g_close.ballTime > 0.0f && bd > 100.0f && (g_orb.ballHold || g_orb.ballOff > g_close.ballTime))
                    want = yawOf(toBall), g_orb.why = 3, g_orb.ballHold = true;
                else if (g_orb.still > 0.5f && bd > 300.0f)
                    want = yawOf(toBall), g_orb.why = 2; // (behind the player towards the ball: both in frame)
                else if (g_orb.still <= 0.5f)
                {
                    // the calm, dead-banded running heading, turned just enough to keep the ball inside the picture when
                    // it is in front (no hunting between the run and the ball)
                    want = g_cs.viewYaw, g_orb.why = 1;
                    const float lim = rad(g_close.fov3 * 0.4f), by = yawOf(B - eyeNow), d = wrapAngle(by - want);
                    if (bd > 300.0f && std::fabs(d) > lim && std::fabs(d) < rad(100.0f))
                        want = wrapAngle(by - std::copysign(lim, d));
                }
                g_orb.yaw = wrapAngle(g_orb.yaw + wrapAngle(want - g_orb.yaw) * (1.0f - std::exp(-dt / std::max(g_close.followTurn, 0.05f))));
            }
            const V3 dir = dirOf(g_orb.yaw);
            eye = P - dir * dist;
            eye.y = P.y - high;
            // look point ahead of the player, pulled towards the ball (at most 4 m)
            V3 pull = toBall * 0.25f;
            const float pl = len(pull);
            if (pl > 1000.0f)
                pull = pull * (1000.0f / pl);
            target = P + dir * (0.25f * dist + 150.0f) + pull;
            target.y = -120.0f;
            lag = 0.08f;
            out.focal = focalOf(g_close.fov3);
            out.zNear = 0.0f;
            g_cs.frameYaw = g_orb.yaw;
        }
        else if (mode == kModePlayer3rd)
        {
            // look point ahead of the player, pulled towards the ball; the view turns at most yaw3 off the attacking
            // direction; with the ball behind the player the eye backs off (and rises) to keep it in front
            const V3 A = P + base * g_close.ahead3 + toBall * g_close.ball3;
            const float baseYaw = yawOf(base);
            const float dy = std::min(std::max(wrapAngle(yawOf(A - P) - baseYaw), -rad(g_close.yaw3)), rad(g_close.yaw3));
            const V3 dir = dirOf(baseYaw + dy);
            const float extra = std::min(std::max(-dot(toBall, dir), 0.0f), g_close.back3);
            eye = P - dir * (g_close.dist3 + extra);
            eye.y = -(g_close.height3 + extra * 0.3f);
            target = P + dir * g_close.ahead3 + toBall * (g_close.ball3 * 0.5f);
            target.y = -120.0f;
            lag = g_close.lag3;
            out.focal = focalOf(g_close.fov3);
            out.zNear = 0.0f;
        }
        else
        {
            // the eyes: on the view's base yaw (calm, §11.5), slightly down; with head1 > 0 the head also turns towards the
            // ball (at most head1) and looks at it when it can
            const float fy = g_cs.viewYaw;
            const float by = yawOf(toBall), bd = len(toBall);
            const float turn = wrapAngle(by - fy);
            const bool sees = g_close.head1 > 0.0f && bd > 60.0f && std::fabs(turn) <= rad(g_close.head1 + 30.0f);
            const float yaw = fy + (bd > 60.0f ? std::min(std::max(turn, -rad(g_close.head1)), rad(g_close.head1)) : 0.0f);
            eye = P + dirOf(fy) * g_close.fwd1;
            eye.y = P.y - g_close.height1; // (P.y: ~0 on the ground; a jump lifts the eyes)
            float pitch = -rad(8.0f);
            if (sees)
                pitch = std::min(std::max(0.8f * std::atan2(-(B.y - eye.y), std::max(bd, 100.0f)), -rad(28.0f)), rad(20.0f));
            const V3 d = dirOf(yaw);
            target = eye + V3{d.x * std::cos(pitch), -std::sin(pitch), d.z * std::cos(pitch)} * 1500.0f;
            lag = g_close.lag1;
            out.focal = focalOf(g_close.fov1);
            out.zNear = g_close.near1;
        }
        if (reset)
        {
            g_cs.eye = eye;
            g_cs.target = target;
        }
        else
        {
            const float a = 1.0f - std::exp(-dt / std::max(lag, 0.01f));
            // first person: the eyes stay on the body (only the look is smoothed)
            g_cs.eye = mode == kModePlayer1st ? eye : g_cs.eye + (eye - g_cs.eye) * a;
            g_cs.target = g_cs.target + (target - g_cs.target) * a;
        }
        g_cs.valid = true;
        g_cs.player = id;
        out.eye = g_cs.eye;
        out.target = g_cs.target;
        // the stick's frame: the attacking axis, so stick up = towards the goal the team attacks, stable when a first-person
        // view turns (0 = towards +x, 0x8000 = towards -x [F: runs st1/st2], §8.3)
        g_cs.quarter = base.x > 0.0f ? 0x0000 : 0x8000;
        g_cs.baseYaw = yawOf(base);
        g_cs.mode = mode;
        return true;
    }

    // First person, looking around (§10, §11.2, §11.5): the view = the base yaw (g_cs.viewYaw, the stick's "up") turned by
    // the right stick (g_rs*, taken from the pad in stickFrame, springing back when released) plus the viewer's head pose
    // (PES6_STEREOVIEW, comfort mapping PES6_HEADLOOK_*); pitch -8 degrees plus both. The running frame never sees these.
    float g_headCentre = 0.0f; // PES6_HEADLOOK_RECENTER: the head yaw taken as straight ahead
    float g_headYawLog = 0.0f, g_viewOffLog = 0.0f; // (PES6_CAM_LOG: the last head yaw and the view's offset from the base)
    float g_rsWantYaw = 0.0f, g_rsWantPitch = 0.0f; // the right stick's look (radians, + = left / up), per tick
    float g_rsYaw = 0.0f, g_rsPitch = 0.0f;         // ... smoothed (the spring)
    void headLook(ClosePose &pose)
    {
        static double last = 0.0;
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const float dt = last > 0.0 ? float(std::min(0.2, now - last)) : 0.0f;
        last = now;
        const float k = 1.0f - std::exp(-dt / std::max(g_close.rsLag, 0.01f));
        g_rsYaw += (g_rsWantYaw - g_rsYaw) * k;
        g_rsPitch += (g_rsWantPitch - g_rsPitch) * k;
        float hy = 0.0f, hp = 0.0f, vy = 0.0f, vp = 0.0f;
        const bool head = g_head.mode != 0 && pes6::stereoviewHeadLook(&hy, &hp);
        if (head)
        {
            if (g_head.recenter > 0.0f)
            {
                g_headCentre += wrapAngle(hy - g_headCentre) * (1.0f - std::exp(-dt / g_head.recenter));
                g_headCentre = wrapAngle(g_headCentre);
                hy = wrapAngle(hy - g_headCentre);
            }
            vy = hy;
            vp = hp;
            if (g_head.mode == 1)
            {
                const float a = std::max(0.0f, std::fabs(hy) - rad(g_head.dead)) * g_head.gain, m = rad(g_head.max);
                vy = std::copysign(m > 0.0f ? m * std::tanh(a / m) : 0.0f, hy); // (soft limit: no wall at the end)
                vp = hp * g_head.pitch;
            }
        }
        g_headYawLog = hy;
        const float offY = vy + g_rsYaw, offP = vp + g_rsPitch;
        g_viewOffLog = offY;
        // with the automatic look at the ball (PES6_CAM_P1_HEAD > 0) and nothing turning the view: closePose's look
        if (!head && g_close.head1 > 0.0f && std::fabs(offY) < 1e-3f && std::fabs(offP) < 1e-3f)
            return;
        const V3 d = pose.target - pose.eye;
        const float yaw = g_cs.viewYaw - offY; // (yaw grows towards the screen's right [F: probe sv_probe, runs sv_k0/sv_k40, §10])
        const float pitch = std::min(std::max(offP - rad(8.0f), -rad(80.0f)), rad(80.0f));
        const V3 f = dirOf(yaw);
        pose.target = pose.eye + V3{f.x * std::cos(pitch), -std::sin(pitch), f.z * std::cos(pitch)} * std::max(len(d), 100.0f);
    }

    // ---- first person: the stick in the player's frame (§11.1) -------------------------------------------------------
    constexpr uint32_t kStickMove = 0x00CB6390u, kStickOther = 0x00CB6370u, kStickOctants = 0x00CAA2E0u;
    constexpr int kStickSign = -1;           // the stick angle turns against our yaw (world angle = atan2(-dz, dx)) [F: run st1]
    constexpr uint16_t kStickUp = 0x4000u;   // the raw angle of stick up (right = 0) [F: run st1]
    struct StickFrame
    {
        bool active = false; // the stick is held: the frame is latched
        float yaw = 0.0f;    // the frame's yaw (game x/z, yawOf)
        int neutral = 0, player = -1;
        uint64_t vb = 0, turned = 0;
    };
    StickFrame g_sf;
    void turnStick(uint8_t *rdram, uint32_t a, int du)
    {
        if (rdram[a + 2u] == 0u)
            return;
        const uint16_t ang = uint16_t(game::guestRead<uint16_t>(rdram, a) + du);
        game::guestWrite<uint16_t>(rdram, a, ang);
        rdram[a + 3u] = uint8_t(game::guestRead<uint32_t>(rdram, kStickOctants + 4u * (((uint32_t(ang) + 0x1000u) >> 13) & 7u)));
    }
    // the virtual pad's direction bits (0xCB62B0 + 0x18*pad: +0 pressed this tick, +8 held) [F: run dp1]
    constexpr uint32_t kVirtualPads = 0x00CB62B0u;
    constexpr uint32_t kDpadUp = 0x10u, kDpadRight = 0x20u, kDpadDown = 0x40u, kDpadLeft = 0x80u, kDpadAll = 0xF0u;
    void stickFrame(uint8_t *rdram, uint64_t vb)
    {
        static const int log = std::getenv("PES6_CAM_STICK_LOG") ? std::atoi(std::getenv("PES6_CAM_STICK_LOG")) : 0;
        const float dt = g_sf.vb && vb > g_sf.vb ? std::min(0.2f, float(vb - g_sf.vb) / 50.0f) : 0.02f;
        g_sf.vb = vb;
        int pad = -1;
        const bool orbit3 = g_cs.mode == kModePlayer3rd && g_close.orbit;
        g_orb.rsX = g_orb.rsY = 0.0f;
        if (g_closeOn && (g_cs.mode == kModePlayer1st || orbit3) && g_cs.valid)
            for (int i = 0; i < 8 && pad < 0; ++i)
            {
                const auto c = game::guestRead<game::PadCursor>(rdram, game::kPadCursors + uint32_t(i) * sizeof(game::PadCursor));
                if (c.pad < 8u && c.player == g_cs.player)
                    pad = c.pad;
            }
        if (pad < 0)
        {
            g_sf.active = false;
            g_rsWantYaw = g_rsWantPitch = 0.0f;
            return;
        }
        const uint32_t mv = kStickMove + 4u * uint32_t(pad), ot = kStickOther + 4u * uint32_t(pad), vp = kVirtualPads + 0x18u * uint32_t(pad);
        if (log)
        {
            static uint32_t lastKey = ~0u;
            const uint32_t key = game::guestRead<uint32_t>(rdram, vp + 8u) ^ game::guestRead<uint32_t>(rdram, mv) ^ (game::guestRead<uint32_t>(rdram, ot) << 1);
            if (key != lastKey || (log > 1 && vb % 10u == 0u))
                std::fprintf(stderr, "[pes6:stick] vb%llu pad %d player %d raw: pressed %08x held %08x left %04x/%u/%02x right %04x/%u/%02x body +26 %04x +28 %04x face %.0f view %.0f frame %.0f%s\n",
                             (unsigned long long)vb, pad, g_cs.player, game::guestRead<uint32_t>(rdram, vp), game::guestRead<uint32_t>(rdram, vp + 8u),
                             game::guestRead<uint16_t>(rdram, mv), rdram[mv + 2u], rdram[mv + 3u], game::guestRead<uint16_t>(rdram, ot), rdram[ot + 2u], rdram[ot + 3u],
                             game::guestRead<uint16_t>(rdram, kMatchPlayers + uint32_t(g_cs.player % 23) * kMatchPlayerSize + 0x26u),
                             game::guestRead<uint16_t>(rdram, kMatchPlayers + uint32_t(g_cs.player % 23) * kMatchPlayerSize + 0x28u), yawOf(g_cs.face) * 57.2958f,
                             g_cs.viewYaw * 57.2958f, g_sf.yaw * 57.2958f, g_sf.active ? " latched" : "");
            lastKey = key;
        }
        // the right stick looks around (§11.5): taken from the pad before the game reads it (the game would take it as a
        // second direction, 0xA70990), springing back when released (headLook)
        if (orbit3 || g_close.rsYaw > 0.0f)
        {
            const float s = std::min(1.0f, float(rdram[ot + 2u]) / 8.0f), a = float(game::guestRead<uint16_t>(rdram, ot)) * (kPi / 32768.0f);
            if (orbit3) // (player3rd: X orbits, Y zooms, §11.6)
                g_orb.rsX = std::cos(a) * s, g_orb.rsY = std::sin(a) * s;
            else
            {
                g_rsWantYaw = -std::cos(a) * s * rad(g_close.rsYaw); // (right = 0: look right = negative, the head's convention)
                g_rsWantPitch = std::sin(a) * s * rad(g_close.rsPitch); // (up = 0x4000: look up)
            }
            game::guestWrite<uint16_t>(rdram, ot, 0);
            rdram[ot + 2u] = 0;
            rdram[ot + 3u] = 0;
        }
        if (!g_close.stickPlayer || rdram[0x00591F24u] != 0u) // (set pieces: the attacking axis, the game's aiming)
        {
            g_sf.active = false;
            return;
        }
        // the d-pad / keyboard arrows as the left stick, so they turn the same way: with the stick at rest, the held
        // direction bits become a full stick push (angle, strength 8, octant byte) and are taken off the virtual pad
        const uint32_t held = game::guestRead<uint32_t>(rdram, vp + 8u) & kDpadAll;
        if (held && rdram[mv + 2u] == 0u)
        {
            const int x = ((held & kDpadRight) ? 1 : 0) - ((held & kDpadLeft) ? 1 : 0), y = ((held & kDpadUp) ? 1 : 0) - ((held & kDpadDown) ? 1 : 0);
            if (x || y)
            {
                const uint16_t ang = uint16_t(std::lround(std::atan2(float(y), float(x)) * (32768.0f / kPi)));
                game::guestWrite<uint16_t>(rdram, mv, ang);
                rdram[mv + 2u] = 8;
                rdram[mv + 3u] = uint8_t(game::guestRead<uint32_t>(rdram, kStickOctants + 4u * (((uint32_t(ang) + 0x1000u) >> 13) & 7u)));
                game::guestWrite<uint32_t>(rdram, vp, game::guestRead<uint32_t>(rdram, vp) & ~kDpadAll);
                game::guestWrite<uint32_t>(rdram, vp + 8u, game::guestRead<uint32_t>(rdram, vp + 8u) & ~kDpadAll);
            }
        }
        const uint16_t raw = game::guestRead<uint16_t>(rdram, mv);
        // the view's base yaw (without the head or the right stick), snapped to the 8 pitch directions: the game runs a
        // player in 45-degree steps of the pitch [F: run dr4, frame 68 -> ran at 42], so "up" = the one nearest the view
        // (the view then settles on it); the stick's own angle still adds its fine part
        const float viewYaw = std::round(g_cs.frameYaw / (kPi / 4.0f)) * (kPi / 4.0f);
        if (g_sf.player != g_cs.player)
            g_sf.active = false, g_sf.player = g_cs.player;
        if (rdram[mv + 2u] == 0u)
        {
            if (++g_sf.neutral > 5) // (0.1 s at rest: a flick through the centre keeps the frame)
                g_sf.active = false;
        }
        else
        {
            g_sf.neutral = 0;
            if (!g_sf.active)
                g_sf.active = true, g_sf.yaw = viewYaw;
            else if (g_close.stickSteer > 0.0f && std::abs(int16_t(uint16_t(raw - kStickUp))) < 0x1555) // (within 30 deg of up: steering)
                g_sf.yaw = wrapAngle(g_sf.yaw + wrapAngle(viewYaw - g_sf.yaw) * (1.0f - std::exp(-dt / g_close.stickSteer)));
        }
        if (!g_sf.active)
            g_sf.yaw = viewYaw;
        const int du = int(std::lround(float(kStickSign) * wrapAngle(g_sf.yaw - g_cs.baseYaw) * (32768.0f / kPi)));
        turnStick(rdram, mv, du);
        if (!orbit3 && g_close.rsYaw <= 0.0f)
            turnStick(rdram, ot, du);
    }

    // Writes a pose into the camera module. The game's own matrix gives the axis conventions: the rotation that takes the
    // game's view frame (forward, up, right) onto ours is applied to its axes, so handedness and screen axes stay the
    // game's. eyeOffset (game units) moves the eye along the camera's x axis: one call per eye for stereo (§8.6).
    bool applyPose(uint8_t *rdram, const ClosePose &pose, float eyeOffset)
    {
        using game::CameraModule;
        using game::CameraWork;
        using game::Mat4;
        const uint32_t work = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
        if ((work & 0x01FFFFFFu) < 0x00100000u)
            return false;
        const game::Vec4 te = game::guestRead<game::Vec4>(rdram, work + offsetof(CameraWork, target));
        const uint32_t camAddr = game::kCameraModule + offsetof(CameraModule, camera);
        Mat4 M = game::guestRead<Mat4>(rdram, camAddr);
        V3 ax[3];
        for (int c = 0; c < 3; ++c)
            ax[c] = {M.m[0][c], M.m[1][c], M.m[2][c]};
        const V3 t{M.m[3][0], M.m[3][1], M.m[3][2]};
        const V3 eo{-(t.x * ax[0].x + t.y * ax[1].x + t.z * ax[2].x), -(t.x * ax[0].y + t.y * ax[1].y + t.z * ax[2].y),
                    -(t.x * ax[0].z + t.y * ax[1].z + t.z * ax[2].z)};
        const V3 up{0.0f, -1.0f, 0.0f}; // (render y = 0.2 game y: up is negative)
        const V3 fO = norm(toRender({te.x, te.y, te.z}) - eo, V3{0, 0, 0});
        if (len(fO) < 0.5f || std::fabs(dot(fO, up)) > 0.99f)
            return false;
        const V3 uO = norm(up - fO * dot(up, fO), up), rO = cross(fO, uO);
        V3 eN = toRender(pose.eye);
        const V3 fN = norm(toRender(pose.target) - eN, V3{0, 0, 0});
        if (len(fN) < 0.5f || std::fabs(dot(fN, up)) > 0.995f)
            return false;
        const V3 uN = norm(up - fN * dot(up, fN), up), rN = cross(fN, uN);
        V3 nax[3];
        for (int c = 0; c < 3; ++c)
        {
            const V3 v = ax[c];
            nax[c] = fN * dot(v, fO) + uN * dot(v, uO) + rN * dot(v, rO);
        }
        if (eyeOffset != 0.0f)
            eN = eN + norm(nax[0], rN) * (0.2f * eyeOffset);
        for (int c = 0; c < 3; ++c)
        {
            M.m[0][c] = nax[c].x, M.m[1][c] = nax[c].y, M.m[2][c] = nax[c].z;
            M.m[3][c] = -dot(eN, nax[c]);
        }
        game::guestWrite(rdram, camAddr, M);
        game::guestWrite(rdram, game::kCameraModule + offsetof(CameraModule, focal), pose.focal);
        if (pose.zNear > 0.0f)
            game::guestWrite(rdram, game::kCameraModule + offsetof(CameraModule, zNear), pose.zNear);
        rdram[game::kCameraModule + offsetof(CameraModule, dirty)] = 1;
        return true;
    }
}

// =====================================================================================================================
// Our cameras in the game's own camera menu (PES6_CAM_MENU, on by default; docs/GAME_MENUS.md §11.5). The pause menu's
// "Camera Type" screen (main 0x26A230, unit 0x2684E0) edits a working copy: type 0x3AE97A (row of the label table
// 0x3AB440, 13 rows), tailing camera 0x3AE97B, panning angle 0x3AE97C, dirty 0x3AE97D; the screen object is *0x3AE9D0
// (+0x20 the cursor row). The copy is loaded from the live camera (0x592743/44/50) on open, from the option block on
// discard (0x269680) and at kick-off (0x26C310); CROSS (0x269840) writes it into the option block (Pes6OptionData
// +0x304 +5/+6/+7, saved with the option file); while the screen is open the in-match overlay copies it into the live
// camera at each change (preview, training_free.ovl 0x8F9EBC, then 0x272370(3)).
// The extra entries are the values 13 "Super wide", 14 "Close behind", 15 "First person" in the working copy only,
// between "Wide" (3) and "Bird's-eye" (4): never left in the option block or the live camera, where they are 2 "Normal
// Long"; which of ours the confirmed choice is is a host value in a small file of ours (PES6_CAM_MENU_FILE, default
// <the card's folder>/../pes6_camera.txt), never in the game's save. The label is the game's own text with our words.
// One of ours is on while the live camera is 2 and the working copy is 13-15.
// A guest function wrapped here can come back to its wrapper unfinished (a call inside it that waits, e.g. a heap
// lock in 0x1DF820, unwinds to the scheduler and the rest runs later): so the wrappers only act on entry, and what has
// to happen "after" a function is done on entry of the next call it makes, found by its return address.
// =====================================================================================================================
namespace
{
    constexpr uint32_t kCamType = 0x00592743u;    // the live camera type (copied at kick-off, preview in the pause)
    constexpr uint32_t kMenuType = 0x003AE97Au;   // the camera screen's working copy of the type
    constexpr uint32_t kMenuObj = 0x003AE9D0u;    // the camera screen's object, +0x20 cursor row
    constexpr uint32_t kAngleFlags = 0x003AB410u; // per type: 1 = the panning angle applies (13 bytes + 3 of padding)
    constexpr uint32_t kMenuBusy = 0x005EFDB0u;   // != 0: the screens' handlers do nothing (0x308400)
    constexpr uint8_t kOurFirst = 13, kOurLast = 15; // ours in the working copy (one past the game's rows): mode = value - 12
    constexpr uint8_t kSwBase = 2;                // what the game stores for them: "Normal Long"
    constexpr uint8_t kWide = 3, kBirdsEye = 4;   // the rows around them
    constexpr uint32_t kWideId = 0x000E000Au;     // "Wide" (string table 0xE, the camera screen's)
    // return addresses of the calls that mark "the function has got this far"
    constexpr uint32_t kRaRedrawOpen = 0x0026A854u, kRaRedrawRestore = 0x002696D8u, kRaRedrawChange = 0x00269430u,
                       kRaRedrawCancel = 0x002697FCu, kRaApplyKickoff = 0x0026C488u,
                       kRaLabel = 0x00269F18u, kRaSubLabel = 0x00269F34u, kRaTextSet = 0x00C74FF8u;
    int g_camForced = 0;      // PES6_CAM: 1..3 a mode forced, -1 off/game, 0 = the menu decides
    bool g_swMenu = false;    // the menu entries are installed
    int g_swStored = 0;       // the confirmed choice: 0 the game's, 1..3 ours (with the option block's type = kSwBase)
    std::string g_swFile;     // where it is kept
    int g_swOpenAs = -1, g_swRestoreAs = -1; // armed by the open / the discard, used by their redraw: the mode to show
    int g_swChange = 0;       // armed by a step on the type row: +1/-1 (the game steps; ours are put in at the redraw)
    uint8_t g_swChangeFrom = 0;
    int g_swChangeTo = -1;    // armed by a step between two of ours: the value to show
    int g_swCancelKeep = -1;  // armed by TRIANGLE: the working copy to put back once the game has compared
    bool g_swText = false;    // armed by the label's lookup for one of ours: the next text set of the label
    int g_swLastMode = -1;

    bool isOurs(uint8_t t) { return t >= kOurFirst && t <= kOurLast; }
    uint8_t &menuType(uint8_t *rdram) { return rdram[kMenuType]; }
    bool menuBusy(uint8_t *rdram) { return game::guestRead<uint32_t>(rdram, kMenuBusy) != 0u; }
    uint32_t optionBlock(uint8_t *rdram)
    {
        const uint32_t base = game::guestRead<uint32_t>(rdram, 0x00530C40u); // Pes6OptionData (0x223BE0), block +0x304
        return (base & 0x01FFFFFFu) >= 0x00100000u ? ((base + 0x304u) & 0x01FFFFFFu) : 0u;
    }
    uint64_t vbOf(PS2Runtime *rt) { return rt->eeScheduler().currentVSyncTick(); }

    // which of our cameras is on now (kModeGame = none)
    int activeMode(uint8_t *rdram, PS2Runtime *rt)
    {
        int m = kModeGame;
        if (g_camForced > 0)
            m = g_camForced;
        else if (g_camForced == 0 && g_swMenu && rdram[kCamType] == kSwBase && isOurs(menuType(rdram)))
            m = menuType(rdram) - 12;
        if (m != g_swLastMode)
        {
            std::fprintf(stderr, "[pes6:cammenu] vb%llu camera %s (camera type %u, menu %u, match state %u, forced %d)\n",
                         (unsigned long long)vbOf(rt), modeName(m), rdram[kCamType], menuType(rdram), rdram[0x00592730u], g_camForced);
            g_swLastMode = m;
        }
        return m;
    }

    void swSave(PS2Runtime *rt, int mode)
    {
        if (mode == g_swStored)
            return;
        g_swStored = mode;
        if (!g_swFile.empty())
            if (FILE *f = std::fopen(g_swFile.c_str(), "w"))
            {
                // (superwide= for the binaries before 6/12, which read only that line)
                std::fprintf(f, "superwide=%d\nmode=%s\n", mode == kModeSuperwide ? 1 : 0, modeName(mode));
                std::fclose(f);
            }
        std::fprintf(stderr, "[pes6:cammenu] vb%llu choice saved: %s (%s)\n", (unsigned long long)vbOf(rt), modeName(mode),
                     g_swFile.empty() ? "no file" : g_swFile.c_str());
    }

    using Fn = PS2Runtime::RecompiledFunction;
    Fn s_open, s_redraw, s_change, s_confirm, s_cancel, s_restore, s_setter, s_apply3, s_strGet, s_textSet, s_dialogPoll, s_close;

    void installCameraMenu(PS2Runtime &runtime)
    {
        const uint32_t fns[] = {0x0026A230u, 0x00269DF0u, 0x002691E0u, 0x00269840u, 0x00269720u, 0x00269680u,
                                0x00269900u, 0x00272370u, 0x001F08B0u, 0x001DF820u, 0x00269600u, 0x00269960u};
        for (uint32_t a : fns)
            if (!runtime.hasFunction(a))
                return;
        g_swMenu = true;
        if (const char *f = std::getenv("PES6_CAM_MENU_FILE"); f && *f)
            g_swFile = f;
        else if (const char *mc = std::getenv("PS2X_MC_ROOT"); mc && *mc)
        {
            std::string d(mc);
            while (d.size() > 1 && d.back() == '/')
                d.pop_back();
            const size_t slash = d.rfind('/');
            g_swFile = (slash == std::string::npos ? std::string(".") : d.substr(0, slash)) + "/pes6_camera.txt";
        }
        if (!g_swFile.empty())
            if (FILE *f = std::fopen(g_swFile.c_str(), "r"))
            {
                char line[128];
                while (std::fgets(line, sizeof(line), f))
                {
                    int v = 0;
                    char name[64] = {};
                    if (std::sscanf(line, "mode=%63s", name) == 1)
                        g_swStored = std::max(0, modeFromName(name));
                    else if (std::sscanf(line, "superwide=%d", &v) == 1 && v == 1 && g_swStored == 0)
                        g_swStored = kModeSuperwide;
                }
                std::fclose(f);
            }
        s_open = runtime.lookupFunction(0x0026A230u);
        s_redraw = runtime.lookupFunction(0x00269DF0u);
        s_change = runtime.lookupFunction(0x002691E0u);
        s_confirm = runtime.lookupFunction(0x00269840u);
        s_cancel = runtime.lookupFunction(0x00269720u);
        s_restore = runtime.lookupFunction(0x00269680u);
        s_setter = runtime.lookupFunction(0x00269900u);
        s_apply3 = runtime.lookupFunction(0x00272370u);
        s_strGet = runtime.lookupFunction(0x001F08B0u);
        s_textSet = runtime.lookupFunction(0x001DF820u);
        s_dialogPoll = runtime.lookupFunction(0x00269600u);
        s_close = runtime.lookupFunction(0x00269960u);

        // the screen opens: the working copy = the live camera (2 while one of ours is on); the panning-angle flag of
        // row 13 (a padding byte after the 13 of the game) = that of 2; 14/15 keep 0 (the angle does not apply)
        runtime.replaceFunction(0x0026A230u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_swOpenAs = activeMode(rdram, rt);
            rdram[kAngleFlags + kOurFirst] = rdram[kAngleFlags + kSwBase];
            s_open(rdram, ctx, rt);
        });
        // discard (the "Settings will not be applied" dialog's yes): the working copy = the option block
        runtime.replaceFunction(0x00269680u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_swRestoreAs = g_swStored;
            g_swCancelKeep = -1;
            s_restore(rdram, ctx, rt);
        });
        // the value is drawn: after a load, 2 is one of ours again if it was; a step lands on ours; TRIANGLE's copy goes
        // back once compared
        runtime.replaceFunction(0x00269DF0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const uint32_t ra = GPR_U32(ctx, 31);
            if (ra == kRaRedrawOpen && g_swOpenAs >= 0)
            {
                if (g_swOpenAs > 0 && t == kSwBase)
                    t = uint8_t(12 + g_swOpenAs);
                std::fprintf(stderr, "[pes6:cammenu] vb%llu camera screen opened: %u%s%s\n", (unsigned long long)vbOf(rt), t,
                             isOurs(t) ? " " : "", isOurs(t) ? modeName(t - 12) : "");
                g_swOpenAs = -1;
            }
            else if (ra == kRaRedrawRestore && g_swRestoreAs >= 0)
            {
                if (g_swRestoreAs > 0 && t == kSwBase)
                    t = uint8_t(12 + g_swRestoreAs);
                g_swRestoreAs = -1;
            }
            else if (ra == kRaRedrawChange && (g_swChange || g_swChangeTo >= 0))
            {
                // ours sit between Wide and Bird's-eye: 3 -> 13 -> 14 -> 15 -> 4 (or what the game steps to from Wide)
                const uint8_t from = g_swChangeFrom;
                if (g_swChangeTo >= 0)
                    t = uint8_t(g_swChangeTo);
                else if (from == kWide && g_swChange > 0)
                    t = kOurFirst;
                else if (from > kWide && from <= 12 && g_swChange < 0 && t == kWide)
                    t = kOurLast;
                g_swChange = 0;
                g_swChangeTo = -1;
            }
            else if (ra == kRaRedrawCancel && g_swCancelKeep >= 0)
            {
                t = uint8_t(g_swCancelKeep);
                g_swCancelKeep = -1;
            }
            g_swText = false;
            s_redraw(rdram, ctx, rt);
        });
        // our rows' words (0x3AB440[13..15] are other data, not string ids): "Wide" for the lookups, then the text set
        // below writes our label
        runtime.replaceFunction(0x001F08B0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            const uint32_t ra = GPR_U32(ctx, 31);
            if ((ra == kRaLabel || ra == kRaSubLabel) && isOurs(menuType(rdram)))
            {
                SET_GPR_U32(ctx, 4, kWideId);
                if (ra == kRaLabel)
                    g_swText = true;
            }
            s_strGet(rdram, ctx, rt);
        });
        // the label's text set (0xC74FA0 -> 0x1DF820, which copies it): the composed label in the buffer (a local of
        // 0x269DF0, "Wide" or "Wide Wide" from our lookups) becomes ours
        runtime.replaceFunction(0x001DF820u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (g_swText && GPR_U32(ctx, 31) == kRaTextSet)
            {
                g_swText = false;
                const uint32_t a1 = GPR_U32(ctx, 5) & 0x01FFFFFFu, sp = GPR_U32(ctx, 29) & 0x01FFFFFFu;
                static const char *const kText[] = {"Super wide", "Close behind", "First person"};
                const uint8_t t = menuType(rdram);
                if (isOurs(t) && a1 >= sp && a1 + 64u < sp + 0x100u)
                {
                    const char *str = reinterpret_cast<const char *>(rdram + a1);
                    const size_t n = strnlen(str, 63);
                    const char *half = static_cast<const char *>(std::memchr(str, ' ', n));
                    // (one word, or the two halves the same word: the lookups above were ours)
                    if (!half || (size_t(half - str) * 2 + 1 == n && std::strncmp(str, half + 1, size_t(half - str)) == 0))
                        std::memcpy(rdram + a1, kText[t - kOurFirst], std::strlen(kText[t - kOurFirst]) + 1);
                }
            }
            s_textSet(rdram, ctx, rt);
        });
        // left/right on a row (a0 = -1/+1). From ours: between two of ours the game steps from Wide (any step: sound,
        // redraw) and the redraw puts the next of ours; out of ours the game steps from Wide (right of 15) or from
        // Bird's-eye (left of 13, to Wide)
        runtime.replaceFunction(0x002691E0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const int dir = GPR_S32(ctx, 4) > 0 ? 1 : -1;
            const bool row0 = game::guestRead<int32_t>(rdram, game::guestRead<uint32_t>(rdram, kMenuObj) + 0x20u) == 0;
            g_swChange = 0;
            g_swChangeTo = -1;
            if (row0 && !menuBusy(rdram))
            {
                if (isOurs(t))
                {
                    const int next = t + dir;
                    if (isOurs(uint8_t(next)))
                        g_swChangeTo = next, t = kWide;
                    else
                        t = dir > 0 ? kWide : kBirdsEye;
                }
                else
                    g_swChange = dir, g_swChangeFrom = t;
            }
            s_change(rdram, ctx, rt);
        });
        // CROSS: the working copy goes into the option block (ours as 2: the game reads and stores it before any call
        // that could wait), the choice into our file
        runtime.replaceFunction(0x00269840u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            if (menuBusy(rdram))
            {
                s_confirm(rdram, ctx, rt);
                return;
            }
            const uint8_t ours = isOurs(t) ? t : 0;
            if (ours)
                t = kSwBase;
            swSave(rt, ours ? ours - 12 : 0);
            s_confirm(rdram, ctx, rt);
            if (ours && t == kSwBase)
                t = ours;
        });
        // TRIANGLE: the game asks before discarding only if the working copy differs from the option block; with ours
        // stored as 2, the stored one of ours is no change and 2 (or another of ours) is one. The copy goes back where
        // the game has compared: at the dialog's CROSS (0x269600), the redraw before it closes or the screen's end
        runtime.replaceFunction(0x00269720u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const uint32_t blk = optionBlock(rdram);
            g_swCancelKeep = -1;
            if (!menuBusy(rdram) && blk && rdram[blk + 5u] == kSwBase && (isOurs(t) || (t == kSwBase && g_swStored > 0)))
            {
                g_swCancelKeep = t;
                const bool same = isOurs(t) && t - 12 == g_swStored;
                t = same ? kSwBase : kWide; // (kWide: any value that differs from the block's 2)
            }
            s_cancel(rdram, ctx, rt);
        });
        // the dialog's "No" (0x269600; "Yes" is 0x269680, the discard above) and, in any case, the screen's end
        // (0x269960)
        runtime.replaceFunction(0x00269600u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (g_swCancelKeep >= 0)
                menuType(rdram) = uint8_t(g_swCancelKeep), g_swCancelKeep = -1;
            s_dialogPoll(rdram, ctx, rt);
        });
        runtime.replaceFunction(0x00269960u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (g_swCancelKeep >= 0)
                menuType(rdram) = uint8_t(g_swCancelKeep), g_swCancelKeep = -1;
            s_close(rdram, ctx, rt);
        });
        // 0x269900(type): the option block and the working copy = type (in-match overlay: a reset to the live camera);
        // a leaf but for 0x2211C0
        runtime.replaceFunction(0x00269900u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            const uint8_t ours = isOurs(menuType(rdram)) && (GPR_U32(ctx, 4) & 0xFFu) == kSwBase ? menuType(rdram) : 0;
            s_setter(rdram, ctx, rt);
            if (ours && menuType(rdram) == kSwBase)
                menuType(rdram) = ours;
        });
        // 0x272370(3) after the preview's copy (ours are never a live type) and after the kick-off's (0x26C310: the
        // option block's 2 is ours again if one of ours was chosen)
        runtime.replaceFunction(0x00272370u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (isOurs(rdram[kCamType]))
                rdram[kCamType] = kSwBase;
            if (GPR_U32(ctx, 31) == kRaApplyKickoff)
            {
                const uint32_t blk = optionBlock(rdram);
                if (g_swStored > 0 && blk && rdram[blk + 5u] == kSwBase && rdram[kCamType] == kSwBase && menuType(rdram) == kSwBase)
                    menuType(rdram) = uint8_t(12 + g_swStored);
                std::fprintf(stderr, "[pes6:cammenu] vb%llu kick-off: camera type %u, menu %u, stored choice %s\n",
                             (unsigned long long)vbOf(rt), rdram[kCamType], menuType(rdram), modeName(g_swStored));
            }
            s_apply3(rdram, ctx, rt);
        });
        std::fprintf(stderr, "[pes6] camera menu: entries \"Super wide\", \"Close behind\", \"First person\" (PES6_CAM_MENU; stored choice %s, file %s%s%s)\n",
                     modeName(g_swStored), g_swFile.empty() ? "none" : g_swFile.c_str(), g_camForced > 0 ? "; PES6_CAM forces " : "",
                     g_camForced > 0 ? modeName(g_camForced) : "");
    }
}

// =====================================================================================================================
// PES6_STEREO=sbs|anaglyph (docs/GAME_CAMERA.md §9): the renderer makes the two eye views from our target's colour and
// depth (gs_fast_metal.mm, own_tstereo_fs); this side gives it, per frame, the scene projection (0x4FDFD0 vs00/vs32,
// 0x4FDFE0 vs22, read after 0x142B80 builds them for the scene camera, from 0x142A60 in the match), the half eye distance and the
// convergence depth (render units = 0.2 game units). Convergence (zero parallax, PES6_STEREO_CONV metres): close cameras
// 4.5 m behind the player / 4 m in first person (the controlled player sits about at the screen), other cameras (the
// game's, superwide) the camera's target. Depth: infinity PES6_STEREO_DEPTH % of the picture's width behind the screen
// (2) whatever the camera, or a real eye distance with PES6_STEREO_IPD (metres).
// =====================================================================================================================
namespace
{
    float g_stereoIpd = 0.0f, g_stereoConv = 0.0f, g_stereoDepth = 2.0f;
    uint64_t g_stereoPushes = 0;
    void stereoPush(uint8_t *rdram)
    {
        const game::Vec4 k28 = game::guestRead<game::Vec4>(rdram, 0x004FDFD0u), k29 = game::guestRead<game::Vec4>(rdram, 0x004FDFE0u);
        constexpr float kUnit = 255.0f * 0.2f; // render units per metre
        float wc = 0.0f;
        if (g_closeOn)
        {
            const bool first = g_swLastMode == kModePlayer1st || g_camForced == kModePlayer1st;
            wc = (g_stereoConv > 0.0f ? g_stereoConv : first ? 4.0f : 4.5f) * kUnit;
        }
        else
        {
            // the module's eye to the game camera's target
            const uint32_t work = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
            if ((work & 0x01FFFFFFu) < 0x00100000u)
                return;
            const game::Vec4 te = game::guestRead<game::Vec4>(rdram, work + offsetof(game::CameraWork, target));
            const game::Mat4 M = game::guestRead<game::Mat4>(rdram, game::kCameraModule + offsetof(game::CameraModule, camera));
            V3 ax[3];
            for (int c = 0; c < 3; ++c)
                ax[c] = {M.m[0][c], M.m[1][c], M.m[2][c]};
            const V3 t{M.m[3][0], M.m[3][1], M.m[3][2]};
            const V3 eo{-(t.x * ax[0].x + t.y * ax[1].x + t.z * ax[2].x), -(t.x * ax[0].y + t.y * ax[1].y + t.z * ax[2].y),
                        -(t.x * ax[0].z + t.y * ax[1].z + t.z * ax[2].z)};
            wc = g_stereoConv > 0.0f ? g_stereoConv * kUnit : len(toRender({te.x, te.y, te.z}) - eo);
        }
        // the half eye distance: a real one (PES6_STEREO_IPD, metres: orthostereo, for a headset whose field of view
        // matches the camera's), else the one that puts infinity PES6_STEREO_DEPTH % of the picture's width behind the
        // screen (each eye moves e: the separation at infinity is 2 * vs00 * e / (512 * Wc) of the width): any camera alike
        float e = g_stereoIpd > 0.0f ? 0.5f * g_stereoIpd * kUnit : 0.5f * g_stereoDepth / 100.0f * 512.0f * wc / std::max(k28.x, 1.0f);
        if (!(wc > 1.0f) || !std::isfinite(wc))
            return;
        gsHwSetStereo(k28.x, k29.z, k28.z, e, wc);
        if (g_cam.log && (g_stereoPushes++ % 1000u) == 0u)
            std::fprintf(stderr, "[pes6:stereo] vs00 %.1f vs22 %.1f vs32 %.1f e %.2f Wc %.1f (render units, %s)\n", k28.x, k29.z, k28.z, e, wc,
                         g_closeOn ? "close camera" : "game camera");
    }
    void installStereo(PS2Runtime &runtime)
    {
        if (!gsHwStereoMode() || !runtime.hasFunction(0x00142B80u))
            return;
        g_stereoIpd = envF0("PES6_STEREO_IPD", 0.0f, 0.0f, 2.0f);
        g_stereoConv = envF0("PES6_STEREO_CONV", 0.0f, 0.0f, 500.0f);
        g_stereoDepth = envF("PES6_STEREO_DEPTH", 2.0f, 0.1f, 10.0f);
        static PS2Runtime::RecompiledFunction s_proj = runtime.lookupFunction(0x00142B80u);
        runtime.replaceFunction(0x00142B80u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            // (the scene's camera: from 0x142A60, ra 0x142A8C, in the match [F: run st_dbg]; 0x17B010 the other caller)
            const uint32_t ra = GPR_U32(ctx, 31);
            const bool scene = ra == 0x00142A8Cu || ra == 0x0017B03Cu;
            s_proj(rdram, ctx, rt);
            if (scene)
                stereoPush(rdram);
        });
        std::fprintf(stderr, "[pes6] PES6_STEREO: %s, convergence %s\n",
                     g_stereoIpd > 0.0f ? ("eye distance " + std::to_string(g_stereoIpd) + " m").c_str() : ("infinity " + std::to_string(g_stereoDepth) + "% of the width behind the screen").c_str(),
                     g_stereoConv > 0.0f ? (std::to_string(g_stereoConv) + " m").c_str() : "4.5/4 m (close cameras), the camera's target (others)");
    }
}

namespace pes6
{
    void installMatchCamera(PS2Runtime &runtime)
    {
        // Precedence (docs/GAME_CAMERA.md §8.5): PES6_CAM=superwide|player3rd|player1st forces that camera in every
        // match (the menu entries are there but do not change it); PES6_CAM=off keeps the game's camera and adds no
        // entries; unset: the game's camera menu decides (entries on unless PES6_CAM_MENU=0)
        installStereo(runtime); // PES6_STEREO (any camera; §9)
        pes6::installStereoview(); // PES6_STEREOVIEW (§10)
        const char *mode = std::getenv("PES6_CAM");
        g_camForced = modeFromName(mode);
        if (mode && *mode && g_camForced == 0)
            std::fprintf(stderr, "[pes6] PES6_CAM=%s: unknown, ignored (superwide | player3rd | player1st | off)\n", mode);
        const char *menuEnv = std::getenv("PES6_CAM_MENU");
        const bool menu = g_camForced != -1 && !(menuEnv && std::strcmp(menuEnv, "0") == 0);
        if (const char *g = std::getenv("PES6_CAM_GAMETYPE"); g && *g)
            g_gameType = std::min(std::max(std::atoi(g), 0), 12);
        if ((g_camForced <= 0 && !menu && g_gameType < 0) || !runtime.hasFunction(0x001A3940u) || !runtime.hasFunction(0x00200080u))
            return;
        if (menu)
            installCameraMenu(runtime); // our entries in the game's own camera menu (GAME_MENUS.md §11.5)
        // recommended values (docs/GAME_CAMERA.md §7); each 1 = the game's
        g_cam.dist = envF("PES6_CAM_DIST", 1.1f, 0.5f, 3.0f);
        g_cam.height = envF("PES6_CAM_HEIGHT", 1.25f, 0.5f, 4.0f);
        g_cam.fov = envF("PES6_CAM_FOV", 1.4f, 0.5f, 3.0f);
        g_cam.ramp = envF("PES6_CAM_RAMP", 12.0f, 1.0f, 500.0f);
        g_cam.log = std::getenv("PES6_CAM_LOG") ? std::atoi(std::getenv("PES6_CAM_LOG")) : 0;
        // the close cameras (§8)
        g_close.dist3 = envF("PES6_CAM_P3_DIST", g_close.dist3, 100.0f, 6000.0f);
        g_close.height3 = envF("PES6_CAM_P3_HEIGHT", g_close.height3, 50.0f, 6000.0f);
        g_close.ahead3 = envF0("PES6_CAM_P3_AHEAD", g_close.ahead3, 0.0f, 8000.0f);
        g_close.ball3 = envF0("PES6_CAM_P3_BALL", g_close.ball3, 0.0f, 1.0f);
        g_close.fov3 = envF("PES6_CAM_P3_FOV", g_close.fov3, 20.0f, 120.0f);
        g_close.lag3 = envF0("PES6_CAM_P3_LAG", g_close.lag3, 0.0f, 3.0f);
        g_close.height1 = envF("PES6_CAM_P1_HEIGHT", g_close.height1, 50.0f, 2000.0f);
        g_close.head1 = envF0("PES6_CAM_P1_HEAD", g_close.head1, 0.0f, 120.0f);
        g_close.fov1 = envF("PES6_CAM_P1_FOV", g_close.fov1, 20.0f, 120.0f);
        g_close.lag1 = envF0("PES6_CAM_P1_LAG", g_close.lag1, 0.0f, 3.0f);
        g_close.near1 = envF("PES6_CAM_P1_NEAR", g_close.near1, 1.0f, 200.0f);
        g_close.dead1 = envF0("PES6_CAM_P1_DEADBAND", g_close.dead1, 0.0f, 90.0f);
        g_close.orbit = !(std::getenv("PES6_CAM_P3_ORBIT") && std::strcmp(std::getenv("PES6_CAM_P3_ORBIT"), "0") == 0);
        if (const char *z = std::getenv("PES6_CAM_P3_ZOOM_MIN"))
            std::sscanf(z, "%f:%f", &g_close.zDist0, &g_close.zHigh0);
        if (const char *z = std::getenv("PES6_CAM_P3_ZOOM_MAX"))
            std::sscanf(z, "%f:%f", &g_close.zDist1, &g_close.zHigh1);
        g_close.zDist0 = std::min(std::max(g_close.zDist0, 0.5f), 60.0f), g_close.zDist1 = std::min(std::max(g_close.zDist1, g_close.zDist0), 80.0f);
        g_close.zHigh0 = std::min(std::max(g_close.zHigh0, 0.3f), 40.0f), g_close.zHigh1 = std::min(std::max(g_close.zHigh1, 0.3f), 60.0f);
        g_close.zoom0 = envF0("PES6_CAM_P3_ZOOM", g_close.zoom0, 0.0f, 1.0f);
        g_close.zoomTime = envF("PES6_CAM_P3_ZOOM_TIME", g_close.zoomTime, 0.1f, 20.0f);
        g_close.orbitSpeed = envF("PES6_CAM_P3_ORBIT_SPEED", g_close.orbitSpeed, 10.0f, 1000.0f);
        g_close.followDelay = envF0("PES6_CAM_P3_FOLLOW_DELAY", g_close.followDelay, 0.0f, 60.0f);
        g_close.followTurn = envF0("PES6_CAM_P3_FOLLOW_TURN", g_close.followTurn, 0.0f, 10.0f);
        g_close.ballTime = envF0("PES6_CAM_P3_BALL_TIME", g_close.ballTime, 0.0f, 60.0f);
        g_close.turn1 = envF0("PES6_CAM_P1_TURN", g_close.turn1, 0.0f, 5.0f);
        g_close.rsYaw = envF0("PES6_CAM_P1_LOOK", g_close.rsYaw, 0.0f, 170.0f);
        g_close.rsPitch = envF0("PES6_CAM_P1_LOOK_PITCH", g_close.rsPitch, 0.0f, 80.0f);
        g_close.rsLag = envF0("PES6_CAM_P1_LOOK_LAG", g_close.rsLag, 0.0f, 2.0f);
        g_close.eyeOffset = envF0("PES6_CAM_EYE_OFFSET", 0.0f, -200.0f, 200.0f);
        g_close.stick = !(std::getenv("PES6_CAM_STICK") && std::strcmp(std::getenv("PES6_CAM_STICK"), "0") == 0);
        g_close.stickPlayer = !(std::getenv("PES6_CAM_STICK") && std::strcmp(std::getenv("PES6_CAM_STICK"), "goal") == 0);
        g_close.stickSteer = envF0("PES6_CAM_STICK_STEER", g_close.stickSteer, 0.0f, 10.0f);
        // head-look (§11.2): PES6_HEADLOOK=comfort (default) | free | off, then the fine switches
        if (const char *h = std::getenv("PES6_HEADLOOK"); h && *h)
            g_head.mode = !std::strcmp(h, "off") || !std::strcmp(h, "0") ? 0 : !std::strcmp(h, "free") ? 2 : 1;
        g_head.gain = envF0("PES6_HEADLOOK_GAIN", g_head.gain, 0.0f, 2.0f);
        g_head.dead = envF0("PES6_HEADLOOK_DEADZONE", g_head.dead, 0.0f, 45.0f);
        g_head.max = envF0("PES6_HEADLOOK_MAX", g_head.max, 0.0f, 180.0f);
        g_head.pitch = envF0("PES6_HEADLOOK_PITCH", g_head.pitch, 0.0f, 2.0f);
        g_head.recenter = envF0("PES6_HEADLOOK_RECENTER", g_head.recenter, 0.0f, 600.0f);
        g_closeInstalled = true;
        static PS2Runtime::RecompiledFunction s_menuCam = runtime.lookupFunction(0x00200080u);
        runtime.replaceFunction(0x00200080u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_camMenuSeen = 2;
            if (g_gameType >= 0)
                rdram[kCamType] = uint8_t(g_gameType); // (debug: the game's own camera type)
            else if (isOurs(rdram[kCamType]))
                rdram[kCamType] = kSwBase; // (never a type of the game: 0x1FDF00 jumps through a table of 13)
            s_menuCam(rdram, ctx, rt);
        });
        static PS2Runtime::RecompiledFunction s_apply = runtime.lookupFunction(0x001A3940u);
        runtime.replaceFunction(0x001A3940u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            s_apply(rdram, ctx, rt);
            if (game::guestRead<uint32_t>(rdram, game::kCameraEnabled) == 0u)
                return;
            const bool menu = g_camMenuSeen > 0;
            if (g_camMenuSeen)
                --g_camMenuSeen;
            // the newest CameraWork copy: eye, target, focal; unchanged since the last call = the camera is frozen (the
            // pause menu: 0x200080 does not run but the view is still the menu camera's)
            static float lastView[7] = {};
            float view[7];
            {
                const uint32_t w = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
                std::memcpy(view, rdram + ((w + offsetof(game::CameraWork, eye)) & 0x01FFFFFFu), 12);
                std::memcpy(view + 3, rdram + ((w + offsetof(game::CameraWork, target)) & 0x01FFFFFFu), 12);
                std::memcpy(view + 6, rdram + ((w + offsetof(game::CameraWork, focal)) & 0x01FFFFFFu), 4);
            }
            const bool frozen = std::memcmp(view, lastView, sizeof(view)) == 0;
            std::memcpy(lastView, view, sizeof(view));
            if (g_swMenu)
                if (const uint32_t blk = optionBlock(rdram); blk && isOurs(rdram[blk + 5u]))
                    rdram[blk + 5u] = kSwBase; // (never expected: ours are not types of the game's save)
            const int mode = activeMode(rdram, rt);
            const bool close = mode == kModePlayer3rd || mode == kModePlayer1st;
            if (mode == kModeGame)
                g_camBlend = 0.0f; // (the menu's choice is the game's, or PES6_CAM=off)
            else if (!menu && !frozen)
                g_camBlend = 0.0f; // (the game cuts to another camera: cut with it)
            else if (menu)
                g_camBlend = close ? 1.0f : std::min(1.0f, g_camBlend + 1.0f / g_cam.ramp); // (close: a cut, no ramp)
            if (g_cam.log)
            {
                static int lastKey = -1;
                const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                const int key = int(menu) | int(frozen) << 25 | rdram[0x00592730u] << 1 | rdram[0x00592742u] << 9 | rdram[0x00592743u] << 17 | mode << 26;
                if (key != lastKey)
                {
                    const uint32_t work = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
                    const auto eye = game::guestRead<game::Vec4>(rdram, work + offsetof(game::CameraWork, eye));
                    const auto tgt = game::guestRead<game::Vec4>(rdram, work + offsetof(game::CameraWork, target));
                    std::fprintf(stderr, "[pes6:matchcam] vb%llu %s menu camera %d frozen %d state %u sub %u mode %u zoom %u quarter 0x%04x blend %.2f focal %.1f eye %.0f %.0f %.0f target %.0f %.0f %.0f stadium hides skipped %llu\n",
                                 (unsigned long long)vb, modeName(mode), int(menu), int(frozen), rdram[0x00592730u], rdram[0x00592742u], rdram[0x00592743u],
                                 rdram[0x00592744u], game::guestRead<uint16_t>(rdram, kCameraQuarter), g_camBlend, game::guestRead<float>(rdram, work + 8u),
                                 eye.x, eye.y, eye.z, tgt.x, tgt.y, tgt.z, (unsigned long long)g_stadiumSkipped);
                    lastKey = key;
                }
            }
            g_closeOn = false;
            if (g_camBlend <= 0.0f)
            {
                g_cs.valid = false; // (a cut back to ours starts from the instant pose)
                return;
            }
            if (!close)
            {
                scaleModuleCamera(rdram, g_camBlend);
                return;
            }
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            if (!frozen || !g_cs.valid)
            {
                const float dt = g_cs.valid ? std::min(0.2f, float(vb - g_cs.vb) / 50.0f) : 0.0f;
                ClosePose pose;
                if (!closePose(rdram, mode, dt, pose))
                {
                    g_camBlend = 0.0f; // (no ball or player: the game's camera)
                    g_cs.valid = false;
                    return;
                }
                g_cs.pose = pose;
                g_cs.vb = vb;
                ++g_closePoses;
            }
            ClosePose pose = g_cs.pose;
            if (mode == kModePlayer1st)
                headLook(pose); // (the right stick and the phone's head pose turn the look, §10, §11.5)
            g_closeOn = applyPose(rdram, pose, g_close.eyeOffset);
            if (!g_closeOn)
                g_camBlend = 0.0f;
            ++g_closeFrames;
            if (g_cam.log && (g_closeFrames % (g_cam.log > 2 ? 25u : 250u)) == 1u)
            {
                for (int i = 0; i < 8 && g_cam.log == 2; ++i)
                {
                    const auto c = game::guestRead<game::PadCursor>(rdram, game::kPadCursors + uint32_t(i) * sizeof(game::PadCursor));
                    std::fprintf(stderr, "[pes6:closecam]   cursor %d: pad %u team %u mode %u player %u (pad commands calls %llu)\n", i, c.pad, c.team, c.mode, c.player,
                                 (unsigned long long)g_padCmdCalls);
                }
                const ClosePose &p = g_cs.pose;
                std::fprintf(stderr, "[pes6:closecam] vb%llu %s player %d (%s) eye %.0f %.0f %.0f target %.0f %.0f %.0f focal %.0f near %.0f quarter %d (set %llu) frames %llu poses %llu full-clip objects %llu view base %.0f head %.1f view offset %.1f orbit yaw %.0f zoom %.2f follow %d ball off %.1f\n",
                             (unsigned long long)vb, modeName(mode), g_cs.player, g_followLock ? "locked" : g_followPad ? "pad cursor" : "nearest the ball", p.eye.x, p.eye.y, p.eye.z, p.target.x, p.target.y, p.target.z, p.focal,
                             p.zNear, g_cs.quarter, (unsigned long long)g_quarterSet, (unsigned long long)g_closeFrames, (unsigned long long)g_closePoses, (unsigned long long)g_fullClipObjects,
                             g_cs.viewYaw * 57.2958f, g_headYawLog * 57.2958f, g_viewOffLog * 57.2958f, g_orb.yaw * 57.2958f, g_orb.zoom, g_orb.why, g_orb.ballOff);
            }
        });
        // Full clipping for the stadium's objects under a close camera (GAME_CAMERA.md §8.4). The stadium/pitch objects
        // are drawn by 0x182620: an object with the flag bit 0 of +0x50 sets the full-clipping byte 0x4FDFBD (0x141C40)
        // before its draw (0x142EC0), so its parts get the clipping kernel 0x140; the others keep the byte at 0 (each
        // draw ends with 0x141C30 clearing it) and get 0xD0, which drops a triangle with a vertex out of the guard band
        // or behind the eye: fine for the game's far cameras, black wedges of pitch under a low eye. While a close pose
        // is on, the byte is set on entry of 0x182620, so every object takes the clipping kernel (on the GPU: the z-plane
        // test of the native skin path, the host, then PES6_NATIVE_ZCLIP); 0x141C30 clears it after the draw as usual.
        // PES6_CAM_FULLCLIP=0: as the game.
        g_fullClip = !(std::getenv("PES6_CAM_FULLCLIP") && std::strcmp(std::getenv("PES6_CAM_FULLCLIP"), "0") == 0);
        if (g_fullClip && runtime.hasFunction(0x00182620u))
        {
            static PS2Runtime::RecompiledFunction s_objDraw = runtime.lookupFunction(0x00182620u);
            runtime.replaceFunction(0x00182620u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                if (g_closeOn)
                {
                    rdram[0x004FDFBDu] = 1;
                    ++g_fullClipObjects;
                }
                s_objDraw(rdram, ctx, rt);
            });
        }
        // The stadium's parts are switched on and off per frame by where the game's camera looks (0x20E3A0, registered
        // with 0x1A58D0 and called by 0x1A3C90; per stadium): after 0x181C90 has made all 27 groups visible
        // (*0x51FF38, 96 bytes each, +81 visible), 0x181FE0(group, 0) hides groups and 0x181F20(group, part, 0) parts,
        // by the signs of the view direction (0x1A5100, 0x1A4F00) and the eye's x (0x1A55B0): the stands the game's
        // narrow camera cannot see [F: missing far side at the goal ends with our camera]. PES6_CAM_STADIUM: 0 = as
        // the game, 1 (default) = while our camera is on those hides are skipped.
        g_camStadium = std::getenv("PES6_CAM_STADIUM") ? std::atoi(std::getenv("PES6_CAM_STADIUM")) : 1;
        if (g_camStadium && runtime.hasFunction(0x0020E3A0u) && runtime.hasFunction(0x00181FE0u) && runtime.hasFunction(0x00181F20u))
        {
            static PS2Runtime::RecompiledFunction s_stadium = runtime.lookupFunction(0x0020E3A0u);
            static PS2Runtime::RecompiledFunction s_group = runtime.lookupFunction(0x00181FE0u);
            static PS2Runtime::RecompiledFunction s_part = runtime.lookupFunction(0x00181F20u);
            runtime.replaceFunction(0x0020E3A0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                g_inStadium = g_camBlend > 0.0f;
                s_stadium(rdram, ctx, rt);
                g_inStadium = false;
            });
            runtime.replaceFunction(0x00181FE0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                if (g_inStadium && GPR_U32(ctx, 5) == 0u)
                {
                    ++g_stadiumSkipped;
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
                s_group(rdram, ctx, rt);
            });
            runtime.replaceFunction(0x00181F20u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                if (g_inStadium && GPR_U32(ctx, 6) == 0u)
                {
                    ++g_stadiumSkipped;
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
                s_part(rdram, ctx, rt);
            });
        }
        std::fprintf(stderr, "[pes6] override 0x1A3940: match cameras (PES6_CAM %s%s; superwide distance x%.2f height x%.2f fov x%.2f ramp %.0f; "
                             "player3rd dist %.0f height %.0f ahead %.0f ball %.2f fov %.0f lag %.2f; player1st height %.0f head %.0f fov %.0f lag %.2f near %.0f; eye offset %.0f; stick %d%s)\n",
                     g_camForced > 0 ? modeName(g_camForced) : g_camForced < 0 ? "off" : "unset", menu ? ", menu entries" : "", g_cam.dist, g_cam.height,
                     g_cam.fov, g_cam.ramp, g_close.dist3, g_close.height3, g_close.ahead3, g_close.ball3, g_close.fov3, g_close.lag3, g_close.height1,
                     g_close.head1, g_close.fov1, g_close.lag1, g_close.near1, g_close.eyeOffset, int(g_close.stick),
                     g_gameType >= 0 ? (std::string("; game camera type forced to ") + std::to_string(g_gameType)).c_str() : "");
        std::fprintf(stderr, "[pes6] first person: view dead band %.0f deg, turn %.2f s, right stick looks %.0f/%.0f deg; stick %s (steer %.2f s); head-look %s (gain %.2f, dead zone %.0f, max %.0f, pitch %.2f, recentre %.0f s)\n",
                     g_close.dead1, g_close.turn1, g_close.rsYaw, g_close.rsPitch,
                     !g_close.stick ? "in the game's frame" : g_close.stickPlayer ? "relative to the view" : "towards the goal attacked", g_close.stickSteer,
                     g_head.mode == 0 ? "off" : g_head.mode == 2 ? "free" : "comfort", g_head.gain, g_head.dead, g_head.max, g_head.pitch, g_head.recenter);
    }

    // game.ovl's functions are written into the table at each activation of the overlay (pes6_images.cpp), so the hooks
    // there are installed then. The stick follows a close camera: the pad commands (0x99E470, per pad-driven player and
    // tick) turn the sticks by the camera quarter 0x59274A, which the game's camera function writes every frame
    // (0x4000 for the side cameras); on entry it gets the quarter of the axis our view looks along, as the Vertical
    // cameras set it (GAME_CAMERA.md §8.3)
    void installMatchCameraGame(PS2Runtime &runtime)
    {
        if (!g_closeInstalled || !g_close.stick || !runtime.hasFunction(0x0099E470u))
            return;
        // First person, the player's frame (§11.1): 0x99EDE0 turns each pad's two analog sticks into the stick tables
        // (0xCB6390 / 0xCB6370 + 4*pad: u16 angle, u8 strength 0..8, u8 direction byte from the octant table 0xCAA2E0);
        // right after it, for the pad of the followed player, both angles are turned by the angle between the frame
        // (the body's direction, latched while the stick is held) and the attacking axis that the camera quarter gives
        // the pad commands, so stick up = forward. Open play only (0x591F24 = 0): set pieces keep the attacking axis.
        if ((g_close.stickPlayer || g_close.rsYaw > 0.0f || g_close.orbit) && runtime.hasFunction(0x0099EDE0u))
        {
            static PS2Runtime::RecompiledFunction s_sticks;
            s_sticks = runtime.lookupFunction(0x0099EDE0u);
            runtime.replaceFunction(0x0099EDE0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                s_sticks(rdram, ctx, rt);
                stickFrame(rdram, rt->eeScheduler().currentVSyncTick());
            });
        }
        static PS2Runtime::RecompiledFunction s_padCmd;
        s_padCmd = runtime.lookupFunction(0x0099E470u);
        runtime.replaceFunction(0x0099E470u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            ++g_padCmdCalls;
            if (g_closeOn && g_cs.quarter >= 0)
            {
                game::guestWrite<uint16_t>(rdram, kCameraQuarter, uint16_t(g_cs.quarter));
                ++g_quarterSet;
            }
            s_padCmd(rdram, ctx, rt);
        });
    }
}
