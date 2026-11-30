// Phase 4, second group: the match state the HUD reads (docs/GAME_HUD.md §3, docs/REWRITE.md §8). Both functions
// are in game.ovl: their rewrites are installed when the overlay is activated (Rewrite::image).
//   0x99FF80  the clock as shown: minutes and seconds from the ticks left in the half, the half (period)
//   0xC70810  the score/clock component's update, its state part: the goals of the team on the left and on the right
//             of the screen, the clock with the period's offset, copied to the HUD block 0xCCBD04..0xCCBD14; the
//             drawing that follows (digits, team badges) is handed to the original (continueInOriginal)
// Each function: what it computes, then its footprint (stack, registers as the original leaves them; REWRITE.md §1).
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        using namespace ps2;

        // the match context (GAME_INTERNALS.md §9b, GAME_HUD.md §3)
        constexpr uint32_t kTicksPerHalf = 0x00591DB8u;   // s32: ticks of one half (15000 = 5 min real time)
        constexpr uint32_t kClockScale = 0x00591DBCu;     // f32: displayed seconds per tick, times ticksPerSecond
        constexpr uint32_t kTicksPerSecond = 0x00591BE4u; // u8
        constexpr uint32_t kSide = 0x00591DCCu;           // u8: which team is on the left (swapped at half time)
        constexpr uint32_t kHalf = 0x00591DCDu;           // u8: 0, 1 halves, 2, 3 extra time
        constexpr uint32_t kTicksLeft = 0x00591E0Cu;      // s32: ticks left in the half (-1 per vblank in play)
        constexpr uint32_t kTeams = 0x00CB3300u;          // u32: pointer to the two team records (+8, 0x2F4 each)
        constexpr uint32_t kTeamStride = 0x2F4u;
        // the HUD's copy (s16 each)
        constexpr uint32_t kHudGoalsLeft = 0x00CCBD04u, kHudGoalsRight = 0x00CCBD08u;
        constexpr uint32_t kHudMinutes = 0x00CCBD0Cu, kHudSeconds = 0x00CCBD10u, kHudPeriod = 0x00CCBD14u;

        // =============================================================================================================
        // 0x99FF80 (a0 = &minutes, a1 = &seconds; returns the half): the clock as shown.
        //   shown seconds n = (u32)(clockScale * (float)(u32)(ticksPerHalf - ticksLeft)) + 1
        //   minutes = n / (60 * ticksPerSecond), seconds = (n % (60 * ticksPerSecond)) / ticksPerSecond
        // When the half's ticks are over (ticksLeft == 0) it shows the last second of the half: 44:59 / 89:59 in the
        // two halves, and :00 in extra time.
        Result matchClockShown(Guest &g)
        {
            const uint32_t minutesOut = g.reg(4), secondsOut = g.reg(5);
            const uint8_t perSecond = g.read<uint8_t>(kTicksPerSecond);
            if (!Guest::isPlainRam(minutesOut, 1) || !Guest::isPlainRam(secondsOut, 1) || perSecond == 0)
                return Result::Declined; // (a zero divisor: the original's divu result, not worth a copy)
            const int32_t ticksLeft = g.read<int32_t>(kTicksLeft);
            const uint32_t elapsedTicks = uint32_t(g.read<int32_t>(kTicksPerHalf)) - uint32_t(ticksLeft);
            const uint8_t half = g.read<uint8_t>(kHalf);
            uint8_t minutesBefore = 0;

            // (u32 -> float as the MIPS code does it: halved with a sticky bit when it does not fit an s32)
            float elapsed;
            uint32_t f0Bits;
            if (int32_t(elapsedTicks) < 0)
            {
                f0Bits = (elapsedTicks >> 1) | (elapsedTicks & 1u);
                const float h = fromInt(int32_t(f0Bits));
                elapsed = add(h, h);
            }
            else
            {
                f0Bits = elapsedTicks;
                elapsed = fromInt(int32_t(elapsedTicks));
            }
            const float shown = mul(g.read<float>(kClockScale), elapsed);
            constexpr float kTwo31 = 2147483648.0f; // (float -> u32 the same way: minus 2^31, then the top bit)
            const bool big = kTwo31 <= shown;
            const int32_t whole = truncToInt(big ? sub(shown, kTwo31) : shown);
            const uint32_t n = (big ? (uint32_t(whole) | 0x80000000u) : uint32_t(whole)) + 1u;
            const uint32_t perMinute = 60u * perSecond;
            g.write<uint8_t>(minutesOut, uint8_t(n / perMinute));
            const uint32_t inMinute = n % perMinute;
            g.write<uint8_t>(secondsOut, uint8_t(inMinute / perSecond));
            if (ticksLeft == 0 && half <= 1)
            {
                minutesBefore = g.read<uint8_t>(minutesOut);
                g.write<uint8_t>(minutesOut, uint8_t(minutesBefore - 1u));
                g.write<uint8_t>(secondsOut, 59);
            }
            else if (ticksLeft == 0 && half <= 3)
                g.write<uint8_t>(secondsOut, 0);

            // footprint: registers
            R5900Context *c = g.ctx();
            std::memcpy(&c->f[0], &whole, 4);
            c->f[1] = shown;
            c->f[2] = elapsed;
            (void)f0Bits;
            c->fcr31 = big ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); // c.le.s condition
            c->lo = uint64_t(int64_t(int32_t(inMinute / perSecond)));
            c->hi = uint64_t(int64_t(int32_t(inMinute % perSecond)));
            if (ticksLeft != 0)
            {
                SET_GPR_U64(c, 3, c->lo);
                SET_GPR_S32(c, 6, int32_t(n));
            }
            else
            {
                if (half <= 1)
                    SET_GPR_S32(c, 3, int32_t(minutesBefore) - 1);
                else
                    SET_GPR_S32(c, 3, 3);
                SET_GPR_ZE32(c, 6, half);
            }
            SET_GPR_ZE32(c, 2, half);
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0xC70810, the score/clock component's update: its state part (the goals by side of the screen, the clock with
        // the period's offset: +45 in the second half, +15 in extra time beyond what 0x99FF80 shows), then the drawing
        // calls stay in the original from 0xC708F8.
        Result scoreClockUpdate(Guest &g)
        {
            const uint32_t sp = g.sp() - 80u;
            if (!Guest::isPlainRam(sp, 80u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            // its frame: s0-s2, ra; the clock's two bytes at +78/+79
            g.write128(sp + 0, g.reg128(16));
            g.write128(sp + 16, g.reg128(17));
            g.write128(sp + 32, g.reg128(18));
            g.write64(sp + 48, g.reg64(31));

            const uint8_t side = g.read<uint8_t>(kSide), other = uint8_t(side ^ 1u);
            const uint32_t teams = g.read<uint32_t>(kTeams) + 8u;
            const int16_t goalsLeft = g.read<int16_t>(teams + kTeamStride * side);
            const int16_t goalsRight = g.read<int16_t>(teams + kTeamStride * other);
            g.write(kHudGoalsLeft, goalsLeft);
            g.write(kHudGoalsRight, goalsRight);
            g.write<uint8_t>(sp + 79, 0);
            g.write<uint8_t>(sp + 78, 0);

            // the clock, through the table (0x99FF80 may be rewritten): registers as the original has them at the call
            SET_GPR_S32(c, 2, 0x00CD0000);
            SET_GPR_S32(c, 3, goalsRight);
            SET_GPR_S32(c, 4, int32_t(sp + 79u));
            SET_GPR_S32(c, 5, int32_t(sp + 78u));
            SET_GPR_S32(c, 6, int32_t(teams + kTeamStride * other));
            SET_GPR_S32(c, 7, goalsLeft);
            SET_GPR_S32(c, 8, int32_t(teams));
            SET_GPR_S32(c, 29, int32_t(sp));
            if (!g.call(0x0099FF80u, 0x00C70894u))
                return Result::Resumed;
            const uint64_t period = g.reg64(2) & 0xFFu;
            uint8_t minutes = g.read<uint8_t>(sp + 79);
            if (period == 3)
                minutes = uint8_t(minutes + 15u); // extra time: 90 + 15 shown as 105, ...
            else if (period == 1)
                minutes = uint8_t(minutes + 45u); // second half
            g.write<uint8_t>(sp + 79, minutes);
            const uint8_t seconds = g.read<uint8_t>(sp + 78);
            g.write<int16_t>(kHudMinutes, int16_t(minutes));
            g.write<int16_t>(kHudSeconds, int16_t(seconds));
            g.write<int16_t>(kHudPeriod, int16_t(uint16_t(period)));

            // the drawing: 0xC70A50 through the table, then the original from its return
            SET_GPR_U64(c, 5, period);
            SET_GPR_ZE32(c, 4, seconds);
            SET_GPR_S32(c, 2, 0x00CD0000);
            SET_GPR_S32(c, 3, 0x00CD0000);
            if (!g.call(0x00C70A50u, 0x00C708F0u))
                return Result::Resumed;
            return g.continueInOriginal(0x00C708F8u);
        }
    }

    void addHudRewrites()
    {
        Rewrite clock{"Pes6Match_ClockShown", "hud", 0x0099FF80u, &matchClockShown, false, 64, 4, 0, 1u << 2, {}};
        clock.image = "game";
        clock.argOutBytes[0] = clock.argOutBytes[1] = 1;
        add(clock);
        Rewrite score{"Pes6Hud_ScoreClockUpdate", "hud", 0x00C70810u, &scoreClockUpdate, false, 6000, 600, 512, 0,
                      {{kHudGoalsLeft, 0x14u}}};
        score.image = "game";
        score.wholeRam = true;
        add(score);
    }
}
