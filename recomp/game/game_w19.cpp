// Match overlay (game.ovl), group "w19": hand-written rewrites of eight overlay functions. Each one keeps the
// original's results, its stack bytes, its scratch registers (including HI/LO and the FCR31 compare bit) and its
// emulated time: callees are called through the function table, backward branches are checkpoints.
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

        // Match state of the overlay (all in resident RAM).
        constexpr uint32_t kMatchMode = 0x591C09;       // 5 = network game
        constexpr uint32_t kPairTable = 0x591E4F;       // per side pair of player slots (2 bytes each)
        constexpr uint32_t kSecondPairTable = 0x591E50; // the same pairs, the second list
        constexpr uint32_t kPlayers = 0x58E5B0;         // player records, 0x240 bytes each
        constexpr uint32_t kPlayerStride = 0x240;

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.xx.s and bc1t/bc1f read the condition bit of FCR31 (bit 23)
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Saves: ra at sp+raOffset, the callee-saved s registers below it, f20.. at sp. Restored on return only, so a
        // scheduler stop leaves the frame live for the original's continuation.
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

        // A jal at `site` whose delay slot has run. false = the callee or the scheduler stopped: the rewrite returns.
        bool callAt(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at `site` to `head` (its delay slot has run): true = the scheduler stopped here.
        bool loopAt(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // jr ra of a function that makes no call and no backward branch.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // div by a positive constant: LO = quotient, HI = remainder, both sign-extended to 64 bits. Returns HI.
        uint64_t divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
            return c->hi;
        }

        // 0xAA3540, leaf. Role inferred: returns a word of the caller's table (a0) for the player paired with the
        // caller's side. The side byte is at +0x13 of a0; the pair of the other side sits at 0x591E4F + 2 * (side ^ 1)
        // and holds a player slot (255 = none, which maps to slot 1). The player record is 0x240 bytes at 0x58E5B0,
        // its byte at +0x16 selects the second pair list (0x591E50) when it is 16. The result is the word at
        // (a0 + 4 * slot byte + 0x158). In a network game (mode byte 5) a pair outside 1..22 returns 0x57E40000.
        Result pairedPlayerWord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t table = r.u32(a0);
            const uint32_t pairOffset = 2u * (g.read<uint8_t>(table + 0x13) ^ 1u);
            if (g.read<uint8_t>(kMatchMode) == 5)
            {
                const uint32_t pair = g.read<uint8_t>(kPairTable + pairOffset);
                const bool usable = pair > 0 && pair < 23;
                r.u64(at, usable ? 1 : 0);
                if (!usable)
                {
                    // sentinel: at = 0, v1 = pair offset, a1 = 0; the slot and the table are not read
                    r.s32(v0, 0x57E40000u);
                    r.s32(v1, pairOffset);
                    r.u64(a1, 0);
                    return leafReturn(g, 0xAA3648);
                }
            }
            r.s32(a2, pairOffset);
            const uint32_t first = g.read<uint8_t>(kPairTable + pairOffset);
            const uint32_t slot = first == 255 ? 1 : uint32_t(divide(c, int32_t(first), 23));
            const uint32_t rec = kPlayers + kPlayerStride * slot;
            const uint32_t role = g.read<uint8_t>(rec + 0x16);
            uint32_t record = rec;
            if (role == 16)
            {
                const uint32_t second = g.read<uint8_t>(kSecondPairTable + pairOffset);
                const uint32_t slot2 = second == 255 ? 1 : uint32_t(divide(c, int32_t(second), 23));
                record = kPlayers + kPlayerStride * slot2;
                r.s32(v1, kPlayerStride * slot2);
            }
            else
            {
                r.s32(v1, role);
            }
            r.s32(a1, record);
            const uint32_t slotByte = g.read<uint8_t>(record);
            r.s32(v0, g.read<uint32_t>(table + (slotByte << 2) + 0x158));
            return leafReturn(g, 0xAA3648);
        }

        // 0xAB4270, Pes6Player_ComputeReachScale (name from docs/function_names.tsv). Role: a floating-point
        // multiplier from two squad attributes. The squad entry is at 0x592980 + 26880 * b(+0x12) + 840 * b(+0x11).
        // Its byte at +0x72 (& 127) is passed to 0x288670 (a modulo helper) and added to the byte at +0x71 (& 127);
        // below 121 the multiplier is the float at the pointer stored at gp-0x7EA4, else it is that float times
        // (sum + 1024) divided by 1024.
        Result computeReachScale(Guest &g)
        {
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            r.u64(s0, r(a0));
            const uint32_t squad = 0x592980u;
            const uint32_t b11 = g.read<uint8_t>(player + 0x11);
            const uint32_t b12 = g.read<uint8_t>(player + 0x12);

            // registers as the original has them at its jal to 0x288670 (a0 = the masked attribute, a1 = 40)
            const uint32_t entry = squad + 26880u * b12;
            const uint32_t attrA = g.read<uint8_t>(entry + 840u * b11 + 0x72);
            r.s32(v0, attrA);
            r.s32(v1, entry);
            r.s32(a0, attrA & 0x7Fu);
            r.s32(a1, 40);
            r.s32(a2, squad);
            r.s32(a3, b12);
            if (!callAt(g, 0x288670, 0xAB42C8))
                return Result::Resumed;
            const uint32_t modulo = r.u32(v0);

            // the second attribute, read again after the call
            const uint32_t b12n = g.read<uint8_t>(player + 0x12);
            const uint32_t b11n = g.read<uint8_t>(player + 0x11);
            const uint32_t entryN = squad + 26880u * b12n;
            r.s32(a2, 105u * b12n);
            r.s32(a1, squad);
            r.s32(a0, entryN);
            const uint32_t attrB = g.read<uint8_t>(entryN + 840u * b11n + 0x71) & 0x7Fu;
            r.s32(v1, attrB);
            const uint32_t sum = attrB + modulo;
            const bool low = int32_t(sum) < 121;
            r.u64(at, low ? 1 : 0);
            if (low)
            {
                const uint32_t ptr = g.read<uint32_t>(r.u32(gp) - 0x7EA4u);
                r.s32(v0, ptr);
                c->f[0] = g.read<float>(ptr);
            }
            else
            {
                // mtc1 v0,f1 ; cvt.s.w f2,f1 : the biased sum as a float
                const uint32_t biased = sum + 1024u;
                r.s32(v0, biased);
                c->f[2] = ps2::fromInt(int32_t(biased));
                const uint32_t ptr = g.read<uint32_t>(r.u32(gp) - 0x7EA4u);
                r.s32(v1, ptr);
                r.s32(v0, 0x44800000u);
                c->f[1] = ps2::mul(g.read<float>(ptr), c->f[2]);
                c->f[0] = g.fdiv(c->f[1], std::bit_cast<float>(0x44800000u));
            }
            return frame.restoreAndReturn(0xAB4364);
        }

        // 0xA09C00, Pes6Player_TryStartSharpTurn (name from the TSV). Role: starts a mirrored sharp turn when the
        // requested direction (a2) differs enough from the facing. 0x9B30B0 gives the coarse angle (a0 = +0x26);
        // at 80 or more the function writes the turn flag byte of the motion record and the turn parameters
        // and starts motions 0xB7 or 0xBB through 0x209A00, then 0xA9DFF0 and 0x207390.
        Result tryStartSharpTurn(Guest &g)
        {
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.u64(s0, r(a2));
            r.s32(a0, g.read<uint16_t>(player + 0x26));
            if (!callAt(g, 0x9B30B0, 0xA09C20))
                return Result::Resumed;
            if ((r.u32(v0) & 0xFFFFu) < 80)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA09CF0);
            }
            // the angle difference (requested direction in s1 = the a1 argument, masked), and the flag byte of the
            // motion record (store through the pointer at +4)
            const uint32_t spread = (r.u32(s1) & 0xFFFFu) - g.read<uint16_t>(player + 0x26);
            const uint32_t spreadMasked = (spread + 0x10000u) & 0xFFFFu;
            const uint32_t motion = g.read<uint32_t>(player + 4);
            g.write<uint8_t>(motion + 45, spreadMasked >= 0x8001u ? 1 : 0);
            const uint32_t b92 = g.read<uint8_t>(player + 92);
            const int32_t budget = 4864 - int32_t(12u * b92);
            const uint32_t limit = g.read<uint32_t>(player + 28);
            r.s32(a3, g.read<uint16_t>(player + 0x26));
            r.s32(a2, 4);
            r.s32(v1, 12u * b92);
            r.s32(v0, uint32_t(budget));
            r.u64(at, budget < int32_t(limit) ? 1 : 0);
            r.s32(a0, g.read<uint32_t>(player + 4));
            r.s32(a1, budget < int32_t(limit) ? 183 : 187);
            if (!callAt(g, 0x209A00, budget < int32_t(limit) ? 0xA09C94 : 0xA09CA8))
                return Result::Resumed;
            r.s32(v0, g.read<uint32_t>(player + 28));
            r.s32(a0, player);
            r.s32(a1, 180);
            g.write<uint32_t>(player + 32, r.u32(v0));
            if (!callAt(g, 0xA9DFF0, 0xA09CBC))
                return Result::Resumed;
            g.write<uint16_t>(player + 56, uint16_t(r.u32(v0)));
            g.write<uint16_t>(player + 54, uint16_t(r.u32(s1)));
            g.write<uint16_t>(player + 52, uint16_t(r.u32(s0)));
            r.s32(a0, g.read<uint32_t>(player + 4));
            r.s32(a1, 4);
            if (!callAt(g, 0x207390, 0xA09CD4))
                return Result::Resumed;
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xA09CF0);
        }

        // 0xA0DF40, Pes6Player_ProbeRoleRecord (role inferred). Calls 0xAFBAB0 on the byte at +0 of its argument; a
        // result other than 255 is called again and taken modulo 23 as a player slot (the value 255 means slot 1). The
        // player record at 0x58E5B0 + 0x240 * slot then decides: role 137 checks two bytes and a word, roles 132, 158,
        // 48 and 131 answer 1, the rest answer 1 when the record's word at +4 has a halfword of 440 or 636 at +0x30.
        Result probeRoleRecord(Guest &g)
        {
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t argument = r.u32(a0);
            r.u64(s0, r(a0));
            const uint32_t key = g.read<uint8_t>(argument);
            r.s32(a0, key);
            if (!callAt(g, 0xAFBAB0, 0xA0DF50))
                return Result::Resumed;
            const uint32_t first = r.u32(v0) & 0xFFu;
            r.s32(v1, first);
            r.s32(v0, 255);
            uint32_t slot = 1;
            if (first == 255)
            {
                r.s32(a0, 1);
            }
            else
            {
                r.s32(a0, g.read<uint8_t>(argument));
                if (!callAt(g, 0xAFBAB0, 0xA0DF68))
                    return Result::Resumed;
                const uint32_t second = r.u32(v0) & 0xFFu;
                r.s32(v1, second);
                r.s32(v0, 23);
                slot = uint32_t(divide(c, int32_t(second), 23));
                r.u64(a0, c->hi);
            }
            const uint32_t rec = kPlayers + kPlayerStride * slot;
            r.s32(a0, rec);
            const uint32_t role = g.read<uint8_t>(rec + 0x16);
            r.s32(v1, role);

            if (role == 137)
            {
                const uint32_t recByte = g.read<uint8_t>(rec);
                if (recByte == g.read<uint8_t>(0x591E19))
                {
                    const bool small = g.read<uint32_t>(rec + 0x114) < 256u;
                    r.u64(at, small ? 1 : 0);
                    if (small)
                    {
                        const uint32_t p = g.read<uint32_t>(r.u32(gp) - 0x7DFCu);
                        const bool under = int32_t(g.read<uint32_t>(p + 0x50)) < 4096;
                        r.u64(at, under ? 1 : 0);
                        if (under)
                        {
                            // the record is not a match for the probe: v1 = its slot byte, result 0
                            r.s32(v1, recByte);
                            r.u64(v0, 0);
                            return frame.restoreAndReturn(0xA0E05C);
                        }
                    }
                }
            }
            else if (role == 132 || role == 158 || role == 48 || role == 131)
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xA0E05C);
            }

            // shared tail: the halfword at +0x30 of the record's word at +4
            r.s32(v1, g.read<uint32_t>(rec + 4));
            const uint32_t halfword = g.read<uint16_t>(r.u32(v1) + 0x30);
            r.s32(v1, halfword);
            r.s32(v0, (halfword == 440 || halfword == 636) ? 1 : 0);
            return frame.restoreAndReturn(0xA0E05C);
        }

        // 0xB07750 (role inferred): two helper calls with float arguments (f12, f13) and a window test. The first
        // helper (0xBBB990) gives a value that is added to f21 and multiplied by the halfword at +0x14; if that
        // product is at most the constant 0xC6526400 the second helper (0xBBB9C0) runs and its result, added to f20,
        // truncated and made positive, must be below 0x446AC000 for the answer to be 1.
        Result timedBallWindow(Guest &g)
        {
            Frame frame{g, 80, 64, 3, 2};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.u64(s0, r(a2));
            c->f[21] = c->f[12];
            c->f[20] = c->f[13];
            r.u64(a0, r(s1));
            r.u64(a1, r(s0));
            if (!callAt(g, 0xBBB990, 0xB07784))
                return Result::Resumed;
            const int32_t first = int32_t(r.u32(v0));
            const int32_t halfword = int16_t(g.read<uint16_t>(record + 0x14));
            c->f[0] = ps2::fromInt(first);
            c->f[2] = ps2::add(c->f[21], c->f[0]);
            r.s32(v1, uint32_t(halfword));
            c->f[1] = ps2::fromInt(halfword);
            c->f[1] = ps2::mul(c->f[1], c->f[2]);
            r.s32(v0, 0xC6526400u);
            c->f[0] = std::bit_cast<float>(0xC6526400u);
            const bool near = r.compare(c->f[1] <= c->f[0]);
            if (!near)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xB07844);
            }
            r.u64(a0, r(s1));
            r.u64(a1, r(s0));
            if (!callAt(g, 0xBBB9C0, 0xB077D4))
                return Result::Resumed;
            c->f[0] = ps2::fromInt(int32_t(r.u32(v0)));
            c->f[0] = ps2::add(c->f[20], c->f[0]);
            int32_t value = ps2::truncToInt(c->f[0]);
            c->f[0] = std::bit_cast<float>(uint32_t(value));
            r.s32(v0, uint32_t(value));
            if (value <= 0)
            {
                value = int32_t(0u - uint32_t(value));
                r.s32(v0, uint32_t(value));
            }
            c->f[0] = std::bit_cast<float>(uint32_t(value));
            c->f[1] = ps2::fromInt(value);
            r.s32(v0, 0x446AC000u);
            c->f[0] = std::bit_cast<float>(0x446AC000u);
            const bool inWindow = r.compare(c->f[1] < c->f[0]);
            r.s32(v0, inWindow ? 1 : 0);
            return frame.restoreAndReturn(0xB07844);
        }

        // 0xBA64E0, Pes6Match_ResetLeadPlayerRecord (role inferred). Clears two match flags, calls 0x9832C0 on the
        // lead player record (0x58E5B0), then for a non-zero flag byte at 0x59237D marks the record's sub-record and
        // with a nonzero argument refreshes its fields, then calls 0x1A58E0 on the record's sub-record. Writes through
        // pointers taken from the record, so the whole RAM is checked.
        Result resetLeadRecord(Guest &g)
        {
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.u64(s1, r(a0));
            g.write<uint8_t>(0x58E5FE, 0);
            r.s32(s0, kPlayers);
            g.write<uint8_t>(0x58E612, 0);
            r.s32(v0, 0x590000u);
            r.s32(a1, 55);
            r.u64(a0, r(s0));
            if (!callAt(g, 0x9832C0, 0xBA6510))
                return Result::Resumed;

            const bool clearPath = g.read<uint8_t>(0x59237Du) == 0;
            if (clearPath)
            {
                const uint32_t sub = g.read<uint32_t>(r.u32(s0) + 4);
                r.s32(v0, sub);
                r.s32(a1, 447);
                g.write<uint8_t>(sub + 44, 0);
                r.s32(a0, g.read<uint32_t>(r.u32(s0) + 4));
                r.s32(a2, 0);
                if (!callAt(g, 0x209A00, 0xBA65BC))
                    return Result::Resumed;
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + 4));
                if (loopAt(g, 0xBA65C4, 0xBA659C))
                    return Result::Resumed;
            }
            else
            {
                const uint32_t sub = g.read<uint32_t>(r.u32(s0) + 4);
                r.s32(v0, sub);
                r.s32(a1, 1);
                r.u64(a0, r(s0));
                g.write<uint8_t>(sub + 44, 1);
                if (!callAt(g, 0xBA65E0, 0xBA6534))
                    return Result::Resumed;
                if (r.u32(s1) != 0)
                {
                    const uint32_t rec = r.u32(s0);
                    const float x = g.read<float>(rec + 108);
                    const uint32_t flags = g.read<uint16_t>(rec + 44);
                    const float y = g.read<float>(rec + 112);
                    r.s32(a0, g.read<uint32_t>(rec + 4));
                    r.s32(a1, 447);
                    r.s32(a2, 0);
                    g.write<uint32_t>(rec + 28, 0);
                    g.write<float>(rec + 224, x);
                    g.write<uint16_t>(rec + 38, uint16_t(flags));
                    const int32_t tx = ps2::truncToInt(x);
                    r.s32(v0, uint32_t(tx));
                    g.write<float>(rec + 232, y);
                    const int32_t ty = ps2::truncToInt(y);
                    g.write<uint32_t>(rec + 152, uint32_t(tx));
                    r.s32(v0, uint32_t(ty));
                    g.write<uint32_t>(rec + 156, uint32_t(ty));
                    c->f[0] = std::bit_cast<float>(uint32_t(ty));
                    c->f[1] = y;
                    if (!callAt(g, 0x209A00, 0xBA6580))
                        return Result::Resumed;
                    r.s32(v1, 224);
                    r.s32(v0, 50);
                    g.write<uint8_t>(rec + 22, 224);
                    g.write<uint16_t>(rec + 24, 50);
                }
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + 4));
            }
            // the sub-record's first word is the argument of the final call, its byte +44 the second
            const uint32_t sub = r.u32(v0);
            r.s32(a0, g.read<uint32_t>(sub));
            r.s32(a1, g.read<uint8_t>(sub + 44));
            if (!callAt(g, 0x1A58E0, 0xBA65A0))
                return Result::Resumed;
            return frame.restoreAndReturn(0xBA65D4);
        }
        // 0xAF83C0 (role inferred): turns the facing of a player (the halfword at +0x26) for the turning motion codes
        // (the halfword at +48 of the motion record at +4): the step is +7168 or -7168 (16-bit), -7168 when the
        // motion record's byte +45 is set. Any other code calls 0xA10250 and answers 0.
        Result turnFacingForMotion(Guest &g)
        {
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            const uint32_t motion = g.read<uint32_t>(player + 4);
            r.s32(a1, motion);
            const uint32_t code = g.read<uint16_t>(motion + 48);
            r.s32(v1, code);
            const bool turning = code == 22 || code == 23 || code == 21 || code == 190 || code == 3 || code == 183 ||
                                 code == 197 || code == 196 || code == 195 || code == 194 || code == 198 || code == 199 ||
                                 code == 182;
            if (!turning)
            {
                r.s32(v0, 182); // the last code the chain compared with
                if (!callAt(g, 0xA10250, 0xAF84DC))
                    return Result::Resumed;
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xAF84EC);
            }
            // flag = -1 when the record's byte +45 is set (movn), else +1; step = (8 * flag - flag) << 10 as 16 bits
            const uint32_t flagByte = g.read<uint8_t>(motion + 45);
            const uint32_t flag = flagByte != 0 ? 0xFFFFFFFFu : 1u;
            const uint32_t step = ((((flag << 3) - flag) << 10)) & 0xFFFFu;
            const uint32_t facing = g.read<uint16_t>(player + 38);
            r.s32(v0, 1);
            r.s32(v1, facing + step);
            r.s32(a1, step);
            r.s32(a2, flag);
            r.s32(a3, flagByte);
            g.write<uint16_t>(player + 38, uint16_t(facing + step));
            return frame.restoreAndReturn(0xAF84EC);
        }

        // 0xAB3CB0, Pes6Player_SetActionFromMotion (role inferred). Tests the record's pointer at +4 through 0x207D10;
        // when that passes it runs 0x2084C0 and sets the action byte (+0x16) and the timer halfword (+0x18) from the
        // motion code (halfword at +4 + 48): 709 -> action 24, timer 4; 447 or 0 -> action 130 (or 7 when the byte at
        // +16 is set) and timer 0 with +28 cleared; 645 -> 17, 35; 678 -> 17, 64; otherwise 24, 16. Answers 1, or 0
        // when the test fails.
        Result setActionFromMotion(Guest &g)
        {
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            r.u64(s0, r(a0));
            r.s32(a0, g.read<uint32_t>(player + 4));
            if (!callAt(g, 0x207D10, 0xAB3CC0))
                return Result::Resumed;
            if (r(v0) == 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xAB3DAC);
            }
            r.s32(a0, g.read<uint32_t>(player + 4));
            if (!callAt(g, 0x2084C0, 0xAB3CD8))
                return Result::Resumed;
            // the record's word at +28 is copied to +32, and the action slot at +26 is reset to 255
            r.s32(a0, g.read<uint32_t>(player + 28));
            r.s32(v1, 255);
            g.write<uint32_t>(player + 32, r.u32(a0));
            g.write<uint16_t>(player + 26, 255);
            const uint32_t motion = g.read<uint32_t>(player + 4);
            const uint32_t code = g.read<uint16_t>(motion + 48);
            r.s32(v1, code);
            if (code == 709)
            {
                r.s32(v1, 24);
                r.s32(v0, 4);
                g.write<uint8_t>(player + 22, 24);
                g.write<uint16_t>(player + 24, 4);
            }
            else if (code == 447 || code == 0)
            {
                g.write<uint32_t>(player + 28, 0);
                if (g.read<uint8_t>(player + 16) != 0)
                {
                    r.s32(v0, 7);
                    g.write<uint8_t>(player + 22, 7);
                }
                else
                {
                    r.s32(v0, 130);
                    g.write<uint8_t>(player + 22, 130);
                }
                g.write<uint16_t>(player + 24, 0);
            }
            else if (code == 645 || code == 678)
            {
                r.s32(v1, 17);
                r.s32(v0, code == 645 ? 35 : 64);
                g.write<uint8_t>(player + 22, 17);
                g.write<uint16_t>(player + 24, uint16_t(code == 645 ? 35 : 64));
            }
            else
            {
                r.s32(v1, 24);
                r.s32(v0, 16);
                g.write<uint8_t>(player + 22, 24);
                g.write<uint16_t>(player + 24, 16);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xAB3DAC);
        }
    }

    void addW19Rewrites()
    {
        // leaves: no guest call and no backward branch, so atomic (their only cost is the call's 8 cycles)
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w19", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = 8, .maxCheckpoints = 0,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // functions with guest calls and backward branches: resumable at each of them (as game_logic4)
        auto resumable = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w19", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        leaf("Pes6Match_ReadPairedPlayerWord", 0xAA3540, pairedPlayerWord, 1u << v0);
        resumable("Pes6Player_ComputeReachScale", 0xAB4270, computeReachScale);
        resumable("Pes6Player_TryStartSharpTurn", 0xA09C00, tryStartSharpTurn, 1u << v0);
        resumable("Pes6Player_ProbeRoleRecord", 0xA0DF40, probeRoleRecord, 1u << v0);
        resumable("Pes6Match_TestTimedBallWindow", 0xB07750, timedBallWindow, 1u << v0);
        resumable("Pes6Match_ResetLeadPlayerRecord", 0xBA64E0, resetLeadRecord);
        resumable("Pes6Player_TurnFacingForMotion", 0xAF83C0, turnFacingForMotion, 1u << v0);
        resumable("Pes6Player_SetActionFromMotion", 0xAB3CB0, setActionFromMotion, 1u << v0);
    }
}
