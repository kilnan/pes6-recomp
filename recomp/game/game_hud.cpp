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

        // =============================================================================================================
        // The HUD functions below are long chains of calls into the HUD's element setters (PrimList elements, GAME_HUD.md
        // §8), with loops between them: they are rewritten "resumable" (REWRITE.md §2.1): every call goes through the
        // table (Guest::call) and every backward branch is a real checkpoint (Guest::backEdge), and at each of those
        // points the registers are the original's, temporaries included (the state a callee or the scheduler sees, and
        // what the original resumes with). Regs keeps that bookkeeping short: each line is one register as the
        // original leaves it (s32 = a 32-bit result sign-extended, u64 = a 64-bit result; both keep the upper 64 bits).
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            int64_t s64(int r) const { return int64_t(GPR_U64(c, r)); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // mult rd, rs, rt: HI/LO = the 64-bit product of the low words, rd = LO
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                if (rd)
                    s32(rd, uint32_t(p));
            }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, t3 = 11,
            s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20, s5 = 21, gp = 28, spr = 29, ra = 31
        };
        constexpr uint32_t kTwoBits = 0x40000000u; // 2.0f, made with lui + mtc1
        inline float bitsToFloat(uint32_t b)
        {
            float f;
            std::memcpy(&f, &b, 4);
            return f;
        }
        // a call as JAL at `site` (branch_pc as the recompiled code leaves it); false = stopped, return Resumed
#define PES6_CALL(target, site)                                                                                        \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
        // a taken backward branch at `branchPc` to the loop head `head`: a checkpoint
#define PES6_BACK(branchPc, head)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return Result::Resumed;                                                                                    \
    } while (0)

        // =============================================================================================================
        // 0xC916B0, the radar (GAME_HUD.md §9.3): the 22 players and the ball as dots on the radar, plus the 8 pad cursors.
        //   mode m = 0xCCD8B0 (the radar's corner/mirror, 0..3): in modes 2 and 3 the pitch axes are swapped (x <- z,
        //   z <- -x). Each player i (1..22): 0xC77020(i) == 1 when on the pitch, then 0xC76FA0 its position, 0xC76FF0 and
        //   0xC76F80 two words (the dot's state and the team); the ball: 0xC76E80, 0xC76E60.
        //   The radar's frame: origin (x0 + w/2, y0 + h) from the rectangle 0xCA8990 + 16m, scales sx = c*(w/2)/a,
        //   sz = d*h/b (0xCA89F0 + 8m, 0xCA8A10 + 8m).
        //   The 24 dots (stack +704, 32 bytes: x, z, w, h, state, element, team): players 0..21 with the element of the
        //   team drawn on top swapped every 16 updates (counter at gp-19152), the ball element 32; the 8 cursors (stack
        //   +128, 24 bytes) from 0xC76CF0/0xC76BC0/0xC76900/0xC76C90.
        //   Then every element: hidden (0xC897C0(e, 0) and moved to 0,0) or placed (0xC896E0 origin, 0xC89590 the dot,
        //   0xC897C0 visible unless the radar is fading, 0xC89450 the alpha (0xCCD8A4 * 0xCCD8A8) / 255).
        //   When the radar is being switched on (0xCCD8E0 bit 0) the extra points 0xC90910 are placed instead of hiding
        //   the list 0xCCD8DC (once, bit 1).
        constexpr uint32_t kRadarMode = 0x00CCD8B0u, kRadarShown = 0x00CCD8ACu, kRadarState = 0x00CCD8E0u;
        constexpr uint32_t kRadarExtraList = 0x00CCD8DCu, kRadarExtraCount = 0x00CCD8D4u, kRadarDrawn = 0x00CCD8A0u;
        constexpr uint32_t kRadarAlphaA = 0x00CCD8A4u, kRadarAlphaB = 0x00CCD8A8u, kRadarOriginDy = 0x00CCD8D0u;
        constexpr uint32_t kRadarRects = 0x00CA8990u, kRadarScaleA = 0x00CA89F0u, kRadarScaleC = 0x00CA8A10u;
        constexpr uint32_t kDotSize = 0x00CA8A40u, kBallSize = 0x00CA8A58u, kCursorSize = 0x00CA8A68u;
        constexpr uint32_t kRadarFrame = 1488u;
        Result radarUpdate(Guest &g)
        {
            const uint32_t sp = g.sp() - kRadarFrame;
            if (!Guest::isPlainRam(sp, kRadarFrame))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            auto rd32 = [&](uint32_t a) { return g.read<uint32_t>(a); };
            auto rdf = [&](uint32_t a) { return g.read<float>(a); };
            auto wr32 = [&](uint32_t a, uint32_t v) { g.write<uint32_t>(a, v); };
            auto wrf = [&](uint32_t a, float v) { g.write<float>(a, v); };

            // frame: ra, s0-s5, f20-f23
            R.s32(spr, sp);
            R.s32(v1, 0x00CD0000u);
            g.write64(sp + 112, g.reg64(ra));
            g.write128(sp + 96, g.reg128(s5));
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            wrf(sp + 12, c->f[23]);
            wrf(sp + 8, c->f[22]);
            wrf(sp + 4, c->f[21]);
            wrf(sp + 0, c->f[20]);
            const uint32_t mode = rd32(kRadarMode);
            R.s32(s5, mode);
            R.s32(v1, 0x00CD0000u);
            R.u64(v1, g.read<uint8_t>(kRadarShown));
            R.u64(a0, R(v1) & 1u);
            R.u64(v1, ((R(v1) << 61) >> 63) == 0u ? 1u : 0u);
            R.u64(v1, R(a0) & R(v1));
            auto epilogue = [&]() {
                R.u64(ra, g.read<uint64_t>(sp + 112));
                c->f[23] = rdf(sp + 12);
                SET_GPR_VEC(c, s5, g.read<__m128i>(sp + 96));
                c->f[22] = rdf(sp + 8);
                SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
                c->f[21] = rdf(sp + 4);
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
                c->f[20] = rdf(sp + 0);
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + kRadarFrame);
                c->branch_pc = 0x00C91EB4u; // (its jr ra)
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            if (R(v1) == 0u) // off, or fading out
                return epilogue();

            // ---- the 22 players and the ball: position, state and team into four arrays of 23 words
            constexpr uint32_t kX = 608, kZ = 512, kState = 416, kTeam = 320; // (stack offsets)
            R.s32(v0, mode == 3u ? 3u : mode == 2u ? 2u : 1u);
            if (mode == 0u || mode == 1u)
            {
                R.u64(s4, 0);
                R.s32(s3, sp + kZ), R.s32(s2, sp + kX), R.s32(s1, sp + kState), R.s32(s0, sp + kTeam);
                for (;;)
                {
                    R.s32(a0, R.u32(s4) + 1u);
                    PES6_CALL(0x00C77020u, 0x00C91758u); // on the pitch?
                    R.s32(v1, 1);
                    if (R(v0) != 1u)
                    {
                        wr32(R.u32(s2), 0), wr32(R.u32(s3), 0), wr32(R.u32(s1), 0), wr32(R.u32(s0), 0);
                    }
                    else
                    {
                        R.u64(a0, R(s2)), R.u64(a1, 0), R.u64(a2, R(s3));
                        PES6_CALL(0x00C76FA0u, 0x00C91774u); // position: x -> a0, z -> a2
                        PES6_CALL(0x00C76FF0u, 0x00C9177Cu);
                        wr32(R.u32(s1), R.u32(v0));
                        PES6_CALL(0x00C76F80u, 0x00C91784u);
                        wr32(R.u32(s0), R.u32(v0));
                    }
                    R.s32(s4, R.u32(s4) + 1u);
                    R.u64(v0, R.s64(s4) < 22 ? 1u : 0u);
                    R.s32(s3, R.u32(s3) + 4u), R.s32(s2, R.u32(s2) + 4u), R.s32(s1, R.u32(s1) + 4u), R.s32(s0, R.u32(s0) + 4u);
                    if (R(v0) == 0u)
                        break;
                    PES6_BACK(0x00C917BCu, 0x00C91758u);
                }
                R.s32(s0, R.u32(s4) << 2);
                R.u64(a1, 0);
                R.s32(v0, R.u32(s0) + sp);
                R.s32(a0, R.u32(v0) + kX);
                R.s32(a2, R.u32(v0) + kZ);
                PES6_CALL(0x00C76E80u, 0x00C917D4u); // the ball's position
                PES6_CALL(0x00C76E60u, 0x00C917DCu);
                R.s32(v1, R.u32(s0) + sp);
                wr32(R.u32(v1) + kState, R.u32(v0));
                wr32(R.u32(v1) + kTeam, 0);
                R.u64(a0, 0);
            }
            else if (mode == 2u || mode == 3u)
            {
                R.u64(s0, 0);
                R.s32(s4, sp + kX), R.s32(s3, sp + kZ), R.s32(s2, sp + kState), R.s32(s1, sp + kTeam);
                for (;;)
                {
                    R.s32(a0, R.u32(s0) + 1u);
                    PES6_CALL(0x00C77020u, 0x00C91808u);
                    R.s32(v1, 1);
                    if (R(v0) != 1u)
                    {
                        wr32(R.u32(s4), 0), wr32(R.u32(s3), 0), wr32(R.u32(s2), 0), wr32(R.u32(s1), 0);
                    }
                    else
                    {
                        R.u64(a0, R(s3)), R.u64(a1, 0), R.u64(a2, R(s4));
                        PES6_CALL(0x00C76FA0u, 0x00C91824u); // axes swapped: x -> the z array, z -> the x array
                        c->f[0] = neg(rdf(R.u32(s3)));        // ... and the new z mirrored
                        wrf(R.u32(s3), c->f[0]);
                        PES6_CALL(0x00C76FF0u, 0x00C91834u);
                        wr32(R.u32(s2), R.u32(v0));
                        PES6_CALL(0x00C76F80u, 0x00C9183Cu);
                        wr32(R.u32(s1), R.u32(v0));
                    }
                    R.s32(s0, R.u32(s0) + 1u);
                    R.u64(v0, R.s64(s0) < 22 ? 1u : 0u);
                    R.s32(s4, R.u32(s4) + 4u), R.s32(s3, R.u32(s3) + 4u), R.s32(s2, R.u32(s2) + 4u), R.s32(s1, R.u32(s1) + 4u);
                    if (R(v0) == 0u)
                        break;
                    PES6_BACK(0x00C91874u, 0x00C91808u);
                }
                R.s32(s1, R.u32(s0) << 2);
                R.u64(a1, 0);
                R.s32(v0, R.u32(s1) + sp);
                R.s32(s0, R.u32(v0) + kZ);
                R.s32(a2, R.u32(v0) + kX);
                R.u64(a0, R(s0));
                PES6_CALL(0x00C76E80u, 0x00C91890u);
                c->f[0] = neg(rdf(R.u32(s0)));
                wrf(R.u32(s0), c->f[0]);
                PES6_CALL(0x00C76E60u, 0x00C918A0u);
                R.s32(v1, R.u32(s1) + sp);
                wr32(R.u32(v1) + kState, R.u32(v0));
                wr32(R.u32(v1) + kTeam, 0);
                R.u64(a0, 0);
            }
            else
                R.u64(a0, 0); // (another mode: the arrays are left as they are on the stack)

            // ---- the 24 dots cleared (element -1)
            constexpr uint32_t kDots = 704, kCursors = 128;
            R.s32(a1, sp + kDots);
            R.s32(v1, 0xFFFFFFFFu);
            for (;;)
            {
                const uint32_t d = R.u32(a1);
                wr32(d + 0, 0);
                R.s32(a0, R.u32(a0) + 1u);
                wr32(d + 4, 0);
                R.u64(v0, R(a0) < 24u ? 1u : 0u);
                wr32(d + 8, 0), wr32(d + 12, 0), wr32(d + 20, R.u32(v1)), wr32(d + 24, 0), wr32(d + 28, 0);
                R.s32(a1, d + 32u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00C918E4u, 0x00C918C0u);
            }

            // ---- the radar's frame for mode m: origin and scales
            const float two = bitsToFloat(kTwoBits);
            R.s32(v0, 0x00CB0000u);
            R.s32(a0, mode << 4);
            R.s32(v0, kRadarRects + 8u);
            R.s32(v1, kRadarRects + 8u + R.u32(a0));
            c->f[1] = rdf(R.u32(v1)); // w
            R.s32(v0, kTwoBits);
            c->f[4] = two;
            R.s32(v0, 0x00CB0000u);
            c->f[3] = g.fdiv(c->f[1], c->f[4]); // w/2
            R.s32(v0, kRadarRects);
            R.s32(v0, kRadarRects + R.u32(a0));
            R.s32(v1, mode << 3);
            c->f[0] = rdf(R.u32(v0)); // x0
            R.s32(v0, 0x00CB0000u);
            R.s32(v0, kRadarRects + 12u);
            R.s32(t1, kRadarRects + 12u + R.u32(a0));
            R.s32(v0, 0x00CB0000u);
            R.s32(v0, kRadarRects + 4u);
            R.s32(t0, kRadarRects + 4u + R.u32(a0));
            c->f[0] = add(c->f[0], c->f[3]); // origin x = x0 + w/2
            R.s32(v0, 0x00CB0000u);
            R.s32(v0, kRadarScaleA);
            R.s32(a3, kRadarScaleA + R.u32(v1));
            R.s32(v0, 0x00CB0000u);
            c->f[2] = rdf(R.u32(t1)); // h
            R.s32(v0, kRadarScaleC);
            wrf(sp + 1480, c->f[0]);
            R.s32(a2, kRadarScaleC + R.u32(v1));
            c->f[0] = rdf(R.u32(a3)); // a
            R.s32(v0, 0x00CB0000u);
            c->f[2] = add(c->f[2], c->f[2]);
            R.s32(v0, kRadarScaleA + 4u);
            R.s32(a1, kRadarScaleA + 4u + R.u32(v1));
            R.s32(v0, 0x00CB0000u);
            R.s32(v0, kRadarScaleC + 4u);
            c->f[4] = g.fdiv(c->f[2], c->f[4]); // h (2h/2)
            R.s32(a0, kRadarScaleC + 4u + R.u32(v1));
            R.s32(v0, 0x00CD0000u);
            R.s32(v1, 1);
            R.u64(v0, g.read<uint8_t>(kRadarState));
            R.u64(v0, R(v0) & 1u);
            c->f[3] = g.fdiv(c->f[3], c->f[0]); // (w/2)/a
            c->f[1] = rdf(R.u32(t0));            // y0
            c->f[2] = rdf(R.u32(a2));            // c
            c->f[0] = add(c->f[1], c->f[4]);     // origin y = y0 + h
            c->f[1] = rdf(R.u32(a1));            // b
            wrf(sp + 1484, c->f[0]);
            c->f[1] = g.fdiv(c->f[4], c->f[1]); // h/b
            c->f[0] = rdf(R.u32(a0));            // d
            c->f[23] = mul(c->f[2], c->f[3]);   // sx
            c->f[22] = mul(c->f[0], c->f[1]);   // sz

            // ---- switching on: the extra points; else the extra list hidden once
            bool extraPlaced = false;
            if (R(v0) == R(v1))
            {
                R.s32(v0, 0x00CD0000u);
                R.u64(v0, g.read<uint8_t>(kRadarShown));
                R.u64(v0, R(v0) & 1u);
                if (R(v0) == R(v1))
                {
                    R.u64(a1, R(s5));
                    R.s32(a0, sp + 1480);
                    c->f[12] = c->f[23];
                    c->f[13] = c->f[22];
                    PES6_CALL(0x00C90910u, 0x00C919E8u);
                    extraPlaced = true;
                }
            }
            if (!extraPlaced)
            {
                R.s32(v0, 0x00CD0000u);
                R.s32(v0, rd32(kRadarExtraList));
                if (R(v0) != 0u)
                {
                    R.s32(v0, 0x00CD0000u);
                    R.u64(v0, g.read<uint8_t>(kRadarState));
                    R.u64(v0, (R(v0) << 62) >> 63);
                    if (R(v0) == 0u)
                    {
                        R.s32(v0, 0x00CD0000u);
                        R.s32(s0, rd32(kRadarExtraCount));
                        R.u64(s2, 0);
                        if (R.s64(s0) > 0)
                        {
                            R.u64(s1, 0);
                            for (;;)
                            {
                                R.s32(v0, 0x00CD0000u);
                                R.s32(v0, rd32(kRadarExtraList));
                                R.s32(v0, R.u32(v0) + R.u32(s1));
                                R.s32(a0, rd32(R.u32(v0)));
                                if (R(a0) != 0u)
                                {
                                    R.u64(a1, 0);
                                    PES6_CALL(0x001EF900u, 0x00C91A4Cu); // hide the element
                                }
                                R.s32(s2, R.u32(s2) + 1u);
                                R.u64(v0, R.s64(s2) < R.s64(s0) ? 1u : 0u);
                                R.s32(s1, R.u32(s1) + 4u);
                                if (R(v0) == 0u)
                                    break;
                                PES6_BACK(0x00C91A60u, 0x00C91A34u);
                            }
                        }
                        R.s32(v0, 0x00CD0000u);
                        R.u64(a1, g.read<uint8_t>(kRadarState));
                        R.s32(v1, 0xFFFFFFFDu);
                        R.u64(a0, 2);
                        R.u64(v1, R(a1) & R(v1));
                        R.s32(v0, 0x00CD0000u);
                        R.u64(v1, R(v1) | R(a0));
                        g.write<uint8_t>(kRadarState, uint8_t(R(v1)));
                    }
                }
            }

            // ---- the 22 players' dots: element (the team on top alternates every 16 updates), state, team, place
            const uint32_t counter = R.u32(gp) - 19152u;
            R.s32(v1, 0x00CB0000u);
            R.s32(v0, 0x00CB0000u);
            R.s32(a0, rd32(counter));
            c->f[5] = rdf(kDotSize);
            c->f[4] = rdf(kDotSize + 4u);
            R.u64(a2, 0);
            R.s32(t3, sp + kDots);
            R.s32(t2, sp + kTeam);
            R.s32(v1, R.u32(a0) + 1u);
            R.s32(t1, sp + kState);
            R.s32(v0, R.u32(v1) >> 4);
            wr32(counter, R.u32(v1));
            R.u64(a1, R(v0) & 1u);
            R.s32(t0, sp + kX);
            R.s32(v0, kTwoBits);
            R.s32(a3, sp + kZ);
            c->f[0] = two;
            R.s32(v1, 1);
            c->f[3] = g.fdiv(c->f[5], c->f[0]);
            c->f[1] = g.fdiv(c->f[4], c->f[0]);
            for (;;)
            {
                const uint32_t i = R.u32(a2);
                if (R(a1) != 0u)
                    R.s32(v0, i + 10u); // phase 1: dots 0..21 -> elements 10..31
                else
                {
                    R.u64(at, R.s64(a2) < 11 ? 1u : 0u); // phase 0: 0..10 -> 21..31, 11..21 -> 10..20
                    R.s32(v0, R(at) == 0u ? i - 1u : i + 21u);
                }
                const uint32_t d = R.u32(t3);
                wr32(d + 20, R.u32(v0));
                R.s32(a0, rd32(R.u32(t2)));
                R.s32(v0, rd32(R.u32(t1)));
                wr32(d + 24, R.u32(a0));
                wr32(d + 16, R.u32(v0));
                if (R(v0) == R(v1))
                {
                    c->f[2] = rdf(R.u32(t0));
                    c->f[0] = rdf(R.u32(a3));
                    c->f[2] = mul(c->f[23], c->f[2]);
                    c->f[0] = mul(c->f[22], c->f[0]);
                    c->f[2] = sub(c->f[2], c->f[3]);
                    c->f[0] = sub(c->f[0], c->f[1]);
                    wrf(d + 0, c->f[2]), wrf(d + 4, c->f[0]), wrf(d + 8, c->f[5]), wrf(d + 12, c->f[4]);
                }
                R.s32(a2, i + 1u);
                R.u64(v0, R.s64(a2) < 22 ? 1u : 0u);
                R.s32(t3, d + 32u), R.s32(t2, R.u32(t2) + 4u), R.s32(t1, R.u32(t1) + 4u), R.s32(t0, R.u32(t0) + 4u);
                R.s32(a3, R.u32(a3) + 4u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00C91B50u, 0x00C91AD8u);
            }

            // ---- the ball's dot (element 32)
            R.s32(v0, 0x00CB0000u);
            R.s32(v1, 1);
            c->f[5] = rdf(kBallSize + 4u);
            wr32(sp + 1424, 1);
            c->f[0] = rdf(sp + kX + 88u);
            R.u64(s1, 0);
            c->f[1] = rdf(sp + kZ + 88u);
            R.s32(s2, sp + kCursors);
            R.s32(v0, 0x00CB0000u);
            c->f[4] = rdf(kBallSize);
            c->f[2] = mul(c->f[0], c->f[23]);
            R.s32(v0, kTwoBits);
            c->f[3] = two;
            c->f[0] = g.fdiv(c->f[4], c->f[3]);
            R.s32(v0, 32);
            wr32(sp + 1428, 32);
            c->f[2] = sub(c->f[2], c->f[0]);
            c->f[0] = g.fdiv(c->f[5], c->f[3]);
            c->f[1] = mul(c->f[1], c->f[22]);
            c->f[0] = sub(c->f[1], c->f[0]);
            wrf(sp + 1420, c->f[5]), wrf(sp + 1416, c->f[4]), wrf(sp + 1408, c->f[2]), wrf(sp + 1412, c->f[0]);

            // ---- the 8 pad cursors: on the dot of the player they control (0xC76900 - 1)
            for (;;)
            {
                R.s32(v0, 0x00CB0000u);
                R.u64(a0, R(s1));
                c->f[21] = rdf(kCursorSize);
                R.s32(v0, 0x00CB0000u);
                c->f[20] = rdf(kCursorSize + 4u);
                const uint32_t cur = R.u32(s2);
                wr32(cur + 16, 0);
                PES6_CALL(0x00C76CF0u, 0x00C91BD0u);
                R.s32(v1, 1);
                if (R(v0) == R(v1))
                {
                    PES6_CALL(0x00C76BC0u, 0x00C91BE4u);
                    R.u64(s0, R(v0));
                    R.u64(at, R(s0) < 8u ? 1u : 0u);
                    if (R(at) != 0u)
                    {
                        PES6_CALL(0x00C76900u, 0x00C91BFCu);
                        R.s32(s3, R.u32(v0) - 1u);
                        if (R.s64(s3) < 0)
                            R.u64(s3, 0);
                        PES6_CALL(0x00C76C90u, 0x00C91C14u);
                        R.s32(v1, 1);
                        wr32(cur + 16, R.u32(v0));
                        if (R(v0) == R(v1))
                        {
                            R.s32(v0, kTwoBits);
                            R.s32(v1, R.u32(s3) << 2);
                            c->f[2] = two;
                            R.s32(v1, R.u32(v1) + sp);
                            c->f[1] = g.fdiv(c->f[21], c->f[2]);
                            c->f[3] = rdf(R.u32(v1) + kX);
                            c->f[0] = rdf(R.u32(v1) + kZ);
                            c->f[3] = mul(c->f[23], c->f[3]);
                            c->f[1] = sub(c->f[3], c->f[1]);
                            wrf(cur + 0, c->f[1]);
                            c->f[1] = mul(c->f[22], c->f[0]);
                            c->f[0] = g.fdiv(c->f[20], c->f[2]);
                            c->f[0] = sub(c->f[1], c->f[0]);
                            wrf(cur + 4, c->f[0]);
                            wrf(cur + 8, c->f[21]);
                            wrf(cur + 12, c->f[20]);
                            wr32(cur + 20, R.u32(s0));
                        }
                    }
                }
                R.s32(s1, R.u32(s1) + 1u);
                R.u64(v0, R.s64(s1) < 8 ? 1u : 0u);
                R.s32(s2, cur + 24u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00C91C78u, 0x00C91BBCu);
            }

            // ---- the cursor elements 2..9 hidden and moved to 0,0
            R.u64(s0, 0);
            R.s32(a0, 2);
            for (;;)
            {
                R.u64(a1, 0);
                PES6_CALL(0x00C897C0u, 0x00C91C88u);
                c->f[12] = 0.0f;
                R.s32(a0, R.u32(s0) + 2u);
                c->f[13] = c->f[12];
                PES6_CALL(0x00C896E0u, 0x00C91C98u);
                R.s32(s0, R.u32(s0) + 1u);
                R.u64(v0, R(s0) < 8u ? 1u : 0u);
                if (R(v0) == 0u)
                    break;
                R.s32(a0, R.u32(s0) + 2u);
                PES6_BACK(0x00C91CA8u, 0x00C91C88u);
            }

            // visible unless fading: a0 = 0/1 as the original makes it (v0, v1 on the way)
            auto visibleFlag = [&]() {
                R.s32(v0, 0x00CD0000u);
                R.u64(v0, g.read<uint8_t>(kRadarShown));
                R.u64(v1, R(v0) & 1u);
                R.u64(v0, (R(v0) << 61) >> 63);
                R.u64(v0, 0u < R(v0) ? 1u : 0u);
                R.u64(v0, R(v0) ^ 1u);
                R.u64(v0, R(v1) & R(v0));
                R.u64(a0, 0);
                if (R(v0) != 0u)
                    R.s32(a0, 1);
            };

            // ---- the cursors placed
            R.u64(s1, 0);
            R.s32(s2, sp + kCursors);
            for (;;)
            {
                R.s32(v1, 0x00CD0000u);
                R.s32(v0, 0x00CD0000u);
                R.s32(a3, rd32(kRadarAlphaB));
                R.s32(a2, rd32(kRadarAlphaA));
                const uint32_t cur = R.u32(s2);
                R.s32(a0, rd32(cur + 20));
                R.s32(v1, 0x80800000u);
                R.mult(a2, a3, a2);
                R.u64(a1, R(v1) | 0x8081u);
                R.s32(s3, R.u32(a0) + 2u);
                R.s32(v1, rd32(cur + 16));
                R.s32(v0, 1);
                R.mult(0, a1, a2);
                R.u64(a0, c->hi);
                R.s32(a1, R.u32(a2) >> 31);
                R.s32(a0, R.u32(a0) + R.u32(a2));
                R.s32(a0, uint32_t(int32_t(R.u32(a0)) >> 7));
                R.s32(s0, R.u32(a0) + R.u32(a1));
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x00CD0000u);
                    R.u64(a0, R(s3));
                    c->f[1] = rdf(sp + 1484);
                    c->f[0] = rdf(kRadarOriginDy);
                    c->f[12] = rdf(sp + 1480);
                    c->f[13] = add(c->f[1], c->f[0]);
                    PES6_CALL(0x00C896E0u, 0x00C91D14u); // the radar's origin
                    R.u64(a0, R(s3));
                    R.u64(a1, R(s2));
                    PES6_CALL(0x00C89590u, 0x00C91D20u); // the dot
                    visibleFlag();
                    R.u64(a1, R(a0) & 0xFFu);
                    R.u64(a0, R(s3));
                    PES6_CALL(0x00C897C0u, 0x00C91D5Cu);
                    R.u64(a1, R(s0) & 0xFFu);
                    R.u64(a0, R(s3));
                    PES6_CALL(0x00C89450u, 0x00C91D68u); // alpha
                }
                R.s32(s1, R.u32(s1) + 1u);
                R.u64(v0, R(s1) < 8u ? 1u : 0u);
                R.s32(s2, cur + 24u);
                if (R(v0) == 0u)
                    break;
                PES6_BACK(0x00C91D78u, 0x00C91CB8u);
            }

            // ---- the 23 dots (22 players and the ball) placed or hidden
            R.s32(v1, 0x00CD0000u);
            R.s32(v0, 0x00CD0000u);
            R.s32(a1, rd32(kRadarAlphaB));
            R.u64(s1, 0);
            R.s32(a0, rd32(kRadarAlphaA));
            R.s32(s2, sp + kDots);
            R.s32(v1, 0x80800000u);
            R.mult(a0, a1, a0);
            R.u64(v0, R(v1) | 0x8081u);
            R.mult(0, v0, a0);
            R.s32(v1, R.u32(a0) >> 31);
            R.u64(v0, c->hi);
            R.s32(v0, R.u32(v0) + R.u32(a0));
            R.s32(v0, uint32_t(int32_t(R.u32(v0)) >> 7));
            R.s32(s0, R.u32(v0) + R.u32(v1));
            for (;;)
            {
                const uint32_t d = R.u32(s2);
                R.s32(v1, rd32(d + 16));
                R.s32(v0, 1);
                R.s32(s3, rd32(d + 20));
                if (R(v1) != R(v0))
                {
                    R.u64(a0, R(s3));
                    R.u64(a1, 0);
                    PES6_CALL(0x00C897C0u, 0x00C91DD4u);
                    c->f[12] = 0.0f;
                    R.u64(a0, R(s3));
                    c->f[13] = c->f[12];
                    PES6_CALL(0x00C896E0u, 0x00C91DE4u);
                }
                else
                {
                    R.s32(v0, 0x00CD0000u);
                    R.s32(a1, rd32(kRadarDrawn));
                    c->f[1] = rdf(sp + 1484);
                    c->f[12] = rdf(sp + 1480);
                    R.s32(v1, 0x00CD0000u);
                    R.u64(a0, R(s3));
                    R.s32(v0, 0x00CD0000u);
                    c->f[0] = rdf(kRadarOriginDy);
                    c->f[13] = add(c->f[1], c->f[0]);
                    R.u64(v0, R(a1) | 8u);
                    wr32(kRadarDrawn, R.u32(v0)); // something drawn this update
                    PES6_CALL(0x00C896E0u, 0x00C91E20u);
                    R.u64(a0, R(s3));
                    R.u64(a1, R(s2));
                    PES6_CALL(0x00C89590u, 0x00C91E2Cu);
                    visibleFlag();
                    R.u64(a1, R(a0) & 0xFFu);
                    R.u64(a0, R(s3));
                    PES6_CALL(0x00C897C0u, 0x00C91E64u);
                    R.u64(a0, R(s3));
                    R.u64(a1, R(s0) & 0xFFu);
                    PES6_CALL(0x00C89450u, 0x00C91E70u);
                }
                R.s32(s1, R.u32(s1) + 1u);
                R.u64(v1, R.s64(s1) < 23 ? 1u : 0u);
                R.s32(s2, d + 32u);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x00C91E80u, 0x00C91DC0u);
            }
            return epilogue();
        }

        // =============================================================================================================
        // 0xC82DB0, the pad cursors' records (GAME_HUD.md §3, the marker over the controlled player): for each of the 8
        // pads, the record 0xCCCC30 + 44*i (passo 44) from the cursor getters (pad index in the getters' "current" slot,
        // 0xC76CF0(i) == 1 when the pad is in the match): +0 byte, +4 state (255 = off), +8, +12 bits (0: 0xC76C90,
        // 1: 0xC76C10, 2-3: 0xBBB1A0(+4) & 3, cleared when 0x591DB5 is set), +16/+20 the controlled player's node on the
        // screen (0xC76AE0; +20 scaled by 0x1E5410() * 1/(float)*(s16 *)0x3F7796), +24 the marker's element (10 or 11
        // from 0xC76950), +28 0xC76BC0, +32 the kind (0xC76850: 0, 1, 2), +36/+40 by kind. The drawing is 0xC82300.
        constexpr uint32_t kCursorRecords = 0x00CCCC30u, kCursorRecordSize = 44u;
        Result cursorRecordsUpdate(Guest &g)
        {
            const uint32_t sp = g.sp() - 64u;
            if (!Guest::isPlainRam(sp, 64u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, 0);
            R.s32(s0, 0x00CD0000u);
            g.write<float>(sp + 0, c->f[20]);
            R.s32(s0, kCursorRecords);
            for (;;)
            {
                const uint32_t rec = R.u32(s0);
                R.u64(a0, R(s1));
                PES6_CALL(0x00C76CF0u, 0x00C82DD0u); // the pad in the match?
                R.s32(v1, 1);
                if (R(v0) != R(v1))
                {
                    R.s32(v1, 255);
                    g.write<uint32_t>(rec + 4, 255);
                }
                else
                {
                    R.s32(a0, rec + 16u);
                    R.s32(a1, rec + 20u);
                    PES6_CALL(0x00C76AE0u, 0x00C82DF4u); // the node's position on the screen -> +16, +20
                    R.s32(v0, uint32_t(int32_t(g.read<int16_t>(0x003F7796u))));
                    {
                        const uint32_t bits = R.u32(v0);
                        std::memcpy(&c->f[0], &bits, 4);
                    }
                    c->f[20] = fromInt(int32_t(R.u32(v0)));
                    PES6_CALL(0x001E5410u, 0x00C82E08u);
                    c->f[1] = g.read<float>(rec + 20);
                    c->f[0] = mul(c->f[1], c->f[0]);
                    c->f[0] = g.fdiv(c->f[0], c->f[20]);
                    g.write<float>(rec + 20, c->f[0]);
                    PES6_CALL(0x00C76A40u, 0x00C82E24u);
                    g.write<uint32_t>(rec + 8, R.u32(v0));
                    PES6_CALL(0x00C76890u, 0x00C82E2Cu);
                    g.write<uint8_t>(rec + 0, uint8_t(R(v0)));
                    PES6_CALL(0x00C76B40u, 0x00C82E34u);
                    g.write<uint32_t>(rec + 4, R.u32(v0));
                    PES6_CALL(0x00C76C90u, 0x00C82E3Cu);
                    R.u64(a0, g.read<uint8_t>(rec + 12));
                    R.u64(v1, R(v0) & 1u);
                    R.s32(v0, 0xFFFFFFFEu);
                    R.u64(v0, R(a0) & R(v0));
                    R.u64(v0, R(v0) | R(v1));
                    g.write<uint8_t>(rec + 12, uint8_t(R(v0))); // bit 0
                    PES6_CALL(0x00C76C10u, 0x00C82E58u);
                    R.u64(v0, R(v0) & 1u);
                    R.u64(a0, g.read<uint8_t>(rec + 12));
                    R.s32(v1, R.u32(v0) << 1);
                    R.s32(v0, 0xFFFFFFFDu);
                    R.u64(v0, R(a0) & R(v0));
                    R.u64(v0, R(v0) | R(v1));
                    g.write<uint8_t>(rec + 12, uint8_t(R(v0))); // bit 1
                    PES6_CALL(0x00C76950u, 0x00C82E78u);
                    R.s32(v0, R(v0) == 0u ? 11u : 10u); // the marker's element
                    g.write<uint32_t>(rec + 24, R.u32(v0));
                    PES6_CALL(0x00C76BC0u, 0x00C82E8Cu);
                    g.write<uint32_t>(rec + 28, R.u32(v0));
                    R.u64(a0, R(s1));
                    PES6_CALL(0x00C76850u, 0x00C82E98u);
                    R.s32(v1, 2);
                    if (R(v0) != 2u)
                    {
                        R.s32(v1, 1);
                        if (R(v0) != 1u && R(v0) != 0u)
                            R.u64(v0, 0); // (kinds above 2 read as 0)
                    }
                    R.s32(v1, 1);
                    g.write<uint32_t>(rec + 32, R.u32(v0));
                    if (R(v0) == 1u)
                    {
                        R.s32(v0, g.read<uint32_t>(rec + 4));
                        g.write<uint32_t>(rec + 36, R.u32(v0));
                    }
                    else
                    {
                        R.s32(v1, 2);
                        if (R(v0) == 2u)
                        {
                            PES6_CALL(0x00C76A90u, 0x00C82EF0u);
                            g.write<uint32_t>(rec + 36, R.u32(v0));
                            PES6_CALL(0x00C76A40u, 0x00C82EF8u);
                            g.write<uint32_t>(rec + 40, R.u32(v0));
                        }
                        else
                        {
                            PES6_CALL(0x00C76BC0u, 0x00C82EE0u);
                            g.write<uint32_t>(rec + 36, R.u32(v0));
                        }
                    }
                    R.s32(a0, uint32_t(int32_t(g.read<int8_t>(rec + 4))));
                    PES6_CALL(0x00BBB1A0u, 0x00C82F10u);
                    R.u64(v1, R(v0) & 3u);
                    R.u64(a0, g.read<uint8_t>(rec + 12));
                    R.s32(a1, R.u32(v1) << 2);
                    R.s32(a2, 0xFFFFFFF3u);
                    R.s32(v1, 0x00590000u);
                    R.s32(v1, uint32_t(int32_t(g.read<int8_t>(0x00591DB5u))));
                    R.u64(a0, R(a0) & R(a2));
                    R.u64(a0, R(a0) | R(a1));
                    g.write<uint8_t>(rec + 12, uint8_t(R(a0))); // bits 2-3
                    if (R(v1) != 0u)
                    {
                        R.u64(a1, g.read<uint8_t>(rec + 12));
                        R.u64(v1, 0);
                        R.s32(a0, 0);
                        R.u64(v1, R(a1) & R(a2));
                        R.u64(v1, R(v1) | R(a0));
                        g.write<uint8_t>(rec + 12, uint8_t(R(v1)));
                    }
                }
                R.s32(s1, R.u32(s1) + 1u);
                R.u64(v1, R.s64(s1) < 8 ? 1u : 0u);
                R.s32(s0, rec + kCursorRecordSize);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x00C82F60u, 0x00C82DD0u);
            }
            R.u64(ra, g.read<uint64_t>(sp + 48));
            c->f[20] = g.read<float>(sp + 0);
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            R.s32(spr, sp + 64u);
            c->branch_pc = 0x00C82F78u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

#include "game_hud_marker.inc"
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
        // (whole RAM at every call: the setters it calls write the HUD's element lists, and a non-idempotent callee would
        // otherwise see the original leg's writes in the rewrite's leg)
        Rewrite radar{"Pes6Hud_RadarUpdate", "hud", 0x00C916B0u, &radarUpdate, false, 17500, 2000, 4096, 0, {}};
        radar.image = "game";
        radar.wholeRam = true;
        add(radar);
        Rewrite cursors{"Pes6Hud_CursorRecords", "hud", 0x00C82DB0u, &cursorRecordsUpdate, false, 8500, 2000, 2048, 0, {}};
        cursors.image = "game";
        cursors.wholeRam = true;
        add(cursors);
        addMarkerRewrites();
    }
}
