// Match overlay, batch m5: keeper clearance, tracked match events, nearest eligible pair, keeper position mode,
// free heading sector. Hex offsets. Register state is kept as the original leaves it at every scheduler stop
// (calls and backward branches) and at every return.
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
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // The caller has already executed the delay slot of the jal.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // div: LO = quotient, HI = remainder; division by zero leaves LO = +-1 and HI = the dividend.
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = uint64_t(int64_t(value));
                return;
            }
            if (divisor == -1 && value == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
                return;
            }
            c->lo = uint64_t(int64_t(value / divisor));
            c->hi = uint64_t(int64_t(value % divisor));
        }

        // trunc.w.s then mfc1: the integer bits stay in the float register and in the integer one.
        void truncate(Regs r, int dst, int fp, float value)
        {
            const int32_t n = ps2::truncToInt(value);
            r.c->f[fp] = std::bit_cast<float>(n);
            r.s32(dst, uint32_t(n));
        }

        constexpr uint32_t playerTable = 0x58E5B0, playerStride = 0x240;
        constexpr uint32_t ballCarrier = 0x591E4C;    // id of the player the ball is attached to, 0 = none
        constexpr uint32_t ballOwner = 0x591E18;      // id of the player owning the ball (0xFF = player 1)
        constexpr uint32_t trajectoryIndex = 0x5926F4; // index into the ball's predicted trajectory

        // 9D7ED0 helper: the player's heading scaled by the ball's predicted trajectory X, then compared with the
        // own-goal line (-13465). Leaves v0/v1/a0/a1/f0-f2/FCR31 as the original block does; true = below the line.
        bool projectedBelowGoalLine(Guest &g, Regs &r, uint32_t player)
        {
            auto &f = r.c->f;
            r.s32(v1, uint32_t(int32_t(g.read<int16_t>(player + 0x14))));
            r.u64(a0, g.read<uint8_t>(trajectoryIndex));
            r.s32(a1, g.read<uint32_t>(r.u32(gp) - 32252));
            f[2] = ps2::fromInt(int32_t(r.u32(v1)));
            r.s32(v0, 0xC6520000u);
            r.u64(v0, r(v0) | 0x6400);
            f[0] = std::bit_cast<float>(uint32_t(r(v0)));
            r.s32(v0, r.u32(a0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(a1));
            f[1] = g.read<float>(r.u32(v0) + 0x47C);
            f[1] = ps2::mul(f[2], f[1]);
            return r.compare(f[1] < f[0]);
        }

        // 9D7ED0. A player with the ball near his own goal line (projected X past -13465), with the carrier
        // flagged and no restricted action, hands the ball to the keeper: the keeper enters clearance action 65
        // (the player at the keeper slot gets action 24, or the ball is attached to him through 284E60).
        // Returns 1 when the clearance was started.
        Result tryKeeperClearance(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            const auto leave = [&] { return frame.restoreAndReturn(0x9D80F4); };
            const auto fail = [&] { r.u64(v0, 0); return leave(); };

            r.u64(a2, g.read<uint8_t>(ballCarrier));
            r.u64(s1, r(a0));
            if (!r(a2)) return fail();
            const uint32_t player = r.u32(s1);

            // Past the goal line: carry on; otherwise the carrier must be someone else than the ball's holder.
            if (!projectedBelowGoalLine(g, r, player))
            {
                r.u64(v1, g.read<uint8_t>(player));
                r.u64(v0, r(a2) & 0xFF);
                if (r(v1) == r(v0)) return fail();
            }

            r.u64(a0, r(s1));
            PES6_CALL(0xA09950, 0x9D7F48); // Pes6Player_IsActionRestricted-like gate on the player
            if (r(v0)) return fail();

            if (!projectedBelowGoalLine(g, r, player))
            {
                // Ball side test: the other end of the pitch must be reached by the pass angle (a0 = +0xA8).
                r.s32(a1, g.read<uint16_t>(r.u32(a1) + 0x58));
                r.u64(a0, g.read<uint16_t>(player + 0xA8));
                PES6_CALL(0x9B30B0, 0x9D8040);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r(v0) < 0x70);
                if (r(at)) return fail();
                PES6_BACK(0x9D8050, 0x9D7F98);
            }

            // Eligibility: dead ball counter / action range / no user control.
            r.u64(v0, g.read<uint16_t>(player + 0x30));
            if (!r(v0))
            {
                r.s32(v0, g.read<uint32_t>(player + 0x114));
                r.u64(at, r(v0) < 384);
                if (!r(at)) return fail();
            }
            r.s32(v0, g.read<uint32_t>(player + 0x114));
            r.u64(at, r(v0) < 512);
            if (!r(at)) return fail();
            r.u64(v0, g.read<uint8_t>(player + 0x4C));
            if (r(v0)) return fail();

            // The other player of the pair: carrier id modulo 23 (id 255 means 1); his slot is 0x240 bytes wide.
            r.s32(v0, 0x590000);
            r.u64(v1, 0xFF);
            r.u64(a0, g.read<uint8_t>(ballCarrier));
            if (r(a0) == r(v1))
                r.s32(a0, 1);
            else
            {
                r.s32(v0, 23);
                divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
                r.u64(a0, c->hi);
            }
            r.s32(v0, r.u32(a0) << 3);
            r.s32(v1, 0x590000);
            r.s32(a0, r.u32(v0) + r.u32(a0));
            r.s32(v1, r.u32(v1) - 6736);
            r.s32(a0, r.u32(a0) << 6);
            r.s32(v0, 0x60000);
            r.s32(s0, r.u32(v1) + r.u32(a0));
            r.u64(v0, r(v0) | 0x4000);
            const uint32_t keeper = r.u32(s0);
            r.u64(v1, g.read<uint8_t>(keeper));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v1, r.u32(v1) + player);
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 0x158)); // distance to that player
            r.u64(v0, r(v1) < r(v0));

            enum class Tail { Done, Plain, Linked };
            Tail tail = Tail::Done;
            uint32_t backSite = 0, backHead = 0;
            if (r(v0))
            {
                // Close enough: the keeper must not be restricted.
                r.u64(a0, r(s0));
                PES6_CALL(0xA1B4A0, 0x9D8060);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                {
                    tail = Tail::Plain;
                    backSite = 0x9D806C; backHead = 0x9D802C;
                }
                else
                {
                    // The keeper takes the clearance: action 24 / state 7 and the ball height byte.
                    r.u64(v1, 24);
                    r.u64(v0, 7);
                    g.write<uint8_t>(keeper + 0x16, uint8_t(r(v1)));
                    r.s32(v1, 0x590000);
                    g.write<uint16_t>(keeper + 0x18, uint16_t(r(v0)));
                    r.u64(v1, g.read<uint8_t>(0x5926EC));
                    r.s32(v0, 0x590000);
                    r.u64(v0, g.read<uint8_t>(ballOwner));
                    g.write<uint8_t>(keeper + 0x62, uint8_t(r(v1)));
                    r.u64(v1, g.read<uint8_t>(keeper));
                    if (r(v1) == r(v0))
                    {
                        // The keeper owns the ball: attach it to him (284E60) and re-sync the other player.
                        r.s32(v0, g.read<uint32_t>(keeper + 0x1C));
                        r.u64(a0, r(s0));
                        r.u64(a1, g.read<uint16_t>(keeper + 0x26));
                        r.u64(a3, 0);
                        r.s32(a2, r.u32(v0) + 0x400);
                        PES6_CALL(0x284E60, 0x9D80D0);
                        r.u64(a0, r(s1));
                        PES6_CALL(0x994EF0, 0x9D80D8);
                        tail = Tail::Plain;
                        backSite = 0x9D80E0; backHead = 0x9D802C;
                    }
                    else
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v0, g.read<uint8_t>(ballCarrier));
                        if (r(v1) != r(v0))
                        {
                            tail = Tail::Plain;
                            backSite = 0x9D80AC; backHead = 0x9D802C;
                        }
                        else
                        {
                            PES6_CALL(0xAB3390, 0x9D80B4);
                            r.u64(v1, 65);
                            tail = Tail::Linked;
                            backSite = 0x9D80BC; backHead = 0x9D8030;
                        }
                    }
                }
                PES6_BACK(backSite, backHead);
            }

            // Hand the ball to the keeper: clearance action 65, sub-state cleared.
            if (tail != Tail::Linked)
                r.u64(v1, 65);
            r.u64(v0, 1);
            g.write<uint8_t>(player + 0x16, uint8_t(r(v1)));
            g.write<uint16_t>(player + 0x18, 0);
            return leave();
        }

        constexpr uint32_t eventTracker = 0xCCAD60; // +0 u16 ticks since the last event, +2 u8 last kind key, +3 u8 last code

        // C13F20. Turns a raw match event (a0: record whose payload starts at +4) into a compact 32-byte record at
        // a1 (player slot, pitch position, event bytes). Events that repeat the previous one within 4 ticks are
        // dropped; the tracker at CCAD60 remembers the last code and a periodic counter. Returns the event kind
        // found by C14150 (or 17 when a record was built, 255 when the tracker was reset, 0 for a duplicate).
        Result buildTrackedEvent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s4, r(a1));
            r.u64(s3, 0);
            r.s32(s1, 0xCCAD60);
            r.u64(s0, r(a0));
            r.s32(s2, r.u32(s0) + 4);
            r.u64(v0, uint64_t(g.read<uint8_t>(r.u32(a0) + 0xA)) << 59 >> 62); // bits 3..4 of the flag byte
            const uint32_t event = r.u32(s2);   // payload of the raw record
            const uint32_t tracker = r.u32(s1);

            bool build = false;   // true: a record is built for this event

            if (!r(v0) && r(s4))
            {
                PES6_CALL(0x996180, 0xC13F6C);
                r.u64(v1, r(v0) & 0xFF);
                r.u64(v0, 1);
                bool resync = false;
                if (r(v1) == r(v0))
                {
                    // The tracked event is the same code and player as the last one, within 4 ticks: a duplicate.
                    r.u64(v1, g.read<uint8_t>(tracker + 3));
                    r.s32(v0, g.read<uint32_t>(event));
                    r.s32(a0, r.u32(s0) + 68);
                    if (r(v1) != r(v0))
                        resync = true;
                    else
                    {
                        r.u64(v1, g.read<uint8_t>(r.u32(a0) + 4));
                        r.u64(v0, g.read<uint8_t>(event + 4));
                        if (r(v1) != r(v0))
                            resync = true;
                        else
                        {
                            r.s32(v1, g.read<uint32_t>(r.u32(a0) + 24));
                            r.s32(v0, g.read<uint32_t>(event + 24));
                            r.s32(v0, r.u32(v1) - r.u32(v0));
                            r.u64(at, r(v0) < 4);
                            if (!r(at)) resync = true;
                            else
                            {
                                r.u64(v0, 0);
                                return frame.restoreAndReturn(0xC14148);
                            }
                        }
                    }
                    if (resync)
                    {
                        // A different event: let C14150 decide and remember its code.
                        r.u64(a1, r(s4));
                        r.u64(a0, r(s2));
                        PES6_CALL(0xC14150, 0xC14104);
                        r.u64(s3, r(v0));
                        r.s32(v0, g.read<uint32_t>(event));
                        g.write<uint8_t>(tracker + 3, uint8_t(r(v0)));
                        PES6_BACK(0xC14114, 0xC140E8);
                    }
                }
                else
                {
                    // Codes 4 and 5 are the periodic ones (the counter paces them).
                    r.s32(v0, g.read<uint32_t>(event));
                    r.s32(v0, r.u32(v0) - 4);
                    r.u64(at, r(v0) < 2);
                    if (r(at))
                    {
                        r.u64(a0, g.read<uint8_t>(event + 4));
                        PES6_CALL(0xC18D20, 0xC13FD4);
                        r.u64(v1, r(v0) & 0xFF);
                        r.u64(v0, g.read<uint8_t>(tracker + 2));
                        if (r(v1) != r(v0))
                        {
                            g.write<uint8_t>(tracker + 2, uint8_t(r(v1)));
                            g.write<uint16_t>(tracker, 0);
                            PES6_BACK(0xC1411C, 0xC13FEC);
                        }
                        // One more tick; build a record only when the tick count is a multiple of the period.
                        r.s32(v0, 0x3FC00000);
                        r.u64(v1, g.read<uint16_t>(tracker));
                        f[1] = std::bit_cast<float>(uint32_t(r(v0)));
                        r.s32(v0, 0x590000);
                        r.u64(v0, g.read<uint8_t>(0x591BE4));
                        r.s32(v1, r.u32(v1) + 1);
                        g.write<uint16_t>(tracker, uint16_t(r(v1)));
                        r.u64(a0, r(v1) & 0xFFFF);
                        f[0] = std::bit_cast<float>(uint32_t(r(v0)));
                        f[0] = ps2::fromInt(int32_t(r.u32(v0)));
                        f[0] = ps2::mul(f[1], f[0]);
                        truncate(r, v0, 0, f[0]);
                        divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
                        r.u64(v0, c->hi);
                        if (!r(v0))
                            build = true;
                    }
                }
            }

            if (build)
            {
                // Player id of the event, 255 = first player: its slot in the player table gives the team/side bits.
                r.u64(v1, g.read<uint8_t>(event + 4));
                r.u64(v0, 255);
                r.u64(s3, 17);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a0, r(s4));
                r.u64(a1, 0);
                r.s32(s0, r.u32(v0) + r.u32(v1));
                r.u64(a2, 32);
                PES6_CALL(0x1C48E8, 0xC140A0); // memset(out, 0, 32)
                f[0] = g.read<float>(event + 12);
                r.u64(v1, 0xFF);
                r.u64(v0, 1);
                g.write<float>(r.u32(s4), f[0]);       // pitch x
                f[0] = g.read<float>(event + 20);
                g.write<float>(r.u32(s4) + 4, f[0]);   // pitch z
                r.u64(a1, g.read<uint8_t>(r.u32(s0) + 0x12));
                r.u64(a0, g.read<uint8_t>(r.u32(s0) + 0x11));
                r.s32(a1, r.u32(a1) << 5);
                r.s32(a0, r.u32(a0) & 0x1F);
                r.u64(a0, r(a1) | r(a0));
                g.write<uint8_t>(r.u32(s4) + 27, uint8_t(r(a0))); // team (3 bits) and slot (5 bits)
                g.write<uint8_t>(r.u32(s4) + 28, uint8_t(r(v1)));
                r.u64(v1, g.read<uint8_t>(event + 5));
                g.write<uint8_t>(r.u32(s4) + 29, uint8_t(r(v1)));
                g.write<uint8_t>(r.u32(s4) + 31, uint8_t(r(v0)));
            }

            // Common finish: C18EE0 says whether the tracker keeps running; 0 resets it.
            PES6_CALL(0xC18EE0, 0xC140E8);
            if (!r(v0))
            {
                r.u64(v0, 0xFF);
                g.write<uint16_t>(tracker, 0);
                g.write<uint8_t>(tracker + 2, uint8_t(r(v0)));
                PES6_BACK(0xC1412C, 0xC140F8);
            }
            r.u64(v0, r(s3));
            return frame.restoreAndReturn(0xC14148);
        }

        constexpr uint32_t matchMode = 0x591C09;      // 5 = the mode where the list is pre-trimmed by 0xAFBAB0
        // 987BF0. a0 = side, a1 = a player (the one whose pre-ranked list at +0x1B4 + 11 * side is used), a2 = the
        // "include the ball holder's slot" flag. Copies the first two list entries to the selection pair of the
        // side and, in mode 5, rebuilds the pair from the first two eligible entries: active, not in action
        // 44 or 53 (sub-state 48 allowed), accepted by 9975E0. In mode 5 it also calls 9855F0(side).
        Result selectNearestEligiblePair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 144, 128, 8, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v1, 0x590000);
            r.s32(v1, r.u32(v1) + 7763);
            r.u64(s7, 0);
            r.u64(s6, r(a0));
            r.u64(s5, r(a1));
            r.u64(s4, r(s6) & 0xFF);
            r.s32(a1, r.u32(s4) << 2);
            r.s32(a1, r.u32(a1) + r.u32(s4));
            r.s32(a3, r.u32(a1) << 1);
            r.s32(s3, r.u32(a3) + r.u32(s4));        // 11 * side: offset of this side's list
            r.u64(s1, r(a2));
            r.s32(t0, r.u32(s3) + r.u32(s5));
            r.s32(a0, r.u32(s4) << 1);
            r.u64(a3, g.read<uint8_t>(r.u32(t0) + 0x1B4));
            r.s32(a2, r.u32(v1) + r.u32(a0));
            r.s32(v1, 0x590000);
            r.u64(s0, 0);
            r.s32(v1, r.u32(v1) + 7764);
            r.s32(a1, r.u32(v1) + r.u32(a0));
            r.s32(v1, 0x590000);
            r.u64(a0, 5);
            r.u64(v1, g.read<uint8_t>(matchMode));
            g.write<uint8_t>(r.u32(a2), uint8_t(r(a3)));   // pair[0] = list[0]
            r.u64(a2, g.read<uint8_t>(r.u32(t0) + 0x1B5));
            g.write<uint8_t>(r.u32(a1), uint8_t(r(a2)));   // pair[1] = list[1]

            const bool trimMode = r(v1) == r(a0);
            if (trimMode)
            {
                // How many list positions remain after the ranked player (0xAFBAB0 gives his rank).
                r.u64(s2, g.read<uint8_t>(r.u32(s5)));
                r.u64(a0, r(s2));
                PES6_CALL(0xAFBAB0, 0x987C84);
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 11);
                r.s32(a0, r.u32(s2) - r.u32(a0));
                r.s32(a3, r.u32(v1) - r.u32(a0));
                r.u64(v1, r(s1) & 0xFF);
                r.u64(v1, 0 < r(v1));
                r.u64(t2, r(v1) ^ 1);
                r.u64(at, r.s(t2) < r.s(a3));
                r.u64(t1, 0);
                if (r(at))
                {
                    // Count the entries from the start position that are idle (action 255) or inactive.
                    r.s32(v1, 0x590000);
                    r.s32(t0, r.u32(s2) + r.u32(t2));
                    r.u64(a0, 1);
                    r.u64(a1, 23);
                    r.s32(v1, r.u32(v1) - 6736);
                    r.u64(a2, 255);
                    for (;;)
                    {
                        if (r(t0) == r(a2))
                            r.u64(t4, r(a0));
                        else
                        {
                            divide(c, int32_t(r.u32(t2)), int32_t(r.u32(a1)));
                            r.u64(t3, c->hi);
                            r.s32(t4, r.u32(s2) + r.u32(t3));
                        }
                        r.s32(t3, r.u32(t4) << 3);
                        r.s32(t3, r.u32(t3) + r.u32(t4));
                        r.s32(t3, r.u32(t3) << 6);
                        r.s32(t3, r.u32(v1) + r.u32(t3));
                        r.u64(t3, g.read<uint8_t>(r.u32(t3) + 0x16));
                        bool counted = r(t3) == r(a2);
                        if (!counted)
                        {
                            r.s32(t3, r.u32(s2) + r.u32(t2));
                            if (r(t3) == r(a2))
                                r.u64(t4, r(a0));
                            else
                            {
                                divide(c, int32_t(r.u32(t2)), int32_t(r.u32(a1)));
                                r.u64(t3, c->hi);
                                r.s32(t4, r.u32(s2) + r.u32(t3));
                            }
                            r.s32(t3, r.u32(t4) << 3);
                            r.s32(t3, r.u32(t3) + r.u32(t4));
                            r.s32(t3, r.u32(t3) << 6);
                            r.s32(t3, r.u32(v1) + r.u32(t3));
                            r.s32(t3, g.read<uint32_t>(r.u32(t3) + 4));       // info block
                            r.u64(t3, g.read<uint8_t>(r.u32(t3) + 0x2C));     // inactive flag
                            counted = !r(t3);
                        }
                        if (counted)
                            r.s32(t1, r.u32(t1) + 1);
                        r.s32(t2, r.u32(t2) + 1);
                        r.u64(t3, r.s(t2) < r.s(a3));
                        r.s32(t0, r.u32(t0) + 1);
                        if (!r(t3)) break;
                        PES6_BACK(0x987D40, 0x987CCC);
                    }
                }
                r.s32(v1, r.u32(s1) + 9);
                r.u64(v1, r(v1) & 0xFF);
                r.s32(v1, r.u32(v1) + 1);
                r.u64(at, r.s(t1) < r.s(v1));
                if (r(at))
                    r.u64(s7, 1);
            }

            // Second pass: scan the side's list and write up to two eligible ids over the pair.
            r.s32(v1, 0x590000);
            r.s32(a0, r.u32(s4) << 1);
            r.s32(v1, r.u32(v1) + 0x1E00);
            r.s32(s3, r.u32(s5) + r.u32(s3));
            r.u64(s4, 0);
            r.s32(s2, r.u32(v1) + r.u32(a0));
            for (;;)
            {
                r.u64(a0, g.read<uint8_t>(r.u32(s3) + 0x1B4));
                r.u64(v1, 255);
                if (r(a0) == r(v1))
                    r.s32(a1, 1);
                else
                {
                    r.s32(v1, 23);
                    divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
                    r.u64(a1, c->hi);
                }
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(a0, r.u32(a0) << 6);
                r.s32(s5, r.u32(v1) + r.u32(a0));          // candidate player
                const uint32_t cand = r.u32(s5);

                bool take = false, advanced = false;
                bool eligible = true;
                if (!r(s1))
                {
                    r.u64(v1, g.read<uint8_t>(cand + 0x10));
                    if (!r(v1)) eligible = false;           // not in the squad of this side
                }
                if (eligible)
                {
                    r.s32(v1, g.read<uint32_t>(cand + 4));
                    r.u64(v1, g.read<uint8_t>(r.u32(v1) + 0x2C));
                    if (!r(v1)) eligible = false;
                }
                if (eligible)
                {
                    r.u64(a0, r(s5));
                    PES6_CALL(0x9975E0, 0x987DD0);
                    if (!r(v0)) eligible = false;
                }
                if (eligible)
                {
                    r.u64(a0, g.read<uint8_t>(cand + 0x16));
                    r.u64(v1, 255);
                    if (r(a0) == r(v1))
                    {
                        // idle: accepted unless the pair is already improved by a busy one (s7)
                        if (!r(s7)) take = true;
                    }
                    else
                    {
                        r.u64(v1, 53);
                        if (r(a0) == r(v1))
                        {
                            r.u64(a0, g.read<uint16_t>(cand + 0x18));
                            r.u64(v1, 48);
                            if (r(a0) == r(v1)) { take = true; }
                            else
                            {
                                // action 53 with another sub-state: counted, but no entry
                                r.s32(s4, r.u32(s4) + 1);
                                advanced = true;
                            }
                        }
                        else
                        {
                            r.u64(v1, 44);
                            if (r(a0) != r(v1)) { take = true; }
                            // action 44: ignored
                        }
                    }
                }

                if (take)
                {
                    r.u64(v1, g.read<uint8_t>(r.u32(s3) + 0x1B4));
                    r.s32(s0, r.u32(s0) + 1);
                    r.u64(at, r.s(s0) < 2);
                    g.write<uint8_t>(r.u32(s2) + 0x53, uint8_t(r(v1)));
                    r.s32(s2, r.u32(s2) + 1);
                    if (!r(at))
                        break;           // both entries filled
                }
                if (!advanced)
                    r.s32(s4, r.u32(s4) + 1);
                r.u64(v1, r.s(s4) < 11);
                r.s32(s3, r.u32(s3) + 1);
                if (!r(v1)) break;
                PES6_BACK(0x987E4C, 0x987D7C);
            }

            r.s32(v1, 0x590000);
            r.u64(a0, 5);
            r.u64(v1, g.read<uint8_t>(matchMode));
            if (r(v1) == r(a0))
            {
                r.u64(a0, r(s6));
                PES6_CALL(0x9855F0, 0x987E70);
                PES6_BACK(0x987E78, 0x987E68);
            }
            return frame.restoreAndReturn(0x987EA0);
        }

        constexpr uint32_t controlSlots = 0x592800;   // 8 records of 40 bytes: +0 pad index, +0xC / +0x10 player id
        constexpr uint32_t padStates = 0xCB62B0;      // 24 bytes per pad: +8 held buttons
        constexpr uint32_t chaserIds = 0x591E4F;      // 2 bytes per side: the ball chasers

        // Actions during which a human-controlled player gives up his controller (the walking / running / turning
        // and tackling classes) in the order 9BFEB0 tests them; 0 is tested without loading a constant.
        constexpr uint8_t releaseActions[] = {68, 66, 42, 41, 40, 39, 38, 37, 36, 45, 49, 47, 34, 33, 32, 31, 30, 48, 4,
                                              10, 8, 11, 27, 6, 5, 9, 19, 25, 3, 2, 1, 0xFF /* 0 */, 14, 151, 149, 148, 129};

        // 9BFEB0. Per-player controller check of a human-controlled player: after 997EB0 the "controlled" flag
        // (+0x24) is dropped when it asks so; a player whose side chaser has the flag set is left alone.
        // For an action in the release list the controller slot of the player is looked up and handed over
        // (99E470); in any other action the player's pad is polled and, when button 0x10000 is held, the command
        // word +0xB0 is set to 0x10000 (a pass request).
        Result applyHumanPassButton(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const auto leave = [&] { return frame.restoreAndReturn(0x9C0214); };

            r.u64(s0, r(a0));
            PES6_CALL(0x997EB0, 0x9BFEBC);
            const uint32_t player = r.u32(s0);
            if (r(v0))
            {
                g.write<uint8_t>(player + 0x24, 0);
                PES6_BACK(0x9C0144, 0x9BFECC);
            }

            r.u64(v1, g.read<uint8_t>(player + 0x24));
            if (r(v1))
            {
                // His side's first chaser: when that player is flagged too, nothing to do.
                r.u64(a1, g.read<uint8_t>(player + 0x13));
                r.s32(a0, 0x590000);
                r.s32(a0, r.u32(a0) + 7759);
                r.u64(v1, 255);
                r.s32(a1, r.u32(a1) << 1);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.u64(a0, g.read<uint8_t>(r.u32(a0)));
                if (r(a0) == r(v1))
                    r.u64(a1, 1);
                else
                {
                    r.u64(v1, 23);
                    divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
                    r.u64(a1, c->hi);
                }
                r.s32(v1, r.u32(a1) << 3);
                r.s32(a0, 0x590000);
                r.s32(a1, r.u32(v1) + r.u32(a1));
                r.s32(a0, r.u32(a0) - 6736);
                r.s32(a1, r.u32(a1) << 6);
                r.u64(v1, 1);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.u64(a0, g.read<uint8_t>(r.u32(a0) + 0x24));
                if (r(a0) == r(v1)) return leave();
            }

            // Is the current action one of the list? a0 ends as the last constant loaded (or the matching one).
            r.u64(v1, g.read<uint8_t>(player + 0x16));
            bool listed = false;
            for (const uint8_t action : releaseActions)
            {
                if (action != 0xFF)
                    r.u64(a0, action);
                if (r(v1) == (action == 0xFF ? 0u : action))
                {
                    listed = true;
                    break;
                }
            }

            if (listed)
            {
                // Find the controller slot that holds this player.
                r.u64(a0, g.read<uint8_t>(player));
                r.s32(a1, 0x590000);
                r.u64(a2, 0);
                r.s32(a1, r.u32(a1) + 10240);
                for (;;)
                {
                    r.u64(v1, g.read<uint8_t>(r.u32(a1) + 16));
                    if (r(a0) == r(v1)) break;
                    r.s32(a2, r.u32(a2) + 1);
                    r.u64(v1, r.s(a2) < 8);
                    r.s32(a1, r.u32(a1) + 40);
                    if (!r(v1)) break;
                    PES6_BACK(0x9C0124, 0x9C0110);
                }
                r.u64(at, r.s(a2) < 8);
                if (r(at))
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(0x99E470, 0x9C014C);
                }
                return leave();
            }

            // Not in the list: with the ball free (or a free restricted test) look for the player's pad.
            r.s32(v1, 0x590000);
            r.u64(v1, g.read<uint8_t>(ballCarrier));
            if (r(v1))
            {
                r.u64(a0, r(s0));
                PES6_CALL(0xA09950, 0x9C01DC);
                if (!r(v0)) return leave();
                PES6_BACK(0x9C01EC, 0x9C016C);
            }
            r.s32(t2, 0x590000);
            r.s32(a1, 0xCB0000);
            r.u64(t1, 0);
            r.s32(t2, r.u32(t2) + 10240);
            r.s32(a1, r.u32(a1) + 25264);
            r.s32(a0, 0x10000);
            r.u64(a3, 255);
            for (;;)
            {
                r.u64(t0, g.read<uint8_t>(r.u32(t2)));
                bool ours = r(t0) != r(a3);
                if (ours)
                {
                    r.u64(at, r.s(t0) < 8);
                    ours = r(at) != 0;
                }
                if (ours)
                {
                    r.u64(a2, g.read<uint8_t>(player));
                    r.u64(v1, g.read<uint8_t>(r.u32(t2) + 12));
                    ours = r(a2) == r(v1);
                }
                if (ours)
                {
                    r.s32(v1, r.u32(t0) << 1);
                    r.s32(v1, r.u32(v1) + r.u32(t0));
                    r.s32(v1, r.u32(v1) << 3);
                    r.s32(v1, r.u32(a1) + r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + 8));
                    r.u64(v1, r(v1) & r(a0));
                    ours = r(v1) != 0;
                }
                if (ours)
                {
                    g.write<uint32_t>(player + 0xB0, r.u32(a0)); // the pad holds the button: command 0x10000
                    return leave();
                }
                r.s32(t1, r.u32(t1) + 1);
                r.u64(v1, r.s(t1) < 8);
                r.s32(t2, r.u32(t2) + 40);
                if (!r(v1)) break;
                PES6_BACK(0x9C01FC, 0x9C0188);
            }
            PES6_BACK(0x9C0204, 0x9C01D4); // no pad found: the original jumps back to its own exit
            return leave();
        }

        // Keeper positioning mode (+0x45 of the keeper). 0/1 = guarding, 2 = covering, 3 = recovering,
        // 128/129 = coming out / holding, 144/145 = sweeping the long ball.
        enum KeeperMode : uint8_t
        {
            modeGuard = 0, modeGuardAlt = 1, modeCover = 2, modeRecover = 3,
            modeOut = 128, modeHold = 129, modeSweepBack = 144, modeSweep = 145,
        };
        constexpr uint32_t keeperModeField = 0x45;
        constexpr uint32_t targetXField = 0x1454, targetZField = 0x145C; // the ball's aim point (floats), at ball +0x1454/+0x145C

        // C1E6E0 helper: the keeper turns to face the target. Looks up the player's squad record (team byte +0x12,
        // slot byte +0x11 in a 0x592980 table), derives a turn angle from its +0x8C byte, calls AA9F90 to start the
        // motion, enters mode 128 and stores the target as the keeper's destination (+0x1CE/+0x1D0).
        // Called from two sites of the original (callSite / backSite name the one used); a2 = the team byte.
        Result startKeeperTurn(Guest &g, Regs &r, uint32_t callSite, uint32_t backSite)
        {
            auto *c = g.ctx();
            const uint32_t keeper = r.u32(s2);
            r.s32(a1, 0x590000);
            r.s32(v0, 0xB30F0000u);
            r.u64(a0, g.read<uint8_t>(keeper + 0x11));
            r.s32(a1, r.u32(a1) + 10624);
            r.u64(v0, r(v0) | 0x6353);
            r.s32(v1, r.u32(a2) << 4);
            r.s32(a2, r.u32(v1) - r.u32(a2));
            r.s32(v1, r.u32(a0) << 4);
            r.s32(a0, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(a2) << 3);
            r.s32(a2, r.u32(v1) - r.u32(a2));
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(a0, r.u32(a2) << 8);
            r.s32(v1, r.u32(v1) << 3);
            r.s32(a0, r.u32(a1) + r.u32(a0));
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 0x8C));
            r.u64(v1, (r(v1) << 56) >> 58);                // the byte's upper six bits
            r.s32(a0, r.u32(v1) + 148);
            r.s32(v1, 0u - r.u32(a0));
            r.s32(v1, r.u32(v1) << 4);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(t1, r.u32(v1) << 5);                     // -544 * (bits + 148)
            const int64_t product = int64_t(int32_t(r.u32(v0))) * int64_t(int32_t(r.u32(t1)));
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            r.s32(v1, r.u32(t1) >> 31);
            r.u64(v0, c->hi);
            r.s32(a2, g.read<uint32_t>(keeper + 0x1C));
            r.u64(a0, r(s2));
            r.u64(a1, r(s2));
            r.u64(a3, 1);
            r.u64(t0, 512);
            r.s32(v0, r.u32(v0) + r.u32(t1));
            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 7));
            r.s32(t1, r.u32(v0) + r.u32(v1));              // the turn angle (rounded toward zero)
            PES6_CALL(0xAA9F90, callSite);
            r.u64(v0, modeOut);
            g.write<uint8_t>(keeper + keeperModeField, uint8_t(r(v0)));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            c->f[0] = g.read<float>(r.u32(v0) + targetXField);
            truncate(r, v0, 0, c->f[0]);
            g.write<uint16_t>(keeper + 0x1CE, uint16_t(r(v0)));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            c->f[0] = g.read<float>(r.u32(v0) + targetZField);
            truncate(r, v0, 0, c->f[0]);
            g.write<uint16_t>(keeper + 0x1D0, uint16_t(r(v0)));
            PES6_BACK(backSite, 0xC1E9D4);
            r.u64(v0, 0);
            return Result::Done;
        }

        // C1E6E0. a0 = keeper, a1 = "forced" flag. Measures distance (9B33A0, sqrt) and bearing (9B3480) from the
        // keeper to the ball's aim point and moves the keeper between its positioning modes; C201A0/C20350 test the
        // conditions, A0FC40 compares the distance against a limit (in 1/256 units). Returns 1 only when the keeper
        // switched to a sweep (mode 145) from the guarding branch, else 0.
        Result updateKeeperPositionMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            const auto leave = [&] { return frame.restoreAndReturn(0xC1ECC0); };

            // Leave with v0 = 0 through the shared exit at C1E9D4; branches that come from behind it are backward.
            const auto exit0 = [&](uint32_t site) -> Result {
                if (site > 0xC1E9D4)
                    PES6_BACK(site, 0xC1E9D4);
                r.u64(v0, 0);
                return leave();
            };

            r.u64(s1, r(a1));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            f[1] = g.read<float>(r.u32(v0) + targetXField);
            f[0] = g.read<float>(r.u32(v0) + targetZField);
            truncate(r, a1, 1, f[1]);
            truncate(r, a2, 0, f[0]);
            r.u64(s2, r(a0));
            PES6_CALL(0x9B33A0, 0xC1E714);
            const uint32_t keeper = r.u32(s2);

            // Squared distance as an unsigned value converted to float, then its square root.
            if (r.s(v0) < 0)
            {
                r.s32(v1, r.u32(v0) >> 1);
                r.s32(v0, r.u32(v0) & 1);
                r.u64(v1, r(v1) | r(v0));
                f[0] = std::bit_cast<float>(r.u32(v1));
                f[12] = ps2::fromInt(int32_t(r.u32(v1)));
                f[12] = ps2::add(f[12], f[12]);
            }
            else
            {
                f[0] = std::bit_cast<float>(r.u32(v0));
                f[12] = ps2::fromInt(int32_t(r.u32(v0)));
            }
            PES6_CALL(0x1CD9E0, 0xC1E748);
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            truncate(r, s0, 0, f[0]);                       // distance in game units
            f[12] = g.read<float>(r.u32(v0) + targetXField);
            f[13] = g.read<float>(r.u32(v0) + targetZField);
            r.u64(a0, r(s2));
            PES6_CALL(0x9B3480, 0xC1E764);
            r.u64(v1, g.read<uint8_t>(keeper + keeperModeField));
            r.u64(a1, r(v0) & 0xFFFF);                      // bearing
            const uint32_t mode = r.u32(v1);
            const auto setMode = [&](uint32_t m) { g.write<uint8_t>(keeper + keeperModeField, uint8_t(m)); };
            const bool forced = r(s1) != 0;

            // A0FC40(keeper, distance, limit) and C201A0(keeper, forced), C20350(keeper, distance, 1): the callers'
            // register set-up of the original, reproduced at each use.
            const auto call0FC40 = [&](uint32_t limit, uint32_t site) -> bool {
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, limit);
                c->branch_pc = site; c->in_delay_slot = false;
                return g.call(0xA0FC40, site);
            };

            switch (mode)
            {
            case modeSweep: // 145
            {
                r.u64(v0, modeSweep);
                if (!call0FC40(320, 0xC1E9A4)) return Result::Resumed;
                if (!r(v0))
                {
                    r.u64(v0, modeSweepBack);
                    setMode(modeSweepBack);
                    PES6_BACK(0xC1ECA8, 0xC1E9B4);
                }
                r.u64(a1, r(s0));
                r.u64(a0, r(s2));
                r.u64(a2, 1);
                PES6_CALL(0xC20350, 0xC1E9BC);
                if (!r(v0))
                {
                    r.u64(v0, modeCover);
                    setMode(modeCover);
                }
                return exit0(0xC1E9D0);
            }
            case modeSweepBack: // 144
            {
                r.s32(v0, g.read<uint32_t>(keeper + 0x1C));
                r.u64(at, r.s(v0) < 513);
                if (!r(at))
                {
                    r.u64(a0, g.read<uint16_t>(keeper + 0x28));
                    PES6_CALL(0x9B30B0, 0xC1E934);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 80);
                    if (!r(v0))
                    {
                        r.u64(a1, g.read<uint16_t>(keeper + 0xA8));
                        r.u64(a0, r(s2));
                        PES6_CALL(0x97A6D0, 0xC1E950);
                        r.u64(v0, modeSweep);
                        setMode(modeSweep);
                        return exit0(0xC1E95C);
                    }
                }
                if (!call0FC40(320, 0xC1E96C)) return Result::Resumed;
                if (r(v0))
                {
                    r.u64(a1, g.read<uint16_t>(keeper + 0xA8));
                    r.u64(a0, r(s2));
                    PES6_CALL(0x97A6D0, 0xC1EC94);
                    r.u64(v0, modeSweep);
                    setMode(modeSweep);
                    return exit0(0xC1ECA0);
                }
                r.u64(a1, r(s0));
                r.u64(a0, r(s2));
                r.u64(a2, 1);
                PES6_CALL(0xC20350, 0xC1E984);
                if (r(v0)) return exit0(0xC1E98C);
                r.u64(v0, modeCover);
                setMode(modeCover);
                return exit0(0xC1E998);
            }
            case modeRecover: // 3
            {
                r.u64(v0, modeRecover);
                if (!call0FC40(40, 0xC1E90C)) return Result::Resumed;
                if (!r(v0)) return exit0(0xC1E914);
                r.u64(v0, modeCover);
                setMode(modeCover);
                return exit0(0xC1E920);
            }
            case modeCover: // 2
            {
                r.u64(v0, modeCover);
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                PES6_CALL(0xC201A0, 0xC1E868);
                if (r(v0))
                {
                    r.u64(a2, g.read<uint8_t>(keeper + 0x12));
                    return startKeeperTurn(g, r, 0xC1EC48, 0xC1EC80);
                }
                PES6_CALL(0xA07B40, 0xC1E878);
                bool skipHold = r(v0) != 0;
                if (!skipHold)
                {
                    r.s32(v0, 0x590000);
                    r.u64(v1, 5);
                    r.u64(v0, g.read<uint8_t>(0x591F24));
                    skipHold = r(v0) == r(v1);
                }
                if (!skipHold)
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, g.read<uint8_t>(0x591F11));
                    skipHold = r(v0) != 0;
                }
                if (!skipHold)
                {
                    if (!call0FC40(80, 0xC1E8B4)) return Result::Resumed;
                    if (!r(v0))
                    {
                        r.u64(v0, modeGuardAlt);
                        setMode(modeGuardAlt);
                    }
                }
                if (!call0FC40(40, 0xC1E8D4)) return Result::Resumed;
                if (r(v0)) return exit0(0xC1E8DC);
                if (!forced)
                {
                    r.u64(v0, 1);
                    setMode(1);
                    return exit0(0xC1EC8C);
                }
                r.s32(v0, 0x590000);
                r.u64(v1, 5);
                r.u64(v0, g.read<uint8_t>(matchMode));
                if (r(v0) != r(v1)) return exit0(0xC1E8F8);
                r.u64(v0, 1);
                setMode(1);
                return exit0(0xC1EC8C);
            }
            case modeHold: // 129
            {
                r.u64(v0, modeHold);
                if (!call0FC40(80, 0xC1E804)) return Result::Resumed;
                if (!r(v0))
                {
                    r.u64(a1, r(s1));
                    r.u64(a0, r(s2));
                    PES6_CALL(0xC201A0, 0xC1E9F8);
                    if (r(v0)) return exit0(0xC1EA00);
                    setMode(0);
                    return exit0(0xC1EA08);
                }
                r.u64(v0, modeOut);
                setMode(modeOut);
                return exit0(0xC1E818);
            }
            case modeOut: // 128
            {
                r.u64(v0, modeOut);
                if (!call0FC40(960, 0xC1E7DC)) return Result::Resumed;
                bool recheck = r(v0) != 0 || forced;
                if (!recheck)
                {
                    r.u64(v0, modeHold);
                    setMode(modeHold);
                    return exit0(0xC1E7F8);
                }
                r.u64(a1, r(s1));
                r.u64(a0, r(s2));
                PES6_CALL(0xC201A0, 0xC1E9E0);
                if (r(v0)) return exit0(0xC1E9E8);
                setMode(0);
                return exit0(0xC1E9F0);
            }
            default: // 0, 1 and any other value
            {
                r.u64(v0, mode <= 1 ? 1 : modeOut);
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                PES6_CALL(0xC201A0, 0xC1E824);
                if (r(v0))
                {
                    r.u64(a2, g.read<uint8_t>(keeper + 0x12));
                    return startKeeperTurn(g, r, 0xC1EAA0, 0xC1EADC);
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, 16);
                PES6_CALL(0xA0FC40, 0xC1E83C);
                if (r(v0))
                {
                    r.u64(v1, g.read<uint16_t>(keeper + 0x3A));
                    r.u64(v0, 6);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a1, g.read<uint16_t>(keeper + 0xA8));
                        PES6_CALL(0x97A6D0, 0xC1EAE0);
                        r.u64(v1, modeSweep);
                        r.u64(v0, 1);
                        setMode(modeSweep);
                        return leave();            // the only exit that returns 1
                    }
                    r.u64(v0, modeCover);
                    setMode(modeCover);
                    return exit0(0xC1E860);
                }
                // Not near enough: on the aim-and-recover branch the keeper can be sent to mode 3.
                r.s32(v0, 0x590000);
                r.u64(v1, 5);
                r.u64(v0, g.read<uint8_t>(matchMode));
                if (r(v0) == r(v1))
                {
                    r.s32(v0, 0x590000);
                    r.u64(v1, 1);
                    r.u64(v0, g.read<uint8_t>(0x591F24));
                    if (r(v0) == r(v1))
                    {
                        r.u64(at, r.s(s0) < 513);
                        if (r(at)) return exit0(0xC1EB24);
                        r.s32(v0, 0x590000);
                        r.u64(v1, modeRecover);
                        r.u64(v0, g.read<uint8_t>(0x5926DC));
                        g.write<uint8_t>(keeper + 0x3E, uint8_t(r(v0)));
                        setMode(modeRecover);
                        return exit0(0xC1EB3C);
                    }
                }
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(keeper + 0x3E));
                r.u64(v0, g.read<uint8_t>(0x5926DC));
                if (r(v1) != r(v0)) return exit0(0xC1EB50);
                r.s32(v0, 0x590000);
                r.u64(a0, g.read<uint8_t>(0x5926E4));
                PES6_CALL(0x2AE670, 0xC1EB5C);
                g.write<uint8_t>(keeper + 0x3E, uint8_t(r(v0)));
                if (forced) return exit0(0xC1EB64);
                r.u64(at, r.s(s0) < 513);
                if (r(at))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0xA09950, 0xC1EB90);
                    r.u64(v1, 1);
                    if (r(v0) != r(v1)) return exit0(0xC1EB9C);
                    r.u64(at, r.s(s0) < 321);
                    if (r(at)) return exit0(0xC1EBA8);
                    PES6_BACK(0xC1EBB0, 0xC1EB78);
                }
                // C1EB78: the keeper starts recovering (mode 3) with the current aim timer.
                r.s32(v0, 0x590000);
                r.u64(v1, modeRecover);
                r.u64(v0, g.read<uint8_t>(0x5926DC));
                g.write<uint8_t>(keeper + 0x3E, uint8_t(r(v0)));
                setMode(modeRecover);
                return exit0(0xC1EB88);
            }
            }
        }

        // One of the eight sector scans of 951CC0: a 4-entry order table (by side and by which quarter turn the
        // facing is closest to) names sector ids; a sector is skipped while the caller's threshold is below the
        // sector's own limit (+0xD4 table), the first one that passes gives its heading from the CA9950 table, an
        // id of 255 or the end of the list gives 0xFFFF. Every jump of the original is listed with its address
        // so the backward ones are charged and can stop where the original does.
        struct SectorScan
        {
            uint32_t orderTable;                  // CB5423 ...: 4 sector ids
            uint32_t head, loopSite;              // loop head and its backward jump
            uint32_t exhaustSite, exhaustTarget;  // all four entries used up: result 0xFFFF
            uint32_t endSite, endTarget;          // terminator (255) found: result 0xFFFF
            uint32_t foundSite, foundTarget;      // a sector passed: its heading
            uint32_t join;                        // where the three above meet; jumps on to 951DDC unless it is 951DD8
        };
        constexpr uint32_t sectorBase = 0xCB52A0, sectorLimits = 0xD4, headingTable = 0xCA9950;
        constexpr uint32_t joinDDC = 0x951DDC;
        constexpr SectorScan sideZeroScans[4] = {
            {0xCB5423, 0x951D14, 0x951D50, 0x951D24, 0x951D58, 0x951E28, 0x951D58, 0x951E50, 0x951D58, 0x951D58},
            {0xCB541A, 0x951E8C, 0x951EC8, 0x951E9C, 0x951ED0, 0x951EDC, 0x951ED0, 0x951F04, 0x951ED0, 0x951ED0},
            {0xCB5411, 0x951F40, 0x951F7C, 0x951F50, 0x951F88, 0x951FFC, 0x951F88, 0x952024, 0x951F88, 0x951F88},
            {0xCB5408, 0x951FA8, 0x951FE4, 0x951FB8, 0x951FF0, 0x952030, 0x951FF0, 0x952058, 0x951FF0, 0x951FF0},
        };
        constexpr SectorScan sideOneScans[4] = {
            {0xCB5435, 0x951D94, 0x951DD0, 0x951DA4, 0x951DD8, 0x952064, 0x951DD8, 0x952090, 0x951DD8, 0x951DD8},
            {0xCB542C, 0x9520C8, 0x952108, 0x9520D8, 0x952110, 0x95211C, 0x952110, 0x952148, 0x952110, 0x952110},
            {0xCB5408, 0x952180, 0x9521C0, 0x952190, 0x9521C8, 0x95223C, 0x9521C8, 0x952264, 0x9521C8, 0x9521C8},
            {0xCB5411, 0x9521E8, 0x952228, 0x9521F8, 0x952230, 0x952270, 0x952230, 0x952298, 0x952230, 0x952230},
        };

        // 951CC0. a0 = a player (+0x13 side, +0x26 facing), a1 = a "need" threshold (0..255). Returns in v0 the
        // heading (0..0xFFFF) of a free sector toward which the player can turn, 0xFFFF when none. For a
        // threshold >= 2 a result of 0xFFFF is retried through 9513C0 (which reports through a byte at sp+63).
        Result findFreeHeadingSector(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0));
            r.u64(v0, g.read<uint8_t>(r.u32(a0) + 0x13));
            r.u64(s0, r(a1));
            const uint32_t player = r.u32(s1);
            const bool secondSide = r(v0) != 0;

            // Angle between the facing and a quarter turn: within 8192 (45 degrees) selects that sector scan.
            const auto nearQuarter = [&](uint32_t turn, uint32_t site) -> int {
                r.u64(a0, g.read<uint16_t>(player + 0x26));
                if (turn == 0)
                    r.u64(a1, 0);
                else
                    r.s32(a1, turn);
                c->branch_pc = site; c->in_delay_slot = false;
                if (!g.call(0x9B3070, site)) return -1;
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8193);
                return r(at) ? 1 : 0;
            };

            // Run one scan. Returns false when the scheduler stopped inside it.
            const auto scan = [&](const SectorScan &sc) -> bool {
                const auto jump = [&](uint32_t site, uint32_t target) -> bool {
                    c->branch_pc = site; c->in_delay_slot = false;
                    return !(target < site && g.backEdge(target));
                };
                r.s32(a2, sectorBase);
                r.u64(v1, r(s0) & 0xFF);
                r.u64(a3, 0);
                r.u64(a1, 255);
                r.u64(a0, r(a2));
                for (;;)
                {
                    r.u64(v0, r.s(a3) < 4);
                    if (!r(v0))
                    {
                        r.u64(v0, 0xFFFF);
                        r.u64(v0, r(v0) & 0xFFFF);
                        if (!jump(sc.exhaustSite, sc.exhaustTarget)) return false;
                        break;
                    }
                    const uint32_t sector = g.read<uint8_t>(r.u32(a2) + (sc.orderTable - sectorBase));
                    r.u64(v0, sector);
                    if (r(v0) == r(a1))
                    {
                        r.u64(v0, 0xFFFF);
                        r.u64(v0, r(v0) & 0xFFFF);
                        if (!jump(sc.endSite, sc.endTarget)) return false;
                        break;
                    }
                    r.s32(v0, r.u32(a0) + r.u32(v0));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0) + sectorLimits));
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (!r(at))
                    {
                        // The threshold reaches this sector's limit: take its heading.
                        r.s32(a0, 0xCB0000);
                        r.s32(v0, 0xCB0000);
                        r.s32(a0, r.u32(a0) + (sc.orderTable & 0xFFFF));
                        r.s32(v0, r.u32(v0) - 26288);
                        r.s32(a0, r.u32(a0) + r.u32(a3));
                        r.u64(a0, g.read<uint8_t>(r.u32(a0)));
                        r.s32(a0, r.u32(a0) << 1);
                        r.s32(v0, r.u32(v0) + r.u32(a0));
                        r.u64(v0, g.read<uint16_t>(r.u32(v0)));
                        if (!jump(sc.foundSite, sc.foundTarget)) return false;
                        break;
                    }
                    r.s32(a2, r.u32(a2) + 1);
                    r.s32(a3, r.u32(a3) + 1);
                    if (!jump(sc.loopSite, sc.head)) return false;
                }
                // Join: the delay slot of the jump already masked v0; most joins jump on to the common tail.
                r.u64(v0, r(v0) & 0xFFFF);
                if (sc.join != 0x951DD8)
                    return jump(sc.join, joinDDC);
                r.u64(v0, r(v0) & 0xFFFF);
                return true;
            };

            const SectorScan *scans = secondSide ? sideOneScans : sideZeroScans;
            // Facing tests in order: first, second, third (side 0: 0x4000, 0xC000, 0x8000; side 1: 0x4000, 0xC000, 0).
            static constexpr uint32_t turnsZero[3] = {0x4000, 0xC000, 0x8000}, turnsOne[3] = {0x4000, 0xC000, 0};
            static constexpr uint32_t sitesZero[3] = {0x951CE4, 0x951E5C, 0x951F10}, sitesOne[3] = {0x951D64, 0x952098, 0x952150};
            int chosen = 3;
            for (int i = 0; i < 3; ++i)
            {
                const int near = nearQuarter(secondSide ? turnsOne[i] : turnsZero[i], secondSide ? sitesOne[i] : sitesZero[i]);
                if (near < 0) return Result::Resumed;
                if (near)
                {
                    chosen = i;
                    break;
                }
            }
            if (!scan(scans[chosen])) return Result::Resumed;

            // C: threshold below 2, or a real heading: done. Otherwise ask 9513C0 whether the player may stay put.
            r.u64(v1, r.s(v1) < 2);
            if (!r(v1))
            {
                r.u64(a0, r(v0) & 0xFFFF);
                r.u64(v1, 0xFFFF);
                if (r(a0) == r(v1))
                {
                    r.u64(a1, g.read<uint16_t>(player + 0x26));
                    r.u64(a0, r(s1));
                    r.s32(a2, g.sp() + 63);
                    PES6_CALL(0x9513C0, 0x951E00);
                    r.u64(v1, g.read<uint8_t>(g.sp() + 63));
                    r.u64(v0, r(v0) & 0xFFFF);
                    if (r(v1))
                    {
                        r.u64(v0, 0xFFFF);
                        r.u64(v0, r(v0) & 0xFFFF);
                    }
                }
            }
            return frame.restoreAndReturn(0x9522AC);
        }
    }

    void addM5Rewrites()
    {
        auto m5 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m5", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m5("Pes6Player_TryKeeperClearance", 0x9D7ED0, tryKeeperClearance, 1u << v0);
        m5("Pes6Match_BuildTrackedEvent", 0xC13F20, buildTrackedEvent, 1u << v0);
        m5("Pes6Ai_SelectNearestEligiblePair", 0x987BF0, selectNearestEligiblePair);
        m5("Pes6Player_ApplyHumanPassButton", 0x9BFEB0, applyHumanPassButton);
        // excluded 14/12: the match with a human player diverges with it at vb24.700 (REWRITE.md §47)
        // m5("Pes6Player_UpdateKeeperPositionMode", 0xC1E6E0, updateKeeperPositionMode, 1u << v0);
        m5("Pes6Ai_FindFreeHeadingSector", 0x951CC0, findFreeHeadingSector, 1u << v0);
    }
}
