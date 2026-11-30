// Camera and visibility: 16:9 culling (PES6_WIDE with PES6_OWN_TARGET, docs/NATIVE_PORT.md §3.8) and its measuring
// tools (PES6_WIDE_CULL_LOG, PES6_WIDE_NOCULL, PES6_WIDE_*_AB).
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

// 16:9/wide culling (30/11): the margin past the picture's sides by default (PES6_WIDE_CULL_MARGIN), and the current
// culling x factor (set when the override is installed)
static constexpr float kWideCullMarginDefault = 0.15f; // (30/11: +4% player parts, +35% stadium parts, no measurable GPU cost)
static float (*s_wideCullXs)(PS2Runtime *) = nullptr;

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
        if (const char *w = std::getenv("PES6_WIDE"), *ot = std::getenv("PES6_OWN_TARGET");
            w && *w && *w != '0' && ot && *ot && *ot != '0' && runtime.hasFunction(0x00142B80u) &&
            !(std::getenv("PES6_WIDE_CULL") && std::string(std::getenv("PES6_WIDE_CULL")) == "0"))
        {
            static PS2Runtime::RecompiledFunction s_cullOrig = runtime.lookupFunction(0x00142B80u);
            // the picture's factor as the renderer's (30/11): 4/3 / the wide aspect (PES6_WIDE_ASPECT = 16:9 default |
            // 16:10 | auto | <w>:<h> | <ratio>; PES6_WIDE_XS overrides it), then a culling margin past the picture's
            // sides, PES6_WIDE_CULL_MARGIN (a fraction of the half width; 0 = exactly the picture), so the in-between
            // frames, whose camera moves on from the tick's, find the models at the edges already there
            static const float s_proj = [] {
                const char *e = std::getenv("PES6_WIDE_XS");
                const float f = e ? float(std::atof(e)) : 0.0f;
                if (f > 0.0f)
                    return f;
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
            static const float s_margin = [] {
                const char *e = std::getenv("PES6_WIDE_CULL_MARGIN");
                return e && *e ? std::max(0.0f, float(std::atof(e))) : kWideCullMarginDefault;
            }();
            s_wideCullXs = [](PS2Runtime *rt) -> float {
                // PES6_WIDE_CULL_MARGIN_AB=<vblanks> (measure): the margin and none in turn ("WIDE" = with the margin)
                static const uint64_t ab = std::getenv("PES6_WIDE_CULL_MARGIN_AB") ? std::strtoull(std::getenv("PES6_WIDE_CULL_MARGIN_AB"), nullptr, 10) : 0u;
                if (!ab)
                    return s_proj / (1.0f + s_margin);
                const uint64_t vb = rt->eeScheduler().currentVSyncTick();
                const int on = int((vb / ab) % 2u == 0u);
                static int last = -1;
                if (on != last)
                {
                    std::fprintf(stderr, "[pes6:marginab] culling margin %s from vb %llu\n", on ? "WIDE" : "4:3", (unsigned long long)vb);
                    last = on;
                }
                return on ? s_proj / (1.0f + s_margin) : s_proj;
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
            std::cerr << "[pes6] override 0x142B80: culling frustum widened (PES6_WIDE, picture factor " << s_proj << ", margin " << s_margin
                      << ", x scale " << s_proj / (1.0f + s_margin) << ")" << std::endl;
            // the players (and other skinned models) have a pre-test of their own (29/11): 0x1AFDD0 -> 0x1A6B10 hides a
            // node when 0x143040 finds its bounding box outside one plane of node+0x50 x [a1+0x1c] x view 0x3FB270 x
            // clip 0x3FB330 (|x| <= w); 0x17B2C0 then skips the model. 0x3FB330 (m00 = 2*focal/width) is built by
            // 0x12A110, lazily through the accessors 0x129B60/0x129C60 (dirty byte 0x3FB402). It is widened only
            // while 0x143040 runs: widening it for good (also read by 0x183BD8, 0x19A154, 0x19B1EC) cost ~40% of the
            // frame rate. Before the test the matrix is brought up to date (accessor called with the arguments kept),
            // so nothing rebuilds it inside and the exact value is put back after. PES6_WIDE_PLAYERS=0: 4:3 test.
            const char *wp = std::getenv("PES6_WIDE_PLAYERS");
            if (runtime.hasFunction(0x00143040u) && runtime.hasFunction(0x00129B60u) && !(wp && std::strcmp(wp, "0") == 0))
            {
                static PS2Runtime::RecompiledFunction s_testOrig = runtime.lookupFunction(0x00143040u);
                static PS2Runtime::RecompiledFunction s_clipAcc = runtime.lookupFunction(0x00129B60u);
                runtime.replaceFunction(0x00143040u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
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
