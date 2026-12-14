// Wave 21: match-overlay leaves and small resumable helpers (group "w21"). Hex offsets.
// Each rewrite leaves every register and stack byte the original leaves (docs/REWRITE.md §1); the emulated time is the
// dispatch of each JAL the original makes (8 cycles) and each backward branch (32 cycles).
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
            void z32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.xx.s: the FCR31 condition bit (0x800000) takes the result
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Sets the HI/LO pair of a 32-bit divu (quotient in LO, remainder in HI), both sign-extended as the runtime keeps them.
        void setDivuResult(R5900Context *c, uint32_t quotient, uint32_t remainder)
        {
            c->lo = uint64_t(int64_t(int32_t(quotient)));
            c->hi = uint64_t(int64_t(int32_t(remainder)));
        }

        // ---------------------------------------------------------------------------------------------------------
        // 288670, a resident leaf (the arithmetic of the game's percentages): x = a0, floor = a1 (40 here).
        // Leaves at = (floor < x) (sltu); above the floor: a0 = x - floor, v1 = 100 * (x - floor), v0 = that divided
        // by (100 - floor) (divu: LO = quotient, HI = remainder); otherwise v0 = 0 and a0, v1 untouched.
        // Charged as the JAL it is (8 cycles and the dispatch). Returns v0.
        // ---------------------------------------------------------------------------------------------------------
        uint32_t rescaleAboveFloor(Guest &g, Regs &r)
        {
            constexpr uint32_t kTarget = 0x288670;
            const uint32_t x = r.u32(a0);
            const uint32_t floor = r.u32(a1);
            r.u64(at, floor < x ? 1 : 0);
            g.inlinedCall(kTarget);
            if (floor >= x)
            {
                r.u64(v0, 0);
                return 0;
            }
            const uint32_t over = x - floor;
            const uint32_t scaled = 100 * over;
            r.s32(a0, 5 * over);
            r.s32(v1, scaled);
            const uint32_t divisor = 100 - floor;
            setDivuResult(r.c, scaled / divisor, scaled % divisor);
            r.s32(v0, scaled / divisor);
            return scaled / divisor;
        }
    }

    namespace
    {
        // 962BC0. Role inferred from the code (docs/GAME_AI.md §13, "dribble level"): the game's dribble setting
        // (byte 0x591BBC, 0..4 usable) is moved by the squad attribute +0x72 of the player whose record is in a0
        // (+0x11 slot, +0x12 team; squad table 0x592980 = [2][32] x 0x348). The attribute is rescaled above 40 to a
        // 0..145 value: below 50 the level drops by one, from 91 it rises by one; clamped to 5 (the setting is
        // 0..4 and 5 means "max"). Returns the level in v0.
        // Footprint: a 48-byte frame at sp (ra at +32, s1 at +16, s0 at +0, full 128-bit saves; restored from the
        // same values, so nothing to undo); at, v0, v1, a0, a1, a2; HI/LO of the rescale's divu. The two calls
        // of 288670 are the only time charged: 16 cycles, no backward branch, so the rewrite is atomic.
        Result dribbleLevel(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 48;
            if ((sp & 15) || !Guest::isPlainRam(sp, 48))
                return Result::Declined;
            // frame: the original saves ra, s1 (the player pointer) and s0 before anything else
            g.write64(sp + 32, g.reg64(ra));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));

            const uint32_t player = g.reg(s1);
            const uint64_t setting = g.read<uint8_t>(0x591BBC);
            if (setting >= 5)
            {
                // at = (setting < 5) = 0; the result is 5 whatever the setting
                r.u64(at, 0);
                r.s32(v0, 5);
            }
            else if (setting == 0)
            {
                // at = 1; the result is 0
                r.u64(at, 1);
                r.u64(v0, 0);
            }
            else
            {
                const uint32_t team = g.read<uint8_t>(player + 18); // +0x12: squad table row, 2 teams of 32 slots
                const uint32_t slot = g.read<uint8_t>(player + 17); // +0x11: slot within the team
                const uint32_t squadBase = 0x592980u + 26880u * team; // 32 squads x 840 bytes per team
                const uint32_t squad = squadBase + 840u * slot;
                const uint32_t attribute = g.read<uint8_t>(squad + 0x72) & 0x7F; // squad +0x72, 7 bits
                int64_t level = int64_t(setting);

                // first test: the rescaled attribute below 50 lowers the level
                r.s32(a2, 105 * team);
                r.s32(v1, squadBase);
                r.s32(a0, attribute);
                r.s32(a1, 40);
                const uint32_t first = rescaleAboveFloor(g, r);
                r.u64(at, first < 50 ? 1 : 0);
                if (first < 50)
                    level -= 1;

                // second test (the original reads the same squad byte again): from 91 the level rises by one
                r.s32(a2, 105 * team);
                r.s32(v1, squadBase);
                r.s32(a0, attribute);
                r.s32(a1, 40);
                const uint32_t second = rescaleAboveFloor(g, r);
                r.u64(at, second < 91 ? 1 : 0);
                if (second >= 91)
                    level += 1;

                // the level is 0..5 here (setting 1..4, one step either way); at = (level < 6) = 1
                r.u64(at, level < 6 ? 1 : 0);
                r.u64(v0, uint64_t(level));
                c->branch_pc = 0x962CD8u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
            c->branch_pc = 0x962CD8u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    namespace
    {
        // 984AD0. Role inferred from the code (docs/GAME_AI.md, "timed strategy 9 expires"): for each team (t0 = 0, 1)
        // the strategy-9 tactic has a timer at 0x591EF0+team and a second byte at 0x591E67+team. While a slot of the
        // team (4 slots, bytes 0xCB52BF+4*team+slot) shows strategy 9, the timer runs down by one (not below 0). Then,
        // when the timer is 0, or the second byte is 0, the strategy-9 bits of the flags byte 0x591EF2+team (bit = slot)
        // are cleared for every slot showing strategy 9. Resumable: each taken backward branch is a checkpoint with the
        // registers the original holds there (the slti results in at-temporaries, t1 = slot counter, t5 = flags address).
        // Leaves a0 = 9, a1 = 0, a2 = 0x591E02, a3 = 0xCB52A8, t0 = 2, v1 = 0x591E00, t2-t4 = 1, 2, 3, and t1/t5
        // as the last team left them (t1 = 4 when the flags were skipped, 0 after the flag loop).
        Result strategyNineExpires(Guest &g)
        {
            constexpr uint32_t kStrategy = 9;
            constexpr uint32_t kStrategyRow = 0xCB52A0; // 4 slot bytes per team, at +31
            constexpr uint32_t kCounterBase = 0x591E00; // per team: timer at +240, second byte at +103, flags at +242
            auto *c = g.ctx();
            Regs r{c};
            r.s32(a3, kStrategyRow);
            r.s32(a2, kCounterBase);
            r.u64(t0, 0);
            r.s32(a0, kStrategy);
            r.s32(t2, 1);
            r.s32(t3, 2);
            r.s32(t4, 3);
            r.u64(v1, r(a2));

            for (uint32_t team = 0; team < 2; ++team)
            {
                const uint32_t row = kStrategyRow + 4 * team;
                const uint32_t base = kCounterBase + team;
                const uint32_t timer = base + 240, second = base + 103, flags = base + 242;
                r.s32(a3, row);
                r.s32(a2, base);
                r.u64(t0, team);

                // 1. the timer runs down while a slot shows strategy 9
                r.u64(t1, 0);
                for (uint32_t slot = 0;;)
                {
                    const uint32_t shown = g.read<uint8_t>(row + slot + 31);
                    if (shown == kStrategy && g.read<uint8_t>(timer) != 0)
                        g.write<uint8_t>(timer, uint8_t(g.read<uint8_t>(timer) - 1));
                    ++slot;
                    r.u64(t1, slot);
                    r.u64(a1, slot < 4 ? 1 : 0); // slti a1,t1,4
                    if (slot >= 4)
                        break;
                    c->branch_pc = 0x984B30u;
                    c->in_delay_slot = false;
                    if (g.backEdge(0x984B00u))
                        return Result::Resumed;
                }

                // 2. the flags are cleared unless the timer is still running with a second byte set
                const uint32_t timerNow = g.read<uint8_t>(timer);
                r.z32(a1, timerNow);
                bool flagsDone = false;
                if (timerNow != 0)
                {
                    const uint32_t secondByte = g.read<uint8_t>(second);
                    r.z32(a1, secondByte);
                    c->branch_pc = 0x984BFCu;
                    c->in_delay_slot = false;
                    if (secondByte != 0)
                    {
                        // bnez a1 back to the end of the team: the flag loop is skipped
                        flagsDone = true;
                        if (g.backEdge(0x984BE0u))
                            return Result::Resumed;
                    }
                    else
                    {
                        // falls to `b 0x984B48` (a backward jump with a1 = 0)
                        r.u64(a1, 0);
                        c->branch_pc = 0x984C04u;
                        if (g.backEdge(0x984B48u))
                            return Result::Resumed;
                    }
                }

                if (!flagsDone)
                {
                    // 2b. for each slot showing strategy 9, clear its bit in the flags byte
                    r.s32(t1, base);  // addu t1,v1,t0: v1 = 0x591E00, t0 = team
                    r.s32(t5, flags); // addiu t5,t1,242
                    r.u64(a1, 0);
                    for (uint32_t slot = 0; slot < 4; ++slot)
                    {
                        r.s32(t1, row + slot);
                        const uint32_t shown = g.read<uint8_t>(row + slot + 31);
                        r.z32(t1, shown);
                        if (shown == kStrategy)
                        {
                            const uint8_t cleared = uint8_t(g.read<uint8_t>(flags) & ~(1u << slot));
                            g.write<uint8_t>(flags, cleared);
                            r.z32(t1, cleared);
                        }
                        r.s32(a1, slot + 1);
                        r.u64(t1, slot + 1 < 4 ? 1 : 0);
                        if (slot + 1 >= 4)
                            break;
                        c->branch_pc = 0x984BD8u;
                        c->in_delay_slot = false;
                        if (g.backEdge(0x984B58u))
                            return Result::Resumed;
                    }
                }

                // 3. next team (delay slot addiu a2 and a3 += 4 run before the decision)
                r.u64(t0, team + 1);
                r.s32(a3, row + 4);
                r.s32(a2, base + 1);
                r.u64(a1, team + 1 < 2 ? 1 : 0);
                if (team + 1 < 2)
                {
                    c->branch_pc = 0x984BECu;
                    c->in_delay_slot = false;
                    if (g.backEdge(0x984AF8u))
                        return Result::Resumed;
                }
            }
            c->branch_pc = 0x984C10u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    namespace
    {
        float floatFromBits(uint32_t bits) { return std::bit_cast<float>(bits); }

        // BC2A30. Role inferred from the code: a scan over 11 records of 576 bytes at 0x58E5B0 + 576*n (n = 1 when
        // a0 is set, 12 otherwise), each one tested by the guest function 0xBDB8B0 (a call through the table, its
        // result in v0). A valid record contributes dir * (float at record +0xE0), dir = a0 ? -1 : 1. The running
        // pair f20/f21 keeps the largest value in f20 (the previous f20 moves to f21 when displaced) and the next one
        // in f21; at the end f21 is raised to 0 from below -64 (f1 = -64.0) and the result is f21 * dir, in f0.
        // Resumable: each call is a call through the table (the record scan is interrupted there), and the loop's
        // backward branch is a checkpoint. Footprint: an 80-byte frame (ra at +64, s2 at +48, s1 at +32, s0 at +16,
        // f21 at +4, f20 at +0, the saves restored at the return), v0 = 0xC2800000 (sign-extended), f1 = -64.0,
        // f0 = result, FCR31 bit 0x800000 = the last compare. v1/a0/a1 are the guest callee's after the scan.
        Result scanScaledRecords(Guest &g)
        {
            constexpr uint32_t kRecordTest = 0xBDB8B0u; // guest function, result in v0
            constexpr uint32_t kTable = 0x58E5B0u;      // 11 records of 576 bytes (+0xE0: the float that is scaled)
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 80;
            if ((sp & 15) || !Guest::isPlainRam(sp, 80))
                return Result::Declined;
            // frame: ra, the three saved integers (128-bit) and the two saved floats
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write(sp + 4, c->f[21]);
            g.write(sp + 0, c->f[20]);

            // dir = -1 when a0 is set (movn), else 1; n = 1 when a0 is set, else 12 (movn over the li 12)
            const bool reverse = GPR_U64(c, a0) != 0;
            r.u64(s0, reverse ? ~uint64_t(0) : 1);
            c->f[20] = floatFromBits(0xC6526400u); // initial f20: the largest value so far (-26931, below every record)
            const uint32_t n = reverse ? 1 : 12;
            r.u64(a1, n);
            r.u64(v0, n);
            r.s32(v1, 576 * n);            // record stride
            r.s32(v0, kTable);             // lui/addiu: v0 = table base
            r.u64(s1, 0);
            r.s32(s2, kTable + 576 * n);   // addu s2,v0,v1

            for (uint32_t i = 0;; )
            {
                // the record test: a0 = record (delay slot of the jal), v0 = its result
                r.u64(a0, r(s2));
                c->branch_pc = 0xBC2A9Cu;
                c->in_delay_slot = false;
                if (!g.call(kRecordTest, 0xBC2A9Cu))
                    return Result::Resumed;
                if (GPR_U64(c, v0) != 0)
                {
                    // f1 = float(dir); f0 = record.f224 * f1 (mul.s in the original's operand order)
                    c->f[1] = ps2::fromInt(GPR_S32(c, s0));
                    c->f[0] = g.read<float>(GPR_U32(c, s2) + 224);
                    c->f[0] = ps2::mul(c->f[1], c->f[0]);
                    const bool largest = c->f[20] < c->f[0];
                    r.compare(largest);
                    if (largest)
                    {
                        c->f[21] = c->f[20];
                        c->f[20] = c->f[0];
                    }
                    else
                    {
                        const bool second = c->f[21] < c->f[0];
                        r.compare(second);
                        if (second)
                            c->f[21] = c->f[0];
                    }
                }
                // next record: s1 += 1, v0 = (s1 < 11), s2 += 576 (delay slot, before the branch)
                i += 1;
                r.s32(s1, i);
                const bool more = i < 11;
                r.u64(v0, more ? 1 : 0);
                r.s32(s2, GPR_U32(c, s2) + 576);
                if (!more)
                    break;
                c->branch_pc = 0xBC2AF0u;
                c->in_delay_slot = false;
                if (g.backEdge(0xBC2A9Cu))
                    return Result::Resumed;
            }

            // after the scan: f21 = f21 - (-64.0), then 0 if it is below 0
            r.s32(v0, 0xC2800000u);
            c->f[1] = floatFromBits(0xC2800000u);
            c->f[0] = 0.0f;
            c->f[21] = ps2::sub(c->f[21], c->f[1]);
            const bool negative = c->f[21] < c->f[0];
            r.compare(negative);
            if (negative)
                c->f[21] = c->f[0];
            // f0 = float(dir); f0 = f21 * f0, with f21 still the value above (its restore comes after the mul)
            c->f[0] = ps2::fromInt(GPR_S32(c, s0));
            const float product = ps2::mul(c->f[21], c->f[0]);

            // restore the saved registers from the frame (ld/lq/lwc1 of the epilogue)
            SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 64));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            c->f[20] = g.read<float>(sp + 0);
            c->f[0] = product;
            c->f[21] = g.read<float>(sp + 4);
            c->branch_pc = 0xBC2B44u; // jr ra
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    namespace
    {
        Result finish(Guest &g, uint32_t sp);

        // A502C0. Role inferred from the code: a limit check on the object at *(gp-32252), returns 1 when a limit is
        // exceeded and 0 when everything is within. Two guest calls: 0x9B33A0(a0, trunc(obj.f+0x1454), trunc(obj.f+0x145C))
        // gives R1; 0xAA3540(a0) gives R2. Limits: R2 < R1 + 0x40000 -> 1; |trunc(obj.f+0x1454)| > 13468 -> 1;
        // |trunc(obj.f+0x145C)| > 8622 -> 1; obj word +0x50 >= 6144 -> 1; R1 >= 0x24000 -> 1; otherwise 0.
        // The float constants are 0x46526400 and 0x46086400 (f0), the comparisons set FCR31. The scratch registers
        // of the checks (v1 = the object pointer or R1 + 0x40000, f0/f1, at) are left as the original leaves them.
        // Footprint: 32-byte frame (s0 as 128 bits at +0, ra at +16), the rest as the two callees leave it.
        Result checkPlayerLimits(Guest &g)
        {
            constexpr uint32_t kFirst = 0x9B33A0u, kSecond = 0xAA3540u;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 32;
            if ((sp & 15) || !Guest::isPlainRam(sp, 32))
                return Result::Declined;
            g.write128(sp + 0, g.reg128(s0));
            g.write64(sp + 16, g.reg64(ra));

            // v0 = the object pointer (a word at gp-32252); its two floats are truncated to integers in f1 and f0
            const uint32_t obj = g.read<uint32_t>(g.reg(gp) - 32252);
            r.s32(v0, obj);
            c->f[1] = g.read<float>(obj + 5204);
            c->f[0] = g.read<float>(obj + 5212);
            c->f[1] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[1])));
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(s0, r(a0)); // delay slot of the first jal
            c->branch_pc = 0xA502E8u;
            c->in_delay_slot = false;
            if (!g.call(kFirst, 0xA502E8u))
                return Result::Resumed;

            // R1 = v0 of the first call, which is also the delay slot's s0 of the second call; a0 = the entry a0
            r.u64(a0, r(s0));
            r.u64(s0, GPR_U64(c, v0));
            c->branch_pc = 0xA502F4u;
            c->in_delay_slot = false;
            if (!g.call(kSecond, 0xA502F4u))
                return Result::Resumed;

            // R2 (v0) against R1 + 0x40000 (addu in 32 bits, slt on the 64-bit values)
            const uint32_t limit = GPR_U32(c, s0) + 0x40000u;
            r.s32(v1, limit);
            if (GPR_S64(c, v0) < int64_t(int32_t(limit)))
            {
                r.s32(v0, 1); // bnezl taken: li v0,1 in its delay slot
                return finish(g, sp);
            }

            // first object check: |trunc(obj.f+0x1454)| <= 13468.0
            r.s32(v1, obj);
            c->f[0] = g.read<float>(obj + 5204);
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
            if (GPR_S32(c, v0) <= 0)
                r.s32(v0, uint32_t(0) - GPR_U32(c, v0));
            c->f[0] = std::bit_cast<float>(GPR_U32(c, v0));
            c->f[1] = ps2::fromInt(GPR_S32(c, v0));
            r.s32(v0, 0x46526400u);
            c->f[0] = std::bit_cast<float>(GPR_U32(c, v0));
            if (!r.compare(c->f[1] <= c->f[0]))
            {
                r.s32(v0, 1);
                return finish(g, sp);
            }

            // second object check: |trunc(obj.f+0x145C)| <= 8622.0
            c->f[0] = g.read<float>(obj + 5212);
            c->f[0] = std::bit_cast<float>(uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
            if (GPR_S32(c, v0) <= 0)
                r.s32(v0, uint32_t(0) - GPR_U32(c, v0));
            c->f[0] = std::bit_cast<float>(GPR_U32(c, v0));
            c->f[1] = ps2::fromInt(GPR_S32(c, v0));
            r.s32(v0, 0x46086400u);
            c->f[0] = std::bit_cast<float>(GPR_U32(c, v0));
            if (!r.compare(c->f[1] <= c->f[0]))
            {
                r.s32(v0, 1);
                return finish(g, sp);
            }

            // object word +0x50 below 6144, and R1 below 0x24000
            r.s32(v0, g.read<uint32_t>(obj + 80));
            r.u64(at, GPR_S64(c, v0) < 6144 ? 1 : 0);
            if (GPR_U64(c, at) == 0)
            {
                r.s32(v0, 1);
                return finish(g, sp);
            }
            r.s32(at, 0x24000);
            r.u64(at, GPR_S64(c, s0) < int64_t(0x24000) ? 1 : 0);
            if (GPR_U64(c, at) == 0)
            {
                r.s32(v0, 1);
                return finish(g, sp);
            }
            r.u64(v0, 0);
            return finish(g, sp);
        }

        // epilogue shared by the exits: ra and s0 from the frame (ld / lq), then jr ra
        Result finish(Guest &g, uint32_t sp)
        {
            auto *c = g.ctx();
            SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            c->branch_pc = 0xA503D4u; // jr ra
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    namespace
    {
        // C32210. Role inferred from the code (docs/GAME_PLAYERS.md, substitution tracker): a0 is the substitution
        // record of one team (+0 player id, +3 status byte). Bit 2 and bit 3 of the status byte are kept in step with
        // three queries by player id (0x2C7D30, 0x2C7D00, 0x2C7CD0) and the check 0xC32710 on the record; the check
        // 0xC32430 runs when the record is not valid. 0x591C09 == 5 returns 0 at once. The return is 1 when the check
        // is nonzero, else 0. Resumable: the `b` back to 0xC32280 is a checkpoint.
        // Footprint: 48-byte frame (s0 at +0, s1 at +16, ra at +32); the registers of each path as the original leaves them.
        Result updateSubstitutionFlags(Guest &g)
        {
            constexpr uint32_t kQueryFirst = 0x2C7D30u;
            constexpr uint32_t kQuerySecond = 0x2C7D00u;
            constexpr uint32_t kQueryThird = 0x2C7CD0u;
            constexpr uint32_t kCheck = 0xC32710u;
            constexpr uint32_t kFinish = 0xC32430u;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 48;
            if ((sp & 15) || !Guest::isPlainRam(sp, 48))
                return Result::Declined;
            g.write128(sp + 0, g.reg128(s0));
            g.write128(sp + 16, g.reg128(s1));
            g.write64(sp + 32, g.reg64(ra));
            // epilogue: ra at +32, s1 at +16, s0 at +0 (ld / lq), then jr ra
            auto leave = [&](uint32_t jrPc) {
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };

            const uint32_t record = r.u32(a0);
            const uint32_t mode = g.read<uint8_t>(0x591C09u);
            r.z32(s1, g.read<uint8_t>(record)); // player id
            r.s32(v0, 5);
            r.z32(v1, mode);
            r.u64(s0, r(a0));
            if (mode == 5)
            {
                r.u64(v0, 0);
                return leave(0xC32324u);
            }

            // first query on the player id (delay slot a0 = s1)
            r.u64(a0, r(s1));
            c->branch_pc = 0xC32240u;
            c->in_delay_slot = false;
            if (!g.call(kQueryFirst, 0xC32240u))
                return Result::Resumed;
            if (GPR_U64(c, v0) != 0)
            {
                // bits 2 and 3 set in the status byte at +3, one store after the other
                const uint8_t status = g.read<uint8_t>(record + 3);
                r.z32(a2, status);
                r.s32(a0, uint32_t(-5));
                r.u64(a1, 4);
                r.s32(v0, uint32_t(-9));
                r.u64(v1, 8);
                r.u64(a0, r(a2) & r(a0));
                r.u64(a0, r(a0) | r(a1));
                g.write<uint8_t>(record + 3, uint8_t(r(a0)));
                r.z32(a0, g.read<uint8_t>(record + 3));
                r.u64(v0, r(a0) & r(v0));
                r.u64(v0, r(v0) | r(v1));
                g.write<uint8_t>(record + 3, uint8_t(r(v0)));
            }
            else
            {
                // second query (a0 = s1 from the delay slot of the branch)
                r.u64(a0, r(s1));
                c->branch_pc = 0xC32298u;
                c->in_delay_slot = false;
                if (!g.call(kQuerySecond, 0xC32298u))
                    return Result::Resumed;
                if (GPR_U64(c, v0) == 0)
                {
                    r.u64(a0, r(s1));
                    c->branch_pc = 0xC322A8u;
                    c->in_delay_slot = false;
                    if (!g.call(kQueryThird, 0xC322A8u))
                        return Result::Resumed;
                    if (GPR_U64(c, v0) == 0)
                    {
                        r.u64(v0, 0);
                        return leave(0xC32324u);
                    }
                }
                // loop body (v0 nonzero on entry): bit 2 from the second query, bit 3 from the third
                r.u64(a0, r(s1));
                c->branch_pc = 0xC322C0u;
                c->in_delay_slot = false;
                if (!g.call(kQuerySecond, 0xC322C0u))
                    return Result::Resumed;
                const uint8_t status = g.read<uint8_t>(record + 3);
                r.z32(a1, status);
                r.u64(v1, r(v0) & 1);
                r.s32(v0, uint32_t(-5));
                r.s32(v1, GPR_U32(c, v1) << 2);
                r.u64(a0, r(s1));
                r.u64(v0, r(a1) & r(v0));
                r.u64(v0, r(v0) | r(v1));
                g.write<uint8_t>(record + 3, uint8_t(r(v0))); // delay slot of the jal below
                c->branch_pc = 0xC322E4u;
                c->in_delay_slot = false;
                if (!g.call(kQueryThird, 0xC322E4u))
                    return Result::Resumed;
                r.z32(a0, g.read<uint8_t>(record + 3));
                r.u64(v0, r(v0) & 1);
                r.s32(v1, GPR_U32(c, v0) << 3);
                r.s32(v0, uint32_t(-9));
                r.u64(v0, r(a0) & r(v0));
                r.u64(v0, r(v0) | r(v1));
                g.write<uint8_t>(record + 3, uint8_t(r(v0))); // delay slot of the b
                c->branch_pc = 0xC32304u;
                c->in_delay_slot = false;
                if (g.backEdge(0xC32280u))
                    return Result::Resumed;
            }

            // check on the record (0xC32280, delay slot a0 = s0)
            r.u64(a0, r(s0));
            c->branch_pc = 0xC32280u;
            c->in_delay_slot = false;
            if (!g.call(kCheck, 0xC32280u))
                return Result::Resumed;
            if (GPR_U64(c, v0) == 0)
            {
                // beqzl taken: its delay slot a0 = s0 runs, then the finish call
                r.u64(a0, r(s0));
                c->branch_pc = 0xC3230Cu;
                c->in_delay_slot = false;
                if (!g.call(kFinish, 0xC3230Cu))
                    return Result::Resumed;
                r.u64(v0, 0);
            }
            else
            {
                r.u64(v0, 1);
            }
            return leave(0xC32324u);
        }
    }

    namespace
    {
        // BF0580. Role inferred from the code: a gate on a pair of records of the 576-byte table at 0x58E5B0 (the same
        // table as 0xBC2A30). Gate byte 0xCBBE39 must be nonzero; the indexes are the bytes 0x591E19 and 0x591E4D,
        // each taken modulo 23 (255 counts as 1), and the records' bytes +0x13 are compared. A mismatch clears the gate
        // (sb zero to 0xCBBE39); equal records leave it unless 0x591F24 is set, and then the byte 0xCBBE38 (1 or 2) and
        // the byte +0 of the second record decide whether it is cleared. Writes only 0xCBBE39. Leaf with one backward
        // branch (the b to 0xBF0698 on the clear path): a checkpoint. HI/LO: the two divs (quotient / remainder).
        // Footprint: at = (index < 23), v1, a0 (= 576 * second index, 2 or the record byte), a1 (second index),
        // a2 / a3 (first record: a3 = its address, a2 = its +0x13 byte), HI/LO of the last div.
        // exit of the gate: jr ra at 0xBF06B8
        Result done(Guest &g)
        {
            auto *c = g.ctx();
            c->branch_pc = 0xBF06B8u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        Result gateRecordPair(Guest &g)
        {
            constexpr uint32_t kTable = 0x58E5B0u;
            constexpr uint32_t kGate = 0xCBBE39u;
            auto *c = g.ctx();
            Regs r{c};
            // the gate byte: lui v1,0xcc; lbu v1,-16839(v1)
            r.z32(v1, g.read<uint8_t>(kGate));
            if (GPR_U64(c, v1) == 0)
                return done(g);
            // X = byte 0x591E19 (lui v1,0x59; lbu a0,7705(v1)); X must be below 23
            r.s32(v1, 0x590000u);
            const uint32_t first = g.read<uint8_t>(0x591E19u);
            r.z32(a0, first);
            r.u64(at, first < 23 ? 1 : 0);
            if (first >= 23)
                return done(g);
            // X % 23 (div zero,a0,23: LO = quotient, HI = remainder; 255 never reaches here since X < 23)
            r.s32(v1, 23);
            setDivuResult(c, first / 23, first % 23);
            r.s32(a0, first % 23); // mfhi a0
            // the first record: 576 * X past the table, its +0x13 byte in a2
            r.s32(v1, 8 * first);                     // sll v1,a0,3
            r.s32(a0, 9 * first);                     // addu a0,v1,a0
            r.s32(a1, kTable);                        // lui a1,0x59 ; addiu a1,a1,-6736
            r.s32(a2, 576 * first);                   // sll a2,a0,6
            r.s32(v1, 0x590000u);                     // lui v1,0x59
            const uint32_t second = g.read<uint8_t>(0x591E4Du);
            r.z32(a0, second);
            const uint32_t firstRecord = kTable + 576 * first;
            r.s32(a3, firstRecord);                   // addu a3,a1,a2
            r.z32(a2, g.read<uint8_t>(firstRecord + 0x13));
            // second index: 255 counts as 1, else second % 23 (div, then mfhi in the delay slot)
            r.s32(v1, 255);
            uint32_t index2 = 1;
            if (second == 255)
            {
                r.s32(a1, 1);
            }
            else
            {
                r.s32(v1, 23);
                setDivuResult(c, second / 23, second % 23);
                index2 = second % 23;
                r.s32(a1, index2);
            }
            // the second record: 576 * index2 past the table, its +0x13 byte in v1
            r.s32(a0, 9 * index2);
            r.s32(v1, 0x590000u);
            r.s32(v1, kTable);
            r.s32(a0, 576 * index2);
            r.s32(v1, kTable + 576 * index2);
            const uint32_t secondRecord = kTable + 576 * index2;
            r.z32(v1, g.read<uint8_t>(secondRecord + 0x13));
            if (GPR_U64(c, a2) != GPR_U64(c, v1))
            {
                // records differ: clear the gate
                r.s32(v1, 0xCC0000u);
                g.write<uint8_t>(kGate, 0);
                return done(g);
            }

            // equal: byte 0x591F24 nonzero ends the check
            r.s32(v1, 0x590000u);
            r.z32(v1, g.read<uint8_t>(0x591F24u));
            if (GPR_U64(c, v1) != 0)
                return done(g);

            // byte 0xCBBE38 (lui v1,0xcc; li a0,2; lbu a1,-16840(v1)): 1 or 2 selects the second test
            r.s32(v1, 0xCC0000u);
            r.s32(a0, 2);
            const uint32_t mode = g.read<uint8_t>(0xCBBE38u);
            r.z32(a1, mode);
            r.u64(v1, (mode == 2 || mode == 1) ? 1 : 0);
            if (GPR_U64(c, v1) == 0)
            {
                // clear the gate and take the backward branch to 0xBF0698 (a checkpoint)
                r.s32(v1, 0xCC0000u);
                g.write<uint8_t>(kGate, 0);
                c->branch_pc = 0xBF06B0u;
                c->in_delay_slot = false;
                if (g.backEdge(0xBF0698u))
                    return Result::Resumed;
                return done(g);
            }
            // byte +0 of the first record against 0x591E4E: equal ends the check, else the gate is cleared
            r.s32(v1, 0x590000u);
            r.z32(a0, g.read<uint8_t>(firstRecord + 0));
            r.z32(v1, g.read<uint8_t>(0x591E4Eu));
            if (GPR_U64(c, a0) != GPR_U64(c, v1))
            {
                r.s32(v1, 0xCC0000u);
                g.write<uint8_t>(kGate, 0);
            }
            return done(g);
        }
    }

    namespace
    {
        // BA26B0. Role inferred from the code (docs/GAME_PLAYERS.md, restart preparation): one step of a player's
        // state machine. P = the player record: +0x18 (u16) status, +0x1C (word) timer, +0x16 / +0x4E bytes, +0x04
        // pointer. A status in {16, 10, 9, 5, 1} enters the step; the global byte 0x591F24 then selects: 0 -> timer test
        // (timer < 4864, else 0xA0C770(P, 768) and a 71/0 write); 2, 6, 3 -> compare the record's id byte with 0x591E4D.
        // The timer path runs 0xA0C770(P, 256); when it is nonzero the timer is cleared and 0x209A00(P+4, 447, 0) and
        // 0x207390(P+4, 6) run, then the record is set to status 19 and byte +0x16 = 253, byte +0x4E = 8.
        // Resumable (four guest calls through the table); wholeRam because it writes the record's fields.
        // Footprint: 32-byte frame (s0 as 128 bits at +0, ra at +16); the scratch registers as each path leaves them.
        Result restartStateStep(Guest &g)
        {
            constexpr uint32_t kCheck = 0xA0C770u;
            constexpr uint32_t kSetupA = 0x209A00u;
            constexpr uint32_t kSetupB = 0x207390u;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 32;
            if ((sp & 15) || !Guest::isPlainRam(sp, 32))
                return Result::Declined;
            g.write128(sp + 0, g.reg128(s0));
            g.write64(sp + 16, g.reg64(ra));
            const uint32_t p = g.reg(a0);
            r.u64(s0, r(a0));
            auto leave = [&](uint32_t jrPc) {
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto call = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };

            // the status test: v1 holds the constant of each test (the last one, 1, when none matches)
            const uint32_t status = g.read<uint16_t>(p + 24);
            r.z32(a0, status);
            bool entered = false;
            for (uint32_t k : {16u, 10u, 9u, 5u, 1u})
            {
                r.s32(v1, k);
                if (status == k)
                {
                    entered = true;
                    break;
                }
            }
            if (!entered)
                return leave(0xBA27E8u);

            // mode byte 0x591F24: 0 -> timer block, 2/6/3 -> id compare, anything else -> the timer block's successor
            r.s32(v1, 0x590000u);
            const uint32_t mode = g.read<uint8_t>(0x591F24u);
            r.z32(a0, mode);
            if (mode != 0)
            {
                bool idMode = false;
                for (uint32_t k : {2u, 6u, 3u})
                {
                    r.s32(v1, k);
                    if (mode == k)
                    {
                        idMode = true;
                        break;
                    }
                }
                if (idMode)
                {
                    // id compare (both outcomes return)
                    r.s32(v1, 0x590000u);
                    r.z32(a0, g.read<uint8_t>(p + 0));
                    r.z32(v1, g.read<uint8_t>(0x591E4Du));
                    return leave(0xBA27E8u);
                }
                r.s32(v0, g.read<uint32_t>(p + 28)); // delay slot of `b 0xBA2764`
            }
            else
            {
                r.s32(v0, g.read<uint32_t>(p + 28));
            }

            // timer block (0xBA2764): timer < 4864 goes to the setup, else the first check
            r.u64(v0, int64_t(GPR_S32(c, v0)) < 4864 ? 1 : 0);
            if (GPR_U64(c, v0) == 0)
            {
                r.u64(a0, r(s0));
                r.s32(a1, 768); // delay slot of the jal
                if (!call(kCheck, 0xBA2774u))
                    return Result::Resumed;
                if (GPR_U64(c, v0) != 0)
                {
                    r.s32(v1, 71);
                    g.write<uint8_t>(p + 22, 71);
                    g.write<uint16_t>(p + 24, 0); // delay slot of the b to the epilogue
                    return leave(0xBA27E8u);
                }
            }

            // setup block (0xBA2794): the second check with 256; zero returns at once
            r.u64(a0, r(s0));
            r.s32(a1, 256); // delay slot of the jal
            if (!call(kCheck, 0xBA2798u))
                return Result::Resumed;
            if (GPR_U64(c, v0) == 0)
                return leave(0xBA27E8u);

            g.write<uint32_t>(p + 28, 0); // sw zero,28(s0)
            r.s32(a1, 447);
            r.s32(a0, g.read<uint32_t>(p + 4));
            r.u64(a2, 0); // delay slot of the jal
            if (!call(kSetupA, 0xBA27B4u))
                return Result::Resumed;
            r.s32(a0, g.read<uint32_t>(p + 4));
            r.s32(a1, 6); // delay slot of the jal
            if (!call(kSetupB, 0xBA27C0u))
                return Result::Resumed;
            r.s32(v1, 8);
            r.s32(a0, 253);
            g.write<uint8_t>(p + 78, 8);
            r.s32(v1, 19);
            g.write<uint8_t>(p + 22, 253);
            g.write<uint16_t>(p + 24, 19);
            return leave(0xBA27E8u);
        }
    }

    namespace
    {
        // BFE750. Role inferred from the code: a sweep over the 23 records of the 576-byte table at 0x58E5B0 (the
        // squad records of 0xBC2A30). A record is handled when the byte at *(record+4)+44 is set; its status
        // bytes +0x16 (u8) and +0x18 (u16) are then set from the state: a first check 0xBF7550(record) (zero leads
        // to the code of the status 163/130 for 0x9832C0, nonzero to the 0x9B3070 / 0xA0C770 pair), and the
        // sub-cases write 50, 72, 225 or 13 and clear +0x18. Written as a small state machine of named steps:
        // each taken backward branch of the original (the loop, and the jumps between the steps) is a checkpoint.
        // Footprint: 48-byte frame (s0 at +0, s1 at +16, ra at +32); the scratch registers as the last step leaves them.
        Result sweepSquadRecords(Guest &g)
        {
            constexpr uint32_t kFirstCheck = 0xBF7550u;
            constexpr uint32_t kSetStatus = 0x9832C0u;
            constexpr uint32_t kPair = 0x9B3070u;
            constexpr uint32_t kCheckB = 0xA0C770u;
            constexpr uint32_t kCardTable = 0xCBCDE2u; // byte compared with record +0
            enum class Step { Top, Flag1, Flag2, Call1, Mid, Call2, Diff, Equal, Big, Next };
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp = g.sp() - 48;
            if ((sp & 15) || !Guest::isPlainRam(sp, 48))
                return Result::Declined;
            g.write128(sp + 0, g.reg128(s0));
            g.write128(sp + 16, g.reg128(s1));
            g.write64(sp + 32, g.reg64(ra));
            auto leave = [&]() {
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                c->branch_pc = 0xBFE87Cu; // jr ra
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto call = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };
            auto back = [&](uint32_t site, uint32_t target) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.backEdge(target);
            };

            r.s32(s1, 0x58E5B0u); // lui s1,0x59 ; addiu s1,s1,-6736
            r.u64(s0, 0);
            Step step = Step::Top;
            for (;;)
            {
                const uint32_t rec = GPR_U32(c, s1); // the record of this round
                switch (step)
                {
                case Step::Top:
                {
                    // the record's pointer at +4, and the byte at pointer+44 decides whether it is handled
                    const uint32_t ptr = g.read<uint32_t>(rec + 4);
                    r.s32(v1, ptr);
                    r.z32(v1, g.read<uint8_t>(ptr + 44));
                    step = GPR_U64(c, v1) == 0 ? Step::Next : Step::Flag1;
                    break;
                }
                case Step::Flag1:
                {
                    const uint8_t first = g.read<uint8_t>(rec + 0);
                    r.z32(v1, first);
                    step = first != 0 ? Step::Call1 : Step::Flag2;
                    break;
                }
                case Step::Flag2:
                {
                    // +0x16 == 225 goes to the first check; otherwise 225 is stored, +0x18 = 13
                    const uint8_t status = g.read<uint8_t>(rec + 22);
                    r.z32(a0, status);
                    r.s32(v1, 225);
                    if (status == 225)
                    {
                        step = Step::Call1;
                    }
                    else
                    {
                        g.write<uint8_t>(rec + 22, 225);
                        r.s32(v1, 13);
                        g.write<uint16_t>(rec + 24, 13);
                        step = Step::Next;
                    }
                    break;
                }
                case Step::Call1:
                {
                    r.u64(a0, r(s1)); // delay slot: a0 = record
                    if (!call(kFirstCheck, 0xBFE7A8u))
                        return Result::Resumed;
                    if (GPR_U64(c, v0) != 0)
                    {
                        // bnezl taken: its delay slot a0 = the record's u16 at +38
                        r.z32(a0, g.read<uint16_t>(GPR_U32(c, s1) + 38));
                        step = Step::Big;
                    }
                    else
                    {
                        step = Step::Mid;
                    }
                    break;
                }
                case Step::Mid:
                {
                    // +0x16 == 163 or 130 goes to the second, otherwise the record is done
                    r.z32(a0, g.read<uint8_t>(rec + 22));
                    r.s32(v1, 163);
                    if (GPR_U64(c, a0) == 163)
                    {
                        step = Step::Call2;
                    }
                    else
                    {
                        r.s32(v1, 130);
                        step = GPR_U64(c, a0) == 130 ? Step::Call2 : Step::Next;
                    }
                    break;
                }
                case Step::Call2:
                {
                    // compare the record's byte +0 with the byte at 0xCBCDE2 (lui v0,0xcc first)
                    r.s32(v0, 0xCC0000u);
                    r.z32(v1, g.read<uint8_t>(rec + 0));
                    r.z32(v0, g.read<uint8_t>(kCardTable));
                    step = GPR_U64(c, v1) == GPR_U64(c, v0) ? Step::Equal : Step::Diff;
                    break;
                }
                case Step::Equal:
                {
                    r.u64(a0, r(s1));
                    r.s32(a1, 55); // delay slot
                    if (!call(kSetStatus, 0xBFE7F0u))
                        return Result::Resumed;
                    r.s32(v1, 50);
                    g.write<uint8_t>(GPR_U32(c, s1) + 22, 50);
                    g.write<uint16_t>(GPR_U32(c, s1) + 24, 0);
                    step = Step::Next;
                    break;
                }
                case Step::Diff:
                {
                    r.u64(a0, r(s1));
                    r.s32(a1, 55); // delay slot
                    if (!call(kSetStatus, 0xBFE80Cu))
                        return Result::Resumed;
                    r.s32(v1, 72);
                    g.write<uint8_t>(GPR_U32(c, s1) + 22, 72);
                    g.write<uint16_t>(GPR_U32(c, s1) + 24, 0);
                    step = Step::Next;
                    break;
                }
                case Step::Big:
                {
                    // a0 = the u16 at +38 (set by Call1), a1 = the u16 at +40 (delay slot)
                    r.z32(a1, g.read<uint16_t>(rec + 40));
                    if (!call(kPair, 0xBFE838u))
                        return Result::Resumed;
                    r.z32(v1, GPR_U32(c, v0) & 0xFFFFu);
                    r.u64(at, GPR_U64(c, v1) < 16385 ? 1 : 0);
                    if (GPR_U64(c, at) == 0)
                    {
                        if (back(0xBFE848u, 0xBFE7B8u))
                            return Result::Resumed;
                        step = Step::Mid;
                        break;
                    }
                    r.u64(a0, r(s1));
                    r.s32(a1, 768); // delay slot
                    if (!call(kCheckB, 0xBFE854u))
                        return Result::Resumed;
                    if (GPR_U64(c, v0) == 0)
                    {
                        if (back(0xBFE85Cu, 0xBFE7D8u))
                            return Result::Resumed;
                        step = Step::Call2;
                    }
                    else
                    {
                        if (back(0xBFE864u, 0xBFE7B8u))
                            return Result::Resumed;
                        step = Step::Mid;
                    }
                    break;
                }
                case Step::Next:
                {
                    // i += 1; s1 += 576 (delay slot, before the decision); loop while i < 23
                    r.s32(s0, GPR_U32(c, s0) + 1);
                    r.u64(v1, GPR_S64(c, s0) < 23 ? 1 : 0);
                    r.s32(s1, rec + 576);
                    if (GPR_U64(c, v1) == 0)
                        return leave();
                    if (back(0xBFE828u, 0xBFE76Cu))
                        return Result::Resumed;
                    step = Step::Top;
                    break;
                }
                }
            }
        }
    }

    void addW21Rewrites()
    {
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t maxCycles, uint32_t stackBytes, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w21", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = maxCycles, .maxCheckpoints = 0,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = false;
            add(r);
        };
        // excluded 14/12: the match with a human player diverges with it alone (bisection to vb5200, 14/12)
        // leaf("Pes6Player_DribbleLevel", 0x962BC0, dribbleLevel, 16, 48, 1u << v0);
        // resumable (guest calls and backward branches are checkpoints): not atomic, the cycles come from the checkpoints
        auto resumable = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t stackBytes, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w21", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        resumable("Pes6Match_ExpireStrategyNine", 0x984AD0, strategyNineExpires, 0);
        // excluded 14/12: the game stops with it alone at vb4450 (ra corrupted)
        // resumable("Pes6Match_ScanScaledRecords", 0xBC2A30, scanScaledRecords, 80, 1u << v0);
        resumable("Pes6Match_CheckPlayerLimits", 0xA502C0, checkPlayerLimits, 32, 1u << v0);
        resumable("Pes6Match_UpdateSubstitutionFlags", 0xC32210, updateSubstitutionFlags, 48, 1u << v0);
        resumable("Pes6Match_ValidateRecordPairGate", 0xBF0580, gateRecordPair, 0);
        resumable("Pes6Player_RestartStateStep", 0xBA26B0, restartStateStep, 32, 0);
        // excluded 14/12: the game stops right after it (ra overwritten with a float), human match vb6800
        // resumable("Pes6Match_SweepSquadRecords", 0xBFE750, sweepSquadRecords, 48, 0);
    }
}
