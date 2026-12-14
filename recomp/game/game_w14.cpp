// Match-overlay helpers, group w14: a player's control status, a cheapest-neighbour column lookup, a cursor table
// lookup, a two-pass dispatcher and a side-cell call. Hex offsets. The temporary registers are kept as the original
// leaves them, including the HI/LO pair of the divisions. Role names are inferred from the code unless noted.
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

        // Register file access by MIPS number, with the sign and zero extensions of the EE integer ops.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // A frame of saved registers: ra at raOffset, the s-registers upward below it, the floats f20.. at the bottom.
        // Restored explicitly on return. A scheduler stop leaves the frame live.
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A jal at site calls target; when the scheduler stops the caller returns and the original resumes at site + 8.
        // A taken backward branch at site jumps to head; it is a checkpoint too.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Return to the caller from the jr ra at jrPc (the delay slot is a nop).
        Result finish(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // Signed 32-bit division as the EE's div: LO = quotient, HI = remainder (divisor not zero).
        void divide23(R5900Context *c, uint32_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(int64_t(int32_t(value)) / 23)));
            c->hi = uint64_t(int64_t(int32_t(value)) % 23);
        }

        // 997D60. Pes6Player_GetControlStatus (name from docs/function_names.tsv). Classifies the player record in a0
        // as 1 (controlled by this player), 2 (not controlled, handed over) or 0 (other). Inferred table roles: 0x591E4C
        // holds the slot of the player in possession; player+0x24 is a mode (1 = side flags at 0x591E4F + 2*side,
        // 2 = nothing); eight 40-byte cursors at 0x592800 hold a slot at +16 and a flag at +3.
        Result getControlStatus(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kPossessor = 0x591E4C, kSideFlags = 0x591E4F, kCursors = 0x592800;
            const uint32_t player = r.u32(a0);
            r.u64(a2, g.read<uint8_t>(player)); // the player's slot
            r.u64(v0, g.read<uint8_t>(kPossessor));
            if (r(a2) == r(v0)) // in possession: 1
            {
                r.u64(v0, 1);
                return finish(g, 0x997E04);
            }
            r.u64(a1, g.read<uint8_t>(player + 0x24)); // mode
            r.u64(v0, 1);
            if (r(a1) == 1)
            {
                // the side byte (+0x13) selects a flag two bytes apart; it equal to the slot gives 1
                r.u64(a0, g.read<uint8_t>(player + 0x13));
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, kSideFlags + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(a2) == r(v1))
                    return finish(g, 0x997E04); // v0 = 1
            }
            r.u64(v0, 2);
            if (r(a1) == 2) // mode 2: 0
            {
                r.u64(v0, 0);
                return finish(g, 0x997E04);
            }
            // search the eight cursors for the slot
            r.u64(a1, 0);
            r.s32(v1, kCursors);
            for (;;)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(v1) + 16));
                if (r(a2) == r(v0))
                {
                    // found cursor k: a1 = k, a0 = its flag byte; result 1 if the flag is set, else 2
                    r.s32(v0, r.u32(a1) << 2);
                    r.s32(v1, r.u32(v0) + r.u32(a1)); // 5k
                    r.s32(a0, 0x592803);
                    r.s32(a1, r.u32(v1) << 3); // 40k
                    r.u64(v0, 2);
                    r.s32(a0, r.u32(a0) + r.u32(a1));
                    r.u64(v1, 1);
                    r.u64(a0, g.read<uint8_t>(r.u32(a0)));
                    r.u64(v0, r(a0) != 0 ? r(v1) : r(v0));
                    return finish(g, 0x997E04);
                }
                // next cursor (the increment is the delay slot of the taken branch)
                r.s32(a1, r.u32(a1) + 1);
                r.u64(v0, r.s(a1) < 8);
                r.s32(v1, r.u32(v1) + 40); // delay slot of the loop branch, taken or not
                if (!r(v0))
                    break;
                PES6_BACK(0x997DD8, 0x997D9C);
            }
            r.u64(v0, 0); // no cursor
            return finish(g, 0x997E04);
        }

        // 952910. Inferred name: Pes6Field_CheapestNeighbourColumn. The 16-bit coordinate in a1 is rounded to a column
        // (bits 13-15 after adding 0x1000). The column and its two neighbours (0x2000 apart) are looked up in the eight-
        // byte cost table at 0xCB5374; the cheapest one below 100 is returned in v0 (v0 is untouched when none is).
        Result cheapestNeighbourColumn(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t centre = (r.u32(a1) + 0x1000) & 0xE000;
            const uint32_t cand[3] = {centre, (centre - 0x2000) & 0xFFFF, (centre + 0x2000) & 0xFFFF};
            r.u64(t0, centre);
            r.u64(a3, cand[1]);
            r.u64(a2, cand[2]);
            r.u64(t1, 1);
            r.u64(t2, 2);
            r.u64(t3, 100);
            r.u64(t5, 0);
            r.s32(a0, 0xCB52A0);
            for (uint32_t k = 0; k < 3; ++k)
            {
                const uint32_t candidate = cand[k];
                r.u64(t4, candidate);
                const uint32_t column = (candidate + 0x1000) & 0xE000;
                r.u64(a1, column);
                const uint32_t idx = column >> 13;
                const uint8_t cost = g.read<uint8_t>(0xCB52A0 + idx + 212);
                r.u64(v1, cost);
                const bool cheaper = cost < r(t3);
                r.u64(at, cheaper);
                if (cheaper)
                {
                    r.u64(t3, cost);
                    r.u64(v0, candidate & 0xFFFF);
                }
                r.s32(t5, k + 1);
                r.u64(v1, k + 1 < 3);
                if (k + 1 < 3)
                    PES6_BACK(0x9529D0, 0x95294C);
            }
            return finish(g, 0x9529D8);
        }

        // BBB1A0. Inferred name: Pes6Cursor_LookupSlotCostByte. The sign-extended low byte of a0 is searched among the
        // first bytes of the eight cursors at 0x592800 (40 bytes each). A found cursor k with flag (+3) below 2 and a slot
        // that is not 255 gives the signed byte at 0x58E7C8 + 576 * (slot % 23) (slot 255 uses 1); otherwise 0.
        Result cursorSlotCost(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const int64_t key = int8_t(uint8_t(r(a0)));
            r.u64(v1, uint64_t(key));
            r.u64(a1, 0);
            r.s32(a0, 0x592800);
            r.u64(a2, 0);
            bool found = false;
            for (;;)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(a0)));
                if (key == int64_t(r(v0)))
                {
                    found = true;
                    break;
                }
                r.s32(a2, r.u32(a2) + 1); // delay slot of the not-equal branch
                r.u64(v0, r.s(a2) < 8);
                r.s32(a0, r.u32(a0) + 40); // delay slot of the loop branch
                if (!r(v0))
                    break;
                PES6_BACK(0xBBB1D0, 0xBBB1B8);
            }
            if (found)
                r.u64(a1, r(a2));
            const uint32_t cursor = r.u32(a1);
            r.s32(v0, cursor << 2);
            r.s32(v1, r.u32(v0) + cursor);
            r.s32(a0, r.u32(v1) << 3);
            r.s32(v0, 0x592803 + r.u32(a0));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            r.u64(at, r(v0) < 2);
            if (!r(at) || r.u32(a2) == 8)
            {
                r.u64(v0, 0);
                return finish(g, 0xBBB258);
            }
            r.s32(v1, 0x592810 + r.u32(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(v1))); // the cursor's slot
            r.u64(v0, 255);
            if (r(v1) == 255)
            {
                r.s32(a0, 1);
            }
            else
            {
                r.u64(v0, 23);
                divide23(c, r.u32(v1));
                r.u64(a0, c->hi);
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v1, r.u32(v1) + r.u32(a0)); // 9 * index
            r.s32(v0, 0x58E7C8);
            r.s32(v1, r.u32(v1) << 6);       // stride 576
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(v0, uint64_t(int64_t(int8_t(g.read<uint8_t>(r.u32(v0))))));
            return finish(g, 0xBBB258);
        }

        // C122B0. Inferred name: Pes6Match_DispatchPairC12360. Three byte arguments are range checked (a0 < 8, a1 < 2,
        // a2 < 32); when all pass, the routine at 0xC12360 is called twice with the table 0xCBDED0 and mode 2, then 3.
        Result dispatchPair(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.u64(s1, r(a2));
            r.s32(s0, 0xCBDED0);
            const uint32_t args[3] = {r.u32(s3) & 0xFF, r.u32(s2) & 0xFF, r.u32(s1) & 0xFF};
            const uint32_t limits[3] = {8, 2, 32};
            bool inRange = true;
            for (int i = 0; i < 3; ++i)
            {
                if (args[i] >= limits[i])
                {
                    r.u64(v1, args[i]);
                    r.u64(at, 0);
                    inRange = false;
                    break;
                }
            }
            if (inRange)
            {
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                r.u64(a2, 2);
                r.u64(a3, r(s3));
                r.u64(t0, r(s2));
                r.u64(t1, r(s1));
                PES6_CALL(0xC12360, 0xC1231C);
                r.u64(a0, r(s0));
                r.u64(a1, 1);
                r.u64(a2, 3);
                r.u64(a3, r(s3));
                r.u64(t0, r(s2));
                r.u64(t1, r(s1));
                PES6_CALL(0xC12360, 0xC12338);
            }
            return frame.restoreAndReturn(0xC12354);
        }

        // AA3210. Inferred name: Pes6Match_SideCellCallAA3210. Takes two float arguments (f12 and f13, kept in f21 and
        // f20 across the call). It calls 0x987A80 with the inverted flag of the object (+19) and 1, then looks a byte up
        // in the table at 0x591E53 by the inverted flag (two bytes per entry), reduces it modulo 23 (255 uses 1) and
        // calls 0x9B33A0 with the table entry (stride 576 from 0x58E5B0) and the two floats truncated to integers.
        Result sideCellCall(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 1, 2};
            if (!frame.enter())
                return Result::Declined;
            r.u64(a1, 1);
            r.u64(s0, r(a0));
            c->f[21] = c->f[12];
            c->f[20] = c->f[13];
            const uint8_t flag = g.read<uint8_t>(r.u32(s0) + 19);
            r.u64(v0, uint64_t(flag ^ 1u));
            r.u64(a0, (flag ^ 1u) & 0xFF);
            PES6_CALL(0x987A80, 0xAA323C);
            const uint8_t flagAfter = g.read<uint8_t>(r.u32(s0) + 19);
            r.u64(a0, flagAfter);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[21])); // trunc.w.s f0,f21
            r.s32(a1, std::bit_cast<uint32_t>(c->f[0]));           // mfc1 a1,f0
            r.s32(v1, 0x591E53);
            r.u64(v0, 255);
            r.s32(a0, (uint32_t(flagAfter) ^ 1u) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[20])); // trunc.w.s f0,f20
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));           // mfc1 a2,f0
            r.u64(v1, g.read<uint8_t>(r.u32(v1)));
            if (r(v1) == 255)
            {
                r.s32(a0, 1);
            }
            else
            {
                r.u64(v0, 23);
                divide23(c, r.u32(v1));
                r.u64(a0, c->hi);
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, 0x58E5B0);
            r.s32(v1, r.u32(v1) << 6);
            r.s32(a0, r.u32(v0) + r.u32(v1));
            PES6_CALL(0x9B33A0, 0xAA32A0);
            return frame.restoreAndReturn(0xAA32B4);
        }

        // B04290. Inferred name: Pes6Field_PickNearerTarget. Two calls of 0x9B3500 (mode 0), each with one of the two
        // arguments, and a compare of the two distances |f21 - x| and |f21 - f20| (x = the float at 0x591E70, rounded
        // to integers, absolute values). Returns the a1 side (s0 = a2) for the nearer one: v0 = s0 when the first is
        // smaller, else s1 (the second argument).
        Result pickNearerTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 3, 2};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.u64(s0, r(a2));
            c->f[21] = c->f[12];
            r.u64(a2, 0);
            PES6_CALL(0x9B3500, 0xB042BC);
            r.s32(v0, 0x590000);
            r.u64(a0, r(s2));
            c->f[20] = g.read<float>(0x591E70);
            r.u64(a1, r(s0));
            r.u64(a2, 0);
            PES6_CALL(0x9B3500, 0xB042D8);
            // first distance: |trunc(f21 - M)|, M = the float at 0x591E70 read after the second call
            r.s32(v0, 0x590000);
            c->f[0] = g.read<float>(0x591E70);
            c->f[0] = ps2::sub(c->f[21], c->f[0]);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
            if (r.s(v1) <= 0)
                r.s32(v1, 0u - r.u32(v1));
            // second distance: |trunc(f21 - f20)|
            c->f[0] = ps2::sub(c->f[21], c->f[20]);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
            if (r.s(v0) <= 0)
                r.s32(v0, 0u - r.u32(v0));
            r.u64(at, r.s(v1) < r.s(v0));
            r.u64(v0, r(at) ? r(s0) : r(s1));
            return frame.restoreAndReturn(0xB0433C);
        }

        // A99200. Inferred name: Pes6Player_TickCounterA99200 (role inferred). The record in a0 holds a counter at +168
        // that is raised by one on an exact division (the divisor is the byte at 0x5926DE) and lowered by one when the
        // halfword at +38 passes through 0x9B30B0 below 14; the flag +176 (bit 0x200) is set around a call to 0x99DFF0.
        // A set flag at +180 sets the counter from the byte at 0x5926E2 and ends the call on a backward branch.
        Result tickCounter(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t obj = r.u32(a0);
            if (!Guest::isPlainRam(obj, 256))
                return Result::Declined;
            const uint32_t flags180 = g.read<uint32_t>(obj + 180);
            const uint32_t flags176 = g.read<uint32_t>(obj + 176);
            const bool divisorPath = !(flags180 & 0x200) && (flags176 & 0x200);
            if (divisorPath && g.read<uint8_t>(0x5926DE) == 0)
                return Result::Declined; // divu by zero is left to the original
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s0, r(a0));
            r.s32(v1, flags180);
            r.u64(v1, r(v1) & 0x200);
            if (r(v1) != 0)
            {
                // the counter takes the byte at 0x5926E2; the back branch to the end is a checkpoint
                r.s32(v1, 0x590000);
                r.u64(v1, g.read<uint8_t>(0x5926E2));
                g.write<uint32_t>(obj + 168, r.u32(v1));
                PES6_BACK(0xA992B0, 0xA992A0);
                return frame.restoreAndReturn(0xA992C0);
            }
            r.u64(v1, flags176 & 0x200);
            if (r(v1) != 0)
            {
                // exact division of the word at 0x591DC4 by the byte at 0x5926DE: the counter goes up on zero remainder
                r.s32(a0, 0x590000);
                r.s32(a0, g.read<uint32_t>(0x591DC4));
                r.s32(v1, 0x590000);
                r.u64(v1, g.read<uint8_t>(0x5926DE));
                const uint32_t dividend = r.u32(a0), divisor = r.u32(v1);
                const uint32_t quotient = dividend / divisor, remainder = dividend % divisor;
                c->lo = uint64_t(int64_t(int32_t(quotient)));
                c->hi = uint64_t(int64_t(int32_t(remainder)));
                r.u64(v1, c->hi); // mfhi
                if (remainder == 0)
                {
                    r.s32(v1, g.read<uint32_t>(obj + 168) + 1);
                    g.write<uint32_t>(obj + 168, r.u32(v1));
                }
            }
            r.s32(v1, g.read<uint32_t>(obj + 168));
            if (r(v1) == 0)
                return frame.restoreAndReturn(0xA992C0);
            // set the busy flag (0x200) in the record, then the two calls
            r.s32(v0, g.read<uint32_t>(obj + 176));
            r.u64(a0, r(s0));
            r.u64(v0, r(v0) | 0x200);
            g.write<uint32_t>(obj + 176, r.u32(v0));
            PES6_CALL(0x99DFF0, 0xA99270);
            r.u64(a1, g.read<uint16_t>(obj + 38));
            r.u64(a0, r(v0));
            PES6_CALL(0x9B30B0, 0xA9927C);
            r.u64(v1, r(v0) & 0xFFFF);
            r.u64(at, r.s(v1) < 14);
            if (r(at))
            {
                r.s32(v1, g.read<uint32_t>(obj + 168) - 1);
                g.write<uint32_t>(obj + 168, r.u32(v1));
            }
            return frame.restoreAndReturn(0xA992C0);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addW14Rewrites()
    {
        auto w14 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns) {
            Rewrite r{.name = name, .group = "w14", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        // excluded 14/12: the match with a human player diverges with it alone (bisection, 14/12)
        // w14("Pes6Player_GetControlStatus", 0x997D60, getControlStatus, 1u << v0);
        w14("Pes6Field_CheapestNeighbourColumn", 0x952910, cheapestNeighbourColumn, 1u << v0);
        w14("Pes6Cursor_LookupSlotCostByte", 0xBBB1A0, cursorSlotCost, 1u << v0);
        w14("Pes6Match_DispatchPairC12360", 0xC122B0, dispatchPair, 0);
        w14("Pes6Match_SideCellCallAA3210", 0xAA3210, sideCellCall, 1u << v0);
        // excluded 14/12: the CPU-vs-CPU match has one RAM hash different at vb45150 with it alone
        // w14("Pes6Field_PickNearerTarget", 0xB04290, pickNearerTarget, 1u << v0);
        w14("Pes6Player_TickCounterA99200", 0xA99200, tickCounter, 1u << v0);
    }
}
