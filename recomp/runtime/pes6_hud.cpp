// The match HUD drawn by us from the game's data (phase 2b, docs/GAME_HUD.md §9).
//
//   PES6_HUD=own        our HUD: the quads of the match HUD's two primitive lists (keys 4251/4250 in layer 3: clock,
//                       score, radar) are made from HudState, the game's data read at each tick, with the game's own
//                       textures (TEX0 of each element's texture record, so the atlas in the game's VRAM), and every
//                       quad of the two lists carries its anchor for the wide picture (left, right, centre, or over the
//                       3D for the marker of the controlled player and the off-screen arrows)
//   PES6_HUD_CHECK=1    the checker: what the game draws (its quads, decoded: digits, positions, UV, colour) against
//                       what we make from HudState; "[pes6:hud] check ..." lines (with or without own)
//   PES6_HUD_DUMP=<vb>  diagnostics: the packet of the two lists at the first match frame from vblank <vb>
//
// How, without changing the game's RAM: the draw function of a primitive list (0x1ECAA0) runs as always, so the
// textures are made resident and the packet is written; before the packet leaves (the entry of the next draw function
// of the layer, or of the packet send 0x1F5040, both before any DMA) the quads of the elements we draw are rewritten
// in place, block for block (same size, same GIF tags): the game's state and the GS state after the packet are the
// same as without us, only the packet's bytes differ. An element we do not draw keeps the game's bytes (fallback per
// element); a list we do not recognise is left alone. The anchor travels in the A+D qword of TEX0, in bits 72..127
// that the GS ignores (magic 'HUD6' in bits 96..127, the tag in bits 72..79): the runtime's GS front end keeps it
// for the draws that follow (GSDrawState::hostTag, reset at each GIF tag and by a TEX0 without it) and the presenter
// (PES6_FINAL) places those triangles by it instead of guessing groups of triangles.
#include "pes6_game_types.h"
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace pes6
{
    namespace
    {
        using namespace pes6::game;

        bool g_own = false, g_check = false;
        uint64_t g_dumpVb = ~0ull;
        PS2Runtime *g_rt = nullptr;
        uint64_t vblank() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }

        // ---- the anchor tag (also in the runtime: gs_frontend.cpp, gs_fast_interp.inl) --------------------------
        constexpr uint64_t kTagMagic = 0x48554436ull; // 'HUD6', bits 96..127 of the A+D qword
        enum Anchor : uint8_t
        {
            kLeft = 1,   // to the left side of the wide picture (clock)
            kRight = 2,  // to the right side (score)
            kCentre = 3, // the 4:3 layout, centred (radar)
            kFollow = 4, // over the 3D: its centre where the stretched 3D is shown (marker, off-screen arrows)
        };
        // tag byte: anchor in bits 0..2, bit 3 = drawn by us (else the game's bytes, anchored), group in bits 4..7
        uint8_t tag(Anchor a, bool ours, unsigned group = 0) { return uint8_t(a | (ours ? 8u : 0u) | ((group & 15u) << 4)); }

        // ---- HudState: the game's data for the HUD, read once per frame (at the first HUD list) ------------------
        struct HudState
        {
            uint64_t vb = ~0ull;
            int goals[2] = {};          // shown left / right (the HUD's copies)
            int minutes = 0, seconds = 0, period = 0;
            int16_t periodUv[4] = {};   // label of the period: u, v (from the game's table)
            uint32_t radarMode = 0;
            float origin[2] = {}, scale[2] = {};
            float player[23][2] = {};   // the players' positions 1..22 (x +0xE0, z +0xE8, game units) and the ball's [0]
            int padPlayer[8] = {};      // controlled player id per pad (0: none)
            int radarPhase = -1;        // which team's dots come first in the list (0: the second team, 1: the first)
        };
        HudState g_st;
        uint32_t g_gp = 0; // the game's gp (the radar's counter is at gp - 19152)

        // the players and the ball at the start of the frame (the scene dispatcher): the radar is
        // updated before the match moves them, so it shows these (read later in the frame they are one tick newer)
        struct FrameStart
        {
            float player[23][2] = {};
        };
        FrameStart g_frameStart;
        void onFrameStart(const SceneTick &t)
        {
            if (t.st[0] != 8u)
                return;
            const uint8_t *rdram = t.rdram;
            FrameStart &f = g_frameStart;
            // the players (0x58E5B0 + id * 0x240) and the ball (*0x3E7574 + 0x10/0x18), as the radar takes them
            for (uint32_t id = 1; id <= 22; ++id)
            {
                f.player[id][0] = guestRead<float>(rdram, 0x0058E5B0u + id * 0x240u + 0xE0u);
                f.player[id][1] = guestRead<float>(rdram, 0x0058E5B0u + id * 0x240u + 0xE8u);
            }
            if (const uint32_t ball = guestRead<uint32_t>(rdram, 0x003E7574u))
            {
                f.player[0][0] = guestRead<float>(rdram, ball + 0x10u);
                f.player[0][1] = guestRead<float>(rdram, ball + 0x18u);
            }
        }

        void readState(const uint8_t *rdram)
        {
            HudState &s = g_st;
            s.vb = vblank();
            s.goals[0] = guestRead<int16_t>(rdram, hud::kGoalsLeft);
            s.goals[1] = guestRead<int16_t>(rdram, hud::kGoalsRight);
            s.minutes = guestRead<int16_t>(rdram, hud::kMinutes);
            s.seconds = guestRead<int16_t>(rdram, hud::kSeconds);
            s.period = guestRead<int16_t>(rdram, hud::kPeriod);
            if (s.period >= 0 && s.period < 16)
                for (int i = 0; i < 4; ++i)
                    s.periodUv[i] = guestRead<int16_t>(rdram, hud::kPeriodUv + uint32_t(s.period) * 8u + uint32_t(i) * 2u);
            const uint32_t m = s.radarMode = guestRead<uint32_t>(rdram, hud::kRadarMode);
            if (m < 4u)
            {
                // the radar's own formula (0xC916B0 -> 0xC90910)
                const float x0 = guestRead<float>(rdram, hud::kRadarRect + 16u * m), y0 = guestRead<float>(rdram, hud::kRadarRect + 16u * m + 4u);
                const float w = guestRead<float>(rdram, hud::kRadarRect + 16u * m + 8u), h = guestRead<float>(rdram, hud::kRadarRect + 16u * m + 12u);
                const float a = guestRead<float>(rdram, hud::kRadarHalf + 8u * m), b = guestRead<float>(rdram, hud::kRadarHalf + 8u * m + 4u);
                const float c = guestRead<float>(rdram, hud::kRadarScale + 8u * m), d = guestRead<float>(rdram, hud::kRadarScale + 8u * m + 4u);
                const float hw = w / 2.0f, hh = (h + h) / 2.0f;
                s.origin[0] = x0 + hw;
                s.origin[1] = y0 + hh;
                s.scale[0] = c * (hw / a);
                s.scale[1] = d * (hh / b);
            }
            std::memcpy(s.player, g_frameStart.player, sizeof(s.player));
            // (the cursors as they are now: the pads' players change before the radar's update in the frame)
            for (int p = 0; p < 8; ++p)
            {
                const uint8_t id = guestRead<uint8_t>(rdram, hud::kPadCursors + uint32_t(p) * 0x28u + 0x10u);
                s.padPlayer[p] = id >= 1u && id <= 22u ? int(id) : 0;
            }
            // the radar's draw order (0xC91AA8): a counter per update, every 16 updates the other team's dots on top
            s.radarPhase = g_gp ? int((guestRead<uint32_t>(rdram, g_gp - 19152u) >> 4) & 1u) : -1;
        }
        // a player's (id 1..22) or the ball's (0) position on the radar in HUD units; mode 0 only (the one seen live,
        // 0.03 px RMS in phase 1): modes 1..3 swap or mirror the axes (0xC90910) and fall back to the game until seen
        bool radarPos(int id, float &x, float &y)
        {
            const HudState &s = g_st;
            if (id < 0 || id > 22 || s.radarMode != 0u)
                return false;
            x = s.player[id][0] * s.scale[0]; // relative to the radar's origin (the elements' offset)
            y = s.player[id][1] * s.scale[1];
            return true;
        }

        // ---- roles of the elements (by index in the list; checked by size and position) --------------------------
        enum Role : uint8_t
        {
            kNone,          // not ours: the game's bytes, no tag
            kAnchorOnly,    // the game's bytes with our anchor (content not understood or not needed)
            kRadarFrame, kRadarDot, kRadarBall, kRadarPad, kEmblem, kScoreDigit, kScoreSep, kPeriodLabel, kClockDigit, kClockColon,
        };
        struct Slot
        {
            Role role = kNone;
            Anchor anchor = kCentre;
            int arg = 0;   // digit position, pad, mirror, ...
            unsigned group = 0;
        };
        // list 4250 (82 elements) and 4251 (24 elements) of the exhibition match, docs/GAME_HUD.md §9
        Slot slot4250(int i)
        {
            if (i < 16)
                return {kAnchorOnly, kFollow, 0, unsigned(i / 2)};   // marker + pad number per pad
            if (i < 24)
                return {kRadarPad, kCentre, i - 16};                 // controlled player on the radar, per pad
            if (i < 46)
                return {kRadarDot, kCentre, i - 24}; // place in the draw order
            if (i == 46)
                return {kRadarBall, kCentre};
            if (i == 47)
                return {kAnchorOnly, kLeft};                         // shot gauge of the left panel
            if (i == 48)
                return {kAnchorOnly, kRight};
            if (i < 57)
                return {kAnchorOnly, kFollow, 0, unsigned(8 + (i - 49))}; // off-screen arrows (groups 8..15)
            if (i < 61)
                return {kEmblem, kRight, i - 57};                    // team emblems: shadow, emblem, shadow, emblem
            if (i < 65)
                return {kScoreDigit, kRight, i - 61};                // left ones, left tens, right ones, right tens
            if (i == 65)
                return {kPeriodLabel, kLeft};
            if (i < 70)
                return {kClockDigit, kLeft, i - 66};                 // minutes ones, minutes tens, seconds ones, seconds tens
            if (i == 70)
                return {kAnchorOnly, kLeft};                         // a label under the clock (hidden so far)
            if (i < 76)
                return {kAnchorOnly, kLeft};                         // left panel: name, role, bar, indicator, icon
            if (i < 81)
                return {kAnchorOnly, kRight};
            return {kNone, kCentre};                                 // 86x34 at (100,-200), hidden so far: not known
        }
        Slot slot4251(int i)
        {
            if (i < 2)
                return {kRadarFrame, kCentre, i};
            if (i == 2)
                return {kScoreSep, kRight};
            if (i == 3)
                return {kClockColon, kLeft};
            if (i < 14)
                return {kAnchorOnly, kLeft};                         // left panel: background, frame, bars
            return {kAnchorOnly, kRight};
        }
        const char *roleName(Role r)
        {
            static const char *n[] = {"none", "anchor", "radar-frame", "radar-dot", "radar-ball", "radar-pad", "emblem", "score-digit",
                                      "score-sep", "period", "clock-digit", "clock-colon"};
            return n[r];
        }

        // ---- one quad, as the type-1 emitter 0x1ED030 writes it ----------------------------------------------------
        struct Quad
        {
            float x[4], y[4];        // HUD units: corners 0 (x0,y0), 1 (x1,y0), 2 (x0,y1), 3 (x1,y1), relative to off
            float off[2];            // the element's offset (0x1EBF50 adds it to each corner, then scales y)
            float u[4], v[4];        // texels
            uint8_t rgba[4];
        };
        Quad rect(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, const uint8_t *rgba)
        {
            Quad q{{x0, x1, x0, x1}, {y0, y0, y1, y1}, {0.0f, 0.0f}, {u0, u1, u0, u1}, {v0, v0, v1, v1}, {rgba[0], rgba[1], rgba[2], rgba[3]}};
            return q;
        }
        const uint8_t kWhite[4] = {255, 255, 255, 255}, kBlack[4] = {0, 0, 0, 255};

        // our quad for an element, from HudState; false = not ours this frame (fallback to the game's bytes)
        bool makeQuad(const uint8_t *rdram, const Slot &sl, uint32_t el, Quad &q)
        {
            const HudState &s = g_st;
            const PrimElement E = guestRead<PrimElement>(rdram, el);
            switch (sl.role)
            {
            case kRadarFrame: // (132,1) 123x46, the second mirrored below the origin
                if (sl.arg == 0)
                    q = rect(-62, 115, 61, 161, 132, 1, 255, 47, kWhite);
                else
                    q = rect(-62, 207, 61, 161, 132, 1, 255, 47, kWhite);
                return true;
            case kRadarDot: // 22 dots sorted by draw order (0xC91AA8): phase 1 the first team (ids 1..11) then the second
            case kRadarBall: // (12..22), phase 0 the other way round; colours: the team's, as the game set them (in the element)
            {
                int id = 0;
                if (sl.role == kRadarDot)
                {
                    if (s.radarPhase < 0)
                        return false;
                    const int k = sl.arg; // 0..21
                    id = s.radarPhase == 1 ? 1 + k : (k < 11 ? 12 + k : 1 + (k - 11));
                }
                float x, y;
                if (!radarPos(id, x, y))
                    return false;
                if (sl.role == kRadarDot)
                    q = rect(x - 5, y - 5, x + 5, y + 5, 18, 101, 26, 109, E.rgba[0]);
                else
                    q = rect(x - 8, y - 8, x + 8, y + 8, 1, 101, 17, 117, E.rgba[0]);
                q.off[0] = s.origin[0];
                q.off[1] = s.origin[1];
                return true;
            }
            case kRadarPad:
            {
                // the dot of the player this pad controls, in the pad's colour (the game's palette, kept in the element)
                const int id = s.padPlayer[sl.arg];
                if (id < 1)
                    return false;
                float x, y;
                if (!radarPos(id, x, y))
                    return false;
                q = rect(x - 7, y - 7, x + 7, y + 7, 18, 110, 26, 118, E.rgba[0]);
                q.off[0] = s.origin[0];
                q.off[1] = s.origin[1];
                return true;
            }
            case kEmblem: // the teams' emblems 24x24 (the texture is the team's), each with its black shadow 1 px down-right
            {
                static const float ex[4] = {123, 122, 200, 199}, ey[4] = {-211, -212, -211, -212};
                const int a = sl.arg;
                q = rect(ex[a], ey[a], ex[a] + 24, ey[a] + 24, 0, 0, 32, 32, (a & 1) ? kWhite : kBlack);
                return true;
            }
            case kScoreDigit:
            {
                if (sl.arg & 1)
                    return false; // the tens: not seen yet (10 goals or more), the game's
                const int g = s.goals[sl.arg >> 1];
                if (g < 0 || g > 9)
                    return false;
                const float x = sl.arg == 0 ? 155.0f : 182.0f;
                q = rect(x, -207, x + 10, -193, float(87 + 10 * g), 177, float(97 + 10 * g), 191, kWhite);
                return true;
            }
            case kScoreSep:
                q = rect(169, -208, 176, -192, 194, 177, 201, 193, kWhite);
                return true;
            case kClockColon:
                q = rect(-163, -207, -157, -193, 186, 176, 192, 192, kWhite);
                return true;
            case kPeriodLabel:
            {
                const float u = s.periodUv[0], v = s.periodUv[1];
                if (u <= 0 || v <= 0)
                    return false;
                q = rect(-229, -207, -189, -189, u, v, u + 40, v + 18, kWhite);
                return true;
            }
            case kClockDigit:
            {
                if (s.minutes < 0 || s.minutes > 99 || s.seconds < 0 || s.seconds > 59)
                    return false;
                static const float cx[4] = {-173, -183, -145, -155};
                const int d = sl.arg == 0 ? s.minutes % 10 : sl.arg == 1 ? s.minutes / 10 : sl.arg == 2 ? s.seconds % 10 : s.seconds / 10;
                q = rect(cx[sl.arg], -207, cx[sl.arg] + 10, -193, float(87 + 10 * d), 177, float(97 + 10 * d), 191, kWhite);
                return true;
            }
            default:
                return false;
            }
        }

        // ---- the packet: blocks of the type-1 emitter (TEX0, RGBAQ, 4 x (UV, XYZ3/XYZ3/XYZ2/XYZ2)) ------------------
        struct Block
        {
            uint32_t addr = 0; // guest address of its TEX0 qword
        };
        constexpr uint8_t kBlockRegs[10] = {0x06, 0x01, 0x03, 0x0D, 0x03, 0x0D, 0x03, 0x05, 0x03, 0x05};

        // the A+D qwords of the packet's PACKED A+D GIF tags (inside the VIF DIRECT/DIRECTHL blocks that follow their DMA CNT
        // tag; a REF/REFS tag points to data elsewhere: the textures' images), cut into blocks
        bool findBlocks(uint8_t *rdram, uint32_t start, uint32_t end, std::vector<Block> &out)
        {
            std::vector<uint32_t> ad; // addresses of A+D qwords, in order
            uint32_t pos = start;
            while (pos + 16u <= end)
            {
                const uint8_t *h = getMemPtr(rdram, pos);
                if (!h)
                    return false;
                uint32_t vif2;
                std::memcpy(&vif2, h + 12, 4);
                const uint32_t cmd = (vif2 >> 24) & 0x7Fu;
                if (cmd != 0x50u && cmd != 0x51u)
                {
                    pos += 16u;
                    continue;
                }
                const uint32_t n = (vif2 & 0xFFFFu) ? (vif2 & 0xFFFFu) : 0x10000u;
                uint32_t dmaTag;
                std::memcpy(&dmaTag, h, 4);
                const uint32_t id = (dmaTag >> 28) & 7u;
                if (id == 3u || id == 4u)
                {
                    pos += 16u; // DMA REF/REFS: the DIRECT data is elsewhere (texture uploads), not in this packet
                    continue;
                }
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
                        const bool allAd = nreg == 1u && (hi & 15u) == 0xEu;
                        for (uint32_t k = 0; k < nloop * nreg && g + 16u <= dEnd; ++k, g += 16u)
                            if (allAd)
                                ad.push_back(g);
                    }
                    else if (flg == 1u)
                        g += (nloop * nreg * 8u + 15u) & ~15u;
                    else
                        g += nloop * 16u;
                }
                pos = dEnd;
            }
            for (size_t i = 0; i < ad.size();)
            {
                bool ok = i + 10u <= ad.size();
                for (size_t k = 0; ok && k < 10u; ++k)
                    ok = ad[i + k] == ad[i] + 16u * uint32_t(k) && getMemPtr(rdram, ad[i + k] + 8u)[0] == kBlockRegs[k];
                if (ok)
                {
                    out.push_back(Block{ad[i]});
                    i += 10u;
                }
                else if (getMemPtr(rdram, ad[i] + 8u)[0] == 0x06u)
                    return false; // a TEX0 that does not start a block of the known shape: not this emitter
                else
                    ++i;
            }
            return true;
        }

        // our 10 qwords for the block, the Z of the game's own (the list's depth)
        void encode(const Quad &q, uint64_t tex0, uint32_t z, uint8_t tagByte, uint64_t out[20], float ys)
        {
            const auto ad = [&](int k, uint64_t data, uint64_t reg) { out[2 * k] = data; out[2 * k + 1] = reg; };
            ad(0, tex0, 0x06u | (uint64_t(tagByte) << 8) | (kTagMagic << 32));
            const auto c = [&](int i) { return uint64_t((unsigned(q.rgba[i]) * 128u) / 255u); };
            const float one = 1.0f;
            uint32_t qbits;
            std::memcpy(&qbits, &one, 4);
            ad(1, c(0) | (c(1) << 8) | (c(2) << 16) | (c(3) << 24) | (uint64_t(qbits) << 32), 0x01u);
            for (int v = 0; v < 4; ++v)
            {
                const uint64_t uv = uint64_t(uint32_t(q.u[v] * 16.0f) & 0x3FFFu) | (uint64_t(uint32_t(q.v[v] * 16.0f) & 0x3FFFu) << 16);
                // 0x1EBF50: GS = 2048 + x and 2048 + y * ys, to 12.4 fixed point (truncated), half a pixel up-left
                const float px = q.x[v] + q.off[0], py = q.y[v] + q.off[1];
                const int32_t gx = int32_t((px + 2048.0f) * 16.0f) - 8, gy = int32_t((py * ys + 2048.0f) * 16.0f) - 8;
                const uint64_t xyz = uint64_t(uint32_t(gx) & 0xFFFFu) | (uint64_t(uint32_t(gy) & 0xFFFFu) << 16) | (uint64_t(z) << 32);
                ad(2 + 2 * v, uv, 0x03u);
                ad(3 + 2 * v, xyz, v < 2 ? 0x0Du : 0x05u);
            }
        }

        // ---- the checker ---------------------------------------------------------------------------------------------
        struct RoleStats { uint64_t drawn = 0, same = 0, differ = 0, fallback = 0; };
        RoleStats g_stats[16];
        uint64_t g_frames = 0, g_listsSkipped = 0, g_anchored = 0, g_untagged = 0, g_nextReport = 0;
        int g_detailLeft[16] = {4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4};
        void decodeBlock(const uint8_t *b, char *out, size_t n, float ys)
        {
            uint64_t w[20];
            std::memcpy(w, b, sizeof(w));
            const auto X = [&](int v) { return float(int(w[2 * (3 + 2 * v)] & 0xFFFFu)) / 16.0f - 2048.0f; };
            const auto Y = [&](int v) { return (float(int((w[2 * (3 + 2 * v)] >> 16) & 0xFFFFu)) / 16.0f - 2048.0f) / ys; };
            const auto U = [&](int v) { return float(w[2 * (2 + 2 * v)] & 0x3FFFu) / 16.0f; };
            const auto V = [&](int v) { return float((w[2 * (2 + 2 * v)] >> 16) & 0x3FFFu) / 16.0f; };
            std::snprintf(out, n, "xy %.2f,%.2f..%.2f,%.2f uv %.1f,%.1f..%.1f,%.1f rgbaq %08llx tex0 %llx", X(0), Y(0), X(3), Y(3), U(0), V(0), U(3), V(3),
                          (unsigned long long)(w[2] & 0xFFFFFFFFu), (unsigned long long)w[0]);
        }
        void report(bool force)
        {
            const uint64_t vb = vblank();
            if (!force && vb < g_nextReport)
                return;
            g_nextReport = vb + 250u;
            std::string r;
            for (int i = 2; i < 12; ++i)
            {
                const RoleStats &s = g_stats[i];
                if (!s.drawn && !s.fallback)
                    continue;
                char b[96];
                std::snprintf(b, sizeof(b), " %s %llu/%llu%s", roleName(Role(i)), (unsigned long long)s.same, (unsigned long long)s.drawn,
                              s.fallback ? (" fb " + std::to_string(s.fallback)).c_str() : "");
                r += b;
            }
            std::fprintf(stderr, "[pes6:hud] check vb%llu frames %llu, identical/drawn by role:%s | anchored only %llu, untouched %llu, lists left alone %llu\n",
                         (unsigned long long)vb, (unsigned long long)g_frames, r.c_str(), (unsigned long long)g_anchored, (unsigned long long)g_untagged,
                         (unsigned long long)g_listsSkipped);
        }

        // ---- the packet range of a HUD list, from its draw to the next draw or send of the layer ----------------
        struct Pending
        {
            uint32_t list = 0, cursor = 0, start = 0;
            float key = 0.0f;
            std::vector<uint32_t> drawn; // the elements the draw writes (visible, flag bit 1 clear), in order
            std::vector<int> index;      // their index in the list
            int total = 0;
        };
        Pending g_pending;

        void dumpRange(uint8_t *rdram, const Pending &p, uint32_t end)
        {
            std::fprintf(stderr, "[pes6:hud] dump vb%llu list 0x%x key %g bytes 0x%x..0x%x (%u)\n", (unsigned long long)vblank(), p.list,
                         p.key, p.start, end, end - p.start);
            for (uint32_t a = p.start; a + 16u <= end; a += 16u)
            {
                const uint8_t *q = getMemPtr(rdram, a);
                if (!q)
                    break;
                uint64_t lo, hi;
                std::memcpy(&lo, q, 8);
                std::memcpy(&hi, q + 8, 8);
                std::fprintf(stderr, "[pes6:hud]   +%04x %016llx %016llx\n", a - p.start, (unsigned long long)hi, (unsigned long long)lo);
            }
        }

        void finalize(uint8_t *rdram)
        {
            Pending p = std::move(g_pending);
            g_pending = Pending{};
            const uint32_t end = guestRead<uint32_t>(rdram, p.cursor);
            if (end <= p.start || end - p.start > 0x40000u)
                return;
            static bool dumped[2] = {};
            const int which = p.key == 4250.0f ? 0 : 1;
            if (vblank() >= g_dumpVb && !dumped[which])
            {
                dumped[which] = true;
                dumpRange(rdram, p, end);
            }
            if (!g_own && !g_check)
                return;
            if (g_st.vb != vblank())
            {
                readState(rdram);
                ++g_frames;
            }
            std::vector<Block> blocks;
            const bool known = (which == 0 && p.total == 82) || (which == 1 && p.total == 24);
            if (!known || !findBlocks(rdram, p.start, end, blocks) || blocks.size() != p.drawn.size())
            {
                ++g_listsSkipped;
                static int said = 0;
                if (said++ < 5)
                    std::fprintf(stderr, "[pes6:hud] vb%llu list key %g left alone: %d elements, %zu drawn, %zu blocks of the known shape\n",
                                 (unsigned long long)vblank(), p.key, p.total, p.drawn.size(), blocks.size());
                return;
            }
            const float ys = guestRead<float>(rdram, 0x003E74B4u);
            for (size_t b = 0; b < blocks.size(); ++b)
            {
                uint8_t *blk = getMemPtr(rdram, blocks[b].addr);
                const Slot sl = which == 0 ? slot4250(p.index[b]) : slot4251(p.index[b]);
                if (sl.role == kNone)
                {
                    ++g_untagged;
                    continue;
                }
                const PrimElement E = guestRead<PrimElement>(rdram, p.drawn[b]);
                // (a side anchor only for an element on that side: a layout we do not know keeps the game's way)
                const float cx = E.offset.x + 0.5f * (E.corner[0].x + E.corner[3].x);
                if ((sl.anchor == kLeft && cx > -60.0f) || (sl.anchor == kRight && cx < 60.0f))
                {
                    ++g_untagged;
                    continue;
                }
                Quad q;
                const bool ours = sl.role != kAnchorOnly && makeQuad(rdram, sl, p.drawn[b], q);
                if (sl.role != kAnchorOnly && !ours)
                    ++g_stats[sl.role].fallback;
                if (!ours)
                {
                    ++g_anchored;
                    if (g_own)
                    {
                        const uint64_t hi = 0x06u | (uint64_t(tag(sl.anchor, false, sl.group)) << 8) | (kTagMagic << 32);
                        std::memcpy(blk + 8, &hi, 8);
                    }
                    continue;
                }
                const uint32_t texRec = E.texture;
                const uint64_t tex0 = texRec ? guestRead<uint64_t>(rdram, texRec + 16u) : 0u;
                uint64_t z64;
                std::memcpy(&z64, blk + 16 * 3, 8);
                uint64_t mine[20];
                encode(q, tex0, uint32_t(z64 >> 32), tag(sl.anchor, true, sl.group), mine, ys);
                RoleStats &st = g_stats[sl.role];
                ++st.drawn;
                if (g_check)
                {
                    // the game's block against ours, all ten registers' data (the TEX0 qword's spare bits apart)
                    bool same = true;
                    for (int k = 0; k < 10 && same; ++k)
                        same = std::memcmp(blk + 16 * k, &mine[2 * k], 8) == 0;
                    same ? ++st.same : ++st.differ;
                    if (!same && g_detailLeft[sl.role] > 0)
                    {
                        --g_detailLeft[sl.role];
                        char a[192], m[192];
                        decodeBlock(blk, a, sizeof(a), ys);
                        decodeBlock(reinterpret_cast<const uint8_t *>(mine), m, sizeof(m), ys);
                        std::fprintf(stderr, "[pes6:hud] check vb%llu %s #%d (list %g) game  %s\n[pes6:hud] check vb%llu %s #%d (list %g) ours  %s\n",
                                     (unsigned long long)vblank(), roleName(sl.role), p.index[b], p.key, a, (unsigned long long)vblank(),
                                     roleName(sl.role), p.index[b], p.key, m);
                    }
                }
                if (g_own)
                    std::memcpy(blk, mine, sizeof(mine));
            }
            if (g_check)
                report(false);
        }

        PS2Runtime::RecompiledFunction g_origPrimDraw, g_origSend;
        PS2Runtime::RecompiledFunction g_origOther[6];
        constexpr uint32_t kOtherDraws[6] = {kDrawText, kDrawSprite, kDrawGsState, kDrawQuadList0, kDrawNode1, kDrawNode2};
        constexpr uint32_t kPacketSend = 0x001F5040u; // (a0 cursor struct, a1 packet start, a2 1): sends the packet

        void primDrawThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_pending.list)
                finalize(rdram);
            const uint32_t list = GPR_U32(ctx, 4);
            g_gp = GPR_U32(ctx, 28);
            // the match HUD: scene 8 (level 0 of the scene stack 0x510FD0), layer 3, keys 4251 and 4250, textured quads
            if (list && guestRead<uint32_t>(rdram, 0x00510FD0u) == 8u)
            {
                const PrimList L = guestRead<PrimList>(rdram, list);
                if (L.item && L.type == 1u)
                {
                    const DrawItem d = guestRead<DrawItem>(rdram, L.item);
                    if (d.layer == 3u && (d.key == 4250.0f || d.key == 4251.0f) && d.cursor)
                    {
                        g_pending.list = list;
                        g_pending.cursor = d.cursor;
                        g_pending.start = guestRead<uint32_t>(rdram, d.cursor);
                        g_pending.key = d.key;
                        // what the draw will write (0x1ECC80: visible and flag bit 1 clear; it clears bit 1 after)
                        int i = 0;
                        for (uint32_t e = L.first; e && i < 512; e = guestRead<uint32_t>(rdram, e + 8u), ++i)
                        {
                            const uint8_t vis = guestRead<uint8_t>(rdram, e + 0x11Cu), fl = guestRead<uint8_t>(rdram, e + 0x11Du);
                            if (vis && !(fl & 2u))
                            {
                                g_pending.drawn.push_back(e);
                                g_pending.index.push_back(i);
                            }
                        }
                        g_pending.total = i;
                    }
                }
            }
            g_origPrimDraw(rdram, ctx, rt);
        }
        template <int I>
        void otherDrawThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_pending.list)
                finalize(rdram);
            g_origOther[I](rdram, ctx, rt);
        }
        void sendThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_pending.list)
                finalize(rdram);
            g_origSend(rdram, ctx, rt);
        }

        void wrap(PS2Runtime &runtime, uint32_t addr, PS2Runtime::RecompiledFunction *orig, PS2Runtime::RecompiledFunction thunk)
        {
            *orig = runtime.lookupFunction(addr);
            runtime.replaceFunction(addr, thunk);
        }
    }

    SceneHandler hudHandler()
    {
        const char *h = std::getenv("PES6_HUD");
        const char *c = std::getenv("PES6_HUD_CHECK");
        if (!(h && std::strcmp(h, "own") == 0) && !(c && *c && std::strcmp(c, "0") != 0))
            return nullptr;
        return onFrameStart;
    }

    void installHud(PS2Runtime &runtime)
    {
        const char *h = std::getenv("PES6_HUD");
        g_own = h && std::strcmp(h, "own") == 0;
        const char *c = std::getenv("PES6_HUD_CHECK");
        g_check = c && *c && std::strcmp(c, "0") != 0;
        if (const char *d = std::getenv("PES6_HUD_DUMP"))
            g_dumpVb = std::strtoull(d, nullptr, 10);
        if (!g_own && !g_check && g_dumpVb == ~0ull)
            return;
        g_rt = &runtime;
        for (uint32_t a : {kDrawPrimList, kPacketSend})
            if (!runtime.hasFunction(a))
                return;
        wrap(runtime, kDrawPrimList, &g_origPrimDraw, primDrawThunk);
        wrap(runtime, kPacketSend, &g_origSend, sendThunk);
        const PS2Runtime::RecompiledFunction t[6] = {otherDrawThunk<0>, otherDrawThunk<1>, otherDrawThunk<2>,
                                                     otherDrawThunk<3>, otherDrawThunk<4>, otherDrawThunk<5>};
        for (int i = 0; i < 6; ++i)
            if (runtime.hasFunction(kOtherDraws[i]))
                wrap(runtime, kOtherDraws[i], &g_origOther[i], t[i]);
        std::fprintf(stderr, "[pes6] PES6_HUD:%s%s%s\n", g_own ? " own (the match HUD drawn by us from the game's data)" : "",
                     g_check ? " check" : "", g_dumpVb != ~0ull ? " dump" : "");
    }
}
