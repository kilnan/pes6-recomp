// Match overlay, group c06: small match-side routines called from the ball carrier's tick (0x957640).
// Hex offsets. Names are inferred from what the code does; the role of each is marked where it is a guess.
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
            void u32set(int r, uint32_t v) { SET_GPR_U32(c, r, v); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // A backward branch of the original that can stop: its site is recorded as the branch pc, then it is a
        // real checkpoint at the loop head. True = the scheduler stopped, the caller returns Resumed.
        bool backBranch(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC04990 (role inferred: allocator of a small table of 64-byte event records at 0xCB56DC, ten slots).
        // Gate: nothing is allocated while the phase byte at 0xCB5382 is below 2 (returns 0).
        // The scan takes the first record whose first word is 0 and fills it from the caller's actor (a0) and
        // the argument a1 (a type code: 5, 7 and 8 have their own counters, any other value uses 5 * tuning byte).
        // Returns v0 = 1 when a record was filled, 0 when the table is full or the gate is closed.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kPhaseByte = 0xCB5382;      // gate: allocate only when >= 2
        constexpr uint32_t kTuningByte = 0x591BE4;     // scale byte of the default and type-5/7/8 counters
        constexpr uint32_t kSlotBase = 0xCB52A0;       // the scan walks slots of 64 bytes from here
        constexpr uint32_t kSlotStride = 64;
        constexpr uint32_t kRecordOffset = 0x43C;      // record = slot + 0x43C; its first word is the in-use word
        constexpr uint32_t kRecordCount = 10;
        constexpr uint32_t kRecordTable = kSlotBase + kRecordOffset;
        // record fields (byte offsets within the 64-byte record)
        constexpr uint32_t kInUse = 0x00;   // word: 5 when allocated
        constexpr uint32_t kX = 0x04;       // half: trunc(float actor+0xE0)
        constexpr uint32_t kY = 0x06;       // half: trunc(float actor+0xE8)
        constexpr uint32_t kKind = 0x08;    // byte: actor byte +0
        constexpr uint32_t kCount = 0x09;   // byte: a per-record counter
        constexpr uint32_t kValue = 0x0C;   // word: the counter value of the type
        constexpr uint32_t kType = 0x24;    // word: the type argument a1
        constexpr uint32_t kFlags = 0x28;   // half: the argument a2 (type 5 writes 0xFFFF)

        Result allocateEventRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t phase = g.read<uint8_t>(kPhaseByte);
            r.ze32(v0, phase);
            r.u64(at, r.s(v0) < 2);
            if (r(at))
            {
                r.u64(v0, 0);
                g.ret();
                return Result::Done;
            }

            // Scan: slot k = a3, its record is at slot + 0x43C. v1 is the slot pointer.
            r.s32(v1, kSlotBase);
            r.u64(a3, 0);
            for (;;)
            {
                const uint32_t slot = r.u32(v1);
                r.s32(v0, g.read<uint32_t>(slot + kRecordOffset));
                if (r(v0) == 0)
                {
                    r.s32(v1, slot + kRecordOffset); // first free record
                    break;
                }
                r.s32(a3, r.u32(a3) + 1);
                r.u64(v0, r.s(a3) < int64_t(kRecordCount));
                if (!r(v0))
                {
                    r.u64(v1, 0); // table full
                    break;
                }
                r.s32(v1, slot + kSlotStride);
                if (backBranch(g, 0xC049D8, 0xC049B0)) return Result::Resumed;
            }
            if (r(v1) == 0)
            {
                r.u64(v0, 0);
                g.ret();
                return Result::Done;
            }

            // The record: the argument a2 goes to its +0x28 half (for every type), then the type-specific fields.
            const uint32_t rec = r.u32(v1);
            g.write<uint16_t>(rec + kFlags, uint16_t(r.u32(a2)));

            // Type dispatch on the argument a1 (64-bit compare, as beq does).
            const uint32_t tuning = g.read<uint8_t>(kTuningByte);
            if (r(a1) == 7)
            {
                // Type 7: the counter value is the tuning byte; the per-record counter goes up by one.
                r.ze32(v0, tuning);
                g.write<uint32_t>(rec + kValue, r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(rec + kCount));
                r.s32(v0, r.u32(v0) + 1);
                g.write<uint8_t>(rec + kCount, uint8_t(r.u32(v0)));
            }
            else if (r(a1) == 8)
            {
                // Type 8: the counter value is half the tuning byte; the per-record counter goes up by one.
                r.ze32(v0, tuning);
                r.s32(v0, r.u32(v0) >> 1);
                g.write<uint32_t>(rec + kValue, r.u32(v0));
                r.ze32(v0, g.read<uint8_t>(rec + kCount));
                r.s32(v0, r.u32(v0) + 1);
                g.write<uint8_t>(rec + kCount, uint8_t(r.u32(v0)));
            }
            else if (r(a1) == 5)
            {
                // Type 5: the counter value is twice the tuning byte; the flags half is 0xFFFF.
                r.u64(a2, 0xFFFF);
                r.ze32(v0, tuning);
                r.s32(v0, r.u32(v0) << 1);
                g.write<uint32_t>(rec + kValue, r.u32(v0));
                g.write<uint16_t>(rec + kFlags, uint16_t(r.u32(a2)));
            }
            else
            {
                // Other types: the counter value is 5 times the tuning byte (a2 holds the byte from here on).
                r.ze32(a2, tuning);
                r.s32(v0, r.u32(a2) << 2);
                r.s32(v0, r.u32(v0) + r.u32(a2));
                g.write<uint32_t>(rec + kValue, r.u32(v0));
            }

            // Common part: the actor's kind byte, the in-use word, the position halves and the type.
            r.ze32(a3, g.read<uint8_t>(r.u32(a0)));
            r.s32(a2, 5);
            r.s32(v0, 1);
            g.write<uint8_t>(rec + kKind, uint8_t(r.u32(a3)));
            g.write<uint32_t>(rec + kInUse, r.u32(a2));

            // Positions: float to integer (cvt.w.s) of the actor's two float fields; the results are the halves.
            c->f[0] = g.read<float>(r.u32(a0) + 0xE0);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.u32set(a2, std::bit_cast<uint32_t>(c->f[0]));
            g.write<uint16_t>(rec + kX, uint16_t(r.u32(a2)));

            c->f[0] = g.read<float>(r.u32(a0) + 0xE8);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.u32set(a0, std::bit_cast<uint32_t>(c->f[0]));
            g.write<uint16_t>(rec + kY, uint16_t(r.u32(a0)));

            g.write<uint32_t>(rec + kType, r.u32(a1));
            g.ret();
            return Result::Done;
        }
        // ---------------------------------------------------------------------------------------------------------
        // 0xC04830 (role inferred: add-once event record in the same table as 0xC04990).
        // If a record already has the same kind byte (actor +0), state word 2 and type (a1), nothing is added and
        // v0 = 0. Otherwise the first free record (state word 0) is filled with state 2: the counter is 3 times the
        // tuning byte, the flags half is a2 & 0xFF, and the 0x2A byte comes from a table indexed by a2 % 23 (the
        // divide sets HI/LO; a2 == 255 skips the divide and uses index 1). Returns v0 = 1 when a record was added,
        // 0 when the table is full.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kTable2A = 0x58E7B2;         // table of 576-byte rows (index = a2 % 23) for record +0x2A

        // Signed 32-bit divide as the div instruction (divisor non-zero here): LO = quotient, HI = remainder.
        void divideWord(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        Result findOrAddEventRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};

            // Duplicate search: slot k = t0 (base + 64k), its record = slot + 0x43C, k = t1.
            r.ze32(a3, g.read<uint8_t>(r.u32(a0)));
            r.s32(t0, kSlotBase);
            r.u64(t1, 0);
            r.s32(v1, 2);
            for (;;)
            {
                const uint32_t rec = r.u32(t0) + kRecordOffset;
                r.ze32(v0, g.read<uint8_t>(rec + kKind));
                bool same = r(v0) == r(a3);
                if (same)
                {
                    r.s32(v0, g.read<uint32_t>(rec + kInUse));
                    same = r(v0) == r(v1);
                }
                if (same)
                {
                    r.s32(v0, g.read<uint32_t>(rec + kType));
                    same = r(v0) == r(a1);
                }
                if (same)
                {
                    r.s32(v0, 1);
                    break;
                }
                r.s32(t1, r.u32(t1) + 1);
                r.u64(v0, r.s(t1) < 10);
                r.s32(t0, r.u32(t0) + kSlotStride); // delay slot of the loop branch: runs on both outcomes
                if (!r(v0))
                {
                    r.u64(v0, 0);
                    break;
                }
                if (backBranch(g, 0xC04878, 0xC04844)) return Result::Resumed;
            }
            if (r(v0) != 0)
            {
                // Same record already there: nothing to add.
                r.u64(v0, 0);
                g.ret();
                return Result::Done;
            }

            // First free record (state word 0), scanning from slot 0 with a3 = the index.
            r.s32(v1, kSlotBase);
            r.u64(a3, 0);
            for (;;)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(v1) + kRecordOffset));
                if (r(v0) == 0)
                {
                    // Free: the record of slot a3 (v1 = slot pointer of index a3).
                    r.s32(v1, r.u32(a3) << 6);
                    r.s32(v0, kSlotBase + r.u32(v1));
                    r.s32(v1, r.u32(v0) + kRecordOffset);
                    break;
                }
                r.s32(a3, r.u32(a3) + 1);
                r.u64(v0, r.s(a3) < int64_t(kRecordCount));
                r.s32(v1, r.u32(v1) + kSlotStride); // delay slot of the loop branch: runs on both outcomes
                if (!r(v0))
                {
                    r.u64(v1, 0); // table full
                    break;
                }
                if (backBranch(g, 0xC048C0, 0xC04898)) return Result::Resumed;
            }
            if (r(v1) == 0)
            {
                r.u64(v0, 0);
                g.ret();
                return Result::Done;
            }

            // Fill the free record at v1.
            const uint32_t rec = r.u32(v1);
            const uint32_t tuning = g.read<uint8_t>(kTuningByte);
            r.s32(t0, 2);
            r.ze32(t2, tuning);
            r.u64(a2, r(a2) & 255);
            r.s32(a3, 1);
            r.s32(t1, r.u32(t2) << 1);
            r.s32(v0, 255);
            r.s32(t1, r.u32(t1) + r.u32(t2));  // 3 * tuning
            g.write<uint32_t>(rec + kValue, r.u32(t1));
            r.ze32(t1, g.read<uint8_t>(r.u32(a0)));
            g.write<uint8_t>(rec + kKind, uint8_t(r.u32(t1)));
            g.write<uint32_t>(rec + kInUse, r.u32(t0));

            // Positions: float to integer of the actor's two float fields, as the halves of the record.
            c->f[0] = g.read<float>(r.u32(a0) + 0xE0);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.u32set(t0, std::bit_cast<uint32_t>(c->f[0]));
            g.write<uint16_t>(rec + kX, uint16_t(r.u32(t0)));
            c->f[0] = g.read<float>(r.u32(a0) + 0xE8);
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.u32set(t0, std::bit_cast<uint32_t>(c->f[0]));
            g.write<uint16_t>(rec + kY, uint16_t(r.u32(t0)));

            g.write<uint32_t>(rec + kType, r.u32(a1));
            g.write<uint16_t>(rec + kFlags, uint16_t(r.u32(a2)));
            g.write<uint8_t>(rec + 0x2B, uint8_t(r.u32(a3))); // a3 = 1 here

            // Index for the table: a2 % 23 (skipped when a2 is 255, then a3 stays 1).
            if (r(a2) != r(v0))
            {
                r.s32(v0, 23);
                divideWord(c, int32_t(r.u32(a2)), int32_t(r.u32(v0)));
                r.u64(a3, c->hi);
            }
            // a3 = index * 576; the byte at table + a3 goes to the record's +0x2A byte.
            r.s32(v0, r.u32(a3) << 3);
            r.s32(a2, kTable2A);
            r.s32(v0, r.u32(v0) + r.u32(a3));
            r.s32(a3, r.u32(v0) << 6);
            r.u64(a1, 0xFFFF);
            r.s32(a2, r.u32(a2) + r.u32(a3));
            r.s32(v0, 1);
            r.ze32(a2, g.read<uint8_t>(r.u32(a2)));
            g.write<uint8_t>(rec + 0x2A, uint8_t(r.u32(a2)));
            g.write<uint16_t>(rec + 0x2C, uint16_t(r.u32(a1)));

            // The byte at actor+19 indexes a byte table whose base is the word at gp - 31080.
            r.ze32(a1, g.read<uint8_t>(r.u32(a0) + 19));
            r.s32(a0, g.read<uint32_t>(r.u32(gp) - 31080));
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.ze32(a0, g.read<uint8_t>(r.u32(a0)));
            g.write<uint16_t>(rec + 0x2E, uint16_t(r.u32(a0)));

            g.ret();
            return Result::Done;
        }
    }

    void addC06Rewrites()
    {
        // The record table is the only RAM these two write (fixed addresses; no pointer from a structure is stored to).
        auto rewrite = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{.name = name, .group = "cr06", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 0, .returns = 1u << v0, .writes = {{kRecordTable, kRecordCount * kSlotStride}}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            add(r);
        };
        rewrite("Pes6Match_AllocEventRecordC04990", 0xC04990, allocateEventRecord);
        rewrite("Pes6Match_FindOrAddEventRecordC04830", 0xC04830, findOrAddEventRecord);
    }
}
