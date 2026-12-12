// Diagnostics for the native file service (docs/FILE_SERVICE_PLAN.md §4 step 1): PES6_FILE_PROBE=1 logs every bulk file
// operation the game makes through the CRI ADXF interface, with the vblank at which it starts and the vblank at which
// the game first sees it complete. Off by default; installed from installProbes (pes6_probes.cpp), so each wrapper sits
// on top of whatever is already on that address and calls it unchanged. Reads guest state only, never writes it, and
// adds no guest cycles: the run's state hashes are the same with and without it.
//
// Wrapped (SLES-54203, CRI ADXF public entries, docs/BOUNDARY_CENSUS.md §10.2):
//   ADXF_OpenAfs 0x15CF60 (partition, entry) -> handle      ADXF_Open 0x15CBF8 (path, dir) -> handle
//   ADXF_ReadNw  0x15D668 (handle, sectors, dst) -> accepted  ADXF_GetStat 0x15DE78 (handle) -> status
//   ADXF_Close   0x15D0B8 (handle)
// Handle record (0x44 bytes, pool 0x378198): +1 status (1 ready, 2 reading, 3 complete, 4 error), +0x0C size in
// sectors, +0x20 transferred sectors, +0x24 destination.
// Output: [fileprobe] lines (open/read/done/close; PES6_FILE_PROBE=2 also every status change) and a summary at exit:
// reads, sectors, and how many vblanks a read took from ReadNw to the first GetStat that returned 3.
// The checksum on "done" is FNV-1a over the transferred bytes in EE RAM: two runs (or the native service against the
// original) load the same data if the done lines match.
#include "pes6_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace pes6
{
    namespace
    {
        int g_level = 0;
        PS2Runtime *g_rt = nullptr;
        uint8_t *g_ram = nullptr;

        enum Slot { kOpenAfs, kOpen, kRead, kStat, kClose, kSlots };
        PS2Runtime::RecompiledFunction g_orig[kSlots] = {};

        uint64_t vb() { return g_rt ? g_rt->eeScheduler().currentVSyncTick() : 0u; }
        uint32_t u32(uint32_t addr)
        {
            uint32_t v = 0;
            addr &= 0x1FFFFFFu;
            if (g_ram && addr + 4u <= 0x2000000u)
                std::memcpy(&v, g_ram + addr, 4);
            return v;
        }
        std::string str(uint32_t addr, size_t max = 48)
        {
            std::string s;
            addr &= 0x1FFFFFFu;
            for (size_t i = 0; g_ram && i < max && addr + i < 0x2000000u; ++i)
            {
                const char ch = (char)g_ram[addr + i];
                if (ch == '\0')
                    break;
                s.push_back(ch >= 32 && ch < 127 ? ch : '?');
            }
            return s;
        }
        uint64_t fnv(uint32_t addr, uint32_t n)
        {
            uint64_t h = 1469598103934665603ull;
            addr &= 0x1FFFFFFu;
            if (!g_ram || addr >= 0x2000000u)
                return 0u;
            n = std::min<uint32_t>(n, 0x2000000u - addr);
            for (uint32_t i = 0; i < n; ++i)
                h = (h ^ g_ram[addr + i]) * 1099511628211ull;
            return h;
        }

        struct Handle
        {
            std::string what;           // "afs p/e" or the file name
            uint64_t readVb = 0;        // vblank of the pending ReadNw (0: none)
            uint32_t readSectors = 0, dst = 0, ra = 0, polls = 0;
            int lastStat = -1;
        };
        std::map<uint32_t, Handle> g_handles;
        uint64_t g_reads = 0, g_sectors = 0, g_done = 0;
        std::map<uint64_t, uint64_t> g_latency; // vblanks from ReadNw to the first completed GetStat -> count

        bool returned(R5900Context *c, uint32_t ra, uint32_t sp) { return c->pc == ra && GPR_U32(c, 29) == sp; }

        // the open functions can block (they pump the CRI server until the open request clears) and come back on
        // another dispatch: the request is logged on entry, the handle (when the call returns in one piece) after
        std::string g_lastOpen; // the most recent open request, given to the next unknown handle that reads
        void wOpenAfs(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t p = GPR_U32(c, 4), e = GPR_U32(c, 5), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            char buf[32];
            std::snprintf(buf, sizeof(buf), "afs %u/%u", p, e);
            g_lastOpen = buf;
            std::fprintf(stderr, "[fileprobe] vb%llu open %s ra 0x%x\n", (unsigned long long)vb(), buf, ra);
            g_orig[kOpenAfs](r, c, rt);
            if (returned(c, ra, sp) && GPR_U32(c, 2) != 0u)
                g_handles[GPR_U32(c, 2)] = Handle{buf};
        }
        void wOpen(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t path = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            const std::string name = path ? "\"" + str(path) + "\"" : std::string("(null)");
            g_lastOpen = name;
            std::fprintf(stderr, "[fileprobe] vb%llu open %s ra 0x%x\n", (unsigned long long)vb(), name.c_str(), ra);
            g_orig[kOpen](r, c, rt);
            if (returned(c, ra, sp) && GPR_U32(c, 2) != 0u)
                g_handles[GPR_U32(c, 2)] = Handle{name};
        }
        // logged on entry: ReadNw can be preempted (a time slice or an event inside it) and finish on another dispatch,
        // which would hide its return from this wrapper in one run and not in another
        void wRead(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), n = GPR_U32(c, 5), dst = GPR_U32(c, 6), ra = GPR_U32(c, 31),
                           sp = GPR_U32(c, 29);
            Handle &hd = g_handles[h];
            if (hd.what.empty())
                hd.what = g_lastOpen.empty() ? std::string("?") : g_lastOpen + "?"; // "?": by order, not by handle
            hd.readVb = vb();
            hd.readSectors = n;
            hd.dst = dst;
            hd.ra = ra;
            hd.polls = 0;
            ++g_reads;
            std::fprintf(stderr, "[fileprobe] vb%llu read %s 0x%x: %u sectors -> 0x%x, file %u sectors, at %u, ra 0x%x\n",
                         (unsigned long long)vb(), hd.what.c_str(), h, n, dst, u32(h + 0x0Cu), u32(h + 0x14u), ra);
            g_orig[kRead](r, c, rt);
            if (returned(c, ra, sp) && (int32_t)GPR_U32(c, 2) <= 0)
            {
                std::fprintf(stderr, "[fileprobe] vb%llu read %s 0x%x refused: %d\n", (unsigned long long)vb(), hd.what.c_str(), h,
                             (int32_t)GPR_U32(c, 2));
                g_handles[h].readVb = 0u;
                --g_reads;
            }
        }
        void wStat(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4), ra = GPR_U32(c, 31), sp = GPR_U32(c, 29);
            g_orig[kStat](r, c, rt);
            if (!returned(c, ra, sp) || h == 0u)
                return;
            const int st = (int)(int32_t)GPR_U32(c, 2);
            Handle &hd = g_handles[h];
            ++hd.polls;
            if (g_level >= 2 && st != hd.lastStat)
                std::fprintf(stderr, "[fileprobe] vb%llu stat %s 0x%x: %d -> %d\n", (unsigned long long)vb(), hd.what.c_str(), h,
                             hd.lastStat, st);
            hd.lastStat = st;
            if (hd.readVb != 0u && (st == 3 || st == 4))
            {
                const uint64_t took = vb() - hd.readVb;
                const uint32_t trans = u32(h + 0x20u);
                g_sectors += trans;
                ++g_latency[took];
                ++g_done;
                std::fprintf(stderr, "[fileprobe] vb%llu done %s 0x%x: status %d, %u/%u sectors at 0x%x, %llu vb, %u polls, fnv %016llx\n",
                             (unsigned long long)vb(), hd.what.c_str(), h, st, trans, hd.readSectors, hd.dst,
                             (unsigned long long)took, hd.polls, (unsigned long long)fnv(hd.dst, trans * 2048u));
                hd.readVb = 0u;
            }
        }
        void wClose(uint8_t *r, R5900Context *c, PS2Runtime *rt)
        {
            const uint32_t h = GPR_U32(c, 4);
            auto it = g_handles.find(h);
            if (it != g_handles.end())
            {
                g_lastOpen.clear();
                if (it->second.readVb != 0u)
                    std::fprintf(stderr, "[fileprobe] vb%llu close %s 0x%x with a read pending since vb%llu\n",
                                 (unsigned long long)vb(), it->second.what.c_str(), h, (unsigned long long)it->second.readVb);
                g_handles.erase(it);
            }
            g_orig[kClose](r, c, rt);
        }

        void report()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            std::fprintf(stderr, "[fileprobe] === %llu reads, %llu sectors (%.1f MiB), %llu seen complete ===\n",
                         (unsigned long long)g_reads, (unsigned long long)g_sectors, double(g_sectors) * 2048.0 / 1048576.0,
                         (unsigned long long)g_done);
            for (const auto &[took, n] : g_latency)
                std::fprintf(stderr, "[fileprobe] %llu vb from read to completion: %llu reads\n", (unsigned long long)took,
                             (unsigned long long)n);
        }

        struct Hook { uint32_t addr; Slot slot; PS2Runtime::RecompiledFunction fn; };
        const Hook k_hooks[] = {
            {0x0015CF60u, kOpenAfs, wOpenAfs}, {0x0015CBF8u, kOpen, wOpen}, {0x0015D668u, kRead, wRead},
            {0x0015DE78u, kStat, wStat},       {0x0015D0B8u, kClose, wClose},
        };
    }

    void installFileProbe(PS2Runtime &runtime)
    {
        const char *env = std::getenv("PES6_FILE_PROBE");
        if (env == nullptr || *env == '\0' || *env == '0')
            return;
        g_level = std::atoi(env) >= 2 ? 2 : 1;
        g_rt = &runtime;
        g_ram = runtime.memory().getRDRAM();
        for (const Hook &h : k_hooks)
        {
            if (!runtime.hasFunction(h.addr))
            {
                std::fprintf(stderr, "[fileprobe] 0x%x has no function, not wrapped\n", h.addr);
                continue;
            }
            g_orig[h.slot] = runtime.lookupFunction(h.addr);
            runtime.replaceFunction(h.addr, h.fn);
        }
        std::atexit(report);
        std::fprintf(stderr, "[fileprobe] on: ADXF open/read/stat/close wrapped (docs/FILE_SERVICE_PLAN.md)\n");
    }

    void dumpFileProbe() { report(); } // from dumpProbes at the end of main (which leaves with _Exit)
}
