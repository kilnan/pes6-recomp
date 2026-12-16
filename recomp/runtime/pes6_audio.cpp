// Host audio output for the emulated SPU2 (see pes6_audio.h and ps2xIOP/src/emulator/spu2/).
//
// The SPU2 runs on guest (IOP) time and hands over 48 kHz stereo blocks on the game thread. Two consumers:
//  - WAV file (PS2X_WAV_OUT): every sample as produced, so a headless run can be checked without speakers.
//  - Speakers (window build): an SPSC ring buffer read by raylib's audio thread. Guest time and the host clock
//    drift and jitter (frames take uneven time, the IOP runs in batches), so the reader keeps ~PS2X_AUDIO_LATENCY_MS
//    (default 100 ms PAL, 180 ms NTSC) queued by resampling within +-2 % (inaudible as pitch). If the game runs slower than real time
//    for a while the buffer empties: the output fades out over 2.7 ms, waits until the buffer holds the target
//    again and fades back in (short gaps instead of continuous crackle). If the guest produced a burst (after a
//    stall), anything over 4x the target is dropped.
#include "pes6_audio.h"
#include "pes6_video.h"

#if __has_include("ps2x/iop/spu2_output.h")
#include "ps2x/iop/spu2_output.h"
#define PES6_HAVE_SPU2 1
#else
#define PES6_HAVE_SPU2 0
#endif

#include "raylib.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
    constexpr uint32_t kRate = 48000u;
    constexpr uint64_t kRingFrames = 1u << 16; // 1.36 s
    constexpr uint64_t kRingMask = kRingFrames - 1u;

    struct Output
    {
        // WAV
        FILE *wav = nullptr;
        uint64_t wavFrames = 0;
        uint64_t wavHeaderAt = 0;
        // speakers
        bool speakers = false;
        std::thread discard;
        std::atomic<bool> stop{false};
        AudioStream stream{};
        std::vector<int16_t> ring = std::vector<int16_t>(kRingFrames * 2u);
        std::atomic<uint64_t> writePos{0};
        std::atomic<uint64_t> readPos{0};
        // reader state (audio thread only)
        double frac = 0.0;
        double ratio = 1.0;
        bool playing = false;
        float gain = 0.0f;
        float tailL = 0.0f, tailR = 0.0f;
        // statistics
        std::atomic<uint64_t> underruns{0};
        std::atomic<uint64_t> dropped{0};
        std::atomic<uint64_t> overflow{0};
        uint64_t produced = 0;
        std::chrono::steady_clock::time_point start{};
        uint64_t nextReport = kRate * 30u;
    };

    Output *g_out = nullptr;

    void writeWavHeader(FILE *f, uint64_t frames)
    {
        const uint32_t dataBytes = static_cast<uint32_t>(std::min<uint64_t>(frames * 4u, 0xFFFFFFF0ull - 36u));
        uint8_t h[44];
        auto put32 = [&](int at, uint32_t v)
        {
            h[at] = static_cast<uint8_t>(v);
            h[at + 1] = static_cast<uint8_t>(v >> 8);
            h[at + 2] = static_cast<uint8_t>(v >> 16);
            h[at + 3] = static_cast<uint8_t>(v >> 24);
        };
        auto put16 = [&](int at, uint16_t v)
        {
            h[at] = static_cast<uint8_t>(v);
            h[at + 1] = static_cast<uint8_t>(v >> 8);
        };
        std::memcpy(h, "RIFF", 4);
        put32(4, 36u + dataBytes);
        std::memcpy(h + 8, "WAVEfmt ", 8);
        put32(16, 16u);
        put16(20, 1u);
        put16(22, 2u);
        put32(24, kRate);
        put32(28, kRate * 4u);
        put16(32, 4u);
        put16(34, 16u);
        std::memcpy(h + 36, "data", 4);
        put32(40, dataBytes);
        const long here = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::fwrite(h, 1, sizeof(h), f);
        if (here > 0)
            std::fseek(f, here, SEEK_SET);
        std::fflush(f);
    }

    void report(const char *when)
    {
        Output &o = *g_out;
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - o.start).count();
        const double guest = static_cast<double>(o.produced) / kRate;
        const uint64_t fill = o.writePos.load() - o.readPos.load();
        std::fprintf(stderr,
                     "[audio] %s: %.1f s of sound in %.1f s wall (%.0f%% of real time), speakers=%d underruns=%llu "
                     "dropped=%llu frames, queued=%.0f ms, wav=%.1f s\n",
                     when, guest, wall, wall > 0 ? 100.0 * guest / wall : 0.0, o.speakers ? 1 : 0,
                     static_cast<unsigned long long>(o.underruns.load()), static_cast<unsigned long long>(o.dropped.load()),
                     1000.0 * static_cast<double>(fill) / kRate, static_cast<double>(o.wavFrames) / kRate);
    }

    std::atomic<bool> g_muted{false};
    pes6::AudioMixer g_mixer = nullptr;
    // game thread
    void sink(const int16_t *stereoIn, size_t frames, void *)
    {
        Output &o = *g_out;
        const int16_t *stereo = stereoIn;
        static std::vector<int16_t> mixed;
        if (g_mixer != nullptr) // our CRI renderer adds its output (pes6_audio_cri.cpp)
        {
            mixed.assign(stereoIn, stereoIn + frames * 2u);
            g_mixer(mixed.data(), frames);
            stereo = mixed.data();
        }
        if (o.wav != nullptr)
        {
            std::fwrite(stereo, 4u, frames, o.wav);
            o.wavFrames += frames;
            if (o.wavFrames / kRate > o.wavHeaderAt / kRate)
            {
                // the header says whole seconds while running (the final count at shutdownAudio): the same file
                // whatever the size of the blocks the SPU2 hands over (PS2X_SPU2=fast makes them larger)
                o.wavHeaderAt = o.wavFrames;
                writeWavHeader(o.wav, o.wavFrames / kRate * kRate);
            }
        }
        if ((o.speakers || o.discard.joinable()) && !g_muted.load(std::memory_order_relaxed))
        {
            const uint64_t w = o.writePos.load(std::memory_order_relaxed);
            const uint64_t r = o.readPos.load(std::memory_order_acquire);
            const uint64_t space = kRingFrames - 1u - (w - r);
            const size_t n = static_cast<size_t>(std::min<uint64_t>(frames, space));
            for (size_t i = 0; i < n; ++i)
            {
                const uint64_t at = ((w + i) & kRingMask) * 2u;
                o.ring[at] = stereo[i * 2u];
                o.ring[at + 1u] = stereo[i * 2u + 1u];
            }
            o.writePos.store(w + n, std::memory_order_release);
            if (n < frames)
                o.overflow.fetch_add(frames - n, std::memory_order_relaxed);
        }
        o.produced += frames;
        if (o.produced >= o.nextReport)
        {
            o.nextReport += kRate * 30u;
            report("running");
        }
    }

    // raylib audio thread
    void speakerCallback(void *buffer, unsigned int frames)
    {
        Output &o = *g_out;
        int16_t *out = static_cast<int16_t *>(buffer);
        const uint64_t w = o.writePos.load(std::memory_order_acquire);
        uint64_t r = o.readPos.load(std::memory_order_relaxed);
        // An intentional gap (load turbo or movie preparation) is a stream
        // boundary. Fade out now, discard stale sound and prime on resume.
        if (g_muted.load(std::memory_order_acquire))
        {
            o.playing = false;
            r = w;
        }
        const uint64_t targetFrames = pes6::audioLatencyMs() * kRate / 1000u;
        uint64_t fill = w - r;
        if (fill > targetFrames * 4u)
        {
            const uint64_t skip = fill - targetFrames * 2u;
            r += skip;
            fill -= skip;
            o.dropped.fetch_add(skip, std::memory_order_relaxed);
        }
        if (o.playing)
        {
            double error = (static_cast<double>(fill) - static_cast<double>(targetFrames)) / static_cast<double>(targetFrames);
            error = error < -1.0 ? -1.0 : (error > 1.0 ? 1.0 : error);
            const double target = 1.0 + 0.02 * error;
            o.ratio += (target - o.ratio) * 0.1;
        }
        for (unsigned int i = 0; i < frames; ++i)
        {
            float l = 0.0f, rr = 0.0f;
            if (!o.playing && (w - r) >= targetFrames)
            {
                o.playing = true;
                o.frac = 0.0;
                o.ratio = 1.0;
            }
            if (o.playing && (w - r) < 2u)
            {
                o.playing = false;
                o.underruns.fetch_add(1, std::memory_order_relaxed);
            }
            if (o.playing)
            {
                const uint64_t a = (r & kRingMask) * 2u;
                const uint64_t b = ((r + 1u) & kRingMask) * 2u;
                const float t = static_cast<float>(o.frac);
                l = o.ring[a] + t * static_cast<float>(o.ring[b] - o.ring[a]);
                rr = o.ring[a + 1u] + t * static_cast<float>(o.ring[b + 1u] - o.ring[a + 1u]);
                if (o.gain < 1.0f)
                {
                    o.gain = std::min(1.0f, o.gain + 1.0f / 128.0f);
                    l *= o.gain;
                    rr *= o.gain;
                }
                o.tailL = l;
                o.tailR = rr;
                o.frac += o.ratio;
                while (o.frac >= 1.0)
                {
                    o.frac -= 1.0;
                    ++r;
                }
            }
            else
            {
                // fade the last value to zero (no click), stay silent until the buffer refills
                o.gain = 0.0f;
                o.tailL *= 0.97f;
                o.tailR *= 0.97f;
                l = o.tailL;
                rr = o.tailR;
            }
            out[i * 2u] = static_cast<int16_t>(l);
            out[i * 2u + 1u] = static_cast<int16_t>(rr);
        }
        o.readPos.store(r, std::memory_order_release);
    }
}

#ifdef __EMSCRIPTEN__
// web build: the speaker callback for the page's audio pump (48 kHz stereo int16); silence before installAudio
void pes6WebAudioPull(int16_t *out, unsigned int frames)
{
    if (g_out == nullptr || !g_out->speakers)
    {
        std::memset(out, 0, size_t(frames) * 4u);
        return;
    }
    speakerCallback(out, frames);
}
#endif

namespace pes6
{
    unsigned audioLatencyMs()
    {
        static const unsigned overrideMs = [] {
            const char *ms = std::getenv("PS2X_AUDIO_LATENCY_MS");
            const int n = ms ? std::atoi(ms) : 0;
            return n >= 20 && n <= 1000 ? unsigned(n) : 0u;
        }();
        // Keep enough PCM for the heavier post-goal cuts at native 60.
        // SetGsCrt can still change modes after the stream opens.
        return overrideMs ? overrideMs : (ps2xVideo60Hz() ? 180u : 100u);
    }

    void installAudio()
    {
#if PES6_HAVE_SPU2
        if (!ps2x_spu2_enabled())
        {
            std::fprintf(stderr, "[audio] off (PS2X_AUDIO=0)\n");
            return;
        }
        g_out = new Output();
        Output &o = *g_out;
        o.start = std::chrono::steady_clock::now();
        const unsigned initialMs = audioLatencyMs(); // cache any user override before starting the callback
        if (const char *path = std::getenv("PS2X_WAV_OUT"); path != nullptr && *path != '\0')
        {
            o.wav = std::fopen(path, "wb");
            if (o.wav != nullptr)
                writeWavHeader(o.wav, 0);
            std::fprintf(stderr, "[audio] WAV output %s: %s\n", path, o.wav ? "open" : "FAILED");
        }
        const bool headless = std::getenv("PS2X_HEADLESS") != nullptr;
#ifndef __EMSCRIPTEN__
        // Test the actual speaker ring, resampler and underrun path silently.
        if (const char *v = std::getenv("PES6_AUDIO_NULL"); headless && v && !std::strcmp(v, "1"))
        {
            std::fprintf(stderr, "[audio] silent 48 kHz callback (PES6_AUDIO_NULL)\n");
            o.discard = std::thread([&o] {
                constexpr unsigned frames = kRate / 100u;
                int16_t block[frames * 2u];
                auto next = std::chrono::steady_clock::now();
                while (!o.stop.load(std::memory_order_relaxed))
                {
                    speakerCallback(block, frames);
                    next += std::chrono::milliseconds(10);
                    std::this_thread::sleep_until(next);
                }
            });
            // A headless vblank limit exits directly after joining the EE.
            // Include the last partial reporting period in the test result.
            std::atexit([] {
                if (g_out && g_out->discard.joinable())
                    shutdownAudio();
            });
        }
#endif
#ifdef __EMSCRIPTEN__
        // web build, browser page (web/harness/web_main.cpp): no raylib device; the page's audio pump calls
        // pes6WebAudioPull (the speaker callback) from its own thread and feeds an AudioWorklet
        if (std::getenv("PES6_WEB_AUDIO") != nullptr)
            o.speakers = true;
#endif
        if (!headless && IsAudioDeviceReady())
        {
            SetAudioStreamBufferSizeDefault(1024);
            o.stream = LoadAudioStream(kRate, 16, 2);
            if (IsAudioStreamValid(o.stream))
            {
                SetAudioStreamCallback(o.stream, speakerCallback);
                if (const char *vol = std::getenv("PS2X_AUDIO_VOLUME")) // 0..1 (default 1)
                    SetAudioStreamVolume(o.stream, static_cast<float>(std::atof(vol)));
                o.speakers = true;
                PlayAudioStream(o.stream);
            }
        }
        std::fprintf(stderr, "[audio] SPU2 on, speakers=%d, initial target latency %u ms\n", o.speakers ? 1 : 0,
                     initialMs);
        ps2x_spu2_set_sink(sink, nullptr);
#else
        std::fprintf(stderr, "[audio] this runtime has no SPU2 emulation (ps2recomp-audio.patch not applied)\n");
#endif
    }

    void setAudioMixer(AudioMixer mixer)
    {
        g_mixer = mixer;
    }

    void setAudioMuted(bool muted)
    {
        g_muted.store(muted, std::memory_order_release);
    }

    void shutdownAudio()
    {
#if PES6_HAVE_SPU2
        if (g_out == nullptr)
            return;
        ps2x_spu2_set_sink(nullptr, nullptr);
        if (g_out->discard.joinable())
        {
            g_out->stop.store(true, std::memory_order_relaxed);
            g_out->discard.join();
        }
        report("end");
        if (g_out->wav != nullptr)
        {
            writeWavHeader(g_out->wav, g_out->wavFrames);
            std::fclose(g_out->wav);
            g_out->wav = nullptr;
        }
        // the stream is closed with the audio device by the runtime
#endif
    }
}
