// game.ovl 0xA7C090, shared by pass (5) and through_pass (6) in 0xACFAB0.
// The action selects the motion. The resident actor loop 0x27AB50 -> 0x27ADB0
// blends controllers -> 0x1314F0 advances the clip -> 0x130370 picks an interval
// -> 0x130BC0/0x1304E0 load keys -> 0x1316F0 interpolates the local pose.
//
// Actor 58E5B0 + id*240 (offsets hex). s0 = passer. +16 class, +18 u16 step,
// +4C pass type, +4E flags (bit 2 set by either player's 600 button mask),
// +221 counts qualifying 4000/1000 inputs. +04 -> animation info, +30 motion,
// +38 float frame (truncated in s2), +04 -> attributes (+08 doubled in s1).
// 591E4F + twice the side selects an actor id, FF defaults to actor 1.
// Squad 592980 + team*6900 + slot*348. Ball at *(gp-7DFC), +50 speed,
// +58 heading, +1454/+145C target X/Z. Kick via A75010 -> 284AB0,
// receiver via A71800 (class 11 or 27). Step numbers below are decimal.
// The 0x50-byte guest frame saves s0..s3 as quadwords and ra at +40.
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
        // Restore explicitly only on return. A scheduler stop leaves the frame live.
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

            Result leafReturn(uint32_t jrPc) const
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

#define PES6_CALL_NOP(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_CALL(target, site) do { delay(site); PES6_CALL_NOP(target, site); } while (0)
#define PES6_BACK(head) do { if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t ballOffset = 0x7DFC, frameScaleOffset = 0x7EA4;
        enum Field : uint32_t
        {
            actorId = 0x0,
            info = 0x4,
            state10 = 0x10,
            slot = 0x11,
            team = 0x12,
            side = 0x13,
            attackSign = 0x14,
            actionClass = 0x16,
            step = 0x18,
            speed = 0x1C,
            controlMode = 0x24,
            facing = 0x26,
            heading2A = 0x2A,
            desiredTravel = 0x2C,
            brakingTurn = 0x2E,
            timer46 = 0x46,
            state48 = 0x48,
            passType = 0x4C,
            passMode = 0x4D,
            passFlags = 0x4E,
            state50 = 0x50,
            state58 = 0x58,
            speedAdjustment = 0x5C,
            countdown = 0x62,
            movementMode = 0x66,
            state9C = 0x9C,
            aimBearing = 0xA0,
            stateAC = 0xAC,
            commands = 0xB0,
            buttonEdges = 0xB4,
            posX = 0xE0,
            posZ = 0xE8,
            ballBearing = 0x10C,
            ballDistance = 0x110,
            inputTicks = 0x221,
            state224 = 0x224,
        };

        enum Routine : uint32_t
        {
            squareRoot = 0x1CD9E0,
            atMotionStart = 0x207D10,
            testFrame = 0x207D80,
            testMotionFrame = 0x207E20,
            setMotion = 0x209A00,
            setAttentionMode = 0x27A600,
            scaleAttribute = 0x288670,
            sampleAction = 0x937180,
            eightWayHeading = 0x99DFF0,
            headingDistance = 0x9B3070,
            coarseDistance = 0x9B30B0,
            distanceSquaredTo = 0x9B33A0,
            angleTo = 0x9B3480,
            updateActionCharge = 0xA009E0,
            minSigned = 0xA13E50,
            checkBallState = 0xA196E0,
            assignReceiver = 0xA71800,
            kickPass = 0xA75010,
            assignContestResponse = 0xA9E2C0,
            finishActionMotion = 0xAB3CB0,
            steerMotion = 0xB046A0,
            randomRange = 0xBBB8C0,
        };

        struct Pass
        {
            Guest &g;
            R5900Context *c;
            Regs R;
            uint32_t player;

            void delay(uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
            }

            void multiply(int lhs, int rhs)
            {
                const int64_t product = int64_t(int32_t(R.u32(lhs))) * int32_t(R.u32(rhs));
                c->lo = int32_t(product);
                c->hi = int32_t(product >> 32);
            }

            // All DIV sites divide v1 by 23, including the fallback to a field player.
            void divideActorId()
            {
                const int32_t id = int32_t(R.u32(v1));
                c->lo = id / 23;
                c->hi = id % 23;
            }

            // Eleven copies of the same two-way jump table. Each has its own
            // JR, player check and two out-of-line branches back to the motion.
            bool checkPassOption(uint32_t jump, uint32_t table, uint32_t passerFlag)
            {
                R.s32(v0, g.read<uint8_t>(player + passType));
                R.u64(at, R(v0) < 9);
                if (!R(at))
                    return true;
                R.s32(v1, table);
                R.s32(v0, g.read<uint32_t>(table + 4 * R.u32(v0)));
                const uint32_t resume = jump + 0xA8;
                if (R.u32(v0) == resume)
                    return true;
                if (R.u32(v0) != jump + 8)
                {
                    c->pc = R.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, jump, 0,
                                                    PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return false;
                }

                uint32_t flagSite = passerFlag;
                if (!requestsOption(player))
                {
                    R.u64(a0, R(s0));
                    delay(jump + 0x24);
                    if (!g.call(0x997EB0, jump + 0x24))
                        return false;
                    if (R(v0))
                        return true;
                    R.s32(v1, g.read<uint8_t>(0x591E4F + 2 * g.read<uint8_t>(player + side)));
                    if (R(v1) == 255)
                    {
                        delay(jump + 0x50);
                        R.s32(a0, 1);
                    }
                    else
                    {
                        divideActorId();
                        R.u64(a0, c->hi);
                    }
                    R.s32(a0, 0x58E5B0 + 0x240 * R.u32(a0));
                    R.s32(v0, 11);
                    R.s32(v1, g.read<uint8_t>(R.u32(a0) + actionClass));
                    if (R(v1) != 11 || !requestsOption(R.u32(a0)))
                        return true;
                    flagSite += 0x10;
                }
                R.s32(v0, g.read<uint8_t>(player + passFlags) | 4);
                delay(flagSite + 8);
                g.write<uint8_t>(player + passFlags, uint8_t(R.u32(v0)));
                return !g.backEdge(resume);
            }

            bool requestsOption(uint32_t actor)
            {
                R.s32(v1, g.read<uint32_t>(actor + buttonEdges));
                R.u64(v0, R(v1) & 0x400);
                if (!R(v0))
                    R.u64(v0, R(v1) & 0x200);
                return R(v0) != 0;
            }

            // Test for contact, then test ball state. On a kick the caller
            // branches to its own A75010 site before setting movement mode 3.
            enum class Touch { None, Miss, Kick };
            bool checkTouch(uint32_t site, Touch &touch)
            {
                R.s32(a0, g.read<uint32_t>(player + info));
                delay(site);
                if (!g.call(testMotionFrame, site))
                    return false;
                touch = Touch::None;
                if (R(v0))
                {
                    R.u64(a0, R(s0));
                    R.s32(a1, 1);
                    delay(site + 0x14);
                    if (!g.call(checkBallState, site + 0x14))
                        return false;
                    touch = R(v0) ? Touch::Kick : Touch::Miss;
                    if (touch == Touch::Kick)
                    {
                        delay(site + 0x1C);
                        R.u64(a0, R(s0));
                    }
                }
                return true;
            }

            bool testReceiverFrame(uint32_t site)
            {
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                c->f[1] = ps2::fromInt(int32_t(R.u32(s1)));
                c->f[0] = ps2::add(c->f[1], g.read<float>(R.u32(v0)));
                const int32_t frame = ps2::truncToInt(c->f[0]);
                c->f[0] = std::bit_cast<float>(frame);
                R.s32(a1, frame);
                R.s32(a0, g.read<uint32_t>(player + info));
                delay(site);
                return g.call(testFrame, site);
            }

            // 0xA7C20C — step 0, 2, 3
            Result preparePass(uint32_t initialStep)
            {
                if (initialStep == 3)
                    goto initCountdown;
                if (initialStep == 2)
                    goto prepareMotion;
                g.write<uint8_t>(player + inputTicks, 0);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v1)));
            prepareMotion:
                R.u64(a0, R(s0));
                PES6_CALL(0xA7BF90, 0xA7C214);
            initCountdown:
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) == R(v0))
                    goto doubleCountdown;
                R.s32(v0, g.read<uint8_t>(player + controlMode));
                if (R(v0))
                    goto doubleCountdown;
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
            initFlags:
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0))
                {
                    delay(0xA7C254);
                    R.s32(v0, 1);
                    goto setFlags;
                }
                delay(0xA7C25C);
                g.write<uint8_t>(player + passFlags, 0);
                goto initSpeed;
            setFlags:
                g.write<uint8_t>(player + passFlags, uint8_t(R.u32(v0)));
            initSpeed:
                R.u64(a0, R(s0));
                g.write<uint8_t>(player + state50, 0);
                PES6_CALL(0xA15250, 0xA7C26C);
                R.s32(a1, g.read<uint32_t>(player + state58));
                R.s32(a0, g.read<uint32_t>(player + speed));
                PES6_CALL(minSigned, 0xA7C278);
                g.write<uint16_t>(player + brakingTurn, uint16_t(R.u32(v0)));
                R.u64(a0, R(s0));
                PES6_CALL(0xA97CC0, 0xA7C284);
                R.s32(v0, 1);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return approachBall();
            doubleCountdown:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v0) << 1);
                delay(0xA7DE18);
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
                PES6_BACK(0xA7C248);
                goto initFlags;
            }

            // 0xA7C294 — step 1
            Result approachBall()
            {
                R.s32(v0, 4);
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, g.read<uint16_t>(player + facing));
                PES6_CALL(coarseDistance, 0xA7C2A4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0))
                    goto checkBallBearing;
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 8193);
                if (R(at))
                    goto checkBallBearing;
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
            checkBallBearing:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, g.read<uint16_t>(player + ballBearing));
                PES6_CALL(coarseDistance, 0xA7C2EC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                    goto checkCarrier;
                R.s32(v0, g.read<uint32_t>(player + ballDistance));
                R.s32(at, 0x20000u);
                R.u64(at, R(at) | 0x4000);
                R.u64(at, R(v0) < R(at));
                if (!R(at))
                    goto checkCarrier;
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
            checkCarrier:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (!R(v0))
                    goto choosePass;
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, R(v0) & 0xFF);
                if (R(v1) == R(v0))
                    goto choosePass;
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7C350);
                g.write<uint16_t>(player + step, 0);
                return finishTick();
            choosePass:
                R.u64(a0, R(s0));
                PES6_CALL(0xA11500, 0xA7DE20);
                if (R(v0))
                {
                    delay(0xA7DE28);
                    R.s32(v0, 24);
                    goto changeClass;
                }
                R.s32(v0, g.read<uint8_t>(player + countdown));
                if (R(v0))
                    goto checkApproach;
                R.s32(a2, g.read<uint8_t>(player + team));
                R.s32(a1, 0x590000u);
                R.s32(v0, 0xB30F0000u);
                R.s32(a0, g.read<uint8_t>(player + slot));
                R.s32(a1, R.u32(a1) + 10624);
                R.u64(v0, R(v0) | 0x6353);
                R.s32(v1, R.u32(a2) << 4);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a2) << 3);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(a0, R.u32(a2) << 8);
                R.s32(v1, R.u32(v1) << 3);
                R.s32(a0, R.u32(a1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(v1, R.u32(v1) + 148);
                R.s32(v1, 0u - R.u32(v1));
                R.s32(a1, R.u32(v1) << 6);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (c->fcr31 & 0x800000)
                    goto checkApproach;
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) != R(v0))
                {
                    delay(0xA7DEE0);
                    R.s32(v1, 27);
                    goto resetCommand;
                }
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7DEF0);
                g.write<uint16_t>(player + step, 0);
                PES6_BACK(0xA7DD94);
                return finishTick();
            resetCommand:
                R.s32(v0, 255);
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v1)));
                g.write<uint16_t>(player + step, 0);
                delay(0xA7DF04);
                g.write<uint32_t>(player + stateAC, uint32_t(R.u32(v0)));
                PES6_BACK(0xA7DD94);
                return finishTick();
            changeClass:
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7DF10);
                g.write<uint16_t>(player + step, 0);
                PES6_BACK(0xA7DD94);
                return finishTick();
            checkApproach:
                R.u64(a0, R(s0));
                R.s32(a1, 1);
                PES6_CALL(0xAAFFD0, 0xA7DF1C);
                if (R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) != R(v0))
                    goto checkInput;
                R.u64(a0, R(s0));
                PES6_CALL(0xA19FE0, 0xA7DF40);
                goto checkInput;
            checkButtons:
                R.s32(v0, 2560);
                R.u64(v1, R(v1) & 0xA00);
                if (R(v1) != R(v0))
                    goto checkPassType;
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7DF68);
                g.write<uint16_t>(player + step, 0);
                PES6_BACK(0xA7DD94);
                return finishTick();
            checkPassType:
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 8);
                if (R(v1) != R(v0))
                {
                    delay(0xA7DF78);
                    R.u64(a0, R(s0));
                    goto testPass;
                }
                if (R(v1) == R(v0))
                {
                    delay(0xA7DF80);
                    R.u64(a0, R(s0));
                    goto checkDash;
                }
            clearResult:
                R.u64(v0, 0);
            checkResult:
                if (R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.s32(v0, g.read<uint8_t>(player + passMode));
                R.s32(v0, R.u32(v0) >> 3);
                R.s32(v1, R.u32(v0) << 13);
                delay(0xA7DFA0);
                R.s32(v0, int32_t(R.u32(v1)) >> 4);
                if (int32_t(R.u32(v1)) >= 0)
                    goto storeAdjustment;
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);
            storeAdjustment:
                g.write<uint32_t>(player + state224, uint32_t(R.u32(v0)));
            checkContest:
                R.s32(v0, 0x590000u);
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                R.u64(a0, R(s0));
                PES6_CALL(0xA1A360, 0xA7DFBC);
                if (R(v0))
                {
                    delay(0xA7DFC4);
                    R.u64(a0, R(s0));
                    goto testContest;
                }
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0))
                    goto contest;
                R.s32(v1, g.read<uint8_t>(player + side));
                R.s32(v0, 0x590000u);
                R.s32(v0, R.u32(v0) + 7759);
                R.s32(a0, g.read<uint8_t>(player + actorId));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) != R(v0))
                    goto contest;
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, g.read<uint16_t>(player + ballBearing));
                PES6_CALL(coarseDistance, 0xA7E008);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 65);
                if (!R(at))
                    goto contest;
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xA7E020);
            contest:
                R.u64(a0, R(s0));
            respond:
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xA7E02C);
                PES6_BACK(0xA7DD94);
                return finishTick();
            checkInput:
                PES6_CALL_NOP(0xA07B40, 0xA7E03C);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DF70);
                    goto checkPassType;
                }
                delay(0xA7E04C);
                R.s32(v1, g.read<uint32_t>(player + commands));
                PES6_BACK(0xA7DF50);
                goto checkButtons;
            checkDash:
                R.s32(a1, 1);
                PES6_CALL(0xA427F0, 0xA7E054);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DF88);
                    goto clearResult;
                }
                R.s32(v0, g.read<uint8_t>(player + passMode));
                R.u64(at, R.s(v0) < 128);
                if (!R(at))
                {
                    PES6_BACK(0xA7DF88);
                    goto clearResult;
                }
                delay(0xA7E074);
                R.s32(v0, 1);
                PES6_BACK(0xA7DF8C);
                goto checkResult;
            testPass:
                PES6_CALL_NOP(0xA00B40, 0xA7E07C);
                if (R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.u64(a0, R(s0));
                PES6_CALL(eightWayHeading, 0xA7E08C);
                R.s32(a0, g.read<uint16_t>(player + facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xA7E098);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (!R(at))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
                R.s32(v1, g.read<uint32_t>(player + commands));
                R.u64(v0, R(v1) & 0x4000);
                if (R(v0))
                    goto countInput;
                R.u64(v0, R(v1) & 0x1000);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
            countInput:
                R.s32(v0, g.read<uint8_t>(player + inputTicks));
                R.s32(v0, R.u32(v0) + 1);
                g.write<uint8_t>(player + inputTicks, uint8_t(R.u32(v0)));
                R.s32(v0, g.read<uint8_t>(player + controlMode));
                if (R(v0))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) == R(v0))
                    goto checkSkill;
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, g.read<uint16_t>(player + ballBearing));
                PES6_CALL(coarseDistance, 0xA7E100);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
            checkSkill:
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s0));
                PES6_CALL(0xAA3210, 0xA7E134);
                R.s32(v1, 0x10000u);
                R.u64(v0, R.s(v0) < R.s(v1));
                if (R(v0))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + inputTicks));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v0) >> 2);
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at))
                {
                    PES6_BACK(0xA7DFB4);
                    goto checkContest;
                }
                R.s32(a2, g.read<uint8_t>(player + team));
                R.s32(a1, 0x590000u);
                R.s32(v0, 0xB30F0000u);
                R.s32(a0, g.read<uint8_t>(player + slot));
                R.s32(a1, R.u32(a1) + 10624);
                R.u64(v0, R(v0) | 0x6353);
                R.s32(v1, R.u32(a2) << 4);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a2) << 3);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(a0, R.u32(a2) << 8);
                R.s32(v1, R.u32(v1) << 3);
                R.s32(a0, R.u32(a1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(a0, R.u32(v1) + 148);
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(a0) - R.u32(v1));
                R.s32(a1, R.u32(v1) << 5);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.s32(a1, g.read<uint16_t>(player + ballBearing));
                R.u64(a0, R(s0));
                R.s32(a3, 1);
                R.u64(a2, R(a1));
                PES6_CALL(0xB00DF0, 0xA7E210);
                PES6_BACK(0xA7DD94);
                return finishTick();
            testContest:
                PES6_CALL_NOP(0xA8C2B0, 0xA7E220);
                if (!R(v0))
                {
                    PES6_BACK(0xA7E028);
                    goto contest;
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA8BE30, 0xA7E230);
                delay(0xA7E238);
                R.u64(a0, R(s0));
                PES6_BACK(0xA7E02C);
                goto respond;
            }

            // 0xA7C358 — step 16, 32
            Result playToFrame24()
            {
                Touch touch;
                R.u64(a0, R(s0));
                PES6_CALL(sampleAction, 0xA7C358);
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xA7C364);
                if (R(v0))
                    return finishTick();
                if (!checkPassOption(0xA7C398, 0xCAB220, 0xA7E240))
                    return Result::Resumed;
                if (!checkTouch(0xA7C440, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7C488))
                    return Result::Resumed;
                if (!R(v0))
                    goto testFrame24;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7C498);
            testFrame24:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 24);
                PES6_CALL(testFrame, 0xA7C4A4);
                if (!R(v0))
                    goto endMotion;
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto loadMotion;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto endMotion;
                delay(0xA7C4D4);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto clearMotion;
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E260);
                delay(0xA7E268);
                R.s32(v0, 3);
                PES6_BACK(0xA7C468);
                goto setMovement;
            loadMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
            clearMotion:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E278);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7E284);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7E294);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7E29C);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7E2AC);
                PES6_BACK(0xA7DD94);
                return finishTick();
            }

            // 0xA7C4DC — step 17
            Result followMotion210()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7C4DC);
                if (!checkPassOption(0xA7C508, 0xCAB1F0, 0xA7E2BC))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7C5B0);
                if (!checkTouch(0xA7C5B8, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7C600))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7C608);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(v1, g.read<uint8_t>(player + passType));
            afterReceiver:
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto checkMotion210;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (R(v0))
                    goto checkMotion210;
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7C630);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7C638);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7C648);
                return finishTick();
            checkMotion210:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, 210);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xA7C664);
                    R.u64(v0, R.s(s2) < 20);
                    goto testFrame20;
                }
                delay(0xA7C66C);
                R.u64(at, R.s(s2) < 26);
                goto testFrame26;
            testFrame20:
                if (R(v0))
                    return finishTick();
                R.s32(a1, 285);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7C680);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7C68C);
                R.s32(v0, 128);
                delay(0xA7C698);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return finishTick();
            testFrame26:
                if (R(at))
                    return finishTick();
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7C6AC);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7C6B8);
                R.s32(v0, 128);
                delay(0xA7C6C4);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E2DC);
                delay(0xA7E2E4);
                R.s32(v0, 3);
                PES6_BACK(0xA7C5E0);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E2EC);
                delay(0xA7E2F4);
                R.s32(v1, g.read<uint8_t>(player + passType));
                PES6_BACK(0xA7C614);
                goto afterReceiver;
            }

            // 0xA7C6CC — step 19, 33
            Result chooseFollowThrough()
            {
                Touch touch;
                R.u64(a0, R(s0));
                PES6_CALL(sampleAction, 0xA7C6CC);
                if (!checkPassOption(0xA7C6F8, 0xCAB1C0, 0xA7E2FC))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7C7A0);
                if (!checkTouch(0xA7C7A8, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7C7F0))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7C7F8);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(v1, g.read<uint8_t>(player + passType));
            afterReceiver:
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto checkMotion211;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                {
                    delay(0xA7C818);
                    R.u64(a0, R(s0));
                    goto endMotion;
                }
            checkMotion211:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, 211);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xA7C82C);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                    goto toMotion285;
                }
                delay(0xA7C834);
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                goto toMotion692;
            toMotion285:
                R.s32(v0, 0x41C80000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000)
                    return finishTick();
                R.s32(a1, 285);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7C858);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7C864);
                R.s32(v0, 128);
                delay(0xA7C870);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return finishTick();
            toMotion692:
                R.s32(v0, 0x41C80000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000)
                    return finishTick();
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7C894);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7C8A0);
                R.s32(v0, 128);
                delay(0xA7C8AC);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return finishTick();
            endMotion:
                PES6_CALL_NOP(finishActionMotion, 0xA7C8B4);
                R.u64(v0, R.s(s2) < R.s(s1));
                if (R(v0))
                    goto checkControl;
                R.s32(v0, g.read<uint32_t>(player + speed));
                R.u64(at, R.s(v0) < 2049);
                if (R(at))
                    goto checkControl;
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xA7C8DC);
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7C8E4);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7C8F4);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E31C);
                delay(0xA7E324);
                R.s32(v0, 3);
                PES6_BACK(0xA7C7D0);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E32C);
                delay(0xA7E334);
                R.s32(v1, g.read<uint8_t>(player + passType));
                PES6_BACK(0xA7C804);
                goto afterReceiver;
            }

            // 0xA7C904 — step 48
            Result alignAfterKick()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7C904);
                if (!checkPassOption(0xA7C930, 0xCAB190, 0xA7E33C))
                    return Result::Resumed;
                if (!checkTouch(0xA7C9D8, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
            afterKick:
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7CA20))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7CA28);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(v1, g.read<uint8_t>(player + passType));
            afterReceiver:
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto checkAttribute;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto endMotion;
            checkAttribute:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s2) < R.s(v0));
                if (R(v0))
                    goto endMotion;
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7CA70);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7CA80);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7CA88);
                if (R(v0))
                {
                    delay(0xA7CA90);
                    R.u64(a0, R(s0));
                    goto updateControl;
                }
                R.s32(v1, g.read<uint32_t>(player + info));
            testFrame30:
                R.s32(v0, 0x41F00000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    return finishTick();
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xA7CAB8);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E35C);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                delay(0xA7E36C);
                g.write<uint16_t>(player + desiredTravel, uint16_t(R.u32(v0)));
                PES6_BACK(0xA7C9FC);
                goto afterKick;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E374);
                delay(0xA7E37C);
                R.s32(v1, g.read<uint8_t>(player + passType));
                PES6_BACK(0xA7CA34);
                goto afterReceiver;
            updateControl:
                PES6_CALL_NOP(0xA0C040, 0xA7E384);
                delay(0xA7E38C);
                R.s32(v1, g.read<uint32_t>(player + info));
                PES6_BACK(0xA7CA9C);
                goto testFrame30;
            }

            // 0xA7CAC8 — step 49
            Result changePassMotion()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7CAC8);
                if (!checkPassOption(0xA7CAF4, 0xCAB160, 0xA7E394))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7CB9C);
                if (!checkTouch(0xA7CBA4, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7CBEC))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7CBF4);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(v1, g.read<uint8_t>(player + passType));
            afterReceiver:
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto checkMotion212;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto compareFrames;
            checkMotion212:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, 212);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xA7CC28);
                    R.u64(at, R.s(s2) < 29);
                    goto firstTransition;
                }
                delay(0xA7CC30);
                R.u64(at, R.s(s2) < 29);
                goto secondTransition;
            firstTransition:
                if (R(at))
                    goto checkStep;
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7CC44);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7CC50);
                R.s32(v0, 128);
                delay(0xA7CC5C);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                goto checkStep;
            secondTransition:
                if (R(at))
                    goto checkStep;
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(0x209540, 0xA7CC70);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7CC7C);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkStep:
                R.s32(v1, g.read<uint16_t>(player + step));
                R.s32(v0, 128);
                if (R(v1) == R(v0))
                    return finishTick();
            compareFrames:
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[2], c->f[1]);
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (c->fcr31 & 0x800000)
                    goto endMotion;
                R.u64(a0, R(s0));
                PES6_CALL(0xB20F30, 0xA7CCC8);
                if (R(v0))
                    return finishTick();
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7CCD8);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7CCE0);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7CCF0);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E3B4);
                delay(0xA7E3BC);
                R.s32(v0, 3);
                PES6_BACK(0xA7CBCC);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E3C4);
                delay(0xA7E3CC);
                R.s32(v1, g.read<uint8_t>(player + passType));
                PES6_BACK(0xA7CC00);
                goto afterReceiver;
            }

            // 0xA7CD00 — step 64
            Result completeTouch()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7CD00);
                if (!checkPassOption(0xA7CD2C, 0xCAB130, 0xA7E3D4))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7CDD4);
                if (!checkTouch(0xA7CDDC, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7CE24))
                    return Result::Resumed;
                if (!R(v0))
                    goto checkControl;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7CE34);
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7CE3C);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7CE4C);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E3F4);
                delay(0xA7E3FC);
                R.s32(v0, 3);
                PES6_BACK(0xA7CE04);
                goto setMovement;
            }

            // 0xA7CE5C — step 56, 65
            Result finishAndCheckControl()
            {
                Touch touch;
                R.u64(a0, R(s0));
                PES6_CALL(sampleAction, 0xA7CE5C);
                if (!checkPassOption(0xA7CE88, 0xCAB100, 0xA7E404))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7CF30);
                if (!checkTouch(0xA7CF38, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7CF80))
                    return Result::Resumed;
                if (!R(v0))
                    goto endMotion;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7CF90);
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7CF98);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7CFA0);
                if (!R(v0))
                    goto checkAction;
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7CFB0);
            checkAction:
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xA7CFBC);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E424);
                delay(0xA7E42C);
                R.s32(v0, 3);
                PES6_BACK(0xA7CF60);
                goto setMovement;
            }

            // 0xA7CFCC — step 66
            Result selectExitMotion()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7CFCC);
                if (!checkPassOption(0xA7CFF8, 0xCAB0D0, 0xA7E434))
                    return Result::Resumed;
                if (!checkTouch(0xA7D0A0, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7D0E8))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7D0F0);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(a0, g.read<uint32_t>(player + info));
            afterReceiver:
                R.s32(a1, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(a1) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                if (!R(v0))
                    goto checkControl;
                R.u64(at, R.s(v0) < R.s(s2));
                if (!R(at))
                    goto checkControl;
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto loadAttribute;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto checkControl;
                delay(0xA7D13C);
                R.s32(v0, g.read<uint16_t>(R.u32(a1) + 0x6));
                goto chooseMotion;
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E454);
                delay(0xA7E45C);
                R.s32(v0, 3);
                PES6_BACK(0xA7D0C8);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E464);
                delay(0xA7E46C);
                R.s32(a0, g.read<uint32_t>(player + info));
                PES6_BACK(0xA7D0FC);
                goto afterReceiver;
            loadAttribute:
                R.s32(v0, g.read<uint16_t>(R.u32(a1) + 0x6));
            chooseMotion:
                if (R(v0))
                {
                    delay(0xA7E478);
                    R.s32(a1, 692);
                    goto motion692;
                }
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E484);
                delay(0xA7E48C);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto adjustMotion;
            motion692:
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E494);
                R.s32(a0, g.read<uint32_t>(player + info));
            adjustMotion:
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xA7E4A0);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7E4B0);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7E4C0);
                PES6_BACK(0xA7DD94);
                return finishTick();
            }

            // 0xA7D144 — step 80
            Result adjustKickSpeed()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D144);
                if (!checkPassOption(0xA7D170, 0xCAB0A0, 0xA7E4D0))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7D218);
                if (!checkTouch(0xA7D220, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
            afterKick:
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7D268))
                    return Result::Resumed;
                if (!R(v0))
                    goto checkControl;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7D278);
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7D280);
                if (!R(v0))
                    goto prepareFinish;
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7D290);
                delay(0xA7D298);
                R.u64(a0, R(s0));
                goto endMotion;
            checkFlags:
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto checkExit;
            chooseFrame:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, 236);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xA7D2B8);
                    R.s32(v0, R.u32(v1) << 2);
                    goto motion236;
                }
                R.s32(v0, 37);
                if (R(v1) == R(v0))
                {
                    delay(0xA7D2C4);
                    R.s32(a1, R.u32(s1) + 2);
                    goto testExitFrame;
                }
                R.s32(v0, 548);
                if (R(v1) == R(v0))
                {
                    delay(0xA7D2D0);
                    R.s32(v0, R.u32(v1) << 2);
                    goto motion548;
                }
                R.s32(v0, 584);
                if (R(v1) == R(v0))
                {
                    delay(0xA7D2DC);
                    R.s32(a1, 46);
                    goto testExitFrame;
                }
                delay(0xA7D2E4);
                R.s32(a1, R.u32(s1) + 16);
                goto testExitFrame;
            motion548:
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                delay(0xA7D2F8);
                R.s32(a1, R.u32(v0) - 9);
                goto testExitFrame;
            motion236:
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(a1, R.u32(v0) - 4);
            testExitFrame:
                PES6_CALL_NOP(testFrame, 0xA7D310);
                if (!R(v0))
                    goto checkExit;
                R.u64(a0, R(s0));
                PES6_CALL(0xA09690, 0xA7D320);
                g.write<uint16_t>(player + facing, uint16_t(R.u32(v0)));
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v0, 232);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto clearMotion;
                R.s32(v0, 37);
                if (R(v1) == R(v0))
                    goto clearMotion;
                delay(0xA7D34C);
                R.s32(a1, 692);
                goto changeMotion;
            clearMotion:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7D358);
                delay(0xA7D360);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto adjustMotion;
            changeMotion:
                R.s32(a2, 30);
                PES6_CALL(setMotion, 0xA7D368);
                R.s32(a0, g.read<uint32_t>(player + info));
            adjustMotion:
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xA7D374);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkExit:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7D384);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7D394);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E4F0);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                {
                    PES6_BACK(0xA7D244);
                    goto afterKick;
                }
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                R.s32(v0, 0x3F4C0000u);
                R.u64(a0, R(v0) | 0xCCCD);
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                R.s32(v0, g.read<uint32_t>(player + info));
                c->f[0] = g.read<float>(R.u32(v1));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                delay(0xA7E528);
                g.write(R.u32(v0) + 0x28, c->f[0]);
                PES6_BACK(0xA7D244);
                goto afterKick;
            prepareFinish:
                R.u64(a0, R(s0));
            endMotion:
                PES6_CALL_NOP(finishActionMotion, 0xA7E534);
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xA7D2AC);
                    goto chooseFrame;
                }
                delay(0xA7E54C);
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                PES6_BACK(0xA7D2A0);
                goto checkFlags;
            }

            // 0xA7D3A4 — step 82
            Result releaseAtMotionStart()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D3A4);
                if (!checkPassOption(0xA7D3D0, 0xCAB070, 0xA7E554))
                    return Result::Resumed;
                if (!checkTouch(0xA7D478, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7D4C0))
                    return Result::Resumed;
                if (!R(v0))
                    goto checkStart;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7D4D0);
            checkStart:
                R.s32(a0, g.read<uint32_t>(player + info));
                PES6_CALL(atMotionStart, 0xA7D4D8);
                if (R(v0))
                {
                    delay(0xA7D4E0);
                    R.s32(a0, g.read<uint32_t>(player + info));
                    goto motionStarted;
                }
            compareFrames:
                R.s32(v1, g.read<uint32_t>(player + info));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - frameScaleOffset));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[1] = g.read<float>(R.u32(v0));
                R.s32(v0, g.read<uint16_t>(R.u32(v1) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::add(c->f[1], c->f[2]);
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (c->fcr31 & 0x800000)
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xB20F30, 0xA7D524);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E574);
                delay(0xA7E57C);
                R.s32(v0, 3);
                PES6_BACK(0xA7D4A0);
                goto setMovement;
            motionStarted:
                PES6_CALL_NOP(0x2084C0, 0xA7E584);
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto queueRun;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (R(v0))
                    goto queueRun;
                R.s32(v0, 24);
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7E5B4);
                g.write<uint16_t>(player + step, 0);
                PES6_BACK(0xA7D4E8);
                goto compareFrames;
            queueRun:
                R.s32(v0, 128);
                delay(0xA7E5C0);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                PES6_BACK(0xA7D4E8);
                goto compareFrames;
            }

            // 0xA7D534 — step 88
            Result enterRun()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D534);
                if (!checkPassOption(0xA7D560, 0xCAB040, 0xA7E5C8))
                    return Result::Resumed;
                R.u64(a0, R(s0));
                PES6_CALL(0xAB47C0, 0xA7D608);
                if (!checkTouch(0xA7D610, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7D658))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7D660);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.s32(v1, g.read<uint8_t>(player + passType));
            afterReceiver:
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto checkAttribute;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto endMotion;
            checkAttribute:
                R.s32(v0, g.read<uint32_t>(player + info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s2) < R.s(v0));
                if (R(v0))
                    goto endMotion;
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7D6AC);
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7D6B4);
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C040, 0xA7D6C4);
                return finishTick();
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E5E8);
                delay(0xA7E5F0);
                R.s32(v0, 3);
                PES6_BACK(0xA7D638);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E5F8);
                delay(0xA7E600);
                R.s32(v1, g.read<uint8_t>(player + passType));
                PES6_BACK(0xA7D66C);
                goto afterReceiver;
            }

            // 0xA7D6D4 — step 89
            Result waitForFrame24()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D6D4);
                if (!checkTouch(0xA7D6DC, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 24);
                PES6_CALL(testFrame, 0xA7D70C);
                if (!R(v0))
                    goto checkReceiver;
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto loadMotion;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto checkReceiver;
                delay(0xA7D73C);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto clearMotion;
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E608);
                delay(0xA7E610);
                R.s32(v0, 3);
                PES6_BACK(0xA7D704);
                goto setMovement;
            loadMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
            clearMotion:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E620);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7E62C);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkReceiver:
                if (!testReceiverFrame(0xA7E658))
                    return Result::Resumed;
                if (!R(v0))
                    goto endMotion;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7E668);
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7E670);
                PES6_BACK(0xA7DD94);
                return finishTick();
            }

            // 0xA7D744 — step 90
            Result scaleRunMotion()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D744);
                if (!checkTouch(0xA7D74C, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                if (!testReceiverFrame(0xA7D794))
                    return Result::Resumed;
                if (R(v0))
                {
                    delay(0xA7D79C);
                    R.u64(a0, R(s0));
                    goto notifyReceiver;
                }
                R.u64(at, R.s(s1) < R.s(s2));
            afterReceiver:
                if (R(at))
                {
                    delay(0xA7D7A8);
                    R.u64(a0, R(s0));
                    goto updateMotion;
                }
                R.s32(v0, g.read<uint32_t>(player + info));
            checkAttribute:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s2) < R.s(v0));
                if (R(v0))
                    goto checkControl;
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto prepareRun;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto checkControl;
                delay(0xA7D7EC);
                R.u64(a0, R(s0));
                goto beginRun;
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E680);
                delay(0xA7E688);
                R.s32(v0, 3);
                PES6_BACK(0xA7D774);
                goto setMovement;
            notifyReceiver:
                PES6_CALL_NOP(assignReceiver, 0xA7E690);
                delay(0xA7E698);
                R.u64(at, R.s(s1) < R.s(s2));
                PES6_BACK(0xA7D7A8);
                goto afterReceiver;
            updateMotion:
                PES6_CALL_NOP(0xA0AE50, 0xA7E6A0);
                delay(0xA7E6A8);
                R.s32(v0, g.read<uint32_t>(player + info));
                PES6_BACK(0xA7D7B4);
                goto checkAttribute;
            prepareRun:
                R.u64(a0, R(s0));
            beginRun:
                R.s32(a1, 1);
                PES6_CALL(0x27D0B0, 0xA7E6B4);
                R.s32(a2, g.read<uint8_t>(player + team));
                R.s32(a1, 0x590000u);
                R.s32(v0, 0xB30F0000u);
                R.s32(a0, g.read<uint8_t>(player + slot));
                R.s32(a1, R.u32(a1) + 10624);
                R.u64(v0, R(v0) | 0x6353);
                R.s32(v1, R.u32(a2) << 4);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a2) << 3);
                R.s32(a2, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(a0, R.u32(a2) << 8);
                R.s32(v1, R.u32(v1) << 3);
                R.s32(a0, R.u32(a1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(a0, R.u32(v1) + 148);
                R.s32(v1, 0u - R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(a1, R.u32(v1) << 5);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x590000u);
                c->f[0] = g.read<float>(R.u32(v0) + 0x1E70);
                R.s32(v0, R.u32(v1) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                    goto checkControl;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E768);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7E774);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xAD21D0, 0xA7E784);
                if (R(v0))
                {
                    delay(0xA7E78C);
                    R.u64(a0, R(s0));
                    goto updateControl;
                }
                R.s32(v0, R.u32(s1) + 8);
            testRunFrame:
                R.u64(at, R.s(v0) < R.s(s2));
                if (!R(at))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xA7E7A8);
                PES6_BACK(0xA7DD94);
                return finishTick();
            updateControl:
                PES6_CALL_NOP(0xA0C040, 0xA7E7B8);
                delay(0xA7E7C0);
                R.s32(v0, R.u32(s1) + 8);
                PES6_BACK(0xA7E798);
                goto testRunFrame;
            }

            // 0xA7D7F4 — step 91
            Result steerAfterMotion838()
            {
                Touch touch;
                PES6_CALL_NOP(sampleAction, 0xA7D7F4);
                if (!checkTouch(0xA7D7FC, touch))
                    return Result::Resumed;
                if (touch == Touch::None)
                    goto afterTouch;
                if (touch == Touch::Kick)
                    goto kickBall;
            afterKick:
                R.s32(v0, 3);
            setMovement:
                g.write<uint8_t>(player + movementMode, uint8_t(R.u32(v0)));
            afterTouch:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 24);
                PES6_CALL(testFrame, 0xA7D82C);
                if (!R(v0))
                    goto checkReceiver;
                R.s32(v1, g.read<uint8_t>(player + passType));
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto loadMotion;
                R.s32(v0, g.read<uint8_t>(player + passFlags));
                R.u64(v0, R(v0) & 0x4);
                if (!R(v0))
                    goto checkReceiver;
                delay(0xA7D85C);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto clearMotion;
            kickBall:
                PES6_CALL_NOP(kickPass, 0xA7E7C8);
                R.s32(v1, g.read<uint32_t>(player + info));
                R.s32(v0, 838);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xA7E7DC);
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                    goto followBall;
                }
                delay(0xA7E7E4);
                R.s32(v0, 3);
                PES6_BACK(0xA7D824);
                goto setMovement;
            followBall:
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                g.write<uint16_t>(player + desiredTravel, uint16_t(R.u32(v0)));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s0));
                PES6_CALL(steerMotion, 0xA7E7FC);
                PES6_BACK(0xA7D820);
                goto afterKick;
            loadMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
            clearMotion:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xA7E814);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xA7E820);
                R.s32(v0, 128);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
            checkReceiver:
                if (!testReceiverFrame(0xA7E84C))
                    return Result::Resumed;
                if (!R(v0))
                    goto endMotion;
                R.u64(a0, R(s0));
                PES6_CALL(assignReceiver, 0xA7E85C);
            endMotion:
                R.u64(a0, R(s0));
                PES6_CALL(finishActionMotion, 0xA7E864);
                PES6_BACK(0xA7DD94);
                return finishTick();
            }

            // 0xA7D864 — step 128
            Result startRun()
            {
                R.s32(a1, 692);
                if (R(v0) == R(a1))
                    goto readSkill;
                R.s32(a2, 2);
                PES6_CALL(setMotion, 0xA7D870);
            readSkill:
                R.s32(a2, g.read<uint8_t>(player + team));
                R.s32(a0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + slot));
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(a1, 50);
                R.s32(v0, R.u32(a2) << 4);
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(a2) << 3);
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(a2) << 8);
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x70));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA7D8C0);
                R.s32(a0, 99);
                R.s32(v1, 0x55550000u);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.u64(v1, R(v1) | 0x5556);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                multiply(v1, v0);
                R.s32(v1, R.u32(v0) >> 31);
                R.u64(v0, c->hi);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xA7D8EC);
                R.s32(a0, R.u32(v0) + 32);
                PES6_CALL(0x2AE670, 0xA7D8F4);
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
                R.s32(v1, g.read<uint8_t>(player + state50));
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    delay(0xA7D908);
                    R.u64(a0, R(s0));
                    goto firstHeading;
                }
                R.s32(v1, g.read<int16_t>(player + attackSign));
                R.s32(v0, 0x46260000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    goto secondHeading;
                R.s32(a2, g.read<uint8_t>(player + team));
                R.s32(a0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + slot));
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(a1, 40);
                R.s32(v0, R.u32(a2) << 4);
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(a2) << 3);
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(a2) << 8);
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x81));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA7D988);
                delay(0xA7D990);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
                if (int32_t(R.u32(v0)) >= 0)
                    goto randomHeading;
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            randomHeading:
                R.u64(a0, R(v1) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xA7D9A4);
                if (R(v0))
                    goto secondHeading;
                R.s32(a1, g.read<uint16_t>(player + heading2A));
                R.s32(a0, g.read<uint16_t>(player + ballBearing));
                PES6_CALL(coarseDistance, 0xA7D9B8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (R(at))
                    goto secondHeading;
                R.s32(v0, g.read<uint16_t>(player + heading2A));
                g.write<uint16_t>(player + desiredTravel, uint16_t(R.u32(v0)));
            nextStep:
                R.s32(v0, g.read<uint16_t>(player + step));
                R.s32(v0, R.u32(v0) + 1);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return advanceRun();
            firstHeading:
                PES6_CALL_NOP(0xA9C640, 0xA7E874);
                delay(0xA7E87C);
                g.write<uint16_t>(player + desiredTravel, uint16_t(R.u32(v0)));
                PES6_BACK(0xA7D9D8);
                goto nextStep;
            secondHeading:
                R.u64(a0, R(s0));
                PES6_CALL(0xA9C660, 0xA7E884);
                delay(0xA7E88C);
                g.write<uint16_t>(player + desiredTravel, uint16_t(R.u32(v0)));
                PES6_BACK(0xA7D9D8);
                goto nextStep;
            }

            // 0xA7D9E4 — step 129
            Result advanceRun()
            {
                R.s32(a0, g.read<uint16_t>(player + desiredTravel));
                R.s32(a1, 2048);
                PES6_CALL(0xBBB990, 0xA7D9E8);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.read<float>(player + posX);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(R.u32(v0) + 0x1454, c->f[0]);
                R.s32(a0, g.read<uint16_t>(player + desiredTravel));
                R.s32(a1, 2048);
                PES6_CALL(0xBBB9C0, 0xA7DA0C);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[0] = g.read<float>(player + posZ);
                R.u64(a0, R(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, 6144);
                R.u64(a2, 0);
                R.s32(a3, 1);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(R.u32(v1) + 0x145C, c->f[0]);
                R.s32(a1, g.read<uint8_t>(player + speedAdjustment));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xAAE520, 0xA7DA4C);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA997C0, 0xA7DA60);
                R.s32(v0, g.read<uint8_t>(player + countdown));
                if (R(v0))
                    return finishTick();
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v0) << 2);
                g.write<uint8_t>(player + countdown, uint8_t(R.u32(v0)));
                R.s32(v0, g.read<uint16_t>(player + step));
                R.s32(v0, R.u32(v0) + 1);
                delay(0xA7DA8C);
                g.write<uint16_t>(player + step, uint16_t(R.u32(v0)));
                return finishTick();
            }

            // 0xA7DA94 — step 130
            Result finishRun()
            {
                R.s32(a1, 2048);
                PES6_CALL(0xBBB990, 0xA7DA94);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.read<float>(player + posX);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(R.u32(v0) + 0x1454, c->f[0]);
                R.s32(a0, g.read<uint16_t>(player + desiredTravel));
                R.s32(a1, 2048);
                PES6_CALL(0xBBB9C0, 0xA7DAB8);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(a2, 1);
                c->f[0] = g.read<float>(player + posZ);
                R.u64(a0, R(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(R.u32(v0) + 0x145C, c->f[0]);
                R.s32(a1, g.read<uint32_t>(player + state58));
                R.u64(a3, R(a2));
                PES6_CALL(0xAAE520, 0xA7DAE4);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA997C0, 0xA7DAF8);
                R.s32(a1, g.read<uint16_t>(player + desiredTravel));
                R.s32(a0, g.read<uint16_t>(player + facing));
                PES6_CALL(coarseDistance, 0xA7DB04);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                    return finishTick();
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v0) == R(v1))
                    goto checkRun;
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E1A));
                if (R(v0) == R(v1))
                    goto checkRun;
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E1B));
                if (R(v0) == R(v1))
                    goto checkRun;
            chooseExit:
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7DB50);
                R.s32(v1, 1);
                if (R(v0) != R(v1))
                {
                    delay(0xA7DB5C);
                    R.s32(v0, 24);
                    goto recover;
                }
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v1)));
                delay(0xA7DB68);
                g.write<uint16_t>(player + step, 0);
                return finishTick();
            recover:
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7DB74);
                g.write<uint16_t>(player + step, 0);
                return finishTick();
            checkRun:
                R.s32(v1, g.read<uint8_t>(player + state50));
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                    goto checkBallMode;
                R.s32(v1, g.read<int16_t>(player + attackSign));
                R.s32(v0, 0x46500000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[3] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[3], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(v1, g.read<uint8_t>(player + side));
                R.s32(v0, 0x590000u);
                R.s32(v0, R.u32(v0) + 7824);
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[0], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[3], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                c->f[0] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xA7E910);
                    R.s32(v0, 0u - R.u32(v0));
                    goto checkWidth;
                }
            checkWidth:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x45120000u);
                R.u64(v0, R(v0) | 0x8000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    goto checkBallMode;
                R.s32(v0, 0x463C0000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[3], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
            checkBallMode:
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, 14);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(v0, 13);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(v0, 11);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(s3, g.read<uint8_t>(player + team));
                R.s32(v0, 0x590000u);
                R.s32(a3, g.read<uint8_t>(player + slot));
                R.s32(v0, R.u32(v0) + 10624);
                R.s32(s2, g.read<uint8_t>(player + countdown));
                R.s32(a1, 40);
                R.s32(v1, R.u32(s3) << 4);
                R.s32(a0, R.u32(v1) - R.u32(s3));
                R.s32(a2, R.u32(a3) << 4);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(a2, R.u32(a2) - R.u32(a3));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 8);
                R.s32(a0, R.u32(a2) << 3);
                R.s32(a0, R.u32(a0) - R.u32(a2));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x81));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA7E9D4);
                R.u64(s1, R(v0));
                R.u64(a0, R(s0));
                PES6_CALL(0x90B990, 0xA7E9E0);
                R.u64(a0, R(v0) & 0xFF);
                R.s32(v0, 0x590000u);
                R.s32(v0, R.u32(v0) + 7918);
                R.s32(v1, R.u32(v0) + R.u32(s3));
                R.s32(v1, g.read<uint8_t>(R.u32(v1)));
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v1, R.u32(v1) - 2);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(s1) + R.u32(v1));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(v0, R.s(s2) < R.s(v0));
                if (R(v0))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (!R(v1))
                    goto checkControl;
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    delay(0xA7EA44);
                    R.s32(a0, 1);
                    goto secondActor;
                }
                R.s32(v0, 23);
                divideActorId();
                R.u64(a0, c->hi);
            secondActor:
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    delay(0xA7EA5C);
                    R.s32(s1, 1);
                    goto actorPair;
                }
                R.s32(v0, 23);
                divideActorId();
                R.u64(s1, c->hi);
            actorPair:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000u);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 6736);
                R.s32(v1, R.u32(v1) << 6);
                R.u64(a1, R(s0));
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(0x9B33F0, 0xA7EA88);
                R.s32(a0, R.u32(s1) << 3);
                R.s32(v1, 0x590000u);
                R.s32(a0, R.u32(a0) + R.u32(s1));
                R.u64(a1, R(v0));
                R.s32(v1, R.u32(v1) - 6698);
                R.s32(v0, R.u32(a0) << 6);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(a0, g.read<uint16_t>(R.u32(v0)));
                PES6_CALL(headingDistance, 0xA7EAAC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 24577);
                if (R(at))
                    goto checkControl;
                R.s32(v1, 0x590000u);
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x1E24));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.u64(at, R(v0) < R(v1));
                if (R(at))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
            checkControl:
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7EAE0);
                R.s32(v1, 1);
                if (R(v0) == R(v1))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                PES6_CALL_NOP(0xA07B40, 0xA7EAF4);
                if (!R(v0))
                {
                    PES6_BACK(0xA7DB50);
                    goto chooseExit;
                }
                R.s32(v0, g.read<uint8_t>(player + countdown));
                if (R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                PES6_BACK(0xA7DB50);
                goto chooseExit;
            }

            // 0xA7DB7C — step 144
            Result trackBall()
            {
                c->f[1] = g.read<float>(player + state9C);
                R.s32(v0, 0xC6520000u);
                R.u64(v0, R(v0) | 0x2400);
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                g.write(R.u32(v1) + 0x1454, c->f[1]);
                c->f[1] = g.read<float>(player + aimBearing);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                g.write(R.u32(v0) + 0x145C, c->f[1]);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                delay(0xA7DBB8);
                R.s32(v1, R.u32(v0) + 5204);
                if (c->fcr31 & 0x800000)
                    goto clampTarget;
                R.s32(v0, 0x46520000u);
                R.u64(v0, R(v0) | 0x2400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000)
                    goto targetDistance;
                g.write(R.u32(v1), c->f[0]);
            targetDistance:
                g.write<uint8_t>(player + timer46, 0);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s0));
                PES6_CALL(distanceSquaredTo, 0xA7DC00);
                if (int32_t(R.u32(v0)) < 0)
                {
                    delay(0xA7DC08);
                    R.s32(v1, R.u32(v0) >> 1);
                    goto convertUnsigned;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA7DC14);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto takeRoot;
            convertUnsigned:
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            takeRoot:
                PES6_CALL_NOP(squareRoot, 0xA7DC34);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a0, R(s0));
                R.s32(a2, 64);
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0FC40, 0xA7DC4C);
                if (!R(v0))
                {
                    delay(0xA7DC54);
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                    goto targetAngle;
                }
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(0xA99F00, 0xA7DC60);
                if (!R(v0))
                    goto loadBall;
                R.s32(a1, g.read<uint16_t>(player + ballBearing));
                R.u64(a0, R(s0));
                R.s32(a2, 1);
                PES6_CALL(0xA11DD0, 0xA7DC78);
                delay(0xA7DC80);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                goto followTarget;
            targetAngle:
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s0));
                PES6_CALL(angleTo, 0xA7DC90);
                R.u64(s2, R(v0) & 0xFFFF);
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7DC9C);
                R.s32(v1, 1);
                if (R(v0) != R(v1))
                {
                    delay(0xA7DCA8);
                    R.s32(v0, g.read<uint16_t>(player + heading2A));
                    goto compareHeading;
                }
                R.s32(v0, g.read<uint16_t>(player + heading2A));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(v0, R(v0) & 0xFFFF);
            compareHeading:
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0xA7DCC4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    goto useBearing;
                R.s32(a0, g.read<uint16_t>(player + facing));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xA7DCE0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (!R(at))
                    goto useBearing;
                R.u64(t0, R(s1));
                R.u64(a0, R(s0));
                R.u64(a1, R(s2));
                R.u64(a2, R(s2));
                R.s32(a3, 6400);
                PES6_CALL(0xAF8870, 0xA7DD08);
                goto loadBall;
            useBearing:
                R.s32(a2, g.read<uint16_t>(player + ballBearing));
                R.u64(a1, R(s2));
                R.u64(t0, R(s1));
                R.u64(a0, R(s0));
                R.s32(a3, 6400);
                PES6_CALL(0xAA8B90, 0xA7DD28);
            loadBall:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
            followTarget:
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA997C0, 0xA7DD3C);
                R.s32(v0, 0x590000u);
                R.s32(v1, 0x40000000u);
                c->f[1] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    goto checkCountdown;
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, 1);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) != R(v0))
                    goto checkCountdown;
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7DD78);
                R.s32(v1, 1);
                if (R(v0) != R(v1))
                    goto checkCountdown;
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v1)));
                g.write<uint16_t>(player + step, 0);
                return finishTick();
            clampTarget:
                delay(0xA7EB18);
                g.write(R.u32(v1), c->f[0]);
                PES6_BACK(0xA7DBE0);
                goto targetDistance;
            checkCountdown:
                R.s32(s1, g.read<uint8_t>(player + countdown));
                R.s32(a0, 64);
                PES6_CALL(0x2AE670, 0xA7EB24);
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.s32(v1, g.read<uint8_t>(player + state48));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    delay(0xA7EB40);
                    R.s32(a0, 1);
                    goto actorAddress;
                }
                R.s32(v0, 23);
                divideActorId();
                R.u64(a0, c->hi);
            actorAddress:
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v1, 0x590000u);
                R.s32(a0, R.u32(v0) + R.u32(a0));
                R.s32(v1, R.u32(v1) - 6736);
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(a0) << 6);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                delay(0xA7EB70);
                R.s32(s1, R.u32(v1) + R.u32(a0));
                if (R(v0))
                    goto checkRange;
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, 1);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) == R(v0))
                    goto checkRange;
                R.s32(s2, g.read<uint8_t>(player + countdown));
                R.s32(a0, 64);
                PES6_CALL(0x2AE670, 0xA7EB90);
                R.u64(at, R.s(v0) < R.s(s2));
                if (R(at))
                    goto checkRange;
            recover:
                R.s32(v0, 24);
            changeClass:
                g.write<uint8_t>(player + actionClass, uint8_t(R.u32(v0)));
                delay(0xA7EBAC);
                g.write<uint16_t>(player + step, 0);
                PES6_BACK(0xA7DD94);
                return finishTick();
            checkRange:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - ballOffset));
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s0));
                PES6_CALL(distanceSquaredTo, 0xA7EBD0);
                R.u64(at, R(v0) < 16385);
                if (R(at))
                {
                    PES6_BACK(0xA7EBA4);
                    goto recover;
                }
                R.s32(v1, g.read<uint8_t>(R.u32(s1) + 0x48));
                R.s32(v0, g.read<uint8_t>(player + actorId));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xA7EBA4);
                    goto recover;
                }
                R.s32(a1, g.read<uint16_t>(player + desiredTravel));
                R.s32(a0, g.read<uint16_t>(player + facing));
                PES6_CALL(coarseDistance, 0xA7EBF8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                R.s32(v1, g.read<int16_t>(player + attackSign));
                R.s32(v0, 0x46500000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA7EBA4);
                    goto recover;
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7EC40);
                R.s32(v1, 1);
                if (R(v0) == R(v1))
                {
                    PES6_BACK(0xA7EBA4);
                    goto recover;
                }
                R.s32(v0, g.read<uint8_t>(player + countdown));
                if (!R(v0))
                {
                    PES6_BACK(0xA7EBA4);
                    goto recover;
                }
                PES6_CALL_NOP(0xA07B40, 0xA7EC60);
                if (R(v0))
                {
                    PES6_BACK(0xA7DD94);
                    return finishTick();
                }
                delay(0xA7EC70);
                R.s32(v0, 24);
                PES6_BACK(0xA7EBA8);
                goto changeClass;
            }

            // 0xA7DD94 — common exit
            Result finishTick()
            {
                R.u64(a0, R(s0));
                PES6_CALL_NOP(0xAABED0, 0xA7DD98);
                R.u64(a0, R(s0));
                PES6_CALL(0xAA1110, 0xA7DDA0);
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(player + actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0))
                    goto updateCharge;
                R.u64(a0, R(s0));
                PES6_CALL(0xA09950, 0xA7DDBC);
                if (R(v0))
                    goto updateCharge;
                R.s32(v0, g.read<uint8_t>(player + state10));
                if (!R(v0))
                    goto updateCharge;
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - ballOffset));
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x6E));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                g.write<uint8_t>(player + timer46, uint8_t(R.u32(v0)));
            updateCharge:
                R.u64(a0, R(s0));
                PES6_CALL(updateActionCharge, 0xA7DDF0);
                R.s32(a1, g.read<uint8_t>(player + passMode));
                R.u64(a0, R(s0));
                PES6_CALL(0xADA160, 0xA7DDFC);
                delay(0xA7DE04);
                return Frame{g, 0x50, 0x40, 4, 0}.leafReturn(0xA7EC88);
            }

            // The comparison chain leaves the matching step in v1, or 2 on
            // zero and unknown steps. Only taken likely branches run the slot.
            Result tick()
            {
                if (!Frame{g, 0x50, 0x40, 4, 0}.enter())
                    return Result::Declined;
                R.s32(a1, 1);
                R.u64(s0, R(a0));
                PES6_CALL(setAttentionMode, 0xA7C0AC);
                R.u64(a0, R(s0));
                R.s32(a1, -400);
                PES6_CALL(0xA99360, 0xA7C0B8);

                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(v1, 144);
                R.s32(v0, g.read<uint16_t>(player + step));
                const int32_t frame = ps2::truncToInt(g.read<float>(R.u32(a0) + 0x38));
                c->f[0] = std::bit_cast<float>(frame);
                const uint32_t attributes = g.read<uint32_t>(R.u32(a0) + 4);
                R.s32(a1, g.read<uint16_t>(attributes + 8));
                R.s32(s2, frame);
                delay(0xA7C0E0);
                R.s32(s1, R.u32(a1) * 2);
                switch (R.u32(v0))
                {
                case 144:
                    return trackBall();
                case 130:
                    R.s32(v1, 130);
                    delay(0xA7C0EC);
                    R.s32(a0, g.read<uint16_t>(player + desiredTravel));
                    return finishRun();
                case 129:
                    R.s32(v1, 129);
                    return advanceRun();
                case 128:
                    R.s32(v1, 128);
                    delay(0xA7C104);
                    R.s32(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                    return startRun();
                case 91:
                    R.s32(v1, 91);
                    delay(0xA7C110);
                    R.u64(a0, R(s0));
                    return steerAfterMotion838();
                case 90:
                    R.s32(v1, 90);
                    delay(0xA7C11C);
                    R.u64(a0, R(s0));
                    return scaleRunMotion();
                case 89:
                    R.s32(v1, 89);
                    delay(0xA7C128);
                    R.u64(a0, R(s0));
                    return waitForFrame24();
                case 88:
                    R.s32(v1, 88);
                    delay(0xA7C134);
                    R.u64(a0, R(s0));
                    return enterRun();
                case 82:
                    R.s32(v1, 82);
                    delay(0xA7C140);
                    R.u64(a0, R(s0));
                    return releaseAtMotionStart();
                case 80:
                    R.s32(v1, 80);
                    delay(0xA7C14C);
                    R.u64(a0, R(s0));
                    return adjustKickSpeed();
                case 66:
                    R.s32(v1, 66);
                    delay(0xA7C158);
                    R.u64(a0, R(s0));
                    return selectExitMotion();
                case 56:
                    R.s32(v1, 56);
                    return finishAndCheckControl();
                case 65:
                    R.s32(v1, 65);
                    return finishAndCheckControl();
                case 64:
                    R.s32(v1, 64);
                    delay(0xA7C17C);
                    R.u64(a0, R(s0));
                    return completeTouch();
                case 49:
                    R.s32(v1, 49);
                    delay(0xA7C188);
                    R.u64(a0, R(s0));
                    return changePassMotion();
                case 48:
                    R.s32(v1, 48);
                    delay(0xA7C194);
                    R.u64(a0, R(s0));
                    return alignAfterKick();
                case 33:
                    R.s32(v1, 33);
                    return chooseFollowThrough();
                case 19:
                    R.s32(v1, 19);
                    return chooseFollowThrough();
                case 17:
                    R.s32(v1, 17);
                    delay(0xA7C1B8);
                    R.u64(a0, R(s0));
                    return followMotion210();
                case 32:
                    R.s32(v1, 32);
                    return playToFrame24();
                case 16:
                    R.s32(v1, 16);
                    return playToFrame24();
                case 1:
                    R.s32(v1, 1);
                    return approachBall();
                case 3:
                    R.s32(v1, 3);
                    return preparePass(3);
                case 2:
                    R.s32(v1, 2);
                    return preparePass(2);
                case 0:
                    R.s32(v1, 2);
                    delay(0xA7C1FC);
                    g.write<uint8_t>(player + passMode, 0);
                    return preparePass(0);
                default:
                    R.s32(v1, 2);
                    delay(0xA7C204);
                    return finishTick();
                }
            }
        };

        Result pass(Guest &g)
        {
            return Pass{g, g.ctx(), Regs{g.ctx()}, g.reg(a0)}.tick();
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass5Rewrites()
    {
        Rewrite r{"Pes6Player_Pass", "class5", 0xA7C090, pass,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
