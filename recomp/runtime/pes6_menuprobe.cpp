// Live checks of the menus' data as described in pes6_menu_types.h (phase 2c preparation, 30/11): opt-in diagnostics,
// nothing changes in the game (the two wrapped draw functions run unchanged, nothing is written to guest memory).
//   PES6_MENU_PROBE=<vblanks>   every <vblanks> (e.g. 250), the first frame after that period: one line per layout
//                               sprite and per text drawn ([pes6:menu] sprite/part/text), the loaded layout banks with
//                               their texture and font names (bank), and a summary (keys: how many sprites have
//                               list key == pos.z + layout.z, item key == list key)
// Hooks: 0x1D8750 (the sprite's draw) and 0x1DEA50 (the text's draw), installed from installGameProbe.
// docs/GAME_MENUS.md.
#include "pes6_menu_types.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pes6
{
    namespace
    {
        using namespace pes6::game;
        using namespace pes6::game::menu;

        PS2Runtime *g_rt = nullptr;
        uint64_t g_every = 0;
        uint64_t g_nextReport = 0, g_detailVb = ~0ull;
        uint32_t g_keyOk = 0, g_keyBad = 0, g_itemOk = 0, g_itemBad = 0;
        PS2Runtime::RecompiledFunction g_origSprite, g_origText;

        uint64_t vblank() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }
        uint32_t scene(const uint8_t *rdram) { return guestRead<uint32_t>(rdram, 0x00510FD0u); }

        std::string cstr(const uint8_t *rdram, uint32_t p, size_t max = 48)
        {
            std::string s;
            if (p < 0x00100000u || p >= 0x02000000u)
                return "?";
            for (size_t i = 0; i < max; ++i)
            {
                const uint8_t c = guestRead<uint8_t>(rdram, p + uint32_t(i));
                if (!c)
                    break;
                if (c < 0x20 || c >= 0x7F)
                {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\x%02x", c);
                    s += b;
                }
                else
                    s += char(c);
            }
            return s;
        }
        bool ptrOk(uint32_t p) { return p >= 0x00100000u && p < 0x02000000u; }

        // the name of entry i of a bank directory of strings (resources: texture names; fonts: font names)
        std::string dirName(const uint8_t *rdram, uint32_t dir, uint32_t i)
        {
            if (!ptrOk(dir))
                return "?";
            const BankDirectory d = guestRead<BankDirectory>(rdram, dir);
            if (i >= d.count || !ptrOk(d.entries))
                return "?";
            return cstr(rdram, guestRead<uint32_t>(rdram, d.entries + 4 * i), 24);
        }

        // at the first draw of a detail frame: the frame summary of the previous period and the banks
        bool startDetail(const uint8_t *rdram)
        {
            const uint64_t vb = vblank();
            if (vb == g_detailVb)
                return true;
            if (vb < g_nextReport)
                return false;
            g_nextReport = vb + g_every;
            g_detailVb = vb;
            std::fprintf(stderr, "[pes6:menu] vb%llu scene %u keys since last report: list key = pos.z + layout.z %u/%u, item key = list key %u/%u\n",
                         (unsigned long long)vb, scene(rdram), g_keyOk, g_keyOk + g_keyBad, g_itemOk, g_itemOk + g_itemBad);
            g_keyOk = g_keyBad = g_itemOk = g_itemBad = 0;
            uint32_t b = guestRead<uint32_t>(rdram, kBankList);
            for (int n = 0; ptrOk(b) && n < 64; ++n)
            {
                const LayoutBank B = guestRead<LayoutBank>(rdram, b);
                const BankFileHeader H = ptrOk(B.file) ? guestRead<BankFileHeader>(rdram, B.file) : BankFileHeader{};
                const BankDirectory L = ptrOk(B.layouts) ? guestRead<BankDirectory>(rdram, B.layouts) : BankDirectory{};
                const BankDirectory R = ptrOk(H.resources) ? guestRead<BankDirectory>(rdram, H.resources) : BankDirectory{};
                const BankDirectory G = ptrOk(H.groups) ? guestRead<BankDirectory>(rdram, H.groups) : BankDirectory{};
                const BankDirectory F = ptrOk(H.fonts) ? guestRead<BankDirectory>(rdram, H.fonts) : BankDirectory{};
                std::string res, fonts;
                for (uint32_t i = 0; i < R.count && i < 8; ++i)
                    res += (i ? "," : "") + dirName(rdram, H.resources, i);
                for (uint32_t i = 0; i < F.count && i < 4; ++i)
                    fonts += (i ? "," : "") + dirName(rdram, H.fonts, i);
                std::fprintf(stderr, "[pes6:menu] vb%llu bank 0x%x id 0x%08x layouts %u groups %u instances %d package %u textures %u [%s] fonts %u [%s]\n",
                             (unsigned long long)vb, b, (unsigned)B.id, L.count, G.count, B.instances, B.inPackage, R.count,
                             res.c_str(), F.count, fonts.c_str());
                b = B.next;
            }
            return true;
        }

        void spriteThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t a = GPR_U32(ctx, 4);
            const LayoutSprite S = guestRead<LayoutSprite>(rdram, a);
            if (ptrOk(S.layout))
            {
                const LayoutRecord L = guestRead<LayoutRecord>(rdram, S.layout);
                const float itemKey = ptrOk(S.item) ? guestRead<float>(rdram, S.item) : -1.0f;
                (S.listKey == S.pos.z + float(L.z) ? g_keyOk : g_keyBad)++;
                (itemKey == S.listKey ? g_itemOk : g_itemBad)++;
                if (startDetail(rdram))
                {
                    const LayoutBank B = ptrOk(S.bank) ? guestRead<LayoutBank>(rdram, S.bank) : LayoutBank{};
                    const AnimKey K = ptrOk(S.key) ? guestRead<AnimKey>(rdram, S.key) : AnimKey{};
                    const AnimGroup G = ptrOk(S.groupPtr) ? guestRead<AnimGroup>(rdram, S.groupPtr) : AnimGroup{};
                    std::fprintf(stderr,
                                 "[pes6:menu] vb%llu sprite 0x%x bank 0x%08x group %d keys %u end %u key %d/%u layout %u (%u frames, timer %d) "
                                 "play %u dir %u pos %.1f,%.1f,%.1f layout xy %.2f,%.2f z %d w %d listkey %.1f item %.1f scale %.2f,%.2f rot %.2f,%.2f,%.2f "
                                 "rgba %u,%u,%u,%u mul %.2f,%.2f,%.2f,%.2f mode %u vis %u layer %u parts %u texts %u anchors %u st+ %.3f,%.3f\n",
                                 (unsigned long long)vblank(), a, (unsigned)B.id, S.group, G.keyCount, G.endMode, S.keyIndex,
                                 G.keyCount, K.layout, K.frames, S.timer, S.playState, S.direction, S.pos.x, S.pos.y, S.pos.z,
                                 L.x / 16.0f, L.y / 16.0f, L.z, L.w, S.listKey, itemKey, S.scale.x, S.scale.y, S.rotation[0],
                                 S.rotation[1], S.rotation[2], S.rgba[0], S.rgba[1], S.rgba[2], S.rgba[3], S.colourMul[0],
                                 S.colourMul[1], S.colourMul[2], S.colourMul[3], S.colourMode, S.visible, S.layer, L.partCount,
                                 L.textCount, L.anchorCount, S.stScroll[0], S.stScroll[1]);
                    const uint32_t resDir = ptrOk(B.file) ? guestRead<BankFileHeader>(rdram, B.file).resources : 0u;
                    for (uint32_t i = 0; i < L.partCount && i < 6 && ptrOk(L.parts); ++i)
                    {
                        const uint32_t pp = guestRead<uint32_t>(rdram, L.parts + 4 * i);
                        if (!ptrOk(pp))
                            continue;
                        const LayoutPart P = guestRead<LayoutPart>(rdram, pp);
                        const PartInstance I = (i < S.partCount && ptrOk(S.parts)) ? guestRead<PartInstance>(rdram, S.parts + 0x14 * i) : PartInstance{};
                        int16_t v[3] = {}, st[2] = {};
                        if (ptrOk(P.vertices))
                            std::memcpy(v, rdram + (P.vertices & 0x01FFFFFFu), 6);
                        if (ptrOk(P.st))
                            std::memcpy(st, rdram + (P.st & 0x01FFFFFFu), 4);
                        const uint64_t xyz = ptrOk(I.xyz) ? guestRead<uint64_t>(rdram, I.xyz) : 0u;
                        const uint64_t gst = ptrOk(I.st) ? guestRead<uint64_t>(rdram, I.st) : 0u;
                        // expected GS x/y of vertex 0 without rotation/scale (GAME_MENUS.md §2.5)
                        const float ex = S.pos.x + L.x / 16.0f + P.x / 16.0f + v[0] / 16.0f;
                        const float ey = (S.pos.y + L.y / 16.0f + P.y / 16.0f + v[1] / 16.0f) * guestRead<float>(rdram, kYScale);
                        std::fprintf(stderr,
                                     "[pes6:menu] vb%llu   part %u tex %u \"%s\" verts %u colours %u cull %u/%u rgba %u,%u,%u,%u xy %.2f,%.2f z %d "
                                     "v0 %.2f,%.2f,%d st0 %.4f,%.4f | gs v0 x %.2f y %.2f z %u st %.4f,%.4f | expected x %.2f y %.2f\n",
                                     (unsigned long long)vblank(), i, P.resource, dirName(rdram, resDir, P.resource).c_str(),
                                     P.vertexCount, P.hasColours, P.cull, I.culled, P.rgba[0], P.rgba[1], P.rgba[2], P.rgba[3],
                                     P.x / 16.0f, P.y / 16.0f, P.z, v[0] / 16.0f, v[1] / 16.0f, v[2], st[0] / 4096.0f, st[1] / 4096.0f,
                                     (xyz & 0xFFFFu) / 16.0f - 2048.0f, ((xyz >> 16) & 0xFFFFu) / 16.0f - 2048.0f,
                                     unsigned(xyz >> 32), [&] { float f; uint32_t u = uint32_t(gst); std::memcpy(&f, &u, 4); return f; }(),
                                     [&] { float f; uint32_t u = uint32_t(gst >> 32); std::memcpy(&f, &u, 4); return f; }(), ex, ey);
                    }
                    for (uint32_t i = 0; i < L.anchorCount && i < 4 && ptrOk(L.anchors); ++i)
                    {
                        const LayoutAnchor A = guestRead<LayoutAnchor>(rdram, L.anchors + 0x0E * i);
                        std::fprintf(stderr, "[pes6:menu] vb%llu   anchor %u id %u xy %.2f,%.2f z %d wh %.2f,%.2f\n",
                                     (unsigned long long)vblank(), i, A.id, A.x / 16.0f, A.y / 16.0f, A.z, A.w / 16.0f, A.h / 16.0f);
                    }
                    for (uint32_t i = 0; i < L.textCount && i < 4 && ptrOk(L.textSlots); ++i)
                    {
                        const LayoutTextSlot T = guestRead<LayoutTextSlot>(rdram, L.textSlots + 0x18 * i);
                        std::fprintf(stderr, "[pes6:menu] vb%llu   textslot %u font %u kind %u xy %d,%d wh %d,%d outline %u colour %u string 0x%x unk14 %d\n",
                                     (unsigned long long)vblank(), i, T.font, T.kind, T.x, T.y, T.w, T.h, T.outline, T.colour,
                                     T.stringId, T.unk_14);
                    }
                }
            }
            g_origSprite(rdram, ctx, rt);
        }

        void textThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t a = GPR_U32(ctx, 4);
            if (startDetail(rdram))
            {
                const TextFull T = guestRead<TextFull>(rdram, a);
                const FontSlot F = ptrOk(T.fontSlot) ? guestRead<FontSlot>(rdram, T.fontSlot) : FontSlot{};
                const int d = F.descriptor;
                const FontDescriptor D = (d >= 0 && d < 32) ? guestRead<FontDescriptor>(rdram, kFontDescriptors + 12u * uint32_t(d)) : FontDescriptor{};
                const FontHeader H = ptrOk(F.data) ? guestRead<FontHeader>(rdram, F.data) : FontHeader{};
                const GlyphNode G = ptrOk(T.glyphFirst) ? guestRead<GlyphNode>(rdram, T.glyphFirst) : GlyphNode{};
                std::fprintf(stderr,
                             "[pes6:menu] vb%llu text 0x%x \"%s\" font %d/%d slot 0x%x desc %d \"%s\" file 0x%x cell %ux%u colours %u glyphs %u "
                             "pos %.1f,%.1f key %.1f box %.0f,%.0f scale %.2f,%.2f spacing %.1f,%.1f align 0x%x valign %u engine %u pages %u "
                             "outline %u fill %02x%02x%02x%02x rgba %u,%u,%u,%u alpha %.2f reveal %u vis %u | glyph0 code 0x%x gs x %.2f..%.2f y %.2f..%.2f z %d key %d\n",
                             (unsigned long long)vblank(), a, cstr(rdram, T.text).c_str(), T.fontId, T.fontResolved, T.fontSlot, d,
                             cstr(rdram, D.name, 4).c_str(), D.fileId, H.cellW, H.cellH, H.colours, T.glyphCount, T.x, T.y, T.key, T.boxW > 1e30f ? -1.0f : T.boxW,
                             T.boxH > 1e30f ? -1.0f : T.boxH, T.scaleX, T.scaleY, T.charSpacing, T.lineSpacing, T.align, T.valign,
                             T.engine, T.pageCount, T.outline, T.fill[0], T.fill[1], T.fill[2], T.fill[3], T.rgba[0], T.rgba[1], T.rgba[2],
                             T.rgba[3], T.alpha, T.revealOn, T.visible, G.code, G.screen[0][0] / 16.0f - 2048.0f, G.screen[3][0] / 16.0f - 2048.0f,
                             G.screen[0][1] / 16.0f - 2048.0f, G.screen[3][1] / 16.0f - 2048.0f, G.screen[0][2], G.screen[0][3]);
            }
            g_origText(rdram, ctx, rt);
        }

        void wrap(PS2Runtime &runtime, uint32_t addr, PS2Runtime::RecompiledFunction *orig, PS2Runtime::RecompiledFunction thunk)
        {
            *orig = runtime.lookupFunction(addr);
            runtime.replaceFunction(addr, thunk);
        }
    }

    void installMenuProbe(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_MENU_PROBE");
        if (!e || !*e)
            return;
        g_every = std::max<uint64_t>(1u, std::strtoull(e, nullptr, 10));
        if (!runtime.hasFunction(menu::fn::kSpriteDraw) || !runtime.hasFunction(menu::fn::kTextDraw))
            return;
        g_rt = &runtime;
        wrap(runtime, menu::fn::kSpriteDraw, &g_origSprite, spriteThunk);
        wrap(runtime, menu::fn::kTextDraw, &g_origText, textThunk);
        std::fprintf(stderr, "[pes6] PES6_MENU_PROBE every %llu vblanks\n", (unsigned long long)g_every);
    }
}
