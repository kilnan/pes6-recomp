#include <string>
#include <set>
#include <tuple>
// Multi-image dispatch for PES6 (see docs/DESIGN_OVERLAYS.md).
#include "pes6_images.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <iterator>
#include <unordered_map>
#include <vector>

// The dense table the PS2Recomp runtime dispatches through. The stock recompiler emits one per ELF;
// we own a single one that spans the resident image and every overlay slot.
extern const uint32_t g_ps2RecompiledFunctionTableBase = pes6::kTableBase;
extern const uint32_t g_ps2RecompiledFunctionTableEnd = pes6::kTableEnd;
extern const uint32_t g_ps2RecompiledFunctionTableSlotCount = (pes6::kTableEnd - pes6::kTableBase) >> 2;
PS2Runtime::RecompiledFunction g_ps2RecompiledFunctionTable[(pes6::kTableEnd - pes6::kTableBase) >> 2] = {};

#if __has_include("runtime/ps2_savestate.h") // pes6-recomp: save states (private runtime build only, NATIVE_PORT.md 2.21)
#include "runtime/ps2_savestate.h"
#define PES6_HAS_SAVESTATE 1
#endif
namespace pes6
{
    void installLock(PS2Runtime &runtime); // pes6_overrides.cpp (PES6_LOCK)
    // pes6-recomp: true while enter.ovl is activated (owns table entries); read by the PES6_SKIP_ENTRANCE hook.
    bool g_enterActive = false;
    namespace
    {
        std::vector<Image> &registry()
        {
            static std::vector<Image> images;
            return images;
        }
        std::vector<const Image *> g_active; // overlays currently owning table entries
        struct Range { uint32_t lo, hi; const char *what; };
        std::vector<Range> g_dataActive;     // data-only overlays (for reporting)
        PS2Runtime::RecompiledFunction g_origPostLoad = nullptr;
        PS2Runtime::RecompiledFunction g_origSlotRelease = nullptr;
        uint32_t g_activations = 0;

        inline uint32_t slotOf(uint32_t addr) { return (addr - kTableBase) >> 2; }

        // PES6_RANGE_TRACE=lo-hi (hex): count every dispatch into [lo,hi) by entry address. All entries in the
        // range share one thunk; ctx->pc at entry is the address being dispatched (function start or resume point).
        uint32_t g_traceLo = 0, g_traceHi = 0;
        std::unordered_map<uint32_t, PS2Runtime::RecompiledFunction> g_traceOrig;
        std::unordered_map<uint32_t, uint64_t> g_traceCount;
        std::vector<uint32_t> g_traceOrder;
        std::unordered_map<uint64_t, uint64_t> g_traceByThread;

        void rangeTraceThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t addr = ctx->pc;
            const auto it = g_traceOrig.find(addr);
            if (it == g_traceOrig.end())
            {
                runtime->reportMissingFunction(rdram, ctx, addr, addr, PS2Runtime::GuestBranchKind::DirectJump, "range-trace");
                runtime->requestStop();
                return;
            }
            if (++g_traceCount[addr] == 1u)
                g_traceOrder.push_back(addr);
            {
                // per-thread totals of the same dispatches (PES6_RANGE_TRACE), keyed thread:address
                const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(runtime->eeScheduler().currentThreadId())) << 32u) | addr;
                ++g_traceByThread[key];
            }
            // PES6_WATCH_MEM=<hex guest address>: report between which two dispatches a 32-bit word changed.
            static const uint32_t watch = std::getenv("PES6_WATCH_MEM") ? (uint32_t)std::strtoul(std::getenv("PES6_WATCH_MEM"), nullptr, 16) : 0u;
            if (watch != 0u)
            {
                static uint32_t lastValue = 0, lastAddr = 0, lastSp = 0;
                static int shown = 0;
                uint32_t value = 0;
                std::memcpy(&value, rdram + (watch & 0x01FFFFFFu), 4);
                // report each distinct (writer, next dispatch, ra) once, so later writers (e.g. in-match) still show
                static std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seenWriters;
                if (value != lastValue && shown < 60 && seenWriters.insert({lastAddr, addr, GPR_U32(ctx, 31)}).second)
                {
                    ++shown;
                    std::cerr << "[pes6:watchmem] [0x" << std::hex << watch << "] 0x" << lastValue << " -> 0x" << value
                              << " while running the code entered at 0x" << lastAddr << " (sp there 0x" << lastSp << "); next dispatch 0x" << addr
                              << " sp=0x" << GPR_U32(ctx, 29) << " ra=0x" << GPR_U32(ctx, 31) << std::dec << std::endl;
                }
                lastValue = value;
                lastAddr = addr;
                lastSp = GPR_U32(ctx, 29);
            }
            // PES6_WATCH_LOOP=<hex s2 value>: keep a ring of recent dispatches; when the wait loop at 0x1807D0 is
            // re-entered (calls 0x181290 / 0x1010F8 / 0x155A90 from it, or its resume points) with a different $s2,
            // print the ring once. Shows what ran between the last good and the first bad observation.
            static const uint32_t loopS2 = std::getenv("PES6_WATCH_LOOP") ? (uint32_t)std::strtoul(std::getenv("PES6_WATCH_LOOP"), nullptr, 16) : 0u;
            if (loopS2 != 0u)
            {
                struct Rec { uint32_t addr, sp, ra, s2; int tid; };
                static Rec ring[48];
                static unsigned head = 0;
                static bool armed = false, fired = false;
                const uint32_t ra = GPR_U32(ctx, 31), s2 = GPR_U32(ctx, 18), sp = GPR_U32(ctx, 29);
                ring[head++ % 48u] = {addr, sp, ra, s2, runtime->eeScheduler().currentThreadId()};
                const bool loopLevel = (ra >= 0x001807D0u && ra < 0x00180894u && sp == 0x01FFFC20u) ||
                                       (addr >= 0x001807D0u && addr < 0x00180894u && sp == 0x01FFFC20u);
                if (loopLevel && s2 == loopS2)
                    armed = true;
                else if (loopLevel && armed && !fired)
                {
                    fired = true;
                    std::cerr << "[pes6:loop] $s2 is 0x" << std::hex << s2 << " at loop level (dispatch 0x" << addr << "). Last dispatches, oldest first:" << std::endl;
                    for (unsigned k = 0; k < 48u; ++k)
                    {
                        const Rec &r = ring[(head + k) % 48u];
                        std::cerr << "[pes6:loop]   t" << std::dec << r.tid << std::hex << " 0x" << r.addr << " sp=0x" << r.sp << " ra=0x" << r.ra << " s2=0x" << r.s2 << std::endl;
                    }
                    std::cerr << std::dec;
                }
            }
            it->second(rdram, ctx, runtime);
        }

        void applyRangeTrace(uint32_t lo, uint32_t hi)
        {
            if (g_traceHi == 0u)
                return;
            lo = std::max({lo, g_traceLo, kTableBase}) & ~3u;
            hi = std::min({hi, g_traceHi, kTableEnd});
            for (uint32_t a = lo; a < hi; a += 4u)
            {
                PS2Runtime::RecompiledFunction &e = g_ps2RecompiledFunctionTable[slotOf(a)];
                if (e != nullptr && e != rangeTraceThunk)
                {
                    g_traceOrig[a] = e;
                    e = rangeTraceThunk;
                }
            }
        }

        void writeEntries(const Image &im)
        {
            for (uint32_t i = 0; i < im.entryCount; ++i)
            {
                const ImageEntry &e = im.entries[i];
                if (e.fn && e.addr >= kTableBase && e.addr < kTableEnd)
                    g_ps2RecompiledFunctionTable[slotOf(e.addr)] = e.fn;
            }
        }

        void clearRange(uint32_t lo, uint32_t hi)
        {
            lo = std::max(lo, kTableBase) & ~3u;
            hi = std::min(hi, kTableEnd);
            if (lo < hi)
                std::memset(&g_ps2RecompiledFunctionTable[slotOf(lo)], 0, (size_t)((hi - lo) >> 2) * sizeof(void *));
        }

        void evictOverlapping(uint32_t lo, uint32_t hi)
        {
            for (auto it = g_active.begin(); it != g_active.end();)
            {
                const Image *im = *it;
                if (im->load < hi && lo < im->end)
                {
                    std::cerr << "[pes6] evict " << im->name << " [0x" << std::hex << im->load << ",0x" << im->end << ")" << std::dec << std::endl;
                    clearRange(im->textLo, im->textHi);
                    it = g_active.erase(it);
                }
                else
                    ++it;
            }
        }

        void hookPostLoad(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t header = GPR_U32(ctx, 4);
            activateFromHeader(*runtime, rdram, header);
            g_origPostLoad(rdram, ctx, runtime); // BSS clear + static initialisers, as the game does it
        }

        void hookSlotRelease(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t slot = GPR_U32(ctx, 4);
            if (slot > 0 && slot < 13)
            {
                uint32_t base = 0, next = 0;
                std::memcpy(&base, rdram + kSlotTable + 4 * slot, 4);
                // the game clears [base, base+size); size comes from its own slot table. Evict by base match.
                for (auto it = g_active.begin(); it != g_active.end();)
                {
                    if ((*it)->load == base)
                    {
                        std::cerr << "[pes6] slot " << slot << " released: evict " << (*it)->name << std::endl;
                        clearRange((*it)->textLo, (*it)->textHi);
                        it = g_active.erase(it);
                    }
                    else
                        ++it;
                }
                (void)next;
            }
            g_origSlotRelease(rdram, ctx, runtime);
        }
    }

    ImageRegistrar::ImageRegistrar(const Image &image) { registry().push_back(image); }

    const Image *findByName(const char *name)
    {
        for (const Image &im : registry())
            if (std::strcmp(im.name, name) == 0)
                return &im;
        return nullptr;
    }

    const Image *activeAt(uint32_t address)
    {
        for (const Image *im : g_active)
            if (address >= im->load && address < im->end)
                return im;
        const Image *res = findByName("main");
        if (res && address >= res->load && address < res->end)
            return res;
        return nullptr;
    }

    bool install(PS2Runtime &runtime)
    {
#ifdef PES6_HAS_SAVESTATE
        {
            // which overlays own table entries (the table itself is saved by the runtime)
            struct ImagesState
            {
                std::vector<const Image *> active;
                std::vector<Range> dataActive;
                bool enterActive;
                uint32_t activations;
            };
            ps2RegisterSaveStateExtra(
                "pes6_images", 1u,
                []() -> std::shared_ptr<void> { return std::make_shared<ImagesState>(ImagesState{g_active, g_dataActive, g_enterActive, g_activations}); },
                [](const std::shared_ptr<void> &p) -> bool
                {
                    const auto &st = *static_cast<const ImagesState *>(p.get());
                    g_active = st.active;
                    g_dataActive = st.dataActive;
                    g_enterActive = st.enterActive;
                    g_activations = st.activations;
                    return true;
                });
        }
#endif
        const Image *res = findByName("main");
        if (!res)
        {
            std::cerr << "[pes6] resident image is not linked in" << std::endl;
            return false;
        }
        writeEntries(*res);
        g_origPostLoad = g_ps2RecompiledFunctionTable[slotOf(kOverlayPostLoad)];
        g_origSlotRelease = g_ps2RecompiledFunctionTable[slotOf(kSlotRelease)];
        if (!g_origPostLoad)
        {
            std::cerr << "[pes6] loader routine 0x1FCEE0 is not in this build" << std::endl;
            return false;
        }
        if (const char *range = std::getenv("PES6_RANGE_TRACE"))
        {
            g_traceLo = static_cast<uint32_t>(std::strtoul(range, nullptr, 16));
            const char *dash = std::strchr(range, '-');
            g_traceHi = dash ? static_cast<uint32_t>(std::strtoul(dash + 1, nullptr, 16)) : 0u;
        }
        runtime.replaceFunction(kOverlayPostLoad, hookPostLoad);
        if (g_origSlotRelease)
            runtime.replaceFunction(kSlotRelease, hookSlotRelease);
        applyRangeTrace(res->textLo, res->textHi);
        std::cerr << "[pes6] " << registry().size() << " image(s) linked:";
        for (const Image &im : registry())
            std::cerr << " " << im.name << "(" << im.functionsBuilt << "/" << im.functionsTotal << ")";
        std::cerr << std::endl;
        return true;
    }

    const Image *activateFromHeader(PS2Runtime &runtime, const uint8_t *rdram, uint32_t header)
    {
        (void)runtime;
        uint32_t h[6];
        std::memcpy(h, rdram + (header & 0x01FFFFFFu), sizeof(h));
        char name[33] = {};
        std::memcpy(name, rdram + (header & 0x01FFFFFFu) + 0x20, 32);
        if (h[0] != 0x336F574Du) // "MWo3"
        {
            std::cerr << "[pes6] post-load at 0x" << std::hex << header << " without MWo3 header (0x" << h[0] << ")" << std::dec << std::endl;
            return nullptr;
        }
        const uint32_t id = h[1], load = h[2], text = h[3], data = h[4], bss = h[5];
        const uint32_t end = load + 0x40u + text + data + bss;
        ++g_activations;
        std::cerr << "[pes6] overlay loaded: " << name << " id=" << id << " at 0x" << std::hex << load << "..0x" << end
                  << std::dec << " text=" << text << " data=" << data << " bss=" << bss << std::endl;
        evictOverlapping(load, end);
        g_enterActive = false; // any new load into the overlay area replaces enter.ovl or comes before it
        for (const Image &im : registry())
        {
            if (im.mwId == id && im.load == load)
            {
                for (auto it = g_traceOrig.begin(); it != g_traceOrig.end();)
                    it = (it->first >= load && it->first < end) ? g_traceOrig.erase(it) : std::next(it);
                writeEntries(im);
                // PES6_SKIP_ENTRANCE=1: enter.ovl's skip check (0x9087F0, returns 1 for Cross / 2 for Start) reports
                // Cross at once, so the entrance scene is skipped as if the player had pressed it.
                if (std::getenv("PES6_SKIP_ENTRANCE") && std::string(im.name) == "enter" && runtime.hasFunction(0x009087F0u))
                {
                    // Report Start (2): the caller 0x9088C0 then sets 0x1000 itself and returns 1, and the shot
                    // sequencer advances its step (0x92F0A4). Cross (1) is refused while 0x90F520 says the shot
                    // can't be skipped, and setting the flag from outside (old hook) never advanced the step.
                    runtime.replaceFunction(0x009087F0u, [](uint8_t *, R5900Context *ctx, PS2Runtime *) {
                        static int calls = 0;
                        if (calls++ < 3)
                            std::cerr << "[pes6] entrance skip check called -> Start" << std::endl;
                        SET_GPR_U64(ctx, 2, 2);
                        ctx->pc = GPR_U32(ctx, 31);
                    });
                    std::cerr << "[pes6] override 0x9087F0: entrance skip check -> Start (PES6_SKIP_ENTRANCE)" << std::endl;
                }
                if (std::string(im.name) == "enter")
                    g_enterActive = true;
                if (std::string(im.name) == "game")
                    installLock(runtime); // PES6_LOCK (pes6_overrides.cpp), opt-in
                applyRangeTrace(im.textLo, im.textHi);
                g_active.push_back(&im);
                std::cerr << "[pes6] activated " << im.name << ": " << im.entryCount << " table entries, "
                          << im.functionsBuilt << "/" << im.functionsTotal << " functions built" << std::endl;
                return &im;
            }
        }
        if (text > 0xC0u)
            std::cerr << "[pes6] WARNING: code overlay " << name << " is not linked into this build" << std::endl;
        return nullptr;
    }

    void dumpState(std::ostream &os)
    {
        os << "[pes6] activations=" << g_activations << " active:";
        for (const Image *im : g_active)
            os << " " << im->name;
        os << std::endl;
        if (g_traceHi != 0u)
        {
            os << "[pes6:trace] " << g_traceOrder.size() << " distinct entries dispatched in [0x" << std::hex << g_traceLo << ",0x"
               << g_traceHi << "), in first-seen order (addr:count):" << std::dec;
            size_t n = 0;
            for (uint32_t a : g_traceOrder)
            {
                if ((n++ % 8u) == 0u)
                    os << "\n[pes6:trace]  ";
                os << " " << std::hex << a << std::dec << ":" << g_traceCount[a];
            }
            os << std::endl;
            // busiest entries per thread
            std::vector<std::pair<uint64_t, uint64_t>> rows(g_traceByThread.begin(), g_traceByThread.end());
            std::sort(rows.begin(), rows.end(), [](const auto &l, const auto &r)
                      { return (l.first >> 32u) != (r.first >> 32u) ? (l.first >> 32u) < (r.first >> 32u) : l.second > r.second; });
            uint32_t lastTid = 0xFFFFFFFFu;
            int shown = 0;
            for (const auto &[key, count] : rows)
            {
                const uint32_t tid = static_cast<uint32_t>(key >> 32u);
                if (tid != lastTid)
                {
                    os << "\n[pes6:trace] thread " << tid << ":";
                    lastTid = tid;
                    shown = 0;
                }
                if (shown++ < 14)
                    os << " " << std::hex << static_cast<uint32_t>(key) << std::dec << ":" << count;
            }
            os << std::endl;
        }
    }

    void missingDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, const char *image)
    {
        std::cerr << "[pes6] fall-through into function 0x" << std::hex << address << std::dec << " of image " << image
                  << " which is not compiled into this build" << std::endl;
        runtime->reportMissingFunction(rdram, ctx, address, ctx->pc, PS2Runtime::GuestBranchKind::DirectJump, "fallthrough");
        runtime->requestStop();
    }
}
