// game.ovl, action tick 0xACFAB0. The actor loop 0x27AB50 -> 0x27ADB0 ->
// 0x1314F0 advances the clip. 0x130370 picks an interval, 0x130BC0/0x1304E0
// load keys and 0x1316F0 interpolates the local pose. Both tackles use the
// integer part of the frame at info+38. Info+30 is the motion id.
//
// Hex offsets, decimal steps. MatchPlayer = 58E5B0 + id*240. +04 points to
// info, +16 selects the action, +18 its u16 step and +1A the queued action.
// +26/+28/+2C are facing, travel and desired travel (65536 per turn).
// Standing tackle resolves +36 modulo 23 (FF selects actor 1). The two
// squad records at 592980 + team*6900 + slot*348 supply the low seven bits
// of +6C. The scaled bytes survive in s0 and the quadword at sp+B0.
// Slide saves travel at +42 before testing the motion windows. The two
// chase handlers update +6C/+70 and keep approach coordinates at +9C/+A0.
// The same scratch fields serve different purposes during a tackle.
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
                // Both the normal and early exits have already reloaded ra.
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
            opponentIndex = 0x36,
            turnStep = 0x38,
            savedHeading = 0x42,
            state4A = 0x4A,
            state4D = 0x4D,
            actionTicks = 0x4E,
            touchCounter = 0x4F,
            state50 = 0x50,
            state54 = 0x54,
            state58 = 0x58,
            speedAdjustment = 0x5C,
            countdown = 0x62,
            movementMode = 0x66,
            targetX = 0x6C,
            targetZ = 0x70,
            approachX = 0x9C,
            aimZOrBearing = 0xA0,
            commands = 0xB0,
            newCommands = 0xB4,
            posX = 0xE0,
            posY = 0xE4,
            posZ = 0xE8,
            velocityX = 0xF0,
            velocityZ = 0xF8,
            ballBearing = 0x10C,
            ballDistance = 0x110,
            ballRange = 0x114,
            ownGoalBearing = 0x118,
            goalDistance = 0x11C,
        };

        enum Routine : uint32_t
        {
            scaleAttribute = 0x288670,
            sampleMovement = 0x930240,
            sampleAction = 0x937180,
            turnAtTickRate = 0x9B3220,
            testFrame = 0x207D80,
            atMotionStart = 0x207D10,
            testMotionFrame = 0x207E20,
            setMotion = 0x209A00,
            setAttentionMode = 0x27A600,
            setBallMotion = 0x284E60,
            coarseDistance = 0x9B30B0,
            turnToward = 0x9B32D0,
            angleTo = 0x9B3480,
            bearingBetween = 0x9B34C0,
            turnToDesiredTravel = 0xA00960,
            startKick = 0xA01560,
            applyQueuedAction = 0xA02030,
            testActionChange = 0xA02250,
            minSigned = 0xA13E50,
            checkDribbleMotion = 0xA9BB70,
            assignContestResponse = 0xA9E2C0,
            tryContestedApproach = 0xAAC150,
            randomRange = 0xBBB8C0,
            slowDown = 0xB00970,
            findInterceptStep = 0xAA9F90,
            firstTime = 0x961AB0,
            beginSlide = 0xAE8F30,
            selectTackleMotion = 0xAF1B90,
            testSlideRecovery = 0xAE63E0,
        };

        struct Action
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

            void multiplyUnsigned(int lhs, int rhs)
            {
                const uint64_t product = uint64_t(R.u32(lhs)) * R.u32(rhs);
                c->lo = int32_t(product);
                c->hi = int32_t(product >> 32);
            }

            void accumulateProduct(int lhs, int rhs, int dest)
            {
                const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(R.u32(lhs)) * R.u32(rhs);
                c->lo = int32_t(sum);
                c->hi = int32_t(sum >> 32);
                R.s32(dest, uint32_t(sum));
            }

            void divideUnsigned(uint32_t dividend, uint32_t divisor)
            {
                c->lo = divisor ? int32_t(dividend / divisor) : -1;
                c->hi = int32_t(divisor ? dividend % divisor : dividend);
            }
        };

        struct StandingTackle : Action
        {
            // The address calculation leaves a2 = 105 * team at each call.
            void readContestSkill(uint32_t actor)
            {
                const uint32_t teamIndex = g.read<uint8_t>(actor + team);
                const uint32_t slotIndex = g.read<uint8_t>(actor + slot);
                const uint32_t squad = 0x592980 + teamIndex * 0x6900;
                const uint32_t rating = g.read<uint8_t>(squad + slotIndex * 0x348 + 0x6C);
                R.s32(a2, teamIndex * 105);
                R.s32(a1, 50);
                R.s32(v1, squad);
                R.u64(v0, rating);
                R.u64(a0, rating & 0x7F);
            }

            Result dispatch()
            {
                R.s32(a1, 1);
                R.u64(s4, R(a0));
                PES6_CALL(setAttentionMode, 0xAF3268);
                R.u64(a0, R(s4));
                R.s32(a1, -400);
                PES6_CALL(0xA99360, 0xAF3274);

                const uint32_t index = half(opponentIndex);
                if (index != 0xFF)
                {
                    divide(index, 23);
                    delay(0xAF3298);
                }
                const uint32_t opponentOffset = (index == 0xFF ? 1u : uint32_t(c->hi)) * 0x240;
                R.s32(v1, 0x58E5B0);
                R.s32(v0, word(info));
                R.s32(a1, opponentOffset);
                R.u64(a0, R(s4));
                const int32_t frame = ps2::truncToInt(g.read<float>(R.u32(v0) + 0x38));
                c->f[0] = std::bit_cast<float>(frame);
                R.s32(s1, frame);
                R.s32(s3, 0x58E5B0 + opponentOffset);
                PES6_CALL(0xAAC070, 0xAF32CC);

                readContestSkill(player);
                PES6_CALL(scaleAttribute, 0xAF331C);
                R.u64(s0, R(v0) & 0xFF);
                readContestSkill(R.u32(s3));
                PES6_CALL(scaleAttribute, 0xAF3370);
                R.u64(v1, R(v0) & 0xFF);
                g.write128(g.sp() + 0xB0, g.reg128(v1));

                // The last comparison is against 1 even when step zero wins.
                const uint32_t subAction = half(step);
                R.u64(v1, subAction);
                R.s32(a0, subAction ? subAction : 1);
                switch (subAction)
                {
                case 0: return step0Begin();
                case 1: return step1Continue();
                case 8: return step8Approach();
                case 10: return step10Turn();
                case 11: return step11ApplyMovement();
                case 18: return step18AdjustMotion();
                case 32: return step32Brake();
                case 36: return step36Contest();
                case 37: return step37FollowContact();
                case 40: return step40TurnAndMove();
                case 64: return step64SelectMotion();
                case 198: return step198Turn();
                case 80: return step80TurnAndBrake();
                case 81: return step81TrackOpponent();
                case 224: return step224CompareSkills();
                case 96: return step96SelectResponse();
                case 144: return step144Recover();
                case 160: return step160TurnAndRecover();
                case 192: case 193: case 194: case 195: case 196: return steps192To196Turn();
                case 201: return step201TrackContact();
                case 199: return step199Contest();
                case 203: return step203MotionWindow();
                case 204: return step204MotionWindow();
                case 205: return step205MotionWindow();
                case 206: return step206SelectMotion();
                case 207: return step207FollowThrough();
                case 208: return step208ApplyMotion();
                default:
                    R.u64(a0, half(travel));
                    delay(0xAF34F4);
                    return finishContact();
                }
            }

            // 0xAF34FC
            Result step0Begin()
            {
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                g.write<uint8_t>(player + movementMode, 0);
                PES6_CALL(selectTackleMotion, 0xAF3504);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF3530;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF3530;
                delay(0xAF3528);
                R.u64(v1, 0);
                goto LAF353C;
            LAF3530:
                delay(0xAF3530);
                R.s32(v1, 1);
                goto LAF353C;
            LAF353C:
                if (R(v1) == 0) goto LAF5060;
                delay(0xAF3544);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            LAF5060:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF5060);
                if (R(v0) == 0) goto LAF512C;
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF5070);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) != 0) goto LAF50C4;
                R.u64(v1, half(facing));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E4F);
                g.write<uint16_t>(player + travel, R.u32(v1));
                R.u64(v1, byte(side));
                R.u64(a0, g.read<uint8_t>(player));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) == R(v0)) goto LAF50D4;
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF50BC);
                setStep(0);
                goto LAF512C;
            LAF50C4:
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF50CC);
                setStep(0);
                goto LAF512C;
            LAF50D4:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF5104);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF5114);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v0, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
            LAF512C:
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF512C);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF354C
            Result step1Continue()
            {
                R.u64(a0, R(s4));
                R.s32(a1, -300);
                PES6_CALL(0xA99360, 0xAF3550);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF357C;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF357C;
                delay(0xAF3574);
                R.u64(v1, 0);
                goto LAF3588;
            LAF357C:
                delay(0xAF357C);
                R.s32(v1, 1);
                goto LAF3588;
            LAF3588:
                if (R(v1) == 0) goto LAF513C;
                return restoreLink();
            LAF513C:
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF513C);
                R.s32(a0, word(info));
                R.u64(v0, byte(0x5D));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF514C);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                    if (taken)
                        goto LAF5160;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF5158);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF517C;
            LAF5160:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF517C:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF5210;
            LAF5188:
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAF51B4);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(selectTackleMotion, 0xAF51C0);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C990, 0xAF51C8);
                if (R(v0) == 0) goto LAF51E8;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF51D8);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
            LAF51E8:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF51E8);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF51F8);
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5208);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5210:
                R.s32(v0, 0x46C00000);
                R.u64(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, R.u32(a0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 2);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF526C;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAF5264);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAF5288;
            LAF526C:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAF5288:
                delay(0xAF5288);
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                PES6_BACK(0xAF5188);
                goto LAF5188;
            }

            // 0xAF3598
            Result step8Approach()
            {
                R.u64(a0, R(s4));
                R.s32(a1, R.u32(spr) + 192);
                PES6_CALL(0xAF6A60, 0xAF359C);
                R.s32(v1, 1);
                if (R(v0) != R(v1)) goto LAF35C4;
                R.u64(a0, R(s4));
                R.s32(a1, R.u32(spr) + 192);
                PES6_CALL(0xAEED60, 0xAF35B4);
                if (R(v0) != 0) return finishWithTravel();
            LAF35C4:
                R.u64(a1, half(facing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA26180, 0xAF35C8);
                if (R(v0) != 0) return finishWithTravel();
                R.s32(a1, word(state58));
                R.s32(v0, 0x51EB0000);
                R.u64(v0, R(v0) | 0x851F);
                R.s32(s5, word(ballRange));
                R.s32(a0, word(0x98));
                R.s32(v1, R.u32(a1) << 4);
                R.s32(a1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(a1) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(v1) << 1);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a1, R.u32(v0) + R.u32(v1));
                PES6_CALL(minSigned, 0xAF3614);
                R.u64(s2, R(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xAF3624);
                if (R(v0) == 0) goto LAF5290;
                R.u64(at, R.s(s5) < 289);
                if (R(at) != 0) goto LAF5290;
                R.s32(v0, ball());
            LAF3644:
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF364C);
                R.u64(s2, R(v0) & 0xFFFF);
                R.u64(v1, g.read<uint8_t>(R.u32(s3)));
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(R.u32(v0) + 0x26D8);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(s4));
                R.s32(v0, 0x590000);
                R.s32(s8, g.read<uint32_t>(R.u32(v1) + 0x158));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF3678);
                    R.s32(s7, g.read<uint32_t>(R.u32(s3) + 0x114));
                    if (taken)
                        goto LAF368C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF3684);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF36A8;
            LAF368C:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF36A8:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF5338;
            LAF36B4:
                R.s32(v0, 1);
                g.write<uint32_t>(player + aimZOrBearing, R.u32(v0));
            LAF36BC:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                {
                    const bool taken = R(v0) == 0;
                    delay(0xAF36C4);
                    R.u64(s6, 0);
                    if (taken)
                        goto LAF3750;
                }
                R.s32(v0, R.u32(s5) + 64);
                R.u64(v0, R.s(v0) < R.s(s7));
                if (R(v0) != 0) goto LAF3750;
                R.u64(a0, half(travel));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xAF36E0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LAF3750;
                R.u64(a0, R(s3));
                R.s32(s6, 1);
                PES6_CALL(0xA9C660, 0xAF36FC);
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(a1, 64);
                R.u64(a0, R(s2));
                PES6_CALL(0xBBB990, 0xAF370C);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.u64(a0, R(s2));
                R.s32(a1, 64);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + 0x1454);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write<float>(R.u32(v1) + 0x1454, c->f[0]);
                PES6_CALL(0xBBB9C0, 0xAF3730);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
            LAF3750:
                R.s32(v0, ball());
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF375C);
                R.u64(a1, half(travel));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(a2, 0x800);
                PES6_CALL(turnToward, 0xAF376C);
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(v0, word(aimZOrBearing));
                if (R(v0) != 0) goto LAF5350;
                g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x1454);
                g.write<float>(player + targetX, c->f[0]);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                g.write<float>(player + targetZ, c->f[0]);
            LAF37A0:
                R.u64(at, 0 | 0xC401);
                R.u64(at, R.s(s8) < R.s(at));
                if (R(at) == 0) goto LAF3828;
                R.s32(v1, g.read<uint32_t>(R.u32(s3) + 0x1C));
                R.s32(v0, word(0x98));
                R.s32(v1, R.u32(v1) - 256);
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at) == 0) goto LAF5368;
            LAF37C8:
                if (R(s6) != 0) goto LAF3828;
                SET_GPR_VEC(c, v0, g.read<__m128i>(g.sp() + 0xB0));
                R.u64(v1, R(s0) & 0xFF);
                R.u64(a0, byte(speedAdjustment));
                R.s32(a1, g.read<uint32_t>(R.u32(s3) + 0x1C));
                R.u64(v0, R(v0) & 0xFF);
                R.s32(a2, R.u32(v1) - R.u32(v0));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v0, 0x1900);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(v0) < R.s(a1));
                if (R(at) == 0) goto LAF3828;
                if (int32_t(R.u32(a2)) >= 0) goto LAF3828;
                R.s32(v0, word(0x98));
                R.s32(v1, R.u32(a1) + R.u32(a2));
                R.u64(v0, R.s(v0) < R.s(v1));
                if (R(v0) != 0) goto LAF3828;
                g.write<uint32_t>(player + 0x98, R.u32(v1));
            LAF3828:
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0)) goto LAF567C;
                R.s32(v0, ball());
                R.s32(v1, 0x1900);
                R.u64(a1, byte(speedAdjustment));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at) != 0) goto LAF5370;
                R.u64(at, R.s(s5) < 321);
                if (R(at) == 0) goto LAF5370;
                delay(0xAF3874);
                g.write<uint32_t>(player + 0x98, R.u32(v0));
                goto LAF567C;
            LAF5290:
                R.u64(a2, byte(team));
                R.s32(a1, 0x590000);
                R.s32(v0, 0xB30F0000);
                R.u64(a0, byte(slot));
                R.s32(a1, R.u32(a1) + 0x2980);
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
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(a0, R.u32(v1) + 148);
                R.s32(v1, R.u32(a0) << 4);
                R.s32(a0, R.u32(v1) - R.u32(a0));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v1, R.u32(a0) - R.u32(v1));
                R.s32(t1, R.u32(v1) << 2);
                multiply(v0, t1);
                R.s32(v1, R.u32(t1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a2, R(s2));
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                R.u64(a3, 0);
                R.s32(t0, 32);
                R.s32(v0, R.u32(v0) + R.u32(t1));
                R.s32(v0, int32_t(R.u32(v0)) >> 7);
                R.s32(t1, R.u32(v0) + R.u32(v1));
                PES6_CALL(findInterceptStep, 0xAF5328);
                delay(0xAF5330);
                R.s32(v0, ball());
                PES6_BACK(0xAF3644);
                goto LAF3644;
            LAF5338:
                R.u64(a0, R(s4));
                PES6_CALL(0xA14020, 0xAF5338);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF36B4);
                    goto LAF36B4;
                }
                delay(0xAF5348);
                g.write<uint32_t>(player + aimZOrBearing, 0);
                PES6_BACK(0xAF36BC);
                goto LAF36BC;
            LAF5350:
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF5358);
                delay(0xAF5360);
                R.u64(s2, R(v0) & 0xFFFF);
                PES6_BACK(0xAF37A0);
                goto LAF37A0;
            LAF5368:
                delay(0xAF5368);
                g.write<uint32_t>(player + 0x98, R.u32(v1));
                PES6_BACK(0xAF37C8);
                goto LAF37C8;
            LAF5370:
                delay(0xAF5370);
                g.write<uint32_t>(player + 0x98, R.u32(v1));
                goto LAF567C;
            LAF5378:
                PES6_CALL_NOP(0xA07A50, 0xAF5378);
            LAF5380:
                R.u64(a0, half(facing));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xAF5384);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 41);
                if (R(at) != 0) goto LAF571C;
                R.u64(at, R.s(s1) < 11);
                if (R(at) != 0) goto LAF5400;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF53B4);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LAF53C8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF53C0);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF53E4;
            LAF53C8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF53E4:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF5400;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF53F0);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
            LAF5400:
                R.u64(a0, half(facing));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xAF5404);
                R.u64(s2, R(v0) & 0xFFFF);
                R.u64(at, R.s(s2) < 49);
                if (R(at) != 0) goto LAF5788;
                R.u64(a1, byte(speedAdjustment));
                R.s32(v0, 0x1500);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at) != 0) goto LAF5454;
                R.s32(v0, 0x1100);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                delay(0xAF544C);
                g.write<uint32_t>(player + speed, R.u32(v0));
                goto LAF545C;
            LAF5454:
                R.s32(v0, R.u32(v1) - 0x400);
                g.write<uint32_t>(player + speed, R.u32(v0));
            LAF545C:
                R.u64(at, R.s(s2) < 97);
                if (R(at) != 0) goto LAF54CC;
                R.u64(v0, byte(0x46));
                if (R(v0) != 0) goto LAF54CC;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF5480);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LAF5494;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF548C);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF54B0;
            LAF5494:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF54B0:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF54CC;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF54BC);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
            LAF54CC:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LAF556C;
                R.u64(v0, R.s(s2) < 48);
                if (R(v0) != 0) goto LAF556C;
                R.u64(a0, byte(speedAdjustment));
                R.s32(v0, 0x1700);
                R.s32(a1, word(speed));
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(v0) < R.s(a1));
                if (R(at) == 0) goto LAF556C;
                R.u64(v0, g.read<uint8_t>(R.u32(s3)));
                R.s32(at, 0x30000);
                R.u64(at, R(at) | 0x1001);
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0) goto LAF556C;
                R.s32(v0, word(info));
                R.u64(a0, R(s4));
                R.s32(a1, 11);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a2, R(v0) ^ 0x1);
                PES6_CALL(0xC01E60, 0xAF5544);
                R.s32(v0, word(info));
                R.s32(v1, 0x40C00000);
                g.write<uint32_t>(R.u32(v0) + 0x38, R.u32(v1));
                R.s32(a0, word(info));
                R.s32(a1, 3);
                PES6_CALL(0x207390, 0xAF555C);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF556C:
                R.u64(a1, byte(speedAdjustment));
                R.s32(v0, 0x1400);
                R.s32(a0, word(0x98));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0xAF5584);
                g.write<uint32_t>(player + 0x98, R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(selectTackleMotion, 0xAF5594);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF55C0;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF55C0;
                delay(0xAF55B8);
                R.u64(v1, 0);
                goto LAF55CC;
            LAF55C0:
                delay(0xAF55C0);
                R.s32(v1, 1);
                goto LAF55CC;
            LAF55CC:
                if (R(v1) != 0) return restoreLink();
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) != R(v0)) goto LAF55FC;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(0xA9D880, 0xAF55EC);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF55FC:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF55FC);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF560C);
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6A));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF565C);
                g.write<uint8_t>(player + 0x5F, R.u32(v0));
                R.s32(v1, 15);
                g.write<uint8_t>(player + 0x61, R.u32(s0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5674);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF567C:
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF56C4);
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF56D8);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LAF56EC;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF56E4);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF5708;
            LAF56EC:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF5708:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xAF5380);
                    goto LAF5380;
                }
                PES6_BACK(0xAF5378);
                goto LAF5378;
            LAF571C:
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF5764);
                R.u64(a0, half(desiredTravel));
                R.s32(v0, R.u32(v0) + 384);
                R.u64(a1, half(facing));
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAF5778);
                delay(0xAF5780);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xAF5400);
                goto LAF5400;
            LAF5788:
                R.s32(a1, word(0x98));
                R.u64(a0, R(s4));
                PES6_CALL(0xA9B270, 0xAF578C);
                R.u64(v1, byte(speedAdjustment));
                R.u64(a0, R(s4));
                R.u64(a1, R(v0));
                R.s32(a2, R.u32(v1) + 32);
                PES6_CALL(0xAFB7C0, 0xAF57A0);
                R.u64(a0, half(facing));
                R.s32(v1, 0x590000);
                R.u64(at, R.s(s1) < 11);
                g.write<uint16_t>(player + travel, R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                {
                    const bool taken = R(at) != 0;
                    delay(0xAF57BC);
                    g.write<uint8_t>(player + 0x46, R.u32(v1));
                    if (taken)
                        goto LAF5864;
                }
                R.s32(v1, 0x590000);
                R.s32(a0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E8));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xAF57D0);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x26D8);
                    if (taken)
                        goto LAF57E4;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xAF57DC);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF5800;
            LAF57E4:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF5800:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF5864;
                R.u64(v0, g.read<uint8_t>(R.u32(s3)));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xAF581C);
                R.u64(v1, R(v0) & 0xFFFF);
                R.u64(v1, R.s(v1) < 80);
                if (R(v1) != 0) goto LAF5864;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF5834);
                if (R(v0) == 0) goto LAF5864;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(v1, 15);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF585C);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5864:
                R.u64(v1, byte(controlMode));
                if (R(v1) != 0) goto LAF58A4;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0)
                {
                    PES6_BACK(0xAF556C);
                    goto LAF556C;
                }
                R.s32(a0, word(newCommands));
                R.s32(v1, 0x20000);
                R.u64(v1, R(a0) & R(v1));
                if (R(v1) == 0)
                {
                    PES6_BACK(0xAF556C);
                    goto LAF556C;
                }
                R.s32(v1, 13);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF589C);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF58A4:
                R.u64(a0, R(s4));
                PES6_CALL(0xAEA150, 0xAF58A4);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF556C);
                    goto LAF556C;
                }
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF387C
            Result step10Turn()
            {
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v1) + 0x26D8);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (R(v0) != 0) goto LAF38D4;
                R.u64(a1, half(facing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xAF38A8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 41);
                if (R(at) == 0) goto LAF38D4;
                R.u64(a0, half(ballBearing));
                R.u64(a1, half(facing));
                R.s32(a2, 640);
                PES6_CALL(turnToward, 0xAF38C8);
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAF38D4:
                R.u64(v0, half(facing));
                R.u64(a0, R(s4));
                R.s32(a1, 0x1700);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.u64(v0, byte(speedAdjustment));
                R.s32(a2, R.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0xAF38E8);
                R.s32(v1, word(info));
                R.s32(v0, 0x41C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF58BC;
            LAF390C:
                R.s32(v1, word(info));
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF5904;
            LAF3928:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAF3928);
                return finishWithTravel();
            LAF58BC:
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF58D8);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(a1, 692);
                R.s32(a0, word(info));
                R.s32(a2, 0x222E);
                PES6_CALL(0x209540, 0xAF58EC);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF58FC);
                setStep(0);
                PES6_BACK(0xAF390C);
                goto LAF390C;
            LAF5904:
                R.s32(v0, 3);
                delay(0xAF5908);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_BACK(0xAF3928);
                goto LAF3928;
            }

            // 0xAF3938
            Result step11ApplyMovement()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF3938);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF3940);
                if (R(v0) != 0) goto LAF5910;
            LAF3950:
                R.s32(a0, word(info));
                R.s32(v1, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) return finishWithTravel();
                R.s32(v1, 3);
                delay(0xAF3970);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                return finishWithTravel();
            LAF5910:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF5910);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) == R(v1)) goto LAF5950;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LAF5950;
                R.s32(v1, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAF5948);
                setStep(0);
                PES6_BACK(0xAF3950);
                goto LAF3950;
            LAF5950:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAF5950);
                if (R(v0) != 0) goto LAF59E0;
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) != R(v1)) goto LAF59E0;
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF59B4);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF59C4);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF59D8);
                setStep(0);
                PES6_BACK(0xAF3950);
                goto LAF3950;
            LAF59E0:
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF59E8);
                setStep(0);
                PES6_BACK(0xAF3950);
                goto LAF3950;
            }

            // 0xAF3978
            Result step18AdjustMotion()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF3978);
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(selectTackleMotion, 0xAF3984);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF39B0;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF39B0;
                delay(0xAF39A8);
                R.u64(v1, 0);
                goto LAF39BC;
            LAF39B0:
                delay(0xAF39B0);
                R.s32(v1, 1);
                goto LAF39BC;
            LAF39BC:
                if (R(v1) == 0) goto LAF59F0;
                return restoreLink();
            LAF59F0:
                R.s32(v0, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xAF5A0C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C990, 0xAF5A14);
                if (R(v0) == 0) goto LAF5A34;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF5A24);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
            LAF5A34:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF5A34);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF5A44);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) == R(v1)) goto LAF5A80;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LAF5A80;
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5A78);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5A80:
                R.u64(a0, half(facing));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                g.write<uint16_t>(player + travel, R.u32(a0));
                R.u64(a0, byte(side));
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) != R(v1)) goto LAF5AC8;
                R.s32(a0, 1);
                R.s32(v1, 0x590000);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                setStep(0);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                delay(0xAF5AC0);
                g.write<uint8_t>(player + 0x63, R.u32(v1));
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5AC8:
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5AD0);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF39CC
            Result step32Brake()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF39CC);
                c->f[3] = g.read<float>(player + posX);
                c->f[2] = g.read<float>(R.u32(s3) + 0xE0);
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = g.read<float>(R.u32(s3) + 0xE8);
                c->f[2] = ps2::sub(c->f[3], c->f[2]);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                multiply(v0, v0, v0);
                R.u64(at, 0 | 0x9001);
                accumulateProduct(v1, v1, v0);
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) == 0) goto LAF3A3C;
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(slowDown, 0xAF3A34);
            LAF3A3C:
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                g.write<uint8_t>(player + movementMode, 0);
                PES6_CALL(selectTackleMotion, 0xAF3A44);
                R.s32(v1, 0x590000);
                R.u64(a1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(a1) != 0) goto LAF3AAC;
                R.s32(v1, 0x590000);
                R.s32(a0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xAF3A68);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x26D8);
                    if (taken)
                        goto LAF3A7C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xAF3A74);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF3A98;
            LAF3A7C:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF3A98:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF3AAC;
                delay(0xAF3AA4);
                R.u64(a0, 0);
                goto LAF3AEC;
            LAF3AAC:
                R.u64(v1, byte(controlMode));
                if (R(v1) != 0) goto LAF5B28;
                if (R(a1) == 0) goto LAF5AD8;
                R.s32(a0, word(newCommands));
            LAF3AC4:
                R.s32(v1, 0x20000);
                R.u64(v1, R(a0) & R(v1));
                if (R(v1) == 0) goto LAF3AE8;
                R.s32(v1, 13);
                R.s32(a0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF3AE0);
                setStep(0);
                goto LAF3AEC;
            LAF3AE8:
                R.u64(a0, 0);
            LAF3AEC:
                if (R(a0) != 0) return finishWithTravel();
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF3B18;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF3B18;
                delay(0xAF3B10);
                R.u64(v1, 0);
                goto LAF3B24;
            LAF3B18:
                delay(0xAF3B18);
                R.s32(v1, 1);
                goto LAF3B24;
            LAF3B24:
                if (R(v1) != 0) return restoreLink();
                R.s32(v1, g.read<uint32_t>(R.u32(s3) + 0x4));
                R.s32(v0, 819);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0)) goto LAF3B5C;
                if (R(v1) == 0) goto LAF3B5C;
                R.s32(v0, 111);
                if (R(v1) == R(v0)) goto LAF3B5C;
                delay(0xAF3B54);
                R.s32(v0, 1);
                goto LAF3B68;
            LAF3B5C:
                delay(0xAF3B5C);
                R.u64(v0, 0);
                goto LAF3B68;
            LAF3B68:
                if (R(v0) == 0) goto LAF3C24;
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF3BB8);
                R.s32(v1, 0x66660000);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, v0);
                R.s32(a0, R.u32(v0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 25);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(a0, R.u32(v0) - R.u32(v1));
                PES6_CALL(0x2AE670, 0xAF3BE4);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF5B40;
                R.s32(v0, 1);
            LAF3C0C:
                if (R(v0) == 0) goto LAF3C24;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF3C14);
                if (R(v0) != 0) return finishWithTravel();
            LAF3C24:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF3C24);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF3C34);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) == R(v1)) goto LAF5C0C;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LAF5C0C;
                R.s32(v1, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAF3C6C);
                setStep(0);
                return finishWithTravel();
            LAF5AD8:
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[1] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xAF5B04);
                R.s32(at, 0x100000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0)
                {
                    PES6_BACK(0xAF3AE8);
                    goto LAF3AE8;
                }
                delay(0xAF5B20);
                R.s32(a0, word(newCommands));
                PES6_BACK(0xAF3AC4);
                goto LAF3AC4;
            LAF5B28:
                R.u64(a0, R(s4));
                PES6_CALL(0xAEA150, 0xAF5B28);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF3AE8);
                    goto LAF3AE8;
                }
                delay(0xAF5B38);
                R.s32(a0, 1);
                PES6_BACK(0xAF3AEC);
                goto LAF3AEC;
            LAF5B40:
                R.u64(a1, half(ballBearing));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xAF5B44);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 57);
                if (R(at) != 0) goto LAF5B70;
                R.u64(v0, byte(0x25));
                if (R(v0) == 0) goto LAF5B78;
            LAF5B68:
                delay(0xAF5B68);
                R.u64(v0, 0);
                PES6_BACK(0xAF3C0C);
                goto LAF3C0C;
            LAF5B70:
                delay(0xAF5B70);
                R.s32(v0, 1);
                PES6_BACK(0xAF3C0C);
                goto LAF3C0C;
            LAF5B78:
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = g.read<float>(R.u32(s3) + 0xE8);
                c->f[3] = g.read<float>(player + posX);
                c->f[2] = g.read<float>(R.u32(s3) + 0xE0);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[2] = ps2::sub(c->f[3], c->f[2]);
                FPU_SET_ACC(c, ps2::mul(c->f[0], c->f[0]));
                c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[2]));
                PES6_CALL(0x1CD9E0, 0xAF5B94);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, 0x10000);
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF5B68);
                    goto LAF5B68;
                }
                c->f[0] = g.read<float>(R.u32(s3) + 0xE8);
                c->f[1] = g.read<float>(player + posZ);
                c->f[3] = g.read<float>(player + posX);
                c->f[2] = g.read<float>(R.u32(s3) + 0xE0);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[2] = ps2::sub(c->f[3], c->f[2]);
                FPU_SET_ACC(c, ps2::mul(c->f[0], c->f[0]));
                c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[2]));
                PES6_CALL(0x1CD9E0, 0xAF5BD4);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(at, 0x10000);
                R.u64(at, R(at) | 0x9001);
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) != 0) goto LAF5C04;
                delay(0xAF5BFC);
                R.s32(v0, 1);
                PES6_BACK(0xAF3C0C);
                goto LAF3C0C;
            LAF5C04:
                delay(0xAF5C04);
                R.u64(v0, 0);
                PES6_BACK(0xAF3C0C);
                goto LAF3C0C;
            LAF5C0C:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAF5C0C);
                if (R(v0) != 0) goto LAF5C9C;
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) != R(v1)) goto LAF5C9C;
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF5C70);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF5C80);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5C94);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5C9C:
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5CA4);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF3C74
            Result step36Contest()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF3C74);
                R.u64(v1, R.s(s1) < 4);
                if (R(v1) != 0) goto LAF5CAC;
                R.s32(v1, word(info));
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x4));
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x8));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v1, R.u32(s1) - R.u32(v1));
                R.u64(at, R.s(v1) < 4);
                if (R(at) == 0) goto LAF5CAC;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(selectTackleMotion, 0xAF3CAC);
                delay(0xAF3CB4);
                R.u64(a0, byte(actionClass));
                goto LAF5CB0;
            LAF3CBC:
                delay(0xAF3CBC);
                R.s32(v1, 1);
                goto LAF3CC8;
            LAF3CC8:
                if (R(v1) != 0) return restoreLink();
                R.s32(v1, word(info));
                R.s32(v0, 750);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0)) goto LAF5CD0;
                R.s32(v0, 556);
                if (R(v1) == R(v0)) goto LAF5CD0;
                R.u64(at, R.s(s1) < 11);
            LAF3CF4:
                if (R(at) == 0) goto LAF5D74;
            LAF3CFC:
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0)) goto LAF3D1C;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(assignContestResponse, 0xAF3D14);
            LAF3D1C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF3D1C);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF3D2C);
                R.s32(a0, ball());
                R.s32(v1, 11);
                R.u64(a1, g.read<uint16_t>(R.u32(a0) + 0x84));
                if (R(a1) == R(v1)) goto LAF3D68;
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) != R(v1)) goto LAF5DDC;
                R.s32(v1, 15);
                if (R(a1) != R(v1)) goto LAF5DDC;
            LAF3D68:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1)) goto LAF5D80;
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF3D94);
                setStep(0);
                return finishWithTravel();
            LAF5CAC:
                R.u64(a0, byte(actionClass));
            LAF5CB0:
                R.s32(v1, 20);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0xAF3CBC);
                    goto LAF3CBC;
                }
                R.s32(v1, 16);
                if (R(a0) == R(v1))
                {
                    PES6_BACK(0xAF3CBC);
                    goto LAF3CBC;
                }
                delay(0xAF5CC8);
                R.u64(v1, 0);
                PES6_BACK(0xAF3CC8);
                goto LAF3CC8;
            LAF5CD0:
                R.u64(a1, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(0xAEFE50, 0xAF5CD4);
                if (R(v0) != 0) goto LAF5CF4;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF5CE4);
                delay(0xAF5CEC);
                R.u64(at, R.s(s1) < 11);
                PES6_BACK(0xAF3CF4);
                goto LAF3CF4;
            LAF5CF4:
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF5CFC);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xAF5D08);
                g.write<uint16_t>(player + turnStep, 0);
                R.s32(a0, 1);
                g.write<uint8_t>(player + state4A, 0);
                R.s32(v1, 0x590000);
                R.u64(a3, g.read<uint8_t>(player));
                R.s32(v0, 0x590000);
                R.s32(a1, 766);
                g.write<uint16_t>(player + opponentIndex, R.u32(a3));
                g.write<uint32_t>(player + 0x94, R.u32(a0));
                g.write<uint32_t>(player + approachX, 0);
                R.u64(a0, half(facing));
                g.write<uint16_t>(player + desiredTravel, R.u32(a0));
                g.write<uint16_t>(player + 0x3C, 0);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                g.write<uint8_t>(player + countdown, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                R.s32(a0, word(info));
                R.s32(a2, 20);
                PES6_CALL(setMotion, 0xAF5D58);
                R.s32(a0, 12);
                R.s32(v1, 80);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                delay(0xAF5D6C);
                setStep(R.u32(v1));
                return restoreLink();
            LAF5D74:
                R.s32(v0, 3);
                delay(0xAF5D78);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_BACK(0xAF3CFC);
                goto LAF3CFC;
            LAF5D80:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF5DB0);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF5DC0);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5DD4);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5DDC:
                R.s32(a0, 3);
                R.s32(v1, 1);
                g.write<uint8_t>(player + movementMode, R.u32(a0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5DEC);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF3D9C
            Result step37FollowContact()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF3D9C);
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint32_t>(R.u32(a0) + 0x4));
                c->f[0] = g.read<float>(R.u32(a0) + 0x38);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x8));
                R.s32(v1, R.u32(v1) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v1)) <= 0) goto LAF3DE4;
                delay(0xAF3DDC);
                R.u64(at, R.s(v1) < 5);
                goto LAF3DEC;
            LAF3DE4:
                R.s32(v1, 0 - R.u32(v1));
                R.u64(at, R.s(v1) < 5);
            LAF3DEC:
                if (R(at) != 0) goto LAF5DF4;
                R.u64(a0, byte(actionClass));
            LAF3DF8:
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF3E18;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF3E18;
                delay(0xAF3E10);
                R.u64(v1, 0);
                goto LAF3E24;
            LAF3E18:
                delay(0xAF3E18);
                R.s32(v1, 1);
                goto LAF3E24;
            LAF3E24:
                if (R(v1) != 0) return restoreLink();
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at) != 0) goto LAF5E08;
            LAF3E48:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF3E48);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF3E58);
                R.s32(a0, ball());
                R.s32(v1, 11);
                R.u64(a1, g.read<uint16_t>(R.u32(a0) + 0x84));
                if (R(a1) == R(v1)) goto LAF3E94;
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) != R(v1)) goto LAF5E90;
                R.s32(v1, 15);
                if (R(a1) != R(v1)) goto LAF5E90;
            LAF3E94:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1)) goto LAF5E34;
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF3EC0);
                setStep(0);
                return finishWithTravel();
            LAF5DF4:
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(selectTackleMotion, 0xAF5DF8);
                delay(0xAF5E00);
                R.u64(a0, byte(actionClass));
                PES6_BACK(0xAF3DF8);
                goto LAF3DF8;
            LAF5E08:
                R.s32(v1, 3);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                R.u64(v1, g.read<uint8_t>(player));
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xAF3E48);
                    goto LAF3E48;
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF5E24);
                PES6_BACK(0xAF3E48);
                goto LAF3E48;
            LAF5E34:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF5E64);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF5E74);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5E88);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5E90:
                R.s32(a0, 3);
                R.s32(v1, 1);
                g.write<uint8_t>(player + movementMode, R.u32(a0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF5EA0);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF3EC8
            Result step40TurnAndMove()
            {
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(s1));
                if (R(at) != 0) goto LAF5EA8;
                R.u64(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAF3EE8);
            LAF3EF0:
                R.u64(a0, R(s4));
            LAF3EF4:
                R.s32(a1, 6);
                PES6_CALL(selectTackleMotion, 0xAF3EF4);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF3EFC);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF3F28;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF3F28;
                delay(0xAF3F20);
                R.u64(v1, 0);
                goto LAF3F34;
            LAF3F28:
                delay(0xAF3F28);
                R.s32(v1, 1);
                goto LAF3F34;
            LAF3F34:
                if (R(v1) == 0) goto LAF5F18;
                return restoreLink();
            LAF5EA8:
                R.u64(a0, g.read<uint16_t>(R.u32(v1) + 0x30));
                PES6_CALL(0xAB33D0, 0xAF5EA8);
                R.u64(a0, R(s4));
                R.u64(a1, R(v0));
                PES6_CALL(0xA9DFF0, 0xAF5EB4);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(at, R.s(s1) < 19);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                {
                    const bool taken = R(at) != 0;
                    delay(0xAF5EEC);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    if (taken)
                    {
                        PES6_BACK(0xAF3EF0);
                        goto LAF3EF0;
                    }
                }
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xAF3EF0);
                    goto LAF3EF0;
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF5F08);
                delay(0xAF5F10);
                R.u64(a0, R(s4));
                PES6_BACK(0xAF3EF4);
                goto LAF3EF4;
            LAF5F18:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xAF5F18);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xAF5F24);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF5F2C);
                if (R(v0) != 0) goto LAF5F58;
            LAF5F3C:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xAF5F40);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAF5F48);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5F58:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF5F58);
                R.u64(v1, half(travel));
                R.s32(v0, 255);
                g.write<uint16_t>(player + 0x34, R.u32(v1));
                R.u64(v1, half(queuedAction));
                if (R(v1) != R(v0)) goto LAF5FAC;
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) == R(v0)) goto LAF5FBC;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LAF5FBC;
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF5FA4);
                setStep(0);
                PES6_BACK(0xAF5F3C);
                goto LAF5F3C;
            LAF5FAC:
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xAF5FAC);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF5FBC:
                R.u64(v1, half(facing));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E4F);
                g.write<uint16_t>(player + travel, R.u32(v1));
                R.u64(v1, byte(side));
                R.u64(a0, g.read<uint8_t>(player));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) != R(v0)) goto LAF6004;
                R.s32(v1, 1);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                delay(0xAF5FFC);
                g.write<uint8_t>(player + 0x63, R.u32(v0));
                PES6_BACK(0xAF5F3C);
                goto LAF5F3C;
            LAF6004:
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF600C);
                setStep(0);
                PES6_BACK(0xAF5F3C);
                goto LAF5F3C;
            }

            // 0xAF3F44
            Result step64SelectMotion()
            {
                g.write<uint8_t>(player + movementMode, 0);
                R.s32(v1, 417);
                R.s32(a0, word(info));
                R.u64(a0, g.read<uint16_t>(R.u32(a0) + 0x30));
                {
                    const bool taken = R(a0) == R(v1);
                    delay(0xAF3F54);
                    R.u64(s0, 0);
                    if (taken)
                        goto LAF6014;
                }
                R.s32(v1, 769);
                if (R(a0) == R(v1)) goto LAF6014;
                R.s32(v1, 768);
                if (R(a0) == R(v1)) goto LAF6014;
            LAF3F74:
                R.s32(v1, 1);
            LAF3F78:
                if (R(s0) == R(v1)) return finishWithTravel();
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(selectTackleMotion, 0xAF3F84);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF3FB0;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF3FB0;
                delay(0xAF3FA8);
                R.u64(v1, 0);
                goto LAF3FBC;
            LAF3FB0:
                delay(0xAF3FB0);
                R.s32(v1, 1);
                goto LAF3FBC;
            LAF3FBC:
                if (R(v1) == 0) goto LAF6088;
                return restoreLink();
            LAF6014:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C990, 0xAF6014);
                if (R(v0) == 0) goto LAF6078;
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) == R(v0)) goto LAF6060;
                R.u64(v0, g.read<uint8_t>(R.u32(s3)));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xAF6048);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0) != 0) goto LAF6078;
            LAF6060:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C040, 0xAF6060);
                if (R(v0) == 0) goto LAF6078;
                delay(0xAF6070);
                R.s32(s0, 1);
                PES6_BACK(0xAF3F74);
                goto LAF3F74;
            LAF6078:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF6078);
                delay(0xAF6080);
                R.s32(v1, 1);
                PES6_BACK(0xAF3F78);
                goto LAF3F78;
            LAF6088:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF6088);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF60A0);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xAF60AC);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a0) != R(v1)) goto LAF60FC;
            LAF60C8:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1)) goto LAF6124;
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF60F4);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF60FC:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAF60FC);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF60C8);
                    goto LAF60C8;
                }
                R.s32(a0, 3);
                R.s32(v1, 1);
                g.write<uint8_t>(player + movementMode, R.u32(a0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF611C);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF6124:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF6154);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF6164);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6178);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF3FCC
            Result step198Turn()
            {
                R.u64(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAF3FD0);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF3FD8);
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xAF3FE4);
                R.u64(a0, R(s4));
                PES6_CALL(0xA1DB30, 0xAF3FEC);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF3FF4);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF4004);
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF4014);
                setStep(0);
                return finishWithTravel();
            }

            // 0xAF401C
            Result step80TurnAndBrake()
            {
                R.s32(v0, 3);
                R.s32(v1, 0x590000);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a0, half(facing));
                R.s32(v0, 255);
                g.write<uint16_t>(player + desiredTravel, R.u32(a0));
                R.u64(a0, half(travel));
                g.write<uint16_t>(player + brakingTurn, R.u32(a0));
                R.u64(a0, byte(side));
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LAF4070;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xAF4068);
                R.u64(a0, c->hi);
                goto LAF4074;
            LAF4070:
                R.s32(a0, 1);
            LAF4074:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.u64(a0, half(ballBearing));
                R.s32(s1, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(s1)));
                R.s32(v1, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(s4));
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(s0, g.read<uint32_t>(R.u32(v1) + 0x158));
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.s32(a2, 0x1000);
                PES6_CALL(turnToward, 0xAF40AC);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(v1, word(info));
                R.s32(v0, 0x41B00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF6180;
            LAF40D8:
                R.u64(v1, g.read<uint8_t>(R.u32(s1) + 0x16));
                R.s32(v0, 2);
                if (R(v1) == R(v0)) goto LAF4158;
                R.s32(v0, 1);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 9);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 65);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 10);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 8);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 6);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 5);
                if (R(v1) == R(v0)) goto LAF4150;
                R.s32(v0, 4);
                if (R(v1) == R(v0)) goto LAF4150;
                goto LAF41D8;
            LAF4150:
                delay(0xAF4150);
                g.write<uint8_t>(player + countdown, 0);
                goto LAF41D8;
            LAF4158:
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(s1)));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) != R(v0)) goto LAF41D8;
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + 0x10C));
                PES6_CALL(coarseDistance, 0xAF4174);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (R(at) == 0) goto LAF41D8;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF4198);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LAF41AC;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF41A4);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF41C8;
            LAF41AC:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF41C8:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF41D8;
                g.write<uint8_t>(player + countdown, 0);
            LAF41D8:
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(s1)));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) != R(v0)) goto LAF6188;
                R.s32(v0, g.read<uint32_t>(R.u32(s1) + 0x114));
                R.u64(at, R(v0) < 289);
                if (R(at) != 0) goto LAF6188;
                delay(0xAF41FC);
                g.write<uint8_t>(player + countdown, 0);
                goto LAF6188;
            LAF4204:
                R.s32(v1, ball());
                R.s32(v0, 11);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) != R(v0)) goto LAF4220;
                g.write<uint8_t>(player + countdown, 0);
                g.write<uint8_t>(player + actionTicks, 0);
            LAF4220:
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF4220);
                delay(0xAF4228);
                R.s32(at, 0x10000);
                goto LAF42CC;
            LAF4234:
                if (R(at) == 0) goto LAF4268;
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(slowDown, 0xAF4258);
                delay(0xAF4260);
                R.u64(at, R.s(s0) < 0x3100);
                goto LAF42A4;
            LAF4268:
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, 0x44800000);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                R.s32(v0, 0x40000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                PES6_CALL_NOP(slowDown, 0xAF4298);
                R.u64(at, R.s(s0) < 0x3100);
            LAF42A4:
                if (R(at) == 0) goto LAF61B0;
            LAF42AC:
                R.u64(v0, R.s(s0) < 0x2400);
                if (R(v0) != 0) goto LAF42C8;
                R.s32(a0, word(speed));
                R.s32(a1, 512);
                PES6_CALL(0xA1FE80, 0xAF42BC);
                g.write<uint32_t>(player + speed, R.u32(v0));
            LAF42C8:
                R.s32(at, 0x10000);
            LAF42CC:
                R.u64(at, R(at) | 0x4401);
                R.u64(at, R.s(s0) < R.s(at));
                if (R(at) == 0) goto LAF4434;
                R.s32(a0, word(info));
                R.s32(v0, 368);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0)) goto LAF4420;
                R.s32(v0, 389);
                if (R(v1) == R(v0)) goto LAF43CC;
                R.s32(v0, 766);
                if (R(v1) == R(v0)) goto LAF4310;
                delay(0xAF4308);
                R.u64(a1, half(facing));
                goto LAF4424;
            LAF4310:
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(v0, 0x40800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF61D0;
            LAF432C:
                R.s32(v1, word(info));
                R.s32(v0, 0x41A00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF4384;
                R.u64(at, R.s(s0) < 0x7901);
                if (R(at) != 0) goto LAF4384;
                R.s32(v0, g.read<uint32_t>(R.u32(s1) + 0x1C));
                R.u64(at, R.s(v0) < 0x401);
                if (R(at) != 0) goto LAF4384;
                R.u64(a1, g.read<uint16_t>(R.u32(s1) + 0x28));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xAF4368);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (R(at) == 0) goto LAF4384;
                g.write<uint8_t>(player + countdown, 0);
            LAF4384:
                R.s32(v0, 0x590000);
                R.s32(v1, 0x7FFF);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1F38));
                if (R(v0) == R(v1)) goto LAF43CC;
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4398);
                if (R(v0) != 0) goto LAF43CC;
                R.u64(at, R.s(s0) < 0x7900);
                if (R(at) == 0) goto LAF43CC;
                R.u64(v0, byte(countdown));
                R.u64(at, R.s(v0) < 2);
                if (R(at) == 0) goto LAF43CC;
                R.s32(v0, 2);
                g.write<uint8_t>(player + countdown, R.u32(v0));
            LAF43CC:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF4434;
                R.u64(a0, half(ballBearing));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xAF43FC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0) != 0) goto LAF4434;
                g.write<uint8_t>(player + actionTicks, 0);
                delay(0xAF4418);
                g.write<uint8_t>(player + countdown, 0);
                goto LAF4434;
            LAF4420:
                R.u64(a1, half(facing));
            LAF4424:
                R.u64(a0, R(s2));
                R.s32(a2, 0x1000);
                PES6_CALL(turnAtTickRate, 0xAF4428);
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAF4434:
                R.u64(a0, R(s4));
                R.s32(a1, 22);
                PES6_CALL(testActionChange, 0xAF4438);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAF4440);
                if (R(v0) != 0) return finishWithTravel();
                R.u64(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA26180, 0xAF4454);
                if (R(v0) != 0) return finishWithTravel();
                R.u64(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0)) goto LAF4530;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAF4480);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LAF4494;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF448C);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF44B0;
            LAF4494:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LAF44B0:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF4530;
                R.u64(a1, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(v0, R.u32(a1) << 4);
                R.s32(a1, R.u32(v0) - R.u32(a1));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(a1) << 3);
                R.s32(a1, R.u32(v0) - R.u32(a1));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(a1) << 8);
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x97));
                R.u64(v0, R(v0) & 0x7F);
                R.u64(at, R.s(v0) < 91);
                if (R(at) != 0) goto LAF4530;
                R.u64(at, 0 | 0x9000);
                R.u64(at, R.s(s0) < R.s(at));
                if (R(at) == 0) goto LAF4530;
                R.u64(a0, R(s4));
                PES6_CALL(0xAF6840, 0xAF4520);
                if (R(v0) != 0) return finishWithTravel();
            LAF4530:
                R.u64(a1, half(travel));
                R.u64(a0, R(s2));
                R.s32(a2, 0x800);
                PES6_CALL(turnAtTickRate, 0xAF4538);
                R.u64(at, R.s(s0) < 0x7900);
                {
                    const bool taken = R(at) == 0;
                    delay(0xAF4544);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    if (taken)
                        goto LAF61E8;
                }
                R.u64(v0, byte(countdown));
                if (R(v0) != 0) goto LAF61E8;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x41000000);
                c->f[1] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAF61E8;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0xC00);
                if (R(at) == 0) goto LAF61E8;
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(s1)));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v1) != R(v0)) goto LAF61E8;
                R.u64(a0, R(s4));
                PES6_CALL(0xA9C640, 0xAF459C);
                R.u64(a0, half(facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xAF45A8);
                R.u64(v1, R(v0) & 0xFFFF);
                R.u64(at, R.s(v1) < 81);
                if (R(at) == 0) goto LAF61E8;
                R.s32(v1, word(goalDistance));
                R.s32(at, 0x1900000);
                R.u64(at, R(v1) < R(at));
                if (R(at) == 0) goto LAF61E8;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26EC));
                g.write<uint8_t>(player + countdown, R.u32(v1));
                R.u64(v1, half(step));
                R.s32(v1, R.u32(v1) + 1);
                delay(0xAF45E8);
                setStep(R.u32(v1));
                return finishWithTravel();
            LAF6180:
                delay(0xAF6180);
                g.write<uint8_t>(player + countdown, 0);
                PES6_BACK(0xAF40D8);
                goto LAF40D8;
            LAF6188:
                R.s32(v1, word(info));
                R.s32(v0, 368);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xAF4220);
                    goto LAF4220;
                }
                R.s32(v0, 389);
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xAF4204);
                    goto LAF4204;
                }
                delay(0xAF61A8);
                R.u64(at, R.s(s0) < 0x3101);
                PES6_BACK(0xAF4234);
                goto LAF4234;
            LAF61B0:
                R.s32(a0, word(speed));
                R.u64(at, R.s(a0) < 0x401);
                if (R(at) != 0)
                {
                    PES6_BACK(0xAF42AC);
                    goto LAF42AC;
                }
                R.s32(a1, 0x800);
                PES6_CALL(0xA1FE80, 0xAF61C0);
                delay(0xAF61C8);
                g.write<uint32_t>(player + speed, R.u32(v0));
                PES6_BACK(0xAF42C8);
                goto LAF42C8;
            LAF61D0:
                R.u64(a1, half(facing));
                R.u64(a0, R(s2));
                R.s32(a2, 0x1000);
                PES6_CALL(turnAtTickRate, 0xAF61D8);
                delay(0xAF61E0);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xAF432C);
                goto LAF432C;
            LAF61E8:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF61E8);
                if (R(v0) != 0) goto LAF62A0;
            LAF61F8:
                R.u64(v1, byte(actionTicks));
                if (R(v1) != 0) goto LAF62AC;
                R.u64(a0, byte(countdown));
                if (R(a0) == 0) goto LAF6264;
                R.s32(v1, 1);
                if (R(a0) != R(v1)) goto LAF622C;
                R.u64(at, 0 | 0xA901);
                R.u64(at, R.s(s0) < R.s(at));
                if (R(at) == 0) goto LAF6264;
            LAF622C:
                R.s32(a0, word(info));
                R.s32(v1, 0x40C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.u64(a1, half(facing));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0xAF624C);
                R.u64(v1, R(v0) & 0xFFFF);
                R.u64(v1, R.s(v1) < 40);
                if (R(v1) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
            LAF6264:
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF626C);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAF6278);
                g.write<uint32_t>(player + speed, 0);
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LAF62B8;
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAF6298);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF62A0:
                g.write<uint8_t>(player + countdown, 0);
                delay(0xAF62A4);
                g.write<uint8_t>(player + actionTicks, 0);
                PES6_BACK(0xAF61F8);
                goto LAF61F8;
            LAF62AC:
                R.s32(v1, R.u32(v1) - 1);
                delay(0xAF62B0);
                g.write<uint8_t>(player + actionTicks, R.u32(v1));
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF62B8:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF62E8);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF62F8);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF630C);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF45F0
            Result step81TrackOpponent()
            {
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LAF462C;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xAF4624);
                R.u64(v1, c->hi);
                goto LAF4630;
            LAF462C:
                R.s32(v1, 1);
            LAF4630:
                R.s32(v0, R.u32(v1) << 3);
                R.s32(a0, 0x590000);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(a0, R.u32(a0) - 0x1A50);
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(a1, R.u32(v0) << 6);
                R.s32(v0, 0xC6520000);
                R.s32(s0, R.u32(a0) + R.u32(a1));
                R.u64(v0, R(v0) | 0x6400);
                R.u64(a0, R(s0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[13] = std::bit_cast<float>(0u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[12] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(angleTo, 0xAF466C);
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(a1, 192);
                R.u64(a0, R(s1));
                PES6_CALL(0xBBB990, 0xAF467C);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s1));
                c->f[0] = g.read<float>(R.u32(s0) + 0xE0);
                R.s32(a1, 192);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[21] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0xBBB9C0, 0xAF4698);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                c->f[0] = g.read<float>(R.u32(s0) + 0xE8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[20] = ps2::add(c->f[0], c->f[1]);
                c->f[12] = FPU_MOV_S(c->f[21]);
                c->f[13] = FPU_MOV_S(c->f[20]);
                PES6_CALL(angleTo, 0xAF46B8);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[21]));
                R.u64(s1, R(v0) & 0xFFFF);
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[20]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xAF46D4);
                if (int32_t(R.u32(v0)) < 0) goto LAF46F0;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAF46E8);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAF470C;
            LAF46F0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LAF470C:
                PES6_CALL_NOP(0x1CD9E0, 0xAF470C);
                R.u64(v0, g.read<uint8_t>(R.u32(s0)));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a1, R(s1));
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.u64(a2, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.s32(t0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a3, 0xC00);
                PES6_CALL(0xAA3CF0, 0xAF4734);
                R.u64(a0, R(s4));
                R.s32(a1, 22);
                PES6_CALL(testActionChange, 0xAF4740);
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xAF4748);
                if (R(v0) != 0) return finishWithTravel();
                R.u64(a1, half(ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xA26180, 0xAF475C);
                if (R(v0) != 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF476C);
                if (R(v0) != 0) goto LAF6314;
                R.u64(a0, g.read<uint8_t>(R.u32(s0) + 0x16));
                R.s32(v1, 14);
                if (R(a0) == R(v1)) return finishWithTravel();
            LAF478C:
                R.u64(v1, byte(countdown));
                if (R(v1) != 0) return finishWithTravel();
                R.s32(a0, word(commands));
                R.s32(v1, 0x40000);
                R.u64(v1, R(a0) & R(v1));
                if (R(v1) == 0) goto LAF47BC;
                R.s32(v1, 15);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF47B4);
                setStep(0);
                return finishWithTravel();
            LAF47BC:
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF47C4);
                setStep(0);
                return finishWithTravel();
            LAF6314:
                delay(0xAF6314);
                g.write<uint8_t>(player + countdown, 0);
                PES6_BACK(0xAF478C);
                goto LAF478C;
            }

            // 0xAF47CC
            Result step224CompareSkills()
            {
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF47CC);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA3540, 0xAF47D4);
                R.s32(at, 0x10000);
                R.u64(at, R(at) | 0x4401);
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) == 0) goto LAF631C;
            LAF47F0:
                R.s32(v0, word(commands));
            LAF47F4:
                R.u64(v0, R(v0) & 0x200);
                if (R(v0) != 0) goto LAF6344;
                R.u64(a0, byte(side));
            LAF4804:
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LAF483C;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xAF4834);
                R.u64(a0, c->hi);
                goto LAF4840;
            LAF483C:
                R.s32(a0, 1);
            LAF4840:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(a0, 0x590000);
                R.s32(s1, R.u32(v0) + R.u32(v1));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.u64(a2, g.read<uint8_t>(R.u32(s1) + 0x12));
                R.s32(a1, 50);
                R.u64(v1, g.read<uint8_t>(R.u32(s1) + 0x11));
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6C));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF48A0);
                R.u64(v1, g.read<uint8_t>(R.u32(s1)));
                R.u64(at, 0 | 0xC401);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(s4));
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x158));
                R.u64(at, R(v1) < R(at));
                {
                    const bool taken = R(at) == 0;
                    delay(0xAF48C0);
                    R.u64(a0, R(v0) & 0xFF);
                    if (taken)
                        return finishWithTravel();
                }
                R.u64(a0, R(a0) & 0xFF);
                R.u64(v1, R(s0) & 0xFF);
                R.s32(v1, R.u32(a0) - R.u32(v1));
                R.s32(a1, R.u32(v1) - 50);
                R.s32(a0, word(speed));
                R.s32(v1, g.read<uint32_t>(R.u32(s1) + 0x1C));
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.u64(at, R.s(a0) < R.s(v1));
                if (R(at) == 0) return finishWithTravel();
                delay(0xAF48F0);
                g.write<uint32_t>(R.u32(s1) + 0x1C, R.u32(a0));
                return finishWithTravel();
            LAF631C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF631C);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF47F0);
                    goto LAF47F0;
                }
                R.s32(a0, word(info));
                R.s32(a1, 692);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF6334);
                delay(0xAF633C);
                R.s32(v0, word(commands));
                PES6_BACK(0xAF47F4);
                goto LAF47F4;
            LAF6344:
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x73));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAF638C);
                delay(0xAF6394);
                R.u64(a0, byte(side));
                PES6_BACK(0xAF4804);
                goto LAF4804;
            }

            // 0xAF48F8
            Result step96SelectResponse()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 4);
                g.write<uint8_t>(player + movementMode, 0);
                PES6_CALL(selectTackleMotion, 0xAF4900);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF492C;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF492C;
                delay(0xAF4924);
                R.u64(v1, 0);
                goto LAF4938;
            LAF492C:
                delay(0xAF492C);
                R.s32(v1, 1);
                goto LAF4938;
            LAF4938:
                if (R(v1) == 0) goto LAF639C;
                return restoreLink();
            LAF639C:
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF639C);
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xAF63A4);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(assignContestResponse, 0xAF63B0);
                R.u64(v1, R.s(s1) < 26);
                if (R(v1) != 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF63CC);
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xAF63D8);
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAF63E4);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF4948
            Result step144Recover()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF4948);
                R.s32(v0, 3);
                R.u64(a0, R(s4));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_CALL(0xA0BEF0, 0xAF4958);
                if (R(v0) != 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4968);
                if (R(v0) == 0) goto LAF6484;
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF4978);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0)) goto LAF63EC;
            LAF4994:
                R.u64(v1, byte(side));
            LAF4998:
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E4F);
                R.u64(a0, g.read<uint8_t>(player));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) == R(v0)) goto LAF642C;
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF49C0);
                setStep(0);
                goto LAF6484;
            LAF63EC:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4994);
                    goto LAF4994;
                }
                if (R(v0) != 0) goto LAF6414;
            LAF6404:
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF640C);
                setStep(0);
                goto LAF6484;
            LAF6414:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAF6414);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF6404);
                    goto LAF6404;
                }
                delay(0xAF6424);
                R.u64(v1, byte(side));
                PES6_BACK(0xAF4998);
                goto LAF4998;
            LAF642C:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF645C);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF646C);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v0, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
            LAF6484:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF6484);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF49C8
            Result step160TurnAndRecover()
            {
                R.u64(a1, half(turnStep));
                R.u64(a0, R(s4));
                PES6_CALL(turnToDesiredTravel, 0xAF49CC);
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF49D4);
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF49E4);
                if (R(v0) == 0) goto LAF652C;
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF49F4);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(v1) != R(v0)) goto LAF6494;
            LAF4A10:
                R.u64(v1, byte(side));
            LAF4A14:
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E4F);
                R.u64(a0, g.read<uint8_t>(player));
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(a0) == R(v0)) goto LAF64D4;
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF4A3C);
                setStep(0);
                goto LAF652C;
            LAF6494:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4A10);
                    goto LAF4A10;
                }
                if (R(v0) != 0) goto LAF64BC;
            LAF64AC:
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF64B4);
                setStep(0);
                goto LAF652C;
            LAF64BC:
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xAF64BC);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xAF64AC);
                    goto LAF64AC;
                }
                delay(0xAF64CC);
                R.u64(v1, byte(side));
                PES6_BACK(0xAF4A14);
                goto LAF4A14;
            LAF64D4:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF6504);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF6514);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v0, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
            LAF652C:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF652C);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF4A44
            Result steps192To196Turn()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xA009A0, 0xAF4A44);
                R.u64(a0, R(s4));
                PES6_CALL(0xA55580, 0xAF4A4C);
                R.u64(a0, byte(actionClass));
                R.s32(v1, 16);
                if (R(a0) == R(v1)) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4A64);
                if (R(v0) != 0) goto LAF653C;
            LAF4A74:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF4A74);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAF4A7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF4A84);
                return restoreLink();
            LAF653C:
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAF6544);
                R.s32(v0, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF6554);
                setStep(0);
                PES6_BACK(0xAF4A74);
                goto LAF4A74;
            }

            // 0xAF4A94
            Result step201TrackContact()
            {
                R.u64(a0, R(s4));
                R.s32(a1, -300);
                PES6_CALL(0xA99360, 0xAF4A98);
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4AA0);
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAF4AD4);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4ADC);
                if (R(v0) != 0) goto LAF655C;
            LAF4AEC:
                R.s32(a0, word(info));
                R.s32(a1, 28);
                PES6_CALL(testFrame, 0xAF4AF0);
                if (R(v0) == 0) return finishWithTravel();
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LAF4B3C;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xAF4B34);
                R.u64(a0, c->hi);
                goto LAF4B40;
            LAF4B3C:
                R.s32(a0, 1);
            LAF4B40:
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v1, 0x590000);
                R.s32(a0, R.u32(v0) + R.u32(a0));
                R.s32(v1, R.u32(v1) - 0x1A50);
                R.s32(v0, word(info));
                R.s32(a0, R.u32(a0) << 6);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                {
                    const bool taken = R(v0) == 0;
                    delay(0xAF4B5C);
                    R.s32(s0, R.u32(v1) + R.u32(a0));
                    if (taken)
                        goto LAF4B78;
                }
                R.u64(a0, R(s4));
                R.s32(a1, 14);
                PES6_CALL(0x27D0B0, 0xAF4B68);
                goto LAF4B84;
            LAF4B78:
                R.u64(a0, R(s4));
                R.s32(a1, 15);
                PES6_CALL(0x27D0B0, 0xAF4B7C);
            LAF4B84:
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(s0)));
                c->f[12] = g.read<float>(R.u32(v0) + 0x1E6C);
                c->f[15] = g.read<float>(R.u32(s0) + 0xE8);
                R.s32(v0, 0x590000);
                c->f[13] = g.read<float>(R.u32(v0) + 0x1E74);
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.u64(s1, g.read<uint16_t>(R.u32(v0) + 0x128));
                c->f[14] = g.read<float>(R.u32(s0) + 0xE0);
                PES6_CALL(bearingBetween, 0xAF4BA8);
                R.u64(a0, R(s1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xAF4BB4);
                R.u64(v1, R(v0) & 0xFFFF);
                R.u64(at, R.s(v1) < 32);
                if (R(at) == 0) return finishWithTravel();
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(R.u32(v1) + 0x1E6C);
                c->f[0] = g.read<float>(R.u32(v0) + 0x1E74);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s0));
                PES6_CALL(0x9B33A0, 0xAF4BEC);
                R.u64(v1, R(v0) << 32);
                R.s32(at, 0x10000);
                R.u64(v1, R.s(v1) >> 32);
                R.u64(at, R(v1) < R(at));
                if (R(at) == 0) goto LAF6574;
                R.u64(v1, R(v1) < 0x2400);
                if (R(v1) != 0) return finishWithTravel();
                R.s32(a0, word(info));
                R.s32(a1, 40);
                R.s32(a2, 4);
                PES6_CALL(setMotion, 0xAF4C20);
                R.u64(v0, half(facing));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v1, word(info));
                R.u64(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.u64(v0, R(v0) ^ 0x1);
                g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                R.u64(v0, g.read<uint8_t>(R.u32(s0)));
                g.write<uint16_t>(player + opponentIndex, R.u32(v0));
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAF4C4C);
                R.s32(v1, 199);
                delay(0xAF4C58);
                setStep(R.u32(v1));
                return finishWithTravel();
            LAF655C:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF655C);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAF656C);
                setStep(0);
                PES6_BACK(0xAF4AEC);
                goto LAF4AEC;
            LAF6574:
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAF6574);
                R.s32(a0, word(info));
                R.s32(a1, 8);
                PES6_CALL(0x207390, 0xAF6580);
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6590);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF4C60
            Result step199Contest()
            {
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4C60);
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xAF4C6C);
                R.s32(v0, ball());
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF4C80);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a2, byte(speedAdjustment));
                R.s32(v0, 0x1900);
                R.u64(a1, half(desiredTravel));
                R.s32(v1, R.u32(a2) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(a2, R.u32(v0) - R.u32(v1));
                PES6_CALL(tryContestedApproach, 0xAF4CA8);
                if (R(v0) != 0) return finishWithTravel();
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF4CC0);
                setStep(0);
                return finishWithTravel();
            }

            // 0xAF4CC8
            Result step203MotionWindow()
            {
                R.s32(v0, 0x469C0000);
                R.s32(a0, word(info));
                R.u64(v0, R(v0) | 0x71C7);
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 2);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF4D2C;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAF4D24);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAF4D48;
            LAF4D2C:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAF4D48:
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4D4C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF4D54);
                if (R(v0) == 0) goto LAF6598;
                return restoreLink();
            LAF6598:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF6598);
                if (R(v0) != 0) goto LAF65F4;
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAF65D4);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAF65DC);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF65E4);
                return restoreLink();
            LAF65F4:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF65F4);
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6604);
                setStep(0);
                return restoreLink();
            }

            // 0xAF4D6C
            Result step204MotionWindow()
            {
                R.s32(v0, 0x46D50000);
                R.s32(a0, word(info));
                R.u64(v0, R(v0) | 0x5556);
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 2);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF4DD0;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAF4DC8);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAF4DEC;
            LAF4DD0:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAF4DEC:
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4DF0);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF4DF8);
                if (R(v0) == 0) goto LAF660C;
                return restoreLink();
            LAF660C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF660C);
                if (R(v0) != 0) goto LAF6668;
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAF6648);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAF6650);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF6658);
                return restoreLink();
            LAF6668:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF6668);
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6678);
                setStep(0);
                return restoreLink();
            }

            // 0xAF4E10
            Result step205MotionWindow()
            {
                R.s32(v0, 0x47000000);
                R.s32(a0, word(info));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x2FD8));
                R.s32(v0, R.u32(v0) - 2);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = g.fdiv(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LAF4E70;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAF4E68);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAF4E8C;
            LAF4E70:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAF4E8C:
                g.write<uint16_t>(player + turnStep, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4E90);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF4E98);
                if (R(v0) == 0) goto LAF6680;
                return restoreLink();
            LAF6680:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF6680);
                if (R(v0) != 0) goto LAF66DC;
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s4));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAF66BC);
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xAF66C4);
                R.u64(a0, R(s4));
                PES6_CALL(0xA0D4F0, 0xAF66CC);
                return restoreLink();
            LAF66DC:
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF66DC);
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF66EC);
                setStep(0);
                return restoreLink();
            }

            // 0xAF4EB0
            Result step206SelectMotion()
            {
                R.u64(a0, R(s4));
                PES6_CALL(sampleAction, 0xAF4EB0);
                R.s32(v1, word(info));
                R.s32(v0, 928);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0)) goto LAF4ED4;
                delay(0xAF4ECC);
                R.u64(a0, R(s4));
                goto LAF4EEC;
            LAF4ED4:
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(selectTackleMotion, 0xAF4ED8);
                delay(0xAF4EE0);
                R.u64(a0, byte(actionClass));
                goto LAF4EF8;
            LAF4EEC:
                R.u64(a1, 0);
                PES6_CALL(selectTackleMotion, 0xAF4EEC);
                R.u64(a0, byte(actionClass));
            LAF4EF8:
                R.s32(v1, 20);
                if (R(a0) == R(v1)) goto LAF4F18;
                R.s32(v1, 16);
                if (R(a0) == R(v1)) goto LAF4F18;
                delay(0xAF4F10);
                R.u64(v1, 0);
                goto LAF4F24;
            LAF4F18:
                delay(0xAF4F18);
                R.s32(v1, 1);
                goto LAF4F24;
            LAF4F24:
                if (R(v1) == 0) goto LAF66F4;
                return restoreLink();
            LAF66F4:
                R.u64(a0, R(s4));
                PES6_CALL(0xA0BEF0, 0xAF66F4);
                if (R(v0) != 0) return restoreLink();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF6704);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAF4FE0);
                    return finishWithTravel();
                }
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF6714);
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) != 0) goto LAF6768;
                R.u64(a0, half(facing));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                g.write<uint16_t>(player + travel, R.u32(a0));
                R.u64(a0, byte(side));
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1)) goto LAF6778;
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6760);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF6768:
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF6770);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            LAF6778:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x63, R.u32(a1));
                R.s32(v0, 0x590000);
                g.write<uint32_t>(player + 0xAC, R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA997C0, 0xAF67A8);
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xAF67B8);
                g.write<uint16_t>(player + 0x34, R.u32(v0));
                R.s32(v1, 27);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF67CC);
                setStep(0);
                PES6_BACK(0xAF4FE0);
                return finishWithTravel();
            }

            // 0xAF4F34
            Result step207FollowThrough()
            {
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, a0);
                R.u64(v1, half(facing));
                R.s32(v0, 0x41000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(v0, R(a0) & 0xFFFF);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.s32(v0, word(info));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAF67D4;
            LAF4F7C:
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF4F7C);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4F84);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF4F94);
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAF4FA4);
                setStep(0);
                return finishWithTravel();
            LAF67D4:
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0xA));
                delay(0xAF67DC);
                g.write<uint32_t>(player + savedSpeed, R.u32(v0));
                PES6_BACK(0xAF4F7C);
                goto LAF4F7C;
            }

            // 0xAF4FAC
            Result step208ApplyMotion()
            {
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAF4FAC);
                R.u64(a0, R(s4));
                PES6_CALL(sampleMovement, 0xAF4FB4);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAF4FBC);
                if (R(v0) == 0) return finishWithTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAF4FCC);
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
                return finishWithTravel();
            }

            // 0xAF4FE0
            Result finishWithTravel()
            {
                R.u64(a0, half(travel));
                return finishContact();
            }

            // 0xAF4FE4
            Result finishContact()
            {
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                g.write<uint16_t>(player + savedHeading, R.u32(a0));
                R.u64(a0, byte(side));
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) != R(v1)) return restoreLink();
                R.s32(a0, ball());
                R.s32(v1, 15);
                R.u64(a0, g.read<uint16_t>(R.u32(a0) + 0x84));
                if (R(a0) == R(v1)) goto LAF67E4;
                R.s32(v1, 3);
            LAF5024:
                if (R(a0) == R(v1)) goto LAF5044;
                R.s32(v1, 11);
                if (R(a0) == R(v1)) goto LAF5044;
                R.s32(v1, 4);
                if (R(a0) != R(v1)) return restoreLink();
            LAF5044:
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xAF5048);
                R.u64(a0, R(s4));
                PES6_CALL(0xA1DB30, 0xAF5050);
                return restoreLink();
            LAF67E4:
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E19));
                if (R(a1) == R(v1))
                {
                    PES6_BACK(0xAF5044);
                    goto LAF5044;
                }
                delay(0xAF67F4);
                R.s32(v1, 3);
                PES6_BACK(0xAF5024);
                goto LAF5024;
            }

            // 0xAF67FC
            Result restoreLink()
            {
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            }
        };

        Result standingTackle(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0xE0, 0xA0, 9, 2};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            StandingTackle action{{g, g.ctx(), {g.ctx()}, player}};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xAF682C);
        }

        struct SlideTackle : Action
        {
            // 0xAE6F90
            Result dispatch()
            {
                R.s32(a1, -500);
                R.u64(s0, R(a0));
                PES6_CALL(0xA99360, 0xAE6FA8);
                R.u64(a0, R(s0));
                R.s32(a1, 1);
                PES6_CALL(setAttentionMode, 0xAE6FB4);
                R.u64(v0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s0));
                PES6_CALL(0xAABED0, 0xAE6FD4);
                R.u64(v1, half(step));
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    delay(0xAE6FE4);
                    R.s32(a0, word(info));
                    return step5Brake();
                }
                R.s32(v0, 19);
                if (R(v1) == R(v0))
                {
                    delay(0xAE6FF0);
                    R.s32(a0, word(info));
                    return step19Finish();
                }
                R.s32(v0, 18);
                if (R(v1) == R(v0))
                {
                    delay(0xAE6FFC);
                    R.s32(a0, word(info));
                    return step18Finish();
                }
                R.s32(v0, 17);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7008);
                    R.s32(a0, word(info));
                    return step17Recover();
                }
                R.s32(v0, 129);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7014);
                    R.s32(v0, 3);
                    return step129Recover();
                }
                R.s32(a1, 20);
                if (R(v1) == R(a1))
                {
                    delay(0xAE7020);
                    R.s32(v1, word(info));
                    return step20Steer();
                }
                R.s32(v0, 21);
                if (R(v1) == R(v0))
                {
                    delay(0xAE702C);
                    R.s32(a0, word(info));
                    return step21Turn();
                }
                R.s32(v0, 8);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7038);
                    R.s32(v0, word(0x94));
                    return step8Steer();
                }
                R.s32(v0, 7);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7044);
                    R.s32(a0, word(info));
                    return step7ContactFrame();
                }
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7050);
                    R.s32(v1, word(info));
                    return step3Deflect();
                }
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                {
                    delay(0xAE705C);
                    R.s32(a0, word(info));
                    return step2Advance();
                }
                R.s32(v0, 16);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7068);
                    R.s32(a0, word(info));
                    return step16Turn();
                }
                R.s32(v0, 12);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7074);
                    R.s32(a0, word(info));
                    return step12Turn();
                }
                if (R(v1) == 0)
                {
                    delay(0xAE707C);
                    R.u64(a0, R(s0));
                    return step0Begin();
                }
                delay(0xAE7084);
                R.s32(v0, 3);
                return applyMovementMode();
            }

            // 0xAE708C
            Result step0Begin()
            {
                R.u64(a1, 0);
                PES6_CALL(beginSlide, 0xAE708C);
                return finishSlide();
            }

            // 0xAE709C
            Result step12Turn()
            {
                R.s32(v0, 734);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAE70A4);
                    R.s32(a1, 60);
                    goto LAE710C;
                }
                R.s32(v0, 733);
                if (R(v1) == R(v0))
                {
                    delay(0xAE70B0);
                    R.s32(a1, 60);
                    goto LAE70C0;
                }
                delay(0xAE70B8);
                R.s32(v1, word(info));
                goto LAE7204;
            LAE70C0:
                PES6_CALL_NOP(testFrame, 0xAE70C0);
                if (R(v0) != 0)
                {
                    delay(0xAE70C8);
                    R.u64(a0, R(s0));
                    goto LAE8AA8;
                }
            LAE70D0:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAE70F4);
                    R.u64(a2, byte(team));
                    goto LAE8AC0;
                }
                R.u64(a0, R(s0));
                PES6_CALL(sampleMovement, 0xAE70FC);
                goto LAE7200;
            LAE710C:
                PES6_CALL_NOP(testFrame, 0xAE710C);
                if (R(v0) != 0)
                {
                    delay(0xAE7114);
                    R.u64(a0, R(s0));
                    goto LAE8B34;
                }
            LAE711C:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7140);
                    R.u64(a0, R(s0));
                    goto LAE71C0;
                }
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7190);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE71B0);
                delay(0xAE71B8);
                g.write<uint16_t>(player + facing, R.u32(v0));
                goto LAE7200;
            LAE71C0:
                R.s32(a1, 45);
                PES6_CALL(0xA9DEB0, 0xAE71C0);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAE71F8);
            LAE7200:
                R.s32(v1, word(info));
            LAE7204:
                R.s32(v0, 0x42000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7214);
                    R.s32(v0, 3);
                    goto LAE728C;
                }
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE7220);
                R.s32(v0, 0x590000);
                R.s32(a3, ball());
                R.u64(a2, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v1, 0x590000);
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                R.s32(a2, R.u32(a2) << 2);
                R.s32(v0, 0x590000);
                R.s32(a2, R.u32(a2) + R.u32(a3));
                c->f[0] = g.read<float>(R.u32(a2) + 0x47C);
                g.write<float>(R.u32(a3) + 0x1454, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E6));
                R.s32(a2, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                c->f[0] = g.read<float>(R.u32(v1) + 0xB7C);
                g.write<float>(R.u32(a2) + 0x145C, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE7274);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE727C);
                delay(0xAE7284);
                R.s32(v0, word(info));
                goto LAE7320;
            LAE728C:
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE7294);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE729C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE72AC;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE72AC:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE72C0);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE72C8);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE72D8;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE72D8:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE72E8);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE72F0);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE7300;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE7300:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE730C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE7314);
                R.s32(v0, word(info));
            LAE7320:
                R.u64(a0, R(s0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(a1, R.u32(v0) << 1);
                PES6_CALL(0xB20C40, 0xAE732C);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE733C);
                if (R(v0) == 0) goto LAE736C;
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE734C);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xAE7358);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
            LAE736C:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE736C);
                return finishSlide();
            LAE8AA8:
                PES6_CALL_NOP(0xAE5B50, 0xAE8AA8);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE70D0);
                    goto LAE70D0;
                }
                return restoreLink();
            LAE8AC0:
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE8B04);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE8B24);
                delay(0xAE8B2C);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xAE7200);
                goto LAE7200;
            LAE8B34:
                PES6_CALL_NOP(0xAE5B50, 0xAE8B34);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE711C);
                    goto LAE711C;
                }
                return restoreLink();
            }

            // 0xAE737C
            Result step16Turn()
            {
                R.s32(v0, 730);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAE7384);
                    R.s32(a1, 70);
                    goto LAE73EC;
                }
                R.s32(v0, 729);
                if (R(v1) == R(v0))
                {
                    delay(0xAE7390);
                    R.s32(a1, 48);
                    goto LAE73A0;
                }
                delay(0xAE7398);
                R.s32(v1, word(info));
                goto LAE74E4;
            LAE73A0:
                PES6_CALL_NOP(testFrame, 0xAE73A0);
                if (R(v0) != 0)
                {
                    delay(0xAE73A8);
                    R.u64(a0, R(s0));
                    goto LAE8B4C;
                }
            LAE73B0:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAE73D4);
                    R.u64(a2, byte(team));
                    goto LAE8B64;
                }
                R.u64(a0, R(s0));
                PES6_CALL(sampleMovement, 0xAE73DC);
                goto LAE74E0;
            LAE73EC:
                PES6_CALL_NOP(testFrame, 0xAE73EC);
                if (R(v0) != 0)
                {
                    delay(0xAE73F4);
                    R.u64(a0, R(s0));
                    goto LAE8BD8;
                }
            LAE73FC:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7420);
                    R.u64(a0, R(s0));
                    goto LAE74A0;
                }
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7470);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE7490);
                delay(0xAE7498);
                g.write<uint16_t>(player + facing, R.u32(v0));
                goto LAE74E0;
            LAE74A0:
                R.s32(a1, 15);
                PES6_CALL(0xA9DEB0, 0xAE74A0);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAE74D8);
            LAE74E0:
                R.s32(v1, word(info));
            LAE74E4:
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7504);
                    R.s32(v0, 3);
                    goto LAE8BF0;
                }
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE7510);
                R.s32(v0, word(info));
            LAE751C:
                R.u64(a0, R(s0));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(a1, R.u32(v0) << 1);
                PES6_CALL(0xB20C40, 0xAE7528);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE7538);
                if (R(v0) == 0) goto LAE7568;
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE7548);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xAE7554);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                setStep(0);
            LAE7568:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE7568);
                return finishSlide();
            LAE8B4C:
                PES6_CALL_NOP(0xAE5B50, 0xAE8B4C);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE73B0);
                    goto LAE73B0;
                }
                return restoreLink();
            LAE8B64:
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE8BA8);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE8BC8);
                delay(0xAE8BD0);
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_BACK(0xAE74E0);
                goto LAE74E0;
            LAE8BD8:
                PES6_CALL_NOP(0xAE5B50, 0xAE8BD8);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE73FC);
                    goto LAE73FC;
                }
                return restoreLink();
            LAE8BF0:
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8BF8);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8C00);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8C10;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8C10:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8C24);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8C2C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8C3C;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8C3C:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE8C4C);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8C54);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8C64;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8C64:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE8C70);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE8C78);
                delay(0xAE8C80);
                R.s32(v0, word(info));
                PES6_BACK(0xAE751C);
                goto LAE751C;
            }

            // 0xAE7578
            Result step2Advance()
            {
                PES6_CALL_NOP(0x209820, 0xAE7578);
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE7580);
                R.s32(a0, word(info));
                R.s32(a1, 48);
                PES6_CALL(testFrame, 0xAE758C);
                if (R(v0) != 0)
                {
                    delay(0xAE7594);
                    R.u64(a0, R(s0));
                    goto LAE8C88;
                }
            LAE759C:
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(v0) < 17);
                if (R(at) == 0)
                {
                    delay(0xAE75B4);
                    R.u64(a0, R(s0));
                    goto LAE75D4;
                }
                R.u64(a1, half(facing));
                R.u64(a2, half(turnStep));
                R.u64(a0, half(desiredTravel));
                PES6_CALL(turnToward, 0xAE75C4);
                delay(0xAE75CC);
                g.write<uint16_t>(player + facing, R.u32(v0));
                goto LAE7624;
            LAE75D4:
                R.s32(a1, 90);
                PES6_CALL(0xA9DFF0, 0xAE75D4);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.s32(v0, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0xA));
                g.write<uint32_t>(player + savedSpeed, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAE761C);
            LAE7624:
                R.s32(v1, word(info));
                R.s32(v0, 0x41800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xAE7644);
                    R.s32(v0, 0 - R.u32(v0));
                    goto LAE764C;
                }
            LAE764C:
                R.u64(at, R.s(v0) < 3);
                if (R(at) != 0)
                {
                    delay(0xAE7650);
                    R.u64(a0, R(s0));
                    goto LAE8CA0;
                }
            LAE7658:
                R.s32(v0, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E19));
                if (R(a0) == R(v0))
                {
                    delay(0xAE7664);
                    R.s32(v1, word(info));
                    goto LAE8CB0;
                }
            LAE766C:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(a0) != R(v0)) goto LAE782C;
                R.s32(v1, word(info));
                R.s32(v0, 0x41400000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAE782C;
                R.u64(v1, byte(0x48));
                if (R(v1) == 0) goto LAE8D14;
                R.s32(v0, 255);
                if (R(v1) == R(v0)) goto LAE8D14;
                g.write<uint8_t>(player + 0x48, 0);
                R.u64(v0, 0x2800);
            LAE76B8:
                R.s32(a2, word(info));
                R.s32(a1, 1);
                R.s32(a0, -1);
                R.u64(v1, half(facing));
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(a0));
                multiply(v0, a1, v0);
                R.s32(a0, 0x800);
                R.s32(s1, R.u32(v1) + R.u32(v0));
                PES6_CALL(0xBBB7F0, 0xAE76DC);
                R.s32(v1, R.u32(s1) + R.u32(v0));
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                {
                    const bool taken = R(v0) == 0;
                    delay(0xAE76F0);
                    R.u64(s2, R(v1) & 0xFFFF);
                    if (taken)
                        goto LAE7708;
                }
                R.s32(a0, 24);
                PES6_CALL(randomRange, 0xAE76F8);
                delay(0xAE7700);
                R.u64(s1, R(v0));
                goto LAE770C;
            LAE7708:
                R.u64(s1, 0);
            LAE770C:
                R.s32(a0, 0x500);
                PES6_CALL(randomRange, 0xAE770C);
                R.s32(a0, R.u32(v0) + 0x800);
                R.s32(v0, R.u32(s1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) - R.u32(s1));
                R.s32(v1, R.u32(v0) << 2);
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xAE772C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LAE773C;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
            LAE773C:
                R.s32(a2, R.u32(a0) - R.u32(v0));
                R.u64(at, R.s(a2) < 0xC01);
                if (R(at) == 0) goto LAE7750;
                R.s32(a2, 0xC00);
            LAE7750:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xAE7764);
                    R.s32(v0, 0 - R.u32(v0));
                    goto LAE776C;
                }
            LAE776C:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x45F80000);
                R.u64(v0, R(v0) | 0xC800);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAE7798;
                R.s32(a2, R.u32(a2) + 512);
            LAE7798:
                R.u64(a1, R(s2));
                R.u64(a3, R(s1));
                R.u64(a0, R(s0));
                PES6_CALL(setBallMotion, 0xAE77A0);
                R.u64(a0, R(s0));
                R.s32(a1, 1);
                PES6_CALL(0x9946A0, 0xAE77AC);
                R.u64(a0, R(s0));
                PES6_CALL(0xBC3A80, 0xAE77B4);
                R.s32(a0, 10);
                PES6_CALL(0x27D650, 0xAE77BC);
                R.s32(a0, 0x400);
                PES6_CALL(randomRange, 0xAE77C4);
                R.s32(t0, ball());
                R.s32(v1, -3072);
                R.s32(t1, R.u32(v1) - R.u32(v0));
                R.s32(a2, 0x590000);
                R.s32(a1, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(a2, R.u32(a2) + 0x1E67);
                R.s32(a3, 1);
                R.s32(a0, 2);
                g.write<uint32_t>(R.u32(t0) + 0x74, R.u32(t1));
                R.u64(t0, g.read<uint8_t>(R.u32(a1) + 0x26E4));
                R.s32(a1, ball());
                g.write<uint8_t>(R.u32(a1) + 0x65, R.u32(t0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E0));
                R.s32(v1, 0 - R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(v0) + 0x26D8, c->f[0]);
                R.u64(v0, byte(team));
                R.s32(v0, R.u32(a2) + R.u32(v0));
                g.write<uint8_t>(R.u32(v0), R.u32(a3));
                PES6_CALL(0x2562B0, 0xAE7824);
            LAE782C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE782C);
                if (R(v0) == 0) return finishSlide();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAE7844);
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAE7850);
                setStep(0);
                return finishSlide();
            LAE8C88:
                PES6_CALL_NOP(0xAE5B50, 0xAE8C88);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE759C);
                    goto LAE759C;
                }
                return restoreLink();
            LAE8CA0:
                R.s32(a1, 1);
                PES6_CALL(testSlideRecovery, 0xAE8CA0);
                PES6_BACK(0xAE7658);
                goto LAE7658;
            LAE8CB0:
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x3));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xAE766C);
                    goto LAE766C;
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA96720, 0xAE8CD8);
                R.s32(v1, word(speed));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xAE8CE4);
                    R.s32(v0, int32_t(R.u32(v1)) >> 1);
                    if (taken)
                        goto LAE8CF4;
                }
                R.s32(v0, R.u32(v1) + 1);
                R.s32(v0, int32_t(R.u32(v0)) >> 1);
            LAE8CF4:
                g.write<uint32_t>(player + speed, R.u32(v0));
                R.s32(a0, word(info));
                R.s32(a1, 16);
                PES6_CALL(0x207390, 0xAE8CFC);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAE8D0C);
                setStep(0);
                PES6_BACK(0xAE8A84);
                return finishSlide();
            LAE8D14:
                delay(0xAE8D14);
                R.u64(v0, 0x3800);
                PES6_BACK(0xAE76B8);
                goto LAE76B8;
            }

            // 0xAE7858
            Result step3Deflect()
            {
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7878);
                    R.u64(a0, R(s0));
                    goto LAE8D1C;
                }
                R.u64(a1, g.read<uint8_t>(R.u32(v1) + 0x2D));
                R.s32(a0, 1);
                R.u64(v0, half(turnStep));
                R.s32(v1, -1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAE78A8:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE78A8);
                R.s32(a0, word(info));
                R.s32(v0, 732);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAE78BC);
                    R.s32(a1, 64);
                    goto LAE7900;
                }
                R.s32(v0, 731);
                if (R(v1) == R(v0))
                {
                    delay(0xAE78C8);
                    R.s32(a1, 52);
                    goto LAE78D8;
                }
                delay(0xAE78D0);
                R.s32(a0, word(info));
                goto LAE7924;
            LAE78D8:
                PES6_CALL_NOP(testFrame, 0xAE78D8);
                if (R(v0) == 0) goto LAE7920;
                R.u64(a0, R(s0));
                PES6_CALL(0xAE5B50, 0xAE78E8);
                if (R(v0) == 0) goto LAE7920;
                delay(0xAE78F8);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0x30));
                return Result::Done;
            LAE7900:
                PES6_CALL_NOP(testFrame, 0xAE7900);
                if (R(v0) == 0) goto LAE7920;
                R.u64(a0, R(s0));
                PES6_CALL(0xAE5B50, 0xAE7910);
                if (R(v0) != 0) return restoreLink();
            LAE7920:
                R.s32(a0, word(info));
            LAE7924:
                PES6_CALL_NOP(testMotionFrame, 0xAE7924);
                if (R(v0) == 0) goto LAE7DA8;
                R.u64(a0, R(s0));
                R.s32(a1, 2);
                PES6_CALL(testSlideRecovery, 0xAE7938);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(player));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E18));
                if (R(v1) != R(v0)) goto LAE7DA8;
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(v0, 0x45D20000);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LAE7BB8;
                c->f[0] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                {
                    delay(0xAE7994);
                    R.s32(v0, 0 - R.u32(v0));
                    goto LAE799C;
                }
            LAE799C:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x45A10000);
                R.u64(v0, R(v0) | 0x4000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAE7BB8;
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                R.s32(a2, 1);
                PES6_CALL(0xA40060, 0xAE79CC);
                R.s32(a3, word(info));
                R.u64(a0, R(v0) & 0xFFFF);
                R.u64(v0, half(facing));
                R.s32(a1, 1);
                R.s32(v1, -1);
                R.s32(a2, 0x1000);
                R.u64(a3, g.read<uint8_t>(R.u32(a3) + 0x2D));
                if (R(a3)) SET_GPR_VEC(c, a1, g.reg128(v1));
                R.s32(v1, R.u32(a1) << 4);
                R.s32(v1, R.u32(v1) - R.u32(a1));
                R.s32(v1, R.u32(v1) << 10);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, R(v0) & 0xFFFF);
                PES6_CALL(turnToward, 0xAE7A04);
                R.u64(a2, byte(team));
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 30);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x79));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7A58);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(a0, R.u32(v0) + 0xC00);
                PES6_CALL(randomRange, 0xAE7A6C);
                R.u64(a2, byte(team));
                R.u64(s1, R(v0));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 30);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x79));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7AC0);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) + 0x5000);
                R.s32(a0, R.u32(s1) + R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xAE7AE0);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LAE7AF0;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);
            LAE7AF0:
                R.u64(a2, byte(team));
                R.s32(s1, R.u32(a0) + R.u32(v0));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 30);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x78));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7B3C);
                R.s32(v1, 99);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xAE7B4C);
                    R.s32(v0, int32_t(R.u32(v1)) >> 3);
                    if (taken)
                        goto LAE7B5C;
                }
                R.s32(v0, R.u32(v1) + 7);
                R.s32(v0, int32_t(R.u32(v0)) >> 3);
            LAE7B5C:
                R.s32(a0, R.u32(v0) + 16);
                PES6_CALL(randomRange, 0xAE7B5C);
                R.s32(a3, R.u32(v0) + 16);
                R.u64(a1, R(s2));
                R.u64(a2, R(s1));
                R.u64(a0, R(s0));
                PES6_CALL(setBallMotion, 0xAE7B70);
                R.u64(a0, R(s0));
                R.s32(a1, 7);
                PES6_CALL(0x995500, 0xAE7B7C);
                R.s32(v1, 19);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(R.u32(v0) + 0x1E79, R.u32(v1));
                R.s32(a0, 4);
                PES6_CALL(0x27D650, 0xAE7B90);
                R.u64(a0, R(s0));
                PES6_CALL(0xBC3950, 0xAE7B98);
                if (R(v0) != 0) goto LAE7D28;
                R.u64(a0, R(s0));
                PES6_CALL(0xBC3A80, 0xAE7BA8);
                goto LAE7D28;
            LAE7BB8:
                R.s32(a2, word(info));
                R.s32(a1, 1);
                R.u64(v1, half(facing));
                R.s32(v0, -1);
                R.s32(a0, 0x1000);
                R.u64(a2, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a2)) SET_GPR_VEC(c, a1, g.reg128(v0));
                R.s32(v0, R.u32(a1) << 4);
                R.s32(v0, R.u32(v0) - R.u32(a1));
                R.s32(v0, R.u32(v0) << 10);
                R.s32(s1, R.u32(v1) + R.u32(v0));
                PES6_CALL(0xBBB7F0, 0xAE7BE0);
                R.u64(a2, byte(team));
                R.s32(v0, R.u32(s1) + R.u32(v0));
                R.u64(s2, R(v0) & 0xFFFF);
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 30);
                R.s32(v0, R.u32(a2) << 4);
                R.s32(a3, R.u32(v0) - R.u32(a2));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(a2, R.u32(a3) << 3);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(a2, R.u32(a2) - R.u32(a3));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(a2, R.u32(a2) << 8);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(a0, R.u32(a0) + R.u32(a2));
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x79));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7C38);
                R.s32(v1, R.u32(v0) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(a0, R.u32(v0) + 0x800);
                PES6_CALL(randomRange, 0xAE7C4C);
                R.u64(a2, byte(team));
                R.u64(s1, R(v0));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 30);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x79));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7CA0);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(v0) << 2);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 4);
                R.s32(v0, R.u32(v0) + 0x1800);
                R.s32(a0, R.u32(s1) + R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v1)) >= 0;
                    delay(0xAE7CC0);
                    R.s32(v0, int32_t(R.u32(v1)) >> 4);
                    if (taken)
                        goto LAE7CD0;
                }
                R.s32(v0, R.u32(v1) + 15);
                R.s32(v0, int32_t(R.u32(v0)) >> 4);
            LAE7CD0:
                R.s32(s1, R.u32(a0) + R.u32(v0));
                R.s32(a0, 8);
                PES6_CALL(0xBBB7F0, 0xAE7CD4);
                R.s32(a3, R.u32(v0) + 24);
                R.u64(a1, R(s2));
                R.u64(a2, R(s1));
                R.u64(a0, R(s0));
                PES6_CALL(setBallMotion, 0xAE7CE8);
                R.u64(a0, R(s0));
                R.s32(a1, 1);
                PES6_CALL(0x9946A0, 0xAE7CF4);
                R.s32(a0, 10);
                PES6_CALL(0x27D650, 0xAE7CFC);
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(R.u32(v1) + 0x1F30);
                R.u64(a0, R(s0));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1F34);
                R.u64(a1, 0);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(0xBC3CF0, 0xAE7D20);
            LAE7D28:
                R.s32(v0, 0x590000);
                R.s32(t1, ball());
                R.u64(t0, g.read<uint8_t>(R.u32(v0) + 0x26DC));
                R.s32(a2, 0x590000);
                R.s32(a1, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(a3, 4);
                R.s32(a0, 2);
                R.s32(t0, R.u32(t0) << 2);
                R.s32(v0, 0x590000);
                R.s32(t0, R.u32(t0) + R.u32(t1));
                c->f[0] = g.read<float>(R.u32(t0) + 0x47C);
                g.write<float>(R.u32(t1) + 0x10, c->f[0]);
                R.u64(a2, g.read<uint8_t>(R.u32(a2) + 0x26DC));
                R.s32(t0, ball());
                R.s32(a2, R.u32(a2) << 2);
                R.s32(a2, R.u32(a2) + R.u32(t0));
                c->f[0] = g.read<float>(R.u32(a2) + 0x7FC);
                g.write<float>(R.u32(t0) + 0x14, c->f[0]);
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x26DC));
                R.s32(a2, ball());
                R.s32(a1, R.u32(a1) << 2);
                R.s32(a1, R.u32(a1) + R.u32(a2));
                c->f[0] = g.read<float>(R.u32(a1) + 0xB7C);
                g.write<float>(R.u32(a2) + 0x18, c->f[0]);
                R.u64(a1, g.read<uint8_t>(R.u32(v1) + 0x26DF));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x65, R.u32(a1));
                R.s32(v1, ball());
                g.write<uint8_t>(R.u32(v1) + 0x62, R.u32(a3));
                g.write<uint32_t>(R.u32(v0) + 0x26D8, 0);
                PES6_CALL(0x2562B0, 0xAE7DA0);
            LAE7DA8:
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(v0) < 17);
                if (R(at) != 0) return finishSlide();
                R.s32(v0, 3);
                R.u64(a0, R(s0));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_CALL(0xA0BEF0, 0xAE7DD0);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE7DE0);
                if (R(v0) == 0) goto LAE7E04;
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE7DF0);
                g.write<uint32_t>(player + speed, 0);
                g.write<uint8_t>(player + actionClass, 0);
                setStep(0);
            LAE7E04:
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE7E08);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE7E10);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE7E20;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE7E20:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE7E34);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE7E3C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE7E4C;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE7E4C:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE7E5C);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE7E64);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE7E74;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE7E74:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE7E80);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE7E88);
                return finishSlide();
            LAE8D1C:
                R.s32(a1, 90);
                PES6_CALL(0xA9DEB0, 0xAE8D1C);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAE8D54);
                PES6_BACK(0xAE78A8);
                goto LAE78A8;
            }

            // 0xAE7E98
            Result step7ContactFrame()
            {
                PES6_CALL_NOP(0x209820, 0xAE7E98);
                R.s32(a0, word(info));
                R.s32(a1, 62);
                PES6_CALL(testFrame, 0xAE7EA4);
                if (R(v0) != 0)
                {
                    delay(0xAE7EAC);
                    R.u64(a0, R(s0));
                    goto LAE8D64;
                }
            LAE7EB4:
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE7ED8);
                    R.u64(a0, R(s0));
                    goto LAE8D7C;
                }
                R.u64(a1, half(turnStep));
                R.u64(a0, R(s0));
                PES6_CALL(turnToDesiredTravel, 0xAE7EE4);
            LAE7EEC:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE7EEC);
                if (R(v0) != 0)
                {
                    delay(0xAE7EF4);
                    R.s32(v0, 3);
                    goto LAE8DC4;
                }
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE7EFC);
                return finishSlide();
            LAE8D64:
                PES6_CALL_NOP(0xAE5B50, 0xAE8D64);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE7EB4);
                    goto LAE7EB4;
                }
                return restoreLink();
            LAE8D7C:
                R.s32(a1, 90);
                PES6_CALL(0xA9DEB0, 0xAE8D7C);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0xAE8DB4);
                PES6_BACK(0xAE7EEC);
                goto LAE7EEC;
            LAE8DC4:
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE8DC8);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAE8DD4);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAE8DE4);
                setStep(0);
                PES6_BACK(0xAE8A84);
                return finishSlide();
            }

            // 0xAE7F0C
            Result step8Steer()
            {
                if (R(v0) == 0) goto LAE7F90;
                R.u64(at, R.s(s1) < 7);
                if (R(at) == 0) goto LAE7F90;
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE7F64);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE7F84);
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAE7F90:
                R.s32(a0, word(info));
                R.s32(v0, 774);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0)) goto LAE8DEC;
                R.u64(v0, R.s(s1) < 14);
                if (R(v0) != 0) goto LAE7FBC;
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE7FB4);
            LAE7FBC:
                R.u64(at, R.s(s1) < 17);
            LAE7FC0:
                if (R(at) == 0)
                {
                    delay(0xAE7FC0);
                    R.u64(a0, R(s0));
                    goto LAE802C;
                }
                R.s32(v0, 0x590000);
                R.s32(a3, ball());
                R.u64(a2, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v1, 0x590000);
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                R.s32(a2, R.u32(a2) << 2);
                R.s32(v0, 0x590000);
                R.s32(a2, R.u32(a2) + R.u32(a3));
                c->f[0] = g.read<float>(R.u32(a2) + 0x47C);
                g.write<float>(R.u32(a3) + 0x1454, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E6));
                R.s32(a2, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a2));
                c->f[0] = g.read<float>(R.u32(v1) + 0xB7C);
                g.write<float>(R.u32(a2) + 0x145C, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v0, ball());
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE8014);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE801C);
                delay(0xAE8024);
                R.s32(a0, word(info));
                goto LAE80C4;
            LAE802C:
                PES6_CALL_NOP(sampleMovement, 0xAE802C);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8038);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8040);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8050;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8050:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8064);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE806C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE807C;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE807C:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE808C);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8094);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE80A4;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE80A4:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE80B0);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE80B8);
                R.s32(a0, word(info));
            LAE80C4:
                R.s32(v0, 774);
                R.u64(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0xAE80CC);
                    R.s32(a1, 56);
                    goto LAE80DC;
                }
                delay(0xAE80D4);
                R.u64(a0, R(s0));
                goto LAE8100;
            LAE80DC:
                PES6_CALL_NOP(testFrame, 0xAE80DC);
                if (R(v0) == 0) goto LAE80FC;
                R.u64(a0, R(s0));
                PES6_CALL(0xAE5B50, 0xAE80EC);
                if (R(v0) != 0) return restoreLink();
            LAE80FC:
                R.u64(a0, R(s0));
            LAE8100:
                PES6_CALL_NOP(0xA0D4F0, 0xAE8100);
                R.u64(a0, R(s0));
                PES6_CALL(0xA0BEF0, 0xAE8108);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE8118);
                if (R(v0) == 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE8128);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAE8138);
                setStep(0);
                return finishSlide();
            LAE8DEC:
                PES6_CALL_NOP(testMotionFrame, 0xAE8DEC);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xAE7FBC);
                    goto LAE7FBC;
                }
                R.u64(a0, R(s0));
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE8E00);
                delay(0xAE8E08);
                R.u64(at, R.s(s1) < 17);
                PES6_BACK(0xAE7FC0);
                goto LAE7FC0;
            }

            // 0xAE8140
            Result step21Turn()
            {
                PES6_CALL_NOP(0x209820, 0xAE8140);
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAE816C);
                    R.u64(a0, half(desiredTravel));
                    goto LAE81B4;
                }
                R.u64(a0, R(s0));
                R.s32(a1, 90);
                PES6_CALL(0xA9DEB0, 0xAE8178);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a1, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.u64(v0, half(facing));
                R.u64(v1, R(v1) & 0xFFFF);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xAE81AC);
                g.write<uint16_t>(player + facing, R.u32(v0));
                goto LAE81C4;
            LAE81B4:
                R.u64(a2, half(turnStep));
                R.u64(a1, half(facing));
                PES6_CALL(turnToward, 0xAE81B8);
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAE81C4:
                R.u64(a0, R(s0));
                PES6_CALL(sampleMovement, 0xAE81C4);
                R.s32(a0, word(info));
                R.s32(a1, 56);
                PES6_CALL(testFrame, 0xAE81D0);
                if (R(v0) == 0) goto LAE82FC;
                R.s32(a2, word(info));
                R.s32(v0, 0x46AA0000);
                R.u64(v1, R(v0) | 0xAAAB);
                R.s32(a1, 1);
                c->f[3] = std::bit_cast<float>(R.u32(v1));
                R.s32(a0, -1);
                R.u64(v0, half(facing));
                R.u64(v1, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(v1)) SET_GPR_VEC(c, a1, g.reg128(a0));
                c->f[0] = std::bit_cast<float>(R.u32(a1));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAE8208);
                    c->f[4] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    if (taken)
                        goto LAE821C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAE8214);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAE8238;
            LAE821C:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LAE8238:
                c->f[1] = std::bit_cast<float>(0u);
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                FPU_SET_ACC(c, ps2::add(c->f[1], c->f[2]));
                c->f[1] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[4]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAE8254);
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    goto LAE826C;
                }
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAE8264);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAE8284;
            LAE826C:
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAE8284:
                R.u64(s1, R(v1) & 0xFFFF);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                R.s32(v0, ball());
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                R.u64(a0, R(s0));
                PES6_CALL(angleTo, 0xAE82A4);
                R.u64(s2, R(v0) & 0xFFFF);
                R.u64(a0, R(s1));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0xAE82B4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) != 0) goto LAE8E10;
                R.s32(a1, word(info));
                R.u64(a0, R(s2) & 0xFFFF);
                R.u64(v0, R(s1) & 0xFFFF);
                R.s32(v1, 0x10000);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.u64(v0, 0 | 0x8001);
                R.u64(v1, R(v1) & 0xFFFF);
                R.u64(v0, R.s(v1) < R.s(v0));
                R.u64(v1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(v1) != R(v0)) goto LAE8E10;
            LAE82FC:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE82FC);
                if (R(v0) != 0)
                {
                    delay(0xAE8304);
                    R.s32(v0, 3);
                    goto LAE8E60;
                }
                R.s32(a0, word(info));
                PES6_CALL(testMotionFrame, 0xAE830C);
                if (R(v0) != 0)
                {
                    delay(0xAE8314);
                    R.u64(a0, R(s0));
                    goto LAE8E90;
                }
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(v0, word(info));
            LAE8328:
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at) != 0) goto LAE8358;
                R.s32(v0, word(0x94));
                if (R(v0) != 0) goto LAE83E4;
            LAE8358:
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE835C);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8364);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8374;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8374:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8388);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8390);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE83A0;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE83A0:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE83B0);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE83B8);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE83C8;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE83C8:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE83D4);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE83DC);
            LAE83E4:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE83E4);
                return finishSlide();
            LAE8E10:
                R.s32(a0, word(info));
                R.s32(a1, 645);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAE8E18);
                R.s32(a0, word(info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xAE8E24);
                R.s32(a1, word(info));
                R.s32(v1, 0x3F990000);
                R.u64(v1, R(v1) | 0x999A);
                R.s32(a0, 17);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v1, 35);
                c->f[0] = g.read<float>(R.u32(a1) + 0x28);
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(R.u32(a1) + 0x28, c->f[0]);
                g.write<uint16_t>(player + facing, R.u32(s1));
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                delay(0xAE8E58);
                setStep(R.u32(v1));
                return restoreLink();
            LAE8E60:
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE8E64);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAE8E70);
                R.u64(v1, half(facing));
                R.s32(v0, 1);
                g.write<uint16_t>(player + travel, R.u32(v1));
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAE8E88);
                setStep(0);
                PES6_BACK(0xAE8A84);
                return finishSlide();
            LAE8E90:
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE8E90);
                delay(0xAE8E98);
                R.s32(v0, word(info));
                PES6_BACK(0xAE8328);
                goto LAE8328;
            }

            // 0xAE83F4
            Result step20Steer()
            {
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0xAE8414);
                    R.u64(a0, R(s0));
                    goto LAE8EA0;
                }
                R.s32(v0, word(0x94));
            LAE8420:
                if (R(v0) == 0) goto LAE84BC;
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R.s(v0) < 7);
                if (R(at) == 0) goto LAE84BC;
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xAE8490);
                R.u64(a0, half(desiredTravel));
                R.s32(v1, R.u32(v0) << 1);
                R.u64(a1, half(facing));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + 0x800);
                R.u64(a2, R(v0) & 0xFFFF);
                PES6_CALL(turnAtTickRate, 0xAE84B0);
                g.write<uint16_t>(player + facing, R.u32(v0));
            LAE84BC:
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x38);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x4));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x8));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(v0, R.u32(v0) << 1);
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at) != 0) goto LAE84F0;
                R.s32(v0, word(0x94));
                if (R(v0) != 0) goto LAE857C;
            LAE84F0:
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE84F4);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE84FC);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE850C;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE850C:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8520);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8528);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8538;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8538:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE8548);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8550);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8560;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8560:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE856C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE8574);
            LAE857C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE857C);
                if (R(v0) != 0)
                {
                    delay(0xAE8584);
                    R.s32(a0, word(info));
                    goto LAE8EB0;
                }
                R.s32(v0, word(info));
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x4));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.u64(v0, g.read<uint16_t>(R.u32(v1) + 0x10));
                R.s32(v0, R.u32(v0) << 1);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                {
                    const bool taken = (c->fcr31 & 0x800000);
                    delay(0xAE85B0);
                    R.u64(a0, 0);
                    if (taken)
                        goto LAE85DC;
                }
                R.u64(v0, g.read<uint16_t>(R.u32(v1) + 0x12));
                R.s32(v0, R.u32(v0) << 1);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LAE85DC;
                R.u64(a0, 1);
            LAE85DC:
                R.u64(v1, R(a0) & 0xFF);
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    delay(0xAE85E4);
                    R.u64(a0, R(s0));
                    goto LAE8ED4;
                }
                R.s32(v0, 3);
                g.write<uint8_t>(player + movementMode, R.u32(v0));
            LAE85F4:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0BEF0, 0xAE85F4);
                if (R(v0) != 0) return finishSlide();
                R.u64(a0, R(s0));
                PES6_CALL(0xA0D4F0, 0xAE8604);
                return finishSlide();
            LAE8EA0:
                PES6_CALL_NOP(sampleMovement, 0xAE8EA0);
                delay(0xAE8EA8);
                R.s32(v0, word(0x94));
                PES6_BACK(0xAE8420);
                goto LAE8420;
            LAE8EB0:
                PES6_CALL_NOP(0x208610, 0xAE8EB0);
                R.s32(a0, word(info));
                R.s32(a1, 10);
                PES6_CALL(0x207390, 0xAE8EBC);
                R.s32(v0, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v0));
                delay(0xAE8ECC);
                setStep(0);
                PES6_BACK(0xAE8A84);
                return finishSlide();
            LAE8ED4:
                R.u64(a1, 0);
                PES6_CALL(testSlideRecovery, 0xAE8ED4);
                PES6_BACK(0xAE85F4);
                goto LAE85F4;
            }

            // 0xAE8614
            Result step129Recover()
            {
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(0x209820, 0xAE8618);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8624);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE862C);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE863C;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE863C:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8650);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8658);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8668;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8668:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE8678);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8680);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8690;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8690:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE869C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE86A4);
                R.s32(v0, ball());
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s0));
                PES6_CALL(0xA997C0, 0xAE86B8);
                R.u64(a0, R(s0));
                PES6_CALL(0xA0BEF0, 0xAE86C0);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE86D0);
                if (R(v0) != 0)
                {
                    delay(0xAE86D8);
                    R.s32(a0, word(info));
                    goto LAE8EE4;
                }
                R.u64(a0, R(s0));
                PES6_CALL(sampleMovement, 0xAE86E0);
                return finishSlide();
            LAE8EE4:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAE8EE8);
                g.write<uint32_t>(player + speed, 0);
                R.s32(a0, word(info));
                R.s32(a1, 6);
                PES6_CALL(0x207390, 0xAE8EF8);
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAE8F04);
                setStep(0);
                PES6_BACK(0xAE8A84);
                return finishSlide();
            }

            // 0xAE86F0
            Result step17Recover()
            {
                PES6_CALL_NOP(0x209820, 0xAE86F0);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE86FC);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8704);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8714;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8714:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8728);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8730);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8740;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8740:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE8750);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8758);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8768;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8768:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE8774);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE877C);
                R.u64(a0, R(s0));
                R.s32(a1, 40);
                PES6_CALL(0xA9DFF0, 0xAE8788);
                g.write<uint16_t>(player + turnStep, R.u32(v0));
                R.s32(a0, 1);
                R.s32(a2, word(info));
                R.s32(v1, -1);
                R.u64(v0, half(turnStep));
                R.u64(a1, g.read<uint8_t>(R.u32(a2) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                c->f[3] = g.read<float>(R.u32(a2) + 0x28);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                R.u64(v0, half(facing));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xAE87BC);
                    c->f[4] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    if (taken)
                        goto LAE87D0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xAE87C8);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LAE87EC;
            LAE87D0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LAE87EC:
                c->f[1] = std::bit_cast<float>(0u);
                R.s32(v0, 0x4F000000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                FPU_SET_ACC(c, ps2::add(c->f[1], c->f[2]));
                c->f[1] = ps2::sub(c->f_acc, ps2::mul(c->f[3], c->f[4]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000))
                {
                    delay(0xAE8808);
                    c->f[0] = ps2::sub(c->f[1], c->f[0]);
                    goto LAE8820;
                }
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xAE8818);
                R.u64(v1, R(v1) & 0xFFFF);
                goto LAE8838;
            LAE8820:
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(v1, R(v1) & 0xFFFF);
            LAE8838:
                g.write<uint16_t>(player + facing, R.u32(v1));
                R.u64(a0, R(s0));
                PES6_CALL(sampleMovement, 0xAE883C);
                R.s32(a0, word(info));
                R.s32(a1, 10);
                PES6_CALL(testFrame, 0xAE8848);
                if (R(v0) == 0) goto LAE8868;
                R.u64(a0, R(s0));
                PES6_CALL(0xAE5B50, 0xAE8858);
                if (R(v0) != 0) return finishSlide();
            LAE8868:
                R.u64(a0, R(s0));
                PES6_CALL(0xA0BEF0, 0xAE8868);
                if (R(v0) != 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE8878);
                if (R(v0) == 0) return finishSlide();
                R.s32(a0, word(info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xAE8890);
                g.write<uint32_t>(player + speed, 0);
                g.write<uint8_t>(player + actionClass, 0);
                delay(0xAE88A0);
                setStep(0);
                return finishSlide();
            }

            // 0xAE88A8
            Result step18Finish()
            {
                PES6_CALL_NOP(0x209820, 0xAE88A8);
                R.s32(v0, 3);
                R.u64(a0, R(s0));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_CALL(0xAABED0, 0xAE88B8);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE88C0);
                R.u64(a0, R(s0));
                PES6_CALL(sampleAction, 0xAE88C8);
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C990, 0xAE88D0);
                if (R(v0) == 0) goto LAE88F0;
                R.u64(a0, R(s0));
                PES6_CALL(0xB17570, 0xAE88E0);
                if (R(v0) != 0) return finishSlide();
            LAE88F0:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE88F0);
                if (R(v0) == 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0xAE8900);
                R.s32(v0, 0x590000);
                R.s32(v1, 1);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E5));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAE891C);
                setStep(0);
                return finishSlide();
            }

            // 0xAE8924
            Result step19Finish()
            {
                PES6_CALL_NOP(0x209820, 0xAE8924);
                R.s32(v0, 3);
                R.u64(a0, R(s0));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                PES6_CALL(0xAABED0, 0xAE8934);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE893C);
                R.u64(a0, R(s0));
                PES6_CALL(sampleAction, 0xAE8944);
                R.u64(a0, R(s0));
                PES6_CALL(0xA0C990, 0xAE894C);
                if (R(v0) == 0) goto LAE896C;
                R.u64(a0, R(s0));
                PES6_CALL(0xB17570, 0xAE895C);
                if (R(v0) != 0) return finishSlide();
            LAE896C:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0xAE896C);
                if (R(v0) == 0) return finishSlide();
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0xAE897C);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0xAE8988);
                R.s32(v0, 0x590000);
                R.s32(v1, 1);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E5));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xAE89A4);
                setStep(0);
                return finishSlide();
            }

            // 0xAE89AC
            Result step5Brake()
            {
                PES6_CALL_NOP(0x209820, 0xAE89AC);
                R.u64(v0, byte(actionTicks));
                R.s32(v0, R.u32(v0) - 1);
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                R.u64(v0, byte(actionTicks));
                if (R(v0) != 0) goto LAE89D4;
                g.write<uint8_t>(player + actionClass, 0);
                setStep(0);
            LAE89D4:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s0));
                PES6_CALL(slowDown, 0xAE89F0);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE89FC);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8A04);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8A14;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8A14:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                g.write<float>(R.u32(s1) + 0x1454, c->f[0]);
                R.s32(s1, ball());
                R.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAE8A28);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8A30);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8A40;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8A40:
                R.s32(v0, R.u32(v1) << 2);
                R.s32(a0, 224);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                g.write<float>(R.u32(s1) + 0x145C, c->f[0]);
                PES6_CALL(0x2AE670, 0xAE8A50);
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xAE8A58);
                    R.s32(v1, int32_t(R.u32(v0)) >> 1);
                    if (taken)
                        goto LAE8A68;
                }
                R.s32(v0, R.u32(v0) + 1);
                R.s32(v1, int32_t(R.u32(v0)) >> 1);
            LAE8A68:
                R.s32(v0, ball());
                R.u64(a0, R(s0));
                R.u64(a1, R(s0));
                g.write<uint8_t>(R.u32(v0) + 0x68, R.u32(v1));
                PES6_CALL(0xA15540, 0xAE8A74);
                R.u64(a0, R(s0));
                PES6_CALL(0xA1DB30, 0xAE8A7C);
                return finishSlide();
            }

            // 0xAE8A84
            Result finishSlide()
            {
                R.s32(v0, 3);
                return applyMovementMode();
            }

            // 0xAE8A88
            Result applyMovementMode()
            {
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.u64(a1, byte(state4D));
                R.u64(a0, R(s0));
                PES6_CALL(0xADA160, 0xAE8A90);
                R.u64(a0, R(s0));
                PES6_CALL(0xAA1110, 0xAE8A98);
                return restoreLink();
            }

            // 0xAE8F0C
            Result restoreLink()
            {
                R.u64(ra, g.read<uint64_t>(g.sp() + 0x30));
                return Result::Done;
            }
        };

        Result slideTackle(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0x40, 0x30, 3, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            SlideTackle action{{g, g.ctx(), {g.ctx()}, player}};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xAE8F1C);
        }

        struct ChaseBall : Action
        {
            // 0xA2E740
            Result dispatch()
            {
                R.u64(a1, 0);
                R.u64(s4, R(a0));
                PES6_CALL(0x914390, 0xA2E778);
                if (R(v0) != 0) goto LA2E798;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                R.s32(a2, 1);
                PES6_CALL(0x9143D0, 0xA2E790);
            LA2E798:
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(setAttentionMode, 0xA2E79C);
                R.u64(v0, half(step));
                if (R(v0) == 0) goto LA2E7FC;
            LA2E7B0:
                R.s32(v1, 2);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(player + movementMode, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                R.u64(v1, g.read<uint8_t>(player));
                if (R(v1) != R(v0)) goto LA2EA08;
                R.u64(a1, half(ballBearing));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xA2E7D0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (R(at) == 0) goto LA2EA08;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(0xA9D880, 0xA2E7EC);
                delay(0xA2E7F4);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            LA2E7FC:
                g.write<uint8_t>(player + countdown, 0);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2E808);
                    c->f[3] = g.read<float>(player + velocityX);
                    if (taken)
                        goto LA2E81C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2E814);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2E838;
            LA2E81C:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2E838:
                c->f[1] = g.read<float>(player + posX);
                R.s32(v0, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + approachX, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2E864);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2E878;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2E870);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2E894;
            LA2E878:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2E894:
                c->f[1] = g.read<float>(player + posZ);
                R.s32(v0, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                R.s32(v0, R.u32(v0) + 0x1E02);
                R.s32(a0, R.u32(spr) + 216);
                R.s32(v1, 5);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + aimZOrBearing, R.u32(a1));
                R.u64(a2, byte(team));
                R.s32(a1, R.u32(a2) << 2);
                R.s32(a1, R.u32(a1) + R.u32(a2));
                R.s32(a1, R.u32(v0) + R.u32(a1));
            LA2E8D4:
                R.s32(v0, g.read<int8_t>(R.u32(a1)));
                R.s32(v1, R.u32(v1) - 1);
                g.write<uint8_t>(R.u32(a0), R.u32(v0));
                R.s32(a1, R.u32(a1) + 1);
                R.s32(a0, R.u32(a0) + 1);
                if (int32_t(R.u32(v1)) > 0)
                {
                    PES6_BACK(0xA2E8D4);
                    goto LA2E8D4;
                }
                R.u64(v0, R(a2) & 0xFF);
                R.s32(a1, R.u32(spr) + 217);
                R.u64(a3, R(v0) ^ 0x1);
                R.s32(a0, R.u32(spr) + 218);
                R.s32(a2, R.u32(a3) << 2);
                R.s32(v1, R.u32(spr) + 219);
                R.s32(a3, R.u32(a2) + R.u32(a3));
                R.s32(t5, g.read<int8_t>(g.sp() + 0xD8));
                R.s32(t4, g.read<int8_t>(R.u32(a1)));
                R.s32(a2, 0x590000);
                R.s32(a2, R.u32(a2) + 0x1E02);
                R.s32(t3, g.read<int8_t>(R.u32(a0)));
                R.s32(t1, R.u32(a2) + R.u32(a3));
                R.s32(v0, R.u32(spr) + 220);
                R.s32(t2, g.read<int8_t>(R.u32(v1)));
                R.s32(t0, R.u32(spr) + 216);
                R.s32(a2, g.read<int8_t>(R.u32(v0)));
                R.s32(a3, 5);
                R.s32(t4, R.u32(t5) + R.u32(t4));
                R.s32(t3, R.u32(t3) + R.u32(t4));
                R.s32(t2, R.u32(t2) + R.u32(t3));
                R.s32(t2, R.u32(a2) + R.u32(t2));
            LA2E948:
                R.s32(a2, g.read<int8_t>(R.u32(t1)));
                R.s32(a3, R.u32(a3) - 1);
                g.write<uint8_t>(R.u32(t0), R.u32(a2));
                R.s32(t1, R.u32(t1) + 1);
                R.s32(t0, R.u32(t0) + 1);
                if (int32_t(R.u32(a3)) > 0)
                {
                    PES6_BACK(0xA2E948);
                    goto LA2E948;
                }
                R.s32(a3, g.read<int8_t>(R.u32(a1)));
                R.s32(a2, 0x590000);
                R.s32(t0, g.read<int8_t>(g.sp() + 0xD8));
                R.s32(a2, R.u32(a2) + 0x2980);
                R.s32(a0, g.read<int8_t>(R.u32(a0)));
                R.s32(v1, g.read<int8_t>(R.u32(v1)));
                R.s32(v0, g.read<int8_t>(R.u32(v0)));
                R.s32(a1, 20);
                R.s32(a3, R.u32(t0) + R.u32(a3));
                R.s32(a0, R.u32(a0) + R.u32(a3));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(t2) - R.u32(v0));
                g.write<uint32_t>(player + 0xAC, R.u32(v0));
                R.u64(a0, byte(team));
                R.u64(v1, byte(slot));
                R.s32(v0, R.u32(a0) << 4);
                R.s32(a0, R.u32(v0) - R.u32(a0));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v1, R.u32(v0) - R.u32(v1));
                R.s32(v0, R.u32(a0) << 3);
                R.s32(a0, R.u32(v0) - R.u32(a0));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.s32(v1, R.u32(a0) << 8);
                R.s32(v0, R.u32(v0) << 3);
                R.s32(v1, R.u32(a2) + R.u32(v1));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA2E9D8);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.s32(v1, R.u32(a0) << 2);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                delay(0xA2EA00);
                g.write<uint32_t>(player + 0x98, R.u32(v0));
                PES6_BACK(0xA2E7B0);
                goto LA2E7B0;
            LA2EA08:
                PES6_CALL_NOP(0xA07A50, 0xA2EA08);
                if (R(v0) != 0) goto LA2FD6C;
                R.u64(v1, byte(controlMode));
                if (R(v1) != 0) goto LA2EA74;
                R.u64(v1, byte(touchCounter));
                if (int32_t(R.u32(v1)) > 0) goto LA2EA74;
                R.u64(a0, R(s4));
                PES6_CALL(0x997EB0, 0xA2EA30);
                if (R(v0) == 0) goto LA2EA74;
                R.u64(a0, half(queuedAction));
                R.s32(v1, 255);
                if (R(a0) != R(v1)) goto LA2FDA4;
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
            LA2EA5C:
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LA2FDB4;
            LA2EA6C:
                return restoreLink();
            LA2EA74:
                R.u64(v1, half(step));
                {
                    const bool taken = R(v1) == 0;
                    delay(0xA2EA78);
                    R.u64(s0, 0);
                    if (taken)
                        goto LA2EAC4;
                }
                R.u64(v1, byte(touchCounter));
                if (R(v1) != 0) goto LA2EAC4;
                R.s32(a0, word(commands));
                R.s32(v1, 0x40000);
                R.u64(v1, R(a0) & R(v1));
                if (R(v1) == 0) goto LA2EAC0;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LA2EAC4;
                R.u64(a0, R(s4));
                PES6_CALL(0xA09950, 0xA2EAB0);
                if (R(v0) != 0) goto LA2EAC4;
            LA2EAC0:
                R.s32(s0, 1);
            LA2EAC4:
                if (R(s0) == 0) goto LA2EBC0;
                R.u64(a1, byte(side));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7968));
                R.u64(a0, R(a1) ^ 0x1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == 0) goto LA2FE1C;
                R.u64(v1, R(a1) & 0xFF);
            LA2EAEC:
                R.s32(a0, 0x590000);
                R.s32(a1, R.u32(v1) << 1);
                R.s32(a0, R.u32(a0) + 0x1E4F);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, 255);
                R.u64(a0, g.read<uint8_t>(R.u32(a0)));
                if (R(a0) == R(v1)) goto LA2EB20;
                R.s32(v1, 23);
                divide(R.u32(a0), R.u32(v1));
                delay(0xA2EB18);
                R.u64(a1, c->hi);
                goto LA2EB24;
            LA2EB20:
                R.s32(a1, 1);
            LA2EB24:
                R.s32(a0, R.u32(a1) << 3);
                R.s32(v1, 0x590000);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(v1, R.u32(v1) - 0x1A50);
                R.s32(a0, R.u32(a0) << 6);
                R.s32(s1, R.u32(v1) + R.u32(a0));
                if (R(s4) == R(s1)) goto LA2EBC0;
                R.u64(a1, g.read<uint16_t>(R.u32(s1) + 0x10C));
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + 0x118));
                PES6_CALL(coarseDistance, 0xA2EB48);
                R.s32(a1, g.read<uint32_t>(R.u32(s1) + 0x114));
                R.u64(a0, R(v0) & 0xFFFF);
                R.u64(v1, R(a1) < 0x400);
                {
                    const bool taken = R(v1) != 0;
                    delay(0xA2EB5C);
                    R.u64(a2, 104);
                    if (taken)
                        goto LA2FE34;
                }
                R.u64(at, R(a1) < 0x600);
                if (R(at) == 0) goto LA2EB78;
                R.s32(v1, R.u32(a2) - 8);
                R.u64(a2, R(v1) & 0xFFFF);
            LA2EB78:
                R.u64(a0, R(a0) & 0xFFFF);
                R.u64(v1, R(a2) & 0xFFFF);
                R.u64(at, R.s(v1) < R.s(a0));
                if (R(at) == 0) goto LA2EBBC;
                R.s32(v1, word(ballRange));
                R.u64(at, R(v1) < R(a1));
                if (R(at) != 0) goto LA2EBBC;
                R.u64(a0, byte(side));
                R.s32(a1, 22);
                PES6_CALL(0xA0CC40, 0xA2EBA0);
                R.u64(v1, R.s(v0) < 3);
                if (R(v1) != 0) goto LA2EBC0;
                delay(0xA2EBB4);
                R.s32(s0, 1);
                goto LA2EBC0;
            LA2EBBC:
                R.u64(s0, 0);
            LA2EBC0:
                if (R(s0) == 0) goto LA2EC18;
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) == R(v1)) goto LA2EC18;
                R.u64(v1, half(step));
                if (R(v1) == 0) goto LA2EC18;
                R.u64(a0, byte(0x1D5));
                R.s32(v1, 39);
                if (R(a0) != R(v1)) goto LA2FE40;
            LA2EC08:
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xA2EC10);
                setStep(0);
                return restoreLink();
            LA2EC18:
                R.u64(v0, byte(touchCounter));
                if (R(v0) != 0) goto LA2FEE4;
                return trackIntercept();
            LA2FD6C:
                R.u64(a0, R(s4));
                PES6_CALL(0x997E60, 0xA2FD6C);
                if (R(v0) == 0) goto LA2FD90;
                R.s32(a0, 1);
                R.s32(v1, 48);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                delay(0xA2FD88);
                setStep(R.u32(v1));
                goto LA2FD9C;
            LA2FD90:
                R.s32(v1, 24);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
            LA2FD9C:
                return restoreLink();
            LA2FDA4:
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xA2FDA4);
                PES6_BACK(0xA2EA5C);
                goto LA2EA5C;
            LA2FDB4:
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[1] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xA2FDE0);
                R.u64(v1, R(v0) << 32);
                R.s32(at, 0x100000);
                R.u64(v1, R(v1) >> 32);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v1) < R(at));
                if (R(at) == 0) return restoreLink();
                R.u64(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(0xB17570, 0xA2FE0C);
                PES6_BACK(0xA2EA6C);
                goto LA2EA6C;
            LA2FE1C:
                R.s32(v1, 0xCB0000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x5308));
                if (R(v1) == 0)
                {
                    PES6_BACK(0xA2EBC0);
                    goto LA2EBC0;
                }
                delay(0xA2FE2C);
                R.u64(v1, R(a1) & 0xFF);
                PES6_BACK(0xA2EAEC);
                goto LA2EAEC;
            LA2FE34:
                R.s32(v1, R.u32(a2) - 16);
                delay(0xA2FE38);
                R.u64(a2, R(v1) & 0xFFFF);
                PES6_BACK(0xA2EB78);
                goto LA2EB78;
            LA2FE40:
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2FE48);
                    c->f[3] = g.read<float>(player + velocityX);
                    if (taken)
                        goto LA2FE5C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2FE54);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2FE78;
            LA2FE5C:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2FE78:
                c->f[1] = g.read<float>(player + posX);
                R.s32(v1, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                g.write<float>(player + targetX, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2FE98);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2FEAC;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2FEA4);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2FEC8;
            LA2FEAC:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2FEC8:
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                delay(0xA2FEDC);
                g.write<float>(player + targetZ, c->f[0]);
                PES6_BACK(0xA2EC08);
                goto LA2EC08;
            LA2FEE4:
                R.s32(v0, R.u32(v0) - 1);
                delay(0xA2FEE8);
                g.write<uint8_t>(player + touchCounter, R.u32(v0));
                PES6_BACK(0xA2EC24);
                return trackIntercept();
            }

            // 0xA2EC24
            Result trackIntercept()
            {
                R.u64(a0, R(s4));
                g.write<uint32_t>(player + posY, 0);
                PES6_CALL(0xA2D930, 0xA2EC28);
                R.s32(v1, 0x590000);
                R.u64(a0, R(s4));
                g.write<uint32_t>(R.u32(v1) + 0x22A8, R.u32(v0));
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0xA2EC3C);
                R.s32(v0, word(0xA4));
                R.s32(at, 0x900000);
                R.u64(at, R(at) | 0x1);
                R.s32(v0, R.u32(v0) + 1);
                g.write<uint32_t>(player + 0xA4, R.u32(v0));
                R.s32(v0, word(goalDistance));
                R.u64(s3, half(ballBearing));
                R.u64(at, R(v0) < R(at));
                {
                    const bool taken = R(at) == 0;
                    delay(0xA2EC64);
                    R.u64(s7, 0);
                    if (taken)
                        goto LA2FEF0;
                }
            LA2EC6C:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) != 0) goto LA30034;
                if (R(v0) == 0) goto LA2EC8C;
                delay(0xA2EC84);
                R.u64(s1, 0);
                goto LA2ECDC;
            LA2EC8C:
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(R.u32(v0) + 0x26D8);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2EC9C);
                    R.u64(s0, half(ballBearing));
                    if (taken)
                        goto LA2ECB0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2ECA8);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2ECCC;
            LA2ECB0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA2ECCC:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA309B0;
            LA2ECD8:
                R.u64(s1, 0);
            LA2ECDC:
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xA2ECE0);
                if (R(v0) == 0) goto LA30A18;
                R.s32(a1, ball());
            LA2ECF4:
                R.s32(v0, 0x590000);
                R.u64(v1, byte(side));
                R.s32(v0, R.u32(v0) + 0x1E4F);
                R.u64(s8, 0);
                c->f[1] = g.read<float>(R.u32(a1) + 0x1454);
                R.u64(s6, g.read<uint8_t>(R.u32(a1) + 0x68));
                c->f[0] = g.read<float>(R.u32(a1) + 0x145C);
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.u64(at, 0 < R.s(v0));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = R(at) == 0;
                    delay(0xA2ED34);
                    R.u64(a0, 0);
                    if (taken)
                        goto LA2ED4C;
                }
                R.u64(at, R.s(v0) < 23);
                if (R(at) == 0) goto LA2ED4C;
                R.s32(a0, 1);
            LA2ED4C:
                if (R(a0) == 0) goto LA30ABC;
                R.u64(v1, R(v0) & 0xFF);
                R.s32(v0, 255);
                if (R(v1) == R(v0)) goto LA2ED78;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2ED70);
                R.u64(a0, c->hi);
                goto LA2ED7C;
            LA2ED78:
                R.s32(a0, 1);
            LA2ED7C:
                R.u64(v1, g.read<uint16_t>(R.u32(a1) + 0x84));
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                R.s32(a0, 0x590000);
                R.s32(a0, R.u32(a0) - 0x1A50);
                R.s32(a1, R.u32(v0) << 6);
                R.s32(v0, 1);
                {
                    const bool taken = R(v1) != R(v0);
                    delay(0xA2ED98);
                    R.s32(s2, R.u32(a0) + R.u32(a1));
                    if (taken)
                        goto LA2EDF8;
                }
                PES6_CALL_NOP(0xAB4460, 0xA2EDA0);
                R.u64(at, R.s(v0) < 2);
                if (R(at) != 0) goto LA2EDF8;
                R.s32(a0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x50));
                R.u64(at, R.s(v0) < 0x2001);
                if (R(at) != 0) goto LA2EDF8;
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v1) + 0x1F1C);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(a0) + 0x1454, c->f[0]);
                c->f[0] = g.read<float>(R.u32(v0) + 0x1F20);
                R.s32(v0, ball());
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                R.s32(v0, ball());
                delay(0xA2EDF0);
                R.u64(s5, g.read<uint16_t>(R.u32(v0) + 0x6E));
                goto LA2EE14;
            LA2EDF8:
                R.u64(a0, R(s2));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xA2EDFC);
                if (R(v0) == 0) goto LA30AF0;
                R.s32(v0, ball());
            LA2EE10:
                R.u64(s5, g.read<uint8_t>(R.u32(v0) + 0x68));
            LA2EE14:
                R.s32(v0, ball());
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                c->f[21] = g.read<float>(R.u32(v0) + 0x10);
                c->f[20] = g.read<float>(R.u32(v0) + 0x18);
                R.u64(a2, R(s0));
                PES6_CALL(0x9B33A0, 0xA2EE28);
                R.u64(a0, R(s4));
                PES6_CALL(0xA14020, 0xA2EE30);
                if (R(v0) != 0) goto LA30B20;
                return updateTarget();
            LA2FEF0:
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, R(s3));
                PES6_CALL(coarseDistance, 0xA2FEF4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2EC6C);
                    goto LA2EC6C;
                }
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2FF14);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 80);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2EC6C);
                    goto LA2EC6C;
                }
                R.u64(a0, half(ownGoalBearing));
                R.s32(a1, 128);
                PES6_CALL(0xBBB990, 0xA2FF30);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, half(ownGoalBearing));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, 128);
                PES6_CALL(0xBBB9C0, 0xA2FF58);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(a3, word(goalDistance));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                R.u64(a0, byte(side));
                R.s32(v0, ball());
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(a1, half(ownGoalBearing));
                R.s32(a2, 32);
                c->f[1] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[1], c->f[2]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(0x9861C0, 0xA2FF90);
                R.u64(v1, byte(side));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E53);
                R.s32(s1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.u64(s0, g.read<uint8_t>(R.u32(v0)));
                R.u64(a0, g.read<uint8_t>(player));
                PES6_CALL(0xAFBAB0, 0xA2FFB0);
                R.u64(v0, R(v0) & 0xFF);
                if (R(s0) == R(v0)) goto LA2FFDC;
                R.u64(v0, g.read<uint8_t>(player));
                if (R(s0) == R(v0)) goto LA2FFDC;
                R.s32(v0, 255);
                if (R(s0) != R(v0))
                {
                    PES6_BACK(0xA2EC6C);
                    goto LA2EC6C;
                }
            LA2FFDC:
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(player));
                R.s32(v1, R.u32(v1) + 0x1E54);
                R.s32(v0, R.u32(v1) + R.u32(s1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != R(a0)) goto LA30000;
            LA2FFF8:
                delay(0xA2FFF8);
                R.s32(s7, 1);
                PES6_BACK(0xA2EC6C);
                goto LA2EC6C;
            LA30000:
                R.u64(v0, byte(side));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.u64(s0, g.read<uint8_t>(R.u32(v0)));
                PES6_CALL(0xAFBAB0, 0xA3000C);
                R.u64(v0, R(v0) & 0xFF);
                if (R(s0) == R(v0))
                {
                    PES6_BACK(0xA2FFF8);
                    goto LA2FFF8;
                }
                R.s32(v0, 255);
                if (R(s0) != R(v0))
                {
                    PES6_BACK(0xA2EC6C);
                    goto LA2EC6C;
                }
                PES6_BACK(0xA2FFF8);
                goto LA2FFF8;
            LA30034:
                R.s32(v0, 4);
                g.write<uint8_t>(player + state4A, R.u32(v0));
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                R.s32(v0, 255);
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xA30048);
                    R.u64(s8, 0);
                    if (taken)
                        goto LA30064;
                }
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA3005C);
                R.u64(a0, c->hi);
                goto LA30068;
            LA30064:
                R.s32(a0, 1);
            LA30068:
                R.s32(a1, word(approachX));
                R.s32(v1, R.u32(a0) << 3);
                R.s32(a2, word(aimZOrBearing));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.u64(a0, R(s4));
                R.s32(s2, R.u32(v0) + R.u32(v1));
                PES6_CALL(0x9B33A0, 0xA30088);
                R.u64(s1, R(v0));
                R.u64(a0, half(facing));
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(s0, 0);
                PES6_CALL(coarseDistance, 0xA300A0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0) != 0) goto LA3069C;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x1401);
                if (R(at) != 0) goto LA3069C;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1101);
                if (R(at) != 0) goto LA3069C;
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 256);
                if (R(at) == 0) goto LA3069C;
                R.s32(s0, 1);
            LA300F0:
                if (R(s0) == 0) goto LA302A0;
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(s1, word(approachX));
                R.s32(a1, 20);
                R.s32(s0, word(aimZOrBearing));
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA30148);
                R.s32(a0, 99);
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.u64(v0, R(v1) | 0x6667);
                multiply(v0, a0);
                R.s32(v1, R.u32(a0) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) + 8);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LA30214;
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA301D0);
                R.s32(a0, 99);
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.u64(v0, R(v1) | 0x6667);
                multiply(v0, a0);
                R.s32(a0, R.u32(a0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x26E4);
                R.s32(v1, int32_t(R.u32(v1)) >> 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                delay(0xA3020C);
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                goto LA30294;
            LA30214:
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA3025C);
                R.s32(a0, 99);
                R.s32(v1, 0x66660000);
                R.s32(a0, R.u32(a0) - R.u32(v0));
                R.u64(v0, R(v1) | 0x6667);
                multiply(v0, a0);
                R.s32(v1, R.u32(a0) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(a0, R.u32(v0) + 8);
                PES6_CALL(0x2AE670, 0xA3028C);
            LA30294:
                g.write<uint8_t>(player + 0x63, R.u32(v0));
                delay(0xA30298);
                R.u64(s8, 1);
                goto LA30418;
            LA302A0:
                R.u64(a0, R(s2));
                PES6_CALL(0xAB4370, 0xA302A0);
                R.u64(s0, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xAB4370, 0xA302AC);
                R.u64(s1, R(v0));
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                R.s32(v0, R.u32(s1) + R.u32(v0));
                R.u64(at, R.s(v0) < R.s(s0));
                if (R(at) != 0) goto LA30874;
                if (R(s7) != 0) goto LA30730;
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                PES6_CALL(0xA32B30, 0xA302DC);
                R.s32(a0, R.u32(s1) - R.u32(s0));
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.u64(s0, R(v0));
                R.s32(v0, R.u32(a0) << 2);
                R.s32(a0, R.u32(v0) + R.u32(a0));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v0, 0x4F000000);
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA30334;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xA3032C);
                R.u64(at, R(v1) < 256);
                goto LA30350;
            LA30334:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(at, R(v1) < 256);
            LA30350:
                if (R(at) == 0) goto LA3035C;
                R.s32(v1, 256);
            LA3035C:
                R.u64(at, R(v1) < R(s0));
                if (R(at) == 0) goto LA3036C;
                R.u64(s0, R(v1));
            LA3036C:
                R.u64(a1, R(s7));
                R.u64(a0, R(s4));
                PES6_CALL(0xA327E0, 0xA30370);
                R.u64(at, R(s0) < R(v0));
                if (R(at) == 0) goto LA30388;
                R.u64(s0, R(v0));
            LA30388:
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                R.u64(a2, R(s0));
                PES6_CALL(0xA32210, 0xA30390);
                R.u64(at, R(v0) < R(s0));
                if (R(at) == 0) goto LA303A8;
                R.u64(s0, R(v0));
            LA303A8:
                R.u64(a0, R(s2));
                R.u64(a1, R(s4));
                g.write<uint32_t>(player + 0x90, R.u32(s0));
                PES6_CALL(0xA14EC0, 0xA303B0);
                if (R(v0) != 0) goto LA303C8;
                R.u64(a0, R(s2));
                PES6_CALL(0xAAC070, 0xA303C0);
            LA303C8:
                R.u64(a1, R(s0) & 0xFFFF);
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                PES6_CALL(0xA315B0, 0xA303D0);
            LA303D8:
                R.s32(v0, ball());
                R.u64(a1, half(facing));
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA303F8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 57);
                if (R(at) != 0) goto LA30898;
            LA30410:
                g.write<uint32_t>(player + approachX, R.u32(s1));
            LA30414:
                g.write<uint32_t>(player + aimZOrBearing, R.u32(s0));
            LA30418:
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(angleTo, 0xA3042C);
                R.u64(a0, half(ballBearing));
                R.u64(a1, g.read<uint16_t>(R.u32(s2) + 0x10C));
                R.u64(s5, R(v0) & 0xFFFF);
                PES6_CALL(coarseDistance, 0xA3043C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LA304EC;
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA30460);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LA30474;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA3046C);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30490;
            LA30474:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA30490:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA304EC;
                R.s32(v1, word(ballRange));
                R.s32(v0, g.read<uint32_t>(R.u32(s2) + 0x114));
                R.s32(v1, R.u32(v1) + 128);
                R.u64(at, R(v1) < R(v0));
                if (R(at) == 0) goto LA304EC;
                R.u64(v0, g.read<uint8_t>(player));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.u64(a0, g.read<uint16_t>(R.u32(s2) + 0x10C));
                PES6_CALL(coarseDistance, 0xA304C4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 17);
                if (R(at) == 0) goto LA304EC;
                R.s32(v1, 0x42C00000);
                R.s32(v0, 0x590000);
                g.write<uint32_t>(R.u32(v0) + 0x26D8, R.u32(v1));
                PES6_CALL(0xAB3390, 0xA304E4);
            LA304EC:
                R.s32(v0, 0x590000);
                R.s32(a0, word(0xA4));
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v1) << 4);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(v0) < R.s(a0));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x400);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v0, g.read<uint32_t>(R.u32(s2) + 0x1C));
                R.u64(at, R.s(v0) < 0x400);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA3053C);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LA30550;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30548);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA3056C;
            LA30550:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA3056C:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E50);
                R.s32(v0, 255);
                R.s32(a1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA305B0;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA305A8);
                R.u64(a1, c->hi);
                goto LA305B4;
            LA305B0:
                R.s32(a1, 1);
            LA305B4:
                R.s32(v0, R.u32(a1) << 3);
                R.s32(v1, 0x590000);
                R.s32(a1, R.u32(v0) + R.u32(a1));
                R.s32(v1, R.u32(v1) - 0x1A50);
                R.s32(a1, R.u32(a1) << 6);
                R.s32(v0, 67);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x16));
                if (R(v1) == R(v0))
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v0, ball());
                R.u64(a1, 0);
                R.s32(v1, g.read<int16_t>(player + 0x14));
                c->f[0] = g.read<float>(R.u32(v0) + 0x10);
                c->f[13] = g.read<float>(R.u32(v0) + 0x18);
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 10);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[12] = ps2::add(c->f[0], c->f[1]);
                PES6_CALL(0x987A80, 0xA30608);
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E53);
                R.s32(v0, 255);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA30648;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA30640);
                R.u64(a0, c->hi);
                goto LA3064C;
            LA30648:
                R.s32(a0, 1);
            LA3064C:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(a0, R.u32(v0) + R.u32(v1));
                if (R(s4) == R(a0))
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.u64(v0, g.read<uint8_t>(R.u32(a0) + 0x1D5));
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v1, word(goalDistance));
                R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x11C));
                R.u64(at, R(v1) < R(v0));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2EF30);
                    return measureApproach();
                }
                R.s32(v0, 67);
                g.write<uint8_t>(R.u32(a0) + 0x16, R.u32(v0));
                delay(0xA30694);
                g.write<uint16_t>(R.u32(a0) + 0x18, 0);
                PES6_BACK(0xA2EF30);
                return measureApproach();
            LA3069C:
                R.u64(a0, R(s4));
                PES6_CALL(0xA2E100, 0xA3069C);
                if (R(v0) != 0) goto LA306B4;
                delay(0xA306AC);
                R.s32(s0, 2);
                PES6_BACK(0xA300F0);
                goto LA300F0;
            LA306B4:
                R.s32(at, 0x10000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s1) < R(at));
                if (R(at) != 0)
                {
                    PES6_BACK(0xA300F0);
                    goto LA300F0;
                }
                R.u64(v0, byte(countdown));
                if (R(v0) == 0) goto LA306DC;
            LA306D4:
                delay(0xA306D4);
                R.s32(s0, 3);
                PES6_BACK(0xA300F0);
                goto LA300F0;
            LA306DC:
                R.u64(a0, R(s4));
                PES6_CALL(0xA31D20, 0xA306DC);
                if (int32_t(R.u32(v0)) < 0) goto LA306F8;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA306F0);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30714;
            LA306F8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA30714:
                R.s32(v0, 0x590000);
                c->f[0] = g.read<float>(R.u32(v0) + 0x26D8);
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA300F0);
                    goto LA300F0;
                }
                PES6_BACK(0xA306D4);
                goto LA306D4;
            LA30730:
                R.s32(v0, 2);
                g.write<uint8_t>(player + 0x46, R.u32(v0));
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA3073C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0) goto LA307F0;
                R.u64(v0, g.read<uint8_t>(R.u32(s2)));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                if (int32_t(R.u32(v0)) < 0) goto LA30778;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30770);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30794;
            LA30778:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA30794:
                PES6_CALL_NOP(0x1CD9E0, 0xA30794);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, g.read<uint32_t>(R.u32(s2) + 0x124));
                R.s32(v0, 0x1900000);
                R.u64(v0, R(v1) < R(v0));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                if (R(v0) != 0) goto LA307D0;
                R.s32(v0, word(goalDistance));
                R.s32(at, 0x1440000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA303A8);
                    goto LA303A8;
                }
            LA307D0:
                R.u64(at, R(s0) < 513);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA303A8);
                    goto LA303A8;
                }
                R.s32(a0, R.u32(s0) - 512);
                R.s32(a1, 0x400);
                PES6_CALL(minSigned, 0xA307E0);
                delay(0xA307E8);
                R.u64(s0, R(v0));
                PES6_BACK(0xA303A8);
                goto LA303A8;
            LA307F0:
                R.s32(v0, word(goalDistance));
                if (int32_t(R.u32(v0)) < 0) goto LA30808;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30800);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30824;
            LA30808:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA30824:
                PES6_CALL_NOP(0x1CD9E0, 0xA30824);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, 0xCCCC0000);
                R.u64(v0, R(v0) | 0xCCCD);
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                multiplyUnsigned(v0, v1);
                R.u64(v0, c->hi);
                R.s32(s0, R.u32(v0) >> 2);
                R.u64(at, R(s0) < 0x401);
                if (R(at) == 0) goto LA3086C;
                R.u64(at, R(s0) < 512);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA303A8);
                    goto LA303A8;
                }
                delay(0xA30864);
                R.s32(s0, 512);
                PES6_BACK(0xA303A8);
                goto LA303A8;
            LA3086C:
                delay(0xA3086C);
                R.s32(s0, 0x400);
                PES6_BACK(0xA303A8);
                goto LA303A8;
            LA30874:
                R.u64(a0, R(s4));
                PES6_CALL(0xB17570, 0xA30874);
                if (R(v0) != 0) return restoreLink();
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xA30884);
                R.s32(v0, 8);
                delay(0xA30890);
                g.write<uint8_t>(player + state4A, R.u32(v0));
                PES6_BACK(0xA303D8);
                goto LA303D8;
            LA30898:
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xA308A0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 57);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA30410);
                    goto LA30410;
                }
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA308C4);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LA308D8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA308D0);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA308F4;
            LA308D8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA308F4:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA30410);
                    goto LA30410;
                }
                R.s32(v0, 0x590000);
                R.u64(a0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                {
                    const bool taken = int32_t(R.u32(a0)) < 0;
                    delay(0xA30908);
                    c->f[3] = g.read<float>(R.u32(s2) + 0xF0);
                    if (taken)
                        goto LA3091C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                delay(0xA30914);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30938;
            LA3091C:
                R.s32(v1, R.u32(a0) >> 1);
                R.u64(v0, R(a0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA30938:
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                c->f[0] = std::bit_cast<float>(0u);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) < 0;
                    delay(0xA30958);
                    c->f[3] = g.read<float>(R.u32(s2) + 0xF8);
                    if (taken)
                        goto LA3096C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                delay(0xA30964);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30988;
            LA3096C:
                R.s32(v1, R.u32(a0) >> 1);
                R.u64(v0, R(a0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA30988:
                c->f[1] = std::bit_cast<float>(R.u32(s0));
                c->f[0] = std::bit_cast<float>(0u);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xA309A8);
                g.write<uint32_t>(player + approachX, R.u32(s1));
                PES6_BACK(0xA30414);
                goto LA30414;
            LA309B0:
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a1, half(travel));
                PES6_CALL(coarseDistance, 0xA309B8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2ECD8);
                    goto LA2ECD8;
                }
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1101);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2ECD8);
                    goto LA2ECD8;
                }
                R.u64(a0, half(travel));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0xA309E4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2ECD8);
                    goto LA2ECD8;
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x2001);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2ECD8);
                    goto LA2ECD8;
                }
                delay(0xA30A10);
                R.s32(s1, 1);
                PES6_BACK(0xA2ECDC);
                goto LA2ECDC;
            LA30A18:
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(travel));
                PES6_CALL(coarseDistance, 0xA30A20);
                R.u64(s0, R(v0) & 0xFFFF);
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xA30A34);
                R.u64(v1, R(v0) & 0xFFFF);
                R.u64(v0, R(s0) & 0xFFFF);
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at) == 0) goto LA30A54;
                R.u64(s0, R(v1));
            LA30A54:
                R.u64(a1, R(s0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98D40, 0xA30A58);
                R.s32(v1, word(speed));
                R.s32(a0, R.u32(v0) << 1);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.s32(v0, R.u32(v1) + R.u32(v0));
                {
                    const bool taken = int32_t(R.u32(v0)) >= 0;
                    delay(0xA30A70);
                    R.s32(s0, int32_t(R.u32(v0)) >> 2);
                    if (taken)
                        goto LA30A80;
                }
                R.s32(v0, R.u32(v0) + 3);
                R.s32(s0, int32_t(R.u32(v0)) >> 2);
            LA30A80:
                R.u64(a0, R(s4));
                R.s32(a1, -384);
                PES6_CALL(0x9F42B0, 0xA30A84);
                R.u64(a2, R(s0));
                R.u64(a3, R(s1));
                R.u64(t1, R(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                R.s32(t0, 192);
                PES6_CALL(findInterceptStep, 0xA30AA0);
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA15540, 0xA30AAC);
                delay(0xA30AB4);
                R.s32(a1, ball());
                PES6_BACK(0xA2ECF4);
                goto LA2ECF4;
            LA30ABC:
                R.u64(a0, R(s4));
                PES6_CALL(0x997E60, 0xA30ABC);
                if (R(v0) == 0) goto LA30ADC;
                R.s32(v1, 1);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xA30AD4);
                setStep(0);
                goto LA30AE8;
            LA30ADC:
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
            LA30AE8:
                return restoreLink();
            LA30AF0:
                R.u64(a0, R(s2));
                R.s32(a1, -544);
                PES6_CALL(0x9F42B0, 0xA30AF4);
                R.s32(a2, g.read<uint32_t>(R.u32(s2) + 0x1C));
                R.u64(t1, R(v0));
                R.u64(a0, R(s2));
                R.u64(a1, R(s4));
                R.u64(a3, 0);
                R.s32(t0, 64);
                PES6_CALL(findInterceptStep, 0xA30B10);
                delay(0xA30B18);
                R.s32(v0, ball());
                PES6_BACK(0xA2EE10);
                goto LA2EE10;
            LA30B20:
                R.u64(a0, R(s2));
                PES6_CALL(0xA07FC0, 0xA30B20);
                if (R(v0) == 0) goto LA30EC8;
                R.s32(v0, word(goalDistance));
                R.s32(at, 0x1440000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0) goto LA30B60;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, R.u32(s5) + R.u32(v0));
                R.u64(at, R.s(v0) < R.s(s6));
                if (R(at) == 0) goto LA30EC8;
            LA30B60:
                if (R(s7) == 0) goto LA30B80;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26F0));
                R.s32(v0, R.u32(s6) + R.u32(v0));
                R.u64(v0, R.s(s5) < R.s(v0));
                if (R(v0) != 0) goto LA30BE0;
            LA30B80:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, R.u32(s6) + R.u32(v0));
                R.u64(at, R.s(s5) < R.s(v0));
                if (R(at) == 0) goto LA30EC8;
                R.u64(a0, R(s4));
                PES6_CALL(0xA9BA00, 0xA30B98);
                R.s32(v1, 0x1440000);
                R.u64(v0, R.s(v0) < R.s(v1));
                if (R(v0) != 0) goto LA30EC8;
                R.u64(v1, byte(state4A));
                R.s32(v0, 1);
                if (R(v1) != R(v0)) goto LA30EA0;
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x1DC4));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                divideUnsigned(R.u32(v1), R.u32(v0));
                R.u64(v0, c->hi);
                if (R(v0) == 0) goto LA30EA0;
            LA30BE0:
                R.s32(v0, 1);
                {
                    const bool taken = R(s7) != 0;
                    delay(0xA30BE4);
                    g.write<uint8_t>(player + state4A, R.u32(v0));
                    if (taken)
                        goto LA30ED8;
                }
                R.u64(a0, R(s4));
                PES6_CALL(0xA9B980, 0xA30BEC);
                R.s32(at, 0x4000000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) != 0) goto LA3101C;
            LA30C08:
                R.s32(v0, ball());
                R.s32(at, 0x40000);
                R.u64(at, R(at) | 0x1);
                g.write<float>(R.u32(v0) + 0x1454, c->f[21]);
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[20]);
                R.u64(v0, g.read<uint8_t>(R.u32(s2)));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                R.u64(at, R(v0) < R(at));
                if (R(at) != 0) goto LA31044;
            LA30C3C:
                R.s32(v1, ball());
                R.s32(v0, R.u32(s6) - R.u32(s5));
                R.s32(s0, R.u32(v0) << 5);
                R.s32(v0, R.u32(s5) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0xFC));
                R.u64(at, R.s(v0) < 0x1001);
                if (R(at) != 0) goto LA30C78;
                R.u64(a0, half(ballBearing));
                R.u64(a1, g.read<uint16_t>(R.u32(v1) + 0x58));
                PES6_CALL(coarseDistance, 0xA30C64);
                R.u64(v0, R(v0) & 0xFFFF);
                R.s32(v0, R.u32(v0) << 2);
                R.s32(s0, R.u32(s0) + R.u32(v0));
            LA30C78:
                R.u64(at, R(s0) < 0x401);
                if (R(at) != 0) goto LA30C88;
                R.s32(s0, 0x400);
            LA30C88:
                R.u64(v0, byte(controlMode));
                if (R(v0) != 0) goto LA30D24;
                R.u64(at, R.s(s5) < R.s(s6));
                if (R(at) == 0) goto LA31070;
                R.s32(a1, R.u32(s6) - R.u32(s5));
                R.s32(v0, 0x4F000000);
                R.s32(a0, R.u32(a1) << 2);
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                c->f[1] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA30CEC;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xA30CE4);
                R.u64(at, R(v1) < 256);
                goto LA30D08;
            LA30CEC:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v1, R(v1) | R(v0));
                R.u64(at, R(v1) < 256);
            LA30D08:
                if (R(at) == 0) goto LA30D14;
                R.s32(v1, 256);
            LA30D14:
                R.u64(at, R(v1) < R(s0));
                if (R(at) == 0) goto LA30D24;
                R.u64(s0, R(v1));
            LA30D24:
                R.s32(v1, 0x590000);
                R.s32(v0, 0x590000);
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x1DC4));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                divideUnsigned(R.u32(v1), R.u32(v0));
                R.u64(v0, c->hi);
                if (R(v0) == 0) goto LA30D64;
                R.u64(v0, half(step));
                if (R(v0) == 0) goto LA30D64;
                R.s32(v0, word(0x90));
                R.u64(at, R.s(v0) < 193);
                if (R(at) == 0) goto LA30D64;
                R.s32(s0, 64);
            LA30D64:
                R.u64(a1, R(s7));
                R.u64(a0, R(s4));
                PES6_CALL(0xA327E0, 0xA30D68);
                R.u64(at, R(s0) < R(v0));
                if (R(at) == 0) goto LA30D80;
                R.u64(s0, R(v0));
            LA30D80:
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                R.u64(a2, R(s0));
                PES6_CALL(0xA32210, 0xA30D88);
                R.u64(at, R(v0) < R(s0));
                if (R(at) == 0) goto LA30DA0;
                R.u64(s0, R(v0));
            LA30DA0:
                R.u64(a1, R(s0) & 0xFFFF);
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                g.write<uint32_t>(player + 0x90, R.u32(s0));
                PES6_CALL(0xA315B0, 0xA30DAC);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                R.u64(at, R.s(v0) < R.s(s5));
                if (R(at) != 0) goto LA30E7C;
                R.s32(v0, g.read<uint32_t>(R.u32(s2) + 0x124));
                R.s32(at, 0x400000);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0) goto LA31078;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA30DE4);
                    c->f[3] = g.read<float>(R.u32(s2) + 0xF0);
                    if (taken)
                        goto LA30DF8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30DF0);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30E14;
            LA30DF8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA30E14:
                R.s32(v1, ball());
                c->f[0] = std::bit_cast<float>(0u);
                R.s32(v0, 0x590000);
                c->f[1] = g.read<float>(R.u32(v1) + 0x1454);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                g.write<float>(R.u32(v1) + 0x1454, c->f[0]);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA30E34);
                    c->f[3] = g.read<float>(R.u32(s2) + 0xF8);
                    if (taken)
                        goto LA30E48;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30E40);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30E64;
            LA30E48:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA30E64:
                R.s32(v0, ball());
                c->f[0] = std::bit_cast<float>(0u);
                c->f[1] = g.read<float>(R.u32(v0) + 0x145C);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
            LA30E7C:
                R.s32(v0, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xA2EEF0);
                return faceTarget();
            LA30EA0:
                R.u64(a3, R(s1) << 48);
                R.u64(t0, R(s0) << 48);
                R.u64(a3, R.s(a3) >> 48);
                R.u64(t0, R.s(t0) >> 48);
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                R.u64(a2, R(s3));
                PES6_CALL(0xA32F30, 0xA30EB8);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA30BE0);
                    goto LA30BE0;
                }
            LA30EC8:
                R.s32(v0, 2);
                g.write<uint8_t>(player + state4A, R.u32(v0));
                delay(0xA30ED0);
                g.write<uint8_t>(player + countdown, 0);
                PES6_BACK(0xA2EEF0);
                return faceTarget();
            LA30ED8:
                R.s32(v0, 2);
                g.write<uint8_t>(player + 0x46, R.u32(v0));
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA30EE4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0) goto LA30F98;
                R.u64(v0, g.read<uint8_t>(R.u32(s2)));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                if (int32_t(R.u32(v0)) < 0) goto LA30F20;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30F18);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30F3C;
            LA30F20:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA30F3C:
                PES6_CALL_NOP(0x1CD9E0, 0xA30F3C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, g.read<uint32_t>(R.u32(s2) + 0x124));
                R.s32(v0, 0x1900000);
                R.u64(v0, R(v1) < R(v0));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                if (R(v0) != 0) goto LA30F78;
                R.s32(v0, word(goalDistance));
                R.s32(at, 0x1440000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA30DA0);
                    goto LA30DA0;
                }
            LA30F78:
                R.u64(at, R(s0) < 513);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA30DA0);
                    goto LA30DA0;
                }
                R.s32(a0, R.u32(s0) - 512);
                R.s32(a1, 0x400);
                PES6_CALL(minSigned, 0xA30F88);
                delay(0xA30F90);
                R.u64(s0, R(v0));
                PES6_BACK(0xA30DA0);
                goto LA30DA0;
            LA30F98:
                R.s32(v0, word(goalDistance));
                if (int32_t(R.u32(v0)) < 0) goto LA30FB0;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA30FA8);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA30FCC;
            LA30FB0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA30FCC:
                PES6_CALL_NOP(0x1CD9E0, 0xA30FCC);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, 0xCCCC0000);
                R.u64(v0, R(v0) | 0xCCCD);
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                multiplyUnsigned(v0, v1);
                R.u64(v0, c->hi);
                R.s32(s0, R.u32(v0) >> 2);
                R.u64(at, R(s0) < 0x401);
                if (R(at) == 0) goto LA31014;
                R.u64(at, R(s0) < 512);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA30DA0);
                    goto LA30DA0;
                }
                delay(0xA3100C);
                R.s32(s0, 512);
                PES6_BACK(0xA30DA0);
                goto LA30DA0;
            LA31014:
                delay(0xA31014);
                R.s32(s0, 0x400);
                PES6_BACK(0xA30DA0);
                goto LA30DA0;
            LA3101C:
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA31020);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 97);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA30C08);
                    goto LA30C08;
                }
                R.s32(v0, 2);
                delay(0xA3103C);
                g.write<uint8_t>(player + 0x46, R.u32(v0));
                PES6_BACK(0xA30C08);
                goto LA30C08;
            LA31044:
                R.u64(a1, g.read<uint16_t>(R.u32(s2) + 0x28));
                R.u64(a0, half(travel));
                PES6_CALL(coarseDistance, 0xA31048);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA30C3C);
                    goto LA30C3C;
                }
                R.s32(v1, word(ballRange));
                R.s32(v0, g.read<uint32_t>(R.u32(s2) + 0x114));
                delay(0xA31068);
                R.s32(s0, R.u32(v1) - R.u32(v0));
                PES6_BACK(0xA30C78);
                goto LA30C78;
            LA31070:
                delay(0xA31070);
                R.s32(v1, 256);
                PES6_BACK(0xA30D14);
                goto LA30D14;
            LA31078:
                R.u64(a0, g.read<uint16_t>(R.u32(s2) + 0x120));
                R.s32(a1, 64);
                PES6_CALL(0xBBB990, 0xA3107C);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write<float>(R.u32(v0) + 0x1454, c->f[0]);
                R.u64(a0, g.read<uint16_t>(R.u32(s2) + 0x120));
                R.s32(a1, 64);
                PES6_CALL(0xBBB9C0, 0xA310A0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                delay(0xA310BC);
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                PES6_BACK(0xA30E7C);
                goto LA30E7C;
            }

            // 0xA2EE40
            Result updateTarget()
            {
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v1));
                R.s32(v0, 0x590000);
                R.u64(a0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                c->f[4] = g.read<float>(player + velocityX);
                {
                    const bool taken = int32_t(R.u32(a0)) < 0;
                    delay(0xA2EE58);
                    R.u64(s8, 1);
                    if (taken)
                        goto LA2EE6C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                delay(0xA2EE64);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2EE88;
            LA2EE6C:
                R.s32(v1, R.u32(a0) >> 1);
                R.u64(v0, R(a0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2EE88:
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[4], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                {
                    const bool taken = int32_t(R.u32(a0)) < 0;
                    delay(0xA2EEA4);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2EEB8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                delay(0xA2EEB0);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2EED4;
            LA2EEB8:
                R.s32(v1, R.u32(a0) >> 1);
                R.u64(v0, R(a0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2EED4:
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                return faceTarget();
            }

            // 0xA2EEF0
            Result faceTarget()
            {
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(angleTo, 0xA2EF04);
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                g.write<uint32_t>(player + approachX, R.u32(s1));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                g.write<uint32_t>(player + aimZOrBearing, R.u32(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(s5, R(v0) & 0xFFFF);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(player + targetX, c->f[1]);
                g.write<float>(player + targetZ, c->f[0]);
                return measureApproach();
            }

            // 0xA2EF30
            Result measureApproach()
            {
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(0xA997C0, 0xA2EF44);
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.u64(a2, R(s0));
                PES6_CALL(0x9B33A0, 0xA2EF54);
                if (int32_t(R.u32(v0)) < 0) goto LA2EF70;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2EF68);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2EF8C;
            LA2EF70:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA2EF8C:
                PES6_CALL_NOP(0x1CD9E0, 0xA2EF8C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(v0, byte(state50));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                if (R(v0) != 0) goto LA310C4;
                return selectStep();
            LA310C4:
                R.s32(v0, R.u32(v0) - 1);
                delay(0xA310C8);
                g.write<uint8_t>(player + state50, R.u32(v0));
                PES6_BACK(0xA2EFA8);
                return selectStep();
            }

            // 0xA2EFA8
            Result selectStep()
            {
                R.u64(v1, half(step));
                R.s32(v0, 4);
                if (R(v1) == R(v0)) return step4Turn();
                R.s32(v0, 3);
                if (R(v1) == R(v0)) return step3AdjustRange();
                R.s32(v0, 2);
                if (R(v1) == R(v0)) return step2Challenge();
                R.s32(v0, 1);
                if (R(v1) == R(v0)) return step1CloseIn();
                return beginChase();
            }

            // 0xA2EFDC
            Result beginChase()
            {
                g.write<uint8_t>(player + 0x48, 0);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2EFE8);
                    c->f[3] = g.read<float>(player + velocityX);
                    if (taken)
                        goto LA2EFFC;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2EFF4);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2F018;
            LA2EFFC:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2F018:
                c->f[1] = g.read<float>(player + posX);
                R.s32(v0, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + approachX, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2F044);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2F058;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2F050);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2F074;
            LA2F058:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2F074:
                c->f[1] = g.read<float>(player + posZ);
                R.s32(v0, 256);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + aimZOrBearing, R.u32(v1));
                g.write<uint32_t>(player + 0xA4, 0);
                g.write<uint8_t>(player + actionTicks, 0);
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(v0, byte(controlMode));
                if (R(v0) != 0) goto LA310D0;
            LA2F0B4:
                g.write<uint8_t>(player + 0x3E, 0);
                R.s32(v0, 255);
                g.write<uint16_t>(player + queuedAction, R.u32(v0));
                R.s32(v0, 1);
                setStep(R.u32(v0));
                return step1CloseIn();
            LA310D0:
                R.s32(v0, 0x590000);
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.u64(a0, byte(0x46));
                PES6_CALL(minSigned, 0xA310D8);
                delay(0xA310E0);
                g.write<uint8_t>(player + touchCounter, R.u32(v0));
                PES6_BACK(0xA2F0B4);
                goto LA2F0B4;
            }

            // 0xA2F0C8
            Result step1CloseIn()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xA2D770, 0xA2F0C8);
                g.write<uint32_t>(g.sp() + 0xBC, R.u32(v0));
                R.u64(v0, byte(0x3E));
                if (R(v0) == 0) goto LA310E8;
            LA2F0E0:
                if (int32_t(R.u32(s2)) < 0) goto LA2F0F4;
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                delay(0xA2F0EC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2F110;
            LA2F0F4:
                R.s32(v1, R.u32(s2) >> 1);
                R.u64(v0, R(s2) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA2F110:
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1BEC);
                R.u64(a1, R(s5));
                R.u64(a2, R(s3));
                R.u64(a3, R(s2));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s6, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(t0, R(s6));
                PES6_CALL(0xA34F80, 0xA2F134);
                if (R(v0) != 0) goto LA3114C;
            LA2F144:
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1701);
                if (R(at) != 0) goto LA2F1A4;
                R.u64(a0, half(travel));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xA2F158);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LA2F1A4;
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                R.u64(a2, R(s5));
                R.u64(a3, R(s2));
                PES6_CALL(0xA334D0, 0xA2F17C);
                if (R(v0) == 0) goto LA2F1A4;
                g.write<uint16_t>(player + 0x3A, 0);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v0, 3);
                g.write<uint8_t>(player + state50, R.u32(v1));
                setStep(R.u32(v0));
            LA2F1A4:
                R.u64(a0, R(s6));
                R.s32(a1, 0x1900);
                PES6_CALL(minSigned, 0xA2F1A8);
                R.u64(a0, half(travel));
                R.u64(s6, R(v0));
                R.s32(v0, 1);
                R.u64(a1, R(s5));
                g.write<uint32_t>(g.sp() + 0xC0, R.u32(v0));
                PES6_CALL(coarseDistance, 0xA2F1C0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0) goto LA2F238;
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 896);
                if (R(at) == 0) goto LA2F238;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1701);
                if (R(at) != 0) goto LA2F238;
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0) goto LA2F238;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(at, R.s(v0) < 3);
                if (R(at) == 0) goto LA2F238;
                R.s32(v0, 0x590000);
                R.u64(s5, half(travel));
                R.u64(a0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.s32(v1, 4);
                g.write<uint8_t>(player + state50, R.u32(a0));
                R.s32(v0, 2);
                setStep(R.u32(v1));
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
            LA2F238:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                {
                    const bool taken = R(v1) == R(v0);
                    delay(0xA2F258);
                    R.s32(s7, 1);
                    if (taken)
                        goto LA2F274;
                }
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2F26C);
                R.u64(a0, c->hi);
                goto LA2F278;
            LA2F274:
                R.u64(a0, R(s7));
            LA2F278:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(a0, R.u32(a0) << 6);
                R.s32(v1, 89);
                R.s32(s8, R.u32(v0) + R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(s8) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 567);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 102);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 101);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 100);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 724);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 938);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 568);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 657);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 93);
                if (R(v0) == R(v1)) goto LA2F3C0;
                R.s32(v1, 58);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 746);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 267);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 137);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 55);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 54);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 88);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 738);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 737);
                if (R(v0) == R(v1)) goto LA2F390;
                R.s32(v1, 741);
                if (R(v0) == R(v1)) goto LA2F390;
                delay(0xA2F388);
                R.s32(v1, ball());
                goto LA2F3F8;
            LA2F390:
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2F394);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 80);
                if (R(v0) != 0) goto LA2F3C0;
                R.u64(at, R.s(s2) < 384);
                if (R(at) == 0) goto LA2F3C0;
                delay(0xA2F3B8);
                R.s32(v0, 1);
                goto LA2F45C;
            LA2F3C0:
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2F3C8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 112);
                if (R(v0) != 0) goto LA31164;
                R.u64(at, R.s(s2) < 512);
            LA2F3E4:
                if (R(at) == 0) goto LA2F3F4;
                delay(0xA2F3EC);
                R.s32(v0, 1);
                goto LA2F45C;
            LA2F3F4:
                R.s32(v1, ball());
            LA2F3F8:
                R.s32(v0, 0xC3800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2F458;
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 320);
                if (R(at) == 0) goto LA2F458;
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 0x800);
                if (R(at) == 0) goto LA2F458;
                R.u64(v0, g.read<uint8_t>(R.u32(s8)));
                R.s32(v1, word(ballDistance));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                R.u64(at, R(v1) < R(v0));
                if (R(at) == 0) goto LA2F458;
                delay(0xA2F450);
                R.s32(v0, 1);
                goto LA2F45C;
            LA2F458:
                R.u64(v0, 0);
            LA2F45C:
                if (R(v0) == 0) goto LA2F46C;
                delay(0xA2F464);
                R.s32(s7, 1);
                goto LA2F540;
            LA2F46C:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) != 0) goto LA2F504;
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2F484);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 65);
                if (R(at) != 0) goto LA2F4B0;
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x2000);
                if (R(at) == 0) goto LA2F504;
            LA2F4B0:
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 512);
                if (R(at) == 0) goto LA2F504;
                R.s32(v1, ball());
                R.s32(v0, 0xC3C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2F504;
                c->f[0] = g.read<float>(R.u32(v1) + 0x30);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(v0, 0x45BC0000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2F504;
                delay(0xA2F4FC);
                R.u64(s7, 0);
                goto LA2F540;
            LA2F504:
                R.u64(a1, half(savedHeading));
                R.u64(a0, R(s5));
                PES6_CALL(coarseDistance, 0xA2F508);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 48);
                if (R(v0) != 0) goto LA31188;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x801);
                if (R(at) != 0) goto LA31188;
                R.u64(at, R(s2) < 256);
                if (R(at) == 0) goto LA31188;
                R.s32(s7, 1);
            LA2F540:
                if (R(s7) == 0) goto LA2F5B0;
                g.write<uint8_t>(player + 0x3E, 0);
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.s32(v0, 0xCB0000);
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) - 0x5210);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a0, g.read<uint16_t>(R.u32(v0)));
                R.u64(at, R.s(a0) < 33);
                if (R(at) == 0) goto LA2F588;
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x26DC);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                delay(0xA2F580);
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                goto LA2F590;
            LA2F588:
                PES6_CALL_NOP(0x2AE670, 0xA2F588);
            LA2F590:
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                R.s32(v1, 2);
                R.s32(v0, g.read<uint32_t>(g.sp() + 0xBC));
                R.u64(a0, R(s4));
                g.write<uint32_t>(player + 0xA8, R.u32(v0));
                setStep(R.u32(v1));
                PES6_CALL(0xA9EEC0, 0xA2F5A4);
                g.write<uint32_t>(g.sp() + 0xC0, 0);
            LA2F5B0:
                R.s32(v1, word(info));
                R.s32(v0, 190);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0)) goto LA2F5D8;
                R.s32(v0, 17);
                if (R(v1) == R(v0)) goto LA2F5D8;
                delay(0xA2F5D0);
                R.s32(v0, g.read<uint32_t>(g.sp() + 0xC0));
                goto LA2F5F0;
            LA2F5D8:
                R.u64(v1, half(step));
                R.s32(v0, 1);
                if (R(v1) == R(v0)) goto LA2F5EC;
                g.write<uint32_t>(g.sp() + 0xC0, 0);
            LA2F5EC:
                R.s32(v0, g.read<uint32_t>(g.sp() + 0xC0));
            LA2F5F0:
                if (R(v0) == 0) return finishChase();
                R.u64(v1, half(0x3A));
                R.s32(v0, 5);
                if (R(v1) != R(v0)) goto LA311A8;
                R.u64(v1, half(0x3A));
            LA2F60C:
                R.s32(v0, 3);
                if (R(v1) == R(v0)) goto LA2F784;
                R.s32(v0, 5);
                if (R(v1) == R(v0)) goto LA2F720;
                R.s32(v0, 4);
                if (R(v1) == R(v0)) goto LA2F6AC;
                if (R(v1) == 0) goto LA2F640;
                delay(0xA2F638);
                R.u64(a1, R(s5));
                goto LA2F7A8;
            LA2F640:
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                g.write<float>(R.u32(v0) + 0x1454, c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                R.u64(v1, byte(controlMode));
                {
                    const bool taken = R(v1) == 0;
                    delay(0xA2F668);
                    R.s32(v0, word(state58));
                    if (taken)
                        goto LA2F690;
                }
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.u64(at, R.s(v1) < 3);
                if (R(at) == 0) goto LA2F690;
                R.u64(a0, R(v0));
                R.s32(a1, 0x1D80);
                PES6_CALL(minSigned, 0xA2F688);
            LA2F690:
                R.u64(a1, R(v0));
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                R.u64(a3, 0);
                PES6_CALL(0xAAE520, 0xA2F69C);
                delay(0xA2F6A4);
                R.u64(a0, R(s4));
                return testHeading();
            LA2F6AC:
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1901);
                if (R(at) == 0) goto LA311C8;
            LA2F6BC:
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0) goto LA2F700;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(at, R.s(v0) < 3);
                if (R(at) == 0) goto LA2F700;
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(s6) << 3);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(s6, R.u32(v0) + R.u32(v1));
            LA2F700:
                R.u64(a1, R(s5));
                R.u64(a3, R(s6));
                R.u64(t0, R(s2));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                PES6_CALL(0xAA8B90, 0xA2F710);
                return finishChase();
            LA2F720:
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0) goto LA2F764;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(at, R.s(v0) < 3);
                if (R(at) == 0) goto LA2F764;
                R.s32(v0, 0x66660000);
                R.s32(v1, R.u32(s6) << 3);
                R.u64(v0, R(v0) | 0x6667);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(s6, R.u32(v0) + R.u32(v1));
            LA2F764:
                R.u64(a1, R(s5));
                R.u64(a3, R(s6));
                R.u64(t0, R(s2));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                PES6_CALL(0xAA3CF0, 0xA2F774);
                return finishChase();
            LA2F784:
                R.u64(a1, R(s5));
                R.u64(a3, R(s6));
                R.u64(t0, R(s2));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                PES6_CALL(0xAA74B0, 0xA2F794);
                return finishChase();
            LA2F7A8:
                R.u64(a3, R(s6));
                R.u64(t0, R(s2));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                PES6_CALL(0xAF8870, 0xA2F7B4);
                return finishChase();
            LA310E8:
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                R.u64(a1, R(s3));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(a2, R(s5));
                R.u64(a3, R(s2));
                R.s32(v0, R.u32(v0) >> 1);
                g.write<uint8_t>(player + 0x3E, R.u32(v0));
                R.s32(v0, ball());
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(v0) + 0x1454, c->f[1]);
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                PES6_CALL(0xA2DA90, 0xA31124);
                if (R(v0) == 0) goto LA31140;
                R.s32(v0, 4);
                delay(0xA31138);
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
                PES6_BACK(0xA2F0E0);
                goto LA2F0E0;
            LA31140:
                R.s32(v0, 2);
                delay(0xA31144);
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
                PES6_BACK(0xA2F0E0);
                goto LA2F0E0;
            LA3114C:
                R.s32(v1, 5);
                R.s32(v0, 0x590000);
                g.write<uint16_t>(player + 0x3A, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                delay(0xA3115C);
                g.write<uint8_t>(player + 0x3E, R.u32(v0));
                PES6_BACK(0xA2F144);
                goto LA2F144;
            LA31164:
                R.u64(a1, g.read<uint16_t>(R.u32(s8) + 0x26));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA31168);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 112);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2F3F4);
                    goto LA2F3F4;
                }
                delay(0xA31180);
                R.u64(at, R.s(s2) < 512);
                PES6_BACK(0xA2F3E4);
                goto LA2F3E4;
            LA31188:
                R.s32(a2, g.read<uint32_t>(g.sp() + 0xBC));
                R.u64(a0, R(s4));
                R.u64(a1, R(s2));
                PES6_CALL(0xA0FC40, 0xA31190);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2F540);
                    goto LA2F540;
                }
                delay(0xA311A0);
                R.u64(s7, 0);
                PES6_BACK(0xA2F540);
                goto LA2F540;
            LA311A8:
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                R.u64(a2, R(s6));
                PES6_CALL(tryContestedApproach, 0xA311B0);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2FD50);
                    return finishChase();
                }
                delay(0xA311C0);
                R.u64(v1, half(0x3A));
                PES6_BACK(0xA2F60C);
                goto LA2F60C;
            LA311C8:
                R.s32(v0, ball());
                c->f[13] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[14] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[15] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[12] = g.read<float>(R.u32(v0) + 0x1454);
                PES6_CALL(bearingBetween, 0xA311D8);
                R.u64(a1, R(s3));
                R.u64(a0, R(v0));
                R.s32(a2, 0x2800);
                PES6_CALL(turnToward, 0xA311E8);
                delay(0xA311F0);
                R.u64(s3, R(v0) & 0xFFFF);
                PES6_BACK(0xA2F6BC);
                goto LA2F6BC;
            }

            // 0xA2F7C4
            Result step2Challenge()
            {
                R.s32(v0, word(0xA4));
                R.s32(v0, R.u32(v0) + 1);
                g.write<uint32_t>(player + 0xA4, R.u32(v0));
                R.u64(v0, byte(actionTicks));
                if (R(v0) != 0) goto LA311F8;
            LA2F7DC:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA2F818;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2F810);
                R.u64(a0, c->hi);
                goto LA2F81C;
            LA2F818:
                R.s32(a0, 1);
            LA2F81C:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(a0, R.u32(a0) << 6);
                R.s32(v1, 89);
                R.s32(s0, R.u32(v0) + R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(s0) + 0x4));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 567);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 102);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 101);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 100);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 724);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 938);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 568);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 657);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 93);
                if (R(v0) == R(v1)) goto LA2F964;
                R.s32(v1, 58);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 746);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 267);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 137);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 55);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 54);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 88);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 738);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 737);
                if (R(v0) == R(v1)) goto LA2F934;
                R.s32(v1, 741);
                if (R(v0) == R(v1)) goto LA2F934;
                delay(0xA2F92C);
                R.s32(v1, ball());
                goto LA2F99C;
            LA2F934:
                R.u64(a1, half(ownGoalBearing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2F938);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 80);
                if (R(v0) != 0) goto LA2F964;
                R.u64(at, R.s(s2) < 384);
                if (R(at) == 0) goto LA2F964;
                delay(0xA2F95C);
                R.s32(s0, 1);
                goto LA2FA00;
            LA2F964:
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2F96C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 112);
                if (R(v0) != 0) goto LA31204;
                R.u64(at, R.s(s2) < 512);
            LA2F988:
                if (R(at) == 0) goto LA2F998;
                delay(0xA2F990);
                R.s32(s0, 1);
                goto LA2FA00;
            LA2F998:
                R.s32(v1, ball());
            LA2F99C:
                R.s32(v0, 0xC3800000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2F9FC;
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 320);
                if (R(at) == 0) goto LA2F9FC;
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 0x800);
                if (R(at) == 0) goto LA2F9FC;
                R.u64(v0, g.read<uint8_t>(R.u32(s0)));
                R.s32(v1, word(ballDistance));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(s4));
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x158));
                R.u64(at, R(v1) < R(v0));
                if (R(at) == 0) goto LA2F9FC;
                delay(0xA2F9F4);
                R.s32(s0, 1);
                goto LA2FA00;
            LA2F9FC:
                R.u64(s0, 0);
            LA2FA00:
                if (R(s0) != 0) goto LA2FB08;
                R.u64(a0, R(s4));
                PES6_CALL(0xAA3540, 0xA2FA08);
                R.s32(at, 0x10000);
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) == 0) goto LA2FB08;
                R.s32(v1, ball());
                R.s32(v0, 0xC3C00000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x7FC);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2FAA8;
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v0) < 0x1800);
                if (R(at) == 0) goto LA2FAA8;
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA2FA88;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2FA80);
                R.u64(a0, c->hi);
                goto LA2FA8C;
            LA2FA88:
                R.s32(a0, 1);
            LA2FA8C:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(s3, g.read<uint16_t>(R.u32(v0) + 0x26));
            LA2FAA8:
                if (int32_t(R.u32(s2)) < 0) goto LA2FABC;
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                delay(0xA2FAB4);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2FAD8;
            LA2FABC:
                R.s32(v1, R.u32(s2) >> 1);
                R.u64(v0, R(s2) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA2FAD8:
                R.s32(v0, 0x590000);
                R.u64(a1, R(s5));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1BEC);
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(t0, R(s2));
                PES6_CALL(0xAA3CF0, 0xA2FAF8);
                goto LA2FBA0;
            LA2FB08:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0xA99F00, 0xA2FB0C);
                if (R(v0) != 0) goto LA2FB54;
                R.u64(a0, R(s4));
                PES6_CALL(0xA07C00, 0xA2FB1C);
                if (R(v0) == 0) goto LA2FB4C;
                R.s32(a0, word(info));
                R.s32(a1, 302);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(a1)) goto LA2FB4C;
                R.u64(a2, 0);
                R.s32(a3, 2);
                PES6_CALL(0x2075B0, 0xA2FB44);
            LA2FB4C:
                delay(0xA2FB4C);
                R.u64(v0, 0);
                goto LA2FB84;
            LA2FB54:
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                R.u64(a2, 0);
                PES6_CALL(0xA11DD0, 0xA2FB5C);
                if (R(v0) != 0) goto LA3123C;
                R.s32(a0, word(info));
                R.s32(a1, 302);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) != R(a1)) goto LA31228;
                R.u64(v0, 1);
            LA2FB84:
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0) != 0) goto LA2FBA0;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x400);
                if (R(at) == 0) return finishChase();
            LA2FBA0:
                if (R(s8) != 0) return finishChase();
                if (R(s0) != 0) return finishChase();
                R.u64(v0, byte(actionTicks));
                if (R(v0) == 0) goto LA2FBD0;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(v0, R.s(v0) < 3);
                if (R(v0) != 0) return finishChase();
            LA2FBD0:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) != 0) goto LA31244;
                R.u64(at, R(s2) < 161);
                if (R(at) != 0) return finishChase();
                R.s32(v0, 1);
                delay(0xA2FBF0);
                setStep(R.u32(v0));
                return finishChase();
            LA311F8:
                R.s32(v0, R.u32(v0) - 1);
                delay(0xA311FC);
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                PES6_BACK(0xA2F7DC);
                goto LA2F7DC;
            LA31204:
                R.u64(a1, g.read<uint16_t>(R.u32(s0) + 0x26));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA31208);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 112);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2F998);
                    goto LA2F998;
                }
                delay(0xA31220);
                R.u64(at, R.s(s2) < 512);
                PES6_BACK(0xA2F988);
                goto LA2F988;
            LA31228:
                R.u64(a2, 0);
                R.s32(a3, 6);
                PES6_CALL(0x2075B0, 0xA3122C);
                delay(0xA31234);
                R.u64(v0, 1);
                PES6_BACK(0xA2FB84);
                goto LA2FB84;
            LA3123C:
                delay(0xA3123C);
                R.u64(v0, 0);
                PES6_BACK(0xA2FB84);
                goto LA2FB84;
            LA31244:
                R.u64(a0, R(s4));
                PES6_CALL(0xA2D770, 0xA31244);
                R.s32(v1, ball());
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x50));
                R.u64(at, R.s(v1) < 0x400);
                if (R(at) == 0) goto LA3127C;
                R.s32(v0, R.u32(v0) + 16);
                R.u64(at, R(v0) < R(s2));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2FD50);
                    return finishChase();
                }
                R.s32(v0, 1);
                delay(0xA31274);
                setStep(R.u32(v0));
                PES6_BACK(0xA2FD50);
                return finishChase();
            LA3127C:
                R.s32(v0, R.u32(v0) + 64);
                R.u64(at, R(v0) < R(s2));
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2FD50);
                    return finishChase();
                }
                R.s32(v0, 1);
                delay(0xA31290);
                setStep(R.u32(v0));
                PES6_BACK(0xA2FD50);
                return finishChase();
            }

            // 0xA2FBF8
            Result step3AdjustRange()
            {
                R.u64(a0, R(s4));
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xA2FBFC);
                c->f[1] = std::bit_cast<float>(R.u32(s1));
                R.s32(v0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                g.write<float>(R.u32(v0) + 0x1454, c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                R.s32(v0, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xA2FC44);
                if (int32_t(R.u32(v0)) < 0) goto LA2FC60;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2FC58);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2FC7C;
            LA2FC60:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA2FC7C:
                PES6_CALL_NOP(0x1CD9E0, 0xA2FC7C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a0, half(travel));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xA2FC90);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 64);
                if (R(at) == 0) goto LA31298;
            LA2FCA8:
                R.u64(v1, byte(controlMode));
                {
                    const bool taken = R(v1) == 0;
                    delay(0xA2FCAC);
                    R.s32(v0, word(state58));
                    if (taken)
                        goto LA2FCD4;
                }
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.u64(at, R.s(v1) < 3);
                if (R(at) == 0) goto LA2FCD4;
                R.u64(a0, R(v0));
                R.s32(a1, 0x1D80);
                PES6_CALL(minSigned, 0xA2FCCC);
            LA2FCD4:
                R.u64(a1, R(v0));
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                R.u64(a3, 0);
                PES6_CALL(0xAAE520, 0xA2FCE0);
                R.u64(v0, byte(state50));
                if (R(v0) == 0) goto LA31370;
                R.u64(v1, byte(state4A));
                R.s32(v0, 1);
                if (R(v1) != R(v0)) return finishChase();
                delay(0xA2FD04);
                R.u64(a2, R(s5));
                goto LA31374;
            LA31298:
                R.u64(a0, half(travel));
                R.u64(a1, R(s3));
                PES6_CALL(coarseDistance, 0xA3129C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 64);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a0, half(travel));
                PES6_CALL(coarseDistance, 0xA312BC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 896);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.s32(a0, word(speed));
                R.u64(at, R.s(a0) < 0x1701);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(at, R.s(v0) < 3);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2FCA8);
                    goto LA2FCA8;
                }
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v0, 0x51EB0000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v0, R(v0) | 0x851F);
                R.s32(v1, R.u32(v1) << 5);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.u64(a1, half(travel));
                R.u64(t0, R(s0));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                R.s32(v0, int32_t(R.u32(v0)) >> 5);
                R.s32(a3, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xAF8870, 0xA31350);
                R.s32(v0, 0x590000);
                R.s32(v1, 4);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + state50, R.u32(v0));
                delay(0xA31368);
                setStep(R.u32(v1));
                PES6_BACK(0xA2FD50);
                return finishChase();
            LA31370:
                R.u64(a2, R(s5));
            LA31374:
                R.u64(a3, R(s0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s3));
                PES6_CALL(0xA334D0, 0xA3137C);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2FD50);
                    return finishChase();
                }
                g.write<uint8_t>(player + actionTicks, 0);
                R.s32(v0, 1);
                delay(0xA31394);
                setStep(R.u32(v0));
                PES6_BACK(0xA2FD50);
                return finishChase();
            }

            // 0xA2FD0C
            Result step4Turn()
            {
                R.u64(a1, half(travel));
                R.u64(t0, R(s2));
                R.u64(a0, R(s4));
                R.u64(a2, R(s3));
                R.s32(a3, 0x1900);
                PES6_CALL(0xAF8870, 0xA2FD1C);
                R.u64(a1, half(facing));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2FD28);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 49);
                if (R(at) != 0) goto LA3139C;
                R.s32(v0, word(ballRange));
                R.u64(at, R(v0) < 0x400);
                if (R(at) == 0) goto LA3139C;
                return finishChase();
            LA3139C:
                R.s32(v0, 1);
                delay(0xA313A0);
                setStep(R.u32(v0));
                PES6_BACK(0xA2FD50);
                return finishChase();
            }

            // 0xA2FD50
            Result finishChase()
            {
                R.u64(a0, R(s4));
                return testHeading();
            }

            // 0xA2FD54
            Result testHeading()
            {
                R.u64(a1, R(s3));
                PES6_CALL(0xA26180, 0xA2FD54);
                if (R(v0) == 0) return tryFirstTime();
                return restoreLink();
            }

            // 0xA313A8
            Result tryFirstTime()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAEA150, 0xA313A8);
                if (R(v0) != 0) return restoreLink();
                R.u64(a0, R(s4));
                PES6_CALL(0xB17570, 0xA313B8);
                if (R(v0) != 0) return restoreLink();
                R.u64(a1, R(s3));
                R.u64(a0, R(s4));
                PES6_CALL(0xA2C060, 0xA313CC);
                R.u64(a0, R(s4));
                PES6_CALL(0x96FAC0, 0xA313D4);
                R.u64(s0, R(v0) & 0xFF);
                R.s32(v0, 3);
                if (R(s0) == R(v0)) goto LA31408;
                R.s32(v0, 2);
                if (R(s0) == R(v0)) goto LA31408;
                if (R(s0) == 0) goto LA31408;
                delay(0xA31400);
                R.u64(v1, half(queuedAction));
                goto LA31540;
            LA31408:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1BBC));
                R.u64(v0, R.s(v0) < 2);
                if (R(v0) != 0) goto LA31528;
                R.u64(v1, half(queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0)) goto LA31528;
                R.s32(v0, ball());
                c->f[12] = g.read<float>(R.u32(v0) + 0x10);
                c->f[13] = g.read<float>(R.u32(v0) + 0x18);
                R.u64(a0, R(s4));
                PES6_CALL(0x970150, 0xA31438);
                if (R(v0) != 0) goto LA31564;
                R.u64(a2, byte(team));
                R.s32(a1, 0x590000);
                R.s32(v0, 0x51EB0000);
                R.u64(a0, byte(slot));
                R.s32(a1, R.u32(a1) + 0x2980);
                R.u64(v0, R(v0) | 0x851F);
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
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x8C));
                R.u64(v1, R(v1) << 56);
                R.u64(v1, R(v1) >> 58);
                R.s32(v1, R.u32(v1) + 148);
                R.s32(v1, R.u32(v1) << 8);
                R.s32(v1, 0 - R.u32(v1));
                multiply(v0, v1);
                R.s32(a0, R.u32(v1) >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, ball());
                R.s32(v1, int32_t(R.u32(v1)) >> 5);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x14);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA31528;
                R.s32(v0, 2);
                if (R(s0) != R(v0)) goto LA314FC;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0x96F870, 0xA314EC);
                delay(0xA314F4);
                R.u64(a1, R(v0) & 0xFF);
                goto LA3150C;
            LA314FC:
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(0x96F870, 0xA31500);
                R.u64(a1, R(v0) & 0xFF);
            LA3150C:
                if (R(a1) == 0) goto LA31528;
                R.u64(a0, R(s4));
                R.u64(a2, 0);
                R.s32(a3, 0x4000);
                R.u64(t0, 0);
                PES6_CALL(firstTime, 0xA31520);
            LA31528:
                R.u64(a0, R(s4));
                R.s32(a1, 23);
                PES6_CALL(testActionChange, 0xA3152C);
                if (R(v0) != 0) return restoreLink();
                R.u64(v1, half(queuedAction));
            LA31540:
                R.s32(v0, 255);
                if (R(v1) == R(v0)) goto LA31554;
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xA3154C);
            LA31554:
                R.u64(a0, R(s4));
                PES6_CALL(0xAA1110, 0xA31554);
                return restoreLink();
            LA31564:
                R.u64(v0, 0 | 0x8000);
                g.write<uint32_t>(player + commands, R.u32(v0));
                delay(0xA3156C);
                g.write<uint32_t>(player + newCommands, R.u32(v0));
                PES6_BACK(0xA31528);
                goto LA31528;
            }

            // 0xA31574
            Result restoreLink()
            {
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            }
        };

        Result chaseBall(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0xE0, 0xA0, 9, 2};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            ChaseBall action{{g, g.ctx(), {g.ctx()}, player}};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xA315A4);
        }

        struct SupportChase : Action
        {
            // 0xA2A4C0
            Result dispatch()
            {
                R.s32(v0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(a0)));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                {
                    const bool taken = R(v1) != R(v0);
                    delay(0xA2A500);
                    R.u64(s4, R(a0));
                    if (taken)
                        goto LA2A538;
                }
                R.u64(a1, half(ballBearing));
                R.u64(a0, half(facing));
                PES6_CALL(coarseDistance, 0xA2A50C);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LA2A538;
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(0xA9D880, 0xA2A528);
                delay(0xA2A530);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            LA2A538:
                PES6_CALL_NOP(0xA07A50, 0xA2A538);
                if (R(v0) != 0) goto LA2AC8C;
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0) goto LA2ACC4;
            LA2A554:
                R.u64(v0, half(step));
                if (R(v0) == 0) return scaleSkill();
                return checkSupportRole();
            LA2AC8C:
                R.u64(a0, R(s4));
                PES6_CALL(0x997E60, 0xA2AC8C);
                if (R(v0) == 0) goto LA2ACB0;
                R.s32(a0, 1);
                R.s32(v1, 48);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                delay(0xA2ACA8);
                setStep(R.u32(v1));
                goto LA2ACBC;
            LA2ACB0:
                R.s32(v1, 24);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                setStep(0);
            LA2ACBC:
                return restoreLink();
            LA2ACC4:
                R.u64(a0, R(s4));
                PES6_CALL(0x997EB0, 0xA2ACC4);
                if (R(v0) == 0)
                {
                    PES6_BACK(0xA2A554);
                    goto LA2A554;
                }
                R.s32(a0, 22);
                R.s32(v1, 0x590000);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26EC));
                delay(0xA2ACE4);
                g.write<uint8_t>(player + touchCounter, R.u32(v1));
                return restoreLink();
            }

            // 0xA2A560
            Result checkSupportRole()
            {
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LA2AD64;
                R.u64(v1, R(v0) & 0xFF);
                R.s32(v0, 255);
                if (R(v1) == R(v0)) goto LA2A594;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2A58C);
                R.u64(a0, c->hi);
                goto LA2A598;
            LA2A594:
                R.s32(a0, 1);
            LA2A598:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(s0, R.u32(v0) + R.u32(v1));
            LA2A5B0:
                R.u64(a0, byte(side));
                R.s32(a1, 23);
                R.u64(s2, 0);
                PES6_CALL(0xA0CC40, 0xA2A5B8);
                R.u64(v0, R.s(v0) < 3);
                if (R(v0) != 0) goto LA2A5D4;
                delay(0xA2A5CC);
                R.u64(s2, 1);
                goto LA2A614;
            LA2A5D4:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LA2A614;
                R.u64(v1, byte(team));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E67);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != 0) goto LA2A614;
                R.s32(v0, g.read<uint32_t>(R.u32(s0) + 0x114));
                R.u64(at, R(v0) < 320);
                if (R(at) == 0) goto LA2A614;
                R.u64(s2, 1);
            LA2A614:
                R.u64(v0, R(s2) & 0xFF);
                if (R(v0) != 0) goto LA2A758;
                R.u64(v0, byte(touchCounter));
                if (R(v0) != 0) goto LA2A758;
                R.u64(v1, byte(side));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1EFD);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != 0) goto LA2ADC0;
                R.u64(s2, 1);
            LA2A64C:
                R.u64(a1, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E50);
                R.u64(v0, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v0) == R(v1)) goto LA2A758;
                R.s32(v0, 255);
                if (R(v1) == R(v0)) goto LA2A690;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2A688);
                R.u64(v1, c->hi);
                goto LA2A694;
            LA2A690:
                R.s32(v1, 1);
            LA2A694:
                R.s32(v0, R.u32(v1) << 3);
                R.u64(a0, R(a1) & 0xFF);
                R.s32(v1, R.u32(v0) + R.u32(v1));
                R.s32(a1, 23);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(s1, R.u32(v0) + R.u32(v1));
                PES6_CALL(0xA0CC40, 0xA2A6B0);
                R.u64(at, R.s(v0) < 2);
                if (R(at) == 0) goto LA2A6D4;
                R.u64(v1, g.read<uint8_t>(R.u32(s1) + 0x16));
                R.s32(v0, 67);
                if (R(v1) != R(v0)) goto LA2A758;
            LA2A6D4:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E50);
                R.s32(v0, 23);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                divide(R.u32(v1), R.u32(v0));
                R.u64(v1, c->hi);
                R.s32(v0, 0x190000);
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(s4));
                R.s32(v1, g.read<uint32_t>(R.u32(v1) + 0x158));
                R.u64(v0, R(v1) < R(v0));
                if (R(v0) != 0) goto LA2ADFC;
                R.s32(v0, g.read<int16_t>(player + 0x14));
                c->f[1] = g.read<float>(R.u32(s1) + 0xE0);
                c->f[0] = g.read<float>(player + posX);
                c->f[2] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                c->f[0] = ps2::mul(c->f[0], c->f[2]);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2A758;
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x10);
                c->f[0] = ps2::mul(c->f[0], c->f[2]);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2ADFC;
            LA2A758:
                R.u64(v0, byte(0x10));
                R.u64(at, R.s(v0) < 17);
                if (R(at) == 0) goto LA2AE04;
                R.u64(v0, byte(0x1D5));
                if (R(v0) != 0) goto LA2AE04;
            LA2A774:
                R.u64(s1, byte(team));
                R.u64(a0, R(s4));
                PES6_CALL(0xA98F80, 0xA2A778);
                R.s32(a0, R.u32(s1) << 2);
                R.s32(v1, 0x590000);
                R.s32(a0, R.u32(a0) + R.u32(s1));
                R.s32(v1, R.u32(v1) + 0x2943);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(a0, R.u32(a0) + R.u32(s1));
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(v0) + R.u32(v1));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == 0) goto LA2A7B0;
                R.u64(s2, 0);
            LA2A7B0:
                if (R(s2) == 0) goto LA2A838;
                R.s32(a0, word(commands));
                R.s32(v1, 0x40000);
                R.u64(v1, R(a0) & R(v1));
                if (R(v1) == 0) goto LA2A818;
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E50);
                R.u64(a1, g.read<uint8_t>(player));
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(a1) != R(v1)) goto LA2A818;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) return trackIntercept();
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E67);
                R.s32(v1, R.u32(v1) + R.u32(s1));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) != 0) return trackIntercept();
            LA2A818:
                R.u64(a0, byte(0x1D5));
                R.s32(v1, 39);
                if (R(a0) != R(v1)) goto LA2AE0C;
            LA2A828:
                R.s32(v1, 7);
                g.write<uint8_t>(player + actionClass, R.u32(v1));
                delay(0xA2A830);
                setStep(0);
                return restoreLink();
            LA2A838:
                R.u64(v0, byte(touchCounter));
                if (R(v0) == 0) return trackIntercept();
                R.s32(v0, R.u32(v0) - 1);
                g.write<uint8_t>(player + touchCounter, R.u32(v0));
                return trackIntercept();
            LA2AD64:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.u64(a0, R(a0) ^ 0x1);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA2ADA0;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2AD98);
                R.u64(a0, c->hi);
                goto LA2ADA4;
            LA2ADA0:
                R.s32(a0, 1);
            LA2ADA4:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                delay(0xA2ADB8);
                R.s32(s0, R.u32(v0) + R.u32(v1));
                PES6_BACK(0xA2A5B0);
                goto LA2A5B0;
            LA2ADC0:
                R.u64(a0, g.read<uint8_t>(player));
                PES6_CALL(0x98ED30, 0xA2ADC0);
                R.u64(v1, R(v0) & 0xFF);
                R.s32(v0, 4);
                if (R(v1) != R(v0))
                {
                    PES6_BACK(0xA2A64C);
                    goto LA2A64C;
                }
                R.u64(v1, byte(side));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7968));
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2A64C);
                    goto LA2A64C;
                }
                delay(0xA2ADF4);
                R.u64(s2, 1);
                PES6_BACK(0xA2A64C);
                goto LA2A64C;
            LA2ADFC:
                delay(0xA2ADFC);
                R.u64(s2, 1);
                PES6_BACK(0xA2A758);
                goto LA2A758;
            LA2AE04:
                delay(0xA2AE04);
                R.u64(s2, 1);
                PES6_BACK(0xA2A774);
                goto LA2A774;
            LA2AE0C:
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2AE14);
                    c->f[3] = g.read<float>(player + velocityX);
                    if (taken)
                        goto LA2AE28;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2AE20);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2AE44;
            LA2AE28:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2AE44:
                c->f[1] = g.read<float>(player + posX);
                R.s32(v1, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                g.write<float>(player + targetX, c->f[0]);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2AE64);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2AE78;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2AE70);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2AE94;
            LA2AE78:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2AE94:
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                delay(0xA2AEA8);
                g.write<float>(player + targetZ, c->f[0]);
                PES6_BACK(0xA2A828);
                goto LA2A828;
            }

            // 0xA2A84C
            Result trackIntercept()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(setAttentionMode, 0xA2A850);
                R.s32(v0, 2);
                R.u64(a0, R(s4));
                g.write<uint8_t>(player + movementMode, R.u32(v0));
                R.s32(a1, -100);
                R.u64(s7, 0);
                PES6_CALL(0xA99360, 0xA2A868);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                {
                    const bool taken = R(v0) == 0;
                    delay(0xA2A878);
                    R.u64(s1, half(ballBearing));
                    if (taken)
                        goto LA2B8E8;
                }
                {
                    const bool taken = R(v0) == 0;
                    delay(0xA2A880);
                    g.write<uint8_t>(g.sp() + 0xB0, 0);
                    if (taken)
                        goto LA2A890;
                }
                delay(0xA2A888);
                R.u64(s2, 0);
                goto LA2A8DC;
            LA2A890:
                R.s32(v0, 0x590000);
                R.s32(v1, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2A89C);
                    c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                    if (taken)
                        goto LA2A8B0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2A8A8);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2A8CC;
            LA2A8B0:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA2A8CC:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2AEB0;
            LA2A8D8:
                R.u64(s2, 0);
            LA2A8DC:
                R.u64(a1, half(travel));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2A8E0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 64);
                if (R(v0) != 0) goto LA2A900;
                delay(0xA2A8F8);
                R.s32(s3, 0x1100);
                goto LA2A904;
            LA2A900:
                R.s32(s3, word(speed));
            LA2A904:
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xA2A908);
                if (R(v0) != 0) goto LA2A940;
                R.u64(a2, R(s3));
                R.u64(a3, R(s2));
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                R.s32(t0, 96);
                R.s32(t1, -256);
                PES6_CALL(findInterceptStep, 0xA2A92C);
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA15540, 0xA2A938);
            LA2A940:
                R.s32(v0, ball());
                c->f[21] = g.read<float>(R.u32(v0) + 0x1454);
                R.u64(s7, g.read<uint8_t>(R.u32(v0) + 0x68));
                c->f[20] = g.read<float>(R.u32(v0) + 0x145C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA96A00, 0xA2A950);
                R.u64(s8, R(v0));
                R.u64(a0, R(s4));
                PES6_CALL(0xA2E100, 0xA2A95C);
                if (R(v0) == 0) goto LA2AF18;
                R.u64(v0, byte(countdown));
                if (R(v0) != 0) goto LA2AF18;
                R.u64(a0, R(s4));
                PES6_CALL(0xA31D20, 0xA2A978);
                R.u64(v1, R(v0) & 0xFF);
                R.s32(v1, R.u32(v1) + 4);
                R.s32(v0, 0x590000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0) + 0x26D8);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA2AF18;
            LA2A9A4:
                R.s32(v0, 0x590000);
                R.s32(v1, 255);
                R.u64(a0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(a0) == R(v1)) goto LA2A9CC;
                R.s32(v0, 23);
                divide(R.u32(a0), R.u32(v0));
                delay(0xA2A9C4);
                R.u64(a0, c->hi);
                goto LA2A9D0;
            LA2A9CC:
                R.s32(a0, 1);
            LA2A9D0:
                R.s32(v1, R.u32(a0) << 3);
                R.s32(v0, 0x590000);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v0, R.u32(v0) - 0x1A50);
                R.s32(v1, R.u32(v1) << 6);
                R.s32(s5, R.u32(v0) + R.u32(v1));
                R.s32(v0, g.read<uint32_t>(R.u32(s5) + 0x124));
                if (int32_t(R.u32(v0)) < 0) goto LA2AA00;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2A9F8);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2AA1C;
            LA2AA00:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA2AA1C:
                PES6_CALL_NOP(0x1CD9E0, 0xA2AA1C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, 0x46D20000);
                R.u64(v1, R(v0) | 0x6400);
                R.s32(v0, 0x4F000000);
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, R.u32(a0) << 11);
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = g.fdiv(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA2AA78;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xA2AA70);
                R.u64(at, R(s2) < 0x400);
                goto LA2AA94;
            LA2AA78:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(s2, R(s2) | R(v0));
                R.u64(at, R(s2) < 0x400);
            LA2AA94:
                if (R(at) == 0) goto LA2AAA0;
                R.s32(s2, 0x400);
            LA2AAA0:
                R.u64(a0, R(s4));
                R.u64(a1, R(s5));
                R.s32(a2, 72);
                PES6_CALL(0xA2A010, 0xA2AAA8);
                R.u64(s3, R(v0));
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0xA327E0, 0xA2AAB8);
                R.s32(v1, g.read<uint32_t>(R.u32(s5) + 0x124));
                R.s32(at, 0x4000000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v1) < R(at));
                if (R(at) != 0) goto LA2AAE8;
                R.u64(at, R(s3) < R(v0));
                if (R(at) == 0) goto LA2AAE8;
                R.u64(s3, R(v0));
            LA2AAE8:
                R.u64(at, R(s2) < R(s3));
                {
                    const bool taken = R(at) == 0;
                    delay(0xA2AAEC);
                    g.write<uint32_t>(player + 0x90, R.u32(s3));
                    if (taken)
                        goto LA2AAF8;
                }
                R.u64(s2, R(s3));
            LA2AAF8:
                R.u64(a0, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.s32(a0, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA2AB30;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                delay(0xA2AB28);
                R.u64(a0, c->hi);
                goto LA2AB34;
            LA2AB30:
                R.s32(a0, 1);
            LA2AB34:
                R.s32(v0, R.u32(a0) << 3);
                R.s32(v1, 0x590000);
                R.s32(a0, R.u32(v0) + R.u32(a0));
                R.s32(v1, R.u32(v1) - 0x1A50);
                R.s32(a0, R.u32(a0) << 6);
                R.s32(v0, 0x590000);
                R.s32(s5, R.u32(v1) + R.u32(a0));
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                R.s32(v1, g.read<int16_t>(player + 0x14));
                c->f[15] = std::bit_cast<float>(0u);
                R.s32(a0, ball());
                R.s32(v0, 0xC6180000);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, R.u32(a1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[14] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(bearingBetween, 0xA2AB88);
                R.u64(s3, R(v0) & 0xFFFF);
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(v0, 0x590000);
                R.s32(a0, ball());
                R.u64(a1, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                c->f[15] = std::bit_cast<float>(0u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, 0xC6520000);
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.s32(v0, R.u32(a1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[12] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[13] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[14] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(bearingBetween, 0xA2ABD0);
                R.u64(s6, R(v0) & 0xFFFF);
                R.u64(a0, R(s3));
                R.u64(a1, R(s6));
                PES6_CALL(coarseDistance, 0xA2ABE0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 32);
                if (R(v0) != 0) goto LA2AF24;
                R.u64(s3, R(s6) & 0xFFFF);
            LA2ABFC:
                R.u64(a0, R(s5));
                PES6_CALL(0xAB4370, 0xA2ABFC);
                R.u64(v1, g.read<uint8_t>(g.sp() + 0xB0));
                R.u64(s6, R(v1));
                if (R(s6) != 0) goto LA2B890;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, R.u32(s7) + R.u32(v1));
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at) == 0) goto LA2B890;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                R.s32(v0, R.u32(s7) + R.u32(v0));
                R.u64(v0, R.s(v0) < R.s(s8));
                if (R(v0) != 0) goto LA2AF54;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                R.s32(v0, R.u32(s7) + R.u32(v0));
                R.u64(at, R.s(v0) < R.s(s8));
                if (R(at) == 0) goto LA2B890;
                R.u64(a0, R(s4));
                c->f[12] = FPU_MOV_S(c->f[21]);
                c->f[13] = FPU_MOV_S(c->f[20]);
                PES6_CALL(angleTo, 0xA2AC64);
                R.u64(a0, half(travel));
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(a1, R.s(v0) < 33);
                PES6_CALL(coarseDistance, 0xA2AC74);
                if (R(v0) == 0) goto LA2B890;
                delay(0xA2AC84);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[21]));
                goto LA2AF58;
            LA2AEB0:
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                R.u64(a1, half(travel));
                PES6_CALL(coarseDistance, 0xA2AEB8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2A8D8);
                    goto LA2A8D8;
                }
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1101);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2A8D8);
                    goto LA2A8D8;
                }
                R.u64(a0, half(travel));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xA2AEE4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2A8D8);
                    goto LA2A8D8;
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x2001);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2A8D8);
                    goto LA2A8D8;
                }
                delay(0xA2AF10);
                R.s32(s2, 1);
                PES6_BACK(0xA2A8DC);
                goto LA2A8DC;
            LA2AF18:
                R.u64(v0, 1);
                delay(0xA2AF1C);
                g.write<uint8_t>(g.sp() + 0xB0, R.u32(v0));
                PES6_BACK(0xA2A9A4);
                goto LA2A9A4;
            LA2AF24:
                R.u64(v0, g.read<uint8_t>(R.u32(s5)));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s0));
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x128));
                R.u64(a0, g.read<uint16_t>(R.u32(s0) + 0x10C));
                PES6_CALL(coarseDistance, 0xA2AF34);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 40);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2ABFC);
                    goto LA2ABFC;
                }
                delay(0xA2AF4C);
                R.u64(s3, R(s6) & 0xFFFF);
                PES6_BACK(0xA2ABFC);
                goto LA2ABFC;
            LA2AF54:
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[21]));
            LA2AF58:
                R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[20]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0xA9B980, 0xA2AF64);
                R.s32(at, 0x900000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R.s(v0) < R.s(at));
                if (R(at) == 0) goto LA2AFC0;
                R.s32(v0, 0x30000);
                R.u64(a0, R(s4));
                R.s32(a1, 16);
                R.u64(a2, R(v0) | 0x1000);
                PES6_CALL(0xA1C2A0, 0xA2AF8C);
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0) != 0) goto LA2AFC0;
                R.s32(v0, 10);
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + queuedAction, R.u32(v0));
                PES6_CALL(startKick, 0xA2AFA8);
                if (R(v0) != 0) return restoreLink();
                R.s32(v0, 255);
                g.write<uint16_t>(player + queuedAction, R.u32(v0));
            LA2AFC0:
                c->f[1] = std::bit_cast<float>(R.u32(s3));
                R.s32(v0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.u64(a0, R(s4));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(a1, R(s3));
                R.u64(a2, R(s2));
                g.write<float>(R.u32(v0) + 0x1454, c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                PES6_CALL(0x9B33A0, 0xA2AFE8);
                if (int32_t(R.u32(v0)) < 0) goto LA2B004;
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2AFFC);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B020;
            LA2B004:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[12] = ps2::add(c->f[12], c->f[12]);
            LA2B020:
                PES6_CALL_NOP(0x1CD9E0, 0xA2B020);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0xA29E40, 0xA2B030);
                if (R(v0) == 0) goto LA2B064;
                R.s32(v0, ball());
                c->f[1] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[0] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                goto LA2B0B0;
            LA2B064:
                if (R(s6) != 0) goto LA2B0B0;
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x5C));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xA2B074);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 112);
                if (R(v0) != 0) goto LA2B0B0;
                R.u64(a0, R(s4));
                PES6_CALL(0xA16CD0, 0xA2B08C);
                if (R(v0) == 0) goto LA2B0B0;
                R.s32(a0, 15);
                R.s32(v1, 4);
                g.write<uint8_t>(player + actionClass, R.u32(a0));
                delay(0xA2B0A8);
                setStep(R.u32(v1));
                return restoreLink();
            LA2B0B0:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) != 0) goto LA2B1EC;
                R.u64(v1, byte(team));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E67);
                R.s32(a2, 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != R(a2)) goto LA2B1EC;
                R.s32(a0, ball());
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x84));
                if (R(v0) != R(a2)) goto LA2B1EC;
                R.u64(a1, byte(side));
                R.s32(v1, 0x590000);
                R.s32(v1, R.u32(v1) + 0x1E4F);
                R.s32(v0, 255);
                R.s32(a1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.u64(v1, g.read<uint8_t>(R.u32(v1)));
                if (R(v1) == R(v0)) goto LA2B120;
                R.s32(v0, 23);
                divide(R.u32(v1), R.u32(v0));
                R.u64(a2, c->hi);
            LA2B120:
                R.s32(v0, R.u32(a2) << 3);
                R.s32(v1, 0x590000);
                R.s32(v0, R.u32(v0) + R.u32(a2));
                R.s32(a1, 0x590000);
                R.s32(a2, R.u32(v0) << 6);
                R.s32(a1, R.u32(a1) - 0x1A50);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2B144);
                    R.s32(a1, R.u32(a1) + R.u32(a2));
                    if (taken)
                        goto LA2B158;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2B150);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B174;
            LA2B158:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA2B174:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2B1EC;
                if (R(s4) == R(a1)) goto LA2B1EC;
                R.s32(v0, g.read<uint32_t>(R.u32(a1) + 0x110));
                R.s32(v1, word(ballDistance));
                R.u64(at, R(v0) < R(v1));
                if (R(at) == 0) goto LA2B1EC;
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(v0, 0xC6520000);
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[13] = std::bit_cast<float>(0u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[12] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(0x9B3440, 0xA2B1BC);
                R.u64(a0, R(s1));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xA2B1C8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 113);
                if (R(at) == 0) goto LA2B1EC;
                R.u64(a0, R(s4));
                R.s32(a1, 2);
                PES6_CALL(0x9973F0, 0xA2B1E4);
            LA2B1EC:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LA2B220;
                R.u64(v1, byte(team));
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1E67);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) != 0) goto LA2B220;
                R.s32(s3, word(approachX));
                R.s32(s2, word(aimZOrBearing));
            LA2B220:
                c->f[1] = std::bit_cast<float>(R.u32(s3));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(0xA997C0, 0xA2B234);
                c->f[1] = std::bit_cast<float>(R.u32(s3));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(angleTo, 0xA2B250);
                g.write<uint32_t>(player + approachX, R.u32(s3));
                R.u64(s5, R(v0) & 0xFFFF);
                g.write<uint32_t>(player + aimZOrBearing, R.u32(s2));
                R.s32(v0, 3);
                return selectStep();
            LA2B890:
                R.u64(a0, R(s3));
                R.u64(a1, R(s2));
                PES6_CALL(0xBBB990, 0xA2B894);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s3));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(s2));
                PES6_CALL(0xBBB9C0, 0xA2B8BC);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                PES6_BACK(0xA2AFC0);
                goto LA2AFC0;
            LA2B8E8:
                R.u64(a0, R(s4));
                PES6_CALL(0xA14020, 0xA2B8E8);
                R.u64(s5, R(v0) ^ 0);
                R.s32(v1, 1);
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x84));
                {
                    const bool taken = R(a0) == R(v1);
                    delay(0xA2B900);
                    R.u64(s5, R(s5) < 1);
                    if (taken)
                        goto LA2BCC0;
                }
                R.s32(v1, 0x590000);
                R.s32(a0, ball());
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v1) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
            LA2B934:
                R.u64(s6, R(s5) & 0xFF);
            LA2B938:
                if (R(s6) != 0) goto LA2BAE0;
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) == 0) goto LA2B958;
                delay(0xA2B950);
                R.u64(s5, 0);
                goto LA2B9A8;
            LA2B958:
                R.s32(v1, 0x590000);
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2B968);
                    R.u64(s5, half(ballBearing));
                    if (taken)
                        goto LA2B97C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2B974);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B998;
            LA2B97C:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA2B998:
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2BD30;
            LA2B9A4:
                R.u64(s5, 0);
            LA2B9A8:
                R.u64(a1, half(travel));
                R.u64(a0, half(ballBearing));
                PES6_CALL(coarseDistance, 0xA2B9AC);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 64);
                if (R(v0) != 0) goto LA2B9CC;
                delay(0xA2B9C4);
                R.s32(s8, 0x1100);
                goto LA2B9D0;
            LA2B9CC:
                R.s32(s8, word(speed));
            LA2B9D0:
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA14EC0, 0xA2B9D4);
                if (R(v0) != 0) goto LA2BA0C;
                R.u64(a2, R(s8));
                R.u64(a3, R(s5));
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                R.s32(t0, 96);
                R.s32(t1, -256);
                PES6_CALL(findInterceptStep, 0xA2B9F8);
                R.u64(a0, R(s4));
                R.u64(a1, R(s4));
                PES6_CALL(0xA15540, 0xA2BA04);
            LA2BA0C:
                R.s32(v0, ball());
                R.u64(s5, g.read<uint8_t>(R.u32(v0) + 0x68));
                R.u64(a0, R(s4));
                PES6_CALL(0xA96A00, 0xA2BA14);
                R.u64(at, R.s(s5) < R.s(v0));
                if (R(at) == 0) goto LA2BAE0;
                R.s32(v0, ball());
                c->f[0] = g.read<float>(player + posZ);
                c->f[2] = g.read<float>(R.u32(v0) + 0x1454);
                c->f[1] = g.read<float>(R.u32(v0) + 0x145C);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                c->f[2] = std::bit_cast<float>(ps2::truncToInt(c->f[2]));
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[2]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[1]));
                {
                    const bool taken = int32_t(R.u32(a0)) <= 0;
                    delay(0xA2BA50);
                    R.s32(s7, 1);
                    if (taken)
                        goto LA2BA60;
                }
                delay(0xA2BA58);
                R.u64(v1, R(a0));
                goto LA2BA64;
            LA2BA60:
                R.s32(v1, 0 - R.u32(a0));
            LA2BA64:
                if (int32_t(R.u32(s2)) <= 0) goto LA2BA74;
                delay(0xA2BA6C);
                R.u64(v0, R(s2));
                goto LA2BA78;
            LA2BA74:
                R.s32(v0, 0 - R.u32(s2));
            LA2BA78:
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at) == 0) goto LA2BAD8;
                R.s32(v1, word(ballRange));
                R.s32(v0, g.read<uint32_t>(R.u32(s0) + 0x114));
                R.u64(at, R(v0) < R(v1));
                if (R(at) == 0) goto LA2BAD8;
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(v0, 0x43800000);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = std::bit_cast<float>(0u);
                c->f[3] = g.read<float>(player + posX);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[2] = g.read<float>(R.u32(s0) + 0xE0);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::mul(c->f[3], c->f[0]);
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[0]));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2BAD8;
                R.u64(s2, R(a0));
            LA2BAD8:
                g.write<uint32_t>(player + approachX, R.u32(s3));
                g.write<uint32_t>(player + aimZOrBearing, R.u32(s2));
            LA2BAE0:
                if (R(s7) != 0)
                {
                    PES6_BACK(0xA2AFC0);
                    goto LA2AFC0;
                }
                c->f[1] = std::bit_cast<float>(R.u32(s3));
                R.s32(v0, 0xC6520000);
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.s32(v1, g.read<int16_t>(player + 0x14));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.u64(v0, R(v0) | 0x6400);
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[15] = std::bit_cast<float>(0u);
                c->f[14] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(bearingBetween, 0xA2BB18);
                R.u64(s5, R(v0) & 0xFFFF);
                R.s32(v0, g.read<int16_t>(player + 0x14));
                multiply(v0, s3, v1);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, 0xC6100000);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2BC1C;
                {
                    const bool taken = int32_t(R.u32(s2)) <= 0;
                    delay(0xA2BB50);
                    R.s32(s0, 768);
                    if (taken)
                        goto LA2BB60;
                }
                delay(0xA2BB58);
                R.u64(v0, R(s2));
                goto LA2BB64;
            LA2BB60:
                R.s32(v0, 0 - R.u32(s2));
            LA2BB64:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x45A10000);
                R.u64(v0, R(v0) | 0x4000);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) goto LA2BC20;
                if (int32_t(R.u32(s2)) <= 0) goto LA2BB9C;
                delay(0xA2BB94);
                R.u64(v0, R(s2));
                goto LA2BBA0;
            LA2BB9C:
                R.s32(v0, 0 - R.u32(s2));
            LA2BBA0:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, 0x40000000);
                R.s32(v1, 0x44400000);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x46080000);
                R.u64(a1, R(v0) | 0x6400);
                R.s32(v0, 0x4F000000);
                c->f[1] = std::bit_cast<float>(R.u32(a1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[1] = ps2::sub(c->f[1], c->f[2]);
                c->f[2] = g.fdiv(c->f[1], c->f[0]);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::add(c->f[1], c->f[2]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if ((c->fcr31 & 0x800000)) goto LA2BBFC;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                goto LA2BC14;
            LA2BBFC:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(s0, R(s0) | R(v0));
            LA2BC14:
                delay(0xA2BC14);
                R.u64(a0, R(s5));
                goto LA2BC24;
            LA2BC1C:
                R.s32(s0, 0x800);
            LA2BC20:
                R.u64(a0, R(s5));
            LA2BC24:
                R.u64(a1, R(s0));
                PES6_CALL(0xBBB990, 0xA2BC24);
                R.u64(a1, R(s0));
                R.s32(s3, R.u32(s3) + R.u32(v0));
                R.u64(a0, R(s5));
                PES6_CALL(0xBBB9C0, 0xA2BC34);
                R.u64(a1, half(0x2A));
                R.u64(a0, R(s5));
                R.s32(s2, R.u32(s2) + R.u32(v0));
                PES6_CALL(coarseDistance, 0xA2BC44);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2AFC0);
                    goto LA2AFC0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[1] = g.read<float>(player + posZ);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0) goto LA2BC88;
                delay(0xA2BC80);
                R.u64(at, R.s(v0) < 513);
                goto LA2BC90;
            LA2BC88:
                R.s32(v0, 0 - R.u32(v0));
                R.u64(at, R.s(v0) < 513);
            LA2BC90:
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2AFC0);
                    goto LA2AFC0;
                }
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2BCB8;
                delay(0xA2BCB0);
                R.s32(s2, R.u32(s2) - 512);
                PES6_BACK(0xA2AFC0);
                goto LA2AFC0;
            LA2BCB8:
                delay(0xA2BCB8);
                R.s32(s2, R.u32(s2) + 512);
                PES6_BACK(0xA2AFC0);
                goto LA2AFC0;
            LA2BCC0:
                PES6_CALL_NOP(0xAB4460, 0xA2BCC0);
                R.u64(at, R.s(v0) < 2);
                if (R(at) != 0) goto LA2BCFC;
                R.s32(v0, ball());
                R.s32(v1, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v1) < 0x2001);
                if (R(at) != 0) goto LA2BCFC;
                R.s32(a0, 0x590000);
                R.s32(v1, 0x590000);
                R.s32(s2, g.read<uint32_t>(R.u32(v1) + 0x1F20));
                delay(0xA2BCF4);
                R.s32(s3, g.read<uint32_t>(R.u32(a0) + 0x1F1C));
                PES6_BACK(0xA2B934);
                goto LA2B934;
            LA2BCFC:
                R.s32(v1, 0x590000);
                R.s32(v0, ball());
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E4));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v1, R.u32(v1) + R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v1) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xA2BD28);
                R.u64(s6, R(s5) & 0xFF);
                PES6_BACK(0xA2B938);
                goto LA2B938;
            LA2BD30:
                R.u64(a1, half(travel));
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x58));
                PES6_CALL(coarseDistance, 0xA2BD34);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2B9A4);
                    goto LA2B9A4;
                }
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x1101);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2B9A4);
                    goto LA2B9A4;
                }
                R.u64(a0, half(travel));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xA2BD60);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 96);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2B9A4);
                    goto LA2B9A4;
                }
                R.s32(v0, ball());
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x50));
                R.u64(at, R.s(v0) < 0x2001);
                if (R(at) != 0)
                {
                    PES6_BACK(0xA2B9A4);
                    goto LA2B9A4;
                }
                delay(0xA2BD8C);
                R.s32(s5, 1);
                PES6_BACK(0xA2B9A8);
                goto LA2B9A8;
            }

            // 0xA2ACEC
            Result scaleSkill()
            {
                R.u64(a2, byte(team));
                R.s32(a0, 0x590000);
                R.u64(v1, byte(slot));
                R.s32(a0, R.u32(a0) + 0x2980);
                R.s32(a1, 20);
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
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x6B));
                R.u64(a0, R(v0) & 0x7F);
                PES6_CALL(scaleAttribute, 0xA2AD34);
                R.s32(v1, 0x590000);
                R.u64(a0, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.s32(v1, R.u32(a0) << 2);
                R.s32(a0, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a0) << 2);
                R.s32(v1, R.u32(a0) + R.u32(v1));
                R.s32(v1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                delay(0xA2AD5C);
                g.write<uint32_t>(player + 0x98, R.u32(v0));
                PES6_BACK(0xA2A560);
                return checkSupportRole();
            }

            // 0xA2B268
            Result selectStep()
            {
                R.u64(v1, half(step));
                if (R(v1) == R(v0)) return step3AdjustRange();
                R.s32(v0, 2);
                if (R(v1) == R(v0)) return step2Challenge();
                R.s32(v0, 1);
                if (R(v1) == R(v0)) return step1CloseIn();
                return beginSupport();
            }

            // 0xA2B28C
            Result beginSupport()
            {
                g.write<uint8_t>(player + 0x46, 0);
                R.s32(v0, 255);
                g.write<uint16_t>(player + queuedAction, R.u32(v0));
                g.write<uint8_t>(player + 0x48, 0);
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2B2A4);
                    c->f[3] = g.read<float>(player + velocityX);
                    if (taken)
                        goto LA2B2B8;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2B2B0);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B2D4;
            LA2B2B8:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2B2D4:
                c->f[1] = g.read<float>(player + posX);
                R.s32(v0, 0x590000);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + approachX, R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26FC));
                {
                    const bool taken = int32_t(R.u32(v0)) < 0;
                    delay(0xA2B300);
                    c->f[3] = g.read<float>(player + velocityZ);
                    if (taken)
                        goto LA2B314;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                delay(0xA2B30C);
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B330;
            LA2B314:
                R.s32(v1, R.u32(v0) >> 1);
                R.u64(v0, R(v0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[2] = ps2::add(c->f[2], c->f[2]);
            LA2B330:
                c->f[1] = g.read<float>(player + posZ);
                R.s32(v0, 1);
                c->f[0] = std::bit_cast<float>(0u);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(player + aimZOrBearing, R.u32(v1));
                g.write<uint32_t>(player + 0xA4, 0);
                g.write<uint8_t>(player + actionTicks, 0);
                g.write<uint8_t>(player + touchCounter, 0);
                g.write<uint16_t>(player + desiredFacing, 0);
                setStep(R.u32(v0));
                return step1CloseIn();
            }

            // 0xA2B36C
            Result step1CloseIn()
            {
                R.u64(v0, byte(0x3E));
                if (R(v0) == 0) goto LA2BD94;
            LA2B378:
                R.u64(a0, R(s4));
                PES6_CALL(0xA2D770, 0xA2B378);
                R.u64(s6, R(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                R.u64(a2, R(s6));
                PES6_CALL(0xA0FC40, 0xA2B38C);
                if (R(v0) != 0) goto LA2BDE0;
                R.u64(v0, byte(controlMode));
                if (R(v0) == 0) goto LA2B3C4;
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.u64(a2, R(s5));
                R.u64(a3, R(s0));
                PES6_CALL(0xA334D0, 0xA2B3B4);
                if (R(v0) == 0) goto LA2B494;
            LA2B3C4:
                R.u64(a0, half(travel));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xA2B3C8);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 33);
                if (R(at) == 0) goto LA2B494;
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x5C));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xA2B3E8);
                R.u64(v1, byte(side));
                R.u64(a0, R(v0) & 0xFFFF);
                R.s32(v0, 0x590000);
                R.s32(v0, R.u32(v0) + 0x1EFD);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a2, g.read<uint8_t>(R.u32(v0)));
                {
                    const bool taken = R(a2) != 0;
                    delay(0xA2B408);
                    R.u64(a1, 1);
                    if (taken)
                        goto LA2B428;
                }
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7968));
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0)));
                if (R(v0) == 0) goto LA2B42C;
            LA2B428:
                R.u64(a1, 0);
            LA2B42C:
                R.u64(a0, R(a0) & 0xFFFF);
                R.u64(a1, R(a1) & 0xFF);
                R.s32(v1, R.u32(a0) << 2);
                multiply(v1, a1, v0);
                R.s32(v0, R.u32(v0) + 768);
                R.u64(at, R(v0) < R(s0));
                if (R(at) == 0) goto LA2B494;
                R.u64(at, R.s(a0) < 97);
                if (R(at) == 0) goto LA2B494;
                R.s32(v0, R.u32(v1) + 0x400);
                R.u64(at, R(s0) < R(v0));
                if (R(at) == 0) goto LA2BDFC;
                if (R(a1) == 0) goto LA2BDFC;
                R.u64(at, R.s(a0) < 33);
                if (R(at) != 0) goto LA2BDFC;
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LA2B494;
                if (R(a2) != 0) goto LA2BDFC;
            LA2B494:
                R.u64(v1, half(step));
                R.s32(v0, 1);
                if (R(v1) == R(v0)) goto LA2BE08;
                R.s32(v1, word(info));
                R.s32(v0, 17);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0)) goto LA2BF30;
                R.s32(v0, 190);
                if (R(v1) == R(v0)) goto LA2BF30;
                goto LA2BE08;
            LA2BD94:
                R.s32(v0, 0x590000);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                g.write<uint8_t>(player + 0x3E, R.u32(v0));
                R.s32(v0, ball());
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + 0x5C));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xA2BDA8);
                R.u64(a2, R(v0) & 0xFFFF);
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                PES6_CALL(0xA24F00, 0xA2BDB8);
                if (R(v0) == 0) goto LA2BDD4;
                R.s32(v0, 4);
                delay(0xA2BDCC);
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
                PES6_BACK(0xA2B378);
                goto LA2B378;
            LA2BDD4:
                R.s32(v0, 1);
                delay(0xA2BDD8);
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
                PES6_BACK(0xA2B378);
                goto LA2B378;
            LA2BDE0:
                R.s32(v0, 0x590000);
                R.s32(v1, 2);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                g.write<uint32_t>(player + 0xA8, R.u32(s6));
                delay(0xA2BDF4);
                setStep(R.u32(v1));
                PES6_BACK(0xA2B7B0);
                return finishSupport();
            LA2BDFC:
                R.s32(v0, 3);
                delay(0xA2BE00);
                setStep(R.u32(v0));
                PES6_BACK(0xA2B494);
                goto LA2B494;
            LA2BE08:
                if (int32_t(R.u32(s0)) < 0) goto LA2BE1C;
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                delay(0xA2BE14);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2BE38;
            LA2BE1C:
                R.s32(v1, R.u32(s0) >> 1);
                R.u64(v0, R(s0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA2BE38:
                R.s32(v0, 0x590000);
                R.u64(a0, R(s4));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1BEC);
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(s5));
                PES6_CALL(tryContestedApproach, 0xA2BE50);
                if (R(v0) != 0)
                {
                    PES6_BACK(0xA2B7B0);
                    return finishSupport();
                }
                R.u64(v1, half(0x3A));
                R.s32(v0, 4);
                if (R(v1) != R(v0)) goto LA2BED0;
                if (int32_t(R.u32(s0)) < 0) goto LA2BE84;
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                delay(0xA2BE7C);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2BEA0;
            LA2BE84:
                R.s32(v1, R.u32(s0) >> 1);
                R.u64(v0, R(s0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA2BEA0:
                R.s32(v0, 0x590000);
                R.u64(a1, R(s5));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1BEC);
                R.u64(t0, R(s0));
                R.u64(a0, R(s4));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a2, R(s1));
                PES6_CALL(0xAA8B90, 0xA2BEC0);
                delay(0xA2BEC8);
                R.u64(a1, R(s1));
                PES6_BACK(0xA2B7B4);
                return testHeading();
            LA2BED0:
                if (int32_t(R.u32(s0)) < 0) goto LA2BEE4;
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                delay(0xA2BEDC);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2BF00;
            LA2BEE4:
                R.s32(v1, R.u32(s0) >> 1);
                R.u64(v0, R(s0) & 0x1);
                R.u64(v1, R(v1) | R(v0));
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            LA2BF00:
                R.s32(v0, 0x590000);
                R.u64(a1, R(s5));
                c->f[0] = g.read<float>(R.u32(v0) + 0x1BEC);
                R.u64(t0, R(s0));
                R.u64(a0, R(s4));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a3, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a2, R(s1));
                PES6_CALL(0xAFAF60, 0xA2BF20);
                PES6_BACK(0xA2B7B0);
                return finishSupport();
            LA2BF30:
                c->f[1] = std::bit_cast<float>(R.u32(s3));
                R.s32(v0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                g.write<float>(R.u32(v0) + 0x1454, c->f[1]);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, ball());
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                R.u64(v1, byte(controlMode));
                {
                    const bool taken = R(v1) == 0;
                    delay(0xA2BF58);
                    R.s32(v0, word(state58));
                    if (taken)
                        goto LA2BF80;
                }
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.u64(at, R.s(v1) < 3);
                if (R(at) == 0) goto LA2BF80;
                R.u64(a0, R(v0));
                R.s32(a1, 0x1D80);
                PES6_CALL(minSigned, 0xA2BF78);
            LA2BF80:
                R.u64(a1, R(v0));
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                R.u64(a3, 0);
                PES6_CALL(0xAAE520, 0xA2BF8C);
                PES6_BACK(0xA2B7B0);
                return finishSupport();
            }

            // 0xA2B4CC
            Result step2Challenge()
            {
                R.u64(v0, byte(actionTicks));
                if (R(v0) != 0) goto LA2BF9C;
            LA2B4D8:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(0xA99F00, 0xA2B4DC);
                if (R(v0) != 0) goto LA2B524;
                R.u64(a0, R(s4));
                PES6_CALL(0xA07C00, 0xA2B4EC);
                if (R(v0) == 0) goto LA2B51C;
                R.s32(a0, word(info));
                R.s32(a1, 302);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(a1)) goto LA2B51C;
                R.u64(a2, 0);
                R.s32(a3, 2);
                PES6_CALL(0x2075B0, 0xA2B514);
            LA2B51C:
                delay(0xA2B51C);
                R.u64(v0, 0);
                goto LA2B554;
            LA2B524:
                R.u64(a0, R(s4));
                R.u64(a1, R(s1));
                R.u64(a2, 0);
                PES6_CALL(0xA11DD0, 0xA2B52C);
                if (R(v0) != 0) goto LA2BFBC;
                R.s32(a0, word(info));
                R.s32(a1, 302);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) != R(a1)) goto LA2BFA8;
                R.u64(v0, 1);
            LA2B554:
                R.u64(v0, R(v0) & 0xFF);
                if (R(v0) != 0) goto LA2B570;
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 0x400);
                if (R(at) == 0) return finishSupport();
            LA2B570:
                R.u64(v0, byte(actionTicks));
                if (R(v0) != 0) return finishSupport();
                R.s32(v1, word(0xA8));
                R.u64(v0, byte(0x60));
                R.s32(v1, R.u32(v1) + 64);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.u64(at, R(v0) < R(s0));
                if (R(at) == 0) return finishSupport();
                if (R(s6) != 0) return finishSupport();
                R.s32(v0, 1);
                delay(0xA2B5A4);
                setStep(R.u32(v0));
                return finishSupport();
            LA2BF9C:
                R.s32(v0, R.u32(v0) - 1);
                delay(0xA2BFA0);
                g.write<uint8_t>(player + actionTicks, R.u32(v0));
                PES6_BACK(0xA2B4D8);
                goto LA2B4D8;
            LA2BFA8:
                R.u64(a2, 0);
                R.s32(a3, 6);
                PES6_CALL(0x2075B0, 0xA2BFAC);
                delay(0xA2BFB4);
                R.u64(v0, 1);
                PES6_BACK(0xA2B554);
                goto LA2B554;
            LA2BFBC:
                delay(0xA2BFBC);
                R.u64(v0, 0);
                PES6_BACK(0xA2B554);
                goto LA2B554;
            }

            // 0xA2B5AC
            Result step3AdjustRange()
            {
                R.u64(a0, R(s4));
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0xA2B5B0);
                c->f[0] = std::bit_cast<float>(R.u32(s3));
                R.s32(v0, ball());
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(v0) + 0x1454, c->f[0]);
                R.u64(v0, byte(0x3E));
                if (R(v0) != 0) goto LA2B700;
                R.s32(v1, 16);
                R.s32(v0, 0x590000);
                g.write<uint8_t>(player + 0x3E, R.u32(v1));
                g.write<uint16_t>(player + 0x3A, 0);
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0) == 0) goto LA2B700;
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                c->f[0] = g.read<float>(player + posZ);
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[1] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0) goto LA2B62C;
                delay(0xA2B624);
                R.u64(at, R.s(v0) < 768);
                goto LA2B634;
            LA2B62C:
                R.s32(v0, 0 - R.u32(v0));
                R.u64(at, R.s(v0) < 768);
            LA2B634:
                if (R(at) == 0) goto LA2B700;
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0) goto LA2B668;
                delay(0xA2B660);
                R.u64(at, R.s(v0) < 768);
                goto LA2B670;
            LA2B668:
                R.s32(v0, 0 - R.u32(v0));
                R.u64(at, R.s(v0) < 768);
            LA2B670:
                if (R(at) == 0) goto LA2B700;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0) goto LA2B694;
                goto LA2B698;
            LA2B694:
                R.s32(v0, 0 - R.u32(v0));
            LA2B698:
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x45F00000);
                R.u64(v0, R(v0) | 0xC800);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000)) goto LA2B700;
                R.u64(a0, half(0x2A));
                R.u64(a1, R(s5));
                PES6_CALL(coarseDistance, 0xA2B6C4);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 80);
                if (R(v0) != 0) goto LA2B700;
                R.u64(a1, R(s5));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xA2B6E0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 41);
                if (R(at) == 0) goto LA2B700;
                R.s32(v0, 128);
                g.write<uint16_t>(player + 0x3A, R.u32(v0));
            LA2B700:
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.s32(v0, ball());
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                g.write<float>(R.u32(v0) + 0x145C, c->f[0]);
                R.u64(v1, byte(controlMode));
                {
                    const bool taken = R(v1) == 0;
                    delay(0xA2B714);
                    R.s32(v0, word(state58));
                    if (taken)
                        goto LA2B73C;
                }
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1BBC));
                R.u64(at, R.s(v1) < 3);
                if (R(at) == 0) goto LA2B73C;
                R.u64(a0, R(v0));
                R.s32(a1, 0x1D80);
                PES6_CALL(minSigned, 0xA2B734);
            LA2B73C:
                R.u64(a1, R(v0));
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                R.u64(a3, 0);
                PES6_CALL(0xAAE520, 0xA2B748);
                R.u64(v0, R(s0) < 512);
                {
                    const bool taken = R(v0) != 0;
                    delay(0xA2B754);
                    R.u64(s2, 0);
                    if (taken)
                        goto LA2BFC4;
                }
                R.u64(at, R(s0) < 0x400);
                if (R(at) == 0) goto LA2B78C;
                R.s32(v0, ball());
                R.u64(a0, g.read<uint16_t>(R.u32(v0) + 0x5C));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xA2B770);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(v0, R.s(v0) < 104);
                if (R(v0) != 0) goto LA2BFCC;
            LA2B788:
                R.u64(s2, 1);
            LA2B78C:
                if (R(s2) == 0) return finishSupport();
                g.write<uint16_t>(player + 0x3A, 0);
                R.s32(v1, 1);
                g.write<uint8_t>(player + 0x3E, 0);
                R.s32(v0, 0x590000);
                setStep(R.u32(v1));
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                return finishSupport();
            LA2BFC4:
                delay(0xA2BFC4);
                R.u64(s2, 1);
                PES6_BACK(0xA2B78C);
                goto LA2B78C;
            LA2BFCC:
                R.u64(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xA2BFD0);
                R.u64(v0, R(v0) & 0xFFFF);
                R.u64(at, R.s(v0) < 88);
                if (R(at) == 0)
                {
                    PES6_BACK(0xA2B788);
                    goto LA2B788;
                }
                R.s32(v1, g.read<int16_t>(player + 0x14));
                R.s32(v0, 0x464E0000);
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[2] = std::bit_cast<float>(R.u32(v1));
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[2]));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000))
                {
                    PES6_BACK(0xA2B78C);
                    goto LA2B78C;
                }
                delay(0xA2C018);
                R.u64(s2, 1);
                PES6_BACK(0xA2B78C);
                goto LA2B78C;
            }

            // 0xA2B7B0
            Result finishSupport()
            {
                R.u64(a1, R(s1));
                return testHeading();
            }

            // 0xA2B7B4
            Result testHeading()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xA26180, 0xA2B7B4);
                if (R(v0) != 0) return restoreLink();
                R.s32(v1, 0x590000);
                R.s32(a0, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x26E8));
                {
                    const bool taken = int32_t(R.u32(v1)) < 0;
                    delay(0xA2B7D0);
                    c->f[1] = g.read<float>(R.u32(a0) + 0x26D8);
                    if (taken)
                        goto LA2B7E4;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                delay(0xA2B7DC);
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto LA2B800;
            LA2B7E4:
                R.s32(a0, R.u32(v1) >> 1);
                R.u64(v1, R(v1) & 0x1);
                R.u64(a0, R(a0) | R(v1));
                c->f[0] = std::bit_cast<float>(R.u32(a0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::add(c->f[0], c->f[0]);
            LA2B800:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if ((c->fcr31 & 0x800000)) return restoreLink();
                R.u64(a0, R(s4));
                PES6_CALL(0xAF6840, 0xA2B80C);
                R.u64(v1, R(v0) & 0xFF);
                if (R(v1) != 0) return restoreLink();
                R.s32(v1, 0x590000);
                R.u64(v1, g.read<uint8_t>(R.u32(v1) + 0x1E4C));
                if (R(v1) != 0) return restoreLink();
                R.s32(v0, 0x590000);
                R.s32(v1, ball());
                R.u64(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                c->f[1] = g.read<float>(R.u32(v0) + 0x47C);
                c->f[0] = g.read<float>(R.u32(v0) + 0xB7C);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(0x9B33A0, 0xA2B85C);
                R.s32(at, 0x40000);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at) == 0) return restoreLink();
                R.u64(v0, half(facing));
                R.u64(a0, R(s4));
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                PES6_CALL(0xB17570, 0xA2B880);
                return restoreLink();
            }

            // 0xA2C020
            Result restoreLink()
            {
                R.u64(ra, g.read<uint64_t>(g.sp() + 0xA0));
                return Result::Done;
            }
        };

        Result supportChase(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0xC0, 0xA0, 9, 2};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            SupportChase action{{g, g.ctx(), {g.ctx()}, player}};
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xA2C050);
        }

#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass12Rewrites()
    {
        auto handler = [](const char *name, uint32_t addr, RewriteFn fn)
        {
            Rewrite r{name, "class12", addr, fn, false, 800000, 100000, 8192, 0, {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        handler("Pes6Player_StandingTackle", 0xAF3230, standingTackle);
        handler("Pes6Player_SlideTackle", 0xAE6F90, slideTackle);
        handler("Pes6Player_ChaseBall", 0xA2E740, chaseBall);
        handler("Pes6Player_SupportChase", 0xA2A4C0, supportChase);
    }
}
