// Match overlay, group c05: a sector lookup table and a coarse reach test. Written from the disassembly and
// restructured by hand; roles are inferred from the code unless a name comes from docs/function_names.tsv.
// Every register the original leaves is reproduced: the SET_GPR_* helpers keep the upper 64 bits, as the
// recompiled code does, so only the low halves are written.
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
        };

        // Frame of a function that calls out: ra at raOffset, then the saved s-registers 16 bytes apart below it
        // (s0 at the bottom). enter() writes them; restoreAndReturn() reads them back and returns.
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

        // A guest call at a JAL site, and a backward branch that is a checkpoint (see rewrite.h).
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // DIV: LO = quotient, HI = remainder, both sign-extended from 32 bits. The divisor is never zero here.
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
            c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
        }

        // 950A00. Role inferred: Pes6Player_PickSectorCandidate. a0 = a heading (0x10000 = a turn), a1 = the number
        // of candidates (low byte), a2 = a threshold (low byte). The heading, moved half a sector forward (4096),
        // falls in one of eight 1/8-turn sectors. The frame keeps the eight words of the table at 0xC9A370; the
        // sector's word is the base of a list of candidate bytes, 255 ends the list. The first candidate whose
        // threshold byte (0xCB5374 + candidate) is not above a2 gives its halfword at 0xCA9950 + 2 * candidate;
        // no such candidate gives 0xFFFF. Leaf function: one backward branch per candidate skipped.
        Result pickSectorCandidate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t entrySp = g.sp();
            const uint32_t table = entrySp - 32;
            if (!Guest::isPlainRam(table, 32)) return Result::Declined;

            // Frame copy of the table. The prologue loads it through f1, f5, f0, f4, f3, f2, f1, f0, so those
            // registers end up holding the last words read (f0 = word 7, f1 = word 6, f5 = word 1, ...).
            uint32_t words[8];
            for (int k = 0; k < 8; ++k)
            {
                words[k] = g.read<uint32_t>(0xC9A370u + 4 * k);
                g.write<uint32_t>(table + 4 * k, words[k]);
            }
            c->f[0] = std::bit_cast<float>(words[7]);
            c->f[1] = std::bit_cast<float>(words[6]);
            c->f[2] = std::bit_cast<float>(words[5]);
            c->f[3] = std::bit_cast<float>(words[4]);
            c->f[4] = std::bit_cast<float>(words[3]);
            c->f[5] = std::bit_cast<float>(words[1]);

            // Sector of the shifted heading: bits 13..15 of its low 16 bits.
            r.s32(spr, table);
            const uint32_t shifted = (r.u32(a0) & 0xFFFFu) + 4096u;
            r.s32(v1, shifted);
            const uint32_t sector = (shifted & 0xFFFFu) >> 13;
            r.u64(a3, r.u32(a1) & 0xFFu);     // candidate count
            r.u64(a2, r.u32(a2) & 0xFFu);     // threshold
            r.s32(t0, words[sector]);         // list base: the word just stored in the frame
            r.u64(t1, 0);                     // candidate index
            r.s32(a0, 255);
            r.s32(v1, 0xCB52A0u);             // base of the threshold table

            for (;;)
            {
                // Scan head. Stop once every candidate has been read: no answer.
                r.u64(v0, r.s(t1) < r.s(a3));
                if (!r(v0))
                {
                    r.s32(v0, 0xFFFF);
                    break;
                }
                const uint32_t entry = r.u32(t0) + r.u32(t1);
                r.s32(v0, entry);
                const uint8_t candidate = g.read<uint8_t>(entry);
                r.u64(a1, candidate);
                if (candidate == 255)
                {
                    // End of the list: no answer.
                    r.s32(v0, 0xFFFF);
                    break;
                }
                // Its threshold: the first candidate whose threshold is reached by a2 gives the answer.
                r.s32(v0, r.u32(v1) + candidate);
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 212));
                r.u64(at, r.s(a2) < r.s(v0));
                if (!r(at))
                {
                    r.s32(v1, 2u * candidate);
                    r.u64(v0, g.read<uint16_t>(0xCA9950u + 2u * candidate));
                    break;
                }
                // Next candidate: the increment sits in the delay slot of the backward branch.
                r.s32(t1, r.u32(t1) + 1);
                PES6_BACK(0x950AE0, 0x950AA8);
            }

            r.s32(spr, entrySp);
            c->branch_pc = 0x950B10;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // A0FB60. Role inferred: Pes6Player_IsWithinCoarseReach. The player (a0) reads its side byte (+0x13) and
        // picks an entry of the 0x591E4F table (255 = none, index 1; else the entry modulo 23). The squad record of
        // that index (576 bytes from 0x58E5B0) gives a byte b; the player's halfword at +0x128 + 2b and word at
        // +0x158 + 4b are used for a coarse heading test (9B30B0, Pes6Heading_DistanceCoarse) against the player's
        // heading at +0x10C. The result is 1 when that distance is below 49 and the unsigned word +0x158 + 4b is
        // below the word at +0x110, or below 0x14400; otherwise 0.
        Result isWithinCoarseReach(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s0, r(a0));
            const uint32_t player = r.u32(s0);

            // Side byte, flipped, picks a byte of the 0x591E4F table.
            const uint8_t entry = g.read<uint8_t>(0x591E4Fu + 2u * (g.read<uint8_t>(player + 0x13) ^ 1u));
            if (entry == 255)
                r.u64(a0, 1);
            else
            {
                divide(c, entry, 23);   // LO and HI as the DIV instruction leaves them
                r.u64(a0, c->hi);
            }

            // Squad record of that index; its first byte b addresses the player's halfword and word slots.
            const uint32_t record = 0x58E5B0u + 576u * r.u32(a0);
            const uint8_t b = g.read<uint8_t>(record);
            r.s32(v0, player + 2u * b);
            r.s32(v1, player + 4u * b);
            r.s32(s1, g.read<uint32_t>(r.u32(v1) + 344));
            r.u64(a1, g.read<uint16_t>(r.u32(v0) + 296));
            r.u64(a0, g.read<uint16_t>(player + 268));    // delay slot of the call
            PES6_CALL(0x9B30B0, 0xA0FBDC);

            // The coarse distance, 16 bits.
            const uint64_t distance = r.u32(v0) & 0xFFFFu;
            r.u64(v0, distance);
            r.u64(at, r.s(v0) < 49);
            if (!r(at))
                r.u64(v0, 0);
            else
            {
                r.s32(v0, g.read<uint32_t>(player + 0x110));
                r.u64(v0, r(s1) < r(v0));
                if (r(v0))
                    r.s32(v0, 1);
                else
                {
                    // Second chance: the word is below 0x14400 (lui 1 + ori 0x4400).
                    r.s32(at, 0x10000);
                    r.u64(at, 0x14400u);
                    r.u64(at, r(s1) < r(at));
                    r.u64(v0, r(at));
                }
            }
            return frame.restoreAndReturn(0xA0FC30);
        }

        // 9627B0. Role inferred: Pes6Squad_FindOnPitchByKey. a0 selects one of two squads of eleven 576-byte records
        // (low byte 0: the record at 0x58E7F0, else the one at 0x5900B0); a1 low byte is the key. For each record
        // on the pitch (IsOnPitch, 0xBDB8B0), the byte at +17 is compared with the halfwords at +340, +342, +344 of
        // the 360-byte entry 0x5A2020 + 360 * (byte at +18); a match whose byte at entry + k + 346 equals the key
        // answers with the record's first byte. Otherwise the answer is 0.
        Result findOnPitchByKey(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(v0, r.u32(a0) & 0xFFu);
            r.s32(s2, r(v0) != 0 ? 0x5900B0u : 0x58E7F0u);   // first record of the selected squad
            r.u64(s0, r.u32(a1) & 0xFFu);                    // key
            r.u64(s1, 0);                                    // record counter
            for (;;)
            {
                // Record on the pitch?
                r.u64(a0, r(s2));
                PES6_CALL(0xBDB8B0, 0x9627E8);
                if (r(v0) != 0)
                {
                    r.u64(a1, g.read<uint8_t>(r.u32(s2) + 18));
                    r.u64(v1, g.read<uint8_t>(r.u32(s2) + 17));
                    r.s32(v0, 0x5A2020u);
                    r.u64(a2, 0);
                    const uint32_t entry = 0x5A2020u + 360u * r.u32(a1);
                    r.s32(a0, entry);
                    r.s32(a1, entry);
                    // Scan the three halfwords of the entry (a1 walks them, a2 counts them).
                    for (;;)
                    {
                        r.u64(v0, g.read<uint16_t>(r.u32(a1) + 340));
                        if (r(v1) == r(v0))
                        {
                            r.s32(v0, r.u32(a0) + r.u32(a2));
                            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 346));
                            if (r(s0) == r(v0))
                            {
                                // Key found: the answer is the record's first byte.
                                r.u64(v0, g.read<uint8_t>(r.u32(s2)));
                                return frame.restoreAndReturn(0x962888);
                            }
                            PES6_BACK(0x96286C, 0x962838);   // key differs: next halfword
                        }
                        r.s32(a2, r.u32(a2) + 1);
                        r.u64(v0, r.s(a2) < 3);
                        r.s32(a1, r.u32(a1) + 2);
                        if (!r(v0)) break;
                        PES6_BACK(0x962844, 0x962828);
                    }
                }
                // Next record: the add to s2 sits in the delay slot of the loop branch.
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v0, r.s(s1) < 11);
                r.s32(s2, r.u32(s2) + 576);
                if (!r(v0)) break;
                PES6_BACK(0x962858, 0x9627E8);
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0x962888);
        }
    }

    void addC05Rewrites()
    {
        auto c05 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "cr05", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        c05("Pes6Player_PickSectorCandidate", 0x950A00, pickSectorCandidate, 1u << v0);
        c05("Pes6Player_IsWithinCoarseReach", 0xA0FB60, isWithinCoarseReach, 1u << v0);
        c05("Pes6Squad_FindOnPitchByKey", 0x9627B0, findOnPitchByKey, 1u << v0);
    }
}
