// Wave 12: small match-overlay functions (game.ovl), rewritten by hand. Each function says which registers, stack
// bytes, FCR31 bits, HI/LO and emulated cycles it reproduces (docs/REWRITE.md §1). Names are from
// docs/function_names.tsv where they exist; the others are named after what they do, and the comment says so.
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

        // Register access in the forms the recompiled code uses: the 32-bit results keep the upper half of the register
        // (SET_GPR_S32), zero-extended loads (SET_GPR_ZE32) and 64-bit results (SET_GPR_U64) follow the same rule.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void z32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            // c.xx.s: FCR31 bit 23 is the condition
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        float floatOf(uint32_t bits) { return std::bit_cast<float>(bits); }
        uint32_t bitsOf(float f) { return std::bit_cast<uint32_t>(f); }

        // MULT rd, rs, rt: LO and HI get the sign-extended halves of the 64-bit product, rd the low word.
        void mult(R5900Context *c, int rd, int32_t x, int32_t y)
        {
            const int64_t p = int64_t(x) * int64_t(y);
            c->lo = uint64_t(int64_t(int32_t(p)));
            c->hi = uint64_t(int64_t(int32_t(p >> 32)));
            if (rd) SET_GPR_S32(c, rd, int32_t(p));
        }

        // DIVU rs, rt: LO = quotient, HI = remainder, both sign-extended words. A zero divisor gives LO = -1 and
        // HI = the sign-extended dividend, as the R5900 does.
        void divu(R5900Context *c, uint32_t num, uint32_t den)
        {
            if (den != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(num / den)));
                c->hi = uint64_t(int64_t(int32_t(num % den)));
            }
            else
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(num)));
            }
        }

        // The frame of a function that saves registers: the saved ra at raOffset, the callee-saved s0..s7 (and f20..f31)
        // in 16-byte slots below it, the old sp restored on return. The frame is written at entry, as the prologue does.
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

            // the epilogue: ra, the saved registers and sp come back from the frame, then jr ra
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

        // A JAL at site to a guest function: false = the callee or the scheduler stopped; the caller returns Resumed.
        bool callAt(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at site to head, a checkpoint of the original: true = stopped at head.
        bool backAt(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // Leaves its end by jr ra with the usual branch_pc of the delay slot.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0x9A01D0, Pes6MatchClock_ComputePeriodScale (name from the table). Four float constants at 0xC9A460..6C are
        // copied into a 16-byte table in a new frame (entry 0 = 0xC9A460 ... entry 3 = 0xC9A46C) and into f3..f0.
        // The index is a0 & 0xFF: 4 or more returns 15. Otherwise the result is the 32-bit quotient of
        // (tick factor * 'multiplier' * scale) divided by the table entry's bit pattern, so it is a clock conversion
        // for the period. Divide-by-zero gives LO = -1. Role inferred from the constants and the byte sources.
        Result periodScale(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t entrySp = g.sp();
            const uint32_t frame = entrySp - 16;
            if (!Guest::isPlainRam(frame, 16))
                return Result::Declined;

            // the table: f3, f2, f1, f0 loaded from 0xC9A460, 0xC9A464, 0xC9A468, 0xC9A46C; stored at frame +0..12
            const uint32_t k[4] = {g.read<uint32_t>(0xC9A460u), g.read<uint32_t>(0xC9A464u),
                                   g.read<uint32_t>(0xC9A468u), g.read<uint32_t>(0xC9A46Cu)};
            c->f[3] = floatOf(k[0]);
            c->f[2] = floatOf(k[1]);
            c->f[1] = floatOf(k[2]);
            c->f[0] = floatOf(k[3]);
            SET_GPR_S32(c, spr, int32_t(frame));
            for (int i = 0; i < 4; ++i)
                g.write(frame + 4u * i, k[i]);

            const uint32_t index = uint32_t(r(a0) & 0xFF);
            r.u64(v1, index);
            if (index >= 4)
            {
                // the caller's period is out of range: 15
                r.s32(v0, 15);
                SET_GPR_S32(c, spr, int32_t(entrySp));
                return leafReturn(g, 0x9A025C);
            }

            // multiplier: 150 for the first two indices, 50 for the others
            r.u64(at, index < 2 ? 1 : 0);
            r.s32(v1, index < 2 ? 150 : 50);
            // tick factor (byte 0x591BC0 + 1) times the multiplier, then times the byte at 0x591BE4
            r.z32(v0, g.read<uint8_t>(0x591BC0u));
            r.s32(v0, r.u32(v0) + 1);
            mult(c, v1, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
            r.z32(v0, g.read<uint8_t>(0x591BE4u));
            mult(c, v1, int32_t(r.u32(v0)), int32_t(r.u32(v1)));

            // divisor: the table word at frame + 4 * index, read as an integer
            r.s32(v0, index << 2);
            r.s32(v0, r.u32(v0) + r.u32(spr));
            r.s32(v0, g.read<uint32_t>(r.u32(v0)));
            divu(c, r.u32(v1), r.u32(v0));
            r.u64(v0, c->lo);

            SET_GPR_S32(c, spr, int32_t(entrySp));
            return leafReturn(g, 0x9A025C);
        }

        // 0x98F620, Pes6Ai_IsPlayDeepInOwnHalf (name from the table). Calls Pes6Ai_GetPlayReferencePoint (0x98EAD0),
        // which writes the play reference X to the frame at sp+44 (and Z to sp+40). The side byte of the object in a0
        // (+0x13) picks the test: side 0 is deep when X < -8729, side 1 when X > 8729, any other side gives 0.
        Result isPlayDeepInOwnHalf(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = g.sp();
            r.s32(a1, sp + 44); // out: reference X
            r.s32(a2, sp + 40); // out: reference Z
            r.u64(s0, r(a0));   // the object, kept over the call
            if (!callAt(g, 0x98EAD0, 0x98F634))
                return Result::Resumed;

            const uint8_t side = g.read<uint8_t>(r.u32(s0) + 0x13);
            r.z32(v1, side);
            bool deep = false;
            if (side == 0)
            {
                // X < -8729.0 (0xC6086400)
                c->f[1] = g.read<float>(g.sp() + 44);
                r.s32(v0, 0xC6080000u);
                r.u64(v0, r(v0) | 0x6400);
                c->f[0] = floatOf(0xC6086400u);
                deep = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (deep)
                {
                    // bc1t taken: a backward branch to the 'b' at 0x98F674 (a checkpoint), which returns 1
                    if (backAt(g, 0x98F690, 0x98F674))
                        return Result::Resumed;
                }
                else
                {
                    // not deep: the 'b' at 0x98F698 (v0 = 1 in its delay slot) jumps back to the side test, which
                    // falls through to the result 0 (the side is 0, not 1)
                    r.s32(v0, 1);
                    if (backAt(g, 0x98F698, 0x98F64C))
                        return Result::Resumed;
                }
            }
            else if (side == 1)
            {
                // X > 8729.0 (0x46086400): c.le.s is false (bc1t not taken) for X above it
                r.s32(v0, 1);
                c->f[1] = g.read<float>(g.sp() + 44);
                r.s32(v0, 0x46080000u);
                r.u64(v0, r(v0) | 0x6400);
                c->f[0] = floatOf(0x46086400u);
                deep = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
            }
            else
            {
                // any other side: not deep; v0 = 1 was tested against the side and the result is 0
                r.s32(v0, 1);
            }
            r.s32(v0, deep ? 1 : 0);
            return frame.restoreAndReturn(0x98F6AC);
        }

        // 0xC76ED0, Pes6Player_RatioFromTwoByteIndices (name inferred). A record found through the global pointer at
        // 0xCCBE04 gives two bytes, x at +17 and y at +18, which index a 2-D table of 32-bit words (x stride 840,
        // y stride 26880, the second table 192 bytes after the first). Returns (float)second / (float)first, or 0.0
        // when the first word is zero. The DZ flag is set by the divide as the recompiled div.s does.
        Result tableRatio(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = g.read<uint32_t>(0xCCBE04u);
            const uint32_t x = g.read<uint8_t>(record + 17);
            const uint32_t y = g.read<uint8_t>(record + 18);
            const uint32_t offset = 840u * x + 26880u * y;
            r.s32(a1, 105u * x); // intermediate values of the index arithmetic (x * 105, y * 105 * 256)
            r.s32(a0, 840u * x);
            r.s32(v1, 26880u * y);

            const uint32_t firstCell = 0x592998u + offset;
            const uint32_t firstWord = g.read<uint32_t>(firstCell);
            r.s32(v0, firstWord);
            if (firstWord == 0)
            {
                c->f[0] = floatOf(0);
                return leafReturn(g, 0xC76F54);
            }
            const uint32_t secondCell = 0x592A58u + offset;
            r.s32(v0, secondCell);
            // both words are integers in the bit pattern: cvt.s.w of each, then the divide
            c->f[1] = FPU_CVT_S_W(int32_t(g.read<uint32_t>(secondCell)));
            c->f[0] = FPU_CVT_S_W(int32_t(firstWord));
            c->f[0] = g.fdiv(c->f[1], c->f[0]);
            return leafReturn(g, 0xC76F54);
        }

        // 0xC12860, Pes6Player_KindInPairTableTest (name inferred). The byte at +2 of the record in a0 ("kind") is
        // compared with the two bytes at 0xCB3410; if found, the record's u16 at +0 (or RAM address 5 when a0 is -1)
        // indexes a byte at 0xCC48C0+index+5 whose bits 0-1 decide the result 1. Otherwise the result is kind == 2 or
        // kind == 0x21. a2 is the index of the match (2 when none), v1 the address of the match, or the u16 when the
        // table byte was read through it.
        Result kindInPairTableTest(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            const uint8_t kind = g.read<uint8_t>(record + 2);
            r.z32(a1, kind);

            uint32_t index = 0;
            uint32_t entry = 0xCB3410u;
            bool found = false;
            for (;;)
            {
                if (g.read<uint8_t>(entry) == kind)
                {
                    found = true;
                    break;
                }
                ++index;
                ++entry;
                if (index >= 2)
                    break;
            }
            r.s32(a2, index);
            r.s32(v1, entry);

            bool flagged = false;
            if (found)
            {
                if (r(a0) == uint64_t(-1))
                {
                    // a0 == -1: v0 = 0, so the byte is read at address 5
                    flagged = (g.read<uint8_t>(5) & 3) != 0;
                }
                else
                {
                    const uint16_t key = g.read<uint16_t>(record);
                    r.z32(v1, key);
                    const uint32_t cell = 0xCC48C0u + key;
                    flagged = (g.read<uint8_t>(cell + 5) & 3) != 0;
                }
            }
            const bool result = flagged || kind == 2 || kind == 0x21;
            r.s32(v0, result ? 1 : 0);
            return leafReturn(g, 0xC128EC);
        }

        // 0xC7D750, Pes6Match_ReleaseSlotWhenFlagged (name inferred). Does nothing unless a0 == 0. Clears the slot index
        // at gp-19212; if the global at gp-19208 is set and bit 0 of the byte at 0xCCC010 is set, 0x2F9110 is called
        // with the pointer at 0xCCBFE0, then the 84-byte record of the slot (from 0xCCBFE0) has its word at +0 zeroed
        // and bit 0 of its byte +48 cleared. The frame saves ra only.
        Result releaseSlot(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            if (r(a0) != 0)
                return frame.restoreAndReturn(0xC7D7CC);
            const uint32_t gp0 = r.u32(gp);
            g.write<uint32_t>(gp0 - 19212, 0); // sw zero, in the delay slot of the test below
            r.s32(v1, g.read<uint32_t>(gp0 - 19208));
            if (r.u32(v1) == 0)
                return frame.restoreAndReturn(0xC7D7CC);
            r.z32(v1, g.read<uint8_t>(0xCCC010u));
            r.u64(v1, r(v1) & 1);
            if (r(v1) == 0)
                return frame.restoreAndReturn(0xC7D7CC);

            // jal 0x2F9110 with a0 = the record pointer (lui v0 = 0xCD0000 before it)
            r.s32(v0, 0xCD0000u);
            r.s32(a0, g.read<uint32_t>(0xCCBFE0u));
            if (!callAt(g, 0x2F9110, 0xC7D780))
                return Result::Resumed;

            // the slot index as the callee left it: record = base + 84 * slot (a2), a3 = 7 * slot on the way
            const uint32_t slot = g.read<uint32_t>(r.u32(gp) - 19212);
            const uint32_t record = 0xCCBFE0u + 84u * slot;
            r.s32(a1, 0xCCBFE0u);
            r.s32(a3, 7u * slot);
            r.s32(a2, record);
            r.s32(v1, 0xFFFFFFFEu); // li -2
            r.u64(a0, 0);           // andi a0, zero, 1
            g.write<uint32_t>(record, 0);
            r.z32(a1, g.read<uint8_t>(record + 48));
            r.u64(v1, r(a1) & r(v1)); // the flag byte with bit 0 cleared (or a0 = 0 changes nothing)
            r.u64(v1, r(v1) | r(a0));
            g.write<uint8_t>(record + 48, uint8_t(r(v1)));
            return frame.restoreAndReturn(0xC7D7CC);
        }

        // 0xA099C0, Pes6Anim_SwitchMotion11FTo12F (name inferred). Asks 0x9B30B0 for a value (u16 at +38 of the object
        // in a0, second argument a2). If it is below 16 and the object's motion record (pointer at +4) has the motion
        // id 0x11F, that motion is started as 0x12F through 0x209A00 (a2 = 0), the object's u16 at +52 takes a1, the word
        // at +28 is copied to +32 and the change is committed with 0x207390. Returns 1 when committed, else 0.
        Result switchMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s1, r(a0));
            r.u64(s0, r(a1));
            r.z32(a0, g.read<uint16_t>(r.u32(s1) + 38));
            r.u64(a1, r(a2));
            if (!callAt(g, 0x9B30B0, 0xA099DC))
                return Result::Resumed;

            const uint32_t value = r.u32(v0) & 0xFFFF;
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, value < 16 ? 1 : 0);
            if (value >= 16)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA09A40);
            }
            r.s32(a0, g.read<uint32_t>(r.u32(s1) + 4));
            r.s32(v0, 287);
            r.z32(v1, g.read<uint16_t>(r.u32(a0) + 48));
            if (r(v1) != 287)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA09A40);
            }
            r.s32(a1, 303); // the beql delay slot: the taken branch
            r.u64(a2, 0);   // the jal delay slot
            if (!callAt(g, 0x209A00, 0xA09A10))
                return Result::Resumed;
            g.write<uint16_t>(r.u32(s1) + 52, uint16_t(r(s0)));
            const uint32_t word = g.read<uint32_t>(r.u32(s1) + 28);
            r.s32(v0, word);
            g.write<uint32_t>(r.u32(s1) + 32, word);
            r.s32(a0, g.read<uint32_t>(r.u32(s1) + 4));
            r.s32(a1, 2); // the jal delay slot
            if (!callAt(g, 0x207390, 0xA09A28))
                return Result::Resumed;
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xA09A40);
        }

        // 0xC81BF0, Pes6Hud_UpdateComponent7Fade (table name). While the global at gp-19192 is set and bit 0 of the byte
        // at 0xCCC1F0 is set: 0x2D5870 on the transition at 0xCCC1D4 must return 1; then 0x2D58A0 on the same transition
        // gives s0, and if the flag is still set 0x2F9370 is called with the word at 0xCCC1D0 and 0x1D78B0 with its
        // result as a0 and the low byte of s0 as a1. Frame saves s0 and ra.
        Result updateFade(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 19192));
            if (r.u32(v1) == 0)
                return frame.restoreAndReturn(0xC81C74);
            r.z32(v1, g.read<uint8_t>(0xCCC1F0u));
            r.u64(v1, r(v1) & 1);
            if (r(v1) == 0)
                return frame.restoreAndReturn(0xC81C74);

            r.s32(a0, 0xCCC1D4u);
            if (!callAt(g, 0x2D5870, 0xC81C20))
                return Result::Resumed;
            r.u64(v1, 1);
            if (r(v0) != 1)
                return frame.restoreAndReturn(0xC81C74);

            r.s32(a0, 0xCCC1D4u);
            if (!callAt(g, 0x2D58A0, 0xC81C38))
                return Result::Resumed;
            r.u64(s0, r(v0));
            r.z32(v1, g.read<uint8_t>(0xCCC1F0u));
            r.u64(v1, r(v1) & 1);
            if (r(v1) == 0)
                return frame.restoreAndReturn(0xC81C74);

            r.s32(v0, 0xCD0000u);
            r.s32(a0, g.read<uint32_t>(0xCCC1D0u));
            if (!callAt(g, 0x2F9370, 0xC81C58))
                return Result::Resumed;
            r.u64(a1, r(s0) & 0xFF);
            r.u64(a0, r(v0));
            if (!callAt(g, 0x1D78B0, 0xC81C64))
                return Result::Resumed;
            return frame.restoreAndReturn(0xC81C74);
        }

        // 0x9840C0, Pes6Ai_ApplySetPieceTargetKind7 (name inferred). For an object whose byte +22 is 7: stores its two
        // float arguments (f12, f13) at +108 and +112, calls 0x96BF00 on the object, then truncates the stored pair and
        // calls 0x9B33A0 with the integers, then 0x908140 and 0x907CC0 with the returned value. When 0x907CC0 returns
        // non-zero, bit 11 of the word at +176 is set (a backward branch, a checkpoint).
        Result applySetPieceTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            r.s32(v1, 7);
            r.u64(s1, r(a0));
            r.z32(a1, g.read<uint8_t>(r.u32(s1) + 22));
            const uint32_t obj = r.u32(s1);
            if (r(a1) != 7)
                return frame.restoreAndReturn(0x984150);

            g.write<uint32_t>(obj + 108, bitsOf(c->f[12]));
            g.write<uint32_t>(obj + 112, bitsOf(c->f[13])); // the jal delay slot
            if (!callAt(g, 0x96BF00, 0x9840E4))
                return Result::Resumed;

            // lwc1 both (s1 as the callee left it), trunc.w.s both in place; their integer bits are a1 and a2 (mfc1)
            const uint32_t after = r.u32(s1);
            c->f[1] = floatOf(g.read<uint32_t>(after + 108));
            c->f[0] = floatOf(g.read<uint32_t>(after + 112));
            const int32_t tx = FPU_CVT_W_S(c->f[1]);
            c->f[1] = floatOf(uint32_t(tx));
            const int32_t tz = FPU_CVT_W_S(c->f[0]);
            c->f[0] = floatOf(uint32_t(tz));
            r.s32(a1, uint32_t(tx));
            r.s32(a2, uint32_t(tz));
            r.u64(a0, r(s1)); // the jal delay slot
            if (!callAt(g, 0x9B33A0, 0x984104))
                return Result::Resumed;
            r.u64(s0, r(v0));

            r.u64(a0, r(s1));
            r.u64(a1, r(s0)); // the jal delay slot
            if (!callAt(g, 0x908140, 0x984114))
                return Result::Resumed;
            r.u64(a1, r(s0));
            r.u64(a0, r(s1)); // the jal delay slot
            if (!callAt(g, 0x907CC0, 0x984120))
                return Result::Resumed;

            if (r(v0) != 0)
            {
                // bnezl taken: the delay slot loads the word at +176, bit 11 is set and stored, then the backward b
                r.s32(v1, g.read<uint32_t>(r.u32(s1) + 176));
                r.u64(v1, r(v1) | 0x800);
                g.write<uint32_t>(r.u32(s1) + 176, uint32_t(r(v1)));
                if (backAt(g, 0x98413C, 0x984130))
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(0x984150);
        }

        // 0x9960C0, Pes6Match_UpdatePlayEventFlags (table name). The tracker P (pointer at gp-31080) latches the event word
        // at 0x591DC4 against its word +28 while its word +4 is set: a new event sets bit 0 of the flags byte at P+653;
        // otherwise bit 0 is cleared and the function jumps back to its head (a checkpoint). Then bit 2 is cleared when
        // set (a checkpoint); when bit 1 is set, bit 1 is cleared and bit 2 set (a checkpoint). Every pass re-reads P.
        Result updatePlayEventFlags(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t gp0 = r.u32(gp);
            const uint32_t tracker = g.read<uint32_t>(gp0 - 31080);
            r.s32(a1, tracker);
            r.s32(a0, g.read<uint32_t>(0x591DC4u));
            r.s32(v1, g.read<uint32_t>(tracker + 28));
            const uint32_t flagAddr = tracker + 653;
            const bool newEvent = r(a0) == r(v1) && g.read<uint32_t>(tracker + 4) != 0;
            r.z32(v1, g.read<uint8_t>(flagAddr));
            if (newEvent)
            {
                r.u64(v1, r(v1) | 1);
                g.write<uint8_t>(flagAddr, uint8_t(r(v1)));
            }
            else
            {
                r.u64(v1, r(v1) & 0xFE);
                g.write<uint8_t>(flagAddr, uint8_t(r(v1)));
                if (backAt(g, 0x996130, 0x9960F0))
                    return Result::Resumed;
            }

            // head at 0x9960F0: the flags byte again, through P
            const uint32_t p1 = g.read<uint32_t>(gp0 - 31080);
            r.s32(v1, p1);
            r.z32(a0, g.read<uint8_t>(p1 + 653));
            r.s32(a1, p1 + 653);
            r.u64(v1, r(a0) & 4);
            if (r(v1) != 0)
            {
                // bit 2 set: clear it (the delay slot), store, and jump back to the bit-1 test (a checkpoint)
                r.u64(v1, r(a0) & 0xFB);
                g.write<uint8_t>(r.u32(a1), uint8_t(r(v1)));
                if (backAt(g, 0x996138, 0x996108))
                    return Result::Resumed;
            }

            // 0x996108: bit 1 of the byte as it is now
            const uint32_t p2 = g.read<uint32_t>(gp0 - 31080);
            r.s32(v1, p2);
            r.z32(a0, g.read<uint8_t>(p2 + 653));
            r.s32(a1, p2 + 653);
            r.u64(v1, r(a0) & 2);
            if (r(v1) != 0)
            {
                // bit 1 set: clear it, set bit 2 in the stored byte (a checkpoint back to 0x996120)
                r.u64(v1, r(a0) & 0xFD);
                g.write<uint8_t>(r.u32(a1), uint8_t(r(v1)));
                r.s32(a0, g.read<uint32_t>(gp0 - 31080));
                r.z32(v1, g.read<uint8_t>(r.u32(a0) + 653));
                r.u64(v1, r(v1) | 4);
                g.write<uint8_t>(r.u32(a0) + 653, uint8_t(r(v1)));
                if (backAt(g, 0x996150, 0x996120))
                    return Result::Resumed;
            }
            return leafReturn(g, 0x996158);
        }

        // 0xB046A0, Pes6Player_StoreIndexedCount (name inferred). The object in a0 has a record (+4) whose u16 at +48 is an
        // index into a word table at gp-32420 (+12248), and whose float at +56 is truncated to an integer t. The value
        // (table word - 2 - t) goes through 0x9F4AC0 and the result is clamped to at least 2; 0x9B3070 gets the object's
        // u16 at +38 and a1 = s0, 0xA97C10 gets that result's low 16 bits and the clamped count, and its result is stored
        // as u16 at +56.
        Result storeIndexedCount(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s1, r(a0));
            r.u64(s0, r(a1));
            const uint32_t object = r.u32(s1);
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
            r.s32(a1, g.read<uint32_t>(object + 4));
            const uint32_t kind = g.read<uint16_t>(r.u32(a1) + 48);
            r.z32(v1, kind);
            c->f[0] = floatOf(g.read<uint32_t>(r.u32(a1) + 56));
            r.s32(v1, kind << 2);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.s32(v0, g.read<uint32_t>(r.u32(v0) + 12248));
            const int32_t t = FPU_CVT_W_S(c->f[0]);
            c->f[0] = floatOf(uint32_t(t));
            r.s32(v1, r.u32(v0) - 2);
            r.s32(v0, uint32_t(t));
            r.s32(a1, r.u32(v1) - r.u32(v0)); // the jal delay slot
            if (!callAt(g, 0x9F4AC0, 0xB046E4))
                return Result::Resumed;

            r.u64(s2, r(v0));
            r.u64(at, int64_t(r(s2)) < 2 ? 1 : 0);
            if (r(at) != 0)
                r.s32(s2, 2); // count clamped to 2
            r.z32(a0, g.read<uint16_t>(r.u32(s1) + 38));
            r.u64(a1, r(s0)); // the jal delay slot
            if (!callAt(g, 0x9B3070, 0xB04704))
                return Result::Resumed;

            r.u64(a1, r(s2));
            r.u64(a0, r(v0) & 0xFFFF); // the jal delay slot (andi)
            if (!callAt(g, 0xA97C10, 0xB04710))
                return Result::Resumed;
            g.write<uint16_t>(r.u32(s1) + 56, uint16_t(r(v0)));
            return frame.restoreAndReturn(0xB0472C);
        }

        // 0xC22E20, Pes6Match_TickCountdownSlots (name inferred). Loops over 22 slots of 64 bytes from 0xCB52A0, each with
        // a record at +1724. An active record (non-zero word there) has its counter at +8 counted down (a checkpoint)
        // and its tick counter at +4 counted up; when the counter reaches zero, 0x1C48E8 is called with the record,
        // a1 = 0 and a2 = 64. One checkpoint per slot back to the loop head.
        Result tickCountdownSlots(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s1, 0);
            r.s32(s0, 0xCB0000u + 21152u);
            for (;;)
            {
                const uint32_t rec = r.u32(s0) + 1724;
                r.s32(v1, g.read<uint32_t>(rec));
                r.s32(a0, rec);
                if (r(v1) != 0)
                {
                    r.s32(v1, g.read<uint32_t>(rec + 8));
                    if (r(v1) != 0)
                    {
                        // count the counter down, store it, and go back to the tick count (a checkpoint)
                        r.s32(v1, r.u32(v1) - 1);
                        g.write<uint32_t>(rec + 8, r.u32(v1));
                        if (backAt(g, 0xC22E98, 0xC22E58))
                            return Result::Resumed;
                    }
                    // tick count up; when the counter is zero, the slot fires
                    r.s32(v1, g.read<uint32_t>(rec + 4) + 1);
                    g.write<uint32_t>(rec + 4, r.u32(v1));
                    r.s32(v1, g.read<uint32_t>(rec + 8));
                    if (r(v1) == 0)
                    {
                        r.u64(a1, 0);
                        r.s32(a2, 64); // the jal delay slot
                        if (!callAt(g, 0x1C48E8, 0xC22E74))
                            return Result::Resumed;
                    }
                }
                // next slot: 22 slots, the loop back is a checkpoint
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v1, int64_t(r(s1)) < 22 ? 1 : 0);
                r.s32(s0, r.u32(s0) + 64); // the bnez delay slot
                if (r(v1) == 0)
                    break;
                if (backAt(g, 0xC22E88, 0xC22E3C))
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC22EAC);
        }

        // 0xC7F0D0, Pes6Match_CallSlotHandlers (name inferred). For the two slot pointers at 0xCCC070/74 (records of 88
        // bytes from 0xCCC080, object at +4): an active slot gets the slot counter stored at gp-19200, and 0x2D5980 is
        // called on the object with a1 = a0 of this function, then 0x2D5960 with a1 = 0. Two passes, one checkpoint back.
        Result callSlotHandlers(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s3, r(a0));
            r.u64(s2, 0);
            r.s32(s1, 0xCCC070u);
            r.s32(s0, 0xCCC080u);
            for (;;)
            {
                if (g.read<uint32_t>(r.u32(s1)) != 0)
                {
                    r.s32(s4, r.u32(s0) + 4);
                    r.u64(a1, r(s3));
                    r.u64(a0, r(s4));
                    g.write<uint32_t>(r.u32(gp) - 19200, r.u32(s2)); // the jal delay slot
                    if (!callAt(g, 0x2D5980, 0xC7F11C))
                        return Result::Resumed;
                    r.u64(a0, r(s4));
                    r.u64(a1, 0); // the jal delay slot
                    if (!callAt(g, 0x2D5960, 0xC7F128))
                        return Result::Resumed;
                }
                r.s32(s2, r.u32(s2) + 1);
                r.u64(v1, int64_t(r(s2)) < 2 ? 1 : 0);
                r.s32(s1, r.u32(s1) + 4);
                r.s32(s0, r.u32(s0) + 88); // the bnez delay slot
                if (r(v1) == 0)
                    break;
                if (backAt(g, 0xC7F13C, 0xC7F104))
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC7F160);
        }

        // 0xBC54E0, Pes6Match_ProbeModeFlag (name inferred). The mode byte at 0x591C09 decides the path: mode 5 asks 0xB29110
        // (result 1 when non-zero). Otherwise 0xBC44F0 must be non-zero, then 0xC00390 and 0xC00440 (a0 = 1) run, then
        // 0x2DCA30; a non-zero result there calls the diagnostic 0x853220 (a0 = -9, two string pointers, a3 = 7) and
        // the backward branch back is a checkpoint. The result is 1 unless an early test failed (0).
        Result probeModeFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            r.z32(v0, g.read<uint8_t>(0x591C09u));
            r.s32(v1, 5);
            r.u64(s0, 0);
            if (r(v0) == r(v1))
            {
                if (!callAt(g, 0xB29110, 0xBC553C))
                    return Result::Resumed;
                if (r(v0) != 0)
                    r.s32(s0, 1);
                r.u64(v0, r(s0));
                return frame.restoreAndReturn(0xBC5584);
            }

            if (!callAt(g, 0xBC44F0, 0xBC5500))
                return Result::Resumed;
            if (r(v0) == 0)
            {
                r.u64(v0, r(s0));
                return frame.restoreAndReturn(0xBC5584);
            }
            r.s32(a0, 1);
            if (!callAt(g, 0xC00390, 0xBC5510))
                return Result::Resumed;
            r.u64(a1, r(v0)); // move a1, v0
            r.s32(a0, 1);
            if (!callAt(g, 0xC00440, 0xBC551C))
                return Result::Resumed;
            if (!callAt(g, 0x2DCA30, 0xBC5524))
                return Result::Resumed;
            if (r(v0) != 0)
            {
                // the diagnostic: a0 = -9, a1/a2 the two string pointers (lui + addiu), a3 = 7
                r.s32(a1, 0x850000u + 9440u);
                r.s32(a2, 0x850000u + 20864u);
                r.s32(a0, uint32_t(-9));
                r.s32(a3, 7);
                if (!callAt(g, 0x853220, 0xBC556C))
                    return Result::Resumed;
                if (backAt(g, 0xBC5574, 0xBC5534))
                    return Result::Resumed;
            }
            r.s32(s0, 1);
            r.u64(v0, r(s0));
            return frame.restoreAndReturn(0xBC5584);
        }
    }

    void addW12Rewrites()
    {
        auto w12 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t stackBytes, bool wholeRam) {
            Rewrite r{.name = name, .group = "w12", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        // leaves write nothing but their frame (or nothing): the window check of the frame is enough
        w12("Pes6MatchClock_ComputePeriodScale", 0x9A01D0, periodScale, 1u << v0, 64, false);
        w12("Pes6Ai_IsPlayDeepInOwnHalf", 0x98F620, isPlayDeepInOwnHalf, 1u << v0, 4096, true);
        w12("Pes6Player_RatioFromTwoByteIndices", 0xC76ED0, tableRatio, 0, 64, false);
        w12("Pes6Player_KindInPairTableTest", 0xC12860, kindInPairTableTest, 1u << v0, 64, false);
        w12("Pes6Match_ReleaseSlotWhenFlagged", 0xC7D750, releaseSlot, 0, 4096, true);
        w12("Pes6Anim_SwitchMotion11FTo12F", 0xA099C0, switchMotion, 1u << v0, 4096, true);
        w12("Pes6Hud_UpdateComponent7Fade", 0xC81BF0, updateFade, 1u << v0, 4096, true);
        w12("Pes6Ai_ApplySetPieceTargetKind7", 0x9840C0, applySetPieceTarget, 1u << v0, 4096, true);
        w12("Pes6Match_UpdatePlayEventFlags", 0x9960C0, updatePlayEventFlags, 0, 64, true);
        w12("Pes6Player_StoreIndexedCount", 0xB046A0, storeIndexedCount, 0, 4096, true);
        w12("Pes6Match_TickCountdownSlots", 0xC22E20, tickCountdownSlots, 0, 4096, true);
        w12("Pes6Match_CallSlotHandlers", 0xC7F0D0, callSlotHandlers, 0, 4096, true);
        w12("Pes6Match_ProbeModeFlag", 0xBC54E0, probeModeFlag, 1u << v0, 4096, true);
    }
}
