// pes6-recomp (Windows): PES6_REC=<file.raw> records our hi-res picture (PES6_OWN_TARGET's published frames) as raw
// frames, for winrec.exe (work/win/rec) to encode afterwards: real-time encoding on this 4-core PC took the game from
// 50 to ~28 fps. Opt-in, off by default.
//   PES6_REC_FROM=<s>  seconds after the program's start before recording starts (default 0)
//   PES6_REC_SECS=<s>  seconds recorded (default 60)
//   PES6_REC_HALF=0    keep the full size (default: 2x2 box average, half width and height)
// File: per frame a 16-byte header {uint64 microseconds since the start, uint32 w, uint32 h}, then w*h*3 bytes RGB.
// The publish callback only copies the picture while recording; a worker thread downsamples and writes it.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
const std::chrono::steady_clock::time_point g_procStart = std::chrono::steady_clock::now();
struct Rec
{
    std::mutex m;
    std::vector<uint8_t> px; // newest picture (RGBA)
    uint32_t w = 0, h = 0;
    uint64_t serial = 0;
    bool started = false, active = false;
};
Rec &rec()
{
    static Rec r;
    return r;
}
const char *outPath()
{
    static const char *p = [] { const char *e = std::getenv("PES6_REC"); return (e && *e) ? e : nullptr; }();
    return p;
}
double envD(const char *n, double d)
{
    const char *e = std::getenv(n);
    return (e && *e) ? std::atof(e) : d;
}

void worker()
{
    Rec &r = rec();
    const double from = envD("PES6_REC_FROM", 0.0), secs = envD("PES6_REC_SECS", 60.0);
    const bool half = envD("PES6_REC_HALF", 1.0) != 0.0;
    std::this_thread::sleep_until(g_procStart + std::chrono::milliseconds((long long)(from * 1000.0)));
    FILE *f = std::fopen(outPath(), "wb");
    if (!f)
    {
        std::fprintf(stderr, "[rec] cannot open %s\n", outPath());
        return;
    }
    std::setvbuf(f, nullptr, _IOFBF, 8u << 20);
    {
        std::lock_guard<std::mutex> lk(r.m);
        r.active = true;
    }
    std::fprintf(stderr, "[rec] recording raw frames for %.0f s to %s\n", secs, outPath());
    const auto t0 = std::chrono::steady_clock::now(), end = t0 + std::chrono::milliseconds((long long)(secs * 1000.0));
    std::vector<uint8_t> src, out;
    uint64_t lastSerial = 0, n = 0;
    uint32_t ow = 0, oh = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        uint32_t sw = 0, sh = 0;
        {
            std::lock_guard<std::mutex> lk(r.m);
            if (r.serial != lastSerial && !r.px.empty())
            {
                lastSerial = r.serial;
                src.swap(r.px);
                r.px.clear();
                sw = r.w;
                sh = r.h;
            }
        }
        if (!sw)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const uint64_t us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        ow = half ? sw / 2u : sw;
        oh = half ? sh / 2u : sh;
        out.resize((size_t)ow * oh * 3u);
        uint8_t *o = out.data();
        for (uint32_t y = 0; y < oh; ++y)
        {
            if (half)
            {
                const uint8_t *a = src.data() + (size_t)(2u * y) * sw * 4u, *b = a + (size_t)sw * 4u;
                for (uint32_t x = 0; x < ow; ++x, a += 8, b += 8, o += 3)
                    for (int c = 0; c < 3; ++c)
                        o[c] = (uint8_t)((a[c] + a[c + 4] + b[c] + b[c + 4] + 2) >> 2);
            }
            else
            {
                const uint8_t *a = src.data() + (size_t)y * sw * 4u;
                for (uint32_t x = 0; x < ow; ++x, a += 4, o += 3)
                    o[0] = a[0], o[1] = a[1], o[2] = a[2];
            }
        }
        const uint32_t hdr[4] = {(uint32_t)us, (uint32_t)(us >> 32), ow, oh};
        std::fwrite(hdr, sizeof(hdr), 1, f);
        std::fwrite(out.data(), 1, out.size(), f);
        ++n;
    }
    {
        std::lock_guard<std::mutex> lk(r.m);
        r.active = false;
        r.px.clear();
    }
    std::fclose(f);
    std::fprintf(stderr, "[rec] done: %llu frames (%ux%u) in %.0f s\n", (unsigned long long)n, ow, oh, secs);
}
} // namespace

// called from the publish callback with each of our pictures (RGBA, top-down)
void pes6RecFrame(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    if (!outPath() || !rgba || w < 16u || h < 16u)
        return;
    Rec &r = rec();
    std::lock_guard<std::mutex> lk(r.m);
    if (!r.started)
    {
        r.started = true;
        std::thread(worker).detach();
    }
    if (r.active)
    {
        r.px.assign(rgba, rgba + (size_t)w * h * 4u);
        r.w = w;
        r.h = h;
        ++r.serial;
    }
}
