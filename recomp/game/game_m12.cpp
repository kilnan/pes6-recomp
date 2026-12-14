// Group m12: five medium match-overlay functions of the player AI (chase look-ahead, keeper movement dispatch,
// intercept-point tests, close-control facing, chase commitment). Overlay "game".
// Every function leaves the machine as the original does: the stack frame, the scratch registers (low halves written
// where the original writes them, upper halves untouched exactly as the original leaves them), HI/LO, FPU registers and
// the FPU condition bit, and it charges the same cycles (8 per call, 32 per taken backward branch).
// Register stores are written where the value becomes observable (before a call, at an exit); values that the
// original overwrites before anything can see them are not stored.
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

        // GPR access: low 64 bits only; the upper halves of the scratch registers are never written by these functions.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }  // sign-extended word (lw, addu, lui, ...)
            void ze(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }           // zero-extended (lhu, lbu)
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }           // doubleword (move, slt, andi, or)
            // c.lt.s / c.le.s: the FPU condition bit
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Frame: ra at sp+raOffset, then s0.. upward below it, 128 bits each (sq/lq).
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A call of a guest function through the table (site = address of the JAL) and a taken backward branch
        // (site = address of the branch, head = its target). false / true = the scheduler stopped here.
        bool callGuest(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }
#define PES6_CALL(target, site) do { if (!callGuest(g, target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { if (loopBack(g, site, head)) return Result::Resumed; } while (0)

        // Guest functions called from here (common helpers of the player AI)
        constexpr uint32_t AngleDifference = 0x9B30B0;   // (a0, a1) -> 16-bit absolute difference of two angles
        constexpr uint32_t DistanceSquared = 0x9B33A0;   // (player, x, z) -> squared distance
        constexpr uint32_t AngleToPoint = 0x9B3480;      // (player, f12 = x, f13 = z) -> angle
        constexpr uint32_t FramesToTicks = 0x2AE670;     // frames -> ticks, not a random number (GAME_AI.md, correction 6/12)
        constexpr uint32_t SquareRoot = 0x1CD9E0;        // f12 -> f0
        constexpr uint32_t ClampLookahead = 0xA1FE80;    // (a0, a1)

        constexpr uint32_t BallPointer = 0x7DFC;         // *(gp - 0x7DFC): the ball object
        // ball tables of predicted positions, one float per future step
        constexpr uint32_t BallPredX = 0x47C, BallPredY = 0x7FC, BallPredZ = 0xB7C;
        constexpr uint32_t BallSpeed = 0x50, BallDir = 0x58;

        float fromBits(uint32_t v) { return std::bit_cast<float>(v); }
        uint32_t toBits(float v) { return std::bit_cast<uint32_t>(v); }
        // lwc1 + cvt.w.s: the register ends up holding the converted integer
        float truncated(float v) { return std::bit_cast<float>(ps2::truncToInt(v)); }
        // mtc1 + cvt.s.w
        float convertedInt(int32_t v) { return float(v); }

        // 0x9B30B0 style masks: andi with 0xFFFF on a returned value
        uint64_t low16(uint64_t v) { return v & 0xFFFF; }

        // ================================================================================================
        // 0xA9C670  Pes6Player_ComputeChaseLookahead
        // How far ahead of the player the chase point is placed. Fast player and still ball: just his speed.
        // Otherwise the look-ahead is a speed-derived distance, widened when the ball is low and slow
        // (using the player's squad record for a factor) and clamped to a limit that shrinks with his level.
        // Returns the distance in v0.
        // ================================================================================================
        Result computeChaseLookahead(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t player = r.u32(a0);
            r.u64(s1, r(a0));
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);

            // A still ball and a player already running fast: the look-ahead is his own speed
            const int32_t ballSpeed = g.read<int32_t>(ball + BallSpeed);
            if (ballSpeed == 0)
            {
                const int32_t speed = g.read<int32_t>(player + 0x1C);
                r.s32(v0, speed);
                r.u64(at, speed < 4353);
                if (!r(at))
                    return frame.restoreAndReturn(0xA9C830);
            }

            // Facing against heading of the player
            r.ze(a0, g.read<uint16_t>(player + 0x26));
            r.ze(a1, g.read<uint16_t>(player + 0x28));
            r.u64(s0, 0);
            PES6_CALL(AngleDifference, 0xA9C6B0);
            r.u64(v0, low16(r(v0)));
            r.u64(at, r.s(v0) < 17);
            if (!r(at))
            {
                // Clearly turning away: a short fixed look-ahead from the current speed
                r.s32(v0, g.read<uint32_t>(player + 0x1C));
                r.s32(a1, 4352);
                r.s32(a0, r.u32(v0) + 512);
                PES6_CALL(ClampLookahead, 0xA9C808);
                return frame.restoreAndReturn(0xA9C830);
            }

            // The player's current clip: classes 36 and 37 simply add the speed
            const uint32_t clip = g.read<uint32_t>(player + 4);
            r.s32(v0, clip);
            r.ze(a0, g.read<uint16_t>(clip + 0x30));
            PES6_CALL(0xBC03A0, 0xA9C6CC);
            r.s32(v1, 37);
            bool speedClip = r(v0) == r(v1);
            if (!speedClip)
            {
                r.s32(v1, 36);
                speedClip = r(v0) == r(v1);
            }
            if (speedClip)
            {
                const uint32_t speed = g.read<uint32_t>(player + 0x1C);
                r.s32(v0, speed);
                r.s32(s0, r.u32(s0) + speed);
                PES6_BACK(0xA9C81C, 0xA9C7FC);
                r.u64(v0, r(s0));
                return frame.restoreAndReturn(0xA9C830);
            }

            // Squad record of the player (team slot, squad slot): a 6-bit class in the top of byte +0x8C
            const uint32_t teamSlot = g.read<uint8_t>(player + 0x12);
            const uint32_t squadSlot = g.read<uint8_t>(player + 0x11);
            const uint32_t record = 0x592980 + teamSlot * 105 * 256 + squadSlot * 840;
            const uint32_t classBits = g.read<uint8_t>(record + 0x8C) >> 2;
            const int32_t scaled = -48 * int32_t(classBits + 148);
            // multiply by the reciprocal 0xB30F6353 (signed) and take the high word: scaled / ~183
            const int64_t product = int64_t(int32_t(0xB30F6353u)) * int64_t(scaled);
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            const uint32_t highWord = uint32_t(product >> 32);
            const int32_t reach = int32_t(highWord + uint32_t(scaled)) >> 7;
            const int32_t bias = reach + int32_t(uint32_t(scaled) >> 31);
            r.s32(a3, teamSlot * 105);
            r.s32(a2, 0x592980);
            r.s32(v1, bias);

            // Ball height against that bias; otherwise a fast vertical ball also widens the look-ahead
            const float ballHeight = g.read<float>(ball + BallPredY);
            c->f[0] = ballHeight;
            c->f[1] = convertedInt(bias);
            uint32_t widen = 1536;
            if (!r.compare(ballHeight <= c->f[1]))
            {
                c->f[0] = truncated(g.read<float>(ball + 0x30));
                int32_t vy = std::bit_cast<int32_t>(c->f[0]);
                if (vy <= 0)
                    vy = int32_t(0u - uint32_t(vy));
                r.u64(at, vy < 3009);
                if (!r(at))
                    widen = 1024;
            }
            const uint32_t speed = g.read<uint32_t>(player + 0x1C);
            r.s32(v0, speed);
            r.s32(a1, g.read<uint32_t>(player + 0x58));
            r.s32(a0, speed + widen);
            PES6_CALL(0xA13E50, widen == 1024 ? 0xA9C7B8 : 0xA9C7D0);

            // Final clamp: limit = 5376 - 12 * level
            r.ze(a1, g.read<uint8_t>(player + 0x5C));
            r.u64(a0, r(v0));
            r.s32(v1, 5376);
            r.s32(v0, 12 * r.u32(a1));
            r.s32(a1, r.u32(v1) - r.u32(v0));
            PES6_CALL(ClampLookahead, 0xA9C7F0);
            r.u64(s0, r(v0));
            return frame.restoreAndReturn(0xA9C830);
        }

        // ================================================================================================
        // 0xC1C440  Pes6Keeper_ChooseHeadingAndDispatch
        // Picks the heading the goalkeeper moves towards (a high ball's predicted drop, or the stored
        // target), lets 0xC1C690 update the keeper, possibly switches his movement mode to 4 when he is fast and
        // far off the heading, then dispatches the locomotion (0xC20600) with a speed from the distance.
        // a0 = keeper, a1 = distance, a2 = speed/distance request.
        // ================================================================================================
        Result chooseKeeperHeadingAndDispatch(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t keeper = r.u32(a0);
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.u64(s1, r(a2));

            // Quick pick: the ball is high and slow, far from the keeper, and his team's flag matches
            auto ballFallingNearby = [&]() -> bool {
                r.s32(v0, g.read<uint32_t>(keeper + 0x114));
                r.u64(v0, r(v0) < 320);                               // sltiu
                if (r(v0))
                    return false;
                r.ze(v1, g.read<uint8_t>(keeper));
                r.ze(v0, g.read<uint8_t>(0x591E19));
                if (r(v1) != r(v0))
                    return false;
                const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
                r.s32(a0, ball);
                r.s32(v0, g.read<uint32_t>(ball + BallSpeed));
                r.u64(at, r.s(v0) < 4096);
                if (!r(at))
                    return false;
                r.s32(v1, 0xC4000000u);
                const uint32_t step = g.read<uint8_t>(0x5926DC);
                c->f[0] = fromBits(0xC4000000u);                      // -512.0f
                r.s32(v0, step * 4 + ball);
                c->f[1] = g.read<float>(r.u32(v0) + BallPredY);
                if (!r.compare(c->f[1] < c->f[0]))
                    return false;
                r.ze(s0, g.read<uint16_t>(ball + BallDir));
                return true;
            };

            // Second pick: a ball arriving fast on the keeper's side within reach (action 11 or 4), else the
            // stored target heading. Returns 0 = stored heading (no branch back), 1 = found (via 0xC1C630),
            // 2 = stop, otherwise the address of the failing branch that went back to 0xC1C4D4.
            enum : uint32_t { StoredHeading = 0, Found = 1, Stop = 2 };
            auto interceptHeading = [&]() -> uint32_t {
                r.ze(v0, g.read<uint16_t>(keeper + 0x30));
                if (r(v0) == 0)
                    return StoredHeading;
                const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
                r.s32(a1, ball);
                r.s32(v0, 11);
                r.ze(v1, g.read<uint16_t>(ball + 0x84));
                if (r(v1) != r(v0))
                {
                    r.s32(v0, 4);
                    if (r(v1) != r(v0))
                        return 0xC1C58C;
                }
                r.s32(v0, g.read<uint32_t>(ball + BallSpeed));
                r.u64(at, r.s(v0) < 12288);
                if (!r(at))
                    return 0xC1C59C;
                const int32_t slope = g.read<int16_t>(keeper + 0x14);
                r.s32(a0, slope);
                r.ze(v1, g.read<uint8_t>(0x5926FC));
                c->f[2] = convertedInt(slope);
                c->f[0] = fromBits(0xC64FE400u);
                r.s32(v0, (r.u32(v1) << 2) + ball);
                c->f[1] = ps2::mul(c->f[2], g.read<float>(r.u32(v0) + BallPredX));
                if (!r.compare(c->f[1] < c->f[0]))
                    return 0xC1C5D8;
                c->f[1] = g.read<float>(keeper + 0xE0);
                r.s32(v0, 0xC64A6400u);
                c->f[0] = fromBits(0xC64A6400u);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                if (!r.compare(c->f[1] < c->f[0]))
                    return 0xC1C5FC;
                r.ze(a0, g.read<uint16_t>(keeper + 0x2A));
                r.u64(a1, r(s2));
                if (!callGuest(g, AngleDifference, 0xC1C608))
                    return Stop;
                r.u64(v0, low16(r(v0)));
                r.u64(at, r.s(v0) < 74);
                if (!r(at))
                    return 0xC1C61C;
                r.ze(a1, g.read<uint16_t>(keeper + 0x2A));
                r.u64(a0, r(s2));
                r.s32(a2, 4096);
                if (!callGuest(g, 0x9B32D0, 0xC1C628))
                    return Stop;
                r.u64(s0, low16(r(v0)));
                return Found;
            };

            if (!ballFallingNearby())
            {
                const uint32_t outcome = interceptHeading();
                if (outcome == Stop)
                    return Result::Resumed;
                if (outcome == Found)
                    PES6_BACK(0xC1C630, 0xC1C4D8);
                else
                {
                    if (outcome != StoredHeading)
                        PES6_BACK(outcome, 0xC1C4D4);
                    r.ze(s0, g.read<uint16_t>(keeper + 0xA8));
                }
            }

            // Let the keeper logic update, then see whether a fast, far-turned keeper starts the faster mode
            r.u64(a0, r(s3));
            r.u64(a1, r(s1));
            r.u64(a2, r(s0));
            r.u64(a3, r(s2));
            PES6_CALL(0xC1C690, 0xC1C4E4);

            bool switchMode = false;
            r.ze(v1, g.read<uint16_t>(keeper + 0x3A));
            r.s32(v0, 6);
            if (r(v1) != r(v0))
            {
                r.s32(v0, g.read<uint32_t>(keeper + 0x1C));
                r.u64(at, r.s(v0) < 2049);
                if (!r(at))
                {
                    r.u64(at, r.s(s1) < 513);
                    if (!r(at))
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s2));
                        PES6_CALL(AngleDifference, 0xC1C51C);
                        r.u64(v0, low16(r(v0)));
                        r.u64(v0, r.s(v0) < 32);
                        if (!r(v0))
                        {
                            r.ze(a1, g.read<uint16_t>(keeper + 0x42));
                            r.u64(a0, r(s2));
                            PES6_CALL(AngleDifference, 0xC1C538);
                            r.u64(v0, low16(r(v0)));
                            r.u64(v0, r.s(v0) < 80);
                            if (!r(v0))
                            {
                                r.s32(v0, 4);
                                switchMode = true;
                            }
                        }
                    }
                }
            }
            if (switchMode)
                g.write<uint16_t>(keeper + 0x3A, 4);

            // Speed from the distance: 0xC1C690's request scaled by a constant, a fixed 3328 in game mode 3
            c->f[1] = float(int32_t(r.u32(s1)));
            c->f[0] = g.read<float>(0x591BEC);
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
            r.ze(v1, g.read<uint8_t>(ball + 0x70));
            r.s32(v0, 3);
            c->f[0] = truncated(ps2::mul(c->f[1], c->f[0]));
            r.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
            if (r(v1) != r(v0))
                PES6_BACK(0xC1C660, 0xC1C55C);
            else
            {
                r.s32(a3, 3328);
                PES6_BACK(0xC1C668, 0xC1C55C);
            }

            r.u64(a0, r(s3));
            r.u64(a1, r(s2));
            r.u64(a2, r(s0));
            r.u64(t0, r(s1));
            PES6_CALL(0xC20600, 0xC1C568);
            return frame.restoreAndReturn(0xC1C680);
        }

        // v0 (an unsigned word) to float the way the compiler does it: values with the top bit set are halved
        // (low bit kept), converted and doubled. Leaves v1/v0 (on that path), f0 and f12 as the original does.
        void unsignedToFloat(R5900Context *c, Regs &r)
        {
            if (int32_t(r.u32(v0)) < 0)
            {
                r.s32(v1, r.u32(v0) >> 1);
                r.u64(v0, r(v0) & 1);
                r.u64(v1, r(v1) | r(v0));
                c->f[0] = fromBits(r.u32(v1));
                c->f[12] = convertedInt(int32_t(r.u32(v1)));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            }
            else
            {
                c->f[0] = fromBits(r.u32(v0));
                c->f[12] = convertedInt(int32_t(r.u32(v0)));
            }
        }

        // The two lateral probe points of 0x9B6DA0: +-951 units sideways scaled by the player's turn (+0x14);
        // the sign follows the side of +0xE8. Sets v1, f0-f3 and the condition bit as the original does.
        // Returns the side: -1 when +0xE8 is negative, otherwise +1.
        int32_t lateralSide(Guest &g, Regs &r, uint32_t player)
        {
            auto *c = g.ctx();
            r.s32(v1, uint32_t(int32_t(g.read<int16_t>(player + 0x14))));
            c->f[1] = g.read<float>(player + 0xE8);
            c->f[0] = fromBits(0);
            c->f[2] = fromBits(0xC6526400u);
            c->f[3] = convertedInt(int32_t(r.u32(v1)));
            return r.compare(c->f[1] < c->f[0]) ? -1 : 1;
        }

        // ================================================================================================
        // 0x9B6DA0  Pes6Ai_TestInterceptPointReachable
        // a0 = player, a1 = step of the ball's predicted path. True when the predicted ball point is within
        // 1536 units, and either one lateral probe lies in the player's turning range with the other far
        // outside, or the point passes the line test 0xC6A960. Returns 0 / 1 in v0.
        // ================================================================================================
        Result testInterceptPointReachable(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5};
            if (!frame.enter())
                return Result::Declined;

            const uint32_t player = r.u32(a0);
            r.s32(s1, r.u32(a1) << 2);
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
            const uint32_t entry = ball + r.u32(s1);
            r.s32(v0, entry);

            // Distance to the predicted point
            c->f[1] = truncated(g.read<float>(entry + BallPredX));
            c->f[0] = truncated(g.read<float>(entry + BallPredZ));
            r.s32(a1, toBits(c->f[1]));
            r.s32(a2, toBits(c->f[0]));
            r.u64(s4, r(a0));
            PES6_CALL(DistanceSquared, 0x9B6DE0);
            unsignedToFloat(c, r);
            PES6_CALL(SquareRoot, 0x9B6E14);
            c->f[0] = truncated(c->f[0]);
            r.s32(s0, toBits(c->f[0]));                    // distance
            r.u64(at, r.s(s0) < 1537);
            if (!r(at))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0x9B6FCC);
            }

            // Angle to the predicted point
            r.s32(v0, ball);
            r.s32(v0, r.u32(s1) + r.u32(v0));
            c->f[12] = g.read<float>(r.u32(v0) + BallPredX);
            c->f[13] = g.read<float>(r.u32(v0) + BallPredZ);
            r.u64(a0, r(s4));
            PES6_CALL(AngleToPoint, 0x9B6E48);
            r.u64(s3, low16(r(v0)));                       // angle to the point

            // First lateral probe: angle of the point 951 units to the side
            int32_t side = lateralSide(g, r, player);
            c->f[12] = ps2::mul(c->f[2], c->f[3]);
            r.s32(v0, uint32_t(side));
            c->f[0] = fromBits(r.u32(v0));
            r.u64(a0, r(s4));
            c->f[1] = convertedInt(side);
            r.s32(v0, 0x446DC000u);
            c->f[0] = fromBits(0x446DC000u);
            c->f[13] = ps2::mul(c->f[0], c->f[1]);
            PES6_CALL(AngleToPoint, 0x9B6EA8);
            r.u64(s2, low16(r(v0)));

            // Second lateral probe: squared distance of the other side's point
            side = lateralSide(g, r, player);
            c->f[0] = truncated(ps2::mul(c->f[2], c->f[3]));
            r.s32(a1, toBits(c->f[0]));
            c->f[1] = convertedInt(side);
            c->f[0] = truncated(ps2::mul(fromBits(0x446DC000u), c->f[1]));
            r.s32(a2, toBits(c->f[0]));
            r.u64(a0, r(s4));
            PES6_CALL(DistanceSquared, 0x9B6F1C);
            unsignedToFloat(c, r);
            PES6_CALL(SquareRoot, 0x9B6F50);
            c->f[0] = truncated(c->f[0]);
            r.u64(a1, r(s2));
            r.s32(s2, toBits(c->f[0]));
            r.u64(a0, r(s3));
            PES6_CALL(AngleDifference, 0x9B6F64);
            r.u64(v0, low16(r(v0)));
            r.u64(at, r.s(v0) < 8);
            if (r(at))
            {
                r.u64(at, r.s(s2) < r.s(s0));
                if (r(at))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0x9B6FCC);
                }
            }

            // Otherwise the point must pass the line test
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.s32(v0, r.u32(s1) + r.u32(v0));
            c->f[13] = g.read<float>(r.u32(v0) + BallPredY);
            c->f[14] = g.read<float>(r.u32(v0) + BallPredZ);
            c->f[12] = g.read<float>(r.u32(v0) + BallPredX);
            PES6_CALL(0xC6A960, 0x9B6FA0);
            r.u64(v0, r(v0) != 0 ? 1 : 0);
            return frame.restoreAndReturn(0x9B6FCC);
        }

        // ================================================================================================
        // 0xA80CF0  Pes6Player_TryFaceBallDirection
        // For a moving ball and a player facing it closely enough (several heading and timing conditions on the
        // speed, level and distance), sets the player's facing request (+0x18) to 128.
        // ================================================================================================
        Result tryFaceBallDirection(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5};
            if (!frame.enter())
                return Result::Declined;
            constexpr uint32_t jr = 0xA80F50;

            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
            const int32_t ballSpeed = g.read<int32_t>(ball + BallSpeed);
            r.s32(a3, ballSpeed);
            r.u64(v1, ballSpeed < 12288);
            r.u64(s4, r(a0));
            const uint32_t player = r.u32(a0);
            if (r(v1))
                return frame.restoreAndReturn(jr);

            // FramesToTicks range: 8 plus how far the ball's speed exceeds 6400 - 12 * level (in 1/512 steps)
            r.ze(a2, g.read<uint8_t>(player + 0x5C));
            r.s32(a1, 12 * r.u32(a2));
            r.s32(v1, 6400);
            r.s32(a2, 6400 - r.u32(a1));
            r.u64(at, r.s(a2) < r.s(a3));
            r.s32(a0, 8);
            if (r(at))
            {
                const int32_t excess = int32_t(r.u32(a3) - r.u32(a2));
                r.s32(v1, uint32_t(excess));
                r.s32(v0, uint32_t(excess < 0 ? (excess + 511) >> 9 : excess >> 9));
                r.s32(a0, r.u32(a0) + r.u32(v0));
            }
            else
            {
                const int32_t speed = g.read<int32_t>(player + 0x1C);
                r.s32(a1, speed);
                r.s32(v1, r.u32(a3) + 2048);
                r.u64(at, r.s(v1) < r.s(a1));
                if (r(at))
                {
                    r.u64(v1, r.s(a1) < r.s(a2));
                    if (r(v1))
                        return frame.restoreAndReturn(jr);
                }
            }
            PES6_CALL(FramesToTicks, 0xA80D80);
            r.u64(s3, r(v0));                                    // the roll

            // Not while an action state 2 is running; the player's speed must exceed 4352 - 12 * level
            r.s32(a0, g.read<uint32_t>(player + 0x98));
            r.s32(v1, 2);
            if (r(a0) == r(v1))
                return frame.restoreAndReturn(jr);
            r.ze(a1, g.read<uint8_t>(player + 0x5C));
            r.s32(v1, 4352);
            r.s32(a2, g.read<uint32_t>(player + 0x1C));
            r.s32(a0, 12 * r.u32(a1));
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.u64(at, r.s(v1) < r.s(a2));
            if (!r(at))
                return frame.restoreAndReturn(jr);

            // Heading of the player's travel against the ball's direction must differ by 40 or more
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.ze(a1, g.read<uint16_t>(r.u32(v0) + BallDir));
            r.ze(a0, g.read<uint16_t>(player + 0x28));
            PES6_CALL(AngleDifference, 0xA80DC8);
            r.u64(v1, low16(r(v0)));
            r.u64(v1, r.s(v1) < 40);
            if (r(v1))
                return frame.restoreAndReturn(jr);

            // and the player's last pass direction (+0x10C) within 104
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.ze(a1, g.read<uint16_t>(r.u32(v0) + BallDir));
            r.ze(a0, g.read<uint16_t>(player + 0x10C));
            PES6_CALL(AngleDifference, 0xA80DE8);
            r.u64(v1, low16(r(v0)));
            r.u64(at, r.s(v1) < 105);
            if (!r(at))
                return frame.restoreAndReturn(jr);

            // Not in action states 3 or 4, and the squared distance (+0x110) below 0x64000
            r.s32(a0, g.read<uint32_t>(player + 0x98));
            r.s32(v1, 3);
            if (r(a0) == r(v1))
                return frame.restoreAndReturn(jr);
            r.s32(v1, 4);
            if (r(a0) == r(v1))
                return frame.restoreAndReturn(jr);
            r.s32(v1, g.read<uint32_t>(player + 0x110));
            r.s32(at, 0x64000);
            r.u64(at, r(v1) < r(at));
            if (!r(at))
                return frame.restoreAndReturn(jr);

            // Is the predicted ball point (step from 0x5926E8) on the same side as the ball's travel?
            r.ze(s2, g.read<uint16_t>(player + 0x28));
            r.ze(a1, g.read<uint8_t>(0x5926E8));
            r.s32(v1, 0x8001);
            r.ze(s1, g.read<uint16_t>(player + 0x10C));
            r.u64(a0, r(s4));
            r.s32(a2, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.s32(a3, r.u32(a1) << 2);
            r.s32(v0, 0x10000);
            r.s32(a1, r.u32(s1) - r.u32(s2));
            r.s32(a1, r.u32(a1) + r.u32(v0));
            r.s32(v0, r.u32(a3) + r.u32(a2));
            r.u64(a1, r(a1) & 0xFFFF);
            c->f[12] = g.read<float>(r.u32(v0) + BallPredX);
            c->f[13] = g.read<float>(r.u32(v0) + BallPredZ);
            r.u64(s0, r.s(a1) < r.s(v1));
            PES6_CALL(AngleToPoint, 0xA80E70);
            r.u64(v1, low16(r(v0)));
            r.s32(a0, 0x10000);
            r.s32(a1, r.u32(v1) - r.u32(s2));
            r.s32(a0, r.u32(a1) + r.u32(a0));
            r.s32(v1, 0x8001);
            r.u64(a0, r(a0) & 0xFFFF);
            r.u64(v1, r.s(a0) < r.s(v1));
            if (r(s0) == r(v1))
                return frame.restoreAndReturn(jr);

            // Player heading against his last direction: under 97
            r.u64(a0, r(s2));
            r.u64(a1, r(s1));
            PES6_CALL(AngleDifference, 0xA80EA0);
            r.u64(v1, low16(r(v0)));
            r.u64(at, r.s(v1) < 97);
            if (!r(at))
                return frame.restoreAndReturn(jr);

            // The last direction against the ball's direction: under 97 goes on, else also accepted when under 24
            // between the last direction and the facing (a loop back to the facing check)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.ze(a1, g.read<uint16_t>(r.u32(v0) + BallDir));
            r.ze(a0, g.read<uint16_t>(player + 0x10C));
            PES6_CALL(AngleDifference, 0xA80EC0);
            r.u64(v1, low16(r(v0)));
            r.u64(at, r.s(v1) < 97);
            if (!r(at))
            {
                r.ze(a1, g.read<uint16_t>(player + 0x26));
                r.ze(a0, g.read<uint16_t>(player + 0x10C));
                PES6_CALL(AngleDifference, 0xA80F20);
                r.u64(v1, low16(r(v0)));
                r.u64(at, r.s(v1) < 24);
                if (r(at))
                    return frame.restoreAndReturn(jr);
                PES6_BACK(0xA80F30, 0xA80ED8);
            }

            // The roll must reach the ball record's minimum (+0x6E), and the eight-way heading must be within 25
            r.s32(s0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.ze(v1, g.read<uint16_t>(r.u32(s0) + 0x6E));
            r.u64(at, r.s(s3) < r.s(v1));
            if (r(at))
                return frame.restoreAndReturn(jr);
            r.u64(a0, r(s4));
            PES6_CALL(0x99DFF0, 0xA80EEC);
            r.ze(a1, g.read<uint16_t>(r.u32(s0) + BallDir));
            r.u64(a0, r(v0));
            PES6_CALL(AngleDifference, 0xA80EF8);
            r.u64(v1, low16(r(v0)));
            r.u64(at, r.s(v1) < 25);
            if (r(at))
            {
                r.s32(v1, 128);
                g.write<uint16_t>(player + 0x18, 128);
            }
            return frame.restoreAndReturn(jr);
        }

        // ================================================================================================
        // 0xA46820  Pes6Ai_ShouldCommitToChase
        // a0 = player, a1 = ball angle error, a2 = another angle, a3 = distance, t0 = chase kind. Returns 1 when the
        // player should go on chasing (or the decision is forced), 0 when he should give the chase up.
        // ================================================================================================
        Result shouldCommitToChase(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4};
            if (!frame.enter())
                return Result::Declined;
            constexpr uint32_t jrPc = 0xA46AA8;

            // Entry: the player, three arguments and the sentinel 0x7FFF
            const uint32_t player = r.u32(a0);
            r.s32(v1, 32767);
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            r.u64(s1, r(a2));
            r.s32(v0, g.read<uint32_t>(player + 0xA0));
            r.u64(s0, r(a3));
            auto yes = [&]() { r.s32(v0, 1); return frame.restoreAndReturn(jrPc); };
            auto no = [&]() { r.s32(v0, 0); return frame.restoreAndReturn(jrPc); };

            if (r(v0) == r(v1))
                return yes();                                   // no pending order
            r.s32(v0, 7);
            if (r(t0) == r(v0))
                return yes();                                   // chase kind 7 always commits
            r.s32(v0, g.read<uint32_t>(player + 0xA8));
            if (r(v0) == r(v1))
            {
                g.write<uint32_t>(player + 0xA8, 0);
                return yes();
            }

            // Heading error of the chase (+0x90) against the minus ball-table limit
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - BallPointer);
            r.s32(v1, ball);
            c->f[0] = convertedInt(g.read<int32_t>(player + 0x90));
            c->f[1] = -g.read<float>(ball + 0x1458);
            if (!r.compare(c->f[1] <= c->f[0]))
                return no();

            // A close player (distance < 512) with the intercept angle (< 64 away) and a long enough lead commits
            r.s32(v0, g.read<uint32_t>(player + 0x114));
            r.u64(at, r(v0) < 512);
            if (r(at))
            {
                c->f[13] = g.read<float>(ball + 0x145C);
                c->f[12] = g.read<float>(ball + 0x1454);
                PES6_CALL(AngleToPoint, 0xA468A0);
                r.ze(a0, g.read<uint16_t>(player + 0x10C));
                r.u64(a1, r(v0));
                PES6_CALL(AngleDifference, 0xA468AC);
                r.u64(v0, low16(r(v0)));
                r.u64(v0, r.s(v0) < 64);
                if (!r(v0))
                {
                    r.s32(at, 0x9001);
                    r.u64(at, r.s(s0) < r.s(at));
                    if (!r(at))
                        return yes();
                }
            }

            // The ball-control state (0xA194A0) and the squad rating decide whether to fall to the tick-count test
            r.u64(a0, r(s3));
            PES6_CALL(0xA194A0, 0xA468DC);
            bool checkDeadlock = r(v0) != 0;           // 0xA46948: only the stuck test remains
            bool rollDice = false;                      // 0xA46968
            if (!checkDeadlock)
            {
                r.ze(v1, g.read<uint8_t>(player + 0x4E));
                r.ze(v0, g.read<uint8_t>(0x5926EC));
                r.u64(at, r.s(v1) < r.s(v0));
                bool distanceTests = true;
                if (r(at))
                {
                    r.u64(v0, low16(r(s2)));
                    r.u64(at, r.s(v0) < 97);
                    if (!r(at))
                    {
                        checkDeadlock = true;
                        distanceTests = false;
                    }
                }
                if (distanceTests)
                {
                    r.u64(v0, r.s(s0) < 16384);
                    if (r(v0))
                        checkDeadlock = true;
                    else
                    {
                        r.s32(v0, g.read<uint32_t>(player + 0x110));
                        r.s32(at, 0x40001);
                        r.u64(at, r(v0) < r(at));
                        if (!r(at))
                            rollDice = true;
                        else
                        {
                            r.u64(v0, low16(r(s2)));
                            r.u64(at, r.s(v0) < 65);
                            if (r(at))
                                rollDice = true;
                            else
                                checkDeadlock = true;
                        }
                    }
                }
            }
            if (checkDeadlock)
            {
                r.s32(v0, uint32_t(int32_t(g.read<int16_t>(player + 0x1CE))));
                if (r(v0) != 0)
                    rollDice = true;
                else
                {
                    r.s32(v0, uint32_t(int32_t(g.read<int16_t>(player + 0x1D0))));
                    if (r(v0) != 0)
                        rollDice = true;
                    else
                        return no();
                }
            }

            // First roll (48): a bad roll while the player's lead is still large gives the chase up
            r.s32(a0, 48);
            PES6_CALL(FramesToTicks, 0xA4696C);
            c->f[1] = convertedInt(int32_t(r.u32(v0)));
            c->f[0] = g.read<float>(0x5926D8);
            if (r.compare(c->f[0] < c->f[1]))
            {
                r.u64(v0, low16(r(s2)));
                r.u64(v0, r.s(v0) < 96);
                if (!r(v0))
                {
                    const int32_t chase = g.read<int32_t>(player + 0x90);
                    r.s32(a0, chase);
                    r.s32(v0, g.read<uint32_t>(g.read<uint32_t>(r.u32(gp) - BallPointer) + 0x7C));
                    // |chase + ball offset| against |chase - pending target|
                    r.s32(v1, r.u32(a0) + r.u32(v0));
                    if (int32_t(r.u32(v1)) <= 0)
                        r.s32(v1, 0u - r.u32(v1));
                    r.s32(v0, g.read<uint32_t>(player + 0xA0));
                    r.s32(v0, r.u32(a0) - r.u32(v0));
                    if (int32_t(r.u32(v0)) <= 0)
                        r.s32(v0, 0u - r.u32(v0));
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (!r(at))
                        return no();
                }
            }

            // Second roll: commits unless the lead rating and the distance say otherwise
            r.s32(a0, 48);
            PES6_CALL(FramesToTicks, 0xA469D8);
            c->f[1] = convertedInt(int32_t(r.u32(v0)));
            c->f[0] = g.read<float>(0x5926D8);
            if (r.compare(c->f[0] < c->f[1]))
                return yes();
            r.u64(v1, low16(r(s1)));
            r.u64(v0, r.s(v1) < 32);
            if (r(v0))
                return yes();
            r.u64(at, r.s(v1) < 97);
            if (!r(at))
                return yes();
            r.s32(v0, 0x10000);
            r.u64(v0, r.s(s0) < r.s(v0));
            if (!r(v0))
            {
                // a far player (distance 0x10000 or more) needs the angle, the tick-count test and a fast ball
                r.u64(v0, r.s(v1) < 64);
                if (r(v0))
                    return yes();
                r.ze(s0, g.read<uint8_t>(player + 0x4E));
                r.s32(a0, 40);
                PES6_CALL(FramesToTicks, 0xA46A3C);
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at))
                    return yes();
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + BallSpeed));
                r.u64(at, r.s(v0) < 6145);
                if (r(at))
                    return yes();
            }
            // Give up only when the player's rating (+0x4E) is above the table limit (ball +0x68)
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - BallPointer));
            r.ze(v1, g.read<uint8_t>(player + 0x4E));
            r.ze(v0, g.read<uint8_t>(r.u32(v0) + 0x68));
            r.u64(at, r.s(v0) < r.s(v1));
            if (!r(at))
                return yes();
            return no();
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addM12Rewrites()
    {
        auto m12 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m12", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m12("Pes6Player_ComputeChaseLookahead", 0xA9C670, computeChaseLookahead, 1u << v0);
        m12("Pes6Keeper_ChooseHeadingAndDispatch", 0xC1C440, chooseKeeperHeadingAndDispatch);
        m12("Pes6Ai_TestInterceptPointReachable", 0x9B6DA0, testInterceptPointReachable, 1u << v0);
        m12("Pes6Player_TryFaceBallDirection", 0xA80CF0, tryFaceBallDirection);
        m12("Pes6Ai_ShouldCommitToChase", 0xA46820, shouldCommitToChase, 1u << v0);
    }
}
