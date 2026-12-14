// Match-overlay logic, batch m6: ball interception prediction, the fake-kick (feint) entry,
// and further AI decisions. Hex offsets throughout.
// Registers: every scratch register the original leaves is reproduced (only the low 64 bits are
// ever written by the original here; the callee-saved ones come back from the frame with lq/ld).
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

        // Frame: ra at raOffset, `saved` 128-bit registers (s0 upward) packed just below it.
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

        // The caller has already executed the delay slot of the jal / b.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // mult rs, rt (two-operand form): HI/LO only
        void multiplyHiLo(R5900Context *c, int lhs, int rhs)
        {
            const int64_t p = int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs);
            c->lo = uint64_t(int64_t(int32_t(p)));
            c->hi = uint64_t(int64_t(int32_t(p >> 32)));
        }

        // div rs, rt by a non-zero, non -1 divisor: LO = quotient, HI = remainder
        void divideBy(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        void setFloatBits(R5900Context *c, int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, sizeof(bits)); }
        uint32_t floatBits(const R5900Context *c, int f)
        {
            uint32_t bits;
            std::memcpy(&bits, &c->f[f], sizeof(bits));
            return bits;
        }

        constexpr uint32_t kAttackSide = 0x591E4C;       // byte: team currently attacking (0 = none)
        constexpr uint32_t kSideTable = 0x591E4F;        // byte pairs per team slot
        constexpr uint32_t kBallOwnerTeam = 0x591E18;    // byte: team that owns the ball, 0 = none
        constexpr uint32_t kMarkTable = 0x591F44;        // 524 bytes per team, 36 per player
        constexpr uint32_t kBallGlobal = 0x3E7574;       // Pes6Ball * (gp - 32252)

        // =============================================================================================================
        // 0xAABA00 Pes6Ball_PredictPlayerIntercept(player, ball, cacheResult)
        // Picks the player's pursuit speed (s1) and the allowance (a2) from possession, action and heading, asks
        // 0xAA9F90 to predict the meeting point, and, when asked or in action 7, stores the prediction (0xA15540).
        // =============================================================================================================
        Result predictPlayerIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kTeam = 0x0, kSlot12 = 0x12, kSlot13 = 0x13, kAction = 0x16, kAllow1C = 0x1C,
                               kAngle26 = 0x26, kAngle28 = 0x28, kMotionPtr = 0x4, kEnergy58 = 0x58, kRef10C = 0x10C;
            const uint32_t ballPtrAddr = r.u32(gp) + 0xFFFF8204u;

            r.u64(s4, r(a0)); // player
            r.u64(s3, r(a1)); // ball
            r.u64(s2, r(a2)); // cache flag
            r.u64(v1, g.read<uint8_t>(r.u32(a0) + kTeam));
            r.u64(v0, g.read<uint8_t>(kAttackSide));

            const uint32_t player = r.u32(s4);
            // Calls into 0x9B30B0 (angle difference): the lambda only sets the argument registers before the call.
            if (r(v1) == r(v0))
            {
                // The player's team is the attacking side: fixed speed and the stored allowance.
                r.u64(v1, g.read<uint8_t>(player + kAction));
                r.s32(v0, 2);
                if (r(v1) != r(v0))
                {
                    r.s32(a2, g.read<uint32_t>(player + kAllow1C));
                    r.s32(s1, 0xA0);
                }
                else
                {
                    r.s32(a2, g.read<uint32_t>(player + kEnergy58));
                    r.s32(s1, 0x100);
                }
            }
            else
            {
                if (r(v0) == 0)
                {
                    // No side is attacking: the heading difference to the ball sets the speed (0xAABBAC).
                    r.s32(v0, g.read<uint32_t>(ballPtrAddr));
                    r.u64(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
                    r.u64(a0, g.read<uint16_t>(player + kAngle28));
                    PES6_CALL(0x9B30B0, 0xAABBB0);
                    r.u64(v1, g.read<uint8_t>(player + kAction));
                    r.u64(a0, r(v0) & 0xFFFF);
                    r.s32(v0, 157);
                    bool fullSpeed = false;
                    if (r(v1) == r(v0))
                    {
                        // Action 157 on the team that owns the ball: close angles run flat out.
                        r.s32(v0, 0x590000);
                        r.u64(v1, g.read<uint8_t>(player + kTeam));
                        r.u64(v0, g.read<uint8_t>(0x591E19));
                        if (r(v1) == r(v0))
                        {
                            r.u64(v0, r(a0) & 0xFFFF);
                            r.u64(at, r.s(v0) < 33);
                            fullSpeed = r(at) != 0;
                        }
                    }
                    if (fullSpeed)
                        r.s32(s1, 0x100);
                    else
                    {
                        r.u64(v0, r(a0) & 0xFFFF);
                        r.u64(v0, r.s(v0) < 96);
                        if (r(v0))
                        {
                            // Speed falls linearly with the angle difference from 0x9B3070.
                            r.s32(a1, 64);
                            PES6_CALL(0x9B3070, 0xAABC1C);
                            r.u64(v1, r(v0) & 0xFFFF);
                            r.s32(v0, 64);
                            r.s32(v0, r.u32(v0) - r.u32(v1));
                            r.s32(v0, r.u32(v0) << 1);
                            r.s32(s1, r.u32(v0) + 64);
                            PES6_BACK(0xAABC34, 0xAABC14); // jumps back to the loop-closing branch itself
                        }
                        else
                            r.s32(s1, 64);
                    }
                    r.u64(v1, g.read<uint8_t>(player + kSlot13)); // delay slot of the jump back
                    PES6_BACK(0xAABC14, 0xAABA6C);
                }
                else
                {
                    r.s32(s1, 0x20);
                    r.u64(v1, g.read<uint8_t>(player + kSlot13));
                }

                // 0xAABA6C: has this player's side-table entry already been marked for this team?
                r.s32(v0, kSideTable);
                r.u64(a0, g.read<uint8_t>(player + kTeam));
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(a0) == r(v0))
                {
                    // Mark the (team, player) cell in the 0x591F44 table with 2, using the byte from 0xAFBAB0.
                    r.s32(s0, 2);
                    PES6_CALL(0xAFBAB0, 0xAABC3C);
                    r.u64(v1, g.read<uint8_t>(player));
                    r.u64(a1, r(v0) & 0xFF);
                    r.u64(a0, g.read<uint8_t>(player + kSlot12));
                    r.s32(v0, kMarkTable);
                    r.s32(a2, r.u32(v1) - r.u32(a1));
                    r.s32(v1, r.u32(a0) << 5);
                    r.s32(a1, r.u32(a2) << 3);
                    r.s32(a0, r.u32(v1) + r.u32(a0));
                    r.s32(a1, r.u32(a1) + r.u32(a2));
                    r.s32(v1, r.u32(a0) << 2);
                    r.s32(a1, r.u32(a1) << 2);
                    r.s32(v1, r.u32(v1) - r.u32(a0));
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, r.u32(a1) + r.u32(v0));
                    g.write<uint8_t>(r.u32(v0), uint8_t(r(s0)));
                    PES6_BACK(0xAABC84, 0xAABA8C);
                }

                // 0xAABA8C: the allowance (a2) and pursuit speed (s1) by motion class.
                r.s32(v1, g.read<uint32_t>(player + kMotionPtr));
                r.s32(v0, 0x394);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + 0x30));
                if (r(v1) == r(v0))
                {
                    // Motion 0x394: stationary, long allowance
                    r.u64(s1, 0);
                    r.s32(a2, 0x400);
                }
                else
                {
                    r.u64(v1, g.read<uint8_t>(player + kAction));
                    r.s32(v0, 0x10);
                    enum class Path { Heading, ByAngle, Predict } path;
                    if (r(v1) == r(v0))
                    {
                        r.u64(a0, g.read<uint16_t>(player + kAngle28));
                        path = Path::Heading;
                    }
                    else
                    {
                        r.s32(v0, 7);
                        if (r(v1) == r(v0))
                        {
                            r.s32(v0, g.read<uint32_t>(ballPtrAddr));
                            path = Path::ByAngle;
                        }
                        else
                        {
                            r.u64(a0, r(s4));
                            path = Path::Predict;
                        }
                    }
                    if (path == Path::ByAngle)
                    {
                        // Action 7: allowance falls with the heading difference to the ball.
                        r.u64(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
                        r.u64(a0, g.read<uint16_t>(player + kAngle28));
                        PES6_CALL(0x9B30B0, 0xAABAD4);
                        r.u64(v1, r(v0) & 0xFFFF);
                        r.s32(v0, 0x1B00);
                        r.s32(v1, r.u32(v1) << 2);
                        r.s32(a2, r.u32(v0) - r.u32(v1));
                    }
                    else
                    {
                        bool predict = true;
                        if (path == Path::Heading)
                        {
                            // Action 0x10: heading difference to the reference angle.
                            r.u64(a1, g.read<uint16_t>(player + kRef10C));
                            PES6_CALL(0x9B30B0, 0xAABAF0);
                            r.u64(v0, r(v0) & 0xFFFF);
                            r.u64(v0, r.s(v0) < 0x10);
                            if (!r(v0))
                            {
                                r.u64(a0, g.read<uint16_t>(player + kAngle28));
                                r.u64(a1, g.read<uint16_t>(player + kRef10C));
                                r.s32(s1, 0x10);
                                PES6_CALL(0x9B30B0, 0xAABB10);
                                r.u64(v1, r(v0) & 0xFFFF);
                                r.s32(v0, 0x1100);
                                r.s32(v1, r.u32(v1) << 3);
                                r.s32(a2, r.u32(v0) - r.u32(v1));
                                predict = false;
                            }
                            else
                                r.u64(a0, r(s4));
                        }
                        if (predict)
                        {
                            // 0xAABB30: 0x9975E0 says whether the player is the kick-off taker; if so the allowance
                            // is 97% of +58, else it comes from the heading to the target angle.
                            PES6_CALL(0x9975E0, 0xAABB30);
                            if (r(v0) == 0)
                            {
                                r.u64(a0, g.read<uint16_t>(player + kAngle26));
                                r.u64(a1, g.read<uint16_t>(player + kRef10C));
                                r.s32(s1, 0x10);
                                PES6_CALL(0x9B30B0, 0xAABC90);
                                r.u64(v1, r(v0) & 0xFFFF);
                                r.s32(v0, 0x1100);
                                r.s32(v1, r.u32(v1) << 3);
                                r.s32(a2, r.u32(v0) - r.u32(v1));
                                PES6_BACK(0xAABCA4, 0xAABB74); // back up to the prediction call
                            }
                            else
                            {
                                r.s32(a0, g.read<uint32_t>(player + kEnergy58));
                                r.s32(v0, 0x51EB851F);
                                r.s32(v1, r.u32(a0) << 1);
                                r.s32(v1, r.u32(v1) + r.u32(a0));
                                r.s32(v1, r.u32(v1) << 5);
                                r.s32(v1, r.u32(v1) + r.u32(a0));
                                multiplyHiLo(c, v0, v1);
                                r.s32(v1, r.u32(v1) >> 31);
                                r.u64(v0, c->hi);
                                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 5));
                                r.s32(a2, r.u32(v0) + r.u32(v1));
                            }
                        }
                    }
                }
            }

            // 0xAABB74: predict the interception point.
            r.u64(t0, r(s1));
            r.u64(t1, r(s3));
            r.u64(a0, r(s4));
            r.u64(a1, r(s4));
            r.u64(a3, 0);
            PES6_CALL(0xAA9F90, 0xAABB84);
            bool store = r(s2) != 0;
            if (!store)
            {
                r.u64(a0, g.read<uint8_t>(player + kAction));
                r.s32(v1, 7);
                store = r(a0) == r(v1);
            }
            if (store)
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s4));
                PES6_CALL(0xA15540, 0xAABCB0);
                PES6_BACK(0xAABCB8, 0xAABBA4);
            }
            return frame.restoreAndReturn(0xAABCD4);
        }

        // =============================================================================================================
        // 0xA42380 Pes6Player_TryStartKickFeint(player)
        // Decodes the input flags (+9C, +B0) and enters the fake-kick action class 64 with the variant of the first
        // matching input; the team that owns the ball gives it up (0x591E18 cleared, ball state set to 1).
        // Returns 1 when a feint started (or one of the helper tests consumed the input), 0 when nothing matched.
        // =============================================================================================================
        Result tryStartKickFeint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kTeam = 0x00, kActionClass = 0x16, kActionStep = 0x18, kBlendLo = 0x26, kTarget = 0x2C,
                               kMotionPtr = 0x04, kFeintVariant = 0x4A, kFeintPhase = 0x4D, kFeintFlagA = 0x4F,
                               kFeintFlagB = 0x50, kInput = 0x9C, kInput2 = 0xB0, kFeintClass = 0x40;
            constexpr uint32_t kBallActionByte = 0x62;
            const uint32_t player = g.reg(a0);
            const uint32_t ballPtrAddr = r.u32(gp) + 0xFFFF8204u;
            r.u64(s0, r(a0));
            r.s32(v1, g.read<uint32_t>(player + kInput));
            const uint32_t flags = r.u32(v1);

            // The common exit of a started feint: the action class goes to 64, the step to 0, the phase to 0, v0 = 1.
            auto startedTail = [&](uint8_t variant) {
                g.write<uint8_t>(player + kFeintVariant, variant);
                g.write<uint8_t>(player + kActionClass, kFeintClass);
                g.write<uint16_t>(player + kActionStep, 0);
                g.write<uint8_t>(player + kFeintPhase, 0);
            };
            // The team that owns the ball gives it up before the feint starts (0xA42468 and its twins): returns
            // true when the ball was released here (the original then jumps back over the same store sequence).
            auto ownerReleases = [&]() {
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(player + kTeam));
                r.u64(v0, g.read<uint8_t>(kBallOwnerTeam));
                return r(v1) == r(v0);
            };
            auto releaseBall = [&]() {
                r.s32(v0, 0x590000);
                r.s32(v1, 1);
                g.write<uint8_t>(kBallOwnerTeam, 0);
                r.s32(v0, g.read<uint32_t>(ballPtrAddr));
                g.write<uint8_t>(r.u32(v0) + kBallActionByte, uint8_t(r(v1)));
            };
            // The three-store start sequence with variant in v0, 0x40 in v1.
            auto startWithV0V1 = [&](uint32_t variant) {
                r.s32(v0, variant);
                r.s32(v1, kFeintClass);
                startedTail(uint8_t(variant));
                r.s32(v0, 1);
            };

            r.u64(v0, flags & 0x80);
            if (r(v0))
            {
                // Input 0x80: variant 4.
                startWithV0V1(4);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags & 0x10);
            if (r(v0))
            {
                // Input 0x10: variant 3.
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA42478, 0xA42448);
                }
                startWithV0V1(3);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags & 0x2);
            if (r(v0))
            {
                // Input 0x2: needs both bits 0x200 and 0x800 of the second input word, else nothing happens.
                r.s32(v1, g.read<uint32_t>(player + kInput2));
                r.s32(v0, 0xA00);
                r.u64(v1, r(v1) & 0xA00);
                if (r(v1) == r(v0))
                {
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(0xA426C8);
                }
                r.s32(a0, player);
                PES6_CALL(0xA426D0, 0xA42498);
                if (r(v0))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xA426C8);
                }
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA424E8, 0xA424BC);
                }
                // Variant 0, class 64, no ownership change: v0 holds 0x40, then 1.
                g.write<uint8_t>(player + kFeintVariant, 0);
                r.s32(v0, kFeintClass);
                g.write<uint8_t>(player + kActionClass, uint8_t(r(v0)));
                g.write<uint16_t>(player + kActionStep, 0);
                r.s32(v0, 1);
                g.write<uint8_t>(player + kFeintPhase, 0);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags & 0x200);
            if (r(v0))
            {
                // Input 0x200: variant with a blend (0xA424F0): turn the motion at +4 to motion 0x238 via 0x209A00
                // and set the blend sign from the angle difference, then the class 64 / step 7.
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA42574, 0xA42504);
                }
                r.s32(a0, g.read<uint32_t>(player + kMotionPtr));
                r.s32(a1, 0x238);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xA4250C);
                r.u64(a3, g.read<uint16_t>(player + kTarget));
                r.s32(a0, 0x10000);
                r.u64(a2, g.read<uint16_t>(player + kBlendLo));
                r.s32(v1, 0x8001);
                r.s32(v0, g.read<uint32_t>(player + kMotionPtr));
                r.s32(a2, r.u32(a3) - r.u32(a2));
                r.s32(a0, r.u32(a2) + r.u32(a0));
                r.u64(a0, r(a0) & 0xFFFF);
                r.u64(v1, r.s(a0) < r.s(v1));
                g.write<uint8_t>(r.u32(v0) + 0x2D, uint8_t(r(v1)));
                r.s32(a0, g.read<uint32_t>(player + kMotionPtr));
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xA42540);
                r.s32(v0, kFeintClass);
                r.s32(v1, 7);
                g.write<uint8_t>(player + kActionClass, uint8_t(r(v0)));
                g.write<uint16_t>(player + kActionStep, uint16_t(r(v1)));
                r.s32(v0, 1);
                g.write<uint8_t>(player + kFeintPhase, 0);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags & 0x400);
            if (r(v0))
            {
                r.u64(a1, 0);
                r.s32(a2, 1);
                PES6_CALL(0xAB98A0, 0xA4257C);
                if (r(v0) == 0)
                {
                    // The helper declined: re-read the flags and go on with the remaining inputs.
                    PES6_BACK(0xA42584, 0xA423CC);
                }
                else
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xA426C8);
                }
            }

            // 0xA423CC: the second half, on the freshly read flags.
            r.s32(v1, g.read<uint32_t>(player + kInput));
            const uint32_t flags2 = r.u32(v1);
            r.u64(v0, flags2 & 0x100);
            if (r(v0))
            {
                // Input 0x100: variant 5.
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA425D8, 0xA425A8);
                }
                startWithV0V1(5);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags2 & 0x8);
            if (r(v0))
            {
                // Input 0x8: the helper 0xA426D0 may consume it; else variant 2.
                r.s32(a0, player);
                PES6_CALL(0xA426D0, 0xA425E0);
                if (r(v0))
                {
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xA426C8);
                }
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA42634, 0xA42604);
                }
                startWithV0V1(2);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags2 & 0x4);
            if (r(v0))
            {
                // Input 0x4: copy the angle at +26 to the target +2C and enter class 0x12.
                if (ownerReleases())
                {
                    releaseBall();
                    PES6_BACK(0xA4267C, 0xA42650);
                }
                r.u64(a0, g.read<uint16_t>(player + kBlendLo));
                r.s32(v1, 0x12);
                r.s32(v0, 1);
                g.write<uint16_t>(player + kTarget, uint16_t(r(a0)));
                g.write<uint8_t>(player + kActionClass, uint8_t(r(v1)));
                g.write<uint16_t>(player + kActionStep, 0);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags2 & 0x20);
            if (r(v0))
            {
                // Input 0x20: variant 1, both feint flags cleared.
                r.s32(v0, 1);
                r.s32(v1, kFeintClass);
                g.write<uint8_t>(player + kFeintVariant, uint8_t(r(v0)));
                g.write<uint8_t>(player + kFeintFlagB, 0);
                g.write<uint8_t>(player + kFeintPhase, 0);
                g.write<uint8_t>(player + kFeintFlagA, 0);
                g.write<uint8_t>(player + kActionClass, uint8_t(r(v1)));
                g.write<uint16_t>(player + kActionStep, 0);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, flags2 & 0x40);
            if (r(v0))
            {
                // Input 0x40: variant 1 and flag A set.
                r.s32(v0, 1);
                r.s32(v1, kFeintClass);
                g.write<uint8_t>(player + kFeintVariant, uint8_t(r(v0)));
                g.write<uint8_t>(player + kFeintFlagB, 0);
                g.write<uint8_t>(player + kFeintPhase, 0);
                g.write<uint8_t>(player + kFeintFlagA, uint8_t(r(v0)));
                g.write<uint8_t>(player + kActionClass, uint8_t(r(v1)));
                g.write<uint16_t>(player + kActionStep, 0);
                return frame.restoreAndReturn(0xA426C8);
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0xA426C8);
        }

        // =============================================================================================================
        // 0x986DE0 Pes6Ai_RankBallInterceptors(side, excluded, arg)
        // For the eligible players of one side, predicts the ball meeting point (0xAA9F90) and keeps the two best by
        // score = (meeting step << 16) + distance (lower is better) in the pair at 0x591E53/54 + 2*side; the previous
        // pair (0x591E4F/50) is copied there first. Returns 0 when nobody qualified, else 1.
        // =============================================================================================================
        Result rankBallInterceptors(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 192, 144, 9};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kPlayers = 0x58E5B0, kPlayerSize = 0x240, kPairPrev = 0x591E4F, kPairBest = 0x591E53,
                               kMode = 0x591C09, kPlayerTeam = 0x0, kPlayerAction = 0x16, kPlayerMotion = 0x4,
                               kLimitSlot = 0xA0, kArgSlot = 0xBC, kBallStep = 0x68, kBallX = 0x1454, kBallZ = 0x145C;
            const uint32_t ballPtrAddr = r.u32(gp) + 0xFFFF8204u;
            const uint32_t sp = g.sp();

            r.u64(s5, r(a0)); // side selector (low byte)
            r.u64(s4, r(a1)); // count / excluded index
            g.write<uint32_t>(sp + kArgSlot, r.u32(a2));
            r.u64(v0, r(s5) & 0xFF);

            // First candidate record: slot 13 for side 1, slot 2 for side 0, wrapped through the roster (mod 23).
            r.s32(a0, r.u32(v0) ? 13 : 2);
            r.s32(v0, 255);
            r.s32(v1, r.u32(a0) - r.u32(s4));
            if (r(v1) == r(v0))
                r.s32(a0, 1);
            else
            {
                r.s32(v0, 23);
                divideBy(c, int32_t(r.u32(s4)), 23);
                r.u64(v0, c->hi);
                r.s32(a0, r.u32(a0) - r.u32(v0));
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) + uint32_t(-6736));
            r.s32(v1, r.u32(v1) << 6);
            r.s32(s2, r.u32(v0) + r.u32(v1)); // the record being examined

            // The pair of best players of this side: copy the previous pair over the working pair.
            r.u64(v0, r(s5) & 0xFF);
            r.s32(s1, r.u32(v0) << 1);
            r.s32(v1, kPairPrev + r.u32(s1));
            r.s32(v0, kPairBest);
            r.u64(a3, g.read<uint8_t>(r.u32(v1)));
            r.s32(a2, r.u32(v0) + r.u32(s1));
            g.write<uint32_t>(sp + kLimitSlot, 0);
            r.s32(v0, kPairPrev + 1);
            r.s32(a1, r.u32(v0) + r.u32(s1));
            r.s32(v0, kPairBest + 1);
            g.write<uint8_t>(r.u32(a2), uint8_t(r(a3)));
            r.s32(a0, r.u32(v0) + r.u32(s1));
            r.u64(a1, g.read<uint8_t>(r.u32(a1)));
            r.s32(v0, 0x7FFF0000);
            r.u64(s6, r(v0) | 0xFFFF); // second-best score
            r.u64(s3, r(s6));          // best score
            r.u64(v1, g.read<uint8_t>(kMode));
            r.s32(v0, 5);
            g.write<uint8_t>(r.u32(a0), uint8_t(r(a1)));

            if (r(v1) == r(v0))
            {
                // Mode 5: count how many of the team's players are unavailable (no action, or no motion owner),
                // and raise the limit flag when that is below the allowance.
                r.u64(s0, g.read<uint8_t>(r.u32(s2) + kPlayerTeam));
                r.u64(a0, r(s0));
                PES6_CALL(0xAFBAB0, 0x986F08);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 11);
                r.s32(v1, r.u32(s0) - r.u32(v1));
                r.s32(a2, r.u32(v0) - r.u32(v1));
                r.u64(v0, r(s4) & 0xFF);
                r.u64(v0, r(v0) != 0);
                r.u64(t1, r(v0) ^ 1);
                r.u64(at, r.s(t1) < r.s(a2));
                r.u64(t0, 0);
                if (r(at))
                {
                    r.s32(v0, 0x590000);
                    r.s32(a3, r.u32(s0) + r.u32(t1));
                    r.s32(v1, 1);
                    r.s32(a0, 23);
                    r.s32(v0, kPlayers);
                    r.s32(a1, 255);
                    for (;;)
                    {
                        // roster index of the teammate, 1 when the running index hits 255
                        auto rosterIndex = [&](uint32_t probe) {
                            if (probe == r.u32(a1)) // 255
                                r.u64(t3, r(v1));
                            else
                            {
                                divideBy(c, int32_t(r.u32(t1)), 23);
                                r.u64(t2, c->hi);
                                r.s32(t3, r.u32(s0) + r.u32(t2));
                            }
                        };
                        auto recordOf = [&]() {
                            r.s32(t2, r.u32(t3) << 3);
                            r.s32(t2, r.u32(t2) + r.u32(t3));
                            r.s32(t2, r.u32(t2) << 6);
                            r.s32(t2, r.u32(v0) + r.u32(t2));
                        };
                        rosterIndex(r.u32(a3));
                        recordOf();
                        r.u64(t2, g.read<uint8_t>(r.u32(t2) + kPlayerAction));
                        bool counted = r(t2) == r(a1); // action 255: counts
                        if (!counted)
                        {
                            r.s32(t2, r.u32(s0) + r.u32(t1));
                            rosterIndex(r.u32(t2));
                            recordOf();
                            r.s32(t2, g.read<uint32_t>(r.u32(t2) + kPlayerMotion));
                            r.u64(t2, g.read<uint8_t>(r.u32(t2) + 0x2C));
                            counted = r(t2) == 0;
                        }
                        if (counted)
                            r.s32(t0, r.u32(t0) + 1);
                        r.s32(t1, r.u32(t1) + 1);
                        r.u64(t2, r.s(t1) < r.s(a2));
                        r.s32(a3, r.u32(a3) + 1); // delay slot of the loop branch
                        if (!r(t2)) break;
                        PES6_BACK(0x986FC4, 0x986F50);
                    }
                }
                r.s32(v0, r.u32(s4) + 9);
                r.u64(v0, r(v0) & 0xFF);
                r.s32(v0, r.u32(v0) + 1);
                r.u64(at, r.s(t0) < r.s(v0));
                if (r(at))
                {
                    r.s32(v0, 1);
                    g.write<uint32_t>(sp + kLimitSlot, r.u32(v0));
                }
            }

            r.s32(v0, r.u32(s4) + 10);
            r.u64(at, 0 < r.s(v0));
            r.u64(s7, 0);
            if (r(at))
            {
                r.s32(v0, 0x591E00);
                r.s32(v0, r.u32(v0) + r.u32(s1));
                r.s32(s1, r.u32(v0) + 0x53); // &best.id
                r.s32(s8, r.u32(v0) + 0x54); // &second.id
                for (;;)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9975E0, 0x987010);
                    do
                    {
                        if (r(v0) == 0) break;
                        r.s32(v0, 0x590000);
                        r.s32(v1, 3);
                        r.u64(v0, g.read<uint8_t>(0x591F24));
                        if (r(v0) == r(v1))
                        {
                            r.s32(v0, 0x590000);
                            r.u64(v1, g.read<uint8_t>(r.u32(s2) + kPlayerTeam));
                            r.u64(v0, g.read<uint8_t>(0x591E4E));
                            if (r(v1) == r(v0)) break;
                        }
                        r.u64(v1, g.read<uint8_t>(r.u32(s2) + kPlayerAction));
                        r.s32(v0, 255);
                        if (r(v1) == r(v0))
                        {
                            r.s32(v0, g.read<uint32_t>(sp + kLimitSlot));
                            if (r(v0)) break;
                        }
                        else
                        {
                            r.s32(v0, 9);
                            if (r(v1) == r(v0)) break;
                            r.s32(v0, 26);
                            if (r(v1) == r(v0)) break;
                            r.s32(v0, 53);
                            if (r(v1) == r(v0)) break;
                        }

                        // Time allowance (a2), margin (t0) and the ball-meeting prediction for this player.
                        PES6_CALL(0xA07B40, 0x98708C);
                        r.s32(a2, 7168);
                        r.s32(v1, 4352);
                        if (r(v0) == 0) r.u64(a2, r(v1));
                        r.s32(v0, g.read<uint32_t>(sp + kArgSlot));
                        r.s32(v1, 36);
                        r.s32(t0, r(v0) != r(v1) ? 128 : 640);
                        r.s32(a3, g.read<uint32_t>(sp + kArgSlot));
                        r.u64(a0, r(s2));
                        r.u64(a1, r(s2));
                        r.s32(t1, uint32_t(-576));
                        PES6_CALL(0xAA9F90, 0x9870C0);

                        // Distance from the player to the predicted point, via 0x9B33A0 and a square root.
                        r.s32(v0, g.read<uint32_t>(ballPtrAddr));
                        c->f[1] = g.read<float>(r.u32(v0) + kBallX);
                        c->f[0] = g.read<float>(r.u32(v0) + kBallZ);
                        setFloatBits(c, 1, uint32_t(FPU_CVT_W_S(c->f[1])));
                        setFloatBits(c, 0, uint32_t(FPU_CVT_W_S(c->f[0])));
                        r.s32(a1, floatBits(c, 1));
                        r.s32(a2, floatBits(c, 0));
                        r.u64(a0, r(s2));
                        PES6_CALL(0x9B33A0, 0x9870E4);
                        if (int32_t(r.u32(v0)) < 0)
                        {
                            // unsigned conversion: halve, keep the low bit, convert, double
                            r.s32(v1, r.u32(v0) >> 1);
                            r.u64(v0, r(v0) & 1);
                            r.u64(v1, r(v1) | r(v0));
                            setFloatBits(c, 0, r.u32(v1));
                            c->f[12] = FPU_CVT_S_W(int32_t(floatBits(c, 0)));
                            c->f[12] = FPU_ADD_S(c->f[12], c->f[12]);
                        }
                        else
                        {
                            setFloatBits(c, 0, r.u32(v0));
                            c->f[12] = FPU_CVT_S_W(int32_t(floatBits(c, 0)));
                        }
                        PES6_CALL(0x1CD9E0, 0x987118); // sqrt
                        r.s32(v0, g.read<uint32_t>(ballPtrAddr));
                        setFloatBits(c, 0, uint32_t(FPU_CVT_W_S(c->f[0])));
                        r.s32(a0, 224);
                        r.u64(v0, g.read<uint8_t>(r.u32(v0) + kBallStep));
                        r.s32(v1, floatBits(c, 0));
                        r.s32(v0, r.u32(v0) << 16);
                        r.s32(s0, r.u32(v0) + r.u32(v1)); // score = step << 16 | distance
                        PES6_CALL(0x2AE670, 0x987138);
                        r.s32(v0, r.u32(v0) - 2);
                        r.s32(v0, r.u32(v0) << 16);
                        r.u64(at, r.s(s0) < r.s(v0));
                        if (!r(at)) break;
                        r.u64(v0, r.s(s0) < r.s(s3));
                        if (r(v0))
                        {
                            // New best: the old best becomes second.
                            r.u64(v1, g.read<uint8_t>(r.u32(s1)));
                            r.u64(s6, r(s3));
                            r.u64(v0, g.read<uint8_t>(r.u32(s2)));
                            r.u64(s3, r(s0));
                            g.write<uint8_t>(r.u32(s8), uint8_t(r(v1)));
                            g.write<uint8_t>(r.u32(s1), uint8_t(r(v0)));
                            PES6_BACK(0x9871C8, 0x987178); // back to the loop tail
                            break;
                        }
                        r.u64(at, r.s(s0) < r.s(s6));
                        if (!r(at)) break;
                        r.u64(v0, g.read<uint8_t>(r.u32(s2)));
                        r.u64(s6, r(s0));
                        g.write<uint8_t>(r.u32(s8), uint8_t(r(v0)));
                    } while (false);
                    r.s32(s7, r.u32(s7) + 1);
                    r.s32(v0, r.u32(s4) + 10);
                    r.u64(v0, r.s(s7) < r.s(v0));
                    r.s32(s2, r.u32(s2) + kPlayerSize);
                    if (!r(v0)) break;
                    PES6_BACK(0x987184, 0x987010);
                }
            }

            // 0x98718C: nobody qualified -> 0; in mode 5 the caller is told through 0x9855F0.
            r.s32(v0, 0x7FFF0000);
            r.u64(v0, r(v0) | 0xFFFF);
            if (r(s3) == r(v0))
                r.u64(v0, 0);
            else
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 5);
                r.u64(v0, g.read<uint8_t>(kMode));
                if (r(v0) == r(v1))
                {
                    r.u64(a0, r(s5));
                    PES6_CALL(0x9855F0, 0x9871D0);
                    PES6_BACK(0x9871D8, 0x9871B0);
                }
                r.s32(v0, 1);
            }
            return frame.restoreAndReturn(0x987208);
        }

        // =============================================================================================================
        // 0x93F720 Pes6Ball_BounceOffStadium()  (unnamed in the table; called after the ball moved)
        // When the ball is outside the pitch rectangle (|x| >= 13465 or |z| >= 8710) the movement segment
        // (previous position -> position) is traced against the stadium (0x187570). On an impact the ball is put at the
        // impact point, moved on along the reflected direction by what remains of the path, its vertical speed is set
        // from the reflected direction and its speed is cut (halved with a floor of 1792, or divided by three when the
        // remaining path is long); impact classes 1 and 2 raise the stadium-hit events (0x152030, 0x2562B0, 0x2849D0,
        // 0x9945C0). A global counter wraps at 100000.
        // =============================================================================================================
        Result bounceOffStadium(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 224, 144, 8};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            g.write<float>(sp, c->f[20]);
            constexpr uint32_t kPos = 0x10, kPrev = 0x20, kVy = 0x30, kSpeed = 0x50, kDir = 0x58, kSpin = 0x74;
            constexpr uint32_t kDelta = 0xA0, kStart = 0xB0, kDirOut = 0xC0, kImpact = 0xD0;
            auto setCondition = [&](bool cond) {
                c->fcr31 = cond ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return cond;
            };
            auto ballBase = [&]() { return g.read<uint32_t>(r.u32(gp) + 0xFFFF8204u); };
            auto leave = [&]() {
                c->f[20] = g.read<float>(sp);
                return frame.restoreAndReturn(0x93FAF8);
            };
            // |trunc(v)| as a float, the way the code takes the absolute value of a coordinate
            auto absoluteCoordinate = [&](uint32_t address) {
                c->f[0] = g.read<float>(address);
                setFloatBits(c, 0, uint32_t(FPU_CVT_W_S(c->f[0])));
                r.s32(v1, floatBits(c, 0));
                if (r.s(v1) <= 0)
                    r.s32(v1, 0u - r.u32(v1));
                setFloatBits(c, 0, r.u32(v1));
                c->f[1] = FPU_CVT_S_W(int32_t(floatBits(c, 0)));
            };

            r.s32(a0, ballBase());
            absoluteCoordinate(r.u32(a0) + kPos);
            r.s32(t0, r.u32(a0) + kPos);
            r.s32(v1, 0x46526400);
            setFloatBits(c, 0, r.u32(v1));
            const bool xInside = setCondition(FPU_C_OLT_S(c->f[1], c->f[0]));
            if (xInside)
            {
                absoluteCoordinate(r.u32(a0) + kPos + 8);
                r.s32(v1, 0x46086400);
                setFloatBits(c, 0, r.u32(v1));
                if (setCondition(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return leave(); // inside the pitch: nothing to do
            }

            // Trace the segment previous position -> current position.
            r.s32(v0, ballBase());
            const uint32_t ball = r.u32(v0);
            r.s32(s4, sp + kStart + 4);
            r.s32(s3, sp + kStart + 8);
            r.s32(s5, sp + kDelta + 4);
            r.s32(s6, sp + kDelta + 8);
            r.s32(a0, sp + kImpact);
            r.s32(a1, sp + kDirOut);
            r.s32(a2, sp + kStart);
            r.s32(a3, sp + kDelta);
            c->f[0] = g.read<float>(ball + kPrev);
            g.write<float>(sp + kStart, c->f[0]);
            c->f[0] = g.read<float>(ball + kPrev + 4);
            g.write<float>(r.u32(s4), c->f[0]);
            c->f[0] = g.read<float>(ball + kPrev + 8);
            g.write<float>(r.u32(s3), c->f[0]);
            c->f[1] = g.read<float>(r.u32(t0));
            c->f[0] = g.read<float>(ball + kPrev);
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            g.write<float>(sp + kDelta, c->f[0]);
            c->f[1] = g.read<float>(ball + kPos + 4);
            c->f[0] = g.read<float>(ball + kPrev + 4);
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            g.write<float>(r.u32(s5), c->f[0]);
            c->f[1] = g.read<float>(ball + kPos + 8);
            c->f[0] = g.read<float>(ball + kPrev + 8);
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            g.write<float>(r.u32(s6), c->f[0]);
            PES6_CALL(0x187570, 0x93F850);

            // Call counter, wrapping at 100000.
            const uint32_t counterAddr = r.u32(gp) - 19576;
            r.s32(a0, g.read<uint32_t>(counterAddr));
            r.s32(v1, 0x186A0);
            r.u64(s2, r(v0)); // impact class, 0 = no impact
            r.s32(a0, r.u32(a0) + 1);
            g.write<uint32_t>(counterAddr, r.u32(a0));
            if (r(a0) == r(v1))
            {
                g.write<uint32_t>(counterAddr, 0);
                PES6_BACK(0x93F884, 0x93F874);
            }
            if (r(s2) == 0)
                return leave();

            // The reflected direction (sp+C0..C8) gives the ball's new heading.
            r.s32(s7, sp + kDirOut + 8);
            r.s32(v0, 0x42C80000); // 100.0f
            c->f[1] = g.read<float>(sp + kDirOut);
            c->f[0] = g.read<float>(r.u32(s7));
            setFloatBits(c, 2, r.u32(v0));
            setFloatBits(c, 12, 0);
            c->f[13] = FPU_MOV_S(c->f[12]);
            c->f[14] = FPU_MUL_S(c->f[2], c->f[1]);
            c->f[15] = FPU_MUL_S(c->f[2], c->f[0]);
            PES6_CALL(0x9B34C0, 0x93F8B0);
            r.s32(v1, ballBase());
            r.s32(s1, sp + kImpact + 4);
            r.s32(s0, sp + kImpact + 8);
            g.write<uint16_t>(r.u32(v1) + kDir, uint16_t(r(v0)));
            r.s32(v0, ballBase());
            g.write<uint32_t>(r.u32(v0) + kSpin, 0);

            // Length of the path up to the impact (f20) and of the whole segment (f0).
            c->f[2] = g.read<float>(r.u32(s4));
            c->f[3] = g.read<float>(r.u32(s1));
            c->f[5] = g.read<float>(sp + kImpact);
            c->f[4] = g.read<float>(sp + kStart);
            c->f[0] = g.read<float>(r.u32(s3));
            c->f[1] = g.read<float>(r.u32(s0));
            c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
            c->f[4] = FPU_SUB_S(c->f[5], c->f[4]);
            FPU_SET_ACC(c, FPU_MUL_S(c->f[2], c->f[2]));
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            FPU_SET_ACC(c, FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[4])));
            c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[0], c->f[0]));
            PES6_CALL(0x1CD9E0, 0x93F8FC); // sqrt
            c->f[2] = g.read<float>(r.u32(s5));
            c->f[20] = FPU_MOV_S(c->f[0]);
            c->f[0] = g.read<float>(sp + kDelta);
            c->f[1] = g.read<float>(r.u32(s6));
            FPU_SET_ACC(c, FPU_MUL_S(c->f[2], c->f[2]));
            FPU_SET_ACC(c, FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[0], c->f[0])));
            c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
            PES6_CALL(0x1CD9E0, 0x93F91C);
            r.s32(v1, 0x3FEEEEEF);
            setFloatBits(c, 1, r.u32(v1));

            if (setCondition(FPU_C_OLE_S(c->f[0], c->f[1])))
            {
                // Short segment: continue along the reflected direction for what remains after the impact.
                c->f[4] = g.read<float>(sp + kDirOut + 4);
                r.s32(a0, ballBase());
                c->f[5] = FPU_SUB_S(c->f[0], c->f[20]);
                r.s32(v1, 0xC1E00000); // -28.0f, the resting height
                c->f[1] = g.read<float>(r.u32(s7));
                c->f[6] = FPU_MUL_S(c->f[4], c->f[5]);
                c->f[4] = FPU_MUL_S(c->f[1], c->f[5]);
                c->f[2] = g.read<float>(sp + kImpact);
                setFloatBits(c, 1, 0);
                c->f[3] = g.read<float>(sp + kDirOut);
                setFloatBits(c, 0, r.u32(v1));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[2]));
                c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[5]));
                g.write<float>(r.u32(a0) + kPos, c->f[1]);
                c->f[1] = g.read<float>(r.u32(s1));
                r.s32(v1, ballBase());
                c->f[1] = FPU_ADD_S(c->f[1], c->f[6]);
                g.write<float>(r.u32(v1) + kPos + 4, c->f[1]);
                c->f[1] = g.read<float>(r.u32(s0));
                r.s32(v1, ballBase());
                c->f[1] = FPU_ADD_S(c->f[1], c->f[4]);
                g.write<float>(r.u32(v1) + kPos + 8, c->f[1]);
                r.s32(a0, ballBase());
                c->f[1] = g.read<float>(r.u32(a0) + kPos + 4);
                const bool aboveGround = setCondition(FPU_C_OLE_S(c->f[1], c->f[0]));
                r.s32(v1, r.u32(a0) + 20);
                if (!aboveGround)
                {
                    // Below the floor: clamp the height to -28 (jump back to the vertical-speed store).
                    g.write<float>(r.u32(v1), c->f[0]);
                    PES6_BACK(0x93FA00, 0x93F9B0);
                }
                r.s32(v1, ballBase());
                g.write<float>(r.u32(v1) + kVy, c->f[6]);
                r.s32(a1, ballBase());
                r.s32(a0, g.read<uint32_t>(r.u32(a1) + kSpeed));
                r.s32(v1, uint32_t(int32_t(r.u32(a0)) >> 1)); // delay slot of the bgez
                if (r.s(a0) < 0)
                {
                    r.s32(v1, r.u32(a0) + 1);
                    r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 1));
                }
                g.write<uint32_t>(r.u32(a1) + kSpeed, r.u32(v1));
                r.s32(v1, 0x44E00000); // 1792.0f
                setFloatBits(c, 0, r.u32(v1));
                r.s32(v1, ballBase());
                c->f[1] = g.read<float>(r.u32(v1) + kSpeed);
                c->f[1] = FPU_CVT_S_W(int32_t(floatBits(c, 1)));
                const bool slow = setCondition(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.s32(a0, r.u32(v1) + kSpeed);
                if (!slow)
                    return leave();
                r.s32(v1, 0x700);
                g.write<uint32_t>(r.u32(a0), r.u32(v1)); // minimum speed
                PES6_BACK(0x93F9F8, 0x93F87C);
                return leave();
            }

            // Long segment: put the ball at the impact point, a third of the speed, vertical speed from the direction.
            c->f[0] = g.read<float>(sp + kImpact);
            r.s32(a0, ballBase());
            r.s32(v1, 0x55555556);
            g.write<float>(r.u32(a0) + kPos, c->f[0]);
            c->f[0] = g.read<float>(r.u32(s1));
            r.s32(a0, ballBase());
            g.write<float>(r.u32(a0) + kPos + 4, c->f[0]);
            c->f[0] = g.read<float>(r.u32(s0));
            r.s32(a0, ballBase());
            g.write<float>(r.u32(a0) + kPos + 8, c->f[0]);
            r.s32(a2, ballBase());
            r.s32(a0, g.read<uint32_t>(r.u32(a2) + kSpeed));
            multiplyHiLo(c, v1, a0);
            r.s32(a1, r.u32(a0) >> 31);
            r.u64(a0, c->hi);
            r.s32(v1, 2);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            g.write<uint32_t>(r.u32(a2) + kSpeed, r.u32(a0));
            r.s32(a0, ballBase());
            c->f[0] = g.read<float>(sp + kDirOut + 4);
            c->f[1] = g.read<float>(r.u32(a0) + kSpeed);
            c->f[1] = FPU_CVT_S_W(int32_t(floatBits(c, 1)));
            c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
            g.write<float>(r.u32(a0) + kVy, c->f[0]);
            if (r(s2) == r(v1))
            {
                // Class 2: the ball hit the stand/net.
                PES6_CALL(0x2849D0, 0x93FAB8);
                r.s32(a0, 12);
                PES6_CALL(0x9945C0, 0x93FAC0);
                PES6_BACK(0x93FAC8, 0x93F87C);
                return leave();
            }
            r.s32(v1, 1);
            if (r(s2) == r(v1))
            {
                // Class 1: the keeper/goal event path.
                PES6_CALL(0x152030, 0x93FA88);
                if (r(v0))
                {
                    r.s32(a0, 6);
                    PES6_CALL(0x2562B0, 0x93FA98);
                }
                PES6_CALL(0x2849D0, 0x93FAA0);
                r.s32(a0, 5);
                PES6_CALL(0x9945C0, 0x93FAA8);
                PES6_BACK(0x93FAB0, 0x93F87C);
                return leave();
            }
            PES6_BACK(0x93FA80, 0x93F87C);
            return leave();
        }

        // divu rs, rt (zero divisor: LO = -1, HI = the dividend)
        void divideUnsigned(R5900Context *c, uint32_t dividend, uint32_t divisor)
        {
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
        }

        // =============================================================================================================
        // 0x990DB0 Pes6Ai_TestChaseCommitment(player)
        // Decides whether the player should commit to the chase (returns 1 = yes / allowed, 0 = no) from the two
        // teams' rating sums (5 signed bytes per side at 0x591E02 + 5*side), the squad strengths of both sides, the
        // match phase (0xCB5300 / 0xCB5308), the match minute (s7 from 0x9A0270) and the tactical setting at
        // 0x591DCD. The difference of the sums (s5 - s3) is compared with the thresholds 41 / 51 / 81.
        // =============================================================================================================
        Result testChaseCommitment(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 160, 128, 8};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            constexpr uint32_t kSide = 0x12, kTeamByte = 0x0, kReachScaled = 0x14, kBallFactor = 0x47C;
            constexpr uint32_t kPhase = 0xCB5300, kPhaseFlag = 0xCB5308, kRoster = 0xCB3300, kSideRatings = 0x591E02,
                               kTactic = 0x591DCD, kCadence = 0x591BE4, kClock = 0x591DC4, kPlayers = 0x58E5B0,
                               kSlots = 0x592980, kScratch = 152;
            const uint32_t ballPtrAddr = r.u32(gp) + 0xFFFF8204u;
            auto lb = [&](uint32_t addr) { return uint32_t(int32_t(g.read<int8_t>(addr))); };
            auto lh = [&](uint32_t addr) { return uint32_t(int32_t(g.read<int16_t>(addr))); };
            auto callAt = [&](uint32_t target, uint32_t site) {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };
            auto finish = [&]() { return frame.restoreAndReturn(0x99136C); };
            auto sext16 = [&]() { r.u64(v0, uint64_t(int64_t(r(v0) << 48) >> 48)); }; // dsll32 / dsra32 by 16

            r.u64(s0, g.read<uint8_t>(r.u32(a0) + kSide)); // side of the player
            r.u64(s2, r(a0));
            if (!callAt(0x9A0270, 0x990DDC)) return Result::Resumed;
            r.u64(s7, r(v0) & 0xFF); // match minute
            r.u64(a0, r(s2));
            if (!callAt(0xA9B980, 0x990DE8)) return Result::Resumed;
            r.s32(v1, 0x1000000);
            r.u64(v0, r.s(v0) < r.s(v1));
            if (r(v0))
            {
                // Distance to the ball below the commit radius: yes.
                r.s32(v0, 1);
                return finish();
            }

            // Reach (halfword at +14, scaled by the ball factor) against a limit of -8985.
            r.s32(a0, lh(r.u32(s2) + kReachScaled));
            r.s32(v0, 0xC60C0000);
            r.s32(v1, g.read<uint32_t>(ballPtrAddr));
            r.u64(v0, r(v0) | 0x6400);
            setFloatBits(c, 0, r.u32(v0));
            setFloatBits(c, 2, r.u32(a0));
            c->f[1] = g.read<float>(r.u32(v1) + kBallFactor);
            c->f[2] = FPU_CVT_S_W(int32_t(floatBits(c, 2)));
            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
            c->fcr31 = FPU_C_OLT_S(c->f[1], c->f[0]) ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            if (c->fcr31 & 0x800000u)
            {
                r.s32(v0, 1);
                return finish();
            }
            r.u64(a0, g.read<uint8_t>(r.u32(s2) + kTeamByte));
            if (!callAt(0x98ED30, 0x990E38)) return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 4);
            if (r(v1) == r(v0))
            {
                // Ball-contest state 4: yes.
                PES6_BACK(0x990E48, 0x990E30);
                r.s32(v0, 1);
                return finish();
            }

            // Which match phase? Early in the match (counter < 64, or < 48 while the flag is clear) the ratings are
            // evaluated at once; later a periodic gate (0x98F7E0 plus the cadence division) decides.
            bool periodicGate = false;
            r.s32(v0, 0xCB0000);
            r.u64(v1, g.read<uint8_t>(kPhase));
            r.u64(at, r.s(v1) < 64);
            if (!r(at))
                periodicGate = true;
            else
            {
                r.s32(v0, 0xCB0000);
                r.u64(v0, g.read<uint8_t>(kPhaseFlag));
                if (r(v0) == 0)
                {
                    r.u64(at, r.s(v1) < 48);
                    periodicGate = !r(at);
                }
            }
            if (periodicGate)
            {
                r.u64(a0, r(s2));
                if (!callAt(0x98F7E0, 0x991210)) return Result::Resumed;
                const bool gateKind = r(v0) != 0;
                r.s32(v1, 0x590000);
                r.s32(v0, 0x590000);
                r.u64(a0, g.read<uint8_t>(kCadence));
                r.s32(v0, g.read<uint32_t>(kClock));
                if (gateKind)
                    r.s32(v1, (r.u32(a0) << 3) - r.u32(a0)); // 7 * cadence
                else
                {
                    r.s32(v1, r.u32(a0) << 2);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, r.u32(v1) << 1); // 10 * cadence
                }
                // clock % (7 or 10 * cadence), then / cadence: the position inside the cadence window.
                divideUnsigned(c, r.u32(v0), r.u32(v1));
                r.u64(v0, c->hi);
                divideUnsigned(c, r.u32(v0), r.u32(a0));
                r.u64(v1, c->lo);
                r.s32(v0, 1);
                if (r(v1) == r(v0) || r(v1) == 0)
                    return finish(); // window 0 or 1: yes (v0 = 1)
                if (gateKind)
                {
                    r.s32(v1, r.u32(s0) << 2);
                    PES6_BACK(0x99125C, 0x990E84);
                }
                else
                    PES6_BACK(0x9912AC, 0x990E80);
            }

            // 0x990E80: sum the five rating bytes of the player's own side (s5), then those of the other side (s3).
            r.s32(v1, r.u32(s0) << 2);
            r.s32(v0, 0x590000);
            r.s32(v0, r.u32(v0) + kSideRatings - 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(s0));
            r.s32(a1, r.u32(v0) + r.u32(v1));
            r.s32(a0, sp + kScratch);
            r.s32(v1, 5);
            for (;;)
            {
                r.s32(v0, lb(r.u32(a1)));
                r.s32(v1, r.u32(v1) - 1);
                g.write<uint8_t>(r.u32(a0), uint8_t(r(v0)));
                r.s32(a1, r.u32(a1) + 1);
                r.s32(a0, r.u32(a0) + 1);
                if (r.s(v1) <= 0) break;
                PES6_BACK(0x990EB0, 0x990E9C);
            }
            r.u64(s4, r(s0) ^ 1); // the other side
            r.s32(a1, sp + kScratch + 1);
            r.s32(a2, r.u32(s4) << 2);
            r.s32(a0, sp + kScratch + 2);
            r.s32(a3, r.u32(a2) + r.u32(s4));
            r.s32(v1, sp + kScratch + 3);
            r.s32(a2, 0x590000);
            r.s32(t5, lb(sp + kScratch));
            r.s32(t4, lb(r.u32(a1)));
            r.s32(a2, r.u32(a2) + (kSideRatings - 0x590000));
            r.s32(t1, r.u32(a2) + r.u32(a3));
            r.s32(v0, sp + kScratch + 4);
            r.s32(t3, lb(r.u32(a0)));
            r.s32(t0, sp + kScratch);
            r.s32(t2, lb(r.u32(v1)));
            r.s32(a3, 5);
            r.s32(a2, lb(r.u32(v0)));
            r.s32(t4, r.u32(t5) + r.u32(t4));
            r.s32(t3, r.u32(t3) + r.u32(t4));
            r.s32(t2, r.u32(t2) + r.u32(t3));
            r.s32(s5, r.u32(a2) + r.u32(t2)); // own side's sum
            for (;;)
            {
                r.s32(a2, lb(r.u32(t1)));
                r.s32(a3, r.u32(a3) - 1);
                g.write<uint8_t>(r.u32(t0), uint8_t(r(a2)));
                r.s32(t1, r.u32(t1) + 1);
                r.s32(t0, r.u32(t0) + 1);
                if (r.s(a3) <= 0) break;
                PES6_BACK(0x990F20, 0x990F0C);
            }
            r.s32(t0, lb(r.u32(a0)));
            r.s32(a3, lb(r.u32(v1)));
            r.s32(t1, lb(r.u32(a1)));
            r.s32(a2, lb(r.u32(v0)));
            r.u64(a0, r(s0) & 0xFF);
            r.s32(v1, r.u32(a0) << 6);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            r.s32(a1, 0xCB0000);
            r.s32(a0, g.read<uint32_t>(kRoster));
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v1, lb(sp + kScratch));
            r.s32(v0, r.u32(v0) << 2); // 756 * side
            r.s32(s6, r.u32(a0) + 8);  // the roster's per-side records (756 bytes each)
            r.s32(v0, r.u32(s6) + r.u32(v0));
            r.s32(s1, lh(r.u32(v0)));  // own side's squad value
            r.s32(v1, r.u32(v1) + r.u32(t1));
            r.s32(v1, r.u32(t0) + r.u32(v1));
            r.s32(v0, r.u32(a3) + r.u32(v1));
            r.s32(s3, r.u32(a2) + r.u32(v0)); // other side's sum
            if (!callAt(0x292B10, 0x990F74)) return Result::Resumed;

            // Squad value adjustment: when both records agree, add the rating bonus of 0x2928B0 (once for slot 1,
            // twice otherwise). `held` is the squad value register, `sideReg` the side whose record is tested.
            auto adjustSquadValue = [&](int held, int sideReg, uint32_t siteLink, uint32_t siteOne, uint32_t siteTwo) {
                if (r(v0) == 0) return true;
                if (!callAt(0x292AA0, siteLink)) return false;
                r.s32(a1, 1);
                if (r(v0) != r(a1)) return true;
                r.u64(a0, r(sideReg) & 0xFF);
                r.u64(v0, r(a0) ^ 1);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, r.u32(v1) << 6);
                r.s32(v1, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(s6) + r.u32(v0));
                r.s32(v0, lh(r.u32(v0)));
                if (r(held) != r(v0)) return true;
                if (r(a0) == r(a1))
                {
                    if (!callAt(0x2928B0, siteOne)) return false;
                    sext16();
                    r.s32(held, r.u32(held) + r.u32(v0));
                }
                else
                {
                    if (!callAt(0x2928B0, siteTwo)) return false;
                    sext16();
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(held, r.u32(held) + r.u32(v0));
                }
                return true;
            };
            if (!adjustSquadValue(s1, s0, 0x990F84, 0x990FD0, 0x990FE8)) return Result::Resumed;

            r.u64(v1, r(s4) & 0xFF);
            r.s32(v0, r.u32(v1) << 6);
            r.s32(v1, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(s6) + r.u32(v0));
            r.s32(s0, lh(r.u32(v0))); // other side's squad value
            if (!callAt(0x292B10, 0x99101C)) return Result::Resumed;
            if (!adjustSquadValue(s0, s4, 0x99102C, 0x991078, 0x991090)) return Result::Resumed;

            // The squad difference (s0) and how many of the side's players are still unflagged (s1, s4).
            r.u64(a0, g.read<uint8_t>(r.u32(s2) + kTeamByte));
            r.s32(s0, r.u32(s1) - r.u32(s0));
            r.u64(s1, 0);
            r.u64(s4, 0);
            if (!callAt(0xAFBAB0, 0x9910B4)) return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
                r.s32(a0, 1);
            else
            {
                r.u64(a0, g.read<uint8_t>(r.u32(s2) + kTeamByte));
                if (!callAt(0xAFBAB0, 0x9910CC)) return Result::Resumed;
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 23);
                divideBy(c, int32_t(r.u32(v1)), 23);
                r.u64(a0, c->hi);
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(a1, 0x590000);
            r.s32(v0, r.u32(v0) + uint32_t(-6736));
            r.s32(v1, r.u32(v1) << 6);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(a1, r.u32(a1) + (kSlots - 0x590000));
            for (;;)
            {
                // Is the (role, group) slot of this player's record filled? Stop at the first free one.
                r.u64(a2, g.read<uint8_t>(r.u32(v0) + 0x12));
                r.u64(a0, g.read<uint8_t>(r.u32(v0) + 0x11));
                r.s32(v1, r.u32(a2) << 4);
                r.s32(a2, r.u32(v1) - r.u32(a2));
                r.s32(v1, r.u32(a0) << 4);
                r.s32(a0, r.u32(v1) - r.u32(a0));
                r.s32(v1, r.u32(a2) << 3);
                r.s32(a2, r.u32(v1) - r.u32(a2));
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.s32(a0, r.u32(a2) << 8);
                r.s32(v1, r.u32(v1) << 3);
                r.s32(a0, r.u32(a1) + r.u32(a0));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + 0xD4));
                if (r(v1) == 0)
                {
                    r.s32(s4, 1);
                    break;
                }
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v1, r.s(s1) < 11);
                r.s32(v0, r.u32(v0) + 576);
                if (!r(v1)) break;
                PES6_BACK(0x991154, 0x991104);
            }

            // 0x991160: decide from the squad difference s0 and the rating difference s5 - s3.
            r.u64(at, r.s(s0) < 3);
            if (!r(at))
            {
                r.s32(v0, 1);
                return finish();
            }
            if (r(s0) == 0)
            {
                // Equal squads: look at the random roll (0x1C02F0 < 20) and the minute against the tactic.
                r.s32(a0, r.u32(s5) - r.u32(s3));
                r.u64(s0, 0);
                if (!callAt(0x1C02F0, 0x9912BC)) return Result::Resumed;
                r.u64(v0, r.s(v0) < 20);
                if (!r(v0))
                {
                    r.s32(v0, r.u32(s3) - r.u32(s5));
                    r.u64(at, r.s(v0) < 41);
                    if (r(at))
                    {
                        r.s32(v0, 1);
                        return finish();
                    }
                }
                r.s32(v0, 0x590000);
                r.s32(v1, 1);
                r.u64(v0, g.read<uint8_t>(kTactic));
                if (r(v0) == r(v1))
                {
                    r.u64(v0, r(s7) & 0xFF);
                    r.u64(at, r.s(v0) < 81);
                    if (!r(at)) r.u64(s0, r(v1));
                }
                else if (r(v0) == 0)
                {
                    r.u64(v0, r(s7) & 0xFF);
                    r.u64(at, r.s(v0) < 41);
                    if (!r(at)) r.u64(s0, r(v1));
                }
                else
                    r.u64(s0, r(v1));
                r.s32(v0, 1);
                if (r(s0) != r(v0))
                {
                    PES6_BACK(0x991334, 0x9912E0);
                    r.s32(v0, 1);
                    return finish();
                }
                r.u64(v0, 0);
                return finish();
            }

            r.s32(v0, 0x590000);
            r.u64(v1, g.read<uint8_t>(kTactic));
            bool strictTactic = r.s(v1) > 0;
            if (strictTactic)
            {
                r.u64(v0, r.s(s0) < 2);
                strictTactic = r(v0) == 0;
            }
            if (strictTactic)
            {
                // Tactic on and squad difference >= 2: yes unless the rating gap is under 51.
                r.s32(v0, r.u32(s5) - r.u32(s3));
                r.u64(v0, r.s(v0) < 51);
                r.u64(v0, r(v0) ^ 1);
                return finish();
            }
            r.s32(v0, r.u32(s3) - r.u32(s5));
            r.u64(at, r.s(v0) < 51);
            if (!r(at))
            {
                r.u64(v0, r.s(s0) < 1);
                return finish();
            }
            if (r(s4) != 0 && r.s(s0) >= 0)
            {
                r.s32(v0, r.u32(s5) - r.u32(s3));
                r.u64(at, r.s(v0) < 41);
                if (r(at) || r.s(s0) > 0)
                {
                    r.u64(v0, 0);
                    return finish();
                }
                r.s32(v0, 1);
                return finish();
            }
            r.s32(v0, r.u32(s5) - r.u32(s3));
            r.u64(at, r.s(v0) < 51);
            if (!r(at))
            {
                r.s32(v0, 1);
                return finish();
            }
            if (r(v1) != 0)
                r.u64(v0, r(s0) == 0);
            else
                r.s32(v0, 1);
            return finish();
        }
    }

    void addM6Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m6", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Ball_PredictPlayerIntercept", 0xAABA00, predictPlayerIntercept);
        logic("Pes6Player_TryStartKickFeint", 0xA42380, tryStartKickFeint, 1u << v0);
        logic("Pes6Ai_RankBallInterceptors", 0x986DE0, rankBallInterceptors, 1u << v0);
        logic("Pes6Ball_BounceOffStadium", 0x93F720, bounceOffStadium);
        logic("Pes6Ai_TestChaseCommitment", 0x990DB0, testChaseCommitment, 1u << v0);
    }
}
