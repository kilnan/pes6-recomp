// Match overlay, third group (docs/REWRITE.md): the match-event countdowns, the bearing between two points, the random
// draw below n, and the "last toucher is an opponent" test. Hex offsets as in the generated code; the footprint of
// each rewrite (stack, result, scratch registers with their upper halves, HI/LO, cycles) follows the original.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The frame of a function that calls others: ra at sp+raOffset, the saved s-registers 16 bytes apart below it
        // (s0 at the lowest one, like the generated prologue's sq), sp lowered by size. Nothing is restored before the
        // return, so a stop in the middle leaves the frame live for the original to finish.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            // the epilogue: ra and the saved registers back, sp raised, return to jrPc's caller (pc = ra)
            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // trunc.w.s then mfc1: the integer goes to the FPU register's bits and to the GPR (sign-extended)
        void truncate(Regs r, int dst, int fp, float value)
        {
            const int32_t n = ps2::truncToInt(value);
            r.c->f[fp] = std::bit_cast<float>(n);
            r.s32(dst, uint32_t(n));
        }

        // The R5900's div: LO = quotient, HI = remainder, both sign-extended to 64 bits. A zero divisor gives the
        // emulator's values for the instruction (LO = 1 or -1 by the sign of the dividend, HI = the dividend).
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = dividend < 0 ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
            else if (divisor == -1 && dividend == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
            }
            else
            {
                c->lo = uint64_t(int64_t(dividend / divisor));
                c->hi = uint64_t(int64_t(dividend % divisor));
            }
        }

        // The calls of a resumable rewrite: the delay slot has run already (the caller sets it first); branch_pc is the
        // call site as the original records it. false = the callee or the scheduler stopped, return at once.
        struct Caller
        {
            R5900Context *c;
            Guest &g;
            bool operator()(uint32_t target, uint32_t site) const
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }
        };

        // ---------------------------------------------------------------------------------------------------------
        // 9B34C0. Pes6Math_PointBearing: the 16-bit heading from the point (x, z) = (f12, f13) to (f14, f15), as the
        // heading function 0x1CD6B0 of (-dz, dx) with dz = trunc(z2 - z1) and dx = trunc(x2 - x1), masked to 16 bits.
        // Leaf apart from the heading call: 16 bytes of frame (ra), the callee's frame below.
        // Footprint: f0 = trunc(dx), f1 = trunc(dz) (the integers' bits), v0 = dz before the call (the heading's
        // result after it), a0 = -dz, a1 = dx, ra restored, v0 = heading & 0xFFFF.
        // ---------------------------------------------------------------------------------------------------------
        Result pointBearing(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            Caller call{c, g};

            const float dz = ps2::sub(f[15], f[13]);
            const float dx = ps2::sub(f[14], f[12]);
            truncate(r, v0, 1, dz);       // f1 = trunc(dz), v0 = dz
            truncate(r, a1, 0, dx);       // f0 = trunc(dx), a1 = dx
            r.s32(a0, 0u - r.u32(v0));    // negu a0, v0: the heading takes -dz as its first argument

            if (!call(0x1CD6B0u, 0x9B34E0u)) return Result::Resumed;
            r.u64(v0, r(v0) & 0xFFFFu);   // andi v0, v0, 0xFFFF
            return frame.restoreAndReturn(0x9B34F0u);
        }

        // ---------------------------------------------------------------------------------------------------------
        // BBB8C0. Pes6Random_Below(n): a draw in 0 .. n-1 from the game's generator. The state word lives at gp-0x4BF8.
        // A draw is 0x151D80(1, 0x7FFF) masked to 16 bits; the state advances through 0x151FC0(1, state) before it and
        // 0x151FA0(1, ·) after it, and the new state is stored at once. The draw is then reduced: 0 for n = 0, the
        // remainder by n for n > 0, and for n < 0 the remainder of -draw by -n. Each of the three calls runs in the
        // guest, so the scratch registers they leave are their own.
        // Footprint: s0 = draw (16 bits), s1 = n, ra and s0/s1 restored, v0 = the result, v1 = -draw when n < 0 (the
        // only other register this function sets), LO/HI = the last division (not touched when n = 0).
        // Cycles: 3 calls (8 each) and, for n <= 0, one backward branch to the return label (32).
        // ---------------------------------------------------------------------------------------------------------
        Result randomBelow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            Caller call{c, g};
            const uint32_t stateWord = g.reg(gp) - 0x4BF8u;
            constexpr uint32_t kReturnLabel = 0xBBB910u;

            r.u64(s1, r(a0));                                  // n
            r.s32(a1, uint32_t(g.read<int32_t>(stateWord)));   // the current state
            r.s32(a0, 1);
            if (!call(0x151FC0u, 0xBBB8D8u)) return Result::Resumed;

            r.s32(a0, 1);
            r.s32(a1, 0x7FFF);
            if (!call(0x151D80u, 0xBBB8E4u)) return Result::Resumed;
            r.u64(s0, r(v0) & 0xFFFFu);                        // the draw

            r.s32(a0, 1);
            if (!call(0x151FA0u, 0xBBB8F0u)) return Result::Resumed;
            g.write<uint32_t>(stateWord, r.u32(v0));           // the new state (the store sits in the branch's delay slot)

            const int32_t n = int32_t(r.u32(s1));
            if (r(s1) == 0)
            {
                // no range: 0, then the common return through the backward branch
                r.u64(v0, 0);
                if (g.backEdge(kReturnLabel)) return Result::Resumed;
            }
            else if (n < 0)
            {
                // a negative range: the remainder of -draw by -n, taken from HI after the division
                r.s32(v1, 0u - r.u32(s0));                          // negu v1, s0
                r.s32(v0, 0u - r.u32(s1));                          // negu v0, s1
                divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
                r.u64(v0, c->hi);                                   // mfhi, in the delay slot of the jump back
                if (g.backEdge(kReturnLabel)) return Result::Resumed;
            }
            else
            {
                divide(c, int32_t(r.u32(s0)), n);
                r.u64(v0, c->hi);
            }
            return frame.restoreAndReturn(0xBBB93Cu);
        }

        // ---------------------------------------------------------------------------------------------------------
        // A09950. Pes6Match_LastTouchIsOpponent(player): 1 when nobody touched the ball last (0xFF in 0x591E19) or when
        // the last toucher (its player record is id % 23 in the match players table at 0x58E5B0, 0x240 bytes each)
        // plays on the other side from the player in a0; 0 when they are on the same side. Leaf, no frame.
        // Footprint: v0 = 1 or 0; v1 = the toucher id (none) or 576 * (id % 23); a0 = id % 23; a1 = the player's side
        // (only when a toucher exists); LO = id / 23, HI = id % 23.
        // ---------------------------------------------------------------------------------------------------------
        Result lastTouchIsOpponent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kLastTouchers = 0x591E19u; // u8[10], newest first
            constexpr uint32_t kPlayers = 0x58E5B0u;      // 0x240-byte records, index = id % 23
            constexpr uint32_t kSide = 0x13;              // the side byte of a player record

            const uint8_t toucher = g.read<uint8_t>(kLastTouchers);
            r.u64(v1, toucher);
            if (toucher == 0xFF)
            {
                r.s32(v0, 1); // nobody touched it: the test is true
                g.ret();
                return Result::Done;
            }

            r.u64(a1, g.read<uint8_t>(r.u32(a0) + kSide)); // the player's own side
            divide(c, int32_t(toucher), 23);
            r.u64(a0, c->hi);                              // the toucher's index in the table
            const uint32_t index = r.u32(a0);
            r.s32(v1, int32_t(((index << 3) + index) << 6)); // 576 * index: the record's offset
            const uint32_t record = kPlayers + r.u32(v1);
            r.u64(v0, g.read<uint8_t>(record + kSide));      // the toucher's side

            if (r(a1) != r(v0)) r.s32(v0, 1);
            else r.u64(v0, 0);
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------
        // C17220. Pes6Match_PollFormationChanges: the two formation countdowns, one per team, in ticks: home at
        // 0xCCAE00, away at 0xCCAE14. Each call takes one tick off the home countdown, then the away one; an expired
        // countdown is reloaded and the formation comparison (0xC168D0(countdown, team)) runs for its team. The reload
        // is 5000 times the match's ticks per second (0x591BE4), scaled by 0x10624DD3 / 2^38 (its high word >> 6), plus
        // the sign bit of the first product. The away countdown is always read after the home one is handled.
        // Footprint: 0x20 bytes of frame (s0 at sp, ra at sp+16), the countdown bytes; v0/v1/a0/a1 as the calls leave
        // them (a0 = the away address after the home part, v1 = the away countdown after its tick), LO/HI = the last
        // reload's product.
        // Cycles: a call (8) for each expired countdown; a backward branch (32) after the home call and after the away
        // call, each a checkpoint that resumes at its loop head.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kHomeCountdown = 0xCCAE00u;   // u8 ticks, team 0
        constexpr uint32_t kAwayCountdown = 0xCCAE14u;   // u8 ticks, team 1
        constexpr uint32_t kTicksPerSecond = 0x591BE4u;  // u8
        constexpr uint32_t kFormationCheck = 0xC168D0u;

        // One tick off a countdown byte. Leaves the new value sign-extended in v1; returns it.
        int32_t tickDown(Guest &g, Regs &r, uint32_t addr)
        {
            const uint8_t left = uint8_t(g.read<uint8_t>(addr) - 1);
            g.write<uint8_t>(addr, left);
            r.s32(v1, uint32_t(int32_t(int8_t(left))));
            return int8_t(left);
        }

        // The reload value; v0 = it, v1 = the sign bit of the product, LO/HI = the product's two words.
        uint8_t reloadTicks(Guest &g, Regs &r)
        {
            const int32_t ticks = int32_t(g.read<uint8_t>(kTicksPerSecond)) * 5000;
            const int64_t scaled = int64_t(int32_t(0x10624DD3)) * int64_t(ticks);
            r.c->lo = uint64_t(int64_t(int32_t(scaled)));
            r.c->hi = uint64_t(int64_t(int32_t(scaled >> 32)));
            const int32_t sign = int32_t(uint32_t(ticks) >> 31);
            const int32_t reload = int32_t(uint32_t(int32_t(scaled >> 32) >> 6) + uint32_t(sign));
            r.s32(v1, uint32_t(sign));
            r.s32(v0, uint32_t(reload));
            return uint8_t(reload);
        }

        Result pollFormationChanges(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            Caller call{c, g};
            r.s32(s0, kHomeCountdown);

            // Home team: one tick off. Expired: reload, store (in the call's delay slot), compare team 0.
            const bool homeExpired = tickDown(g, r, kHomeCountdown) <= 0;
            if (homeExpired)
            {
                const uint8_t reload = reloadTicks(g, r);
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                g.write<uint8_t>(kHomeCountdown, reload);
                if (!call(kFormationCheck, 0xC172ACu)) return Result::Resumed;
            }
            // Back from the call (or straight from the tick): the away countdown is loaded, then a checkpoint before
            // its tick when the home part ran.
            r.s32(v1, uint32_t(int32_t(int8_t(g.read<uint8_t>(kAwayCountdown)))));
            if (homeExpired && g.backEdge(0xC17254u)) return Result::Resumed;

            // Away team: one tick off; its address is in a0 (the delay slot of the test), then the reload if expired.
            const bool awayExpired = tickDown(g, r, kAwayCountdown) <= 0;
            r.s32(a0, kAwayCountdown);
            if (awayExpired)
            {
                const uint8_t reload = reloadTicks(g, r);
                r.s32(a1, 1);
                g.write<uint8_t>(kAwayCountdown, reload);
                if (!call(kFormationCheck, 0xC172F0u)) return Result::Resumed;
                if (g.backEdge(0xC1726Cu)) return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC17304u);
        }
    }

    void addS3Rewrites()
    {
        auto game = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s3", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        game("Pes6Match_PollFormationChanges", 0xC17220, pollFormationChanges);
        game("Pes6Math_PointBearing", 0x9B34C0, pointBearing, 1u << v0);
        game("Pes6Random_Below", 0xBBB8C0, randomBelow, 1u << v0);
        game("Pes6Match_LastTouchIsOpponent", 0xA09950, lastTouchIsOpponent, 1u << v0);
    }
}
