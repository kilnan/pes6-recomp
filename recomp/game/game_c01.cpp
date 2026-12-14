// Match-overlay record and table helpers (group "cr01"): small leaf functions and one function with a backward branch.
// Hex offsets as in the original. Roles are inferred from what the code does; names say what each one observably does.
// Registers are reproduced as the original leaves them: SET_GPR_* keep the upper 64 bits of the register, and the
// sign/zero extension of lw/lbu/addu/andi/slti follows the MIPS instructions.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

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
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // A backward branch of the original (site = the branch, head = its target): the cycles so far are charged and the
        // scheduler may stop here; the function then returns Resumed and the original continues at head.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // 965E50, leaf. Copies the word at record+1EC to record+B0 (inferred: a squad record field copy).
        Result copyRecordWord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            if (!Guest::isPlainRam(record + 0x1EC, 4) || !Guest::isPlainRam(record + 0xB0, 4))
                return Result::Declined;
            r.s32(v1, g.read<uint32_t>(record + 0x1EC)); // lw, sign-extended
            g.write<uint32_t>(record + 0xB0, r.u32(v1)); // sw, in the delay slot of jr ra
            c->branch_pc = 0x965E54;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 9E1C90, leaf. Returns the byte at 0xCBBDE0 + a0 (a byte table indexed by the low 32 bits of a0; role inferred).
        Result tableByteAtIndex(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t entry = 0xCBBDE0u + r.u32(a0);
            if (!Guest::isPlainRam(entry, 1))
                return Result::Declined;
            r.u64(v0, g.read<uint8_t>(entry)); // lbu, zero-extended
            c->branch_pc = 0x9E1C9C;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // AFBA50, leaf. Returns 12 when the low byte of a0 is below 12, otherwise 1 (inferred: a lookup bucket choice).
        Result byteBelow12ToTwelveElseOne(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v0, r.u32(a0) & 0xFFu);                 // andi
            r.u64(at, int64_t(r(v0)) < 12);               // slti (signed compare)
            if (!r(at)) r.s32(v0, 1);                     // beqzl taken: li v0,1 runs in the delay slot
            else r.s32(v0, 12);                           // not taken: li v0,12
            c->branch_pc = 0xAFBA64;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 967AA0, leaf. True (1) when the byte at record+16 is 2, else 0 (inferred: a role or state flag test).
        Result byteAt16IsTwo(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            if (!Guest::isPlainRam(record + 0x16, 1))
                return Result::Declined;
            r.u64(v1, g.read<uint8_t>(record + 0x16));
            r.u64(v0, r(v1) == 2);
            c->branch_pc = 0x967AB4;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 9630A0, leaf. True (1) when the byte at record+16 is 25 or 3, else 0 (inferred: two kinds of record).
        Result byteAt16IsKind3Or25(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            if (!Guest::isPlainRam(record + 0x16, 1))
                return Result::Declined;
            r.u64(v1, g.read<uint8_t>(record + 0x16));
            r.u64(v0, r(v1) == 25 || r(v1) == 3);
            c->branch_pc = 0x9630C8;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // B29C50 and B29E20, leaves. The match phase byte at 0x591C09 is 5 and the word at 0x591C0C equals `expected`
        // (inferred: a phase-5 flag test; the two functions differ only in the expected value, 4 or 0).
        // When the phase is not 5 the compare operand stays 5, which is never equal to 4 or 0: the result is 0.
        Result phaseFiveWordIs(Guest &g, uint32_t expected, uint32_t jrPc)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, g.read<uint8_t>(0x591C09)); // lbu (phase)
            r.s32(v0, 5);                         // li v0,5 (the operand of the phase compare)
            if (r(v1) == r(v0))
                r.s32(v0, g.read<uint32_t>(0x591C0C)); // lw, sign-extended
            r.u64(v0, r(v0) ^ expected);           // xori (or the no-op xor with zero)
            r.u64(v0, r(v0) < 1);                  // sltiu v0,v0,1: 1 when the value equals `expected`
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
        Result phaseFiveWordIsFour(Guest &g) { return phaseFiveWordIs(g, 4, 0xB29C70); }
        Result phaseFiveWordIsZero(Guest &g) { return phaseFiveWordIs(g, 0, 0xB29E40); }

        // 960F50 (checkpointed: one backward branch). Stores a1 & 0xFF in record+1E4 and returns a1. When the word at
        // record+B0 is zero, first marks the flag cell 0xCB539C + the byte at record+13 with 1 (inferred: a slot is
        // claimed for the record; the role is inferred).
        Result bindSlotIndex(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            if (!Guest::isPlainRam(record + 0xB0, 4) || !Guest::isPlainRam(record + 0x13, 1) ||
                !Guest::isPlainRam(record + 0x1E4, 4))
                return Result::Declined;
            if (g.read<uint32_t>(record + 0xB0) == 0)
            {
                const uint8_t slot = g.read<uint8_t>(record + 0x13); // lbu in the delay slot of beqzl (taken path)
                const uint32_t cell = 0xCB539Cu + slot;
                if (!Guest::isPlainRam(cell, 1))
                    return Result::Declined; // nothing written yet
                r.u64(v1, slot);
                r.s32(a2, 1);
                r.s32(v0, cell);
                g.write<uint8_t>(cell, 1); // sb a2 in the delay slot of the backward b
                PES6_BACK(0x960F7C, 0x960F5C);
            }
            // 960F5C: the slot index is the low byte of a1; a1 is the return value
            r.u64(v1, r(a1) & 0xFFu); // andi
            r.u64(v0, r(a1));         // move v0,a1
            g.write<uint32_t>(record + 0x1E4, r.u32(v1)); // sw in the delay slot of the b to the return
            c->branch_pc = 0x960F84;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_BACK
    }

    void addC01Rewrites()
    {
        auto reg = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "cr01", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        reg("Pes6Player_CopyRecordWordTo0B0", 0x965E50, copyRecordWord);
        reg("Pes6Table_ByteAtCBBDE0", 0x9E1C90, tableByteAtIndex, 1u << v0);
        reg("Pes6Lookup_ByteBelow12ToTwelveElseOne", 0xAFBA50, byteBelow12ToTwelveElseOne, 1u << v0);
        reg("Pes6Player_ByteAt16IsTwo", 0x967AA0, byteAt16IsTwo, 1u << v0);
        reg("Pes6Player_ByteAt16IsKind3Or25", 0x9630A0, byteAt16IsKind3Or25, 1u << v0);
        reg("Pes6Match_PhaseFiveWord7180IsFour", 0xB29C50, phaseFiveWordIsFour, 1u << v0);
        reg("Pes6Match_PhaseFiveWord7180IsZero", 0xB29E20, phaseFiveWordIsZero, 1u << v0);
        reg("Pes6Player_BindSlotIndex", 0x960F50, bindSlotIndex, 1u << v0);
    }
}
