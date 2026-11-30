// Live checks of the game's data as described in pes6_game_types.h (phase 1, 30/11): opt-in diagnostics, nothing
// changes in the game (the wrapped functions run unchanged and nothing is written to guest memory).
//   PES6_GAME_PROBE=<what>[,<what>...]   what: cam (camera module, projection constants, invariants, who reads the
//                                        clip matrix), 2d (draw-list layers: items per layer and draw function, who
//                                        submitted them), 2d+ (also one line per item at each report), hud (match
//                                        score, clock, cursors and the HUD's copies)
//   PES6_GAME_PROBE_EVERY=<vblanks>      report period (default 250)
// Lines: "[pes6:cam] ...", "[pes6:2d] ...", "[pes6:hud] ..." (docs/GAME_CAMERA.md, GAME_2D.md, GAME_HUD.md).
#include "pes6_game_types.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>

namespace pes6
{
    namespace
    {
        using namespace pes6::game;
        bool g_cam = false, g_2d = false, g_2dItems = false, g_hud = false;
        uint64_t g_every = 250;

        // ---- camera --------------------------------------------------------------------------------------------
        struct Counter { uint64_t calls = 0, nonzero = 0; };
        Counter g_build, g_node, g_fxSphere, g_fx800, g_fx1000, g_model, g_part;
        PS2Runtime::RecompiledFunction g_origBuild, g_origNode, g_origFxSphere, g_origFx800, g_origFx1000, g_origModel, g_origPart;

        void reportCamera(const uint8_t *rdram, uint64_t vb, uint32_t scene)
        {
            const CameraModule c = guestRead<CameraModule>(rdram, kCameraModule);
            const DrawProjection p = guestRead<DrawProjection>(rdram, kDrawProjection);
            const CameraWork w = guestRead<CameraWork>(rdram, kCameraWork);
            // the game's own formulas (0x12A110, 0x142B80; GAME_CAMERA.md §2): actual / expected, 1 when nothing patches them
            // (PES6_WIDE_SOURCE: vs and clip = its x scale, cull and kernel stay 1 because they follow vs)
            const float ax = float(c.viewportW) / 512.0f;
            const auto ratio = [](float a, float b) { return b != 0.0f ? a / b : 0.0f; };
            const float rVs = ratio(c.viewScreen.m[0][0], c.focal * ax / c.axisScale.x);
            const float rClip = c.clipW ? ratio(c.clip.m[0][0], 2.0f * c.focal / float(c.clipW)) : 0.0f;
            const float rCull = c.viewportW ? ratio(p.screen.x, 2.0f * p.vs00 / float(c.viewportW)) : 0.0f;
            const float rKern = ratio(p.vs00, c.viewScreen.m[0][0]);
            std::fprintf(stderr,
                         "[pes6:cam] vb%llu scene %u focal %.2f mode %u fov %.4f/%.4f viewport %dx%d clip %dx%d centre %.1f,%.1f "
                         "near %.1f far %.1f z %d..%d axis %.3f,%.3f,%.3f dirty %u\n",
                         (unsigned long long)vb, scene, c.focal, c.focalMode, c.fovX, c.fovY, c.viewportW, c.viewportH, c.clipW,
                         c.clipH, c.centerX, c.centerY, c.zNear, c.zFar, c.zMin, c.zMax, c.axisScale.x, c.axisScale.y,
                         c.axisScale.z, c.dirty);
            std::fprintf(stderr,
                         "[pes6:cam] vb%llu vs00 %.3f vs11 %.3f cx %.1f cy %.1f | clip m00 %.4f m11 %.4f m22 %.4f m32 %.2f | "
                         "viewport m00 %.1f m11 %.1f | kernel vs00 %.3f vs11 %.3f | screen %.4f,%.4f guard %.4f,%.4f parts m00 %.4f | "
                         "ratios vs %.4f clip %.4f cull %.4f kernel %.4f\n",
                         (unsigned long long)vb, c.viewScreen.m[0][0], c.viewScreen.m[1][1], c.viewScreen.m[2][0],
                         c.viewScreen.m[2][1], c.clip.m[0][0], c.clip.m[1][1], c.clip.m[2][2], c.clip.m[3][2],
                         c.viewport.m[0][0], c.viewport.m[1][1], p.vs00, p.vs11, p.screen.x, p.screen.y, p.guard.x,
                         p.guard.y, p.parts.m[0][0], rVs, rClip, rCull, rKern);
            std::fprintf(stderr,
                         "[pes6:cam] vb%llu work focal %.1f near %.1f far %.1f eye %.1f,%.1f,%.1f target %.1f,%.1f,%.1f dist %.1f "
                         "pyr %.3f,%.3f,%.3f enabled %u | per %llu vb: builds %llu, clip readers: nodes %llu (%llu hidden) "
                         "fx-sphere %llu (%llu culled) fx800 %llu fx1000 %llu | models %llu (%llu culled) parts %llu (%llu culled)\n",
                         (unsigned long long)vb, w.focal, w.zNear, w.zFar, w.eye.x, w.eye.y, w.eye.z, w.target.x, w.target.y,
                         w.target.z, w.distance, w.pitch, w.yaw, w.roll, guestRead<uint32_t>(rdram, kCameraEnabled),
                         (unsigned long long)g_every, (unsigned long long)g_build.calls, (unsigned long long)g_node.calls,
                         (unsigned long long)g_node.nonzero, (unsigned long long)g_fxSphere.calls,
                         (unsigned long long)g_fxSphere.nonzero, (unsigned long long)g_fx800.calls,
                         (unsigned long long)g_fx1000.calls, (unsigned long long)g_model.calls,
                         (unsigned long long)g_model.nonzero, (unsigned long long)g_part.calls, (unsigned long long)g_part.nonzero);
            g_build = g_node = g_fxSphere = g_fx800 = g_fx1000 = g_model = g_part = Counter{};
        }

        template <Counter *C, PS2Runtime::RecompiledFunction *O>
        void countThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            (*O)(rdram, ctx, rt);
            ++C->calls;
            C->nonzero += GPR_U32(ctx, 2) != 0u;
        }

        void wrap(PS2Runtime &runtime, uint32_t addr, PS2Runtime::RecompiledFunction *orig, PS2Runtime::RecompiledFunction thunk)
        {
            if (!runtime.hasFunction(addr))
                return;
            *orig = runtime.lookupFunction(addr);
            runtime.replaceFunction(addr, thunk);
        }

        // ---- 2D draw lists ---------------------------------------------------------------------------------------
        // per frame: items per (layer, draw function); the object -> (submit function, caller) of the last submit
        struct Submit { uint32_t fn, ra; };
        std::unordered_map<uint32_t, Submit> g_submitted;
        std::map<uint64_t, uint32_t> g_frameItems; // key: layer << 56 | submit fn << 32 | draw
        uint32_t g_frameLayerItems[4] = {}, g_frameLayerBytes[4] = {};
        bool g_frameDetail = false;
        // the order of the draw calls (detail frames): arg -> key from the walk of the layer, then the draw functions log
        std::unordered_map<uint32_t, float> g_argKey;
        std::string g_drawOrder;
        bool g_inRender = false;
        constexpr uint32_t kDraws[] = {kDrawPrimList, kDrawText, kDrawSprite, kDrawGsState, kDrawQuadList0, kDrawNode1, kDrawNode2};
        PS2Runtime::RecompiledFunction g_origDraw[7];
        template <int I>
        void drawThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_frameDetail && g_2dItems)
            {
                const auto k = g_argKey.find(GPR_U32(ctx, 4));
                char b[32];
                std::snprintf(b, sizeof(b), " %g%s", k != g_argKey.end() ? k->second : -1.0f, g_inRender ? "" : "(outside)");
                g_drawOrder += b;
            }
            g_origDraw[I](rdram, ctx, rt);
        }
        uint64_t g_frameVb = 0;
        PS2Runtime::RecompiledFunction g_origRender;
        constexpr uint32_t kSubmitters[] = {0x001D9430u, 0x001E1BE0u, 0x001E5990u, 0x001EFB90u, 0x001F3BB0u, 0x001DB970u};
        PS2Runtime::RecompiledFunction g_origSubmit[6];

        template <int I>
        void submitThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_submitted.size() < 65536u)
                g_submitted[GPR_U32(ctx, 4)] = Submit{kSubmitters[I], GPR_U32(ctx, 31)};
            g_origSubmit[I](rdram, ctx, rt);
        }

        // one line per 2D object (and per element of a primitive list), from the fields in pes6_game_types.h
        void describeObject(const uint8_t *rdram, const DrawItem &d)
        {
            const unsigned long long vb = g_frameVb;
            if (d.draw == kDrawPrimList)
            {
                const PrimList L = guestRead<PrimList>(rdram, d.arg);
                std::fprintf(stderr, "[pes6:2d] vb%llu   primlist type %u pos %.1f,%.1f key %.1f elements %u on %u\n", vb, L.type,
                             L.pos.x, L.pos.y, L.pos.z, L.count, L.enabled);
                uint32_t e = L.first;
                for (int n = 0; e != 0u && n < 96; ++n)
                {
                    const PrimElement E = guestRead<PrimElement>(rdram, e);
                    const auto uv = [&](int k) { return E.uv[k] & 0xFFFFFFFFu; };
                    std::fprintf(stderr,
                                 "[pes6:2d] vb%llu     el 0x%x vis %u fl %02x off %.1f,%.1f quad %.1f,%.1f %.1f,%.1f %.1f,%.1f %.1f,%.1f "
                                 "uv %u,%u %u,%u rgba %u,%u,%u,%u tex 0x%x\n",
                                 vb, e, E.visible, E.flags, E.offset.x, E.offset.y, E.corner[0].x, E.corner[0].y, E.corner[1].x,
                                 E.corner[1].y, E.corner[2].x, E.corner[2].y, E.corner[3].x, E.corner[3].y, (uv(0) & 0x3FFFu) >> 4,
                                 ((uv(0) >> 16) & 0x3FFFu) >> 4, (uv(3) & 0x3FFFu) >> 4, ((uv(3) >> 16) & 0x3FFFu) >> 4,
                                 E.rgba[0][0], E.rgba[0][1], E.rgba[0][2], E.rgba[0][3], E.texture);
                    e = E.next;
                }
            }
            else if (d.draw == kDrawText)
            {
                const TextObject T = guestRead<TextObject>(rdram, d.arg);
                char str[64] = {};
                if (T.text)
                    std::memcpy(str, rdram + (T.text & 0x01FFFFFFu), sizeof(str) - 1);
                for (char &c : str)
                    if (c && (c < 32 || c > 126))
                        c = '?';
                std::fprintf(stderr, "[pes6:2d] vb%llu   text \"%s\" pos %.1f,%.1f key %.1f rgba %u,%u,%u,%u vis %u\n", vb, str,
                             T.x, T.y, T.key, T.rgba[0], T.rgba[1], T.rgba[2], T.rgba[3], T.visible);
            }
            else if (d.draw == kDrawSprite)
            {
                const SpriteNode S = guestRead<SpriteNode>(rdram, d.arg);
                std::fprintf(stderr, "[pes6:2d] vb%llu   sprite pos %.1f,%.1f z %.1f scale %.2f,%.2f rgba %u,%u,%u,%u vis %u layer %u frame %d layout 0x%x\n",
                             vb, S.pos.x, S.pos.y, S.pos.z, S.scale.x, S.scale.y, S.rgba[0], S.rgba[1], S.rgba[2], S.rgba[3],
                             S.visible, S.layer, S.frame, S.layout);
            }
            else if (d.draw == kDrawGsState)
            {
                const GsStateObject G = guestRead<GsStateObject>(rdram, d.arg);
                std::fprintf(stderr, "[pes6:2d] vb%llu   gs-state mask 0x%x key %.1f\n", vb, G.mask, G.key);
            }
        }

        void renderThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t layer = GPR_U32(ctx, 4) & 0xFFu;
            if (layer < 4u)
            {
                const DrawLayer L = guestRead<DrawLayer>(rdram, kDrawLayers + 36u * layer);
                g_frameLayerItems[layer] += uint32_t(L.count);
                g_frameLayerBytes[layer] += uint32_t(L.totalBytes);
                uint32_t it = L.head;
                for (int n = 0; it != 0u && n < L.count && n < 4096; ++n)
                {
                    const DrawItem d = guestRead<DrawItem>(rdram, it);
                    const auto s = g_submitted.find(d.arg);
                    const Submit sub = s != g_submitted.end() ? s->second : Submit{0u, 0u};
                    ++g_frameItems[(uint64_t(layer) << 56) | (uint64_t(sub.fn) << 32) | d.draw];
                    if (g_frameDetail && g_2dItems)
                    {
                        g_argKey[d.arg] = d.key;
                        std::fprintf(stderr, "[pes6:2d] vb%llu item L%u key %g draw 0x%x arg 0x%x size %d submit 0x%x ra 0x%x\n",
                                     (unsigned long long)g_frameVb, layer, d.key, d.draw, d.arg, d.size, sub.fn, sub.ra);
                        describeObject(rdram, d);
                    }
                    it = d.next;
                }
            }
            const uint32_t raIn = GPR_U32(ctx, 31);
            g_inRender = true;
            g_origRender(rdram, ctx, rt);
            g_inRender = false;
            // the recompiled function may hand control back to the dispatcher at the indirect call of a draw function
            // (jalr): then the rest of the render, draws included, runs after this wrapper has returned
            if (g_frameDetail && g_2dItems && ctx->pc != raIn)
                std::fprintf(stderr, "[pes6:2d] vb%llu L%u render left the wrapper at pc 0x%x (return address 0x%x)\n",
                             (unsigned long long)g_frameVb, layer, ctx->pc, raIn);
            if (g_frameDetail && g_2dItems && !g_drawOrder.empty())
            {
                std::fprintf(stderr, "[pes6:2d] vb%llu L%u drawn in this key order:%s\n", (unsigned long long)g_frameVb, layer, g_drawOrder.c_str());
                g_drawOrder.clear();
            }
        }

        void flush2d(uint64_t vb, uint32_t scene)
        {
            if (g_frameDetail)
            {
                std::fprintf(stderr, "[pes6:2d] vb%llu scene %u layers items/bytes: %u/%u %u/%u %u/%u %u/%u\n",
                             (unsigned long long)g_frameVb, scene, g_frameLayerItems[0], g_frameLayerBytes[0], g_frameLayerItems[1],
                             g_frameLayerBytes[1], g_frameLayerItems[2], g_frameLayerBytes[2], g_frameLayerItems[3],
                             g_frameLayerBytes[3]);
                for (const auto &[k, n] : g_frameItems)
                    std::fprintf(stderr, "[pes6:2d] vb%llu   L%u submit 0x%x draw 0x%x x%u\n", (unsigned long long)g_frameVb,
                                 unsigned(k >> 56), unsigned((k >> 32) & 0xFFFFFFu), unsigned(k & 0xFFFFFFFFu), n);
            }
            g_frameItems.clear();
            std::memset(g_frameLayerItems, 0, sizeof(g_frameLayerItems));
            std::memset(g_frameLayerBytes, 0, sizeof(g_frameLayerBytes));
            g_frameDetail = false;
            (void)vb;
        }

        // ---- HUD data ----------------------------------------------------------------------------------------------
        void reportHud(const uint8_t *rdram, uint64_t vb)
        {
            const auto u8 = [&](uint32_t a) { return unsigned(guestRead<uint8_t>(rdram, a)); };
            const auto s16 = [&](uint32_t a) { return int(guestRead<int16_t>(rdram, a)); };
            const auto u32 = [&](uint32_t a) { return guestRead<uint32_t>(rdram, a); };
            std::fprintf(stderr,
                         "[pes6:hud] vb%llu clock %u running %u expired %u extra %d period %u side %u | goals %d-%d hud %u-%u | "
                         "setpiece %u flow %u/%u/%u | pad0 player %u | hud clock %d:%d period %d radar mode %u yscale %.4f\n",
                         (unsigned long long)vb, u32(0x00591E0Cu), u8(0x00591F12u), u8(0x00591F13u), s16(0x00591E10u),
                         u8(0x00591DCDu), u8(0x00591DCCu), s16(0x00CBD8E8u), s16(0x00CBDBDCu), u32(0x00CCBD04u), u32(0x00CCBD08u),
                         u8(0x00591F24u), u8(0x00CBBDE0u), u8(0x00CBBDE1u), u8(0x00CBBDE2u), u8(0x00592810u),
                         s16(0x00CCBD0Cu), s16(0x00CCBD10u), s16(0x00CCBD14u), u32(0x00CCD8B0u), guestRead<float>(rdram, 0x003E74B4u));
            // players and ball (game units) for the radar's mapping
            std::string pl;
            for (uint32_t id = 1; id <= 22; ++id)
            {
                const uint32_t p = 0x0058E5B0u + id * 0x240u;
                char b[48];
                std::snprintf(b, sizeof(b), " %u:%u:%.0f,%.0f", id, u8(p + 0x12u), guestRead<float>(rdram, p + 0xE0u),
                              guestRead<float>(rdram, p + 0xE8u));
                pl += b;
            }
            // the controlled player's feet projected with the game's world-to-screen matrix (render units (-x, y, z) / 5),
            // in HUD units (x from the centre, y / the HUD's y scale), to compare with the cursor marker's position
            const uint32_t sel = u8(0x00592810u);
            if (sel >= 1u && sel <= 22u)
            {
                const uint32_t p = 0x0058E5B0u + sel * 0x240u;
                const float w[4] = {-guestRead<float>(rdram, p + 0xE0u) / 5.0f, guestRead<float>(rdram, p + 0xE4u) / 5.0f,
                                    guestRead<float>(rdram, p + 0xE8u) / 5.0f, 1.0f};
                const Mat4 M = guestRead<Mat4>(rdram, kCameraModule + offsetof(CameraModule, worldScreen));
                float o[4] = {};
                for (int j = 0; j < 4; ++j)
                    for (int i = 0; i < 4; ++i)
                        o[j] += w[i] * M.m[i][j];
                const float ys = guestRead<float>(rdram, 0x003E74B4u);
                std::fprintf(stderr, "[pes6:hud] vb%llu pad0 player %u feet on screen (HUD units) %.1f,%.1f\n", (unsigned long long)vb, sel,
                             o[0] / o[3] - 2048.0f, (o[1] / o[3] - 2048.0f) / ys);
            }
            const uint32_t ball = u32(0x003E7574u);
            std::fprintf(stderr, "[pes6:hud] vb%llu ball %.0f,%.0f players%s\n", (unsigned long long)vb, guestRead<float>(rdram, ball + 0x10u),
                         guestRead<float>(rdram, ball + 0x18u), pl.c_str());
        }

        void onFrame(const SceneTick &t)
        {
            static uint64_t next = 0;
            const bool report = t.vb >= next;
            if (g_2d)
                flush2d(t.vb, t.st[0]);
            if (!report)
                return;
            next = t.vb + g_every;
            if (g_cam)
                reportCamera(t.rdram, t.vb, t.st[0]);
            if (g_hud && t.st[0] == 8u)
                reportHud(t.rdram, t.vb);
            if (g_2d)
            {
                g_frameDetail = true; // the next frame's draw lists are listed at the next frame start
                g_frameVb = t.vb;
            }
        }
    }

    SceneHandler gameProbeHandler()
    {
        const char *e = std::getenv("PES6_GAME_PROBE");
        if (!e || !*e)
            return nullptr;
        const std::string s = std::string(",") + e + ",";
        g_cam = s.find(",cam,") != std::string::npos;
        g_2dItems = s.find(",2d+,") != std::string::npos;
        g_2d = g_2dItems || s.find(",2d,") != std::string::npos;
        g_hud = s.find(",hud,") != std::string::npos;
        if (const char *v = std::getenv("PES6_GAME_PROBE_EVERY"))
            g_every = std::max<uint64_t>(1u, std::strtoull(v, nullptr, 10));
        return onFrame;
    }

    void installMenuProbe(PS2Runtime &runtime); // pes6_menuprobe.cpp: PES6_MENU_PROBE (sprites, texts, banks of the menus)

    void installGameProbe(PS2Runtime &runtime)
    {
        installMenuProbe(runtime);
        if (!gameProbeHandler())
            return;
        if (g_cam)
        {
            wrap(runtime, fn::kCameraBuild, &g_origBuild, countThunk<&g_build, &g_origBuild>);
            wrap(runtime, fn::kNodeCull, &g_origNode, countThunk<&g_node, &g_origNode>);
            wrap(runtime, fn::kFxSphereCull, &g_origFxSphere, countThunk<&g_fxSphere, &g_origFxSphere>);
            wrap(runtime, fn::kFxSystem0800, &g_origFx800, countThunk<&g_fx800, &g_origFx800>);
            wrap(runtime, fn::kFxSystem1000, &g_origFx1000, countThunk<&g_fx1000, &g_origFx1000>);
            wrap(runtime, fn::kModelCull, &g_origModel, countThunk<&g_model, &g_origModel>);
            wrap(runtime, fn::kPartCull, &g_origPart, countThunk<&g_part, &g_origPart>);
        }
        if (g_2d)
        {
            wrap(runtime, fn::kDrawListRender, &g_origRender, renderThunk);
            const PS2Runtime::RecompiledFunction thunks[6] = {submitThunk<0>, submitThunk<1>, submitThunk<2>,
                                                              submitThunk<3>, submitThunk<4>, submitThunk<5>};
            for (int i = 0; i < 6; ++i)
                wrap(runtime, kSubmitters[i], &g_origSubmit[i], thunks[i]);
            if (g_2dItems)
            {
                const PS2Runtime::RecompiledFunction dt[7] = {drawThunk<0>, drawThunk<1>, drawThunk<2>, drawThunk<3>,
                                                              drawThunk<4>, drawThunk<5>, drawThunk<6>};
                for (int i = 0; i < 7; ++i)
                    wrap(runtime, kDraws[i], &g_origDraw[i], dt[i]);
            }
        }
        std::fprintf(stderr, "[pes6] PES6_GAME_PROBE:%s%s%s every %llu vblanks\n", g_cam ? " cam" : "",
                     g_2d ? (g_2dItems ? " 2d+" : " 2d") : "", g_hud ? " hud" : "", (unsigned long long)g_every);
    }
}
