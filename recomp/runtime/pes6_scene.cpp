// Scene events. The scene dispatcher 0x17A3C0 runs once per main-loop frame in every scene (session 44); the scene
// stack (0x510FD0, 3 levels of {id, frames}) says where the game is: level 0 = 1 the PAL 50/60 Hz dialog
// (bootset.ovl), 2 boot (memory card), 3 title.ovl (KONAMI and JFA logos, then "PRESS ANY BUTTON"), 4 menus, 9 pre-match
// and entrance, 8 match (docs/MEMORY_MAP.md). One hook on it; the modules that need the per-frame event subscribe here,
// in a fixed order. The hook is installed only when someone subscribes.
// Subscribers, in order:
//   - frame start for the presenter (PES6_LOWLAT / PES6_INTERP: a main-loop frame starts here, the pad was read just
//     before; NATIVE_PORT.md 2.20)
//   - PES6_SCENE_LOG=1: every change of the three levels
//   - PES6_WIDE (pes6_camera.cpp): the projection widened at the source in the pre-match and the match
//   - PES6_HZ and PES6_LOAD_TURBO (pes6_pacing.cpp)
//   - PES6_GS_RECORD_SCENE=<scene>[.<level 1>][+<vblanks>] (with PS2X_GS_RECORD_START=armed): start the GS recording
//     (docs/GS_RECORD_REPLAY.md) that many vblanks after the scene stack first shows that scene, e.g. 8+300 = 6 s into
//     the match (level 0 = 8), whatever the boot and the entrance took
//   - PES6_SKIP_INTRO (pes6_input.cpp)
//   - PES6_GAME_PROBE reports (pes6_gameprobe.cpp)
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs/gs_record.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <vector>
#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
#endif

void gsHwNoteFrameStart(); // gs_hw_renderer.cpp (runtime, private header gs_hw_present.h)

namespace pes6
{
    namespace
    {
        std::vector<SceneHandler> g_subscribers;

        void frameStart(const SceneTick &)
        {
            gsHwNoteFrameStart();
        }

        void sceneLog(const SceneTick &t)
        {
            static uint32_t last[3] = {~0u, ~0u, ~0u};
            if (t.st[0] != last[0] || t.st[2] != last[1] || t.st[4] != last[2])
                std::fprintf(stderr, "[pes6:scene] vb%llu scene %u/%u/%u (frames %u/%u/%u)\n", (unsigned long long)t.vb,
                             t.st[0], t.st[2], t.st[4], t.st[1], t.st[3], t.st[5]);
            last[0] = t.st[0]; last[1] = t.st[2]; last[2] = t.st[4];
        }

        // Sample at the same point in successive game frames. Vblank, scene
        // frame and match tick are three different clocks (FRAME_MAP §§2-3).
        unsigned benchEvery = 0;
        void benchFrame(const SceneTick &t)
        {
            if (t.st[0] != 8 || t.st[1] % benchEvery != 0)
                return;
            uint32_t tick;
            std::memcpy(&tick, t.rdram + 0x591DC4, sizeof(tick));
            unsigned long long instructions = 0, cycles = 0, pInstructions = 0, pCycles = 0;
#if defined(__APPLE__) && TARGET_OS_OSX
            // Same process-wide counters as recomp/perf/procstat.c.
            rusage_info_v6 ri{};
            if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t *>(&ri)) == 0)
            {
                instructions = ri.ri_instructions;
                cycles = ri.ri_cycles;
                pInstructions = ri.ri_pinstructions;
                pCycles = ri.ri_pcycles;
            }
#endif
            std::fprintf(stderr, "[ee:bench] vb=%llu frame=%u tick=%u instructions=%llu cycles=%llu cpu=%.6f"
                                 " pinstructions=%llu pcycles=%llu\n",
                         (unsigned long long)t.vb, t.st[1], tick, instructions, cycles,
                         double(std::clock()) / CLOCKS_PER_SEC, pInstructions, pCycles);
        }

        void gsRecordAtScene(const SceneTick &t)
        {
            static const char *recScene = std::getenv("PES6_GS_RECORD_SCENE");
            static bool armed = false;
            static const int want0 = std::atoi(recScene);
            static const char *dot = std::strchr(recScene, '.');
            static const int want1 = dot ? std::atoi(dot + 1) : -1;
            static const char *plus = std::strchr(recScene, '+');
            static const uint64_t delay = plus ? std::strtoull(plus + 1, nullptr, 10) : 0u;
            if (!armed && int(t.st[0]) == want0 && (want1 < 0 || int(t.st[2]) == want1))
            {
                armed = true;
                gsRecordArm(t.vb + delay);
            }
        }
    }

    void installSceneEvents(PS2Runtime &runtime)
    {
        g_subscribers.clear();
        if (std::getenv("PES6_LOWLAT") != nullptr || std::getenv("PES6_INTERP") != nullptr)
            g_subscribers.push_back(frameStart);
        if (std::getenv("PES6_SCENE_LOG") != nullptr)
            g_subscribers.push_back(sceneLog);
        if (const char *s = std::getenv("PES6_EE_BENCH"))
        {
            benchEvery = std::strtoul(s, nullptr, 10);
            if (benchEvery)
                g_subscribers.push_back(benchFrame);
        }
        if (SceneHandler h = wideSourceHandler())
            g_subscribers.push_back(h);
        if (SceneHandler h = videoModeHandler())
            g_subscribers.push_back(h);
        if (SceneHandler h = loadTurboHandler())
            g_subscribers.push_back(h);
        if (std::getenv("PES6_GS_RECORD_SCENE") != nullptr)
            g_subscribers.push_back(gsRecordAtScene);
        if (SceneHandler h = skipIntroHandler())
            g_subscribers.push_back(h);
        if (SceneHandler h = gameProbeHandler())
            g_subscribers.push_back(h);
        if (SceneHandler h = hudHandler())
            g_subscribers.push_back(h);
        if (g_subscribers.empty())
            return;
        static PS2Runtime::RecompiledFunction s_sceneOrig = runtime.lookupFunction(0x0017A3C0u);
        runtime.replaceFunction(0x0017A3C0u, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt) {
            SceneTick t;
            t.rdram = rdram;
            t.rt = rt;
            std::memcpy(t.st, rdram + 0x00510FD0u, sizeof(t.st));
            t.vb = rt->eeScheduler().currentVSyncTick();
            for (SceneHandler h : g_subscribers)
                h(t);
            s_sceneOrig(rdram, ctx, rt);
        });
        std::cerr << "[pes6] override 0x17A3C0: scene dispatcher (" << g_subscribers.size() << " subscriber(s): PES6_SCENE_LOG / PES6_SKIP_INTRO / ...)" << std::endl;
    }
}
