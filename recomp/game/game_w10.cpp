// Match-overlay helpers, group w10: an event-listener walk, a 16-bit mode remap, table lookups, two small restart
// probes, the slot-table readers and a percent roll. Hex offsets. Integer ops write the low 64 bits of a register and
// keep its upper half (SET_GPR_*), as the PS2 does; a saved register is restored with its full 128 bits (Frame).
#include "game_types.h"
#include "ps2_runtime_macros.h"
#include "rewrite.h"

#include <bit>
#include <cstdint>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Typed access to the 64-bit GPR file: each setter keeps the upper half, 32-bit results are sign-extended.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // FCR31 condition flag (c.lt.s and friends)
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // A stack frame: the callee-saved registers (s0 upward at sp, s1 at sp+16, ...) and ra at raOffset are stored
        // when the frame is entered and restored on return. A scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            // false = the frame is not plain RAM or not 16-byte aligned: nothing is changed, the original runs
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

            // the frame is popped and the function returns through the jr ra at jrPc (its delay slot is the sp update)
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

        // A JAL or JALR at callSite (its delay slot has run; ra = callSite + 8). False = the callee or the scheduler
        // stopped the run: the caller returns at once and the original resumes after the call.
        bool callAt(Guest &g, uint32_t target, uint32_t callSite)
        {
            g.ctx()->branch_pc = callSite;
            g.ctx()->in_delay_slot = false;
            return g.call(target, callSite);
        }

        // A taken backward branch at site (its delay slot has run) to head. True = the scheduler stopped the run there.
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // a leaf's return through the jr ra at jrPc
        Result returnAt(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // The slot table shared by 0xC76890, 0xC76B40 and 0xC76C10 (names inferred from what they read): the word at
        // 0xCDBDE8 (X) and the word at 0xCCBDE4 (Y, the first entry of the table at 0xCCBDE0). Leaves a0 = -1, v0 = 0,
        // a1 = the table, v1 = the last word read, and a2 = 1 only when neither word is -1. Returns a2 == 1.
        bool slotPrefix(Guest &g)
        {
            Regs r{g.ctx()};
            r.s32(a0, uint32_t(-1));
            r.u64(v0, 0);
            r.u64(a2, 0);
            const int32_t x = g.read<int32_t>(0xCDBDE8);
            r.s32(v1, uint32_t(x));
            r.s32(a1, 0xCCBDE0);
            if (x == -1)
                return false;
            const int32_t y = g.read<int32_t>(0xCCBDE4);
            r.s32(v1, uint32_t(y));
            if (y == -1)
                return false;
            r.u64(a2, 1);
            return true;
        }

        // 99E3C0, Pes6Input_RemapNibbleByMode (role inferred). Keeps the high nibble of a0 (a0 & 0xF0) and reorders its
        // bits by the 16-bit mode word at RAM 0x59274A:
        //   0x8000: bits 5..7 move down one place, bit 4 moves up three places;
        //   0x0000: bits 4..6 move up one place, bit 7 moves down four places;
        //   other:  the nibble as it is.
        // v1 is left as the mode or as the shifted intermediate; the last `and 0xFF` is the delay slot of the jr.
        Result remapNibbleByMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint64_t nibble = r(a0) & 0xF0; // andi v0,a0,0xF0 ; andi a0,v0,0xFF
            r.u64(a0, nibble);
            const uint16_t mode = g.read<uint16_t>(0x59274A);
            r.u64(v1, mode); // lhu v1
            uint64_t out;
            if (mode == 0x8000)
            {
                // sra v1,v1,1 of the bits 5..7; sll v0,v0,3 of bit 4; or; and 0xFF
                r.s32(v1, uint32_t(int32_t(uint32_t(nibble & 0xE0)) >> 1));
                r.s32(v0, uint32_t(nibble & 0x10) << 3);
                out = (r(v1) | r(v0)) & 0xFF;
            }
            else if (mode == 0)
            {
                // sll v1,v1,1 of bits 4..6; sra v0,v0,3 of bit 7; or; and 0xFF
                r.s32(v1, uint32_t(nibble & 0x70) << 1);
                r.s32(v0, uint32_t(int32_t(uint32_t(nibble & 0x80)) >> 3));
                out = (r(v1) | r(v0)) & 0xFF;
            }
            else
            {
                out = nibble & 0xFF;
            }
            r.u64(v0, out & 0xFF); // the jr's delay slot: andi v0,v0,0xFF
            c->branch_pc = 0x99E420;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // A0DD50, Pes6Player_MatchesTableRow (role inferred). The record at a0 holds a code at +0 and a row key at +19.
        // The row is found at 2*key in three byte columns at RAM 0x591E4F, 0x591F16 and 0x591F17. Returns 1 when the
        // code equals a byte of one of the three columns, else 0.
        Result matchesTableRow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t record = r.u32(a0);
            const uint8_t row = g.read<uint8_t>(record + 19); // lbu a1,19(a0)
            r.u64(a1, row);
            const uint32_t offset = uint32_t(int32_t(row) << 1); // sll a0,a1,1 (32-bit)
            r.s32(a0, offset);
            const uint8_t code = g.read<uint8_t>(record); // lbu v1,0(a0)
            r.u64(v1, code);
            static constexpr uint32_t columns[3] = {0x591E4F, 0x591F16, 0x591F17};
            bool hit = false;
            for (uint32_t column : columns)
            {
                const uint8_t entry = g.read<uint8_t>(column + offset);
                r.u64(v0, entry); // the last entry read stays in v0 unless it matched
                if (code == entry)
                {
                    hit = true;
                    break;
                }
            }
            r.u64(v0, hit ? 1 : 0);
            return returnAt(g, 0xA0DDC4);
        }

        // BCC980, Pes6Match_CombineTwoProbes (role of the probe inferred). Calls the probe 0xBCC670 with a0 = 0 and
        // with a0 = 1 (the second result is stored at sp+44, the first at sp+40). Returns 1 when either result is 1,
        // else 2 when either is 2, else 0.
        Result combineTwoProbes(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            r.u64(a0, 0);
            if (!callAt(g, 0xBCC670, 0xBCC98C)) return Result::Resumed;
            const uint32_t first = r.u32(v0);
            g.write<uint32_t>(sp + 40, first);
            r.s32(a0, 1);
            r.s32(s0, sp + 44); // set in the delay slot of the second call
            if (!callAt(g, 0xBCC670, 0xBCC99C)) return Result::Resumed;
            g.write<uint32_t>(sp + 44, r.u32(v0));
            // compare the first (sign-extended, as lw) and the second result against 1, then 2
            r.s32(a0, first);
            r.s32(v1, 1);
            if (r(a0) == r(v1) || r(v0) == r(v1))
            {
                r.u64(v0, 1);
            }
            else
            {
                r.s32(v1, 2);
                r.u64(v0, (r(a0) == r(v1) || r(v0) == r(v1)) ? 2 : 0);
            }
            return frame.restoreAndReturn(0xBCC9EC);
        }

        // BDA260, Pes6MatchFlow_IsPenaltyRestart (name from docs/function_names.tsv). Probe 0x9E1C90 (Pes6MatchFlow_GetState)
        // with a0 = 0 must return 4, then with a0 = 1 must return 14, and the bytes at 0x5926FD must be 1 and at 0x5926FF 5.
        Result isPenaltyRestart(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(a0, 0);
            if (!callAt(g, 0x9E1C90, 0xBDA268)) return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            if (r(v1) != 4)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA2D8);
            }
            r.u64(a0, 1);
            if (!callAt(g, 0x9E1C90, 0xBDA288)) return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            if (r(v1) != 14)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA2D8);
            }
            r.u64(v0, 1);
            r.u64(v1, g.read<uint8_t>(0x5926FD));
            if (r(v1) != r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBDA2D8);
            }
            r.u64(a0, 5);
            r.u64(v1, g.read<uint8_t>(0x5926FF));
            if (r(v1) != r(a0))
                r.u64(v0, 0);
            return frame.restoreAndReturn(0xBDA2D8);
        }

        // BD9DF0, Pes6MatchFlow_IsKickerRestartWindow (role inferred). Probe 0x9E1C90 with a0 = 0 must return 4; then the
        // bytes at 0x5926FD == 1, 0x5926FF is 4 or 5, and 0x5926FE == 4. Returns 1 when all hold, else 0.
        Result isKickerRestartWindow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(a0, 0);
            if (!callAt(g, 0x9E1C90, 0xBD9DF8)) return Result::Resumed;
            r.u64(v0, r(v0) & 0xFF);
            r.u64(a0, 4);
            if (r(v0) != r(a0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9E5C);
            }
            r.u64(v0, 1);
            r.u64(v1, g.read<uint8_t>(0x5926FD));
            if (r(v1) != r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9E5C);
            }
            // sltiu at,v1,2 after addiu v1,v1,-4: the byte is 4 or 5
            r.s32(v1, uint32_t(int32_t(g.read<uint8_t>(0x5926FF)) - 4));
            r.u64(at, uint64_t(r(v1)) < 2);
            if (!r(at))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9E5C);
            }
            r.u64(v1, g.read<uint8_t>(0x5926FE));
            if (r(v1) != r(a0))
                r.u64(v0, 0);
            return frame.restoreAndReturn(0xBD9E5C);
        }

        // C76B40, Pes6Match_ReadSlotCachedValue (role inferred). With both slot words set, the word at 0xCCBDE4 is the index:
        // 0..7 gives the index itself, 8 gives the word at 0xCCBDE0, anything else gives 0. Without both: 0.
        Result readSlotCachedValue(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const bool both = slotPrefix(g);
            r.u64(v1, 1);
            if (!both)
                return returnAt(g, 0xC76BAC);
            r.s32(v1, 0xCD0000); // lui v1,0xcd
            r.s32(a0, uint32_t(g.read<int32_t>(0xCCBDE4)));
            r.s32(a1, 0xCCBDE0);
            r.u64(at, uint64_t(r(a0)) < 8);
            if (r(at))
            {
                r.u64(v0, r(a0));
            }
            else
            {
                r.s32(v1, 8);
                if (r(a0) == 8)
                    r.s32(v0, uint32_t(g.read<int32_t>(0xCCBDE0)));
            }
            return returnAt(g, 0xC76BAC);
        }

        // C76C10, Pes6Match_CheckCachedSlotPlayer (role inferred). With both slot words set, the record at 0xCDBDF0 must
        // hold 1 at +44, and the byte at +2 of the record its word +0 points to must be 1. Returns 1 when so, else 0.
        Result checkCachedSlotPlayer(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const bool both = slotPrefix(g);
            r.u64(a1, 1);
            if (!both)
                return returnAt(g, 0xC76C7C);
            const uint32_t record = g.read<uint32_t>(0xCDBDF0);
            r.s32(a0, record);
            if (record == 0)
                return returnAt(g, 0xC76C7C);
            r.u64(v1, g.read<uint8_t>(record + 44));
            if (r(v1) != r(a1))
                return returnAt(g, 0xC76C7C);
            r.s32(v1, g.read<uint32_t>(record));
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 2));
            if (r(v1) == r(a1))
                r.u64(v0, r(a1));
            return returnAt(g, 0xC76C7C);
        }

        // C76890, Pes6Match_ReadCachedSideCode (role inferred). With both slot words set and the pointer at 0xCDBDEC not
        // null, calls 0x292F00 with the byte at +16 of that record and returns its low byte. Else 0.
        Result readCachedSideCode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const bool both = slotPrefix(g);
            r.u64(v1, 1);
            if (!both)
                return frame.restoreAndReturn(0xC768F4);
            const uint32_t record = g.read<uint32_t>(0xCDBDEC);
            r.s32(v1, record);
            if (record == 0)
                return frame.restoreAndReturn(0xC768F4);
            r.u64(a0, g.read<uint8_t>(record + 16)); // the delay slot of the call
            if (!callAt(g, 0x292F00, 0xC768E4)) return Result::Resumed;
            r.u64(v0, r(v0) & 0xFF);
            return frame.restoreAndReturn(0xC768F4);
        }

        // BBB780, Pes6Random_RollPercentBelow (role inferred). Draws a value from 0 to 32767 with 0x151D80, reduces it to a
        // percent (0..99, the div by 100: LO = quotient, HI = remainder) and returns 1 when it is below the signed
        // 16-bit value of a0. The seed word at gp-19448 is refreshed through 0x151FC0 and 0x151FA0 (inferred).
        Result rollPercentBelow(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t seedAddr = g.reg(gp) - 19448;
            r.u64(s1, r(a0));
            r.s32(a1, uint32_t(g.read<int32_t>(seedAddr)));
            r.s32(a0, 1);
            if (!callAt(g, 0x151FC0, 0xBBB798)) return Result::Resumed;
            r.s32(a0, 1);
            r.s32(a1, 32767);
            if (!callAt(g, 0x151D80, 0xBBB7A4)) return Result::Resumed;
            const uint64_t draw = r(v0) & 0xFFFF;
            r.u64(s0, draw);
            r.s32(a0, 1);
            if (!callAt(g, 0x151FA0, 0xBBB7B0)) return Result::Resumed;
            g.write<uint32_t>(seedAddr, r.u32(v0));
            // div s0 by 100 (32-bit operands, results sign-extended into LO and HI)
            const int32_t value = int32_t(uint32_t(draw));
            c->lo = uint64_t(int64_t(value / 100));
            c->hi = uint64_t(int64_t(value % 100));
            r.u64(v1, c->hi); // mfhi v1
            // dsll32/dsra32 16: the low 16 bits of a0, sign-extended
            const int64_t threshold = int64_t(int16_t(uint16_t(r(s1))));
            r.u64(v0, r.s(v1) < threshold);
            return frame.restoreAndReturn(0xBBB7E0);
        }

        // C74810, Pes6Game_SyncFlagWithCallbacks (role inferred). Probe A (0x9A2A70) chooses the branch; probe B (0x9A2A80)
        // is then read against 1 (nonzero branch) or 0 (zero branch). Both branches end by calling 0x9A2A90 with 0 or 1,
        // and the nonzero branch first calls 0x120D90(0x9A1EA0, 10), the zero branch 0x120D00(0x9A1EA0).
        Result syncFlagWithCallbacks(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            if (!callAt(g, 0x9A2A70, 0xC74818)) return Result::Resumed;
            if (r(v0) == 0)
            {
                // zero branch: probe B must be zero too, then re-arm the flag with 1
                if (!callAt(g, 0x9A2A80, 0xC7485C)) return Result::Resumed;
                if (r(v0) != 0)
                    return frame.restoreAndReturn(0xC74884);
                r.s32(a0, 0x9A1EA0);
                if (!callAt(g, 0x120D00, 0xC74870)) return Result::Resumed;
                r.s32(a0, 1);
                if (!callAt(g, 0x9A2A90, 0xC74878)) return Result::Resumed;
                return frame.restoreAndReturn(0xC74884);
            }
            // nonzero branch: probe B must be 1, then clear the flag with 0
            if (!callAt(g, 0x9A2A80, 0xC74828)) return Result::Resumed;
            r.u64(v1, 1);
            if (r(v0) != r(v1))
                return frame.restoreAndReturn(0xC74884);
            r.s32(a0, 0x9A1EA0);
            r.s32(a1, 10);
            if (!callAt(g, 0x120D90, 0xC74844)) return Result::Resumed;
            r.u64(a0, 0);
            if (!callAt(g, 0x9A2A90, 0xC7484C)) return Result::Resumed;
            return frame.restoreAndReturn(0xC74884);
        }

        // C93D40, Pes6Match_ForEachSlotWithByte (role inferred). The list at gp-19132 holds a base pointer (+0) and a
        // count (+4). For each index i < count: calls 0xC89450(base + i, a0 & 0xFF). Returns the last call's result.
        Result forEachSlotWithByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(s1, uint32_t(g.read<int32_t>(g.reg(gp) - 19132)));
            r.u64(s0, r(a0));
            if (r(s1) != 0)
            {
                r.s32(v1, uint32_t(g.read<int32_t>(r.u32(s1) + 4)));
                r.u64(s2, 0);
                if (r.s(v1) > 0)
                {
                    r.s32(v0, uint32_t(g.read<int32_t>(r.u32(s1))));
                    for (;;)
                    {
                        r.u64(a1, r(s0) & 0xFF);
                        r.s32(a0, r.u32(v0) + r.u32(s2));
                        if (!callAt(g, 0xC89450, 0xC93D74)) return Result::Resumed;
                        r.s32(v1, uint32_t(g.read<int32_t>(r.u32(s1) + 4)));
                        r.s32(s2, r.u32(s2) + 1);
                        r.u64(v1, r.s(s2) < r.s(v1));
                        if (!r(v1))
                            break;
                        r.s32(v0, uint32_t(g.read<int32_t>(r.u32(s1)))); // delay slot of the taken branch
                        if (loopBack(g, 0xC93D88, 0xC93D70)) return Result::Resumed;
                    }
                }
            }
            return frame.restoreAndReturn(0xC93DA0);
        }

        // C13AB0, Pes6Match_NotifyEventListeners (name from docs/function_names.tsv). Calls each listener of a linked list
        // as callback(event, payload) with event = a1 and payload = a2. Node: +0 next, +4 callback; the list header holds
        // the first node at +8.
        Result notifyEventListeners(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s2, r(a1)); // event
            r.u64(s1, r(a2)); // payload (delay slot of the list test)
            if (r(a0) != 0)
            {
                r.s32(s0, uint32_t(g.read<int32_t>(r.u32(a0) + 8)));
                if (r(s0) != 0)
                {
                    for (;;)
                    {
                        r.s32(v0, uint32_t(g.read<int32_t>(r.u32(s0) + 4))); // callback
                        r.u64(a0, r(s2));
                        r.u64(a1, r(s1));
                        if (!callAt(g, r.u32(v0), 0xC13AE4)) return Result::Resumed;
                        r.s32(s0, uint32_t(g.read<int32_t>(r.u32(s0)))); // next
                        if (r(s0) == 0)
                            break;
                        if (loopBack(g, 0xC13AF0, 0xC13ADC)) return Result::Resumed;
                    }
                }
            }
            return frame.restoreAndReturn(0xC13B08);
        }

        // 967A00, Pes6Player_CheckKindAndFloatLimit (role inferred). The kind byte at +22 of the record in a0:
        //   19, 1 or 14: returns 1 when the float at +20 of the record at gp-32252 is below -256.0, else 0;
        //   2: returns 1 when the halfword at +24 is 212 or 69, else 0;
        //   otherwise 0.
        Result checkKindAndFloatLimit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint8_t kind = g.read<uint8_t>(r.u32(a0) + 22);
            r.u64(v1, kind);
            if (kind == 19 || kind == 1 || kind == 14)
            {
                const uint32_t block = uint32_t(g.read<int32_t>(g.reg(gp) - 32252));
                r.s32(v1, block);
                c->f[0] = std::bit_cast<float>(0xC3800000u); // -256.0
                c->f[1] = g.read<float>(block + 20);
                const bool below = r.compare(c->f[1] < c->f[0]);
                r.u64(v0, below ? 1 : 0);
                return returnAt(g, 0x967A8C);
            }
            if (kind == 2)
            {
                r.u64(v1, g.read<uint16_t>(r.u32(a0) + 24));
                r.u64(v0, (r(v1) == 212 || r(v1) == 69) ? 1 : 0);
                return returnAt(g, 0x967A8C);
            }
            r.u64(v0, 0);
            return returnAt(g, 0x967A8C);
        }
    }

    void addW10Rewrites()
    {
        auto overlay = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns) {
            Rewrite r{.name = name, .group = "w10", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        overlay("Pes6Match_NotifyEventListeners", 0xC13AB0, notifyEventListeners, 0);
        overlay("Pes6Input_RemapNibbleByMode", 0x99E3C0, remapNibbleByMode, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it alone (bisection to vb5200, 14/12)
        // overlay("Pes6Player_MatchesTableRow", 0xA0DD50, matchesTableRow, 1u << v0);
        overlay("Pes6Match_CombineTwoProbes", 0xBCC980, combineTwoProbes, 1u << v0);
        overlay("Pes6MatchFlow_IsPenaltyRestart", 0xBDA260, isPenaltyRestart, 1u << v0);
        overlay("Pes6MatchFlow_IsKickerRestartWindow", 0xBD9DF0, isKickerRestartWindow, 1u << v0);
        overlay("Pes6Match_ReadSlotCachedValue", 0xC76B40, readSlotCachedValue, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it alone (bisection, 14/12)
        // overlay("Pes6Match_CheckCachedSlotPlayer", 0xC76C10, checkCachedSlotPlayer, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it alone (bisection, 14/12)
        // overlay("Pes6Match_ReadCachedSideCode", 0xC76890, readCachedSideCode, 1u << v0);
        overlay("Pes6Random_RollPercentBelow", 0xBBB780, rollPercentBelow, 1u << v0);
        overlay("Pes6Game_SyncFlagWithCallbacks", 0xC74810, syncFlagWithCallbacks, 0);
        overlay("Pes6Match_ForEachSlotWithByte", 0xC93D40, forEachSlotWithByte, 1u << v0);
        overlay("Pes6Player_CheckKindAndFloatLimit", 0x967A00, checkKindAndFloatLimit, 1u << v0);
    }
}
