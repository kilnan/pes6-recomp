// game.ovl 0xB18620, class 14 of the player action tick (0xACFAB0).
// The actor loop 0x27AB50 -> 0x27ADB0 -> 0x1314F0 advances the clip,
// 0x130370 selects its interval, 0x130BC0/0x1304E0 load the keys and
// 0x1316F0 interpolates the local pose. First touch uses that clip clock.
//
// Hex offsets. MatchPlayer (58E5B0 + id*240) points at animation info
// through +04. Info +30 is the motion id, +38 the float frame, +04 the
// attributes pointer. s0 holds the truncated frame, s8 twice attributes+08
// (u16). The late kick test also doubles the byte at attributes+03.
// +11 slot and +12 team select 592980 + team*6900 + slot*348. Skill +80
// uses its low seven bits. s3 holds the first scaled rating, s2 the
// complement to 99 of a second sample. s1 starts with ball bearing +10C.
// +16 is the class, +18 the u16 step, +1A the queued action. +26/+28/+2C
// are facing, travel and desired travel in turns of 65536. Ball at gp-7DFC,
// heading at ball+58. 591E4C identifies the player with the ball at foot.
//
// Step numbers below are decimal. The switch jumps backwards even for
// step zero. Out-of-line paths retain their original checkpoints on rejoin.
// The B0-byte frame saves f20 at +00, s0..s8 at +10..+90 and ra at +A0.

#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <initializer_list>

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
                // ra was restored in the branch slot at B1E444.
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

        // A nonempty delay slot records its branch PC. Keep the last such PC
        // visible at each stop, including calls and back edges with nop slots.
#define PES6_CALL_NOP(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_CALL(target, site) do { delay(site); PES6_CALL_NOP(target, site); } while (0)
#define PES6_BACK(head) do { if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t kBallOwner = 0x591E4C;  // u8 actor id
        constexpr uint32_t kPadDirKeys = 0x591E7C; // u32 direction bits from commands

        enum Field : uint32_t
        {
            actorId = 0x0,
            info = 0x4,
            slot = 0x11,
            team = 0x12,
            side = 0x13,
            actionClass = 0x16,
            step = 0x18,
            queuedAction = 0x1A,
            speed = 0x1C,
            savedSpeed = 0x20,
            controlMode = 0x24,
            facing = 0x26,
            travel = 0x28,
            desiredTravel = 0x2C,
            brakingTurn = 0x2E,
            desiredFacing = 0x30,
            turnStep = 0x38,
            savedHeading = 0x42,
            state4A = 0x4A,
            state4D = 0x4D,
            touchCounter = 0x4F,
            state50 = 0x50,
            state54 = 0x54,
            state58 = 0x58,
            speedAdjustment = 0x5C,
            countdown = 0x62,
            movementMode = 0x66,
            aimBearing = 0xA0,
            commands = 0xB0,
            posX = 0xE0,
            posZ = 0xE8,
            velocityX = 0xF0,
            velocityZ = 0xF8,
            ballBearing = 0x10C,
        };

        enum Routine : uint32_t
        {
            sampleAction = 0x937180,
            turnAtTickRate = 0x9B3220,
            testFrame = 0x207D80,
            atMotionStart = 0x207D10,
            testMotionFrame = 0x207E20,
            setMotion = 0x209A00,
            setAttentionMode = 0x27A600,
            setBallMotion = 0x284E60,
            copyTouchAttributes = 0x287120,
            scaleAttribute = 0x288670,
            sampleMovement = 0x930240,
            switchPlayer = 0x9983C0,
            eightWayHeading = 0x99DFF0,
            headingDistance = 0x9B3070,
            coarseDistance = 0x9B30B0,
            turnToward = 0x9B32D0,
            angleTo = 0x9B3480,
            bearingBetween = 0x9B34C0,
            tryDribbleTransition = 0x9F9150,
            turnToDesiredTravel = 0xA00960,
            updateActionCharge = 0xA009E0,
            startKick = 0xA01560,
            applyQueuedAction = 0xA02030,
            testActionChange = 0xA02250,
            usesImmediateMotionSpeed = 0xA08020,
            minSigned = 0xA13E50,
            checkBallState = 0xA196E0,
            checkRunSpeed = 0xA97CD0,
            checkDribbleMotion = 0xA9BB70,
            assignContestResponse = 0xA9E2C0,
            tryContestedApproach = 0xAAC150,
            prepareKickMotion = 0xAB87A0,
            steerMotion = 0xB046A0,
            randomRange = 0xBBB8C0,
        };

        struct TrapBall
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

            // The comparison chain leaves the matched id (or the final candidate)
            // in the scratch register, visible at the next guest call.
            bool motionIn(int scratch, uint64_t motion, std::initializer_list<uint32_t> ids)
            {
                for (uint32_t id : ids)
                {
                    R.s32(scratch, id);
                    if (motion == id)
                        return true;
                }
                return false;
            }

            void multiply(int lhs, int rhs, int dest = 0)
            {
                const int64_t product = int64_t(int32_t(R.u32(lhs))) * int32_t(R.u32(rhs));
                c->lo = int32_t(product);
                c->hi = int32_t(product >> 32);
                if (dest)
                    R.s32(dest, uint32_t(product));
            }

            uint32_t byte(uint32_t field) const { return g.read<uint8_t>(player + field); }
            uint32_t half(uint32_t field) const { return g.read<uint16_t>(player + field); }
            uint32_t word(uint32_t field) const { return g.read<uint32_t>(player + field); }
            void setStep(uint32_t next) { g.write<uint16_t>(player + step, uint16_t(next)); }

            uint32_t ball() const { return g.read<uint32_t>(R.u32(gp) - 0x7DFC); }

            void divide(int32_t dividend, int32_t divisor)
            {
                if (!divisor)
                {
                    c->lo = dividend < 0 ? 1 : ~uint64_t(0);
                    c->hi = dividend;
                    return;
                }
                // Widen first so INT_MIN / -1 wraps to the guest word.
                c->lo = int32_t(int64_t(dividend) / divisor);
                c->hi = int64_t(dividend) % divisor;
            }

            // The two calls use different argument registers for the team index.
            // Re-read both indices after the first call, including the raw skill in v0.
            void readTouchSkill(bool first)
            {
                const uint32_t teamIndex = byte(team);
                const uint32_t squad = 0x592980 + teamIndex * 0x6900;
                if (first)
                {
                    R.s32(a2, 0x592980);
                    R.s32(a3, teamIndex);
                }
                else
                    R.s32(a2, teamIndex * 105);
                R.s32(v1, squad);
                R.s32(v0, g.read<uint8_t>(squad + byte(slot) * 0x348 + 0x80));
                R.u64(a0, R(v0) & 0x7F);
                R.s32(a1, 40);
            }

            Result dispatch()
            {
                R.u64(s4, R(a0));
                readTouchSkill(true);
                PES6_CALL(scaleAttribute, 0xB1869C);
                R.u64(s3, R(v0));
                readTouchSkill(false);
                PES6_CALL(scaleAttribute, 0xB186F0);
                R.s32(v1, 99);
                R.s32(s2, 99u - R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(setAttentionMode, 0xB18704);
                R.s32(v0, word(info));
                R.s32(v1, 1);
                g.write<uint8_t>(R.u32(v0) + 0x5B, 1);
                R.s32(s1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a1, -300);
                PES6_CALL(0xA99360, 0xB18720);
                R.u64(a0, R(s4));
                PES6_CALL(0xAABED0, 0xB18728);

                const uint32_t motionInfo = word(info);
                const uint32_t attributes = g.read<uint32_t>(motionInfo + 4);
                const int32_t frame = ps2::truncToInt(g.read<float>(motionInfo + 0x38));
                c->f[0] = std::bit_cast<float>(frame);
                R.s32(s0, frame);
                R.s32(s8, 2 * g.read<uint16_t>(attributes + 8));
                delay(0xB1874C);
                if (byte(controlMode))
                {
                    R.s32(a0, 2 * byte(side));
                    const uint32_t pair = 0x591E4F + R.u32(a0);
                    const uint32_t id = byte(actorId);
                    if (id != g.read<uint8_t>(pair) && id == g.read<uint8_t>(pair + 1))
                    {
                        g.write<uint32_t>(kPadDirKeys, 0);
                        delay(0xB187A0);
                        g.write<uint32_t>(player + commands, word(commands) | 0x200);
                    }
                }

                R.s32(v0, half(step));
                // The comparison chain leaves the matching step in v1, or its
                // final candidate (8) on a miss. Preserve it at the checkpoint.
                R.s32(v1, R.u32(v0));
                switch (R.u32(v0))
                {
                case 192:
                    PES6_BACK(0xB1E338);
                    return checkLateKick();
                case 176:
                    PES6_BACK(0xB1DD18);
                    return finishMovingTouch();
                case 160:
                    delay(0xB1E468);
                    R.s32(a0, word(info));
                    PES6_BACK(0xB1CB84);
                    return prepareMovingKick();
                case 144:
                    PES6_BACK(0xB1C620);
                    return redirectTouch();
                case 131:
                    delay(0xB1E480);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xB1C42C);
                    return switchDuringTurn();
                case 130:
                    delay(0xB1E48C);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xB1C2D8);
                    return switchAfterContest();
                case 129:
                    PES6_BACK(0xB1BC80);
                    return approachContestedBall();
                case 128:
                    delay(0xB1E4A4);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xB1B9B4);
                    return chooseContestMotion();
                case 112:
                    delay(0xB1E4B0);
                    R.s32(a1, half(turnStep));
                    PES6_BACK(0xB1B7A8);
                    return turnAndCollect();
                case 64:
                    delay(0xB1E4BC);
                    g.write<uint8_t>(player + state4D, 0);
                    PES6_BACK(0xB1B664);
                    return checkRecovery();
                case 48:
                    PES6_BACK(0xB1B5DC);
                    return waitForKickWindow();
                case 33:
                case 32:
                    PES6_BACK(0xB1B590);
                    return followBallHeading();
                case 21:
                    PES6_BACK(0xB1B0F0);
                    return followThrough();
                case 20:
                    PES6_BACK(0xB1AAEC);
                    return steerAfterTouch();
                case 19:
                    PES6_BACK(0xB1A57C);
                    return turnIntoTouch();
                case 18:
                    PES6_BACK(0xB1A0D0);
                    return steerTowardBall();
                case 17:
                    PES6_BACK(0xB19F1C);
                    return releaseOrDribble();
                case 16:
                    PES6_BACK(0xB19754);
                    return settleTouchAndDribble();
                case 8:
                    delay(0xB1E534);
                    R.u64(at, R.s(s8) < R.s(s0));
                    PES6_BACK(0xB187A8);
                    return receiveIncomingBall();
                default:
                    R.s32(v1, 8);
                    PES6_BACK(0xB1E3A8);
                    return finishTick();
                }
            }

            // 0xB187A8  Step 8
            Result receiveIncomingBall()
            {
                if (!R(at))
                {
                    delay(0xB187A8);
                    R.s32(a1, half(turnStep));
                    goto turnBeforeContact;
                }
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto setMovementMode;
                R.s32(v1, ball());
                R.s32(v0, 11);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) == R(v0))
                    goto setMovementMode;
                g.write<uint8_t>(player + movementMode, 0);

            LB187DC:
                R.s32(v0, word(info));
                R.s32(v1, 854);
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(a0) == R(v1))
                    goto LB18984;
                R.s32(v1, 856);
                if (R(a0) == R(v1))
                    goto LB18984;
                if (motionIn(v1, R(a0), {846, 876, 866, 855, 851}))
                    goto LB18974;
                if (motionIn(v1, R(a0), {853, 861}))
                    goto LB18968;
                R.s32(v1, 862);
                if (R(a0) == R(v1))
                {
                    delay(0xB18854);
                    c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                    goto LB18928;
                }
                R.s32(v1, 793);
                if (R(a0) == R(v1))
                {
                    delay(0xB18860);
                    c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                    goto LB188D8;
                }
                R.s32(v1, 852);
                if (R(a0) == R(v1))
                {
                    delay(0xB1886C);
                    R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x2D));
                    goto LB188A4;
                }
                if (motionIn(v0, R(a0), {356, 486}))
                    goto LB18894;
                delay(0xB1888C);
                R.u64(at, R.s(s0) < 20);
                goto LB189FC;

            LB18894:
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB18894);
                delay(0xB1889C);
                R.s32(a0, word(info));
                goto LB18A28;

            LB188A4:
                R.s32(a0, 1);
                R.s32(v1, -1);
                R.s32(v0, half(turnStep));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xB188C8);
                goto LB18A24;

            LB188D8:
                R.s32(v0, 0x41600000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB18918;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB18918;
                R.s32(a0, half(ballBearing));
                R.s32(a1, half(facing));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0xB1890C);
                g.write<uint16_t>(player + facing, R.u32(v0));

            LB18918:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB18918);
                goto LB18A24;

            LB18928:
                R.s32(v0, 0x41F00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB18968;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB18968;
                R.s32(a0, half(ballBearing));
                R.s32(a1, half(facing));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0xB1895C);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));

            LB18968:
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1896C);

            LB18974:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB18974);
                goto LB18A24;

            LB18984:
                R.u64(v1, R(a0) & 0xFFFF);
                R.s32(a0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                c->f[1] = ps2::fromInt(int32_t(R.u32(v0)));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                    goto LB189E0;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB189E0;
                R.s32(a0, half(ballBearing));
                R.s32(a1, half(facing));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0xB189D4);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));

            LB189E0:
                R.u64(a0, R(s4));
                R.s32(a1, 1024);
                PES6_CALL(turnToDesiredTravel, 0xB189E4);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB189EC);
                goto LB18A24;

            LB189FC:
                if (!R(at))
                {
                    delay(0xB189FC);
                    R.s32(a0, half(ballBearing));
                    goto LB1E584;
                }

            LB18A04:
                R.u64(a0, R(s4));
                R.s32(a1, 4352);
                PES6_CALL(0xA10A30, 0xB18A08);
                R.u64(a1, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, byte(speedAdjustment));
                R.s32(a2, R.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0xB18A1C);

            LB18A24:
                R.s32(a0, word(info));

            LB18A28:
                PES6_CALL_NOP(testMotionFrame, 0xB18A28);
                if (!R(v0))
                    goto LB19490;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB18A3C);
                if (!R(v0))
                    goto LB19490;
                R.s32(a0, word(info));
                R.s32(v0, 356);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB18A58);
                    R.s32(s1, half(facing));
                    if (taken)
                        goto LB19148;
                }
                R.s32(v0, 486);
                if (R(v1) == R(v0))
                {
                    delay(0xB18A64);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB19120;
                }
                R.s32(v0, 793);
                if (R(v1) == R(v0))
                {
                    delay(0xB18A70);
                    R.u64(a0, R(s4));
                    goto LB19098;
                }
                R.s32(v0, 846);
                if (R(v1) == R(v0))
                {
                    delay(0xB18A7C);
                    R.s32(a0, byte(speedAdjustment));
                    goto LB19080;
                }
                R.s32(v0, 851);
                if (R(v1) == R(v0))
                {
                    delay(0xB18A88);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB19054;
                }
                R.s32(v0, 853);
                if (R(v1) == R(v0))
                {
                    delay(0xB18A94);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB1900C;
                }
                R.s32(v0, 855);
                if (R(v1) == R(v0))
                {
                    delay(0xB18AA0);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18FCC;
                }
                R.s32(v0, 852);
                if (R(v1) == R(v0))
                {
                    delay(0xB18AAC);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18F5C;
                }
                R.s32(v0, 856);
                if (R(v1) == R(v0))
                {
                    delay(0xB18AB8);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18EAC;
                }
                R.s32(v0, 854);
                if (R(v1) == R(v0))
                {
                    delay(0xB18AC4);
                    R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18E54;
                }
                R.s32(v0, 862);
                if (R(v1) == R(v0))
                {
                    delay(0xB18AD0);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18DE4;
                }
                R.s32(v0, 861);
                if (R(v1) == R(v0))
                {
                    delay(0xB18ADC);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB18D68;
                }
                if (motionIn(v0, R(v1), {876, 866}))
                    goto LB18B04;
                delay(0xB18AFC);
                R.s32(v0, word(speed));
                goto LB19174;

            LB18B04:
                R.s32(v0, ball());
                R.u64(a1, R(s1));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB18B18);
                R.s32(v1, word(speed));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a0, R.u32(v0) << 1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB18B2C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB18B3C;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB18B3C:
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.s32(a1, 6912);
                PES6_CALL(minSigned, 0xB18B40);
                R.u64(s5, R(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0EB90, 0xB18B50);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB18B58);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LB18B68;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);

            LB18B68:
                R.s32(a1, half(facing));
                R.s32(s6, R.u32(s5) + R.u32(v1));
                R.u64(a0, R(s1));
                R.s32(a2, 4096);
                PES6_CALL(turnToward, 0xB18B74);
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(s5, ball());
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB18BA0);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, 0x433C0000);
                c->f[1] = g.read<float>(R.u32(s5) + 0x30);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(s5) + 0x50));
                c->f[1] = FPU_NEG_S(c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.u64(at, R.s(s6) < R.s(v0));
                c->f[0] = ps2::add(c->f[0], c->f[2]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                if (R(at))
                {
                    delay(0xB18BDC);
                    R.u64(a0, R(s3));
                    goto LB1E5AC;
                }

            LB18BE4:
                R.u64(at, R.s(s5) < -24);
                if (!R(at))
                    goto LB1E60C;
                R.s32(v0, -24);
                R.s32(v1, R.u32(v0) - R.u32(s5));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(v0) << 2);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB18C0C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB18C1C;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB18C1C:
                R.s32(s6, R.u32(s6) + R.u32(v0));
                delay(0xB18C20);
                R.s32(s5, -24);
                goto LB1E60C;

            LB18C28:
                R.s32(a1, 12);
                PES6_CALL(0xA1FE80, 0xB18C28);
                R.u64(a0, R(s6));
                R.u64(s5, R(v0));
                R.s32(a1, 3328);
                PES6_CALL(0xA1FE80, 0xB18C38);
                delay(0xB18C40);
                R.u64(s6, R(v0));
                goto LB18C54;

            LB18C48:
                R.s32(a1, 4608);
                PES6_CALL(0xA1FE80, 0xB18C48);
                R.u64(s6, R(v0));

            LB18C54:
                R.s32(v1, word(info));
                R.s32(v0, 866);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB18C84;
                R.u64(at, R.s(s5) < 25);
                if (R(at))
                    goto LB18C84;
                R.s32(v0, R.u32(s5) - 24);
                R.s32(v0, R.u32(v0) << 6);
                R.s32(s5, 24);
                R.s32(s6, R.u32(s6) + R.u32(v0));

            LB18C84:
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0xB18C88);
                R.u64(v1, R(v0) & 0xFFFF);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB18C94);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LB18CA4;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);

            LB18CA4:
                R.s32(s6, R.u32(s6) + R.u32(v0));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB18CBC);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB18CC4;
                }

            LB18CC4:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s5) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s5));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s5));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s6));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB18CE0);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB18CF0;
                }
                delay(0xB18CE8);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                goto LB18CF8;

            LB18CF0:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(v1, R.u32(v0) - R.u32(v1));

            LB18CF8:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 4096);
                R.s32(a1, R.u32(v1) - R.u32(v0));
                if (int32_t(R.u32(a1)) <= 0)
                    goto LB18D48;
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 2);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB18D3C);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB18D48:
                R.s32(v0, R.u32(s2) << 3);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                R.s32(a0, R.u32(v0) << 3);
                PES6_CALL(0xBBB7F0, 0xB18D50);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                delay(0xB18D60);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB19178;

            LB18D68:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v1) << 11);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) - R.u32(v0));
                R.u64(s1, R(v0) & 0xFFFF);
                PES6_CALL(eightWayHeading, 0xB18D84);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB18D94);
                R.s32(a0, word(info));
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(a3, byte(speedAdjustment));
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(a1, 4864);
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a2, R.u32(a3) << 1);
                R.s32(a2, R.u32(a2) + R.u32(a3));
                R.s32(a2, R.u32(a2) << 2);
                R.s32(s6, R.u32(a1) - R.u32(a2));
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 10);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                delay(0xB18DDC);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                goto LB19178;

            LB18DE4:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 11);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                R.u64(s1, R(v0) & 0xFFFF);
                PES6_CALL(eightWayHeading, 0xB18E08);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 3072);
                PES6_CALL(turnToward, 0xB18E18);
                R.s32(a2, byte(speedAdjustment));
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(v1, 5376);
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v0, R.u32(a2) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a2));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(s6, R.u32(v1) - R.u32(v0));
                PES6_CALL(steerMotion, 0xB18E44);
                delay(0xB18E4C);
                R.s32(v1, word(info));
                goto LB1917C;

            LB18E54:
                R.s32(a1, 1);
                R.u64(v1, R(a1));
                R.s32(v0, -1);
                if (R(a2)) SET_GPR_VEC(c, v1, g.reg128(v0));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v0));
                R.s32(v1, R.u32(v1) << 13);
                R.s32(v0, R.u32(a1) << 11);
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v1, R.u32(s1) - R.u32(v1));
                R.u64(s1, R(v1) & 0xFFFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                R.u64(a1, R(s1));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(steerMotion, 0xB18E88);
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 4352);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                delay(0xB18EA4);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB19178;

            LB18EAC:
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                R.s32(v1, -1);
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 13);
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(s1) - R.u32(v1));
                {
                    const bool taken = !R(v0);
                    delay(0xB18ECC);
                    R.u64(s1, R(v1) & 0xFFFF);
                    if (taken)
                        goto LB18EF0;
                }
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB18ED4);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 4096);
                PES6_CALL(turnToward, 0xB18EE4);
                R.u64(s1, R(v0) & 0xFFFF);

            LB18EF0:
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.s32(a2, 0x100000);
                PES6_CALL(0xAA3740, 0xB18EF8);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a2, 8192);
                PES6_CALL(turnToward, 0xB18F08);
                R.s32(a2, word(info));
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 11);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(steerMotion, 0xB18F38);
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 3328);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                delay(0xB18F54);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB19178;

            LB18F5C:
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                R.s32(v1, -1);
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 13);
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(s1) - R.u32(v1));
                {
                    const bool taken = !R(v0);
                    delay(0xB18F7C);
                    R.u64(s1, R(v1) & 0xFFFF);
                    if (taken)
                        goto LB18FA0;
                }
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB18F84);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 4096);
                PES6_CALL(turnToward, 0xB18F94);
                R.u64(s1, R(v0) & 0xFFFF);

            LB18FA0:
                g.write<uint16_t>(player + desiredTravel, R.u32(s1));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xB18FA8);
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 4864);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                delay(0xB18FC4);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB19178;

            LB18FCC:
                R.s32(a2, 1);
                R.s32(v1, -1);
                R.s32(v0, 3840);
                R.s32(a0, byte(speedAdjustment));
                if (R(a1)) SET_GPR_VEC(c, a2, g.reg128(v1));
                R.s32(a1, R.u32(a2) << 3);
                R.s32(a1, R.u32(a1) + R.u32(a2));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a0, R.u32(a1) << 9);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                R.u64(v0, R(a0) & 0xFFFF);
                R.s32(v0, R.u32(s1) - R.u32(v0));
                delay(0xB19004);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB19178;

            LB1900C:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v1) << 12);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) - R.u32(v0));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a1, half(desiredTravel));
                R.u64(s1, R(v0) & 0xFFFF);
                PES6_CALL(steerMotion, 0xB19030);
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 3840);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                delay(0xB1904C);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB19178;

            LB19054:
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s6, 2048);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 9);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) - R.u32(v0));
                delay(0xB19078);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB19178;

            LB19080:
                R.s32(v0, 4352);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                delay(0xB19090);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB19178;

            LB19098:
                PES6_CALL_NOP(eightWayHeading, 0xB19098);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB190A8);
                R.s32(a0, half(facing));
                R.u64(s1, R(v0) & 0xFFFF);
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0xB190B8);
                R.s32(a0, word(speed));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a2, R.u32(v0) >> 1);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 7936);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + 1024);
                R.s32(a0, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB19110);
                delay(0xB19118);
                R.u64(s6, R(v0));
                goto LB19178;

            LB19120:
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s6, 512);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 11);
                R.s32(v0, R.u32(s1) - R.u32(v0));
                delay(0xB19140);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB19178;

            LB19148:
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s6, 1024);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 11);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                delay(0xB1916C);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB19178;

            LB19174:
                R.s32(s6, R.u32(v0) + 512);

            LB19178:
                R.s32(v1, word(info));

            LB1917C:
                R.s32(v0, 876);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1946C;
                R.s32(v0, 866);
                if (R(v1) == R(v0))
                    goto LB1946C;
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0EB90, 0xB1919C);
                R.s32(s3, R.u32(s6) + R.u32(v0));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[2] = FPU_ABS_S(c->f[0]);
                R.s32(v0, 0x42000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(0xAA2B40, 0xB191E0);
                R.s32(s6, R.u32(s3) + R.u32(v0));
                R.u64(at, R.s(s6) < 10497);
                if (R(at))
                    goto LB191FC;
                R.s32(s6, 10496);

            LB191FC:
                R.s32(a0, ball());
                c->f[1] = g.read<float>(R.u32(a0) + 0x30);
                c->f[2] = FPU_ABS_S(c->f[1]);
                {
                    const bool taken = int32_t(R.u32(s2)) >= 0;
                    delay(0xB19208);
                    R.s32(v1, int32_t(R.u32(s2)) >> 3);
                    if (taken)
                        goto LB19218;
                }
                R.s32(v0, R.u32(s2) + 7);
                R.s32(v1, int32_t(R.u32(v0)) >> 3);

            LB19218:
                R.s32(v0, 32);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(v0) << 2);
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB192E0;
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x84));
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                    goto LB192E0;
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(s3)) <= 0)
                {
                    delay(0xB1927C);
                    R.s32(s3, 0u - R.u32(s3));
                    goto LB19284;
                }

            LB19284:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB192A0);
                R.s32(v0, R.u32(v0) + 4);
                multiply(s3, v0, v1);
                R.s32(v0, 0x38E30000);
                R.u64(v0, R(v0) | 0x8E39);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2AC0, 0xB192D0);
                delay(0xB192D8);
                R.u64(s5, R(v0));
                goto LB192E4;

            LB192E0:
                R.s32(s5, 2);

            LB192E4:
                R.s32(v1, word(info));
                R.s32(v0, 861);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB192F0);
                    R.s32(v1, ball());
                    goto LB193B0;
                }
                R.s32(v0, 793);
                if (R(v1) == R(v0))
                {
                    delay(0xB192FC);
                    R.s32(v1, ball());
                    goto LB1930C;
                }
                delay(0xB19304);
                R.s32(a1, ball());
                goto LB193E8;

            LB1930C:
                c->f[2] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[2]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1931C);
                    R.s32(v0, 0u - R.u32(a0));
                    goto LB19328;
                }
                R.u64(v0, R(a0));

            LB19328:
                R.u64(at, R.s(v0) < 3009);
                if (R(at))
                    goto LB19394;
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB19334);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1933C;
                }

            LB1933C:
                {
                    const bool taken = int32_t(R.u32(a0)) >= 0;
                    delay(0xB1933C);
                    R.s32(v0, int32_t(R.u32(a0)) >> 2);
                    if (taken)
                        goto LB1934C;
                }
                R.s32(v0, R.u32(a0) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);

            LB1934C:
                R.s32(s6, R.u32(s6) + R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::mul(c->f[0], c->f[1]);
                R.s32(v0, 0x41200000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(s5));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));

            LB19394:
                R.s32(a1, g.read<uint16_t>(R.u32(v1) + 0x58));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB19398);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) >> 4);
                delay(0xB193A8);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                goto LB193E4;

            LB193B0:
                R.s32(v0, 0x40E00000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = g.read<float>(R.u32(v1) + 0x30);
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = FPU_NEG_S(c->f[3]);
                c->f[2] = ps2::mul(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));

            LB193E4:
                R.s32(a1, ball());

            LB193E8:
                c->f[0] = g.read<float>(R.u32(a1) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB193F8);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB19400;
                }

            LB19400:
                R.s32(v0, g.read<uint32_t>(R.u32(a1) + 0x50));
                R.s32(v1, R.u32(s5) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s5));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s5));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s6));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1941C);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1942C;
                }
                delay(0xB19424);
                R.s32(s2, R.u32(v0) - R.u32(v1));
                goto LB19434;

            LB1942C:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s2, R.u32(v0) - R.u32(v1));

            LB19434:
                R.u64(at, R.s(s2) < 4097);
                if (!R(at))
                {
                    delay(0xB19438);
                    R.s32(a1, g.read<uint16_t>(R.u32(a1) + 0x58));
                    goto LB1E628;
                }

            LB19440:
                R.u64(at, R.s(s5) < 25);
                if (R(at))
                    goto LB1945C;
                R.s32(v0, R.u32(s5) - 24);
                R.s32(v0, R.u32(v0) << 6);
                R.s32(s5, 24);
                R.s32(s6, R.u32(s6) + R.u32(v0));

            LB1945C:
                R.u64(at, R.s(s5) < -24);
                if (!R(at))
                    goto LB1946C;
                R.s32(s5, -24);

            LB1946C:
                R.u64(a1, R(s1));
                R.u64(a2, R(s6));
                R.u64(a3, R(s5));
                R.u64(a0, R(s4));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1947C);
                R.s32(v0, g.read<uint8_t>(0x5926E4));
                g.write<uint8_t>(player + 0x63, R.u32(v0));

            LB19490:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB194B8;
                R.u64(v0, R.s(s0) < 20);
                if (R(v0))
                    goto LB194B8;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xB194B0);

            LB194B8:
                R.s32(v0, ball());
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x67));
                if (R(v0))
                    goto LB195C4;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB195C4;
                R.u64(at, R.s(s8) < R.s(s0));
                if (!R(at))
                    goto LB195C4;
                R.s32(a2, half(facing));
                R.u64(a0, R(s4));
                R.s32(a1, 20);
                R.u64(a3, 0);
                R.u64(t0, 0);
                R.s32(t1, 254);
                R.u64(t2, 0);
                PES6_CALL(0x9C1230, 0xB19500);
                if (!R(v0))
                    goto LB195C4;
                R.s32(v1, ball());
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, word(speed));
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                c->f[1] = FPU_NEG_S(c->f[1]);
                R.s32(v1, R.u32(a0) << 4);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a2, R.u32(v0) + R.u32(v1));
                PES6_CALL(setBallMotion, 0xB19568);
                R.s32(v1, byte(actorId));
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                // B19584 gives this player possession in the call delay slot.
                g.write<uint8_t>(kBallOwner, R.u32(v1));
                PES6_CALL(0x994F80, 0xB19580);
                PES6_CALL_NOP(0xA97750, 0xB19588);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xB19590);
                R.s32(v1, ball());
                R.s32(a0, -3072);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xB195AC);
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(0x5926E4));
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));

            LB195C4:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB195C8);
                R.u64(a0, R(s4));
                R.s32(a1, 10);
                PES6_CALL(testActionChange, 0xB195D4);
                if (R(v0))
                    return finishTick();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    goto LB1E684;
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (R(v0))
                    goto LB19638;
                R.s32(v1, word(info));
                R.s32(v0, 486);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB19638;
                R.u64(at, R.s(s0) < 9);
                if (!R(at))
                    goto LB19638;
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA15770, 0xB19628);
                if (R(v0))
                    return finishTick();

            LB19638:
                R.s32(v1, word(info));
                R.s32(v0, 793);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB19644);
                    R.s32(v1, ball());
                    goto LB196A4;
                }
                R.s32(v0, 866);
                if (R(v1) == R(v0))
                {
                    delay(0xB19650);
                    R.u64(a0, R(s4));
                    goto LB19660;
                }
                delay(0xB19658);
                R.u64(a0, R(s4));
                goto LB1E688;

            LB19660:
                PES6_CALL_NOP(eightWayHeading, 0xB19660);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xB1966C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 48);
                if (R(v0))
                    goto LB1E684;
                R.u64(at, R.s(s0) < 7);
                if (!R(at))
                    goto LB1E684;
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xB13270, 0xB19694);
                goto LB1E684;

            LB196A4:
                R.s32(v0, 12);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) == R(v0))
                    goto LB1E684;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(0x5926EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB196C0);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB196D4;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB196CC);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB196F0;

            LB196D4:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB196F0:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1E684;
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB196FC);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xB19708);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 48);
                if (R(v0))
                    goto LB1E684;
                R.u64(at, R.s(s0) < 9);
                if (!R(at))
                    goto LB1E684;
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (R(v0))
                    goto LB1E678;
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    goto LB1E684;
                delay(0xB1974C);
                R.u64(a0, R(s4));
                goto LB1E67C;

            turnBeforeContact:
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1E54C);
                R.s32(v0, word(info));
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                PES6_CALL(usesImmediateMotionSpeed, 0xB1E558);
                if (!R(v0))
                {
                    PES6_BACK(0xB18A24);
                    goto LB18A24;
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1E568);
                PES6_BACK(0xB18A24);
                goto LB18A24;

            setMovementMode:
                R.s32(v0, 3);
                delay(0xB1E57C);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_BACK(0xB187DC);
                goto LB187DC;

            LB1E584:
                R.s32(a1, half(facing));
                R.s32(a2, 4096);
                PES6_CALL(turnAtTickRate, 0xB1E588);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                R.s32(a2, 8192);
                PES6_CALL(turnAtTickRate, 0xB1E59C);
                delay(0xB1E5A4);
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_BACK(0xB18A04);
                goto LB18A04;

            LB1E5AC:
                PES6_CALL_NOP(randomRange, 0xB1E5AC);
                R.s32(v1, ball());
                R.s32(a0, R.u32(s3) + 768);
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s6));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(a0)));
                R.u64(a0, R(s3) << 48);
                R.u64(s7, c->lo);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1E5D8);
                if (!R(v0))
                {
                    delay(0xB1E5E0);
                    R.u64(a1, R(s7));
                    goto LB1E5FC;
                }
                R.u64(a1, R(s7));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2AC0, 0xB1E5EC);
                delay(0xB1E5F4);
                R.s32(s5, R.u32(s5) - R.u32(v0));
                PES6_BACK(0xB18BE4);
                goto LB18BE4;

            LB1E5FC:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2AC0, 0xB1E5FC);
                delay(0xB1E604);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                PES6_BACK(0xB18BE4);
                goto LB18BE4;

            LB1E60C:
                R.s32(v1, word(info));
                R.s32(v0, 866);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xB1E618);
                    R.u64(a0, R(s6));
                    PES6_BACK(0xB18C48);
                    goto LB18C48;
                }
                delay(0xB1E620);
                R.u64(a0, R(s5));
                PES6_BACK(0xB18C28);
                goto LB18C28;

            LB1E628:
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB1E628);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a1, R.u32(s2) - 4096);
                R.s32(v1, R.u32(v0) >> 5);
                R.s32(v0, 8);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1E668);
                delay(0xB1E670);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                PES6_BACK(0xB19440);
                goto LB19440;

            LB1E678:
                R.u64(a0, R(s4));

            LB1E67C:
                PES6_CALL_NOP(tryDribbleTransition, 0xB1E67C);

            LB1E684:
                R.u64(a0, R(s4));

            LB1E688:
                PES6_CALL_NOP(startKick, 0xB1E688);
                PES6_BACK(0xB1E3A8);
                return finishTick();
            }

            // 0xB19754  Step 16
            Result settleTouchAndDribble()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB19754);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1975C);
                if (!R(v0))
                    goto LB19DAC;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB19770);
                if (!R(v0))
                    goto LB19DAC;
                R.s32(a0, word(info));
                R.s32(v0, 799);
                R.s32(s6, half(facing));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB19790);
                    R.s32(s1, 2);
                    if (taken)
                        goto LB199FC;
                }
                R.s32(v0, 801);
                if (R(v1) == R(v0))
                {
                    delay(0xB1979C);
                    R.s32(a0, half(travel));
                    goto LB199EC;
                }
                R.s32(v0, 798);
                if (R(v1) == R(v0))
                {
                    delay(0xB197A8);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB19990;
                }
                R.s32(v0, 797);
                if (R(v1) == R(v0))
                {
                    delay(0xB197B4);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB19930;
                }
                R.s32(v0, 840);
                if (R(v1) == R(v0))
                {
                    delay(0xB197C0);
                    R.s32(v0, ball());
                    goto LB19818;
                }
                R.s32(v0, 800);
                if (R(v1) == R(v0))
                {
                    delay(0xB197CC);
                    R.s32(v0, ball());
                    goto LB197DC;
                }
                delay(0xB197D4);
                R.s32(v1, ball());
                goto LB19A00;

            LB197DC:
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB197E0);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LB197F0;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);

            LB197F0:
                R.s32(s5, R.u32(v0) + 1024);
                R.u64(at, R.s(s5) < 1537);
                if (R(at))
                    goto LB19804;
                R.s32(s5, 1536);

            LB19804:
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB19808);
                delay(0xB19810);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                goto LB19A50;

            LB19818:
                c->f[0] = 0.0f;
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB19824);
                    R.u64(a0, R(s2));
                    goto LB198C4;
                }
                R.u64(a0, R(s3) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB19830);
                if (!R(v0))
                {
                    delay(0xB19838);
                    R.s32(v1, ball());
                    goto LB19884;
                }
                R.s32(v1, ball());
                R.s32(v0, 0x40000000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = g.read<float>(R.u32(v1) + 0x30);
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = FPU_NEG_S(c->f[3]);
                c->f[2] = ps2::mul(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1987C);
                R.u64(a0, R(s4));
                goto LB19910;

            LB19884:
                R.s32(v0, 0x40A00000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = g.read<float>(R.u32(v1) + 0x30);
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = FPU_NEG_S(c->f[3]);
                c->f[2] = ps2::mul(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                goto LB1990C;

            LB198C4:
                PES6_CALL_NOP(randomRange, 0xB198C4);
                R.s32(v1, ball());
                R.s32(v0, R.u32(v0) + 100);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x43480000);
                c->f[2] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = FPU_NEG_S(c->f[2]);
                c->f[2] = ps2::mul(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));

            LB1990C:
                R.u64(a0, R(s4));

            LB19910:
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB19910);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB19918);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LB19928;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);

            LB19928:
                delay(0xB19928);
                R.s32(s5, R.u32(v1) + 512);
                goto LB19A50;

            LB19930:
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s5, 3072);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 10);
                R.s32(v0, R.u32(s6) - R.u32(v0));
                R.u64(s6, R(v0) & 0xFFFF);
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB19958);
                R.s32(a0, R.u32(v0) << 4);
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.u64(v0, R(v1) | 0x6667);
                multiply(v0, a0);
                R.s32(v1, R.u32(a0) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xB19988);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                goto LB19A50;

            LB19990:
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s5, 2560);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v1) << 13);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                R.u64(s6, R(v0) & 0xFFFF);
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB199B0);
                R.s32(a0, R.u32(v0) << 1);
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.u64(v0, R(v1) | 0x6667);
                R.s32(v1, R.u32(a0) << 2);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xB199E4);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                goto LB19A50;

            LB199EC:
                R.u64(a1, R(s6));
                R.s32(a2, 16384);
                PES6_CALL(turnToward, 0xB199F0);
                R.u64(s6, R(v0) & 0xFFFF);

            LB199FC:
                R.s32(v1, ball());

            LB19A00:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a0, g.read<uint32_t>(R.u32(v1) + 0x50));
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + 24);
                divide(int32_t(R.u32(a0)), int32_t(R.u32(v0)));
                R.u64(s5, c->lo);
                R.u64(at, R.s(s5) < 641);
                if (R(at))
                    goto LB19A40;
                R.s32(s5, 640);

            LB19A40:
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB19A44);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB19A50:
                R.s32(v0, R.u32(s3) - 40);
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB19A58);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0))
                    goto LB19AA4;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 8193);
                if (R(at))
                    goto LB19AA4;
                R.s32(v1, word(info));
                R.s32(v0, 480);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB19AA4;
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xAA2B40, 0xB19A98);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB19AA4:
                R.u64(at, R.s(s5) < 10497);
                if (R(at))
                    goto LB19AB4;
                R.s32(s5, 10496);

            LB19AB4:
                if (int32_t(R.u32(s1)) <= 0)
                    goto LB19BFC;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB19BFC;
                R.s32(a1, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(a1) + 0x10BC));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                c->f[1] = FPU_ABS_S(c->f[0]);
                {
                    const bool taken = int32_t(R.u32(s2)) >= 0;
                    delay(0xB19AE8);
                    R.s32(a0, int32_t(R.u32(s2)) >> 3);
                    if (taken)
                        goto LB19AF8;
                }
                R.s32(v1, R.u32(s2) + 7);
                R.s32(a0, int32_t(R.u32(v1)) >> 3);

            LB19AF8:
                R.s32(v1, 32);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB19BDC;
                R.s32(a0, g.read<uint16_t>(R.u32(a1) + 0x84));
                R.s32(v1, 6);
                if (R(a0) == R(v1))
                    goto LB19BDC;
                R.s32(v1, 0xAE4C0000);
                R.u64(v1, R(v1) | 0x415D);
                multiply(v1, v0);
                R.s32(a0, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(s1)) <= 0)
                {
                    delay(0xB19B78);
                    R.s32(s1, 0u - R.u32(s1));
                    goto LB19B80;
                }

            LB19B80:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB19B9C);
                R.s32(v0, R.u32(v0) + 4);
                multiply(s1, v0, v1);
                R.s32(v0, 0x38E30000);
                R.u64(v0, R(v0) | 0x8E39);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2AC0, 0xB19BCC);
                delay(0xB19BD4);
                R.u64(s1, R(v0));
                goto LB19BE0;

            LB19BDC:
                R.s32(s1, 2);

            LB19BE0:
                R.u64(at, R.s(s1) < 25);
                if (R(at))
                    goto LB19BFC;
                R.s32(v0, R.u32(s1) - 24);
                R.s32(v0, R.u32(v0) << 6);
                R.s32(s1, 24);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB19BFC:
                R.s32(v0, 0x590000);
                R.s32(v1, 0x41800000);
                c->f[1] = g.read<float>(0x591E70);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, ball());
                c->f[1] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB19C1C);
                    c->f[1] = ps2::sub(c->f[1], c->f[0]);
                    goto LB1E698;
                }

            LB19C24:
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 12289);
                if (R(at))
                {
                    delay(0xB19C30);
                    R.s32(v0, R.u32(s3) - 20);
                    goto LB1E6C8;
                }
                R.s32(v0, ball());

            LB19C3C:
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB19C4C);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB19C54;
                }

            LB19C54:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s5));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB19C70);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB19C80;
                }
                delay(0xB19C78);
                R.s32(s7, R.u32(v0) - R.u32(v1));
                goto LB19C88;

            LB19C80:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s7, R.u32(v0) - R.u32(v1));

            LB19C88:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB19C88);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB19CC0;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB19CD4;

            LB19CC0:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 4096);
                R.s32(s7, R.u32(s7) - R.u32(v0));

            LB19CD4:
                if (int32_t(R.u32(s7)) <= 0)
                    goto LB19D64;
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(a1, R.u32(s2) >> 31);
                R.u64(a0, c->hi);
                R.s32(v1, word(info));
                R.s32(v0, 799);
                R.s32(a0, int32_t(R.u32(a0)) >> 3);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB19D08);
                    R.s32(a2, R.u32(a0) + 5);
                    if (taken)
                        goto LB19D30;
                }
                R.s32(v0, 797);
                if (R(v1) == R(v0))
                {
                    delay(0xB19D14);
                    R.s32(a2, 4);
                    goto LB19D34;
                }
                R.s32(v0, 840);
                if (R(v1) == R(v0))
                {
                    delay(0xB19D20);
                    R.s32(a2, R.u32(a2) << 1);
                    goto LB19D34;
                }
                delay(0xB19D28);
                R.s32(v0, 0xAE4C0000);
                goto LB19D38;

            LB19D30:
                R.s32(a2, R.u32(a2) << 2);

            LB19D34:
                R.s32(v0, 0xAE4C0000);

            LB19D38:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s7);
                R.s32(v1, R.u32(s7) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s7));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB19D58);
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB19D64:
                R.u64(at, R.s(s1) < 21);
                if (R(at))
                    goto LB19D80;
                R.s32(v0, R.u32(s1) - 20);
                R.s32(v0, R.u32(v0) << 6);
                R.s32(s1, 20);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB19D80:
                R.s32(v1, word(info));
                R.s32(v0, 480);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB19D8C);
                    R.s32(v0, ball());
                    goto LB1E6E8;
                }

            LB19D94:
                R.u64(a1, R(s6));
                R.u64(a2, R(s5));
                R.u64(a3, R(s1));
                R.u64(a0, R(s4));
                R.s32(t0, 32);
                PES6_CALL(0xB17BB0, 0xB19DA4);

            LB19DAC:
                R.u64(v0, R.s(s0) < R.s(s8));
                if (R(v0))
                    goto LB19DDC;
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(s0) < R.s(v0));
                if (!R(at))
                {
                    delay(0xB19DCC);
                    R.u64(a0, R(s4));
                    goto LB1E6F4;
                }

            LB19DD4:
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));

            LB19DDC:
                R.u64(a0, R(s4));
                R.s32(a1, 5);
                PES6_CALL(testActionChange, 0xB19DE0);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                // A successful immediate kick takes priority over dribbling.
                PES6_CALL(startKick, 0xB19DF0);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB19E00);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return finishTick();
                R.s32(v1, word(info));
                R.s32(v0, 800);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto checkDribbleHeading;
                if (motionIn(v0, R(v1), {797, 798, 480, 799, 850}))
                    goto checkDribbleHeading;
                delay(0xB19E68);
                R.s32(v1, word(info));
                return finishWithMotionInfo();

            checkDribbleHeading:
                R.s32(v1, ball());
                R.s32(v0, 12);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) == R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB19E84);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xB19E90);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 16);
                if (R(v0))
                    return finishTick();
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(0x5926EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB19EB4);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB19EC8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB19EC0);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB19EE4;

            LB19EC8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB19EE4:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    return finishTick();
                R.u64(at, R.s(s0) < 9);
                if (!R(at))
                    return finishTick();
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xB19F0C);
                return finishTick();

            LB1E698:
                R.s32(v0, 0x41000000);
                R.u64(a0, R(s1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(minSigned, 0xB1E6B8);
                delay(0xB1E6C0);
                R.u64(s1, R(v0));
                PES6_BACK(0xB19C24);
                goto LB19C24;

            LB1E6C8:
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1E6CC);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0))
                {
                    PES6_BACK(0xB19D64);
                    goto LB19D64;
                }
                delay(0xB1E6E0);
                R.s32(v0, ball());
                PES6_BACK(0xB19C3C);
                goto LB19C3C;

            LB1E6E8:
                R.s32(v1, 0xC1E00000);
                delay(0xB1E6EC);
                g.write<uint32_t>(R.u32(v0) + 0x14, R.u32(v1));
                PES6_BACK(0xB19D94);
                goto LB19D94;

            LB1E6F4:
                PES6_CALL_NOP(0xB18570, 0xB1E6F4);
                if (!R(v0))
                {
                    PES6_BACK(0xB19DD4);
                    goto LB19DD4;
                }
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xB1E708);
                setStep(0);
                PES6_BACK(0xB19DD4);
                goto LB19DD4;
            }

            // 0xB19F1C  Step 17
            Result releaseOrDribble()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB19F1C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB19F24);
                if (!R(v0))
                    goto LB19F78;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB19F38);
                if (R(v0))
                {
                    delay(0xB19F40);
                    R.u64(a0, R(s4));
                    goto LB1E710;
                }
                R.s32(v1, word(info));
                R.s32(v0, 839);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB19F70;
                R.s32(v0, 845);
                if (R(v1) == R(v0))
                    goto LB19F70;
                delay(0xB19F68);
                R.s32(v0, word(info));
                goto LB19F7C;

            LB19F70:
                R.s32(v0, half(travel));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));

            LB19F78:
                R.s32(v0, word(info));

            LB19F7C:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s0) < R.s(v0));
                if (R(v0))
                    goto LB19FF0;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                {
                    delay(0xB19FA0);
                    R.s32(v0, 3);
                    goto LB19FB0;
                }
                delay(0xB19FA8);
                g.write<uint8_t>(player + movementMode, 0);
                goto LB19FB4;

            LB19FB0:
                g.write<uint8_t>(player + movementMode, R.u32(v0));

            LB19FB4:
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(v0, R.s(s0) < R.s(v1));
                if (R(v0))
                    goto LB19FF0;
                if (!R(v1))
                    goto LB19FF0;
                R.u64(a0, R(s4));
                PES6_CALL(0xB18570, 0xB19FD8);
                if (!R(v0))
                    goto LB19FF0;
                g.write<uint8_t>(player + actionClass, 0);
                setStep(0);

            LB19FF0:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB19FF0);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB19FFC);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1A008);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1A018);
                if (R(v0))
                    return finishTick();
                R.s32(v1, word(info));
                R.s32(v0, 858);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB1A034);
                    R.s32(a0, 1);
                    if (taken)
                        goto LB1A044;
                }
                delay(0xB1A03C);
                R.s32(v1, half(queuedAction));
                goto LB1A058;

            LB1A044:
                R.u64(at, R.s(s0) < 3);
                if (R(at))
                    goto LB1A054;
                R.u64(a0, 0);

            LB1A054:
                R.s32(v1, half(queuedAction));

            LB1A058:
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return finishTick();
                if (!R(a0))
                    return finishTick();
                R.u64(at, R.s(s0) < 9);
                if (!R(at))
                    return finishTick();
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1A088);
                R.s32(a0, half(desiredTravel));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xB1A094);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 40);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xB1A0AC);
                if (R(v0))
                    return finishTick();
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xB13270, 0xB1A0C0);
                return finishTick();

            LB1E710:
                PES6_CALL_NOP(0xB180E0, 0xB1E710);
                R.u64(s6, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.u64(a1, R(s6));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB1E730);
                R.s32(a1, half(travel));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) << 1);
                R.u64(a0, R(s6));
                R.s32(s1, R.u32(v0) + 768);
                PES6_CALL(coarseDistance, 0xB1E748);
                R.u64(v1, R(v0) & 0xFFFF);
                R.s32(v0, 128);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) - 256);
                c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[2]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) <= 0;
                    delay(0xB1E778);
                    R.s32(a1, R.u32(s1) + R.u32(v1));
                    if (taken)
                        goto LB1E788;
                }
                delay(0xB1E780);
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                goto LB1E790;

            LB1E788:
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));

            LB1E790:
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + 96);
                divide(int32_t(R.u32(a0)), int32_t(R.u32(v0)));
                R.u64(v0, c->lo);
                R.s32(s1, R.u32(a1) + R.u32(v0));
                R.u64(at, R.s(s1) < 4097);
                if (R(at))
                    goto LB1E7D4;
                R.s32(s1, 4096);

            LB1E7D4:
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1E7E0);
                    R.u64(a0, R(s3) << 48);
                    goto LB1EBCC;
                }
                R.s32(v0, 0x433C0000);
                R.s32(v1, 0x40400000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40800000);
                c->f[1] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(s5, 0u - R.u32(v0));

            LB1E824:
                R.u64(at, R.s(s5) < -16);

            LB1E828:
                if (!R(at))
                    goto LB1E834;
                R.s32(s5, -16);

            LB1E834:
                R.s32(v1, word(info));
                R.s32(v0, 839);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1E840);
                    R.s32(a1, half(facing));
                    goto LB1E8C4;
                }
                R.s32(v0, 845);
                if (R(v1) == R(v0))
                {
                    delay(0xB1E84C);
                    R.s32(a1, half(facing));
                    goto LB1E884;
                }
                if (motionIn(v0, R(v1), {864, 454}))
                    goto LB1E874;
                delay(0xB1E86C);
                R.u64(a0, R(s4));
                goto LB1E940;

            LB1E874:
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xB1E874);
                delay(0xB1E87C);
                R.s32(s1, R.u32(v0) + 1024);
                goto LB1E93C;

            LB1E884:
                R.u64(a0, R(s6));
                R.s32(a2, 3072);
                PES6_CALL(turnToward, 0xB1E888);
                R.s32(v1, word(speed));
                R.u64(s6, R(v0) & 0xFFFF);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1E898);
                    R.s32(v0, int32_t(R.u32(v1)) >> 3);
                    if (taken)
                        goto LB1E8A8;
                }
                R.s32(v0, R.u32(v1) + 7);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);

            LB1E8A8:
                R.s32(a0, R.u32(s1) + R.u32(v0));
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0xA));
                PES6_CALL(0xA1FE80, 0xB1E8B4);
                delay(0xB1E8BC);
                R.u64(s1, R(v0));
                goto LB1E93C;

            LB1E8C4:
                R.u64(a0, R(s6));
                R.s32(a2, 3072);
                PES6_CALL(turnToward, 0xB1E8C8);
                R.s32(v1, word(speed));
                R.u64(s6, R(v0) & 0xFFFF);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1E8D8);
                    R.s32(v0, int32_t(R.u32(v1)) >> 2);
                    if (taken)
                        goto LB1E8E8;
                }
                R.s32(v0, R.u32(v1) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);

            LB1E8E8:
                R.s32(a0, R.u32(s1) + R.u32(v0));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v1, R.u32(v0) + R.u32(v1));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1E910);
                R.s32(a1, byte(speedAdjustment));
                R.u64(a0, R(v0));
                R.s32(v1, 5376);
                R.s32(v0, R.u32(a1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(0xA1FE80, 0xB1E930);
                R.u64(s1, R(v0));

            LB1E93C:
                R.u64(a0, R(s4));

            LB1E940:
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB1E940);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(a1, half(facing));
                R.u64(a0, R(s6));
                R.s32(a2, 12288);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(s5, R.u32(s5) + R.u32(v0));
                PES6_CALL(turnToward, 0xB1E978);
                R.u64(s7, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) <= 0;
                    delay(0xB1E998);
                    R.s32(s8, 48);
                    if (taken)
                        goto LB1E9A8;
                }
                delay(0xB1E9A0);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                goto LB1E9B0;

            LB1E9A8:
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));

            LB1E9B0:
                R.s32(v1, R.u32(s5) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s5));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s5));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1E9C8);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1E9D8;
                }
                delay(0xB1E9D0);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB1E9E0;

            LB1E9D8:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s6, R.u32(v0) - R.u32(v1));

            LB1E9E0:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1E9E0);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1EA18;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB1EA2C;

            LB1EA18:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 4096);
                R.s32(s6, R.u32(s6) - R.u32(v0));

            LB1EA2C:
                R.s32(v1, word(info));
                R.s32(v0, 864);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1EA54;
                R.s32(v0, 454);
                if (R(v1) == R(v0))
                    goto LB1EA54;
                goto LB1EA8C;

            LB1EA54:
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(v0, R.s(v0) < 12288);
                if (R(v0))
                    goto LB1EB1C;
                R.s32(a0, 72);
                PES6_CALL(0x2AE670, 0xB1EA68);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1EB1C;

            LB1EA8C:
                if (int32_t(R.u32(s6)) > 0)
                {
                    delay(0xB1EA8C);
                    R.s32(v0, 0xAE4C0000);
                    goto LB1EC84;
                }

            LB1EA94:
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 12289);
                if (R(at))
                    goto LB1EB1C;
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1EAA8);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1EB1C;
                R.u64(a0, R(s3));
                R.s32(s3, word(0x90));
                PES6_CALL(randomRange, 0xB1EAD0);
                R.s32(v1, 100);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                multiply(s3, v0, v1);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, int32_t(R.u32(s3)) >> 1);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                {
                    const bool taken = int32_t(R.u32(s3)) >= 0;
                    delay(0xB1EB04);
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    if (taken)
                        goto LB1EB14;
                }
                R.s32(v0, R.u32(s3) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB1EB14:
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1EB1C:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    goto LB1EBA4;
                R.s32(a0, 256);
                PES6_CALL(randomRange, 0xB1EB2C);
                R.s32(v1, R.u32(v0) + 896);
                R.s32(a0, 16);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s1));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(v0, c->lo);
                R.s32(s3, R.u32(v0) + 8);
                PES6_CALL(randomRange, 0xB1EB50);
                R.s32(v0, R.u32(v0) + 272);
                multiply(s1, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1EB60);
                    R.s32(v0, int32_t(R.u32(v1)) >> 8);
                    if (taken)
                        goto LB1EB70;
                }
                R.s32(v0, R.u32(v1) + 255);
                R.s32(v0, int32_t(R.u32(v0)) >> 8);

            LB1EB70:
                R.u64(at, R.s(s3) < 25);
                {
                    const bool taken = R(at);
                    delay(0xB1EB74);
                    R.s32(s1, R.u32(v0) + 512);
                    if (taken)
                        goto LB1EB80;
                }
                R.s32(s3, 24);

            LB1EB80:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(s5, R.u32(s5) + R.u32(s3));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB1EB8C);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(s8, 32);
                R.s32(v0, R.u32(s7) + R.u32(v0));
                R.u64(s7, R(v0) & 0xFFFF);

            LB1EBA4:
                R.u64(a2, R(s1));
                R.u64(a3, R(s5));
                R.u64(t0, R(s8));
                R.u64(a0, R(s4));
                R.u64(a1, R(s7));
                PES6_CALL(0xB17BB0, 0xB1EBB4);
                g.write<uint16_t>(player + desiredTravel, R.u32(s7));
                R.s32(v0, 1024);
                delay(0xB1EBC4);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                PES6_BACK(0xB19F78);
                goto LB19F78;

            LB1EBCC:
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1EBCC);
                if (R(v0))
                {
                    delay(0xB1EBD4);
                    R.s32(v0, 0x2AAA0000);
                    goto LB1EC28;
                }
                R.s32(v1, ball());
                R.s32(v0, 0x433C0000);
                c->f[3] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x40C00000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = g.read<float>(R.u32(v1) + 0x30);
                R.s32(v0, 0x41000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = g.fdiv(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(s5) < 9);
                if (R(at))
                {
                    PES6_BACK(0xB1E824);
                    goto LB1E824;
                }
                delay(0xB1EC20);
                R.s32(s5, 8);
                PES6_BACK(0xB1E824);
                goto LB1E824;

            LB1EC28:
                R.u64(v0, R(v0) | 0xAAAB);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1EC40);
                R.s32(a0, 16);
                R.s32(v1, ball());
                R.s32(a0, R.u32(a0) - R.u32(v0));
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                R.s32(v0, 0xC0800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1EC7C);
                R.u64(at, R.s(s5) < -16);
                PES6_BACK(0xB1E828);
                goto LB1E828;

            LB1EC84:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s6);
                R.s32(v1, R.u32(s6) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 8);
                R.s32(v0, R.u32(v0) + R.u32(s6));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1ECA8);
                delay(0xB1ECB0);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                PES6_BACK(0xB1EA94);
                goto LB1EA94;
            }

            // 0xB1A0D0  Step 18
            Result steerTowardBall()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1A0D0);
                R.s32(a0, word(info));
                R.s32(a1, 10);
                PES6_CALL(testFrame, 0xB1A0DC);
                if (!R(v0))
                    goto LB1A4EC;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1A0F0);
                if (!R(v0))
                    goto LB1A4EC;
                R.u64(a0, R(s4));
                PES6_CALL(0xB180E0, 0xB1A100);
                R.s32(s1, ball());
                c->f[0] = 0.0f;
                c->f[2] = g.read<float>(R.u32(s1) + 0x30);
                R.compare(FPU_C_OLT_S(c->f[2], c->f[0]));
                {
                    const bool taken = !(c->fcr31 & 0x800000u);
                    delay(0xB1A118);
                    R.u64(s6, R(v0) & 0xFFFF);
                    if (taken)
                        goto LB1ECB8;
                }
                R.s32(v0, 0x433C0000);
                R.s32(v1, 0x40800000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x41200000);
                c->f[1] = ps2::mul(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(s5, 0u - R.u32(v0));

            LB1A15C:
                R.s32(v0, g.read<uint16_t>(R.u32(s1) + 0x58));

            LB1A160:
                R.u64(a1, R(s6));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB1A16C);
                R.s32(v1, word(info));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(s1, R.u32(v0) + 1536);
                R.s32(v0, 836);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1A188);
                    R.s32(s1, R.u32(s1) + 2048);
                    goto LB1A1C0;
                }
                R.s32(v0, 837);
                if (R(v1) == R(v0))
                {
                    delay(0xB1A194);
                    R.s32(s1, R.u32(s1) - 1024);
                    goto LB1A1C0;
                }
                R.s32(v0, 844);
                if (R(v1) == R(v0))
                {
                    delay(0xB1A1A0);
                    R.s32(s1, R.u32(s1) - 1536);
                    goto LB1A1C0;
                }
                R.s32(v0, 838);
                if (R(v1) == R(v0))
                {
                    delay(0xB1A1AC);
                    R.s32(s1, R.u32(s1) - 2048);
                    goto LB1A1C0;
                }
                R.s32(v0, 842);
                if (R(v1) == R(v0))
                {
                    delay(0xB1A1B8);
                    R.s32(s1, R.u32(s1) + 2560);
                    goto LB1A1C0;
                }

            LB1A1C0:
                R.s32(a1, half(travel));
                R.u64(a0, R(s6));
                PES6_CALL(coarseDistance, 0xB1A1C4);
                R.u64(v1, R(v0) & 0xFFFF);
                R.s32(v0, 128);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) <= 0;
                    delay(0xB1A1F0);
                    R.s32(a1, R.u32(s1) + R.u32(v1));
                    if (taken)
                        goto LB1A200;
                }
                delay(0xB1A1F8);
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                goto LB1A208;

            LB1A200:
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));

            LB1A208:
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + 64);
                divide(int32_t(R.u32(a0)), int32_t(R.u32(v0)));
                R.u64(v0, c->lo);
                R.s32(s1, R.u32(a1) + R.u32(v0));
                R.u64(at, R.s(s1) < 10241);
                if (R(at))
                    goto LB1A24C;
                R.s32(s1, 10240);

            LB1A24C:
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB1A250);
                R.s32(v1, word(info));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(v0, 844);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1A290;
                if (motionIn(v0, R(v1), {838, 837}))
                    goto LB1A290;
                delay(0xB1A288);
                R.u64(a0, R(s1));
                goto LB1EE98;

            LB1A290:
                R.u64(at, R.s(s1) < 5121);
                {
                    const bool taken = R(at);
                    delay(0xB1A294);
                    R.s32(s7, 32);
                    if (taken)
                        goto LB1A2E0;
                }
                if (int32_t(R.u32(s5)) <= 0)
                    goto LB1A2D4;
                R.s32(a0, R.u32(s1) - 5120);
                PES6_CALL(0xAA2AE0, 0xB1A2A4);
                R.s32(v1, 0xAE4C0000);
                R.u64(v1, R(v1) | 0x415D);
                multiply(v1, v0);
                R.s32(a0, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB1A2D4:
                R.s32(a0, 256);
                PES6_CALL(randomRange, 0xB1A2D4);
                R.s32(s1, R.u32(v0) + 6144);

            LB1A2E0:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    delay(0xB1A2E8);
                    R.s32(a0, 256);
                    goto LB1EEA8;
                }

            LB1A2F0:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1A304);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1A30C;
                }

            LB1A30C:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s5) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s5));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s5));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1A328);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1A338;
                }
                delay(0xB1A330);
                R.s32(s2, R.u32(v0) - R.u32(v1));
                goto LB1A340;

            LB1A338:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s2, R.u32(v0) - R.u32(v1));

            LB1A340:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1A340);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1A378;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB1A38C;

            LB1A378:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v0, R.u32(v0) + 4096);
                R.s32(s2, R.u32(s2) - R.u32(v0));

            LB1A38C:
                if (int32_t(R.u32(s2)) <= 0)
                    goto LB1EF04;
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 8);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1A3BC);
                delay(0xB1A3C4);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                goto LB1EF04;

            LB1A3CC:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 11);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                delay(0xB1A3E4);
                R.u64(s6, R(v0) & 0xFFFF);
                goto LB1A4DC;

            LB1A3EC:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 9);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                delay(0xB1A404);
                R.u64(s6, R(v0) & 0xFFFF);
                goto LB1A4DC;

            LB1A40C:
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 11);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s6) - R.u32(v0));
                delay(0xB1A424);
                R.u64(s6, R(v0) & 0xFFFF);
                goto LB1A4DC;

            LB1A42C:
                // Project the player's X/Z to the same tick as the two ball
                // trajectory samples. The bearing call takes both points in f12..f15.
                R.s32(a0, ball());
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                c->f[4] = g.read<float>(player + velocityX);
                {
                    const bool taken = int32_t(R.u32(a2)) < 0;
                    delay(0xB1A438);
                    R.s32(a1, R.u32(a2) << 2);
                    if (taken)
                        goto LB1A44C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a2));
                delay(0xB1A444);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1A468;

            LB1A44C:
                R.s32(v1, R.u32(a2) >> 1);
                R.u64(v0, R(a2) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);

            LB1A468:
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = 0.0f;
                c->f[3] = g.read<float>(player + velocityZ);
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                {
                    const bool taken = int32_t(R.u32(a2)) < 0;
                    delay(0xB1A478);
                    c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[4], c->f[2]));
                    if (taken)
                        goto LB1A48C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a2));
                delay(0xB1A484);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1A4A8;

            LB1A48C:
                R.s32(v1, R.u32(a2) >> 1);
                R.u64(v0, R(a2) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);

            LB1A4A8:
                c->f[1] = g.read<float>(player + posZ);
                R.s32(v0, R.u32(a1) + R.u32(a0));
                c->f[0] = 0.0f;
                c->f[14] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[15] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                c->f[13] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                PES6_CALL(bearingBetween, 0xB1A4C0);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB1A4D0);
                R.u64(s6, R(v0) & 0xFFFF);

            LB1A4DC:
                R.u64(a1, R(s6));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + desiredTravel, R.u32(s6));
                PES6_CALL(steerMotion, 0xB1A4E4);

            LB1A4EC:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                {
                    delay(0xB1A4F8);
                    R.s32(v0, 0x41F00000);
                    goto LB1EF74;
                }
                R.u64(at, R.s(s0) < 11);
                if (!R(at))
                {
                    delay(0xB1A504);
                    R.s32(v0, 3);
                    goto LB1EFA4;
                }

            LB1A50C:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB1A544;
                R.s32(v1, word(info));
                R.s32(v0, 0x41A00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1A544;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xB1A53C);

            LB1A544:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1A544);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1A550);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1A55C);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1A56C);
                return finishTick();

            LB1ECB8:
                R.u64(a0, R(s3) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1ECBC);
                if (!R(v0))
                    goto LB1EDEC;
                R.s32(a2, byte(team));
                R.s32(a1, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.s32(a0, byte(slot));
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
                R.s32(a1, R.u32(v1) << 4);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1EDEC;
                R.s32(v0, R.u32(s3) - 30);
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1ED70);
                if (R(v0))
                    goto LB1EE38;
                R.u64(at, R.s(s3) < 96);
                if (!R(at))
                    goto LB1EE38;
                R.s32(v0, 0x2AAA0000);
                R.s32(s1, ball());
                R.u64(v0, R(v0) | 0xAAAB);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1EDAC);
                R.s32(a0, 16);
                R.s32(v1, 0x41000000);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(s1) + 0x7FC);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1EDE4);
                R.s32(v0, g.read<uint16_t>(R.u32(s1) + 0x58));
                PES6_BACK(0xB1A160);
                goto LB1A160;

            LB1EDEC:
                R.s32(s1, ball());
                R.s32(v0, 0x433C0000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x40C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(s1) + 0x30);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(s5)) <= 0)
                {
                    delay(0xB1EE1C);
                    R.s32(s5, 0u - R.u32(s5));
                    goto LB1EE24;
                }

            LB1EE24:
                R.u64(at, R.s(s5) < 33);
                if (R(at))
                {
                    PES6_BACK(0xB1A15C);
                    goto LB1A15C;
                }
                delay(0xB1EE30);
                R.s32(s5, 32);
                PES6_BACK(0xB1A15C);
                goto LB1A15C;

            LB1EE38:
                R.s32(v0, 0x2AAA0000);
                R.s32(s1, ball());
                R.u64(v0, R(v0) | 0xAAAB);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1EE58);
                R.s32(a0, 16);
                R.s32(v1, 0x40800000);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(s1) + 0x7FC);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xB1A15C);
                goto LB1A15C;

            LB1EE98:
                R.s32(a1, 2560);
                PES6_CALL(0xA1FE80, 0xB1EE98);
                delay(0xB1EEA0);
                R.u64(s1, R(v0));
                PES6_BACK(0xB1A290);
                goto LB1A290;

            LB1EEA8:
                R.s32(s1, R.u32(s1) + 1024);
                PES6_CALL(randomRange, 0xB1EEA8);
                R.s32(v1, R.u32(v0) + 1152);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s1));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(v0, c->lo);
                R.s32(v0, R.u32(v0) + 4);
                R.u64(at, R.s(v0) < 25);
                if (R(at))
                    goto LB1EEDC;
                R.s32(v0, 24);

            LB1EEDC:
                R.s32(s5, R.u32(s5) + R.u32(v0));
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB1EEE8);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(s7, 40);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                delay(0xB1EEFC);
                R.u64(s6, R(v0) & 0xFFFF);
                PES6_BACK(0xB1A2F0);
                goto LB1A2F0;

            LB1EF04:
                R.u64(a2, R(s1));
                R.u64(a3, R(s5));
                R.u64(t0, R(s7));
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xB17BB0, 0xB1EF14);
                R.s32(v0, 0x590000);
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xB1EF20);
                R.s32(a0, word(info));
                R.s32(v0, 844);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xB1A4DC);
                    goto LB1A4DC;
                }
                R.s32(v0, 838);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xB1A4DC);
                    goto LB1A4DC;
                }
                R.s32(v0, 837);
                if (R(v1) == R(v0))
                {
                    delay(0xB1EF4C);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xB1A40C);
                    goto LB1A40C;
                }
                R.s32(v0, 842);
                if (R(v1) == R(v0))
                {
                    delay(0xB1EF58);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xB1A3EC);
                    goto LB1A3EC;
                }
                R.s32(v0, 836);
                if (R(v1) == R(v0))
                {
                    delay(0xB1EF64);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xB1A3CC);
                    goto LB1A3CC;
                }
                delay(0xB1EF6C);
                R.s32(v0, 0x590000);
                PES6_BACK(0xB1A42C);
                goto LB1A42C;

            LB1EF74:
                g.write<uint8_t>(player + movementMode, 0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, word(info));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    PES6_BACK(0xB1A544);
                    goto LB1A544;
                }
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xB1EF94);
                PES6_BACK(0xB1A544);
                goto LB1A544;

            LB1EFA4:
                delay(0xB1EFA4);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_BACK(0xB1A50C);
                goto LB1A50C;
            }

            // 0xB1A57C  Step 19
            Result turnIntoTouch()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1A57C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1A584);
                if (!R(v0))
                    goto LB1AABC;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1A598);
                if (!R(v0))
                    goto LB1AABC;
                R.u64(a0, R(s4));
                PES6_CALL(0xB180E0, 0xB1A5A8);
                R.u64(s6, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.u64(a1, R(s6));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB1A5C8);
                R.s32(a1, half(travel));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) << 1);
                R.u64(a0, R(s6));
                R.s32(s0, R.u32(v0) + 1024);
                PES6_CALL(coarseDistance, 0xB1A5E0);
                R.u64(v1, R(v0) & 0xFFFF);
                R.s32(v0, 128);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, word(info));
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v0, 866);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                {
                    const bool taken = R(v1) != R(v0);
                    delay(0xB1A604);
                    R.s32(s1, R.u32(s0) + R.u32(a0));
                    if (taken)
                        goto LB1A610;
                }
                R.s32(s1, R.u32(s1) + 1024);

            LB1A610:
                R.u64(at, R.s(s1) < 4097);
                {
                    const bool taken = R(at);
                    delay(0xB1A614);
                    R.s32(s0, 8);
                    if (taken)
                        goto LB1A620;
                }
                R.s32(s1, 4096);

            LB1A620:
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xB1A624);
                R.s32(a0, half(facing));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.u64(a1, R(s6));
                PES6_CALL(headingDistance, 0xB1A634);
                R.u64(v1, R(v0) & 0xFFFF);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1A640);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LB1A650;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);

            LB1A650:
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                PES6_CALL(coarseDistance, 0xB1A658);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    goto LB1EFAC;
                R.s32(v1, word(info));
                R.s32(v0, 886);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1EFAC;
                R.s32(v0, word(speed));
                R.u64(a0, R(s1));
                R.s32(a1, R.u32(v0) + 256);
                PES6_CALL(0xA1FE80, 0xB1A68C);
                delay(0xB1A694);
                R.u64(s1, R(v0));
                goto LB1EFAC;

            LB1A69C:
                R.s32(v1, 0x433C0000);
                c->f[3] = std::bit_cast<float>(R.u32(v1));
                R.s32(v1, 0x40800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = g.read<float>(R.u32(a0) + 0x30);
                R.s32(v1, 0x42000000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = g.fdiv(c->f[2], c->f[3]);
                R.s32(a0, g.read<uint32_t>(R.u32(a0) + 0x50));
                R.s32(v1, int32_t(R.u32(a0)) >> 12);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                {
                    const bool taken = int32_t(R.u32(a0)) >= 0;
                    delay(0xB1A6D0);
                    c->f[1] = ps2::add(c->f[0], c->f[1]);
                    if (taken)
                        goto LB1A6E0;
                }
                R.s32(v1, R.u32(a0) + 4095);
                R.s32(v1, int32_t(R.u32(v1)) >> 12);

            LB1A6E0:
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1A6F8);
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                goto LB1A7E4;

            LB1A700:
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, s2);
                R.s32(a0, R.u32(s2) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                delay(0xB1A71C);
                R.s32(s0, R.u32(v1) + 8);
                goto LB1A7E0;

            LB1A724:
                R.s32(v1, 0x433C0000);
                c->f[3] = std::bit_cast<float>(R.u32(v1));
                R.s32(a0, 0x42C80000);
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                R.s32(v1, R.u32(s3) << 1);
                R.s32(v1, R.u32(v1) + 200);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = g.fdiv(c->f[2], c->f[3]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1A760);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1A768;
                }

            LB1A768:
                R.s32(v1, -8);
                delay(0xB1A76C);
                R.s32(s0, R.u32(v1) - R.u32(a0));
                goto LB1A7E0;

            LB1A774:
                delay(0xB1A774);
                R.s32(s0, 2);
                goto LB1A7E0;

            LB1A77C:
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(s1) << 2);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, a0);
                R.s32(a0, R.u32(a0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(s1, R.u32(v1) + R.u32(a0));
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);

            LB1A7A4:
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1A7B0);
                    R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x50));
                    goto LB1F084;
                }
                R.s32(v1, 0x40E00000);
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = FPU_NEG_S(c->f[1]);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.s32(v1, 0x44EB0000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));

            LB1A7E0:
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);

            LB1A7E4:
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1A7F0);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1A7F8;
                }

            LB1A7F8:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s0));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1A814);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1A824;
                }
                delay(0xB1A81C);
                R.s32(s5, R.u32(v0) - R.u32(v1));
                goto LB1A82C;

            LB1A824:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s5, R.u32(v0) - R.u32(v1));

            LB1A82C:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1A82C);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1A864;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB1A878;

            LB1A864:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 8192);
                R.s32(s5, R.u32(s5) - R.u32(v0));

            LB1A878:
                R.s32(v0, ball());
                c->f[0] = 0.0f;
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1A8E0;
                c->f[2] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(v0, 0x41000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x591E70);
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1A8E0;
                R.s32(v1, R.u32(s5) << 1);
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) + R.u32(s5));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(s5, R.u32(v0) + R.u32(v1));

            LB1A8E0:
                if (int32_t(R.u32(s5)) <= 0)
                    goto LB1AA78;
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(a1, R.u32(s3) >> 31);
                R.u64(a0, c->hi);
                R.s32(v1, word(info));
                R.s32(v0, 880);
                R.s32(a0, int32_t(R.u32(a0)) >> 3);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB1A914);
                    R.s32(a2, R.u32(a0) + 6);
                    if (taken)
                        goto LB1AA48;
                }
                if (motionIn(v0, R(v1), {457, 877}))
                    goto LB1A9E8;
                if (motionIn(v0, R(v1), {918, 286, 890}))
                    goto LB1A960;
                delay(0xB1A958);
                R.s32(v0, 0xAE4C0000);
                goto LB1AA18;

            LB1A960:
                R.s32(v1, R.u32(a2) << 3);
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) - R.u32(a2));
                R.u64(a1, R(v0) | 0x6667);
                R.s32(v0, R.u32(v1) << 1);
                multiply(a1, v0);
                R.s32(a0, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, R.u32(s1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.s32(a2, R.u32(v1) + R.u32(a0));
                multiply(a1, v0);
                R.s32(a0, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(s1, R.u32(v1) + R.u32(a0));
                multiply(v0, s5);
                R.s32(v1, R.u32(s5) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s5));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1A9D8);
                delay(0xB1A9E0);
                R.s32(s0, R.u32(s0) + R.u32(v0));
                goto LB1AA78;

            LB1A9E8:
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) << 2);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a2, R.u32(v0) + R.u32(v1));
                R.s32(v0, 0xAE4C0000);

            LB1AA18:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s5);
                R.s32(v1, R.u32(s5) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s5));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1AA38);
                delay(0xB1AA40);
                R.s32(s0, R.u32(s0) + R.u32(v0));
                goto LB1AA78;

            LB1AA48:
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s5);
                R.s32(v1, R.u32(s5) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s5));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1AA6C);
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1AA78:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    delay(0xB1AA80);
                    R.s32(a0, 256);
                    goto LB1F254;
                }
                R.s32(s3, 32);

            LB1AA8C:
                R.s32(v0, R.u32(s2) << 3);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                R.s32(a0, R.u32(v0) << 3);
                PES6_CALL(0xBBB7F0, 0xB1AA94);
                R.u64(v0, R(v0) & 0xFF);
                R.u64(a2, R(s1));
                R.s32(v0, R.u32(s6) + R.u32(v0));
                R.u64(a3, R(s0));
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(t0, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(0xB17BB0, 0xB1AAB4);

            LB1AABC:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1AABC);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1AAC8);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1AAD4);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1AADC);
                return finishTick();

            LB1EFAC:
                R.s32(t0, byte(team));
                R.s32(a3, 0x590000);
                R.s32(v0, ball());
                R.s32(v1, 0x43370000);
                R.s32(a2, byte(slot));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(a0, word(info));
                R.s32(a3, R.u32(a3) + 10624);
                R.s32(v1, 883);
                R.s32(a1, R.u32(t0) << 4);
                R.s32(t1, R.u32(a1) - R.u32(t0));
                R.s32(a1, R.u32(a2) << 4);
                R.s32(t0, R.u32(t1) << 3);
                R.s32(a2, R.u32(a1) - R.u32(a2));
                R.s32(t0, R.u32(t0) - R.u32(t1));
                R.s32(a1, R.u32(a2) << 3);
                R.s32(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.s32(a1, R.u32(a1) - R.u32(a2));
                R.s32(a2, R.u32(t0) << 8);
                R.s32(a1, R.u32(a1) << 3);
                c->f[0] = g.read<float>(R.u32(v0) + 0x14);
                R.s32(a2, R.u32(a3) + R.u32(a2));
                R.s32(a1, R.u32(a1) + R.u32(a2));
                R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x8C));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                R.u64(a1, R(a1) << 56);
                R.u64(a1, R(a1) >> 58);
                R.s32(a1, R.u32(a1) + 148);
                c->f[1] = ps2::fromInt(int32_t(R.u32(a1)));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0xB1A77C);
                    goto LB1A77C;
                }
                R.s32(v1, 865);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0xB1A77C);
                    goto LB1A77C;
                }
                R.s32(v1, 457);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0xB1A774);
                    goto LB1A774;
                }
                R.s32(v1, 880);
                if (R(a0) == R(v1))
                {
                    delay(0xB1F05C);
                    c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                    PES6_BACK(0xB1A724);
                    goto LB1A724;
                }
                R.s32(v1, 886);
                if (R(a0) == R(v1))
                {
                    delay(0xB1F068);
                    R.s32(v1, 0x66660000);
                    PES6_BACK(0xB1A700);
                    goto LB1A700;
                }
                R.s32(v1, 885);
                if (R(a0) == R(v1))
                {
                    delay(0xB1F074);
                    R.s32(a0, ball());
                    PES6_BACK(0xB1A69C);
                    goto LB1A69C;
                }
                delay(0xB1F07C);
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                PES6_BACK(0xB1A7A4);
                goto LB1A7A4;

            LB1F084:
                R.u64(v1, R.s(a0) < 8192);
                if (R(v1))
                {
                    delay(0xB1F088);
                    R.s32(v1, 0x46240000);
                    goto LB1F1DC;
                }

            LB1F090:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v0, R.u32(v0) + 12288);
                R.u64(at, R.s(v0) < R.s(a0));
                if (R(at))
                    goto LB1F0C4;
                R.s32(v0, 0x460D0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F154;

            LB1F0C4:
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1F0D0);
                    R.s32(v0, 0x66660000);
                    goto LB1F10C;
                }
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(s5, R.u32(v0) + R.u32(v1));
                R.u64(a0, R(s5));
                PES6_CALL(randomRange, 0xB1F0F8);
                R.s32(v0, R.u32(s5) + R.u32(v0));
                delay(0xB1F104);
                R.s32(s0, R.u32(s0) + R.u32(v0));
                goto LB1F154;

            LB1F10C:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1F124);
                R.s32(v1, 0x3E0F0000);
                R.u64(v1, R(v1) | 0x83E1);
                multiply(v1, s2);
                R.s32(a0, R.u32(s2) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(s0, R.u32(s0) + R.u32(v0));

            LB1F154:
                R.s32(v0, ball());
                c->f[0] = 0.0f;
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F1C8;
                R.s32(v1, 0x590000);
                c->f[1] = g.read<float>(0x591E70);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F1C8;
                c->f[1] = ps2::sub(c->f[0], c->f[1]);
                R.s32(v1, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(s0, R.u32(s0) - R.u32(v1));
                R.u64(at, R.s(s0) < -20);
                if (!R(at))
                    goto LB1F1B8;
                R.s32(s0, -20);

            LB1F1B8:
                R.u64(at, R.s(s0) < -3);
                if (R(at))
                    goto LB1F1C8;
                R.s32(s0, -4);

            LB1F1C8:
                R.u64(at, R.s(s0) < 21);

            LB1F1CC:
                if (R(at))
                {
                    PES6_BACK(0xB1A7E0);
                    goto LB1A7E0;
                }
                delay(0xB1F1D4);
                R.s32(s0, 20);
                PES6_BACK(0xB1A7E0);
                goto LB1A7E0;

            LB1F1DC:
                R.u64(v1, R(v1) | 0x8000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1F1EC);
                    R.u64(at, R.s(a1) < -343);
                    goto LB1F244;
                }
                c->f[2] = FPU_NEG_S(c->f[1]);

            LB1F1F8:
                R.s32(v1, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v1, 0x42C80000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[0], c->f[1]);
                R.s32(v1, R.u32(s3) << 1);
                R.s32(v1, R.u32(v1) + 500);
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1F23C);
                R.u64(at, R.s(s0) < 21);
                PES6_BACK(0xB1F1CC);
                goto LB1F1CC;

            LB1F244:
                if (R(at))
                {
                    PES6_BACK(0xB1F090);
                    goto LB1F090;
                }
                delay(0xB1F24C);
                c->f[2] = FPU_NEG_S(c->f[1]);
                PES6_BACK(0xB1F1F8);
                goto LB1F1F8;

            LB1F254:
                PES6_CALL_NOP(randomRange, 0xB1F254);
                R.s32(v1, R.u32(v0) + 768);
                R.s32(a0, 16);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s1));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(v0, c->lo);
                R.s32(s3, R.u32(v0) + 8);
                PES6_CALL(randomRange, 0xB1F278);
                R.s32(v0, R.u32(v0) + 288);
                multiply(s1, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1F288);
                    R.s32(v0, int32_t(R.u32(v1)) >> 8);
                    if (taken)
                        goto LB1F298;
                }
                R.s32(v0, R.u32(v1) + 255);
                R.s32(v0, int32_t(R.u32(v0)) >> 8);

            LB1F298:
                R.u64(at, R.s(s3) < 33);
                {
                    const bool taken = R(at);
                    delay(0xB1F29C);
                    R.s32(s1, R.u32(v0) + 1024);
                    if (taken)
                        goto LB1F2A8;
                }
                R.s32(s3, 32);

            LB1F2A8:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(s0, R.u32(s0) + R.u32(s3));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB1F2B4);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(s3, 40);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                delay(0xB1F2C8);
                R.u64(s6, R(v0) & 0xFFFF);
                PES6_BACK(0xB1AA8C);
                goto LB1AA8C;
            }

            // 0xB1AAEC  Step 20
            Result steerAfterTouch()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1AAEC);
                R.s32(a0, word(info));
                R.s32(a1, 10);
                PES6_CALL(testFrame, 0xB1AAF8);
                if (!R(v0))
                    goto LB1B088;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1AB0C);
                if (!R(v0))
                    goto LB1B088;
                R.u64(a0, R(s4));
                PES6_CALL(0xB180E0, 0xB1AB1C);
                R.u64(s5, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.u64(a1, R(s5));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB1AB3C);
                R.s32(a1, half(travel));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) << 1);
                R.u64(a0, R(s5));
                R.s32(s1, R.u32(v0) + 2048);
                PES6_CALL(coarseDistance, 0xB1AB54);
                R.u64(a0, R(v0) & 0xFFFF);
                R.u64(at, R.s(a0) < 33);
                {
                    const bool taken = !R(at);
                    delay(0xB1AB64);
                    R.u64(s7, 0);
                    if (taken)
                        goto LB1AB84;
                }
                R.s32(v1, word(speed));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1AB70);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB1AB80;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB1AB80:
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1AB84:
                R.s32(v1, word(info));
                R.s32(v0, 128);
                R.s32(a0, R.u32(v0) - R.u32(a0));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v0, 881);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xB1AB9C);
                    R.s32(s1, R.u32(s1) + R.u32(a0));
                    if (taken)
                        goto LB1ABCC;
                }
                R.s32(v0, 879);
                if (R(v1) == R(v0))
                    goto LB1ABC4;
                R.s32(v0, 878);
                if (R(v1) == R(v0))
                {
                    delay(0xB1ABB4);
                    R.s32(s1, R.u32(s1) + 1024);
                    goto LB1ABC4;
                }
                delay(0xB1ABBC);
                R.s32(v0, ball());
                goto LB1ABD8;

            LB1ABC4:
                delay(0xB1ABC4);
                R.s32(s0, 4);
                goto LB1AC80;

            LB1ABCC:
                R.s32(s1, R.u32(s1) + 1024);
                delay(0xB1ABD0);
                R.s32(s0, 2);
                goto LB1AC80;

            LB1ABD8:
                c->f[0] = 0.0f;
                c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1ABE4);
                    R.s32(v0, 0x433C0000);
                    goto LB1AC38;
                }
                R.s32(v0, 0x433C0000);
                R.s32(v1, 0x40C00000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x41000000);
                c->f[1] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(s0) < 9);
                if (R(at))
                    goto LB1AC70;
                delay(0xB1AC30);
                R.s32(s0, 8);
                goto LB1AC70;

            LB1AC38:
                R.s32(v1, 0x40400000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40800000);
                c->f[1] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(s0, 0u - R.u32(v0));

            LB1AC70:
                R.u64(at, R.s(s1) < 4097);
                if (R(at))
                    goto LB1AC80;
                R.s32(s1, 4096);

            LB1AC80:
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                c->f[3] = g.read<float>(0x591E70);
                c->f[2] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(v0, 0x41000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::add(c->f[0], c->f[3]);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1AD18;
                c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1AD18;
                c->f[0] = ps2::sub(c->f[2], c->f[3]);
                R.s32(v1, 0x40800000);
                R.s32(v0, 0x40000000);
                R.s32(s7, 1);
                c->f[2] = FPU_NEG_S(c->f[0]);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v1, R.u32(s0) - R.u32(v0));
                R.u64(s0, R(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1AD18:
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                PES6_CALL(0xA0EB90, 0xB1AD1C);
                R.s32(a2, byte(team));
                R.s32(v1, 0x43370000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(a0, byte(slot));
                R.s32(a1, 0x590000);
                R.s32(v0, ball());
                R.s32(a1, R.u32(a1) + 10624);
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
                c->f[0] = g.read<float>(R.u32(v0) + 0x14);
                R.s32(a0, R.u32(a1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(v1, R.u32(v1) + 148);
                c->f[1] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (R(s7))
                    goto LB1AEC4;
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v1) < 8192);
                if (!R(at))
                    goto LB1AE30;
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.s32(v1, 0x46240000);
                R.u64(v1, R(v1) | 0x8000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1ADD8);
                    R.u64(at, R.s(a0) < -343);
                    goto LB1F2D0;
                }
                c->f[2] = FPU_NEG_S(c->f[1]);

            LB1ADE4:
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x42C80000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::mul(c->f[0], c->f[1]);
                R.s32(v0, R.u32(s3) << 1);
                R.s32(v0, R.u32(v0) + 500);
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1AE28);
                R.u64(at, R.s(s0) < 21);
                goto LB1AEC8;

            LB1AE30:
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1AE40);
                    R.s32(v0, 0x66660000);
                    goto LB1AE7C;
                }
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(s6, R.u32(v0) + R.u32(v1));
                R.u64(a0, R(s6));
                PES6_CALL(randomRange, 0xB1AE68);
                R.s32(v0, R.u32(s6) + R.u32(v0));
                delay(0xB1AE74);
                R.s32(s0, R.u32(s0) + R.u32(v0));
                goto LB1AEC4;

            LB1AE7C:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1AE94);
                R.s32(v1, 0x3E0F0000);
                R.u64(v1, R(v1) | 0x83E1);
                multiply(v1, s2);
                R.s32(a0, R.u32(s2) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(s0, R.u32(s0) + R.u32(v0));

            LB1AEC4:
                R.u64(at, R.s(s0) < 21);

            LB1AEC8:
                if (R(at))
                    goto LB1AED4;
                R.s32(s0, 20);

            LB1AED4:
                if (R(s7))
                    goto LB1AF24;
                R.u64(at, R.s(s1) < 6145);
                if (R(at))
                    goto LB1AF24;
                R.s32(a0, R.u32(s1) - 6144);
                PES6_CALL(0xAA2AE0, 0xB1AEE8);
                R.s32(v1, 0xAE4C0000);
                R.u64(v1, R(v1) | 0x415D);
                multiply(v1, v0);
                R.s32(a1, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(a0, 256);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(s0, R.u32(s0) + R.u32(v0));
                PES6_CALL(randomRange, 0xB1AF18);
                R.s32(s1, R.u32(v0) + 6144);

            LB1AF24:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1AF38);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1AF40;
                }

            LB1AF40:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s0));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1AF5C);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1AF6C;
                }
                delay(0xB1AF64);
                R.s32(s6, R.u32(v0) - R.u32(v1));
                goto LB1AF74;

            LB1AF6C:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s6, R.u32(v0) - R.u32(v1));

            LB1AF74:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1AF74);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1AFAC;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB1AFC0;

            LB1AFAC:
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v0, R.u32(v0) + 4096);
                R.s32(s6, R.u32(s6) - R.u32(v0));

            LB1AFC0:
                if (int32_t(R.u32(s6)) <= 0)
                    goto LB1B018;
                if (!R(s7))
                {
                    delay(0xB1AFC8);
                    R.s32(v0, 0xAE4C0000);
                    goto LB1AFE8;
                }
                R.u64(a1, R(s6));
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                PES6_CALL(0xAA24E0, 0xB1AFD8);
                delay(0xB1AFE0);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                goto LB1B018;

            LB1AFE8:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s6);
                R.s32(v1, R.u32(s6) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 8);
                R.s32(v0, R.u32(v0) + R.u32(s6));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1B00C);
                R.s32(s0, R.u32(s0) + R.u32(v0));

            LB1B018:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    delay(0xB1B020);
                    R.s32(a0, 256);
                    goto LB1F2E0;
                }
                R.s32(s3, 24);

            LB1B02C:
                R.s32(a0, R.u32(s2) << 5);
                PES6_CALL(0xBBB7F0, 0xB1B02C);
                R.u64(v0, R(v0) & 0xFF);
                R.u64(a2, R(s1));
                R.s32(v0, R.u32(s5) + R.u32(v0));
                R.u64(a3, R(s0));
                R.u64(s5, R(v0) & 0xFFFF);
                R.u64(t0, R(s3));
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                PES6_CALL(0xB17BB0, 0xB1B050);
                R.s32(a0, half(facing));
                R.u64(a1, R(s5));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB1B060);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xB1B070);
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(0x5926F0));
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));

            LB1B088:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                {
                    delay(0xB1B094);
                    R.s32(v0, 0x41F00000);
                    goto LB1F35C;
                }
                R.s32(v1, word(info));
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1B0C0;
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));

            LB1B0C0:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1B0C0);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1B0CC);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1B0D8);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1B0E0);
                return finishTick();

            LB1F2D0:
                if (R(at))
                {
                    PES6_BACK(0xB1AE30);
                    goto LB1AE30;
                }
                delay(0xB1F2D8);
                c->f[2] = FPU_NEG_S(c->f[1]);
                PES6_BACK(0xB1ADE4);
                goto LB1ADE4;

            LB1F2E0:
                PES6_CALL_NOP(randomRange, 0xB1F2E0);
                R.s32(v1, R.u32(v0) + 768);
                R.s32(a0, 16);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s1));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(v0, c->lo);
                R.s32(s3, R.u32(v0) + 16);
                PES6_CALL(randomRange, 0xB1F304);
                R.s32(v0, R.u32(v0) + 288);
                multiply(s1, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1F314);
                    R.s32(v0, int32_t(R.u32(v1)) >> 8);
                    if (taken)
                        goto LB1F324;
                }
                R.s32(v0, R.u32(v1) + 255);
                R.s32(v0, int32_t(R.u32(v0)) >> 8);

            LB1F324:
                R.u64(at, R.s(s3) < 33);
                {
                    const bool taken = R(at);
                    delay(0xB1F328);
                    R.s32(s1, R.u32(v0) + 1024);
                    if (taken)
                        goto LB1F334;
                }
                R.s32(s3, 32);

            LB1F334:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(s0, R.u32(s0) + R.u32(s3));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB1F340);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(s3, 40);
                R.s32(v0, R.u32(s5) + R.u32(v0));
                delay(0xB1F354);
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_BACK(0xB1B02C);
                goto LB1B02C;

            LB1F35C:
                g.write<uint8_t>(player + movementMode, 0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, word(info));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    PES6_BACK(0xB1B0C0);
                    goto LB1B0C0;
                }
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xB1F37C);
                PES6_BACK(0xB1B0C0);
                goto LB1B0C0;
            }

            // 0xB1B0F0  Step 21
            Result followThrough()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1B0F0);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1B0F8);
                if (!R(v0))
                    goto LB1B4B8;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1B10C);
                if (!R(v0))
                    goto LB1B4B8;
                R.u64(a0, R(s4));
                PES6_CALL(0xB180E0, 0xB1B11C);
                R.s32(a1, half(travel));
                R.u64(s5, R(v0) & 0xFFFF);
                R.u64(a0, R(s5));
                PES6_CALL(coarseDistance, 0xB1B12C);
                R.s32(v1, word(info));
                R.u64(s6, R(v0) & 0xFFFF);
                R.s32(v0, 869);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xB1B144);
                    R.s32(v0, ball());
                    goto LB1F38C;
                }
                R.s32(s1, 256);

            LB1B150:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a1)) <= 0)
                {
                    delay(0xB1B164);
                    R.s32(a1, 0u - R.u32(a1));
                    goto LB1B16C;
                }

            LB1B16C:
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, 0x66660000);
                R.s32(a1, R.u32(v1) + R.u32(a1));
                R.u64(a0, R(v0) | 0x6667);
                multiply(a0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + 96);
                divide(int32_t(R.u32(a1)), int32_t(R.u32(v0)));
                R.u64(v0, c->lo);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                multiply(a0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1B1B8);
                R.u64(at, R.s(s1) < 3073);
                {
                    const bool taken = R(at);
                    delay(0xB1B1C4);
                    R.s32(s7, R.u32(v0) + 4);
                    if (taken)
                        goto LB1B1D0;
                }
                R.s32(s1, 3072);

            LB1B1D0:
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                PES6_CALL(0xA0EB90, 0xB1B1D4);
                R.u64(v1, R(s6) & 0xFFFF);
                R.s32(a0, 128);
                R.s32(v1, R.u32(a0) - R.u32(v1));
                multiply(v1, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1B1EC);
                    R.s32(v0, int32_t(R.u32(v1)) >> 7);
                    if (taken)
                        goto LB1B1FC;
                }
                R.s32(v0, R.u32(v1) + 127);
                R.s32(v0, int32_t(R.u32(v0)) >> 7);

            LB1B1FC:
                R.s32(a0, half(facing));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.u64(a1, R(s5));
                PES6_CALL(headingDistance, 0xB1B204);
                R.u64(v1, R(v0) & 0xFFFF);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1B210);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LB1B220;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);

            LB1B220:
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                R.s32(s1, R.u32(s1) + R.u32(v0));
                PES6_CALL(coarseDistance, 0xB1B228);
                R.u64(s3, R(v0) & 0xFFFF);
                R.u64(at, R.s(s3) < 33);
                if (R(at))
                {
                    delay(0xB1B238);
                    R.s32(v0, word(speed));
                    goto LB1F428;
                }

            LB1B240:
                R.s32(v1, word(info));
                R.s32(v0, 455);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1B2A0;
                R.s32(v0, 456);
                if (R(v1) == R(v0))
                    goto LB1B2A0;
                R.s32(v0, 868);
                if (R(v1) == R(v0))
                {
                    delay(0xB1B264);
                    R.u64(at, R.s(s3) < 33);
                    goto LB1B274;
                }
                delay(0xB1B26C);
                R.s32(v0, 0x66660000);
                goto LB1B2B4;

            LB1B274:
                if (!R(at))
                {
                    delay(0xB1B274);
                    R.u64(a0, R(s1));
                    goto LB1B290;
                }
                R.u64(a0, R(s1));
                R.s32(a1, 5120);
                PES6_CALL(0xA1FE80, 0xB1B280);
                delay(0xB1B288);
                R.u64(s1, R(v0));
                goto LB1B2B0;

            LB1B290:
                R.s32(a1, 2560);
                PES6_CALL(0xA1FE80, 0xB1B290);
                delay(0xB1B298);
                R.u64(s1, R(v0));
                goto LB1B2B0;

            LB1B2A0:
                R.u64(a0, R(s1));
                R.s32(a1, 6912);
                PES6_CALL(0xA1FE80, 0xB1B2A4);
                R.u64(s1, R(v0));

            LB1B2B0:
                R.s32(v0, 0x66660000);

            LB1B2B4:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1B2CC);
                R.s32(v1, 0x3E0F0000);
                R.u64(v1, R(v1) | 0x83E1);
                multiply(v1, s2);
                R.s32(a1, R.u32(s2) >> 31);
                R.u64(a0, c->hi);
                R.s32(v1, word(commands));
                R.s32(a0, int32_t(R.u32(a0)) >> 3);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s6, R.u32(s7) + R.u32(v0));
                R.u64(v0, R(v1) & 0x800);
                if (R(v0))
                {
                    delay(0xB1B304);
                    R.s32(a0, 384);
                    goto LB1F43C;
                }
                R.s32(v1, ball());
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x591E70);
                c->f[20] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLE_S(c->f[20], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1B320);
                    R.u64(a0, R(s4));
                    goto LB1F4B4;
                }
                R.u64(a0, R(s4));
                R.s32(a1, -488);
                PES6_CALL(0x9F42B0, 0xB1B32C);
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                R.compare(FPU_C_OLT_S(c->f[20], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1B344);
                    R.u64(s3, 0);
                    goto LB1B3A0;
                }
                R.s32(v0, 0x590000);
                R.s32(v1, 0x41A00000);
                c->f[1] = g.read<float>(0x591E70);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::sub(c->f[1], c->f[20]);
                R.s32(v0, R.u32(s1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.s32(v1, R.u32(v0) << 1);
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.u64(v0, R(v0) | 0x6667);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(s1, R.u32(v0) + R.u32(v1));

            LB1B3A0:
                R.u64(at, R.s(s3) < 17);
                if (R(at))
                    goto LB1B3B0;
                R.s32(s3, 16);

            LB1B3B0:
                R.s32(v0, R.u32(s2) << 3);
                R.s32(s6, 48);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                R.s32(a0, R.u32(v0) << 3);
                PES6_CALL(0xBBB7F0, 0xB1B3BC);
                R.s32(a1, ball());
                R.u64(v0, R(v0) & 0xFF);
                R.s32(v0, R.u32(s5) + R.u32(v0));
                c->f[0] = g.read<float>(R.u32(a1) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) <= 0;
                    delay(0xB1B3E0);
                    R.u64(s5, R(v0) & 0xFFFF);
                    if (taken)
                        goto LB1B3F0;
                }
                delay(0xB1B3E8);
                R.s32(v0, g.read<uint32_t>(R.u32(a1) + 0x50));
                goto LB1B3F8;

            LB1B3F0:
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(a1) + 0x50));

            LB1B3F8:
                R.s32(v1, R.u32(s3) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s3));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s3));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1B410);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1B420;
                }
                delay(0xB1B418);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                goto LB1B428;

            LB1B420:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(v1, R.u32(v0) - R.u32(v1));

            LB1B428:
                R.u64(at, R.s(v1) < 4097);
                if (R(at))
                    goto LB1B490;
                R.s32(v0, 0x40800000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = g.read<float>(R.u32(a1) + 0x7FC);
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x591E70);
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1B490;
                R.s32(v0, 0xAE4C0000);
                R.s32(a1, R.u32(v1) - 4096);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1B484);
                R.s32(s3, R.u32(s3) + R.u32(v0));

            LB1B490:
                R.u64(a2, R(s1));
                R.u64(a3, R(s3));
                R.u64(t0, R(s6));
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                PES6_CALL(0xB17BB0, 0xB1B4A0);
                R.u64(a1, R(s5));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + desiredTravel, R.u32(s5));
                PES6_CALL(steerMotion, 0xB1B4B0);

            LB1B4B8:
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1B4BC);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1B4C4);
                if (R(v0))
                    return finishTick();
                R.s32(v1, word(info));
                R.s32(v0, 882);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1B4FC;
                R.s32(v0, 371);
                if (R(v1) == R(v0))
                    goto LB1B4FC;
                delay(0xB1B4F4);
                R.u64(a0, R(s4));
                goto LB1B578;

            LB1B4FC:
                R.u64(at, R.s(s0) < 11);
                if (!R(at))
                    goto LB1B540;
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1B508);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xB1B514);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 40);
                if (R(v0))
                    goto LB1B540;
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xB13270, 0xB1B530);
                if (R(v0))
                    goto LB1B574;

            LB1B540:
                R.s32(a0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x2));
                R.s32(a1, R.u32(v0) << 1);
                PES6_CALL(testFrame, 0xB1B54C);
                if (!R(v0))
                    goto LB1B574;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 2049);
                if (R(at))
                    goto LB1B574;
                R.u64(a0, R(s4));
                PES6_CALL(0xA552A0, 0xB1B56C);

            LB1B574:
                R.u64(a0, R(s4));

            LB1B578:
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1B578);
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1B580);
                return finishTick();

            LB1F38C:
                R.u64(a1, R(s5));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xB1F39C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a0, ball());
                R.s32(v1, R.u32(v0) << 1);
                R.s32(v0, 0x590000);
                R.s32(s1, R.u32(v1) + 1536);
                c->f[1] = g.read<float>(0x591E70);
                R.s32(v1, 0x41800000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = g.read<float>(R.u32(a0) + 0x7FC);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.compare(FPU_C_OLT_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1F3D0);
                    R.s32(v0, R.u32(s2) << 2);
                    goto LB1F414;
                }

            LB1F3D8:
                R.u64(a0, R(s6) & 0xFFFF);
                R.u64(at, R.s(a0) < 65);
                if (!R(at))
                    goto LB1F400;
                R.s32(v1, word(speed));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1F3EC);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB1F3FC;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB1F3FC:
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1F400:
                R.s32(v0, 128);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.s32(v0, R.u32(v0) << 2);
                delay(0xB1F40C);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                PES6_BACK(0xB1B150);
                goto LB1B150;

            LB1F414:
                R.s32(a0, R.u32(v0) + R.u32(s2));
                PES6_CALL(randomRange, 0xB1F414);
                R.s32(v0, R.u32(v0) + 256);
                delay(0xB1F420);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                PES6_BACK(0xB1F3D8);
                goto LB1F3D8;

            LB1F428:
                R.u64(a0, R(s1));
                R.s32(a1, R.u32(v0) + 1024);
                PES6_CALL(0xA1FE80, 0xB1F42C);
                delay(0xB1F434);
                R.u64(s1, R(v0));
                PES6_BACK(0xB1B240);
                goto LB1B240;

            LB1F43C:
                PES6_CALL_NOP(randomRange, 0xB1F43C);
                R.s32(v1, R.u32(v0) + 896);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s1));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(s3, c->lo);
                R.s32(a0, 16);
                PES6_CALL(randomRange, 0xB1F45C);
                R.s32(v0, R.u32(v0) + 288);
                multiply(s1, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1F46C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 8);
                    if (taken)
                        goto LB1F47C;
                }
                R.s32(v0, R.u32(v1) + 255);
                R.s32(v0, int32_t(R.u32(v0)) >> 8);

            LB1F47C:
                R.u64(at, R.s(s3) < 25);
                {
                    const bool taken = R(at);
                    delay(0xB1F480);
                    R.s32(s1, R.u32(v0) + 1024);
                    if (taken)
                        goto LB1F48C;
                }
                R.s32(s3, 24);

            LB1F48C:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(s3, R.u32(s6) + R.u32(s3));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB1F498);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(s6, 48);
                R.s32(v0, R.u32(s5) + R.u32(v0));
                delay(0xB1F4AC);
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_BACK(0xB1B490);
                goto LB1B490;

            LB1F4B4:
                PES6_CALL_NOP(0xAA3540, 0xB1F4B4);
                R.s32(at, 0x100000);
                R.u64(at, R.s(v0) < R.s(at));
                if (!R(at))
                {
                    delay(0xB1F4C4);
                    R.s32(s3, -2);
                    PES6_BACK(0xB1B3A0);
                    goto LB1B3A0;
                }
                delay(0xB1F4CC);
                R.s32(s3, -8);
                PES6_BACK(0xB1B3A0);
                goto LB1B3A0;
            }

            // 0xB1B590  Step 33 / 32
            Result followBallHeading()
            {
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x58));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(sampleMovement, 0xB1B59C);
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1B5A4);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1B5B0);
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xB1B5C0);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(testActionChange, 0xB1B5CC);
                return finishTick();
            }

            // 0xB1B5DC  Step 48
            Result waitForKickWindow()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1B5DC);
                if (R(v0))
                {
                    delay(0xB1B5E4);
                    R.u64(a0, R(s4));
                    goto LB1F4D4;
                }

            LB1B5EC:
                R.u64(at, R.s(s8) < R.s(s0));

            LB1B5F0:
                if (!R(at))
                    goto LB1B600;
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1B5F8);

            LB1B600:
                R.u64(a0, R(s4));
                PES6_CALL(0xB04350, 0xB1B600);
                R.u64(a0, R(s4));
                R.s32(a1, 22);
                PES6_CALL(testActionChange, 0xB1B60C);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1B614);
                if (R(v0))
                    return finishTick();
                R.u64(v0, R.s(s0) < 12);
                if (R(v0))
                    return finishTick();
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (R(v0))
                    return finishTick();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return finishTick();
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA15770, 0xB1B654);
                return finishTick();

            LB1F4D4:
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1F4D4);
                if (!R(v0))
                {
                    PES6_BACK(0xB1B5EC);
                    goto LB1B5EC;
                }
                R.s32(v0, R.u32(s2) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 2);
                PES6_CALL(randomRange, 0xB1F4EC);
                R.s32(a0, R.u32(v0) + 3072);
                R.s32(v1, word(speed));
                R.s32(v0, word(state54));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1F504);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB1F514;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB1F514:
                R.s32(s1, R.u32(v0) + R.u32(a0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xB1F518);
                R.s32(a0, R.u32(s1) + R.u32(v0));
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0xA));
                R.s32(a1, R.u32(v0) + 2048);
                PES6_CALL(0xA1FE80, 0xB1F530);
                R.u64(s1, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1F53C);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                R.s32(a2, 1024);
                PES6_CALL(turnToward, 0xB1F54C);
                R.s32(v1, ball());
                R.u64(a1, R(v0) & 0xFFFF);
                R.s32(v0, 0x41E00000);
                R.u64(a2, R(s1));
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x41800000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[3] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::add(c->f[2], c->f[3]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1F594);
                delay(0xB1F59C);
                R.u64(at, R.s(s8) < R.s(s0));
                PES6_BACK(0xB1B5F0);
                goto LB1B5F0;
            }

            // 0xB1B664  Step 64
            Result checkRecovery()
            {
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(0x5926D8);
                R.s32(v0, g.read<uint8_t>(0x5926F4));
                if (int32_t(R.u32(v0)) < 0)
                {
                    delay(0xB1B674);
                    R.s32(v1, R.u32(v0) >> 1);
                    goto LB1B688;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1B680);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1B6A0;

            LB1B688:
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1B6A0:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1B6A4);
                    R.s32(v0, 3);
                    goto LB1B6B8;
                }
                R.s32(v0, 2);
                delay(0xB1B6B0);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                goto LB1B6BC;

            LB1B6B8:
                g.write<uint8_t>(player + movementMode, R.u32(v0));

            LB1B6BC:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0x979270, 0xB1B6C0);
                R.s32(v0, 0xC2C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x7FC);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                {
                    const bool taken = (c->fcr31 & 0x800000u);
                    delay(0xB1B6DC);
                    R.s32(a0, word(0x114));
                    if (taken)
                        goto LB1F5B4;
                }
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(0x5926E4));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB1B6F0);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB1B704;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1B6FC);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1B720;

            LB1B704:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1B720:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F5B4;
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (!R(v0))
                    goto LB1B77C;
                R.s32(v0, g.read<uint8_t>(0x5926EC));
                if (int32_t(R.u32(v0)) < 0)
                {
                    delay(0xB1B744);
                    R.s32(v1, R.u32(v0) >> 1);
                    goto LB1B758;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1B750);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1B770;

            LB1B758:
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1B770:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F5B4;

            LB1B77C:
                R.u64(at, R.s(a0) < 161);
                if (!R(at))
                    goto LB1F5B4;
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    delay(0xB1B790);
                    R.u64(a0, R(s4));
                    goto LB1F5A4;
                }
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xB1B7A0);
                setStep(0);
                return finishTick();

            LB1F5A4:
                PES6_CALL_NOP(applyQueuedAction, 0xB1F5A4);
                PES6_BACK(0xB1E3A8);
                return finishTick();

            LB1F5B4:
                R.u64(a0, R(s4));
                PES6_CALL(0xA14020, 0xB1F5B4);
                if (!R(v0))
                {
                    PES6_BACK(0xB1E3A8);
                    return finishTick();
                }
                R.s32(v0, byte(countdown));
                if (int32_t(R.u32(v0)) <= 0)
                    goto LB1F628;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(0x5926E4));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB1F5DC);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB1F5F0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1F5E8);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1F60C;

            LB1F5F0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1F60C:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1F6E4;
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0))
                    goto LB1F6E4;

            LB1F628:
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    delay(0xB1F630);
                    R.u64(a0, R(s4));
                    goto LB1F6AC;
                }
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (!R(v0))
                    goto LB1F6BC;

            LB1F648:
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);

            LB1F654:
                R.u64(a0, R(s4));

            LB1F658:
                R.s32(a1, 22);
                PES6_CALL(testActionChange, 0xB1F658);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1F660);
                if (R(v0))
                {
                    PES6_BACK(0xB1E3A8);
                    return finishTick();
                }
                R.s32(v1, byte(side));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 7759);
                R.s32(a0, byte(actorId));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) != R(v0))
                    goto LB1F69C;
                R.u64(a0, R(s4));
                PES6_CALL(0xA1DB30, 0xB1F694);

            LB1F69C:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xB1F69C);
                PES6_BACK(0xB1E3A8);
                return finishTick();

            LB1F6AC:
                PES6_CALL_NOP(applyQueuedAction, 0xB1F6AC);
                delay(0xB1F6B4);
                R.u64(a0, R(s4));
                PES6_BACK(0xB1F658);
                goto LB1F658;

            LB1F6BC:
                PES6_CALL_NOP(0xA07B40, 0xB1F6BC);
                if (!R(v0))
                {
                    PES6_BACK(0xB1F648);
                    goto LB1F648;
                }
                R.s32(v1, 27);
                R.s32(v0, 255);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
                delay(0xB1F6DC);
                g.write<uint32_t>(player + 0xAC, R.u32(v0));
                PES6_BACK(0xB1F654);
                goto LB1F654;

            LB1F6E4:
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xB1F6E8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                {
                    PES6_BACK(0xB1F654);
                    goto LB1F654;
                }
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(0x591E19));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xB1F654);
                    goto LB1F654;
                }
                R.s32(a0, 8);
                PES6_CALL(randomRange, 0xB1F714);
                R.s32(a0, R.u32(v0) + 16);
                PES6_CALL(0x2AE670, 0xB1F71C);
                R.s32(a0, byte(countdown));
                R.u64(a1, R(v0) & 0xFF);
                R.s32(v1, 24);
                R.s32(v0, 2);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                g.write<uint8_t>(player + countdown, R.u32(a0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xB1F740);
                setStep(R.u32(v0));
                PES6_BACK(0xB1F654);
                goto LB1F654;
            }

            // 0xB1B7A8  Step 112
            Result turnAndCollect()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1B7A8);
                g.write<uint8_t>(player + 0x51, 0);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1B7B4);
                if (!R(v0))
                    goto LB1B928;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1B7C8);
                if (!R(v0))
                {
                    delay(0xB1B7D0);
                    R.s32(v1, 3);
                    goto LB1F758;
                }
                R.s32(v1, word(info));
                R.s32(v0, 47);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xB1B7E4);
                    R.s32(a1, word(speed));
                    goto LB1B7F4;
                }
                delay(0xB1B7EC);
                R.s32(v0, 1024);
                goto LB1B7FC;

            LB1B7F4:
                R.s32(a0, 3072);
                PES6_CALL(minSigned, 0xB1B7F4);

            LB1B7FC:
                R.s32(a0, word(info));
                R.s32(v1, 355);
                R.s32(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(a0) != R(v1))
                {
                    delay(0xB1B808);
                    R.s32(v1, ball());
                    goto LB1F748;
                }
                R.s32(a0, ball());
                R.s32(v1, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(a0) + 0x30);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(s1) < -9);
                if (R(at))
                    goto LB1B840;
                R.s32(s1, -10);

            LB1B840:
                R.s32(s3, half(facing));
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                R.u64(a1, R(s3));
                PES6_CALL(0xAA2C30, 0xB1B84C);
                R.u64(s2, R(v0));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1B86C);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1B874;
                }

            LB1B874:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1B890);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1B8A0;
                }
                delay(0xB1B898);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                goto LB1B8A8;

            LB1B8A0:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(v0, R.u32(v0) - R.u32(v1));

            LB1B8A8:
                R.u64(at, R.s(v0) < 4097);
                if (R(at))
                    goto LB1B8C8;
                R.s32(a1, R.u32(v0) - 4096);
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                PES6_CALL(0xAA24E0, 0xB1B8BC);
                R.s32(s2, R.u32(s2) + R.u32(v0));

            LB1B8C8:
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                R.s32(a2, 0x40000);
                PES6_CALL(0xAA3740, 0xB1B8D0);
                R.u64(a1, R(s3));
                R.u64(a0, R(v0));
                R.s32(a2, 12288);
                PES6_CALL(turnToward, 0xB1B8E0);
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(a2, R(s2));
                R.u64(a3, R(s1));
                R.u64(a0, R(s4));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1B8F8);
                R.u64(a0, R(s4));
                R.s32(a1, 6);
                PES6_CALL(0x994F80, 0xB1B904);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xB1B90C);
                R.s32(v0, 0x590000);
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xB1B918);
                PES6_CALL_NOP(0xA97750, 0xB1B920);

            LB1B928:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xB1B928);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1B930);
                R.u64(a0, R(s4));
                R.s32(a1, 12);
                PES6_CALL(testActionChange, 0xB1B93C);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    delay(0xB1B94C);
                    R.u64(a0, R(s4));
                    goto LB1F77C;
                }
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(0x99E0C0, 0xB1B964);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xB1B970);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 16);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s0) < 9);
                if (!R(at))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(0xB07850, 0xB1B994);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xB1B9A4);
                return finishTick();

            LB1F748:
                R.s32(a0, 0xC1E00000);
                R.u64(s1, 0);
                delay(0xB1F750);
                g.write<uint32_t>(R.u32(v1) + 0x14, R.u32(a0));
                PES6_BACK(0xB1B840);
                goto LB1B840;

            LB1F758:
                R.s32(v0, 0x590000);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                R.s32(v1, byte(actorId));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xB1B928);
                    goto LB1B928;
                }
                R.s32(v0, 0x590000);
                delay(0xB1F774);
                g.write<uint8_t>(R.u32(v0) + 0x1E4C, 0);
                PES6_BACK(0xB1B928);
                goto LB1B928;

            LB1F77C:
                PES6_CALL_NOP(startKick, 0xB1F77C);
                PES6_BACK(0xB1E3A8);
                return finishTick();
            }

            // 0xB1B9B4  Step 128
            Result chooseContestMotion()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xB1B9B4);
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1B9BC);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1B9C4);
                if (R(v0))
                {
                    delay(0xB1B9CC);
                    R.u64(a0, R(s4));
                    goto LB1F78C;
                }

            LB1B9D4:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB2024C;
                R.s32(a2, byte(team));
                R.s32(a1, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.s32(a0, byte(slot));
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
                R.s32(v1, R.u32(v1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(a1, R.u32(v1) << 4);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                    goto LB2024C;

            LB1BA88:
                R.u64(a0, R(s4));

            LB1BA8C:
                R.s32(a1, 10);
                PES6_CALL(testActionChange, 0xB1BA8C);
                if (R(v0))
                    return finishTick();
                R.u64(v0, R.s(s0) < 28);
                if (R(v0))
                    goto LB1BAC8;
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    goto LB1BAC8;
                R.u64(a0, R(s4));
                PES6_CALL(0xB04740, 0xB1BAB8);
                if (R(v0))
                    return finishTick();

            LB1BAC8:
                R.s32(a0, word(info));
                R.s32(v0, 471);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1BB40;
                R.s32(v0, word(0x94));
                if (!R(v0))
                    goto LB1BB40;
                R.u64(v0, R.s(s0) < 12);
                if (R(v0))
                    goto LB1BB40;
                if (motionIn(v0, R(v1), {803, 451, 812}))
                    goto LB20390;
                R.s32(v0, 791);
                if (R(v1) == R(v0))
                {
                    delay(0xB1BB1C);
                    R.s32(v0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB203B0;
                }

            LB1BB24:
                R.s32(a0, word(info));
                R.s32(a1, 471);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xB1BB2C);

            LB1BB34:
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xB1BB38);

            LB1BB40:
                R.s32(a0, word(info));
                R.s32(v0, 452);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1BB5C;
                delay(0xB1BB54);
                R.u64(at, R.s(s0) < 13);
                goto LB1BB94;

            LB1BB5C:
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    goto LB1BB90;
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s0));
                if (!R(at))
                    goto LB1BB90;
                R.s32(v0, 19);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);

            LB1BB90:
                R.u64(at, R.s(s0) < 13);

            LB1BB94:
                if (!R(at))
                    goto LB1BBB0;
                R.s32(v1, word(info));
                R.s32(v0, 471);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                    goto LB1BC04;

            LB1BBB0:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB1BC04;
                R.s32(a2, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(tryContestedApproach, 0xB1BBE0);
                if (!R(v0))
                    goto LB1BC04;
                R.s32(v1, 19);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xB1BBFC);
                setStep(R.u32(v0));
                return finishTick();

            LB1BC04:
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    delay(0xB1BC0C);
                    R.u64(at, R.s(s0) < 5);
                    goto LB1BC64;
                }
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1BC24);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xB1BC30);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 40);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s0) < 5);
                if (!R(at))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xB1BC54);
                return finishTick();

            LB1BC64:
                if (R(at))
                    goto LB203BC;
                R.u64(v0, R.s(s0) < R.s(s8));
                if (R(v0))
                    return finishTick();
                delay(0xB1BC78);
                R.u64(a0, R(s4));
                goto LB203C0;

            LB1F78C:
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1F78C);
                if (!R(v0))
                {
                    PES6_BACK(0xB1B9D4);
                    goto LB1B9D4;
                }
                g.write<uint32_t>(player + 0x94, 0);
                R.u64(a0, R(s4));
                R.s32(v0, ball());
                R.u64(s7, 0);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write<float>(R.u32(v0) + 0x14, c->f[0]);
                PES6_CALL(0xA7F1F0, 0xB1F7B0);
                R.u64(s1, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1F7BC);
                R.u64(s5, R(v0) & 0xFFFF);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xB1F7C8);
                R.s32(a0, word(info));
                R.s32(v0, 451);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1F7DC);
                    R.u64(a0, R(s4));
                    goto LB1F9DC;
                }
                if (motionIn(v0, R(v1), {791, 792}))
                    goto LB1F9B4;
                R.s32(v0, 815);
                if (R(v1) == R(v0))
                {
                    delay(0xB1F800);
                    R.s32(a0, 1024);
                    goto LB1F92C;
                }
                if (motionIn(v0, R(v1), {452, 453}))
                    goto LB1F8F8;
                if (motionIn(v0, R(v1), {812, 813, 814}))
                    goto LB1F8C4;
                if (motionIn(v0, R(v1), {804, 808, 810}))
                    goto LB1F870;
                delay(0xB1F868);
                R.s32(v0, half(facing));
                goto LB1F9FC;

            LB1F870:
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0xA));
                R.u64(a0, R(s1));
                PES6_CALL(0xA1FE80, 0xB1F878);
                R.s32(a3, word(info));
                R.u64(s1, R(v0));
                R.s32(v0, half(facing));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.u64(a0, R(s5));
                R.s32(a2, 1024);
                R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 10);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1F8B4);
                delay(0xB1F8BC);
                R.u64(s5, R(v0) & 0xFFFF);
                goto LB1FA08;

            LB1F8C4:
                R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(v0, half(facing));
                R.s32(a2, 2048);
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.u64(a0, R(s5));
                R.s32(v1, R.u32(a1) << 11);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1F8E8);
                delay(0xB1F8F0);
                R.u64(s5, R(v0) & 0xFFFF);
                goto LB1FA08;

            LB1F8F8:
                R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(v0, half(facing));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(a0, 1024);
                R.s32(v1, R.u32(a1) << 12);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_CALL(randomRange, 0xB1F918);
                R.u64(s7, 0);
                delay(0xB1F924);
                R.s32(s1, 4608);
                goto LB1FA08;

            LB1F92C:
                PES6_CALL_NOP(randomRange, 0xB1F92C);
                R.s32(a2, word(info));
                R.s32(a1, 1);
                R.s32(v0, half(facing));
                R.s32(v1, -1);
                R.u64(a0, R(s4));
                R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(v1) << 9);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_CALL(eightWayHeading, 0xB1F960);
                R.u64(a1, R(s5));
                R.u64(a0, R(v0));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB1F970);
                R.u64(s5, R(v0) & 0xFFFF);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xB1F97C);
                R.s32(v0, R.u32(s1) << 3);
                R.s32(s7, -2);
                R.s32(v1, R.u32(v0) - R.u32(s1));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                delay(0xB1F9AC);
                R.s32(s1, R.u32(v0) + R.u32(v1));
                goto LB1FA08;

            LB1F9B4:
                R.s32(a0, 256);
                PES6_CALL(randomRange, 0xB1F9B4);
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1F9BC);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                R.s32(a2, 3072);
                PES6_CALL(turnToward, 0xB1F9CC);
                delay(0xB1F9D4);
                R.u64(s5, R(v0) & 0xFFFF);
                goto LB1FA08;

            LB1F9DC:
                PES6_CALL_NOP(eightWayHeading, 0xB1F9DC);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB1F9EC);
                delay(0xB1F9F4);
                R.u64(s5, R(v0) & 0xFFFF);
                goto LB1FA08;

            LB1F9FC:
                R.s32(v0, R.u32(v0) + 2048);
                R.u64(v0, R(v0) & 0xF000);
                R.u64(s5, R(v0) & 0xFFFF);

            LB1FA08:
                R.u64(a2, R(s1));
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                PES6_CALL(0xAA2C30, 0xB1FA10);
                R.u64(s1, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xB1FA1C);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    goto LB1FA4C;
                R.u64(at, R.s(s1) < 6913);
                if (R(at))
                    goto LB1FA4C;
                R.s32(v0, 1);
                g.write<uint32_t>(player + 0x94, R.u32(v0));

            LB1FA4C:
                R.s32(v0, ball());
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xB1FA54);
                R.s32(v1, word(info));
                R.u64(s6, R(v0) & 0xFFFF);
                R.s32(v0, 804);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1FB0C;
                if (motionIn(v0, R(v1), {808, 451, 803, 807, 812, 813}))
                    goto LB1FB0C;
                R.s32(v0, 810);
                if (R(v1) == R(v0))
                {
                    delay(0xB1FAC0);
                    R.u64(a0, R(s1));
                    goto LB1FAFC;
                }
                if (motionIn(v0, R(v1), {814, 809}))
                    goto LB1FAE8;
                delay(0xB1FAE0);
                R.s32(v0, ball());
                goto LB1FB20;

            LB1FAE8:
                R.u64(a0, R(s1));
                R.s32(a1, 8192);
                PES6_CALL(0xA1FE80, 0xB1FAEC);
                delay(0xB1FAF4);
                R.u64(s1, R(v0));
                goto LB1FB1C;

            LB1FAFC:
                R.s32(a1, 7424);
                PES6_CALL(0xA1FE80, 0xB1FAFC);
                delay(0xB1FB04);
                R.u64(s1, R(v0));
                goto LB1FB1C;

            LB1FB0C:
                R.u64(a0, R(s1));
                R.s32(a1, 6400);
                PES6_CALL(0xA1FE80, 0xB1FB10);
                R.u64(s1, R(v0));

            LB1FB1C:
                R.s32(v0, ball());

            LB1FB20:
                R.s32(v1, 0xC4BC0000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1FC7C;
                R.s32(v1, 0x590000);
                R.s32(a0, byte(actorId));
                R.s32(v1, g.read<uint8_t>(0x591E19));
                if (R(a0) != R(v1))
                {
                    delay(0xB1FB44);
                    R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                    goto LB2017C;
                }
                R.s32(a3, byte(team));

            LB1FB50:
                R.s32(a2, 0x590000);
                R.s32(v1, 0xB30F0000);
                R.s32(a1, byte(slot));
                R.s32(a2, R.u32(a2) + 10624);
                R.u64(v1, R(v1) | 0x6353);
                R.s32(a0, R.u32(a3) << 4);
                R.s32(a3, R.u32(a0) - R.u32(a3));
                R.s32(a0, R.u32(a1) << 4);
                R.s32(a1, R.u32(a0) - R.u32(a1));
                R.s32(a0, R.u32(a3) << 3);
                R.s32(a3, R.u32(a0) - R.u32(a3));
                R.s32(a0, R.u32(a1) << 3);
                R.s32(a0, R.u32(a0) - R.u32(a1));
                R.s32(a1, R.u32(a3) << 8);
                R.s32(a0, R.u32(a0) << 3);
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x8C));
                R.u64(a0, R(a0) << 56);
                R.u64(a0, R(a0) >> 58);
                R.s32(a0, R.u32(a0) + 148);
                R.s32(a0, 0u - R.u32(a0));
                R.s32(a1, R.u32(a0) << 6);
                multiply(v1, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(v0, R.u32(v1) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[1] = ps2::fromInt(int32_t(R.u32(v0)));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB20190;
                R.s32(v1, word(info));
                R.s32(v0, 792);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB20190;
                R.s32(v0, 791);
                if (R(v1) == R(v0))
                    goto LB20190;
                R.s32(v0, 0x2AAA0000);
                R.u64(v0, R(v0) | 0xAAAB);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1FC20);
                R.s32(a0, 32);
                R.s32(v1, ball());
                R.s32(a0, R.u32(a0) - R.u32(v0));
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                R.s32(v0, 0xC0000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v0, R.u32(s2) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                R.s32(v0, R.u32(v0) << 3);
                delay(0xB1FC74);
                R.s32(s1, R.u32(s1) - R.u32(v0));
                goto LB1FE7C;

            LB1FC7C:
                R.s32(v1, 0x590000);
                R.s32(a0, byte(actorId));
                R.s32(v1, g.read<uint8_t>(0x591E19));
                if (R(a0) == R(v1))
                    goto LB1FCFC;
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(v0, R.s(v0) < 4096);
                if (R(v0))
                    goto LB1FCFC;
                R.s32(v0, 0xC53C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1FCFC;
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = FPU_NEG_S(c->f[2]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40E00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::mul(c->f[0], c->f[1]);
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1FCF4);
                R.s32(v1, word(info));
                goto LB1FD68;

            LB1FCFC:
                R.s32(v1, 0x433C0000);
                R.s32(v0, 0x40800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a1)) <= 0)
                {
                    delay(0xB1FD28);
                    R.s32(a1, 0u - R.u32(a1));
                    goto LB1FD30;
                }

            LB1FD30:
                R.s32(v0, 0x88880000);
                R.u64(v0, R(v0) | 0x8889);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(a1, R.u32(v0) - R.u32(a1));
                PES6_CALL(0xAA2AC0, 0xB1FD58);
                R.s32(s2, R.u32(v0) + 2);
                R.s32(v1, word(info));

            LB1FD68:
                R.s32(v0, 792);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1FDC4;
                R.s32(v0, 791);
                if (R(v1) == R(v0))
                    goto LB1FDC4;
                R.s32(v0, R.u32(s3) - 40);
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1FD8C);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0))
                    goto LB1FDC4;
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xB1FDB4);
                    R.s32(v0, 0u - R.u32(v0));
                    goto LB1FDBC;
                }

            LB1FDBC:
                R.s32(v0, R.u32(v0) << 3);
                R.s32(s1, R.u32(s1) + R.u32(v0));

            LB1FDC4:
                R.s32(v1, word(info));
                R.s32(v0, 791);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1FE7C;
                R.s32(v0, 792);
                if (R(v1) == R(v0))
                    goto LB1FE7C;
                if (motionIn(v0, R(v1), {810, 809}))
                    goto LB1FE04;
                delay(0xB1FDFC);
                R.u64(s3, R(s6) & 0xFFFF);
                goto LB1FE64;

            LB1FE04:
                R.s32(v0, word(speed));
                R.u64(a0, R(s1));
                R.s32(a1, R.u32(v0) + 1024);
                PES6_CALL(0xA1FE80, 0xB1FE0C);
                R.u64(v1, R(s6) & 0xFFFF);
                R.s32(s1, R.u32(v1) >> 4);
                R.u64(s6, R(v0));
                R.s32(s3, R.u32(v1) >> 5);
                R.u64(a0, R(s1));
                PES6_CALL(randomRange, 0xB1FE24);
                R.s32(v1, R.u32(s3) + 2);
                R.u64(a0, R(s1));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(s1, R.u32(s6) + R.u32(v0));
                PES6_CALL(randomRange, 0xB1FE4C);
                R.s32(v1, R.u32(s3) + 8);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                delay(0xB1FE5C);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                goto LB1FE7C;

            LB1FE64:
                R.s32(a0, R.u32(s3) >> 4);
                PES6_CALL(randomRange, 0xB1FE64);
                R.s32(v1, R.u32(s3) >> 5);
                R.s32(v1, R.u32(v1) + 4);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(s2, R.u32(s2) + R.u32(v0));

            LB1FE7C:
                R.s32(a0, 16);
                R.s32(s2, R.u32(s2) + R.u32(s7));
                PES6_CALL(randomRange, 0xB1FE80);
                R.s32(v1, R.u32(v0) + 72);
                R.s32(v0, ball());
                g.write<uint16_t>(R.u32(v0) + 0x6A, R.u32(v1));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1FEA8);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1FEB0;
                }

            LB1FEB0:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s2));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1FECC);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1FEDC;
                }
                delay(0xB1FED4);
                R.s32(s3, R.u32(v0) - R.u32(v1));
                goto LB1FEE4;

            LB1FEDC:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(s3, R.u32(v0) - R.u32(v1));

            LB1FEE4:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1FEE4);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1FF1C;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16384);
                if (!R(at))
                    goto LB1FF20;

            LB1FF1C:
                R.s32(s3, R.u32(s3) - 4096);

            LB1FF20:
                if (int32_t(R.u32(s3)) <= 0)
                    goto LB201F8;
                R.s32(v1, word(info));
                R.s32(v0, 810);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1FF50;
                R.s32(v0, 809);
                if (R(v1) == R(v0))
                    goto LB1FF50;
                delay(0xB1FF48);
                R.s32(v0, 0xAE4C0000);
                goto LB1FF8C;

            LB1FF50:
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xB1FF50);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x5926D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB201C0;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 16385);
                if (!R(at))
                    goto LB201C0;
                R.s32(v0, 0xAE4C0000);

            LB1FF8C:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 3);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1FFB0);
                R.s32(s2, R.u32(s2) + R.u32(v0));

            LB1FFBC:
                R.u64(at, R.s(s2) < 33);
                if (R(at))
                    goto LB201F8;
                R.s32(a0, 10240);
                R.u64(s3, R(s2));
                PES6_CALL(0xBBB7F0, 0xB1FFCC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a0, 20);
                R.s32(v0, R.u32(s5) + R.u32(v0));
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_CALL(randomRange, 0xB1FFE0);
                R.s32(v0, R.u32(v0) + 40);
                multiply(s2, v0, v1);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(s2, R.u32(v0) + R.u32(v1));
                R.s32(v1, R.u32(s3) - R.u32(s2));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(v0) << 2);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB20028);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LB20038;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);

            LB20038:
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(a0, 16);
                PES6_CALL(randomRange, 0xB2003C);
                R.s32(v1, R.u32(v0) + 50);
                R.s32(v0, ball());
                delay(0xB2004C);
                g.write<uint16_t>(R.u32(v0) + 0x6A, R.u32(v1));
                goto LB201F8;

            LB20054:
                delay(0xB20054);
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                goto LB2007C;

            LB2005C:
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint8_t>(0x5926E0));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                g.write<float>(R.u32(v0) + 0x26D8, c->f[0]);

            LB2007C:
                PES6_CALL_NOP(0xA97750, 0xB2007C);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xB20098);
                    R.s32(v0, 0u - R.u32(v0));
                    goto LB200A0;
                }

            LB200A0:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x46070000);
                R.u64(v0, R(v0) | 0xE400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB200C0);
                    c->f[12] = g.read<float>(player + posX);
                    goto LB20214;
                }
                R.s32(a2, ball());
                R.u64(a0, R(s5) & 0xFFFF);
                R.s32(v1, 0x10000);
                R.s32(v0, 0x8001);
                R.s32(a1, g.read<uint16_t>(R.u32(a2) + 0x58));
                R.s32(a0, R.u32(a1) - R.u32(a0));
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(v0, R.s(v1) < R.s(v0));
                g.write<uint8_t>(R.u32(a2) + 0x6C, R.u32(v0));

            LB200F0:
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s5));
                PES6_CALL(coarseDistance, 0xB200F8);
                R.u64(a2, R(s1));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB20110);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xB20118);
                R.s32(v1, ball());
                R.s32(a0, -2048);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, 804);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                R.s32(v1, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB20164;
                if (motionIn(v0, R(v1), {808, 810}))
                    goto LB20164;
                delay(0xB2015C);
                R.u64(a0, R(s4));
                PES6_BACK(0xB1BA8C);
                goto LB1BA8C;

            LB20164:
                R.u64(a1, R(s5));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + desiredTravel, R.u32(s5));
                PES6_CALL(steerMotion, 0xB2016C);
                PES6_BACK(0xB1BA88);
                goto LB1BA88;

            LB2017C:
                R.u64(at, R.s(v1) < 4096);
                if (!R(at))
                {
                    PES6_BACK(0xB1FC7C);
                    goto LB1FC7C;
                }
                delay(0xB20188);
                R.s32(a3, byte(team));
                PES6_BACK(0xB1FB50);
                goto LB1FB50;

            LB20190:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2AC0, 0xB201B0);
                delay(0xB201B8);
                R.s32(s2, R.u32(v0) + 2);
                PES6_BACK(0xB1FE7C);
                goto LB1FE7C;

            LB201C0:
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB201E8);
                delay(0xB201F0);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                PES6_BACK(0xB1FFBC);
                goto LB1FFBC;

            LB201F8:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xB2005C);
                    goto LB2005C;
                }
                delay(0xB2020C);
                R.s32(v0, 0x590000);
                PES6_BACK(0xB20054);
                goto LB20054;

            LB20214:
                c->f[13] = 0.0f;
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xB20218);
                R.s32(a1, half(facing));
                R.u64(a2, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.s32(a0, 0x10000);
                R.s32(v1, 0x8001);
                R.s32(a1, R.u32(a2) - R.u32(a1));
                R.s32(a0, R.u32(a1) + R.u32(a0));
                R.u64(a0, R(a0) & 0xFFFF);
                R.u64(v1, R.s(a0) < R.s(v1));
                delay(0xB20244);
                g.write<uint8_t>(R.u32(v0) + 0x6C, R.u32(v1));
                PES6_BACK(0xB200F0);
                goto LB200F0;

            LB2024C:
                R.s32(a2, half(facing));
                R.u64(a0, R(s4));
                R.s32(a1, 24);
                R.u64(a3, 0);
                R.u64(t0, 0);
                R.s32(t1, 254);
                R.u64(t2, 0);
                PES6_CALL(0x9C1230, 0xB20264);
                if (!R(v0))
                {
                    PES6_BACK(0xB1BA88);
                    goto LB1BA88;
                }
                R.u64(a0, R(s4));
                PES6_CALL(0x99DF40, 0xB20274);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                R.s32(a2, 2048);
                PES6_CALL(turnToward, 0xB20284);
                R.u64(s1, R(v0) & 0xFFFF);
                R.u64(a0, R(s4));
                PES6_CALL(0xA7F1F0, 0xB20290);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xB2029C);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0EB90, 0xB202AC);
                R.s32(v1, R.u32(v0) + 2048);
                R.s32(v0, ball());
                R.s32(a0, R.u32(s2) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(a1, R.u32(v0) + 512);
                PES6_CALL(0xA1FE80, 0xB202C4);
                R.u64(s2, R(v0));
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB202EC;
                PES6_CALL_NOP(0xA97750, 0xB202E4);

            LB202EC:
                R.s32(v1, ball());
                R.s32(v0, 0x41C00000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a1, R(s1));
                R.u64(a2, R(s2));
                R.u64(a0, R(s4));
                R.s32(t0, 48);
                c->f[0] = g.read<float>(R.u32(v1) + 0x7FC);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(0xB17BB0, 0xB2031C);
                R.s32(a2, byte(team));
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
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
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xB2036C);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -1536);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) - R.u32(a0));
                delay(0xB20388);
                g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                PES6_BACK(0xB1BA88);
                goto LB1BA88;

            LB20390:
                R.s32(a1, 471);
                R.s32(a2, 10);
                PES6_CALL(setMotion, 0xB20394);
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.u64(v0, R(v0) ^ 0x1);
                delay(0xB203A8);
                g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                PES6_BACK(0xB1BB34);
                goto LB1BB34;

            LB203B0:
                R.u64(v0, R(v0) ^ 0x1);
                delay(0xB203B4);
                g.write<uint8_t>(R.u32(a0) + 0x2D, R.u32(v0));
                PES6_BACK(0xB1BB24);
                goto LB1BB24;

            LB203BC:
                R.u64(a0, R(s4));

            LB203C0:
                PES6_CALL_NOP(startKick, 0xB203C0);
                PES6_BACK(0xB1E3A8);
                return finishTick();
            }

            // 0xB1BC80  Step 129
            Result approachContestedBall()
            {
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB1BD24;
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(v0, R.s(s0) < R.s(v0));
                if (R(v0))
                    goto LB1BD24;
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(0x5926EC));
                c->f[13] = g.read<float>(player + posZ);
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[14] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[15] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[12] = g.read<float>(player + posX);
                PES6_CALL(bearingBetween, 0xB1BCDC);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v0, 0x590000);
                R.s32(v1, word(info));
                R.s32(a1, g.read<uint8_t>(0x5926E0));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(a0, R.u32(v0) - R.u32(s0));
                PES6_CALL(0xA1FE80, 0xB1BD08);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(0xAB3B70, 0xB1BD18);
                g.write<uint16_t>(player + turnStep, R.u32(v0));

            LB1BD24:
                R.u64(a0, R(s4));
                R.s32(a1, -300);
                PES6_CALL(0xA99360, 0xB1BD28);
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1BD34);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1BD3C);
                if (!R(v0))
                    goto LB1C0E8;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1BD50);
                if (!R(v0))
                    goto LB1C0E8;
                R.s32(a2, word(info));
                R.s32(a1, 1);
                R.s32(v0, half(desiredTravel));
                R.s32(v1, -1);
                R.u64(a0, R(s4));
                R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 10);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s1, R(v0) & 0xFFFF);
                PES6_CALL(eightWayHeading, 0xB1BD84);
                R.u64(a1, R(s1));
                R.u64(a0, R(v0));
                R.s32(a2, 4608);
                PES6_CALL(turnToward, 0xB1BD94);
                R.s32(a3, word(info));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(v0, half(facing));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(a2, 2048);
                R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 10);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1BDC4);
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a1, 8192);
                PES6_CALL(0xB183E0, 0xB1BDD0);
                R.s32(a0, word(speed));
                R.s32(v1, word(state54));
                R.u64(at, R.s(v1) < R.s(a0));
                {
                    const bool taken = !R(at);
                    delay(0xB1BDE4);
                    R.u64(s1, R(v0) & 0xFFFF);
                    if (taken)
                        goto LB1BE0C;
                }
                R.s32(v0, R.u32(s2) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 2);
                PES6_CALL(randomRange, 0xB1BDF4);
                R.s32(v1, R.u32(v0) + 1536);
                R.s32(v0, word(state54));
                delay(0xB1BE04);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                goto LB1BE40;

            LB1BE0C:
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(a0) + R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB1BE18);
                    R.s32(s5, int32_t(R.u32(v0)) >> 2);
                    if (taken)
                        goto LB1BE28;
                }
                R.s32(v0, R.u32(v0) + 3);
                R.s32(s5, int32_t(R.u32(v0)) >> 2);

            LB1BE28:
                R.s32(v0, R.u32(s2) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 2);
                PES6_CALL(randomRange, 0xB1BE30);
                R.s32(v0, R.u32(v0) + 1536);
                R.s32(v0, R.u32(s5) + R.u32(v0));

            LB1BE40:
                R.s32(a0, R.u32(v0) + 1024);
                R.s32(v0, word(speed));
                R.s32(a1, R.u32(v0) + 2048);
                PES6_CALL(0xA1FE80, 0xB1BE48);
                R.u64(a0, R(v0));
                R.s32(a1, 7936);
                PES6_CALL(0xA1FE80, 0xB1BE54);
                R.u64(s5, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xB1BE60);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0EB90, 0xB1BE70);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB1BE78);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LB1BE88;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);

            LB1BE88:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                {
                    const bool taken = !R(v0);
                    delay(0xB1BE90);
                    R.s32(s5, R.u32(s5) + R.u32(v1));
                    if (taken)
                        goto LB1BEAC;
                }
                R.u64(at, R.s(s5) < 6913);
                if (R(at))
                    goto LB1BEAC;
                R.s32(v0, 1);
                g.write<uint32_t>(player + 0x94, R.u32(v0));

            LB1BEAC:
                R.s32(a0, word(info));
                R.s32(v0, 811);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1BEB8);
                    R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB1BF00;
                }
                R.s32(v0, 378);
                if (R(v1) == R(v0))
                {
                    delay(0xB1BEC4);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB1BED4;
                }
                delay(0xB1BECC);
                R.s32(v0, ball());
                goto LB1BF38;

            LB1BED4:
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s5, R.u32(s5) + 1024);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 9);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                delay(0xB1BEF8);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB1BF34;

            LB1BF00:
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(v0, half(facing));
                R.s32(a2, 12800);
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.u64(a0, R(s1));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 12);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1BF28);
                R.u64(s1, R(v0) & 0xFFFF);

            LB1BF34:
                R.s32(v0, ball());

            LB1BF38:
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB1BF3C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 13);
                if (R(at))
                {
                    delay(0xB1BF4C);
                    R.s32(v0, ball());
                    goto LB203D0;
                }

            LB1BF54:
                R.s32(a2, byte(team));
                R.s32(a1, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.s32(a0, byte(slot));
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
                R.s32(a1, R.u32(v1) << 4);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1BFE8);
                    R.s32(v0, 0x66660000);
                    goto LB20458;
                }
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                {
                    delay(0xB1BFFC);
                    R.s32(v0, 0x66660000);
                    goto LB1C030;
                }
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1C020);
                delay(0xB1C028);
                R.s32(a3, R.u32(v0) + 2);
                goto LB1C054;

            LB1C030:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1C048);
                R.s32(a3, R.u32(v0) + 2);

            LB1C054:
                R.u64(a2, R(s5));
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1C060);
                g.write<uint16_t>(player + desiredTravel, R.u32(s1));
                R.u64(a0, R(s4));
                R.s32(a1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(a1) + 0x30));
                c->f[0] = g.read<float>(R.u32(a1) + 0x38);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, R.u32(v0) - 2);
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(0x9F4AC0, 0xB1C098);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(0xAB3B70, 0xB1C0A8);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, half(turnStep));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + turnStep, R.u32(v0));

            LB1C0E8:
                R.u64(at, R.s(s8) < R.s(s0));
                if (!R(at))
                    goto LB1C208;
                R.s32(v0, half(facing));
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                {
                    delay(0xB1C104);
                    R.s32(v1, word(state54));
                    goto LB1C114;
                }
                delay(0xB1C10C);
                R.s32(a0, word(state54));
                goto LB1C138;

            LB1C114:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) << 3);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));

            LB1C138:
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(a1, R.u32(v0) - 1024);
                PES6_CALL(minSigned, 0xB1C140);
                R.s32(a1, word(state54));
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                R.s32(a0, R.u32(a1) << 2);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                multiply(v1, a0);
                R.s32(a1, R.u32(a0) >> 31);
                R.u64(v1, c->hi);
                R.u64(a0, R(v0));
                R.s32(v0, int32_t(R.u32(v1)) >> 2);
                R.s32(a1, R.u32(v0) + R.u32(a1));
                PES6_CALL(0xA1FE80, 0xB1C174);
                R.s32(a2, byte(team));
                R.u64(s1, R(v0));
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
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
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x6F));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xB1C1C8);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, v0);
                R.s32(a2, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, byte(speedAdjustment));
                R.u64(a1, R(s1));
                R.u64(a0, R(s4));
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v0, R.u32(v0) + 28);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xAFB7C0, 0xB1C200);

            LB1C208:
                R.u64(a0, R(s4));
                R.s32(a1, 10);
                PES6_CALL(testActionChange, 0xB1C20C);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s0) < 13);
                if (R(at))
                    goto LB1C27C;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB1C27C;
                R.s32(a2, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(tryContestedApproach, 0xB1C258);
                if (!R(v0))
                    goto LB1C27C;
                R.s32(v1, 19);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xB1C274);
                setStep(R.u32(v0));
                return finishTick();

            LB1C27C:
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    return finishTick();
                R.s32(v0, word(0x94));
                if (!R(v0))
                    return finishTick();
                R.u64(v0, R.s(s0) < 15);
                if (R(v0))
                    return finishTick();
                R.s32(a0, word(info));
                R.s32(a1, 471);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xB1C2AC);
                R.s32(v1, 14);
                R.s32(v0, 128);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(R.u32(v0));
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xB1C2C8);
                return finishTick();

            LB203D0:
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(facing));
                PES6_CALL(headingDistance, 0xB203D4);
                R.s32(v1, ball());
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a1, R.u32(v0) >> 2);
                R.u64(a0, R(s5));
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.s32(v1, R.u32(v1) - 1024);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.s32(a1, R.u32(v0) - R.u32(a1));
                PES6_CALL(0xA1FE80, 0xB20404);
                R.s32(a0, ball());
                R.s32(v1, 0x51EB0000);
                R.u64(v1, R(v1) | 0x851F);
                R.s32(a1, g.read<uint32_t>(R.u32(a0) + 0x50));
                R.s32(a0, R.u32(a1) << 4);
                R.s32(a1, R.u32(a0) - R.u32(a1));
                R.s32(a0, R.u32(a1) << 2);
                R.s32(a0, R.u32(a0) - R.u32(a1));
                R.s32(a0, R.u32(a0) << 1);
                multiply(v1, a0);
                R.s32(a1, R.u32(a0) >> 31);
                R.u64(v1, c->hi);
                R.u64(a0, R(v0));
                R.s32(v0, int32_t(R.u32(v1)) >> 5);
                R.s32(a1, R.u32(v0) + R.u32(a1));
                PES6_CALL(0xA1FE80, 0xB20448);
                delay(0xB20450);
                R.u64(s5, R(v0));
                PES6_BACK(0xB1BF54);
                goto LB1BF54;

            LB20458:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB20470);
                delay(0xB20478);
                R.s32(a3, R.u32(v0) - 6);
                PES6_BACK(0xB1C054);
                goto LB1C054;
            }

            // 0xB1C2D8  Step 130
            Result switchAfterContest()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xB1C2D8);
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1C2E0);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1C2E8);
                if (!R(v0))
                    goto LB1C328;
                R.s32(v0, word(0x114));
                R.u64(at, R(v0) < 256);
                if (!R(at))
                    goto LB1C328;
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint8_t>(0x5926E4));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                g.write<float>(R.u32(v0) + 0x26D8, c->f[0]);

            LB1C328:
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1C328);
                if (!R(v0))
                    goto LB1C400;
                R.s32(s0, ball());
                R.s32(a0, g.read<uint16_t>(R.u32(s0) + 0x58));
                R.s32(a1, 1536);
                PES6_CALL(0xBBB990, 0xB1C340);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, g.read<uint16_t>(R.u32(s0) + 0x58));
                R.s32(a1, 1536);
                R.s32(v0, g.read<uint8_t>(0x5926F0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s0));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[20] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0xBBB9C0, 0xB1C36C);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.s32(a0, byte(side));
                c->f[12] = FPU_MOV_S(c->f[20]);
                R.s32(v0, 0x590000);
                R.u64(a1, 0);
                R.s32(v0, g.read<uint8_t>(0x5926F0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[13] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0x987A80, 0xB1C3A0);
                R.s32(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 7763);
                R.s32(v0, 255);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0))
                {
                    delay(0xB1C3C4);
                    R.s32(a0, 1);
                    goto LB1C3D8;
                }
                R.s32(v0, 23);
                divide(int32_t(R.u32(v1)), int32_t(R.u32(v0)));
                R.u64(a0, c->hi);

            LB1C3D8:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 6736);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                if (R(s4) == R(a0))
                    goto LB1C400;
                R.s32(a1, 1);
                PES6_CALL(switchPlayer, 0xB1C3F8);

            LB1C400:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xB1C400);
                if (!R(v0))
                    return finishTick();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xB1C418);
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xB1C424);
                setStep(0);
                return finishTick();
            }

            // 0xB1C42C  Step 131
            Result switchDuringTurn()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xB1C42C);
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1C438);
                R.s32(a2, byte(speedAdjustment));
                R.s32(a0, 4352);
                R.s32(v0, word(speed));
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(a0) - R.u32(v1));
                R.u64(at, R.s(v0) < R.s(a1));
                if (!R(at))
                    goto LB20480;
                R.s32(a2, R.u32(a2) + 32);
                R.u64(a0, R(s4));
                PES6_CALL(0xAFB7C0, 0xB1C46C);
                delay(0xB1C474);
                R.s32(a0, word(info));
                goto LB20484;

            LB1C47C:
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB1C484);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB1C498;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1C490);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1C4B4;

            LB1C498:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1C4B4:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1C4E0;
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint8_t>(0x5926E8));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                g.write<float>(R.u32(v0) + 0x26D8, c->f[0]);

            LB1C4E0:
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(testFrame, 0xB1C4E4);
                if (!R(v0))
                    goto LB1C5BC;
                R.s32(s0, ball());
                R.s32(a0, g.read<uint16_t>(R.u32(s0) + 0x58));
                R.s32(a1, 1536);
                PES6_CALL(0xBBB990, 0xB1C4FC);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, g.read<uint16_t>(R.u32(s0) + 0x58));
                R.s32(a1, 1536);
                R.s32(v0, g.read<uint8_t>(0x5926F0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s0));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[20] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0xBBB9C0, 0xB1C528);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.s32(a0, byte(side));
                c->f[12] = FPU_MOV_S(c->f[20]);
                R.s32(v0, 0x590000);
                R.u64(a1, 0);
                R.s32(v0, g.read<uint8_t>(0x5926F0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[13] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0x987A80, 0xB1C55C);
                R.s32(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 7763);
                R.s32(v0, 255);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0))
                {
                    delay(0xB1C580);
                    R.s32(a0, 1);
                    goto LB1C594;
                }
                R.s32(v0, 23);
                divide(int32_t(R.u32(v1)), int32_t(R.u32(v0)));
                R.u64(a0, c->hi);

            LB1C594:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 6736);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                if (R(s4) == R(a0))
                    goto LB1C5BC;
                R.s32(a1, 1);
                PES6_CALL(switchPlayer, 0xB1C5B4);

            LB1C5BC:
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 3);
                R.u64(v0, R.s(v1) < R.s(v0));
                if (R(v0))
                    goto LB1C5F8;
                R.u64(a0, R(s4));
                PES6_CALL(0xB20F30, 0xB1C5E8);
                if (R(v0))
                    return finishTick();

            LB1C5F8:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xB1C5F8);
                if (!R(v0))
                    return finishTick();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xB1C608);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xB1C618);
                setStep(0);
                return finishTick();

            LB20480:
                R.s32(a0, word(info));

            LB20484:
                R.s32(a1, 6);
                PES6_CALL(testFrame, 0xB20484);
                if (!R(v0))
                {
                    PES6_BACK(0xB1C4E0);
                    goto LB1C4E0;
                }
                delay(0xB20494);
                R.s32(v0, 0x590000);
                PES6_BACK(0xB1C47C);
                goto LB1C47C;
            }

            // Motions 492..497 use two independent jump tables. The first
            // selects the turn adjustment, the second the follow-up. Preserve
            // the signed subtraction in v0 and the unsigned range test in at.
            bool redirectTarget(uint32_t motionInfo, uint32_t table)
            {
                const uint32_t motion = g.read<uint16_t>(motionInfo + 0x30);
                R.s32(v0, motion - 492u);
                R.u64(at, R(v0) < 6);
                if (!R(at))
                    return false;
                R.s32(v1, table);
                R.s32(v0, g.read<uint32_t>(table + 4 * R.u32(v0)));
                return true;
            }

            // 0xB1C620  Step 144
            Result redirectTouch()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1C620);
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xB1C628);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1C630);
                if (!R(v0))
                    goto LB1CB38;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1C644);
                if (!R(v0))
                    goto LB1CB38;
                R.s32(v0, g.read<uint32_t>(kPadDirKeys));
                if (!R(v0))
                {
                    delay(0xB1C65C);
                    R.s32(v0, half(travel));
                    goto LB1C68C;
                }
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xB1C664);
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(a0, 4096);
                PES6_CALL(0xBBB7F0, 0xB1C670);
                R.s32(a1, half(facing));
                R.s32(v0, R.u32(s1) + R.u32(v0));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a2, 16384);
                PES6_CALL(turnToward, 0xB1C684);

            LB1C68C:
                R.s32(a3, word(info));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(v0, half(facing));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(a2, 8192);
                R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 13);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1C6B4);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a2, 8192);
                PES6_CALL(turnToward, 0xB1C6C4);
                R.u64(s6, R(v0) & 0xFFFF);
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xB04540, 0xB1C6D4);
                R.s32(a0, word(info));
                R.u64(s1, R(v0) & 0xFFFF);
                if (!redirectTarget(R.u32(a0), 0xCAB660))
                    goto LB1C7F4;
                // Keep the local targets of each JR. Other table entries go
                // through the runtime, which can suspend the caller here.
                switch (R.u32(v0))
                {
                case 0xB1C714: goto LB1C714;
                case 0xB1C750: goto LB1C750;
                case 0xB1C78C: goto LB1C78C;
                case 0xB1C7C0: goto LB1C7C0;
                default:
                    c->pc = R.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0xB1C70C, 0,
                                                     PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
                }

            LB1C714:
                R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v1, -1);
                R.s32(v0, R.u32(v0) << 1);
                R.s32(s5, R.u32(v0) + 1536);
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.s32(v0, R.u32(v0) << 10);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                delay(0xB1C748);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB1C81C;

            LB1C750:
                R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v1, half(facing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(a1, 1);
                R.s32(s5, R.u32(v0) + 1536);
                R.s32(a0, -1);
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(v0, R.u32(a1) << 3);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 10);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                delay(0xB1C784);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB1C81C;

            LB1C78C:
                R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v1, half(facing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(a1, 1);
                R.s32(s5, R.u32(v0) + 3328);
                R.s32(a0, -1);
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(v0, R.u32(a1) << 13);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                delay(0xB1C7B8);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB1C81C;

            LB1C7C0:
                R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v1, half(facing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(a1, 1);
                R.s32(s5, R.u32(v0) + 3328);
                R.s32(a0, -1);
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(v0, R.u32(a1) << 13);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                delay(0xB1C7EC);
                R.u64(s1, R(v0) & 0xFFFF);
                goto LB1C81C;

            LB1C7F4:
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(s2) << 1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB1C7FC);
                    R.s32(v0, int32_t(R.u32(v1)) >> 2);
                    if (taken)
                        goto LB1C80C;
                }
                R.s32(v0, R.u32(v1) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);

            LB1C80C:
                R.s32(v0, R.u32(v0) + 3072);
                R.s32(s5, R.u32(v0) + R.u32(a0));
                PES6_CALL(randomRange, 0xB1C810);
                R.s32(s5, R.u32(s5) + R.u32(v0));

            LB1C81C:
                R.s32(v0, word(info));
                if (!redirectTarget(R.u32(v0), 0xCAB640))
                    goto LB1C850;
                switch (R.u32(v0))
                {
                case 0xB1C92C: goto LB1C92C;
                default:
                    c->pc = R.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0xB1C848, 0,
                                                     PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
                }

            LB1C850:
                R.s32(a1, half(travel));
                R.u64(a0, R(s1));
                PES6_CALL(headingDistance, 0xB1C854);
                R.s32(v1, ball());
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) >> 2);
                R.s32(a2, R.u32(s5) + R.u32(v0));
                c->f[0] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xB1C87C);
                    R.s32(a1, 0u - R.u32(v0));
                    goto LB1C888;
                }
                R.u64(a1, R(v0));

            LB1C888:
                R.s32(a0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.s32(v1, 0x66660000);
                R.s32(a1, R.u32(a0) + R.u32(a1));
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, s3);
                R.s32(a0, R.u32(s3) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + 48);
                divide(int32_t(R.u32(a1)), int32_t(R.u32(v1)));
                R.u64(v1, c->lo);
                {
                    const bool taken = int32_t(R.u32(v0)) <= 0;
                    delay(0xB1C8BC);
                    R.s32(s5, R.u32(a2) + R.u32(v1));
                    if (taken)
                        goto LB1C8CC;
                }
                delay(0xB1C8C4);
                R.s32(v1, 0x55550000);
                goto LB1C8D4;

            LB1C8CC:
                R.s32(v0, 0u - R.u32(v0));
                R.s32(v1, 0x55550000);

            LB1C8D4:
                R.u64(v1, R(v1) | 0x5556);
                multiply(v1, v0);
                R.s32(v1, R.u32(v0) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2B40, 0xB1C8EC);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                PES6_CALL(0xA0EB90, 0xB1C8FC);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xB1C908);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                R.u64(a1, R(s6));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB1C918);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) << 4);
                R.s32(s5, R.u32(s5) - R.u32(v0));

            LB1C92C:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 2);
                PES6_CALL(0xBBB7F0, 0xB1C934);
                R.s32(a0, ball());
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) + R.u32(v0));
                c->f[0] = 0.0f;
                c->f[3] = g.read<float>(R.u32(a0) + 0x30);
                R.compare(FPU_C_OLT_S(c->f[3], c->f[0]));
                {
                    const bool taken = !(c->fcr31 & 0x800000u);
                    delay(0xB1C954);
                    R.u64(s1, R(v0) & 0xFFFF);
                    if (taken)
                        goto LB2049C;
                }

            LB1C95C:
                R.s32(v0, 0x433C0000);
                R.s32(t1, byte(team));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(t0, 0x590000);
                c->f[1] = FPU_NEG_S(c->f[3]);
                R.s32(a1, 600);
                c->f[2] = g.fdiv(c->f[1], c->f[0]);
                R.s32(v1, R.u32(s3) << 1);
                R.s32(v1, R.u32(a1) - R.u32(v1));
                R.s32(v0, 0x447A0000);
                R.s32(a1, 0xB30F0000);
                R.s32(a3, byte(slot));
                R.s32(a2, R.u32(t1) << 4);
                R.s32(t0, R.u32(t0) + 10624);
                R.s32(t1, R.u32(a2) - R.u32(t1));
                R.u64(a1, R(a1) | 0x6353);
                R.s32(a2, R.u32(a3) << 4);
                R.s32(a3, R.u32(a2) - R.u32(a3));
                R.s32(a2, R.u32(t1) << 3);
                R.s32(t1, R.u32(a2) - R.u32(t1));
                R.s32(a2, R.u32(a3) << 3);
                R.s32(a2, R.u32(a2) - R.u32(a3));
                R.s32(a3, R.u32(t1) << 8);
                R.s32(a2, R.u32(a2) << 3);
                R.s32(a3, R.u32(t0) + R.u32(a3));
                R.s32(a2, R.u32(a2) + R.u32(a3));
                R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x8C));
                R.u64(a2, R(a2) << 56);
                R.u64(a2, R(a2) >> 58);
                R.s32(a3, R.u32(a2) + 148);
                R.s32(a2, R.u32(a3) << 2);
                R.s32(a2, R.u32(a3) - R.u32(a2));
                R.s32(a2, R.u32(a2) << 5);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                multiply(a1, a2);
                R.s32(v1, R.u32(a2) >> 31);
                R.u64(v0, c->hi);
                c->f[0] = g.read<float>(R.u32(a0) + 0x7FC);
                R.s32(v0, R.u32(v0) + R.u32(a2));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[1] = ps2::fromInt(int32_t(R.u32(v0)));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1CA30);
                    R.u64(a0, R(s3) << 48);
                    goto LB20518;
                }
                R.s32(v0, R.u32(s2) << 1);

            LB1CA3C:
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(s2));
                R.s32(v1, R.u32(v0) << 2);
                if (int32_t(R.u32(v1)) <= 0)
                {
                    delay(0xB1CA4C);
                    R.s32(v1, 0u - R.u32(v1));
                    goto LB1CA54;
                }

            LB1CA54:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xB1CA68);
                    R.s32(v0, 0u - R.u32(v0));
                    goto LB1CA70;
                }

            LB1CA70:
                R.s32(a1, half(facing));
                R.s32(s3, R.u32(v0) - R.u32(v1));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB1CA78);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (R(at))
                    goto LB1CAA4;
                {
                    const bool taken = int32_t(R.u32(s3)) >= 0;
                    delay(0xB1CA90);
                    R.s32(v0, int32_t(R.u32(s3)) >> 2);
                    if (taken)
                        goto LB1CAA0;
                }
                R.s32(v0, R.u32(s3) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);

            LB1CAA0:
                R.u64(s3, R(v0));

            LB1CAA4:
                R.s32(s5, R.u32(s5) + R.u32(s3));

            LB1CAA8:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1CABC);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1CAC4;
                }

            LB1CAC4:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s2));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s5));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1CAE0);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1CAF0;
                }
                delay(0xB1CAE8);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                goto LB1CAF8;

            LB1CAF0:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(a1, R.u32(v0) - R.u32(v1));

            LB1CAF8:
                if (int32_t(R.u32(a1)) > 0)
                {
                    delay(0xB1CAF8);
                    R.s32(v0, 0xAE4C0000);
                    goto LB20534;
                }

            LB1CB00:
                R.u64(at, R.s(s2) < -32);
                if (!R(at))
                    goto LB1CB10;
                R.s32(s2, -32);

            LB1CB10:
                R.u64(at, R.s(s2) < 33);
                if (R(at))
                    goto LB1CB20;
                R.s32(s2, 32);

            LB1CB20:
                R.u64(a1, R(s1));
                R.u64(a2, R(s5));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1CB30);

            LB1CB38:
                R.u64(at, R.s(s8) < R.s(s0));
                if (R(at))
                {
                    delay(0xB1CB3C);
                    R.s32(v0, 3);
                    goto LB20568;
                }

            LB1CB44:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0F9C0, 0xB1CB44);
                if (R(v0))
                {
                    delay(0xB1CB4C);
                    R.u64(a0, R(s4));
                    goto LB20570;
                }
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xB1CB58);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1CB60);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1CB6C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA09330, 0xB1CB74);
                return finishTick();

            LB2049C:
                R.s32(v0, 0x590000);
                R.s32(v1, 0x41800000);
                c->f[2] = g.read<float>(0x591E70);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.read<float>(R.u32(a0) + 0x7FC);
                c->f[0] = ps2::add(c->f[0], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB204D8;
                R.s32(v0, 0xC3000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    PES6_BACK(0xB1C95C);
                    goto LB1C95C;
                }

            LB204D8:
                R.s32(a0, 4);
                PES6_CALL(randomRange, 0xB204D8);
                R.u64(s3, R(v0));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(s2, R.u32(v0) + R.u32(v1));
                R.u64(a0, R(s2));
                PES6_CALL(randomRange, 0xB20504);
                R.s32(v0, R.u32(s2) + R.u32(v0));
                delay(0xB20510);
                R.s32(s2, R.u32(s3) + R.u32(v0));
                PES6_BACK(0xB1CAA8);
                goto LB1CAA8;

            LB20518:
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB20518);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0))
                {
                    PES6_BACK(0xB1CAA8);
                    goto LB1CAA8;
                }
                delay(0xB2052C);
                R.s32(v0, R.u32(s2) << 1);
                PES6_BACK(0xB1CA3C);
                goto LB1CA3C;

            LB20534:
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB20558);
                delay(0xB20560);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                PES6_BACK(0xB1CB00);
                goto LB1CB00;

            LB20568:
                delay(0xB20568);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_BACK(0xB1CB44);
                goto LB1CB44;

            LB20570:
                g.write<uint8_t>(player + touchCounter, 0);
                PES6_CALL(prepareKickMotion, 0xB20570);
                PES6_BACK(0xB1E3A8);
                return finishTick();
            }

            // 0xB1CB84  Step 160
            Result prepareMovingKick()
            {
                R.s32(v0, 821);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1CBA8;
                R.s32(v0, 820);
                if (R(v1) == R(v0))
                    goto LB1CBA8;
                delay(0xB1CBA0);
                R.u64(a0, R(s4));
                goto LB1CBDC;

            LB1CBA8:
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 8);
                R.u64(at, R.s(v0) < R.s(s0));
                if (R(at))
                    goto LB1CBD0;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(setAttentionMode, 0xB1CBC8);

            LB1CBD0:
                R.u64(a0, R(s4));
                PES6_CALL(0xAB3990, 0xB1CBD0);
                R.u64(a0, R(s4));

            LB1CBDC:
                PES6_CALL_NOP(0xAABED0, 0xB1CBDC);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xB1CBE8);
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(s0) < R.s(v0));
                if (!R(at))
                    goto LB1CC18;
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1CC10);

            LB1CC18:
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1CC18);
                if (!R(v0))
                    goto LB1D80C;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1CC2C);
                if (!R(v0))
                    goto LB1D80C;
                R.u64(a0, R(s4));
                g.write<uint32_t>(player + 0x94, 0);
                PES6_CALL(0x99DF40, 0xB1CC40);
                R.s32(v1, word(info));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(v0, 821);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto LB20580;
                R.s32(v0, 872);
                if (R(v1) == R(v0))
                    goto LB20580;
                R.s32(a2, 2048);

            LB1CC70:
                R.s32(a1, half(facing));
                PES6_CALL(turnToward, 0xB1CC70);
                R.s32(v1, word(info));
                R.u64(s3, R(v0) & 0xFFFF);
                R.s32(a0, 828);
                R.s32(v0, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v0) == R(a0))
                    goto LB1D2B4;
                R.s32(a0, 826);
                if (R(v0) == R(a0))
                    goto LB1D2B4;
                R.s32(a0, 825);
                if (R(v0) == R(a0))
                    goto LB1D21C;
                R.s32(a0, 823);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CCAC);
                    R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    goto LB1D200;
                }
                R.s32(a0, 831);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CCB8);
                    R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    goto LB1D178;
                }
                if (motionIn(a0, R(v0), {829, 824}))
                    goto LB1D0EC;
                R.s32(a0, 830);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CCDC);
                    R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    goto LB1D0D0;
                }
                R.s32(a0, 875);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CCE8);
                    R.s32(a0, word(speed));
                    goto LB1D07C;
                }
                R.s32(a0, 873);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CCF4);
                    R.s32(a3, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    goto LB1CFF8;
                }
                R.s32(a0, 456);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CD00);
                    R.s32(a0, word(speed));
                    goto LB1CFA0;
                }
                R.s32(a0, 872);
                if (R(v0) == R(a0))
                    goto LB1CF44;
                R.s32(a0, 874);
                if (R(v0) == R(a0))
                {
                    delay(0xB1CD18);
                    R.s32(s3, half(travel));
                    goto LB1CF44;
                }
                if (motionIn(a0, R(v0), {833, 834, 832}))
                    goto LB1CEAC;
                R.s32(v1, 160);
                if (R(v0) == R(v1))
                    goto LB1CE68;
                if (motionIn(v1, R(v0), {455, 867}))
                    goto LB1CDF8;
                R.s32(v1, 820);
                if (R(v0) == R(v1))
                    goto LB1CDE4;
                R.s32(v1, 821);
                if (R(v0) == R(v1))
                {
                    delay(0xB1CD78);
                    R.s32(a0, half(brakingTurn));
                    goto LB1CD88;
                }
                delay(0xB1CD80);
                R.s32(a0, word(speed));
                goto LB1CE6C;

            LB1CD88:
                R.s32(a1, half(facing));
                R.s32(a2, 5120);
                PES6_CALL(turnToward, 0xB1CD8C);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(s3, R(v0) & 0xFFFF);
                R.s32(a1, word(info));
                R.u64(a0, R(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(a1) + 0x30));
                c->f[0] = g.read<float>(R.u32(a1) + 0x38);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, R.u32(v0) - 2);
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(0x9F4AC0, 0xB1CDC8);
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                R.u64(a2, R(v0));
                PES6_CALL(0xAB3B70, 0xB1CDD8);
                g.write<uint16_t>(player + turnStep, R.u32(v0));

            LB1CDE4:
                R.s32(a0, word(speed));
                R.s32(a1, 6912);
                PES6_CALL(0xA1FE80, 0xB1CDE8);
                delay(0xB1CDF0);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CDF8:
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(headingDistance, 0xB1CDFC);
                R.s32(a0, half(facing));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(a1, half(travel));
                R.s32(v0, R.u32(v0) >> 1);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1CE14);
                R.s32(a0, word(speed));
                R.u64(s3, R(v0) & 0xFFFF);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(a1, 7936);
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1CE58);
                delay(0xB1CE60);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CE68:
                R.s32(a0, word(speed));

            LB1CE6C:
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 5);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(a1, 7424);
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1CE9C);
                delay(0xB1CEA4);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CEAC:
                R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.s32(v0, 0x66660000);
                R.s32(a0, 1);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, -1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 10);
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(s3) - R.u32(v1));
                R.u64(s3, R(v1) & 0xFFFF);
                multiply(v0, s2);
                R.s32(a0, R.u32(s2) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, word(speed));
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + 70);
                multiply(v0, v1, v1);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 5376);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1CF34);
                delay(0xB1CF3C);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CF44:
                R.s32(a0, word(speed));
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 7680);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1CF90);
                delay(0xB1CF98);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CFA0:
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(s3, half(travel));
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 7424);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1CFE8);
                delay(0xB1CFF0);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1CFF8:
                R.s32(a1, 1);
                R.s32(v0, half(facing));
                R.u64(a0, R(s3));
                R.s32(a2, 5120);
                R.s32(v1, -1);
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 12);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xB1D018);
                R.s32(a0, word(speed));
                R.u64(s3, R(v0) & 0xFFFF);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 5888);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1D06C);
                delay(0xB1D074);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1D07C:
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 5);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 6912);
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1D0C0);
                delay(0xB1D0C8);
                R.u64(s5, R(v0));
                goto LB1D358;

            LB1D0D0:
                R.s32(a0, 1);
                R.s32(v0, -1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v0));
                R.s32(v0, R.u32(a0) << 9);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s3) + R.u32(v0));
                R.u64(s3, R(v0) & 0xFFFF);

            LB1D0EC:
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.s32(v0, -1);
                R.s32(a1, word(0x114));
                R.s32(v1, 1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(a1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 512);
                multiply(v1, v0, v1);
                R.s32(a1, 7424);
                R.s32(v0, word(speed));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(s3) + R.u32(v1));
                R.u64(s3, R(v1) & 0xFFFF);
                R.s32(a0, R.u32(v0) + 1024);
                PES6_CALL(0xA1FE80, 0xB1D128);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, 0x40800000);
                R.s32(a2, ball());
                c->f[0] = 0.0f;
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(a0, R(s3));
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                c->f[0] = g.read<float>(R.u32(a2) + 0x7FC);
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[0]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, 6144);
                PES6_CALL(0xB183E0, 0xB1D168);
                delay(0xB1D170);
                R.u64(s3, R(v0) & 0xFFFF);
                goto LB1D358;

            LB1D178:
                R.s32(v0, -1);
                R.s32(a1, word(0x114));
                R.s32(v1, 1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(a1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 512);
                multiply(v1, v0, v1);
                R.s32(a1, 9472);
                R.s32(v0, word(speed));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(s3) + R.u32(v1));
                R.u64(s3, R(v1) & 0xFFFF);
                R.s32(a0, R.u32(v0) + 3072);
                PES6_CALL(0xA1FE80, 0xB1D1B0);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, 0x40800000);
                R.s32(a2, ball());
                c->f[0] = 0.0f;
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(a0, R(s3));
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                c->f[0] = g.read<float>(R.u32(a2) + 0x7FC);
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[0]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s5, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, 6144);
                PES6_CALL(0xB183E0, 0xB1D1F0);
                delay(0xB1D1F8);
                R.u64(s3, R(v0) & 0xFFFF);
                goto LB1D358;

            LB1D200:
                R.s32(a0, 1);
                R.s32(v0, -1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v0));
                R.s32(v0, R.u32(a0) << 9);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s3) + R.u32(v0));
                R.u64(s3, R(v0) & 0xFFFF);

            LB1D21C:
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.s32(v0, -1);
                R.s32(a1, word(0x114));
                R.s32(v1, 1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(a1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + 512);
                multiply(v1, v0, v1);
                R.s32(a0, word(speed));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(s3) + R.u32(v1));
                R.u64(v0, R(v0) | 0x6667);
                R.u64(s3, R(v1) & 0xFFFF);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 8448);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1D294);
                R.u64(a0, R(s3));
                R.u64(s5, R(v0));
                R.s32(a1, 6144);
                PES6_CALL(0xB183E0, 0xB1D2A4);
                delay(0xB1D2AC);
                R.u64(s3, R(v0) & 0xFFFF);
                goto LB1D358;

            LB1D2B4:
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.s32(v0, -1);
                R.s32(a1, word(0x114));
                R.s32(v1, 1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(a1) << 2);
                multiply(v1, v0, v0);
                R.u64(a0, R(s4));
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s3) + R.u32(v0));
                R.u64(s3, R(v0) & 0xFFFF);
                PES6_CALL(0xA7F1F0, 0xB1D2DC);
                R.s32(a2, R.u32(v0) + 2048);
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                PES6_CALL(0xAA2C30, 0xB1D2EC);
                R.s32(a0, word(speed));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 8448);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xB1D33C);
                R.u64(a0, R(s3));
                R.u64(s5, R(v0));
                R.s32(a1, 6144);
                PES6_CALL(0xB183E0, 0xB1D34C);
                R.u64(s3, R(v0) & 0xFFFF);

            LB1D358:
                R.s32(v0, R.u32(s2) << 1);
                R.s32(a0, R.u32(v0) + R.u32(s2));
                PES6_CALL(randomRange, 0xB1D35C);
                R.s32(a1, half(facing));
                R.s32(v1, R.u32(s2) << 1);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.u64(a0, R(s3));
                R.s32(s1, R.u32(s5) + R.u32(v0));
                PES6_CALL(headingDistance, 0xB1D374);
                R.u64(v1, R(v0) & 0xFFFF);
                R.s32(v0, 0x2AAA0000);
                R.u64(v0, R(v0) | 0xAAAB);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, ball());
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(v0)) <= 0;
                    delay(0xB1D3B4);
                    R.s32(s1, R.u32(s1) - R.u32(v1));
                    if (taken)
                        goto LB1D3C4;
                }
                delay(0xB1D3BC);
                R.s32(a1, int32_t(R.u32(v0)) >> 3);
                goto LB1D3CC;

            LB1D3C4:
                R.s32(v0, 0u - R.u32(v0));
                R.s32(a1, int32_t(R.u32(v0)) >> 3);

            LB1D3CC:
                if (int32_t(R.u32(v0)) >= 0)
                    goto LB1D3DC;
                R.s32(v0, R.u32(v0) + 7);
                R.s32(a1, int32_t(R.u32(v0)) >> 3);

            LB1D3DC:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2B40, 0xB1D3DC);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                PES6_CALL(0xA0EB90, 0xB1D3EC);
                R.s32(v1, word(info));
                R.s32(s5, R.u32(s1) + R.u32(v0));
                R.s32(v0, 873);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1D404);
                    R.s32(v0, ball());
                    goto LB1D4D4;
                }
                if (motionIn(v0, R(v1), {821, 820, 160}))
                    goto LB1D438;
                delay(0xB1D430);
                R.s32(a3, byte(team));
                goto LB1D4FC;

            LB1D438:
                R.s32(v1, ball());
                R.s32(v0, 0x590000);
                c->f[2] = g.read<float>(0x591E70);
                c->f[3] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[2], c->f[3]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1D44C);
                    R.s32(v0, 0x41800000);
                    goto LB1D48C;
                }
                c->f[0] = ps2::sub(c->f[3], c->f[2]);
                R.s32(v0, 0x40000000);
                c->f[1] = FPU_NEG_S(c->f[0]);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(s1) < -16);
                if (!R(at))
                    goto LB1D5E0;
                delay(0xB1D484);
                R.s32(s1, -16);
                goto LB1D5E0;

            LB1D48C:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[2], c->f[0]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[3]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1D49C);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                    goto LB20588;
                }
                c->f[1] = ps2::sub(c->f[0], c->f[3]);
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));

            LB1D4C0:
                R.u64(at, R.s(s1) < 25);

            LB1D4C4:
                if (R(at))
                    goto LB1D5E0;
                delay(0xB1D4CC);
                R.s32(s1, 24);
                goto LB1D5E0;

            LB1D4D4:
                c->f[0] = 0.0f;
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1D4F8;
                R.s32(a0, 3);
                PES6_CALL(randomRange, 0xB1D4E8);
                delay(0xB1D4F0);
                R.s32(s1, R.u32(v0) - 16);
                goto LB1D5E0;

            LB1D4F8:
                R.s32(a3, byte(team));

            LB1D4FC:
                R.s32(a2, 0x590000);
                R.s32(v1, 0xB30F0000);
                R.s32(a1, byte(slot));
                R.s32(a2, R.u32(a2) + 10624);
                R.u64(v1, R(v1) | 0x6353);
                R.s32(v0, ball());
                R.s32(a0, R.u32(a3) << 4);
                R.s32(a3, R.u32(a0) - R.u32(a3));
                R.s32(a0, R.u32(a1) << 4);
                R.s32(a1, R.u32(a0) - R.u32(a1));
                R.s32(a0, R.u32(a3) << 3);
                R.s32(a3, R.u32(a0) - R.u32(a3));
                R.s32(a0, R.u32(a1) << 3);
                R.s32(a0, R.u32(a0) - R.u32(a1));
                R.s32(a1, R.u32(a3) << 8);
                R.s32(a0, R.u32(a0) << 3);
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x8C));
                R.u64(a0, R(a0) << 56);
                R.u64(a0, R(a0) >> 58);
                R.s32(a0, R.u32(a0) + 148);
                R.s32(a0, 0u - R.u32(a0));
                R.s32(a1, R.u32(a0) << 6);
                multiply(v1, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = ps2::fromInt(int32_t(R.u32(v1)));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1D58C);
                    R.s32(a0, 3);
                    goto LB20668;
                }
                c->f[1] = g.read<float>(R.u32(v0) + 0x30);
                R.s32(v0, 0xC4BC0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1D5A8);
                    R.s32(v1, ball());
                    goto LB2061C;
                }
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = FPU_NEG_S(c->f[1]);
                c->f[0] = g.fdiv(c->f[2], c->f[0]);
                R.s32(v0, 0x40000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));

            LB1D5E0:
                R.s32(v1, word(info));

            LB1D5E4:
                R.s32(v0, 456);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1D5EC);
                    R.s32(v1, ball());
                    goto LB1D6E8;
                }
                if (motionIn(v0, R(v1), {874, 867}))
                    goto LB1D68C;
                if (motionIn(v0, R(v1), {830, 824}))
                    goto LB1D62C;
                delay(0xB1D624);
                R.s32(v0, word(commands));
                goto LB1D734;

            LB1D62C:
                R.s32(v0, ball());
                c->f[0] = 0.0f;
                c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLT_S(c->f[2], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1D730;
                R.s32(v0, 0x433C0000);
                R.s32(v1, 0x40000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40400000);
                c->f[2] = ps2::mul(c->f[0], c->f[1]);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(s1));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                goto LB1D730;

            LB1D68C:
                R.s32(v1, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 10241);
                if (R(at))
                    goto LB1D730;
                R.s32(a1, g.read<uint16_t>(R.u32(v1) + 0x58));
                R.u64(a0, R(s3));
                PES6_CALL(coarseDistance, 0xB1D6A4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 65);
                if (!R(at))
                    goto LB1D730;
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB1D6D8);
                delay(0xB1D6E0);
                R.s32(s1, R.u32(v0) + 12);
                goto LB1D730;

            LB1D6E8:
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(0x591E70);
                c->f[0] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000u))
                    goto LB1D730;
                c->f[1] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(s1) < 25);
                if (R(at))
                    goto LB1D730;
                R.s32(s1, 24);

            LB1D730:
                R.s32(v0, word(commands));

            LB1D734:
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    delay(0xB1D738);
                    R.s32(v0, 1);
                    goto LB20678;
                }

            LB1D740:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xB1D754);
                    R.s32(a0, 0u - R.u32(a0));
                    goto LB1D75C;
                }

            LB1D75C:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s5));
                {
                    const bool taken = int32_t(R.u32(v1)) <= 0;
                    delay(0xB1D778);
                    R.s32(v0, R.u32(v0) + R.u32(a0));
                    if (taken)
                        goto LB1D788;
                }
                delay(0xB1D780);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                goto LB1D790;

            LB1D788:
                R.s32(v1, 0u - R.u32(v1));
                R.s32(a1, R.u32(v0) - R.u32(v1));

            LB1D790:
                if (int32_t(R.u32(a1)) <= 0)
                    goto LB206F0;
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(a2, 4);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xB1D7C0);
                delay(0xB1D7C8);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                goto LB206F0;

            LB1D7D0:
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xB1D7D4);
                delay(0xB1D7DC);
                R.s32(a0, word(info));
                goto LB1D810;

            LB1D7E4:
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.u64(v0, R(s3) & 0xFFFF);
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 10);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xB1D804);

            LB1D80C:
                R.s32(a0, word(info));

            LB1D810:
                R.s32(v0, 874);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto LB1D834;
                R.s32(v0, 820);
                if (R(v1) == R(v0))
                    goto LB1D834;
                delay(0xB1D82C);
                R.s32(s1, half(ballBearing));
                goto LB1D83C;

            LB1D834:
                R.s32(v0, ball());
                R.s32(s1, g.read<uint16_t>(R.u32(v0) + 0x58));

            LB1D83C:
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s0));
                if (!R(at))
                    goto LB1DC6C;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                {
                    delay(0xB1D860);
                    R.s32(v0, 3);
                    goto LB1D870;
                }
                delay(0xB1D868);
                g.write<uint8_t>(player + movementMode, 0);
                goto LB1D878;

            LB1D870:
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(s1, half(facing));

            LB1D878:
                R.s32(a0, word(info));
                R.s32(v1, 826);
                R.s32(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(v1))
                {
                    delay(0xB1D884);
                    R.s32(a1, half(turnStep));
                    goto LB1DB80;
                }
                R.s32(v1, 873);
                if (R(v0) == R(v1))
                    goto LB1DB70;
                if (motionIn(v1, R(v0), {834, 833, 832, 828, 829, 831, 825}))
                    goto LB1DB14;
                if (motionIn(v1, R(v0), {823, 830, 824}))
                    goto LB1DAE8;
                if (motionIn(v1, R(v0), {455, 867}))
                    goto LB1DAD8;
                R.s32(v1, 821);
                if (R(v0) == R(v1))
                {
                    delay(0xB1D92C);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    goto LB1DAB4;
                }
                R.s32(v1, 456);
                if (R(v0) == R(v1))
                {
                    delay(0xB1D938);
                    R.s32(a0, half(ballBearing));
                    goto LB1DA94;
                }
                if (motionIn(v1, R(v0), {872, 871}))
                    goto LB1DA84;
                R.s32(v1, 874);
                if (R(v0) == R(v1))
                {
                    delay(0xB1D95C);
                    R.s32(a1, half(facing));
                    goto LB1DA24;
                }
                if (motionIn(v1, R(v0), {160, 875, 820}))
                    goto LB1D990;
                delay(0xB1D988);
                R.s32(a0, half(facing));
                goto LB1DBCC;

            LB1D990:
                R.s32(a1, half(facing));
                R.u64(a0, R(s1));
                R.s32(a2, 256);
                PES6_CALL(turnAtTickRate, 0xB1D998);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1D9A4);
                R.s32(a3, word(info));
                R.s32(v0, 0x3F000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = g.read<float>(R.u32(a3) + 0x38);
                c->f[1] = ps2::add(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1D9CC);
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    goto LB1D9E4;
                }
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB1D9DC);
                R.u64(v1, R(v1) & 0xFF);
                goto LB1D9FC;

            LB1D9E4:
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFF);

            LB1D9FC:
                R.s32(a1, g.read<uint16_t>(R.u32(a3) + 0x30));
                R.u64(a2, R(v1) & 0xFF);
                R.s32(t0, g.read<uint8_t>(R.u32(a3) + 0x2D));
                R.s32(a3, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B36C0, 0xB1DA0C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D140, 0xB1DA14);
                goto LB1DC2C;

            LB1DA24:
                R.u64(a0, R(s1));
                R.s32(a2, 256);
                PES6_CALL(turnAtTickRate, 0xB1DA28);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s1));
                R.s32(a1, half(travel));
                R.s32(a2, 256);
                PES6_CALL(turnAtTickRate, 0xB1DA3C);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xB1DA50);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (R(at))
                    goto LB20730;
                R.s32(v1, word(speed));
                R.s32(v0, word(state54));
                R.u64(at, R.s(v0) < R.s(v1));
                if (!R(at))
                    goto LB1DC2C;
                delay(0xB1DA7C);
                R.s32(a2, byte(team));
                goto LB20734;

            LB1DA84:
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1DA84);
                goto LB1DC2C;

            LB1DA94:
                R.s32(a2, half(turnStep));
                R.s32(a1, half(facing));
                PES6_CALL(turnToward, 0xB1DA98);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DAA4);
                goto LB1DC2C;

            LB1DAB4:
                R.s32(v1, -1);
                R.s32(v0, half(turnStep));
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));

            LB1DAD8:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DAD8);
                goto LB1DC2C;

            LB1DAE8:
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(v0, 0x41F00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB1DAFC);
                    R.s32(a0, half(ballBearing));
                    goto LB207C0;
                }

            LB1DB04:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DB04);
                goto LB1DC2C;

            LB1DB14:
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(0x5926EC));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xB1DB30);
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xB1DB44);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 8);
                if (R(v0))
                    goto LB1DB70;
                R.s32(a1, half(facing));
                R.u64(a0, R(s1));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0xB1DB64);
                g.write<uint16_t>(player + facing, R.u32(v0));

            LB1DB70:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DB70);
                goto LB1DC2C;

            LB1DB80:
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB1DB80);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DB88);
                R.u64(v0, R.s(s0) < 24);
                if (R(v0))
                    goto LB1DC2C;
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xB1DBA4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 10);
                if (R(v0))
                    goto LB1DC2C;
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xB1DBBC);
                goto LB1DC2C;

            LB1DBCC:
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xB1DBCC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 25);
                if (R(at))
                {
                    delay(0xB1DBDC);
                    R.s32(a1, half(facing));
                    goto LB207D4;
                }

            LB1DBE4:
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xB1DBEC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (R(at))
                    goto LB207E8;
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(a1, word(speed));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(v0) < R.s(a1));
                if (R(at))
                    goto LB207E8;

            LB1DC2C:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB1DC6C;
                R.s32(v1, word(info));
                R.s32(v0, 0x41E00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1DC6C;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xB1DC5C);
                if (R(v0))
                    return finishTick();

            LB1DC6C:
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto LB1DCBC;
                R.s32(a0, word(info));
                R.s32(v0, 873);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1DC8C);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                    goto LB1DC9C;
                }
                delay(0xB1DC94);
                R.u64(a0, R(s4));
                goto LB1DCC0;

            LB1DC9C:
                R.s32(v0, 0x41B00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                    goto LB1DCBC;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xB1DCB4);

            LB1DCBC:
                R.u64(a0, R(s4));

            LB1DCC0:
                PES6_CALL_NOP(0xB04350, 0xB1DCC0);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1DCC8);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s0) < 21);
                if (R(at))
                    goto LB208B0;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) != R(v0))
                    goto LB208B0;
                R.s32(v0, word(0x94));
                if (!R(v0))
                {
                    delay(0xB1DCFC);
                    R.s32(a2, byte(speedAdjustment));
                    goto LB20888;
                }

            LB1DD04:
                R.s32(v1, 19);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xB1DD10);
                setStep(R.u32(v0));
                return finishTick();

            LB20580:
                delay(0xB20580);
                R.s32(a2, 6144);
                PES6_BACK(0xB1CC70);
                goto LB1CC70;

            LB20588:
                R.s32(v0, 0x453C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                {
                    delay(0xB20598);
                    c->f[0] = g.read<float>(R.u32(v1) + 0x14);
                    goto LB205E8;
                }
                c->f[0] = 0.0f;
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB205AC);
                    c->f[0] = ps2::sub(c->f[2], c->f[3]);
                    goto LB2060C;
                }
                c->f[2] = FPU_NEG_S(c->f[1]);
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB205E0);
                R.u64(at, R.s(s1) < 25);
                PES6_BACK(0xB1D4C4);
                goto LB1D4C4;

            LB205E8:
                R.s32(v0, 0x41C00000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xB1D4C0);
                goto LB1D4C0;

            LB2060C:
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xB1D4C0);
                goto LB1D4C0;

            LB2061C:
                R.s32(v0, 0x41C00000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.read<float>(R.u32(v1) + 0x14);
                c->f[1] = g.fdiv(c->f[0], c->f[1]);
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x50));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB20638);
                    R.s32(v0, int32_t(R.u32(v1)) >> 12);
                    if (taken)
                        goto LB20648;
                }
                R.s32(v0, R.u32(v1) + 4095);
                R.s32(v0, int32_t(R.u32(v0)) >> 12);

            LB20648:
                c->f[0] = ps2::fromInt(int32_t(R.u32(v0)));
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xB20660);
                R.s32(v1, word(info));
                PES6_BACK(0xB1D5E4);
                goto LB1D5E4;

            LB20668:
                PES6_CALL_NOP(randomRange, 0xB20668);
                delay(0xB20670);
                R.s32(s1, R.u32(v0) + 2);
                PES6_BACK(0xB1D5E0);
                goto LB1D5E0;

            LB20678:
                R.s32(a0, 384);
                g.write<uint32_t>(player + 0x94, R.u32(v0));
                PES6_CALL(randomRange, 0xB2067C);
                R.s32(v1, R.u32(v0) + 896);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v0, R.u32(v0) - R.u32(s5));
                divide(int32_t(R.u32(v0)), int32_t(R.u32(v1)));
                R.u64(s6, c->lo);
                R.s32(a0, 16);
                PES6_CALL(randomRange, 0xB2069C);
                R.s32(v0, R.u32(v0) + 288);
                multiply(s5, v0, v1);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xB206AC);
                    R.s32(v0, int32_t(R.u32(v1)) >> 8);
                    if (taken)
                        goto LB206BC;
                }
                R.s32(v0, R.u32(v1) + 255);
                R.s32(v0, int32_t(R.u32(v0)) >> 8);

            LB206BC:
                R.u64(at, R.s(s6) < 25);
                {
                    const bool taken = R(at);
                    delay(0xB206C0);
                    R.s32(s5, R.u32(v0) + 1024);
                    if (taken)
                        goto LB206CC;
                }
                R.s32(s6, 24);

            LB206CC:
                R.s32(v0, R.u32(s2) << 2);
                R.s32(s1, R.u32(s1) + R.u32(s6));
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.s32(a0, R.u32(v0) << 4);
                PES6_CALL(0xBBB7F0, 0xB206D8);
                R.u64(v0, R(v0) & 0xFF);
                R.s32(v0, R.u32(s3) + R.u32(v0));
                delay(0xB206E8);
                R.u64(s3, R(v0) & 0xFFFF);
                PES6_BACK(0xB1D740);
                goto LB1D740;

            LB206F0:
                R.u64(a2, R(s5));
                R.u64(a3, R(s1));
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB20700);
                R.s32(a0, word(info));
                R.s32(v0, 826);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB20714);
                    R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xB1D7E4);
                    goto LB1D7E4;
                }
                R.s32(v0, 456);
                if (R(v1) == R(v0))
                {
                    delay(0xB20720);
                    R.s32(v0, ball());
                    PES6_BACK(0xB1D7D0);
                    goto LB1D7D0;
                }
                PES6_BACK(0xB1D80C);
                goto LB1D80C;

            LB20730:
                R.s32(a2, byte(team));

            LB20734:
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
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
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x6F));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xB20778);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, v0);
                R.s32(a2, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, byte(speedAdjustment));
                R.s32(a1, word(state54));
                R.u64(a0, R(s4));
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v0, R.u32(v0) + 28);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xAFB7C0, 0xB207B0);
                PES6_BACK(0xB1DC2C);
                goto LB1DC2C;

            LB207C0:
                R.s32(a1, half(facing));
                R.s32(a2, 128);
                PES6_CALL(turnAtTickRate, 0xB207C4);
                delay(0xB207CC);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xB1DB04);
                goto LB1DB04;

            LB207D4:
                R.u64(a0, R(s1));
                R.s32(a2, 256);
                PES6_CALL(turnAtTickRate, 0xB207D8);
                delay(0xB207E0);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xB1DBE4);
                goto LB1DBE4;

            LB207E8:
                R.s32(a2, byte(team));
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(s1, byte(speedAdjustment));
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
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x6F));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xB20834);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, v0);
                R.s32(a3, R.u32(v0) >> 31);
                R.u64(a1, c->hi);
                R.s32(v0, R.u32(s1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.s32(a2, R.u32(s1) + 28);
                R.s32(v1, 6400);
                R.s32(v0, R.u32(v0) << 2);
                R.s32(a1, int32_t(R.u32(a1)) >> 2);
                R.u64(a0, R(s4));
                R.s32(a3, R.u32(a1) + R.u32(a3));
                R.s32(a1, R.u32(v1) - R.u32(v0));
                R.s32(a2, R.u32(a2) - R.u32(a3));
                PES6_CALL(0xAFB7C0, 0xB20878);
                PES6_BACK(0xB1DC2C);
                goto LB1DC2C;

            LB20888:
                R.s32(v0, 6400);
                R.s32(a1, half(facing));
                R.u64(a0, R(s4));
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(tryContestedApproach, 0xB208A0);
                if (R(v0))
                {
                    PES6_BACK(0xB1DD04);
                    goto LB1DD04;
                }

            LB208B0:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB208B4);
                PES6_BACK(0xB1E3A8);
                return finishTick();
            }

            // 0xB1DD18  Step 176
            Result finishMovingTouch()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAABED0, 0xB1DD18);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xB1DD24);
                R.s32(v1, word(info));
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1DD40);
                    R.s32(a1, half(turnStep));
                    goto LB208C4;
                }
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (motionIn(v0, R(v1), {933, 793}))
                    goto LB1DD6C;
                delay(0xB1DD64);
                R.s32(a1, byte(speedAdjustment));
                goto LB1DD7C;

            LB1DD6C:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB1DD6C);
                delay(0xB1DD74);
                g.write<uint8_t>(player + movementMode, 0);
                goto LB1DDEC;

            LB1DD7C:
                R.s32(v1, 5376);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(a1) << 1);
                R.s32(a2, R.u32(a1) + 32);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(0xAFB7C0, 0xB1DD94);
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v0, R.s(v0) < 30);
                if (R(v0))
                    goto LB1DDE8;
                R.s32(s0, half(ballBearing));
                R.s32(a2, 512);
                R.s32(a1, half(facing));
                R.u64(a0, R(s0));
                PES6_CALL(turnAtTickRate, 0xB1DDC8);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s0));
                R.s32(a1, half(travel));
                R.s32(a2, 512);
                PES6_CALL(turnAtTickRate, 0xB1DDDC);
                g.write<uint16_t>(player + travel, R.u32(v0));

            LB1DDE8:
                g.write<uint8_t>(player + movementMode, 0);

            LB1DDEC:
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1DDEC);
                if (!R(v0))
                    goto LB1E314;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB1DE00);
                if (!R(v0))
                    goto LB1E314;
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 6400);
                R.s32(v0, word(speed));
                R.s32(s5, R.u32(s2) << 1);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB1DE34);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LB1DE44;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);

            LB1DE44:
                R.s32(v0, R.u32(s2) << 2);
                R.u64(a0, R(s5));
                R.s32(s0, R.u32(v1) + R.u32(v0));
                PES6_CALL(randomRange, 0xB1DE4C);
                R.s32(v1, word(info));
                R.s32(s1, R.u32(s0) + R.u32(v0));
                R.s32(v0, 863);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xB1DE64);
                    R.s32(v0, R.u32(s1) << 2);
                    goto LB1DEB8;
                }
                R.s32(v0, 793);
                if (R(v1) == R(v0))
                {
                    delay(0xB1DE70);
                    R.s32(v0, R.u32(s1) << 2);
                    goto LB1DE80;
                }
                delay(0xB1DE78);
                R.u64(a0, R(s4));
                goto LB1DEF0;

            LB1DE80:
                R.s32(s0, half(facing));
                R.s32(v1, R.u32(v0) + R.u32(s1));
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) << 1);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xB1DEB0);
                R.s32(s1, R.u32(v0) + 512);
                goto LB1DF34;

            LB1DEB8:
                R.s32(s0, half(facing));
                R.s32(v1, R.u32(v0) + R.u32(s1));
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(v1) << 1);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xB1DEE8);
                R.s32(s1, R.u32(v0) + 512);
                goto LB1DF34;

            LB1DEF0:
                PES6_CALL_NOP(0x99DF40, 0xB1DEF0);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a2, 2048);
                PES6_CALL(turnAtTickRate, 0xB1DF00);
                R.u64(s0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(s1) << 3);
                R.s32(v1, R.u32(v0) + R.u32(s1));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(s1, R.u32(v0) + R.u32(v1));

            LB1DF34:
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s0));
                PES6_CALL(coarseDistance, 0xB1DF3C);
                R.u64(v1, R(v0) & 0xFFFF);
                R.s32(v0, 272);
                R.s32(v1, R.u32(v1) >> 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                multiply(s1, v0, v0);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB1DF58);
                    R.s32(s1, int32_t(R.u32(v0)) >> 8);
                    if (taken)
                        goto LB1DF68;
                }
                R.s32(v0, R.u32(v0) + 255);
                R.s32(s1, int32_t(R.u32(v0)) >> 8);

            LB1DF68:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xB1DF7C);
                    R.s32(v0, 0u - R.u32(v0));
                    goto LB1DF84;
                }

            LB1DF84:
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xB1DF84);
                    R.s32(a1, int32_t(R.u32(v0)) >> 2);
                    if (taken)
                        goto LB1DF94;
                }
                R.s32(v0, R.u32(v0) + 3);
                R.s32(a1, int32_t(R.u32(v0)) >> 2);

            LB1DF94:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2B40, 0xB1DF94);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                PES6_CALL(0xA0EB90, 0xB1DFA4);
                R.s32(s1, R.u32(s1) + R.u32(v0));
                R.s32(v1, R.u32(s2) + 950);
                R.s32(v0, word(speed));
                multiply(v0, v1, v1);
                R.s32(v0, 0x10620000);
                R.u64(v0, R(v0) | 0x4DD3);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 6);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    goto LB208F0;
                delay(0xB1DFE8);
                R.u64(s1, R(v0));
                goto LB208F0;

            LB1DFF0:
                R.s32(v1, 863);
                R.s32(a0, g.read<uint16_t>(R.u32(a1) + 0x30));
                if (R(a0) == R(v1))
                {
                    delay(0xB1DFF8);
                    R.u64(a0, R(s3) << 48);
                    goto LB1E09C;
                }
                if (motionIn(v1, R(a0), {937, 936}))
                    goto LB1E020;
                delay(0xB1E018);
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                goto LB1E0F8;

            LB1E020:
                c->f[1] = g.read<float>(R.u32(v0) + 0x14);
                R.s32(a2, g.read<uint8_t>(R.u32(a1) + 0x2D));
                R.s32(v1, half(facing));
                R.s32(a0, -1);
                R.s32(v0, 0x590000);
                R.s32(a1, 1);
                c->f[0] = g.read<float>(0x591E70);
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(v0, R.u32(a1) << 8);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                {
                    const bool taken = (c->fcr31 & 0x800000u);
                    delay(0xB1E04C);
                    R.u64(s0, R(v0) & 0xFFFF);
                    if (taken)
                        goto LB20910;
                }
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = FPU_NEG_S(c->f[2]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                delay(0xB1E094);
                R.s32(s2, R.u32(v0) + R.u32(v1));
                goto LB1E238;

            LB1E09C:
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB1E09C);
                if (!R(v0))
                {
                    delay(0xB1E0A4);
                    R.s32(v0, 0x66660000);
                    goto LB20960;
                }
                {
                    const bool taken = int32_t(R.u32(s3)) >= 0;
                    delay(0xB1E0AC);
                    R.s32(a0, int32_t(R.u32(s3)) >> 3);
                    if (taken)
                        goto LB1E0BC;
                }
                R.s32(v0, R.u32(s3) + 7);
                R.s32(a0, int32_t(R.u32(v0)) >> 3);

            LB1E0BC:
                PES6_CALL_NOP(randomRange, 0xB1E0BC);
                R.s32(a0, 40);
                R.s32(v1, ball());
                R.s32(v0, R.u32(a0) - R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + 0x7FC);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                goto LB1E238;

            LB1E0F8:
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xB1E0F8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (!R(at))
                {
                    delay(0xB1E108);
                    R.s32(v0, 0x66660000);
                    goto LB2099C;
                }
                R.s32(a2, ball());
                R.s32(v0, 6400);
                R.s32(a0, byte(speedAdjustment));
                R.s32(a1, g.read<uint32_t>(R.u32(a2) + 0x50));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(a1) < R.s(v0));
                if (!R(at))
                {
                    delay(0xB1E134);
                    R.u64(a0, R(s4));
                    goto LB2098C;
                }
                c->f[0] = g.read<float>(R.u32(a2) + 0x14);
                R.s32(v0, 0x42400000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                goto LB1E238;

            LB1E164:
                R.s32(v1, 937);
                R.s32(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(a0) == R(v1))
                    goto LB1E194;
                if (motionIn(v1, R(a0), {936, 933}))
                    goto LB1E194;
                delay(0xB1E18C);
                R.s32(a0, 4);
                goto LB20ABC;

            LB1E194:
                c->f[1] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(0x591E70);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB1E1A4);
                    R.s32(a0, 4);
                    goto LB1E1F8;
                }
                R.s32(v1, ball());
                R.s32(v0, 0x40000000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x433C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(0x1C02F0, 0xB1E1D8);
                R.s32(s2, 0u - R.u32(v0));
                R.s32(a0, 4);
                PES6_CALL(randomRange, 0xB1E1E4);
                R.s32(s2, R.u32(s2) - R.u32(v0));
                delay(0xB1E1F0);
                R.s32(s1, R.u32(s1) + 3072);
                goto LB1E238;

            LB1E1F8:
                PES6_CALL_NOP(0xBBB7F0, 0xB1E1F8);
                R.s32(a0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, 0x40000000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, 0x433C0000);
                c->f[3] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = g.read<float>(R.u32(a0) + 0x30);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = FPU_NEG_S(c->f[2]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = ps2::add(c->f[0], c->f[3]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));

            LB1E238:
                if (int32_t(R.u32(s2)) <= 0)
                    goto LB1E2A0;
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s0));
                PES6_CALL(coarseDistance, 0xB1E248);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    goto LB1E2A0;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    goto LB1E2A0;
                R.s32(a1, R.u32(v0) - R.u32(s1));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2AC0, 0xB1E278);
                R.u64(a0, R(s5));
                R.u64(s3, R(v0));
                PES6_CALL(randomRange, 0xB1E284);
                R.s32(v1, 1024);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                divide(int32_t(R.u32(s3)), int32_t(R.u32(v0)));
                R.u64(v0, c->lo);
                R.s32(s2, R.u32(s2) + R.u32(v0));

            LB1E2A0:
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xB1E2A8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    goto LB1E2EC;
                R.s32(a1, half(ballBearing));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xB1E2C4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 56);
                if (R(v0))
                    goto LB1E2EC;
                R.u64(at, R.s(s2) < 24);
                if (!R(at))
                    goto LB1E2EC;
                R.s32(s2, 24);

            LB1E2EC:
                R.s32(a0, 512);
                PES6_CALL(0xBBB7F0, 0xB1E2EC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(a2, R(s1));
                R.s32(v0, R.u32(s0) + R.u32(v0));
                R.u64(a3, R(s2));
                R.u64(a1, R(v0) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(t0, 48);
                PES6_CALL(0xB17BB0, 0xB1E30C);

            LB1E314:
                R.u64(a0, R(s4));
                PES6_CALL(0xB04350, 0xB1E314);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xB1E320);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1E328);
                return finishTick();

            LB208C4:
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xB208C4);
                R.s32(v0, word(info));
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                PES6_CALL(usesImmediateMotionSpeed, 0xB208D0);
                if (!R(v0))
                {
                    PES6_BACK(0xB1DDEC);
                    goto LB1DDEC;
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xB208E0);
                PES6_BACK(0xB1DDEC);
                goto LB1DDEC;

            LB208F0:
                R.s32(v0, ball());
                c->f[0] = 0.0f;
                c->f[2] = g.read<float>(R.u32(v0) + 0x30);
                R.compare(FPU_C_OLE_S(c->f[2], c->f[0]));
                if ((c->fcr31 & 0x800000u))
                {
                    delay(0xB20900);
                    R.s32(a0, word(info));
                    PES6_BACK(0xB1E164);
                    goto LB1E164;
                }
                delay(0xB20908);
                R.s32(a1, word(info));
                PES6_BACK(0xB1DFF0);
                goto LB1DFF0;

            LB20910:
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB2092C);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, s2);
                R.s32(a0, R.u32(s2) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + 10);
                delay(0xB20958);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                PES6_BACK(0xB1E238);
                goto LB1E238;

            LB20960:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(a0, R.u32(v0) + 4);
                PES6_CALL(randomRange, 0xB2097C);
                delay(0xB20984);
                R.s32(s2, R.u32(v0) + 4);
                PES6_BACK(0xB1E238);
                goto LB1E238;

            LB2098C:
                PES6_CALL_NOP(0xA99960, 0xB2098C);
                delay(0xB20994);
                R.u64(s2, R(v0));
                PES6_BACK(0xB1E238);
                goto LB1E238;

            LB2099C:
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s2);
                R.s32(v1, R.u32(s2) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(a0, R.u32(v0) + 4);
                PES6_CALL(randomRange, 0xB209B8);
                R.u64(a0, R(s3) << 48);
                R.s32(s2, R.u32(v0) + 4);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xB209C8);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0))
                {
                    delay(0xB209D4);
                    R.s32(v0, ball());
                    goto LB20A4C;
                }
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a1)) <= 0)
                {
                    delay(0xB209F0);
                    R.s32(a1, 0u - R.u32(a1));
                    goto LB209F8;
                }

            LB209F8:
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 3);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB20A3C);
                delay(0xB20A44);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                PES6_BACK(0xB1E238);
                goto LB1E238;

            LB20A4C:
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a1)) <= 0)
                {
                    delay(0xB20A5C);
                    R.s32(a1, 0u - R.u32(a1));
                    goto LB20A64;
                }

            LB20A64:
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415D);
                multiply(v0, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                PES6_CALL(randomRange, 0xB20AAC);
                delay(0xB20AB4);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                PES6_BACK(0xB1E238);
                goto LB1E238;

            LB20ABC:
                PES6_CALL_NOP(0xBBB7F0, 0xB20ABC);
                R.s32(a0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, 0x40000000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, 0x433C0000);
                c->f[3] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = g.read<float>(R.u32(a0) + 0x30);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = FPU_NEG_S(c->f[2]);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = ps2::add(c->f[0], c->f[3]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xB1E238);
                goto LB1E238;
            }

            // 0xB1E338  Step 192
            Result checkLateKick()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xB1E338);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xB1E340);
                if (R(v0))
                {
                    delay(0xB1E348);
                    R.s32(v0, 3);
                    goto LB20B04;
                }

            LB1E350:
                R.u64(a0, R(s4));

            LB1E354:
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xB1E354);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0xAD18C0, 0xB1E360);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s8) < R.s(s0));
                if (R(at))
                {
                    delay(0xB1E374);
                    R.u64(a0, R(s4));
                    goto LB20BD4;
                }
                R.s32(v0, word(info));

            LB1E380:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(s0) < R.s(v0));
                if (!R(at))
                {
                    delay(0xB1E390);
                    R.u64(a0, R(s4));
                    goto alignTravelToFacing;
                }

            LB1E398:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09330, 0xB1E398);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xB1E3A0);
                return finishTick();

            LB20B04:
                R.u64(a0, R(s4));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xB20B0C);
                if (!R(v0))
                {
                    PES6_BACK(0xB1E350);
                    goto LB1E350;
                }
                R.s32(a0, 2048);
                PES6_CALL(0xBBB7F0, 0xB20B1C);
                R.s32(v1, half(facing));
                R.s32(a0, 4);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.u64(s2, R(v0) & 0xFFFF);
                PES6_CALL(randomRange, 0xB20B30);
                R.s32(s1, R.u32(v0) + 4);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 3073);
                if (!R(at))
                    goto LB20B94;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 4096);
                if (!R(at))
                    goto LB20B94;
                R.s32(a0, 2048);
                PES6_CALL(0xBBB7F0, 0xB20B60);
                R.s32(a0, R.u32(v0) + 4608);

            LB20B6C:
                R.s32(a1, 5376);
                PES6_CALL(0xA1FE80, 0xB20B6C);
                R.u64(a1, R(s2));
                R.u64(a2, R(v0));
                R.u64(a3, R(s1));
                R.u64(a0, R(s4));
                R.s32(t0, 32);
                PES6_CALL(0xB17BB0, 0xB20B84);
                delay(0xB20B8C);
                R.u64(a0, R(s4));
                PES6_BACK(0xB1E354);
                goto LB1E354;

            LB20B94:
                R.s32(a0, word(speed));
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(a0, 512);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(s3, R.u32(v0) + 256);
                PES6_CALL(randomRange, 0xB20BC4);
                delay(0xB20BCC);
                R.s32(a0, R.u32(s3) + R.u32(v0));
                PES6_BACK(0xB20B6C);
                goto LB20B6C;

            LB20BD4:
                PES6_CALL_NOP(0xB211A0, 0xB20BD4);
                if (R(v0))
                {
                    PES6_BACK(0xB1E3A8);
                    return finishTick();
                }
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA26180, 0xB20BE8);
                delay(0xB20BF0);
                R.s32(v0, word(info));
                PES6_BACK(0xB1E380);
                goto LB1E380;

            alignTravelToFacing:
                R.u64(a1, 0);
                PES6_CALL(0xAB5BC0, 0xB20BF8);
                R.s32(v0, half(facing));
                delay(0xB20C04);
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_BACK(0xB1E398);
                goto LB1E398;
            }

            // 0xB1E3A8
            Result finishTick()
            {
                R.s32(v1, word(info));
                return finishWithMotionInfo();
            }

            // 0xB1E3AC
            Result finishWithMotionInfo()
            {
                R.s32(v0, 894);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto updateChargeAndContacts;
                R.s32(v0, 895);
                if (R(v1) == R(v0))
                    goto updateChargeAndContacts;
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(kBallOwner));
                if (R(v1) == R(v0))
                    goto updateChargeAndContacts;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(0x5926E4));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xB1E3E8);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LB1E3FC;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xB1E3F4);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LB1E418;

            LB1E3FC:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = ps2::fromInt(int32_t(R.u32(v1)));
                c->f[0] = ps2::add(c->f[0], c->f[0]);

            LB1E418:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000u))
                    goto updateChargeAndContacts;
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));

            updateChargeAndContacts:
                R.u64(a0, R(s4));
                PES6_CALL(updateActionCharge, 0xB1E42C);
                R.s32(a1, byte(state4D));
                R.u64(a0, R(s4));
                PES6_CALL(0xADA160, 0xB1E438);
                delay(0xB1E440);
                R.u64(ra, g.read<uint64_t>(R.u32(spr) + 0xA0));
                return Result::Done;
            }

        };

        Result trapBall(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0xB0, 0xA0, 9, 1};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            TrapBall action{g, g.ctx(), {g.ctx()}, player};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xB20C34);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass14Rewrites()
    {
        Rewrite r{"Pes6Player_TrapBall", "class14", 0xB18620, trapBall,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
