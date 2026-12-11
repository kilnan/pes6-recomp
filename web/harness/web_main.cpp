// Web build, browser page (docs/WEB_PORT.md, phase 1). Runs inside a pthread (-sPROXY_TO_PTHREAD), so the browser's
// main thread stays free for the page.
//
// - Files: WasmFS with the OPFS backend mounted at /opfs. The page (web/page/pes6.js) has already put there the boot ELF,
//   the ISO and the disc files it extracted from the ISO; the memory card lives in /opfs/mc0 and persists.
// - Picture: a presenter thread latches the GS presentation frame at each new vblank (as the headless loop's
//   PS2X_HEADLESS_PRESENT does) and publishes it in a double buffer; the page reads it from shared memory.
// - Pad: the page writes the pad state into g_web.pad; the presenter thread hands it to the pad override.
// recomp/harness/main.cpp is compiled with main renamed to pes6_main and calls pes6WebAttach(runtime) once the
// runtime exists.
#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "Stubs/Pad.h"

#include <emscripten.h>
#include <emscripten/wasmfs.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

int pes6_main(int argc, char **argv);
void pes6WebAudioPull(int16_t *out, unsigned int frames); // recomp/runtime/pes6_audio.cpp
void gsHwSetAsyncPresentation(bool on);                  // gs_hw_present.h (hardware GS: present from snapshots)
bool gsHwAsyncPresentationWanted();

namespace
{
    struct WebShared
    {
        // picture: the page draws buffer[ready] when seq changes
        std::atomic<uint32_t> seq{0};
        uint32_t ready = 0;
        uint32_t width[2] = {0, 0};
        uint32_t height[2] = {0, 0};
        uint8_t *pixels[2] = {nullptr, nullptr}; // RGBA, 1024x1024 max each
        // pad, written by the page: buttons active-high in PS2 order (SELECT=0 ... SQUARE=15), axes 0..255
        std::atomic<uint32_t> padSeq{0};
        uint32_t padButtons = 0;
        uint8_t padAxes[4] = {0x80, 0x80, 0x80, 0x80};
        // status for the page
        std::atomic<uint32_t> vblank{0};
        std::atomic<uint32_t> running{0};
        // options, written by the page: frameSkip = vblanks skipped between two pictures (0 = every vblank). In the
        // synchronous presentation each picture stops the GS for a GPU readback, so skipping pictures gives that time back
        std::atomic<uint32_t> frameSkip{0};
    };
    constexpr uint32_t kMaxPixels = 1024u * 1024u * 4u;
    WebShared g_web;

    // Audio: the pump thread keeps ~kAudioAhead frames in this ring (48 kHz stereo int16), pulled from the speaker
    // callback of pes6_audio.cpp (which does the drift resampling); the page's AudioWorklet reads it.
    constexpr uint32_t kAudioRing = 16384u; // frames, power of two
    constexpr uint32_t kAudioAhead = 3072u; // 64 ms
    struct WebAudio
    {
        std::atomic<uint32_t> writePos{0};
        std::atomic<uint32_t> readPos{0};
        int16_t ring[kAudioRing * 2];
    };
    WebAudio g_audio;

    void audioPump()
    {
        int16_t tmp[256 * 2];
        while (true)
        {
            uint32_t w = g_audio.writePos.load(std::memory_order_relaxed);
            const uint32_t r = g_audio.readPos.load(std::memory_order_acquire);
            while (w - r < kAudioAhead)
            {
                pes6WebAudioPull(tmp, 256);
                for (uint32_t i = 0; i < 256; ++i)
                {
                    const uint32_t at = ((w + i) & (kAudioRing - 1u)) * 2u;
                    g_audio.ring[at] = tmp[i * 2];
                    g_audio.ring[at + 1] = tmp[i * 2 + 1];
                }
                w += 256;
                g_audio.writePos.store(w, std::memory_order_release);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    }
    PS2Runtime *g_rt = nullptr;

    void presenterLoop()
    {
        std::vector<uint8_t> px;
        uint64_t lastTick = ~0ull, lastShown = 0;
        uint32_t lastPadSeq = 0;
        auto next = std::chrono::steady_clock::now();
        while (true)
        {
            const uint64_t tick = g_rt->eeScheduler().currentVSyncTick();
            g_web.vblank.store(static_cast<uint32_t>(tick), std::memory_order_relaxed);
            if (tick != lastTick && (lastTick == ~0ull || tick - lastShown > g_web.frameSkip.load(std::memory_order_relaxed)))
            {
                lastTick = tick;
                lastShown = tick;
                uint32_t w = 0, h = 0;
                gsHwSetAsyncPresentation(gsHwAsyncPresentationWanted());
                g_rt->gs().latchHostPresentationFrame();
                gsHwSetAsyncPresentation(false);
                if (g_rt->gs().copyLatchedHostPresentationFrame(px, w, h, nullptr, nullptr, nullptr) && w && h &&
                    size_t(w) * h * 4u <= kMaxPixels && px.size() >= size_t(w) * h * 4u)
                {
                    const uint32_t slot = g_web.ready ^ 1u;
                    std::memcpy(g_web.pixels[slot], px.data(), size_t(w) * h * 4u);
                    g_web.width[slot] = w;
                    g_web.height[slot] = h;
                    g_web.ready = slot;
                    g_web.seq.fetch_add(1, std::memory_order_release);
                }
            }
            const uint32_t ps = g_web.padSeq.load(std::memory_order_acquire);
            if (ps != lastPadSeq)
            {
                lastPadSeq = ps;
                ps2_stubs::setPadOverrideStateFor(0, 0, static_cast<uint16_t>(~g_web.padButtons), g_web.padAxes[0],
                                                  g_web.padAxes[1], g_web.padAxes[2], g_web.padAxes[3]);
            }
            next += std::chrono::microseconds(8333);
            const auto now = std::chrono::steady_clock::now();
            if (next < now)
                next = now;
            std::this_thread::sleep_until(next);
        }
    }
}

void pes6WebAttach(PS2Runtime &runtime)
{
    g_rt = &runtime;
    g_web.pixels[0] = static_cast<uint8_t *>(std::calloc(kMaxPixels, 1));
    g_web.pixels[1] = static_cast<uint8_t *>(std::calloc(kMaxPixels, 1));
    g_web.running.store(1);
    std::thread(presenterLoop).detach();
    std::thread(audioPump).detach();
}

extern "C" EMSCRIPTEN_KEEPALIVE void *pes6_web_shared() { return &g_web; }
extern "C" EMSCRIPTEN_KEEPALIVE void *pes6_web_audio() { return &g_audio; } // writePos, readPos, ring
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t pes6_web_audio_ring() { return kAudioRing; }

// Layout for the page (offsets in bytes), checked at build time.
static_assert(sizeof(std::atomic<uint32_t>) == 4);
extern "C" EMSCRIPTEN_KEEPALIVE uint32_t pes6_web_layout(int i)
{
    switch (i)
    {
    case 0: return offsetof(WebShared, seq);
    case 1: return offsetof(WebShared, ready);
    case 2: return offsetof(WebShared, width);
    case 3: return offsetof(WebShared, height);
    case 4: return offsetof(WebShared, pixels);
    case 5: return offsetof(WebShared, padSeq);
    case 6: return offsetof(WebShared, padButtons);
    case 7: return offsetof(WebShared, padAxes);
    case 8: return offsetof(WebShared, vblank);
    case 9: return offsetof(WebShared, running);
    case 10: return offsetof(WebShared, frameSkip);
    }
    return 0;
}

int main()
{
    backend_t opfs = wasmfs_create_opfs_backend();
    if (wasmfs_create_directory("/opfs", 0777, opfs) != 0)
        std::fprintf(stderr, "[web] /opfs mount failed\n");
    setenv("PS2X_VBLANK_HZ", "50", 0);
    setenv("PS2X_MC_ROOT", "/opfs/mc0", 0);
    setenv("PES6_SKIP_INTRO", "title", 0);
    setenv("PS2X_GS_THREAD", "1", 0);
    setenv("PS2X_GS_BANDS", "3", 0);
    setenv("PES6_WEB_AUDIO", "1", 0);
    // WebGPU GS device (gs_webgpu_device.cpp; the software GS if the page has no WebGPU) and the native layer, which
    // takes the VU1 model work off the emulated VU1: 9 -> 25 fps in the stadium (docs/WEB_PORT.md)
    setenv("PS2X_GS_BACKEND", "hw", 0);
    setenv("PES6_NATIVE", "all", 0);
    setenv("PS2X_PACING_MAX_LAG_MS", "100", 0); // after the browser stopped a hidden page: no catch-up burst
    // the asynchronous presentation snapshots of the WebGPU device miss the GPU draws in some phases (frozen picture
    // in the logos and menus, docs/WEB_PORT.md): synchronous presentation until that is found
    setenv("PS2X_PRESENT_SYNC", "1", 0);
    // options from the page's URL (?env=NAME=VALUE,NAME=VALUE), put in Module.pes6Env by pes6.js
    char *extra = reinterpret_cast<char *>(MAIN_THREAD_EM_ASM_INT({
        const s = Module['pes6Env'] || '';
        return s ? stringToNewUTF8(s) : 0;
    }));
    // (runs on the browser's main thread, where the page set Module.pes6Env)
    if (extra)
    {
        for (char *tok = std::strtok(extra, ","); tok; tok = std::strtok(nullptr, ","))
            if (char *eq = std::strchr(tok, '='))
            {
                *eq = 0;
                setenv(tok, eq + 1, 1);
                std::fprintf(stderr, "[web] %s=%s\n", tok, eq + 1);
            }
    }
    if (const char *fs = std::getenv("PES6_WEB_FRAMESKIP")) // also from the page's option panel, at run time
        g_web.frameSkip.store(static_cast<uint32_t>(std::atoi(fs)));
    char a0[] = "pes6", a1[] = "/opfs/SLES_542.03", a2[] = "/opfs/pes6.iso", a3[] = "0", a4[] = "/opfs/disc";
    char *argv[] = {a0, a1, a2, a3, a4, nullptr};
    return pes6_main(5, argv);
}
