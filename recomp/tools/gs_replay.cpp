// GS trace replayer (session 44, docs/GS_RECORD_REPLAY.md). Feeds a recording made with PS2X_GS_RECORD to a GS raster
// backend without the game, and reports per-frame GPU/wall time; optionally writes the presented frames as PNG.
//
// usage: gs_replay <trace.gz> [metal|soft|fast] [--frames <dir>] [--every <n>] [--csv <file>] [--repeat <n>] [--quiet]
//   metal  the exact GPU renderer (GSHwRenderer + Metal device, default); PS2X_GS_SCALE etc. apply as in the game
//   soft   the CPU backend (reference)
//   fast   the fast renderer prototype (gs_fast_renderer.h, session 45)
//   --frames <dir>  write every n-th presented frame (--every, default 1) as <dir>/frame_<vblank>.png
//   --csv <file>    one line per presented frame: index, vblank, primitives, uploads (bytes), gpu_ms, wall_ms, hash_ok
//   --repeat <n>    replay the whole trace n times (timings of the last pass are reported)
//   --hashes <file> one line per presented frame: vblank, FNV-1a of the presented picture and, at PS2X_GS_SCALE > 1, of
//                   the N-times-larger picture (session 46: compares two backends at x2/x3, `diff` the files); with
//                   --frames the larger picture is also written as hframe_<vblank>.png
//   --async         present as the window does (gsHwSetAsyncPresentation): the picture shown may be the previous
//                   presentation's, so a frame counts as identical when it matches the recording's hash of this
//                   presentation or of the one before (session 46, the fast renderer's asynchronous presentation)
// A "frame" is the stretch of calls between two presentations (the recording run presents once per vblank). Its GPU
// time is the Metal device's busy time for the command buffers that completed in that stretch (the presentation
// waits for the GPU, so it is complete). hash_ok compares the presented picture with the hash the recording backend
// produced for the same presentation: an exact backend must match on every frame.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_hw_renderer.h"
#include "runtime/gs/gs_fast_renderer.h"
#include "runtime/gs/gs_record.h"
#include "gs/hw/gs_hw_device.h"
#include "gs/hw/gs_hw_present.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace
{
bool writePng(const std::string &path, const uint8_t *rgba, uint32_t w, uint32_t h)
{
    std::vector<uint8_t> raw;
    raw.reserve(size_t(h) * (size_t(w) * 4 + 1));
    for (uint32_t y = 0; y < h; ++y)
    {
        raw.push_back(0);
        const uint8_t *row = rgba + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x)
        {
            raw.push_back(row[x * 4 + 0]);
            raw.push_back(row[x * 4 + 1]);
            raw.push_back(row[x * 4 + 2]);
            raw.push_back(255);
        }
    }
    uLongf zlen = compressBound(raw.size());
    std::vector<uint8_t> z(zlen);
    if (compress2(z.data(), &zlen, raw.data(), raw.size(), 1) != Z_OK)
        return false;
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    auto be32 = [](uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; };
    auto chunk = [&](const char *type, const uint8_t *data, uint32_t len) {
        uint8_t b[8];
        be32(b, len);
        std::memcpy(b + 4, type, 4);
        std::fwrite(b, 1, 8, f);
        if (len)
            std::fwrite(data, 1, len, f);
        uLong crc = crc32(0, reinterpret_cast<const Bytef *>(type), 4);
        if (len)
            crc = crc32(crc, data, len);
        be32(b, static_cast<uint32_t>(crc));
        std::fwrite(b, 1, 4, f);
    };
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    std::fwrite(sig, 1, 8, f);
    uint8_t ihdr[13];
    be32(ihdr, w);
    be32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk("IHDR", ihdr, 13);
    chunk("IDAT", z.data(), static_cast<uint32_t>(zlen));
    chunk("IEND", nullptr, 0);
    std::fclose(f);
    return true;
}

struct Reader
{
    gzFile f = nullptr;
    bool ok = true;
    void read(void *p, size_t n)
    {
        if (n && gzread(f, p, static_cast<unsigned>(n)) != static_cast<int>(n))
            ok = false;
    }
    template <class T> T get()
    {
        T v{};
        read(&v, sizeof(T));
        return v;
    }
};

struct FrameStat
{
    uint64_t vblank = 0, prims = 0, uploadBytes = 0;
    double gpuMs = 0, wallMs = 0;
    int hashOk = -1;
    uint64_t hash = 0, hiHash = 0;
    uint32_t hiW = 0, hiH = 0;
};

double median(std::vector<double> v)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double pct(std::vector<double> v, double p)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(p * (v.size() - 1) + 0.5))];
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <trace.gz> [metal|soft|fast] [--frames <dir>] [--every <n>] [--csv <file>] [--repeat <n>] [--quiet]\n", argv[0]);
        return 2;
    }
    std::string trace = argv[1], which = "metal", frameDir, csvPath, hashPath;
    int every = 1, repeat = 1;
    bool quiet = false, async = false;
    size_t asyncLag[3] = {};
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "metal" || a == "soft" || a == "fast")
            which = a;
        else if (a == "--frames" && i + 1 < argc)
            frameDir = argv[++i];
        else if (a == "--every" && i + 1 < argc)
            every = std::max(1, std::atoi(argv[++i]));
        else if (a == "--csv" && i + 1 < argc)
            csvPath = argv[++i];
        else if (a == "--async")
            async = true;
        else if (a == "--hashes" && i + 1 < argc)
            hashPath = argv[++i];
        else if (a == "--repeat" && i + 1 < argc)
            repeat = std::max(1, std::atoi(argv[++i]));
        else if (a == "--quiet")
            quiet = true;
        else
        {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    if (const char *rz = std::getenv("GS_REPLAY_ROUND"); rz && std::strcmp(rz, "zero") == 0)
        std::fesetround(FE_TOWARDZERO); // experiment
    if (!frameDir.empty())
        std::system(("mkdir -p '" + frameDir + "'").c_str());

    std::vector<FrameStat> stats;
    uint64_t totalPrims = 0;
    double passWall = 0;
    for (int pass = 0; pass < repeat; ++pass)
    {
        Reader r;
        r.f = gzopen(trace.c_str(), "rb");
        if (!r.f)
        {
            std::fprintf(stderr, "cannot open %s\n", trace.c_str());
            return 1;
        }
        gzbuffer(r.f, 1 << 20);
        GSRecord::Header h = r.get<GSRecord::Header>();
        if (std::memcmp(h.magic, GSRecord::kMagic, 8) != 0 || h.version != GSRecord::kVersion)
        {
            std::fprintf(stderr, "%s: not a GS recording (or another version)\n", trace.c_str());
            return 1;
        }
        if (h.sizeVertex != sizeof(GSVertex) || h.sizeDrawState != sizeof(GSDrawState) || h.sizeTex0 != sizeof(GSTex0Reg) ||
            h.sizeTexClut != sizeof(GSTexClutReg) || h.sizeTransfer != sizeof(GSTransferCommand) ||
            h.sizePresent != sizeof(GSPresentationRequest) || h.sizeContext != sizeof(GSContext))
        {
            std::fprintf(stderr, "%s: recorded with different GS structures than this replayer was built with\n", trace.c_str());
            return 1;
        }
        if (r.get<uint8_t>() != GSRecord::OpVram)
        {
            std::fprintf(stderr, "%s: no initial local memory\n", trace.c_str());
            return 1;
        }
        const uint32_t vramSize = r.get<uint32_t>();
        uint8_t *vram = static_cast<uint8_t *>(std::aligned_alloc(16384, (vramSize + 16383u) & ~16383u));
        r.read(vram, vramSize);

        std::unique_ptr<GSRasterBackend> backend;
        GSHwRenderer *hw = nullptr;
        GSFastRenderer *fast = nullptr;
        if (which == "metal")
        {
            GSHw::Device *dev = GSHw::CreateMetalDevice();
            if (!dev)
            {
                std::fprintf(stderr, "no Metal device\n");
                return 1;
            }
            auto b = std::make_unique<GSHwRenderer>(dev);
            hw = b.get();
            backend = std::move(b);
        }
        else if (which == "fast")
        {
            auto f = GSFastRenderer::Create();
            if (!f)
            {
                std::fprintf(stderr, "the fast renderer did not start\n");
                return 1;
            }
            fast = f.get();
            backend = std::move(f);
        }
        else
            backend = std::make_unique<GSCpuBackend>();
        backend->Initialize(vram, vramSize);
        if (hw && !hw->Ok())
        {
            std::fprintf(stderr, "the Metal renderer did not start\n");
            return 1;
        }
        if (pass == 0)
            std::fprintf(stderr, "[replay] %s: vblank %u, %u vblanks planned, backend %s\n", trace.c_str(), h.startVblank, h.vblanks,
                         which.c_str());

        stats.clear();
        totalPrims = 0;
        GSDrawState state{};
        GSPrimitiveBatch batch{};
        std::vector<uint8_t> buf, l2h;
        gsHwSetAsyncPresentation(async);
        uint64_t prevHash[3] = {};
        uint32_t prevW[3] = {}, prevH[3] = {};
        uint64_t vblank = h.startVblank, prims = 0, uploads = 0, gpuLast = hw ? hw->GpuNanoseconds() : (fast ? fast->GpuNanoseconds() : 0);
        using clk = std::chrono::steady_clock;
        auto wallLast = clk::now();
        const auto passStart = clk::now();
        bool end = false;
        uint64_t calls = 0, firstBad = 0, firstClutBad = 0, checks = 0, checksOk = 0;
        std::array<uint8_t, 12> lastOps{};
        while (!end && r.ok)
        {
            const uint8_t op = r.get<uint8_t>();
            if (!r.ok)
                break;
            if (op != GSRecord::OpVsync && op != GSRecord::OpVramHash && op != GSRecord::OpClutCheck && op != GSRecord::OpVram && op != GSRecord::OpClutState &&
                op != GSRecord::OpEnd)
            {
                ++calls;
                lastOps[calls % lastOps.size()] = op;
            }
            switch (op)
            {
            case GSRecord::OpEnd:
                end = true;
                break;
            case GSRecord::OpState:
                r.read(&state, sizeof(state));
                break;
            case GSRecord::OpPrim:
            {
                const uint8_t n = r.get<uint8_t>();
                batch = GSPrimitiveBatch{};
                batch.vertexCount = n;
                r.read(batch.vertices.data(), sizeof(GSVertex) * n);
                batch.state = state;
                {
                    // GS_REPLAY_DROP=sprite|tri|tritex|triflat (diagnostic, docs/NATIVE_PORT.md): leave out a class of
                    // primitives to see what it costs on the GPU (the pictures are then wrong, of course)
                    static const char *drop = std::getenv("GS_REPLAY_DROP");
                    if (drop)
                    {
                        const bool sprite = state.prim.type == GS_PRIM_SPRITE;
                        const bool tri = state.prim.type == GS_PRIM_TRIANGLE || state.prim.type == GS_PRIM_TRISTRIP || state.prim.type == GS_PRIM_TRIFAN;
                        const std::string d(drop);
                        if ((d == "sprite" && sprite) || (d == "tri" && tri) || (d == "tritex" && tri && state.prim.tme) ||
                            (d == "triflat" && tri && !state.prim.tme))
                        {
                            ++prims;
                            ++totalPrims;
                            break;
                        }
                    }
                }
                backend->Submit(batch);
                ++prims;
                ++totalPrims;
                break;
            }
#ifdef GS_RECORD_HAS_STRIP
            case GSRecord::OpStrip:
            {
                // a native strip (docs/NATIVE_PORT.md): the fast renderer may draw it with PES6_NATIVE_GPU
                const uint32_t n = r.get<uint32_t>();
                thread_local std::vector<GSVertex> tv;
                tv.resize(size_t(n) * 3u);
                r.read(tv.data(), sizeof(GSVertex) * 3u * n);
                backend->SubmitStrip(state, tv.data(), n);
                prims += n;
                totalPrims += n;
                break;
            }
#endif
            case GSRecord::OpLoadClut:
            {
                const GSTex0Reg t = r.get<GSTex0Reg>();
                const GSTexClutReg c = r.get<GSTexClutReg>();
                backend->LoadClut(t, c);
                break;
            }
            case GSRecord::OpBeginTransfer:
                backend->BeginTransfer(r.get<GSTransferCommand>());
                break;
            case GSRecord::OpUpload:
            {
                const uint32_t n = r.get<uint32_t>();
                buf.resize(n);
                r.read(buf.data(), n);
                backend->UploadImage(buf.data(), n);
                uploads += n;
                break;
            }
            case GSRecord::OpFlush:
                backend->Flush();
                break;
            case GSRecord::OpTextureFlush:
                backend->TextureFlush();
                break;
            case GSRecord::OpSync:
                backend->Sync(static_cast<GSSyncReason>(r.get<uint8_t>()));
                break;
            case GSRecord::OpReset:
                backend->Reset();
                break;
            case GSRecord::OpClear:
            {
                const GSContext c = r.get<GSContext>();
                backend->ClearFramebuffer(c, r.get<uint32_t>());
                break;
            }
            case GSRecord::OpLocalToHost:
            {
                const uint32_t maxBytes = r.get<uint32_t>();
                (void)r.get<uint32_t>();
                l2h.resize(maxBytes);
                backend->ConsumeLocalToHostBytes(l2h.data(), maxBytes);
                break;
            }
            case GSRecord::OpWriteVram:
            {
                uint32_t v[6];
                r.read(v, sizeof(v));
                backend->WriteVram(v[0], v[1], v[2], v[3], v[4], v[5]);
                break;
            }
            case GSRecord::OpVsync:
                vblank = r.get<uint64_t>();
                break;
            case GSRecord::OpVramHash:
            {
                const uint64_t at = r.get<uint64_t>(), want = r.get<uint64_t>();
                backend->Flush();
                backend->Sync(GSSyncReason::DebugReadback);
                backend->SnapshotVram(buf);
                const uint64_t got = GSRecord::vramHash(buf.data(), buf.size());
                if (const char *d = std::getenv("GS_REPLAY_DUMP_AT"); d && std::strtoull(d, nullptr, 10) == at)
                    if (FILE *df = std::fopen((trace + ".replay" + std::to_string(at) + ".vram").c_str(), "wb"))
                    {
                        std::fwrite(buf.data(), 1, buf.size(), df);
                        std::fclose(df);
                    }
                ++checks;
                if (got != want && firstBad == 0)
                {
                    firstBad = at;
                    std::fprintf(stderr, "[replay] local memory differs first after call %llu (replay call %llu, frame %zu, vblank %llu); last calls:",
                                 (unsigned long long)at, (unsigned long long)calls, stats.size(), (unsigned long long)vblank);
                    for (size_t k = 0; k < lastOps.size(); ++k)
                        std::fprintf(stderr, " %u", lastOps[(calls + 1 + k) % lastOps.size()]);
                    std::fprintf(stderr, "\n");
                }
                else if (got == want)
                    ++checksOk;
                break;
            }
            case GSRecord::OpClutCheck:
            {
                const uint64_t at = r.get<uint64_t>(), want = r.get<uint64_t>();
                std::vector<uint8_t> clut;
                if (backend->SaveClutState(clut) && GSRecord::fnv1a(clut.data(), clut.size()) != want && firstClutBad == 0)
                {
                    firstClutBad = at;
                    std::fprintf(stderr, "[replay] CLUT state differs first after call %llu\n", (unsigned long long)at);
                }
                break;
            }
            case GSRecord::OpClutState:
            {
                const uint32_t n = r.get<uint32_t>();
                buf.resize(n);
                r.read(buf.data(), n);
                backend->RestoreClutState(buf.data(), n);
                break;
            }
            case GSRecord::OpPresent:
            {
                const GSPresentationRequest req = r.get<GSPresentationRequest>();
                const uint32_t w = r.get<uint32_t>(), hgt = r.get<uint32_t>();
                const uint64_t hash = r.get<uint64_t>();
                PresentationFrame frame = backend->Present(req);
                FrameStat s;
                s.vblank = vblank;
                s.prims = prims;
                s.uploadBytes = uploads;
                const uint64_t gpu = hw ? hw->GpuNanoseconds() : (fast ? fast->GpuNanoseconds() : 0);
                s.gpuMs = (gpu - gpuLast) / 1e6;
                gpuLast = gpu;
                const auto now = clk::now();
                s.wallMs = std::chrono::duration<double, std::milli>(now - wallLast).count();
                wallLast = now;
                if (frame)
                    s.hash = GSRecord::fnv1a(frame.pixels.data(), frame.pixels.size());
                if (gsHwScale() > 1u)
                {
                    thread_local std::vector<uint8_t> hpx;
                    if (gsHwHiResFrame(hpx, s.hiW, s.hiH) && s.hiW != 0u)
                    {
                        s.hiHash = GSRecord::fnv1a(hpx.data(), hpx.size());
                        if (pass == repeat - 1 && !frameDir.empty() && (stats.size() % every) == 0)
                        {
                            for (size_t i = 3; i < hpx.size(); i += 4)
                                hpx[i] = 255u;
                            char name[64];
                            std::snprintf(name, sizeof(name), "/hframe_%06llu.png", (unsigned long long)vblank);
                            writePng(frameDir + name, hpx.data(), s.hiW, s.hiH);
                        }
                    }
                }
                if (hash != 0 || w != 0)
                {
                    s.hashOk = (frame && frame.width == w && frame.height == hgt && s.hash == hash) ? 1 : 0;
                    // async: an earlier presentation's picture (the newest GPU copy that had completed), up to 3 behind
                    for (int k = 0; async && !s.hashOk && frame && k < 3; ++k)
                        if (prevHash[k] == s.hash && prevW[k] == frame.width && prevH[k] == frame.height)
                        {
                            s.hashOk = 1;
                            if (pass == repeat - 1)
                                ++asyncLag[k];
                        }
                }
                for (int k = 2; k > 0; --k)
                    prevHash[k] = prevHash[k - 1], prevW[k] = prevW[k - 1], prevH[k] = prevH[k - 1];
                prevHash[0] = hash;
                prevW[0] = w;
                prevH[0] = hgt;
                if (pass == repeat - 1 && !frameDir.empty() && frame && (stats.size() % every) == 0)
                {
                    char name[64];
                    std::snprintf(name, sizeof(name), "/frame_%06llu.png", (unsigned long long)vblank);
                    writePng(frameDir + name, frame.pixels.data(), frame.width, frame.height);
                }
                stats.push_back(s);
                prims = 0;
                uploads = 0;
                break;
            }
            default:
                std::fprintf(stderr, "[replay] unknown record %u: trace damaged\n", op);
                r.ok = false;
                break;
            }
        }
        backend->Flush();
        backend->Sync(GSSyncReason::DebugReadback);
        passWall = std::chrono::duration<double>(clk::now() - passStart).count();
        if (checks)
            std::fprintf(stderr, "[replay] local memory checks: %llu/%llu identical\n", (unsigned long long)checksOk,
                         (unsigned long long)checks);
        backend.reset();
        std::free(vram);
        gzclose(r.f);
        if (!r.ok && !end)
            std::fprintf(stderr, "[replay] trace ended early (truncated?)\n");
        if (!quiet && repeat > 1)
            std::fprintf(stderr, "[replay] pass %d: %.2f s\n", pass + 1, passWall);
    }

    if (!hashPath.empty())
        if (FILE *f = std::fopen(hashPath.c_str(), "w"))
        {
            for (const FrameStat &s : stats)
                std::fprintf(f, "%llu %016llx %016llx %ux%u\n", (unsigned long long)s.vblank, (unsigned long long)s.hash,
                             (unsigned long long)s.hiHash, s.hiW, s.hiH);
            std::fclose(f);
        }
    if (!csvPath.empty())
    {
        if (FILE *f = std::fopen(csvPath.c_str(), "w"))
        {
            std::fprintf(f, "index,vblank,primitives,upload_bytes,gpu_ms,wall_ms,hash_ok\n");
            for (size_t i = 0; i < stats.size(); ++i)
                std::fprintf(f, "%zu,%llu,%llu,%llu,%.3f,%.3f,%d\n", i, (unsigned long long)stats[i].vblank,
                             (unsigned long long)stats[i].prims, (unsigned long long)stats[i].uploadBytes, stats[i].gpuMs,
                             stats[i].wallMs, stats[i].hashOk);
            std::fclose(f);
        }
    }
    std::vector<double> gpu, wall, gpuDrawn;
    size_t okCount = 0, checked = 0;
    for (const FrameStat &s : stats)
    {
        gpu.push_back(s.gpuMs);
        wall.push_back(s.wallMs);
        if (s.prims > 0)
            gpuDrawn.push_back(s.gpuMs);
        if (s.hashOk >= 0)
        {
            ++checked;
            okCount += s.hashOk;
        }
    }
    double gpuSum = 0;
    for (double g : gpu)
        gpuSum += g;
    std::printf("frames %zu  primitives %llu  wall %.2f s  hash %zu/%zu identical\n", stats.size(), (unsigned long long)totalPrims,
                passWall, okCount, checked);
    if (async)
        std::printf("async: identical frames that show the picture of 1/2/3 presentations before: %zu/%zu/%zu\n", asyncLag[0],
                    asyncLag[1], asyncLag[2]);
    std::printf("gpu ms per presented frame: median %.2f  p95 %.2f  max %.2f  total %.1f\n", median(gpu), pct(gpu, 0.95),
                pct(gpu, 1.0), gpuSum);
    std::printf("gpu ms per frame with drawing (%zu): median %.2f  p95 %.2f\n", gpuDrawn.size(), median(gpuDrawn), pct(gpuDrawn, 0.95));
    std::printf("wall ms per presented frame: median %.2f  p95 %.2f\n", median(wall), pct(wall, 0.95));
    std::fflush(stdout);
    std::_Exit(0);
}
