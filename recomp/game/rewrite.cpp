// Phase 4 rewrites: registry, switches, the replacement wrapper and the differential check (docs/REWRITE.md).
#include "rewrite.h"

#include "ai_api.h"

#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <utility>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace pes6::rewrite
{
    namespace
    {
        // ---------------------------------------------------------------------------------------- switches
        // "aiclassic": the "Classic AI, deciphered" variant (docs/GAME_AI.md §6, §12): every readable rewrite of the game's AI
        bool isClassicAi(const char *group)
        {
            for (const char *g : {"aipos", "aiteam", "aidec", "aibhv"})
                if (std::strcmp(group, g) == 0)
                    return true;
            return false;
        }
        struct Selection
        {
            bool all = false;
            std::vector<std::string> names; // groups
            std::vector<uint32_t> addrs;
            bool any() const { return all || !names.empty() || !addrs.empty(); }
            bool has(const Rewrite &r) const
            {
                if (all)
                    return true;
                for (const std::string &n : names)
                    if (n == r.group || (n == "aiclassic" && isClassicAi(r.group)))
                        return true;
                for (uint32_t a : addrs)
                    if (a == r.addr)
                        return true;
                return false;
            }
        };
        Selection parse(const char *env)
        {
            Selection s;
            const char *e = std::getenv(env);
            if (!e || !*e || std::strcmp(e, "0") == 0)
                return s;
            std::string all(e);
            size_t pos = 0;
            while (pos <= all.size())
            {
                const size_t comma = all.find(',', pos);
                const std::string item = all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                if (item == "all" || item == "1")
                    s.all = true;
                else if (!item.empty())
                {
                    char *end = nullptr;
                    const unsigned long v = std::strtoul(item.c_str(), &end, 16);
                    if (end && *end == '\0' && v != 0)
                        s.addrs.push_back(uint32_t(v));
                    else
                        s.names.push_back(item);
                }
                if (comma == std::string::npos)
                    break;
                pos = comma + 1;
            }
            return s;
        }
        uint64_t envU64(const char *name, uint64_t def)
        {
            const char *e = std::getenv(name);
            return e && *e ? std::strtoull(e, nullptr, 10) : def;
        }

        // ---------------------------------------------------------------------------------------- registry
        struct Stats
        {
            uint64_t calls = 0, done = 0, declined = 0, gate = 0, resumed = 0;
            // differential check
            uint64_t vCompared = 0, vFull = 0, vSame = 0, vDiff = 0;
            uint64_t vResult = 0, vScratch = 0, vStack = 0, vTime = 0, vCalls = 0, vUndeclared = 0;
            uint64_t vSkipGate = 0, vDeclined = 0, vAtStop = 0, vOverBound = 0, vMaxCycles = 0;
            uint64_t vWindow = 0, vWindowStopped = 0; // windowed checks (PES6_REWRITE_VERIFY_WINDOW), of which stopped there
            uint64_t vAtCall = 0;                      // compared where both legs called a stop target (Rewrite::stopAt)
            uint64_t nsOrig = 0, nsRew = 0;
            std::vector<std::string> scratchSeen;
            std::vector<std::pair<uint32_t, uint64_t>> stopPcs; // where the comparisons "where both stopped" stopped
        };
        struct Entry
        {
            Rewrite r;
            PS2Runtime::RecompiledFunction orig = nullptr;
            bool verify = false;
            Stats st;
        };
        std::vector<Rewrite> &registry()
        {
            static std::vector<Rewrite> v;
            return v;
        }
        constexpr int kSlots = 1024; // (64 until 14/12: PES6_REWRITE=all needs more)
        std::array<Entry, kSlots> g_entries;
        int g_count = 0;

        // which leg of a differential check is running: nested rewritten functions follow it (the original's leg
        // runs the originals all the way down, the rewrite's leg the rewrites)
        enum class Leg
        {
            None,
            Original,
            Rewrite
        };
        Leg g_leg = Leg::None;
        // a windowed check is running (PES6_REWRITE_VERIFY_WINDOW): nested atomic rewrites run their original in the
        // rewrite's leg too (they cannot stop half-way where the original may)
        bool g_window = false, g_windowed = false;

        // the rewrite's writes during a check, undone after the comparison (the game keeps the original's state)
        struct Undo
        {
            uint32_t addr;
            uint8_t old[16];
            uint8_t size;
        };
        std::vector<Undo> *g_undo = nullptr;

        uint64_t g_every = 1000, g_nextReport = 0, g_fullEvery = 32, g_diffLines = 20, g_diffShown = 0;

        // PES6_REWRITE_VERIFY_POKE=<hex addr>:<1|2|4|f>:<value>[;...]: written into the RAM before every differential
        // check (so both legs start from it): a test of branches no run reaches, e.g. the camera's FOV modes
        // (docs/REWRITE.md §23). The run is not the game's any more; each comparison stays valid.
        struct VerifyPoke
        {
            uint32_t addr;
            char size;
            double value;
        };
        std::vector<VerifyPoke> g_verifyPokes;
        void parseVerifyPokes()
        {
            const char *e = std::getenv("PES6_REWRITE_VERIFY_POKE");
            if (!e)
                return;
            std::string all(e);
            size_t pos = 0;
            while (pos < all.size())
            {
                const size_t semi = all.find(';', pos);
                const std::string item = all.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
                unsigned addr = 0;
                char size = 0;
                double value = 0;
                if (std::sscanf(item.c_str(), "%x:%c:%lf", &addr, &size, &value) == 3)
                    g_verifyPokes.push_back({addr, size, value});
                if (semi == std::string::npos)
                    break;
                pos = semi + 1;
            }
        }
        void applyVerifyPokes(uint8_t *rdram)
        {
            for (const VerifyPoke &p : g_verifyPokes)
            {
                uint8_t *d = rdram + (p.addr & 0x01FFFFFFu);
                if (p.size == '1') { const uint8_t v = uint8_t(int64_t(p.value)); std::memcpy(d, &v, 1); }
                else if (p.size == '2') { const uint16_t v = uint16_t(int64_t(p.value)); std::memcpy(d, &v, 2); }
                else if (p.size == '4') { const uint32_t v = uint32_t(int64_t(p.value)); std::memcpy(d, &v, 4); }
                else if (p.size == 'f') { const float v = float(p.value); std::memcpy(d, &v, 4); }
            }
        }

        // ---------------------------------------------------------------------------------------- emulated time
        // The scheduler's fast path (EeScheduler::checkpointDue, PS2Runtime::eeCheckpointDue) for `cycles` more:
        // when it holds, every checkpoint the original makes on the way only adds its cycles.
        bool fastPathFor(uint32_t cycles, uint32_t checkpoints)
        {
            const Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
            if (!k.eeCycle || !k.sliceEnd || !k.nextDeadline || !k.pending || !k.stop)
                return false;
            const uint64_t next = *k.eeCycle + cycles;
            const uint32_t *gif = g_ps2xGifStatFastSlot;
            if (!(next < k.fastLimit && gif && (*gif & 0x1F000000u) == 0u && k.leaf))
                return false;
            if (k.realtime && k.realtimeProbe + checkpoints >= 1024u)
                return false;
            if (k.pending->load(std::memory_order_acquire) || k.stop->load(std::memory_order_acquire))
                return false;
            const uint64_t deadline = k.nextDeadline->load(std::memory_order_acquire);
            return (deadline == 0u || next < deadline) && next < *k.sliceEnd;
        }

        // ---------------------------------------------------------------------------------------- the context
        struct CtxDiff
        {
            std::string result, scratch;
            bool any() const { return !result.empty() || !scratch.empty(); }
        };
        void note(std::string &s, const char *name)
        {
            if (!s.empty())
                s += ' ';
            s += name;
        }
        const char *const kGprNames[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                           "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
        CtxDiff compareCtx(const R5900Context &a, const R5900Context &b, uint32_t returns)
        {
            CtxDiff d;
            static char buf[32];
            for (int i = 1; i < 32; ++i)
                if (std::memcmp(&a.r[i], &b.r[i], 16) != 0)
                {
                    const bool result = (i >= 16 && i <= 23) || i >= 28 || ((returns >> i) & 1u);
                    note(result ? d.result : d.scratch, kGprNames[i]);
                }
            for (int i = 0; i < 32; ++i)
                if (std::memcmp(&a.f[i], &b.f[i], 4) != 0)
                {
                    std::snprintf(buf, sizeof(buf), "f%d", i);
                    note(i >= 20 ? d.result : d.scratch, buf);
                }
            for (int i = 0; i < 32; ++i)
                if (std::memcmp(&a.vu0_vf[i], &b.vu0_vf[i], 16) != 0)
                {
                    std::snprintf(buf, sizeof(buf), "vf%d", i);
                    note(i == 0 ? d.result : d.scratch, buf);
                }
#define PES6_RW_FIELD(field, cls)                                       \
    if (std::memcmp(&a.field, &b.field, sizeof(a.field)) != 0)          \
        note(d.cls, #field);
            PES6_RW_FIELD(pc, result)
            PES6_RW_FIELD(fcr31, result)
            PES6_RW_FIELD(vu0_clip_flags, result)
            PES6_RW_FIELD(vu0_status, result)
            PES6_RW_FIELD(vu0_mac_flags, result)
            PES6_RW_FIELD(vi, result)
            PES6_RW_FIELD(hi, scratch)
            PES6_RW_FIELD(lo, scratch)
            PES6_RW_FIELD(hi1, scratch)
            PES6_RW_FIELD(lo1, scratch)
            PES6_RW_FIELD(sa, scratch)
            PES6_RW_FIELD(f_acc, scratch)
            PES6_RW_FIELD(vu0_acc, scratch)
            PES6_RW_FIELD(vu0_q, scratch)
            PES6_RW_FIELD(vu0_p, scratch)
            PES6_RW_FIELD(vu0_i, scratch)
            PES6_RW_FIELD(vu0_r, scratch)
#undef PES6_RW_FIELD
            // everything else (COP0, VU0 control registers, ...): never touched by these functions; any change is a result
            R5900Context x, y;
            std::memcpy((void *)&x, &a, sizeof(x));
            std::memcpy((void *)&y, &b, sizeof(y));
            auto clear = [&](auto R5900Context::*f) {
                std::memset((void *)&(x.*f), 0, sizeof(x.*f));
                std::memset((void *)&(y.*f), 0, sizeof(y.*f));
            };
            clear(&R5900Context::r), clear(&R5900Context::f), clear(&R5900Context::vu0_vf), clear(&R5900Context::pc);
            clear(&R5900Context::fcr31), clear(&R5900Context::vu0_clip_flags), clear(&R5900Context::vu0_status);
            clear(&R5900Context::vu0_mac_flags), clear(&R5900Context::vi), clear(&R5900Context::hi), clear(&R5900Context::lo);
            clear(&R5900Context::hi1), clear(&R5900Context::lo1), clear(&R5900Context::sa), clear(&R5900Context::f_acc);
            clear(&R5900Context::vu0_acc), clear(&R5900Context::vu0_q), clear(&R5900Context::vu0_p), clear(&R5900Context::vu0_i);
            clear(&R5900Context::vu0_r), clear(&R5900Context::in_delay_slot), clear(&R5900Context::branch_pc);
            clear(&R5900Context::insn_count);
            if (std::memcmp((const void *)&x, (const void *)&y, sizeof(x)) != 0)
                note(d.result, "other");
            return d;
        }

        // ---------------------------------------------------------------------------------------- reports
        void report(uint64_t vb, bool final)
        {
            for (int i = 0; i < g_count; ++i)
            {
                const Entry &e = g_entries[i];
                const Stats &s = e.st;
                if (!s.calls && !final)
                    continue;
                std::fprintf(stderr, "[rewrite] %svb%llu 0x%X %s: calls %llu", final ? "end " : "", (unsigned long long)vb, e.r.addr,
                             e.r.name, (unsigned long long)s.calls);
                if (!e.verify)
                    std::fprintf(stderr, ", rewritten %llu, declined %llu, gate %llu, resumed %llu\n", (unsigned long long)s.done,
                                 (unsigned long long)s.declined, (unsigned long long)s.gate, (unsigned long long)s.resumed);
                else
                {
                    std::fprintf(stderr,
                                 " | verify: compared %llu (whole RAM %llu, where both stopped %llu), identical %llu, different %llu (result "
                                 "%llu, scratch registers %llu, stack %llu, time %llu, calls %llu, undeclared %llu); windowed %llu (stopped "
                                 "at the window's end %llu); stopped at a call %llu; skipped: gate %llu, declined %llu; ns/call original %.0f rewrite %.0f",
                                 (unsigned long long)s.vCompared, (unsigned long long)s.vFull, (unsigned long long)s.vAtStop, (unsigned long long)s.vSame,
                                 (unsigned long long)s.vDiff, (unsigned long long)s.vResult, (unsigned long long)s.vScratch, (unsigned long long)s.vStack,
                                 (unsigned long long)s.vTime, (unsigned long long)s.vCalls, (unsigned long long)s.vUndeclared,
                                 (unsigned long long)s.vWindow, (unsigned long long)s.vWindowStopped, (unsigned long long)s.vAtCall,
                                 (unsigned long long)s.vSkipGate, (unsigned long long)s.vDeclined,
                                 s.vCompared ? double(s.nsOrig) / double(s.vCompared) : 0.0,
                                 s.vCompared ? double(s.nsRew) / double(s.vCompared) : 0.0);
                    if (final)
                        std::fprintf(stderr, "; most cycles of one call %llu (bound %u)", (unsigned long long)s.vMaxCycles, e.r.maxCycles);
                    if (final && !s.stopPcs.empty())
                    {
                        std::fprintf(stderr, "; stopped at");
                        for (const auto &q : s.stopPcs)
                            std::fprintf(stderr, " 0x%X x%llu", q.first, (unsigned long long)q.second);
                    }
                    if (final && !s.scratchSeen.empty())
                    {
                        std::fprintf(stderr, "; scratch registers that differed at least once:");
                        for (const std::string &n : s.scratchSeen)
                            std::fprintf(stderr, " %s", n.c_str());
                    }
                    std::fprintf(stderr, "\n");
                }
            }
        }
        void maybeReport(PS2Runtime *rt)
        {
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            if (vb < g_nextReport)
                return;
            if (g_nextReport)
                report(vb, false);
            g_nextReport = (vb / g_every + 1u) * g_every;
        }
        PS2Runtime *g_rt = nullptr;
        void finalReport()
        {
            if (!g_rt)
                return;
            report(g_rt->eeScheduler().currentVSyncTick(), true);
            // PES6_REWRITE_EXITDUMP=<file>: the EE RAM as it is at the end of the run (with PS2X_EXIT_AT_VB, the vblank
            // where [statehash] is taken), to find the bytes behind a different hash
            if (const char *f = std::getenv("PES6_REWRITE_EXITDUMP"))
                if (FILE *o = std::fopen(f, "wb"))
                {
                    std::fwrite(g_rt->memory().getRDRAM(), 1, PS2_RAM_SIZE, o);
                    std::fclose(o);
                }
            // PES6_REWRITE_EXITDUMP_IOP=<file>: the IOP RAM (2 MB) at the same moment, for the [statehash] iop column
            if (const char *f = std::getenv("PES6_REWRITE_EXITDUMP_IOP"))
            {
                std::vector<uint8_t> iop(0x200000u);
                if (g_rt->readIopMemory(0u, iop.data(), iop.size()))
                    if (FILE *o = std::fopen(f, "wb"))
                    {
                        std::fwrite(iop.data(), 1, iop.size(), o);
                        std::fclose(o);
                    }
            }
        }

        // ---------------------------------------------------------------------------------------- running
        Result runRewrite(Entry &e, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            Guest g(rdram, ctx, rt);
            g.setOriginal(e.orig);
            const Result res = e.r.run(g);
            if (res == Result::Declined)
                e.orig(rdram, ctx, rt);
            return res;
        }

        void replace(Entry &e, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (e.r.atomic && !fastPathFor(e.r.cyclesFor ? e.r.cyclesFor(rdram, ctx) : e.r.maxCycles, e.r.maxCheckpoints))
            {
                ++e.st.gate;
                e.orig(rdram, ctx, rt);
                return;
            }
            switch (runRewrite(e, rdram, ctx, rt))
            {
            case Result::Done: ++e.st.done; break;
            case Result::Declined: ++e.st.declined; break;
            case Result::Resumed: ++e.st.resumed; break;
            }
        }

        // the RAM a check saves: the declared regions and the stack window, or all of it
        struct Snapshot
        {
            std::vector<uint8_t> bytes;
        };
        void saveRegions(const std::vector<Region> &rs, const uint8_t *rdram, Snapshot &s)
        {
            size_t n = 0;
            for (const Region &r : rs)
                n += r.size;
            s.bytes.resize(n);
            size_t o = 0;
            for (const Region &r : rs)
            {
                std::memcpy(s.bytes.data() + o, rdram + (r.addr & 0x01FFFFFFu), r.size);
                o += r.size;
            }
        }
        void loadRegions(const std::vector<Region> &rs, uint8_t *rdram, const Snapshot &s)
        {
            size_t o = 0;
            for (const Region &r : rs)
            {
                std::memcpy(rdram + (r.addr & 0x01FFFFFFu), s.bytes.data() + o, r.size);
                o += r.size;
            }
        }
        bool inRegions(const std::vector<Region> &rs, uint32_t a)
        {
            for (const Region &r : rs)
                if (a >= r.addr && a < r.addr + r.size)
                    return true;
            return false;
        }

        void diffLine(const Entry &e, uint64_t vb, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
        void diffLine(const Entry &e, uint64_t vb, const char *fmt, ...)
        {
            if (g_diffShown >= g_diffLines)
                return;
            ++g_diffShown;
            std::fprintf(stderr, "[rewrite:diff] vb%llu 0x%X call %llu: ", (unsigned long long)vb, e.r.addr, (unsigned long long)e.st.calls);
            va_list ap;
            va_start(ap, fmt);
            std::vfprintf(stderr, fmt, ap);
            va_end(ap);
            std::fprintf(stderr, "\n");
        }

        // The windowed check (PES6_REWRITE_VERIFY_WINDOW=1, docs/REWRITE.md §16): for a resumable rewrite whose call does
        // not fit the scheduler's fast path (a function longer than the ~16k cycles between two IOP turns), each leg runs
        // with the next deadline moved to the end of the fast window (minus a margin): the first checkpoint past it
        // takes the scheduler's full path, which only adds the cycles (still below fastLimit: no IOP, no timer) and then
        // stops on the deadline. Both legs stop at the same checkpoint and are compared there; the deadline and the
        // pending flag are put back, and the game continues from the original's stop (the original finishes the call
        // after the scheduler's round trip). A windowed run is not the reference run any more (the stop costs dispatch
        // cycles), but every comparison in it is valid.
        constexpr uint64_t kWindowMargin = 512u;
        uint64_t fastWindowEnd()
        {
            const Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
            if (!k.eeCycle || !k.sliceEnd || !k.nextDeadline || !k.pending || !k.stop || k.realtime || !k.leaf)
                return 0;
            const uint32_t *gif = g_ps2xGifStatFastSlot;
            if (!gif || (*gif & 0x1F000000u) != 0u || k.pending->load(std::memory_order_acquire) || k.stop->load(std::memory_order_acquire))
                return 0;
            uint64_t end = std::min<uint64_t>(k.fastLimit, *k.sliceEnd);
            const uint64_t deadline = k.nextDeadline->load(std::memory_order_acquire);
            if (deadline)
                end = std::min(end, deadline);
            if (end <= *k.eeCycle + 2u * kWindowMargin)
                return 0;
            return end - kWindowMargin;
        }

        // The stop at a call (Rewrite::stopAt, docs/REWRITE.md §21): during each leg the stop targets' table entries
        // point here. The dispatch has already charged the call (8 cycles, the history) and set pc = the callee and
        // ra = the return label, as a checkpoint at that dispatch leaves them; the odd pc (never a guest pc) makes the
        // dispatch return "stopped" and every caller return in turn, up to the check.
        uint64_t g_stopHits = 0;
        void stopHere(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ++g_stopHits;
            ctx->pc |= 1u;
        }
        struct StopSet
        {
            std::vector<uint32_t> at;
            std::vector<PS2Runtime::RecompiledFunction> saved;
            void arm(PS2Runtime *rt)
            {
                const Ps2xDispatchHistory h = g_ps2xDispatchHistory; // (lookupFunction records in the history)
                saved.resize(at.size());
                for (size_t i = 0; i < at.size(); ++i)
                {
                    saved[i] = rt->lookupFunction(at[i]);
                    rt->replaceFunction(at[i], &stopHere);
                }
                g_ps2xDispatchHistory = h;
            }
            void disarm(PS2Runtime *rt)
            {
                for (size_t i = 0; i < at.size(); ++i)
                    rt->replaceFunction(at[i], saved[i]);
            }
        };

        void verify(Entry &e, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            Stats &s = e.st;
            applyVerifyPokes(rdram); // (before the gate: its bound may read what is poked)
            uint64_t windowEnd = 0, savedDeadline = 0;
            if (!fastPathFor(e.r.cyclesFor ? e.r.cyclesFor(rdram, ctx) : e.r.maxCycles, e.r.maxCheckpoints))
            {
                if (!g_windowed || e.r.atomic || !(windowEnd = fastWindowEnd()))
                {
                    ++s.vSkipGate;
                    e.orig(rdram, ctx, rt);
                    return;
                }
            }
            const bool window = windowEnd != 0;
            auto *deadlineSlot = const_cast<std::atomic<uint64_t> *>(g_ps2xCheckpointFast.nextDeadline);
            auto *pendingSlot = const_cast<std::atomic<bool> *>(g_ps2xCheckpointFast.pending);
            bool stoppedAtWindow = false;
            auto openWindow = [&]() {
                if (!window)
                    return;
                savedDeadline = deadlineSlot->load(std::memory_order_acquire);
                deadlineSlot->store(windowEnd, std::memory_order_release);
                g_window = true;
            };
            auto closeWindow = [&]() {
                if (!window)
                    return;
                g_window = false;
                if (pendingSlot->load(std::memory_order_acquire))
                    stoppedAtWindow = true;
                pendingSlot->store(false, std::memory_order_release); // (set by the stop on our deadline)
                uint64_t expected = windowEnd;
                deadlineSlot->compare_exchange_strong(expected, savedDeadline); // (unless the leg scheduled an event)
            };
            StopSet stops;
            stops.at = e.r.stopAt;
            if (e.r.stopTargets)
                e.r.stopTargets(rdram, stops.at);
            std::sort(stops.at.begin(), stops.at.end());
            stops.at.erase(std::unique(stops.at.begin(), stops.at.end()), stops.at.end());
            stops.at.erase(std::remove_if(stops.at.begin(), stops.at.end(), [&](uint32_t a) { return !rt->hasFunction(a); }),
                           stops.at.end());
            using clock = std::chrono::steady_clock;
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            const uint32_t sp = GPR_U32(ctx, 29), ra = GPR_U32(ctx, 31);
            const bool full = e.r.wholeRam || (s.vCompared % g_fullEvery) == 0u;
            std::vector<Region> regions = e.r.writes;
            const uint32_t stackLo = sp - e.r.stackBytes;
            regions.push_back({stackLo, e.r.stackBytes});
            for (int a = 0; a < 4; ++a)
                if (e.r.argOutBytes[a])
                    regions.push_back({GPR_U32(ctx, 4 + a), e.r.argOutBytes[a]});
            if (e.r.regionsFor)
                e.r.regionsFor(rdram, ctx, regions);

            // the state before: context, RAM (regions or all), scratchpad, clock, dispatch history
            static std::unique_ptr<uint8_t[]> ramPre, ramOrig;
            static R5900Context ctxPre, ctxOrig;
            static std::vector<uint8_t> sprPre(PS2_SCRATCHPAD_SIZE), sprOrig(PS2_SCRATCHPAD_SIZE);
            uint8_t *spr = rt->memory().getScratchpad();
            Snapshot regPre, regOrig;
            std::memcpy((void *)&ctxPre, ctx, sizeof(R5900Context));
            if (full)
            {
                if (!ramPre)
                {
                    ramPre.reset(new uint8_t[PS2_RAM_SIZE]);
                    ramOrig.reset(new uint8_t[PS2_RAM_SIZE]);
                }
                std::memcpy(ramPre.get(), rdram, PS2_RAM_SIZE);
            }
            else
                saveRegions(regions, rdram, regPre);
            std::memcpy(sprPre.data(), spr, PS2_SCRATCHPAD_SIZE);
            Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
            const uint64_t cyc0 = *k.eeCycle;
            const uint32_t probe0 = k.realtimeProbe;
            const Ps2xDispatchHistory hist0 = g_ps2xDispatchHistory;

            const uint32_t bound = e.r.cyclesFor ? e.r.cyclesFor(rdram, ctx) : e.r.maxCycles; // (from the state before)
            // the original's leg
            const auto t0 = clock::now();
            g_leg = Leg::Original;
            stops.arm(rt);
            const uint64_t hits0 = g_stopHits;
            openWindow();
            e.orig(rdram, ctx, rt);
            closeWindow();
            const bool origAtCall = g_stopHits != hits0;
            g_leg = Leg::None;
            const auto t1 = clock::now();
            // (a function can stop half-way: a checkpoint, or a branch the recompiler made into a jump to another
            // "function", which returns through the scheduler. Then both legs are compared where they stopped.)
            const bool origStopped = ctx->pc != ra || GPR_U32(ctx, 29) != sp;
            std::memcpy((void *)&ctxOrig, ctx, sizeof(R5900Context));
            if (full)
                std::memcpy(ramOrig.get(), rdram, PS2_RAM_SIZE);
            else
                saveRegions(regions, rdram, regOrig);
            std::memcpy(sprOrig.data(), spr, PS2_SCRATCHPAD_SIZE);
            const uint64_t cycOrig = *k.eeCycle;

            if (!window)
                s.vMaxCycles = std::max<uint64_t>(s.vMaxCycles, cycOrig - cyc0);
            if (!window && cycOrig - cyc0 > bound && s.vOverBound++ < 3) // (the gate was too small: the original may have run the IOP)
                std::fprintf(stderr, "[rewrite] 0x%X: the original took %llu cycles, over the bound %u: raise maxCycles\n", e.r.addr,
                             (unsigned long long)(cycOrig - cyc0), bound);
            const uint32_t probeOrig = k.realtimeProbe;
            const Ps2xDispatchHistory histOrig = g_ps2xDispatchHistory;

            // back to the state before, the rewrite's leg
            std::memcpy((void *)ctx, &ctxPre, sizeof(R5900Context));
            if (full)
                std::memcpy(rdram, ramPre.get(), PS2_RAM_SIZE);
            else
                loadRegions(regions, rdram, regPre);
            std::memcpy(spr, sprPre.data(), PS2_SCRATCHPAD_SIZE);
            *k.eeCycle = cyc0;
            k.realtimeProbe = probe0;
            g_ps2xDispatchHistory = hist0;
            std::vector<Undo> undo;
            g_undo = &undo;
            const auto t2r = clock::now();
            g_leg = Leg::Rewrite;
            Guest g(rdram, ctx, rt);
            g.setOriginal(e.orig);
            const bool origStoppedAtWindow = stoppedAtWindow;
            openWindow();
            const Result res = e.r.run(g);
            closeWindow();
            stops.disarm(rt);
            stoppedAtWindow = origStoppedAtWindow;
            g_leg = Leg::None;
            g_undo = nullptr;
            const auto t2 = clock::now();

            if (res == Result::Declined)
                ++s.vDeclined;
            else
            {
                ++s.vCompared;
                s.vWindow += window;
                s.vWindowStopped += window && stoppedAtWindow;
                s.vAtCall += origAtCall;
                s.vFull += full;
                s.vAtStop += origStopped;
                if (origStopped)
                {
                    auto it = std::find_if(s.stopPcs.begin(), s.stopPcs.end(), [&](const auto &q) { return q.first == ctxOrig.pc; });
                    if (it != s.stopPcs.end())
                        ++it->second;
                    else if (s.stopPcs.size() < 16u)
                        s.stopPcs.push_back({ctxOrig.pc, 1u});
                }
                s.nsOrig += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
                s.nsRew += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t2 - t2r).count());
                bool result = false, stack = false, time = false, calls = false, undeclared = false;
                if (origStopped != (res == Result::Resumed))
                {
                    result = true;
                    diffLine(e, vb, "control: the original %s at pc 0x%X, the rewrite %s at pc 0x%X", origStopped ? "stopped" : "returned",
                             ctxOrig.pc, res == Result::Resumed ? "stopped" : "returned", ctx->pc);
                }
                // registers
                const CtxDiff cd = compareCtx(ctxOrig, *ctx, e.r.returns);
                if (!cd.result.empty())
                {
                    result = true;
                    diffLine(e, vb, "registers differ: %s", cd.result.c_str());
                }
                const bool scratch = !cd.scratch.empty();
                if (scratch)
                {
                    std::string vals;
                    char vb2[96];
                    for (int i = 1; i < 32 && vals.size() < 400; ++i)
                        if (std::memcmp(&ctxOrig.r[i], &ctx->r[i], 16) != 0)
                        {
                            uint64_t o[2], w[2];
                            std::memcpy(o, &ctxOrig.r[i], 16), std::memcpy(w, &ctx->r[i], 16);
                            std::snprintf(vb2, sizeof(vb2), " %s=%llx:%016llx/%llx:%016llx", kGprNames[i], (unsigned long long)o[1],
                                          (unsigned long long)o[0], (unsigned long long)w[1], (unsigned long long)w[0]);
                            vals += vb2;
                        }
                    diffLine(e, vb, "scratch registers differ: %s (original/rewrite, hi:lo)%s; pc 0x%X%s%s", cd.scratch.c_str(), vals.c_str(), ctxOrig.pc,
                             window ? ", windowed" : "", origAtCall ? ", stopped at a call" : "");
                    size_t p = 0;
                    while (p < cd.scratch.size())
                    {
                        const size_t q = cd.scratch.find(' ', p);
                        const std::string n = cd.scratch.substr(p, q == std::string::npos ? std::string::npos : q - p);
                        bool seen = false;
                        for (const std::string &m : s.scratchSeen)
                            seen |= m == n;
                        if (!seen)
                            s.scratchSeen.push_back(n);
                        if (q == std::string::npos)
                            break;
                        p = q + 1;
                    }
                }
                // RAM
                auto memDiff = [&](uint32_t a, uint8_t o, uint8_t r) {
                    const bool inStack = a >= stackLo && a < sp;
                    (inStack ? stack : result) = true;
                    diffLine(e, vb, "%s byte 0x%08X: original %02X rewrite %02X (sp 0x%08X)", inStack ? "stack" : "RAM", a, o, r, sp);
                };
                if (full)
                {
                    for (uint32_t a = 0; a < PS2_RAM_SIZE; a += 64)
                        if (std::memcmp(ramOrig.get() + a, rdram + a, 64) != 0)
                            for (uint32_t b = a; b < a + 64; ++b)
                                if (ramOrig[b] != rdram[b])
                                {
                                    memDiff(b, ramOrig[b], rdram[b]);
                                    if (!inRegions(regions, b))
                                    {
                                        undeclared = true;
                                        diffLine(e, vb, "byte 0x%08X is outside the declared regions", b);
                                    }
                                }
                }
                else
                {
                    size_t o = 0;
                    for (const Region &r : regions)
                    {
                        const uint8_t *now = rdram + (r.addr & 0x01FFFFFFu);
                        if (std::memcmp(regOrig.bytes.data() + o, now, r.size) != 0)
                            for (uint32_t b = 0; b < r.size; ++b)
                                if (regOrig.bytes[o + b] != now[b])
                                    memDiff(r.addr + b, regOrig.bytes[o + b], now[b]);
                        o += r.size;
                    }
                    for (const Undo &u : undo)
                        if (!inRegions(regions, u.addr))
                        {
                            undeclared = true;
                            diffLine(e, vb, "the rewrite wrote 0x%08X, outside the declared regions", u.addr);
                        }
                }
                if (std::memcmp(sprOrig.data(), spr, PS2_SCRATCHPAD_SIZE) != 0)
                {
                    result = true;
                    diffLine(e, vb, "scratchpad differs");
                }
                // time and calls
                const uint64_t cycRew = *k.eeCycle;
                if (cycRew - cyc0 != cycOrig - cyc0 || k.realtimeProbe != probeOrig)
                {
                    time = true;
                    diffLine(e, vb, "cycles: original %llu rewrite %llu (checkpoints %u / %u)", (unsigned long long)(cycOrig - cyc0),
                             (unsigned long long)(cycRew - cyc0), probeOrig - probe0, k.realtimeProbe - probe0);
                }
                const Ps2xDispatchHistory &hr = g_ps2xDispatchHistory;
                if (hr.next != histOrig.next || std::memcmp(hr.pcs, histOrig.pcs, sizeof(hr.pcs)) != 0)
                {
                    calls = true;
                    std::string so, sr;
                    char b[16];
                    for (uint32_t i = hist0.next; i != histOrig.next; i = (i + 1u) & 63u)
                        std::snprintf(b, sizeof(b), " %X", histOrig.pcs[i]), so += b;
                    for (uint32_t i = hist0.next; i != hr.next; i = (i + 1u) & 63u)
                        std::snprintf(b, sizeof(b), " %X", hr.pcs[i]), sr += b;
                    diffLine(e, vb, "calls: original%s | rewrite%s", so.c_str(), sr.c_str());
                }
                const bool diff = result || scratch || stack || time || calls || undeclared;
                s.vResult += result, s.vScratch += scratch, s.vStack += stack, s.vTime += time, s.vCalls += calls;
                s.vUndeclared += undeclared;
                if (diff)
                    ++s.vDiff;
                else
                    ++s.vSame;
            }

            // the game continues with the original's state
            for (auto u = undo.rbegin(); u != undo.rend(); ++u)
                std::memcpy(rdram + (u->addr & 0x01FFFFFFu), u->old, u->size);
            std::memcpy((void *)ctx, &ctxOrig, sizeof(R5900Context));
            if (origAtCall && (ctx->pc & 1u)) // (the stop at a call: the scheduler dispatches the callee next)
                ctx->pc &= ~1u;
            if (full)
                std::memcpy(rdram, ramOrig.get(), PS2_RAM_SIZE);
            else
                loadRegions(regions, rdram, regOrig);
            std::memcpy(spr, sprOrig.data(), PS2_SCRATCHPAD_SIZE);
            *k.eeCycle = cycOrig;
            k.realtimeProbe = probeOrig;
            g_ps2xDispatchHistory = histOrig;
        }

        void handle(int i, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            Entry &e = g_entries[i];
            if (g_leg == Leg::Original)
            {
                e.orig(rdram, ctx, rt);
                return;
            }
            if (g_leg == Leg::Rewrite && g_window && e.r.atomic) // (see g_window)
            {
                e.orig(rdram, ctx, rt);
                return;
            }
            if (g_leg == Leg::Rewrite) // nested in a check: the outer gate covers it
            {
                runRewrite(e, rdram, ctx, rt);
                return;
            }
            ++e.st.calls;
            if (e.verify)
                verify(e, rdram, ctx, rt);
            else
                replace(e, rdram, ctx, rt);
            maybeReport(rt);
        }
        template <int I>
        void slot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            handle(I, rdram, ctx, rt);
        }
        template <int... I>
        constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> slots(std::integer_sequence<int, I...>)
        {
            return {&slot<I>...};
        }
        constexpr auto kSlotFns = slots(std::make_integer_sequence<int, kSlots>{});
    }

    // -------------------------------------------------------------------------------------------- Guest
    uint32_t Guest::reg(int r) const { return GPR_U32(ctx_, r); }
    const uint8_t *Guest::scratchpad() const { return rt_->memory().getScratchpad(); }
    uint64_t Guest::reg64(int r) const { return GPR_U64(ctx_, r); }

    bool Guest::isPlainRam(uint32_t addr, uint32_t size)
    {
        return (addr & 0xFE000000u) == 0u && size <= PS2_RAM_SIZE && addr + size <= PS2_RAM_SIZE && addr >= 0x00100000u;
    }

    float Guest::fdiv(float a, float b)
    {
        if (b == 0.0f)
            ctx_->fcr31 |= 0x100000u; // DZ, as the recompiled div.s
        return ps2_fdiv(a, b);
    }

    void Guest::inlinedCall(uint32_t target)
    {
        cycles_ += 8u; // EeScheduler::kGuestDispatchCycles
        checkpoints_ += 1u;
        Ps2xDispatchHistory &h = g_ps2xDispatchHistory;
        h.pcs[h.next] = target;
        h.next = (h.next + 1u) & 63u;
        if (h.next == 0u)
            h.wrapped = true;
    }
    void Guest::backEdges(uint32_t n)
    {
        cycles_ += 32u * n; // PS2Runtime::eeCheckpointDue's default
        checkpoints_ += n;
    }
    void Guest::flush()
    {
        if (!cycles_)
            return;
        Ps2xCheckpointFast &k = g_ps2xCheckpointFast;
        *k.eeCycle += cycles_; // (the gate checked the fast path for the whole function)
        if (k.realtime)
            k.realtimeProbe += checkpoints_;
        cycles_ = checkpoints_ = 0;
    }
    bool Guest::backEdge(uint32_t resumePc)
    {
        flush();
        ctx_->pc = resumePc;
        return rt_->eeCheckpointDue();
    }
    bool Guest::call(uint32_t target, uint32_t callSite)
    {
        flush();
        SET_GPR_U32(ctx_, 31, callSite + 8u);
        ctx_->pc = target;
        return rt_->dispatchGuestBranch(rdram_, ctx_, target, callSite, callSite + 8u, PS2Runtime::GuestBranchKind::DirectCall, "JAL");
    }
    Result Guest::continueInOriginal(uint32_t label)
    {
        flush();
        ctx_->pc = label;
        orig_(rdram_, ctx_, rt_);
        return ctx_->pc == entryRa_ ? Result::Done : Result::Resumed;
    }

    void Guest::ret()
    {
        flush();
        ctx_->pc = GPR_U32(ctx_, 31);
    }

    // the undo log of a check: Guest::write goes through here when g_undo is set
    void recordUndo(uint8_t *rdram, uint32_t addr, uint32_t size)
    {
        if (!g_undo)
            return;
        for (uint32_t o = 0; o < size; o += 16)
        {
            Undo u{};
            u.addr = addr + o;
            u.size = uint8_t(std::min<uint32_t>(16u, size - o));
            std::memcpy(u.old, rdram + ((addr + o) & 0x01FFFFFFu), u.size);
            g_undo->push_back(u);
        }
    }

    // -------------------------------------------------------------------------------------------- install
    void add(const Rewrite &r)
    {
        registry().push_back(r);
    }

    void installRewrites(PS2Runtime &runtime)
    {
        aiapi::install(runtime); // the AI API (docs/AI_API.md): its own switch, PES6_AIAPI
        unitCaptureInstall(runtime); // PES6_UNIT_CAPTURE (unit_test.cpp)
        const Selection run = parse("PES6_REWRITE"), check = parse("PES6_REWRITE_VERIFY");
        if (!run.any() && !check.any())
            return;
        g_every = std::max<uint64_t>(1u, envU64("PES6_REWRITE_EVERY", 1000u));
        g_fullEvery = std::max<uint64_t>(1u, envU64("PES6_REWRITE_VERIFY_FULL", 32u));
        g_windowed = envU64("PES6_REWRITE_VERIFY_WINDOW", 0u) != 0u;
        g_diffLines = envU64("PES6_REWRITE_DIFFS", 20u);
        parseVerifyPokes();
        addCameraRewrites();
        addHudRewrites();
        addCullRewrites();
        add2dRewrites();
        addSceneRewrites();
        addLibmRewrites();
        addBallRewrites();
        addPlayerRewrites();
        addActionRewrites();
        addMotionRewrites();
        addAnimRewrites();
        addAnim2Rewrites();
        addFoulRewrites();
        addAdxstmRewrites();
        addClass24Rewrites();
        addFrameRewrites();
        addClass7Rewrites();
        addClass253Rewrites();
        addClass2Rewrites();
        addClass43Rewrites();
        addClass5Rewrites();
        addLogic1Rewrites();
        addClass4Rewrites();
        addLogic2Rewrites();
        addClass14Rewrites();
        addLogic3Rewrites();
        addClass0Rewrites();
        addLogic4Rewrites();
        addClass12Rewrites();
        addM1Rewrites();
        addRunMotionRewrites();
        addMotionStartRewrites();
        addInterveneRewrites();
        addKeeper10Rewrites();
        addKeeper9Rewrites();
        addKeeper8Rewrites();
        addKeeper7Rewrites();
        addKeeper6Rewrites();
        addKeeper5Rewrites();
        addKeeper4Rewrites();
        addKeeper3Rewrites();
        addKeeper2Rewrites();
        addJobs2Rewrites();
        addForwardRunnerRewrites();
        addKeeperRewrites();
        addCarrierTickRewrites();
        addAtoms4Rewrites();
        addAtoms3Rewrites();
        addAtoms2Rewrites();
        addAtoms1Rewrites();
        addRequestRewrites();
        addPlan1Rewrites();
        addPlan3Rewrites();
        addPlan14Rewrites();
        addPlan0Rewrites();
        // addPlan12Rewrites(); // parked 15/12: plan 12 never runs in the two reference matches, so it is not verified
        addPlanPickRewrites();
        addPlan2Rewrites();
        addC07Rewrites();
        addC06Rewrites();
        addC05Rewrites();
        addC04Rewrites();
        addC03Rewrites();
        addC02Rewrites();
        addC01Rewrites();
        addW29Rewrites();
        addW28Rewrites();
        addW27Rewrites();
        addW26Rewrites();
        addW25Rewrites();
        // addW24Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        addW23Rewrites();
        addW22Rewrites();
        // addW21Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        addW20Rewrites();
        addW19Rewrites();
        // addW18Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        // addW17Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        addW16Rewrites();
        addW15Rewrites();
        addW14Rewrites();
        addW13Rewrites();
        // addW12Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        addW11Rewrites();
        addW10Rewrites();
        // addW09Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        // addW08Rewrites(); // parked 14/12: the full match with a human player diverges with this lot (REWRITE.md)
        addW07Rewrites();
        addW06Rewrites();
        addW05Rewrites();
        addW04Rewrites();
        addW03Rewrites();
        addW02Rewrites();
        addW01Rewrites();
        addM13Rewrites();
        addM12Rewrites();
        addS13Rewrites();
        addM11Rewrites();
        addM10Rewrites();
        addS12Rewrites();
        addS11Rewrites();
        addM9Rewrites();
        addM8Rewrites();
        addS10Rewrites();
        addM7Rewrites();
        addM6Rewrites();
        addS9Rewrites();
        addS8Rewrites();
        addM5Rewrites();
        addM4Rewrites();
        addS7Rewrites();
        addS6Rewrites();
        addM3Rewrites();
        addS5Rewrites();
        addS4Rewrites();
        addM2Rewrites();
        addS3Rewrites();
        addS2Rewrites();
        addS1Rewrites();
        addH7Rewrites();
        addH6Rewrites();
        addH5Rewrites();
        addH1Rewrites();
        addH2Rewrites();
        addH3Rewrites();
        addH4Rewrites();
        addAiRewrites();
        addSwitchRewrites();
        addAiPositioningRewrites();
        addAiTeamRewrites();
        addAiBehaviourRewrites();
        addAiDecisionRewrites();
        addAiMarkingRewrites();
        addAiChaseRewrites();
        addAiJobsRewrites();
        addAiRolesRewrites();
        addAiBehaviour2Rewrites();
        addAiAirRewrites();
        addAiTasksRewrites();
        addAiThreatRewrites();
        addAiFreekickRewrites();
        addAiAssignRewrites();
        for (const Rewrite &r : registry())
        {
            const bool v = check.has(r), x = run.has(r);
            if (!v && !x)
                continue;
            if (r.image && g_count < kSlots) // an overlay's: installed when the overlay is activated
            {
                Entry &e = g_entries[g_count++];
                e.r = r;
                e.verify = v;
                std::fprintf(stderr, "[rewrite] 0x%X %s: %s when %s is activated\n", r.addr, r.name,
                             v ? "differential check" : "rewritten", r.image);
                continue;
            }
            if (g_count >= kSlots || !runtime.hasFunction(r.addr))
            {
                std::fprintf(stderr, "[rewrite] 0x%X %s: not installed (%s)\n", r.addr, r.name, g_count >= kSlots ? "no slot" : "no function");
                continue;
            }
            Entry &e = g_entries[g_count];
            e.r = r;
            e.verify = v;
            e.orig = runtime.lookupFunction(r.addr);
            runtime.replaceFunction(r.addr, kSlotFns[g_count]);
            ++g_count;
            std::fprintf(stderr, "[rewrite] 0x%X %s: %s\n", r.addr, r.name,
                         v ? "differential check (the game keeps the original's results)" : "rewritten");
        }
        g_rt = &runtime;
        std::atexit(finalReport);
    }

    void onImageActivated(PS2Runtime &runtime, const char *image)
    {
        for (int i = 0; i < g_count; ++i)
        {
            Entry &e = g_entries[i];
            if (!e.r.image || std::strcmp(e.r.image, image) != 0 || !runtime.hasFunction(e.r.addr))
                continue;
            e.orig = runtime.lookupFunction(e.r.addr); // the overlay's function just written into the table
            runtime.replaceFunction(e.r.addr, kSlotFns[i]);
        }
        aiapi::onImageActivated(runtime, image); // on top of the rewrites
        unitCaptureOnImage(runtime, image);      // on top of everything: the inputs as the game passes them
    }

    uint64_t verifySummary(uint64_t &compared)
    {
        report(0, true);
        uint64_t diffs = 0;
        compared = 0;
        for (int i = 0; i < g_count; ++i)
        {
            compared += g_entries[i].st.vCompared;
            diffs += g_entries[i].st.vDiff;
        }
        g_rt = nullptr; // (no second report at exit)
        return diffs;
    }
}
