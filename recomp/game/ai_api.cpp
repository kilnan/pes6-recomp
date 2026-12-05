// The AI API (docs/AI_API.md), part 1: the measured boundary. Opt-in: PES6_AIAPI=<mode>.
//
//   PES6_AIAPI=map   every call of the watched functions (PES6_AIAPI_FNS, default 96f290) is bracketed by snapshots of
//                    the whole EE RAM and the scratchpad: the bytes it changes (its call tree's, the stack below its
//                    entry sp excepted) are counted per player-record offset / global address and reported at the end
//                    ([aiapi:map] lines). The game runs unchanged (only host memory is read).
//
// A call can stop half-way (a checkpoint: the scheduler runs events, other threads, the IOP) and resume later. The
// bytes changed while it is stopped are not its own ("foreign"): at every return to the scheduler during a watched call
// the RAM is snapshot and the resume label's table entry hooked (one shot, checked by pc and sp), so the RAM changed
// between the stop and the resume is known and kept apart. The call ends when the scheduler dispatches its return
// address with its entry sp (that table entry is hooked too).
#include "ai_api.h"
#include "ai_api_policy.h"
#include "ai_api_keeper_verbs.h"
#include "ai_api_restart_verbs.h"
#include "ai_api_verbs.h"

#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace pes6::aiapi
{
    namespace
    {
        using Fn = PS2Runtime::RecompiledFunction;
        constexpr uint32_t kRam = PS2_RAM_SIZE, kSpr = PS2_SCRATCHPAD_SIZE;
        constexpr uint32_t kStackWindow = 0x10000u; // below the entry sp: the call tree's frames (dead after the return)
        constexpr uint32_t kPlayers = 0x0058E5B0u, kPlayerSize = 0x240u, kPlayerCount = 23u;

        bool inTable(uint32_t a)
        {
            return (a & 3u) == 0u && a >= g_ps2RecompiledFunctionTableBase && a < g_ps2RecompiledFunctionTableEnd &&
                   ((a - g_ps2RecompiledFunctionTableBase) >> 2) < g_ps2RecompiledFunctionTableSlotCount;
        }
        Fn &slotOf(uint32_t a) { return g_ps2RecompiledFunctionTable[(a - g_ps2RecompiledFunctionTableBase) >> 2]; }
        uint32_t spOf(const R5900Context *c) { return GPR_U32(c, 29); }

        enum class Mode
        {
            Off,
            Map, // measure the boundary
            Ref, // the game's AI as the reference policy, routed through the API (the no-shortcut proof)
            Reads, // the trace build (ai_api_trace.h): every load/store in the watched RAM per guest function
        };
        Mode g_mode = Mode::Off;
        PS2Runtime *g_rt = nullptr;

        // ------------------------------------------------------------------------------------------- statistics
        struct Stats
        {
            uint64_t calls = 0, direct = 0, afterStops = 0, stops = 0, nested = 0, foreignBytes = 0, conflicts = 0;
            uint32_t minStack = 0xFFFFFFFFu; // the deepest stack byte changed, as an offset below the entry sp (max)
            uint64_t stackDeepest = 0;
            std::array<uint64_t, kPlayerSize> own{}, other{}; // calls that changed this byte of their own record / another's
            std::unordered_map<uint32_t, uint64_t> ram;       // other RAM: address -> calls that changed it
            std::unordered_map<uint32_t, uint64_t> spr;
            std::array<uint64_t, 256> setPiece{}, cls{}, decision{}, mode{}, kmode{}, ret{}, clsOut{}, sideOut{};
        };
        struct Watched
        {
            uint32_t addr = 0;
            bool light = false; // PES6_AIAPI_FNS ~addr: no snapshots, only a nesting guard (the calls under it are not measured)
            Fn orig = nullptr;
            Stats st;
        };
        constexpr int kMaxWatch = 24;
        std::array<Watched, kMaxWatch> g_w;
        int g_nw = 0;

        // ------------------------------------------------------------------------------------------- one watched call
        struct Call
        {
            bool active = false, stopped = false;
            int w = -1;
            uint32_t ra = 0, sp = 0, a0 = 0, v0 = 0; // v0: the return value (map mode)
            uint32_t stopPc = 0, stopSp = 0;
            Fn stopOrig = nullptr, raOrig = nullptr;
            bool raHooked = false, stopHooked = false;
            bool light = false; // no snapshots (only the end of the call is wanted)
        };
        Call g_call;
        std::unique_ptr<uint8_t[]> g_base, g_stop; // the RAM when the current segment began / at the last stop
        std::unique_ptr<uint8_t[]> g_sprBase, g_sprStop;
        std::unique_ptr<uint8_t[]> g_mark; // 1 = changed by the call, 2 = changed by others while it was stopped
        std::array<uint8_t, kSpr> g_sprMark{};
        struct Byte
        {
            uint32_t addr; // RAM offset, or 0x70000000 | scratchpad offset
            uint8_t undo;  // its value before the call changed it
        };
        std::vector<Byte> g_written;
        std::vector<uint32_t> g_foreign;

        template <class F>
        void diffRange(const uint8_t *a, const uint8_t *b, uint32_t lo, uint32_t hi, F &&f)
        {
            uint32_t o = lo;
            while (o < hi)
            {
                const uint32_t n = std::min<uint32_t>(4096u - (o & 4095u), hi - o);
                if (std::memcmp(a + o, b + o, n) != 0)
                    for (uint32_t i = o; i < o + n; ++i)
                        if (a[i] != b[i])
                            f(i);
                o += n;
            }
        }

        // the bytes changed since the segment's start: the call's own
        void endSegment(const uint8_t *rdram, const uint8_t *spr)
        {
            if (g_mode == Mode::Reads || g_call.light)
                return;
            Stats &st = g_w[g_call.w].st;
            const uint32_t spPhys = g_call.sp & (kRam - 1u);
            const uint32_t stackLo = spPhys > kStackWindow ? spPhys - kStackWindow : 0u;
            auto own = [&](uint32_t i) {
                uint8_t &m = g_mark[i];
                if (m == 0u)
                {
                    m = 1u;
                    g_written.push_back({i, g_base[i]});
                }
                else if (m & 2u) // changed by others while stopped, then by the call again
                    m |= 4u, ++st.conflicts;
            };
            diffRange(g_base.get(), rdram, 0u, stackLo, own);
            diffRange(g_base.get(), rdram, spPhys, kRam, own);
            diffRange(g_base.get(), rdram, stackLo, spPhys, [&](uint32_t i) {
                st.minStack = std::min(st.minStack, i);
            });
            for (uint32_t i = 0; i < kSpr; ++i)
                if (g_sprBase[i] != spr[i] && g_sprMark[i] == 0u)
                {
                    g_sprMark[i] = 1u;
                    g_written.push_back({0x70000000u | i, g_sprBase[i]});
                }
        }
        // the bytes changed while it was stopped: not its own
        void foreignSince(const uint8_t *rdram, const uint8_t *spr)
        {
            if (g_mode == Mode::Reads || g_call.light)
                return;
            Stats &st = g_w[g_call.w].st;
            diffRange(g_stop.get(), rdram, 0u, kRam, [&](uint32_t i) {
                uint8_t &m = g_mark[i];
                if (m & 1u)
                    m |= 4u, ++st.conflicts; // the call's byte, changed by others: not undone
                if (!(m & 2u))
                {
                    m |= 2u;
                    g_foreign.push_back(i);
                    ++st.foreignBytes;
                }
            });
            for (uint32_t i = 0; i < kSpr; ++i)
                if (g_sprStop[i] != spr[i])
                    g_sprMark[i] |= 2u, ++st.foreignBytes;
        }

        void resumeThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);
        void returnThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);

        // the call went back to the scheduler (stopped, or returned from a resumed callee): snapshot, hook the resume
        void onSchedulerReturn(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint8_t *spr = rt->memory().getScratchpad();
            endSegment(rdram, spr);
            if (g_mode != Mode::Reads && !g_call.light)
            {
                std::memcpy(g_stop.get(), rdram, kRam);
                std::memcpy(g_sprStop.get(), spr, kSpr);
            }
            g_call.stopped = true;
            g_call.stopPc = ctx->pc;
            g_call.stopSp = spOf(ctx);
            ++g_w[g_call.w].st.stops;
            if (!g_call.raHooked && inTable(g_call.ra))
            {
                g_call.raOrig = slotOf(g_call.ra);
                slotOf(g_call.ra) = &returnThunk;
                g_call.raHooked = true;
            }
            if (g_call.stopPc != g_call.ra && inTable(g_call.stopPc) && slotOf(g_call.stopPc) != &returnThunk)
            {
                g_call.stopOrig = slotOf(g_call.stopPc);
                slotOf(g_call.stopPc) = &resumeThunk;
                g_call.stopHooked = true;
            }
        }
        void beginSegmentAfterStop(uint8_t *rdram, PS2Runtime *rt)
        {
            const uint8_t *spr = rt->memory().getScratchpad();
            foreignSince(rdram, spr);
            if (g_mode != Mode::Reads && !g_call.light)
            {
                std::memcpy(g_base.get(), rdram, kRam);
                std::memcpy(g_sprBase.get(), spr, kSpr);
            }
            g_call.stopped = false;
        }

        void finishCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt);

        void resumeThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            if (!g_call.active || !g_call.stopped || ctx->pc != g_call.stopPc || spOf(ctx) != g_call.stopSp)
            {
                // (another thread through the same entry while the call is stopped)
                Fn f = g_call.stopHooked && ctx->pc == g_call.stopPc ? g_call.stopOrig : nullptr;
                if (f)
                    f(rdram, ctx, rt);
                return;
            }
            Fn f = g_call.stopOrig;
            slotOf(g_call.stopPc) = f;
            g_call.stopHooked = false;
            beginSegmentAfterStop(rdram, rt);
            f(rdram, ctx, rt);
            if (g_call.active)
                onSchedulerReturn(rdram, ctx, rt);
        }
        void returnThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            Fn f = g_call.raOrig;
            if (g_call.active && g_call.stopped && ctx->pc == g_call.ra && spOf(ctx) == g_call.sp)
            {
                g_call.v0 = GPR_U32(ctx, 2);
                slotOf(g_call.ra) = f;
                g_call.raHooked = false;
                beginSegmentAfterStop(rdram, rt); // (the scheduler ran between the return and this dispatch)
                ++g_w[g_call.w].st.afterStops;
                finishCall(rdram, ctx, rt);
            }
            f(rdram, ctx, rt);
        }

        // ------------------------------------------------------------------------------------------- map mode
        void recordMap(const uint8_t *rdram)
        {
            Stats &st = g_w[g_call.w].st;
            const uint32_t self = g_call.a0 & (kRam - 1u);
            const bool selfIsPlayer = self >= kPlayers && self < kPlayers + kPlayerSize * kPlayerCount && (self - kPlayers) % kPlayerSize == 0u;
            (void)rdram;
            std::vector<uint32_t> seenOwn, seenOther;
            static std::array<uint8_t, kPlayerSize> ownSeen, otherSeen;
            ownSeen.fill(0);
            otherSeen.fill(0);
            for (const Byte &b : g_written)
            {
                if (b.addr & 0x70000000u)
                {
                    if (!(g_sprMark[b.addr & (kSpr - 1u)] & 4u))
                        ++st.spr[b.addr];
                    continue;
                }
                if (g_mark[b.addr] & 4u)
                    continue;
                if (b.addr >= kPlayers && b.addr < kPlayers + kPlayerSize * kPlayerCount)
                {
                    const uint32_t rec = kPlayers + (b.addr - kPlayers) / kPlayerSize * kPlayerSize, off = b.addr - rec;
                    if (selfIsPlayer && rec == self)
                        ownSeen[off] = 1;
                    else
                        otherSeen[off] = 1;
                    if (!(selfIsPlayer && rec == self))
                        ++st.ram[b.addr];
                    continue;
                }
                ++st.ram[b.addr];
            }
            for (uint32_t o = 0; o < kPlayerSize; ++o)
                st.own[o] += ownSeen[o], st.other[o] += otherSeen[o];
        }


        // ------------------------------------------------------------------------------------------- the boundary
        enum Kind : uint8_t
        {
            Memory,
            Shared,
            World,
        };
        struct GlobalDecl
        {
            uint32_t addr, size;
            Kind kind;
            const char *what;
        };
        // the same bytes of every squad record / of the ball object (addr = the offset)
        constexpr uint32_t kSquads = 0x00592980u, kSquadSize = 0x348u, kSquadCount = 64u;
        uint32_t ballBase(const uint8_t *rdram)
        {
            uint32_t b = 0;
            std::memcpy(&b, rdram + 0x003E7574u, 4);
            return b & (kRam - 1u);
        }
        // one decision layer's declared boundary (ai_api_fields.h: 0x96F290; ai_api_keeper_fields.h: the keeper's)
        struct Boundary
        {
            std::array<uint8_t, kPlayerSize> recCls{}; // a record byte: bit 0 = Intent (own record), bit 1 = memory (any), bit 2 = output in the others' records
            std::vector<GlobalDecl> globals, squads, balls;
            std::vector<GlobalDecl> ballIntent; // ball object bytes that are part of the Intent (the keeper's point)
        };
        Boundary g_bField, g_bKeeper, g_bRestart;
        void buildBoundary()
        {
            {
                Boundary &B = g_bField;
#define AIAPI_INTENT(t, n, o, w)                                                                                       \
    for (uint32_t i = 0; i < sizeof(t); ++i)                                                                           \
        B.recCls[(o) + i] |= 1u;
#define AIAPI_MEMORY(o, sz, w)                                                                                         \
    for (uint32_t i = 0; i < (sz); ++i)                                                                                \
        B.recCls[(o) + i] |= 2u;
#define AIAPI_GLOBAL(a, n, k, w) B.globals.push_back({a, n, k, w});
#define AIAPI_SQUAD(o, n, k, w) B.squads.push_back({o, n, k, w});
#define AIAPI_BALL(o, n, k, w) B.balls.push_back({o, n, k, w});
#include "ai_api_fields.h"
            }
            {
                Boundary &B = g_bKeeper;
#define AIAPI_INTENT(t, n, o, w)                                                                                       \
    for (uint32_t i = 0; i < sizeof(t); ++i)                                                                           \
        B.recCls[(o) + i] |= 1u;
#define AIAPI_MEMORY(o, sz, w)                                                                                         \
    for (uint32_t i = 0; i < (sz); ++i)                                                                                \
        B.recCls[(o) + i] |= 2u;
#define AIAPI_GLOBAL(a, n, k, w) B.globals.push_back({a, n, k, w});
#define AIAPI_SQUAD(o, n, k, w) B.squads.push_back({o, n, k, w});
#define AIAPI_BALL(o, n, k, w) B.balls.push_back({o, n, k, w});
#define AIAPI_BALL_INTENT(t, n, o, w) B.ballIntent.push_back({o, sizeof(t), World, w});
#define AIAPI_OTHER(o, sz, w)                                                                                          \
    for (uint32_t i = 0; i < (sz); ++i)                                                                                \
        B.recCls[(o) + i] |= 4u;
#include "ai_api_keeper_fields.h"
            }
            {
                Boundary &B = g_bRestart;
#define AIAPI_INTENT(t, n, o, w)                                                                                       \
    for (uint32_t i = 0; i < sizeof(t); ++i)                                                                           \
        B.recCls[(o) + i] |= 1u;
#define AIAPI_MEMORY(o, sz, w)                                                                                         \
    for (uint32_t i = 0; i < (sz); ++i)                                                                                \
        B.recCls[(o) + i] |= 2u;
#define AIAPI_GLOBAL(a, n, k, w) B.globals.push_back({a, n, k, w});
#define AIAPI_BALL(o, n, k, w) B.balls.push_back({o, n, k, w});
#include "ai_api_restart_fields.h"
            }
        }
        bool isRecord(uint32_t a) { return a >= kPlayers && a < kPlayers + kPlayerSize * kPlayerCount; }
        // is a byte the call changed inside the declared boundary?
        bool covered(const Boundary &B, const uint8_t *rdram, uint32_t a, uint32_t self)
        {
            if (a & 0x70000000u)
                return false; // (the scratchpad: never seen written)
            if (isRecord(a))
            {
                const uint32_t rec = kPlayers + (a - kPlayers) / kPlayerSize * kPlayerSize;
                const uint8_t c = B.recCls[a - rec];
                return rec == self ? (c & 3u) != 0u : (c & 6u) != 0u;
            }
            for (const GlobalDecl &g : B.globals)
                if (a >= g.addr && a < g.addr + g.size)
                    return true;
            if (a >= kSquads && a < kSquads + kSquadSize * kSquadCount)
                for (const GlobalDecl &g : B.squads)
                    if ((a - kSquads) % kSquadSize - g.addr < g.size)
                        return true;
            if (const uint32_t b = ballBase(rdram))
            {
                for (const GlobalDecl &g : B.balls)
                    if (a - (b + g.addr) < g.size)
                        return true;
                for (const GlobalDecl &g : B.ballIntent)
                    if (a - (b + g.addr) < g.size)
                        return true;
            }
            return false;
        }

        void captureIntent(const uint8_t *rdram, uint32_t rec, Intent &in)
        {
#define AIAPI_INTENT(t, n, o, w) std::memcpy(&in.n, rdram + rec + (o), sizeof(t));
#include "ai_api_fields.h"
        }
        // the API's only write path for a decision (any policy)
        void applyIntent(uint8_t *rdram, uint32_t rec, const Intent &in)
        {
#define AIAPI_INTENT(t, n, o, w) std::memcpy(rdram + rec + (o), &in.n, sizeof(t));
#include "ai_api_fields.h"
        }

        // one player's whole Intent as it is in its record (diagnostics: PES6_AIAPI_LOG, PES6_AIAPI_CAT)
        void dumpIntent(FILE *f, const uint8_t *rdram, uint32_t id, const char *tag, uint64_t vb)
        {
            if (id < 1u || id > 22u)
                return;
            const uint32_t rec = kPlayers + id * kPlayerSize;
            Intent in{};
            captureIntent(rdram, rec, in);
            std::string s;
            char t[64];
#define AIAPI_INTENT(ty, n, o, w)                                                                                      \
    if constexpr (std::is_same_v<ty, float>)                                                                           \
        std::snprintf(t, sizeof(t), " %s=%.0f", #n, double(in.n));                                                     \
    else                                                                                                               \
        std::snprintf(t, sizeof(t), " %s=%lld", #n, (long long)in.n);                                                  \
    s += t;
#include "ai_api_fields.h"
            std::fprintf(f, "%s vb%llu id%u ctl%u x24=%u%s\n", tag, (unsigned long long)vb, id, rdram[rec + 0x47u], rdram[rec + 0x24u], s.c_str());
        }

        // the observation, from the RAM
        uint64_t g_ticks = 0;
        void observe(const uint8_t *rdram, Observation &o)
        {
            auto rd = [&](uint32_t a, auto &v) { std::memcpy(&v, rdram + (a & (kRam - 1u)), sizeof(v)); };
            o.tick = g_rt ? g_rt->eeScheduler().currentVSyncTick() : g_ticks; // (the vblank)
            rd(0x00591F24u, o.match.setPiece);
            rd(0x00591E18u, o.match.owner);
            rd(0x00591E4Cu, o.match.feetOwner);
            rd(0x00591E57u, o.match.lastTouch);
            rd(0x00591DCDu, o.match.period);
            rd(0x00CCBD04u, o.match.goals[0]);
            rd(0x00CCBD08u, o.match.goals[1]);
            rd(0x00CCBD0Cu, o.match.minutes);
            rd(0x00CCBD10u, o.match.seconds);
            uint32_t b = 0;
            rd(0x003E7574u, b);
            if (b & (kRam - 1u))
            {
                rd(b + 0x10u, o.ball.pos);
                rd(b + 0x30u, o.ball.vy);
                rd(b + 0x50u, o.ball.speed);
                rd(b + 0x58u, o.ball.dir);
                rd(b + 0x62u, o.ball.state);
            }
            for (uint32_t id = 1; id <= 22u; ++id)
            {
                const uint32_t p = kPlayers + id * kPlayerSize;
                PlayerObs &q = o.player[id];
                q.id = uint8_t(id);
                rd(p + 0x12u, q.team);
                rd(p + 0x11u, q.slot);
                uint32_t info = 0;
                rd(p + 4u, info);
                uint32_t act = 0;
                if (info & (kRam - 1u))
                    rd(info + 0x2Cu, act);
                q.active = act != 0u;
                rd(p + 0x47u, q.controller);
                rd(p + 0x16u, q.actionClass);
                rd(p + 0x18u, q.action);
                rd(p + 0x14u, q.goalDir);
                rd(p + 0xE0u, q.pos);
                rd(p + 0x1Cu, q.speed);
                rd(p + 0x26u, q.heading);
                rd(p + 0x28u, q.moveDir);
                rd(p + 0x1DDu, q.decision);
                if (q.slot < 11u && !o.member[q.team & 1u][q.slot])
                    o.member[q.team & 1u][q.slot] = q.id;
            }
        }

        // ------------------------------------------------------------------------------------------- ref mode
        ReferencePolicy g_reference;
        Policy *g_policy[2] = {&g_reference, &g_reference};
        struct RefStats
        {
            uint64_t calls = 0, routed = 0, bytesUndone = 0, conflicts = 0, uncoveredCalls = 0, uncoveredBytes = 0;
            uint64_t intentChanged = 0;
            std::map<uint32_t, uint64_t> uncovered; // address -> calls (a player record's: 0x80000000 | offset)
            std::map<uint32_t, uint64_t> buttons, pressed; // the commands the game's AI gives (+0xB0, +0xB4)
        } g_ref;
        std::vector<uint8_t> g_memBytes; // the reference policy's memory, captured after the original ran

        // everything the reference policy outputs besides the Intent: its memory in the records, and the declared
        // other RAM (its memory, the shared services it advances, the world outputs)
        template <class F>
        void forMemory(const Boundary &B, const uint8_t *rdram, F &&f, uint32_t self = 0)
        {
            for (uint32_t r = 0; r < kPlayerCount; ++r)
                for (uint32_t o = 0; o < kPlayerSize; ++o)
                    if ((B.recCls[o] & 2u) || ((B.recCls[o] & 4u) && kPlayers + r * kPlayerSize != self))
                        f(kPlayers + r * kPlayerSize + o);
            for (const GlobalDecl &g : B.globals)
                for (uint32_t i = 0; i < g.size; ++i)
                    f(g.addr + i);
            for (uint32_t r = 0; r < kSquadCount; ++r)
                for (const GlobalDecl &g : B.squads)
                    for (uint32_t i = 0; i < g.size; ++i)
                        f(kSquads + r * kSquadSize + g.addr + i);
            if (const uint32_t b = ballBase(rdram))
                for (const GlobalDecl &g : B.balls)
                    for (uint32_t i = 0; i < g.size; ++i)
                        f(b + g.addr + i);
        }

        // ------------------------------------------------------------------------------------------- catalogue
        // PES6_AIAPI_CAT=<file> (ref mode): the on-ball decisions of the game's AI, for the verbs (docs/AI_API.md §6).
        // Per tick one B line (the ball, the owners, the 22 classes); per routed call of a player on the ball (or whose
        // action class/action the call changes) one C line with every Intent field that differs before -> after.
        FILE *g_cat = nullptr;
        uint64_t g_catVb = ~0ull;
        void catTick(const uint8_t *rdram, uint64_t vb)
        {
            if (!g_cat || vb == g_catVb)
                return;
            g_catVb = vb;
            uint32_t b = 0;
            std::memcpy(&b, rdram + 0x003E7574u, 4);
            b &= kRam - 1u;
            float bp[3] = {}, vy = 0;
            int32_t sp = 0;
            uint16_t dir = 0;
            uint8_t st = 0;
            if (b)
            {
                std::memcpy(bp, rdram + b + 0x10u, 12);
                std::memcpy(&vy, rdram + b + 0x30u, 4);
                std::memcpy(&sp, rdram + b + 0x50u, 4);
                std::memcpy(&dir, rdram + b + 0x58u, 2);
                st = rdram[b + 0x62u];
            }
            char cls[23 * 3 + 1];
            for (uint32_t id = 1; id <= 22u; ++id)
                std::snprintf(cls + (id - 1) * 3, 4, "%02X.", rdram[kPlayers + id * kPlayerSize + 0x16u]);
            if (vb % 50u == 0u)
                dumpIntent(g_cat, rdram, rdram[0x00591E4Cu], "H", vb);
            std::fprintf(g_cat, "B %llu sp%u st%u own%u feet%u last%u spd%d dir%u x%.0f y%.0f z%.0f vy%.0f c%s\n", (unsigned long long)vb,
                         rdram[0x00591F24u], st, rdram[0x00591E18u], rdram[0x00591E4Cu], rdram[0x00591E57u], sp, dir, bp[0], bp[1], bp[2], vy, cls);
        }
        void catCall(const uint8_t *rdram, uint64_t vb, uint32_t self, const Intent &pre, const Intent &post, const uint8_t *ballPre,
                     const uint8_t *ballPost)
        {
            if (!g_cat)
                return;
            const uint8_t id = rdram[self];
            const bool onBall = rdram[0x00591E4Cu] == id;
            if (!onBall && pre.actionClass == post.actionClass && pre.action == post.action && post.pressed == 0u && pre.pressed == 0u &&
                pre.target == post.target)
                return;
            float x, z;
            std::memcpy(&x, rdram + self + 0xE0u, 4);
            std::memcpy(&z, rdram + self + 0xE8u, 4);
            std::string s;
            char t[96];
            auto fld = [&](const char *n, auto a, auto b) {
                if (std::memcmp(&a, &b, sizeof(a)) == 0)
                    return;
                if constexpr (std::is_same_v<decltype(a), float>)
                    std::snprintf(t, sizeof(t), " %s=%.1f>%.1f", n, a, b);
                else
                    std::snprintf(t, sizeof(t), " %s=%lld>%lld", n, (long long)a, (long long)b);
                s += t;
            };
#define AIAPI_INTENT(ty, n, o, w) fld(#n, pre.n, post.n);
#include "ai_api_fields.h"
            for (uint32_t i = 0; i < 0x21u; ++i)
                if (ballPre[i] != ballPost[i])
                {
                    std::snprintf(t, sizeof(t), " ball+%X=%u>%u", i == 0 ? 0x68u : 0x1440u + i - 1u, ballPre[i], ballPost[i]);
                    s += t;
                }
            std::fprintf(g_cat, "C %llu id%u c%u a%d dec%u sub%u tgt%u feet%u pos%.0f,%.0f%s\n", (unsigned long long)vb, id, pre.actionClass, pre.action,
                         pre.decision, pre.substep, pre.target, rdram[0x00591E4Cu], x, z, s.c_str());
        }
        void ballWorld(const uint8_t *rdram, uint8_t out[0x21])
        {
            std::memset(out, 0, 0x21);
            if (const uint32_t b = ballBase(rdram))
            {
                out[0] = rdram[b + 0x68u];
                std::memcpy(out + 1, rdram + b + 0x1440u, 0x20);
            }
        }

        // a team's player in a squad slot (the same mapping as Observation::member): its record, 0 if none
        uint32_t memberRec(const uint8_t *rdram, int team, uint32_t slot)
        {
            for (uint32_t id = 1; id <= 22u; ++id)
            {
                const uint32_t rec = kPlayers + id * kPlayerSize;
                if ((rdram[rec + 0x12u] & 1u) == uint32_t(team) && rdram[rec + 0x11u] == slot)
                    return rec;
            }
            return 0;
        }
        uint32_t teamOfId(const uint8_t *rdram, uint32_t id) { return rdram[kPlayers + id * kPlayerSize + 0x12u] & 1u; }

        // ------------------------------------------------------------------------------------------- match statistics
        // (ref mode, any team policy) once per tick: possession, the ball going from one player to another
        struct MatchStats
        {
            uint64_t ticks = 0, inPlay = 0, poss[2] = {}, mates[2] = {}, lost[2] = {};
            uint8_t last = 0, prevSp = 0;
            float prevBallX = 0;
            uint64_t goals[2] = {};
            // shots on target faced (by the defending team, AI_API.md §13): the ball heading between the posts and under
            // the bar within ~1.4 s; outcome: a save (the defending keeper touches it), a goal, or something else
            uint64_t shotsFaced[2] = {}, saves[2] = {}, conceded[2] = {}, shotOther[2] = {};
            int shotTeam = -1;
            uint64_t shotUntil = 0;
        } g_ms;
        uint64_t g_msVb = ~0ull;
        void matchStats(const uint8_t *rdram, uint64_t vb)
        {
            if (vb == g_msVb)
                return;
            g_msVb = vb;
            ++g_ms.ticks;
            const uint8_t sp = rdram[0x00591F24u];
            const uint32_t ball = ballBase(rdram);
            if (sp == 7u && g_ms.prevSp == 0u && std::fabs(g_ms.prevBallX) > 13000.0f)
            {
                // a kick-off after open play with the ball beyond a goal line: a goal, for the team attacking that goal
                // (+0x14 of its players: the goal it attacks is at x = 13465 * goalDir)
                for (uint32_t id = 1; id <= 22u; ++id)
                {
                    int16_t gd = 0;
                    std::memcpy(&gd, rdram + kPlayers + id * kPlayerSize + 0x14u, 2);
                    if ((gd > 0) == (g_ms.prevBallX > 0.0f) && gd != 0)
                    {
                        ++g_ms.goals[teamOfId(rdram, id)];
                        break;
                    }
                }
            }
            g_ms.prevSp = sp;
            if (ball)
                std::memcpy(&g_ms.prevBallX, rdram + ball + 0x10u, 4);
            if (sp != 0u)
                return;
            ++g_ms.inPlay;
            const uint8_t f = rdram[0x00591E4Cu], l = rdram[0x00591E57u];
            if (ball)
            {
                float bp[3], vy;
                int32_t spd;
                uint16_t dir;
                std::memcpy(bp, rdram + ball + 0x10u, 12);
                std::memcpy(&vy, rdram + ball + 0x30u, 4);
                std::memcpy(&spd, rdram + ball + 0x50u, 4);
                std::memcpy(&dir, rdram + ball + 0x58u, 2);
                if (g_ms.shotTeam >= 0)
                {
                    const uint32_t k = memberRec(rdram, g_ms.shotTeam, 0);
                    if (k && (l == rdram[k] || f == rdram[k]))
                        ++g_ms.saves[g_ms.shotTeam], g_ms.shotTeam = -1;
                    else if (std::fabs(bp[0]) > 13465.0f && std::fabs(bp[2]) < 930.0f)
                        ++g_ms.conceded[g_ms.shotTeam], g_ms.shotTeam = -1;
                    else if (vb > g_ms.shotUntil || (f >= 1u && f <= 22u))
                        ++g_ms.shotOther[g_ms.shotTeam], g_ms.shotTeam = -1;
                }
                if (g_ms.shotTeam < 0 && spd > 1500 && (f < 1u || f > 22u))
                {
                    const float a = float(dir) * (6.2831853f / 65536.0f), v = float(spd) / 216.0f;
                    const float vx = std::cos(a) * v, vz = -std::sin(a) * v;
                    const float line = vx > 0 ? 13465.0f : -13465.0f;
                    const float t = std::fabs(vx) > 1.0f ? (line - bp[0]) / vx : -1.0f;
                    if (t > 0.0f && t < 70.0f)
                    {
                        const float z = bp[2] + vz * t, y = bp[1] + vy / 216.0f * t + 0.5f * (225.0f / 216.0f) * t * t;
                        if (std::fabs(z) < 1000.0f && y > -650.0f)
                            for (int team = 0; team < 2; ++team)
                                if (const uint32_t k = memberRec(rdram, team, 0))
                                {
                                    int16_t gd = 0;
                                    std::memcpy(&gd, rdram + k + 0x14u, 2);
                                    if (gd != 0 && (gd > 0) != (line > 0)) // (this team defends that goal)
                                    {
                                        ++g_ms.shotsFaced[team], g_ms.shotTeam = team, g_ms.shotUntil = vb + 90u;
                                        if (l == rdram[k])
                                            g_ms.shotTeam = -1, --g_ms.shotsFaced[team]; // (its own keeper's kick)
                                    }
                                }
                    }
                }
            }
            if (f >= 1u && f <= 22u)
                ++g_ms.poss[teamOfId(rdram, f)];
            if (l != g_ms.last && l >= 1u && l <= 22u)
            {
                if (g_ms.last >= 1u && g_ms.last <= 22u)
                {
                    const uint32_t a = teamOfId(rdram, g_ms.last), b = teamOfId(rdram, l);
                    if (a == b)
                        ++g_ms.mates[a]; // a pass completed (or a loose ball won back)
                    else
                        ++g_ms.lost[a];
                }
                g_ms.last = l;
            }
        }
        void matchReport()
        {
            std::fprintf(stderr,
                         "[aiapi:match] (team 0 / team 1, by +0x12) ticks %llu in play %llu; possession (ball at feet) %llu / %llu; "
                         "ball to a team-mate %llu / %llu; ball lost to the other team %llu / %llu; goals (kick-off after the ball crossed a "
                         "goal line) %llu / %llu\n",
                         (unsigned long long)g_ms.ticks, (unsigned long long)g_ms.inPlay, (unsigned long long)g_ms.poss[0],
                         (unsigned long long)g_ms.poss[1], (unsigned long long)g_ms.mates[0], (unsigned long long)g_ms.mates[1],
                         (unsigned long long)g_ms.lost[0], (unsigned long long)g_ms.lost[1], (unsigned long long)g_ms.goals[0],
                         (unsigned long long)g_ms.goals[1]);
            std::fprintf(stderr,
                         "[aiapi:match] keepers (team 0 / team 1): shots on target faced %llu / %llu, saved (keeper touch) %llu / %llu, "
                         "crossed the line during the shot %llu / %llu, other (deflected, wide after all, a goal later) %llu / %llu; goals against %llu / %llu\n",
                         (unsigned long long)g_ms.shotsFaced[0], (unsigned long long)g_ms.shotsFaced[1], (unsigned long long)g_ms.saves[0],
                         (unsigned long long)g_ms.saves[1], (unsigned long long)g_ms.conceded[0], (unsigned long long)g_ms.conceded[1],
                         (unsigned long long)g_ms.shotOther[0], (unsigned long long)g_ms.shotOther[1], (unsigned long long)g_ms.goals[1],
                         (unsigned long long)g_ms.goals[0]);
        }

        // ------------------------------------------------------------------------------------------- the verbs' proof
        // PES6_AIAPI_VERBS=1 (ref mode): every on-ball decision of the game's AI is decoded into a verb and re-encoded
        // through the verb API (ai_api_verbs.h); the re-encoded Intent is what gets applied. The on-ball action fields
        // are reset to the record before re-encoding: anything the verbs do not express becomes a difference.
        bool g_verbs = false;
        struct VerbStats
        {
            uint64_t onBall = 0, hold = 0, dribble = 0, sprint = 0, taps = 0, kicks[5] = {}, teamKicks[2][5] = {}, runTo = 0, notExpressible = 0, differ = 0, firstTime = 0;
        } g_vst;
        void verbsReexpress(const Intent &pre, Intent &decided, int team)
        {
            ++g_vst.onBall;
            verbs::OnBall v;
            Intent enc = decided;
#define X(n) enc.n = pre.n;
            AIAPI_VERB_ACTION_FIELDS(X)
#undef X
            if (!verbs::decode(pre, decided, v))
                ++g_vst.notExpressible;
            else
            {
                verbs::encode(v, enc);
                g_vst.hold += v.hold;
                g_vst.dribble += !v.hold && v.kick == verbs::Kick::None;
                g_vst.sprint += !v.hold && v.sprint;
                g_vst.taps += v.tap != 0u;
                g_vst.runTo += v.runTo;
                if (!v.hold && unsigned(v.kick) < 5u)
                    ++g_vst.kicks[unsigned(v.kick)], ++g_vst.teamKicks[team & 1][unsigned(v.kick)];
            }
            if (std::memcmp(&enc, &decided, sizeof(Intent)) != 0)
            {
                ++g_vst.differ;
#define AIAPI_INTENT(ty, n, o, w)                                                                                      \
    if (std::memcmp(&enc.n, &decided.n, sizeof(ty)) != 0 && g_vst.differ <= 20)                                         \
        std::fprintf(stderr, "[aiapi:verbs] differ: %s\n", #n);
#include "ai_api_fields.h"
            }
            decided = enc;
        }

        void routeThroughApi(uint8_t *rdram, PS2Runtime *rt)
        {
            const uint32_t self = g_call.a0 & (kRam - 1u);
            if (!isRecord(self) || (self - kPlayers) % kPlayerSize != 0u)
                return;
            ++g_ref.calls;
            const uint32_t id = rdram[self];
            matchStats(rdram, rt->eeScheduler().currentVSyncTick());
            const uint8_t team = rdram[self + 0x12u];
            // 1. the original ran (the reference policy's decision): capture its outputs
            Intent decided{};
            captureIntent(rdram, self, decided);
            const uint64_t vbNow = rt->eeScheduler().currentVSyncTick();
            uint8_t ballPost[0x21], ballPre[0x21];
            if (g_cat)
                ballWorld(rdram, ballPost);
            g_memBytes.clear();
            forMemory(g_bField, rdram, [&](uint32_t a) { g_memBytes.push_back(rdram[a]); });
            // 2. every byte it changed is undone (the stack below its entry sp excepted: dead frames)
            bool unc = false;
            uint8_t *spr = rt->memory().getScratchpad();
            for (const Byte &b : g_written)
            {
                const bool spad = (b.addr & 0x70000000u) != 0u;
                const uint8_t m = spad ? g_sprMark[b.addr & (kSpr - 1u)] : g_mark[b.addr];
                if (m & 4u)
                {
                    ++g_ref.conflicts;
                    continue;
                }
                if (!covered(g_bField, rdram, b.addr, self))
                {
                    unc = true;
                    ++g_ref.uncoveredBytes;
                    const uint32_t key = isRecord(b.addr) ? 0x80000000u | ((b.addr - kPlayers) % kPlayerSize) : b.addr;
                    ++g_ref.uncovered[key];
                }
                (spad ? spr[b.addr & (kSpr - 1u)] : rdram[b.addr]) = b.undo;
                ++g_ref.bytesUndone;
            }
            g_ref.uncoveredCalls += unc;
            // on the ball, or a first-time kick (a kick command from a player the ball is not attached to: volleys,
            // headers, one-touch passes)
            if (g_verbs && (rdram[0x00591E4Cu] == id || (decided.pressed & 0xF000u) != 0u))
            {
                g_vst.firstTime += rdram[0x00591E4Cu] != id;
                Intent pre{};
                captureIntent(rdram, self, pre);
                verbsReexpress(pre, decided, team);
            }
            if (g_cat)
            {
                ballWorld(rdram, ballPre);
                Intent pre{};
                captureIntent(rdram, self, pre);
                catTick(rdram, vbNow);
                catCall(rdram, vbNow, self, pre, decided, ballPre, ballPost);
            }
            // 3. the policy decides through the API, and the API applies the Intent
            Observation obs;
            observe(rdram, obs);
            Intent out[11];
            const uint32_t idx = rdram[self + 0x11u] < 11u ? rdram[self + 0x11u] : 0u;
            for (uint32_t i = 0; i < 11u; ++i)
                if (const uint32_t r = memberRec(rdram, team & 1, i))
                    captureIntent(rdram, r, out[i]);
            g_reference.setCaptured(decided);
            if (decided.buttons)
                ++g_ref.buttons[decided.buttons];
            if (decided.pressed)
                ++g_ref.pressed[decided.pressed];
            g_policy[team & 1u]->decide(obs, team & 1, 1u << idx, out);
            Intent before{};
            captureIntent(rdram, self, before);
            if (std::memcmp(&before, &out[idx], sizeof(Intent)) != 0)
                ++g_ref.intentChanged;
            applyIntent(rdram, self, out[idx]);
            // 4. the reference policy's own memory (its state between ticks, kept in the guest RAM)
            size_t k = 0;
            forMemory(g_bField, rdram, [&](uint32_t a) { rdram[a] = g_memBytes[k++]; });
            ++g_ref.routed;
        }


        // ------------------------------------------------------------------------------------------- the keeper's layer
        // (docs/AI_API.md §9) the keeper's decision calls inside its mode-0 step 0x9E02F0, and the set-piece code called
        // outside 0x96F290 (by the restart classes' handlers: 0x944A50 from 0x9EE9B0/0x9F0150/0xBEF810/0xBF1590, 0x953400
        // from 0xBF32E0, 0x949160 from 0x9EE9B0; when 0x96F290 is watched the calls inside it pass through)
        KeeperAsk keeperAskOf(uint32_t fn)
        {
            switch (fn)
            {
            case 0x009BFEB0u: return KeeperAsk::Stance;
            case 0x009DDCF0u:
            case 0x009DF1F0u:
            case 0x009DFC70u: return KeeperAsk::React;
            case 0x00C567F0u: return KeeperAsk::Point;
            case 0x009DFF20u: return KeeperAsk::Action;
            case 0x00C51660u: return KeeperAsk::Hands;
            case 0x00C3C0D0u: return KeeperAsk::Dive;
            case 0x00C443E0u: return KeeperAsk::Claim;
            case 0x00C4E110u: return KeeperAsk::Save;
            default: return KeeperAsk::Count;
            }
        }
        RestartAsk restartAskOf(uint32_t fn)
        {
            switch (fn)
            {
            case 0x00BEF810u: return RestartAsk::ThrowIn;
            case 0x00BF14F0u: return RestartAsk::GoalKick;
            case 0x00BF1590u: return RestartAsk::PlacedAim;
            case 0x00961AB0u: return RestartAsk::FirstTime;
            case 0x00953400u:
            case 0x00944A50u:
            case 0x00949160u: return RestartAsk::SetPiece;
            default: return RestartAsk::Count;
            }
        }
        bool isSetPieceFn(uint32_t fn) { return restartAskOf(fn) != RestartAsk::Count; }
        void captureRestart(const uint8_t *rdram, uint32_t rec, RestartIntent &k)
        {
#define AIAPI_INTENT(t, n, o, w) std::memcpy(&k.n, rdram + rec + (o), sizeof(t));
#include "ai_api_restart_fields.h"
        }
        void applyRestart(uint8_t *rdram, uint32_t rec, const RestartIntent &k)
        {
#define AIAPI_INTENT(t, n, o, w) std::memcpy(rdram + rec + (o), &k.n, sizeof(t));
#include "ai_api_restart_fields.h"
        }
        void captureKeeper(const uint8_t *rdram, uint32_t rec, KeeperIntent &k)
        {
            const uint32_t b = ballBase(rdram);
#define AIAPI_INTENT(t, n, o, w) std::memcpy(&k.n, rdram + rec + (o), sizeof(t));
#define AIAPI_BALL_INTENT(t, n, o, w) std::memcpy(&k.n, rdram + b + (o), sizeof(t));
#include "ai_api_keeper_fields.h"
        }
        // the API's only write path for a keeper decision (any policy)
        void applyKeeper(uint8_t *rdram, uint32_t rec, const KeeperIntent &k)
        {
            const uint32_t b = ballBase(rdram);
#define AIAPI_INTENT(t, n, o, w) std::memcpy(rdram + rec + (o), &k.n, sizeof(t));
#define AIAPI_BALL_INTENT(t, n, o, w)                                                                                  \
    if (b)                                                                                                             \
        std::memcpy(rdram + b + (o), &k.n, sizeof(t));
#include "ai_api_keeper_fields.h"
        }
        int64_t gprLow64(const R5900Context *c, int r)
        {
            int64_t v;
            std::memcpy(&v, &c->r[r], 8);
            return v;
        }
        void setGprLow64(R5900Context *c, int r, int64_t v) { SET_GPR_U64(c, r, uint64_t(v)); }
        struct KeeperStats
        {
            uint64_t calls[int(KeeperAsk::Count)] = {}, routed = 0, bytesUndone = 0, conflicts = 0, uncoveredCalls = 0, uncoveredBytes = 0,
                                                  changed = 0, retChanged = 0, alt = 0, outside = 0, altSetPiece = 0;
            std::map<uint32_t, uint64_t> uncovered;
        } g_kst;
        std::vector<uint8_t> g_kmemBytes;
        bool g_keeperVerbs = false;
        void keeperVerbsReexpress(KeeperAsk ask, const KeeperIntent &pre, KeeperIntent &decided);

        // PES6_AIAPI_CAT also catalogues the keeper's decisions: one K line per routed keeper call with the fields it changed
        void keeperCat(const uint8_t *rdram, uint64_t vb, uint32_t self, KeeperAsk ask, const KeeperIntent &pre, const KeeperIntent &post)
        {
            catTick(rdram, vb);
            std::string s;
            char t[96];
            auto fld = [&](const char *n, auto a, auto b) {
                if (std::memcmp(&a, &b, sizeof(a)) == 0)
                    return;
                if constexpr (std::is_same_v<decltype(a), float>)
                    std::snprintf(t, sizeof(t), " %s=%.1f>%.1f", n, a, b);
                else
                    std::snprintf(t, sizeof(t), " %s=%lld>%lld", n, (long long)a, (long long)b);
                s += t;
            };
#define AIAPI_INTENT(ty, n, o, w) fld(#n, pre.n, post.n);
#define AIAPI_BALL_INTENT(ty, n, o, w) fld(#n, pre.n, post.n);
#include "ai_api_keeper_fields.h"
            fld("ret", pre.ret, post.ret);
            float x, z;
            std::memcpy(&x, rdram + self + 0xE0u, 4);
            std::memcpy(&z, rdram + self + 0xE8u, 4);
            uint16_t hd, h10c;
            std::memcpy(&hd, rdram + self + 0x26u, 2);
            std::memcpy(&h10c, rdram + self + 0x10Cu, 2);
            std::fprintf(g_cat, "K %llu id%u ask%d fn%X q%u c%u a%d sp%u pos%.0f,%.0f hd%u f%u%s\n", (unsigned long long)vb, rdram[self], int(ask),
                         g_w[g_call.w].addr, rdram[self + 0x4Au], rdram[self + 0x16u], int(int16_t(rdram[self + 0x18u] | rdram[self + 0x19u] << 8)),
                         rdram[0x00591F24u], x, z, hd, h10c, s.c_str());
        }
        // one routed call of a decision layer other than 0x96F290 (the keeper's, the restart takers'): the original ran;
        // its outputs are captured, every byte it changed is undone, the policy answers through the API and the API
        // applies the answer and the layer's other declared outputs
        template <class T, class Cap, class App, class Dec>
        void routeLayer(const Boundary &B, KeeperStats &st, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, Cap cap, App app, Dec dec)
        {
            const uint32_t self = g_call.a0 & (kRam - 1u);
            if (!isRecord(self) || (self - kPlayers) % kPlayerSize != 0u)
                return;
            T decided{};
            cap(rdram, self, decided);
            decided.ret = gprLow64(ctx, 2);
            g_kmemBytes.clear();
            forMemory(B, rdram, [&](uint32_t a) { g_kmemBytes.push_back(rdram[a]); }, self);
            bool unc = false;
            uint8_t *spr = rt->memory().getScratchpad();
            for (const Byte &b : g_written)
            {
                const bool spad = (b.addr & 0x70000000u) != 0u;
                const uint8_t m = spad ? g_sprMark[b.addr & (kSpr - 1u)] : g_mark[b.addr];
                if (m & 4u)
                {
                    ++st.conflicts;
                    continue;
                }
                if (!covered(B, rdram, b.addr, self))
                {
                    unc = true;
                    ++st.uncoveredBytes;
                    ++st.uncovered[isRecord(b.addr) ? 0x80000000u | ((b.addr - kPlayers) % kPlayerSize) : b.addr];
                }
                (spad ? spr[b.addr & (kSpr - 1u)] : rdram[b.addr]) = b.undo;
                ++st.bytesUndone;
            }
            st.uncoveredCalls += unc;
            T out{};
            cap(rdram, self, out);
            out.ret = decided.ret;
            const T pre = out;
            dec(self, pre, decided, out);
            if (std::memcmp(&pre, &out, sizeof(T)) != 0)
                ++st.changed;
            app(rdram, self, out);
            setGprLow64(ctx, 2, out.ret);
            size_t k = 0;
            forMemory(B, rdram, [&](uint32_t a) { rdram[a] = g_kmemBytes[k++]; }, self);
            ++st.routed;
        }
        void routeKeeper(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, KeeperAsk ask)
        {
            ++g_kst.calls[int(ask)];
            routeLayer<KeeperIntent>(g_bKeeper, g_kst, rdram, ctx, rt, captureKeeper, applyKeeper,
                                     [&](uint32_t self, const KeeperIntent &pre, KeeperIntent &decided, KeeperIntent &out) {
                                         const uint8_t team = rdram[self + 0x12u] & 1u;
                                         if (g_cat)
                                             keeperCat(rdram, rt->eeScheduler().currentVSyncTick(), self, ask, pre, decided);
                                         if (g_keeperVerbs)
                                             keeperVerbsReexpress(ask, pre, decided);
                                         g_reference.setCapturedKeeper(decided);
                                         Observation obs;
                                         observe(rdram, obs);
                                         g_policy[team]->decideKeeper(obs, team, ask, out);
                                     });
        }
        KeeperStats g_rst;
        uint64_t g_rcalls[int(RestartAsk::Count)] = {};
        void restartCat(const uint8_t *rdram, uint64_t vb, uint32_t self, RestartAsk ask, const RestartIntent &pre, const RestartIntent &post);
        bool g_restartVerbs = false;
        void restartVerbsReexpress(RestartAsk ask, const RestartIntent &pre, RestartIntent &decided);
        void routeRestart(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, RestartAsk ask)
        {
            ++g_rcalls[int(ask)];
            routeLayer<RestartIntent>(g_bRestart, g_rst, rdram, ctx, rt, captureRestart, applyRestart,
                                      [&](uint32_t self, const RestartIntent &pre, RestartIntent &decided, RestartIntent &out) {
                                          const uint8_t team = rdram[self + 0x12u] & 1u;
                                          if (g_cat)
                                              restartCat(rdram, rt->eeScheduler().currentVSyncTick(), self, ask, pre, decided);
                                          if (g_restartVerbs)
                                              restartVerbsReexpress(ask, pre, decided);
                                          g_reference.setCapturedRestart(decided);
                                          Observation obs;
                                          observe(rdram, obs);
                                          g_policy[team]->decideRestart(obs, team, rdram[self + 0x11u], ask, out);
                                      });
        }
        void restartReport()
        {
            std::fprintf(stderr,
                         "[aiapi:restart] calls throw-in %llu goal kick %llu placed aim %llu first-time %llu set-piece code %llu, routed %llu, bytes undone "
                         "%llu, intents that changed the record %llu, conflicts %llu, calls with bytes outside the boundary %llu (bytes %llu); "
                         "alternative-policy answers %llu\n",
                         (unsigned long long)g_rcalls[0], (unsigned long long)g_rcalls[1], (unsigned long long)g_rcalls[2], (unsigned long long)g_rcalls[3],
                         (unsigned long long)g_rcalls[4], (unsigned long long)g_rst.routed, (unsigned long long)g_rst.bytesUndone,
                         (unsigned long long)g_rst.changed, (unsigned long long)g_rst.conflicts, (unsigned long long)g_rst.uncoveredCalls,
                         (unsigned long long)g_rst.uncoveredBytes, (unsigned long long)g_rst.alt);
            for (const auto &[a, n] : g_rst.uncovered)
                if (a & 0x80000000u)
                    std::fprintf(stderr, "[aiapi:restart] outside the boundary: record +0x%03X calls %llu\n", a & 0xFFFu, (unsigned long long)n);
                else
                    std::fprintf(stderr, "[aiapi:restart] outside the boundary: 0x%08X calls %llu\n", a, (unsigned long long)n);
        }
        void keeperReport()
        {
            std::fprintf(stderr,
                         "[aiapi:keeper] action choosers (0x9DFF20 executed, AI_API.md §13): hands %llu dive %llu claim %llu save %llu\n",
                         (unsigned long long)g_kst.calls[int(KeeperAsk::Hands)], (unsigned long long)g_kst.calls[int(KeeperAsk::Dive)],
                         (unsigned long long)g_kst.calls[int(KeeperAsk::Claim)], (unsigned long long)g_kst.calls[int(KeeperAsk::Save)]);
            std::fprintf(stderr,
                         "[aiapi:keeper] calls stance %llu react %llu point %llu action %llu, routed %llu, bytes undone %llu, intents that changed "
                         "the record %llu, conflicts %llu, calls with bytes outside the boundary %llu (bytes %llu); alternative-policy answers %llu\n",
                         (unsigned long long)g_kst.calls[0], (unsigned long long)g_kst.calls[1], (unsigned long long)g_kst.calls[2],
                         (unsigned long long)g_kst.calls[3], (unsigned long long)g_kst.routed, (unsigned long long)g_kst.bytesUndone,
                         (unsigned long long)g_kst.changed, (unsigned long long)g_kst.conflicts, (unsigned long long)g_kst.uncoveredCalls,
                         (unsigned long long)g_kst.uncoveredBytes, (unsigned long long)g_kst.alt);
            for (const auto &[a, n] : g_kst.uncovered)
                if (a & 0x80000000u)
                    std::fprintf(stderr, "[aiapi:keeper] outside the boundary: record +0x%03X calls %llu\n", a & 0xFFFu, (unsigned long long)n);
                else
                    std::fprintf(stderr, "[aiapi:keeper] outside the boundary: 0x%08X calls %llu\n", a, (unsigned long long)n);
        }

        // ------------------------------------------------------------------------------------------- the teams' policies
        // PES6_AIAPI_TEAMS=<home>:<away> (ref mode), each: ref (the game's AI through the API, the default), game (the
        // game's AI untouched, no capture), simple (SimplePolicy: the original decision code does not run at all)
        enum class TeamKind
        {
            Ref,
            Game,
            Alt,
        };
        TeamKind g_teamKind[2] = {TeamKind::Ref, TeamKind::Ref};
        std::unique_ptr<Policy> g_alt[2];

        struct AltStats
        {
            uint64_t asked[23] = {}, decides = 0, applied = 0, touches[2] = {}, kept[2] = {}, restartCalls = 0, holderAsked = 0, holderTicks = 0, padAsked = 0, padHolder = 0;
            uint8_t lastTouch = 0;
        } g_altSt;
        uint32_t g_lastAsk[2] = {0, 0};

        // PES6_AIAPI_VS=<policy> (AI_API.md §15): "the CPU opponent is our policy". Every tick the teams with a human pad
        // (a pad cursor 0x592800 in use whose team +1 is the team, GAME_PLAYERS.md; or the pad path 0x99E470 asked for
        // one of its players in the last 50 ticks) are left to the game untouched; the others are driven by the policy.
        bool g_vs = false;
        uint64_t g_vsVb = ~0ull, g_padSeenVb[2] = {0, 0};
        bool g_padSeen[2] = {false, false};
        uint64_t g_vsTicks[2][2] = {}; // [team][0 = the game (human), 1 = the policy]
        uint64_t g_vsSwitches = 0;
        void vsRefresh(const uint8_t *rdram, uint64_t vb)
        {
            if (!g_vs || vb == g_vsVb)
                return;
            g_vsVb = vb;
            bool human[2] = {false, false};
            for (uint32_t c = 0; c < 8u; ++c)
            {
                const uint32_t e = 0x00592800u + c * 0x28u;
                if (rdram[e] != 0xFFu)
                    human[rdram[e + 1u] & 1u] = true;
            }
            for (int t = 0; t < 2; ++t)
            {
                if (g_padSeen[t] && vb <= g_padSeenVb[t] + 50u)
                    human[t] = true;
                const TeamKind k = human[t] ? TeamKind::Game : TeamKind::Alt;
                if (k != g_teamKind[t])
                {
                    g_teamKind[t] = k;
                    if (++g_vsSwitches <= 64u)
                        std::fprintf(stderr, "[aiapi:vs] vb %llu: team %d (+0x12) %s\n", (unsigned long long)vb, t,
                                     human[t] ? "has a human pad: the game's own control" : "has no human pad: driven by the policy");
                }
                ++g_vsTicks[t][human[t] ? 0 : 1];
            }
            if (vb % 3000u == 0u) // (a progress line for the app's log)
                std::fprintf(stderr, "[aiapi:vs] vb %llu: policy ticks team 0 %llu team 1 %llu; team decisions %llu, keeper answers %llu, restart answers %llu\n",
                             (unsigned long long)vb, (unsigned long long)g_vsTicks[0][1], (unsigned long long)g_vsTicks[1][1],
                             (unsigned long long)g_altSt.decides, (unsigned long long)g_kst.alt, (unsigned long long)g_rst.alt);
        }
        uint64_t g_lastVb[2] = {~0ull, ~0ull};
        Intent g_altOut[2][11];
        uint64_t g_traceEvery = 0, g_nextTrace = 0;

        void altTrace(const uint8_t *rdram, int team, uint64_t vb)
        {
            std::string line;
            char b[96];
            for (uint32_t i = 0; i < 11u; ++i)
            {
                const uint32_t rec = memberRec(rdram, team, i);
                if (!rec)
                    continue;
                float x, z;
                std::memcpy(&x, rdram + rec + 0xE0u, 4);
                std::memcpy(&z, rdram + rec + 0xE8u, 4);
                std::snprintf(b, sizeof(b), " %u:(%.0f,%.0f)->(%.0f,%.0f)c%u", rdram[rec], x, z, g_altOut[team][i].aimX,
                              g_altOut[team][i].aimZ, rdram[rec + 0x16u]);
                line += b;
            }
            uint32_t ball = 0;
            float bp[3] = {};
            std::memcpy(&ball, rdram + 0x003E7574u, 4);
            ball &= kRam - 1u;
            if (ball)
                std::memcpy(bp, rdram + ball + 0x10u, sizeof(bp));
            std::fprintf(stderr, "[aiapi:alt] vb%llu team %d sp%u ball (%.0f,%.0f,%.0f) st%u feet %u goals %d-%d%s\n", (unsigned long long)vb, team,
                         rdram[0x00591F24u], bp[0], bp[1], bp[2], ball ? rdram[ball + 0x62u] : 0u, rdram[0x00591E4Cu],
                         int(int16_t(rdram[0x00CCBD04u] | rdram[0x00CCBD05u] << 8)), int(int16_t(rdram[0x00CCBD08u] | rdram[0x00CCBD09u] << 8)),
                         line.c_str());
            dumpIntent(stderr, rdram, rdram[0x00591E4Cu], "[aiapi:alt] holder", vb);
        }

        // a call of 0x96F290 for a team that is not routed through the reference policy: true = handled here
        // pad = the call is the pad path 0x99E470 of a player under a pad's cursor (docs/AI_API.md §12): for an alternative
        // team the policy answers instead of the pad, through the commands both paths share (+0xB0/+0xB4/+0xB8)
        bool routeOutside(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, Watched &W, bool pad = false)
        {
            const uint32_t p = GPR_U32(ctx, 4) & (kRam - 1u);
            if (!isRecord(p) || (p - kPlayers) % kPlayerSize != 0u)
                return false;
            const int team = rdram[p + 0x12u] & 1;
            if (g_teamKind[team] == TeamKind::Ref)
                return false;
            if (!pad)
                matchStats(rdram, rt->eeScheduler().currentVSyncTick());
            if (g_teamKind[team] == TeamKind::Game)
            {
                W.orig(rdram, ctx, rt);
                return true;
            }
            // an alternative policy: the original decision code does not run (in open play; the restarts, 0x591F24 != 0,
            // stay with the game's AI: the set-piece pair and the taker are the next step, docs/AI_API.md §7)
            const uint32_t id = rdram[p];
            if (id < 1u || id > 22u)
                return false;
            if (rdram[0x00591F24u] != 0u)
                ++g_altSt.restartCalls; // (a restart: the policy decides as in open play, docs/AI_API.md §10.4)
            const uint32_t idx = rdram[p + 0x11u];
            if (idx >= 11u)
                return false;
            const uint64_t vb = rt->eeScheduler().currentVSyncTick();
            if (vb != g_lastVb[team] || id <= g_lastAsk[team]) // the first ask of the team in this tick: decide all 11
            {
                Observation obs;
                observe(rdram, obs);
                for (uint32_t i = 0; i < 11u; ++i)
                    if (const uint32_t r = memberRec(rdram, team, i))
                        captureIntent(rdram, r, g_altOut[team][i]);
                g_alt[team]->decide(obs, team, 0x7FFu, g_altOut[team]);
                if (obs.match.lastTouch != g_altSt.lastTouch && obs.match.lastTouch >= 1u && obs.match.lastTouch <= 22u)
                {
                    const uint32_t t = obs.player[obs.match.lastTouch].team & 1u;
                    ++g_altSt.touches[t];
                    if (g_altSt.lastTouch >= 1u && g_altSt.lastTouch <= 22u && (obs.player[g_altSt.lastTouch].team & 1u) == t)
                        ++g_altSt.kept[t]; // the ball went from one team-mate to another (a pass, or a loose ball won back)
                }
                g_altSt.lastTouch = obs.match.lastTouch;
                ++g_altSt.decides;
                if (obs.match.feetOwner >= 1u && obs.match.feetOwner <= 22u && (obs.player[obs.match.feetOwner].team & 1u) == uint32_t(team))
                    ++g_altSt.holderTicks;
                if (g_traceEvery && vb >= g_nextTrace)
                {
                    altTrace(rdram, team, vb);
                    g_nextTrace = vb + g_traceEvery;
                }
            }
            g_lastVb[team] = vb;
            g_lastAsk[team] = id;
            applyIntent(rdram, p, g_altOut[team][idx]);
            if (pad)
            {
                // the pad path's class handlers move a player with the stick bits, not with the CPU's run-to point: off
                // the ball, the point becomes the stick (8 directions, none within ~0.6 m); the analogue sticks stay at 0
                uint32_t b = 0;
                std::memcpy(&b, rdram + p + 0xB0u, 4);
                if (!(b & verbs::kBtnDirs) && rdram[0x00591E4Cu] != id)
                {
                    float x, z;
                    std::memcpy(&x, rdram + p + 0xE0u, 4);
                    std::memcpy(&z, rdram + p + 0xE8u, 4);
                    const float dx = g_altOut[team][idx].aimX - x, dz = g_altOut[team][idx].aimZ - z;
                    if (dx * dx + dz * dz > 150.0f * 150.0f)
                        b |= verbs::dirBits(verbs::dirToward(dx, dz));
                    std::memcpy(rdram + p + 0xB0u, &b, 4);
                }
                std::memcpy(rdram + p + 0xB8u, &b, 4); // (+0xB8 = +0xB0, as the pad path and the CPU's mode 10 leave it)
                std::memset(rdram + p + 0xFCu, 0, 6);
                ++g_altSt.padAsked;
                if (rdram[0x00591E4Cu] == id)
                    ++g_altSt.padHolder;
            }
            if (rdram[0x00591E4Cu] == id)
                ++g_altSt.holderAsked;
            ++g_altSt.asked[id];
            ++g_altSt.applied;
            ctx->pc = GPR_U32(ctx, 31); // (returns at once: no cycles, no calls)
            return true;
        }
        // the set-piece code outside 0x96F290 for an alternative team (placeholder: the game's own code)
        bool altSetPiece(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, Watched &W, uint32_t p, int team)
        {
            (void)rt;
            Observation obs;
            observe(rdram, obs);
            RestartIntent out{};
            captureRestart(rdram, p, out);
            out.ret = 0;
            g_alt[team]->decideRestart(obs, team, rdram[p + 0x11u], restartAskOf(W.addr), out);
            applyRestart(rdram, p, out);
            setGprLow64(ctx, 2, out.ret);
            ++g_rst.alt;
            ++g_altSt.asked[rdram[p]];
            ctx->pc = GPR_U32(ctx, 31); // (returns at once)
            return true;
        }
        // an alternative team's keeper question or set-piece call: the original does not run, the policy answers through
        // the API (true = handled)
        bool altDecision(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt, Watched &W, uint32_t p, int team)
        {
            const KeeperAsk ask = keeperAskOf(W.addr);
            if (ask == KeeperAsk::Count)
            {
                // the set-piece code outside 0x96F290 (the restart classes' handlers): the policy's restart verbs
                return altSetPiece(rdram, ctx, rt, W, p, team);
            }
            Observation obs;
            observe(rdram, obs);
            KeeperIntent out{};
            captureKeeper(rdram, p, out);
            out.ret = 0;
            g_alt[team]->decideKeeper(obs, team, ask, out);
            applyKeeper(rdram, p, out);
            setGprLow64(ctx, 2, out.ret);
            ++g_kst.alt;
            ++g_altSt.asked[rdram[p]];
            ctx->pc = GPR_U32(ctx, 31); // (returns at once)
            return true;
        }
        void altReport()
        {
            if (g_vs)
                std::fprintf(stderr, "[aiapi:vs] ticks team 0: game %llu policy %llu; team 1: game %llu policy %llu; switches %llu\n",
                             (unsigned long long)g_vsTicks[0][0], (unsigned long long)g_vsTicks[0][1], (unsigned long long)g_vsTicks[1][0],
                             (unsigned long long)g_vsTicks[1][1], (unsigned long long)g_vsSwitches);
            std::fprintf(stderr, "[aiapi:alt] pad path answered by the policy %llu (with the ball %llu)\n", (unsigned long long)g_altSt.padAsked,
                         (unsigned long long)g_altSt.padHolder);
            std::fprintf(stderr, "[aiapi:alt] policy calls during restarts: %llu; "
                                 "ticks with the ball at a policy player's feet %llu, the holder asked %llu\n",
                         (unsigned long long)g_altSt.restartCalls, (unsigned long long)g_altSt.holderTicks,
                         (unsigned long long)g_altSt.holderAsked);
            std::string s;
            char b[32];
            for (int id = 1; id <= 22; ++id)
                if (g_altSt.asked[id])
                    std::snprintf(b, sizeof(b), " %d:%llu", id, (unsigned long long)g_altSt.asked[id]), s += b;
            std::fprintf(stderr, "[aiapi:alt] decides %llu, intents applied %llu; per player%s\n", (unsigned long long)g_altSt.decides,
                         (unsigned long long)g_altSt.applied, s.c_str());
            std::fprintf(stderr, "[aiapi:alt] new last-touch players seen at the policy's decisions: home %llu, away %llu; "
                                 "of which after a team-mate's touch: home %llu, away %llu\n",
                         (unsigned long long)g_altSt.touches[0], (unsigned long long)g_altSt.touches[1],
                         (unsigned long long)g_altSt.kept[0], (unsigned long long)g_altSt.kept[1]);
            for (int t = 0; t < 2; ++t)
                if (g_alt[t])
                {
                    char b[1024];
                    g_alt[t]->report(b, sizeof(b));
                    std::fprintf(stderr, "[aiapi:alt] team %d policy %s: %s\n", t, g_alt[t]->name(), b);
                }
        }

        // PES6_AIAPI_VERBS=1 also re-expresses the keeper's and the restart takers' answers through their verbs
        // (ai_api_keeper_verbs.h, ai_api_restart_verbs.h): the fields an answer owns are reset to the record, the
        // decoded verb is encoded again; anything the verb does not express becomes a difference
        struct LayerVerbStats
        {
            const char *tag = "";
            uint64_t calls = 0, differ = 0, kinds[8] = {}, printed = 0;
            std::map<std::string, uint64_t> differFields, bookkeeping;
        } g_kvst{"keeper"}, g_rvst{"restart"};
        template <class T>
        void compareReencoded(LayerVerbStats &st, const T &pre, const T &enc, const T &decided, const char *const *names, const size_t *offs,
                              const size_t *sizes, size_t n, int ask)
        {
            bool d = false;
            for (size_t i = 0; i < n; ++i)
            {
                const auto *a = reinterpret_cast<const uint8_t *>(&enc) + offs[i], *b = reinterpret_cast<const uint8_t *>(&decided) + offs[i];
                const auto *c = reinterpret_cast<const uint8_t *>(&pre) + offs[i];
                if (std::memcmp(a, b, sizes[i]) != 0)
                {
                    d = true, ++st.differFields[names[i]];
                    if (++st.printed <= 40)
                    {
                        long long va = 0, vb = 0, vc = 0;
                        std::memcpy(&va, a, sizes[i]), std::memcpy(&vb, b, sizes[i]), std::memcpy(&vc, c, sizes[i]);
                        std::fprintf(stderr, "[aiapi:verbs] %s ask %d differ: %s pre %llx decided %llx re-encoded %llx\n", st.tag, ask, names[i], vc, vb, va);
                    }
                }
                else if (std::memcmp(c, b, sizes[i]) != 0)
                    ++st.bookkeeping[names[i]]; // changed by the decision, carried (not owned by the verb) or encoded equal
            }
            st.differ += d;
        }
        void keeperVerbsReexpress(KeeperAsk ask, const KeeperIntent &pre, KeeperIntent &decided)
        {
            ++g_kvst.calls;
            KeeperIntent enc = decided;
#define X(n) enc.n = pre.n;
            switch (ask)
            {
            case KeeperAsk::Stance: AIAPI_KVERB_STANCE(X) break;
            case KeeperAsk::React: AIAPI_KVERB_REACT(X) break;
            case KeeperAsk::Point: AIAPI_KVERB_POINT(X) break;
            case KeeperAsk::Action:
            case KeeperAsk::Hands:
            case KeeperAsk::Dive:
            case KeeperAsk::Claim:
            case KeeperAsk::Save: AIAPI_KVERB_ACTION(X) break;
            default: break;
            }
#undef X
            const kverbs::KeeperVerb v = kverbs::decode(ask, pre, decided);
            ++g_kvst.kinds[kverbs::kindOf(v)];
            kverbs::encode(v, enc);
            static const char *const names[] = {
#define AIAPI_INTENT(t, n, o, w) #n,
#define AIAPI_BALL_INTENT(t, n, o, w) #n,
#include "ai_api_keeper_fields.h"
                "ret"};
            static const size_t offs[] = {
#define AIAPI_INTENT(t, n, o, w) offsetof(KeeperIntent, n),
#define AIAPI_BALL_INTENT(t, n, o, w) offsetof(KeeperIntent, n),
#include "ai_api_keeper_fields.h"
                offsetof(KeeperIntent, ret)};
            static const size_t sizes[] = {
#define AIAPI_INTENT(t, n, o, w) sizeof(t),
#define AIAPI_BALL_INTENT(t, n, o, w) sizeof(t),
#include "ai_api_keeper_fields.h"
                sizeof(int64_t)};
            compareReencoded(g_kvst, pre, enc, decided, names, offs, sizes, sizeof(sizes) / sizeof(sizes[0]), int(ask));
            decided = enc;
        }
        void restartVerbsReexpress(RestartAsk ask, const RestartIntent &pre, RestartIntent &decided)
        {
            ++g_rvst.calls;
            RestartIntent enc = decided;
#define X(n) enc.n = pre.n;
            AIAPI_RVERB_OWNED(X)
#undef X
            const rverbs::RestartVerb v = rverbs::decode(ask, pre, decided);
            ++g_rvst.kinds[unsigned(v.kind) & 7u];
            rverbs::encode(v, enc);
            static const char *const names[] = {
#define AIAPI_INTENT(t, n, o, w) #n,
#include "ai_api_restart_fields.h"
                "ret"};
            static const size_t offs[] = {
#define AIAPI_INTENT(t, n, o, w) offsetof(RestartIntent, n),
#include "ai_api_restart_fields.h"
                offsetof(RestartIntent, ret)};
            static const size_t sizes[] = {
#define AIAPI_INTENT(t, n, o, w) sizeof(t),
#include "ai_api_restart_fields.h"
                sizeof(int64_t)};
            compareReencoded(g_rvst, pre, enc, decided, names, offs, sizes, sizeof(sizes) / sizeof(sizes[0]), int(ask));
            decided = enc;
        }
        void layerVerbsReport(const char *tag, const LayerVerbStats &st, const char *const *kindNames, int nk)
        {
            std::string k, d, b;
            char t[64];
            for (int i = 0; i < nk; ++i)
                std::snprintf(t, sizeof(t), " %s %llu", kindNames[i], (unsigned long long)st.kinds[i]), k += t;
            for (const auto &[n, c] : st.differFields)
                std::snprintf(t, sizeof(t), " %s:%llu", n.c_str(), (unsigned long long)c), d += t;
            for (const auto &[n, c] : st.bookkeeping)
                std::snprintf(t, sizeof(t), " %s:%llu", n.c_str(), (unsigned long long)c), b += t;
            std::fprintf(stderr, "[aiapi:%s] calls re-expressed through the verbs %llu:%s; re-encoded different %llu%s%s; fields the decision changed that "
                                 "the verb carries or encodes equal:%s\n",
                         tag, (unsigned long long)st.calls, k.c_str(), (unsigned long long)st.differ, d.empty() ? "" : " in", d.c_str(), b.c_str());
        }
        void restartCat(const uint8_t *rdram, uint64_t vb, uint32_t self, RestartAsk ask, const RestartIntent &pre, const RestartIntent &post)
        {
            catTick(rdram, vb);
            std::string s;
            char t[96];
            auto fld = [&](const char *n, auto a, auto b) {
                if (std::memcmp(&a, &b, sizeof(a)) == 0)
                    return;
                std::snprintf(t, sizeof(t), " %s=%lld>%lld", n, (long long)a, (long long)b);
                s += t;
            };
#define AIAPI_INTENT(ty, n, o, w) fld(#n, pre.n, post.n);
#include "ai_api_restart_fields.h"
            fld("ret", pre.ret, post.ret);
            float x, z;
            std::memcpy(&x, rdram + self + 0xE0u, 4);
            std::memcpy(&z, rdram + self + 0xE8u, 4);
            std::fprintf(g_cat, "R %llu id%u ask%d fn%X c%u a%d dec%u sp%u pos%.0f,%.0f%s\n", (unsigned long long)vb, rdram[self], int(ask), g_w[g_call.w].addr,
                         rdram[self + 0x16u], int(int16_t(rdram[self + 0x18u] | rdram[self + 0x19u] << 8)), rdram[self + 0x1DDu], rdram[0x00591F24u], x, z,
                         s.c_str());
        }
        void refReport()
        {
            keeperReport();
            restartReport();
            if (g_keeperVerbs)
            {
                static const char *const kn[] = {"hold", "stance", "act", "react", "point", "no-action", "start-action", "stop-chain"};
                static const char *const rn[] = {"hold", "throw-in", "goal-kick", "placed-aim", "first-time", "set-piece"};
                layerVerbsReport("keeper-verbs", g_kvst, kn, 8);
                layerVerbsReport("restart-verbs", g_rvst, rn, 6);
            }
            altReport();
            matchReport();
            if (g_verbs)
                std::fprintf(stderr,
                             "[aiapi:verbs] on-ball calls %llu (of which first-time kicks %llu) re-expressed through the verbs: hold %llu, dribble %llu (sprint %llu), taps %llu, "
                             "pass %llu, through %llu, lofted %llu, shot %llu, run-to %llu; not expressible %llu, re-encoded Intent different %llu\n",
                             (unsigned long long)g_vst.onBall, (unsigned long long)g_vst.firstTime, (unsigned long long)g_vst.hold, (unsigned long long)g_vst.dribble,
                             (unsigned long long)g_vst.sprint, (unsigned long long)g_vst.taps, (unsigned long long)g_vst.kicks[1],
                             (unsigned long long)g_vst.kicks[2], (unsigned long long)g_vst.kicks[3], (unsigned long long)g_vst.kicks[4],
                             (unsigned long long)g_vst.runTo, (unsigned long long)g_vst.notExpressible, (unsigned long long)g_vst.differ);
            if (g_verbs)
                for (int t = 0; t < 2; ++t)
                    std::fprintf(stderr, "[aiapi:verbs] team %d kicks: pass %llu, through %llu, lofted %llu, shot %llu\n", t,
                                 (unsigned long long)g_vst.teamKicks[t][1], (unsigned long long)g_vst.teamKicks[t][2],
                                 (unsigned long long)g_vst.teamKicks[t][3], (unsigned long long)g_vst.teamKicks[t][4]);
            std::fprintf(stderr,
                         "[aiapi:ref] calls %llu routed %llu, bytes undone %llu, intents that changed the record %llu, conflicts %llu, "
                         "calls with bytes outside the boundary %llu (bytes %llu)\n",
                         (unsigned long long)g_ref.calls, (unsigned long long)g_ref.routed, (unsigned long long)g_ref.bytesUndone,
                         (unsigned long long)g_ref.intentChanged, (unsigned long long)g_ref.conflicts,
                         (unsigned long long)g_ref.uncoveredCalls, (unsigned long long)g_ref.uncoveredBytes);
            for (const auto &[v, n] : g_ref.buttons)
                std::fprintf(stderr, "[aiapi:ref] buttons 0x%08X calls %llu\n", v, (unsigned long long)n);
            for (const auto &[v, n] : g_ref.pressed)
                std::fprintf(stderr, "[aiapi:ref] pressed 0x%08X calls %llu\n", v, (unsigned long long)n);
            for (const auto &[a, n] : g_ref.uncovered)
                if (a & 0x80000000u)
                    std::fprintf(stderr, "[aiapi:ref] outside the boundary: record +0x%03X calls %llu\n", a & 0xFFFu, (unsigned long long)n);
                else
                    std::fprintf(stderr, "[aiapi:ref] outside the boundary: 0x%08X calls %llu\n", a, (unsigned long long)n);
        }

        void clearCall()
        {
            for (const Byte &b : g_written)
                if (b.addr & 0x70000000u)
                    g_sprMark[b.addr & (kSpr - 1u)] = 0;
                else
                    g_mark[b.addr] = 0;
            for (uint32_t a : g_foreign)
                g_mark[a] = 0;
            g_sprMark.fill(0);
            g_written.clear();
            g_foreign.clear();
            g_call = Call{};
        }

        void finishCall(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            endSegment(rdram, rt->memory().getScratchpad());
            Stats &st = g_w[g_call.w].st;
            if (st.minStack != 0xFFFFFFFFu)
                st.stackDeepest = std::max<uint64_t>(st.stackDeepest, (g_call.sp & (kRam - 1u)) - st.minStack), st.minStack = 0xFFFFFFFFu;
            if (g_mode == Mode::Map)
            {
                recordMap(rdram);
                st.ret[g_call.v0 & 0xFFu]++;
                const uint32_t p = g_call.a0 & (kRam - 1u);
                if (isRecord(p))
                    ++st.clsOut[rdram[p + 0x16u]], ++st.sideOut[rdram[p + 0x11u] == 0u ? 1 : 0]; // (1 = a keeper: squad slot 0)
            }
            else if (g_mode == Mode::Ref && g_w[g_call.w].addr == 0x0096F290u)
                routeThroughApi(rdram, rt);
            else if (g_mode == Mode::Ref && isSetPieceFn(g_w[g_call.w].addr))
                routeRestart(rdram, ctx, rt, restartAskOf(g_w[g_call.w].addr));
            else if (g_mode == Mode::Ref && keeperAskOf(g_w[g_call.w].addr) != KeeperAsk::Count)
                routeKeeper(rdram, ctx, rt, keeperAskOf(g_w[g_call.w].addr));
            clearCall();
        }

        // the wrapper of a watched function
        void enter(int w, uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            Watched &W = g_w[w];
            if (g_call.active)
            {
                ++W.st.nested;
                W.orig(rdram, ctx, rt);
                return;
            }
            if (g_vs)
                vsRefresh(rdram, rt->eeScheduler().currentVSyncTick());
            if (W.addr == 0x0096F290u && g_mode == Mode::Ref && routeOutside(rdram, ctx, rt, W))
                return;
            if (W.addr == 0x0099E470u && g_mode == Mode::Ref && g_vs)
            {
                // a human pad drives one of this team's players: the team is the game's (never answered by the policy)
                const uint32_t p = GPR_U32(ctx, 4) & (kRam - 1u);
                if (isRecord(p) && (p - kPlayers) % kPlayerSize == 0u)
                {
                    const int t = rdram[p + 0x12u] & 1;
                    g_padSeen[t] = true, g_padSeenVb[t] = rt->eeScheduler().currentVSyncTick();
                    if (g_teamKind[t] != TeamKind::Game)
                    {
                        g_teamKind[t] = TeamKind::Game;
                        if (++g_vsSwitches <= 64u)
                            std::fprintf(stderr, "[aiapi:vs] vb %llu: team %d (+0x12) pad path asked: the game's own control\n",
                                         (unsigned long long)g_padSeenVb[t], t);
                    }
                }
                W.orig(rdram, ctx, rt);
                return;
            }
            if (W.addr == 0x0099E470u && g_mode == Mode::Ref)
            {
                if (!routeOutside(rdram, ctx, rt, W, true))
                    W.orig(rdram, ctx, rt); // (the reference policy's teams: the pad itself, not measured)
                return;
            }
            bool light = W.light;
            if (g_mode == Mode::Ref && (keeperAskOf(W.addr) != KeeperAsk::Count || isSetPieceFn(W.addr)))
            {
                // the keeper's decision calls count only from its step 0x9E02F0 (ra inside it; 0x9DDCF0 also from
                // 0x9DFC70, nested); the set-piece code only outside 0x96F290 (inside, it passes through above)
                const uint32_t p = GPR_U32(ctx, 4) & (kRam - 1u), ra = GPR_U32(ctx, 31);
                const bool keeperFn = keeperAskOf(W.addr) != KeeperAsk::Count;
                // (the action choosers, §13: only from 0x9DFF20, which is then executed as it is)
                const bool chooser = keeperFn && keeperAskOf(W.addr) > KeeperAsk::Action;
                const bool fromStep = chooser ? (ra >= 0x009DFF20u && ra < 0x009E0200u) : (ra >= 0x009E02F0u && ra < 0x009E1BD0u);
                const bool ok = isRecord(p) && (p - kPlayers) % kPlayerSize == 0u && (!keeperFn || fromStep);
                const int team = ok ? rdram[p + 0x12u] & 1 : 0;
                if (!ok || g_teamKind[team] == TeamKind::Game)
                {
                    if (!ok)
                        ++g_kst.outside;
                    W.orig(rdram, ctx, rt);
                    return;
                }
                if (g_teamKind[team] == TeamKind::Alt && altDecision(rdram, ctx, rt, W, p, team))
                    return;
            }
            Stats &st = W.st;
            ++st.calls;
            g_call.active = true;
            g_call.light = light;
            g_call.w = w;
            g_call.ra = GPR_U32(ctx, 31);
            g_call.sp = spOf(ctx);
            g_call.a0 = GPR_U32(ctx, 4);
            const uint32_t p = g_call.a0 & (kRam - 1u);
            ++st.setPiece[rdram[0x00591F24u]];
            if (p >= kPlayers && p < kPlayers + kPlayerSize * kPlayerCount)
            {
                ++st.cls[rdram[p + 0x16u]];
                ++st.decision[rdram[p + 0x1DDu]];
                ++st.mode[rdram[p + 0x47u]];
                ++st.kmode[rdram[p + 0x4Au]];
            }
            if (g_mode != Mode::Reads && !g_call.light)
            {
                const uint8_t *spr = rt->memory().getScratchpad();
                std::memcpy(g_base.get(), rdram, kRam);
                std::memcpy(g_sprBase.get(), spr, kSpr);
            }
            W.orig(rdram, ctx, rt);
            if (ctx->pc == g_call.ra && spOf(ctx) == g_call.sp)
            {
                g_call.v0 = GPR_U32(ctx, 2);
                ++st.direct;
                finishCall(rdram, ctx, rt);
            }
            else
                onSchedulerReturn(rdram, ctx, rt);
        }
        template <int I>
        void slot(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            enter(I, rdram, ctx, rt);
        }
        template <int... I>
        constexpr std::array<Fn, sizeof...(I)> slots(std::integer_sequence<int, I...>)
        {
            return {&slot<I>...};
        }
        constexpr auto kSlots = slots(std::make_integer_sequence<int, kMaxWatch>{});

        // ------------------------------------------------------------------------------------------- report
        void printRanges(const char *fn, const char *kind, const std::unordered_map<uint32_t, uint64_t> &m)
        {
            std::map<uint32_t, uint64_t> s(m.begin(), m.end());
            auto it = s.begin();
            while (it != s.end())
            {
                const uint32_t lo = it->first;
                uint32_t hi = lo;
                uint64_t mx = it->second, mn = it->second;
                auto jt = std::next(it);
                while (jt != s.end() && jt->first <= hi + 4u) // (gaps of up to 3 bytes joined)
                {
                    hi = jt->first;
                    mx = std::max(mx, jt->second), mn = std::min(mn, jt->second);
                    ++jt;
                }
                std::fprintf(stderr, "[aiapi:map] %s %s 0x%08X..0x%08X (%u bytes) calls %llu..%llu\n", fn, kind, lo, hi,
                             hi - lo + 1u, (unsigned long long)mn, (unsigned long long)mx);
                it = jt;
            }
        }
        void printHist(const char *fn, const char *name, const std::array<uint64_t, 256> &h)
        {
            std::string s;
            char b[32];
            for (int i = 0; i < 256; ++i)
                if (h[i])
                    std::snprintf(b, sizeof(b), " %d:%llu", i, (unsigned long long)h[i]), s += b;
            std::fprintf(stderr, "[aiapi:map] %s %s%s\n", fn, name, s.c_str());
        }

        // ------------------------------------------------------------------------------------------- reads mode
        std::unordered_map<uint64_t, uint64_t> g_access; // guest pc<<40 | context<<32 | store<<31 | size code<<28 | addr
        int sizeCode(uint32_t n) { return n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : n == 8 ? 3 : 4; }
        void readsReport()
        {
            const char *path = std::getenv("PES6_AIAPI_OUT");
            FILE *f = path && *path ? std::fopen(path, "w") : stderr;
            if (!f)
                f = stderr;
            // a player record's bytes are reported by offset (all 23 records together): R+0xOFF
            std::map<std::tuple<uint32_t, int, int, int, uint32_t>, uint64_t> agg;
            for (const auto &[k, n] : g_access)
            {
                const uint32_t pc = uint32_t(k >> 40);
                const int ctxw = int((k >> 32) & 0xFFu), st = int((k >> 31) & 1u), sz = int((k >> 28) & 7u);
                uint32_t a = uint32_t(k & 0x0FFFFFFFu);
                if (isRecord(a))
                    a = 0x80000000u | ((a - kPlayers) % kPlayerSize);
                agg[{pc, ctxw, st, sz, a}] += n;
            }
            for (const auto &[k, n] : agg)
            {
                const auto &[pc, ctxw, st, sz, a] = k;
                const char *where = ctxw == 255 ? "out" : ctxw == 254 ? "stopped" : nullptr;
                char wb[16];
                if (!where)
                    std::snprintf(wb, sizeof(wb), "%X", g_w[ctxw].addr), where = wb;
                if (a & 0x80000000u)
                    std::fprintf(f, "[aiapi:reads] %X %s %s %d R+0x%03X %llu\n", pc, where, st ? "W" : "R", 1 << sz,
                                 a & 0xFFFu, (unsigned long long)n);
                else
                    std::fprintf(f, "[aiapi:reads] %X %s %s %d 0x%08X %llu\n", pc, where, st ? "W" : "R", 1 << sz, a,
                                 (unsigned long long)n);
            }
            if (f != stderr)
                std::fclose(f);
        }

        void censusReport();
        void finalReport()
        {
            if (g_cat)
                std::fflush(g_cat);
            if (g_mode == Mode::Ref)
                refReport();
            if (g_mode == Mode::Reads)
                readsReport();
            if (g_mode != Mode::Map)
                return;
            censusReport();
            for (int w = 0; w < g_nw; ++w)
            {
                const Watched &W = g_w[w];
                const Stats &st = W.st;
                char fn[16];
                std::snprintf(fn, sizeof(fn), "%X", W.addr);
                std::fprintf(stderr,
                             "[aiapi:map] %s calls %llu (whole %llu, after stops %llu; stops %llu), nested %llu, foreign bytes %llu, "
                             "conflicts %llu, deepest stack byte %llu below the entry sp%s\n",
                             fn, (unsigned long long)st.calls, (unsigned long long)st.direct, (unsigned long long)st.afterStops,
                             (unsigned long long)st.stops, (unsigned long long)st.nested, (unsigned long long)st.foreignBytes,
                             (unsigned long long)st.conflicts, (unsigned long long)st.stackDeepest, g_call.active ? " (one call still open)" : "");
                for (uint32_t o = 0; o < kPlayerSize; ++o)
                    if (st.own[o] || st.other[o])
                        std::fprintf(stderr, "[aiapi:map] %s player +0x%03X own %llu other %llu\n", fn, o,
                                     (unsigned long long)st.own[o], (unsigned long long)st.other[o]);
                printRanges(fn, "ram", st.ram);
                printRanges(fn, "spr", st.spr);
                printHist(fn, "setpiece", st.setPiece);
                printHist(fn, "class", st.cls);
                printHist(fn, "decision", st.decision);
                printHist(fn, "controller", st.mode);
                printHist(fn, "byte4A", st.kmode);
                printHist(fn, "ret", st.ret);
                printHist(fn, "classAfter", st.clsOut);
                printHist(fn, "keeperId", st.sideOut);
            }
        }

        // ------------------------------------------------------------------------------------------- call census
        // PES6_AIAPI_CENSUS=<lo>-<hi> (map mode): every table entry in [lo, hi) counts its dispatches inside a watched
        // call and outside (the dynamic call tree of the decision layer vs the rest)
        uint32_t g_censusLo = 0, g_censusHi = 0;
        std::unordered_map<uint32_t, Fn> g_censusOrig;
        std::unordered_map<uint32_t, std::array<uint64_t, 2>> g_census;
        void censusThunk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
        {
            const uint32_t a = ctx->pc;
            const auto it = g_censusOrig.find(a);
            if (it == g_censusOrig.end())
            {
                rt->requestStop();
                return;
            }
            ++g_census[a][g_call.active ? 0 : 1];
            it->second(rdram, ctx, rt);
        }
        void censusWrap()
        {
            if (!g_censusHi)
                return;
            for (uint32_t a = g_censusLo & ~3u; a < g_censusHi; a += 4u)
            {
                if (!inTable(a))
                    continue;
                Fn &e = slotOf(a);
                if (e != nullptr && e != &censusThunk)
                {
                    g_censusOrig[a] = e;
                    e = &censusThunk;
                }
            }
        }
        void censusReport()
        {
            std::map<uint32_t, std::array<uint64_t, 2>> s(g_census.begin(), g_census.end());
            for (const auto &[a, n] : s)
                std::fprintf(stderr, "[aiapi:census] %X in %llu out %llu\n", a, (unsigned long long)n[0], (unsigned long long)n[1]);
        }

        void hookAll()
        {
            censusWrap();
            for (int w = 0; w < g_nw; ++w)
            {
                Watched &W = g_w[w];
                if (!inTable(W.addr))
                    continue;
                Fn cur = slotOf(W.addr);
                if (cur && cur != kSlots[w])
                {
                    W.orig = cur;
                    slotOf(W.addr) = kSlots[w];
                }
            }
        }
    }

    // the trace build's entry points (ai_api_trace.h); in the normal build nobody calls them
    uint8_t g_traceBlocks[(32u << 20) / 256u / 8u];
    void traceAccess(uint32_t pc, uint32_t addr, uint32_t size, bool store)
    {
        if (g_mode != Mode::Reads)
            return;
        const uint64_t ctxw = g_call.active ? (g_call.stopped ? 254u : uint64_t(g_call.w)) : 255u;
        ++g_access[(uint64_t(pc & 0x00FFFFFFu) << 40) | (ctxw << 32) | (uint64_t(store) << 31) | (uint64_t(sizeCode(size)) << 28) | (addr & 0x01FFFFFFu)];
    }

    void install(PS2Runtime &runtime)
    {
        const char *m = std::getenv("PES6_AIAPI");
        const char *vs = std::getenv("PES6_AIAPI_VS");
        if ((!m || !*m || std::strcmp(m, "0") == 0) && vs && *vs && std::strcmp(vs, "0") != 0 && std::strcmp(vs, "game") != 0)
        {
            // the opponent switch (AI_API.md §15): the policy on every team without a human pad, decided each tick
            for (int team = 0; team < 2; ++team)
                if (!(g_alt[team] = makePolicy(vs)))
                {
                    std::fprintf(stderr, "[aiapi] PES6_AIAPI_VS=%s: unknown policy, the game's AI plays\n", vs);
                    return;
                }
            g_vs = true;
            g_mode = Mode::Ref;
            g_teamKind[0] = g_teamKind[1] = TeamKind::Game; // (until the first tick says otherwise)
            m = "ref";
            std::fprintf(stderr, "[aiapi] PES6_AIAPI_VS=%s: the teams without a human pad are driven by the policy\n", vs);
        }
        else if (!m || !*m || std::strcmp(m, "0") == 0)
            return;
        if (g_vs)
        {
            // (the opponent switch: ref mode with the teams set above; no reference team, nothing measured)
        }
        else if (std::strcmp(m, "map") == 0)
            g_mode = Mode::Map;
        else if (std::strcmp(m, "ref") == 0)
        {
            g_mode = Mode::Ref;
            const char *t = std::getenv("PES6_AIAPI_TEAMS");
            std::string list = t && *t ? t : "ref:ref";
            for (int team = 0; team < 2; ++team)
            {
                const size_t c = list.find(':');
                const std::string k = team == 0 ? list.substr(0, c) : (c == std::string::npos ? list : list.substr(c + 1));
                if (k == "game")
                    g_teamKind[team] = TeamKind::Game;
                else if (k != "ref")
                {
                    g_alt[team] = makePolicy(k.c_str());
                    if (g_alt[team])
                        g_teamKind[team] = TeamKind::Alt;
                    else
                        std::fprintf(stderr, "[aiapi] unknown policy %s: the reference policy drives team %d\n", k.c_str(), team);
                }
            }
            if (const char *e = std::getenv("PES6_AIAPI_LOG"))
                g_traceEvery = std::strtoull(e, nullptr, 10);
            if (const char *e = std::getenv("PES6_AIAPI_VERBS"); e && *e && std::strcmp(e, "0") != 0)
                g_verbs = g_keeperVerbs = g_restartVerbs = true;
            if (const char *e = std::getenv("PES6_AIAPI_CAT"); e && *e)
                g_cat = std::fopen(e, "w");
        }
        else if (std::strcmp(m, "reads") == 0)
        {
            g_mode = Mode::Reads;
            const char *r = std::getenv("PES6_AIAPI_RANGES");
            std::string list = r && *r ? r : "58e5b0-591a30,591b00-592980,592980-59fb80,5a0b90-5a2000,cb5200-cb5c00,ccbd00-ccbd20,390e00-397000,376a98-376aa8,3ea770-3ea780";
            size_t pos = 0;
            while (pos < list.size())
            {
                const size_t c = list.find(',', pos);
                unsigned lo = 0, hi = 0;
                if (std::sscanf(list.substr(pos, c == std::string::npos ? std::string::npos : c - pos).c_str(), "%x-%x", &lo, &hi) == 2)
                    for (uint32_t a = lo & ~0xFFu; a < hi && a < kRam; a += 256u)
                        g_traceBlocks[a >> 11] |= uint8_t(1u << ((a >> 8) & 7u));
                if (c == std::string::npos)
                    break;
                pos = c + 1;
            }
        }
        else
        {
            std::fprintf(stderr, "[aiapi] unknown PES6_AIAPI=%s (map, ref, reads)\n", m);
            return;
        }
        g_rt = &runtime;
        const char *f = std::getenv("PES6_AIAPI_FNS");
        std::string list = f && *f ? f : (g_mode == Mode::Ref ? "96f290,9bfeb0,9ddcf0,9df1f0,9dfc70,c567f0,c51660,c3c0d0,c443e0,c4e110,bef810,bf14f0,bf1590,961ab0,953400,944a50,949160,99e470" : "96f290");
        size_t pos = 0;
        while (pos <= list.size() && g_nw < kMaxWatch)
        {
            const size_t c = list.find(',', pos);
            const std::string item = list.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
            const bool lightItem = !item.empty() && item[0] == '~';
            const uint32_t a = uint32_t(std::strtoul(item.c_str() + (lightItem ? 1 : 0), nullptr, 16));
            if (a)
                g_w[g_nw].light = lightItem, g_w[g_nw++].addr = a;
            if (c == std::string::npos)
                break;
            pos = c + 1;
        }
        if (const char *c = std::getenv("PES6_AIAPI_CENSUS"))
            std::sscanf(c, "%x-%x", &g_censusLo, &g_censusHi);
        buildBoundary();
        g_base.reset(new uint8_t[kRam]);
        g_stop.reset(new uint8_t[kRam]);
        g_sprBase.reset(new uint8_t[kSpr]);
        g_sprStop.reset(new uint8_t[kSpr]);
        g_mark.reset(new uint8_t[kRam]());
        std::fprintf(stderr, "[aiapi] mode %s, %d watched functions\n", m, g_nw);
        std::atexit(finalReport);
    }

    void onImageActivated(PS2Runtime &runtime, const char *image)
    {
        (void)runtime;
        if (g_mode == Mode::Off || std::strcmp(image, "game") != 0)
            return;
        hookAll();
    }
}
