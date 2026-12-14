// Wave 29: turning and running motions (overlay "game"). Hex offsets, bit-exact with the original (docs/REWRITE.md).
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
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // Stack frame of a leaf-style prologue: addiu sp, sd ra at sp+raOffset. Only the saved ra is written here;
        // the callee of a guest call writes below it.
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

        // The motion IDs the alignment test accepts outright (the original compares them one by one: a match
        // returns 1 at once). The second table is compared after the first, against a2.
        constexpr uint16_t kTurnMotionsPrimary[] = {698, 34, 35, 49, 18, 195, 194, 197, 196, 191, 198, 199, 182, 693, 695, 200};
        constexpr uint16_t kTurnMotionsSecondary[] = {110, 109, 106, 107, 704, 692, 554, 187, 183, 3, 104, 190, 17, 20, 22, 23, 21};

        // 0xA0B8A0. Inferred role: decides whether a player's current motion needs the heading-alignment test
        // (turning and running motions) and, for those, returns whether the alignment value at the player's
        // +0x26 and +0x28 fields is below 33 (the test itself is the guest function 0x9B30B0).
        // Register results: v0 = 1 on a table hit, 0 when the test does not apply, the test's answer otherwise;
        // v1 = the motion ID; a2 = the ID for a secondary-table hit, 1 for the class exceptions, 0 when the test
        // runs; a0/a1 = the two alignment fields passed to 0x9B30B0.
        Result testTurnMotionAlignment(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kReturnPc = 0xA0BAAC; // jr ra of the epilogue

            // a1 keeps the player pointer; a0 becomes the motion record (+4 of the player), whose ID is at +0x30.
            r.u64(a1, r(a0));
            const uint32_t player = r.u32(a1);
            const uint32_t record = g.read<uint32_t>(player + 4);
            r.s32(a0, record);
            const uint16_t motion = g.read<uint16_t>(record + 0x30);
            r.u64(v1, motion);

            // Table hits return 1 at once. The primary table leaves v0 at its last entry (200) and a2 unchanged.
            for (uint16_t id : kTurnMotionsPrimary)
            {
                r.s32(v0, id);
                if (r(v1) == r(v0))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(kReturnPc);
                }
            }
            // The secondary table leaves a2 at its last entry (21) on a miss.
            for (uint16_t id : kTurnMotionsSecondary)
            {
                r.s32(a2, id);
                if (r(v1) == r(a2))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(kReturnPc);
                }
            }

            // Class of the motion: the low seven bits of byte +13 of the block that the record points to at +4.
            // Class 1 always applies; for other classes IDs 193 and 200 are excluded (a2 = 1 means "not applicable").
            const uint32_t group = g.read<uint32_t>(record + 4);
            r.s32(a0, group);
            r.s32(a2, 1);
            const uint8_t classByte = g.read<uint8_t>(group + 13);
            const uint32_t motionClass = classByte & 0x7F;
            r.u64(a0, motionClass);
            if (motionClass != 1)
            {
                r.s32(a0, 193);
                if (r(v1) == r(a0) || r(v1) == r(v0))
                    r.s32(a2, 1);
                else
                    r.u64(a2, 0);
            }

            // Not applicable: the result is 0.
            if (r(a2) != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(kReturnPc);
            }

            // Applicable: 0x9B30B0 tests the two alignment fields of the player. Its result is cut to 16 bits
            // and compared below 33. The original resumes at 0xA0BAA0 after the call.
            r.u64(a0, g.read<uint16_t>(player + 0x26));
            r.u64(a1, g.read<uint16_t>(player + 0x28));
            c->branch_pc = 0xA0BA98;
            c->in_delay_slot = false;
            if (!g.call(0x9B30B0, 0xA0BA98)) return Result::Resumed;

            const uint64_t aligned = r(v0) & 0xFFFF;
            r.u64(v0, int64_t(aligned) < 33);
            return frame.restoreAndReturn(kReturnPc);
        }
        // 0xA427F0. Leaf. Inferred role: returns a per-player status byte (+0x100) gated by a flag table; the gate
        // row is picked by the player's byte +0x47 (0..7, 36-byte rows at 0x591974). When the player's +0xB0 bit 2 is
        // set, a successful gate also copies half of the byte at 0x591BE4 into +0x102.
        // a1 (the caller's flag) selects a variant that never writes memory and uses the +0x102 byte as a veto.
        // Register results: a1 = the +0x47 byte; v1 = 36 * that byte when it is below 8 (the row offset).
        Result readGatedStatusByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            if (!Guest::isPlainRam(player, 264)) return Result::Declined;

            const bool variantB = r(a1) != 0; // the caller's flag, read before a1 is overwritten
            const uint32_t slot = g.read<uint8_t>(player + 0x47);
            r.u64(a1, slot);

            // Row lookup: a gate byte exists only for slots 0..7; the row offset stays in v1.
            const bool inRange = slot < 8;
            bool gate = false;
            if (inRange)
            {
                r.u64(v1, uint64_t(slot) * 36);
                gate = g.read<uint8_t>(0x591974 + 36 * slot) != 0;
            }
            const bool bit2 = (g.read<uint32_t>(player + 0xB0) & 4) != 0;
            const uint8_t status = g.read<uint8_t>(player + 0x100);
            const uint8_t veto = g.read<uint8_t>(player + 0x102);

            uint64_t result;
            if (!variantB)
            {
                if (bit2)
                {
                    // A successful gate rewrites +0x102 from the table byte at 0x591BE4 and returns the status.
                    if (inRange && gate)
                    {
                        g.write<uint8_t>(player + 0x102, uint8_t(g.read<uint8_t>(0x591BE4) >> 1));
                        result = status;
                    }
                    else
                    {
                        result = 0;
                    }
                }
                else
                {
                    // Without bit 2 the status comes back unless the gate is open and the veto byte is clear.
                    result = (inRange && gate && veto == 0) ? 0 : status;
                }
            }
            else
            {
                if (inRange && gate)
                    result = veto != 0 ? 0 : (bit2 ? 0 : status);
                else
                    result = bit2 ? status : 0;
            }

            r.u64(v0, result);
            c->branch_pc = 0xA42980;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
    }

    void addW29Rewrites()
    {
        auto add29 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w29", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        // excluded 14/12: the windowed differential check finds v0 different
        // add29("Pes6Player_TestTurnMotionAlignment", 0xA0B8A0, testTurnMotionAlignment, 1u << v0);
        add29("Pes6Player_ReadGatedStatusByte", 0xA427F0, readGatedStatusByte, 1u << v0);
    }
}
