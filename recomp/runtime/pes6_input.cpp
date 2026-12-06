// Scripted input: the intro skip (PES6_SKIP_INTRO, a scene-event subscriber that presses buttons for the game) and one
// player per pad (PES6_LOCK, docs/ELEVEN_HUMANS.md).
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "ps2_stubs.h"
#include "Stubs/Pad.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace pes6
{
    // PES6_SKIP_INTRO=1 answers the PAL dialog with its default "Start Game" (PAL 50 Hz, or the mode chosen there before)
    // and skips the logos to the title screen, by pressing Cross/Start on controller 1 for the game (the game's own code
    // reacts, nothing is patched); a real pad stays usable in between. PES6_SKIP_INTRO=title also presses through the
    // title screen to the main menu.
    SceneHandler skipIntroHandler()
    {
        const char *skipEnv = std::getenv("PES6_SKIP_INTRO");
        if (skipEnv == nullptr || *skipEnv == '\0' || std::strcmp(skipEnv, "0") == 0)
            return nullptr;
        return [](const SceneTick &tick) {
            static const bool skipTitle = std::strcmp(std::getenv("PES6_SKIP_INTRO"), "title") == 0;
            uint8_t *rdram = tick.rdram;
            const uint32_t *st = tick.st;
            const uint64_t vb = tick.vb;
            // one press = 6 vblanks held, then released for at least 6, at most one every 30 vblanks; only in the
            // intro scenes, and never once the menus (scene 4) were reached
            static bool done = false;
            static uint64_t pressUntil = 0, nextPress = 0;
            static bool pressing = false;
            uint16_t want = 0;
            if (!done)
            {
                if (st[0] >= 4u && st[0] != 100u)
                    done = true;
                else if (st[0] == 1u && st[1] >= 30u)
                    want = 1u << 14; // Cross: "Start Game" on the PAL dialog
                else if (st[0] == 2u && st[2] == 3u)
                {
                    // KONAMI / JFA logos (boot scene step 3, title.ovl 0x900E20). Its state is at
                    // *(gp - 0x4D60) = *0x3EA610: +4 display timer, +8 logo index, +12 phase (1 fade in, 2 shown,
                    // 3 fade out, 4 done). In phase 2 a logo ends when the timer reaches the logo's duration
                    // (table 0x901C10); Cross would do the same, but neither logo allows it (flag bit 0 clear).
                    // Set the timer to its end: the game's own fade-out and next-logo code then runs.
                    uint32_t logo = 0, phase = 0;
                    std::memcpy(&logo, rdram + 0x003EA610u, 4);
                    if (logo >= 0x00100000u && logo < 0x01FF0000u)
                    {
                        std::memcpy(&phase, rdram + logo + 12u, 4);
                        uint32_t timer = 0;
                        std::memcpy(&timer, rdram + logo + 4u, 4);
                        if (phase == 2u && timer < 0x10000u)
                        {
                            timer = 0x10000u;
                            std::memcpy(rdram + logo + 4u, &timer, 4);
                            uint32_t index = 0;
                            std::memcpy(&index, rdram + logo + 8u, 4);
                            std::fprintf(stderr, "[pes6] skip intro: vb%llu logo %u ended\n", (unsigned long long)vb, index);
                        }
                    }
                }
                else if (skipTitle && st[0] == 3u && st[1] >= 4u) // (a press every 30 vblanks until the menus)
                    want = 1u << 3; // Start on "PRESS ANY BUTTON"
            }
            if (pressing && vb >= pressUntil)
            {
                ps2_stubs::clearPadOverrideState();
                pressing = false;
                nextPress = vb + 24u;
            }
            else if (!pressing && want != 0u && vb >= nextPress)
            {
                ps2_stubs::setPadOverrideStateFor(0, 0, static_cast<uint16_t>(~want), 0x80u, 0x80u, 0x80u, 0x80u);
                pressing = true;
                pressUntil = vb + 6u;
                std::fprintf(stderr, "[pes6] skip intro: vb%llu scene %u/%u press %s\n", (unsigned long long)vb, st[0], st[2],
                             want == (1u << 14) ? "Cross" : "Start");
            }
            if (done && pressing)
            {
                ps2_stubs::clearPadOverrideState();
                pressing = false;
            }
        };
    }

    // ---- PES6_LOCK=<pad>:<team>:<slot>[,...] (29/11, docs/ELEVEN_HUMANS.md, way A): controller <pad> (0..7) always
    // controls player <slot> (1..11 in the line-up, 1 = goalkeeper) of team <team> (0/1, the cursor table's +1): every
    // match tick the pad's cursor (0x592800 + pad*0x28, +0x10 = player id) is set to that player before the per-player
    // decision (0xAD0A20 -> 0xAD0720 writes +0x47 from it), and the player switches (0x9983C0 events, 0x999150 L1)
    // are undone for the locked pads. Player id = slot + 11*team (0x58E5B0 + id*0x240). Conflicts are logged.
    namespace
    {
        struct LockEntry
        {
            int pad, team, slot, id;
            uint64_t blocked = 0, wrongTeam = 0, inactive = 0;
        };
        std::vector<LockEntry> &locks()
        {
            static std::vector<LockEntry> v = [] {
                std::vector<LockEntry> r;
                if (const char *e = std::getenv("PES6_LOCK"))
                {
                    std::string s(e);
                    size_t pos = 0;
                    while (pos < s.size())
                    {
                        const size_t c = s.find(',', pos);
                        const std::string it = s.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
                        int pad = -1, team = -1, slot = -1;
                        if (std::sscanf(it.c_str(), "%d:%d:%d", &pad, &team, &slot) == 3 && pad >= 0 && pad < 8 && (team == 0 || team == 1) &&
                            slot >= 1 && slot <= 11)
                            r.push_back(LockEntry{pad, team, slot, slot + 11 * team});
                        else
                            std::fprintf(stderr, "[pes6:lock] ignored \"%s\" (pad 0..7 : team 0/1 : slot 1..11)\n", it.c_str());
                        if (c == std::string::npos)
                            break;
                        pos = c + 1;
                    }
                }
                return r;
            }();
            return v;
        }
        uint32_t lockPlayerActive(const uint8_t *rdram, int id)
        {
            uint32_t info = 0;
            std::memcpy(&info, rdram + 0x0058E5B0u + uint32_t(id) * 0x240u + 4u, 4);
            info &= 0x01FFFFFFu;
            if (!info)
                return 0;
            uint32_t on = 0;
            std::memcpy(&on, rdram + info + 0x2Cu, 4);
            return on;
        }
        // writes the locked cursors; `after` = called after a function that may switch: counts what it undid
        void lockApply(uint8_t *rdram, const char *where, bool after)
        {
            // only in open play (set-piece byte 0x591F24 = 0): a kick-off, throw-in, corner or free kick waits for the
            // human whose cursor is on the taker, so during set pieces the game moves the cursors as it likes
            // (PES6_LOCK_ALWAYS=1: locked there too; the kick-off then waits forever when the taker is not locked)
            static const bool always = std::getenv("PES6_LOCK_ALWAYS") != nullptr;
            static bool wasSetPiece = false;
            const bool setPiece = rdram[0x00591F24u] != 0u;
            if (setPiece != wasSetPiece)
            {
                static int told = 0;
                if (told++ < 20)
                    std::fprintf(stderr, "[pes6:lock] %s (set-piece byte %u)\n", setPiece ? "set piece: locks released" : "open play: locks on",
                                 rdram[0x00591F24u]);
                wasSetPiece = setPiece;
            }
            if (setPiece && !always)
                return;
            for (LockEntry &l : locks())
            {
                uint8_t *cur = rdram + 0x00592800u + uint32_t(l.pad) * 0x28u;
                // a pad the game's menu left out of the match (PES6_LOCK_CLAIM=1): its cursor is created by the host,
                // with the mode bytes (+2..+4) of the first cursor in use
                static const bool claim = std::getenv("PES6_LOCK_CLAIM") != nullptr;
                if (claim && cur[0] == 0xFFu)
                {
                    const uint8_t *ref = nullptr;
                    for (int k = 0; k < 8 && !ref; ++k)
                        if (rdram[0x00592800u + k * 0x28u] != 0xFFu)
                            ref = rdram + 0x00592800u + k * 0x28u;
                    if (ref)
                    {
                        cur[0] = uint8_t(l.pad);
                        cur[1] = uint8_t(l.team);
                        cur[2] = ref[2];
                        cur[3] = ref[3];
                        cur[4] = ref[4];
                        cur[0x10] = uint8_t(l.id);
                        static int told = 0;
                        if (told++ < 8)
                            std::fprintf(stderr, "[pes6:lock] pad %d: cursor created on team %d (PES6_LOCK_CLAIM)\n", l.pad, l.team);
                    }
                }
                if (cur[0] == 0xFFu || cur[1] != uint8_t(l.team))
                {
                    if (l.wrongTeam++ < 3)
                        std::fprintf(stderr, "[pes6:lock] pad %d: cursor %s (pad byte 0x%02x, team %u), lock for team %d not applied (%s)\n", l.pad,
                                     cur[0] == 0xFFu ? "not in the match" : "on the other team", cur[0], cur[1], l.team, where);
                    continue;
                }
                if (!lockPlayerActive(rdram, l.id))
                {
                    if (l.inactive++ < 3)
                        std::fprintf(stderr, "[pes6:lock] pad %d: player %d (team %d slot %d) not on the pitch (sent off / substituted?): left to the game (%s)\n",
                                     l.pad, l.id, l.team, l.slot, where);
                    continue;
                }
                if (cur[0x10] != uint8_t(l.id))
                {
                    if (after && l.blocked++ < 20)
                        std::fprintf(stderr, "[pes6:lock] pad %d: switch to player %u undone (%s)\n", l.pad, cur[0x10], where);
                    cur[0x10] = uint8_t(l.id);
                }
            }
        }
    }
    void installLock(PS2Runtime &runtime)
    {
        if (locks().empty())
            return;
        struct Hook
        {
            uint32_t addr;
            const char *name;
            bool before;
        };
        static PS2Runtime::RecompiledFunction s_tick = nullptr, s_switch = nullptr, s_l1 = nullptr;
        if (runtime.hasFunction(0x00AD0A20u))
        {
            s_tick = runtime.lookupFunction(0x00AD0A20u);
            runtime.replaceFunction(0x00AD0A20u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                lockApply(rdram, "per-player decision", false);
                s_tick(rdram, ctx, rt);
            });
        }
        if (runtime.hasFunction(0x009983C0u))
        {
            s_switch = runtime.lookupFunction(0x009983C0u);
            runtime.replaceFunction(0x009983C0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                const uint32_t reason = GPR_U32(ctx, 5);
                s_switch(rdram, ctx, rt);
                char where[48];
                std::snprintf(where, sizeof(where), "event switch 0x9983C0, reason %d", int32_t(reason));
                lockApply(rdram, where, true);
            });
        }
        if (runtime.hasFunction(0x00999150u))
        {
            s_l1 = runtime.lookupFunction(0x00999150u);
            runtime.replaceFunction(0x00999150u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                s_l1(rdram, ctx, rt);
                lockApply(rdram, "cursor manager 0x999150 (L1)", true);
            });
        }
        std::string list;
        for (const LockEntry &l : locks())
            list += " pad" + std::to_string(l.pad) + "->team" + std::to_string(l.team) + " slot" + std::to_string(l.slot) + " (id " + std::to_string(l.id) + ")";
        std::cerr << "[pes6:lock] players locked (PES6_LOCK):" << list << std::endl;
    }
}
