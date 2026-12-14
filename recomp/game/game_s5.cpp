// Match overlay, group s5: ball sampler (C13CB0), keeper choice (9D8D90), leaving free movement (97CD90) and the pad
// cursor record (C76CF0). Hex offsets.
// Every function here keeps the original's frame, scratch registers and cycle charges (docs/REWRITE.md §1).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        // Contiguous saves: s0 at sp+0 (128 bits), ra at sp+raOffset. Restored on return; a scheduler stop leaves it live.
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

        // A call of a game function through the table: the caller's delay slot has already run.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------
        // C13CB0. Ball sampler of the match event trackers (Pes6Match_SampleBallPossession).
        //
        // State block at 0xCDAD50: [0] sample phase 0..2, [1] carrier slot code (255 = nobody), [2] carrier-kind flag.
        // Each sample: a change of the two flag bytes at 0xCDAF70 (checked by 0xC18EC0) clears the carrier slot; while
        // the tracker reports a possession event (0x996180), the carrier's slot code (tracker +8) becomes the
        // [1] byte of its row in the 23-row table at 0x58E5B0 (rows of 576 bytes). Every third sample, if a slot is
        // known, the listeners at 0xCDAD54 (0xC13AB0) get a record on this frame: [40] slot, [41] flag, [44] ball X and
        // [46] ball Z, both truncated to int and clamped to int16.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kSampler = 0xCDAD50;     // sampler state
        constexpr uint32_t kListeners = 0xCDAD54;   // listener list head
        constexpr uint32_t kSlotTable = 0x58E5B0;   // 23 rows of 576 bytes

        int16_t clampInt16(int32_t v)
        {
            return int16_t(v < -32768 ? -32768 : (v < 32768 ? v : 32767));
        }

        // The carrier's row: the slot code (tracker +8, the tracker at gp-31080) is divided by 23; quotient and remainder
        // go to LO and HI as div leaves them, and the row's packed byte goes to the sampler.
        void updateCarrierSlot(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t tracker = g.read<uint32_t>(g.reg(gp) - 31080);
            const uint8_t slotCode = g.read<uint8_t>(tracker + 8);
            if (slotCode != 255)
            {
                const uint32_t row = slotCode % 23, quotient = slotCode / 23;
                c->lo = uint64_t(int64_t(int32_t(quotient)));
                c->hi = uint64_t(int64_t(int32_t(row)));
                // The row's two bytes: bits 0-4 of byte 17 and byte 18 shifted up by 5, truncated to the byte.
                const uint32_t entry = kSlotTable + 576 * row;
                const uint32_t packed = (uint32_t(g.read<uint8_t>(entry + 18)) << 5) | (g.read<uint8_t>(entry + 17) & 31u);
                g.write<uint8_t>(kSampler + 1, uint8_t(packed));
            }
            // Carrier kind (tracker +4): 4 and 5 are the kinds the listeners count as a carrier.
            const uint32_t kind = g.read<uint32_t>(tracker + 4);
            g.write<uint8_t>(kSampler + 2, uint8_t(kind == 4 || kind == 5));
        }

        // The ball's record on this frame (sp+41 flag, sp+44 X, sp+46 Z, both clamped to int16), and f0 = the truncated Z
        // as its bits, which is what the original leaves in the FPU.
        void writeBallRecord(Guest &g, uint32_t sp)
        {
            auto *c = g.ctx();
            const uint32_t ball = g.read<uint32_t>(g.reg(gp) - 32252);
            const int32_t x = ps2_cvt_w_s(g.read<float>(ball + 16));
            g.write<uint16_t>(sp + 44, uint16_t(clampInt16(x)));
            const int32_t z = ps2_cvt_w_s(g.read<float>(ball + 24));
            g.write<uint16_t>(sp + 46, uint16_t(clampInt16(z)));
            g.write<uint8_t>(sp + 41, g.read<uint8_t>(kSampler + 2));
            std::memcpy(&c->f[0], &z, sizeof(z));
        }

        Result sampleBallPossession(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_S32(c, s0, int32_t(kSampler));
            const uint32_t sp = g.sp();

            // 1. The flag pair changed since the last sample: forget the carrier slot.
            PES6_CALL(0xC18EC0, 0xC13CC0);
            if (GPR_U64(c, v0) != 0)
            {
                SET_GPR_S32(c, v0, 255);
                g.write<uint8_t>(kSampler + 1, 255);
            }

            // 2. A possession event is running: take the carrier's row.
            PES6_CALL(0x996180, 0xC13CD0);
            if (GPR_U64(c, v0) != 0)
                updateCarrierSlot(g);

            // 3. Publish every third sample while a slot is known.
            const uint8_t slot = g.read<uint8_t>(kSampler + 1);
            const uint8_t phase = g.read<uint8_t>(kSampler);
            const bool publish = slot != 255 && phase == 0;
            if (publish)
            {
                g.write<uint8_t>(sp + 40, slot);
                writeBallRecord(g, sp);
            }

            // 4. The phase advances 0 -> 1 -> 2 -> 0 (the byte is stored first, then wrapped at 3).
            const uint32_t stepped = uint32_t(phase) + 1;
            g.write<uint8_t>(kSampler, uint8_t(stepped));
            const uint32_t wrapped = stepped & 0xFFu;
            if (wrapped >= 3)
                g.write<uint8_t>(kSampler, 0);

            // Registers the original leaves: the phase in v1 and its test in at; a0-a2 are the listener call's
            // arguments when publishing, else the slot, a zero and the state block.
            SET_GPR_U64(c, v1, wrapped);
            SET_GPR_U64(c, at, wrapped < 3);
            SET_GPR_U64(c, a0, publish ? kListeners : slot);
            SET_GPR_U64(c, a1, publish ? 1 : 0);
            SET_GPR_U64(c, a2, publish ? sp + 40 : kSampler);
            if (publish)
                PES6_CALL(0xC13AB0, 0xC13E78); // listeners (record in a2, flag in a1)
            return frame.restoreAndReturn(0xC13E8C);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 9D8D90. Keeper-side choice between two opponents (Pes6Ai_SelectEarlierKeeperOpponent).
        //
        // The opponent passed in is kept unless one of two candidates has an earlier meeting step with the ball:
        // the candidate is the player in the row of the side's slot code (tables at 0x591E54 and 0x591E4F, two bytes
        // per side, 255 = nobody, which takes row 1). A candidate counts when the meeting step of A14EC0 holds, its
        // action (byte 22) is not 7, and the ball's cached step (byte 104 of the ball) is below the one read first.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kPlayerRows = 0x58E5B0; // player records, 576 bytes each
        constexpr uint32_t kPlayerRowSize = 576;

        uint32_t ballPtr(Guest &g) { return g.read<uint32_t>(g.reg(gp) - 32252); }

        // The row of a side's slot code: 255 gives row 1; otherwise the code's remainder by 23 (LO/HI as div leaves
        // them: quotient, remainder).
        uint32_t sideRow(Guest &g, uint32_t table, uint32_t side)
        {
            auto *c = g.ctx();
            const uint32_t entry = table + ((side ^ 1u) << 1);
            const uint8_t code = g.read<uint8_t>(entry);
            if (code == 255) return 1;
            c->lo = uint64_t(int64_t(int32_t(code / 23)));
            c->hi = uint64_t(int64_t(int32_t(code % 23)));
            return code % 23;
        }

        Result selectEarlierKeeperOpponent(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, s3, GPR_U64(c, a0)); // the player we choose for
            SET_GPR_U64(c, s2, GPR_U64(c, a1)); // the opponent passed in (the answer unless a candidate beats it)
            const uint32_t self = GPR_U32(c, s3);

            // Return the opponent, as the original does at its exit (v0 = s2).
            auto finish = [&]() {
                SET_GPR_U64(c, v0, GPR_U64(c, s2));
                return frame.restoreAndReturn(0x9D8F08);
            };

            // The opponent must have a meeting step with the player (A14EC0 returns nonzero), else it is the answer.
            SET_GPR_U64(c, a0, GPR_U64(c, s2));
            SET_GPR_U64(c, a1, GPR_U64(c, s3));
            PES6_CALL(0xA14EC0, 0x9D8DB4);
            if (GPR_U64(c, v0) == 0) return finish();

            // The ball's cached meeting step: the value to beat, read before the candidates are looked at.
            const uint32_t ball = ballPtr(g);
            SET_GPR_U64(c, s0, g.read<uint8_t>(ball + 104));
            const uint8_t stepToBeat = uint8_t(GPR_U64(c, s0));

            // First candidate: the player in the row of this side's slot in the first table.
            const uint32_t row1 = sideRow(g, 0x591E54, g.read<uint8_t>(self + 19));
            const uint32_t cand1 = kPlayerRows + kPlayerRowSize * row1;
            SET_GPR_S32(c, v0, kPlayerRows);
            SET_GPR_S32(c, v1, kPlayerRowSize * row1);
            SET_GPR_S32(c, s1, cand1);
            SET_GPR_U64(c, a0, GPR_U64(c, s1));
            SET_GPR_U64(c, a1, GPR_U64(c, s3));
            PES6_CALL(0xA14EC0, 0x9D8E24);

            if (cand1 != GPR_U32(c, s2))
            {
                SET_GPR_U64(c, v1, g.read<uint8_t>(cand1 + 22)); // action
                SET_GPR_U64(c, v0, 7);
                if (GPR_U64(c, v1) != 7)
                {
                    // The ball's step after the call (A14EC0 may have written it) must be below the one read first.
                    SET_GPR_U64(c, v0, g.read<uint8_t>(ballPtr(g) + 104));
                    SET_GPR_U64(c, at, GPR_U64(c, v0) < stepToBeat ? 1 : 0);
                    if (GPR_U64(c, at))
                    {
                        SET_GPR_U64(c, s2, GPR_U64(c, s1));
                        return finish();
                    }
                }
            }

            // Second candidate: the other table (0x591E4F), again row 1 for nobody.
            const uint32_t row2 = sideRow(g, 0x591E4F, g.read<uint8_t>(self + 19));
            const uint32_t offset2 = kPlayerRowSize * row2;
            const uint32_t cand2 = kPlayerRows + offset2;
            SET_GPR_S32(c, a0, offset2);
            SET_GPR_S32(c, v0, 7);
            SET_GPR_S32(c, s1, cand2);
            SET_GPR_U64(c, v1, g.read<uint8_t>(cand2 + 22));
            if (GPR_U64(c, v1) == 7 || cand2 == GPR_U32(c, s2)) return finish();

            SET_GPR_U64(c, a1, GPR_U64(c, s3));
            SET_GPR_U64(c, a0, GPR_U64(c, s1));
            PES6_CALL(0xA14EC0, 0x9D8ECC);
            SET_GPR_U64(c, v0, g.read<uint8_t>(ballPtr(g) + 104));
            SET_GPR_U64(c, at, GPR_U64(c, v0) < stepToBeat ? 1 : 0);
            if (GPR_U64(c, at)) SET_GPR_U64(c, s2, GPR_U64(c, s1));
            return finish();
        }

        // ---------------------------------------------------------------------------------------------------------
        // 97CD90. Leaves free movement (Pes6Player_LeaveFreeMovement, GAME_PLAYERS.md "leave_free_movement").
        //
        // The player's X (float at +0xE0) is truncated and its magnitude compared with the limit 0x46526400: beyond
        // it the player first takes the 0xAA1110 branch. Then, unless the owner-ready flag is set, the owner's own
        // player (0x591E18) goes through 0xA9D880; anyone else must pass the match state (0xA07B40) and the control
        // status (0x997D60) before the state byte (+36) and the carry-on flags choose the action (+22) and the
        // clear of +24.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kOwnerReady = 0x591F14;     // u8: the owner stands
        constexpr uint32_t kOwnerSlot = 0x591E18;      // u8: the player who owns the ball
        constexpr uint32_t kBallCarried = 0x591E4C;    // u8: the ball is carried
        constexpr uint32_t kStateScale = 0x591BE4;     // u8: shifted right by 2 for +79
        constexpr uint32_t kLimitBits = 0x46526400u;   // float limit on |X| (the bits)

        void setF(R5900Context *c, int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, sizeof(bits)); }

        Result leaveFreeMovement(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, s0, GPR_U64(c, a0)); // the player
            const uint32_t player = GPR_U32(c, s0);
            auto finish = [&]() { return frame.restoreAndReturn(0x97CF10); };

            // 1. |X| against the limit. f0 = the limit's bits, f1 = float(|X|); the compare sets FCR31's condition.
            const int32_t truncX = ps2_cvt_w_s(g.read<float>(player + 0xE0));
            SET_GPR_S32(c, v1, truncX);
            const int32_t magnitude = truncX <= 0 ? int32_t(0u - uint32_t(truncX)) : truncX;
            SET_GPR_S32(c, v1, magnitude);
            setF(c, 0, uint32_t(magnitude));
            c->f[1] = ps2::fromInt(magnitude);
            SET_GPR_U64(c, v1, kLimitBits);
            setF(c, 0, kLimitBits);
            const bool withinLimit = c->f[1] <= c->f[0];
            c->fcr31 = withinLimit ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            if (!withinLimit)
            {
                SET_GPR_U64(c, a0, GPR_U64(c, s0));
                PES6_CALL(0xAA1110, 0x97CEB4);
            }

            // 2. The owner-ready flag ends the function; the owner's own player takes the A9D880 branch.
            SET_GPR_U64(c, v1, g.read<uint8_t>(kOwnerReady));
            if (GPR_U64(c, v1) != 0) return finish();
            SET_GPR_U64(c, v0, g.read<uint8_t>(kOwnerSlot));
            SET_GPR_U64(c, v1, g.read<uint8_t>(player));
            if (GPR_U64(c, v1) == GPR_U64(c, v0))
            {
                g.write<uint16_t>(player + 58, 0); // (its store runs in the delay slot of the call)
                SET_GPR_U64(c, a0, GPR_U64(c, s0));
                SET_GPR_U64(c, a1, 1);
                PES6_CALL(0xA9D880, 0x97CECC);
                return finish();
            }

            // 3. Anyone else: the match state and the control status must both hold.
            PES6_CALL(0xA07B40, 0x97CE0C);
            if (GPR_U64(c, v0) == 0) return finish();
            SET_GPR_U64(c, a0, GPR_U64(c, s0));
            PES6_CALL(0x997D60, 0x97CE1C);
            if (GPR_U64(c, v0) == 0) return finish();

            // The action is chosen by the state byte (+36), the stop count (+28), and the ball flags.
            auto stopWithState = [&](uint8_t action) {
                g.write<uint8_t>(player + 22, action);
                g.write<uint16_t>(player + 24, 0);
                return finish();
            };
            // The fall-through branch: a scaled state byte to +79, action 22.
            auto scaleAndAct = [&]() {
                SET_GPR_U64(c, a0, 22);
                SET_GPR_U64(c, v1, uint32_t(g.read<uint8_t>(kStateScale)) >> 2);
                g.write<uint8_t>(player + 79, uint8_t(GPR_U64(c, v1)));
                g.write<uint8_t>(player + 22, 22);
                g.write<uint16_t>(player + 24, 0);
                return finish();
            };
            // The A09950 test: nonzero goes to the scaled action, zero gives action 1.
            auto testFromA09950 = [&]() {
                SET_GPR_U64(c, a0, GPR_U64(c, s0));
                PES6_CALL(0xA09950, 0x97CEEC);
                if (GPR_U64(c, v0) != 0) return scaleAndAct();
                SET_GPR_U64(c, v1, 1);
                return stopWithState(1);
            };

            if (g.read<uint8_t>(player + 36) != 0)
            {
                // 97CE88: a non-zero stop count gives action 1, zero gives action 0; both clear +24.
                SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(player + 28)));
                if (GPR_U64(c, v1) != 0)
                {
                    SET_GPR_U64(c, v1, 1);
                    return stopWithState(1);
                }
                return stopWithState(0);
            }
            SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(player + 28)));
            if (GPR_U64(c, v1) == 0)
            {
                g.write<uint8_t>(player + 22, 0);
                g.write<uint16_t>(player + 24, 0);
                return finish();
            }
            SET_GPR_U64(c, v1, g.read<uint8_t>(kBallCarried));
            if (GPR_U64(c, v1) != 0) return testFromA09950();
            const uint32_t ball = g.read<uint32_t>(g.reg(gp) - 32252);
            SET_GPR_U64(c, v1, 1);
            SET_GPR_U64(c, a0, g.read<uint16_t>(ball + 132));
            if (GPR_U64(c, a0) == GPR_U64(c, v1)) return testFromA09950();
            return scaleAndAct();
        }

        // ---------------------------------------------------------------------------------------------------------
        // C76CF0. Pad cursor record (Pes6Pad_BuildCursorRecord). Written at 0xCCBDE0 for pad port s2 (0..7):
        //   [0] the port, [4] the port's byte from its 40-byte row at 0x592810 + 40*port (through 0x592800),
        //   [8] the port's player slot (its id is taken mod 23 in the 576-byte player table at 0x58E5B0; -1 if none),
        //   [12] that player's record, [16] its word at +4, [20] the word at that +0.
        // A port out of range, or a slot id of 23 or more, takes the cleared record: the 24 bytes at the record and
        // the 16 bytes at +8 are zeroed with the SDK memset, and the record's words are set to -1.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kCursor = 0xCCBDE0;     // the cursor record (its bytes at +0..+23)
        constexpr uint32_t kPadRows = 0x592810;    // 8 rows of 40 bytes (port data)
        constexpr uint32_t kPadBytes = 0x592800;   // the byte per port, at +40*port (kPadRows - 16)
        constexpr uint32_t kPlayerTable = 0x58E5B0;
        constexpr uint32_t kMemset = 0x001C48E8u;  // the SDK memset, inlined

        // memset(dst, 0, 24) on a 16-aligned address (the SDK routine's aligned path): three 8-byte stores, its three
        // turns of the loop charged as backward branches; t0/t1 low halves zero, t2 = 1, v1 = a 128-bit zero (pcpyh)
        // then dst+24, a3 = dst+24, a2 = -1, v0 = dst.
        void memsetZero24(Guest &g, uint32_t dst)
        {
            auto *c = g.ctx();
            g.inlinedCall(kMemset);
            g.backEdges(3);
            g.write64(dst, 0);
            g.write64(dst + 8, 0);
            g.write64(dst + 16, 0);
            SET_GPR_U64(c, t0, 0);
            SET_GPR_S32(c, t1, 0);
            SET_GPR_U64(c, t2, 1);
            SET_GPR_VEC(c, v1, _mm_setzero_si128());
            SET_GPR_U64(c, a3, dst + 24);
            SET_GPR_U64(c, v1, dst + 24);
            SET_GPR_S32(c, a2, -1);
            SET_GPR_U64(c, v0, dst);
        }

        // memset(dst, 0, 16) on an address that is 8 mod 16: the byte loop, sixteen stores, fifteen backward branches.
        // a0 (dst) and a1 (0) stay as the caller set them; v1 = dst+16, v0 = dst, a2 = -1.
        void memsetZero16Bytes(Guest &g, uint32_t dst)
        {
            auto *c = g.ctx();
            g.inlinedCall(kMemset);
            g.backEdges(15);
            for (uint32_t i = 0; i < 16; ++i) g.write<uint8_t>(dst + i, 0);
            SET_GPR_U64(c, v1, dst + 16);
            SET_GPR_S32(c, a2, -1);
            SET_GPR_U64(c, v0, dst);
        }

        Result buildPadCursorRecord(Guest &g)
        {
            auto *c = g.ctx();
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            SET_GPR_U64(c, s2, GPR_U64(c, a0));    // the port
            SET_GPR_S32(c, s1, int32_t(kCursor));
            const int64_t port = GPR_S64(c, s2);
            auto finish = [&](uint64_t result) {
                SET_GPR_U64(c, v0, result);
                return frame.restoreAndReturn(0xC76E4C);
            };
            // The cleared record (buildPadCursorRecord's exit for a port out of range or a slot of 23 or more).
            auto clearRecord = [&]() {
                SET_GPR_U64(c, a0, GPR_U64(c, s1));
                SET_GPR_U64(c, a1, 0);
                memsetZero24(g, kCursor);
                g.write<uint32_t>(kCursor + 0, 0xFFFFFFFFu);
                SET_GPR_U64(c, a0, kCursor + 8);
                SET_GPR_U64(c, a1, 0);
                g.write<uint32_t>(kCursor + 4, 0xFFFFFFFFu);
                memsetZero16Bytes(g, kCursor + 8);
                SET_GPR_S32(c, v1, -1);
                g.write<uint32_t>(kCursor + 8, 0xFFFFFFFFu);
                return finish(0);
            };

            // The port must be 0..7, else the record is cleared.
            if (port < 0) return clearRecord();
            SET_GPR_U64(c, at, port < 8 ? 1 : 0);
            if (port >= 8) return clearRecord();

            // The port's row: 40 bytes per port; its first byte is the port's slot id (23 or more: nobody).
            const uint32_t rowAddr = kPadRows + 40 * uint32_t(port);
            SET_GPR_S32(c, s0, int32_t(40 * uint32_t(port)));
            SET_GPR_S32(c, v0, int32_t(rowAddr));
            const uint8_t slot = g.read<uint8_t>(rowAddr);
            SET_GPR_U64(c, v1, slot);
            SET_GPR_U64(c, at, slot < 23 ? 1 : 0);
            if (slot >= 23)
            {
                // Nobody: a0 = record + 8, the 16 bytes there are cleared, then the record gets -1 and 0x58E5B0.
                SET_GPR_U64(c, a0, kCursor + 8);
                SET_GPR_U64(c, a1, 0);
                memsetZero16Bytes(g, kCursor + 8);
                g.write<uint32_t>(kCursor + 8, 0xFFFFFFFFu);
                g.write<uint32_t>(kCursor + 12, kPlayerTable);
                SET_GPR_U64(c, v1, 0);
                SET_GPR_U64(c, v0, 1);
                return clearRecord();  // bne v1,v0: the record is cleared as well
            }

            // A slot: its row in the player table (576 bytes per slot; 23 slots). The DIV leaves quotient 0 and
            // remainder = slot, since slot < 23.
            c->lo = 0;
            c->hi = slot;
            SET_GPR_U64(c, a0, slot);
            SET_GPR_S32(c, v1, int32_t(uint32_t(slot) << 3));
            SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) + uint32_t(slot)));
            SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) << 6));
            const uint32_t player = kPlayerTable + GPR_U32(c, v1);
            SET_GPR_S32(c, v0, int32_t(player));
            g.write<uint32_t>(kCursor + 8, slot);
            g.write<uint32_t>(kCursor + 12, player);
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(player + 4)));
            const uint32_t word4 = GPR_U32(c, v0);
            g.write<uint32_t>(kCursor + 16, word4);
            SET_GPR_S32(c, v0, word4 != 0 ? int32_t(g.read<uint32_t>(word4)) : 0);
            g.write<uint32_t>(kCursor + 20, GPR_U32(c, v0));
            SET_GPR_U64(c, v1, 1);
            SET_GPR_U64(c, v0, 1);
            if (GPR_U64(c, v1) != GPR_U64(c, v0)) return clearRecord(); // (never taken from here)

            // The port's record: the port, its byte from the table, and the return value 1.
            g.write<uint32_t>(kCursor + 0, uint32_t(port));
            const uint8_t portByte = g.read<uint8_t>(kPadBytes + 40 * uint32_t(port));
            SET_GPR_U64(c, v1, portByte);
            g.write<uint32_t>(kCursor + 4, portByte);
            return finish(1);
        }
    }

    void addS5Rewrites()
    {
        auto s5 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s5", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        // excluded 14/12: differs in the differential check (REWRITE.md §47)
        // s5("Pes6Match_SampleBallPossession", 0xC13CB0, sampleBallPossession);
        // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        // s5("Pes6Ai_SelectEarlierKeeperOpponent", 0x9D8D90, selectEarlierKeeperOpponent);
        // excluded 14/12: differs in the differential check (REWRITE.md §47)
        // s5("Pes6Player_LeaveFreeMovement", 0x97CD90, leaveFreeMovement);
        // excluded 14/12: differs in the differential check (REWRITE.md §47)
        // s5("Pes6Pad_BuildCursorRecord", 0xC76CF0, buildPadCursorRecord);
    }
}
