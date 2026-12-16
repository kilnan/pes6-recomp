// Movies decoded on the Mac (phase 2d, docs/GAME_MOVIES.md). Opt-in prototype.
//
//   PES6_MOVIES=mac   the game's movie call 0x135C40(file) is answered on the host: the PSS file is copied once from the
//                     disc image into a cache folder (PES6_MOVIE_CACHE, default ~/Library/Caches/PES6 Recomp), decoded
//                     by AVFoundation and shown by the presenter (gs_hw_movie.inl) in place of the game's picture, while
//                     the game waits (its EE thread is held in the call, and with it the IOP and the SPU2, which follow EE time); a pad button
//                     after the first second skips it, as the game's own loop does (after 11 pictures). Its sound (SShd PCM, 48 kHz
//                     stereo) goes straight to the output (ps2x_spu2_emit: the SPU2 is held with the game), paced on the
//                     pictures' clock (ahead of it by the speakers' queue, PS2X_AUDIO_LATENCY_MS, when there are speakers).
//                     The button is read as the game reads it (the scripted override when one is active, else the host
//                     pads/keyboard): a pad script's "t<ms>" presses (host clock) land while the game is held.
//                     Afterwards the pacer's host deadlines move on by the time held (PS2X_REALTIME): the game does not
//                     run at full speed to catch up the movie's length (the speakers' queue dropped the sound of that rush).
//   Without the switch the play loop 0x135840 still returns at once (pes6_hle.cpp): the movie is skipped.
// The game's own player (setup 0x1354E0, IPU decode thread, cleanup 0x135370) does not run at all with the switch.
#include "pes6_overrides.h"
#include "pes6_audio.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "ps2x/iop/spu2_output.h"
#include "runtime/ps2_pad.h"
#include "Stubs/Pad.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

bool gsHwMoviePlay(const char *path, double displayAspect, double startSeconds); // gs_fast_metal.mm (gs_hw_present.h)
bool gsHwMoviePlaying();
void gsHwMovieStop();
uint64_t gsHwMovieShown();
void gsHwMovieSync(double &lateAvgMs, double &lateMaxMs, uint64_t &lateOver40, uint64_t &early);
double gsHwSteadySeconds();

namespace pes6
{
    bool isoLocate(const std::string &path, uint32_t &lsn, uint32_t &size); // pes6_iso.cpp

    namespace
    {
        // the movie's sound: SShd header (type 1 = PCM s16le, rate, channels, interleave), then SSbd blocks of
        // <interleave> bytes per channel, carried in the program stream's private_stream_1 packets
        struct Pcm
        {
            std::vector<int16_t> lr; // interleaved stereo
            uint32_t rate = 48000;
            std::atomic<size_t> pos{0};
        };
        Pcm g_pcm;

        bool demuxPcm(const std::string &file, Pcm &out)
        {
            std::ifstream f(file, std::ios::binary);
            if (!f)
                return false;
            std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            std::vector<uint8_t> payload;
            for (size_t p = 0; p + 6 <= d.size();)
            {
                if (!(d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 1))
                {
                    ++p;
                    continue;
                }
                const uint8_t id = d[p + 3];
                if (id == 0xBA) // pack header (MPEG-2: 14 bytes + stuffing)
                {
                    if (p + 14 > d.size())
                        break;
                    p += 14 + (d[p + 13] & 7u);
                    continue;
                }
                if (id < 0xBB)
                {
                    ++p;
                    continue;
                }
                const size_t len = (size_t(d[p + 4]) << 8) | d[p + 5];
                if (id == 0xBD && p + 9 <= d.size())
                {
                    const size_t hdr = 9 + d[p + 8];          // PES header
                    const size_t body = p + hdr + 4;            // + the 4-byte sub-stream header of PSS audio
                    if (body < p + 6 + len && p + 6 + len <= d.size())
                        payload.insert(payload.end(), d.begin() + long(body), d.begin() + long(p + 6 + len));
                }
                p += 6 + len;
            }
            // SShd: "SShd", size 24, type, rate, channels, interleave, ...; then "SSbd", size
            size_t h = 0;
            for (; h + 4 <= payload.size(); ++h)
                if (std::memcmp(&payload[h], "SShd", 4) == 0)
                    break;
            if (h + 40 > payload.size())
                return false;
            uint32_t type, rate, ch, il, bsize;
            std::memcpy(&type, &payload[h + 8], 4);
            std::memcpy(&rate, &payload[h + 12], 4);
            std::memcpy(&ch, &payload[h + 16], 4);
            std::memcpy(&il, &payload[h + 20], 4);
            if (std::memcmp(&payload[h + 32], "SSbd", 4) != 0 || type != 1 || ch != 2 || il == 0 || il > 65536)
                return false;
            std::memcpy(&bsize, &payload[h + 36], 4);
            const size_t start = h + 40, n = std::min<size_t>(bsize, payload.size() - start) / (2 * il) * (2 * il);
            out.lr.resize(n / 2);
            const uint32_t perCh = il / 2; // samples per channel per block
            for (size_t b = 0, o = 0; b + 2 * il <= n; b += 2 * il)
                for (uint32_t i = 0; i < perCh; ++i, o += 2)
                {
                    std::memcpy(&out.lr[o], &payload[start + b + 2 * i], 2);
                    std::memcpy(&out.lr[o + 1], &payload[start + b + il + 2 * i], 2);
                }
            out.rate = rate;
            out.pos.store(0);
            return true;
        }
        std::string cacheDir()
        {
            if (const char *e = std::getenv("PES6_MOVIE_CACHE"); e && *e)
                return e;
            const char *home = std::getenv("HOME");
            return std::string(home ? home : "/tmp") + "/Library/Caches/PES6 Recomp";
        }
        // the PSS out of the disc image, once (the .mpg name is what AVFoundation recognises)
        std::string cachedCopy(const std::string &name)
        {
            uint32_t lsn = 0, size = 0;
            if (!isoLocate(name, lsn, size))
                return {};
            const std::string dir = cacheDir();
            ::mkdir(dir.c_str(), 0755);
            std::string base = name.substr(name.find_last_of("\\/:") + 1);
            base = base.substr(0, base.find(';'));
            base = base.substr(0, base.find('.')) + ".mpg";
            const std::string out = dir + "/" + base;
            struct stat sb{};
            if (::stat(out.c_str(), &sb) == 0 && uint64_t(sb.st_size) == size)
                return out;
            std::ifstream in(PS2Runtime::getIoPaths().cdImage, std::ios::binary);
            std::ofstream of(out + ".part", std::ios::binary);
            if (!in || !of)
                return {};
            in.seekg(std::streamoff(lsn) * 2048);
            std::vector<char> buf(1 << 20);
            for (uint64_t left = size; left > 0;)
            {
                const size_t n = size_t(std::min<uint64_t>(left, buf.size()));
                if (!in.read(buf.data(), std::streamsize(n)))
                    return {};
                of.write(buf.data(), std::streamsize(n));
                left -= n;
            }
            of.close();
            std::rename((out + ".part").c_str(), out.c_str());
            std::fprintf(stderr, "[pes6:movie] %s copied from the disc image to %s\n", name.c_str(), out.c_str());
            return out;
        }

        std::string guestString(uint8_t *rdram, uint32_t p)
        {
            std::string s;
            for (uint32_t i = 0; p && i < 128; ++i)
            {
                const char c = char(rdram[(p + i) & 0x01FFFFFFu]);
                if (!c)
                    break;
                s += c;
            }
            return s;
        }

        // 0x135C40(a0): plays the file set by 0x135DA0 (a pointer at base + 0x53D0F8, base = *(gp - 23504)); returns 0
        void moviePlay(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t gp = GPR_U32(ctx, 28);
            const uint32_t base = *reinterpret_cast<uint32_t *>(rdram + ((gp - 23504u) & 0x01FFFFFCu));
            const uint32_t pathPtr = *reinterpret_cast<uint32_t *>(rdram + ((base + 0x53D0F8u) & 0x01FFFFFCu));
            std::string name = guestString(rdram, pathPtr);
            std::fprintf(stderr, "[pes6:movie] vb%llu the game plays \"%s\"\n", (unsigned long long)rt->eeScheduler().currentVSyncTick(), name.c_str());
            // PES6_SKIP_INTRO: the intro movie (before the menus, scene stack level 0 < 4) is skipped as without the switch
            {
                const char *skip = std::getenv("PES6_SKIP_INTRO");
                uint32_t scene0 = 0;
                std::memcpy(&scene0, rdram + 0x00510FD0u, 4);
                if (skip && *skip && std::strcmp(skip, "0") != 0 && scene0 < 4u)
                {
                    std::fprintf(stderr, "[pes6:movie] skipped (PES6_SKIP_INTRO, scene %u)\n", scene0);
                    SET_GPR_U32(ctx, 2, 0u);
                    ctx->pc = GPR_U32(ctx, 31);
                    return;
                }
            }
            // "cdrom0:\PES6PAL.PSS;1" -> "\PES6PAL.PSS"
            if (const size_t c = name.find(':'); c != std::string::npos)
                name = name.substr(c + 1);
            // No SPU2 blocks can be produced during the copy, demux and
            // decoder warm-up. Start a fresh queue with the first PCM block.
            pes6::setAudioMuted(true);
            const auto held0 = std::chrono::steady_clock::now();
            const std::string file = cachedCopy(name);
            // the sound first (demultiplexing reads the whole file: done before the clock starts)
            const bool haveSound = !file.empty() && demuxPcm(file, g_pcm);
            // one clock for pictures and sound: the first picture is due 0.2 s from now (time to decode it); the sound
            // is emitted ahead of that clock by the speakers' queue (pes6_audio.cpp keeps PS2X_AUDIO_LATENCY_MS queued,
            // none in offline runs with WAV output only)
            double lead = 0.0;
            const char *silent = std::getenv("PES6_AUDIO_NULL");
            if (!std::getenv("PS2X_HEADLESS") || (silent && !std::strcmp(silent, "1")))
            {
                lead = pes6::audioLatencyMs() / 1000.0;
            }
            const double start = gsHwSteadySeconds() + 0.2;
            // PAL: 640x384 on a 512-line screen = 16:9; NTSC 640x320 on 448 lines = 16:9 too
            const bool ok = !file.empty() && gsHwMoviePlay(file.c_str(), 16.0 / 9.0, start);
            if (!ok)
                std::fprintf(stderr, "[pes6:movie] cannot play it on the Mac: skipped\n");
            // its sound straight to the output (the SPU2 is held with the game): a host thread, 10 ms at a time, each
            // block emitted when its time on the movie's clock comes (minus the lead); the sync check notes how late
            bool audio = false;
            std::atomic<bool> audioStop{false};
            std::atomic<double> audioLateMax{0.0};
            std::thread audioThread;
            if (ok && haveSound)
            {
                audio = true;
                std::fprintf(stderr, "[pes6:movie] sound: %zu frames at %u Hz to the output, %.0f ms ahead of the pictures\n",
                             g_pcm.lr.size() / 2, g_pcm.rate, lead * 1000.0);
                audioThread = std::thread([&audioStop, &audioLateMax, start, lead] {
                    const size_t chunk = g_pcm.rate / 100u;
                    for (size_t k = 0; !audioStop.load() && 2 * (k + 1) * chunk <= g_pcm.lr.size(); ++k)
                    {
                        const double due = start - lead + double(k * chunk) / double(g_pcm.rate);
                        for (double now = gsHwSteadySeconds(); now < due && !audioStop.load(); now = gsHwSteadySeconds())
                            std::this_thread::sleep_for(std::chrono::microseconds(int64_t(std::min(0.005, due - now) * 1e6) + 1));
                        const double late = gsHwSteadySeconds() - due;
                        if (late > audioLateMax.load())
                            audioLateMax.store(late);
                        if (k == 0)
                            pes6::setAudioMuted(false);
                        ps2x_spu2_emit(&g_pcm.lr[2 * k * chunk], chunk);
                        g_pcm.pos.store((k + 1) * chunk);
                    }
                });
            }
            // the game waits here (its EE thread does not run, nor the IOP and the SPU2, which follow EE time); a pad
            // button after the first second skips, read as the game would read it (scripted override or host pads)
            bool skipped = false;
            while (ok && gsHwMoviePlaying())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (gsHwSteadySeconds() < start + 1.0)
                    continue;
                for (int port = 0; port < 2 && !skipped; ++port)
                {
                    uint16_t buttons = 0xFFFFu;
                    if (ps2_stubs::readPadButtonsNow(rt, port, 0, buttons) && buttons != 0xFFFFu)
                    {
                        skipped = true;
                        std::fprintf(stderr, "[pes6:movie] button 0x%04x on port %d at %.2f s: skipped\n", unsigned(~buttons & 0xFFFFu),
                                     port + 1, gsHwSteadySeconds() - start);
                        gsHwMovieStop();
                    }
                }
            }
            while (gsHwMoviePlaying()) // (the decode thread lets go of its picture)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            audioStop.store(true);
            if (audioThread.joinable())
                audioThread.join();
            pes6::setAudioMuted(false);
            // the guest did not run for this long: the pacer's deadlines move on with it (PS2X_REALTIME)
            const auto held = std::chrono::steady_clock::now() - held0;
            rt->eeScheduler().shiftHostDeadlines(held);
            double lateAvg = 0.0, lateMax = 0.0;
            uint64_t over40 = 0, early = 0;
            gsHwMovieSync(lateAvg, lateMax, over40, early);
            const double audioPos = audio ? double(g_pcm.pos.load()) / g_pcm.rate : 0.0;
            std::fprintf(stderr, "[pes6:movie] vb%llu done: %llu pictures shown, %zu sound frames played%s; held %.2f s (pacer moved on)\n",
                         (unsigned long long)rt->eeScheduler().currentVSyncTick(), (unsigned long long)gsHwMovieShown(), audio ? g_pcm.pos.load() : size_t(0),
                         skipped ? ", skipped by a button" : "", std::chrono::duration<double>(held).count());
            std::fprintf(stderr, "[pes6:movie] sync: pictures on screen %.1f ms after their time on average (max %.1f, %llu over 40 ms, %llu early); "
                                 "sound blocks at most %.1f ms late, %.2f s emitted, %.0f ms ahead\n",
                         lateAvg, lateMax, (unsigned long long)over40, (unsigned long long)early, audioLateMax.load() * 1000.0, audioPos, lead * 1000.0);
            SET_GPR_U32(ctx, 2, 0u);
            ctx->pc = GPR_U32(ctx, 31);
        }
    }

    void installMovies(PS2Runtime &runtime)
    {
        const char *e = std::getenv("PES6_MOVIES");
        if (!e || std::strcmp(e, "mac") != 0)
            return;
        if (!runtime.hasFunction(0x00135C40u))
            return;
        runtime.replaceFunction(0x00135C40u, moviePlay);
        std::fprintf(stderr, "[pes6] PES6_MOVIES=mac: movies decoded on the Mac (0x135C40)\n");
    }
}
