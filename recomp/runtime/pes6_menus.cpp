// The menus and 2D screens in the wide picture (phase 2c, docs/GAME_MENUS.md §9).
//
//   PES6_MENUS=own       every 2D object the game draws outside the match (layout sprites, texts, primitive lists, icon
//                        lists, generic nodes) gets the anchor of where it belongs in the wide picture, carried in its
//                        own packet; the renderer (gs_fast_own_class.inl, menuMark) draws the 2D frames into our target
//                        with it, instead of showing the GS picture in 4:3 (with PES6_OWN_TARGET; in 4:3 the anchors do
//                        nothing and our target is the GS picture redrawn at our resolution)
//   PES6_MENUS_LOG=<vb>  diagnostics: every <vb> vblanks, the objects of one frame with their box and anchor
//
// How, without changing the game's state: the draw functions run as always; before an object's packet leaves (the
// entry of the next draw function, or of the packet send 0x1F5040: the same trick as pes6_hud.cpp) its block of the
// packet [cursor at entry, cursor now) gets the anchor in every A+D qword, in bits 72..127 that the GS ignores (magic
// 'HUD6' in bits 96..127, tag in bits 72..79, as the HUD's). The GS front end keeps the tag for the draws that follow
// (GSDrawState::hostTag) and the renderer reads it from the draw's state.
//
// The anchor of an object, from its box on the 4:3 screen (x from -256 to 256, the GS's 512 columns), in this order:
//   1. across the whole width (x0 <= -250 and x1 >= 250): stretched over the wide picture (backgrounds, bars);
//   2. the exceptions table (layout bank id + layout index, for a layout sprite);
//   3. inside a box drawn before it in the frame (the smallest, not stretched, less than 85% of the screen): the same
//      anchor (a panel's texts, icons, cursor move with it);
//   4. touching the left edge only (x0 <= -224): left side; the right edge only (x1 >= 224): right side;
//   5. else the centred 4:3 layout (the renderer takes a vertex on the 4:3 edge to the wide edge: a bar that starts at
//      the screen's edge still does).
// Anchors (tag bits 0..2; bit 3 = "decided by the menus' rule"): 1 left, 2 right, 3 centre, 5 stretched, 6 centre for a
// text (no vertex taken to the wide edge).
//
// With the options of docs/GAME_MENUS.md §10 (gsHwMenuOptions: PES6_MENUS_TEXT, _FILTER, _MIXED, _TEX, _TEX_DUMP) the
// qwords carry more, with 'MN6' in bits 104..127 instead of 'HUD6': the tag in 72..79 as above, flags in 80..87 (bit 0 a
// menus object, bit 1 a text's glyphs) and, on the TEX0 of a layout sprite's part, the id of the texture's name in the
// layout bank (88..103; names registered with gsHwMenuTexName, only with PES6_MENUS_TEX or _TEX_DUMP). Without the options
// the packets are as before.
#include "pes6_game_types.h"
#include "pes6_menu_types.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

bool gsHwLastFrame2D(); // gs_fast_metal.mm (runtime, private header gs_hw_present.h)
uint32_t gsHwMenuOptions();                        // gs_fast_metal.mm: PES6_MENUS_TEXT/_FILTER/_MIXED/_TEX/_TEX_DUMP
void gsHwMenuTexName(uint16_t id, const char *name); // gs_fast_metal.mm: the texture names' registry

namespace pes6
{
    namespace
    {
        using namespace pes6::game;

        constexpr uint64_t kTagMagic = 0x48554436ull; // 'HUD6' (gs_frontend.cpp)
        constexpr uint64_t kTagMagicMenus = 0x4D4E36ull; // 'MN6', with the options (gs_frontend.cpp)
        enum : uint8_t
        {
            kLeft = 1,
            kRight = 2,
            kCentre = 3,
            kStretch = 5,
            kCentreText = 6, // centred, a text: nothing taken to the wide edges (a glyph may touch the 4:3 edge)
        };
        constexpr float kEdge = 224.0f, kFull = 250.0f;

        // exceptions: a layout sprite of this bank (id as in LayoutBank::id) and layout index goes to this anchor
        struct Exception
        {
            uint32_t bank;
            int layout; // -1: every layout of the bank
            uint8_t anchor;
        };
        constexpr Exception kExceptions[] = {
            // the main menu (bank 12 of the package 0x10392): the highlighted category's bar reaches the left edge, but it
            // belongs to the centred list of modes
            {0x0C010392u, -1, kCentre},
        };

        PS2Runtime *g_rt = nullptr;
        bool g_on = false;
        uint64_t g_logEvery = 0, g_nextLog = 0, g_logVb = ~0ull;
        uint64_t vblank() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }
        bool ptrOk(uint32_t p) { return p >= 0x00100000u && p < 0x02000000u; }

        enum Kind : uint8_t
        {
            kSprite,
            kText,
            kPrimList,
            kGsState,
            kIcons,
            kNode,
            kKinds
        };
        const char *kindName(Kind k)
        {
            static const char *n[] = {"sprite", "text", "primlist", "gsstate", "icons", "node"};
            return n[k];
        }
        // where each draw function finds its DrawItem (the item's +0x1C is the packet cursor during the render) [F code]
        constexpr uint32_t kItemOffset[kKinds] = {0x34u, 0x58u, 0x0Cu, 0x34u, 0x20u, 0x1Cu};

        struct Pending
        {
            uint32_t obj = 0, cursor = 0, start = 0;
            Kind kind = kSprite;
        };
        Pending g_pending;
        struct Box
        {
            float x0, y0, x1, y1;
            uint8_t anchor;
        };
        std::vector<Box> g_sides; // this frame's boxes so far (not the stretched ones): containers of what follows
        uint64_t g_frameVb = ~0ull;
        uint64_t g_stats[kKinds][6] = {}, g_skipped = 0, g_named = 0;

        uint32_t g_lastBank = 0;
        int g_lastLayout = -1;
        uint8_t exceptionFor(uint8_t *rdram, const Pending &p)
        {
            g_lastBank = 0;
            g_lastLayout = -1;
            if (p.kind != kSprite)
                return 0u;
            const menu::LayoutSprite S = guestRead<menu::LayoutSprite>(rdram, p.obj);
            if (!ptrOk(S.bank) || !ptrOk(S.layout))
                return 0u;
            const menu::LayoutBank B = guestRead<menu::LayoutBank>(rdram, S.bank);
            const menu::BankDirectory L = ptrOk(B.layouts) ? guestRead<menu::BankDirectory>(rdram, B.layouts) : menu::BankDirectory{};
            int index = -1;
            for (uint32_t i = 0; i < L.count && i < 4096u && ptrOk(L.entries); ++i)
                if (guestRead<uint32_t>(rdram, L.entries + 4u * i) == S.layout)
                {
                    index = int(i);
                    break;
                }
            g_lastBank = uint32_t(B.id);
            g_lastLayout = index;
            for (const Exception &e : kExceptions)
                if (e.anchor && e.bank == uint32_t(B.id) && (e.layout < 0 || e.layout == index))
                    return e.anchor;
            return 0u;
        }

        // the A+D qwords of [start, end) (DMA tags with VIF DIRECT/DIRECTHL, then GIF tags; REF data elsewhere is
        // skipped) and the box of its XYZ2/XYZ3 writes on the screen (x from the centre, y in GS pixels from the centre)
        bool scan(uint8_t *rdram, uint32_t start, uint32_t end, std::vector<uint32_t> &ad, Box &box)
        {
            box = {1e9f, 1e9f, -1e9f, -1e9f, 0};
            uint32_t pos = start;
            while (pos + 16u <= end)
            {
                const uint8_t *h = getMemPtr(rdram, pos);
                if (!h)
                    return false;
                uint32_t vif2, dmaTag;
                std::memcpy(&vif2, h + 12, 4);
                std::memcpy(&dmaTag, h, 4);
                const uint32_t cmd = (vif2 >> 24) & 0x7Fu;
                if (cmd != 0x50u && cmd != 0x51u)
                {
                    pos += 16u;
                    continue;
                }
                const uint32_t id = (dmaTag >> 28) & 7u;
                if (id == 3u || id == 4u)
                {
                    pos += 16u;
                    continue;
                }
                const uint32_t n = (vif2 & 0xFFFFu) ? (vif2 & 0xFFFFu) : 0x10000u;
                const uint32_t dEnd = std::min(end, pos + 16u + n * 16u);
                uint32_t g = pos + 16u;
                while (g + 16u <= dEnd)
                {
                    const uint8_t *t = getMemPtr(rdram, g);
                    uint64_t lo, hi;
                    std::memcpy(&lo, t, 8);
                    std::memcpy(&hi, t + 8, 8);
                    const uint32_t nloop = uint32_t(lo & 0x7FFFu), flg = uint32_t((lo >> 58) & 3u);
                    uint32_t nreg = uint32_t((lo >> 60) & 15u);
                    if (nreg == 0u)
                        nreg = 16u;
                    g += 16u;
                    if (flg == 0u)
                    {
                        for (uint32_t k = 0; k < nloop * nreg && g + 16u <= dEnd; ++k, g += 16u)
                        {
                            const uint32_t reg = uint32_t((hi >> (4u * (k % nreg))) & 15u);
                            if (reg != 0xEu)
                                continue;
                            ad.push_back(g);
                            const uint8_t *q = getMemPtr(rdram, g);
                            const uint8_t addr = q[8];
                            if (addr == 0x05u || addr == 0x0Du || addr == 0x04u || addr == 0x0Cu)
                            {
                                uint64_t v;
                                std::memcpy(&v, q, 8);
                                float x = float(v & 0xFFFFu) / 16.0f - 2048.0f, y = float((v >> 16) & 0xFFFFu) / 16.0f - 2048.0f;
                                // (the visible part only: parts of a layout far off the screen, e.g. a list's rows
                                // scrolled away, would make a column panel span the screen)
                                if (std::fabs(x) > 300.0f || std::fabs(y) > 300.0f)
                                    continue;
                                x = std::clamp(x, -256.0f, 256.0f);
                                y = std::clamp(y, -256.0f, 256.0f);
                                box.x0 = std::min(box.x0, x);
                                box.x1 = std::max(box.x1, x);
                                box.y0 = std::min(box.y0, y);
                                box.y1 = std::max(box.y1, y);
                            }
                        }
                    }
                    else if (flg == 1u)
                        g += (nloop * nreg * 8u + 15u) & ~15u;
                    else
                        g += nloop * 16u;
                }
                pos = dEnd;
            }
            return true;
        }

        // the texture names (phase 2c options): name -> id (1..), registered with the renderer
        std::vector<std::pair<std::string, uint16_t>> g_names;
        uint16_t nameId(const std::string &n)
        {
            for (const auto &kv : g_names)
                if (kv.first == n)
                    return kv.second;
            if (g_names.size() >= 0xFFFEu)
                return 0u;
            const uint16_t id = uint16_t(g_names.size() + 1u);
            g_names.emplace_back(n, id);
            gsHwMenuTexName(id, n.c_str());
            return id;
        }
        // the name of the texture a layout sprite's part draws with: the bank resource whose texture node holds this TEX0
        // (node +0x10, written into the packet by the draw), its name from the bank file's resource directory
        uint16_t texNameFor(uint8_t *rdram, uint32_t sprite, uint64_t tex0)
        {
            const menu::LayoutSprite S = guestRead<menu::LayoutSprite>(rdram, sprite);
            if (!ptrOk(S.bank))
                return 0u;
            const menu::LayoutBank B = guestRead<menu::LayoutBank>(rdram, S.bank);
            if (!ptrOk(B.file) || !ptrOk(B.resources))
                return 0u;
            const menu::BankFileHeader F = guestRead<menu::BankFileHeader>(rdram, B.file);
            if (!ptrOk(F.resources))
                return 0u;
            const menu::BankDirectory names = guestRead<menu::BankDirectory>(rdram, F.resources);
            // (address, width, format, size and CLUT address; not the CLUT load control)
            constexpr uint64_t kMask = ((1ull << 34) - 1ull) | (0x3FFFull << 37);
            for (uint32_t i = 0; i < names.count && i < 256u && ptrOk(names.entries); ++i)
            {
                const menu::BankResource r = guestRead<menu::BankResource>(rdram, B.resources + 8u * i);
                if (!ptrOk(r.node) || ((guestRead<uint64_t>(rdram, r.node + 0x10u) ^ tex0) & kMask) != 0u)
                    continue;
                const uint32_t np = guestRead<uint32_t>(rdram, names.entries + 4u * i);
                if (!ptrOk(np))
                    return 0u;
                std::string n;
                for (uint32_t k = 0; k < 64u; ++k)
                {
                    const char c = char(guestRead<uint8_t>(rdram, np + k));
                    if (!c)
                        break;
                    n += c;
                }
                return n.empty() ? 0u : nameId(n);
            }
            return 0u;
        }

        void finalize(uint8_t *rdram)
        {
            const Pending p = g_pending;
            g_pending = Pending{};
            if (!p.obj)
                return;
            const uint32_t end = guestRead<uint32_t>(rdram, p.cursor);
            if (end <= p.start || end - p.start > 0x80000u)
                return;
            std::vector<uint32_t> ad;
            Box b;
            if (!scan(rdram, p.start, end, ad, b) || ad.empty())
            {
                ++g_skipped;
                return;
            }
            const uint64_t vb = vblank();
            if (vb != g_frameVb)
            {
                g_frameVb = vb;
                g_sides.clear();
            }
            const bool hasBox = b.x0 <= b.x1;
            const uint8_t ex = exceptionFor(rdram, p);
            uint8_t a = hasBox && b.x0 <= -kFull && b.x1 >= kFull ? kStretch : ex;
            if (!a && hasBox)
            {
                // the smallest box drawn before that holds this one
                float best = 1e30f;
                for (const Box &s : g_sides)
                    if ((s.x1 - s.x0) * (s.y1 - s.y0) < 0.85f * 512.0f * 512.0f && b.x0 >= s.x0 - 2.0f && b.x1 <= s.x1 + 2.0f && b.y0 >= s.y0 - 2.0f && b.y1 <= s.y1 + 2.0f)
                    {
                        const float area = (s.x1 - s.x0) * (s.y1 - s.y0);
                        if (area < best)
                        {
                            best = area;
                            a = s.anchor;
                        }
                    }
            }
            if (!a && hasBox)
                a = (b.x0 <= -kEdge) == (b.x1 >= kEdge) ? kCentre : b.x0 <= -kEdge ? kLeft : kRight;
            if (!a)
                a = kCentre; // (no vertices: a state object; its anchor does not matter)
            if (hasBox && a != kStretch)
            {
                b.anchor = a;
                g_sides.push_back(b);
            }
            if (a == kCentre && p.kind == kText)
                a = kCentreText;
            ++g_stats[p.kind][a == kCentreText ? 3u : std::min<uint8_t>(a, 5u)];
            const uint64_t tag = uint64_t(a | 8u);
            const uint32_t opts = gsHwMenuOptions();
            const uint64_t flags = 1u | (p.kind == kText ? 2u : 0u);
            for (uint32_t q : ad)
            {
                uint8_t *m = getMemPtr(rdram, q);
                uint64_t hi;
                std::memcpy(&hi, m + 8, 8);
                if (!opts)
                    hi = (hi & 0xFFu) | (tag << 8) | (kTagMagic << 32);
                else
                {
                    uint64_t name = 0;
                    if ((opts & 24u) && p.kind == kSprite && ((hi & 0xFFu) == 0x06u || (hi & 0xFFu) == 0x07u))
                    {
                        uint64_t lo;
                        std::memcpy(&lo, m, 8);
                        name = texNameFor(rdram, p.obj, lo);
                        if (name)
                            ++g_named;
                    }
                    hi = (hi & 0xFFu) | (tag << 8) | (flags << 16) | (name << 24) | (kTagMagicMenus << 40);
                }
                std::memcpy(m + 8, &hi, 8);
            }
            if (vb == g_logVb)
                std::fprintf(stderr, "[pes6:menus] vb%llu %s 0x%x bank 0x%08x layout %d box %.0f,%.0f..%.0f,%.0f anchor %u (%zu A+D)\n",
                             (unsigned long long)vb, kindName(p.kind), p.obj, g_lastBank, g_lastLayout, b.x0, b.y0, b.x1, b.y1, unsigned(a), ad.size());
        }

        PS2Runtime::RecompiledFunction g_orig[kKinds], g_origSend;
        constexpr uint32_t kDraw[kKinds] = {kDrawSprite, kDrawText, kDrawPrimList, kDrawGsState, kDrawQuadList0, kDrawNode1};

        void begin(uint8_t *rdram, R5900Context *ctx, Kind k)
        {
            if (g_pending.obj)
                finalize(rdram);
            const uint32_t obj = GPR_U32(ctx, 4);
            // the pre-match (5), the match (8) and the entrance (9) mix 2D frames (formation, results) with 3D ones, whose
            // 2D is drawn over the 3D and placed by the presenter as before (gs_fast_interp.inl, finalPublishHud; the
            // match HUD by pes6_hud.cpp): there, only while the renderer's newest frame was a 2D one
            const uint32_t scene = guestRead<uint32_t>(rdram, 0x00510FD0u);
            if (!ptrOk(obj) || ((scene == 5u || scene == 8u || scene == 9u) && !gsHwLastFrame2D()))
                return;
            const uint32_t item = guestRead<uint32_t>(rdram, obj + kItemOffset[k]);
            if (!ptrOk(item))
                return;
            const uint32_t cursor = guestRead<uint32_t>(rdram, item + 0x1Cu);
            if (!ptrOk(cursor))
                return;
            const uint64_t vb = vblank();
            if (g_logEvery && vb >= g_nextLog && vb != g_logVb)
            {
                g_logVb = vb;
                g_nextLog = vb + g_logEvery;
                std::string s;
                for (int i = 0; i < kKinds; ++i)
                {
                    char b[96];
                    std::snprintf(b, sizeof b, " %s %llu/%llu/%llu/%llu", kindName(Kind(i)), (unsigned long long)g_stats[i][1],
                                  (unsigned long long)g_stats[i][2], (unsigned long long)g_stats[i][3], (unsigned long long)g_stats[i][5]);
                    s += b;
                }
                std::fprintf(stderr, "[pes6:menus] vb%llu scene %u objects left/right/centre/stretched:%s, blocks not parsed %llu%s\n",
                             (unsigned long long)vb, scene, s.c_str(), (unsigned long long)g_skipped,
                             gsHwMenuOptions() ? (", named textures " + std::to_string(g_names.size()) + " (" + std::to_string(g_named) + " TEX0)").c_str() : "");
            }
            g_pending.obj = obj;
            g_pending.kind = k;
            g_pending.cursor = cursor;
            g_pending.start = guestRead<uint32_t>(rdram, cursor);
        }
        template <int K>
        void drawThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            begin(rdram, ctx, Kind(K));
            g_orig[K](rdram, ctx, rt);
        }
        void node2Thunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);
        PS2Runtime::RecompiledFunction g_origNode2;
        void node2Thunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            begin(rdram, ctx, kNode);
            g_origNode2(rdram, ctx, rt);
        }
        void sendThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_pending.obj)
                finalize(rdram);
            g_origSend(rdram, ctx, rt);
        }
        void wrap(PS2Runtime &runtime, uint32_t addr, PS2Runtime::RecompiledFunction *orig, PS2Runtime::RecompiledFunction thunk)
        {
            *orig = runtime.lookupFunction(addr);
            runtime.replaceFunction(addr, thunk);
        }
    }

    void installMenus(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_MENUS");
        g_on = e && std::strcmp(e, "own") == 0;
        if (!g_on)
            return;
        if (const char *l = std::getenv("PES6_MENUS_LOG"))
            g_logEvery = std::strtoull(l, nullptr, 10);
        constexpr uint32_t kPacketSend = 0x001F5040u, kDrawNode2Fn = kDrawNode2;
        for (uint32_t a : kDraw)
            if (!runtime.hasFunction(a))
                return;
        if (!runtime.hasFunction(kPacketSend) || !runtime.hasFunction(kDrawNode2Fn))
            return;
        g_rt = &runtime;
        const PS2Runtime::RecompiledFunction t[kKinds] = {drawThunk<0>, drawThunk<1>, drawThunk<2>, drawThunk<3>, drawThunk<4>, drawThunk<5>};
        for (int i = 0; i < kKinds; ++i)
            wrap(runtime, kDraw[i], &g_orig[i], t[i]);
        wrap(runtime, kDrawNode2Fn, &g_origNode2, node2Thunk);
        wrap(runtime, kPacketSend, &g_origSend, sendThunk);
        std::fprintf(stderr, "[pes6] PES6_MENUS=own: the menus' 2D objects carry their anchor in the wide picture (options 0x%x)\n", gsHwMenuOptions());
    }
}
