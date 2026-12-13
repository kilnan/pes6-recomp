// game.ovl 0xABA120. The action tick (0xACFAB0) dispatches class 2 here.
// The resident actor loop 0x27AB50 -> 0x27ADB0 blends controllers -> 0x1314F0
// advances a clip -> 0x130370 picks an interval -> 0x130BC0/0x1304E0 load
// keys -> 0x1316F0 interpolates the local pose.
//
// MatchPlayer at 58E5B0 + id*240 (offsets hex). +16 current class, +18 step,
// +1A queued class, +1C speed, +26 facing, +28 travel, +2C desired travel.
// +04 points to animation info (+04 attributes, +2D mirror, +30 motion,
// +38 frame). At dispatch s4 is the player, s1 the truncated frame, s0 twice
// the halfword at attributes+08, s6 twice the byte at +03 with motion overrides.
// The squad record is 592980 + team*6900 + slot*348. Skill bytes use bits 0..6.
// 591E4C is the id with the ball at foot. Ball pointer at gp-7DFC, predicted
// X/Z at +47C/+B7C with a four-byte stride. The 0xC0 frame saves f20 at +0,
// s0..s8 at +10..+90 and ra at +A0. +B0 is a temporary halfword.
//
// Step numbers are decimal. Names describe the operations in each path.
// Shared tails include out-of-line blocks that branch back into a step.
// Only the guest back edges charge cycles, including jumps to finishTick.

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
                // Both paths have restored ra, one in the branch slot at AC4AE4.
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
            ballBearing = 0x10C,
        };

        // These are current classes, distinct from both step and queuedAction.
        enum Action : uint8_t
        {
            controlBall = 0,
            contactReaction = 16,
            turnWithBall = 19,
            recoverToPlay = 24,
            sprintDribble = 25,
            fakeKick = 64,
        };

        enum Routine : uint32_t
        {
            squareRoot = 0x1CD9E0,
            atMotionStart = 0x207D10,
            testMotionFrame = 0x207E20,
            setMotion = 0x209A00,
            setAttentionMode = 0x27A600,
            applyKick = 0x284AB0,
            setBallMotion = 0x284E60,
            copyTouchAttributes = 0x287120,
            scaleAttribute = 0x288670,
            sampleMovement = 0x930240,
            updateCarrier = 0x995020,
            switchPlayer = 0x9983C0,
            eightWayHeading = 0x99DFF0,
            headingDistance = 0x9B3070,
            coarseDistance = 0x9B30B0,
            turnToward = 0x9B32D0,
            distanceSquaredTo = 0x9B33A0,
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
            checkSidePlayers = 0xA13E70,
            checkBallState = 0xA196E0,
            checkRunSpeed = 0xA97CD0,
            checkDribbleMotion = 0xA9BB70,
            assignContestResponse = 0xA9E2C0,
            tryContestedApproach = 0xAAC150,
            computeReachScale = 0xAB4270,
            prepareKickMotion = 0xAB87A0,
            checkBallHeight = 0xAB9B10,
            slowDown = 0xB00970,
            steerMotion = 0xB046A0,
            randomRange = 0xBBB8C0,
        };

        struct Dribble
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

            bool hasBall()
            {
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(0x591E4C));
                return R(v1) == R(v0);
            }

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

            // Two schedules of the squad lookup leave different scratch registers.
            // Input a0 is the squad base, a2 the team and v1 the slot.
            void indexSquad()
            {
                const uint32_t slotOffset = R.u32(v1) * 0x348;
                R.s32(a2, R.u32(a2) * 105);
                R.s32(v1, R.u32(a0) + (R.u32(a2) << 8));
                R.s32(v0, R.u32(v1) + slotOffset);
            }

            void indexSquadWithTeamOffset()
            {
                R.s32(a3, R.u32(a2) * 15);
                R.s32(a2, R.u32(a3) * 7 * 256);
                R.s32(v1, R.u32(v1) * 15);
                R.s32(a0, R.u32(a0) + R.u32(a2));
                R.s32(v0, R.u32(a0) + R.u32(v1) * 56);
            }

            void loadSkill(uint32_t offset, int threshold)
            {
                R.s32(a2, byte(team));
                R.s32(a0, 0x592980);
                R.s32(v1, byte(slot));
                R.s32(a1, threshold);
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + offset));
                R.u64(a0, R(v0) & 0x7f);
            }

            void loadSkillWithTeamOffset(uint32_t offset, int threshold)
            {
                R.s32(a2, byte(team));
                R.s32(a0, 0x592980);
                R.s32(v1, byte(slot));
                R.s32(a1, threshold);
                indexSquadWithTeamOffset();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + offset));
                R.u64(a0, R(v0) & 0x7f);
            }

            // The attachment store is the delay slot of the carrier update.
            void attachBall()
            {
                R.s32(v1, byte(actorId));
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                g.write<uint8_t>(0x591E4C, R.u32(v1));
            }

            // v1 is the ball pointer, v0 the sample index. bearingBetween
            // takes both points, angleTo takes the player and one point.
            void loadBearingTarget()
            {
                R.s32(v0, R.u32(v1) + R.u32(v0) * 4);
                c->f[14] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[15] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[12] = g.read<float>(player + posX);
            }

            void loadTravelTarget()
            {
                R.s32(v0, R.u32(v1) + R.u32(v0) * 4);
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
            }

            Result dispatch()
            {
                R.u64(s4, R(a0));
                R.s32(a3, byte(team));
                R.s32(a2, 0x592980);
                R.s32(v1, R.u32(a2) + R.u32(a3) * 0x6900);
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + byte(slot) * 0x348 + 0x80));
                R.s32(a1, 40);
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABA19C);
                R.u64(s5, R(v0));
                loadSkill(0x80, 40);
                PES6_CALL(scaleAttribute, 0xABA1F0);
                R.s32(s3, 99u - R.u32(v0));
                loadSkillWithTeamOffset(0x6C, 50);
                PES6_CALL(scaleAttribute, 0xABA248);
                R.u64(s2, R(v0));
                R.s32(a3, byte(team) * 105);
                R.s32(a2, 0x592980);
                R.s32(v1, R.u32(a2) + (R.u32(a3) << 8));
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + byte(slot) * 0x348 + 0x9E));
                R.u64(s8, R(v0) & 0x7f);
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(setAttentionMode, 0xABA2A0);

                g.write<uint8_t>(word(info) + 0x5B, 1);
                const uint32_t anim = word(info);
                const uint32_t attributes = g.read<uint32_t>(anim + 4);
                const uint32_t motion = g.read<uint16_t>(anim + 0x30);
                const int32_t frame = ps2::truncToInt(g.read<float>(anim + 0x38));
                c->f[0] = std::bit_cast<float>(frame);
                R.s32(s1, frame);
                R.s32(a1, g.read<uint16_t>(attributes + 8));
                R.s32(a0, g.read<uint8_t>(attributes + 3));
                R.s32(s0, R.u32(a1) * 2);
                R.s32(s6, R.u32(a0) * 2);
                delay(0xABA2DC);
                if (motion == 267 || motion == 137)
                    R.s32(s6, R.u32(s0) + 12);
                else if (motion == 77 || motion == 71)
                {
                    delay(0xABA310);
                    R.s32(s6, R.u32(s0) + 14);
                }

                R.u64(s7, 0);
                delay(0xABA328);
                if (!hasBall())
                {
                    R.u64(at, R.s(s1) < R.s(s0));
                    if (R(at))
                    {
                        R.s32(v1, 0x590000);
                        R.s32(v0, g.read<uint8_t>(0x5926EC));
                        c->f[1] = g.read<float>(0x5926D8);
                        c->f[0] = ps2::fromInt(R.u32(v0));
                        delay(0xABA354);
                        R.s32(s7, R.compare(c->f[1] <= c->f[0]));
                    }
                }
                R.u64(a0, R(s4));
                R.s32(a1, -300);
                PES6_CALL(0xA99360, 0xABA38C);
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                {
                    R.s32(v0, g.read<uint32_t>(0x591E7C));
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        R.s32(a1, 0x800);
                        PES6_CALL(0xA0C710, 0xABA3B4);
                        if (R(v0))
                        {
                            R.s32(v0, byte(touchCounter) + 1);
                            g.write<uint8_t>(player + touchCounter, R.u32(v0));
                        }
                    }
                }
                R.s32(v0, byte(touchCounter));
                R.u64(at, R.s(v0) < 9);
                if (!R(at))
                {
                    R.s32(v0, 8);
                    delay(0xAC1A4C);
                    g.write<uint8_t>(player + touchCounter, 8);
                    PES6_BACK(0xABA3E0);
                }
                return selectStep();
            }

            // Recreate the last comparison and its likely delay slot on the
            // chosen arm. Zero is tested after 8, before the final test for 4.
            Result selectStep()
            {
                R.s32(v0, half(step));
                switch (R.u32(v0))
                {
                case 241:
                    R.s32(v1, 241);
                    delay(0xABA3E8);
                    R.s32(a1, half(turnStep));
                    return finishRunStep241();
                case 240:
                    R.s32(v1, 240);
                    delay(0xABA3F4);
                    R.s32(v1, word(info));
                    return runMotion90To96Step240();
                case 216:
                    R.s32(v1, 216);
                    return recoverContactStep216();
                case 213:
                    R.s32(v1, 213);
                    delay(0xABA40C);
                    R.s32(v0, R.u32(s0) - 2);
                    return selectNextMotionStep213();
                case 212:
                    R.s32(v1, 212);
                    delay(0xABA418);
                    R.u64(a0, R(s4));
                    return steerRunStep212();
                case 210:
                    R.s32(v1, 210);
                    delay(0xABA424);
                    R.u64(a0, R(s4));
                    return turnRunStep210();
                case 208:
                    R.s32(v1, 208);
                    delay(0xABA430);
                    R.s32(v0, R.u32(s0) - 2);
                    return prepareTouchStep208();
                case 176:
                    R.s32(v1, 176);
                    delay(0xABA43C);
                    R.s32(a1, half(turnStep));
                    return turnAfterContactStep176();
                case 160:
                    R.s32(v1, 160);
                    delay(0xABA448);
                    R.u64(at, R.s(s0) < R.s(s1));
                    return shortTouchStep160();
                case 152:
                    R.s32(v1, 152);
                    delay(0xABA454);
                    R.s32(a1, half(turnStep));
                    return finishSteeringStep152();
                case 136:
                    R.s32(v1, 136);
                    delay(0xABA460);
                    R.u64(a0, R(s4));
                    return steerEightWayStep136();
                case 116:
                    R.s32(v1, 116);
                    delay(0xABA46C);
                    R.s32(a0, word(info));
                    return testMotionEndStep116();
                case 112:
                    R.s32(v1, 112);
                    delay(0xABA478);
                    R.u64(at, R.s(s0) < R.s(s1));
                    return timedKickStep112();
                case 104:
                    R.s32(v1, 104);
                    delay(0xABA484);
                    R.u64(a0, R(s4));
                    return adjustTurnStep104();
                case 96:
                    R.s32(v1, 96);
                    delay(0xABA490);
                    R.u64(a0, R(s4));
                    return adjustRunStep96();
                case 89:
                    R.s32(v1, 89);
                    return changeMotionStep89();
                case 88:
                    R.s32(v1, 88);
                    delay(0xABA4A8);
                    R.u64(at, R.s(s1) < 11);
                    return checkDirectionStep88();
                case 82:
                    R.s32(v1, 82);
                    delay(0xABA4B4);
                    R.u64(at, R.s(s0) < R.s(s1));
                    return lateKickStep82();
                case 81:
                    R.s32(v1, 81);
                    delay(0xABA4C0);
                    R.u64(at, R.s(s0) < R.s(s1));
                    return followTouchStep81();
                case 80:
                    R.s32(v1, 80);
                    return timeTouchStep80();
                case 69:
                    R.s32(v1, 69);
                    delay(0xABA4D8);
                    R.s32(a1, half(turnStep));
                    return turnAndQueueStep69();
                case 68:
                    R.s32(v1, 68);
                    delay(0xABA4E4);
                    R.s32(a1, half(turnStep));
                    return turnIntoKickStep68();
                case 64:
                    R.s32(v1, 64);
                    delay(0xABA4F0);
                    R.u64(v0, R.s(s1) < 25);
                    return lateTouchStep64();
                case 57:
                    R.s32(v1, 57);
                    return checkPossessionStep57();
                case 50:
                    R.s32(v1, 50);
                    delay(0xABA508);
                    R.s32(v0, word(commands));
                    return steerAndTouchStep50();
                case 48:
                    R.s32(v1, 48);
                    delay(0xABA514);
                    R.s32(v0, word(commands));
                    return steerFromInputStep48();
                case 40:
                    R.s32(v1, 40);
                    delay(0xABA520);
                    R.s32(a1, half(brakingTurn));
                    return brakeAndKickStep40();
                case 37:
                    R.s32(v1, 37);
                    delay(0xABA52C);
                    R.u64(at, R.s(s1) < 16);
                    return finishTurnStep37();
                case 36:
                    R.s32(v1, 36);
                    delay(0xABA538);
                    R.s32(a1, half(turnStep));
                    return turnAndTouchStep36();
                case 25:
                    R.s32(v1, 25);
                    delay(0xABA544);
                    R.u64(a0, R(s4));
                    return followBallStep25();
                case 24:
                    R.s32(v1, 24);
                    delay(0xABA550);
                    R.u64(a0, R(s4));
                    return approachBallStep24();
                case 16:
                    R.s32(v1, 16);
                    delay(0xABA55C);
                    R.s32(a1, half(brakingTurn));
                    return brakeIntoTouchStep16();
                case 8:
                    R.s32(v1, 8);
                    delay(0xABA568);
                    R.s32(v0, word(info));
                    return runMotion69Or70Step8();
                case 0:
                    R.s32(v1, 8);
                    return carryStep0();
                case 4:
                    R.s32(v1, 4);
                    delay(0xABA57C);
                    R.s32(v0, R.u32(s0) - 2);
                    return checkEarlyTouchStep4();
                default:
                    R.s32(v1, 4);
                    return finishTick();
                }
            }

            // 0xABA5B4. From frame 16, steer the carrier toward the predicted ball.
            Result carryStep0()
            {
                if (!hasBall())
                    return turnToDesiredTravelForStep0();
                R.u64(at, R.s(s1) < 16);
                if (R(at))
                    return turnToDesiredTravelForStep0();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                loadTravelTarget();
                PES6_CALL(angleTo, 0xABA5F0);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v1, word(info));
                R.s32(v0, 742);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xABA608);
                    R.s32(a1, half(desiredTravel));
                    R.u64(a0, R(s4));
                    PES6_CALL(steerMotion, 0xAC1A54);
                    delay(0xAC1A5C);
                    R.s32(a1, half(desiredFacing));
                    PES6_BACK(0xABA668);
                    return checkRunSpeedForStep0();
                }
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, 0x44200000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(c->f[0] <= c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                    delay(0xABA640);
                    R.u64(v1, R(v1) & 0xffff);
                    return updateTurnForStep0();
                }
                delay(0xABA630);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xffff);
                return updateTurnForStep0();
            }

            // 0xABA660
            Result updateTurnForStep0()
            {
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                R.s32(a1, half(desiredFacing));
                return checkRunSpeedForStep0();
            }

            // 0xABA668
            Result checkRunSpeedForStep0()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xABA668);
                return turnToDesiredTravelForStep0();
            }

            // 0xABA670
            Result turnToDesiredTravelForStep0()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABA674);
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                    return sampleMovementForStep0();
                R.s32(v1, word(info));
                R.s32(v0, 390);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return sampleMovementForStep0();
                R.s32(v0, 387);
                if (R(v1) == R(v0))
                    return sampleMovementForStep0();
                return testMotionFrameForStep0();
            }

            // 0xABA6A8
            Result testMotionFrameForStep0()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABA6A8);
                if (!R(v0))
                    return continueDribbleForStep0();
                R.s32(v1, word(info));
                R.s32(v0, 390);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return continueDribbleForStep0();
                R.s32(v0, 387);
                if (R(v1) == R(v0))
                    return continueDribbleForStep0();
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xABA6DC);
                if (!R(v0))
                    return continueDribbleForStep0();
                return scaleAttributeForStep0();
            }

            // 0xABA6EC
            Result scaleAttributeForStep0()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xABA734);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s0, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xABA794);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.s32(v0, word(state54));
                R.s32(a0, R.u32(s0) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                delay(0xABA7B4);
                R.s32(v0, int32_t(R.u32(v1)) >> 1);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 1);
                    R.s32(v0, int32_t(R.u32(v0)) >> 1);
                }
                R.s32(v1, word(info));
                R.s32(a1, R.u32(v0) + R.u32(a0));
                R.s32(a0, word(aimBearing));
                R.s32(v0, 743);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                delay(0xABA7D8);
                R.s32(s2, R.u32(a1) + R.u32(a0));
                if (R(v1) == R(v0))
                {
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
                    R.s32(v1, R.u32(v1) + 148);
                    R.s32(v1, 0u - R.u32(v1));
                    R.s32(a1, R.u32(v1) << 6);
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
                    R.compare(c->f[0] < c->f[1]);
                    if ((c->fcr31 & 0x800000))
                    {
                        R.s32(s2, R.u32(s2) - 1024);
                    }
                }
                return updateTravelForStep0();
            }

            // 0xABA87C
            Result updateTravelForStep0()
            {
                R.s32(v0, byte(controlMode));
                delay(0xABA880);
                R.s32(s0, half(desiredTravel));
                if (R(v0))
                {
                    R.s32(v0, byte(touchCounter));
                    if (!R(v0))
                    {
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s0));
                        R.s32(a2, 384);
                        R.s32(a3, 640);
                        R.s32(t0, 288);
                        PES6_CALL(0xAB9F40, 0xABA8A4);
                        if (R(v0))
                        {
                            R.s32(v0, 4);
                            delay(0xABA8B8);
                            g.write<uint8_t>(player + touchCounter, R.u32(v0));
                        }
                    }
                }
                return checkCarrierForStep0();
            }

            // 0xABAAB0
            Result setMotionForStep0()
            {
                R.s32(a1, 387);
                PES6_CALL(setMotion, 0xABAAB0);
                delay(0xABAAB8);
                R.s32(a1, half(desiredTravel));
                return steerMotionForStep0();
            }

            // 0xABAAC0
            Result continueDribbleForStep0()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep0();
            }

            // 0xABAAC4
            Result testActionChangeForStep0()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABAAC4);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep0();
                if (!hasBall())
                    return atMotionStartForStep0();
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABAAF0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep0();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep0();
                return setMotionForStep0_2();
            }

            // 0xABAB18
            Result setMotionForStep0_2()
            {
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                    return atMotionStartForStep0();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xABAB2C);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(slowDown, 0xABAB50);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xABAB58);
                return finishTick();
            }

            // 0xABAB68
            Result atMotionStartForStep0()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABAB68);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xABAB78);
                }
                return startKickForStep0();
            }

            // 0xABAB80
            Result startKickForStep0()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABAB80);
                return finishTick();
            }

            // 0xAC1A64
            Result sampleMovementForStep0()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAC1A64);
                if (hasBall())
                {
                    PES6_BACK(0xABA6A8);
                }
                else
                {
                    R.s32(v0, 3);
                    delay(0xAC1A84);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABA6A8);
                }
                return testMotionFrameForStep0();
            }

            // 0xAC1A8C
            Result checkCarrierForStep0()
            {
                R.s32(v1, ball());
                R.s32(v0, 743);
                R.s32(a0, byte(touchCounter));
                c->f[0] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(a0, R.u32(a0) << 9);
                R.s32(a1, R.u32(s2) + R.u32(a0));
                g.write(R.u32(v1) + 0x14, c->f[0]);
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xAC1AB0);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xABA8EC);
                    R.s32(v1, 1);
                    R.s32(v0, -1);
                    R.s32(s2, R.u32(a1) - 512);
                    if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                    R.s32(v0, R.u32(v1) << 9);
                    R.u64(v0, R(v0) & 0xffff);
                    R.s32(v0, R.u32(s0) + R.u32(v0));
                    R.u64(s0, R(v0) & 0xffff);
                }
                else
                {
                    delay(0xAC1AB8);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    PES6_BACK(0xABA8C0);
                    R.s32(v1, 1);
                    R.s32(v0, -1);
                    R.s32(s2, R.u32(a1) - 512);
                    if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                    R.s32(v0, R.u32(v1) << 1);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(v0, R.u32(v0) << 8);
                    R.u64(v0, R(v0) & 0xffff);
                    R.s32(v0, R.u32(s0) - R.u32(v0));
                    delay(0xABA8E4);
                    R.u64(s0, R(v0) & 0xffff);
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xABA90C);
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABA91C);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s0));
                PES6_CALL(0xAA2C30, 0xABA934);
                R.u64(a1, R(s0));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xABA948);
                attachBall();
                PES6_CALL(updateCarrier, 0xABA95C);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABA964);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xABA9B4);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -2048);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(a0) << 1);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a3, R.u32(v1) >> 31);
                R.u64(a2, c->hi);
                R.s32(a0, ball());
                R.s32(a1, 4);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(a2, int32_t(R.u32(a2)) >> 2);
                R.s32(a2, R.u32(a2) + R.u32(a3));
                g.write<uint32_t>(R.u32(a0) + 0x74, R.u32(a2));
                R.s32(a0, ball());
                g.write<uint8_t>(R.u32(a0) + 0x62, R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a0));
                R.s32(v1, byte(touchCounter));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                R.s32(v0, byte(touchCounter));
                R.u64(v0, R.s(v0) < 4);
                if (R(v0))
                    return updateTravelForStep0_2();
                R.s32(a0, word(info));
                R.s32(v0, 743);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 742);
                    if (R(v1) != R(v0))
                        return updateTravelForStep0_2();
                    c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(v0, 0x4F000000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    R.compare(c->f[0] <= c->f[1]);
                    if (!(c->fcr31 & 0x800000))
                    {
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                        R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                        delay(0xABAA90);
                        R.u64(a2, R(a2) & 0xffff);
                        return setMotionForStep0();
                    }
                    delay(0xABAA80);
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    R.s32(v0, 0x80000000);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a2, R(a2) | R(v0));
                    R.u64(a2, R(a2) & 0xffff);
                    return setMotionForStep0();
                }
                delay(0xABAA58);
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAC1AD0);
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    R.s32(v0, 0x80000000);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a2, R(a2) | R(v0));
                    R.u64(a2, R(a2) & 0xffff);
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                    delay(0xAC1AE0);
                    R.u64(a2, R(a2) & 0xffff);
                }
                R.s32(a1, 390);
                PES6_CALL(setMotion, 0xAC1B00);
                return updateTravelForStep0_2();
            }

            // 0xAC1B08
            Result updateTravelForStep0_2()
            {
                R.s32(a1, half(desiredTravel));
                return steerMotionForStep0();
            }

            // 0xAC1B0C
            Result steerMotionForStep0()
            {
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC1B0C);
                delay(0xAC1B14);
                R.u64(a0, R(s4));
                PES6_BACK(0xABAAC4);
                return testActionChangeForStep0();
            }

            // 0xABA58C
            Result checkEarlyTouchStep4()
            {
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return carryStep0();
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a2, 0);
                PES6_CALL(0xAB98A0, 0xABA5A4);
                if (R(v0))
                    return finishTick();
                return carryStep0();
            }

            // 0xABAB90
            Result runMotion69Or70Step8()
            {
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                R.s32(v0, R.u32(v0) - 69);
                R.u64(at, R(v0) < 2);
                if (R(at))
                {
                    R.s32(s3, 1);
                    return angleToForStep8();
                }
                delay(0xABAB9C);
                R.s32(a1, half(brakingTurn));
                R.u64(a0, R(s4));
                R.u64(s3, 0);
                PES6_CALL(0xAB8EF0, 0xAC1B20);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                PES6_BACK(0xABABA8);
                return angleToForStep8();
            }

            // 0xABABA8
            Result angleToForStep8()
            {
                if (hasBall())
                {
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 10);
                    R.u64(at, R.s(v0) < R.s(s1));
                    if (R(at))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        loadTravelTarget();
                        PES6_CALL(angleTo, 0xABAC00);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 728);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep8();
            }

            // 0xABAC14
            Result turnToDesiredTravelForStep8()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABAC18);
                R.u64(a0, R(s4));
                PES6_CALL(0xA10160, 0xABAC20);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABAC28);
                if (!R(v0))
                    return usesImmediateMotionSpeedForStep8();
                delay(0xABAC30);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC1B38);
                if (!R(v0))
                {
                    PES6_BACK(0xABAC38);
                    return usesImmediateMotionSpeedForStep8();
                }
                R.s32(v1, half(brakingTurn));
                R.s32(v0, 62);
                g.write<uint16_t>(player + desiredTravel, R.u32(v1));
                R.s32(v1, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v1, word(savedSpeed));
                    R.s32(v0, word(state54));
                    R.u64(at, R.s(v0) < R.s(v1));
                    if (R(at))
                        return scaleAttributeForStep8();
                    delay(0xAC1B70);
                    R.s32(a2, byte(team));
                    return scaleAttributeForStep8_2();
                }
                delay(0xAC1B5C);
                loadSkill(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC20A8);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC20F8);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC2148);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC21A8);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.s32(v0, word(state54));
                R.s32(a0, R.u32(s2) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                delay(0xAC21C8);
                R.s32(v0, int32_t(R.u32(v1)) >> 1);
                if (int32_t(R.u32(v1)) >= 0)
                    return resumeMovementForStep8();
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                return resumeMovementForStep8();
            }

            // 0xABAC38
            Result usesImmediateMotionSpeedForStep8()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                {
                    delay(0xABAC3C);
                    R.s32(v0, word(info));
                    R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                    PES6_CALL(usesImmediateMotionSpeed, 0xABAC6C);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(sampleMovement, 0xABAC7C);
                    }
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABAC44);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        delay(0xABAC64);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return checkCarrierForStep8();
            }

            // 0xABAC84
            Result checkCarrierForStep8()
            {
                if (!hasBall())
                    return testActionChangeForStep8();
                R.s32(v0, byte(state50));
                R.u64(v0, R(v0) & 0x2);
                if (!R(v0))
                    return testActionChangeForStep8();
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return testActionChangeForStep8();
                R.s32(v0, R.u32(s0) + 8);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                    return testActionChangeForStep8();
                return updateTravelForStep8();
            }

            // 0xABACC4
            Result updateTravelForStep8()
            {
                if (!R(s3))
                {
                    R.s32(t0, word(info));
                    R.s32(a3, 1);
                    R.s32(v1, half(desiredFacing));
                    R.s32(v0, -1);
                    R.u64(a0, R(s4));
                    R.s32(a1, 60);
                    R.u64(a2, 0);
                    R.s32(t0, g.read<uint8_t>(R.u32(t0) + 0x2D));
                    if (R(t0)) SET_GPR_VEC(c, a3, g.reg128(v0));
                    R.u64(v0, R(t0) ^ 0x1);
                    R.s32(a3, R.u32(a3) << 12);
                    R.u64(t0, R(v0) & 0xff);
                    R.s32(v0, R.u32(v1) - R.u32(a3));
                    R.u64(a3, R(v0) & 0xffff);
                    PES6_CALL(0x9B36C0, 0xABAD00);
                    R.u64(a0, R(s4));
                    R.s32(s3, R.u32(s1) - R.u32(s0));
                    PES6_CALL(computeReachScale, 0xABAD0C);
                    c->f[12] = c->f[0];
                    R.s32(a0, 60);
                    R.u64(a1, R(s3));
                    PES6_CALL(0x9F4B70, 0xABAD1C);
                    R.u64(s2, R(v0));
                    R.s32(v1, ball());
                    R.s32(v0, 0x590000);
                    R.s32(s5, R.u32(s2) << 2);
                    c->f[12] = g.read<float>(R.u32(v0) + 0x1E6C);
                    R.s32(v0, 0x590000);
                    c->f[13] = g.read<float>(R.u32(v0) + 0x1E74);
                    R.s32(v0, R.u32(s5) + R.u32(v1));
                    c->f[15] = g.read<float>(R.u32(v0) + 0xB7C);
                    c->f[14] = g.read<float>(R.u32(v0) + 0x47C);
                    PES6_CALL(bearingBetween, 0xABAD48);
                    R.u64(s7, R(v0) & 0xffff);
                    R.s32(v1, 0x590000);
                    R.s32(v0, 0x590000);
                    R.s32(a0, ball());
                    c->f[0] = g.read<float>(R.u32(v0) + 0x1E74);
                    c->f[2] = g.read<float>(R.u32(v1) + 0x1E6C);
                    R.s32(v0, R.u32(s5) + R.u32(a0));
                    c->f[1] = g.read<float>(R.u32(v0) + 0xB7C);
                    c->f[3] = g.read<float>(R.u32(v0) + 0x47C);
                    c->f[0] = ps2::sub(c->f[0], c->f[1]);
                    c->f[2] = ps2::sub(c->f[2], c->f[3]);
                    c->f_acc = ps2::mul(c->f[0], c->f[0]);
                    c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[2]));
                    PES6_CALL(squareRoot, 0xABAD80);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(v0, R.u32(s2) + 1);
                    R.s32(a0, half(travel));
                    R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                    R.s32(v1, R.u32(v1) << 8);
                    divide(int32_t(R.u32(v1)), int32_t(R.u32(v0)));
                    R.u64(s5, c->lo);
                    R.u64(a1, R(s7));
                    PES6_CALL(coarseDistance, 0xABADA8);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 33);
                    if (R(at))
                    {
                        R.s32(v0, word(state58));
                        R.s32(v0, R.u32(v0) + 512);
                        R.u64(at, R.s(s5) < R.s(v0));
                        if (R(at))
                        {
                            R.s32(a0, word(info));
                            R.u64(a2, R(s3) & 0xffff);
                            R.s32(a1, 60);
                            PES6_CALL(setMotion, 0xABADDC);
                            R.u64(a0, R(s4));
                            R.u64(a1, R(s2));
                            PES6_CALL(0xAB3C60, 0xABADE8);
                            R.s32(v0, word(info));
                            g.write(R.u32(v0) + 0x28, c->f[0]);
                            R.s32(a0, word(info));
                            R.s32(a1, 4);
                            PES6_CALL(0x207390, 0xABADFC);
                            R.s32(a3, word(info));
                            R.s32(a1, 1);
                            R.s32(v0, half(desiredFacing));
                            R.s32(v1, -1);
                            R.u64(a0, R(s4));
                            R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                            if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                            R.s32(v1, R.u32(a1) << 12);
                            R.s32(v0, R.u32(v0) - R.u32(v1));
                            g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                            R.s32(v1, word(info));
                            R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                            R.u64(v0, R(v0) ^ 0x1);
                            g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                            R.s32(a1, half(desiredTravel));
                            R.u64(a2, R(s2));
                            PES6_CALL(0xAB3B70, 0xABAE40);
                            g.write<uint16_t>(player + turnStep, R.u32(v0));
                            R.u64(a3, R(s2));
                            R.s32(a1, half(desiredTravel));
                            R.u64(a0, R(s4));
                            R.u64(a2, 0);
                            PES6_CALL(0xAADED0, 0xABAE58);
                            R.s32(v0, 160);
                            setStep(R.u32(v0));
                        }
                    }
                }
                return testActionChangeForStep8();
            }

            // 0xABAE68
            Result testActionChangeForStep8()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABAE6C);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep8();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return eightWayHeadingForStep8();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return eightWayHeadingForStep8();
                R.u64(a0, R(s4));
                PES6_CALL(0xAB93B0, 0xABAEA0);
                if (R(v0))
                    return finishTick();
                return eightWayHeadingForStep8();
            }

            // 0xABAEB0
            Result eightWayHeadingForStep8()
            {
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABAEB0);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xABAEBC);
                R.s32(v1, half(queuedAction));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkQueueForStep8();
                delay(0xABAED0);
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                {
                    PES6_BACK(0xABAED8);
                    return checkQueueForStep8();
                }
                R.u64(v0, R(s0) & 0xffff);
                R.u64(v0, R.s(v0) < 50);
                if (R(v0))
                {
                    PES6_BACK(0xABAED8);
                    return checkQueueForStep8();
                }
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xAC225C);
                if (!R(v0))
                {
                    PES6_BACK(0xABAED8);
                    return checkQueueForStep8();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABAED8
            Result checkQueueForStep8()
            {
                if (!hasBall())
                    return tryContestedApproachForStep8();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return tryContestedApproachForStep8();
                R.u64(v0, R(s0) & 0xffff);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0))
                    return tryContestedApproachForStep8();
                R.s32(v1, word(info));
                R.s32(v0, 62);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return tryDribbleTransitionForStep8();
                R.u64(v0, R.s(s8) < 90);
                if (R(v0))
                    return tryContestedApproachForStep8();
                return tryDribbleTransitionForStep8();
            }

            // 0xABAF2C
            Result tryDribbleTransitionForStep8()
            {
                R.u64(at, R.s(s1) < 17);
                if (R(at))
                    return tryContestedApproachForStep8();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABAF38);
                if (R(v0))
                    return finishTick();
                return tryContestedApproachForStep8();
            }

            // 0xABAF48
            Result tryContestedApproachForStep8()
            {
                R.u64(at, R.s(s1) < 15);
                if (R(at))
                    return checkFrameForStep8();
                delay(0xABAF4C);
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xAC2278);
                if (!R(v0))
                {
                    PES6_BACK(0xABAF54);
                    return checkFrameForStep8();
                }
                R.s32(v1, half(travel));
                R.s32(v0, 255);
                g.write<uint16_t>(player + facing, R.u32(v1));
                R.s32(v1, half(queuedAction));
                if (R(v1) != R(v0))
                {
                    delay(0xAC2298);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC22B0);
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(v0, turnWithBall);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xAC22A8);
                    setStep(0);
                    PES6_BACK(0xAC19C4);
                }
                return finishTick();
            }

            // 0xABAF54
            Result checkFrameForStep8()
            {
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                    return checkFrameForStep8_2();
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                delay(0xAC22CC);
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    delay(0xAC22D8);
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                }
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xABAF60);
                    return checkFrameForStep8_2();
                }
                R.s32(v1, ball());
                R.s32(v0, 11);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xABAF60);
                    return checkFrameForStep8_2();
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAC231C);
                if (!R(v0))
                {
                    delay(0xAC232C);
                    R.u64(at, R.s(s6) < R.s(s1));
                    PES6_BACK(0xABAF64);
                    return checkCarrierForStep8_2();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABAF60
            Result checkFrameForStep8_2()
            {
                R.u64(at, R.s(s6) < R.s(s1));
                return checkCarrierForStep8_2();
            }

            // 0xABAF64
            Result checkCarrierForStep8_2()
            {
                if (!R(at))
                    return atMotionStartForStep8();
                if (hasBall())
                    return atMotionStartForStep8();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABAF80);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep8();
            }

            // 0xABAF90
            Result atMotionStartForStep8()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABAF90);
                if (R(v0))
                {
                    R.s32(v0, half(facing));
                    R.u64(a0, R(s4));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_CALL(prepareKickMotion, 0xABAFA8);
                }
                return startKickForStep8();
            }

            // 0xABAFB0
            Result startKickForStep8()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABAFB0);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return finishTick();
                R.s32(v0, ball());
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a1, half(ballBearing));
                PES6_CALL(coarseDistance, 0xABAFD0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 17);
                if (R(at))
                {
                    R.u64(at, R.s(s1) < 3);
                    return applyQueuedActionForStep8();
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 4096);
                if (!R(at))
                    return finishTick();
                delay(0xABAFFC);
                R.u64(at, R.s(s1) < 3);
                return applyQueuedActionForStep8();
            }

            // 0xAC1B78
            Result scaleAttributeForStep8()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC1BC0);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC1C20);
                R.s32(v1, word(state54));
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(v0, R.u32(s2) + R.u32(v0));
                delay(0xAC1C38);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                return updateTravelForStep8_2();
            }

            // 0xAC1C40
            Result scaleAttributeForStep8_2()
            {
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(a1, 40);
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC1C84);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC1CE4);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(a0, word(state54));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, word(speed));
                R.s32(a1, R.u32(s2) + R.u32(v1));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v0) + R.u32(v1));
                delay(0xAC1D0C);
                R.s32(v0, int32_t(R.u32(v1)) >> 2);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 3);
                    R.s32(v0, int32_t(R.u32(v0)) >> 2);
                }
                R.s32(s2, R.u32(v0) + R.u32(a1));
                return updateTravelForStep8_2();
            }

            // 0xAC1D20
            Result updateTravelForStep8_2()
            {
                R.s32(v0, byte(controlMode));
                if (!R(v0))
                    return checkSidePlayersForStep8();
                R.s32(v0, byte(touchCounter));
                if (R(v0))
                    return checkSidePlayersForStep8();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                R.s32(v0, R.u32(v0) - 61);
                R.u64(at, R(v0) < 2);
                if (!R(at))
                    return checkSidePlayersForStep8();
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                R.s32(a2, 320);
                R.s32(a3, 512);
                R.s32(t0, 640);
                PES6_CALL(0xAB9F40, 0xAC1D60);
                if (!R(v0))
                    return checkSidePlayersForStep8();
                R.s32(v0, 4);
                delay(0xAC1D74);
                g.write<uint8_t>(player + touchCounter, R.u32(v0));
                return checkSidePlayersForStep8();
            }

            // 0xAC1DBC
            Result checkAnimationForStep8()
            {
                R.s32(v1, word(info));
                R.s32(v0, 62);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAC1DC8);
                    R.s32(v1, R.u32(s2) << 1);
                    R.s32(v0, 0x51EB0000);
                    R.s32(v1, R.u32(v1) + R.u32(s2));
                    R.u64(v0, R(v0) | 0x851f);
                    R.s32(v1, R.u32(v1) << 5);
                    R.s32(v1, R.u32(v1) - R.u32(s2));
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    R.s32(s2, R.u32(v0) + R.u32(v1));
                    return continueDribbleForStep8();
                }
                R.s32(v0, 70);
                if (R(v1) == R(v0))
                {
                    delay(0xAC1DD4);
                    R.s32(v1, R.u32(s2) << 2);
                    R.s32(v0, 0x51EB0000);
                    R.s32(v1, R.u32(v1) + R.u32(s2));
                    R.u64(v0, R(v0) | 0x851f);
                    R.s32(v1, R.u32(v1) << 4);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    delay(0xAC1E84);
                    R.s32(s2, R.u32(v0) + R.u32(v1));
                    return continueDribbleForStep8();
                }
                R.s32(v0, 69);
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 553);
                    if (R(v1) != R(v0))
                    {
                        delay(0xAC1DF4);
                        R.u64(a0, R(s4));
                        return checkBallForStep8();
                    }
                    delay(0xAC1DEC);
                    R.s32(v1, R.u32(s2) << 4);
                    R.s32(v0, 0x51EB0000);
                    R.s32(v1, R.u32(v1) - R.u32(s2));
                    R.u64(v0, R(v0) | 0x851f);
                    R.s32(v1, R.u32(v1) << 3);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    delay(0xAC1E24);
                    R.s32(s2, R.u32(v0) + 1024);
                    return continueDribbleForStep8();
                }
                delay(0xAC1DE0);
                R.s32(v1, R.u32(s2) << 4);
                R.s32(v0, 0x51EB0000);
                R.s32(a0, R.u32(v1) - R.u32(s2));
                R.u64(v0, R(v0) | 0x851f);
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                delay(0xAC1E58);
                R.s32(s2, R.u32(v0) + R.u32(v1));
                return continueDribbleForStep8();
            }

            // 0xAC1EB8
            Result continueDribbleForStep8()
            {
                R.u64(a0, R(s4));
                return checkBallForStep8();
            }

            // 0xAC1EBC
            Result checkBallForStep8()
            {
                PES6_CALL_NOP(0xA98FD0, 0xAC1EBC);
                R.s32(a0, R.u32(s2) + R.u32(v0));
                R.s32(v1, word(aimBearing));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 4353);
                delay(0xAC1EE0);
                R.s32(s2, R.u32(a0) + R.u32(v1));
                if (R(at))
                    return resumeMovementForStep8_2();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x1E70);
                c->f[2] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(v0, 0x42000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.compare(c->f[2] < c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return resumeMovementForStep8_2();
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 4096);
                if (!R(at))
                    return resumeMovementForStep8_2();
                R.s32(a0, 4);
                PES6_CALL(randomRange, 0xAC1F24);
                R.s32(a2, R.u32(v0) + 4);
                return checkBallHeightForStep8();
            }

            // 0xAC1F30
            Result checkBallHeightForStep8()
            {
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                PES6_CALL(checkBallHeight, 0xAC1F34);
                R.u64(s2, R(v0));
                R.s32(v0, 0x590000);
                R.u64(at, R.s(s2) < 13);
                delay(0xAC1F48);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                if (!R(at))
                {
                    R.u64(at, R.s(a2) < 5120);
                    if (R(at))
                    {
                        R.s32(v1, R.u32(s2) - 12);
                        R.s32(v0, R.u32(v1) << 1);
                        R.s32(s2, 12);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, R.u32(v0) << 4);
                        R.s32(v0, R.u32(v0) - R.u32(v1));
                        R.s32(v0, R.u32(v0) << 2);
                        R.s32(a2, R.u32(a2) + R.u32(v0));
                    }
                }
                return checkCarrierForStep8_3();
            }

            // 0xAC1F7C
            Result checkCarrierForStep8_3()
            {
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2C30, 0xAC1F80);
                R.s32(a1, half(desiredTravel));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC1F94);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC1FA8);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC1FB0);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC200C);
                R.s32(v1, R.u32(v0) << 3);
                R.s32(a0, -2048);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.s32(v1, ball());
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xAC2030);
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, 0x590000);
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a1));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(0xA9DF20, 0xAC2054);
                delay(0xAC205C);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                PES6_BACK(0xABAC38);
                return usesImmediateMotionSpeedForStep8();
            }

            // 0xAC21D8
            Result resumeMovementForStep8()
            {
                delay(0xAC21D8);
                R.s32(s2, R.u32(v0) + R.u32(a0));
                PES6_BACK(0xAC1D20);
                return updateTravelForStep8_2();
            }

            // 0xAC21E0
            Result checkSidePlayersForStep8()
            {
                R.s32(v0, byte(state50));
                R.u64(v0, R(v0) & 0x2);
                if (R(v0))
                {
                    PES6_BACK(0xAC1DBC);
                }
                else
                {
                    PES6_BACK(0xAC1D7C);
                    if (!R(s3))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(checkSidePlayers, 0xAC1D84);
                        R.s32(v1, word(info));
                        R.s32(a0, R.u32(s2) + R.u32(v0));
                        R.s32(v0, 61);
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        if (R(v1) != R(v0))
                        {
                            delay(0xAC1D9C);
                            R.s32(v0, byte(touchCounter));
                            R.s32(v0, R.u32(v0) << 8);
                            R.s32(s2, R.u32(a0) + R.u32(v0));
                        }
                        else
                        {
                            R.s32(v0, byte(touchCounter));
                            R.s32(v0, R.u32(v0) << 9);
                            delay(0xAC1DAC);
                            R.s32(s2, R.u32(a0) + R.u32(v0));
                        }
                    }
                }
                return checkAnimationForStep8();
            }

            // 0xAC21F8
            Result resumeMovementForStep8_2()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xAC21F8);
                R.u64(a2, R(v0));
                if (int32_t(R.u32(a2)) <= 0)
                {
                    PES6_BACK(0xAC1F30);
                }
                else
                {
                    R.s32(v1, R.u32(a2) << 1);
                    R.s32(v0, 0x55550000);
                    R.s32(v1, R.u32(v1) + R.u32(a2));
                    R.u64(v0, R(v0) | 0x5556);
                    R.s32(v1, R.u32(v1) << 4);
                    R.s32(v1, R.u32(v1) - R.u32(a2));
                    R.s32(v1, R.u32(v1) << 3);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    delay(0xAC223C);
                    R.s32(s2, R.u32(s2) - R.u32(v0));
                    PES6_BACK(0xAC1F30);
                }
                return checkBallHeightForStep8();
            }

            // 0xAC2338
            Result applyQueuedActionForStep8()
            {
                if (!R(at))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(applyQueuedAction, 0xAC2340);
                    PES6_BACK(0xAC19C4);
                }
                return finishTick();
            }

            // 0xABB004
            Result brakeIntoTouchStep16()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8EF0, 0xABB004);
                if (R(v0))
                    return finishTick();
                if (!hasBall())
                    return turnToDesiredTravelForStep16();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return turnToDesiredTravelForStep16();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                c->f[13] = g.read<float>(player + posZ);
                loadBearingTarget();
                PES6_CALL(bearingBetween, 0xABB070);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, 0x44000000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(c->f[0] <= c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                    delay(0xABB0AC);
                    R.u64(v1, R(v1) & 0xffff);
                    return updateTurnForStep16();
                }
                delay(0xABB09C);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xffff);
                return updateTurnForStep16();
            }

            // 0xABB0CC
            Result updateTurnForStep16()
            {
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                return turnToDesiredTravelForStep16();
            }

            // 0xABB0D0
            Result turnToDesiredTravelForStep16()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABB0D4);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABB0DC);
                if (!R(v0))
                    return usesImmediateMotionSpeedForStep16();
                delay(0xABB0E4);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC2350);
                if (!R(v0))
                    return steerMotionForStep16();
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC23A8);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2048);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC2408);
                R.s32(v1, word(state54));
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(v0, R.u32(s2) + R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(s2, R.u32(v1) + R.u32(v0));
                PES6_CALL(checkSidePlayers, 0xAC2424);
                R.s32(s3, R.u32(s2) + R.u32(v0));
                R.s32(v0, byte(controlMode));
                delay(0xAC2434);
                R.s32(s2, half(brakingTurn));
                if (!R(v0))
                    return checkCarrierForStep16();
                R.s32(v0, byte(touchCounter));
                if (R(v0))
                    return checkCarrierForStep16();
                return checkAnimationForStep16();
            }

            // 0xABB0EC
            Result usesImmediateMotionSpeedForStep16()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                {
                    delay(0xABB0F0);
                    R.s32(v0, word(info));
                    R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                    PES6_CALL(usesImmediateMotionSpeed, 0xABB158);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(sampleMovement, 0xABB168);
                    }
                    return continueDribbleForStep16();
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABB0F8);
                if (!hasBall())
                {
                    delay(0xABB10C);
                    R.s32(v0, 3);
                    delay(0xAC2608);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABB114);
                }
                c->f[0] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, 0x41000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                R.compare(c->f[2] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return continueDribbleForStep16();
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xABB148);
                delay(0xABB150);
                R.u64(a0, R(s4));
                return testActionChangeForStep16();
            }

            // 0xABB170
            Result continueDribbleForStep16()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep16();
            }

            // 0xABB174
            Result testActionChangeForStep16()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABB174);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep16();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                    return eightWayHeadingForStep16();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return eightWayHeadingForStep16();
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8F00, 0xABB1A8);
                if (R(v0))
                    return finishTick();
                return eightWayHeadingForStep16();
            }

            // 0xABB1B8
            Result eightWayHeadingForStep16()
            {
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABB1B8);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xABB1C4);
                R.s32(v1, half(queuedAction));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkQueueForStep16();
                delay(0xABB1D8);
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                {
                    PES6_BACK(0xABB1E0);
                    return checkQueueForStep16();
                }
                R.u64(v1, R(s0) & 0xffff);
                R.u64(v0, R.s(v1) < 50);
                if (R(v0))
                {
                    PES6_BACK(0xABB1E0);
                    return checkQueueForStep16();
                }
                R.u64(at, R.s(v1) < 80);
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(tryDribbleTransition, 0xAC2634);
                    if (R(v0))
                    {
                        PES6_BACK(0xAC19C4);
                        return finishTick();
                    }
                    PES6_BACK(0xABB1E0);
                    return checkQueueForStep16();
                }
                PES6_BACK(0xABB1E0);
                return checkQueueForStep16();
            }

            // 0xABB1E0
            Result checkQueueForStep16()
            {
                if (!hasBall())
                    return checkFrameForStep16();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkFrameForStep16();
                R.u64(v0, R(s0) & 0xffff);
                R.u64(v0, R.s(v0) < 14);
                if (R(v0))
                    return checkFrameForStep16();
                R.u64(v0, R.s(s8) < 90);
                if (R(v0))
                    return checkFrameForStep16();
                return tryDribbleTransitionForStep16();
            }

            // 0xABB220
            Result tryDribbleTransitionForStep16()
            {
                R.u64(at, R.s(s1) < 19);
                if (R(at))
                    return checkFrameForStep16();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABB22C);
                if (!R(v0))
                    return checkFrameForStep16();
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xABB240);
                return finishTick();
            }

            // 0xAC2448
            Result checkAnimationForStep16()
            {
                R.s32(v1, word(info));
                R.s32(v0, 65);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    R.u64(a0, R(s4));
                    R.u64(a1, R(s2));
                    R.s32(a2, 320);
                    R.s32(a3, 512);
                    R.s32(t0, 640);
                    PES6_CALL(0xAB9F40, 0xAC246C);
                    if (R(v0))
                    {
                        R.s32(v0, 4);
                        delay(0xAC2480);
                        g.write<uint8_t>(player + touchCounter, R.u32(v0));
                    }
                }
                return checkCarrierForStep16();
            }

            // 0xAC25B8
            Result steerMotionForStep16()
            {
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC25BC);
                R.s32(v1, half(turnStep));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v1, R.u32(v0) << 1);
                delay(0xAC25D4);
                R.s32(v0, int32_t(R.u32(v1)) >> 4);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 15);
                    R.s32(v0, int32_t(R.u32(v0)) >> 4);
                }
                delay(0xAC25E4);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                PES6_BACK(0xABB0EC);
                return usesImmediateMotionSpeedForStep16();
            }

            // 0xAC25EC
            Result checkCarrierForStep16()
            {
                R.s32(v1, word(info));
                R.s32(v0, 65);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    delay(0xAC25F8);
                    R.s32(v0, byte(touchCounter));
                    PES6_BACK(0xAC2494);
                    R.s32(v0, R.u32(v0) << 8);
                    R.s32(s3, R.u32(s3) + R.u32(v0));
                }
                else
                {
                    delay(0xAC2600);
                    R.s32(v0, byte(touchCounter));
                    PES6_BACK(0xAC2488);
                    R.s32(v0, R.u32(v0) << 9);
                    delay(0xAC248C);
                    R.s32(s3, R.u32(s3) + R.u32(v0));
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA98FD0, 0xAC249C);
                R.s32(a1, R.u32(s3) + R.u32(v0));
                R.s32(v1, word(aimBearing));
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                R.s32(s3, R.u32(a1) + R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                PES6_CALL(0xA99960, 0xAC24C0);
                R.u64(a1, R(s3) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xAC24D0);
                R.u64(s3, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s2));
                PES6_CALL(0xAA2C30, 0xAC24E8);
                R.u64(a1, R(s2));
                R.u64(a2, R(v0));
                R.u64(a3, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC24FC);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC2510);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC2518);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC2568);
                R.s32(a2, ball());
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(v1, -2048);
                R.s32(a3, R.u32(v1) - R.u32(v0));
                R.s32(a0, 0x590000);
                R.s32(a1, 4);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a2) + 0x74, R.u32(a3));
                g.write<uint32_t>(R.u32(a0) + 0x26D8, 0);
                R.s32(a0, ball());
                g.write<uint8_t>(R.u32(a0) + 0x62, R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a0));
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xAC25B0);
                return steerMotionForStep16();
            }

            // 0xAC264C
            Result checkFrameForStep16()
            {
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                    return checkFrameForStep16_2();
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                delay(0xAC2758);
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    delay(0xAC2764);
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                }
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xAC2658);
                    return checkFrameForStep16_2();
                }
                R.s32(v1, ball());
                R.s32(v0, 11);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xAC2658);
                    return checkFrameForStep16_2();
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAC27A8);
                if (!R(v0))
                {
                    delay(0xAC27B8);
                    R.u64(at, R.s(s6) < R.s(s1));
                    PES6_BACK(0xAC265C);
                    return checkCarrierForStep16_2();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2658
            Result checkFrameForStep16_2()
            {
                R.u64(at, R.s(s6) < R.s(s1));
                return checkCarrierForStep16_2();
            }

            // 0xAC265C
            Result checkCarrierForStep16_2()
            {
                if (!R(at))
                    return checkFrameForStep16_3();
                if (hasBall())
                {
                    PES6_BACK(0xAC2664);
                    return checkFrameForStep16_3();
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAC27D4);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                delay(0xAC27E4);
                R.u64(at, R.s(s1) < 15);
                PES6_BACK(0xAC2668);
                return tryContestedApproachForStep16();
            }

            // 0xAC2664
            Result checkFrameForStep16_3()
            {
                R.u64(at, R.s(s1) < 15);
                return tryContestedApproachForStep16();
            }

            // 0xAC2668
            Result tryContestedApproachForStep16()
            {
                if (R(at))
                    return atMotionStartForStep16();
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xAC2678);
                if (!R(v0))
                    return atMotionStartForStep16();
                R.s32(v1, half(travel));
                R.s32(v0, 255);
                g.write<uint16_t>(player + facing, R.u32(v1));
                R.s32(v1, half(queuedAction));
                if (R(v1) != R(v0))
                {
                    delay(0xAC2698);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC27EC);
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                R.s32(v0, byte(touchCounter));
                R.u64(at, R.s(v0) < 3);
                if (R(at))
                {
                    R.s32(v0, turnWithBall);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xAC26B8);
                    setStep(0);
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                delay(0xAC26A8);
                R.s32(v0, sprintDribble);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAC26C4);
                setStep(0);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC26CC
            Result atMotionStartForStep16()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC26CC);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC26DC);
                }
                return startKickForStep16();
            }

            // 0xAC26E4
            Result startKickForStep16()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC26E4);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                R.s32(v0, ball());
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a1, half(ballBearing));
                PES6_CALL(coarseDistance, 0xAC2704);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 17);
                if (R(at))
                    return applyQueuedActionForStep16();
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 4096);
                if (R(at))
                    return applyQueuedActionForStep16();
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2730
            Result applyQueuedActionForStep16()
            {
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(applyQueuedAction, 0xAC273C);
                    PES6_BACK(0xAC19C4);
                }
                return finishTick();
            }

            // 0xABB250
            Result approachBallStep24()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xABB250);
                R.u64(v0, R.s(s1) < R.s(s0));
                if (!R(v0))
                    return angleToForStep24();
                delay(0xABB25C);
                R.u64(a0, R(s4));
                PES6_CALL_NOP(0xAB47C0, 0xAC27FC);
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                {
                    PES6_BACK(0xABB264);
                    return angleToForStep24();
                }
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                {
                    PES6_BACK(0xABB264);
                    return angleToForStep24();
                }
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xAC2824);
                if (!R(v0))
                {
                    PES6_BACK(0xABB264);
                    return angleToForStep24();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABB264
            Result angleToForStep24()
            {
                if (hasBall())
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    if (R(at))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        loadTravelTarget();
                        PES6_CALL(angleTo, 0xABB2A0);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep24();
            }

            // 0xABB2AC
            Result turnToDesiredTravelForStep24()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABB2B0);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABB2B8);
                if (!R(v0))
                    return sampleMovementForStep24();
                delay(0xABB2C0);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC283C);
                if (!R(v0))
                {
                    PES6_BACK(0xABB2C8);
                    return sampleMovementForStep24();
                }
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC2894);
                R.s32(v1, 99);
                R.s32(a1, word(state58));
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(v0) << 1);
                R.s32(a2, R.u32(a0) + 2432);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a0, R.u32(a1) << 3);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                delay(0xAC28E8);
                R.s32(s2, R.u32(v1) + R.u32(a2));
                if (!R(v0))
                    return checkCarrierForStep24_2();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    return checkCarrierForStep24_2();
                R.s32(s2, R.u32(s2) + 5120);
                return checkCarrierForStep24_2();
            }

            // 0xABB2C8
            Result sampleMovementForStep24()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABB2D4);
                }
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABB2E0);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return continueDribbleForStep24();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkCarrierForStep24();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    return checkCarrierForStep24();
                R.s32(v1, word(info));
                R.s32(v0, 0x42700000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return checkCarrierForStep24();
                R.u64(a0, R(s4));
                PES6_CALL(0x9F7560, 0xABB330);
                if (R(v0))
                    return finishTick();
                return checkCarrierForStep24();
            }

            // 0xABB340
            Result checkCarrierForStep24()
            {
                if (hasBall())
                    return coarseDistanceForStep24();
                R.s32(v0, word(info));
                c->f[0] = std::bit_cast<float>(R.u32(s6));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return coarseDistanceForStep24();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABB374);
                if (R(v0))
                    return finishTick();
                return coarseDistanceForStep24();
            }

            // 0xABB384
            Result coarseDistanceForStep24()
            {
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(travel));
                PES6_CALL(coarseDistance, 0xABB38C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep24();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep24();
                R.s32(a0, word(info));
                R.s32(v0, 0x42680000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return checkAnimationForStep24();
                R.s32(v0, 0x41600000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep24();
                return checkAnimationForStep24();
            }

            // 0xAC2904
            Result checkCarrierForStep24_2()
            {
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                PES6_CALL(0xA99960, 0xAC2910);
                R.u64(a1, R(s2) & 0xffff);
                R.s32(a2, R.u32(v0) + 4);
                R.u64(a0, R(s4));
                PES6_CALL(checkBallHeight, 0xAC2920);
                R.u64(s2, R(v0));
                R.s32(a1, half(desiredTravel));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2C30, 0xAC2938);
                R.s32(a1, half(desiredFacing));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC294C);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC2960);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC2968);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC29C4);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -1536);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(a0, ball());
                R.s32(a1, R.u32(v1) - R.u32(v0));
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a0) + 0x74, R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a0));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                R.s32(v0, half(desiredFacing));
                delay(0xAC2A00);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_BACK(0xABB2C8);
                return sampleMovementForStep24();
            }

            // 0xAC2A08
            Result checkAnimationForStep24()
            {
                PES6_CALL_NOP(0x208610, 0xAC2A08);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAC2A14);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC2A1C);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2A2C
            Result atMotionStartForStep24()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC2A2C);
                if (!R(v0))
                    return continueDribbleForStep24();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAC2A3C);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return changeClassForStep24();
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                    return changeClassForStep24();
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC2A60);
                delay(0xAC2A68);
                R.u64(a0, R(s4));
                return startKickForStep24();
            }

            // 0xAC2A70
            Result changeClassForStep24()
            {
                R.s32(v0, sprintDribble);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
                return continueDribbleForStep24();
            }

            // 0xAC2A7C
            Result continueDribbleForStep24()
            {
                R.u64(a0, R(s4));
                return startKickForStep24();
            }

            // 0xAC2A80
            Result startKickForStep24()
            {
                PES6_CALL_NOP(startKick, 0xAC2A80);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABB3F0
            Result followBallStep25()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xABB3F0);
                if (hasBall())
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    if (R(at))
                    {
                        R.s32(a0, 8);
                        PES6_CALL(0x2AE670, 0xABB418);
                        R.s32(v1, R.u32(v0) << 2);
                        R.s32(v0, ball());
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                        c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                        R.u64(a0, R(s4));
                        PES6_CALL(angleTo, 0xABB434);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    }
                }
                return checkFrameForStep25();
            }

            // 0xABB440
            Result checkFrameForStep25()
            {
                R.u64(at, R.s(s1) < R.s(s0));
                if (!R(at))
                    return turnToDesiredTravelForStep25();
                R.u64(a0, R(s4));
                PES6_CALL(0xAB47C0, 0xABB44C);
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                    return turnToDesiredTravelForStep25();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    return turnToDesiredTravelForStep25();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABB474);
                if (R(v0))
                    return finishTick();
                return turnToDesiredTravelForStep25();
            }

            // 0xABB484
            Result turnToDesiredTravelForStep25()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABB488);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABB490);
                if (!R(v0))
                    return sampleMovementForStep25();
                delay(0xABB498);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC2A90);
                if (!R(v0))
                {
                    PES6_BACK(0xABB4A0);
                    return sampleMovementForStep25();
                }
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC2AE8);
                R.s32(v1, 99);
                R.s32(a1, word(state58));
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(v0) << 1);
                R.s32(a2, R.u32(a0) + 2304);
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a0, R.u32(a1) << 3);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                delay(0xAC2B3C);
                R.s32(s2, R.u32(v1) + R.u32(a2));
                if (!R(v0))
                    return checkCarrierForStep25();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    return checkCarrierForStep25();
                R.s32(s2, R.u32(s2) + 5120);
                return checkCarrierForStep25();
            }

            // 0xABB4A0
            Result sampleMovementForStep25()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABB4AC);
                }
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABB4B8);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return continueDribbleForStep25();
                if (hasBall())
                    return checkQueueForStep25();
                R.s32(v0, word(info));
                c->f[0] = std::bit_cast<float>(R.u32(s6));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return checkQueueForStep25();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABB500);
                if (R(v0))
                    return finishTick();
                return checkQueueForStep25();
            }

            // 0xABB510
            Result checkQueueForStep25()
            {
                if (!hasBall())
                    return atMotionStartForStep25();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep25();
                R.s32(a0, word(info));
                R.s32(v0, 0x42400000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return checkAnimationForStep25();
                R.s32(v0, 0x41600000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep25();
                return checkAnimationForStep25();
            }

            // 0xAC2B58
            Result checkCarrierForStep25()
            {
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                PES6_CALL(0xA99960, 0xAC2B64);
                R.u64(a1, R(s2) & 0xffff);
                R.s32(a2, R.u32(v0) + 4);
                R.u64(a0, R(s4));
                PES6_CALL(checkBallHeight, 0xAC2B74);
                R.u64(s2, R(v0));
                R.s32(a1, half(desiredTravel));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2C30, 0xAC2B8C);
                R.s32(a1, half(desiredFacing));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC2BA0);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC2BB4);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC2BBC);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC2C18);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -1536);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(a0, ball());
                R.s32(a1, R.u32(v1) - R.u32(v0));
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a0) + 0x74, R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a0));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                R.s32(v0, half(desiredFacing));
                delay(0xAC2C54);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_BACK(0xABB4A0);
                return sampleMovementForStep25();
            }

            // 0xAC2C5C
            Result checkAnimationForStep25()
            {
                PES6_CALL_NOP(0x208610, 0xAC2C5C);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAC2C68);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC2C70);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2C80
            Result atMotionStartForStep25()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC2C80);
                if (!R(v0))
                    return continueDribbleForStep25();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAC2C90);
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return changeClassForStep25();
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                    return changeClassForStep25();
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC2CB4);
                delay(0xAC2CBC);
                R.u64(a0, R(s4));
                return startKickForStep25();
            }

            // 0xAC2CC4
            Result changeClassForStep25()
            {
                R.s32(v0, sprintDribble);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
                return continueDribbleForStep25();
            }

            // 0xAC2CD0
            Result continueDribbleForStep25()
            {
                R.u64(a0, R(s4));
                return startKickForStep25();
            }

            // 0xAC2CD4
            Result startKickForStep25()
            {
                PES6_CALL_NOP(startKick, 0xAC2CD4);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABB570
            Result turnAndTouchStep36()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABB570);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABB578);
                if (R(v0))
                {
                    delay(0xABB580);
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xAC2CE4);
                    if (R(v0))
                    {
                        delay(0xAC2CEC);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(0x284A20, 0xAC2D00);
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                        delay(0xAC2D14);
                        g.write<uint8_t>(R.u32(v1) + 0x66, R.u32(v0));
                        PES6_BACK(0xABB588);
                    }
                    else
                    {
                        R.s32(v0, 3);
                        delay(0xAC2CF8);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABB588);
                    }
                }
                return checkQueueForStep36();
            }

            // 0xABB588
            Result checkQueueForStep36()
            {
                R.s32(v0, R.u32(s0) + 7);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                    return checkCarrierForStep36();
                R.s32(v0, byte(state50));
                if (R(v0))
                    return checkCarrierForStep36();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return checkCarrierForStep36();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkCarrierForStep36();
                return eightWayHeadingForStep36();
            }

            // 0xABB5C4
            Result eightWayHeadingForStep36()
            {
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABB5C4);
                R.s32(a0, half(desiredTravel));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xABB5D0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 96);
                if (!R(v0))
                {
                    R.s32(v0, 1);
                    g.write<uint8_t>(player + state50, R.u32(v0));
                }
                return checkCarrierForStep36();
            }

            // 0xABB5F0
            Result checkCarrierForStep36()
            {
                R.s32(a0, word(info));
                R.s32(a1, R.u32(s0) + 7);
                PES6_CALL(0x207D80, 0xABB5F4);
                if (!R(v0))
                    return slowDownForStep36();
                R.s32(v0, 0x590000);
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) != R(v0))
                    return slowDownForStep36();
                R.s32(v0, ball());
                R.s32(a0, 0x590000);
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(t1, 1);
                R.s32(t0, -1);
                R.s32(a1, 40);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(v0, word(info));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                R.s32(a3, half(desiredTravel));
                R.s32(t2, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.s32(v0, R.u32(a2) << 4);
                if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(t0, R.u32(t1) << 10);
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(a2) << 3);
                R.s32(a2, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(a2) << 8);
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(a2, R.u32(a3) + R.u32(t0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s0, R(a2) & 0xffff);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABB690);
                R.s32(v1, byte(touchCounter));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, R.u32(a1) << 1);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(a1, R.u32(v0) + 6912);
                R.s32(v0, R.u32(v1) << 9);
                R.s32(s2, R.u32(v0) + R.u32(a1));
                PES6_CALL(checkSidePlayers, 0xABB6B8);
                R.s32(s2, R.u32(v0) + R.u32(s2));
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xABB6C4);
                R.s32(v1, R.u32(s2) + 3584);
                R.u64(a0, R(s4));
                R.u64(a1, R(v1) & 0xffff);
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABB6D8);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s0));
                PES6_CALL(0xAA2C30, 0xABB6F0);
                R.u64(a1, R(s0));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xABB704);
                attachBall();
                PES6_CALL(updateCarrier, 0xABB718);
                R.s32(v0, 0x590000);
                R.s32(a0, 0x590000);
                R.s32(v1, ball());
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(a1, 40);
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABB778);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -1536);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(a0, R(s4));
                g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 2);
                R.s32(a1, R.u32(v0) - R.u32(s1));
                PES6_CALL(0x9F4AC0, 0xABB7B8);
                R.s32(a0, half(desiredTravel));
                R.s32(a1, half(facing));
                R.u64(s0, R(v0));
                PES6_CALL(headingDistance, 0xABB7C8);
                R.u64(v0, R(v0) & 0xffff);
                R.s32(a0, 4);
                divide(int32_t(R.u32(v0)), int32_t(R.u32(s0)));
                R.u64(v0, c->lo);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                PES6_CALL(randomRange, 0xABB7E0);
                R.s32(a0, -2);
                R.s32(v1, 0x590000);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                delay(0xABB800);
                g.write(R.u32(v1) + 0x26D8, c->f[0]);
                return finishTick();
            }

            // 0xABB808
            Result slowDownForStep36()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return continueDribbleForStep36();
                if (!hasBall())
                {
                    delay(0xABB820);
                    R.s32(v0, 3);
                    delay(0xAC2D1C);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABB828);
                }
                R.u64(v0, R.s(s1) < 9);
                if (R(v0))
                {
                    delay(0xABB82C);
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, 0x44800000);
                    c->f[1] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = g.read<float>(R.u32(v0));
                    c->f[0] = ps2::mul(c->f[1], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a0, R(s4));
                    PES6_CALL(slowDown, 0xAC2D44);
                    delay(0xAC2D4C);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xABB864);
                    return testActionChangeForStep36();
                }
                if (hasBall())
                {
                    delay(0xABB840);
                    R.s32(v0, half(ballBearing));
                    delay(0xAC2D24);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0xABB848);
                }
                R.s32(v0, byte(speedAdjustment));
                R.u64(a0, R(s4));
                R.s32(a1, word(state54));
                R.s32(v0, R.u32(v0) >> 1);
                R.s32(a2, R.u32(v0) + 16);
                PES6_CALL(0xAFB630, 0xABB858);
                return continueDribbleForStep36();
            }

            // 0xABB860
            Result continueDribbleForStep36()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep36();
            }

            // 0xABB864
            Result testActionChangeForStep36()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABB864);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                if (!hasBall())
                    return setMotionForStep36();
                delay(0xABB884);
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                PES6_CALL(coarseDistance, 0xAC2D54);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABB88C);
                    return setMotionForStep36();
                }
                R.s32(v0, byte(controlMode));
                if (!R(v0))
                    return checkQueueForStep36_2();
                PES6_BACK(0xABB88C);
                return setMotionForStep36();
            }

            // 0xABB88C
            Result setMotionForStep36()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep36();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return atMotionStartForStep36();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                    return atMotionStartForStep36();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xABB8C4);
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xABB8D0);
                g.write<uint8_t>(player + actionClass, controlBall);
                delay(0xABB8DC);
                setStep(0);
                return finishTick();
            }

            // 0xAC2D78
            Result checkQueueForStep36_2()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xABB88C);
                    return setMotionForStep36();
                }
                R.s32(a0, word(info));
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xABB88C);
                    return setMotionForStep36();
                }
                R.s32(a1, 554);
                R.s32(a2, 1428);
                PES6_CALL(0x209540, 0xAC2DA8);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC2DB0);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2DC0
            Result atMotionStartForStep36()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC2DC0);
                if (!R(v0))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(a0, word(info));
                    R.s32(a1, 554);
                    R.s32(a2, 1428);
                    PES6_CALL(0x209540, 0xAC2DD8);
                    R.s32(v1, half(queuedAction));
                    R.s32(v0, 255);
                    if (R(v1) != R(v0))
                    {
                        delay(0xAC2DE8);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(applyQueuedAction, 0xAC2E0C);
                        PES6_BACK(0xAC19C4);
                    }
                    else
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, turnWithBall);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DF));
                        g.write<uint8_t>(player + countdown, R.u32(v0));
                        g.write<uint8_t>(player + actionClass, R.u32(v1));
                        delay(0xAC2E04);
                        setStep(0);
                        PES6_BACK(0xAC19C4);
                    }
                }
                return finishTick();
            }

            // 0xABB8E4
            Result finishTurnStep37()
            {
                if (!R(at))
                {
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xABB8F0);
                }
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABB8F8);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 2);
                    PES6_CALL(checkBallState, 0xABB90C);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(a0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(t1, 1);
                        R.s32(t0, -1);
                        R.s32(a1, 40);
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(v0, word(info));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        R.s32(a3, half(desiredTravel));
                        R.s32(t2, g.read<uint8_t>(R.u32(v0) + 0x2D));
                        R.s32(v0, R.u32(a2) << 4);
                        if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
                        R.s32(a2, R.u32(v0) - R.u32(a2));
                        R.s32(t0, R.u32(t1) << 10);
                        R.s32(v0, R.u32(v1) << 4);
                        R.s32(v1, R.u32(v0) - R.u32(v1));
                        R.s32(v0, R.u32(a2) << 3);
                        R.s32(a2, R.u32(v0) - R.u32(a2));
                        R.s32(v0, R.u32(v1) << 3);
                        R.s32(v0, R.u32(v0) - R.u32(v1));
                        R.s32(v1, R.u32(a2) << 8);
                        R.s32(v0, R.u32(v0) << 3);
                        R.s32(v1, R.u32(a0) + R.u32(v1));
                        R.s32(a2, R.u32(a3) + R.u32(t0));
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.u64(s3, R(a2) & 0xffff);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABB994);
                        R.s32(v1, byte(touchCounter));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a1) << 1);
                        R.u64(a0, R(s4));
                        R.s32(v0, R.u32(v0) + R.u32(a1));
                        R.s32(a1, R.u32(v0) + 6912);
                        R.s32(v0, R.u32(v1) << 1);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, R.u32(v0) << 7);
                        R.s32(s2, R.u32(v0) + R.u32(a1));
                        PES6_CALL(checkSidePlayers, 0xABB9C4);
                        R.s32(s2, R.u32(v0) + R.u32(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xABB9D0);
                        R.s32(v1, R.u32(s2) + 4096);
                        R.u64(a0, R(s4));
                        R.u64(a1, R(v1) & 0xffff);
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABB9E4);
                        R.u64(s2, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s3));
                        PES6_CALL(0xAA2C30, 0xABB9FC);
                        R.u64(a1, R(s3));
                        R.u64(a2, R(v0));
                        R.u64(a3, R(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xABBA10);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABBA24);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABBA2C);
                        R.s32(v0, 0x590000);
                        R.s32(a0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABBA8C);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -1536);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, ball());
                        R.s32(a1, R.u32(v1) - R.u32(a0));
                        R.s32(v1, 4);
                        R.u64(a0, R(s4));
                        g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(a1));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                        R.s32(v1, word(info));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(v0, R.u32(v0) - 2);
                        R.s32(a1, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0x9F4AC0, 0xABBAD8);
                        R.s32(a0, half(desiredTravel));
                        R.s32(a1, half(facing));
                        R.u64(s2, R(v0));
                        PES6_CALL(headingDistance, 0xABBAE8);
                        R.u64(v0, R(v0) & 0xffff);
                        divide(int32_t(R.u32(v0)), int32_t(R.u32(s2)));
                        R.u64(v1, c->lo);
                        R.s32(v0, 0x590000);
                        g.write<uint16_t>(player + turnStep, R.u32(v1));
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                    }
                }
                return slowDownForStep37();
            }

            // 0xABBB08
            Result slowDownForStep37()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return continueDribbleForStep37();
                if (!hasBall())
                {
                    delay(0xABBB20);
                    R.s32(v0, 3);
                    delay(0xAC2E1C);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABBB28);
                }
                R.u64(v0, R.s(s1) < 15);
                if (R(v0))
                {
                    delay(0xABBB2C);
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, 0x44800000);
                    c->f[1] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = g.read<float>(R.u32(v0));
                    c->f[0] = ps2::mul(c->f[1], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a0, R(s4));
                    PES6_CALL(slowDown, 0xAC2E50);
                    delay(0xAC2E58);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xABBB80);
                    return testActionChangeForStep37();
                }
                if (hasBall())
                {
                    delay(0xABBB40);
                    R.s32(v0, half(ballBearing));
                    delay(0xAC2E24);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0xABBB48);
                }
                R.s32(v1, word(info));
                R.s32(v0, 0x41A00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] < c->f[0]);
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xABBB5C);
                    R.s32(v0, word(speed));
                    R.s32(v0, R.u32(v0) + 192);
                    delay(0xAC2E30);
                    g.write<uint32_t>(player + speed, R.u32(v0));
                    PES6_BACK(0xABBB64);
                }
                R.s32(v0, byte(speedAdjustment));
                R.u64(a0, R(s4));
                R.s32(a1, word(state54));
                R.s32(v0, R.u32(v0) >> 1);
                R.s32(a2, R.u32(v0) + 16);
                PES6_CALL(0xAFB630, 0xABBB74);
                return continueDribbleForStep37();
            }

            // 0xABBB7C
            Result continueDribbleForStep37()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep37();
            }

            // 0xABBB80
            Result testActionChangeForStep37()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABBB80);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                if (!hasBall())
                    return atMotionStartForStep37();
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABBBAC);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep37();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep37();
                return checkAnimationForStep37();
            }

            // 0xABBBD4
            Result checkAnimationForStep37()
            {
                R.s32(a0, word(info));
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep37();
                R.s32(a1, 554);
                R.s32(a2, 1428);
                PES6_CALL(0x209540, 0xABBBF4);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xABBBFC);
                return finishTick();
            }

            // 0xABBC0C
            Result atMotionStartForStep37()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABBC0C);
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    R.s32(a1, 554);
                    R.s32(a2, 1428);
                    PES6_CALL(0x209540, 0xABBC24);
                    R.s32(v1, half(queuedAction));
                    R.s32(v0, 255);
                    if (R(v1) != R(v0))
                    {
                        delay(0xABBC34);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(applyQueuedAction, 0xAC2E60);
                        PES6_BACK(0xAC19C4);
                    }
                    else
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, turnWithBall);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DF));
                        g.write<uint8_t>(player + countdown, R.u32(v0));
                        g.write<uint8_t>(player + actionClass, R.u32(v1));
                        delay(0xABBC50);
                        setStep(0);
                    }
                }
                return finishTick();
            }

            // 0xABBC58
            Result brakeAndKickStep40()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8EF0, 0xABBC58);
                if (R(v0))
                    return finishTick();
                if (hasBall())
                {
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 10);
                    R.u64(v0, R.s(s1) < R.s(v0));
                    if (!R(v0))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABBCC4);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v1, word(info));
                        R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(a0, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0xA1FE80, 0xABBCF0);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(0xAB3B70, 0xABBD00);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep40();
            }

            // 0xABBD0C
            Result turnToDesiredTravelForStep40()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABBD10);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABBD18);
                if (!R(v0))
                    return checkCarrierForStep40();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABBD2C);
                if (!R(v0))
                    return checkCarrierForStep40();
                R.s32(a2, byte(team));
                R.s32(a0, 0x590000);
                R.s32(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(s3, half(brakingTurn));
                R.s32(a1, 40);
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABBD88);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, R.u32(a0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.s32(a0, R.u32(v0) + 512);
                R.s32(v1, R.u32(v1) + 19200);
                delay(0xABBDAC);
                R.s32(v0, int32_t(R.u32(v1)) >> 2);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 3);
                    R.s32(v0, int32_t(R.u32(v0)) >> 2);
                }
                R.s32(a2, R.u32(v0) + R.u32(a0));
                R.u64(a1, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2C30, 0xABBDC4);
                R.s32(a0, word(info));
                R.u64(s2, R(v0));
                R.s32(v0, 267);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 77);
                    if (R(v1) != R(v0))
                        return checkMotion76ForStep40();
                    delay(0xABBDE8);
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, 1);
                    R.s32(v0, -1);
                    R.s32(s2, R.u32(s2) - 3584);
                    if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                    R.s32(v0, R.u32(v1) << 1);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(v0, R.u32(v0) << 11);
                    R.u64(v0, R(v0) & 0xffff);
                    R.s32(v0, R.u32(s3) + R.u32(v0));
                    delay(0xABBE34);
                    R.u64(s3, R(v0) & 0xffff);
                    return continueDribbleForStep40();
                }
                delay(0xABBDDC);
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s2, R.u32(s2) - 3072);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 10);
                R.u64(v0, R(v0) & 0xffff);
                R.s32(v0, R.u32(s3) + R.u32(v0));
                R.u64(s3, R(v0) & 0xffff);
                return continueDribbleForStep40();
            }

            // 0xABBDF0
            Result checkMotion76ForStep40()
            {
                R.s32(v0, 76);
                if (R(v1) == R(v0))
                {
                    delay(0xABBDF4);
                    R.s32(s2, R.u32(s2) + 1536);
                    return continueDribbleForStep40();
                }
                R.s32(v0, 74);
                if (R(v1) == R(v0))
                {
                    delay(0xABBE00);
                    R.s32(s2, R.u32(s2) + 2048);
                    return continueDribbleForStep40();
                }
                delay(0xABBE08);
                R.u64(a0, R(s4));
                return checkSidePlayersForStep40();
            }

            // 0xABBE64
            Result continueDribbleForStep40()
            {
                R.u64(a0, R(s4));
                return checkSidePlayersForStep40();
            }

            // 0xABBE68
            Result checkSidePlayersForStep40()
            {
                PES6_CALL_NOP(checkSidePlayers, 0xABBE68);
                R.s32(v1, byte(touchCounter));
                R.u64(a0, R(s4));
                R.s32(v1, R.u32(v1) << 8);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(s2, R.u32(s2) + R.u32(v0));
                PES6_CALL(0xA98FD0, 0xABBE80);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                PES6_CALL(0xA99960, 0xABBE98);
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABBEA8);
                R.u64(a3, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s3));
                PES6_CALL(setBallMotion, 0xABBEC0);
                attachBall();
                PES6_CALL(updateCarrier, 0xABBED4);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABBEDC);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABBF38);
                R.s32(a1, ball());
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(v1, -1536);
                R.s32(a2, R.u32(v1) - R.u32(v0));
                R.s32(a0, 77);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a1) + 0x74, R.u32(a2));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26DE));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                g.write<uint8_t>(player + movementMode, 0);
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0) == R(a0))
                {
                    delay(0xABBF88);
                    R.s32(s3, half(brakingTurn));
                }
                g.write<uint16_t>(player + desiredTravel, R.u32(s3));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xABBF98);
                return checkCarrierForStep40();
            }

            // 0xABBFA0
            Result checkCarrierForStep40()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return sampleMovementForStep40();
            }

            // 0xABBFC8
            Result sampleMovementForStep40()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABBFC8);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABBFD4);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return checkRunSpeedForStep40();
                R.u64(at, R.s(s1) < 11);
                if (!R(at))
                {
                    R.u64(at, R.s(s6) < R.s(s1));
                    return checkAnimationForStep40();
                }
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                {
                    PES6_BACK(0xABC028);
                    return tryDribbleTransitionForStep40();
                }
                delay(0xAC2E80);
                R.u64(at, R.s(s6) < R.s(s1));
                PES6_BACK(0xABBFF8);
                return checkAnimationForStep40();
            }

            // 0xABBFF8
            Result checkAnimationForStep40()
            {
                if (R(at))
                    return tryDribbleTransitionForStep40();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(at, R.s(v0) < R.s(s1));
                if (!R(at))
                    return coarseDistanceForStep40();
                return tryDribbleTransitionForStep40();
            }

            // 0xABC028
            Result tryDribbleTransitionForStep40()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return coarseDistanceForStep40();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC038);
                if (R(v0))
                    return finishTick();
                return coarseDistanceForStep40();
            }

            // 0xABC048
            Result coarseDistanceForStep40()
            {
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABC04C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return tryDribbleTransitionForStep40_2();
                delay(0xABC05C);
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xAC2E8C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABC064);
                    return tryDribbleTransitionForStep40_2();
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xABC064);
                    return tryDribbleTransitionForStep40_2();
                }
                R.s32(a0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) - 6);
                R.u64(at, R.s(v0) < R.s(s1));
                if (!R(at))
                {
                    R.s32(a1, 554);
                    R.s32(a2, 9282);
                    PES6_CALL(0x209540, 0xAC2ED8);
                    R.s32(v0, half(facing));
                    R.u64(a0, R(s4));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_CALL(applyQueuedAction, 0xAC2EE8);
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                PES6_BACK(0xABC064);
                return tryDribbleTransitionForStep40_2();
            }

            // 0xABC064
            Result tryDribbleTransitionForStep40_2()
            {
                if (!hasBall())
                    return tryDribbleTransitionForStep40_3();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    return tryDribbleTransitionForStep40_3();
                R.u64(at, R.s(s1) < 7);
                if (!R(at))
                    return tryDribbleTransitionForStep40_3();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC094);
                if (R(v0))
                    return finishTick();
                return tryDribbleTransitionForStep40_3();
            }

            // 0xABC0A4
            Result tryDribbleTransitionForStep40_3()
            {
                if (!hasBall())
                    return atMotionStartForStep40();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    return atMotionStartForStep40();
                R.s32(v1, word(info));
                R.s32(v0, 267);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                    return atMotionStartForStep40();
                R.u64(at, R.s(s1) < 15);
                if (!R(at))
                    return atMotionStartForStep40();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC0E8);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep40();
            }

            // 0xABC0F8
            Result atMotionStartForStep40()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABC0F8);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xABC108);
                }
                return checkRunSpeedForStep40();
            }

            // 0xABC110
            Result checkRunSpeedForStep40()
            {
                R.u64(at, R.s(s1) < 31);
                if (!R(at))
                {
                    R.s32(a1, half(desiredTravel));
                    R.u64(a0, R(s4));
                    PES6_CALL(checkRunSpeed, 0xABC120);
                }
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABC128);
                return finishTick();
            }

            // 0xABC138
            Result steerFromInputStep48()
            {
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    R.s32(v0, word(aimBearing));
                    R.u64(at, R.s(v0) < 2048);
                    if (R(at))
                    {
                        R.s32(v0, R.u32(v0) + 256);
                        g.write<uint32_t>(player + aimBearing, R.u32(v0));
                        R.s32(v0, word(aimBearing));
                        R.u64(at, R.s(v0) < 1536);
                        if (R(at))
                        {
                            R.s32(v0, R.u32(v0) + 1536);
                            g.write<uint32_t>(player + aimBearing, R.u32(v0));
                        }
                    }
                }
                return checkAnimationForStep48();
            }

            // 0xABC174
            Result checkAnimationForStep48()
            {
                R.s32(v1, word(info));
                R.s32(v0, 71);
                R.s32(a0, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(a0) == R(v0))
                    return bearingBetweenForStep48_2();
                R.s32(v0, 137);
                if (R(a0) == R(v0))
                    return bearingBetweenForStep48_2();
                R.s32(v0, 64);
                if (R(a0) == R(v0))
                    return bearingBetweenForStep48_2();
                R.s32(v0, 68);
                if (R(a0) == R(v0))
                    return bearingBetweenForStep48_2();
                return bearingBetweenForStep48();
            }

            // 0xABC1AC
            Result bearingBetweenForStep48()
            {
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, R.u32(a0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 18);
                R.u64(v0, R.s(s1) < R.s(v0));
                delay(0xABC1C4);
                R.s32(s7, 1);
                if (!R(v0))
                {
                    R.s32(v0, 0x590000);
                    R.s32(v1, ball());
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                    c->f[13] = g.read<float>(player + posZ);
                    loadBearingTarget();
                    PES6_CALL(bearingBetween, 0xABC1EC);
                    g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    R.s32(v0, 0x590000);
                    R.s32(v1, word(info));
                    R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(a0, R.u32(v0) - R.u32(s1));
                    PES6_CALL(0xA1FE80, 0xABC218);
                    R.s32(a1, half(desiredTravel));
                    R.u64(a0, R(s4));
                    R.u64(a2, R(v0));
                    PES6_CALL(0xAB3B70, 0xABC228);
                    g.write<uint16_t>(player + turnStep, R.u32(v0));
                }
                return turnToDesiredTravelForStep48();
            }

            // 0xABC234
            Result turnToDesiredTravelForStep48()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABC238);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABC240);
                if (!R(v0))
                    return sampleMovementForStep48();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABC254);
                if (!R(v0))
                    return sampleMovementForStep48();
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xABC2AC);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a1, R.u32(a0) + 384);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(s2, half(desiredFacing));
                R.s32(v0, 84);
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(s3, R.u32(v1) + R.u32(a1));
                g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 137);
                    if (R(v1) == R(v0))
                        return mirrorTurnForStep48();
                    return coarseDistanceForStep48();
                }
                delay(0xABC308);
                R.s32(a2, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a1, 1);
                R.s32(v0, half(desiredTravel));
                R.u64(v1, R(a1));
                R.s32(a0, -1);
                if (R(a2)) SET_GPR_VEC(c, v1, g.reg128(a0));
                R.s32(v1, R.u32(v1) << 11);
                R.u64(v1, R(v1) & 0xffff);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                if (R(v0)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(v0, R.u32(a1) << 11);
                R.u64(v0, R(v0) & 0xffff);
                R.s32(v0, R.u32(s2) + R.u32(v0));
                R.u64(s2, R(v0) & 0xffff);
                return continueDribbleForStep48();
            }

            // 0xABC31C
            Result coarseDistanceForStep48()
            {
                R.s32(v0, 71);
                if (R(v1) == R(v0))
                    return mirrorTurnForStep48();
                R.s32(v0, 68);
                if (R(v1) == R(v0))
                {
                    delay(0xABC32C);
                    R.s32(v0, ball());
                    R.u64(a1, R(s2));
                    R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                    R.s32(s3, R.u32(s3) + 2048);
                    PES6_CALL(coarseDistance, 0xABC3A0);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 33);
                    if (!R(at))
                        return continueDribbleForStep48();
                    R.s32(v0, ball());
                    R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                    R.u64(v0, R.s(v1) < 4096);
                    if (R(v0))
                        return continueDribbleForStep48();
                    delay(0xABC3CC);
                    R.s32(v0, int32_t(R.u32(v1)) >> 5);
                    if (int32_t(R.u32(v1)) < 0)
                    {
                        R.s32(v0, R.u32(v1) + 31);
                        R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    }
                    R.s32(v0, R.u32(v0) + 256);
                    delay(0xABC3E0);
                    R.s32(s3, R.u32(s3) + R.u32(v0));
                    return continueDribbleForStep48();
                }
                R.s32(v0, 64);
                if (R(v1) != R(v0))
                {
                    delay(0xABC340);
                    R.u64(a2, R(s3));
                    return checkBallForStep48_2();
                }
                delay(0xABC338);
                R.s32(v0, ball());
                R.u64(a1, R(s2));
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(s3, R.u32(s3) + 1024);
                PES6_CALL(coarseDistance, 0xABC350);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return continueDribbleForStep48();
                return checkBallForStep48();
            }

            // 0xABC368
            Result checkBallForStep48()
            {
                R.s32(v0, ball());
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(v0, R.s(v1) < 4096);
                if (!R(v0))
                {
                    delay(0xABC37C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 5);
                    if (int32_t(R.u32(v1)) < 0)
                    {
                        R.s32(v0, R.u32(v1) + 31);
                        R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    }
                    R.s32(v0, R.u32(v0) + 256);
                    delay(0xABC390);
                    R.s32(s3, R.u32(s3) + R.u32(v0));
                }
                return continueDribbleForStep48();
            }

            // 0xABC3E8
            Result mirrorTurnForStep48()
            {
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(s3, R.u32(s3) - 3072);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 12);
                R.u64(v0, R(v0) & 0xffff);
                R.s32(v0, R.u32(s2) + R.u32(v0));
                delay(0xABC408);
                R.u64(s2, R(v0) & 0xffff);
                return continueDribbleForStep48();
            }

            // 0xABC450
            Result continueDribbleForStep48()
            {
                R.u64(a2, R(s3));
                return checkBallForStep48_2();
            }

            // 0xABC454
            Result checkBallForStep48_2()
            {
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                PES6_CALL(0xAA2C30, 0xABC458);
                R.u64(s3, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(checkSidePlayers, 0xABC464);
                R.s32(v1, R.u32(s3) + R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(v0, byte(touchCounter));
                R.s32(v0, R.u32(v0) << 8);
                R.s32(s3, R.u32(v1) + R.u32(v0));
                PES6_CALL(0xA99960, 0xABC47C);
                R.u64(a1, R(s3) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABC48C);
                delay(0xABC494);
                R.u64(s3, R(v0));
                if (!R(s7))
                {
                    R.s32(v1, ball());
                    R.s32(v0, 0xC2800000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                    R.compare(c->f[1] < c->f[0]);
                    if ((c->fcr31 & 0x800000))
                    {
                        R.s32(v0, 0x41000000);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        c->f[0] = g.fdiv(c->f[1], c->f[0]);
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                        R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                    }
                }
                return checkBallForStep48_3();
            }

            // 0xABC4D0
            Result checkBallForStep48_3()
            {
                R.s32(v0, 0x590000);
                R.s32(v1, 1);
                delay(0xABC4D8);
                R.s32(s5, g.read<uint32_t>(R.u32(v0) + 0x2260));
                if (R(s7) != R(v1))
                    return coarseDistanceForStep48_3();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x1E70);
                c->f[2] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(v0, 0x41800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.compare(c->f[2] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return coarseDistanceForStep48_3();
                c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                R.s32(v0, 0x453C0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(c->f[1] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return coarseDistanceForStep48_3();
                c->f[2] = ps2::neg(c->f[1]);
                R.s32(v0, 0x433C0000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(a1, -24);
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.s32(v0, 0x40E00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::mul(c->f[0], c->f[1]);
                R.s32(v0, 0x41200000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(0xA1FE80, 0xABC568);
                R.u64(s3, R(v0));
                return setBallMotionForStep48();
            }

            // 0xABC574
            Result setBallMotionForStep48()
            {
                R.u64(a1, R(s2));
                R.u64(a2, R(s5));
                R.u64(a3, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xABC580);
                attachBall();
                PES6_CALL(updateCarrier, 0xABC594);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABC59C);
                R.s32(v0, ball());
                R.s32(v1, 4);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(v0, ball());
                delay(0xABC5B8);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                if (!R(s7))
                {
                    loadSkill(0x72, 40);
                    PES6_CALL(scaleAttribute, 0xABC634);
                    R.s32(a0, R.u32(v0) << 3);
                    R.s32(v1, -1536);
                    R.s32(a0, R.u32(a0) - R.u32(v0));
                    R.s32(v0, ball());
                    R.s32(v1, R.u32(v1) - R.u32(a0));
                    g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                }
                else
                {
                    R.s32(a0, 1024);
                    PES6_CALL(randomRange, 0xABC5C0);
                    R.s32(v1, -3072);
                    R.s32(v0, R.u32(v1) - R.u32(v0));
                    delay(0xABC5D0);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (int32_t(R.u32(v0)) < 0)
                    {
                        R.s32(v0, R.u32(v0) + 1);
                        R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    }
                    R.s32(v0, ball());
                    delay(0xABC5E4);
                    g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                }
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26DE));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                g.write<uint8_t>(player + movementMode, 0);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xABC67C);
                return sampleMovementForStep48();
            }

            // 0xABC684
            Result sampleMovementForStep48()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        delay(0xABC69C);
                        R.s32(v0, 3);
                        delay(0xAC3080);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABC6A4);
                    }
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABC6A4);
                    return continueDribbleForStep48_2();
                }
                delay(0xABC688);
                R.s32(v0, word(info));
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                PES6_CALL(usesImmediateMotionSpeed, 0xAC3088);
                if (!R(v0))
                {
                    PES6_BACK(0xABC6AC);
                    return continueDribbleForStep48_2();
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAC3098);
                delay(0xAC30A0);
                R.u64(a0, R(s4));
                PES6_BACK(0xABC6B0);
                return testActionChangeForStep48();
            }

            // 0xABC6AC
            Result continueDribbleForStep48_2()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep48();
            }

            // 0xABC6B0
            Result testActionChangeForStep48()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABC6B0);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return checkRunSpeedForStep48();
                R.u64(at, R.s(s1) < 11);
                if (!R(at))
                {
                    R.u64(at, R.s(s6) < R.s(s1));
                    return checkAnimationForStep48_2();
                }
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                {
                    PES6_BACK(0xABC704);
                    return tryDribbleTransitionForStep48();
                }
                delay(0xAC30B8);
                R.u64(at, R.s(s6) < R.s(s1));
                PES6_BACK(0xABC6D4);
                return checkAnimationForStep48_2();
            }

            // 0xABC6D4
            Result checkAnimationForStep48_2()
            {
                if (R(at))
                    return tryDribbleTransitionForStep48();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(at, R.s(v0) < R.s(s1));
                if (!R(at))
                    return tryDribbleTransitionForStep48_2();
                return tryDribbleTransitionForStep48();
            }

            // 0xABC704
            Result tryDribbleTransitionForStep48()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return tryDribbleTransitionForStep48_2();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC714);
                if (R(v0))
                    return finishTick();
                return tryDribbleTransitionForStep48_2();
            }

            // 0xABC724
            Result tryDribbleTransitionForStep48_2()
            {
                if (!hasBall())
                    return coarseDistanceForStep48_2();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    return coarseDistanceForStep48_2();
                R.s32(v1, word(info));
                R.s32(v0, 137);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                    return coarseDistanceForStep48_2();
                R.u64(at, R.s(s1) < 15);
                if (!R(at))
                    return coarseDistanceForStep48_2();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC768);
                if (R(v0))
                    return finishTick();
                return coarseDistanceForStep48_2();
            }

            // 0xABC778
            Result coarseDistanceForStep48_2()
            {
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xABC780);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return tryDribbleTransitionForStep48_3();
                delay(0xABC790);
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                PES6_CALL(coarseDistance, 0xAC30C0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABC798);
                    return tryDribbleTransitionForStep48_3();
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xABC798);
                    return tryDribbleTransitionForStep48_3();
                }
                R.u64(at, R.s(s1) < 7);
                if (R(at))
                {
                    R.s32(a0, word(info));
                    R.s32(a1, 554);
                    R.s32(a2, 4000);
                    PES6_CALL(0x209540, 0xAC30FC);
                    R.s32(v0, half(facing));
                    R.u64(a0, R(s4));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_CALL(applyQueuedAction, 0xAC310C);
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                PES6_BACK(0xABC798);
                return tryDribbleTransitionForStep48_3();
            }

            // 0xABC798
            Result tryDribbleTransitionForStep48_3()
            {
                if (!hasBall())
                    return checkCarrierForStep48();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x200);
                if (!R(v0))
                    return checkCarrierForStep48();
                R.s32(v1, word(info));
                R.s32(v0, 0x40C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return checkCarrierForStep48();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABC7D8);
                if (R(v0))
                    return finishTick();
                return checkCarrierForStep48();
            }

            // 0xABC7E8
            Result checkCarrierForStep48()
            {
                if (hasBall())
                    return atMotionStartForStep48();
                R.s32(v1, word(info));
                R.s32(v0, 0x41C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] < c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return atMotionStartForStep48();
                R.u64(a0, R(s4));
                R.s32(a1, 20);
                PES6_CALL(0xAB5BC0, 0xABC81C);
                return finishTick();
            }

            // 0xABC82C
            Result checkRunSpeedForStep48()
            {
                if (R(s7))
                {
                    if (hasBall())
                    {
                        R.s32(v1, word(info));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(v0, R.u32(v0) - 14);
                        R.u64(v0, R.s(s1) < R.s(v0));
                        if (!R(v0))
                        {
                            R.s32(a1, half(facing));
                            R.u64(a0, R(s4));
                            PES6_CALL(checkRunSpeed, 0xABC874);
                        }
                    }
                }
                return startKickForStep48();
            }

            // 0xABC87C
            Result startKickForStep48()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABC87C);
                return finishTick();
            }

            // 0xAC2EF8
            Result bearingBetweenForStep48_2()
            {
                R.s32(v0, 0x590000);
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                delay(0xAC2F04);
                R.u64(s7, 0);
                if (R(v1) == R(v0))
                {
                    R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.u64(v0, R(a0) & 0xffff);
                    R.s32(v0, R.u32(v0) << 2);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 14);
                    R.u64(v0, R.s(s1) < R.s(v0));
                    if (!R(v0))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xAC2F50);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v1, word(info));
                        R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(a0, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0xA1FE80, 0xAC2F7C);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(0xAB3B70, 0xAC2F8C);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return updateTravelForStep48();
            }

            // 0xAC2F98
            Result updateTravelForStep48()
            {
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8EF0, 0xAC2F9C);
                if (!R(v0))
                {
                    PES6_BACK(0xABC234);
                    return turnToDesiredTravelForStep48();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC2FB4
            Result coarseDistanceForStep48_3()
            {
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0xAC2FBC);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 49);
                if (R(at))
                {
                    R.s32(v0, 0x590000);
                    R.s32(v1, ball());
                    c->f[1] = g.read<float>(R.u32(v0) + 0x1E70);
                    c->f[2] = g.read<float>(R.u32(v1) + 0x7FC);
                    R.s32(v0, 0x41800000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    R.compare(c->f[2] <= c->f[0]);
                    if ((c->fcr31 & 0x800000))
                    {
                        c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                        R.s32(v0, 0x453C0000);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        R.compare(c->f[1] <= c->f[0]);
                        if (!(c->fcr31 & 0x800000))
                        {
                            R.s32(a0, R.u32(s3) + 16);
                            R.s32(a1, 24);
                            R.s32(s5, R.u32(s5) + 1536);
                            PES6_CALL(minSigned, 0xAC3024);
                            delay(0xAC302C);
                            R.u64(s3, R(v0));
                        }
                    }
                }
                return resumeMovementForStep48_2();
            }

            // 0xAC3048
            Result resumeMovementForStep48()
            {
                R.s32(v1, R.u32(s3) - 16);
                R.s32(v0, R.u32(v1) << 1);
                R.s32(s3, 16);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(v0) << 2);
                delay(0xAC3064);
                R.s32(s5, R.u32(s5) + R.u32(v0));
                PES6_BACK(0xABC574);
                return setBallMotionForStep48();
            }

            // 0xAC306C
            Result resumeMovementForStep48_2()
            {
                R.u64(at, R.s(s3) < 24);
                if (!R(at))
                {
                    PES6_BACK(0xAC3048);
                    return resumeMovementForStep48();
                }
                delay(0xAC3078);
                R.u64(at, R.s(s3) < 17);
                PES6_BACK(0xAC3034);
                if (R(at))
                {
                    PES6_BACK(0xABC574);
                    return setBallMotionForStep48();
                }
                R.u64(at, R.s(s5) < 4608);
                if (R(at))
                    return resumeMovementForStep48();
                PES6_BACK(0xABC574);
                return setBallMotionForStep48();
            }

            // 0xAC311C
            Result atMotionStartForStep48()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC311C);
                if (!R(v0))
                {
                    PES6_BACK(0xABC82C);
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC312C);
                    PES6_BACK(0xABC82C);
                }
                return checkRunSpeedForStep48();
            }

            // 0xABC88C
            Result steerAndTouchStep50()
            {
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                {
                    R.s32(v0, word(aimBearing));
                    R.u64(at, R.s(v0) < 2048);
                    if (R(at))
                    {
                        R.s32(v0, R.u32(v0) + 256);
                        g.write<uint32_t>(player + aimBearing, R.u32(v0));
                        R.s32(v0, word(aimBearing));
                        R.u64(at, R.s(v0) < 1536);
                        if (R(at))
                        {
                            R.s32(v0, R.u32(v0) + 1536);
                            g.write<uint32_t>(player + aimBearing, R.u32(v0));
                        }
                    }
                }
                return turnToDesiredTravelForStep50();
            }

            // 0xABC8C8
            Result turnToDesiredTravelForStep50()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABC8CC);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABC8D4);
                if (!R(v0))
                    return checkCarrierForStep50();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABC8E8);
                if (!R(v0))
                    return checkCarrierForStep50();
                R.s32(a0, word(info));
                R.s32(v0, 32);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                delay(0xABC904);
                R.u64(s5, 0);
                if (R(v1) == R(v0))
                {
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    return checkFacingForStep50();
                }
                R.s32(v0, 82);
                if (R(v1) != R(v0))
                    return updateTravelForStep50();
                delay(0xABC910);
                R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, -1);
                R.s32(v0, half(facing));
                R.s32(a2, 2048);
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 13);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                delay(0xABCA20);
                R.u64(s2, R(v0) & 0xffff);
                return checkTouchForStep50();
            }

            // 0xABC918
            Result updateTravelForStep50()
            {
                R.s32(v0, 81);
                if (R(v1) == R(v0))
                {
                    delay(0xABC91C);
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, -1);
                    R.s32(v0, half(facing));
                    R.s32(a2, 2048);
                    R.s32(a0, 1);
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    R.s32(v1, R.u32(a0) << 13);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    delay(0xABC9FC);
                    R.u64(s2, R(v0) & 0xffff);
                    return checkTouchForStep50();
                }
                R.s32(v0, 31);
                if (R(v1) == R(v0))
                {
                    delay(0xABC928);
                    R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(a1, 1);
                    R.s32(v1, half(facing));
                    R.s32(a2, 3072);
                    R.s32(v0, half(desiredFacing));
                    R.s32(a0, -1);
                    if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(a0));
                    R.s32(a0, R.u32(a1) << 12);
                    g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    delay(0xABC9D8);
                    R.u64(s2, R(v1) & 0xffff);
                    return checkTouchForStep50();
                }
                R.s32(v0, 564);
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 75);
                    if (R(v1) != R(v0))
                    {
                        delay(0xABC948);
                        R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                        return checkFacingForStep50();
                    }
                    delay(0xABC940);
                    R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(a1, 1);
                    R.s32(v1, half(facing));
                    R.s32(a2, 1536);
                    R.s32(v0, half(desiredFacing));
                    R.s32(a0, -1);
                    if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(a0));
                    R.s32(a0, R.u32(a1) << 14);
                    g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    delay(0xABC974);
                    R.u64(s2, R(v1) & 0xffff);
                    return checkTouchForStep50();
                }
                delay(0xABC934);
                R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a1, 1);
                R.s32(v1, half(facing));
                R.s32(a2, 2048);
                R.s32(v0, half(desiredFacing));
                R.s32(s5, 4);
                R.s32(a0, -1);
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(a0));
                R.s32(a0, R.u32(a1) << 3);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a0, R.u32(a0) - R.u32(a1));
                R.s32(v0, R.u32(a0) << 11);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                delay(0xABC9AC);
                R.u64(s2, R(v0) & 0xffff);
                return checkTouchForStep50();
            }

            // 0xABCA2C
            Result checkFacingForStep50()
            {
                R.s32(v1, -1);
                R.s32(v0, half(facing));
                R.s32(a2, 2048);
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 13);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(s2, R(v0) & 0xffff);
                return checkTouchForStep50();
            }

            // 0xABCA4C
            Result checkTouchForStep50()
            {
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                PES6_CALL(0xAA2C30, 0xABCA50);
                R.u64(s3, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(checkSidePlayers, 0xABCA5C);
                R.s32(v1, R.u32(s3) + R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(v0, byte(touchCounter));
                R.s32(v0, R.u32(v0) << 8);
                R.s32(s3, R.u32(v1) + R.u32(v0));
                PES6_CALL(0xA99960, 0xABCA74);
                R.s32(a2, R.u32(s5) + R.u32(v0));
                if (int32_t(R.u32(a2)) > 0)
                {
                    R.s32(v1, R.u32(a2) << 1);
                    R.s32(v0, int32_t(R.u32(s3)) >> 1);
                    R.s32(v1, R.u32(v1) + R.u32(a2));
                    R.s32(v1, R.u32(v1) << 4);
                    R.s32(v1, R.u32(v1) - R.u32(a2));
                    delay(0xABCA9C);
                    R.s32(v1, R.u32(v1) << 2);
                    if (int32_t(R.u32(s3)) < 0)
                    {
                        R.s32(v0, R.u32(s3) + 1);
                        R.s32(v0, int32_t(R.u32(v0)) >> 1);
                    }
                    R.u64(at, R.s(v1) < R.s(v0));
                    if (R(at))
                    {
                        R.s32(s3, R.u32(s3) - R.u32(v1));
                    }
                }
                return checkBallHeightForStep50();
            }

            // 0xABCABC
            Result checkBallHeightForStep50()
            {
                R.u64(a1, R(s3) & 0xffff);
                R.u64(a0, R(s4));
                PES6_CALL(checkBallHeight, 0xABCAC0);
                R.u64(a3, R(v0));
                R.u64(a1, R(s2));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xABCAD8);
                attachBall();
                PES6_CALL(updateCarrier, 0xABCAEC);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABCAF4);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 1024);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                PES6_CALL(randomRange, 0xABCB14);
                R.s32(v1, ball());
                R.s32(a0, -3072);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a1));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                g.write<uint8_t>(player + movementMode, 0);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xABCB3C);
                return checkCarrierForStep50();
            }

            // 0xABCB44
            Result checkCarrierForStep50()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return sampleMovementForStep50();
            }

            // 0xABCB6C
            Result sampleMovementForStep50()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABCB6C);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABCB78);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return checkDribbleMotionForStep50();
                if (!hasBall())
                    return tryDribbleTransitionForStep50();
                delay(0xABCB98);
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                PES6_CALL(coarseDistance, 0xAC313C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABCBA0);
                    return tryDribbleTransitionForStep50();
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkFacingForStep50_2();
                PES6_BACK(0xABCBA0);
                return tryDribbleTransitionForStep50();
            }

            // 0xABCBA0
            Result tryDribbleTransitionForStep50()
            {
                if (!hasBall())
                    return checkCarrierForStep50_2();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                {
                    PES6_BACK(0xABCBB4);
                    return checkCarrierForStep50_2();
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xABCBB4);
                    return checkCarrierForStep50_2();
                }
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 6);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(tryDribbleTransition, 0xAC31EC);
                    if (R(v0))
                    {
                        PES6_BACK(0xAC19C4);
                        return finishTick();
                    }
                    PES6_BACK(0xABCBB4);
                    return checkCarrierForStep50_2();
                }
                PES6_BACK(0xABCBB4);
                return checkCarrierForStep50_2();
            }

            // 0xABCBB4
            Result checkCarrierForStep50_2()
            {
                if (hasBall())
                    return atMotionStartForStep50();
                R.s32(v1, word(info));
                R.s32(v0, 0x41C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] < c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return atMotionStartForStep50();
                R.u64(a0, R(s4));
                R.s32(a1, 20);
                PES6_CALL(0xAB5BC0, 0xABCBE8);
                return finishTick();
            }

            // 0xAC3164
            Result checkFacingForStep50_2()
            {
                R.s32(a0, word(info));
                R.s32(v0, 0x40C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xABCBA0);
                    return tryDribbleTransitionForStep50();
                }
                R.s32(a1, 554);
                R.s32(a2, 4000);
                PES6_CALL(0x209540, 0xAC3184);
                R.s32(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_CALL(applyQueuedAction, 0xAC3194);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC3204
            Result atMotionStartForStep50()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC3204);
                if (R(v0))
                    return checkQueueForStep50();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return checkDribbleMotionForStep50();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return checkDribbleMotionForStep50();
                return checkQueueForStep50();
            }

            // 0xAC3240
            Result checkQueueForStep50()
            {
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAC3240);
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (!R(v0))
                {
                    delay(0xAC3250);
                    g.write<uint32_t>(player + speed, 0);
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                {
                    delay(0xAC3260);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC3274);
                }
                else
                {
                    g.write<uint8_t>(player + actionClass, controlBall);
                    delay(0xAC326C);
                    setStep(0);
                }
                return checkDribbleMotionForStep50();
            }

            // 0xAC327C
            Result checkDribbleMotionForStep50()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xAC327C);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC3284);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABCBF8
            Result checkPossessionStep57()
            {
                if (hasBall())
                {
                    R.u64(v0, R.s(s1) < 25);
                    if (!R(v0))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABCC38);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v0, 0x44000000);
                        c->f[2] = std::bit_cast<float>(R.u32(v0));
                        R.s32(v0, 0x4F000000);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        c->f[1] = g.read<float>(R.u32(v1));
                        c->f[1] = ps2::mul(c->f[2], c->f[1]);
                        R.compare(c->f[0] <= c->f[1]);
                        if ((c->fcr31 & 0x800000))
                        {
                            delay(0xABCC64);
                            c->f[0] = ps2::sub(c->f[1], c->f[0]);
                            R.s32(v0, 0x80000000);
                            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                            R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                            R.u64(v1, R(v1) | R(v0));
                            R.u64(v1, R(v1) & 0xffff);
                        }
                        else
                        {
                            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                            R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                            delay(0xABCC74);
                            R.u64(v1, R(v1) & 0xffff);
                        }
                        g.write<uint16_t>(player + turnStep, R.u32(v1));
                    }
                }
                return turnToDesiredTravelForStep57();
            }

            // 0xABCC98
            Result turnToDesiredTravelForStep57()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABCC9C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABCCA4);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABCCB8);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(a3, 1);
                        R.s32(a2, -1);
                        R.u64(a0, R(s4));
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(v0, word(info));
                        R.s32(v1, byte(touchCounter));
                        R.s32(a1, half(desiredTravel));
                        R.s32(t0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                        R.s32(v0, R.u32(v1) << 2);
                        if (R(t0)) SET_GPR_VEC(c, a3, g.reg128(a2));
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, R.u32(v0) << 6);
                        R.s32(s3, R.u32(v0) + 5120);
                        R.s32(v0, R.u32(a3) << 10);
                        R.s32(v0, R.u32(a1) + R.u32(v0));
                        R.u64(s2, R(v0) & 0xffff);
                        PES6_CALL(checkSidePlayers, 0xABCD0C);
                        R.s32(a2, R.u32(s3) + R.u32(v0));
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s2));
                        PES6_CALL(0xAA2C30, 0xABCD1C);
                        R.u64(s3, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xABCD28);
                        R.u64(a1, R(s3) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABCD38);
                        R.u64(a3, R(v0));
                        R.u64(a1, R(s2));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xABCD50);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABCD64);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABCD6C);
                        R.s32(v1, ball());
                        R.s32(a2, 4);
                        R.s32(a0, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a2));
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABCDD8);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -2048);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, ball());
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xABCDFC);
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                    }
                }
                return sampleMovementForStep57();
            }

            // 0xABCE0C
            Result sampleMovementForStep57()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABCE18);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return testActionChangeForStep57();
            }

            // 0xABCE3C
            Result testActionChangeForStep57()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABCE40);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep57();
                if (!hasBall())
                    return atMotionStartForStep57();
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABCE6C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep57();
                R.s32(v0, byte(controlMode));
                if (R(v0))
                    return atMotionStartForStep57();
                return applyQueuedActionForStep57();
            }

            // 0xABCE90
            Result applyQueuedActionForStep57()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep57();
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.compare(c->f[2] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep57();
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xABCED0);
                return finishTick();
            }

            // 0xABCEE0
            Result atMotionStartForStep57()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABCEE0);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xABCEF0);
                }
                return startKickForStep57();
            }

            // 0xABCEF8
            Result startKickForStep57()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABCEF8);
                return finishTick();
            }

            // 0xABCF08
            Result lateTouchStep64()
            {
                if (!R(v0))
                {
                    if (hasBall())
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        loadTravelTarget();
                        PES6_CALL(angleTo, 0xABCF40);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xABCF50);
                    }
                }
                return checkCarrierForStep64();
            }

            // 0xABCF58
            Result checkCarrierForStep64()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep64();
            }

            // 0xABCF80
            Result turnToDesiredTravelForStep64()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABCF84);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABCF8C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABCF94);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABCFA8);
                    if (R(v0))
                    {
                        R.s32(s2, half(brakingTurn));
                        R.s32(v0, 54);
                        g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                        R.s32(v1, word(info));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        if (R(v1) != R(v0))
                        {
                            delay(0xABCFCC);
                            R.s32(v0, word(aimBearing));
                            R.s32(s3, R.u32(v0) + 1024);
                        }
                        else
                        {
                            R.s32(v0, word(aimBearing));
                            delay(0xABCFD8);
                            R.s32(s3, R.u32(v0) + 1536);
                        }
                        R.s32(v0, ball());
                        R.u64(a0, R(s4));
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        PES6_CALL(0xA99960, 0xABCFF0);
                        R.u64(a1, R(s3) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABD000);
                        R.u64(s3, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s2));
                        PES6_CALL(0xAA2C30, 0xABD018);
                        R.u64(a2, R(v0));
                        R.u64(a3, R(s3));
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s2));
                        PES6_CALL(setBallMotion, 0xABD02C);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABD040);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABD048);
                        loadSkill(0x72, 40);
                        PES6_CALL(scaleAttribute, 0xABD098);
                        R.s32(a3, ball());
                        R.s32(v1, R.u32(v0) << 3);
                        R.s32(v1, R.u32(v1) - R.u32(v0));
                        R.s32(t0, 4);
                        R.s32(v0, -1536);
                        R.s32(a2, 0x590000);
                        R.s32(t1, R.u32(v0) - R.u32(v1));
                        R.u64(a1, R(s2));
                        R.s32(v1, 0x590000);
                        R.s32(v0, 0x590000);
                        R.u64(a0, R(s4));
                        g.write<uint32_t>(R.u32(a3) + 0x74, R.u32(t1));
                        R.s32(a3, ball());
                        g.write<uint8_t>(R.u32(a3) + 0x62, R.u32(t0));
                        R.s32(a3, g.read<uint8_t>(R.u32(a2) + 0x26EC));
                        R.s32(a2, ball());
                        g.write<uint8_t>(R.u32(a2) + 0x65, R.u32(a3));
                        R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                        R.s32(v1, 0u - R.u32(v1));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        PES6_CALL(steerMotion, 0xABD0F8);
                    }
                }
                return testActionChangeForStep64();
            }

            // 0xABD100
            Result testActionChangeForStep64()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABD104);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return checkDribbleMotionForStep64();
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABD118);
                if (R(v0))
                    return finishTick();
                if (hasBall())
                    return atMotionStartForStep64();
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                delay(0xABD148);
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                    return checkFacingForStep64();
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xABD154);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                return checkFacingForStep64();
            }

            // 0xABD178
            Result checkFacingForStep64()
            {
                R.compare(c->f[1] < c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(v0, R.u32(s0) + 8);
                    R.u64(at, R.s(v0) < R.s(s1));
                    if (R(at))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(0xAB30C0, 0xABD194);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        R.u64(a1, 0);
                        R.s32(a0, word(info));
                        R.u64(a2, 0);
                        PES6_CALL(setMotion, 0xABD1A8);
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, 0x44800000);
                        c->f[1] = std::bit_cast<float>(R.u32(v1));
                        c->f[0] = g.read<float>(R.u32(v0));
                        c->f[0] = ps2::mul(c->f[1], c->f[0]);
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                        R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                        R.u64(a0, R(s4));
                        PES6_CALL(slowDown, 0xABD1CC);
                        R.s32(a0, word(info));
                        R.s32(a1, 4);
                        PES6_CALL(0x207390, 0xABD1D8);
                        g.write<uint8_t>(player + actionClass, controlBall);
                        setStep(0);
                    }
                }
                return atMotionStartForStep64();
            }

            // 0xABD1E8
            Result atMotionStartForStep64()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABD1E8);
                if (R(v0))
                    return prepareKickMotionForStep64();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return checkDribbleMotionForStep64();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                    return prepareKickMotionForStep64();
                return checkDribbleMotionForStep64();
            }

            // 0xABD224
            Result checkDribbleMotionForStep64()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xABD224);
                return finishTick();
            }

            // 0xAC3294
            Result prepareKickMotionForStep64()
            {
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xAC3294);
                PES6_BACK(0xABD224);
                return checkDribbleMotionForStep64();
            }

            // 0xABD234
            Result turnIntoKickStep68()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABD234);
                if (R(s1))
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    if (R(at))
                    {
                        if (!hasBall())
                        {
                            R.s32(v0, 3);
                            g.write<uint8_t>(player + movementMode, R.u32(v0));
                        }
                    }
                }
                return checkDribbleMotionForStep68();
            }

            // 0xABD26C
            Result checkDribbleMotionForStep68()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xABD26C);
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8AA0, 0xABD274);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABD27C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABD284);
                if (!R(v0))
                    return testActionChangeForStep68();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABD298);
                if (!R(v0))
                    return testActionChangeForStep68();
                R.s32(v1, 0x41800000);
                R.s32(a0, word(aimBearing));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.s32(s0, half(brakingTurn));
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                g.write(R.u32(v1) + 0x14, c->f[1]);
                c->f[1] = g.read<float>(R.u32(v0) + 0x1E70);
                R.s32(v0, ball());
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[1] = g.read<float>(R.u32(v0) + 0x7FC);
                R.compare(c->f[1] < c->f[0]);
                delay(0xABD2DC);
                R.s32(s2, R.u32(a0) + 1536);
                if (!(c->fcr31 & 0x800000))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(0xA99960, 0xABD31C);
                    return checkBallHeightForStep68();
                }
                R.s32(a0, 4);
                PES6_CALL(randomRange, 0xABD2E4);
                R.s32(v0, R.u32(v0) + 6);
                R.s32(v1, R.u32(v0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                R.s32(a0, R.u32(v1) << 2);
                delay(0xABD304);
                R.s32(v1, int32_t(R.u32(a0)) >> 3);
                if (int32_t(R.u32(a0)) >= 0)
                    return continueDribbleForStep68();
                R.s32(v1, R.u32(a0) + 7);
                R.s32(v1, int32_t(R.u32(v1)) >> 3);
                return continueDribbleForStep68();
            }

            // 0xABD314
            Result continueDribbleForStep68()
            {
                delay(0xABD314);
                R.s32(s2, R.u32(s2) - R.u32(v1));
                return checkBallHeightForStep68();
            }

            // 0xABD324
            Result checkBallHeightForStep68()
            {
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABD32C);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s0));
                PES6_CALL(0xAA2C30, 0xABD344);
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                PES6_CALL(setBallMotion, 0xABD358);
                attachBall();
                PES6_CALL(updateCarrier, 0xABD36C);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABD374);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xABD37C);
                R.s32(a3, ball());
                R.s32(v1, -3072);
                R.s32(t1, R.u32(v1) - R.u32(v0));
                R.s32(t0, 4);
                R.s32(a2, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                g.write<uint32_t>(R.u32(a3) + 0x74, R.u32(t1));
                R.s32(a3, ball());
                g.write<uint8_t>(R.u32(a3) + 0x62, R.u32(t0));
                R.s32(a3, g.read<uint8_t>(R.u32(a2) + 0x26EC));
                R.s32(a2, ball());
                g.write<uint8_t>(R.u32(a2) + 0x65, R.u32(a3));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26DE));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                g.write<uint16_t>(player + desiredTravel, R.u32(s0));
                PES6_CALL(steerMotion, 0xABD3D8);
                return testActionChangeForStep68();
            }

            // 0xABD3E0
            Result testActionChangeForStep68()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABD3E4);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABD3F8);
                    if (R(v0))
                    {
                        delay(0xABD400);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(prepareKickMotion, 0xAC32A4);
                        delay(0xAC32AC);
                        R.u64(v0, R.s(s1) < 32);
                        PES6_BACK(0xABD40C);
                    }
                    else
                    {
                        R.u64(v0, R.s(s1) < 32);
                    }
                    if (!R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(0xAA32C0, 0xABD414);
                        R.s32(at, 0x40000);
                        R.u64(at, R(at) | 0x1);
                        R.u64(at, R.s(v0) < R.s(at));
                        if (R(at))
                        {
                            R.u64(a0, R(s4));
                            PES6_CALL(tryDribbleTransition, 0xABD430);
                        }
                    }
                }
                return startKickForStep68();
            }

            // 0xABD438
            Result startKickForStep68()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABD438);
                return finishTick();
            }

            // 0xABD448
            Result turnAndQueueStep69()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABD448);
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(checkDribbleMotion, 0xABD45C);
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABD464);
                    if (!hasBall())
                    {
                        delay(0xABD478);
                        R.s32(v0, 3);
                        delay(0xAC32B4);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABD480);
                    }
                    if (hasBall())
                    {
                        R.s32(v1, word(info));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(v0, R.u32(v0) - 16);
                        R.u64(at, R.s(v0) < R.s(s1));
                        if (R(at))
                        {
                            R.s32(a0, 16);
                            PES6_CALL(0x2AE670, 0xABD4BC);
                            R.s32(v1, R.u32(v0) << 2);
                            R.s32(v0, ball());
                            R.s32(v0, R.u32(v1) + R.u32(v0));
                            c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                            c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                            R.u64(a0, R(s4));
                            PES6_CALL(angleTo, 0xABD4D8);
                            g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        }
                    }
                }
                return testMotionFrameForStep69();
            }

            // 0xABD4E4
            Result testMotionFrameForStep69()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABD4E4);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABD4F8);
                    if (R(v0))
                    {
                        R.s32(t2, word(info));
                        R.s32(t1, 1);
                        R.s32(a3, half(brakingTurn));
                        R.s32(t0, -1);
                        R.s32(v0, ball());
                        R.s32(v1, 0xC1E00000);
                        R.u64(a0, R(s4));
                        R.s32(a1, 3584);
                        R.u64(a2, 0);
                        R.s32(t2, g.read<uint8_t>(R.u32(t2) + 0x2D));
                        if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
                        g.write<uint32_t>(R.u32(v0) + 0x14, R.u32(v1));
                        R.s32(v0, R.u32(t1) << 11);
                        R.s32(v0, R.u32(a3) + R.u32(v0));
                        R.u64(s2, R(v0) & 0xffff);
                        PES6_CALL(checkBallHeight, 0xABD540);
                        R.u64(s0, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s2));
                        PES6_CALL(0xAA2C30, 0xABD558);
                        R.u64(a1, R(s2));
                        R.u64(a2, R(v0));
                        R.u64(a3, R(s0));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xABD56C);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABD580);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABD588);
                        loadSkill(0x72, 40);
                        PES6_CALL(scaleAttribute, 0xABD5D8);
                        R.s32(a2, ball());
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v0, R.u32(a0) - R.u32(v0));
                        R.s32(v1, -2048);
                        R.s32(t0, R.u32(v1) - R.u32(v0));
                        R.s32(a3, 4);
                        R.s32(a1, 0x590000);
                        R.s32(v1, 0x590000);
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(a2) + 0x74, R.u32(t0));
                        R.s32(a2, ball());
                        g.write<uint8_t>(R.u32(a2) + 0x62, R.u32(a3));
                        R.s32(a2, g.read<uint8_t>(R.u32(a1) + 0x26EC));
                        R.s32(a1, ball());
                        g.write<uint8_t>(R.u32(a1) + 0x65, R.u32(a2));
                        R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                        R.s32(v1, 0u - R.u32(v1));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        R.s32(v0, half(brakingTurn));
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xABD640);
                    }
                }
                return testActionChangeForStep69();
            }

            // 0xABD648
            Result testActionChangeForStep69()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABD64C);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep69();
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xABD668);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep69();
                R.s32(a1, half(travel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABD684);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return atMotionStartForStep69();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep69();
                return checkFacingForStep69();
            }

            // 0xABD6AC
            Result checkFacingForStep69()
            {
                R.u64(at, R.s(s1) < 11);
                if (!R(at))
                    return atMotionStartForStep69();
                R.s32(a0, word(info));
                R.s32(a1, 554);
                R.s32(a2, 4000);
                PES6_CALL(0x209540, 0xABD6C0);
                R.s32(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_CALL(applyQueuedAction, 0xABD6D0);
                return finishTick();
            }

            // 0xABD6E0
            Result atMotionStartForStep69()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABD6E0);
                if (R(v0))
                {
                    delay(0xABD6E8);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(prepareKickMotion, 0xAC32BC);
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                R.u64(at, R.s(s1) < 39);
                if (R(at))
                    return startKickForStep69();
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xABD704);
                if (!R(v0))
                    return startKickForStep69();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, turnWithBall);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xABD72C);
                    setStep(0);
                    return finishTick();
                }
                delay(0xABD71C);
                R.u64(a0, R(s4));
                PES6_CALL_NOP(applyQueuedAction, 0xAC32CC);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABD734
            Result startKickForStep69()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABD734);
                return finishTick();
            }

            // 0xABD744
            Result timeTouchStep80()
            {
                if (!R(s1))
                    return sampleMovementForStep80();
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                {
                    delay(0xABD750);
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xABD7F8);
                    return sampleMovementForStep80();
                }
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xABD758);
                R.s32(a1, half(desiredTravel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABD764);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0))
                {
                    delay(0xABD774);
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xAC32DC);
                    delay(0xAC32E4);
                    R.u64(v0, R.s(s1) < 26);
                    PES6_BACK(0xABD7AC);
                }
                else
                {
                    R.s32(a1, word(info));
                    R.s32(a0, 1);
                    R.s32(v0, half(turnStep));
                    R.s32(v1, -1);
                    R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(v0, R.s(s1) < 26);
                }
                if (R(v0))
                    return checkCarrierForStep80();
                if (hasBall())
                    return checkCarrierForStep80();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABD7C8);
                if (R(v0))
                    return finishTick();
                return checkCarrierForStep80();
            }

            // 0xABD7D8
            Result checkCarrierForStep80()
            {
                if (!hasBall())
                {
                    R.s32(v0, 3);
                    delay(0xABD7F0);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                }
                return sampleMovementForStep80();
            }

            // 0xABD800
            Result sampleMovementForStep80()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABD800);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABD808);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABD81C);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.u64(a0, R(s4));
                        R.s32(a2, 2048);
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(s0, half(brakingTurn));
                        R.u64(a1, R(s0));
                        PES6_CALL(0xAA2C30, 0xABD844);
                        R.s32(v1, 0x590000);
                        R.s32(a1, word(aimBearing));
                        R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                        R.s32(a0, byte(actorId));
                        delay(0xABD85C);
                        R.s32(s2, R.u32(a1) + R.u32(v0));
                        if (R(a0) == R(v1))
                        {
                            R.s32(v0, byte(touchCounter));
                            R.s32(v0, R.u32(v0) << 8);
                            R.s32(s2, R.u32(s2) + R.u32(v0));
                        }
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xABD870);
                        R.u64(a2, R(s2));
                        R.u64(a3, R(v0));
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s0));
                        PES6_CALL(setBallMotion, 0xABD884);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABD898);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABD8A0);
                        loadSkill(0x72, 40);
                        PES6_CALL(scaleAttribute, 0xABD8F0);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -2048);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(a0, R.u32(v1) - R.u32(a0));
                        R.s32(v0, 0x66660000);
                        R.s32(v1, R.u32(a0) << 3);
                        R.u64(v0, R(v0) | 0x6667);
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        R.s32(v1, R.u32(v1) << 1);
                        multiply(v0, v1);
                        R.s32(a2, R.u32(v1) >> 31);
                        R.u64(a1, c->hi);
                        R.s32(v1, ball());
                        R.s32(v0, 0x590000);
                        R.s32(a1, int32_t(R.u32(a1)) >> 2);
                        R.s32(a1, R.u32(a1) + R.u32(a2));
                        g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a1));
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        g.write<uint16_t>(player + desiredTravel, R.u32(s0));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xABD954);
                        R.s32(v1, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                        R.s32(a0, 4);
                        R.s32(a1, 0u - R.u32(a1));
                        R.s32(v1, ball());
                        c->f[0] = std::bit_cast<float>(R.u32(a1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a0));
                    }
                }
                return testActionChangeForStep80();
            }

            // 0xABD988
            Result testActionChangeForStep80()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABD98C);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABD99C);
                if (R(v0))
                    return finishTick();
                if (!hasBall())
                    return atMotionStartForStep80();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep80();
                return eightWayHeadingForStep80();
            }

            // 0xABD9D0
            Result eightWayHeadingForStep80()
            {
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return atMotionStartForStep80();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABD9E0);
                R.s32(a0, half(desiredTravel));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xABD9EC);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 25);
                if (R(at))
                    return atMotionStartForStep80();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return atMotionStartForStep80();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABDA2C);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep80();
            }

            // 0xABDA3C
            Result atMotionStartForStep80()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABDA3C);
                if (R(v0))
                {
                    R.s32(a1, half(facing));
                    return checkRunSpeedForStep80();
                }
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return finishTick();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s1));
                if (!R(at))
                    return finishTick();
                delay(0xABDA78);
                R.s32(a1, half(facing));
                return checkRunSpeedForStep80();
            }

            // 0xAC32F0
            Result checkRunSpeedForStep80()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xAC32F0);
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xAC32F8);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABDA80
            Result followTouchStep81()
            {
                if (R(at))
                {
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    R.s32(a2, 1);
                    PES6_CALL(0xA008A0, 0xABDA90);
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABDA98);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return testMotionFrameForStep81();
            }

            // 0xABDABC
            Result testMotionFrameForStep81()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABDABC);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABDAD0);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(a0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(t1, 1);
                        R.s32(t0, -1);
                        R.s32(a1, 40);
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(v0, word(info));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        R.s32(a3, half(desiredTravel));
                        R.s32(t2, g.read<uint8_t>(R.u32(v0) + 0x2D));
                        R.s32(v0, R.u32(a2) << 4);
                        if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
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
                        R.s32(a0, R.u32(t1) << 3);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.s32(a0, R.u32(a0) + R.u32(t1));
                        R.s32(v1, R.u32(a0) << 9);
                        R.s32(v1, R.u32(a3) + R.u32(v1));
                        R.u64(s2, R(v1) & 0xffff);
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABDB60);
                        R.s32(v1, word(speed));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, 0x66660000);
                        R.s32(a0, R.u32(a1) << 1);
                        R.s32(a0, R.u32(a0) + R.u32(a1));
                        R.u64(v0, R(v0) | 0x6667);
                        R.s32(a2, R.u32(a0) - 2048);
                        R.s32(v1, R.u32(v1) + 25600);
                        multiply(v0, v1);
                        R.s32(v1, R.u32(v1) >> 31);
                        R.u64(v0, c->hi);
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s2));
                        R.s32(v0, int32_t(R.u32(v0)) >> 1);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(a2, R.u32(v0) + R.u32(a2));
                        PES6_CALL(0xAA2C30, 0xABDBAC);
                        R.u64(s0, R(v0));
                        R.s32(a0, 4);
                        PES6_CALL(0xBBB7F0, 0xABDBB8);
                        R.s32(v1, R.u32(s0) + 2560);
                        R.s32(a2, R.u32(v0) + 40);
                        R.u64(a1, R(v1) & 0xffff);
                        R.u64(a0, R(s4));
                        PES6_CALL(checkBallHeight, 0xABDBCC);
                        R.u64(a3, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s2));
                        PES6_CALL(setBallMotion, 0xABDBE4);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABDBF8);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABDC00);
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.u64(a0, R(s4));
                        g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));
                        R.s32(v1, word(info));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(v0, R.u32(v0) - 2);
                        R.s32(a1, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0x9F4AC0, 0xABDC38);
                        R.u64(s0, R(v0));
                        R.u64(at, R.s(s0) < 2);
                        if (R(at))
                        {
                            R.s32(s0, 2);
                        }
                        g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                        R.s32(v0, half(facing));
                        R.s32(a1, half(desiredTravel));
                        R.s32(v0, R.u32(v0) + 32767);
                        R.s32(v0, R.u32(v0) + 1);
                        R.u64(a0, R(v0) & 0xffff);
                        PES6_CALL(headingDistance, 0xABDC68);
                        R.u64(v0, R(v0) & 0xffff);
                        R.u64(a1, R(s0));
                        R.s32(v0, R.u32(v0) + 32767);
                        R.s32(a0, R.u32(v0) + 1);
                        PES6_CALL(0xA97C10, 0xABDC7C);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        if (int32_t(R.u32(v0)) < 0)
                        {
                            delay(0xABDC90);
                            R.s32(v1, R.u32(v0) >> 1);
                            R.u64(v0, R(v0) & 0x1);
                            R.u64(v1, R(v1) | R(v0));
                            c->f[0] = std::bit_cast<float>(R.u32(v1));
                            c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                            c->f[0] = ps2::add(c->f[0], c->f[0]);
                        }
                        else
                        {
                            c->f[0] = std::bit_cast<float>(R.u32(v0));
                            delay(0xABDC9C);
                            c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        }
                        R.s32(v0, 0x590000);
                        R.s32(v1, 4);
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                    }
                }
                return testActionChangeForStep81();
            }

            // 0xABDCD0
            Result testActionChangeForStep81()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABDCD4);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABDCE8);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABDCF8);
                    }
                }
                return finishTick();
            }

            // 0xABDD08
            Result lateKickStep82()
            {
                if (!R(at))
                {
                    delay(0xABDD08);
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xAC3308);
                    PES6_BACK(0xABDD44);
                }
                else
                {
                    R.s32(a1, word(info));
                    R.s32(a0, 1);
                    R.s32(v0, half(turnStep));
                    R.s32(v1, -1);
                    R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a0, R(s4));
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_CALL(sampleMovement, 0xABDD3C);
                }
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABDD44);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABDD58);
                    if (R(v0))
                    {
                        R.s32(s0, half(brakingTurn));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xABDD6C);
                        R.u64(a0, R(s4));
                        R.s32(a1, 256);
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABDD7C);
                        R.u64(a3, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s0));
                        PES6_CALL(setBallMotion, 0xABDD94);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABDDA8);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABDDB0);
                        R.s32(v0, 0x590000);
                        R.u64(a1, R(s0));
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.u64(a0, R(s4));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        PES6_CALL(steerMotion, 0xABDDCC);
                        R.s32(v1, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                        R.s32(a0, 4);
                        R.s32(a1, 0u - R.u32(a1));
                        R.s32(v1, ball());
                        c->f[0] = std::bit_cast<float>(R.u32(a1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a0));
                    }
                }
                return testActionChangeForStep82();
            }

            // 0xABDE00
            Result testActionChangeForStep82()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABDE04);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return startKickForStep82();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return startKickForStep82();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return startKickForStep82();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABDE54);
                if (R(v0))
                    return finishTick();
                return startKickForStep82();
            }

            // 0xABDE64
            Result startKickForStep82()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABDE64);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABDE74);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABDE84);
                    }
                }
                return finishTick();
            }

            // 0xABDE94
            Result checkDirectionStep88()
            {
                if (!R(at))
                    return coarseDistanceForStep88();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                    return coarseDistanceForStep88();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABDEAC);
                if (R(v0))
                    return finishTick();
                return coarseDistanceForStep88();
            }

            // 0xABDEBC
            Result coarseDistanceForStep88()
            {
                R.s32(a1, half(desiredTravel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABDEC0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0))
                {
                    delay(0xABDED0);
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xAC3318);
                    delay(0xAC3320);
                    R.s32(a1, half(brakingTurn));
                    PES6_BACK(0xABDF08);
                }
                else
                {
                    R.s32(a1, word(info));
                    R.s32(a0, 1);
                    R.s32(v0, half(turnStep));
                    R.s32(v1, -1);
                    R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.s32(a1, half(brakingTurn));
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xAB8EF0, 0xABDF08);
                if (R(v0))
                    return finishTick();
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABDF18);
                if (!R(v0))
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    return checkDribbleMotionForStep88();
                }
                delay(0xABDF20);
                R.s32(v0, half(brakingTurn));
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(checkBallState, 0xAC3330);
                if (!R(v0))
                    return steerMotionForStep88();
                delay(0xAC3338);
                R.s32(v0, ball());
                R.s32(v1, 0xC1E00000);
                R.u64(a0, R(s4));
                g.write<uint32_t>(R.u32(v0) + 0x14, R.u32(v1));
                PES6_CALL(0xA99960, 0xAC335C);
                R.u64(at, R.s(v0) < 2);
                if (!R(at))
                    return checkBallHeightForStep88();
                R.s32(v0, 2);
                return checkBallHeightForStep88();
            }

            // 0xABDF2C
            Result checkDribbleMotionForStep88()
            {
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(checkDribbleMotion, 0xABDF34);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return sampleMovementForStep88();
            }

            // 0xABDF58
            Result sampleMovementForStep88()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABDF58);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABDF64);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xABDF80);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                    return checkCarrierForStep88();
                delay(0xABDF90);
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                PES6_CALL(coarseDistance, 0xAC3460);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABDF98);
                    return checkCarrierForStep88();
                }
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkFacingForStep88();
                PES6_BACK(0xABDF98);
                return checkCarrierForStep88();
            }

            // 0xABDF98
            Result checkCarrierForStep88()
            {
                if (hasBall())
                    return updateTravelForStep88();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return updateTravelForStep88();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABDFD4);
                if (R(v0))
                    return finishTick();
                return updateTravelForStep88();
            }

            // 0xABDFE4
            Result updateTravelForStep88()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    delay(0xABDFE8);
                    R.s32(v0, half(desiredTravel));
                }
                else
                {
                    R.s32(v0, half(brakingTurn));
                }
                R.u64(at, R.s(s1) < 7);
                delay(0xABDFF8);
                R.u64(s2, R(v0) & 0xffff);
                if (!R(at))
                    return checkAnimationForStep88();
                R.u64(v0, R.s(s1) < R.s(s0));
                if (R(v0))
                    return eightWayHeadingForStep88();
                return checkAnimationForStep88();
            }

            // 0xABE00C
            Result checkAnimationForStep88()
            {
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return startKickForStep88();
                return eightWayHeadingForStep88();
            }

            // 0xABE028
            Result eightWayHeadingForStep88()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return startKickForStep88();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                    return startKickForStep88();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABE048);
                R.u64(a0, R(s2));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xABE054);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 15);
                if (R(at))
                    return startKickForStep88();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABE06C);
                if (R(v0))
                    return finishTick();
                return startKickForStep88();
            }

            // 0xABE07C
            Result startKickForStep88()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABE07C);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABE08C);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABE09C);
                    }
                }
                return finishTick();
            }

            // 0xAC3340
            Result steerMotionForStep88()
            {
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC3344);
                delay(0xAC334C);
                R.u64(at, R.s(s0) < R.s(s1));
                PES6_BACK(0xABDF2C);
                return checkDribbleMotionForStep88();
            }

            // 0xAC3374
            Result checkBallHeightForStep88()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 1664);
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xAC337C);
                R.u64(a3, R(v0));
                R.s32(a1, half(desiredTravel));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC3394);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC33A8);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC33B0);
                R.s32(v1, ball());
                R.s32(a2, 4);
                R.s32(a0, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(a1, 40);
                g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a2));
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC341C);
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v1, -1536);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(a0, ball());
                R.s32(a1, R.u32(v1) - R.u32(v0));
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a0) + 0x74, R.u32(a1));
                R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                R.s32(v1, 0u - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                delay(0xAC3458);
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                PES6_BACK(0xAC3340);
                return steerMotionForStep88();
            }

            // 0xAC3488
            Result checkFacingForStep88()
            {
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                {
                    PES6_BACK(0xABDF98);
                    return checkCarrierForStep88();
                }
                R.s32(a0, word(info));
                R.s32(a1, 554);
                R.s32(a2, 4000);
                PES6_CALL(0x209540, 0xAC34A0);
                R.s32(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_CALL(applyQueuedAction, 0xAC34B0);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABE0AC
            Result changeMotionStep89()
            {
                if (!hasBall())
                    return updateTurnForStep89();
                delay(0xABE0B8);
                R.u64(v0, R.s(s1) < 24);
                if (R(v0))
                {
                    PES6_BACK(0xABE0C0);
                    return updateTurnForStep89();
                }
                R.s32(a0, 8);
                PES6_CALL(0x2AE670, 0xAC34C8);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(v0, ball());
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAC34E4);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC34F4);
                PES6_BACK(0xABE0EC);
                return testMotionFrameForStep89();
            }

            // 0xABE0C0
            Result updateTurnForStep89()
            {
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.s32(v0, half(turnStep));
                R.s32(v1, -1);
                R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xffff);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                return testMotionFrameForStep89();
            }

            // 0xABE0EC
            Result testMotionFrameForStep89()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABE0EC);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABE100);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(v1, 0xC1E00000);
                        R.s32(a0, 0x590000);
                        R.s32(a1, 40);
                        R.s32(a0, R.u32(a0) + 10624);
                        g.write<uint32_t>(R.u32(v0) + 0x14, R.u32(v1));
                        R.s32(v0, half(brakingTurn));
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABE16C);
                        R.s32(v1, byte(touchCounter));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a1) << 1);
                        R.u64(a0, R(s4));
                        R.s32(v0, R.u32(v0) + R.u32(a1));
                        R.s32(a1, R.u32(v0) + 5888);
                        R.s32(v0, R.u32(v1) << 1);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, R.u32(v0) << 7);
                        R.s32(s2, R.u32(v0) + R.u32(a1));
                        PES6_CALL(checkSidePlayers, 0xABE19C);
                        R.s32(s2, R.u32(v0) + R.u32(s2));
                        R.s32(v0, byte(touchCounter));
                        if (!R(v0))
                        {
                            R.u64(a0, R(s4));
                            PES6_CALL(0xA98FD0, 0xABE1B4);
                            R.s32(s2, R.u32(s2) + R.u32(v0));
                        }
                        R.s32(a1, half(desiredTravel));
                        R.u64(a2, R(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xAA2C30, 0xABE1C8);
                        R.s32(v1, ball());
                        R.u64(s2, R(v0));
                        R.s32(v0, 0xC43C0000);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                        R.compare(c->f[1] < c->f[0]);
                        if (!(c->fcr31 & 0x800000))
                        {
                            delay(0xABE1E8);
                            R.u64(a0, R(s4));
                            PES6_CALL_NOP(0xA99960, 0xAC3504);
                            R.u64(a1, R(s2) & 0xffff);
                            R.u64(a0, R(s4));
                            R.u64(a2, R(v0));
                            PES6_CALL(checkBallHeight, 0xAC3514);
                            R.s32(v1, 0x590000);
                            delay(0xAC3520);
                            R.s32(s2, g.read<uint32_t>(R.u32(v1) + 0x2260));
                            PES6_BACK(0xABE218);
                        }
                        else
                        {
                            R.s32(v0, 0x40E00000);
                            c->f[2] = std::bit_cast<float>(R.u32(v0));
                            c->f[1] = ps2::neg(c->f[1]);
                            c->f[1] = ps2::mul(c->f[2], c->f[1]);
                            R.s32(v0, 0x44EB0000);
                            c->f[0] = std::bit_cast<float>(R.u32(v0));
                            c->f[0] = g.fdiv(c->f[1], c->f[0]);
                            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                            R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                        }
                        if (int32_t(R.u32(v0)) <= 0)
                        {
                            delay(0xABE218);
                            R.s32(v0, 0u - R.u32(v0));
                        }
                        R.s32(v1, R.u32(v0) << 1);
                        R.s32(v1, R.u32(v1) + R.u32(v0));
                        R.s32(v1, R.u32(v1) << 4);
                        R.s32(v0, R.u32(v1) - R.u32(v0));
                        R.s32(v1, R.u32(v0) << 2);
                        delay(0xABE234);
                        R.s32(v0, int32_t(R.u32(v1)) >> 1);
                        if (int32_t(R.u32(v1)) < 0)
                        {
                            R.s32(v0, R.u32(v1) + 1);
                            R.s32(v0, int32_t(R.u32(v0)) >> 1);
                        }
                        R.s32(a1, half(desiredTravel));
                        R.s32(a2, R.u32(s2) + R.u32(v0));
                        R.u64(a0, R(s4));
                        R.u64(a3, 0);
                        PES6_CALL(setBallMotion, 0xABE250);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABE264);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABE26C);
                        R.s32(v1, ball());
                        R.s32(a2, 4);
                        R.s32(a0, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a2));
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26DF));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABE2D8);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -2048);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, ball());
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xABE2FC);
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                    }
                }
                return sampleMovementForStep89();
            }

            // 0xABE30C
            Result sampleMovementForStep89()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return testActionChangeForStep89();
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABE318);
                if (!hasBall())
                {
                    delay(0xABE32C);
                    R.s32(v0, 3);
                    delay(0xAC3528);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABE334);
                }
                R.s32(a1, ball());
                R.s32(a0, byte(actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(a1) + 0x96));
                if (R(a0) != R(v0))
                    return testActionChangeForStep89();
                R.s32(v1, g.read<uint8_t>(R.u32(a1) + 0x8C));
                R.s32(v0, 11);
                if (R(v1) != R(v0))
                    return testActionChangeForStep89();
                R.s32(v0, g.read<uint8_t>(R.u32(a1) + 0x97));
                if (R(a0) != R(v0))
                    return testActionChangeForStep89();
                R.s32(v0, g.read<uint8_t>(R.u32(a1) + 0x8D));
                if (!R(v0))
                {
                    R.s32(v0, 0x590000);
                    g.write<uint8_t>(R.u32(v0) + 0x1E4C, R.u32(a0));
                }
                return testActionChangeForStep89();
            }

            // 0xABE378
            Result testActionChangeForStep89()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABE37C);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep89();
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xABE398);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 49);
                if (!R(at))
                    return atMotionStartForStep89();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep89();
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.compare(c->f[2] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep89();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xABE3F8);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xABE400);
                return finishTick();
            }

            // 0xABE410
            Result startKickForStep89()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABE410);
                return finishTick();
            }

            // 0xAC3530
            Result atMotionStartForStep89()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC3530);
                if (!R(v0))
                {
                    PES6_BACK(0xABE410);
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC3540);
                    PES6_BACK(0xABE410);
                }
                return startKickForStep89();
            }

            // 0xABE420
            Result adjustRunStep96()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0xABE420);
                R.u64(a0, R(s4));
                PES6_CALL(0xAB47C0, 0xABE428);
                R.s32(a1, half(desiredTravel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xABE434);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0))
                {
                    delay(0xABE444);
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xAC3550);
                    delay(0xAC3558);
                    R.u64(at, R.s(s0) < R.s(s1));
                    PES6_BACK(0xABE47C);
                }
                else
                {
                    R.s32(a1, word(info));
                    R.s32(a0, 1);
                    R.s32(v0, half(turnStep));
                    R.s32(v1, -1);
                    R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(at, R.s(s0) < R.s(s1));
                }
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(checkDribbleMotion, 0xABE484);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return sampleMovementForStep96();
            }

            // 0xABE4A8
            Result sampleMovementForStep96()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABE4A8);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABE4B0);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABE4C4);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(a1, 1);
                        R.s32(v1, -1);
                        R.u64(a0, R(s4));
                        R.s32(a2, 2560);
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(a3, word(info));
                        R.s32(v0, half(brakingTurn));
                        R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                        if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                        R.s32(v1, R.u32(a1) << 1);
                        R.s32(v1, R.u32(v1) + R.u32(a1));
                        R.s32(v1, R.u32(v1) << 9);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.u64(s0, R(v0) & 0xffff);
                        R.u64(a1, R(s0));
                        PES6_CALL(0xAA2C30, 0xABE514);
                        R.u64(s2, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xABE520);
                        R.u64(a1, R(s2) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABE530);
                        R.u64(a3, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s0));
                        PES6_CALL(setBallMotion, 0xABE548);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABE55C);
                        loadSkill(0x72, 40);
                        PES6_CALL(scaleAttribute, 0xABE5AC);
                        R.s32(a2, ball());
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v0, R.u32(a0) - R.u32(v0));
                        R.s32(v1, -1536);
                        R.s32(a3, R.u32(v1) - R.u32(v0));
                        R.u64(a0, R(s4));
                        R.s32(v1, 0x590000);
                        R.s32(v0, 0x590000);
                        R.u64(a1, R(s0));
                        g.write<uint32_t>(R.u32(a2) + 0x74, R.u32(a3));
                        R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26DE));
                        R.s32(v1, 0u - R.u32(v1));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        g.write<uint16_t>(player + desiredTravel, R.u32(s0));
                        PES6_CALL(steerMotion, 0xABE5F4);
                    }
                }
                return checkDribbleMotionForStep96();
            }

            // 0xABE5FC
            Result checkDribbleMotionForStep96()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xABE5FC);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABE608);
                if (R(v0))
                    return finishTick();
                if (!hasBall())
                    return checkCarrierForStep96();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return checkCarrierForStep96();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABE63C);
                R.s32(a0, half(desiredTravel));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xABE648);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0))
                    return checkCarrierForStep96();
                return tryDribbleTransitionForStep96();
            }

            // 0xABE660
            Result tryDribbleTransitionForStep96()
            {
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 6);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return checkCarrierForStep96();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABE688);
                if (R(v0))
                    return finishTick();
                return checkCarrierForStep96();
            }

            // 0xABE698
            Result checkCarrierForStep96()
            {
                if (!hasBall())
                    return atMotionStartForStep96();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 12);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return atMotionStartForStep96();
                R.u64(a0, R(s4));
                PES6_CALL(0xAA32C0, 0xABE6D4);
                R.s32(at, 0x10000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R.s(v0) < R.s(at));
                if (!R(at))
                    return atMotionStartForStep96();
                R.u64(a0, R(s4));
                PES6_CALL(0xA021F0, 0xABE6F0);
                return startKickForStep96();
            }

            // 0xABE6F8
            Result startKickForStep96()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABE6F8);
                return finishTick();
            }

            // 0xAC3560
            Result atMotionStartForStep96()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC3560);
                if (!R(v0))
                {
                    PES6_BACK(0xABE6F8);
                }
                else
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC3570);
                    PES6_BACK(0xABE6F8);
                }
                return startKickForStep96();
            }

            // 0xABE708
            Result adjustTurnStep104()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0xABE708);
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABE714);
                R.u64(v0, R.s(s1) < 30);
                if (!R(v0))
                {
                    if (hasBall())
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABE75C);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(a1, half(facing));
                        R.u64(a0, R(s4));
                        PES6_CALL(checkRunSpeed, 0xABE76C);
                    }
                }
                return sampleMovementForStep104();
            }

            // 0xABE774
            Result sampleMovementForStep104()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABE780);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return testMotionFrameForStep104();
            }

            // 0xABE7A4
            Result testMotionFrameForStep104()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABE7A4);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABE7B8);
                    if (R(v0))
                    {
                        R.s32(v0, ball());
                        R.u64(a0, R(s4));
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(a1, half(brakingTurn));
                        R.s32(a2, 2048);
                        PES6_CALL(0xAA2C30, 0xABE7DC);
                        R.u64(s0, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, half(brakingTurn));
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        PES6_CALL(0xA99960, 0xABE7F0);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a2, R(s0));
                        R.u64(a3, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xABE804);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABE818);
                        R.s32(v0, 0x590000);
                        R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                        R.u64(a0, R(s4));
                        R.s32(v0, word(info));
                        R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                        R.s32(v0, R.u32(v0) << 2);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(v0, R.u32(v0) - 2);
                        R.s32(a1, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0x9F4AC0, 0xABE848);
                        R.s32(a0, half(facing));
                        R.s32(a1, half(desiredTravel));
                        R.u64(s0, R(v0));
                        PES6_CALL(headingDistance, 0xABE858);
                        R.u64(v0, R(v0) & 0xffff);
                        divide(int32_t(R.u32(v0)), int32_t(R.u32(s0)));
                        R.u64(v0, c->lo);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return testActionChangeForStep104();
            }

            // 0xABE870
            Result testActionChangeForStep104()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABE874);
                if (!hasBall())
                    return atMotionStartForStep104();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep104();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xABE8A0);
                R.s32(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xABE8AC);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (R(at))
                    return atMotionStartForStep104();
                R.u64(v0, R.s(s1) < 44);
                if (R(v0))
                    return atMotionStartForStep104();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xABE8D0);
                if (!R(v0))
                    return atMotionStartForStep104();
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xABE8E4);
                return finishTick();
            }

            // 0xAC3580
            Result atMotionStartForStep104()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC3580);
                if (!R(v0))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(v0, 2);
                    R.s32(a1, 554);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    R.s32(a0, word(info));
                    R.s32(a2, 5712);
                    PES6_CALL(0x209540, 0xAC35A0);
                    R.s32(a0, word(info));
                    R.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAC35AC);
                    R.s32(v1, half(queuedAction));
                    R.s32(v0, 255);
                    if (R(v1) != R(v0))
                    {
                        delay(0xAC35BC);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(applyQueuedAction, 0xAC35D4);
                        PES6_BACK(0xAC19C4);
                    }
                    else
                    {
                        R.s32(v0, turnWithBall);
                        g.write<uint8_t>(player + actionClass, R.u32(v0));
                        delay(0xAC35CC);
                        setStep(0);
                        PES6_BACK(0xAC19C4);
                    }
                }
                return finishTick();
            }

            // 0xABE8F4
            Result timedKickStep112()
            {
                if (!R(at))
                    return atMotionStartForStep112_2();
                R.u64(at, R.s(s1) < 28);
                if (!R(at))
                    return atMotionStartForStep112_2();
                return testMotionFrameForStep112();
            }

            // 0xABE908
            Result testMotionFrameForStep112()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABE908);
                if (R(v0))
                {
                    delay(0xABE910);
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xAC3608);
                    if (!R(v0))
                    {
                        PES6_BACK(0xABE918);
                    }
                    else
                    {
                        R.s32(a2, byte(team));
                        R.s32(a0, 0x590000);
                        R.s32(v1, byte(slot));
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(s2, half(desiredTravel));
                        R.s32(a1, 40);
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC3664);
                        R.s32(v1, word(speed));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, 0x66660000);
                        R.s32(a0, R.u32(a1) << 1);
                        R.s32(a0, R.u32(a0) + R.u32(a1));
                        R.u64(v0, R(v0) | 0x6667);
                        R.s32(a2, R.u32(a0) + 896);
                        R.s32(v1, R.u32(v1) + 25600);
                        multiply(v0, v1);
                        R.s32(v1, R.u32(v1) >> 31);
                        R.u64(v0, c->hi);
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s2));
                        R.s32(v0, int32_t(R.u32(v0)) >> 1);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(a2, R.u32(v0) + R.u32(a2));
                        PES6_CALL(0xAA2C30, 0xAC36B0);
                        R.u64(s3, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(checkSidePlayers, 0xAC36BC);
                        R.s32(s3, R.u32(s3) + R.u32(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, ball());
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        PES6_CALL(0xA99960, 0xAC36D4);
                        R.u64(a1, R(s3) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xAC36E4);
                        R.u64(a3, R(v0));
                        R.u64(a1, R(s2));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xAC36FC);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xAC3710);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xAC3718);
                        R.s32(v0, ball());
                        R.s32(v1, 4);
                        R.s32(a0, 0x590000);
                        R.s32(a1, 40);
                        R.s32(a0, R.u32(a0) + 10624);
                        g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC3774);
                        R.s32(v1, R.u32(v0) << 3);
                        R.s32(a0, -1536);
                        R.s32(v0, R.u32(v1) - R.u32(v0));
                        R.s32(v1, ball());
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                        delay(0xAC379C);
                        g.write<uint8_t>(player + movementMode, 0);
                        PES6_BACK(0xABE918);
                    }
                }
                return checkDribbleMotionForStep112();
            }

            // 0xABE918
            Result checkDribbleMotionForStep112()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        delay(0xABE930);
                        R.s32(v0, 3);
                        delay(0xAC37A4);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABE938);
                    }
                    R.u64(a0, R(s4));
                    PES6_CALL(checkDribbleMotion, 0xABE938);
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABE940);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABE94C);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xABE960);
                if (R(v0))
                    return finishTick();
                R.u64(at, R.s(s1) < 28);
                if (R(at))
                    return checkCarrierForStep112();
                delay(0xABE974);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0x9F67A0, 0xAC37AC);
                if (!R(v0))
                {
                    PES6_BACK(0xABE97C);
                    return checkCarrierForStep112();
                }
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABE97C
            Result checkCarrierForStep112()
            {
                if (hasBall())
                    return atMotionStartForStep112();
                R.u64(v0, R.s(s1) < R.s(s6));
                if (R(v0))
                    return atMotionStartForStep112();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xABE99C);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep112();
            }

            // 0xABE9AC
            Result atMotionStartForStep112()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABE9AC);
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(0x2084C0, 0xABE9BC);
                    R.s32(v1, half(travel));
                    R.s32(v0, 0x590000);
                    R.u64(a0, R(s4));
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    PES6_CALL(0xA439C0, 0xABE9D8);
                    R.s32(v1, turnWithBall);
                    R.s32(v0, 48);
                    g.write<uint8_t>(player + actionClass, R.u32(v1));
                    delay(0xABE9EC);
                    setStep(R.u32(v0));
                }
                return finishTick();
            }

            // 0xAC35E4
            Result atMotionStartForStep112_2()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC35E4);
                if (R(v0))
                {
                    PES6_BACK(0xABE908);
                }
                else
                {
                    R.s32(a1, half(turnStep));
                    R.u64(a0, R(s4));
                    PES6_CALL(turnToDesiredTravel, 0xAC35F8);
                    PES6_BACK(0xABE908);
                }
                return testMotionFrameForStep112();
            }

            // 0xABE9F4
            Result testMotionEndStep116()
            {
                PES6_CALL_NOP(testMotionFrame, 0xABE9F4);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABEA08);
                    if (R(v0))
                    {
                        R.s32(v0, word(info));
                        R.s32(a0, 0x590000);
                        R.s32(a2, byte(team));
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(v1, byte(slot));
                        R.s32(t1, 1);
                        R.s32(a3, half(facing));
                        R.s32(t0, -1);
                        R.s32(a1, 40);
                        R.s32(t2, g.read<uint8_t>(R.u32(v0) + 0x2D));
                        R.s32(v0, R.u32(a2) << 4);
                        if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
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
                        R.s32(a0, R.u32(t1) << 4);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.s32(a0, R.u32(a0) - R.u32(t1));
                        R.s32(v1, R.u32(a0) << 10);
                        R.s32(v1, R.u32(a3) - R.u32(v1));
                        R.u64(s3, R(v1) & 0xffff);
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABEA8C);
                        R.s32(v1, word(speed));
                        R.s32(a0, 99);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a0) << 1);
                        R.s32(v0, R.u32(v0) + R.u32(a0));
                        R.s32(a0, R.u32(v0) + 512);
                        R.s32(v1, R.u32(v1) + 19200);
                        delay(0xABEAB0);
                        R.s32(v0, int32_t(R.u32(v1)) >> 2);
                        if (int32_t(R.u32(v1)) < 0)
                        {
                            R.s32(v0, R.u32(v1) + 3);
                            R.s32(v0, int32_t(R.u32(v0)) >> 2);
                        }
                        R.s32(a2, R.u32(v0) + R.u32(a0));
                        R.u64(a1, R(s3));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xAA2C30, 0xABEAC8);
                        R.u64(s2, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(checkSidePlayers, 0xABEAD4);
                        R.s32(s2, R.u32(s2) + R.u32(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, ball());
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        PES6_CALL(0xA99960, 0xABEAEC);
                        R.u64(a1, R(s2) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xABEAFC);
                        R.u64(a3, R(v0));
                        R.u64(a1, R(s3));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xABEB14);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xABEB28);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xABEB30);
                        R.s32(v0, ball());
                        R.s32(v1, 4);
                        R.s32(a0, 0x590000);
                        R.s32(a1, 40);
                        R.s32(a0, R.u32(a0) + 10624);
                        g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xABEB8C);
                        R.s32(v1, R.u32(v0) << 3);
                        R.s32(a0, -1536);
                        R.s32(v0, R.u32(v1) - R.u32(v0));
                        R.s32(v1, ball());
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                        g.write<uint8_t>(player + movementMode, 0);
                    }
                }
                return checkDribbleMotionForStep116();
            }

            // 0xABEBB8
            Result checkDribbleMotionForStep116()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        delay(0xABEBD0);
                        R.s32(v0, 3);
                        delay(0xAC37C4);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABEBD8);
                    }
                    R.u64(a0, R(s4));
                    PES6_CALL(checkDribbleMotion, 0xABEBD8);
                }
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABEBE0);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABEBEC);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                R.u64(v0, R.s(s1) < 28);
                if (R(v0))
                    return atMotionStartForStep116();
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0x9F67A0, 0xABEC10);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep116();
            }

            // 0xABEC20
            Result atMotionStartForStep116()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABEC20);
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(0x2084C0, 0xABEC30);
                    R.s32(v1, half(travel));
                    R.s32(v0, 255);
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    R.s32(a0, word(info));
                    R.s32(v1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.u64(v1, R(v1) ^ 0x1);
                    g.write<uint8_t>(R.u32(a0) + 0x2D, R.u32(v1));
                    R.s32(v1, half(queuedAction));
                    if (R(v1) == R(v0))
                    {
                        delay(0xABEC58);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(0xA439C0, 0xABEC78);
                        R.s32(v0, 0x590000);
                        R.s32(v1, turnWithBall);
                        R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                        g.write<uint8_t>(player + countdown, R.u32(a0));
                        R.s32(v0, 48);
                        g.write<uint8_t>(player + actionClass, R.u32(v1));
                        delay(0xABEC98);
                        setStep(R.u32(v0));
                    }
                    else
                    {
                        R.s32(v0, half(travel));
                        R.u64(a0, R(s4));
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_CALL(applyQueuedAction, 0xABEC68);
                    }
                }
                return finishTick();
            }

            // 0xABECA0
            Result steerEightWayStep136()
            {
                PES6_CALL_NOP(eightWayHeading, 0xABECA0);
                R.s32(a1, half(facing));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xABECAC);
                R.s32(v1, word(info));
                R.s32(v0, 0x42080000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    if (hasBall())
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABED04);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep136();
            }

            // 0xABED10
            Result turnToDesiredTravelForStep136()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABED14);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABED1C);
                if (!R(v0))
                    return checkFrameForStep136();
                delay(0xABED24);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC37CC);
                if (!R(v0))
                {
                    PES6_BACK(0xABED2C);
                    return checkFrameForStep136();
                }
                R.s32(v1, word(savedSpeed));
                R.s32(v0, word(state54));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (!R(v0))
                {
                    loadSkill(0x72, 40);
                    PES6_CALL(scaleAttribute, 0xAC3838);
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v1, 2432);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(s2, R.u32(v1) - R.u32(v0));
                    loadSkillWithTeamOffset(0x73, 40);
                    PES6_CALL(scaleAttribute, 0xAC3898);
                    R.s32(v1, word(state54));
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(v0, R.u32(s2) + R.u32(v0));
                    delay(0xAC38B0);
                    R.s32(s2, R.u32(v1) + R.u32(v0));
                    return checkSidePlayersForStep136();
                }
                delay(0xAC37E8);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC38FC);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC395C);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(a0, word(state54));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, word(speed));
                R.s32(a1, R.u32(s2) + R.u32(v1));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v0) + R.u32(v1));
                delay(0xAC3984);
                R.s32(v0, int32_t(R.u32(v1)) >> 2);
                if (int32_t(R.u32(v1)) >= 0)
                    return applyOffsetForStep136();
                R.s32(v0, R.u32(v1) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                return applyOffsetForStep136();
            }

            // 0xABED2C
            Result checkFrameForStep136()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                return sampleMovementForStep136();
            }

            // 0xABED30
            Result sampleMovementForStep136()
            {
                if (!R(at))
                    return testActionChangeForStep136();
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABED38);
                if (!hasBall())
                {
                    delay(0xABED4C);
                    R.s32(v0, 3);
                    delay(0xAC3B0C);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABED54);
                }
                R.u64(at, R.s(s1) < 21);
                if (R(at))
                {
                    R.s32(v0, word(info));
                    return checkFrameForStep136_2();
                }
                delay(0xABED58);
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xAC3B18);
                if (R(v0))
                {
                    PES6_BACK(0xABED7C);
                    return applyQueuedActionForStep136();
                }
                delay(0xAC3B28);
                R.s32(v0, word(info));
                PES6_BACK(0xABED64);
                return checkFrameForStep136_2();
            }

            // 0xABED64
            Result checkFrameForStep136_2()
            {
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return testActionChangeForStep136();
                return applyQueuedActionForStep136();
            }

            // 0xABED7C
            Result applyQueuedActionForStep136()
            {
                R.s32(v1, half(travel));
                R.s32(v0, 255);
                g.write<uint16_t>(player + facing, R.u32(v1));
                R.s32(v1, half(queuedAction));
                if (R(v1) != R(v0))
                {
                    delay(0xABED8C);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC3B30);
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(v0, turnWithBall);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xABED9C);
                    setStep(0);
                }
                return finishTick();
            }

            // 0xABEDA4
            Result testActionChangeForStep136()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABEDA8);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABEDBC);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABEDCC);
                    }
                }
                return finishTick();
            }

            // 0xAC3994
            Result applyOffsetForStep136()
            {
                R.s32(s2, R.u32(v0) + R.u32(a1));
                return checkSidePlayersForStep136();
            }

            // 0xAC3998
            Result checkSidePlayersForStep136()
            {
                R.s32(v0, byte(touchCounter));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) << 9);
                R.s32(s3, R.u32(v0) + 2560);
                PES6_CALL(checkSidePlayers, 0xAC39A4);
                R.s32(v1, R.u32(s3) + R.u32(v0));
                R.s32(a2, 16384);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(a0, half(brakingTurn));
                R.s32(a1, half(facing));
                R.s32(s2, R.u32(s2) + R.u32(v1));
                PES6_CALL(turnToward, 0xAC39C8);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(s3, R(v0) & 0xffff);
                R.s32(a0, half(facing));
                R.u64(a1, R(s3));
                PES6_CALL(coarseDistance, 0xAC39DC);
                g.write<uint16_t>(player + brakingTurn, R.u32(v0));
                R.s32(v1, word(info));
                R.s32(v0, 773);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    R.s32(s2, R.u32(s2) - 2560);
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xAC3A00);
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xAC3A10);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s3));
                PES6_CALL(0xAA2C30, 0xAC3A28);
                R.u64(a1, R(s3));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC3A3C);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC3A50);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC3A58);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xAC3AB4);
                R.s32(v1, R.u32(v0) << 3);
                R.s32(a0, -2048);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.s32(v1, ball());
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xAC3AD8);
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, 0x590000);
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a1));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC3AFC);
                delay(0xAC3B04);
                R.u64(at, R.s(s0) < R.s(s1));
                PES6_BACK(0xABED30);
                return sampleMovementForStep136();
            }

            // 0xABEDDC
            Result finishSteeringStep152()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABEDDC);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABEDE4);
                if (!R(v0))
                    return checkFrameForStep152();
                delay(0xABEDEC);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xAC3B40);
                if (!R(v0))
                {
                    PES6_BACK(0xABEDF4);
                    return checkFrameForStep152();
                }
                R.s32(v1, word(speed));
                R.s32(v0, word(state54));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (!R(v0))
                {
                    loadSkill(0x72, 40);
                    PES6_CALL(scaleAttribute, 0xAC3BAC);
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v1, 2048);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(s2, R.u32(v1) - R.u32(v0));
                    loadSkillWithTeamOffset(0x73, 40);
                    PES6_CALL(scaleAttribute, 0xAC3C0C);
                    R.s32(v1, word(state54));
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(v0, R.u32(s2) + R.u32(v0));
                    delay(0xAC3C24);
                    R.s32(s2, R.u32(v1) + R.u32(v0));
                    return checkSidePlayersForStep152();
                }
                delay(0xAC3B5C);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC3C70);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2048);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xAC3CD0);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(a0) + R.u32(v0));
                R.s32(v0, word(state54));
                R.s32(a0, R.u32(s2) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                delay(0xAC3CF0);
                R.s32(v0, int32_t(R.u32(v1)) >> 1);
                if (int32_t(R.u32(v1)) >= 0)
                    return applyOffsetForStep152();
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
                return applyOffsetForStep152();
            }

            // 0xABEDF4
            Result checkFrameForStep152()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                return sampleMovementForStep152();
            }

            // 0xABEDF8
            Result sampleMovementForStep152()
            {
                if (!R(at))
                    return testActionChangeForStep152();
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABEE00);
                if (!hasBall())
                {
                    delay(0xABEE14);
                    R.s32(v0, 3);
                    delay(0xAC3E68);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABEE1C);
                }
                R.u64(at, R.s(s1) < 21);
                if (R(at))
                {
                    R.s32(v0, word(info));
                    return checkFrameForStep152_2();
                }
                delay(0xABEE20);
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xAC3E74);
                if (R(v0))
                {
                    PES6_BACK(0xABEE44);
                    return applyQueuedActionForStep152();
                }
                delay(0xAC3E84);
                R.s32(v0, word(info));
                PES6_BACK(0xABEE2C);
                return checkFrameForStep152_2();
            }

            // 0xABEE2C
            Result checkFrameForStep152_2()
            {
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return testActionChangeForStep152();
                return applyQueuedActionForStep152();
            }

            // 0xABEE44
            Result applyQueuedActionForStep152()
            {
                R.s32(v1, half(travel));
                R.s32(v0, 255);
                g.write<uint16_t>(player + facing, R.u32(v1));
                R.s32(v1, half(queuedAction));
                if (R(v1) != R(v0))
                {
                    delay(0xABEE54);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC3E8C);
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(v0, turnWithBall);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xABEE64);
                    setStep(0);
                }
                return finishTick();
            }

            // 0xABEE6C
            Result testActionChangeForStep152()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABEE70);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABEE84);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABEE94);
                    }
                }
                return finishTick();
            }

            // 0xAC3D00
            Result applyOffsetForStep152()
            {
                R.s32(s2, R.u32(v0) + R.u32(a0));
                return checkSidePlayersForStep152();
            }

            // 0xAC3D04
            Result checkSidePlayersForStep152()
            {
                R.s32(v0, byte(touchCounter));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) << 9);
                R.s32(s3, R.u32(v0) + 1536);
                PES6_CALL(checkSidePlayers, 0xAC3D10);
                R.s32(v1, R.u32(s3) + R.u32(v0));
                R.s32(a2, 16384);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(a0, half(brakingTurn));
                R.s32(a1, half(facing));
                R.s32(s2, R.u32(s2) + R.u32(v1));
                PES6_CALL(turnToward, 0xAC3D34);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(s3, R(v0) & 0xffff);
                R.s32(a0, half(facing));
                R.u64(a1, R(s3));
                PES6_CALL(coarseDistance, 0xAC3D48);
                g.write<uint16_t>(player + brakingTurn, R.u32(v0));
                R.s32(v0, half(brakingTurn));
                R.u64(v0, R.s(v0) < 32);
                if (!R(v0))
                {
                    R.s32(s2, R.u32(s2) - 2048);
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xAC3D68);
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xAC3D78);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s3));
                PES6_CALL(0xAA2C30, 0xAC3D90);
                R.u64(a1, R(s3));
                R.u64(a2, R(v0));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC3DA4);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC3DB8);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC3DC0);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC3E10);
                R.s32(a2, ball());
                R.s32(a0, R.u32(v0) << 3);
                R.s32(v0, R.u32(a0) - R.u32(v0));
                R.s32(v1, -2048);
                R.s32(a3, R.u32(v1) - R.u32(v0));
                R.s32(a1, 4);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a2) + 0x74, R.u32(a3));
                g.write<uint32_t>(R.u32(v1) + 0x26D8, 0);
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a1));
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC3E58);
                delay(0xAC3E60);
                R.u64(at, R.s(s0) < R.s(s1));
                PES6_BACK(0xABEDF8);
                return sampleMovementForStep152();
            }

            // 0xABEEA4
            Result shortTouchStep160()
            {
                if (!R(at))
                    return turnToDesiredTravelForStep160();
                R.u64(at, R.s(s1) < 20);
                if (!R(at))
                    return turnToDesiredTravelForStep160();
                return testMotionFrameForStep160();
            }

            // 0xABEEB8
            Result testMotionFrameForStep160()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABEEB8);
                if (!R(v0))
                    return sampleMovementForStep160();
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(checkBallState, 0xABEECC);
                if (!R(v0))
                    return sampleMovementForStep160();
                R.s32(v1, word(speed));
                R.s32(v0, word(state54));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (!R(v0))
                {
                    loadSkill(0x72, 40);
                    PES6_CALL(scaleAttribute, 0xABEF38);
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v1, 2432);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(s2, R.u32(v1) - R.u32(v0));
                    loadSkillWithTeamOffset(0x73, 40);
                    PES6_CALL(scaleAttribute, 0xABEF98);
                    R.s32(v1, word(state54));
                    R.s32(a0, R.u32(v0) << 2);
                    R.s32(v0, R.u32(a0) + R.u32(v0));
                    R.s32(v0, R.u32(s2) + R.u32(v0));
                    delay(0xABEFB0);
                    R.s32(s2, R.u32(v1) + R.u32(v0));
                    return checkSidePlayersForStep160();
                }
                delay(0xABEEE8);
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xABEFFC);
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v1, 2432);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(s2, R.u32(v1) - R.u32(v0));
                loadSkillWithTeamOffset(0x73, 40);
                PES6_CALL(scaleAttribute, 0xABF05C);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(a0, word(state54));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, word(speed));
                R.s32(a1, R.u32(s2) + R.u32(v1));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v0) + R.u32(v1));
                delay(0xABF084);
                R.s32(v0, int32_t(R.u32(v1)) >> 2);
                if (int32_t(R.u32(v1)) >= 0)
                    return applyOffsetForStep160();
                R.s32(v0, R.u32(v1) + 3);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                return applyOffsetForStep160();
            }

            // 0xABF094
            Result applyOffsetForStep160()
            {
                R.s32(s2, R.u32(v0) + R.u32(a1));
                return checkSidePlayersForStep160();
            }

            // 0xABF098
            Result checkSidePlayersForStep160()
            {
                R.s32(v0, byte(touchCounter));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) << 9);
                R.s32(s3, R.u32(v0) + 1536);
                PES6_CALL(checkSidePlayers, 0xABF0A4);
                R.s32(v1, R.u32(s3) + R.u32(v0));
                R.s32(a0, R.u32(s2) + R.u32(v1));
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(a0) << 3);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                multiply(v0, v1);
                R.s32(a3, R.u32(v1) >> 31);
                R.u64(a2, c->hi);
                R.s32(v0, ball());
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.u64(a0, R(s4));
                R.s32(a2, int32_t(R.u32(a2)) >> 2);
                R.s32(s3, R.u32(a2) + R.u32(a3));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(a2, word(info));
                R.s32(v0, half(desiredTravel));
                R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 12);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s2, R(v0) & 0xffff);
                PES6_CALL(0xA99960, 0xABF10C);
                R.u64(a1, R(s3) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xABF11C);
                R.u64(s3, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s2));
                PES6_CALL(0xAA2C30, 0xABF134);
                R.u64(a2, R(v0));
                R.u64(a3, R(s3));
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                PES6_CALL(setBallMotion, 0xABF148);
                attachBall();
                PES6_CALL(updateCarrier, 0xABF15C);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABF164);
                R.s32(v0, ball());
                R.s32(v1, 4);
                R.s32(a0, 0x590000);
                R.s32(a1, 40);
                R.s32(a0, R.u32(a0) + 10624);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABF1C0);
                R.s32(v1, R.u32(v0) << 3);
                R.s32(a0, -1536);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.u64(a1, R(s2));
                R.s32(v1, ball());
                R.s32(a2, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a2));
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                PES6_CALL(0xA9DF20, 0xABF1F8);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v1, 0u - R.u32(v1));
                R.s32(v0, 0x590000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                return sampleMovementForStep160();
            }

            // 0xABF224
            Result sampleMovementForStep160()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        delay(0xABF23C);
                        R.s32(v0, 3);
                        delay(0xAC3EB0);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xABF244);
                    }
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xABF244);
                }
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABF250);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xABF264);
                    if (R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xABF274);
                    }
                }
                return finishTick();
            }

            // 0xAC3E9C
            Result turnToDesiredTravelForStep160()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC3EA0);
                PES6_BACK(0xABEEB8);
                return testMotionFrameForStep160();
            }

            // 0xABF284
            Result turnAfterContactStep176()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABF284);
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return testMotionFrameForStep176();
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, 0x41E00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    if (hasBall())
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABF2EC);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    }
                }
                return sampleMovementForStep176();
            }

            // 0xABF2F8
            Result sampleMovementForStep176()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xABF2F8);
                if (!hasBall())
                {
                    R.s32(v0, 3);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                }
                return testMotionFrameForStep176();
            }

            // 0xABF31C
            Result testMotionFrameForStep176()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABF31C);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xABF330);
                    if (R(v0))
                    {
                        delay(0xABF338);
                        R.u64(a0, R(s4));
                        PES6_CALL_NOP(0x284A20, 0xAC3EB8);
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                        g.write<uint8_t>(R.u32(v1) + 0x66, R.u32(v0));
                        R.s32(v0, half(brakingTurn));
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                    }
                    else
                    {
                        R.s32(v0, 3);
                        delay(0xABF344);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return checkCarrierForStep176();
            }

            // 0xAC3ED8
            Result checkCarrierForStep176()
            {
                R.s32(a0, word(info));
                R.s32(a1, R.u32(s0) + 3);
                PES6_CALL(0x207D80, 0xAC3EDC);
                if (R(v0))
                {
                    R.s32(v0, 0x590000);
                    R.s32(v1, byte(actorId));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, ball());
                        R.s32(a0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(t1, 1);
                        R.s32(t0, -1);
                        R.s32(a1, 40);
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(v0, word(info));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        R.s32(a3, half(desiredTravel));
                        R.s32(t2, g.read<uint8_t>(R.u32(v0) + 0x2D));
                        R.s32(v0, R.u32(a2) << 4);
                        if (R(t2)) SET_GPR_VEC(c, t1, g.reg128(t0));
                        R.s32(a2, R.u32(v0) - R.u32(a2));
                        R.s32(t0, R.u32(t1) << 11);
                        R.s32(v0, R.u32(v1) << 4);
                        R.s32(v1, R.u32(v0) - R.u32(v1));
                        R.s32(v0, R.u32(a2) << 3);
                        R.s32(a2, R.u32(v0) - R.u32(a2));
                        R.s32(v0, R.u32(v1) << 3);
                        R.s32(v0, R.u32(v0) - R.u32(v1));
                        R.s32(v1, R.u32(a2) << 8);
                        R.s32(v0, R.u32(v0) << 3);
                        R.s32(v1, R.u32(a0) + R.u32(v1));
                        R.s32(a2, R.u32(a3) - R.u32(t0));
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.u64(s3, R(a2) & 0xffff);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC3F78);
                        R.s32(v1, byte(touchCounter));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a1) << 1);
                        R.u64(a0, R(s4));
                        R.s32(v0, R.u32(v0) + R.u32(a1));
                        R.s32(a1, R.u32(v0) + 5376);
                        R.s32(v0, R.u32(v1) << 9);
                        R.s32(s2, R.u32(v0) + R.u32(a1));
                        PES6_CALL(checkSidePlayers, 0xAC3FA0);
                        R.s32(s2, R.u32(v0) + R.u32(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xAC3FAC);
                        R.u64(a1, R(s2) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xAC3FBC);
                        R.u64(s2, R(v0));
                        R.u64(a0, R(s4));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a1, R(s3));
                        PES6_CALL(0xAA2C30, 0xAC3FD4);
                        R.u64(a1, R(s3));
                        R.u64(a2, R(v0));
                        R.u64(a3, R(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xAC3FE8);
                        R.s32(v0, 0x590000);
                        R.s32(a1, byte(actorId));
                        R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                        R.s32(v1, 0x590000);
                        g.write<uint8_t>(R.u32(v1) + 0x1E4C, R.u32(a1));
                        PES6_CALL(0x284EA0, 0xAC4000);
                        R.u64(a0, R(s4));
                        PES6_CALL(updateCarrier, 0xAC4008);
                        R.s32(v0, 0x590000);
                        R.s32(a0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DD));
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(v0));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC4068);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -1536);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, ball());
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        R.s32(a0, 4);
                        g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                        PES6_CALL(randomRange, 0xAC4088);
                        R.s32(a0, -2);
                        R.s32(v1, 0x590000);
                        R.s32(v0, R.u32(a0) - R.u32(v0));
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        g.write(R.u32(v1) + 0x26D8, c->f[0]);
                        R.s32(v0, half(brakingTurn));
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        PES6_CALL(steerMotion, 0xAC40B8);
                    }
                }
                return checkDribbleMotionForStep176();
            }

            // 0xAC40C0
            Result checkDribbleMotionForStep176()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xAC40C0);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC40CC);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                R.s32(v0, R.u32(s0) + 3);
                R.u64(at, R.s(v0) < R.s(s1));
                if (!R(at))
                    return startKickForStep176();
                R.s32(v0, 0x590000);
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) == R(v0))
                    return startKickForStep176();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xAC4104);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(v0));
                PES6_CALL(coarseDistance, 0xAC4110);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 15);
                if (R(at))
                    return startKickForStep176();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xAC4128);
                return startKickForStep176();
            }

            // 0xAC4130
            Result startKickForStep176()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC4130);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xAC4140);
                    if (!R(v0))
                    {
                        PES6_BACK(0xAC19C4);
                    }
                    else
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xAC4150);
                        PES6_BACK(0xAC19C4);
                    }
                }
                return finishTick();
            }

            // 0xABF34C
            Result prepareTouchStep208()
            {
                R.u64(v0, R.s(s1) < R.s(v0));
                if (!R(v0))
                    return angleToForStep208();
                delay(0xABF350);
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a2, 0);
                PES6_CALL(0xAB98A0, 0xAC4168);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                    return finishTick();
                }
                PES6_BACK(0xABF358);
                return angleToForStep208();
            }

            // 0xABF358
            Result angleToForStep208()
            {
                if (hasBall())
                {
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 10);
                    R.u64(at, R.s(v0) < R.s(s1));
                    if (R(at))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        loadTravelTarget();
                        PES6_CALL(angleTo, 0xABF3B0);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v1, word(info));
                        R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(a0, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0xA1FE80, 0xABF3DC);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(0xAB3B70, 0xABF3EC);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep208();
            }

            // 0xABF3F8
            Result turnToDesiredTravelForStep208()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABF3FC);
                if (R(s7))
                {
                    R.s32(v1, word(info));
                    return checkBallStateForStep208();
                }
                delay(0xABF404);
                R.s32(a0, word(info));
                PES6_CALL_NOP(testMotionFrame, 0xAC4180);
                if (!R(v0))
                {
                    PES6_BACK(0xABF6F4);
                    return checkAnimationForStep208();
                }
                delay(0xAC4190);
                R.s32(v1, word(info));
                PES6_BACK(0xABF410);
                return checkBallStateForStep208();
            }

            // 0xABF410
            Result checkBallStateForStep208()
            {
                R.s32(v0, 474);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return checkAnimationForStep208();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABF424);
                if (!R(v0))
                    return checkAnimationForStep208();
                R.s32(v0, ball());
                R.s32(a0, 0x590000);
                R.s32(a0, R.u32(a0) + 10624);
                R.s32(a1, 40);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(a2, byte(team));
                R.s32(v1, byte(slot));
                R.s32(s3, half(desiredTravel));
                indexSquad();
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(scaleAttribute, 0xABF48C);
                R.s32(v1, byte(touchCounter));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, R.u32(a1) << 1);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(a1, R.u32(v0) + 5376);
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 8);
                R.s32(s2, R.u32(v0) + R.u32(a1));
                PES6_CALL(checkSidePlayers, 0xABF4BC);
                R.s32(a2, R.u32(v0) + R.u32(s2));
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                PES6_CALL(0xAA2C30, 0xABF4CC);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA99960, 0xABF4D8);
                delay(0xABF4E0);
                R.u64(s5, R(v0));
                if (R(s7))
                {
                    R.s32(a0, 2048);
                    PES6_CALL(0xBBB7F0, 0xABF4E8);
                    R.u64(v0, R(v0) & 0xffff);
                    R.s32(a0, 20);
                    R.s32(v0, R.u32(s3) + R.u32(v0));
                    R.u64(s3, R(v0) & 0xffff);
                    PES6_CALL(randomRange, 0xABF4FC);
                    R.s32(v0, R.u32(v0) + 100);
                    multiply(s2, v0, v1);
                    R.s32(v0, 0x51EB0000);
                    R.u64(v0, R(v0) | 0x851f);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(a0, 20);
                    R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    R.s32(s2, R.u32(v0) + R.u32(v1));
                    PES6_CALL(randomRange, 0xABF52C);
                    R.s32(v0, R.u32(v0) + 100);
                    multiply(s5, v0, v1);
                    R.s32(v0, 0x51EB0000);
                    R.u64(v0, R(v0) | 0x851f);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 5);
                    R.s32(s5, R.u32(v0) + R.u32(v1));
                }
                R.u64(a1, R(s2) & 0xffff);
                R.u64(a2, R(s5));
                R.u64(a0, R(s4));
                PES6_CALL(checkBallHeight, 0xABF564);
                R.s32(v1, word(info));
                R.u64(s2, R(v0));
                R.s32(v0, 507);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                    return checkCarrierForStep208();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                c->f[2] = g.read<float>(R.u32(v0) + 0x1E70);
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                R.s32(v0, 0x41000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::add(c->f[0], c->f[2]);
                R.compare(c->f[1] <= c->f[0]);
                if ((c->fcr31 & 0x800000))
                    return checkCarrierForStep208();
                c->f[2] = ps2::sub(c->f[1], c->f[2]);
                R.s32(v1, 0x40800000);
                R.s32(v0, 0xC0000000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                return checkCarrierForStep208();
            }

            // 0xABF5D8
            Result checkCarrierForStep208()
            {
                R.s32(v0, 0x590000);
                R.s32(v1, byte(actorId));
                R.s32(s5, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) != R(v0))
                {
                    delay(0xABF5EC);
                    R.u64(a0, R(s2));
                    R.s32(a1, 4);
                    R.s32(s5, R.u32(s5) + 1024);
                    PES6_CALL(0xA1FE80, 0xAC419C);
                    R.u64(s2, R(v0));
                    R.s32(a0, 2048);
                    PES6_CALL(randomRange, 0xAC41A8);
                    R.s32(a0, -5120);
                    R.s32(v1, 0x66660000);
                    R.s32(a0, R.u32(a0) - R.u32(v0));
                    R.u64(v0, R(v1) | 0x6667);
                    R.s32(v1, R.u32(a0) << 3);
                    R.s32(v1, R.u32(v1) - R.u32(a0));
                    multiply(v0, v1);
                    R.s32(a0, R.u32(v1) >> 31);
                    R.u64(v1, c->hi);
                    R.s32(v0, ball());
                    R.s32(v1, int32_t(R.u32(v1)) >> 2);
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    delay(0xAC41E4);
                    g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                    PES6_BACK(0xABF65C);
                }
                else
                {
                    loadSkill(0x72, 40);
                    PES6_CALL(scaleAttribute, 0xABF63C);
                    R.s32(a0, R.u32(v0) << 3);
                    R.s32(v1, -1536);
                    R.s32(a0, R.u32(a0) - R.u32(v0));
                    R.s32(v0, ball());
                    R.s32(v1, R.u32(v1) - R.u32(a0));
                    g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                }
                R.s32(v0, ball());
                R.u64(a1, R(s3));
                R.u64(a2, R(s5));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                R.s32(t0, 1);
                g.write<uint16_t>(R.u32(v0) + 0x6A, 0);
                PES6_CALL(applyKick, 0xABF674);
                attachBall();
                PES6_CALL(updateCarrier, 0xABF688);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABF690);
                R.s32(v1, ball());
                R.s32(a0, 4);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                R.s32(v0, byte(touchCounter));
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    R.s32(v0, 744);
                    R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                    if (R(v1) == R(v0))
                    {
                        R.s32(a1, 474);
                        R.u64(a2, 0);
                        PES6_CALL(setMotion, 0xABF6D8);
                    }
                }
                return steerMotionForStep208();
            }

            // 0xABF6E0
            Result steerMotionForStep208()
            {
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xABF6E4);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                return checkAnimationForStep208();
            }

            // 0xABF6F4
            Result checkAnimationForStep208()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                    return sampleMovementForStep208();
                R.s32(v1, word(info));
                R.s32(v0, 474);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return sampleMovementForStep208();
                return testActionChangeForStep208();
            }

            // 0xABF714
            Result testActionChangeForStep208()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABF718);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep208();
                if (!hasBall())
                    return checkQueueForStep208();
                delay(0xABF738);
                R.s32(a0, half(facing));
                R.s32(a1, half(travel));
                PES6_CALL(coarseDistance, 0xAC4214);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 33);
                if (!R(at))
                {
                    PES6_BACK(0xABF740);
                    return checkQueueForStep208();
                }
                R.s32(v0, byte(controlMode));
                if (!R(v0))
                    return applyQueuedActionForStep208();
                PES6_BACK(0xABF740);
                return checkQueueForStep208();
            }

            // 0xABF740
            Result checkQueueForStep208()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep208();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return atMotionStartForStep208();
                R.s32(v1, word(info));
                R.s32(v0, 507);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return atMotionStartForStep208();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                    return atMotionStartForStep208();
                g.write<uint8_t>(player + actionClass, controlBall);
                delay(0xABF788);
                setStep(0);
                return finishTick();
            }

            // 0xAC41EC
            Result sampleMovementForStep208()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAC41EC);
                if (hasBall())
                {
                    PES6_BACK(0xABF714);
                }
                else
                {
                    R.s32(v0, 3);
                    delay(0xAC420C);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xABF714);
                }
                return testActionChangeForStep208();
            }

            // 0xAC4238
            Result applyQueuedActionForStep208()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xABF740);
                    return checkQueueForStep208();
                }
                R.u64(at, R.s(s1) < 5);
                if (!R(at))
                {
                    PES6_BACK(0xABF740);
                    return checkQueueForStep208();
                }
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC4254);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC4264
            Result atMotionStartForStep208()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC4264);
                if (!R(v0))
                    return startKickForStep208();
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xAC4274);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC4284
            Result startKickForStep208()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC4284);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xABF790
            Result turnRunStep210()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xABF790);
                if (hasBall())
                {
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 10);
                    R.u64(v0, R.s(s1) < R.s(v0));
                    if (!R(v0))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xABF7F4);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v1, word(info));
                        R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(a0, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0xA1FE80, 0xABF820);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(0xAB3B70, 0xABF830);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep210();
            }

            // 0xABF83C
            Result turnToDesiredTravelForStep210()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xABF840);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xABF848);
                if (!R(v0))
                    return testActionChangeForStep210();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xABF85C);
                if (!R(v0))
                    return testActionChangeForStep210();
                R.s32(v0, half(desiredFacing));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a0, half(desiredTravel));
                R.s32(a1, half(facing));
                R.s32(a2, 18432);
                PES6_CALL(turnToward, 0xABF87C);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a0, word(info));
                g.write<uint16_t>(R.u32(spr) + 0xB0, R.u32(v0));
                R.s32(v0, 361);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    return continueDribbleForStep210_2();
                R.s32(v0, 787);
                if (R(v1) == R(v0))
                    return continueDribbleForStep210_2();
                return checkMotion485ForStep210();
            }

            // 0xABF8AC
            Result checkMotion485ForStep210()
            {
                R.s32(v0, 485);
                if (R(v1) == R(v0))
                    return scaleTurnForStep210();
                R.s32(v0, 482);
                if (R(v1) == R(v0))
                    return scaleTurnForStep210();
                R.s32(v0, 475);
                if (R(v1) == R(v0))
                    return scaleTurnForStep210();
                R.s32(v0, 486);
                if (R(v1) != R(v0))
                    return checkMotion785ForStep210();
                delay(0xABF8D4);
                R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, 1);
                R.s32(v0, -1);
                if (R(a0)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 12);
                R.u64(v1, R(v0) & 0xffff);
                R.s32(v0, g.read<uint16_t>(R.u32(spr) + 0xB0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(R.u32(spr) + 0xB0, R.u32(v0));
                return scaleTurnForStep210();
            }

            // 0xABF8DC
            Result checkMotion785ForStep210()
            {
                R.s32(v0, 785);
                if (R(v1) == R(v0))
                {
                    delay(0xABF8E0);
                    R.s32(s2, 5888);
                    return checkBallForStep210();
                }
                R.s32(v0, 744);
                if (R(v1) == R(v0))
                    return continueDribbleForStep210();
                R.s32(v0, 745);
                if (R(v1) == R(v0))
                    return continueDribbleForStep210();
                delay(0xABF900);
                R.s32(s2, 4864);
                return checkBallForStep210();
            }

            // 0xABF908
            Result continueDribbleForStep210()
            {
                delay(0xABF908);
                R.s32(s2, 6912);
                return checkBallForStep210();
            }

            // 0xABF930
            Result scaleTurnForStep210()
            {
                R.s32(v0, R.u32(s5) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s5));
                delay(0xABF938);
                R.s32(s2, R.u32(v0) + 1024);
                return checkBallForStep210();
            }

            // 0xABF940
            Result continueDribbleForStep210_2()
            {
                R.s32(s2, 5376);
                return checkBallForStep210();
            }

            // 0xABF944
            Result checkBallForStep210()
            {
                R.s32(v1, ball());
                R.s32(v0, 0x40000000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = FPU_ABS_S(c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2B40, 0xABF964);
                R.s32(v1, R.u32(s2) + R.u32(v0));
                R.s32(a1, g.read<uint16_t>(R.u32(spr) + 0xB0));
                R.s32(v0, byte(touchCounter));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) << 9);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                PES6_CALL(0xA0EB90, 0xABF980);
                R.s32(a0, R.u32(s2) + R.u32(v0));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(a1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v0, 0x51EB0000);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.u64(v0, R(v0) | 0x851f);
                R.s32(v1, R.u32(v1) << 5);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                multiply(v0, v1);
                R.s32(a1, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.s32(v0, int32_t(R.u32(v1)) >> 5);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(minSigned, 0xABF9F4);
                R.u64(s8, R(v0));
                R.s32(v0, R.u32(s5) - 20);
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xABFA08);
                if (R(v0))
                    return randomRangeForStep210();
                R.s32(a3, byte(team));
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
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                    return checkBallForStep210_2();
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xABFAC4);
                    R.s32(v0, 0u - R.u32(v0));
                }
                R.u64(at, R.s(v0) < 3008);
                if (!R(at))
                    return checkBallForStep210_2();
                return randomRangeForStep210();
            }

            // 0xABFAD8
            Result randomRangeForStep210()
            {
                R.s32(a0, 4);
                PES6_CALL(randomRange, 0xABFAD8);
                R.u64(a0, R(s4));
                R.u64(a1, R(v0));
                PES6_CALL(0xAA2AC0, 0xABFAE4);
                R.u64(s2, R(v0));
                R.u64(at, R.s(s2) < 33);
                if (!R(at))
                {
                    delay(0xABFAFC);
                    R.s32(s2, 32);
                }
                return checkBallForStep210_3();
            }

            // 0xABFB04
            Result checkBallForStep210_2()
            {
                R.u64(a0, R(s5) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xABFB08);
                if (!R(v0))
                {
                    delay(0xABFB10);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(randomRange, 0xAC4294);
                    R.s32(v1, ball());
                    R.s32(v0, R.u32(v0) + 80);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    R.s32(v0, 0x433C0000);
                    c->f[2] = std::bit_cast<float>(R.u32(v0));
                    c->f[3] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    R.s32(v0, 0x438C0000);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[1] = g.fdiv(c->f[1], c->f[2]);
                    c->f[1] = ps2::neg(c->f[1]);
                    c->f[1] = ps2::mul(c->f[1], c->f[3]);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                    delay(0xAC42E0);
                    R.s32(v0, ball());
                    PES6_BACK(0xABFBBC);
                    return checkBallForStep210_4();
                }
                R.s32(s7, ball());
                c->f[0] = g.read<float>(R.u32(s7) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(s2)) <= 0)
                {
                    delay(0xABFB2C);
                    R.s32(s2, 0u - R.u32(s2));
                }
                delay(0xABFB34);
                R.s32(a0, int32_t(R.u32(s5)) >> 3);
                if (int32_t(R.u32(s5)) < 0)
                {
                    R.s32(v0, R.u32(s5) + 7);
                    R.s32(a0, int32_t(R.u32(v0)) >> 3);
                }
                PES6_CALL_NOP(randomRange, 0xABFB44);
                R.s32(a0, 40);
                R.s32(v1, g.read<uint32_t>(R.u32(s7) + 0x50));
                R.s32(v0, R.u32(a0) - R.u32(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415d);
                R.s32(a1, R.u32(v1) + R.u32(s2));
                c->f[0] = g.read<float>(R.u32(a0) + 0x7FC);
                c->f[0] = ps2::neg(c->f[0]);
                c->f[20] = g.fdiv(c->f[0], c->f[1]);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 10);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2AC0, 0xABFB98);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[20], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                return checkBallForStep210_3();
            }

            // 0xABFBB8
            Result checkBallForStep210_3()
            {
                R.s32(v0, ball());
                return checkBallForStep210_4();
            }

            // 0xABFBBC
            Result checkBallForStep210_4()
            {
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xABFBCC);
                    R.s32(a0, 0u - R.u32(a0));
                }
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s2));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s8));
                delay(0xABFBF0);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                if (int32_t(R.u32(v1)) <= 0)
                {
                    R.s32(v1, 0u - R.u32(v1));
                    R.s32(s7, R.u32(v0) - R.u32(v1));
                }
                else
                {
                    delay(0xABFBF8);
                    R.s32(s7, R.u32(v0) - R.u32(v1));
                }
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xABFC08);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] < c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(v0, ball());
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                    R.u64(at, R.s(v0) < 16384);
                    if (R(at))
                    {
                        R.s32(v0, R.u32(s5) << 2);
                        R.s32(v0, R.u32(v0) + R.u32(s5));
                        R.s32(v0, R.u32(v0) << 3);
                        R.s32(v0, R.u32(v0) + 4096);
                        R.s32(s7, R.u32(s7) - R.u32(v0));
                    }
                }
                return checkBallForStep210_5();
            }

            // 0xABFC54
            Result checkBallForStep210_5()
            {
                if (int32_t(R.u32(s7)) <= 0)
                    return checkBallForStep210_6();
                R.s32(a3, byte(team));
                R.s32(a2, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.s32(a1, byte(slot));
                R.u64(a0, R(v0) | 0x6353);
                R.s32(a2, R.u32(a2) + 10624);
                R.s32(v0, ball());
                R.s32(v1, R.u32(a3) << 4);
                R.s32(a3, R.u32(v1) - R.u32(a3));
                R.s32(v1, R.u32(a1) << 4);
                R.s32(a1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(a3) << 3);
                R.s32(a3, R.u32(v1) - R.u32(a3));
                R.s32(v1, R.u32(a1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(a1, R.u32(a3) << 8);
                R.s32(v1, R.u32(v1) << 3);
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(a1, R(a1) << 56);
                R.u64(a1, R(a1) >> 58);
                R.s32(a2, R.u32(a1) + 148);
                R.s32(a1, R.u32(a2) << 2);
                R.s32(a1, R.u32(a2) - R.u32(a1));
                R.s32(a2, R.u32(a1) << 4);
                multiply(a0, a2);
                R.s32(a1, R.u32(a2) >> 31);
                R.u64(a0, c->hi);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(a0, R.u32(a0) + R.u32(a2));
                R.s32(a0, int32_t(R.u32(a0)) >> 7);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                    return checkSkillThresholdForStep210();
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xABFD0C);
                    R.s32(v0, 0u - R.u32(v0));
                }
                R.u64(at, R.s(v0) < 3008);
                if (!R(at))
                    return checkSkillThresholdForStep210();
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xABFD40);
                R.s32(a2, R.u32(v0) + 6);
                return adjustTurnForStep210();
            }

            // 0xABFD48
            Result checkSkillThresholdForStep210()
            {
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0xAC));
                R.u64(v0, R(v0) & 0x7f);
                R.u64(v0, R.s(v0) < 95);
                if (R(v0))
                {
                    delay(0xABFD54);
                    R.s32(v0, 0x66660000);
                    R.u64(v0, R(v0) | 0x6667);
                    multiply(v0, s3);
                    R.s32(v1, R.u32(s3) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 3);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(a2, R.u32(v0) + 2);
                }
                else
                {
                    R.s32(v0, 0x66660000);
                    R.u64(v0, R(v0) | 0x6667);
                    multiply(v0, s3);
                    R.s32(v1, R.u32(s3) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 3);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    delay(0xABFD7C);
                    R.s32(a2, R.u32(v0) + 4);
                }
                return adjustTurnForStep210();
            }

            // 0xABFDA4
            Result adjustTurnForStep210()
            {
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415d);
                multiply(v0, s7);
                R.s32(v1, R.u32(s7) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s7));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xABFDC8);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                return checkBallForStep210_6();
            }

            // 0xABFDD4
            Result checkBallForStep210_6()
            {
                R.u64(at, R.s(s2) < 33);
                if (R(at))
                {
                    if (int32_t(R.u32(s2)) <= 0)
                        return setBallMotionForStep210();
                    R.s32(v0, 0x590000);
                    R.s32(v1, ball());
                    c->f[1] = g.read<float>(R.u32(v0) + 0x1E70);
                    c->f[2] = g.read<float>(R.u32(v1) + 0x7FC);
                    R.s32(v0, 0x41800000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    R.compare(c->f[2] < c->f[0]);
                    if (!(c->fcr31 & 0x800000))
                        return setBallMotionForStep210();
                    c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                    R.s32(v0, 0x453C0000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    R.compare(c->f[1] <= c->f[0]);
                    if ((c->fcr31 & 0x800000))
                        return setBallMotionForStep210();
                    return scaleMagnitudeForStep210();
                }
                delay(0xABFDD8);
                R.s32(a0, 10240);
                R.u64(s3, R(s2));
                PES6_CALL(0xBBB7F0, 0xAC42E8);
                R.u64(v1, R(v0) & 0xffff);
                R.s32(a0, 20);
                R.s32(v0, g.read<uint16_t>(R.u32(spr) + 0xB0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(R.u32(spr) + 0xB0, R.u32(v0));
                PES6_CALL(randomRange, 0xAC4300);
                R.s32(v0, R.u32(v0) + 40);
                multiply(s2, v0, v1);
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851f);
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
                delay(0xAC4348);
                R.s32(v0, int32_t(R.u32(v1)) >> 1);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 1);
                    R.s32(v0, int32_t(R.u32(v0)) >> 1);
                }
                R.s32(s8, R.u32(s8) + R.u32(v0));
                R.s32(a0, 16);
                PES6_CALL(randomRange, 0xAC435C);
                R.s32(v1, R.u32(v0) + 50);
                R.s32(v0, ball());
                delay(0xAC436C);
                g.write<uint16_t>(R.u32(v0) + 0x6A, R.u32(v1));
                PES6_BACK(0xABFE88);
                return setBallMotionForStep210();
            }

            // 0xABFE30
            Result scaleMagnitudeForStep210()
            {
                if (int32_t(R.u32(s2)) <= 0)
                {
                    delay(0xABFE30);
                    R.s32(v1, 0u - R.u32(s2));
                }
                else
                {
                    R.u64(v1, R(s2));
                }
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(v0) << 2);
                delay(0xABFE50);
                R.s32(v0, int32_t(R.u32(v1)) >> 1);
                if (int32_t(R.u32(v1)) < 0)
                {
                    R.s32(v0, R.u32(v1) + 1);
                    R.s32(v0, int32_t(R.u32(v0)) >> 1);
                }
                delay(0xABFE60);
                R.s32(s8, R.u32(s8) + R.u32(v0));
                if (int32_t(R.u32(s2)) <= 0)
                {
                    R.s32(s2, 0u - R.u32(s2));
                    R.s32(v0, 0u - R.u32(s2));
                }
                else
                {
                    delay(0xABFE68);
                    R.s32(v0, 0u - R.u32(s2));
                }
                delay(0xABFE78);
                R.s32(s2, int32_t(R.u32(v0)) >> 1);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v0, R.u32(v0) + 1);
                    R.s32(s2, int32_t(R.u32(v0)) >> 1);
                }
                return setBallMotionForStep210();
            }

            // 0xABFE88
            Result setBallMotionForStep210()
            {
                R.s32(a1, g.read<uint16_t>(R.u32(spr) + 0xB0));
                R.u64(a2, R(s8));
                R.u64(a0, R(s4));
                R.u64(a3, R(s2));
                PES6_CALL(setBallMotion, 0xABFE94);
                attachBall();
                PES6_CALL(updateCarrier, 0xABFEA8);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 12289);
                if (!R(at))
                    return checkCarrierForStep210();
                R.u64(at, R.s(s2) < 25);
                if (!R(at))
                    return checkCarrierForStep210();
                R.s32(a0, 5);
                PES6_CALL(0x27D650, 0xABFED0);
                return copyTouchAttributesForStep210();
            }

            // 0xABFED8
            Result copyTouchAttributesForStep210()
            {
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xABFED8);
                R.s32(v1, 0x590000);
                R.s32(a3, ball());
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                R.s32(v0, 0x590000);
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v1, 0x55550000);
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                R.u64(v1, R(v1) | 0x5556);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                R.s32(v0, g.read<uint32_t>(R.u32(a3) + 0x50));
                multiply(v1, v0);
                R.s32(a2, R.u32(v0) >> 31);
                R.u64(a1, c->hi);
                R.s32(v0, -3584);
                R.s32(v1, 4);
                R.s32(a1, R.u32(a1) + R.u32(a2));
                R.s32(v0, R.u32(v0) - R.u32(a1));
                g.write<uint32_t>(R.u32(a3) + 0x74, R.u32(v0));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(v1));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xABFF48);
                g.write<uint8_t>(player + movementMode, 0);
                return testActionChangeForStep210();
            }

            // 0xABFF54
            Result testActionChangeForStep210()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xABFF58);
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                delay(0xABFF68);
                R.u64(a0, 0);
                if (!R(v0))
                    return atMotionStartForStep210();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep210();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                if (!R(v0))
                    return atMotionStartForStep210();
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return atMotionStartForStep210();
                R.s32(a0, 1);
                return atMotionStartForStep210();
            }

            // 0xABFFA8
            Result atMotionStartForStep210()
            {
                if (R(a0))
                    return prepareKickMotionForStep210();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xABFFB0);
                if (R(v0))
                    return prepareKickMotionForStep210();
                if (hasBall())
                    return sampleMovementForStep210();
                R.u64(at, R.s(s6) < R.s(s1));
                if (!R(at))
                    return sampleMovementForStep210();
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAC0000);
                if (R(v0))
                    return finishTick();
                return sampleMovementForStep210();
            }

            // 0xABFFC0
            Result prepareKickMotionForStep210()
            {
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xABFFC0);
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, R(s4));
                PES6_CALL(checkRunSpeed, 0xABFFD0);
                delay(0xABFFD8);
                R.s32(v0, half(travel));
                return checkDribbleMotionForStep210();
            }

            // 0xAC0010
            Result sampleMovementForStep210()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xAC001C);
                    R.u64(at, R.s(s1) < 20);
                    if (!R(at))
                    {
                        delay(0xAC0028);
                        R.s32(v0, ball());
                        R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                        R.u64(a0, R(s4));
                        PES6_CALL(checkRunSpeed, 0xAC4390);
                        PES6_BACK(0xAC0030);
                    }
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return continueDribbleForStep210_3();
            }

            // 0xAC004C
            Result continueDribbleForStep210_3()
            {
                R.s32(v0, half(travel));
                return checkDribbleMotionForStep210();
            }

            // 0xAC0050
            Result checkDribbleMotionForStep210()
            {
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(checkDribbleMotion, 0xAC0054);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC005C);
                return finishTick();
            }

            // 0xAC4374
            Result checkCarrierForStep210()
            {
                R.s32(v0, 0x590000);
                R.s32(a0, 11);
                g.write<uint8_t>(R.u32(v0) + 0x1E4C, 0);
                PES6_CALL(0x27D650, 0xAC437C);
                PES6_BACK(0xABFED8);
                return copyTouchAttributesForStep210();
            }

            // 0xAC006C
            Result steerRunStep212()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xAC006C);
                if (hasBall())
                {
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    R.s32(v1, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                    R.s32(v0, R.u32(v0) - 18);
                    R.u64(v0, R.s(s1) < R.s(v0));
                    if (!R(v0))
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                        c->f[13] = g.read<float>(player + posZ);
                        loadBearingTarget();
                        PES6_CALL(bearingBetween, 0xAC00D0);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 0x590000);
                        R.s32(v1, word(info));
                        R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                        R.s32(v1, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v1) + R.u32(v0));
                        R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                        R.s32(a0, R.u32(v0) - R.u32(s1));
                        PES6_CALL(0xA1FE80, 0xAC00FC);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(0xAB3B70, 0xAC010C);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return turnToDesiredTravelForStep212();
            }

            // 0xAC0118
            Result turnToDesiredTravelForStep212()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC011C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xAC0124);
                if (!R(v0))
                    return checkRunSpeedForStep212();
                R.s32(v1, word(info));
                R.s32(v0, 463);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return checkCarrierForStep212();
                R.s32(v0, 394);
                if (R(v1) == R(v0))
                    return checkCarrierForStep212();
                R.s32(v0, 374);
                if (R(v1) == R(v0))
                    return checkCarrierForStep212();
                return checkBallStateForStep212();
            }

            // 0xAC0160
            Result checkBallStateForStep212()
            {
                R.s32(v0, 375);
                if (R(v1) == R(v0))
                    return checkCarrierForStep212();
                R.s32(v0, 464);
                if (R(v1) == R(v0))
                    return checkCarrierForStep212();
                R.s32(v0, half(desiredFacing));
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(checkBallState, 0xAC0184);
                if (!R(v0))
                    return checkRunSpeedForStep212();
                R.s32(a0, word(info));
                R.s32(v0, 1);
                R.s32(a1, half(facing));
                R.u64(t0, R(v0));
                R.s32(a3, -1);
                R.s32(v1, 780);
                R.s32(t1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(t1)) SET_GPR_VEC(c, t0, g.reg128(a3));
                R.s32(a2, R.u32(t0) << 1);
                R.s32(a2, R.u32(a2) + R.u32(t0));
                R.s32(a2, R.u32(a2) << 13);
                R.s32(a2, R.u32(a1) - R.u32(a2));
                delay(0xAC01C8);
                R.u64(s6, R(a2) & 0xffff);
                if (R(a0) == R(v1))
                    return turnTowardForStep212_3();
                return turnTowardForStep212();
            }

            // 0xAC01D0
            Result turnTowardForStep212()
            {
                R.s32(v1, 782);
                if (R(a0) != R(v1))
                {
                    R.s32(v1, 268);
                    if (R(a0) == R(v1))
                        return updateTravelForStep212();
                    R.s32(v1, 476);
                    if (R(a0) == R(v1))
                        return updateTravelForStep212();
                    R.s32(v1, 483);
                    if (R(a0) == R(v1))
                        return updateTravelForStep212();
                    return turnTowardForStep212_2();
                }
                delay(0xAC01D4);
                R.s32(a0, half(desiredTravel));
                R.s32(a2, 25088);
                PES6_CALL(turnToward, 0xAC02C8);
                R.u64(s6, R(v0) & 0xffff);
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(a0, R.u32(v0) << 1);
                PES6_CALL(randomRange, 0xAC02DC);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 4864);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                delay(0xAC02FC);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                return checkBallForStep212();
            }

            // 0xAC0200
            Result turnTowardForStep212_2()
            {
                R.s32(v1, 783);
                if (R(a0) == R(v1))
                {
                    delay(0xAC0204);
                    if (R(t1)) SET_GPR_VEC(c, v0, g.reg128(a3));
                    R.s32(a0, half(desiredTravel));
                    R.s32(v1, R.u32(v0) << 1);
                    R.s32(a2, 11264);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.s32(v0, R.u32(v0) << 12);
                    R.s32(v0, R.u32(a1) - R.u32(v0));
                    R.u64(a1, R(v0) & 0xffff);
                    PES6_CALL(turnToward, 0xAC0274);
                    R.u64(s6, R(v0) & 0xffff);
                    R.s32(v0, R.u32(s3) << 2);
                    R.s32(v0, R.u32(v0) + R.u32(s3));
                    R.s32(a0, R.u32(v0) << 1);
                    PES6_CALL(randomRange, 0xAC0288);
                    delay(0xAC0290);
                    R.s32(s2, R.u32(v0) + 4096);
                    return checkBallForStep212();
                }
                R.s32(v0, 781);
                if (R(a0) == R(v0))
                    return randomRangeForStep212();
                R.s32(v0, 784);
                if (R(a0) == R(v0))
                    return randomRangeForStep212();
                R.s32(v0, 490);
                if (R(a0) != R(v0))
                {
                    delay(0xAC0230);
                    R.s32(a0, half(desiredTravel));
                    R.s32(a2, 25088);
                    PES6_CALL(turnToward, 0xAC0344);
                    R.u64(s6, R(v0) & 0xffff);
                    R.s32(v0, R.u32(s3) << 2);
                    R.s32(v0, R.u32(v0) + R.u32(s3));
                    R.s32(a0, R.u32(v0) << 1);
                    PES6_CALL(randomRange, 0xAC0358);
                    R.s32(s2, R.u32(v0) + 4608);
                    return checkBallForStep212();
                }
                delay(0xAC0228);
                R.s32(v0, R.u32(s3) << 2);
                R.s32(a0, R.u32(v0) + R.u32(s3));
                PES6_CALL(randomRange, 0xAC0238);
                delay(0xAC0240);
                R.s32(s2, R.u32(v0) + 256);
                return checkBallForStep212();
            }

            // 0xAC0248
            Result randomRangeForStep212()
            {
                R.s32(v0, R.u32(s3) << 2);
                R.s32(a0, R.u32(v0) + R.u32(s3));
                PES6_CALL(randomRange, 0xAC024C);
                delay(0xAC0254);
                R.s32(s2, R.u32(v0) + 1024);
                return checkBallForStep212();
            }

            // 0xAC0298
            Result updateTravelForStep212()
            {
                R.s32(a0, half(desiredTravel));
                R.u64(a3, R(t1) ^ 0x1);
                R.s32(a2, 26624);
                PES6_CALL(0x9B3190, 0xAC02A0);
                R.u64(s6, R(v0) & 0xffff);
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(a0, R.u32(v0) + 512);
                PES6_CALL(randomRange, 0xAC02B8);
                delay(0xAC02C0);
                R.s32(s2, R.u32(v0) + 2048);
                return checkBallForStep212();
            }

            // 0xAC0304
            Result turnTowardForStep212_3()
            {
                R.s32(a0, half(desiredTravel));
                R.s32(a2, 25088);
                PES6_CALL(turnToward, 0xAC0308);
                R.u64(s6, R(v0) & 0xffff);
                R.s32(v0, R.u32(s3) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s3));
                R.s32(a0, R.u32(v0) << 1);
                PES6_CALL(randomRange, 0xAC031C);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 4864);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                delay(0xAC033C);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                return checkBallForStep212();
            }

            // 0xAC0364
            Result checkBallForStep212()
            {
                R.s32(v1, ball());
                R.s32(v0, 0x40400000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.read<float>(R.u32(v1) + 0x30);
                c->f[0] = g.fdiv(c->f[0], c->f[1]);
                c->f[0] = FPU_ABS_S(c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0xAA2B40, 0xAC0384);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                PES6_CALL(0xA0EB90, 0xAC0394);
                delay(0xAC039C);
                R.s32(v1, int32_t(R.u32(v0)) >> 2);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v0, R.u32(v0) + 3);
                    R.s32(v1, int32_t(R.u32(v0)) >> 2);
                }
                R.s32(v0, ball());
                R.s32(a0, R.u32(s2) + R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(a1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(a1) << 4);
                R.s32(v0, 0x51EB0000);
                R.s32(a1, R.u32(v1) - R.u32(a1));
                R.u64(v0, R(v0) | 0x851f);
                R.s32(v1, R.u32(a1) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(a1, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                R.s32(v0, int32_t(R.u32(v1)) >> 5);
                R.s32(v0, R.u32(v0) + R.u32(a1));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = ps2::add(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(minSigned, 0xAC041C);
                R.s32(a3, byte(team));
                R.s32(a2, 0x590000);
                R.s32(v1, 0xB30F0000);
                R.u64(s8, R(v0));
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
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                    return checkBallForStep212_2();
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xAC04D4);
                    R.s32(v0, 0u - R.u32(v0));
                }
                R.u64(at, R.s(v0) < 1504);
                if (!R(at))
                    return checkBallForStep212_2();
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(0xAA2AC0, 0xAC04EC);
                R.u64(s2, R(v0));
                R.u64(at, R.s(s2) < 33);
                if (!R(at))
                {
                    R.s32(s2, 32);
                }
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a1)) <= 0)
                {
                    delay(0xAC051C);
                    R.s32(a1, 0u - R.u32(a1));
                }
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415d);
                multiply(v0, a1);
                R.s32(v1, R.u32(a1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(a1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA2AC0, 0xAC0548);
                R.s32(v0, R.u32(s2) + R.u32(v0));
                delay(0xAC0554);
                R.s32(s2, int32_t(R.u32(v0)) >> 1);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v0, R.u32(v0) + 1);
                    R.s32(s2, int32_t(R.u32(v0)) >> 1);
                }
                R.u64(a0, R(s2));
                PES6_CALL(randomRange, 0xAC0564);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, s3);
                R.s32(a0, R.u32(s3) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(s2));
                delay(0xAC0590);
                R.s32(s2, R.u32(v1) + R.u32(v0));
                return checkBallForStep212_3();
            }

            // 0xAC0598
            Result checkBallForStep212_2()
            {
                R.u64(a0, R(s5) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xAC059C);
                if (!R(v0))
                {
                    delay(0xAC05A4);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(randomRange, 0xAC45B4);
                    R.s32(v1, ball());
                    R.s32(v0, R.u32(v0) + 80);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    R.s32(v0, 0x433C0000);
                    c->f[2] = std::bit_cast<float>(R.u32(v0));
                    c->f[3] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    R.s32(v0, 0x438C0000);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x30);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[1] = g.fdiv(c->f[1], c->f[2]);
                    c->f[1] = ps2::neg(c->f[1]);
                    c->f[1] = ps2::mul(c->f[1], c->f[3]);
                    c->f[0] = g.fdiv(c->f[1], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                    delay(0xAC4600);
                    R.s32(a2, byte(team));
                    PES6_BACK(0xAC0678);
                }
                else
                {
                    R.s32(s2, ball());
                    c->f[0] = g.read<float>(R.u32(s2) + 0x30);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(s7, std::bit_cast<uint32_t>(c->f[0]));
                    if (int32_t(R.u32(s7)) <= 0)
                    {
                        delay(0xAC05C0);
                        R.s32(s7, 0u - R.u32(s7));
                    }
                    delay(0xAC05C8);
                    R.s32(a0, int32_t(R.u32(s5)) >> 3);
                    if (int32_t(R.u32(s5)) < 0)
                    {
                        R.s32(v0, R.u32(s5) + 7);
                        R.s32(a0, int32_t(R.u32(v0)) >> 3);
                    }
                    PES6_CALL_NOP(randomRange, 0xAC05D8);
                    R.s32(a0, 40);
                    R.s32(v1, g.read<uint32_t>(R.u32(s2) + 0x50));
                    R.s32(a0, R.u32(a0) - R.u32(v0));
                    c->f[1] = std::bit_cast<float>(R.u32(a0));
                    R.s32(v0, 0xAE4C0000);
                    c->f[0] = g.read<float>(R.u32(s2) + 0x7FC);
                    R.u64(v0, R(v0) | 0x415d);
                    c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                    R.s32(a1, R.u32(v1) + R.u32(s7));
                    c->f[0] = ps2::neg(c->f[0]);
                    c->f[20] = g.fdiv(c->f[0], c->f[1]);
                    multiply(v0, a1);
                    R.s32(v1, R.u32(a1) >> 31);
                    R.u64(v0, c->hi);
                    R.u64(a0, R(s4));
                    R.s32(v0, R.u32(v0) + R.u32(a1));
                    R.s32(v0, int32_t(R.u32(v0)) >> 10);
                    R.s32(a1, R.u32(v0) + R.u32(v1));
                    PES6_CALL(0xAA2AC0, 0xAC0628);
                    c->f[1] = std::bit_cast<float>(R.u32(v0));
                    c->f[0] = g.read<float>(R.u32(s2) + 0x30);
                    c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                    c->f[1] = ps2::add(c->f[20], c->f[1]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                    R.s32(s2, std::bit_cast<uint32_t>(c->f[1]));
                    if (int32_t(R.u32(v0)) <= 0)
                    {
                        delay(0xAC0650);
                        R.s32(v0, 0u - R.u32(v0));
                    }
                    delay(0xAC0658);
                    R.s32(a1, int32_t(R.u32(v0)) >> 1);
                    if (int32_t(R.u32(v0)) < 0)
                    {
                        R.s32(v0, R.u32(v0) + 1);
                        R.s32(a1, int32_t(R.u32(v0)) >> 1);
                    }
                    R.u64(a0, R(s4));
                    PES6_CALL(0xAA2B40, 0xAC0668);
                    R.s32(s8, R.u32(s8) + R.u32(v0));
                    R.s32(a2, byte(team));
                }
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
                R.s32(v1, R.u32(v1) + 148);
                R.s32(v1, 0u - R.u32(v1));
                R.s32(a1, R.u32(v1) << 6);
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
                R.compare(c->f[0] <= c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(a0, 3);
                    PES6_CALL(randomRange, 0xAC070C);
                    R.s32(v0, R.u32(v0) + 4);
                    multiply(s2, v0, v1);
                    R.s32(v0, 0x66660000);
                    R.u64(v0, R(v0) | 0x6667);
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 2);
                    R.s32(s2, R.u32(v0) + R.u32(v1));
                }
                R.s32(v1, ball());
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851f);
                R.s32(a0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s8));
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(minSigned, 0xAC0778);
                R.u64(s8, R(v0));
                return checkBallForStep212_3();
            }

            // 0xAC0784
            Result checkBallForStep212_3()
            {
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(a0)) <= 0)
                {
                    delay(0xAC0798);
                    R.s32(a0, 0u - R.u32(a0));
                }
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(v1, R.u32(s2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s2));
                R.s32(v1, R.u32(v1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(s2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(s8));
                delay(0xAC07BC);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                if (int32_t(R.u32(v1)) <= 0)
                {
                    R.s32(v1, 0u - R.u32(v1));
                    R.s32(s7, R.u32(v0) - R.u32(v1));
                }
                else
                {
                    delay(0xAC07C4);
                    R.s32(s7, R.u32(v0) - R.u32(v1));
                }
                R.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xAC07D4);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] < c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(v0, ball());
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                    R.u64(at, R.s(v0) < 18432);
                    if (R(at))
                    {
                        R.s32(v0, R.u32(s5) << 2);
                        R.s32(v0, R.u32(v0) + R.u32(s5));
                        R.s32(v0, R.u32(v0) << 3);
                        R.s32(v0, R.u32(v0) + 4096);
                        R.s32(s7, R.u32(s7) - R.u32(v0));
                    }
                }
                return checkBallForStep212_4();
            }

            // 0xAC0820
            Result checkBallForStep212_4()
            {
                if (int32_t(R.u32(s7)) <= 0)
                    return setBallMotionForStep212();
                R.s32(a3, byte(team));
                R.s32(a2, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.s32(a1, byte(slot));
                R.u64(a0, R(v0) | 0x6353);
                R.s32(a2, R.u32(a2) + 10624);
                R.s32(v0, ball());
                R.s32(v1, R.u32(a3) << 4);
                R.s32(a3, R.u32(v1) - R.u32(a3));
                R.s32(v1, R.u32(a1) << 4);
                R.s32(a1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(a3) << 3);
                R.s32(a3, R.u32(v1) - R.u32(a3));
                R.s32(v1, R.u32(a1) << 3);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(a1, R.u32(a3) << 8);
                R.s32(v1, R.u32(v1) << 3);
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(a1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(a1, R(a1) << 56);
                R.u64(a1, R(a1) >> 58);
                R.s32(a2, R.u32(a1) + 148);
                R.s32(a1, R.u32(a2) << 2);
                R.s32(a1, R.u32(a2) - R.u32(a1));
                R.s32(a2, R.u32(a1) << 4);
                multiply(a0, a2);
                R.s32(a1, R.u32(a2) >> 31);
                R.u64(a0, c->hi);
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(a0, R.u32(a0) + R.u32(a2));
                R.s32(a0, int32_t(R.u32(a0)) >> 7);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                    return checkSkillThresholdForStep212();
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xAC08D8);
                    R.s32(v0, 0u - R.u32(v0));
                }
                R.u64(at, R.s(v0) < 3008);
                if (!R(at))
                    return checkSkillThresholdForStep212();
                R.s32(v0, 0x66660000);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, s3);
                R.s32(v1, R.u32(s3) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xAC090C);
                R.s32(a2, R.u32(v0) + 5);
                return adjustTurnForStep212();
            }

            // 0xAC0914
            Result checkSkillThresholdForStep212()
            {
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0xAC));
                R.u64(v0, R(v0) & 0x7f);
                R.u64(v0, R.s(v0) < 95);
                if (R(v0))
                {
                    delay(0xAC0920);
                    R.s32(v0, 0x66660000);
                    R.u64(v0, R(v0) | 0x6667);
                    multiply(v0, s3);
                    R.s32(v1, R.u32(s3) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 3);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    R.s32(a2, R.u32(v0) + 2);
                }
                else
                {
                    R.s32(v0, 0x66660000);
                    R.u64(v0, R(v0) | 0x6667);
                    multiply(v0, s3);
                    R.s32(v1, R.u32(s3) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 3);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    delay(0xAC0948);
                    R.s32(a2, R.u32(v0) + 4);
                }
                return adjustTurnForStep212();
            }

            // 0xAC0970
            Result adjustTurnForStep212()
            {
                R.s32(v0, 0xAE4C0000);
                R.u64(v0, R(v0) | 0x415d);
                multiply(v0, s7);
                R.s32(v1, R.u32(s7) >> 31);
                R.u64(v0, c->hi);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(s7));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAA24E0, 0xAC0994);
                R.s32(s2, R.u32(s2) + R.u32(v0));
                return setBallMotionForStep212();
            }

            // 0xAC09A0
            Result setBallMotionForStep212()
            {
                R.u64(a2, R(s8));
                R.u64(a0, R(s4));
                R.u64(a1, R(s6));
                R.u64(a3, R(s2));
                PES6_CALL(setBallMotion, 0xAC09AC);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC09C0);
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 12289);
                if (!R(at))
                    return checkCarrierForStep212_2();
                R.u64(at, R.s(s2) < 25);
                if (!R(at))
                    return checkCarrierForStep212_2();
                R.s32(a0, 5);
                PES6_CALL(0x27D650, 0xAC09E8);
                return copyTouchAttributesForStep212();
            }

            // 0xAC09F0
            Result copyTouchAttributesForStep212()
            {
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC09F0);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                R.s32(a0, 0u - R.u32(a0));
                R.s32(v1, 783);
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0) != R(v1))
                {
                    delay(0xAC0A24);
                    R.s32(a0, 1024);
                    PES6_CALL_NOP(randomRange, 0xAC0A58);
                    R.s32(v1, ball());
                    R.s32(a0, -3072);
                    R.s32(v0, R.u32(a0) - R.u32(v0));
                    g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(v0));
                }
                else
                {
                    R.s32(a0, 1024);
                    PES6_CALL(randomRange, 0xAC0A2C);
                    R.s32(v1, -3072);
                    R.s32(v0, R.u32(v1) - R.u32(v0));
                    delay(0xAC0A3C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (int32_t(R.u32(v0)) < 0)
                    {
                        R.s32(v0, R.u32(v0) + 1);
                        R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    }
                    R.s32(v0, ball());
                    delay(0xAC0A50);
                    g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                }
                R.s32(v0, ball());
                R.s32(a3, 4);
                R.u64(a2, R(s6) & 0xffff);
                R.s32(a1, 0x10000);
                R.s32(v1, 0x8001);
                R.s32(a0, 128);
                g.write<uint8_t>(R.u32(v0) + 0x62, R.u32(a3));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                g.write(R.u32(v0) + 0x14, c->f[0]);
                R.s32(a3, half(facing));
                R.s32(v0, ball());
                R.s32(a2, R.u32(a3) - R.u32(a2));
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.u64(a1, R(a1) & 0xffff);
                R.u64(v1, R.s(a1) < R.s(v1));
                g.write<uint8_t>(R.u32(v0) + 0x6C, R.u32(v1));
                PES6_CALL(randomRange, 0xAC0AB0);
                R.s32(v1, R.u32(v0) + 128);
                R.u64(a1, R(s6));
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                g.write<uint16_t>(R.u32(v0) + 0x6A, R.u32(v1));
                PES6_CALL(steerMotion, 0xAC0AC8);
                return checkRunSpeedForStep212();
            }

            // 0xAC0AD0
            Result checkRunSpeedForStep212()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    if (!hasBall())
                    {
                        delay(0xAC0AE8);
                        R.s32(v0, 3);
                        delay(0xAC4620);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                        PES6_BACK(0xAC0AF0);
                    }
                    R.s32(v0, 0x590000);
                    R.s32(v1, 0x590000);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    delay(0xAC0AFC);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (int32_t(R.u32(v0)) < 0)
                    {
                        R.s32(v1, R.u32(v0) >> 1);
                        R.u64(v0, R(v0) & 0x1);
                        R.u64(v1, R(v1) | R(v0));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        c->f[0] = ps2::add(c->f[0], c->f[0]);
                    }
                    else
                    {
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        delay(0xAC0B08);
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    }
                    R.compare(c->f[1] < c->f[0]);
                    if (!(c->fcr31 & 0x800000))
                    {
                        R.s32(v0, ball());
                        R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                        R.u64(a0, R(s4));
                        PES6_CALL(checkRunSpeed, 0xAC0B40);
                    }
                }
                return checkDribbleMotionForStep212();
            }

            // 0xAC0B48
            Result checkDribbleMotionForStep212()
            {
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xAC0B48);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC0B54);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC0B5C);
                if (R(v0))
                    return prepareKickMotionForStep212();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return usesImmediateMotionSpeedForStep212();
                R.s32(a1, half(desiredTravel));
                R.s32(a0, half(facing));
                PES6_CALL(coarseDistance, 0xAC0B8C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 9);
                if (R(at))
                    return prepareKickMotionForStep212();
                return usesImmediateMotionSpeedForStep212();
            }

            // 0xAC0BA4
            Result usesImmediateMotionSpeedForStep212()
            {
                R.s32(v0, word(info));
                R.s32(a0, g.read<uint16_t>(R.u32(v0) + 0x30));
                PES6_CALL(usesImmediateMotionSpeed, 0xAC0BA8);
                if (R(v0))
                    return sampleMovementForStep212();
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                    return sampleMovementForStep212();
                return continueDribbleForStep212();
            }

            // 0xAC0BC4
            Result continueDribbleForStep212()
            {
                R.s32(v0, half(travel));
                return startKickForStep212();
            }

            // 0xAC0BC8
            Result startKickForStep212()
            {
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(startKick, 0xAC0BCC);
                if (!R(v0))
                {
                    R.s32(v0, word(info));
                    R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                    R.s32(v0, R.u32(v0) << 1);
                    R.u64(at, R.s(v0) < R.s(s1));
                    if (R(at))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(eightWayHeading, 0xAC0BF8);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a0, R(v0));
                        PES6_CALL(coarseDistance, 0xAC0C04);
                        R.u64(v0, R(v0) & 0xffff);
                        R.u64(at, R.s(v0) < 15);
                        if (!R(at))
                        {
                            R.u64(a0, R(s4));
                            PES6_CALL(tryDribbleTransition, 0xAC0C1C);
                        }
                    }
                }
                return finishTick();
            }

            // 0xAC43A0
            Result checkCarrierForStep212()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xBC3950, 0xAC43A0);
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                c->f[13] = g.read<float>(player + posZ);
                loadBearingTarget();
                PES6_CALL(bearingBetween, 0xAC43C8);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC43D8);
                R.s32(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 7759);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0))
                {
                    delay(0xAC4400);
                    R.s32(a0, 1);
                }
                else
                {
                    R.s32(v0, 23);
                    divide(int32_t(R.u32(v1)), int32_t(R.u32(v0)));
                    R.u64(a0, c->hi);
                }
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 6736);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(a0, 10);
                R.s32(s5, R.u32(v0) + R.u32(v1));
                PES6_CALL(0x2AE670, 0xAC442C);
                R.s32(a3, byte(team));
                R.s32(a2, 0x590000);
                R.s32(v1, 0xB30F0000);
                R.s32(a1, byte(slot));
                R.s32(a2, R.u32(a2) + 10624);
                R.u64(v1, R(v1) | 0x6353);
                R.s32(s3, ball());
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
                R.s32(a1, R.u32(a0) + 148);
                R.s32(a0, R.u32(a1) << 5);
                R.s32(a0, R.u32(a1) - R.u32(a0));
                R.s32(a1, R.u32(a0) << 3);
                multiply(v1, a1);
                R.s32(a0, R.u32(a1) >> 31);
                R.u64(v1, c->hi);
                c->f[0] = g.read<float>(R.u32(s3) + 0x14);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, int32_t(R.u32(v1)) >> 7);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] <= c->f[1]);
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xAC0AD0);
                }
                else
                {
                    R.s32(s2, R.u32(v0) << 2);
                    R.s32(v0, R.u32(s2) + R.u32(s3));
                    c->f[1] = g.read<float>(R.u32(v0) + 0x47C);
                    c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                    c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                    R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a0, R(s4));
                    PES6_CALL(distanceSquaredTo, 0xAC44F4);
                    R.s32(v1, R.u32(s2) + R.u32(s3));
                    R.u64(a0, R(s5));
                    c->f[1] = g.read<float>(R.u32(v1) + 0x47C);
                    c->f[0] = g.read<float>(R.u32(v1) + 0xB7C);
                    c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                    R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(s2, R(v0));
                    PES6_CALL(distanceSquaredTo, 0xAC451C);
                    R.u64(at, R(s2) < R(v0));
                    if (!R(at))
                    {
                        PES6_BACK(0xAC0AD0);
                    }
                    else
                    {
                        R.s32(a0, 5);
                        PES6_CALL(0x27D650, 0xAC4530);
                        R.s32(v0, 0x590000);
                        R.s32(a0, byte(actorId));
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                        if (R(a0) != R(v0))
                        {
                            PES6_CALL_NOP(0x27D4E0, 0xAC454C);
                        }
                        R.u64(a0, R(s4));
                        R.s32(a1, 5);
                        PES6_CALL(switchPlayer, 0xAC4558);
                        R.s32(a1, byte(team));
                        R.s32(a3, 0x590000);
                        R.s32(a3, R.u32(a3) + 7783);
                        R.s32(a2, 1);
                        R.s32(v1, 0x590000);
                        R.s32(a0, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a1, R.u32(a3) + R.u32(a1));
                        g.write<uint8_t>(R.u32(a1), 0);
                        R.s32(a1, byte(team));
                        R.u64(a1, R(a1) ^ 0x1);
                        R.s32(a1, R.u32(a3) + R.u32(a1));
                        g.write<uint8_t>(R.u32(a1), R.u32(a2));
                        R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                        R.s32(a1, byte(actorId));
                        R.s32(v1, 0u - R.u32(v1));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        g.write<uint8_t>(R.u32(a0) + 0x1E4C, R.u32(a1));
                        c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        delay(0xAC45AC);
                        g.write(R.u32(v0) + 0x26D8, c->f[0]);
                        PES6_BACK(0xAC0AD0);
                    }
                }
                return checkRunSpeedForStep212();
            }

            // 0xAC4608
            Result checkCarrierForStep212_2()
            {
                R.s32(v0, 0x590000);
                R.s32(a0, 11);
                g.write<uint8_t>(R.u32(v0) + 0x1E4C, 0);
                PES6_CALL(0x27D650, 0xAC4610);
                PES6_BACK(0xAC09F0);
                return copyTouchAttributesForStep212();
            }

            // 0xAC4628
            Result prepareKickMotionForStep212()
            {
                R.u64(a0, R(s4));
                PES6_CALL(prepareKickMotion, 0xAC4628);
                delay(0xAC4630);
                R.s32(v0, half(travel));
                PES6_BACK(0xAC0BC8);
                return startKickForStep212();
            }

            // 0xAC4638
            Result sampleMovementForStep212()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAC4638);
                PES6_BACK(0xAC0BC4);
                return continueDribbleForStep212();
            }

            // 0xAC0C2C
            Result selectNextMotionStep213()
            {
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return turnToDesiredTravelForStep213();
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.u64(a2, 0);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a1, R(v0) ^ 0x1);
                PES6_CALL(0xAB98A0, 0xAC0C48);
                if (R(v0))
                    return finishTick();
                return turnToDesiredTravelForStep213();
            }

            // 0xAC0C58
            Result turnToDesiredTravelForStep213()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC0C5C);
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xAC0C64);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xAC0C78);
                    if (R(v0))
                    {
                        R.s32(a2, byte(team));
                        R.s32(a0, 0x590000);
                        R.s32(v1, byte(slot));
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(s2, half(desiredTravel));
                        R.s32(a1, 40);
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC0CD4);
                        R.s32(v1, byte(touchCounter));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a1) << 1);
                        R.u64(a0, R(s4));
                        R.s32(v0, R.u32(v0) + R.u32(a1));
                        R.s32(a1, R.u32(v0) + 6912);
                        R.s32(v0, R.u32(v1) << 9);
                        R.s32(s3, R.u32(v0) + R.u32(a1));
                        PES6_CALL(checkSidePlayers, 0xAC0CFC);
                        R.s32(a2, R.u32(v0) + R.u32(s3));
                        R.u64(a0, R(s4));
                        R.u64(a1, R(s2));
                        PES6_CALL(0xAA2C30, 0xAC0D0C);
                        R.u64(s3, R(v0));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xAC0D18);
                        R.u64(a1, R(s3) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xAC0D28);
                        R.u64(a3, R(v0));
                        R.u64(a1, R(s2));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xAC0D40);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xAC0D54);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xAC0D5C);
                        R.s32(v1, ball());
                        R.s32(a2, 4);
                        R.s32(a0, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a2));
                        R.s32(v1, ball());
                        c->f[0] = g.read<float>(R.u32(v1) + 0x7FC);
                        g.write(R.u32(v1) + 0x14, c->f[0]);
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC0DD4);
                        R.s32(a0, R.u32(v0) << 3);
                        R.s32(v1, -2048);
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(a0, R.u32(v1) - R.u32(a0));
                        R.s32(v0, 0x66660000);
                        R.s32(v1, R.u32(a0) << 3);
                        R.u64(v0, R(v0) | 0x6667);
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        R.s32(v1, R.u32(v1) << 1);
                        multiply(v0, v1);
                        R.s32(a0, R.u32(v1) >> 31);
                        R.u64(v1, c->hi);
                        R.s32(v0, ball());
                        R.s32(v1, int32_t(R.u32(v1)) >> 2);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        g.write<uint32_t>(R.u32(v0) + 0x74, R.u32(v1));
                        R.s32(v0, byte(touchCounter));
                        if (!R(v0))
                        {
                            delay(0xAC0E24);
                            R.s32(a1, half(desiredTravel));
                            R.u64(a0, R(s4));
                            PES6_CALL(steerMotion, 0xAC0E80);
                        }
                        else
                        {
                            R.s32(a0, word(info));
                            R.s32(a1, 473);
                            R.s32(a2, 2);
                            PES6_CALL(setMotion, 0xAC0E34);
                            R.s32(a2, word(info));
                            R.s32(a1, 1);
                            R.s32(v1, -1);
                            R.s32(v0, half(desiredTravel));
                            R.s32(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                            if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v1));
                            R.s32(v1, R.u32(a1) << 1);
                            R.s32(v1, R.u32(v1) + R.u32(a1));
                            R.s32(v1, R.u32(v1) << 10);
                            R.u64(v1, R(v1) & 0xffff);
                            R.s32(v0, R.u32(v0) + R.u32(v1));
                            g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                            R.s32(a1, half(desiredTravel));
                            R.u64(a0, R(s4));
                            PES6_CALL(steerMotion, 0xAC0E70);
                        }
                        R.s32(v0, 0x590000);
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                    }
                }
                return checkAnimationForStep213();
            }

            // 0xAC0E90
            Result checkAnimationForStep213()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                    return sampleMovementForStep213();
                R.s32(v1, word(info));
                R.s32(v0, 473);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return sampleMovementForStep213();
                return testActionChangeForStep213();
            }

            // 0xAC0EB0
            Result testActionChangeForStep213()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC0EB4);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return finishTick();
                R.s32(v0, ball());
                R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.s32(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xAC0ED0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 49);
                if (!R(at))
                    return checkQueueForStep213();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return checkQueueForStep213();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at))
                    return checkQueueForStep213();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAC0F10);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAC0F18);
                return finishTick();
            }

            // 0xAC0F28
            Result checkQueueForStep213()
            {
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return startKickForStep213();
                R.s32(v1, word(info));
                R.s32(v0, 473);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return startKickForStep213();
                R.s32(v0, R.u32(s0) - 2);
                R.u64(at, R.s(s1) < R.s(v0));
                if (!R(at))
                    return startKickForStep213();
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (R(v0))
                    return startKickForStep213();
                g.write<uint8_t>(player + actionClass, controlBall);
                delay(0xAC0F70);
                setStep(0);
                return finishTick();
            }

            // 0xAC4648
            Result sampleMovementForStep213()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAC4648);
                R.u64(at, R.s(s1) < 22);
                if (!R(at))
                {
                    delay(0xAC4654);
                    R.s32(v0, ball());
                    R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                    R.u64(a0, R(s4));
                    PES6_CALL(checkRunSpeed, 0xAC4680);
                    PES6_BACK(0xAC465C);
                }
                if (hasBall())
                {
                    PES6_BACK(0xAC0EB0);
                }
                else
                {
                    R.s32(v0, 3);
                    delay(0xAC4674);
                    g.write<uint8_t>(player + movementMode, R.u32(v0));
                    PES6_BACK(0xAC0EB0);
                }
                return testActionChangeForStep213();
            }

            // 0xAC4690
            Result startKickForStep213()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC4690);
                if (R(v0))
                {
                    PES6_BACK(0xAC19C4);
                }
                else
                {
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0xAC46A0);
                    if (!R(v0))
                    {
                        PES6_BACK(0xAC19C4);
                    }
                    else
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(prepareKickMotion, 0xAC46B0);
                        PES6_BACK(0xAC19C4);
                    }
                }
                return finishTick();
            }

            // 0xAC0F78
            Result recoverContactStep216()
            {
                if (!hasBall())
                    return updateTurnForStep216();
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 10);
                R.u64(v0, R.s(s1) < R.s(v0));
                if (R(v0))
                    return updateTurnForStep216();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                loadTravelTarget();
                PES6_CALL(angleTo, 0xAC0FD0);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC0FE0);
                return testMotionFrameForStep216();
            }

            // 0xAC0FE8
            Result testMotionFrameForStep216()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xAC0FE8);
                if (R(v0))
                {
                    delay(0xAC0FF0);
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xAC46D8);
                    if (!R(v0))
                    {
                        PES6_BACK(0xAC0FF8);
                    }
                    else
                    {
                        R.s32(v0, half(brakingTurn));
                        R.s32(a0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(a1, 40);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, ball());
                        c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                        g.write(R.u32(v0) + 0x14, c->f[0]);
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC4744);
                        R.s32(v1, byte(touchCounter));
                        R.s32(a0, 99);
                        R.s32(a1, R.u32(a0) - R.u32(v0));
                        R.s32(v0, R.u32(a1) << 1);
                        R.u64(a0, R(s4));
                        R.s32(v0, R.u32(v0) + R.u32(a1));
                        R.s32(a1, R.u32(v0) + 5888);
                        R.s32(v0, R.u32(v1) << 1);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        R.s32(v0, R.u32(v0) << 7);
                        R.s32(s2, R.u32(v0) + R.u32(a1));
                        PES6_CALL(checkSidePlayers, 0xAC4774);
                        R.s32(s2, R.u32(v0) + R.u32(s2));
                        R.s32(v0, byte(touchCounter));
                        if (!R(v0))
                        {
                            delay(0xAC4784);
                            R.u64(a0, R(s4));
                            PES6_CALL_NOP(0xA98FD0, 0xAC48B4);
                            delay(0xAC48BC);
                            R.s32(s2, R.u32(s2) + R.u32(v0));
                            PES6_BACK(0xAC478C);
                        }
                        R.s32(v1, word(info));
                        R.s32(v0, 737);
                        R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                        if (R(v1) == R(v0))
                        {
                            R.s32(s2, R.u32(s2) - 512);
                        }
                        R.u64(a0, R(s4));
                        PES6_CALL(0xA99960, 0xAC47A4);
                        R.u64(a1, R(s2) & 0xffff);
                        R.u64(a0, R(s4));
                        R.u64(a2, R(v0));
                        PES6_CALL(checkBallHeight, 0xAC47B4);
                        R.u64(s2, R(v0));
                        R.s32(a1, half(desiredTravel));
                        R.s32(v0, 0x590000);
                        R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                        R.u64(a0, R(s4));
                        PES6_CALL(0xAA2C30, 0xAC47CC);
                        R.s32(a1, half(desiredTravel));
                        R.u64(a2, R(v0));
                        R.u64(a3, R(s2));
                        R.u64(a0, R(s4));
                        PES6_CALL(setBallMotion, 0xAC47E0);
                        attachBall();
                        PES6_CALL(updateCarrier, 0xAC47F4);
                        R.u64(a0, R(s4));
                        PES6_CALL(copyTouchAttributes, 0xAC47FC);
                        R.s32(v1, ball());
                        R.s32(a2, 4);
                        R.s32(a0, 0x590000);
                        R.s32(v0, 0x590000);
                        R.s32(a0, R.u32(a0) + 10624);
                        R.s32(a1, 40);
                        g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a2));
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        R.s32(v0, ball());
                        g.write<uint8_t>(R.u32(v0) + 0x65, R.u32(v1));
                        R.s32(a2, byte(team));
                        R.s32(v1, byte(slot));
                        indexSquad();
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x72));
                        R.u64(a0, R(v0) & 0x7f);
                        PES6_CALL(scaleAttribute, 0xAC4868);
                        R.s32(v1, R.u32(v0) << 3);
                        R.s32(a0, -1536);
                        R.s32(v0, R.u32(v1) - R.u32(v0));
                        R.s32(v1, ball());
                        R.s32(a0, R.u32(a0) - R.u32(v0));
                        R.s32(v0, 737);
                        g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a0));
                        R.s32(a0, word(info));
                        R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                        if (R(v1) == R(v0))
                        {
                            delay(0xAC4894);
                            R.s32(v0, R.u32(v1) << 2);
                            R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                            c->f[0] = g.read<float>(R.u32(a0) + 0x38);
                            R.s32(v0, R.u32(v0) + R.u32(v1));
                            R.u64(a0, R(s4));
                            R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                            R.s32(v1, R.u32(v0) - 2);
                            R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                            R.s32(a1, R.u32(v1) - R.u32(v0));
                            PES6_CALL(0x9F4AC0, 0xAC48E4);
                            R.s32(a0, 0xa000);
                            R.u64(a1, R(v0));
                            PES6_CALL(0xA97C10, 0xAC48F0);
                            delay(0xAC48F8);
                            g.write<uint16_t>(player + turnStep, R.u32(v0));
                            PES6_BACK(0xAC48A8);
                        }
                        else
                        {
                            R.s32(a1, half(desiredTravel));
                            R.u64(a0, R(s4));
                            PES6_CALL(steerMotion, 0xAC48A0);
                        }
                        R.s32(v0, 0x590000);
                        delay(0xAC48AC);
                        g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                        PES6_BACK(0xAC0FF8);
                    }
                }
                return sampleMovementForStep216();
            }

            // 0xAC0FF8
            Result sampleMovementForStep216()
            {
                R.u64(at, R.s(s0) < R.s(s1));
                if (R(at))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(sampleMovement, 0xAC1004);
                    if (!hasBall())
                    {
                        R.s32(v0, 3);
                        g.write<uint8_t>(player + movementMode, R.u32(v0));
                    }
                }
                return testActionChangeForStep216();
            }

            // 0xAC1028
            Result testActionChangeForStep216()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC102C);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return startKickForStep216();
                if (!hasBall())
                    return atMotionStartForStep216();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return atMotionStartForStep216();
                R.s32(a0, word(info));
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return atMotionStartForStep216();
                R.s32(a1, 554);
                R.s32(a2, 714);
                PES6_CALL(0x209540, 0xAC1084);
                R.s32(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + travel, R.u32(v0));
                PES6_CALL(applyQueuedAction, 0xAC1094);
                return finishTick();
            }

            // 0xAC46C0
            Result updateTurnForStep216()
            {
                R.s32(a1, half(turnStep));
                R.u64(a0, R(s4));
                R.u64(a2, 0);
                PES6_CALL(0xA008A0, 0xAC46C8);
                PES6_BACK(0xAC0FE8);
                return testMotionFrameForStep216();
            }

            // 0xAC4900
            Result atMotionStartForStep216()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC4900);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC4910);
                }
                return startKickForStep216();
            }

            // 0xAC4918
            Result startKickForStep216()
            {
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC4918);
                PES6_BACK(0xAC19C4);
                return finishTick();
            }

            // 0xAC10A4
            Result runMotion90To96Step240()
            {
                R.s32(v0, 96);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    return angleToForStep240();
                R.s32(v0, 90);
                if (R(v1) == R(v0))
                    return angleToForStep240();
                delay(0xAC10C0);
                R.s32(a1, half(turnStep));
                return turnToDesiredTravelForStep240();
            }

            // 0xAC10C8
            Result angleToForStep240()
            {
                R.u64(v0, R.s(s1) < 16);
                if (!R(v0))
                {
                    if (hasBall())
                    {
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                        loadTravelTarget();
                        PES6_CALL(angleTo, 0xAC1104);
                        g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                        R.s32(v0, 768);
                        g.write<uint16_t>(player + turnStep, R.u32(v0));
                    }
                }
                return updateTurnForStep240();
            }

            // 0xAC1118
            Result updateTurnForStep240()
            {
                R.s32(a1, half(turnStep));
                return turnToDesiredTravelForStep240();
            }

            // 0xAC111C
            Result turnToDesiredTravelForStep240()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC111C);
                if (R(s1))
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    if (R(at))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(sampleMovement, 0xAC1138);
                        if (!hasBall())
                        {
                            R.s32(v0, 3);
                            g.write<uint8_t>(player + movementMode, R.u32(v0));
                        }
                    }
                }
                return checkRunSpeedForStep240();
            }

            // 0xAC115C
            Result checkRunSpeedForStep240()
            {
                R.s32(a0, word(info));
                R.s32(v0, 96);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAC1168);
                    R.s32(v0, ball());
                    R.s32(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                    R.u64(a0, R(s4));
                    PES6_CALL(checkRunSpeed, 0xAC492C);
                    delay(0xAC4934);
                    R.u64(a0, R(s4));
                    PES6_BACK(0xAC1628);
                    return testActionChangeForStep240();
                }
                PES6_CALL_NOP(testMotionFrame, 0xAC1170);
                if (!R(v0))
                    return continueDribbleForStep240();
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(checkBallState, 0xAC1184);
                if (!R(v0))
                    return continueDribbleForStep240();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                R.s32(v0, R.u32(v0) - 90);
                R.u64(at, R(v0) < 7);
                delay(0xAC11A4);
                R.s32(s0, half(desiredTravel));
                if (!R(at))
                    return runMotion94Or96();
                return selectRunMotionForStep240();
            }

            // 0xAC11AC. Motions 94 and 96 share the out-of-range path.
            Result selectRunMotionForStep240()
            {
                const uint32_t motionIndex = R.u32(v0);
                R.s32(v1, 0xCAB380);
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 4 * motionIndex));
                // The motion table at CAB380 has seven entries and six distinct destinations.
                switch (R.u32(v0))
                {
                case 0xAC11C8: return runMotion90();
                case 0xAC1264: return runMotion95();
                case 0xAC1330: return runMotion92();
                case 0xAC13CC: return runMotion93();
                case 0xAC13DC: return runMotion91();
                case 0xAC1478: return runMotion94Or96();
                default:
                    c->pc = R.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0xAC11C0, 0,
                                                     PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
                    return runMotion90();
                }
            }

            // 0xAC11C8
            Result runMotion90()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC1210);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a1, R.u32(a0) + 2048);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, word(aimBearing));
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                delay(0xAC125C);
                R.s32(a2, R.u32(v0) + R.u32(v1));
                return checkCarrierForStep240();
            }

            // 0xAC1264
            Result runMotion95()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC12AC);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(t1, R.u32(a0) + 512);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(t0, R.u32(v1) >> 31);
                R.u64(a3, c->hi);
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.s32(v1, -1);
                R.s32(v0, half(desiredTravel));
                R.s32(a3, int32_t(R.u32(a3)) >> 1);
                R.s32(a2, word(aimBearing));
                R.s32(a3, R.u32(a3) + R.u32(t0));
                R.s32(a3, R.u32(a3) + R.u32(t1));
                R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                R.s32(a2, R.u32(a2) + R.u32(a3));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 9);
                R.u64(v1, R(v1) & 0xffff);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                delay(0xAC1328);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                return checkCarrierForStep240();
            }

            // 0xAC1330
            Result runMotion92()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC1378);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a1, R.u32(a0) - 1024);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, word(aimBearing));
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                delay(0xAC13C4);
                R.s32(a2, R.u32(v0) + R.u32(v1));
                return checkCarrierForStep240();
            }

            // 0xAC13CC
            Result runMotion93()
            {
                R.s32(v0, half(facing));
                R.s32(a2, 3072);
                delay(0xAC13D4);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                return checkCarrierForStep240();
            }

            // 0xAC13DC
            Result runMotion91()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC1424);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a1, R.u32(a0) + 1024);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, word(aimBearing));
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                delay(0xAC1470);
                R.s32(a2, R.u32(v0) + R.u32(v1));
                return checkCarrierForStep240();
            }

            // 0xAC1478
            Result runMotion94Or96()
            {
                loadSkill(0x72, 40);
                PES6_CALL(scaleAttribute, 0xAC14C0);
                R.s32(v1, word(speed));
                R.s32(a0, 99);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(v0, 0x66660000);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6667);
                R.s32(a1, R.u32(a0) + 3584);
                R.s32(v1, R.u32(v1) + 25600);
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, word(aimBearing));
                R.s32(v1, int32_t(R.u32(v1)) >> 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(a2, R.u32(v0) + R.u32(v1));
                return checkCarrierForStep240();
            }

            // 0xAC1510
            Result checkCarrierForStep240()
            {
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                R.s32(v1, byte(touchCounter));
                c->f[0] = g.read<float>(R.u32(v0) + 0x7FC);
                R.s32(v1, R.u32(v1) << 8);
                R.s32(s1, R.u32(a2) + R.u32(v1));
                g.write(R.u32(v0) + 0x14, c->f[0]);
                PES6_CALL(0xA99960, 0xAC1528);
                R.u64(a1, R(s1) & 0xffff);
                R.u64(a0, R(s4));
                R.u64(a2, R(v0));
                PES6_CALL(checkBallHeight, 0xAC1538);
                R.u64(s1, R(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000);
                R.s32(a2, g.read<uint32_t>(R.u32(v0) + 0x2260));
                R.u64(a1, R(s0));
                PES6_CALL(0xAA2C30, 0xAC1550);
                R.u64(a1, R(s0));
                R.u64(a2, R(v0));
                R.u64(a3, R(s1));
                R.u64(a0, R(s4));
                PES6_CALL(setBallMotion, 0xAC1564);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC1578);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC1580);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xAC1588);
                R.s32(a0, ball());
                R.s32(v1, -2048);
                R.s32(a2, R.u32(v1) - R.u32(v0));
                R.s32(a1, 4);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(a0) + 0x74, R.u32(a2));
                R.s32(a0, ball());
                g.write<uint8_t>(R.u32(a0) + 0x62, R.u32(a1));
                R.s32(a0, g.read<uint8_t>(R.u32(v1) + 0x26EC));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a0));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                if (int32_t(R.u32(v0)) < 0)
                {
                    delay(0xAC15C4);
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    delay(0xAC15D0);
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                }
                R.s32(v0, 0x590000);
                g.write(R.u32(v0) + 0x26D8, c->f[0]);
                R.s32(a1, half(desiredTravel));
                R.u64(a0, R(s4));
                PES6_CALL(steerMotion, 0xAC15FC);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x3F8C0000);
                R.u64(v1, R(v1) | 0xcccd);
                R.u64(a0, R(s4));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[12] = ps2::mul(c->f[1], c->f[0]);
                PES6_CALL(0xAB5A20, 0xAC161C);
                return continueDribbleForStep240();
            }

            // 0xAC1624
            Result continueDribbleForStep240()
            {
                R.u64(a0, R(s4));
                return testActionChangeForStep240();
            }

            // 0xAC1628
            Result testActionChangeForStep240()
            {
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC1628);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC1630);
                if (R(v0))
                    return finishTick();
                R.s32(a0, word(info));
                R.s32(v0, 96);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 93);
                    if (R(v1) != R(v0))
                    {
                        delay(0xAC1660);
                        R.s32(a0, word(info));
                        return atMotionStartForStep240();
                    }
                    if (hasBall())
                        return tryDribbleTransitionForStep240();
                    delay(0xAC1674);
                    R.s32(v0, R.u32(s2) - 40);
                    return changeClassForStep240();
                }
                delay(0xAC164C);
                R.s32(a1, half(ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 6400);
                PES6_CALL(tryContestedApproach, 0xAC16C8);
                if (R(v0))
                {
                    R.s32(v1, half(travel));
                    R.s32(v0, 255);
                    g.write<uint16_t>(player + facing, R.u32(v1));
                    R.s32(v1, half(queuedAction));
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, turnWithBall);
                        g.write<uint8_t>(player + actionClass, R.u32(v0));
                        setStep(0);
                        return checkAnimationForStep240();
                    }
                    delay(0xAC16E8);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(applyQueuedAction, 0xAC496C);
                    PES6_BACK(0xAC16FC);
                    return checkAnimationForStep240();
                }
                delay(0xAC16D0);
                R.u64(a0, R(s4));
                PES6_CALL_NOP(eightWayHeading, 0xAC497C);
                R.s32(a0, half(desiredTravel));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xAC4988);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 32);
                if (!R(v0))
                    return tryDribbleTransitionForStep240_2();
                PES6_BACK(0xAC16FC);
                return checkAnimationForStep240();
            }

            // 0xAC167C
            Result tryDribbleTransitionForStep240()
            {
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                c->f[0] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(c->f[0] < c->f[1]);
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(v1, half(queuedAction));
                    R.s32(v0, 255);
                    if (R(v1) == R(v0))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(tryDribbleTransition, 0xAC16B4);
                    }
                }
                return checkAnimationForStep240();
            }

            // 0xAC16FC
            Result checkAnimationForStep240()
            {
                R.s32(a0, word(info));
                return atMotionStartForStep240();
            }

            // 0xAC1700
            Result atMotionStartForStep240()
            {
                PES6_CALL_NOP(atMotionStart, 0xAC1700);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC1710);
                }
                return finishTick();
            }

            // 0xAC493C. The likely slot at AC494C supplies class 16 only on zero.
            Result changeClassForStep240()
            {
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xAC4940);
                if (!R(v0))
                {
                    delay(0xAC4948);
                    R.s32(v0, contactReaction);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xAC4964);
                    setStep(0);
                    PES6_BACK(0xAC16FC);
                }
                else
                {
                    R.s32(v0, recoverToPlay);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xAC4958);
                    setStep(0);
                    PES6_BACK(0xAC16FC);
                }
                return checkAnimationForStep240();
            }

            // 0xAC49A0
            Result tryDribbleTransitionForStep240_2()
            {
                R.s32(v1, word(info));
                R.s32(v0, 0x41E00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(c->f[1] < c->f[0]);
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAC49B4);
                    R.u64(a0, R(s4));
                    PES6_CALL_NOP(tryDribbleTransition, 0xAC49E8);
                    PES6_BACK(0xAC16FC);
                }
                else
                {
                    R.s32(v0, 0x41200000);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    R.compare(c->f[1] <= c->f[0]);
                    if (!(c->fcr31 & 0x800000))
                    {
                        PES6_BACK(0xAC16FC);
                    }
                    else
                    {
                        R.u64(a0, R(s4));
                        R.u64(a1, 0);
                        PES6_CALL(0x9F67A0, 0xAC49D8);
                        PES6_BACK(0xAC16FC);
                    }
                }
                return checkAnimationForStep240();
            }

            // 0xAC1720
            Result finishRunStep241()
            {
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAC1720);
                if (R(s1))
                {
                    R.u64(at, R.s(s0) < R.s(s1));
                    if (R(at))
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL(sampleMovement, 0xAC173C);
                        if (!hasBall())
                        {
                            R.s32(v0, 3);
                            delay(0xAC175C);
                            g.write<uint8_t>(player + movementMode, R.u32(v0));
                        }
                    }
                }
                return checkFacingForStep241();
            }

            // 0xAC17D0
            Result setMotionForStep241()
            {
                R.u64(at, R.s(v1) < 49);
                if (!R(at))
                    return testMotionFrameForStep241();
                R.s32(a1, 657);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAC17E0);
                R.s32(v0, 9);
                R.s32(a1, 1);
                g.write<uint8_t>(player + state4A, R.u32(v0));
                R.s32(v1, -1);
                R.s32(a3, word(info));
                R.u64(a0, R(s4));
                R.s32(v0, half(travel));
                R.s32(a2, 4608);
                R.s32(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 11);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s0, R(v0) & 0xffff);
                R.u64(a1, R(s0));
                PES6_CALL(0xAA2C30, 0xAC1824);
                R.u64(a1, R(s0));
                R.u64(a2, R(v0));
                R.u64(a0, R(s4));
                R.s32(a3, 2);
                PES6_CALL(setBallMotion, 0xAC1838);
                attachBall();
                PES6_CALL(updateCarrier, 0xAC184C);
                R.u64(a0, R(s4));
                PES6_CALL(copyTouchAttributes, 0xAC1854);
                R.s32(a0, 1024);
                PES6_CALL(randomRange, 0xAC185C);
                R.s32(v1, ball());
                R.s32(a0, -2048);
                R.s32(a1, R.u32(a0) - R.u32(v0));
                R.s32(a0, 4);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v1) + 0x74, R.u32(a1));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a0));
                R.s32(a0, g.read<uint8_t>(R.u32(v0) + 0x26F4));
                PES6_CALL(0x284EA0, 0xAC1884);
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.s32(a1, half(facing));
                R.u64(a2, 0);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(a3, R.u32(v0) << 1);
                PES6_CALL(0xAADED0, 0xAC18A4);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAC18B0);
                R.s32(v1, fakeKick);
                R.s32(v0, 9);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAC18C4);
                setStep(R.u32(v0));
                return finishTick();
            }

            // 0xAC18CC
            Result testMotionFrameForStep241()
            {
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xAC18CC);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    R.s32(a1, 1);
                    PES6_CALL(checkBallState, 0xAC18E0);
                    if (R(v0))
                    {
                        R.s32(v1, byte(actorId));
                        R.s32(v0, 0x590000);
                        R.u64(a0, R(s4));
                        g.write<uint8_t>(R.u32(v0) + 0x1E18, R.u32(v1));
                        PES6_CALL(0x284A20, 0xAC18FC);
                        R.s32(v0, 0x590000);
                        R.s32(v1, ball());
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                        g.write<uint8_t>(R.u32(v1) + 0x66, R.u32(v0));
                    }
                }
                return checkCarrierForStep241();
            }

            // 0xAC1914
            Result checkCarrierForStep241()
            {
                R.s32(a0, word(info));
                R.s32(a1, 30);
                PES6_CALL(0x207D80, 0xAC1918);
                if (R(v0))
                {
                    delay(0xAC1920);
                    R.s32(s3, half(facing));
                    R.u64(a0, R(s4));
                    R.s32(a2, 1024);
                    R.u64(a1, R(s3));
                    PES6_CALL(0xAA2C30, 0xAC4A18);
                    R.u64(a1, R(s3));
                    R.u64(a2, R(v0));
                    R.u64(a0, R(s4));
                    R.s32(a3, 2);
                    PES6_CALL(setBallMotion, 0xAC4A2C);
                    attachBall();
                    PES6_CALL(updateCarrier, 0xAC4A40);
                    R.u64(a0, R(s4));
                    PES6_CALL(copyTouchAttributes, 0xAC4A48);
                    R.s32(a0, 1024);
                    PES6_CALL(randomRange, 0xAC4A50);
                    R.s32(a1, ball());
                    R.s32(v1, -2048);
                    R.s32(a3, R.u32(v1) - R.u32(v0));
                    R.s32(a2, 4);
                    R.s32(a0, 0x590000);
                    R.s32(v1, 0x590000);
                    R.s32(v0, 0x590000);
                    g.write<uint32_t>(R.u32(a1) + 0x74, R.u32(a3));
                    R.s32(a1, ball());
                    g.write<uint8_t>(R.u32(a1) + 0x62, R.u32(a2));
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x26EC));
                    R.s32(a0, ball());
                    g.write<uint8_t>(R.u32(a0) + 0x65, R.u32(a1));
                    R.s32(v1, g.read<uint8_t>(R.u32(v1) + 0x26DE));
                    R.s32(v1, 0u - R.u32(v1));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    delay(0xAC4AA0);
                    g.write(R.u32(v0) + 0x26D8, c->f[0]);
                    PES6_BACK(0xAC1928);
                }
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAC192C);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAC1934);
                if (R(v0))
                    return finishTick();
                if (!R(s1))
                    return atMotionStartForStep241();
                R.u64(at, R.s(s0) < R.s(s1));
                if (!R(at))
                    return atMotionStartForStep241();
                if (hasBall())
                    return squareRootForStep241();
                delay(0xAC1964);
                R.s32(v0, R.u32(s2) - 40);
                return checkAnimationForStep241();
            }

            // 0xAC196C
            Result squareRootForStep241()
            {
                R.s32(v0, 0x590000);
                R.s32(v1, byte(actorId));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) == R(v0))
                {
                    delay(0xAC1978);
                    R.s32(s0, ball());
                    c->f[3] = g.read<float>(R.u32(s0) + 0x47C);
                    R.s32(v0, g.read<uint16_t>(R.u32(s0) + 0x58));
                    c->f[2] = g.read<float>(R.u32(s0) + 0x20);
                    c->f[1] = g.read<float>(R.u32(s0) + 0xB7C);
                    c->f[0] = g.read<float>(R.u32(s0) + 0x28);
                    c->f[2] = ps2::sub(c->f[3], c->f[2]);
                    delay(0xAC4B00);
                    c->f[1] = ps2::sub(c->f[1], c->f[0]);
                    if (int32_t(R.u32(v0)) < 0)
                    {
                        R.s32(v1, R.u32(v0) >> 1);
                        R.u64(v0, R(v0) & 0x1);
                        R.u64(v1, R(v1) | R(v0));
                        c->f[0] = std::bit_cast<float>(R.u32(v1));
                        c->f[20] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                        c->f[20] = ps2::add(c->f[20], c->f[20]);
                    }
                    else
                    {
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        delay(0xAC4B0C);
                        c->f[20] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    }
                    c->f_acc = ps2::mul(c->f[1], c->f[1]);
                    c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[2]));
                    PES6_CALL(squareRoot, 0xAC4B34);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a0, g.read<uint32_t>(R.u32(s0)));
                    R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                    c->f[12] = 0.0f;
                    R.s32(v0, R.u32(v0) << 8);
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    c->f[13] = c->f[20];
                    c->f[14] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    PES6_CALL(0x286E00, 0xAC4B58);
                    delay(0xAC4B60);
                    R.u64(v0, R.s(s1) < 24);
                    PES6_BACK(0xAC1984);
                }
                else
                {
                    R.u64(v0, R.s(s1) < 24);
                }
                if (R(v0))
                    return atMotionStartForStep241();
                R.s32(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    return atMotionStartForStep241();
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xAC199C);
                if (R(v0))
                    return finishTick();
                return atMotionStartForStep241();
            }

            // 0xAC19AC
            Result atMotionStartForStep241()
            {
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAC19AC);
                if (R(v0))
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(prepareKickMotion, 0xAC19BC);
                }
                return finishTick();
            }

            // 0xAC49F8
            Result checkFacingForStep241()
            {
                R.s32(v0, 0x590000);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1E7C));
                if (!R(v0))
                {
                    PES6_BACK(0xAC18CC);
                    return testMotionFrameForStep241();
                }
                delay(0xAC4A08);
                R.s32(a0, word(info));
                PES6_BACK(0xAC1764);
                R.s32(a1, 16);
                PES6_CALL(0x207D80, 0xAC1764);
                if (!R(v0))
                    return testMotionFrameForStep241();
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xAC1774);
                R.s32(a0, half(facing));
                R.u64(s3, R(v0) & 0xffff);
                R.u64(a1, R(s3));
                PES6_CALL(coarseDistance, 0xAC1784);
                R.s32(a0, word(info));
                R.u64(t0, R(v0) & 0xffff);
                R.s32(a2, half(facing));
                R.u64(a1, R(s3) & 0xffff);
                R.s32(v1, 0x10000);
                R.s32(v0, 0x8001);
                R.s32(a3, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(a1, R.u32(a1) - R.u32(a2));
                R.s32(v1, R.u32(a1) + R.u32(v1));
                R.u64(v1, R(v1) & 0xffff);
                R.u64(v0, R.s(v1) < R.s(v0));
                if (R(a3) != R(v0))
                    return testMotionFrameForStep241();
                R.u64(v1, R(t0) & 0xffff);
                R.u64(v0, R.s(v1) < 16);
                if (R(v0))
                    return testMotionFrameForStep241();
                return setMotionForStep241();
            }

            // 0xAC4AA8. The reaction through B22630 skips the common contact tail.
            Result checkAnimationForStep241()
            {
                R.u64(a0, R(v0) << 48);
                R.u64(a0, R.s(a0) >> 48);
                PES6_CALL(0xBBB780, 0xAC4AAC);
                if (R(v0))
                {
                    R.s32(v0, recoverToPlay);
                    g.write<uint8_t>(player + actionClass, R.u32(v0));
                    delay(0xAC4AC4);
                    setStep(0);
                    PES6_BACK(0xAC196C);
                    return squareRootForStep241();
                }
                delay(0xAC4AB4);
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a2, R(v0) ^ 0x1);
                PES6_CALL(0xB22630, 0xAC4AD8);
                delay(0xAC4AE0);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            }

            // 0xAC19C4. When the ball is loose, check the prediction window
            // before switching movement mode. The contact tail runs either way.
            Result finishTick()
            {
                if (hasBall())
                    return updateChargeAndContacts();
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                delay(0xAC19E4);
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                if (int32_t(R.u32(v0)) < 0)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                }
                else
                {
                    c->f[0] = std::bit_cast<float>(R.u32(v0));
                    delay(0xAC19F0);
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                }
                R.compare(c->f[1] <= c->f[0]);
                if (!(c->fcr31 & 0x800000))
                    return updateChargeAndContacts();
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAC1A20);
                R.s32(v1, 1);
                if (R(v0) == R(v1))
                {
                    R.s32(v0, 3);
                    return storeMovementMode();
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint16_t>(R.u32(v0) + 0x84));
                if (R(v0) == R(v1))
                    return updateChargeAndContacts();
                delay(0xAC1A44);
                R.s32(v0, 3);
                return storeMovementMode();
            }

            // 0xAC4B6C
            Result storeMovementMode()
            {
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                return updateChargeAndContacts();
            }

            // 0xAC4B70
            Result updateChargeAndContacts()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAB9D30, 0xAC4B70);
                R.u64(a0, R(s4));
                PES6_CALL(updateActionCharge, 0xAC4B78);
                R.s32(a1, byte(state4D));
                R.u64(a0, R(s4));
                PES6_CALL(0xADA160, 0xAC4B84);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xAC4B90);
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xAC4B98);
                R.u64(a0, R(s4));
                PES6_CALL(0xA99850, 0xAC4BA0);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAC4BA8);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            }
        };

        Result dribble(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0xC0, 0xA0, 9, 1};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Dribble action{g, g.ctx(), {g.ctx()}, player};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xAC4BDC);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass2Rewrites()
    {
        Rewrite r{"Pes6Player_Dribble", "class2", 0xABA120, dribble,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
