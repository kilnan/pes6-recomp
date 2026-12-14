// Hand-written rewrites, group "h3": formation geometry and a few small match helpers (overlay "game").
// Every function is a transliteration of the recompiled original (work/gen/game/raw): same registers (full 128-bit
// values), same stack bytes, same cycles (8 per call, 32 per backward branch) and the same calls in the same order.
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

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // mtc1 / mfc1 / lwc1 / swc1 helpers (raw bit moves)
        inline void toFpr(R5900Context *c, int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, 4); }
        inline uint32_t fprBits(const R5900Context *c, int f) { uint32_t b; std::memcpy(&b, &c->f[f], 4); return b; }

        // 0xC16E80. Pitch-space centre of the formation: sums the X/Z formation coordinates of the active slots of a
        // team's formation table (0x5A2020, entries of 0x4E0 bytes per formation, 0x23 per slot group, 10 slots), then
        // scales the means to pitch units (13465 / 8713 offsets). a0 = output (x, z as floats) or 0, a1 = team index.
        Result computeFormationCenter(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp0 = r.u32(spr) - 0x50;
            if (!Guest::isPlainRam(sp0, 0x50)) return Result::Declined;
            // prologue: frame, saves of ra, s2, s1, s0
            r.s32(spr, sp0);
            r.s32(v0, 8);
            g.write64(sp0 + 0x30, r(ra));
            r.s32(v1, sp0 + 0x40);
            g.write128((sp0 + 0x20) & ~0xFu, g.reg128(s2));
            g.write128((sp0 + 0x10) & ~0xFu, g.reg128(s1));
            r.u64(s2, r(a1));
            g.write128(sp0, g.reg128(s0));
            r.u64(s1, r(a0)); // delay slot of the (never taken) beqz v1
            if (r(v1) != 0)
            {
                // clear the 8 scratch bytes at sp+0x40
                for (;;)
                {
                    g.write<uint8_t>(r.u32(v1), 0);
                    r.s32(v0, r.u32(v0) - 1);
                    r.s32(v1, r.u32(v1) + 1);
                    if (r(v0) == 0) break;
                    PES6_BACK(0xC16EBC, 0xC16EA8);
                }
            }
            r.u64(a0, r(s2));
            r.u64(s0, 0);
            PES6_CALL(0xC17D50, 0xC16EC8);

            // after the call: table pointers for the team's formation
            r.u64(a0, r(s2) & 0xFF);
            r.s32(t7, 0x590000);
            r.s32(v1, r.u32(a0) << 4);
            r.u64(t0, r(v0) & 0xFF);
            r.s32(a1, r.u32(v1) - r.u32(a0));
            r.u64(t2, 0);
            r.s32(a0, r.u32(a1) << 2);
            r.s32(v1, 0x5A0000);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(v1, r.u32(v1) + 8224);
            r.s32(a0, r.u32(a0) << 3);
            r.s32(a3, sp0 + 0x4D);
            r.s32(a1, r.u32(v1) + r.u32(a0));
            r.s32(a2, sp0 + 0x44);
            r.u64(a0, g.read<uint8_t>(r.u32(a1) + 1));
            r.s32(t7, r.u32(t7) + 0xFFFFE5B0u);
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 3);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, r.u32(v1) << 1);
            r.s32(a0, 23);
            r.s32(t1, r.u32(a1) + r.u32(v1));
            r.s32(v1, 1);
            r.s32(a1, 255);

        slotLoop: // 0xC16F34: the ten slots
            r.u64(t5, g.read<uint8_t>(r.u32(t1) + 8));
            r.s32(t3, r.u32(t0) + r.u32(t2));
            r.u64(t4, g.read<uint8_t>(r.u32(t1) + 9));
            g.write<uint8_t>(sp0 + 0x4C, uint8_t(r.u32(t5)));
            g.write<uint8_t>(sp0 + 0x4D, uint8_t(r.u32(t4))); // delay slot
            if (r(t3) == r(a1))
            {
                r.u64(t4, r(v1));
            }
            else
            {
                // div t2, a0 (a0 = 23): HI = remainder
                const int32_t divisor = int32_t(r.u32(a0)), dividend = int32_t(r.u32(t2));
                if (divisor != 0)
                {
                    if (divisor == -1 && dividend == INT32_MIN) { c->lo = uint64_t(int64_t(INT32_MIN)); c->hi = 0; }
                    else { c->lo = uint64_t(int64_t(dividend / divisor)); c->hi = uint64_t(int64_t(dividend % divisor)); }
                }
                else { c->lo = dividend < 0 ? 1ull : ~0ull; c->hi = uint64_t(int64_t(dividend)); }
                r.u64(t3, c->hi);
                r.s32(t4, r.u32(t0) + r.u32(t3)); // delay slot of the jump
            }
            // 0xC16F60: is the player of that slot active (+0x2C of the player info)?
            r.s32(t3, r.u32(t4) << 3);
            r.s32(t3, r.u32(t3) + r.u32(t4));
            r.s32(t3, r.u32(t3) << 6);
            r.s32(t3, r.u32(t7) + r.u32(t3));
            r.s32(t3, g.read<uint32_t>(r.u32(t3) + 4));
            r.u64(t3, g.read<uint8_t>(r.u32(t3) + 44));
            if (r(t3) != 0) goto accumulate;
        nextSlot: // 0xC16F80
            r.s32(t2, r.u32(t2) + 1);
            r.u64(t3, r.s(t2) < 10 ? 1 : 0);
            r.s32(t1, r.u32(t1) + 2); // delay slot
            if (r(t3) != 0)
            {
                PES6_BACK(0xC16F88, 0xC16F34);
                goto slotLoop;
            }
            if (r(s0) != 0) goto means;
        output: // 0xC16F98
            if (r(s1) == 0)
            {
                r.u64(ra, g.read<uint64_t>(sp0 + 0x30)); // 0xC17060
                goto epilogue;
            }
            toFpr(c, 1, g.read<uint32_t>(sp0 + 0x40));
            toFpr(c, 0, g.read<uint32_t>(sp0 + 0x44));
            g.write<uint32_t>(r.u32(s1), fprBits(c, 1));
            g.write<uint32_t>(r.u32(s1) + 4, fprBits(c, 0));
            r.u64(ra, g.read<uint64_t>(sp0 + 0x30)); // delay slot
            goto epilogue;
        accumulate: // 0xC16FB8: add the slot's (x, z) bytes into sp+0x40 / sp+0x44
            r.u64(t6, g.read<uint8_t>(sp0 + 0x4C));
            r.s32(s0, r.u32(s0) + 1);
            r.s32(t5, g.read<uint32_t>(sp0 + 0x40));
            r.u64(t4, g.read<uint8_t>(r.u32(a3)));
            r.s32(t3, g.read<uint32_t>(r.u32(a2)));
            r.s32(t5, r.u32(t5) + r.u32(t6));
            g.write<uint32_t>(sp0 + 0x40, r.u32(t5));
            r.s32(t3, r.u32(t3) + r.u32(t4));
            g.write<uint32_t>(r.u32(a2), r.u32(t3)); // delay slot
            PES6_BACK(0xC16FD8, 0xC16F80);
            goto nextSlot;
        means: // 0xC16FE0: sums / count -> pitch units
            toFpr(c, 0, r.u32(s0));
            r.s32(a0, 0x440C0000u);
            r.u64(a0, r(a0) | 0x42AB);
            r.s32(v1, 0x46520000u);
            c->f[3] = FPU_CVT_S_W(int32_t(fprBits(c, 0)));
            r.u64(a1, r(v1) | 0x6400);
            r.s32(v1, 0x43270000u);
            toFpr(c, 1, r.u32(a0));
            toFpr(c, 2, g.read<uint32_t>(sp0 + 0x40));
            c->f[0] = g.fdiv(c->f[1], c->f[3]);
            r.u64(a0, r(v1) | 0xDD8A);
            r.s32(v1, 0x46080000u);
            r.u64(v1, r(v1) | 0x6400);
            c->f[2] = FPU_CVT_S_W(int32_t(fprBits(c, 2)));
            c->f[2] = FPU_MUL_S(c->f[2], c->f[0]);
            toFpr(c, 1, r.u32(a1));
            toFpr(c, 0, r.u32(a0));
            c->f[2] = FPU_SUB_S(c->f[2], c->f[1]);
            c->f[1] = g.fdiv(c->f[0], c->f[3]);
            toFpr(c, 0, uint32_t(FPU_CVT_W_S(c->f[2])));
            toFpr(c, 2, g.read<uint32_t>(r.u32(a2)));
            SET_GPR_U32(c, a0, fprBits(c, 0));
            toFpr(c, 0, r.u32(v1));
            g.write<uint32_t>(sp0 + 0x40, r.u32(a0));
            c->f[2] = FPU_CVT_S_W(int32_t(fprBits(c, 2)));
            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            toFpr(c, 0, uint32_t(FPU_CVT_W_S(c->f[0])));
            SET_GPR_U32(c, v1, fprBits(c, 0));
            g.write<uint32_t>(r.u32(a2), r.u32(v1)); // delay slot
            PES6_BACK(0xC17058, 0xC16F98);
            goto output;
        epilogue:
            SET_GPR_VEC(c, s2, g.read<__m128i>((sp0 + 0x20) & ~0xFu));
            SET_GPR_VEC(c, s1, g.read<__m128i>((sp0 + 0x10) & ~0xFu));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp0));
            r.s32(spr, sp0 + 0x50);
            c->branch_pc = 0xC17070;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xBBB9C0. scaled sine: table[(angle & 0xFFFF) >> 7] (16-bit entries at 0xCB16C0, 512 per turn) times a1 >> 12.
        // a0 = angle (0x10000 = full turn), a1 = scale. Leaves HI/LO of the multiply.
        Result scaledSine(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v0, r(a0) & 0xFFFF);
            r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 7));
            r.s32(v0, 0xCB0000);
            r.s32(v1, r.u32(v1) << 1);
            r.s32(v0, r.u32(v0) + 5824);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, uint32_t(int32_t(g.read<int16_t>(r.u32(v0)))));
            const int64_t result = int64_t(int32_t(r.u32(a1))) * int64_t(int32_t(r.u32(v0)));
            c->lo = uint64_t(int64_t(int32_t(result)));
            c->hi = uint64_t(int64_t(int32_t(result >> 32)));
            r.s32(v0, uint32_t(int32_t(result)));
            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 12)); // delay slot of jr ra
            c->branch_pc = 0xBBB9E0;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xC26720. Is the type byte *a0 listed in the 22-entry table at 0xCB52A0 (64 bytes per entry) with a word of
        // 2 in the same entry (+0x6BC) next to the byte (+0x6CC)? Returns 1 / 0.
        Result isTypeListed(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(a0, g.read<uint8_t>(r.u32(a0)));
            r.s32(a1, 0xCB0000);
            r.u64(a2, 0);
            r.s32(a1, r.u32(a1) + 21152);
            r.s32(v1, 2);
            for (;;)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(a1) + 1740));
                if (r(v0) == r(a0))
                {
                    r.s32(v0, g.read<uint32_t>(r.u32(a1) + 1724));
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 1); // delay slot
                        goto found;
                    }
                }
                r.s32(a2, r.u32(a2) + 1);
                r.u64(v0, r.s(a2) < 22 ? 1 : 0);
                r.s32(a1, r.u32(a1) + 64); // delay slot
                if (r(v0) == 0) break;
                PES6_BACK(0xC2675C, 0xC26734);
            }
            r.u64(v0, 0);
        found: // 0xC26768 (beqzl: the delay slot only runs when taken)
            if (r(v0) == 0) r.u64(v0, 0);
            else r.s32(v0, 1);
            g.ret();
            return Result::Done;
        }

        // 0xBBB260. For each of the 8 slots of the table at 0x592800 (40 bytes each; usable when byte +3 < 2 and byte +0
        // != 8) look up its key (+0x10) among the 22 entries of the 576-byte table at 0x58E7F0: a first match converts
        // the entry's counter (+0x214) to a tier at +0x218 (< 3: 0, < 8: 1, < 13: 2, else 3) and records the entry id
        // in a local list of 8 bytes (sp+0x38, one per slot); entries whose id is already in that list get tier 0.
        // If no slot was usable every tier / counter of the 22 entries of the table at 0x58E5B0 is cleared. Finally
        // the first 11 entries without a tier have their two 3-byte records matching their id cleared.
        Result resolveSlotTiers(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t sp0 = r.u32(spr) - 64;
            if (!Guest::isPlainRam(sp0, 64)) return Result::Declined;
            r.s32(spr, sp0);
            r.s32(v1, 8);
            g.write128((sp0 + 32) & ~0xFu, g.reg128(s2));
            r.s32(a0, sp0 + 56);
            g.write128((sp0 + 16) & ~0xFu, g.reg128(s1));
            g.write128(sp0, g.reg128(s0)); // delay slot of the beqz
            if (r(a0) != 0)
            {
                for (;;)
                {
                    g.write<uint8_t>(r.u32(a0), 0);
                    r.s32(v1, r.u32(v1) - 1);
                    r.s32(a0, r.u32(a0) + 1);
                    if (r(v1) == 0) break;
                    PES6_BACK(0xBBB290, 0xBBB27C);
                }
            }
            r.s32(t0, 0x590000);
            r.s32(a2, sp0 + 56);
            r.s32(v1, 0x590000);
            r.u64(t1, 0);
            r.u64(t5, 0);
            r.s32(t0, r.u32(t0) + 10240);
            r.u64(a3, r(a2));
            r.s32(a0, 1);
            r.s32(t7, 3);
            r.s32(t8, 2);
            r.s32(v1, r.u32(v1) + 0xFFFFE7F0u);
            r.s32(a1, 8);
        slotHead: // 0xBBB2C8
            r.u64(t2, g.read<uint8_t>(r.u32(t0) + 3));
            r.u64(at, r(t2) < 2 ? 1 : 0);
            if (r(at) == 0) goto slotNext;
            r.u64(t2, g.read<uint8_t>(r.u32(t0)));
            if (r(t2) == r(a1)) goto slotNext;
            r.u64(s0, g.read<uint8_t>(r.u32(t0) + 16));
            r.u64(t1, r(a0));
            r.u64(t2, 0);
            r.u64(t4, 0);
            r.u64(t3, r(v1));
        entryLoop: // 0xBBB2F8
            r.u64(t9, g.read<uint8_t>(r.u32(t3)));
            if (r(t9) != r(s0)) goto noMatch;
            r.s32(t9, g.read<uint32_t>(r.u32(t3) + 532));
            r.u64(t6, r.s(t9) < 3 ? 1 : 0);
            if (r(t6) != 0)
            {
                g.write<uint8_t>(r.u32(t3) + 536, 0); // delay slot of the branch-likely
                goto storeId;
            }
            r.u64(t6, r.s(t9) < 8 ? 1 : 0);
            if (r(t6) != 0)
            {
                g.write<uint8_t>(r.u32(t3) + 536, uint8_t(r.u32(a0)));
                PES6_BACK(0xBBB4B0, 0xBBB340);
                goto storeId;
            }
            r.u64(at, r.s(t9) < 13 ? 1 : 0);
            if (r(at) == 0)
            {
                g.write<uint8_t>(r.u32(t3) + 536, uint8_t(r.u32(t7)));
            }
            else
            {
                g.write<uint8_t>(r.u32(t3) + 536, uint8_t(r.u32(t8)));
            }
        storeId: // 0xBBB340
            r.u64(t6, g.read<uint8_t>(r.u32(t3)));
            g.write<uint8_t>(r.u32(a3), uint8_t(r.u32(t6))); // delay slot
            goto entryNext;
        noMatch: // 0xBBB350: is this entry's id already in the local list?
            r.u64(at, 0 < r.s(t5) ? 1 : 0);
            r.u64(s2, 0); // delay slot
            if (r(at) == 0) goto notListed;
            r.u64(s1, r(a2));
        listLoop: // 0xBBB360
            r.s32(t6, uint32_t(int32_t(int8_t(g.read<uint8_t>(r.u32(s1))))));
            if (r(t6) == r(t9)) r.u64(t2, r(a0));
            r.s32(s2, r.u32(s2) + 1);
            r.u64(t6, r.s(s2) < r.s(t5) ? 1 : 0);
            r.s32(s1, r.u32(s1) + 1); // delay slot
            if (r(t6) != 0)
            {
                PES6_BACK(0xBBB378, 0xBBB360);
                goto listLoop;
            }
        notListed: // 0xBBB380
            if (r(t2) == 0) g.write<uint8_t>(r.u32(t3) + 536, 0);
        entryNext: // 0xBBB390
            r.s32(t4, r.u32(t4) + 1);
            r.u64(t6, r.s(t4) < 22 ? 1 : 0);
            r.s32(t3, r.u32(t3) + 576); // delay slot
            if (r(t6) != 0)
            {
                PES6_BACK(0xBBB398, 0xBBB2F8);
                goto entryLoop;
            }
        slotNext: // 0xBBB3A0
            r.s32(t5, r.u32(t5) + 1);
            r.u64(t2, r.s(t5) < 8 ? 1 : 0);
            r.s32(t0, r.u32(t0) + 40);
            r.s32(a3, r.u32(a3) + 1); // delay slot
            if (r(t2) != 0)
            {
                PES6_BACK(0xBBB3AC, 0xBBB2C8);
                goto slotHead;
            }
            if (r(t1) != 0) goto matchPhase;
            // no usable slot: clear counters and tiers of the 22 entries (two per pass, in sevens)
            r.s32(a0, 0x590000);
            r.u64(a1, 0);
            r.s32(a0, r.u32(a0) + 0xFFFFE5B0u);
        clearLoop: // 0xBBB3C8
            {
                const uint32_t b = r.u32(a0);
                g.write<uint32_t>(b + 532, 0);
                r.s32(a1, r.u32(a1) + 7);
                g.write<uint8_t>(b + 543, 0);
                r.u64(v1, r.s(a1) < 16 ? 1 : 0);
                g.write<uint8_t>(b + 536, 0);
                for (uint32_t k = 1; k <= 6; ++k)
                {
                    g.write<uint32_t>(b + 532 + 576 * k, 0);
                    g.write<uint8_t>(b + 543 + 576 * k, 0);
                    g.write<uint8_t>(b + 536 + 576 * k, 0);
                }
                r.s32(a0, b + 4032); // delay slot
            }
            if (r(v1) != 0)
            {
                PES6_BACK(0xBBB424, 0xBBB3C8);
                goto clearLoop;
            }
            g.write<uint32_t>(r.u32(a0) + 532, 0);
            g.write<uint8_t>(r.u32(a0) + 543, 0);
            g.write<uint8_t>(r.u32(a0) + 536, 0);
            g.write<uint32_t>(r.u32(a0) + 1108, 0);
            g.write<uint8_t>(r.u32(a0) + 1119, 0);
            g.write<uint8_t>(r.u32(a0) + 1112, 0);
        matchPhase: // 0xBBB444
            r.s32(a3, 0x590000);
            r.u64(t0, 0);
            r.s32(a3, r.u32(a3) + 0xFFFFE7F0u);
            r.u64(a1, r(a3));
        outerLoop: // 0xBBB454
            r.u64(v1, g.read<uint8_t>(r.u32(a3) + 536));
            if (r(v1) != 0) goto outerNext;
            r.u64(a2, 0);
            r.u64(t1, r(a1));
        innerLoop: // 0xBBB468
            r.u64(a0, g.read<uint8_t>(r.u32(t1) + 538));
            r.u64(v1, g.read<uint8_t>(r.u32(a3)));
            if (r(a0) == r(v1))
            {
                g.write<uint8_t>(r.u32(t1) + 539, 0);
                g.write<uint8_t>(r.u32(t1) + 538, 0);
                g.write<uint8_t>(r.u32(t1) + 537, 0); // delay slot
                PES6_BACK(0xBBB4C0, 0xBBB478);
            }
        second: // 0xBBB478
            r.u64(a0, g.read<uint8_t>(r.u32(t1) + 541));
            r.u64(v1, g.read<uint8_t>(r.u32(a3)));
            if (r(a0) == r(v1))
            {
                g.write<uint8_t>(r.u32(t1) + 542, 0);
                g.write<uint8_t>(r.u32(t1) + 541, 0);
                g.write<uint8_t>(r.u32(t1) + 540, 0); // delay slot
                PES6_BACK(0xBBB4D0, 0xBBB488);
            }
        innerNext: // 0xBBB488
            r.s32(a2, r.u32(a2) + 1);
            r.u64(v1, r.s(a2) < 11 ? 1 : 0);
            r.s32(t1, r.u32(t1) + 576); // delay slot
            if (r(v1) != 0)
            {
                PES6_BACK(0xBBB490, 0xBBB468);
                goto innerLoop;
            }
        outerNext: // 0xBBB498
            r.s32(t0, r.u32(t0) + 1);
            r.u64(v1, r.s(t0) < 11 ? 1 : 0);
            r.s32(a3, r.u32(a3) + 576); // delay slot
            if (r(v1) != 0)
            {
                PES6_BACK(0xBBB4A0, 0xBBB454);
                goto outerLoop;
            }
            SET_GPR_VEC(c, s2, g.read<__m128i>((sp0 + 32) & ~0xFu));
            SET_GPR_VEC(c, s1, g.read<__m128i>((sp0 + 16) & ~0xFu));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp0));
            r.s32(spr, sp0 + 64);
            c->branch_pc = 0xBBB4E4;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }


        // ---------------------------------------------------------------------------------------------------------
#undef PES6_CALL
#undef PES6_BACK
    }

    void addH3Rewrites()
    {
        auto h3 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h3", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        h3("Pes6Match_ComputeFormationCenter", 0xC16E80, computeFormationCenter);
        h3("Pes6Math_ScaledSine", 0xBBB9C0, scaledSine, 1u << v0);
        h3("Pes6Match_IsTypeListed", 0xC26720, isTypeListed, 1u << v0);
        h3("Pes6Match_ResolveSlotTiers", 0xBBB260, resolveSlotTiers);
    }
}
