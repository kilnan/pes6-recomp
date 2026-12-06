// Unit-level differential tests of the rewrites (docs/REWRITE.md §29): real inputs captured once from a run, replayed
// offline (no emulator loop) through the differential check of rewrite.cpp, original vs rewrite on the same state.
//
// Capture (in a normal headless run):
//   PES6_UNIT_CAPTURE=<hex addr>[,...]  functions to capture (resident or overlay: wrapped when their image is active)
//   PES6_UNIT_DIR=<dir>                 where the samples go (default unit_samples)
//   PES6_UNIT_EVERY=<n>                 one call in n (default 16), PES6_UNIT_MAX=<n> samples per function (default 400)
//   PES6_UNIT_FROM_VB=<vb>              not before this vblank (default 0)
// A sample = the context at entry, the scratchpad, the active overlays (name, load address) and the RAM as the 4 KB pages
// that differ from <dir>/base.ram.gz (the whole RAM at the first sample). Samples contain game data: never commit them.
//
// Replay: pes6_headless --unit <SLES_542.03> <dir> [<rewrite list, as PES6_REWRITE_VERIFY; default all>]
//   loads each sample of a function that has a registered rewrite, activates its overlays, runs the differential check
//   (whole RAM, original leg then rewrite leg, compared class by class) and prints the [rewrite] report; exit status 1 if
//   any comparison differs, 2 if nothing was compared. tools/ai_unit_test.sh wraps it.
#include "rewrite.h"

#include "pes6_images.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <utility>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace pes6::rewrite
{
    namespace
    {
        constexpr uint32_t kMagic = 0x54494E55u; // "UNIT"
        constexpr uint32_t kPage = 4096u, kPages = PS2_RAM_SIZE / kPage;

        struct CaptureFn
        {
            uint32_t addr = 0;
            PS2Runtime::RecompiledFunction orig = nullptr;
            uint64_t calls = 0, saved = 0;
        };
        constexpr int kCapSlots = 16;
        CaptureFn g_cap[kCapSlots];
        int g_capCount = 0;
        std::string g_dir = "unit_samples";
        uint64_t g_every = 16, g_max = 400, g_fromVb = 0;
        std::vector<uint8_t> g_base; // the base RAM (first sample)

        bool writeAll(gzFile f, const void *p, size_t n) { return gzwrite(f, p, unsigned(n)) == int(n); }
        bool readAll(gzFile f, void *p, size_t n) { return gzread(f, p, unsigned(n)) == int(n); }

        void saveSample(CaptureFn &c, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (g_base.empty())
            {
                g_base.assign(rdram, rdram + PS2_RAM_SIZE);
                gzFile b = gzopen((g_dir + "/base.ram.gz").c_str(), "wb1");
                if (!b)
                    return;
                writeAll(b, g_base.data(), g_base.size());
                gzclose(b);
            }
            char name[512];
            std::snprintf(name, sizeof name, "%s/%06x_%05llu.smp.gz", g_dir.c_str(), c.addr, (unsigned long long)c.saved);
            gzFile f = gzopen(name, "wb1");
            if (!f)
                return;
            const uint32_t hdr[3] = {kMagic, c.addr, uint32_t(rt->eeScheduler().currentVSyncTick())};
            writeAll(f, hdr, sizeof hdr);
            writeAll(f, ctx, sizeof(R5900Context));
            // the active overlays: the image owning each slot base of the game's slot table
            std::vector<uint32_t> loads;
            for (uint32_t s = 0; s < 14u; ++s)
            {
                const uint32_t base = game::guestRead<uint32_t>(rdram, kSlotTable + 4u * s);
                if (const Image *im = activeAt(base + 0x80u))
                    if (im->mwId && std::find(loads.begin(), loads.end(), im->load) == loads.end())
                        loads.push_back(im->load);
            }
            for (uint32_t probe : {0x00989920u, 0x00912530u}) // game.ovl and training_free (the AI's two halves)
                if (const Image *im = activeAt(probe))
                    if (im->mwId && std::find(loads.begin(), loads.end(), im->load) == loads.end())
                        loads.push_back(im->load);
            const uint32_t n = uint32_t(loads.size());
            writeAll(f, &n, 4);
            writeAll(f, loads.data(), 4u * n);
            writeAll(f, rt->memory().getScratchpad(), PS2_SCRATCHPAD_SIZE);
            std::vector<uint32_t> diff;
            for (uint32_t p = 0; p < kPages; ++p)
                if (std::memcmp(rdram + p * kPage, g_base.data() + p * kPage, kPage) != 0)
                    diff.push_back(p);
            const uint32_t nd = uint32_t(diff.size());
            writeAll(f, &nd, 4);
            for (uint32_t p : diff)
            {
                writeAll(f, &p, 4);
                writeAll(f, rdram + p * kPage, kPage);
            }
            gzclose(f);
            ++c.saved;
        }

        void capHandle(int i, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            CaptureFn &c = g_cap[i];
            if (c.saved < g_max && (c.calls++ % g_every) == 0u && rt->eeScheduler().currentVSyncTick() >= g_fromVb)
                saveSample(c, rdram, ctx, rt);
            c.orig(rdram, ctx, rt);
        }
        template <int I>
        void capSlot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            capHandle(I, rdram, ctx, rt);
        }
        template <int... I>
        constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> capSlots(std::integer_sequence<int, I...>)
        {
            return {&capSlot<I>...};
        }
        constexpr auto kCapFns = capSlots(std::make_integer_sequence<int, kCapSlots>{});

        void wrap(PS2Runtime &runtime, int i)
        {
            CaptureFn &c = g_cap[i];
            if (!runtime.hasFunction(c.addr))
                return;
            const PS2Runtime::RecompiledFunction cur = runtime.lookupFunction(c.addr);
            if (cur == kCapFns[i])
                return;
            c.orig = cur;
            runtime.replaceFunction(c.addr, kCapFns[i]);
        }
    }

    namespace
    {
        std::vector<const Coverage *> &coverages()
        {
            static std::vector<const Coverage *> v;
            return v;
        }
    }
    Coverage::Coverage(const char *n, const char *const *p, uint64_t *h, int c) : name(n), paths(p), hits(h), count(c)
    {
        coverages().push_back(this);
    }

    void unitCaptureInstall(PS2Runtime &runtime)
    {
        const char *env = std::getenv("PES6_UNIT_CAPTURE");
        if (!env || !*env)
            return;
        if (const char *d = std::getenv("PES6_UNIT_DIR"))
            g_dir = d;
        if (const char *e = std::getenv("PES6_UNIT_EVERY"))
            g_every = std::max<uint64_t>(1u, std::strtoull(e, nullptr, 10));
        if (const char *e = std::getenv("PES6_UNIT_MAX"))
            g_max = std::strtoull(e, nullptr, 10);
        if (const char *e = std::getenv("PES6_UNIT_FROM_VB"))
            g_fromVb = std::strtoull(e, nullptr, 10);
        mkdir(g_dir.c_str(), 0755);
        std::string s = env;
        size_t pos = 0;
        while (pos < s.size() && g_capCount < kCapSlots)
        {
            const size_t comma = s.find(',', pos);
            const std::string tok = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            pos = comma == std::string::npos ? s.size() : comma + 1;
            if (tok.empty())
                continue;
            g_cap[g_capCount].addr = uint32_t(std::strtoul(tok.c_str(), nullptr, 16));
            wrap(runtime, g_capCount); // (a resident function; an overlay's is wrapped at activation)
            std::fprintf(stderr, "[unit] capturing 0x%X into %s (one call in %llu, at most %llu)\n", g_cap[g_capCount].addr,
                         g_dir.c_str(), (unsigned long long)g_every, (unsigned long long)g_max);
            ++g_capCount;
        }
    }

    void unitCaptureOnImage(PS2Runtime &runtime, const char *image)
    {
        // (the image being activated is not in activeAt's list yet: its own text range decides)
        const Image *im = findByName(image);
        for (int i = 0; i < g_capCount; ++i)
            if (im && g_cap[i].addr >= im->textLo && g_cap[i].addr < im->textHi)
                wrap(runtime, i);
    }

    // ------------------------------------------------------------------------------------------------ replay
    int unitReplay(const char *elf, const char *dir, const char *list)
    {
        setenv("PS2X_HEADLESS", "1", 1);
        setenv("PES6_REWRITE_VERIFY", list && *list ? list : "all", 1);
        setenv("PES6_REWRITE_VERIFY_FULL", "1", 1);
        setenv("PES6_REWRITE_EVERY", "100000000", 1);
        unsetenv("PES6_REWRITE");
        unsetenv("PES6_UNIT_CAPTURE");
        static PS2Runtime runtime;
        if (!runtime.initialize("pes6-unit") || !runtime.loadELF(elf) || !pes6::install(runtime))
            return 2;
        installRewrites(runtime);
        // the scheduler's fast path, always open: no checkpoint ever stops (the calls run to the end)
        static uint64_t cycle = 0, sliceEnd = ~0ull;
        static std::atomic<uint64_t> deadline{0};
        static std::atomic<bool> pending{false}, stop{false};
        static uint32_t gifStat = 0;
        Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
        k.eeCycle = &cycle;
        k.sliceEnd = &sliceEnd;
        k.nextDeadline = &deadline;
        k.pending = &pending;
        k.stop = &stop;
        k.fastLimit = ~0ull;
        k.leaf = true;
        k.realtime = false;
        g_ps2xGifStatFastSlot = &gifStat;

        uint8_t *rdram = runtime.memory().getRDRAM();
        std::vector<uint8_t> base(PS2_RAM_SIZE);
        {
            gzFile b = gzopen((std::string(dir) + "/base.ram.gz").c_str(), "rb");
            if (!b || !readAll(b, base.data(), base.size()))
            {
                std::fprintf(stderr, "[unit] no base.ram.gz in %s\n", dir);
                return 2;
            }
            gzclose(b);
        }
        std::vector<std::string> files;
        if (DIR *d = opendir(dir))
        {
            while (dirent *e = readdir(d))
                if (std::strstr(e->d_name, ".smp.gz"))
                    files.push_back(e->d_name);
            closedir(d);
        }
        std::sort(files.begin(), files.end());
        uint64_t run = 0, skipped = 0;
        for (const std::string &fn : files)
        {
            gzFile f = gzopen((std::string(dir) + "/" + fn).c_str(), "rb");
            if (!f)
                continue;
            uint32_t hdr[3];
            alignas(16) static R5900Context ctx;
            uint32_t n = 0;
            bool ok = readAll(f, hdr, sizeof hdr) && hdr[0] == kMagic && readAll(f, &ctx, sizeof ctx) && readAll(f, &n, 4) && n < 64;
            std::vector<uint32_t> loads(n);
            ok = ok && readAll(f, loads.data(), 4u * n) && readAll(f, runtime.memory().getScratchpad(), PS2_SCRATCHPAD_SIZE);
            uint32_t nd = 0;
            ok = ok && readAll(f, &nd, 4);
            std::memcpy(rdram, base.data(), PS2_RAM_SIZE);
            for (uint32_t i = 0; ok && i < nd; ++i)
            {
                uint32_t p = 0;
                ok = readAll(f, &p, 4) && p < kPages && readAll(f, rdram + p * kPage, kPage);
            }
            gzclose(f);
            if (!ok)
            {
                std::fprintf(stderr, "[unit] %s: unreadable\n", fn.c_str());
                ++skipped;
                continue;
            }
            for (uint32_t load : loads)
                activateFromHeader(runtime, rdram, load);
            if (!runtime.hasFunction(hdr[1]))
            {
                ++skipped;
                continue;
            }
            ctx.pc = hdr[1];
            runtime.lookupFunction(hdr[1])(rdram, &ctx, &runtime);
            ++run;
        }
        for (const Coverage *cv : coverages())
        {
            int reached = 0;
            for (int i = 0; i < cv->count; ++i)
                reached += cv->hits[i] ? 1 : 0;
            if (!reached)
                continue;
            std::fprintf(stderr, "[unit] coverage %s: %d of %d paths reached; not reached:", cv->name, reached, cv->count);
            for (int i = 0; i < cv->count; ++i)
                if (!cv->hits[i])
                    std::fprintf(stderr, " %s", cv->paths[i]);
            std::fprintf(stderr, "\n");
        }
        uint64_t compared = 0;
        const uint64_t diffs = verifySummary(compared);
        std::fprintf(stderr, "[unit] %llu samples replayed (%llu skipped), %llu comparisons, %llu different: %s\n",
                     (unsigned long long)run, (unsigned long long)skipped, (unsigned long long)compared,
                     (unsigned long long)diffs, !compared ? "NOTHING COMPARED" : diffs ? "DIFFERENT" : "IDENTICAL");
        return !compared ? 2 : diffs ? 1 : 0;
    }
}
