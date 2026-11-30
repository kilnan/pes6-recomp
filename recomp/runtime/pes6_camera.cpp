// Camera and visibility for the wide match (PES6_WIDE with PES6_OWN_TARGET). Two ways, docs/GAME_CAMERA.md §5:
//   - from the game's projection (phase 2a, PES6_WIDE_SOURCE, default): the x scale of the projection is multiplied
//     by k = 4/3 / aspect where the game builds it (0x12A110), in the pre-match and the match; the game derives its
//     culling, clipping, guard band and screen tests from it, the renderer stretches the 3D by 1/k;
//   - the older one (PES6_WIDE_SOURCE=0): the renderer widens the 4:3 projection in clip space and the game's culling
//     is patched where it is used (0x142B80 frustums, 0x143040 players' pre-test).
// Both keep a culling margin past the picture's sides (PES6_WIDE_CULL_MARGIN), on the culling only. Measuring tools:
// PES6_WIDE_CULL_LOG, PES6_WIDE_NOCULL, PES6_WIDE_*_AB.
#include "pes6_game_types.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <CoreGraphics/CoreGraphics.h>
#include <iostream>
#include <string>

void gsHwSetWideSource(float k); // gs_fast_metal.mm (runtime, private header gs_hw_present.h)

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
                    const CGDirectDisplayID d = CGMainDisplayID();
                    const size_t w = CGDisplayPixelsWide(d), h = CGDisplayPixelsHigh(d);
                    if (w && h)
                        v = double(w) / double(h);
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
            runtime.replaceFunction(0x00142B80u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                s_cullOrig(rdram, ctx, rt);
                const float xs = s_wideCullXs(rt);
                for (uint32_t a : {0x004FDFF0u, 0x004FE030u})
                {
                    float x = 0.0f;
                    std::memcpy(&x, rdram + a, 4);
                    x *= xs;
                    std::memcpy(rdram + a, &x, 4);
                }
            });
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
        runtime.replaceFunction(game::fn::kCameraBuild, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            s_build(rdram, ctx, rt);
            if (!g_wideSourceActive)
                return;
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
        });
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
