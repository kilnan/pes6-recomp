// Pacing: the main loop's frame interval (PES6_FRAME_INTERVAL_MAX / _LOG) and the load turbo (PES6_LOAD_TURBO, a
// scene-event subscriber: faster vblanks while the game loads, docs/LOADING_TIMES.md).
#include "pes6_overrides.h"
#include "pes6_audio.h"
#include "pes6_video.h"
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
#ifdef __APPLE__
double pes6DisplayHz(); // gs_fast_metal.mm
#endif

namespace pes6
{
    SceneHandler videoModeHandler()
    {
        const char *pref = std::getenv("PES6_HZ");
        if (!pref || !*pref)
            return nullptr;
        bool ntsc = std::strcmp(pref, "60") == 0;
        if (std::strcmp(pref, "auto") == 0)
        {
            double refresh = 0;
#ifdef __APPLE__
            refresh = pes6DisplayHz();
#endif
            ntsc = refresh >= 59.0 && refresh <= 61.0;
            std::fprintf(stderr, "[pes6:hz] display %.2f Hz, initial mode %d Hz\n", refresh, ntsc ? 60 : 50);
        }
        if (!ntsc)
            return nullptr;
        return [](const SceneTick &tick) {
            // SLES-54203, bootset.ovl: before the first dialog is built,
            // enter its "Set NTSC" step (0x8F85EC). The game runs 0x2DB190,
            // including GS reset, then builds the normal dialog on Start.
            // Do this only once, so a later manual PAL choice always wins.
            static bool done = false;
            if (done || tick.st[0] != 1u)
                return;
            auto word = [&](uint32_t addr) {
                uint32_t v;
                std::memcpy(&v, tick.rdram + addr, sizeof(v));
                return v;
            };
            if (word(0x8FA0A8) != 4u || word(0x8FA9E8) != 0u)
                return;
            done = true;
            if (word(0x529AA8) == 1u)
            {
                const uint32_t setNtsc = 9;
                std::memcpy(tick.rdram + 0x8FA9E8, &setNtsc, sizeof(setNtsc));
                std::fprintf(stderr, "[pes6:hz] vb%llu bootset: selecting NTSC (60 Hz)\n", (unsigned long long)tick.vb);
            }
        };
    }

    void installFrameInterval(PS2Runtime &runtime)
    {
        // Session 39, frame rate. The main loop (0x13E5C8) waits until `interval` vblanks have passed since the last frame
        // (byte 0x4FDC11, mode byte 0x4FDC12; set through 0x13E2D0); menus use 1, the match sets twice that (game.ovl
        // 0xC3951C), and the logic then advances `interval` steps per drawn frame (e.g. 0x13AE70 loops that many times),
        // so the game speed does not depend on it. PES6_FRAME_INTERVAL_MAX=n caps the byte (1 = the match drawn at every
        // vblank, 50 images/s; right speed only while the host keeps up with it). PES6_FRAME_INTERVAL_LOG=1 only logs it.
        const char *fi = std::getenv("PES6_FRAME_INTERVAL_MAX");
        const bool gameTiming = std::getenv("PES6_HZ") != nullptr;
        if (fi || std::getenv("PES6_FRAME_INTERVAL_LOG") || gameTiming)
        {
            static const unsigned limit = fi ? static_cast<unsigned>(std::strtoul(fi, nullptr, 10)) : 0u;
            static const bool follow = gameTiming && !fi;
            // the wait reads the vblank counter through 0x14AAA0 every time round: cap the byte there
            static PS2Runtime::RecompiledFunction s_vbOrig = runtime.lookupFunction(0x0014AAA0u);
            runtime.replaceFunction(0x0014AAA0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
                uint8_t &iv = rdram[0x004FDC11u];
                const unsigned cap = follow && ps2xVideo60Hz() ? 1u : limit;
                static uint8_t lastIv = 0xFF;
                if (iv != lastIv)
                {
                    std::fprintf(stderr, "[pes6:fps] vb%llu frame interval %u (mode %u)%s\n",
                                 (unsigned long long)rt->eeScheduler().currentVSyncTick(), iv, rdram[0x004FDC12u],
                                 (cap != 0u && iv > cap) ? " -> capped" : "");
                    lastIv = iv;
                }
                if (cap != 0u && iv > cap)
                    iv = static_cast<uint8_t>(cap);
                s_vbOrig(rdram, ctx, rt);
            });
            std::cerr << "[pes6] override 0x14AAA0: frame interval "
                      << (follow ? "one per vblank in NTSC" : limit ? "capped to " + std::to_string(limit) : "logged") << std::endl;
        }
    }

    namespace frameWait
    {
        constexpr uint32_t counterPC = 0x14AAA0u;
        constexpr uint64_t lapCycles = 32 + 8; // back edge, then dispatchGuestBranch(JAL)

        // Enter and leave just after the counter read. Only combine whole laps
        // for which both eeCheckpointDue calls would take the inline path.
        static uint32_t availableLaps(const Ps2xCheckpointFast &k, const uint32_t *gif)
        {
            if (!k.leaf || !k.eeCycle || !gif || (*gif & 0x1F000000u) ||
                k.pending->load(std::memory_order_acquire) || k.stop->load(std::memory_order_acquire))
                return 0;
            uint64_t limit = std::min(k.fastLimit, *k.sliceEnd);
            if (const auto deadline = k.nextDeadline->load(std::memory_order_acquire))
                limit = std::min(limit, deadline);
            const uint64_t now = *k.eeCycle;
            if (limit <= now)
                return 0;

            // Check for new async events at least once per 512 laps even
            // with the IOP frame clock. Checkpoint 1024 must probe the host.
            const uint32_t cap = k.realtime ? (1023u - std::min(k.realtimeProbe, 1023u)) / 2 : 512u;
            return static_cast<uint32_t>(std::min<uint64_t>(cap, (limit - now - 1) / lapCycles));
        }

        static uint32_t advance(const uint8_t *ram, R5900Context *ctx)
        {
            const auto ra = GPR_U32(ctx, 31);
            const bool interval = ra == 0x13E630u || ra == 0x13E660u;
            if ((!interval && ra != 0x13E610u) || ctx->pc != ra || GPR_U32(ctx, 28) != 0x3EF370u)
                return 0;

            // The vblank handler on the EE increments *(gp - 0x5B40).
            // The only other inputs are the frame interval and last tick.
            uint32_t last = 0;
            const uint8_t frames = ram[0x4FDC11u];
            if (interval)
            {
                std::memcpy(&last, ram + 0x4FDC14u, sizeof(last));
                if (GPR_U32(ctx, 2) - last >= frames) // subu, sltu against a byte
                    return 0;
            }
            else if (GPR_U64(ctx, 16) != GPR_U64(ctx, 2))
                return 0;

            auto &k = g_ps2xCheckpointFast;
            const uint32_t laps = availableLaps(k, g_ps2xGifStatFastSlot);
            if (!laps)
                return 0;
            if (interval)
            {
                // First lap can change these two scratch registers. The next
                // JAL restores v0 to the counter and records the same PC.
                SET_GPR_S32(ctx, 4, last);
                SET_GPR_ZE32(ctx, 3, frames);
            }
            *k.eeCycle += laps * lapCycles;
            if (k.realtime)
                k.realtimeProbe += 2 * laps;
            auto &h = g_ps2xDispatchHistory;
            const auto count = std::min(laps, 64u);
            const auto first = std::min(count, 64u - h.next);
            std::fill_n(h.pcs + h.next, first, counterPC);
            std::fill_n(h.pcs, count - first, counterPC);
            h.wrapped |= h.next + laps >= 64;
            h.next = (h.next + laps) & 63u;
            return laps;
        }

        static void install(PS2Runtime &runtime)
        {
            static PS2Runtime::RecompiledFunction readCounter = runtime.lookupFunction(counterPC);
            static uint64_t batches = 0, skipped = 0, realtime = 0;
            runtime.replaceFunction(counterPC, [](uint8_t *ram, R5900Context *ctx, PS2Runtime *rt) {
                readCounter(ram, ctx, rt); // includes PES6_FRAME_INTERVAL_MAX when installed
                if (const auto laps = advance(ram, ctx))
                {
                    ++batches;
                    skipped += laps;
                    if (g_ps2xCheckpointFast.realtime)
                        realtime += laps;
                }
            });
            std::atexit([] {
                std::fprintf(stderr, "[pes6:wait] %llu batches, %llu laps (%llu real-time), %llu cycles\n",
                             (unsigned long long)batches, (unsigned long long)skipped,
                             (unsigned long long)realtime, (unsigned long long)(skipped * lapCycles));
            });
        }
    }

    // PES6_SPIN_SKIP=1 (fast checks, docs/SPEED.md §4): the main loop's frame wait (0x13E5C8..0x13E680) calls 0x14AAA0
    // (the vblank counter, gp-relative, raised by the vblank interrupt) again and again until it moves. Every lap is
    // the same: the call's checkpoint, the counter read, the back edge's checkpoint. While all of a lap's checkpoints
    // stay on the fast path (below the next deadline, the IOP/timer limit and the end of the thread's slice, nothing
    // pending), a lap changes nothing but the EE cycle count. So when the same call site reads the same counter twice
    // in a row, 40 cycles apart both times (the lap's cost, nothing else ran) and below the fast-path limit seen at the
    // call before, the laps that would still all stay on the fast path are added as cycles at once; the last ones run
    // normally and reach the deadline exactly where they would have. Same guest state, cycle for cycle (statehash,
    // docs/SPEED.md). Not meant for runs where another host thread posts guest events (PS2X_VU1_THREAD): there the
    // lap at which such an event is seen depends on host timing anyway.
    void installSpinSkip(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_SPIN_SKIP");
        if (!e || !*e || std::strcmp(e, "0") == 0)
        {
            if (const char *v = std::getenv("PES6_FRAME_WAIT"); v && std::strcmp(v, "1") == 0)
                frameWait::install(runtime);
            return;
        }
        static PS2Runtime::RecompiledFunction s_orig = runtime.lookupFunction(0x0014AAA0u);
        runtime.replaceFunction(0x0014AAA0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            s_orig(rdram, ctx, rt);
            struct Last
            {
                uint32_t ra = 0u, v = 0u;
                uint64_t cycle = 0u, lap = 0u;
                uint64_t limit = 0u; // fast-path limit seen at this call (0: not on the fast path)
                bool trusted = false; // lap measured entirely on the fast path
            };
            static Last last;
            static uint64_t s_skipped = 0u, s_laps = 0u, s_calls = 0u;
            const uint32_t ra = GPR_U32(ctx, 31), v = GPR_U32(ctx, 2);
            bool spinning = false;
            if (ra == 0x0013E610u) // beq s0, v0: wait for the counter to move
                spinning = GPR_U64(ctx, 16) == GPR_U64(ctx, 2);
            else if (ra == 0x0013E630u || ra == 0x0013E660u) // (counter - last frame) < interval, sltu on the sign-extended difference
            {
                uint32_t lastFrame;
                std::memcpy(&lastFrame, rdram + 0x004FDC14u, 4);
                const uint64_t diff = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v - lastFrame)));
                spinning = diff < static_cast<uint64_t>(rdram[0x004FDC11u]);
            }
            Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
            static const uint64_t s_logTo = std::getenv("PES6_SPIN_LOG") ? std::strtoull(std::getenv("PES6_SPIN_LOG"), nullptr, 10) : 0u;
            if (s_logTo != 0u && k.eeCycle != nullptr && v != last.v && rt->eeScheduler().currentVSyncTick() < s_logTo)
                std::fprintf(stderr, "[pes6:spinlog] vb%llu ra %x v %x spinning %d cycle %llu fastLimit %llu sliceEnd %llu next %llu\n",
                             (unsigned long long)rt->eeScheduler().currentVSyncTick(), ra, v, spinning ? 1 : 0, (unsigned long long)*k.eeCycle,
                             (unsigned long long)k.fastLimit, (unsigned long long)*k.sliceEnd, (unsigned long long)k.nextDeadline->load());
            if (!spinning || k.eeCycle == nullptr)
            {
                last = Last{};
                return;
            }
            ++s_calls;
            uint64_t now = *k.eeCycle;
            const uint64_t lap = (last.ra == ra && last.v == v && now > last.cycle) ? now - last.cycle : 0u;
            // a lap counts only if it ran below the limit seen at the previous call: a lap that crossed a limit, or
            // came back through the scheduler after an event (8 cycles more), went through the slow path
            const bool trusted = lap != 0u && last.limit != 0u && now < last.limit;
            uint64_t limit = 0u;
            const uint32_t *gifStat = g_ps2xGifStatFastSlot;
            if (k.leaf && !k.realtime && gifStat != nullptr && (*gifStat & 0x1F000000u) == 0u &&
                !k.pending->load(std::memory_order_acquire) && !k.stop->load(std::memory_order_acquire))
            {
                limit = std::min(k.fastLimit, *k.sliceEnd);
                const uint64_t nextEvent = k.nextDeadline->load(std::memory_order_acquire);
                if (nextEvent != 0u)
                    limit = std::min(limit, nextEvent);
                if (limit <= now)
                    limit = 0u;
            }
            // the lap of this loop in this build: 8 cycles for the call's checkpoint (EeScheduler::kGuestDispatchCycles)
            // and 32 for the back edge's (eeCheckpointDue's default). Anything else means something ran in between (an
            // interrupt handler, another thread, the scheduler): no skip
            constexpr uint64_t kLap = 40u;
            if (trusted && last.trusted && lap == kLap && last.lap == kLap && limit != 0u)
            {
                // every checkpoint of the laps added must be below the limit: the last one is at now + laps * lap
                uint64_t laps = (limit - now - 1u) / lap;
                static const uint64_t margin = std::getenv("PES6_SPIN_MARGIN") ? std::strtoull(std::getenv("PES6_SPIN_MARGIN"), nullptr, 10) : 1u;
                laps = laps > margin ? laps - margin : 0u; // laps of margin, run normally (PES6_SPIN_MARGIN, default 1; huge = no skip)
                if (s_logTo != 0u && rt->eeScheduler().currentVSyncTick() < s_logTo)
                    std::fprintf(stderr, "[pes6:spinlog]   skip at %llu lap %llu laps %llu limit %llu\n", (unsigned long long)now,
                                 (unsigned long long)lap, (unsigned long long)laps, (unsigned long long)limit);
                if (laps != 0u)
                {
                    *k.eeCycle = now + laps * lap;
                    now = *k.eeCycle;
                    s_skipped += laps * lap;
                    s_laps += laps;
                }
            }
            last = Last{ra, v, now, lap, limit, trusted};
            static uint64_t s_nextLog = 0u;
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            if (vb >= s_nextLog)
            {
                if (s_nextLog != 0u)
                    std::fprintf(stderr, "[pes6:spin] vb%llu frame wait: %llu laps skipped (%llu cycles), %llu calls\n",
                                 (unsigned long long)vb, (unsigned long long)s_laps, (unsigned long long)s_skipped, (unsigned long long)s_calls);
                s_nextLog = vb + 2500u;
            }
        });
        std::cerr << "[pes6] override 0x14AAA0: frame wait laps skipped while on the fast path (PES6_SPIN_SKIP)" << std::endl;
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
