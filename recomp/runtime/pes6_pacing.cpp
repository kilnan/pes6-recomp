// Pacing: the main loop's frame interval (PES6_FRAME_INTERVAL_MAX / _LOG) and the load turbo (PES6_LOAD_TURBO, a
// scene-event subscriber: faster vblanks while the game loads, docs/LOADING_TIMES.md).
#include "pes6_overrides.h"
#include "pes6_audio.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

extern "C" void ps2xSetVblankTurboPeriod(uint64_t microseconds); // EeScheduler.cpp (pes6-recomp patch)
extern "C" void ps2xPadHostMute(bool muted); // ps2_pad.cpp (pes6-recomp patch)

namespace pes6
{
    void installFrameInterval(PS2Runtime &runtime)
    {
        // Session 39, frame rate. The main loop (0x13E5C8) waits until `interval` vblanks have passed since the last frame
        // (byte 0x4FDC11, mode byte 0x4FDC12; set through 0x13E2D0); menus use 1, the match sets twice that (game.ovl
        // 0xC3951C), and the logic then advances `interval` steps per drawn frame (e.g. 0x13AE70 loops that many times),
        // so the game speed does not depend on it. PES6_FRAME_INTERVAL_MAX=n caps the byte (1 = the match drawn at every
        // vblank, 50 images/s; right speed only while the host keeps up with it). PES6_FRAME_INTERVAL_LOG=1 only logs it.
        if (const char *fi = std::getenv("PES6_FRAME_INTERVAL_MAX") ? std::getenv("PES6_FRAME_INTERVAL_MAX") : std::getenv("PES6_FRAME_INTERVAL_LOG"))
        {
            static unsigned s_max = std::getenv("PES6_FRAME_INTERVAL_MAX") ? static_cast<unsigned>(std::strtoul(fi, nullptr, 10)) : 0u;
            // the wait reads the vblank counter through 0x14AAA0 every time round: cap the byte there
            static PS2Runtime::RecompiledFunction s_vbOrig = runtime.lookupFunction(0x0014AAA0u);
            runtime.replaceFunction(0x0014AAA0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                uint8_t &iv = rdram[0x004FDC11u];
                static uint8_t lastIv = 0xFF;
                if (iv != lastIv)
                {
                    std::fprintf(stderr, "[pes6:fps] vb%llu frame interval %u (mode %u)%s\n",
                                 (unsigned long long)rt->eeScheduler().currentVSyncTick(), iv, rdram[0x004FDC12u],
                                 (s_max != 0u && iv > s_max) ? " -> capped" : "");
                    lastIv = iv;
                }
                if (s_max != 0u && iv > s_max)
                    iv = static_cast<uint8_t>(s_max);
                s_vbOrig(rdram, ctx, rt);
            });
            std::cerr << "[pes6] override 0x14AAA0: frame interval " << (s_max ? "capped to " + std::to_string(s_max) : std::string("logged"))
                      << " (PES6_FRAME_INTERVAL_MAX/_LOG)" << std::endl;
        }
    }

    // PES6_LOAD_TURBO=1 (or a rate in Hz, default 300; docs/LOADING_TIMES.md): while the scene stack shows a loading
    // or transition scene (level 0: 0/2 boot, memory card and logos; 9 pre-match; not 1, the PAL dialog, nor a scene
    // waiting for input), the vblank rate is raised (ps2xSetVblankTurboPeriod, EeScheduler.cpp), the speakers are muted
    // and the host pads/keyboard read as released (ps2xPadHostMute: a key held would repeat for many guest frames); back
    // to normal in the title screen, the menus and the match. Scripted/override input (PES6_SKIP_INTRO, pad scripts)
    // still goes through.
    static bool skipIntroOn()
    {
        static const bool on = [] {
            const char *e = std::getenv("PES6_SKIP_INTRO");
            return e && *e && std::strcmp(e, "0") != 0;
        }();
        return on;
    }
    SceneHandler loadTurboHandler()
    {
        const char *t = std::getenv("PES6_LOAD_TURBO");
        if (!t || !*t || std::strcmp(t, "0") == 0)
            return nullptr;
        static const double turboHz = [] {
            const double hz = std::atof(std::getenv("PES6_LOAD_TURBO"));
            return hz > 1.5 ? std::min(std::max(hz, 60.0), 2000.0) : 300.0;
        }();
        return [](const SceneTick &tick) {
            const uint32_t *st = tick.st;
            const uint64_t vb = tick.vb;
            static bool turbo = false;
            static uint64_t since = 0;
            static std::chrono::steady_clock::time_point sinceWall;
            // Scene 1 is the PAL 50/60 Hz dialog: it waits for the player, so no turbo there. Any other turbo
            // scene that stays unchanged for 2 s of wall time is also waiting for input (a memory card prompt,
            // ...): drop the turbo until the scene changes, so the pad works and the cursor does not race.
            static uint32_t key[3] = {~0u, ~0u, ~0u};
            static std::chrono::steady_clock::time_point keyWall = std::chrono::steady_clock::now();
            static bool stalled = false;
            const auto nowKey = std::chrono::steady_clock::now();
            if (st[0] != key[0] || st[2] != key[1] || st[4] != key[2])
            {
                key[0] = st[0]; key[1] = st[2]; key[2] = st[4];
                keyWall = nowKey;
                stalled = false;
            }
            // (with PES6_SKIP_INTRO the boot scene 2 has long waits of its own, the memory card and the data loaded under
            // the logos, 2-4 s of wall time even at the turbo rate: 8 s there before deciding it waits for the player)
            else if (turbo && !stalled && std::chrono::duration<double>(nowKey - keyWall).count() > (skipIntroOn() && st[0] == 2u ? 8.0 : 2.0))
            {
                stalled = true;
                std::fprintf(stderr, "[pes6] load turbo: scene %u/%u/%u waits for input, back to normal\n", st[0], st[2], st[4]);
            }
            // (with PES6_SKIP_INTRO the PAL dialog is answered for the player: turbo there too)
            const bool want = !stalled && ((st[0] <= 2u && (st[0] != 1u || skipIntroOn())) || st[0] == 9u);
            if (want != turbo)
            {
                turbo = want;
                ps2xSetVblankTurboPeriod(want ? static_cast<uint64_t>(1000000.0 / turboHz + 0.5) : 0u);
                pes6::setAudioMuted(want);
                ps2xPadHostMute(want);
                const auto now = std::chrono::steady_clock::now();
                if (want)
                {
                    since = vb;
                    sinceWall = now;
                }
                std::fprintf(stderr, "[pes6] load turbo %s: vb%llu scene %u/%u%s\n", want ? "on" : "off", (unsigned long long)vb, st[0], st[2],
                             want ? "" : (" (" + std::to_string(vb - since) + " vblanks in " +
                                          std::to_string(std::chrono::duration<double>(now - sinceWall).count()) + " s)").c_str());
            }
        };
    }
}
