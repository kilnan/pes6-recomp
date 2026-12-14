// Match overlay, group w08: small match-state helpers (speed windows, player codes, slot and table lookups, the HUD
// panel loops and the request flag). Names are inferred from what the functions do; the roles are noted per function.
// Hex offsets are the original's own load/store offsets. HI/LO are set where the original's mult/div set them.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The condition bit of the FPU (c.xx.s writes it, bc1t/bc1f read it).
        bool setCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            return condition;
        }

        // A coprocessor-1 register as the bits the original moves with mtc1/lwc1 (exact, NaN payloads included).
        void setFloatBits(R5900Context *c, int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, sizeof(bits)); }
        uint32_t floatBits(const R5900Context *c, int f)
        {
            uint32_t bits;
            std::memcpy(&bits, &c->f[f], sizeof(bits));
            return bits;
        }

        // Products feed HI and LO: the 64-bit product, each half sign-extended, rd gets the low word (mult rd,rs,rt).
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs));
        }

        // 32-bit signed division: LO = quotient, HI = remainder; the PS2 answers for a zero divisor are ±1 and the dividend.
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = int64_t(value);
                return;
            }
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        // Stack frame of a routine that saves ra and some of s0/s1...: ra at raOffset, the saved registers at
        // raOffset - 16 * (saved - i) (s0 upward at sp, as the original's sq). A scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                return true;
            }

            // ld ra ; lq s0.. ; jr ra ; addiu sp (the delay slot). Restores the saved registers from the frame.
            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // The match record the overlay keeps behind gp-32252 (its pointer is read at each use).
        constexpr int32_t kRecordPointer = -32252;

        // ---------------------------------------------------------------------------------------------------------------
        // 963450 / 9634B0. Speed window test (role inferred from the two float fields): 1 when the byte at 0x591E4C is
        // 0, the float at record+0x7FC is greater than lowerBits, and |float at record+0x30| is below limitBits; else 0.
        // Leaf. Registers: v0 = the result, v1 = the record, f0/f1 as the compares leave them; the branch that stops
        // early (flag set, or the first compare) leaves the registers of that point.
        // ---------------------------------------------------------------------------------------------------------------
        template <uint32_t lowerBits, uint32_t limitBits, uint32_t jrPc>
        Result speedWindowTest(Guest &g)
        {
            auto *c = g.ctx();
            constexpr uint32_t flagByte = 0x591E4Cu;
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(flagByte));
            if (GPR_U32(c, v0) != 0)
            {
                // bnez taken: the branch to the end sets v0 = 1 in its delay slot
                SET_GPR_S32(c, v0, 1);
                c->branch_pc = jrPc;
                g.ret();
                return Result::Done;
            }
            const uint32_t record = g.read<uint32_t>(g.reg(gp) + uint32_t(kRecordPointer));
            SET_GPR_S32(c, v1, int32_t(record));
            SET_GPR_S32(c, v0, int32_t(lowerBits));
            setFloatBits(c, 0, lowerBits);
            setFloatBits(c, 1, g.read<uint32_t>(record + 0x7FC));
            if (setCondition(c, FPU_C_OLE_S(c->f[1], c->f[0])))
            {
                SET_GPR_U64(c, v0, 0); // bc1t taken: the zero result
            }
            else
            {
                setFloatBits(c, 0, g.read<uint32_t>(record + 0x30));
                c->f[1] = FPU_ABS_S(c->f[0]);
                SET_GPR_S32(c, v0, int32_t(limitBits));
                setFloatBits(c, 0, limitBits);
                const bool inside = setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0]));
                SET_GPR_S32(c, v0, inside ? 1 : 0);
            }
            c->branch_pc = jrPc;
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 9975E0. Player action code test (role inferred): the player's object (pointer at +4) must have its byte at
        // +0x2C set; then the byte at player+0x16 is compared with the five codes 0xFF, 0x4F, 0x46, 0x14, 0x11.
        // Result 1 when the object is set and the code is none of the five, else 0. Leaf.
        // ---------------------------------------------------------------------------------------------------------------
        Result playerCodeOutsideSet(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = g.reg(a0);
            const uint32_t object = g.read<uint32_t>(player + 4);
            SET_GPR_S32(c, v0, int32_t(object));
            const uint8_t objectFlag = g.read<uint8_t>(object + 0x2C);
            SET_GPR_ZE32(c, v0, objectFlag);
            if (objectFlag == 0)
            {
                SET_GPR_U64(c, v0, 0); // beqzl taken: its delay slot sets v0 = 0
            }
            else
            {
                const uint8_t code = g.read<uint8_t>(player + 0x16);
                SET_GPR_ZE32(c, v1, code);
                const bool listed = code == 0xFF || code == 0x4F || code == 0x46 || code == 0x14 || code == 0x11;
                SET_GPR_U64(c, v0, listed ? 0 : 1); // the branch to the end sets v0 = 0; the fall-through sets v0 = 1
            }
            c->branch_pc = 0x997640u;
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // AB4460. Clamp to the table's last entry (role inferred): s0 = the u16 at record+0x6E (record = gp-32252
        // pointer); the callee 0x2AE670 is asked with a0 = 224 and returns a count; if s0 is below count-1 the result is
        // s0, else the callee is asked again and the result is (its count - 1). Result in v0 (= s0 in both cases).
        // ---------------------------------------------------------------------------------------------------------------
        Result clampSlotToTableCount(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kCount = 0x2AE670u;
            const uint32_t record = g.read<uint32_t>(g.reg(gp) + uint32_t(kRecordPointer));
            SET_GPR_S32(c, v0, int32_t(record));
            SET_GPR_U64(c, s0, g.read<uint16_t>(record + 0x6E));
            SET_GPR_S32(c, a0, 224);
            PES6_CALL(kCount, 0xAB4474u);
            SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v0) - 1));  // addiu v0,v0,-1 on the callee's result
            const bool below = int64_t(GPR_U64(c, s0)) < int64_t(GPR_U64(c, v0)); // slt at,s0,v0
            SET_GPR_U64(c, at, below ? 1 : 0);
            if (!below)
            {
                SET_GPR_S32(c, a0, 224); // the delay slot of the taken beqzl
                PES6_CALL(kCount, 0xAB4494u);
                SET_GPR_S32(c, s0, int32_t(GPR_U32(c, v0) - 1)); // the delay slot of the b below
                PES6_BACK(0xAB449Cu, 0xAB448Cu);                  // b back to the move below: a checkpoint
            }
            SET_GPR_U64(c, v0, GPR_U64(c, s0)); // the delay slot of the forward b
            return frame.restoreAndReturn(0xAB44ACu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // A9DFF0. Table ratio (role inferred): an object's u16 at +0x30 indexes a table of words at 12248 + 4*index
        // (table base at gp-32420); the callee 0x9F4DC0 gets the object's float at +0x28 in f12 and the object pointer
        // (from +4) in a0; a1 is kept in s0 across it. The result is (182 * (s0 & 0xFFFF)) / table word, 32-bit
        // signed division (LO), with the mult's HI/LO and the division's HI/LO left as the PS2 leaves them.
        // ---------------------------------------------------------------------------------------------------------------
        Result scaledRatioByTable(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kCallee = 0x9F4DC0u;
            const uint32_t object = g.read<uint32_t>(g.reg(a0) + 4);
            SET_GPR_S32(c, a0, int32_t(object));
            const uint32_t table = g.read<uint32_t>(g.reg(gp) - 32420u);
            SET_GPR_S32(c, v0, int32_t(table));
            SET_GPR_U64(c, v1, g.read<uint16_t>(object + 0x30));
            setFloatBits(c, 12, g.read<uint32_t>(object + 0x28));
            SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) << 2));
            SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v1) + GPR_U32(c, v0)));
            SET_GPR_S32(c, a0, int32_t(g.read<uint32_t>(GPR_U32(c, v0) + 12248u)));
            SET_GPR_U64(c, s0, GPR_U64(c, a1)); // the delay slot of the jal
            PES6_CALL(kCallee, 0xA9E018u);
            SET_GPR_U64(c, a0, GPR_U64(c, s0) & 0xFFFFu);
            SET_GPR_S32(c, v1, 182);
            multiply(c, v1, a0, v1); // mult v1,a0,v1
            divide(c, GPR_S32(c, v1), GPR_S32(c, v0)); // div zero,v1,v0
            SET_GPR_U64(c, v0, c->lo);                 // mflo v0
            return frame.restoreAndReturn(0xA9E03Cu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 96B4A0. Counter step (role inferred): the byte at record+474 is raised by one while it is below 255 (and then
        // the loop-back checkpoint); the bytes at +475 and +515 are lowered by one while they are above zero; then the
        // callee 0x914CF0 runs. The record is the object in a0, which is not changed.
        // ---------------------------------------------------------------------------------------------------------------
        Result tickCounters(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t owner = g.reg(a0);
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(owner + 474));
            const bool below = int64_t(GPR_U64(c, v1)) < 255; // slti v0,v1,255
            SET_GPR_U64(c, v0, below ? 1 : 0);
            if (below)
            {
                SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v1) + 1)); // the delay slot of the bnezl (taken)
                g.write<uint8_t>(owner + 474, uint8_t(GPR_U32(c, v0))); // sb v0,474(a0): the delay slot of the b back
                PES6_BACK(0x96B4F0u, 0x96B4B8u);
            }
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(owner + 475));
            if (GPR_U64(c, v0) != 0)
            {
                SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v0) - 1));
                g.write<uint8_t>(owner + 475, uint8_t(GPR_U32(c, v0)));
            }
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(owner + 515));
            if (GPR_U64(c, v0) != 0)
            {
                SET_GPR_S32(c, v0, int32_t(GPR_U32(c, v0) - 1));
                g.write<uint8_t>(owner + 515, uint8_t(GPR_U32(c, v0)));
            }
            PES6_CALL(0x914CF0u, 0x96B4E0u);
            return frame.restoreAndReturn(0x96B4F8u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // BD9610 and BD99D0. Three-step probe (role inferred from the calls): 0x9E1C90(1) must return a low byte 12; then
        // 0xBF6280() must return `middle`; then 0x9E1C90(3) must return a low byte `last`. Result 1 when all three hold,
        // else 0. Calls are checkpoints; v1 keeps the last compared value.
        // ---------------------------------------------------------------------------------------------------------------
        template <uint32_t middle, uint32_t last, uint32_t site1, uint32_t site2, uint32_t site3, uint32_t jrPc>
        Result threeStepProbe(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, a0, 1);
            PES6_CALL(0x9E1C90u, site1);
            SET_GPR_U64(c, v1, GPR_U64(c, v0) & 0xFFu);
            SET_GPR_S32(c, v0, 12);
            if (GPR_U64(c, v1) != GPR_U64(c, v0))
            {
                SET_GPR_U64(c, v0, 0);
            }
            else
            {
                PES6_CALL(0xBF6280u, site2);
                SET_GPR_S32(c, v1, int32_t(middle));
                if (GPR_U64(c, v0) != GPR_U64(c, v1))
                {
                    SET_GPR_U64(c, v0, 0);
                }
                else
                {
                    SET_GPR_S32(c, a0, 3); // the delay slot of the jal
                    PES6_CALL(0x9E1C90u, site3);
                    SET_GPR_U64(c, v1, GPR_U64(c, v0) & 0xFFu);
                    SET_GPR_S32(c, v0, int32_t(last));
                    SET_GPR_U64(c, v0, GPR_U64(c, v1) == GPR_U64(c, v0) ? 1 : 0);
                }
            }
            return frame.restoreAndReturn(jrPc);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // B26D20. Pes6Hud_ConsumeRequestFlag (name from docs/function_names.tsv). Returns bit 0 of the request byte at
        // 0xCBBE64; when it is set, the 12-byte request record is cleared (memset through the table) and the word at
        // 0xCBBE68 is zeroed. The result is the old bit in v0 (= s0).
        // ---------------------------------------------------------------------------------------------------------------
        Result consumeRequestFlag(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kRequest = 0xCBBE64u;
            constexpr uint32_t kMemset = 0x1C48E8u;
            SET_GPR_S32(c, v0, 0xCC0000);
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(kRequest));
            SET_GPR_U64(c, s0, GPR_U64(c, v0) & 1);
            if (GPR_U64(c, s0) != 0)
            {
                SET_GPR_S32(c, a0, int32_t(kRequest));
                SET_GPR_U64(c, a1, 0);
                SET_GPR_S32(c, a2, 12); // the delay slot of the jal
                PES6_CALL(kMemset, 0xB26D54u);
                SET_GPR_S32(c, v0, 0xCC0000);
                g.write<uint32_t>(kRequest + 4, 0); // sw zero,-16792(v0): the delay slot of the backward b
                PES6_BACK(0xB26D60u, 0xB26D40u);
            }
            SET_GPR_U64(c, v0, GPR_U64(c, s0)); // the delay slot of the b to the return
            return frame.restoreAndReturn(0xB26D70u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // C724A0 and C7F450. Two-slot panel update loops (role inferred from the calls): for slot i = 0, 1 the pointer
        // at table + 4i is read; i is stored at gp+storeOffset; a non-null slot is updated by the callee with the slot
        // index as the global. The loop's backward branch is a checkpoint. Frame: ra at +32, s1 at +16, s0 at +0.
        // ---------------------------------------------------------------------------------------------------------------
        template <uint32_t table, int32_t storeOffset, uint32_t callee, uint32_t callSite, uint32_t backSite, uint32_t head, uint32_t jrPc>
        Result updateTwoSlots(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 48, 32, 2};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, s1, 0);
            SET_GPR_S32(c, s0, int32_t(table));
            for (;;)
            {
                SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(GPR_U32(c, s0))));
                g.write<uint32_t>(g.reg(gp) + uint32_t(storeOffset), GPR_U32(c, s1)); // sw s1 (delay slot of the beqz)
                if (GPR_U32(c, v1) != 0)
                    PES6_CALL(callee, callSite);
                SET_GPR_S32(c, s1, int32_t(GPR_U32(c, s1) + 1));
                SET_GPR_U64(c, v1, int64_t(GPR_S64(c, s1)) < 2 ? 1 : 0); // slti v1,s1,2
                SET_GPR_S32(c, s0, int32_t(GPR_U32(c, s0) + 4));         // the delay slot of the bnez
                if (GPR_U64(c, v1) == 0)
                    break;
                PES6_BACK(backSite, head);
            }
            return frame.restoreAndReturn(jrPc);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // 99F3A0. Slot mask test (role inferred from the table reads): a0 selects a 24-byte record at 0xCB62B8 + 24a0
        // (its word has bit 0x100 set) and a word at 0xCB62B0 + 24a0; the result is 1 when a1 & word == a1 (all bits of
        // a1 are set). Leaf. a0 keeps 24 * (a0 & 0xFF), v1 keeps the record word & 0x100.
        // ---------------------------------------------------------------------------------------------------------------
        Result slotMaskTest(Guest &g)
        {
            auto *c = g.ctx();
            constexpr uint32_t kRecords = 0xCB62B8u;
            SET_GPR_U64(c, a0, GPR_U64(c, a0) & 0xFFu);     // andi a0,a0,0xff
            const uint32_t slot = GPR_U32(c, a0);
            SET_GPR_S32(c, v0, int32_t(slot << 1));          // sll v0,a0,1
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, v0) + slot)); // addu a0,v0,a0 (3 * slot)
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, a0) << 3)); // sll a0,a0,3 (24 * slot)
            SET_GPR_S32(c, v0, 256);
            const uint32_t record = kRecords + GPR_U32(c, a0);
            SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(record)));
            SET_GPR_U64(c, v1, GPR_U64(c, v1) & 0x100u);
            if (GPR_U64(c, v1) != GPR_U64(c, v0))
            {
                SET_GPR_U64(c, v0, 0);
            }
            else
            {
                const uint32_t mask = 0xCB62B0u + GPR_U32(c, a0);
                SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(mask)));
                SET_GPR_U64(c, v0, GPR_U64(c, a1) & GPR_U64(c, v0));
                SET_GPR_U64(c, v0, GPR_U64(c, a1) == GPR_U64(c, v0) ? 1 : 0);
            }
            c->branch_pc = 0x99F3F8u;
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // C0F040. Packed byte command (role inferred): when a0 == 1 the byte at (a1) is split: bits 5-7 give a flag
        // (bit 0 of them), bits 0-4 are passed on in a1. The flag goes to 0xC17E10, its result (in a1) to 0xC10410, with
        // the flag in a0 for both. Otherwise v1 = 1 and nothing else changes.
        // ---------------------------------------------------------------------------------------------------------------
        Result applyPackedByte(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_S32(c, v1, 1);
            if (GPR_U64(c, a0) == 1)
            {
                const uint8_t record = g.read<uint8_t>(g.reg(a1));
                SET_GPR_ZE32(c, v1, record);
                SET_GPR_S32(c, v0, int32_t(record) >> 5);            // sra v0,v1,5
                SET_GPR_U64(c, a1, uint64_t(record & 0x1Fu));        // andi a1,v1,0x1f
                SET_GPR_U64(c, s0, GPR_U64(c, v0) & 1);              // andi s0,v0,1
                SET_GPR_U64(c, a0, GPR_U64(c, s0));                  // the delay slot of the first jal
                PES6_CALL(0xC17E10u, 0xC0F06Cu);
                SET_GPR_U64(c, a0, GPR_U64(c, s0));                  // move a0,s0 after the return
                SET_GPR_U64(c, a1, GPR_U64(c, v0));                  // the delay slot of the second jal
                PES6_CALL(0xC10410u, 0xC0F078u);
                PES6_BACK(0xC0F080u, 0xC0F054u);                     // b back to the exit: a checkpoint
            }
            return frame.restoreAndReturn(0xC0F08Cu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // BD97D0. Sequence probe (role inferred): calls 0x9E1C90(1) and returns 1 only when its low byte is 12, then
        // 0xBF6280() is 2 and the byte at 0xCBCB36 is 8. Otherwise 0. The v1 left is the last compared value.
        // ---------------------------------------------------------------------------------------------------------------
        Result sequenceProbe(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 16, 0, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, a0, 1);
            PES6_CALL(0x9E1C90u, 0xBD97D8u);
            SET_GPR_U64(c, v1, GPR_U64(c, v0) & 0xFFu);
            SET_GPR_S32(c, v0, 12);
            if (GPR_U64(c, v1) == GPR_U64(c, v0))
            {
                PES6_CALL(0xBF6280u, 0xBD97F8u);
                SET_GPR_S32(c, v1, 2);
                if (GPR_U64(c, v0) != GPR_U64(c, v1))
                {
                    SET_GPR_U64(c, v0, 0);
                }
                else
                {
                    SET_GPR_S32(c, v0, 0xCC0000);
                    SET_GPR_S32(c, v1, 8);
                    SET_GPR_ZE32(c, v0, g.read<uint8_t>(0xCBCB36u));
                    if (GPR_U64(c, v0) != GPR_U64(c, v1))
                        SET_GPR_U64(c, v0, 0);
                    else
                        SET_GPR_S32(c, v0, 1);
                }
            }
            else
            {
                SET_GPR_U64(c, v0, 0);
            }
            return frame.restoreAndReturn(0xBD9828u);
        }
    }

#undef PES6_CALL
#undef PES6_BACK

    void addW08Rewrites()
    {
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w08", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = 8, .maxCheckpoints = 0,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        auto resumable = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w08", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        leaf("Pes6Match_TestSpeedWindowA", 0x963450, speedWindowTest<0xC3C00000u, 0x45BC0000u, 0x9634A8u>, 1u << v0);
        leaf("Pes6Match_TestSpeedWindowB", 0x9634B0, speedWindowTest<0xC3800000u, 0x453C0000u, 0x963508u>, 1u << v0);
        leaf("Pes6Player_IsCodeOutsideSet", 0x9975E0, playerCodeOutsideSet, 1u << v0);
        resumable("Pes6Match_ClampSlotToTableCount", 0xAB4460, clampSlotToTableCount, 1u << v0);
        resumable("Pes6Match_ScaledRatioByTable", 0xA9DFF0, scaledRatioByTable, 1u << v0);
        resumable("Pes6Hud_ConsumeRequestFlag", 0xB26D20, consumeRequestFlag, 1u << v0);
        resumable("Pes6Hud_UpdatePlayerPanels", 0xC724A0,
                  updateTwoSlots<0xCCBD28u, -19280, 0xC72620u, 0xC724C8u, 0xC724D8u, 0xC724BCu, 0xC724ECu>);
        resumable("Pes6Hud_UpdateComponent5", 0xC7F450,
                  updateTwoSlots<0xCCC070u, -19200, 0xC7F590u, 0xC7F478u, 0xC7F488u, 0xC7F46Cu, 0xC7F49Cu>);
        leaf("Pes6Pad_IsSlotMaskSet", 0x99F3A0, slotMaskTest, 1u << v0);
        resumable("Pes6Record_ApplyPackedByte", 0xC0F040, applyPackedByte);
        resumable("Pes6Match_CheckSequenceFlag", 0xBD97D0, sequenceProbe, 1u << v0);
        resumable("Pes6Player_StepTimers", 0x96B4A0, tickCounters);
        resumable("Pes6Match_ProbeSequenceTenFour", 0xBD9610,
                  threeStepProbe<10, 4, 0xBD9618u, 0xBD9638u, 0xBD964Cu, 0xBD966Cu>, 1u << v0);
        resumable("Pes6Match_ProbeSequenceTwoThree", 0xBD99D0,
                  threeStepProbe<2, 3, 0xBD99D8u, 0xBD99F8u, 0xBD9A0Cu, 0xBD9A2Cu>, 1u << v0);
    }

}
