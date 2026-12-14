// Wave 23: small match-overlay functions of the player action code and the match state (docs/REWRITE.md).
// Hex offsets are the original's. Names are ours; where the role is inferred from the code the comment says so.
// Every backward branch of the original is a checkpoint (Guest::backEdge) and costs 32 cycles; every JAL is
// Guest::call (8 cycles and the dispatch). HI/LO are reproduced where the original sets them.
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

        // A stack frame of the original: ra at sp+raOffset (sd), the saved s0..s8 as 128-bit stores (sq) below it,
        // f20.. as 32-bit stores at sp. Restored on return only; a scheduler stop leaves it live.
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

        // A JAL at `site` to a guest function. False = stopped: the caller returns Resumed at once.
        bool jal(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // A taken backward branch at `site` to `head`. True = stopped: the caller returns Resumed.
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Player_UpdateActionCharge (0xA009E0), a player's action charge. Player+0x238 holds the action flags; bit 0x200
        // means the charge step already ran in this evaluation, so the first time the flags get 0x200 and the action code
        // comes back from 0xAB38D0 in v0. Player+0x4D is a charge accumulator (one byte): codes 4, 5, 6, 8 add 16 or 8 when
        // their input qualifies (0xAB0x0 tests and 0xA68E40/0xA716B0 are the callees), and the byte is capped at 128 on exit.
        // Role inferred from the code; the field names are ours.
        constexpr uint32_t kFlags = 0x238, kChargeByte = 0x4D, kSideByte = 0x4C, kPlayerWord = 0xB0;
        constexpr uint32_t kJrRa = 0xA00B38;

        // The common tail (0xAF0..0xB38): reload the byte, v1 = at most 128, at = (byte < 129), cap with a checkpoint.
        Result chargeSettle(Guest &g, Frame &frame, uint32_t player)
        {
            Regs r{g.ctx()};
            const uint32_t charge = g.read<uint8_t>(player + kChargeByte);
            r.u64(v1, charge);
            r.u64(at, charge < 129 ? 1 : 0);
            if (charge >= 129)
            {
                r.s32(v1, 128);
                g.write<uint8_t>(player + kChargeByte, 128);
                if (loopBack(g, 0xA00B28, 0xA00B00)) // taken backward to the exit label
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(kJrRa);
        }

        Result updateActionCharge(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t player = r.u32(a0);
            r.u64(s0, r(a0));                                         // s0 = player
            r.s32(a1, g.read<uint32_t>(player + kFlags));             // a1 = action flags
            r.u64(v1, r(a1) & 0x200);
            if (r(v1)) // the charge step already ran in this evaluation
                return frame.restoreAndReturn(kJrRa);

            r.u64(v0, r(a1) | 0x200);                                 // flags | 0x200, stored before the call
            g.write<uint32_t>(player + kFlags, r.u32(v0));
            if (!jal(g, 0xAB38D0, 0xA00A00))
                return Result::Resumed;
            const uint64_t code = r(v0);                              // action code from 0xAB38D0

            if (code == 6 || code == 5)
            {
                // ADC: a byte at +0x4C decides whether the charge is kept (8) or reset.
                r.u64(a0, g.read<uint8_t>(player + kSideByte));
                r.u64(v1, 8);
                if (r(a0) != 8)
                {
                    g.write<uint8_t>(player + kChargeByte, 0);
                    return chargeSettle(g, frame, player);
                }
                r.u64(a0, r(s0));
                if (!jal(g, 0xA716B0, 0xA00B08))
                    return Result::Resumed;
                if (r(v0) == 0)
                {
                    if (loopBack(g, 0xA00B10, 0xA00AF0))
                        return Result::Resumed;
                }
                else
                {
                    const uint32_t charge = g.read<uint8_t>(player + kChargeByte);
                    r.s32(v1, charge + 8);
                    g.write<uint8_t>(player + kChargeByte, uint8_t(charge + 8));
                    if (loopBack(g, 0xA00B20, 0xA00AF0))
                        return Result::Resumed;
                }
                return chargeSettle(g, frame, player);
            }
            if (code == 8)
            {
                // The charge is added to when 0xA68E40 says so.
                r.u64(a0, r(s0));
                r.u64(v1, 8);
                if (!jal(g, 0xA68E40, 0xA00ABC))
                    return Result::Resumed;
                if (r(v0) != 0)
                {
                    const uint32_t charge = g.read<uint8_t>(player + kChargeByte);
                    g.write<uint8_t>(player + kChargeByte, uint8_t(charge + 8));
                }
                return chargeSettle(g, frame, player);
            }
            if (code == 4)
            {
                // Player word +0xB0 with bit 15 set adds 16 to the charge.
                r.s32(v1, g.read<uint32_t>(player + kPlayerWord));
                r.u64(v1, r(v1) & 0x8000);
                if (r(v1) != 0)
                {
                    const uint32_t charge = g.read<uint8_t>(player + kChargeByte);
                    r.s32(v1, charge + 16);
                    g.write<uint8_t>(player + kChargeByte, uint8_t(charge + 16));
                }
            }
            return chargeSettle(g, frame, player);
        }

        // The original's div: LO = quotient, HI = remainder, both sign-extended to 64 bits (divide by zero as the PS2 does).
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = uint64_t(int64_t(value));
                return;
            }
            c->lo = uint64_t(int64_t(int32_t(int64_t(value) / divisor)));
            c->hi = uint64_t(int64_t(int64_t(value) % divisor));
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_RecordPlayerPosition (0xC0FB30). Only event code 1 is handled: its payload (a1) holds a flag byte
        // (bit 5 = team, bits 0-4 = squad slot), and halfwords x (+4) and z (+6). They are turned into a 20-byte sample on
        // the frame (type 0, the kind byte from 0xC18710, x, z, team, slot, player index from 0xC17E10 and the direction
        // from the table at 0x58E5C4 + 576 * index), passed to 0xC12590 to record. Role inferred from the code.
        // Frame: +0x50 type, +0x54 kind, +0x58 x, +0x5C z, +0x60 team, +0x61 slot, +0x62 index, +0x63 direction.
        Result recordPlayerPosition(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x70, 0x40, 4, 0};
            if (!frame.enter())
                return Result::Declined;

            r.s32(v1, 1);
            r.u64(s2, r(a1));                                    // s2 = notification payload
            if (r(a0) != 1)                                       // other event codes: nothing to record
                return frame.restoreAndReturn(0xC0FC58);

            const uint32_t payload = r.u32(s2);
            const uint32_t sp = r.u32(spr);
            const uint32_t sample = sp + 0x50;

            if (!jal(g, 0xC18710, 0xC0FB64))
                return Result::Resumed;
            g.write<uint8_t>(sp + 0x54, uint8_t(r(v0)));         // the kind byte of the sample
            r.s32(s1, sp + 0x60);

            // x and z: the halfwords at +4 and +6 as floats.
            r.s32(v0, int16_t(g.read<int16_t>(payload + 4)));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            g.write<uint32_t>(sp + 0x58, std::bit_cast<uint32_t>(c->f[0]));
            r.s32(v0, int16_t(g.read<int16_t>(payload + 6)));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            g.write<uint32_t>(sp + 0x5C, std::bit_cast<uint32_t>(c->f[0]));

            // The flag byte: team = bit 5, slot = bits 0-4.
            r.u64(v0, g.read<uint8_t>(payload));
            r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 5));
            r.u64(v0, r(v0) & 1);
            g.write<uint8_t>(sp + 0x60, uint8_t(r(v0)));
            r.u64(v0, g.read<uint8_t>(payload));
            r.u64(a0, g.read<uint8_t>(sp + 0x60));
            r.u64(v0, r(v0) & 0x1F);
            g.write<uint8_t>(sp + 0x61, uint8_t(r(v0)));

            // The player index (0xC17E10 with team and slot); a 0xFF-free index below 18 is a player.
            r.u64(a1, g.read<uint8_t>(sp + 0x61));
            r.s32(s3, sp + 0x62);
            if (!jal(g, 0xC17E10, 0xC0FBC4))
                return Result::Resumed;
            g.write<uint8_t>(sp + 0x62, uint8_t(r(v0)));
            r.u64(v1, g.read<uint8_t>(sp + 0x62));
            r.u64(at, int64_t(r(v1)) < 18 ? 1 : 0);
            if (r(at) == 0)
                return frame.restoreAndReturn(0xC0FC58);

            // Second lookup with the same team and slot: 0xC17DC0 gives the direction index (0xFF = none).
            r.u64(a1, g.read<uint8_t>(sp + 0x61));
            r.u64(a0, g.read<uint8_t>(sp + 0x60));
            if (!jal(g, 0xC17DC0, 0xC0FBE4))
                return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 0xFF);
            uint32_t index;
            if (r(v1) == r(v0))
            {
                r.s32(v1, 1);
                index = 1;
            }
            else
            {
                r.u64(a1, g.read<uint8_t>(sp + 0x61));
                r.u64(a0, g.read<uint8_t>(sp + 0x60));
                if (!jal(g, 0xC17DC0, 0xC0FC00))
                    return Result::Resumed;
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 23);
                divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));  // index = count % 23
                r.u64(v1, c->hi);
                index = r.u32(v1);
            }

            // The direction table: 0x58E5C4 + 576 * index, a halfword per index.
            r.s32(v0, index << 3);
            r.s32(a0, sample);
            r.s32(v1, r.u32(v0) + index);
            g.write<uint32_t>(sample, 0);                         // type 0
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) << 6);
            r.s32(v0, r.u32(v0) - 0x1A3C);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, int16_t(g.read<int16_t>(r.u32(v0))));
            g.write<uint8_t>(sp + 0x63, uint8_t(r(v0)));
            if (!jal(g, 0xC12590, 0xC0FC3C))
                return Result::Resumed;
            return frame.restoreAndReturn(0xC0FC58);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Motion_SampleContactPoint (0x9B36C0). Samples a motion's animated contact point for a player: a1 = motion
        // index, a2 = time in half-frames, a3 = a value kept in the frame, t0 = a mirror byte. 0x93CD10 gives the first
        // half-frame sample (a halfword at frame+0xAE); when the time is odd and the motion has room (the count at
        // table[index] + 0x2FD8), a second sample at time/2 + 1 is taken too. 0x270530 sets the pose, 0x207EE0 turns the
        // packed sample at frame+0x80 into three floats, stored at 0x591E6C/70/74 for the contact check. Role inferred
        // from the code; the names are ours.
        constexpr uint32_t kContactX = 0x591E6C, kContactZ = 0x591E70, kContactY = 0x591E74;
        constexpr uint32_t kMotionCountOffset = 0x2FD8;

        Result sampleContactPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0xB0, 0x70, 7, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s5, r(t0));                                        // s5 = mirror byte
            r.u64(s4, r(a0));                                        // s4 = player
            r.u64(s3, r(a1));                                        // s3 = motion index
            r.u64(s2, r(a2));                                        // s2 = time (half-frames)
            r.u64(s1, r(a3));
            const uint32_t sp = r.u32(spr);
            r.s32(s0, r.u32(s2) >> 1);                               // s0 = time / 2

            // First sample.
            r.u64(a0, r(s3));
            r.u64(a1, r(s0));
            r.s32(a2, sp + 0xAE);
            if (!jal(g, 0x93CD10, 0x9B3704))
                return Result::Resumed;
            r.u64(s6, r(v0));
            const uint32_t tableBase = g.read<uint32_t>(r.u32(gp) - 0x7EA4);
            r.s32(a0, tableBase);
            r.u64(v1, r(s3) & 0xFFFF);
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(s2) + 2);
            r.s32(v1, r.u32(v1) + tableBase);
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + kMotionCountOffset));
            r.u64(at, r(v0) < r(v1) ? 1 : 0);                        // time + 2 below the count?

            bool second = false;
            if (r(at) != 0)
            {
                r.u64(v0, r(s2) & 1);                                // odd time: a second sample
                second = r(v0) != 0;
            }
            if (second)
            {
                r.s32(v0, r.u32(s0) + 1);
                r.u64(a0, r(s3));
                r.u64(a1, r(v0) & 0xFF);
                r.s32(a2, sp + 0xAE);
                if (!jal(g, 0x93CD10, 0x9B374C))
                    return Result::Resumed;
            }
            else
            {
                r.u64(v0, 0);
                if (loopBack(g, 0x9B37C0, 0x9B3754))                 // the single-sample path joins at 0x9B3754 as a checkpoint
                    return Result::Resumed;
            }

            // Pose and packed sample for 0x207EE0.
            g.write<uint32_t>(sp + 0x94, r.u32(v0));
            r.u64(a0, r(s4));
            g.write<uint32_t>(sp + 0x90, r.u32(s6));
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 4));
            r.s32(v0, int16_t(g.read<int16_t>(sp + 0xAE)));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            r.s32(a1, r.u32(v1) + 0x1E0);
            g.write<uint32_t>(sp + 0x80, r.u32(v1));
            g.write<uint16_t>(sp + 0x8E, uint16_t(r.u32(v0)));
            g.write<uint16_t>(sp + 0x84, uint16_t(r.u32(s3)));
            g.write<uint8_t>(sp + 0x86, uint8_t(r.u32(s5)));
            g.write<uint32_t>(sp + 0x88, r.u32(s2));
            g.write<uint16_t>(sp + 0x8C, uint16_t(r.u32(s1)));
            if (!jal(g, 0x270530, 0x9B3784))
                return Result::Resumed;

            // Three floats from the packed sample, stored as the contact point.
            r.s32(a0, sp + 0xA0);
            r.s32(a1, sp + 0x80);
            if (!jal(g, 0x207EE0, 0x9B3790))
                return Result::Resumed;
            c->f[2] = std::bit_cast<float>(g.read<uint32_t>(sp + 0xA0));
            r.s32(a1, 0x590000);
            c->f[1] = std::bit_cast<float>(g.read<uint32_t>(sp + 0xA4));
            r.s32(a0, 0x590000);
            c->f[0] = std::bit_cast<float>(g.read<uint32_t>(sp + 0xA8));
            r.s32(v1, 0x590000);
            g.write<uint32_t>(kContactX, std::bit_cast<uint32_t>(c->f[2]));
            g.write<uint32_t>(kContactZ, std::bit_cast<uint32_t>(c->f[1]));
            g.write<uint32_t>(kContactY, std::bit_cast<uint32_t>(c->f[0]));
            return frame.restoreAndReturn(0x9B37E8);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Replay_PollPendingHighlight (0xBC60D0). Scans six pending replay entries (index s2 = 0..5; 0xBC8DB0 returns
        // the entry pointer or 0). Entries of type 1 or 2 carry a countdown byte at +5: it counts down once per poll, and
        // 0x9B43D0 (called while the countdown is above 1) or a countdown of 1 makes the entry ready. A ready entry is
        // stored at *a0, its countdown cleared, and the result code 5 or 6 (7 when nothing is ready) comes back in v0.
        // Role inferred from the code; the names are ours.
        Result pollPendingHighlight(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x70, 0x60, 6, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s5, r(a0));                                        // s5 = where a ready entry is stored
            r.s32(a0, 1);
            r.u64(s4, 0);                                            // s4 = 1 once an entry is ready
            r.s32(s3, 7);                                            // s3 = result code (7 = nothing ready)
            if (!jal(g, 0x9E1C90, 0xBC60FC))
                return Result::Resumed;
            r.u64(s2, 0);

            for (;;) // one pass over the six entries
            {
                r.u64(a0, r(s2));
                if (!jal(g, 0xBC8DB0, 0xBC6108))
                    return Result::Resumed;
                r.u64(s0, r(v0));                                    // s0 = the entry, or 0
                bool ready = false;                                  // s1
                if (r(s0) != 0)
                {
                    const uint32_t kind = g.read<uint32_t>(r.u32(s0));
                    r.s32(v1, kind);
                    r.u64(s1, 0);
                    if (kind == 2 || kind == 1)
                    {
                        // 6140: the countdown byte.
                        const uint32_t countdown = g.read<uint8_t>(r.u32(s0) + 5);
                        r.u64(v1, countdown);
                        r.s32(v0, 1);
                        if (countdown == 1)
                        {
                            r.s32(s1, 1);
                            if (loopBack(g, 0xBC61F0, 0xBC6178))
                                return Result::Resumed;
                            ready = true;
                        }
                        else if (countdown != 0)
                        {
                            // 0x9B43D0 decides whether this entry is due now (its result byte is 1).
                            r.u64(v0, 1);
                            if (!jal(g, 0x9B43D0, 0xBC61D4))
                                return Result::Resumed;
                            r.u64(v1, r(v0) & 0xFF);
                            r.s32(v0, 1);
                            if (r(v1) == 1)
                            {
                                r.s32(s1, 1);
                                if (loopBack(g, 0xBC61F0, 0xBC6178))
                                    return Result::Resumed;
                                ready = true;
                            }
                            else
                            {
                                // Not due: the countdown goes down by one (not below zero).
                                if (loopBack(g, 0xBC61E4, 0xBC6160))
                                    return Result::Resumed;
                                const uint32_t left = g.read<uint8_t>(r.u32(s0) + 5);
                                if (left != 0)
                                    g.write<uint8_t>(r.u32(s0) + 5, uint8_t(left - 1));
                            }
                        }
                    }
                }

                if (ready)
                {
                    // 0x9B3C..: the result code depends on the kind; the entry is cleared and handed out.
                    const uint32_t kindNow = g.read<uint32_t>(r.u32(s0));
                    r.s32(v1, kindNow);
                    if (kindNow == 2)
                        r.s32(s3, 6);
                    else if (kindNow == 1)
                        r.s32(s3, 5);
                    g.write<uint8_t>(r.u32(s0) + 5, 0);
                    r.u64(s4, 1);
                    g.write<uint32_t>(r.u32(s5), r.u32(s0));
                    r.u64(v0, r(s3));
                    return frame.restoreAndReturn(0xBC622C);
                }

                // 61F8: next entry.
                r.s32(s2, r.u32(s2) + 1);
                r.u64(v0, r.s(s2) < 6 ? 1 : 0);
                if (r(v0) == 0)
                    break;
                if (loopBack(g, 0xBC6200, 0xBC6108))
                    return Result::Resumed;
            }
            if (loopBack(g, 0xBC6208, 0xBC61CC))
                return Result::Resumed;
            r.u64(v0, r(s3));
            return frame.restoreAndReturn(0xBC622C);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Hud_UpdateRadarColors (0xC91020). Chooses the two team colours for the radar: bit 3 of the flag byte at
        // 0xCCD8AC and bit 4 of the word at 0x3EA8A0 select one of four colour sources (pointers or direct addresses in
        // 0xCCD8B4..CC), copies one into a 4-byte frame colour (sp+0x2C, the first team) and the other into sp+0x28 (the
        // second team). Then the 11 dots of the first team (elements 10..20) and of the second (elements 21..31) get
        // their colour with the alpha each dot already has (0xC89600 reads it, kept on the frame, 0xC89490 writes).
        // The ball (element 32) is set through 0xC894D0. Role inferred from the code; the names are ours.
        constexpr uint32_t kRadarFlagByte = 0xCCD8AC;
        constexpr uint32_t kRadarPaletteWord = 0x3EA8A0;  // gp-0x4AD0
        constexpr uint32_t kRadarColourA = 0xCCD8B4, kRadarColourB = 0xCCD8B8;
        constexpr uint32_t kRadarColourC = 0xCCD8C8, kRadarColourD = 0xCCD8CC;

        Result updateRadarColors(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x30, 0x10, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t sp = r.u32(spr);

            const bool swapped = ((uint64_t(g.read<uint8_t>(kRadarFlagByte)) << 60) >> 63) != 0; // bit 3 of the flag byte
            const uint32_t palette = g.read<uint32_t>(r.u32(gp) - 0x4AD0);
            r.s32(v0, palette);
            if (swapped)
            {
                // The palette word's bit 4 picks which of the two colour words goes to the first team.
                r.s32(v0, r.u32(v0) >> 4);
                r.u64(v1, r(v0) & 1);
                r.s32(v0, 0xCD0000);
                if (r(v1) != 0)
                {
                    r.s32(a1, g.read<uint32_t>(kRadarColourC));
                    r.s32(v0, 0xCD0000);
                    r.s32(s0, g.read<uint32_t>(kRadarColourD));
                }
                else
                {
                    r.s32(a1, g.read<uint32_t>(kRadarColourD));
                    r.s32(v0, 0xCD0000);
                    r.s32(s0, g.read<uint32_t>(kRadarColourC));
                }
            }
            else
            {
                // Direct addresses of the two colour words.
                r.s32(v0, r.u32(v0) >> 4);
                r.u64(v0, r(v0) & 1);
                const bool bit4 = r(v0) != 0;
                r.s32(a1, bit4 ? kRadarColourA : kRadarColourB);
                r.s32(s0, bit4 ? kRadarColourB : kRadarColourA);
            }
            r.s32(a0, sp + 0x2C);
            r.s32(a2, 4);
            if (!jal(g, 0x1C4730, 0xC910D4)) // memcpy: the first team colour into sp+0x2C
                return Result::Resumed;
            r.u64(a1, r(s0));
            r.s32(a0, sp + 0x28);
            r.s32(a2, 4);
            if (!jal(g, 0x1C4730, 0xC910E4)) // memcpy: the second team colour into sp+0x28
                return Result::Resumed;
            r.s32(a1, 0xCB0000);
            r.s32(a0, 0x20);
            r.s32(a1, r.u32(a1) - 0x75B0);
            if (!jal(g, 0xC894D0, 0xC910F4)) // the ball's element (32) with its table at 0xCA8A50
                return Result::Resumed;

            // Dots 10..20 (first team, colour at sp+0x2C), then dots 21..31 (second team, colour at sp+0x28).
            r.u64(s0, 0);
            for (;;)
            {
                r.s32(a0, r.u32(s0) + 10);
                if (!jal(g, 0xC89600, 0xC91100)) // alpha of the dot, kept on the frame
                    return Result::Resumed;
                g.write<uint8_t>(sp + 0x2F, uint8_t(r(v0)));
                r.s32(a0, r.u32(s0) + 10);
                r.s32(a1, sp + 0x2C);
                if (!jal(g, 0xC89490, 0xC91110))
                    return Result::Resumed;
                r.s32(s0, r.u32(s0) + 1);
                r.u64(v0, r.s(s0) < 11 ? 1 : 0);
                if (r(v0) == 0)
                    break;
                if (loopBack(g, 0xC91120, 0xC91100))
                    return Result::Resumed;
            }
            r.u64(s0, 0);
            for (;;)
            {
                r.s32(a0, r.u32(s0) + 21);
                if (!jal(g, 0xC89600, 0xC9112C))
                    return Result::Resumed;
                g.write<uint8_t>(sp + 0x2B, uint8_t(r(v0)));
                r.s32(a0, r.u32(s0) + 21);
                r.s32(a1, sp + 0x28);
                if (!jal(g, 0xC89490, 0xC9113C))
                    return Result::Resumed;
                r.s32(s0, r.u32(s0) + 1);
                r.u64(v1, r.s(s0) < 11 ? 1 : 0);
                if (r(v1) == 0)
                    break;
                if (loopBack(g, 0xC9114C, 0xC9112C))
                    return Result::Resumed;
            }
            return frame.restoreAndReturn(0xC9115C);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_ServiceTimedEmitter (0x9A33B0). A timed emitter: when the global gate byte at 0x591DD6 is set, the
        // emitter slot (a pointer at gp-0x4C60) is serviced. A slot of type 1 is done at once. Otherwise its period (+0x10)
        // and phase (+0x14) decide whether the tick is due (divu remainder 0), a gate (0xB29DE0) must allow it, and then
        // a new record of 69024 * counter bytes past +8 is appended through 0x9A5E50. The counter (+0x18) wraps at the
        // limit (+0xC) and the position (+0x1C) advances, wrapping the same way; a slot that does not emit gets its
        // accumulator and flag cleared, and the done flag at +0x78 is set when it finishes. Role inferred from the code;
        // the names are ours.
        constexpr uint32_t kEmitGate = 0x591DD6;

        // 0x9A34B8: the slot is done (+0x78 = 1), the frame is restored.
        Result finishTimedSlot(Guest &g, const Frame &frame, uint32_t slot)
        {
            SET_GPR_S32(g.ctx(), 3, 1);
            g.write<uint32_t>(slot + 0x78, 1);
            return frame.restoreAndReturn(0x9A3508);
        }

        Result serviceTimedEmitter(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x30, 0x20, 2, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(v1, g.read<uint8_t>(kEmitGate));
            if (r(v1) == 0)
                return frame.restoreAndReturn(0x9A3508);

            r.s32(s0, g.read<uint32_t>(r.u32(gp) - 0x4C60));
            r.u64(v1, 1);
            r.s32(a0, g.read<uint32_t>(r.u32(s0)));                      // +0x00: kind
            if (r(a0) == r(v1))
                return finishTimedSlot(g, frame, r.u32(s0));
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0x10));               // +0x10: period
            if (r(a0) != 0)
            {
                // Tick due when the phase (+0x14) divides by the period exactly.
                r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x14));
                const uint32_t divisor = r.u32(a0), dividend = r.u32(v1);
                if (divisor != 0)
                {
                    c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                    c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
                }
                else
                {
                    c->lo = ~uint64_t(0);
                    c->hi = uint64_t(int64_t(int32_t(dividend)));
                }
                r.u64(v1, c->hi);
                r.u64(v1, r(v1) == 0 ? 1 : 0);
            }
            // (a period of 0 leaves v1 = 1: the tick is due)
            if (r(v1) == 0)
            {
                r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x28));
                if (r(v1) == 0)
                    return finishTimedSlot(g, frame, r.u32(s0));
            }
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x24));
            if (r(v1) != 0)
                return finishTimedSlot(g, frame, r.u32(s0));
            // The gate: 0xB29DE0 (a0 = the period) says whether the emission may go on.
            if (!jal(g, 0xB29DE0, 0x9A342C))
                return Result::Resumed;
            if (r(v0) == 0)
                return finishTimedSlot(g, frame, r.u32(s0));

            // Emit one record: its address is the base at +8 plus 69024 bytes per counter step.
            r.s32(a2, g.read<uint32_t>(r.u32(s0) + 0x18));               // counter
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 8));                  // record base
            r.s32(a1, g.read<uint32_t>(r.u32(s0)));
            r.s32(v1, r.u32(a2) << 4);
            r.s32(a0, r.u32(v1) - r.u32(a2));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(v1) << 4);
            r.s32(a0, r.u32(v1) - r.u32(a2));
            r.s32(v1, r.u32(a0) << 2);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(v1, r.u32(v1) << 5);                                   // v1 = counter * 69024
            r.s32(s1, r.u32(v0) + r.u32(v1));                            // s1 = the new record
            r.u64(a0, r(s1));
            if (!jal(g, 0x9A5E50, 0x9A3470))
                return Result::Resumed;

            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x30));
            g.write<uint32_t>(r.u32(s1) + 8, r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x18) + 1);
            g.write<uint32_t>(r.u32(s0) + 0x18, r.u32(v1));
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0xC));                // limit
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x18));
            r.u64(at, r(v1) < r(a0) ? 1 : 0);
            if (r(at) == 0)
            {
                // The counter reached the limit: take the limit off it (checkpoint: back to the position test).
                r.s32(v1, r.u32(v1) - r.u32(a0));
                g.write<uint32_t>(r.u32(s0) + 0x18, r.u32(v1));
                if (loopBack(g, 0x9A34CC, 0x9A34A0))
                    return Result::Resumed;
            }

            // 0x9A34A0: the position against the counter.
            r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0x1C));
            r.s32(v1, g.read<uint32_t>(r.u32(s0) + 0x18));
            if (r(a0) == r(v1))
            {
                // Advance the position by one, wrapping at the limit.
                r.s32(v1, r.u32(a0) + 1);
                g.write<uint32_t>(r.u32(s0) + 0x1C, r.u32(v1));
                r.s32(a1, g.read<uint32_t>(r.u32(s0) + 0xC));
                r.s32(a0, g.read<uint32_t>(r.u32(s0) + 0x1C));
                r.u64(v1, r(a0) < r(a1) ? 1 : 0);
                if (r(v1) != 0)
                {
                    if (loopBack(g, 0x9A34E8, 0x9A34B0))
                        return Result::Resumed;
                }
                else
                {
                    r.s32(v1, r.u32(a0) - r.u32(a1));
                    g.write<uint32_t>(r.u32(s0) + 0x1C, r.u32(v1));
                    if (loopBack(g, 0x9A34F4, 0x9A34B0))
                        return Result::Resumed;
                }
            }
            // 0x9A34B0: the accumulator and the flag are cleared.
            g.write<uint32_t>(r.u32(s0) + 0x14, 0);
            g.write<uint32_t>(r.u32(s0) + 0x28, 0);

            return finishTimedSlot(g, frame, r.u32(s0));
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_TestPossessionRecovery (0x992220), a leaf. The match tracker (the pointer at gp-0x7968, 0x3E7A08) keeps
        // recent events: +8 a count (must be non-zero), +0x48 and +0x88 two player indices (255 = none, otherwise taken
        // mod 23 and looked up in the table at 0x58E5C3 + 576 * index, compared with the side byte of the player at a0+0x13),
        // +0x44 a kind (1 or 2 read a distance at +0x6C or +0x68, which must be below 0x2400001), and +4 an event code
        // (10 yes; 15 and 6 yes when the kind is 4; otherwise no). The player's id byte (a0+0) must match the tracker's
        // +8 byte. Returns 1 or 0 in v0. Role inferred from the code; the names are ours.
        constexpr uint32_t kDistanceLimit = 0x2400001;

        Result leafDone(Guest &g)
        {
            g.ctx()->branch_pc = 0x99236Cu;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        Result testPossessionRecovery(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t tracker = g.read<uint32_t>(r.u32(gp) - 0x7968);
            r.s32(v1, tracker);
            r.u64(v0, g.read<uint8_t>(tracker + 8));
            if (r(v0) == 0)
            {
                r.u64(v0, 0);
                return leafDone(g);
            }
            r.u64(a2, g.read<uint8_t>(tracker + 0x48));
            if (r(a2) == 0)
            {
                r.u64(v0, 0);
                return leafDone(g);
            }
            r.u64(a3, g.read<uint8_t>(tracker + 0x88));
            if (r(a3) == 0)
            {
                r.u64(v0, 0);
                return leafDone(g);
            }

            // First index: 255 = none (index 1 for the table), otherwise the remainder mod 23.
            r.s32(a1, 255);
            if (r(a2) == r(a1))
                r.s32(a2, 1);
            else
            {
                r.s32(a1, 23);
                divide(c, int32_t(r.u32(a2)), int32_t(r.u32(a1)));
                r.u64(a2, c->hi);
            }
            // 0x2260: the side byte of the player against the table row of that index.
            r.s32(a1, r.u32(a2) << 3);
            r.u64(t0, g.read<uint8_t>(r.u32(a0) + 0x13));
            r.s32(a2, r.u32(a1) + r.u32(a2));
            r.s32(a1, 0x590000);
            r.s32(a2, r.u32(a2) << 6);                                   // 576 * (9 * index)
            r.s32(a1, r.u32(a1) - 0x1A3D);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.u64(a1, g.read<uint8_t>(r.u32(a1)));
            if (r(t0) == r(a1))
            {
                r.u64(v0, 0);
                return leafDone(g);
            }

            // Second index (a3), the same lookup.
            r.s32(a1, 255);
            if (r(a3) == r(a1))
                r.s32(a3, 1);
            else
            {
                r.s32(a1, 23);
                divide(c, int32_t(r.u32(a3)), int32_t(r.u32(a1)));
                r.u64(a3, c->hi);
            }
            // 0x9922A0
            r.s32(a2, r.u32(a3) << 3);
            r.s32(a1, 0x590000);
            r.s32(a2, r.u32(a2) + r.u32(a3));
            r.s32(a1, r.u32(a1) - 0x1A3D);
            r.s32(a2, r.u32(a2) << 6);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.u64(a1, g.read<uint8_t>(r.u32(a1)));
            if (r(t0) == r(a1))
            {
                r.u64(v0, 0);
                return leafDone(g);
            }

            // The kind (+0x44) picks a distance (+0x68 or +0x6C) that must be below the limit.
            r.s32(a2, g.read<uint32_t>(tracker + 0x44));
            r.s32(a1, 2);
            bool distanceChecked = false;
            if (r(a2) == r(a1))
            {
                r.s32(a1, g.read<uint32_t>(tracker + 0x68));
                distanceChecked = true;
            }
            else
            {
                r.s32(a1, 1);
                if (r(a2) == r(a1))
                {
                    r.s32(a1, g.read<uint32_t>(tracker + 0x6C));
                    distanceChecked = true;
                }
            }
            if (distanceChecked)
            {
                r.s32(at, kDistanceLimit);
                r.u64(at, r(a1) < r(at) ? 1 : 0);
                if (r(at) == 0)
                {
                    r.u64(v0, 0);
                    return leafDone(g);
                }
            }
            // 0x9320 (a distance passed, or another kind): the player's id byte.
            r.u64(a0, g.read<uint8_t>(r.u32(a0)));

            // 0x9324: the tracker's count byte (still in v0) against the id.
            if (r(v0) != r(a0))
            {
                r.u64(v0, 0);
                return leafDone(g);
            }
            r.s32(v1, g.read<uint32_t>(tracker + 4));                    // event code
            r.s32(v0, 10);
            if (r(v1) == 10)
            {
                r.u64(v0, 1);
                return leafDone(g);
            }
            r.s32(v0, 15);
            bool kindMatch = r(v1) == 15;
            if (!kindMatch)
            {
                r.s32(v0, 6);
                kindMatch = r(v1) == 6;
            }
            if (!kindMatch)
            {
                r.u64(v0, 0);
                return leafDone(g);
            }
            // 0x335C: the kind must be 4 as well.
            r.s32(v0, 4);
            r.u64(v0, r(a2) == r(v0) ? 1 : 0);
            return leafDone(g);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_UpdateSideRunPoint (0xC624F0). Calls 0x912D50 for the player, then refreshes the run point of the side the
        // player is on: two floats at 0xCB531C and 0xCB5320. The first is pulled towards the side's table value at
        // 0x591E90 + 4 * side byte (0x983610 does the easing, with the scale 5.0 and the divisor 2.0); the second follows
        // the player's own field (the pointer at gp-0x7DFC, +0x18) and is kept within 1536 units of it, moved by
        // 1280 * (+1 or -1) when further away. When the player is the one 0xCB52B5 names, 0x9842D0 (run to the point)
        // takes it; otherwise 0xC6A440 does. Role inferred from the code; the names are ours.
        constexpr uint32_t kSideRunX = 0xCB531C, kSideRunZ = 0xCB5320, kControlledPlayer = 0xCB52B5;
        constexpr uint32_t kSideTable = 0x591E90;

        void setCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
        }

        Result updateSideRunPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x20, 0x10, 1, 0};
            if (!frame.enter())
                return Result::Declined;

            r.u64(s0, r(a0));                                              // s0 = the player
            r.u64(a1, 0);
            if (!jal(g, 0x912D50, 0xC62500))
                return Result::Resumed;

            const uint32_t player = r.u32(s0);
            r.s32(v0, 0x40000000);                                         // 2.0
            r.s32(a0, 0x590000);
            c->f[1] = std::bit_cast<float>(r.u32(v0));
            r.s32(v1, 0x40A00000);                                         // 5.0
            r.u64(a1, g.read<uint8_t>(player + 0x13));                     // side
            r.s32(a0, r.u32(a0) + 0x1E90);                                 // a0 = the side table
            r.s32(v0, 0xCB0000);
            c->f[12] = std::bit_cast<float>(g.read<uint32_t>(kSideRunX));
            c->f[14] = std::bit_cast<float>(r.u32(v1));
            r.s32(v0, r.u32(a1) << 2);
            r.s32(v0, r.u32(a0) + r.u32(v0));
            c->f[0] = std::bit_cast<float>(g.read<uint32_t>(r.u32(v0)));
            c->f[13] = g.fdiv(c->f[0], c->f[1]);
            if (!jal(g, 0x983610, 0xC62544))
                return Result::Resumed;

            r.s32(v0, 0xCB0000);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));               // the field record
            g.write<uint32_t>(kSideRunX, std::bit_cast<uint32_t>(c->f[0]));
            r.s32(v0, 0x40A00000);
            c->f[14] = std::bit_cast<float>(r.u32(v0));                    // 5.0
            r.s32(v0, 0xCB0000);
            c->f[13] = std::bit_cast<float>(g.read<uint32_t>(r.u32(v1) + 0x18));
            c->f[12] = std::bit_cast<float>(g.read<uint32_t>(kSideRunZ));
            if (!jal(g, 0x983610, 0xC62568))
                return Result::Resumed;

            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
            r.s32(v0, 0xCB0000);
            g.write<uint32_t>(kSideRunZ, std::bit_cast<uint32_t>(c->f[0]));
            r.s32(v0, 0xCB0000);
            c->f[0] = std::bit_cast<float>(g.read<uint32_t>(kSideRunZ));
            c->f[2] = std::bit_cast<float>(g.read<uint32_t>(r.u32(v1) + 0x18));
            c->f[1] = ps2::sub(c->f[0], c->f[2]);
            c->f[3] = std::fabs(c->f[1]);
            r.s32(v0, 0x44C00000);                                         // 1536.0
            c->f[0] = std::bit_cast<float>(r.u32(v0));
            const bool near = FPU_C_OLT_S(c->f[3], c->f[0]);
            setCondition(c, near);
            if (near)
            {
                c->f[0] = std::bit_cast<float>(uint32_t(0));
                const bool below = FPU_C_OLT_S(c->f[1], c->f[0]);
                setCondition(c, below);
                r.s32(a0, below ? -1 : 1);
                r.s32(v1, r.u32(a0) << 2);
                r.s32(v0, 0xCB0000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 8);                                  // 1280 * (+1 or -1)
                c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                c->f[0] = ps2::add(c->f[2], c->f[0]);
                g.write<uint32_t>(kSideRunZ, std::bit_cast<uint32_t>(c->f[0]));
            }

            r.s32(v0, 0xCB0000);
            r.u64(v1, g.read<uint8_t>(player));
            r.u64(v0, g.read<uint8_t>(kControlledPlayer));
            if (r(v1) == r(v0))
            {
                r.s32(v0, 0xCB0000);
                c->f[12] = std::bit_cast<float>(g.read<uint32_t>(kSideRunX));
                r.s32(v0, 0xCB0000);
                c->f[13] = std::bit_cast<float>(g.read<uint32_t>(kSideRunZ));
                r.u64(a0, r(s0));
                if (!jal(g, 0x9842D0, 0xC62618))
                    return Result::Resumed;
                return frame.restoreAndReturn(0xC62628);
            }
            r.u64(a0, r(s0));
            if (!jal(g, 0xC6A440, 0xC625F8))
                return Result::Resumed;
            return frame.restoreAndReturn(0xC62628);
        }
    }

    // The wave-23 group: resumable rewrites of match-overlay functions (image "game"), each checked against the original.
    void addW23Rewrites()
    {
        auto w23 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w23", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        w23("Pes6Player_UpdateActionCharge", 0xA009E0, updateActionCharge);
        // excluded 14/12: the windowed differential check finds a stack byte different
        // w23("Pes6Match_RecordPlayerPosition", 0xC0FB30, recordPlayerPosition);
        w23("Pes6Motion_SampleContactPoint", 0x9B36C0, sampleContactPoint);
        w23("Pes6Replay_PollPendingHighlight", 0xBC60D0, pollPendingHighlight, 1u << v0);
        w23("Pes6Hud_UpdateRadarColors", 0xC91020, updateRadarColors);
        w23("Pes6Match_ServiceTimedEmitter", 0x9A33B0, serviceTimedEmitter);
        w23("Pes6Match_TestPossessionRecovery", 0x992220, testPossessionRecovery, 1u << v0);
        w23("Pes6Ai_UpdateSideRunPoint", 0xC624F0, updateSideRunPoint);
    }
}
