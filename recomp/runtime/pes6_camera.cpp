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
#include <cmath>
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

// =====================================================================================================================
// The extra-wide match camera (PES6_CAM=superwide, docs/GAME_CAMERA.md §7). The game's own camera keeps tracking the
// ball (0x204D90 -> 0x200080 -> the mode of the camera menu 0x592743 writes eye and target into CameraWork 0x520570,
// smoothed); only its output is scaled where it reaches the camera module: after 0x1A3940 has handed the newest
// CameraWork copy to the module (matrix 0x3FB230, focal 0x3FB0F0, far 0x3FB110), the eye is moved away from the target
// (horizontal distance x PES6_CAM_DIST, height above it x PES6_CAM_HEIGHT), the camera turned to look at the same
// target, and the focal divided by PES6_CAM_FOV (a wider field of view). CameraWork, and so the game's tracking, is
// never written: no feedback into the game's smoothing. Everything drawn and culled follows from the module (0x12A110,
// 0x142B80, the native layer reads 0x3FB230 / 0x4FDFD0), so culling, clipping, node screen positions (player marker,
// names) and the texture mip K follow by themselves.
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

    float envF(const char *name, float def, float lo, float hi)
    {
        const char *e = std::getenv(name);
        if (!e || !*e)
            return def;
        const float v = float(std::atof(e));
        return v > 0.0f ? std::min(std::max(v, lo), hi) : def;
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
        // CameraWork is in game units; the module (and the scene) in render units = (-0.2 x, 0.2 y, 0.2 z), as
        // 0x1AFDD0 converts the node positions [F: module eye = this of the work eye, PES6_CAM_LOG=3]
        const V3 T{-0.2f * te.x, 0.2f * te.y, 0.2f * te.z};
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
}

// =====================================================================================================================
// "Super wide" in the game's own camera menu (PES6_CAM_MENU=1, docs/GAME_MENUS.md §11). The pause menu's "Camera Type"
// screen (main 0x26A230, unit 0x2684E0) edits a working copy: type 0x3AE97A (row of the label table 0x3AB440, 13 rows),
// tailing camera 0x3AE97B, panning angle 0x3AE97C, dirty 0x3AE97D; the screen object is *0x3AE9D0 (+0x20 the cursor
// row). The copy is loaded from the live camera (0x592743/44/50) on open, from the option block on discard
// (0x269680) and at kick-off (0x26C310); CROSS (0x269840) writes it into the option block (Pes6OptionData +0x304
// +5/+6/+7, saved with the option file); while the screen is open the in-match overlay copies it into the live camera
// at each change (preview, training_free.ovl 0x8F9EBC, then 0x272370(3)).
// The extra entry is the value 13 in the working copy only, between "Wide" (3) and "Bird's-eye" (4): it is never left
// in the option block or the live camera, where it is 2 "Normal Long" (the camera superwide was tuned on); whether the
// confirmed choice is "Super wide" is a host flag in a small file of ours (PES6_CAM_MENU_FILE, default
// <the card's folder>/../pes6_camera.txt), never in the game's save. The label is the game's own text, "Super wide"
// instead of the game's words for row 13. Superwide is on while the live camera is 2 and the working copy is 13.
// A guest function wrapped here can come back to its wrapper unfinished (a call inside it that waits, e.g. a heap
// lock in 0x1DF820, unwinds to the scheduler and the rest runs later): so the wrappers only act on entry, and what has
// to happen "after" a function is done on entry of the next call it makes, found by its return address.
// =====================================================================================================================
namespace
{
    constexpr uint32_t kCamType = 0x00592743u;    // the live camera type (copied at kick-off, preview in the pause)
    constexpr uint32_t kMenuType = 0x003AE97Au;   // the camera screen's working copy of the type
    constexpr uint32_t kMenuObj = 0x003AE9D0u;    // the camera screen's object, +0x20 cursor row
    constexpr uint32_t kAngleFlags = 0x003AB410u; // per type: 1 = the panning angle applies (13 bytes + padding)
    constexpr uint32_t kMenuBusy = 0x005EFDB0u;   // != 0: the screens' handlers do nothing (0x308400)
    constexpr uint8_t kSwValue = 13;              // "Super wide" in the working copy (13 = one past the game's rows)
    constexpr uint8_t kSwBase = 2;                // what the game stores for it: "Normal Long"
    constexpr uint8_t kWide = 3, kBirdsEye = 4;   // the rows around it
    constexpr uint32_t kWideId = 0x000E000Au;     // "Wide" (string table 0xE, the camera screen's)
    // return addresses of the calls that mark "the function has got this far"
    constexpr uint32_t kRaRedrawOpen = 0x0026A854u, kRaRedrawRestore = 0x002696D8u, kRaRedrawChange = 0x00269430u,
                       kRaRedrawCancel = 0x002697FCu, kRaApplyKickoff = 0x0026C488u,
                       kRaLabel = 0x00269F18u, kRaSubLabel = 0x00269F34u, kRaTextSet = 0x00C74FF8u;
    int g_camForced = 0;      // PES6_CAM: 1 superwide, -1 off/game, 0 = the menu decides
    bool g_swMenu = false;    // PES6_CAM_MENU=1
    bool g_swStored = false;  // the confirmed choice is "Super wide" (with the option block's type = kSwBase)
    std::string g_swFile;     // where it is kept
    int g_swOpenAs = -1, g_swRestoreAs = -1; // armed by the open / the discard, used by their redraw
    int g_swChange = 0;       // armed by a step on the type row: +1/-1
    uint8_t g_swChangeFrom = 0;
    int g_swCancelKeep = -1;  // armed by TRIANGLE: the working copy to put back once the game has compared
    bool g_swText = false;    // armed by the label's lookup for row 13: the next text set of the label
    int g_swLastOn = -1;

    uint8_t &menuType(uint8_t *rdram) { return rdram[kMenuType]; }
    bool menuBusy(uint8_t *rdram) { return game::guestRead<uint32_t>(rdram, kMenuBusy) != 0u; }
    uint32_t optionBlock(uint8_t *rdram)
    {
        const uint32_t base = game::guestRead<uint32_t>(rdram, 0x00530C40u); // Pes6OptionData (0x223BE0), block +0x304
        return (base & 0x01FFFFFFu) >= 0x00100000u ? ((base + 0x304u) & 0x01FFFFFFu) : 0u;
    }
    uint64_t vbOf(PS2Runtime *rt) { return rt->eeScheduler().currentVSyncTick(); }

    bool superwideOn(uint8_t *rdram, PS2Runtime *rt)
    {
        const bool on = g_camForced == 1 || (g_camForced == 0 && g_swMenu && rdram[kCamType] == kSwBase && menuType(rdram) == kSwValue);
        if (int(on) != g_swLastOn && g_swMenu)
        {
            std::fprintf(stderr, "[pes6:cammenu] vb%llu superwide %s (camera type %u, menu %u, match state %u, forced %d)\n",
                         (unsigned long long)vbOf(rt), on ? "on" : "off", rdram[kCamType], menuType(rdram), rdram[0x00592730u], g_camForced);
            g_swLastOn = int(on);
        }
        return on;
    }

    void swSave(PS2Runtime *rt, bool on)
    {
        if (on == g_swStored)
            return;
        g_swStored = on;
        if (!g_swFile.empty())
            if (FILE *f = std::fopen(g_swFile.c_str(), "w"))
            {
                std::fprintf(f, "superwide=%d\n", on ? 1 : 0);
                std::fclose(f);
            }
        std::fprintf(stderr, "[pes6:cammenu] vb%llu choice saved: superwide=%d (%s)\n", (unsigned long long)vbOf(rt), on ? 1 : 0,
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
                int v = 0;
                if (std::fscanf(f, "superwide=%d", &v) == 1)
                    g_swStored = v == 1;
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

        // the screen opens: the working copy = the live camera (2 while superwide is on); row 13's panning-angle flag
        // (a padding byte after the 13 of the game) = that of 2
        runtime.replaceFunction(0x0026A230u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_swOpenAs = superwideOn(rdram, rt) ? 1 : 0;
            rdram[kAngleFlags + kSwValue] = rdram[kAngleFlags + kSwBase];
            s_open(rdram, ctx, rt);
        });
        // discard (the "Settings will not be applied" dialog's yes): the working copy = the option block
        runtime.replaceFunction(0x00269680u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_swRestoreAs = g_swStored ? 1 : 0;
            g_swCancelKeep = -1;
            s_restore(rdram, ctx, rt);
        });
        // the value is drawn: after a load, 2 is "Super wide" again if it was; a step towards it lands on 13; TRIANGLE's
        // copy goes back once compared
        runtime.replaceFunction(0x00269DF0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const uint32_t ra = GPR_U32(ctx, 31);
            if (ra == kRaRedrawOpen && g_swOpenAs >= 0)
            {
                if (g_swOpenAs == 1 && t == kSwBase)
                    t = kSwValue;
                std::fprintf(stderr, "[pes6:cammenu] vb%llu camera screen opened: %u%s\n", (unsigned long long)vbOf(rt), t,
                             t == kSwValue ? " (Super wide)" : "");
                g_swOpenAs = -1;
            }
            else if (ra == kRaRedrawRestore && g_swRestoreAs >= 0)
            {
                if (g_swRestoreAs == 1 && t == kSwBase)
                    t = kSwValue;
                g_swRestoreAs = -1;
            }
            else if (ra == kRaRedrawChange && g_swChange)
            {
                // the game stepped from g_swChangeFrom: "Super wide" sits between Wide and Bird's-eye
                const uint8_t from = g_swChangeFrom;
                if ((from == kWide && g_swChange > 0) || (from > kWide && from <= 12 && g_swChange < 0 && t == kWide))
                    t = kSwValue;
                g_swChange = 0;
            }
            else if (ra == kRaRedrawCancel && g_swCancelKeep >= 0)
            {
                t = uint8_t(g_swCancelKeep);
                g_swCancelKeep = -1;
            }
            g_swText = false;
            s_redraw(rdram, ctx, rt);
        });
        // row 13's words (0x3AB440[13] is other data: two ids that are no strings): "Wide" for the first and the
        // second ("%s %s"), then the text set below writes "Super wide"
        runtime.replaceFunction(0x001F08B0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            const uint32_t ra = GPR_U32(ctx, 31);
            if ((ra == kRaLabel || ra == kRaSubLabel) && menuType(rdram) == kSwValue)
            {
                SET_GPR_U32(ctx, 4, kWideId);
                if (ra == kRaLabel)
                    g_swText = true;
            }
            s_strGet(rdram, ctx, rt);
        });
        // the label's text set (0xC74FA0 -> 0x1DF820, which copies it): the composed "Wide Wide" in the label buffer (a
        // local of 0x269DF0) becomes "Super wide"
        runtime.replaceFunction(0x001DF820u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (g_swText && GPR_U32(ctx, 31) == kRaTextSet)
            {
                g_swText = false;
                const uint32_t a1 = GPR_U32(ctx, 5) & 0x01FFFFFFu, sp = GPR_U32(ctx, 29) & 0x01FFFFFFu;
                static const char kText[] = "Super wide";
                if (a1 >= sp && a1 + 64u < sp + 0x100u)
                {
                    const char *str = reinterpret_cast<const char *>(rdram + a1);
                    const size_t n = strnlen(str, 63);
                    const char *half = static_cast<const char *>(std::memchr(str, ' ', n));
                    // (the two halves the same word: the lookups above were ours)
                    if (half && size_t(half - str) * 2 + 1 == n && std::strncmp(str, half + 1, size_t(half - str)) == 0)
                        std::memcpy(rdram + a1, kText, sizeof(kText));
                }
            }
            s_textSet(rdram, ctx, rt);
        });
        // left/right on a row (a0 = -1/+1): from 13 the game steps from Wide (right) or from Bird's-eye (left, to Wide)
        runtime.replaceFunction(0x002691E0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const int dir = GPR_S32(ctx, 4) > 0 ? 1 : -1;
            const bool row0 = game::guestRead<int32_t>(rdram, game::guestRead<uint32_t>(rdram, kMenuObj) + 0x20u) == 0;
            g_swChange = 0;
            if (row0 && !menuBusy(rdram))
            {
                if (t == kSwValue)
                    t = dir > 0 ? kWide : kBirdsEye;
                else
                    g_swChange = dir, g_swChangeFrom = t;
            }
            s_change(rdram, ctx, rt);
        });
        // CROSS: the working copy goes into the option block (13 as 2: the game reads and stores it before any call
        // that could wait), the choice into our file
        runtime.replaceFunction(0x00269840u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            if (menuBusy(rdram))
            {
                s_confirm(rdram, ctx, rt);
                return;
            }
            const bool sw = t == kSwValue;
            if (sw)
                t = kSwBase;
            swSave(rt, sw);
            s_confirm(rdram, ctx, rt);
            if (sw && t == kSwBase)
                t = kSwValue;
        });
        // TRIANGLE: the game asks before discarding only if the working copy differs from the option block; with
        // "Super wide" stored as 2, 13 is no change and 2 is one. The copy goes back where the game has compared: at
        // the dialog's CROSS (0x269600), the redraw before it closes or the screen's end
        runtime.replaceFunction(0x00269720u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            uint8_t &t = menuType(rdram);
            const uint32_t blk = optionBlock(rdram);
            g_swCancelKeep = -1;
            if (!menuBusy(rdram) && g_swStored && blk && rdram[blk + 5u] == kSwBase && (t == kSwValue || t == kSwBase))
            {
                g_swCancelKeep = t;
                t = t == kSwValue ? kSwBase : kSwValue;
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
            const bool sw = menuType(rdram) == kSwValue && (GPR_U32(ctx, 4) & 0xFFu) == kSwBase;
            s_setter(rdram, ctx, rt);
            if (sw && menuType(rdram) == kSwBase)
                menuType(rdram) = kSwValue;
        });
        // 0x272370(3) after the preview's copy (13 is never a live type) and after the kick-off's (0x26C310: the option
        // block's 2 is "Super wide" again if it was chosen)
        runtime.replaceFunction(0x00272370u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            if (rdram[kCamType] == kSwValue)
                rdram[kCamType] = kSwBase;
            if (GPR_U32(ctx, 31) == kRaApplyKickoff)
            {
                const uint32_t blk = optionBlock(rdram);
                if (g_swStored && blk && rdram[blk + 5u] == kSwBase && rdram[kCamType] == kSwBase && menuType(rdram) == kSwBase)
                    menuType(rdram) = kSwValue;
                std::fprintf(stderr, "[pes6:cammenu] vb%llu kick-off: camera type %u, menu %u, stored choice superwide=%d\n",
                             (unsigned long long)vbOf(rt), rdram[kCamType], menuType(rdram), g_swStored ? 1 : 0);
            }
            s_apply3(rdram, ctx, rt);
        });
        std::fprintf(stderr, "[pes6] camera menu: \"Super wide\" entry (PES6_CAM_MENU; stored choice superwide=%d, file %s%s)\n",
                     g_swStored ? 1 : 0, g_swFile.empty() ? "none" : g_swFile.c_str(),
                     g_camForced == 1 ? "; PES6_CAM=superwide forces it on" : g_camForced == -1 ? "; PES6_CAM forces it off" : "");
    }
}

namespace pes6
{
    void installMatchCamera(PS2Runtime &runtime)
    {
        const char *mode = std::getenv("PES6_CAM");
        g_camForced = mode && std::strcmp(mode, "superwide") == 0 ? 1 : mode && (!std::strcmp(mode, "off") || !std::strcmp(mode, "game")) ? -1 : 0;
        const bool menu = std::getenv("PES6_CAM_MENU") && std::string(std::getenv("PES6_CAM_MENU")) == "1";
        if ((g_camForced != 1 && !menu) || !runtime.hasFunction(0x001A3940u) || !runtime.hasFunction(0x00200080u))
            return;
        if (menu)
            installCameraMenu(runtime); // the "Super wide" entry of the game's own camera menu (GAME_MENUS.md §11)
        // recommended values (docs/GAME_CAMERA.md §7); each 1 = the game's
        g_cam.dist = envF("PES6_CAM_DIST", 1.1f, 0.5f, 3.0f);
        g_cam.height = envF("PES6_CAM_HEIGHT", 1.25f, 0.5f, 4.0f);
        g_cam.fov = envF("PES6_CAM_FOV", 1.4f, 0.5f, 3.0f);
        g_cam.ramp = envF("PES6_CAM_RAMP", 12.0f, 1.0f, 500.0f);
        g_cam.log = std::getenv("PES6_CAM_LOG") ? std::atoi(std::getenv("PES6_CAM_LOG")) : 0;
        static PS2Runtime::RecompiledFunction s_menuCam = runtime.lookupFunction(0x00200080u);
        runtime.replaceFunction(0x00200080u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            g_camMenuSeen = 2;
            if (rdram[kCamType] == kSwValue)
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
                if (const uint32_t blk = optionBlock(rdram); blk && rdram[blk + 5u] == kSwValue)
                    rdram[blk + 5u] = kSwBase; // (never expected: 13 is not a type of the game's save)
            if (!superwideOn(rdram, rt))
                g_camBlend = 0.0f; // (the menu's choice is not "Super wide", or PES6_CAM=off)
            else if (!menu && !frozen)
                g_camBlend = 0.0f; // (the game cuts to another camera: cut with it)
            else if (menu)
                g_camBlend = std::min(1.0f, g_camBlend + 1.0f / g_cam.ramp);
            if (g_cam.log)
            {
                static int lastKey = -1;
                const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                const int key = int(menu) | int(frozen) << 25 | rdram[0x00592730u] << 1 | rdram[0x00592742u] << 9 | rdram[0x00592743u] << 17;
                if (key != lastKey)
                {
                    const uint32_t work = game::guestRead<uint32_t>(rdram, game::kCameraCurrent);
                    const auto eye = game::guestRead<game::Vec4>(rdram, work + offsetof(game::CameraWork, eye));
                    const auto tgt = game::guestRead<game::Vec4>(rdram, work + offsetof(game::CameraWork, target));
                    std::fprintf(stderr, "[pes6:matchcam] vb%llu menu camera %d frozen %d state %u sub %u mode %u zoom %u blend %.2f focal %.1f eye %.0f %.0f %.0f target %.0f %.0f %.0f stadium hides skipped %llu\n",
                                 (unsigned long long)vb, int(menu), int(frozen), rdram[0x00592730u], rdram[0x00592742u], rdram[0x00592743u],
                                 rdram[0x00592744u], g_camBlend, game::guestRead<float>(rdram, work + 8u), eye.x, eye.y, eye.z, tgt.x, tgt.y, tgt.z, (unsigned long long)g_stadiumSkipped);
                    lastKey = key;
                }
            }
            if (g_camBlend > 0.0f)
                scaleModuleCamera(rdram, g_camBlend);
        });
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
        std::cerr << "[pes6] override 0x1A3940: match camera superwide (PES6_CAM; distance x" << g_cam.dist << ", height x"
                  << g_cam.height << ", field of view x" << g_cam.fov << ", ramp " << g_cam.ramp << " frames)" << std::endl;
    }
}
