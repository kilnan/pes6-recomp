// Match-overlay (game.ovl) small helpers, group "w03": single-bit flags kept in bytes of the 0xCBxxxx/0xCCxxxx state
// page (test-and-clear, set), a one-state test on a counter word, a HUD record byte table, and two hooks that call
// a registered HUD component through the function table. Hand-written; the role of each global is inferred from
// what the function does to it, and every register and stack byte the original leaves is reproduced.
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

        // The state page the flag bytes live in (lui 0xCC / 0xCB values as the original loads them).
        constexpr uint32_t kFlagPage = 0xCC0000u;
        // Two more globals, read by the state test and the HUD table (addresses as the original forms them).
        constexpr uint32_t kStateByte = 0x591C09u;   // byte: 5 when the state test is armed
        constexpr uint32_t kStateWord = 0x591C0Cu;   // word: must be 1 for the test to pass
        constexpr uint32_t kRecordTable = 0xCCBD55u; // HUD record table base (80-byte records)
        constexpr uint32_t kRecordLookup = 0xCC48C0u; // base of the u16-indexed entry table

        // Address of a gp-relative global (gp + signed offset, 32-bit wrap as the original computes it).
        uint32_t gpAt(Guest &g, int32_t offset)
        {
            return g.reg(gp) + uint32_t(offset);
        }

        // Stack frame of one saved return address, as `addiu sp,sp,-size; sd ra,0(sp)` lays it out. Declines (nothing
        // touched) when the new sp is misaligned or outside plain RAM.
        bool enterRaFrame(Guest &g, uint32_t size)
        {
            const uint32_t newSp = g.sp() - size;
            if ((newSp & 15) || !Guest::isPlainRam(newSp, size))
                return false;
            SET_GPR_S32(g.ctx(), spr, int32_t(newSp));
            g.write64(newSp, g.reg64(ra));
            return true;
        }

        // `ld ra,0(sp); jr ra; addiu sp,sp,size`. The saved ra is read back from RAM, as the original does, so a
        // callee that wrote it through a pointer is seen the same way.
        Result leaveRaFrame(Guest &g, uint32_t size, uint32_t jrPc)
        {
            auto *c = g.ctx();
            const uint32_t sp = g.sp();
            SET_GPR_U64(c, ra, g.read<uint64_t>(sp));
            SET_GPR_S32(c, spr, int32_t(sp + size));
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // `jal target` at callSite through the function table. false = the callee or the scheduler stopped; the
        // original resumes at callSite + 8.
        bool callFrom(Guest &g, uint32_t target, uint32_t callSite)
        {
            g.ctx()->branch_pc = callSite;
            g.ctx()->in_delay_slot = false;
            return g.call(target, callSite);
        }

        // ---- Flag bytes -------------------------------------------------------------------------------------------
        // Test-and-clear of bit 0 of a flag byte: returns the old bit in v0 and clears it (the flag is "consumed").
        // Role inferred: a one-shot request flag of the match state. The page base is left in v1 and the byte in a2,
        // as the original's scratch registers hold them at the return.
        template <uint32_t Flag>
        Result consumeFlagBit0(Guest &g)
        {
            auto *c = g.ctx();
            const uint8_t old = g.read<uint8_t>(Flag);
            SET_GPR_S32(c, v1, int32_t(kFlagPage));           // lui: page base
            SET_GPR_U64(c, a1, 0);                             // andi a1,zero,1
            SET_GPR_ZE32(c, a2, old);                          // lbu
            SET_GPR_U64(c, a0, uint64_t(old & 0xFEu));         // old with bit 0 cleared (or 0)
            SET_GPR_U64(c, v0, uint64_t(old & 1u));            // the bit that was taken
            g.write<uint8_t>(Flag, uint8_t(old & 0xFEu));
            g.ret();
            return Result::Done;
        }

        // Sets bit 2 of the flag byte at 0xCBBE8D (the same byte the consume function above reads). v0 untouched.
        // Role inferred: a "raise" flag. The page base is left in v1, the new byte in a0, 4 in a1, the old byte in a2.
        Result setFlagBit2(Guest &g)
        {
            auto *c = g.ctx();
            constexpr uint32_t kFlag = 0xCBBE8Du;
            SET_GPR_S32(c, v1, int32_t(kFlagPage));
            const uint8_t old = g.read<uint8_t>(kFlag);
            SET_GPR_ZE32(c, a2, old);
            SET_GPR_S64(c, a1, 4);
            const uint8_t updated = uint8_t((old & 0xFBu) | 4u);
            SET_GPR_U64(c, a0, uint64_t(updated));
            g.write<uint8_t>(kFlag, updated);
            g.ret();
            return Result::Done;
        }

        // ---- State test -------------------------------------------------------------------------------------------
        // Returns 1 when the state byte is 5 and the counter word is 1, else 0. Role inferred from the two globals
        // only. Leaves v1 = the state byte (zero-extended) and v0 = the result.
        Result stateFiveCounterOne(Guest &g)
        {
            auto *c = g.ctx();
            SET_GPR_S32(c, v0, int32_t(kStateByte & 0xFFFF0000u));
            const uint8_t state = g.read<uint8_t>(kStateByte);
            SET_GPR_ZE32(c, v1, state);
            // the counter is read only when the state is 5; otherwise the comparison value stays at 5
            uint64_t counter = 5;
            SET_GPR_S32(c, v0, 5);
            if (state == 5)
            {
                const int32_t word = g.read<int32_t>(kStateWord);
                SET_GPR_S32(c, v0, word);
                counter = uint64_t(int64_t(word));
            }
            // xori 1, then "is it zero" (sltiu v0,v0,1)
            SET_GPR_U64(c, v0, (counter ^ 1u) < 1u ? 1u : 0u);
            g.ret();
            return Result::Done;
        }

        // ---- Record lookup ----------------------------------------------------------------------------------------
        // a0 is a pointer to a u16 index. -1 (64-bit) gives 0; otherwise the result is the address of the entry for
        // that index in the table at 0xCC48C0. Role inferred from the arithmetic; the caller treats 0 as "none".
        Result entryAddressFromRecord(Guest &g)
        {
            auto *c = g.ctx();
            if (GPR_U64(c, a0) == ~uint64_t(0))
            {
                SET_GPR_U64(c, v0, 0);
            }
            else
            {
                const uint32_t index = g.read<uint16_t>(g.reg(a0));
                SET_GPR_ZE32(c, v1, index);
                SET_GPR_S32(c, v0, int32_t(kRecordLookup + index));
            }
            g.ret();
            return Result::Done;
        }

        // ---- HUD record byte --------------------------------------------------------------------------------------
        // Stores the record index in a0 to the global at gp-19280 and writes the low byte of a1 into byte 0 of that
        // 80-byte record of the table at 0xCCBD55. Role inferred (HUD record update).
        Result setRecordByte(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t slot = g.reg(a0);
            g.write<uint32_t>(gpAt(g, -19280), slot);
            SET_GPR_S32(c, a2, int32_t(slot << 2));
            const uint32_t recordOffset = ((slot << 2) + slot) << 4; // 80 * slot, 32-bit as the original does
            SET_GPR_S32(c, a0, int32_t(recordOffset));
            const uint32_t entry = kRecordTable + recordOffset;
            SET_GPR_S32(c, v1, int32_t(entry));
            g.write<uint8_t>(entry, uint8_t(g.reg(a1)));
            g.ret();
            return Result::Done;
        }

        // ---- Calls into HUD components ----------------------------------------------------------------------------
        // Component 2 of the HUD: clears the selected-instance global (gp-19212) and, when a registration pointer
        // (gp-19208) is set, calls the component's update 0xC7DA60. The name is from docs/function_names.tsv.
        Result updateComponent2(Guest &g)
        {
            auto *c = g.ctx();
            if (!enterRaFrame(g, 16))
                return Result::Declined;
            SET_GPR_S32(c, v1, g.read<int32_t>(gpAt(g, -19208)));
            g.write<uint32_t>(gpAt(g, -19212), 0); // delay slot of beqz: always executed
            if (GPR_U64(c, v1) != 0)
            {
                if (!callFrom(g, 0xC7DA60u, 0xC7D894u))
                    return Result::Resumed;
            }
            return leaveRaFrame(g, 16, 0xC7D8A0u);
        }

        // Calls the HUD update at 0xC80670 when the registration pointer at gp-19196 is set. Role inferred.
        Result callIfRegistered(Guest &g)
        {
            auto *c = g.ctx();
            if (!enterRaFrame(g, 16))
                return Result::Declined;
            SET_GPR_S32(c, v1, g.read<int32_t>(gpAt(g, -19196)));
            if (GPR_U64(c, v1) != 0)
            {
                if (!callFrom(g, 0xC80670u, 0xC80514u))
                    return Result::Resumed;
            }
            return leaveRaFrame(g, 16, 0xC80520u);
        }
    }

    // Registration of the group "w03": the flag bytes are template instances, so each has its own address.
    void addW03Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w03", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Match_SetFlag4CBBE8D", 0xB25BD0, setFlagBit2);
        logic("Pes6Match_StateFiveCounterOne", 0xB29CB0, stateFiveCounterOne, 1u << v0);
        logic("Pes6Match_EntryAddressFromRecord", 0xC13280, entryAddressFromRecord, 1u << v0);
        logic("Pes6Hud_SetRecordByteC72290", 0xC72290, setRecordByte);
        logic("Pes6Hud_UpdateComponent2", 0xC7D880, updateComponent2);
        logic("Pes6Hud_CallIfRegisteredC80500", 0xC80500, callIfRegistered);
        logic("Pes6Match_ConsumeFlagCBBF0F", 0xB244F0, consumeFlagBit0<0xCBBF0Fu>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBF0E", 0xB245D0, consumeFlagBit0<0xCBBF0Eu>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBEE0", 0xB24C80, consumeFlagBit0<0xCBBEE0u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBEC8", 0xB25060, consumeFlagBit0<0xCBBEC8u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBEC0", 0xB25190, consumeFlagBit0<0xCBBEC0u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBEA4", 0xB257A0, consumeFlagBit0<0xCBBEA4u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE8D", 0xB25C20, consumeFlagBit0<0xCBBE8Du>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE8C", 0xB25CC0, consumeFlagBit0<0xCBBE8Cu>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE80", 0xB26140, consumeFlagBit0<0xCBBE80u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE88", 0xB26250, consumeFlagBit0<0xCBBE88u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE89", 0xB262F0, consumeFlagBit0<0xCBBE89u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE8B", 0xB265B0, consumeFlagBit0<0xCBBE8Bu>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE7C", 0xB26760, consumeFlagBit0<0xCBBE7Cu>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE78", 0xB268F0, consumeFlagBit0<0xCBBE78u>, 1u << v0);
        logic("Pes6Match_ConsumeFlagCBBE73", 0xB269B0, consumeFlagBit0<0xCBBE73u>, 1u << v0);
    }
}
