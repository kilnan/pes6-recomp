// Phase 4 group c02 (docs/REWRITE.md): small overlay functions of the match (image "game"), all called from the ball
// carrier's tick 0x957640 (docs/GAME_AI.md §16) or from its helpers. Names are inferred from what each function does;
// where the role is not known the comment says so. Hex offsets. Every function keeps the registers, stack bytes, cycles
// and guest calls of the original (docs/REWRITE.md §1).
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
            // sets or clears the FPU condition flag of FCR31 (c.xx.s), returns it
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Stack frame of a function that calls others: ra at raOffset, the callee-saved registers below it (sq, upward
        // from s0), the float registers above sp (swc1). Written on entry, restored on return.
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

        // Bit patterns of the FPU constants the original loads with lui/ori + mtc1.
        float floatFromBits(uint32_t bits) { return std::bit_cast<float>(bits); }
        uint32_t bitsOfFloat(float f) { return std::bit_cast<uint32_t>(f); }

        // 9916B0 (role inferred). Counts the leading records of the ten-record table (64-byte stride) whose byte at
        // +8 equals the key byte at +0 of the argument; the count stops at the first different record. Returns the
        // count's low byte. The table is reached through the global pointer at gp-0x7968.
        Result countLeadingKeyMatches(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint8_t key = g.read<uint8_t>(r.u32(a0));
            SET_GPR_ZE32(c, v1, key);
            r.u64(a1, 0); // matches so far
            r.u64(a2, 0); // record index
            r.s32(a0, g.read<uint32_t>(r.u32(gp) - 0x7968)); // first record of the table
            for (;;)
            {
                SET_GPR_ZE32(c, v0, g.read<uint8_t>(r.u32(a0) + 8));
                if (r(v0) != r(v1))
                    break; // the run ends at the first record with another byte
                r.s32(a2, r.u32(a2) + 1);
                r.s32(a1, r.u32(a1) + 1);
                r.u64(v0, r.s(a2) < 10); // at most ten records
                r.s32(a0, r.u32(a0) + 64); // delay slot of the loop branch: runs on both outcomes
                if (!r(v0))
                    break;
                c->branch_pc = 0x9916D8;
                if (g.backEdge(0x9916C0))
                    return Result::Resumed;
            }
            r.u64(v0, r(a1) & 0xFF);
            c->branch_pc = 0x9916E0;
            g.ret();
            return Result::Done;
        }

        // AB3390 (role inferred). Arms a one-second timer: clears the flag byte at 0x591E4C, converts 60 frames to
        // ticks (guest call 2AE670, the result comes back in v0), keeps that as a float at gp-0x56D0 and copies the byte
        // at 0x5926E2 to the word at 0x59273C.
        Result armOneSecondTimer(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;

            // the clear and the argument are set up before the call (the delay slot of the jal clears the flag)
            r.s32(v0, 0x590000);
            r.s32(a0, 60);
            g.write<uint8_t>(r.u32(v0) + 0x1E4C, 0);
            c->branch_pc = 0xAB33A0;
            if (!g.call(0x2AE670, 0xAB33A0))
                return Result::Resumed;

            // back from the call: the ticks in v0 become the float
            c->f[0] = ps2::fromInt(int32_t(r.u32(v0)));
            r.s32(v1, 0x590000);
            SET_GPR_ZE32(c, a0, g.read<uint8_t>(r.u32(v1) + 0x26E2));
            g.write<uint32_t>(r.u32(v1) + 0x273C, r.u32(a0));
            g.write<uint32_t>(r.u32(gp) - 0x56D0, bitsOfFloat(c->f[0]));
            return frame.restoreAndReturn(0xAB33C8);
        }

        // B29B50 (role inferred). A restart flag of the match state: the byte at 0x591C09 must be 5 and the word at
        // 0x591C0C zero, then the word at 0x591C10 is compared with 1. Returns that comparison, else 0.
        Result testRestartFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint8_t kind = g.read<uint8_t>(0x591C09);
            SET_GPR_ZE32(c, v1, kind);
            // the word of kind 5, else the constant 5 (which makes the next test skip the second word)
            r.s32(v0, kind == 5 ? g.read<uint32_t>(0x591C0C) : 5u);
            if (r(v0) != 0)
                r.s32(v0, 5); // branch-likely taken: its delay slot sets 5
            else
                r.s32(v0, g.read<uint32_t>(0x591C10));
            r.u64(v0, r(v0) ^ 1);
            r.u64(v0, r(v0) < 1); // delay slot of jr ra
            g.ret();
            return Result::Done;
        }

        // C05130 (role inferred). True when one of the ten records at 0xCB52A0 (64-byte stride) has the byte at +0x444
        // equal to the key byte at +0 of the argument.
        Result hasKeyByteInRecords(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(a0)));
            r.u64(a1, 0); // record index
            r.s32(a0, 0xCB52A0);
            for (;;)
            {
                SET_GPR_ZE32(c, v0, g.read<uint8_t>(r.u32(a0) + 0x444));
                if (r(v0) == r(v1))
                {
                    r.s32(v0, 1);
                    c->branch_pc = 0xC0514C;
                    g.ret();
                    return Result::Done;
                }
                r.s32(a1, r.u32(a1) + 1); // branch-likely taken: its delay slot counts the record
                r.u64(v0, r.s(a1) < 10);
                r.s32(a0, r.u32(a0) + 64); // delay slot of the loop branch
                if (!r(v0))
                    break;
                c->branch_pc = 0xC05158;
                if (g.backEdge(0xC05140))
                    return Result::Resumed;
            }
            r.u64(v0, 0);
            c->branch_pc = 0xC05164;
            g.ret();
            return Result::Done;
        }

        // 9F4F00 (role inferred). Returns 1 when the 16-bit code at +0x30 of the record that the pointer at +4 of the
        // argument points to is 38, 50, 51 or 52; else 0.
        Result isSpecialActionCode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = g.read<uint32_t>(r.u32(a0) + 4);
            SET_GPR_ZE32(c, v1, g.read<uint16_t>(record + 0x30));
            const uint32_t code = r.u32(v1);
            if (code == 50 || code == 38 || code == 52 || code == 51)
                r.s32(v0, 1);
            else
                r.u64(v0, 0);
            c->branch_pc = 0x9F4F44;
            g.ret();
            return Result::Done;
        }

        // 98F220 (role inferred). Returns 1 when the speed-like product of the signed halfword at +0x14 and the float
        // at +0xE0 is below -9240.0, and the absolute value of the float at +0xE8 is below 5160.0. Else 0.
        // FCR31 keeps the flag of the last comparison, as the original.
        Result isBackpedalInWindow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t self = r.u32(a0);
            r.s32(v1, g.read<int16_t>(self + 20));
            c->f[2] = ps2::fromInt(int32_t(r.u32(v1)));
            c->f[1] = g.read<float>(self + 224);
            c->f[1] = ps2::mul(c->f[2], c->f[1]);
            c->f[0] = floatFromBits(0xC6106400u); // -9240.0
            if (!r.compare(c->f[1] < c->f[0]))
            {
                r.u64(v0, 0);
                c->branch_pc = 0x98F280;
                g.ret();
                return Result::Done;
            }
            c->f[0] = g.read<float>(self + 232);
            c->f[1] = floatFromBits(bitsOfFloat(c->f[0]) & 0x7FFFFFFFu); // abs.s
            c->f[0] = floatFromBits(0x45A14000u); // 5160.0
            if (r.compare(c->f[1] < c->f[0]))
                r.s32(v0, 1);
            else
                r.u64(v0, 0);
            c->branch_pc = 0x98F280;
            g.ret();
            return Result::Done;
        }

        // 962890 (role inferred). Three halfword slots (+0x154, stride 2) of the 360-byte record of kind (byte at
        // +0x12) in the table at 0x5A2020 are compared with the key byte at +0x11. On a match returns the byte at
        // 0x5A217A + 360*kind + slot index; no match returns 255.
        Result lookupSlotByteByKey(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            SET_GPR_ZE32(c, a1, g.read<uint8_t>(r.u32(a0) + 18)); // kind
            r.s32(v0, 0x5A2020);
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(a0) + 17)); // key
            r.u64(a2, 0); // slot index
            // a0 = 360 * kind (16k - k = 15k; 60k - 15k = 45k; 45k * 8)
            r.s32(a0, r.u32(a1) << 4);
            r.s32(a1, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a1) << 2);
            r.s32(a0, r.u32(a0) - r.u32(a1));
            r.s32(a0, r.u32(a0) << 3);
            r.s32(a1, r.u32(v0) + r.u32(a0)); // the kind's record
            for (;;)
            {
                SET_GPR_ZE32(c, v0, g.read<uint16_t>(r.u32(a1) + 340));
                if (r(v1) == r(v0))
                {
                    // match: the parallel byte of this slot
                    SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x5A217Au + r.u32(a0) + r.u32(a2)));
                    c->branch_pc = 0x9628F0;
                    g.ret();
                    return Result::Done;
                }
                r.s32(a2, r.u32(a2) + 1); // branch-likely taken: its delay slot counts the slot
                r.u64(v0, r.s(a2) < 3);
                r.s32(a1, r.u32(a1) + 2); // delay slot of the loop branch
                if (!r(v0))
                    break;
                c->branch_pc = 0x9628E4;
                if (g.backEdge(0x9628BC))
                    return Result::Resumed;
            }
            r.s32(v0, 255);
            c->branch_pc = 0x9628F0;
            g.ret();
            return Result::Done;
        }

        // 9909D0 (role inferred). Picks the record of side (1 - byte at +0x13) in a table of 11-word blocks at the
        // argument, reads two indices from it (bytes +0x1B4/+0x1B5) and looks up one word for each (+0x158 + 4*index).
        // Returns 1 when the smaller of the two words is below the unsigned argument a1 (sltu, 64-bit). at gets the
        // "second word below first" flag, as the original.
        Result minIndexedWordBelow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(r.u32(a0) + 19));
            r.u64(v1, r(v0) ^ 1); // side
            // v0 = arg + 11 * side
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(a0) + r.u32(v0));
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(v0) + 0x1B4)); // index of the first word
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(r.u32(v0) + 0x1B5)); // index of the second word
            // first word: 0x158 + 4 * index from the argument
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 0x158));
            // second word, same way
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(a0) + r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x158));
            r.u64(at, r(v0) < r(v1));
            if (r(at))
                r.u64(v1, r(v0)); // the smaller word is the second one
            r.u64(v0, r(v1) < r(a1)); // delay slot of jr ra
            c->branch_pc = 0x990A1C;
            g.ret();
            return Result::Done;
        }

        // A98F80 (role inferred). Byte at 0(arg): zero gives 0; otherwise a guest call 0xAFBAB0 with that byte and the
        // result is (byte at 0(arg)) - (low byte of the call's result), as a 32-bit difference.
        Result deltaFromCalleeByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s0, r(a0)); // the argument record, kept over the call
            SET_GPR_ZE32(c, a0, g.read<uint8_t>(r.u32(s0)));
            if (r(a0) == 0)
            {
                r.u64(v0, 0);
            }
            else
            {
                c->branch_pc = 0xA98FA4;
                if (!g.call(0xAFBAB0, 0xA98FA4))
                    return Result::Resumed;
                SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(s0)));
                r.u64(v0, r(v0) & 0xFF);
                r.s32(v0, r.u32(v1) - r.u32(v0));
            }
            return frame.restoreAndReturn(0xA98FC0);
        }

        // C050E0 (role inferred). True when one of the ten records at 0xCB52A0 (64-byte stride) has the byte at +0x444
        // equal to the key byte at +0 of the argument and the word at +0x43C equal to the argument a1 (64-bit).
        Result hasKeyAndWordInRecords(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(a0)));
            r.u64(a2, 0); // record index
            r.s32(a0, 0xCB52A0);
            for (;;)
            {
                SET_GPR_ZE32(c, v0, g.read<uint8_t>(r.u32(a0) + 0x444));
                if (r(v0) == r(v1))
                {
                    r.s32(v0, g.read<uint32_t>(r.u32(a0) + 0x43C));
                    if (r(v0) == r(a1))
                    {
                        r.s32(v0, 1);
                        c->branch_pc = 0xC05124;
                        g.ret();
                        return Result::Done;
                    }
                }
                r.s32(a2, r.u32(a2) + 1);
                r.u64(v0, r.s(a2) < 10);
                r.s32(a0, r.u32(a0) + 64); // delay slot of the loop branch
                if (!r(v0))
                    break;
                c->branch_pc = 0xC05118;
                if (g.backEdge(0xC050F0))
                    return Result::Resumed;
            }
            r.u64(v0, 0);
            c->branch_pc = 0xC05124;
            g.ret();
            return Result::Done;
        }

        // Every rewrite below is a leaf or a function with its own guest calls; all are overlay functions of "game".
        void registerC02(const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, bool wholeRam)
        {
            Rewrite r{.name = name, .group = "cr02", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        }
    }

    void addC02Rewrites()
    {
        registerC02("Pes6Table_CountLeadingKeyMatches", 0x9916B0, countLeadingKeyMatches, 1u << v0, false);
        registerC02("Pes6Match_ArmOneSecondTimer", 0xAB3390, armOneSecondTimer, 0, true);
        registerC02("Pes6Match_TestRestartFlag", 0xB29B50, testRestartFlag, 1u << v0, false);
        registerC02("Pes6Table_HasKeyByte", 0xC05130, hasKeyByteInRecords, 1u << v0, false);
        registerC02("Pes6Player_IsSpecialActionCode", 0x9F4F00, isSpecialActionCode, 1u << v0, false);
        registerC02("Pes6Player_IsBackpedalInWindow", 0x98F220, isBackpedalInWindow, 1u << v0, false);
        registerC02("Pes6Table_LookupSlotByteByKey", 0x962890, lookupSlotByteByKey, 1u << v0, false);
        registerC02("Pes6Ai_MinIndexedWordBelow", 0x9909D0, minIndexedWordBelow, 1u << v0, false);
        registerC02("Pes6Table_DeltaFromCalleeByte", 0xA98F80, deltaFromCalleeByte, 1u << v0, true);
        registerC02("Pes6Table_HasKeyAndWord", 0xC050E0, hasKeyAndWordInRecords, 1u << v0, false);
    }
}
