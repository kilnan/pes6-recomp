// Phase 4, group s4 (docs/REWRITE.md): match-overlay functions written by hand. Each keeps what the original leaves
// behind bit for bit: the result, the registers (scratch ones with their upper 64-bit halves, HI/LO, f0), the bytes
// below sp, and the emulated time (8 cycles per guest call, 32 per backward branch, at the same points).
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
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // A backward branch of the original that can stop at the scheduler's checkpoint: it is charged here and, when the
        // scheduler says stop, the original resumes at `head`.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Return to the caller, as the original's last three instructions do: ld ra from the frame, sp += 0x20, jr ra.
        Result leaveFrame(Guest &g, uint32_t frame)
        {
            auto *c = g.ctx();
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame));
            SET_GPR_S32(c, spr, int32_t(frame + 0x20));
            c->branch_pc = 0xC185CC; // the jr ra
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // cvt.w.s results are clamped to a signed 16-bit field before they are stored.
        int32_t saturateS16(int32_t v)
        {
            if (v < -32768) return -32768;
            if (v >= 32768) return 32767;
            return v;
        }

        // Return from a function with the frame of 0x30 bytes: ld ra from +10, lq s0 from +0, sp += 0x30, jr ra. The
        // result goes to v0 (0 or 1) and the FCR31 condition bit keeps the last comparison, as the original leaves it.
        Result leaveOwnHalfFrame(Guest &g, uint32_t frame, uint32_t result)
        {
            auto *c = g.ctx();
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 0x10));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 0x30));
            SET_GPR_U64(c, v0, result);
            c->branch_pc = 0x98F8C8; // the jr ra
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // The C flag of the FPU (FCR31 bit 23) after c.lt.s / c.le.s.
        void setFpuCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
        }

        // 0x98F7E0 Pes6Ai_IsPlayInOwnHalf. Is the play of the player in a0 (his object, kept in s0) on his own half of the
        // pitch, along X? The play's reference X (Pes6Ai_GetPlayReferencePoint, at frame+2C) is averaged with the half line:
        // the team's global (+10 of the pointer at gp-0x7DFC), or, in a restart (Pes6Match_IsRestartType1236), the line the
        // restart helper 0xB798F0 gives. Side 0 defends negative X: the midpoint must be below 0. Side 1 defends positive X:
        // the midpoint must be above 0. Any other side value is never in its own half.
        Result isPlayInOwnHalf(Guest &g)
        {
            constexpr uint32_t kFrameBytes = 0x30;
            constexpr uint32_t kPlayX = 0x2C;      // out of GetPlayReferencePoint
            constexpr uint32_t kLineX = 0x24;      // the half line (team global or restart helper)
            constexpr uint32_t kRestartOut = 0x20; // second out of the restart helper
            constexpr uint32_t kPlayZ = 0x28;      // out of GetPlayReferencePoint (not used here)
            constexpr uint32_t kSideByte = 0x13;   // player object: the side he defends (0 or 1)
            constexpr uint32_t kTeamLineGlobal = 0xFFFF8204; // gp-0x7DFC: pointer to the team data
            constexpr uint32_t kRestartTable = 0x591E4D;     // byte read by the restart helper

            auto *c = g.ctx();
            const uint32_t frame = g.sp() - kFrameBytes;
            if (!Guest::isPlainRam(frame, kFrameBytes)) return Result::Declined;

            // Prologue: save s0 (128 bits) and ra, s0 = the player, arguments of the reference point call.
            g.write128(frame & ~15u, g.reg128(s0));
            g.write64(frame + 0x10, g.reg64(ra));
            SET_GPR_S32(c, spr, int32_t(frame));
            SET_GPR_U64(c, s0, g.reg64(a0));
            SET_GPR_S32(c, a1, int32_t(frame + kPlayX));
            SET_GPR_S32(c, a2, int32_t(frame + kPlayZ));
            if (!g.call(0x98EAD0, 0x98F7F4)) return Result::Resumed;

            // Restart test. Its result is in v0 (the call returns through the table).
            if (!g.call(0xB79380, 0x98F7FC)) return Result::Resumed;
            uint32_t side = 0;
            if (g.reg64(v0) != 0)
            {
                // Restart: the helper computes the line into the frame (its a0/a1 point into the frame).
                SET_GPR_S32(c, v0, 0x590000);
                SET_GPR_S32(c, a0, int32_t(frame + kLineX));
                SET_GPR_ZE32(c, a2, g.read<uint8_t>(kRestartTable));
                SET_GPR_S32(c, a1, int32_t(frame + kRestartOut));
                if (!g.call(0xB798F0, 0x98F874)) return Result::Resumed;
                // the side is read again after the helper (in the delay slot of the loop branch), then the decision
                side = g.read<uint8_t>(g.reg(s0) + kSideByte);
                SET_GPR_ZE32(c, v1, side);
                PES6_BACK(0x98F87C, 0x98F81C);
            }
            else
            {
                // Not a restart: the line is the team's value at 0x10 of the pointer kept at gp-0x7DFC.
                const uint32_t teamData = g.read<uint32_t>(g.reg(gp) + kTeamLineGlobal);
                if (!Guest::isPlainRam(teamData + 0x10, 4))
                    return g.continueInOriginal(0x98F804); // the original reads it itself
                const float line = g.read<float>(teamData + 0x10);
                c->f[0] = line;
                g.write<float>(frame + kLineX, line);
                SET_GPR_S32(c, v0, int32_t(teamData));
                side = g.read<uint8_t>(g.reg(s0) + kSideByte);
                SET_GPR_ZE32(c, v1, side);
            }

            // Decision on the side. Other sides: not in their own half.
            if (side > 1) return leaveOwnHalfFrame(g, frame, 0);

            // f3 = X of the play, f2 = play X + line, f1 = midpoint (sum / 2), f0 = 0.
            const float playX = g.read<float>(frame + kPlayX);
            const float lineX = g.read<float>(frame + kLineX);
            const float sum = ps2::add(playX, lineX);
            const float midpoint = g.fdiv(sum, 2.0f);
            c->f[3] = playX;
            c->f[2] = sum;
            c->f[1] = midpoint;
            c->f[0] = 0.0f;
            SET_GPR_S32(c, v0, 0x40000000);

            if (side == 1)
            {
                // c.le.s f1, f0: midpoint <= 0 is not on the side (false), else true
                const bool notOnSide = FPU_C_OLE_S(midpoint, 0.0f);
                setFpuCondition(c, notOnSide);
                return leaveOwnHalfFrame(g, frame, notOnSide ? 0 : 1);
            }

            // side 0: c.lt.s f1, f0 (midpoint below 0 is on the side)
            const bool onSide = FPU_C_OLT_S(midpoint, 0.0f);
            setFpuCondition(c, onSide);
            if (onSide)
            {
                // bc1t back to 0x98F860 (the stop sees v0 still 0x40000000)
                PES6_BACK(0x98F8A8, 0x98F860);
                return leaveOwnHalfFrame(g, frame, 1);
            }
            // b back to 0x98F828 (the stop sees v0 = 1); the side is not 1, so the result is 0
            SET_GPR_U64(c, v0, 1);
            PES6_BACK(0x98F8B0, 0x98F828);
            return leaveOwnHalfFrame(g, frame, 0);
        }

        // 0xC18430 Pes6Match_SamplePlayerPosition. Called from the match event trackers. The match keeps a round-robin
        // cursor over the squad slots 1..22 (byte 0xCCAF40). Each call looks at the slot under the cursor: when that
        // player is on the pitch (flag at his object +2C), his packed team/slot byte and his X/Z position (signed 16-bit,
        // saturated) go into a sample in the frame and the position listeners (0xCCAF44, event code 1) are notified.
        // The cursor then moves on, from 22 back to 1. Empty slots and players off the pitch only move the cursor.
        Result samplePlayerPosition(Guest &g)
        {
            constexpr uint32_t kCursor = 0xCCAF40;       // byte: the slot the next sample reads
            constexpr uint32_t kListeners = 0xCCAF44;    // head of the position-event listener list
            constexpr uint32_t kPlayerTable = 0x58E5B0;  // one record per squad slot, 0x240 bytes each
            constexpr uint32_t kRecordBytes = 0x240;
            constexpr uint32_t kRecordObject = 0x04;     // record: pointer to the player object
            constexpr uint32_t kObjectOnPitch = 0x2C;    // player object: nonzero when on the pitch
            constexpr uint32_t kRecordSlot = 0x11;       // record: squad slot (low 5 bits)
            constexpr uint32_t kRecordTeam = 0x12;       // record: team
            constexpr uint32_t kRecordX = 0xE0;          // record: position X (float)
            constexpr uint32_t kRecordZ = 0xE8;          // record: position Z (float)
            constexpr uint32_t kFrameBytes = 0x20;
            constexpr uint32_t kSample = 0x18;           // frame: packed byte at +18, X at +1C, Z at +1E
            constexpr uint32_t kCallSite = 0xC185BC;     // jal of the listener notification
            constexpr uint32_t kCallReturn = 0xC185C4;
            constexpr uint32_t kSkipHead = 0xC1859C;     // backward target of the cursor wrap
            constexpr uint32_t kSampleEnd = 0xC185A4;    // backward target after the notification

            auto *c = g.ctx();
            const uint32_t frame = g.sp() - kFrameBytes;
            if (!Guest::isPlainRam(frame, kFrameBytes)) return Result::Declined;

            // Reads come first: a decline must leave the state untouched.
            const uint32_t cursor = g.read<uint8_t>(kCursor);
            const bool slotInRange = cursor > 0 && cursor < 23;
            const uint32_t record = kPlayerTable + kRecordBytes * cursor;
            bool onPitch = false;
            if (slotInRange)
            {
                if (!Guest::isPlainRam(record, 0xF0)) return Result::Declined;
                const uint32_t object = g.read<uint32_t>(record + kRecordObject);
                if (!Guest::isPlainRam(object + kObjectOnPitch, 1)) return Result::Declined;
                onPitch = g.read<uint8_t>(object + kObjectOnPitch) != 0;
            }

            uint8_t packed = 0;       // team in bits 5-7, squad slot in bits 0-4
            uint32_t teamShifted = 0; // the team as the packing left it in a2
            int32_t posX = 0, posZ = 0; // cvt.w.s of the position, before saturation
            if (onPitch)
            {
                const uint32_t slot = g.read<uint8_t>(record + kRecordSlot);
                const uint32_t team = g.read<uint8_t>(record + kRecordTeam);
                teamShifted = team << 5;
                packed = uint8_t(teamShifted | (slot & 0x1F));
                const uint32_t bitsX = g.read<uint32_t>(record + kRecordX);
                const uint32_t bitsZ = g.read<uint32_t>(record + kRecordZ);
                float x, z;
                std::memcpy(&x, &bitsX, sizeof x);
                std::memcpy(&z, &bitsZ, sizeof z);
                posX = ps2::truncToInt(x);
                posZ = ps2::truncToInt(z);
            }

            // The cursor moves to the next slot: 1..22, 23 wraps to 1.
            const uint32_t advanced = (cursor + 1) & 0xFF;
            const bool wrapped = advanced >= 23;
            const uint32_t next = wrapped ? 1 : advanced;

            // ---- the state changes from here on
            g.write64(frame, g.reg64(ra)); // sd ra, 0(sp)
            SET_GPR_S32(c, spr, int32_t(frame));
            if (onPitch)
            {
                g.write<uint8_t>(frame + kSample, packed);
                g.write<uint16_t>(frame + kSample + 4, uint16_t(saturateS16(posX)));
                g.write<uint16_t>(frame + kSample + 6, uint16_t(saturateS16(posZ)));
            }
            g.write<uint8_t>(kCursor, uint8_t(next));

            // Registers as the original leaves them when it reaches the cursor wrap or the call.
            SET_GPR_S32(c, v1, kCursor);
            SET_GPR_ZE32(c, t0, cursor);
            if (slotInRange)
            {
                // the division by 23 of the slot index: quotient 0, remainder the cursor
                c->lo = 0;
                c->hi = uint64_t(int64_t(int32_t(cursor)));
                SET_GPR_S32(c, a2, int32_t(kRecordBytes * cursor));
            }
            if (onPitch)
            {
                SET_GPR_S32(c, a2, int32_t(teamShifted));
                SET_GPR_S32(c, a3, int32_t(record));
                std::memcpy(&c->f[0], &posZ, sizeof posZ); // f0 holds the last conversion (Z)
            }
            else
            {
                SET_GPR_S32(c, a3, 1);
            }
            SET_GPR_U64(c, a1, onPitch ? 1 : 0);
            SET_GPR_U64(c, a0, next);
            SET_GPR_U64(c, at, wrapped ? 0 : 1);

            if (wrapped) PES6_BACK(0xC185AC, kSkipHead);
            if (!onPitch) return leaveFrame(g, frame);

            // Notify the listeners: a0 = list head, a1 = 1 (one sample), a2 = the sample in the frame.
            SET_GPR_S32(c, a0, kListeners);
            SET_GPR_S32(c, a2, int32_t(frame + kSample));
            c->branch_pc = kCallSite;
            c->in_delay_slot = false;
            if (!g.call(0xC13AB0, kCallSite)) return Result::Resumed;
            PES6_BACK(kCallReturn, kSampleEnd);
            return leaveFrame(g, frame);
        }
    }

    // Group "s4": the functions above (game_s4.cpp). Called once with the other addXRewrites (rewrite.cpp).
    void addS4Rewrites()
    {
        auto game = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s4", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        game("Pes6Match_SamplePlayerPosition", 0xC18430, samplePlayerPosition);
        game("Pes6Ai_IsPlayInOwnHalf", 0x98F7E0, isPlayInOwnHalf, 1u << v0);
    }
}
