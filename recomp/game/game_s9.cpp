// Group s9: match statistics and player-ball contact helpers, written by hand (docs/REWRITE.md §4).
// Hex offsets. Each function keeps the original's register and stack footprint (the scratch registers at the
// return, the frame bytes below sp, the emulated cycles) and calls the game's own functions through the table.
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
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The frame of a function that calls others: the saved registers at its base (s0 at 0, then s1, s2, ... 16 bytes
        // each), ra as 8 bytes at raOffset, and the locals above them. Entry writes the saves, the return restores them.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A call of a game function through the table: the call site is the jal's address (ra = site + 8).
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_RecordPossessionPosition (0xC0F9F0): a possession notification (event 1) becomes a spatial-statistics
        // sample. The sample is built on the stack at sp+80 and handed twice to Pes6Match_RecordPositionStat (0xC12590),
        // first as type 1 (position), then as type 4 (possession).
        //
        // Input: a0 = event code, a1 = payload { u8 packed (bit 5 = team, bits 0-4 = squad slot); u8 possession flag at +1;
        // s16 x at +4; s16 z at +6 }.
        //
        // Sample layout (the callee reads it from memory, so every byte is written as the original writes it):
        //   +0  s32 type            +4  u8  match state (Pes6Match_... 0xC18710, returned value, not used further)
        //   +8  f32 x               +12 f32 z
        //   +16 u8 team             +17 u8 squad slot
        //   +18 u8 stat slot (0xC17E10 of team/slot; 0xFF = none)
        //   +19 u8 zone: low byte of the table row (0x58E5C4 + 576 * index) for the index below
        //   +20 s32 possession flag (payload +1)
        // Frame: 112 bytes; s0-s3 and ra saved at the base like the original's prologue.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kSampleOffset = 80;
        constexpr uint32_t kZoneTable = 0x58E5C4;   // 23 rows of 576 bytes (0x240), halfwords
        constexpr uint32_t kZoneRow = 0x240;

        Result recordPossessionPosition(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t sp = g.sp();
            const uint32_t sample = sp + kSampleOffset;
            r.u64(s3, r(a1));  // s3 = payload pointer, kept for the rest of the function
            r.s32(v1, 1);      // the event code this handles

            if (r(a0) != r(v1))
                return frame.restoreAndReturn(0xC0FB20); // any other event: nothing recorded

            // match state: its value goes to the sample (+4), the callee reads no arguments we set
            PES6_CALL(0xC18710, 0xC0FA14);
            g.write<uint8_t>(sample + 4, uint8_t(r.u32(v0)));

            // position: the payload's signed 16-bit X and Z, converted to float (cvt.s.w) into the sample
            r.s32(s2, sp + 96);
            r.s32(s1, sp + 97);
            const int32_t x = int16_t(g.read<uint16_t>(r.u32(s3) + 4));
            r.s32(v0, uint32_t(x));
            c->f[0] = FPU_CVT_S_W(x);
            g.write<float>(sp + 88, c->f[0]);
            const int32_t z = int16_t(g.read<uint16_t>(r.u32(s3) + 6));
            r.s32(v0, uint32_t(z));
            c->f[0] = FPU_CVT_S_W(z);
            g.write<float>(sp + 92, c->f[0]);

            // team (bit 5) and squad slot (low 5 bits) of the packed byte
            const uint32_t packed = g.read<uint8_t>(r.u32(s3));
            const uint32_t team = (packed >> 5) & 1;
            const uint32_t slot = packed & 31;
            g.write<uint8_t>(sp + 96, uint8_t(team));
            g.write<uint8_t>(sp + 97, uint8_t(slot));
            r.u64(v0, slot);

            // stat slot of (team, slot): 0xC17E10 answers its byte; s0 points at the sample's +18 byte
            r.ze32(a0, team);
            r.ze32(a1, slot);
            r.s32(s0, sp + 98);
            PES6_CALL(0xC17E10, 0xC0FA74);
            g.write<uint8_t>(sp + 98, uint8_t(r.u32(v0)));

            // mapping index of (team, slot): 0xC17DC0. 0xFF means no mapping: index 1, the default row
            r.ze32(a0, team);
            r.ze32(a1, slot);
            PES6_CALL(0xC17DC0, 0xC0FA84);
            r.u64(a0, r(v0) & 0xFF);
            r.s32(v1, 255);
            if (r(a0) == r(v1))
            {
                r.s32(a1, 1);
            }
            else
            {
                // mapped: ask again and take the result modulo 23 (div, HI = remainder)
                r.ze32(a1, slot);
                r.ze32(a0, team);
                PES6_CALL(0xC17DC0, 0xC0FAA0);
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 23);
                const int32_t dividend = int32_t(r(a0));
                c->lo = uint64_t(int64_t(dividend / 23));
                c->hi = uint64_t(int64_t(dividend % 23));
                r.u64(a1, c->hi);
            }

            // zone: the low byte of the row's halfword, from the index (a1 * 9 * 64 = a1 * 0x240)
            r.s32(v1, r.u32(a1) << 3);
            r.ze32(a0, g.read<uint8_t>(r.u32(s0)));
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(a1, 0x590000);
            r.s32(a2, r.u32(v1) << 6);
            r.s32(a1, r.u32(a1) - 6716);
            r.s32(v1, 255);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a1, int16_t(g.read<uint16_t>(r.u32(a1))));
            g.write<uint8_t>(sp + 99, uint8_t(r.u32(a1)));
            r.ze32(a1, g.read<uint8_t>(r.u32(s3) + 1));
            g.write<uint32_t>(sp + 100, r.u32(a1)); // the possession flag, as a word

            // no squad slot for this player (0xFF): the sample is not recorded
            if (r(a0) == r(v1))
                return frame.restoreAndReturn(0xC0FB20);

            // type 1 (position), then type 4 (possession): the sample's type word is written before each call
            r.s32(v0, 1);
            r.s32(a0, sample);
            g.write<uint32_t>(sp + kSampleOffset, 1);
            PES6_CALL(0xC12590, 0xC0FAF4);

            r.s32(v0, 4);
            r.s32(a0, sample);
            g.write<uint32_t>(sp + kSampleOffset, 4);
            PES6_CALL(0xC12590, 0xC0FB04);

            return frame.restoreAndReturn(0xC0FB20);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_UpdatePlayerRatings (0xC20F30): on a qualifying fade transition, takes the latest match event, works
        // out the event range it covers and recalculates the players' ratings from it.
        // Globals (gp-relative): the last two event values (gp-30884, gp-30880) are read and then replaced; the match
        // record at 0xCCAF80 (+0x90: the rating cursor, a u16) and the rating buffer at 0xCCB040 (772 bytes) are the
        // data the rating pass works on.
        // Frame: 96 bytes; s0-s4 and ra saved at the base like the original's prologue.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kMatchRecord = 0xCCAF80;
        constexpr uint32_t kRatingBuffer = 0xCCB040;
        constexpr uint32_t kRatingBufferBytes = 772;
        constexpr uint32_t kCursorOffset = 0x90;
        constexpr int32_t kLastEventOffset = -30884;  // the value compared at the start (gp-relative)
        constexpr int32_t kLastStateOffset = -30880;

        Result updatePlayerRatings(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t gpBase = r.u32(gp);

            // the current event value (0x1520F0) and the event range (0x1520C0), kept in s2 and s1
            PES6_CALL(0x1520F0, 0xC20F48);
            r.u64(s2, r(v0));
            PES6_CALL(0x1520C0, 0xC20F50);
            r.u64(s1, r(v0));

            // a transition is only handled when the stored event value is zero and a stored state is set
            if (r(s2) == 0)
            {
                r.s32(v1, g.read<uint32_t>(gpBase + kLastEventOffset));
                if (r(v1) != 0)
                {
                    r.s32(v1, g.read<uint32_t>(gpBase + kLastStateOffset));
                    if (r(v1) == 0)
                    {
                        // the match record (0xC13810 returns its pointer); 0xC132C0 reads a flag from it, and
                        // 0xC12A80 tests that flag: when it is set, the ratings are recalculated below
                        PES6_CALL(0xC13810, 0xC20F78);
                        r.u64(s4, r(v0));
                        r.s32(s0, kMatchRecord);
                        r.u64(a0, r(s4));
                        PES6_CALL(0xC132C0, 0xC20F8C);
                        r.u64(a0, r(v0) & 0xFF);
                        r.u64(s3, 0);
                        PES6_CALL(0xC12A80, 0xC20F98);
                        if (r(v0) != 0)
                            r.s32(s3, 1);

                        r.s32(v1, 1);
                        if (r(s3) == r(v1))
                        {
                            // the cursor (u16 at +0x90) goes through 0xC137D0 and 0xC137C0 to get the buffer index
                            r.ze32(a0, g.read<uint16_t>(r.u32(s0) + kCursorOffset));
                            PES6_CALL(0xC137D0, 0xC20FB8);
                            r.u64(a0, r(v0));
                            PES6_CALL(0xC137C0, 0xC20FC0);
                            r.s32(a0, 0xCD0000);
                            r.u64(s3, r(v0));
                            r.s32(a0, kRatingBuffer);
                            r.u64(a1, 0);
                            r.s32(a2, kRatingBufferBytes);
                            PES6_CALL(0x1C48E8, 0xC20FD8); // memset of the buffer

                            // 0xC221A0 fills the buffer for that index (from the record, s4), 0xC21800 finishes it
                            r.s32(a0, 0xCD0000);
                            r.u64(a1, r(s3));
                            r.s32(a0, kRatingBuffer);
                            r.u64(a2, r(s4));
                            PES6_CALL(0xC221A0, 0xC20FEC);
                            r.s32(a0, kRatingBuffer);
                            PES6_CALL(0xC21800, 0xC20FF8);

                            // the cursor takes the new value from 0xC13230, then 0xC21050 runs with a0 = 20 and
                            // f12 = 60.0, f13 = 0.0, f14 = 1.0
                            r.u64(a0, r(s4));
                            PES6_CALL(0xC13230, 0xC21000);
                            g.write<uint16_t>(r.u32(s0) + kCursorOffset, uint16_t(r(v0)));
                            c->f[13] = std::bit_cast<float>(uint32_t(0x00000000));
                            c->f[12] = std::bit_cast<float>(uint32_t(0x42700000)); // 60.0
                            r.s32(v0, 0x3F800000);
                            c->f[14] = std::bit_cast<float>(uint32_t(0x3F800000)); // 1.0
                            r.s32(a0, 20);
                            PES6_CALL(0xC21050, 0xC21020);
                        }
                    }
                }
            }

            // the stored event value and state are replaced by this call's values
            g.write<uint32_t>(gpBase + kLastEventOffset, uint32_t(r(s2)));
            g.write<uint32_t>(gpBase + kLastStateOffset, uint32_t(r(s1)));
            return frame.restoreAndReturn(0xC21048);
        }

#undef PES6_CALL
    }

    void addS9Rewrites()
    {
        auto add9 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s9", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        add9("Pes6Match_RecordPossessionPosition", 0xC0F9F0, recordPossessionPosition);
        add9("Pes6Match_UpdatePlayerRatings", 0xC20F30, updatePlayerRatings);
    }
}
