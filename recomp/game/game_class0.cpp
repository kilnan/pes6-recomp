// game.ovl 0xACA520. ActionTick (0xACFAB0) selects control_ball for class 0.
// The resident actor loop 0x27AB50 -> 0x27ADB0 -> 0x1314F0 advances clips,
// selects the key interval (0x130370), decodes keys (0x130BC0/0x1304E0)
// and blends poses (0x1316F0). This handler selects motions and steers the actor.
//
// MatchPlayer at 58E5B0 + id*240 (offsets hex). +04 points to motion info
// (+28 rate, +2D mirror, +30 motion), +16 class, +18 step, +1A queued class.
// +2E holds the other player's ID in steps 3/5. +6C/+70 are target X/Z.
// +128 and +158 index bearings and squared distances by actor ID. +1B4
// begins lists of eleven IDs per side. Squad at 592980 + team*6900 + slot*348.
// gp-7DFC points to the ball. Its predicted X/Y/Z series start at +47C,
// +7FC and +B7C. 591E4C holds the ID with the ball at foot.
//
// The live 0x80-byte frame saves s0..s6 and the low doubleword of ra.
// Out-of-line paths can jump back even to the common exit at ACB878.
// Keep those checkpoints before restoring any registers.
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

        enum Field : uint32_t
        {
            actorId = 0, info = 4, formationRole = 0x10,
            slot = 0x11, team = 0x12, side = 0x13, goalDirection = 0x14,
            actionClass = 0x16, step = 0x18, queuedAction = 0x1A, speed = 0x1C,
            facing = 0x26, travel = 0x28, desiredTravel = 0x2C, opponentId = 0x2E,
            speedAdjustment = 0x5C, countdown = 0x62, movementMode = 0x66,
            targetX = 0x6C, targetZ = 0x70, posX = 0xE0, posY = 0xE4, posZ = 0xE8,
            velocityX = 0xF0, velocityZ = 0xF8, ballBearing = 0x10C,
            ballDistanceSquared = 0x110, ballDistance = 0x114, bearings = 0x128,
            distancesSquared = 0x158, sideLists = 0x1B4
        };

        constexpr uint32_t actors = game::kMatchPlayers, squad = 0x592980, carrier = game::kMatchFeetOwner;
        constexpr uint32_t owner = game::kMatchOwner, predictionTime = 0x5926EC;
        constexpr uint32_t predictedX = 0x47C, predictedY = 0x7FC, predictedZ = 0xB7C;
        constexpr uint32_t stepTable = 0xCAB3A0;

        enum Routine : uint32_t
        {
            squareRoot = 0x1CD9E0,
            setMotionBlend = 0x207390,
            atMotionStart = 0x207D10,
            setMotion = 0x209A00,
            setAttentionTarget = 0x27A5B0,
            setAttentionMode = 0x27A600,
            scaleAttribute = 0x288670,
            eightWayHeading = 0x99DFF0,
            coarseDistance = 0x9B30B0,
            turnToward = 0x9B32D0,
            distanceSquaredTo = 0x9B33A0,
            bearingToActor = 0x9B33F0,
            bearingToPoint = 0x9B3440,
            angleTo = 0x9B3480,
            bearingBetween = 0x9B34C0,
            tryDribbleTransition = 0x9F9150,
            updateActionCharge = 0xA009E0,
            startKick = 0xA01560,
            applyQueuedAction = 0xA02030,
            testActionChange = 0xA02250,
            updateTurn = 0xA11DD0,
            checkDribbleMotion = 0xA9BB70,
            adjustSpeed = 0xAFB7C0,
            slowDown = 0xB00970,
            offsetX = 0xBBB990,
            offsetZ = 0xBBB9C0,
        };

        struct ControlBall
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

            uint32_t ball() const { return g.read<uint32_t>(R.u32(gp) - 0x7DFC); }

            // Both uses read the top six bits of squad byte 8C. Preserve the
            // signed multiply's HI/LO and the negative scaled value in a1 or a2.
            bool belowHeightLimit(int scaleReg)
            {
                const uint32_t teamIndex = g.read<uint8_t>(player + team);
                const uint32_t slotIndex = g.read<uint8_t>(player + slot);
                const uint32_t record = squad + teamIndex * 0x6900 + slotIndex * 0x348;
                const int32_t height = 148 + (g.read<uint8_t>(record + 0x8C) >> 2);
                const int32_t scaled = -height * 9 * 16;
                const int64_t product = int64_t(int32_t(0xB30F6353u)) * scaled;
                c->lo = int64_t(int32_t(product));
                c->hi = int64_t(int32_t(product >> 32));
                const int32_t limit = ((int32_t(c->hi) + scaled) >> 7) + 1;
                R.s32(scaleReg, scaled);
                R.s32(a0, 1);
                R.s32(v1, limit);
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + predictedY);
                c->f[1] = ps2::fromInt(limit);
                return R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
            }

            // Load a seven-bit skill. The team base and the unmasked byte
            // are still visible at the scaleAttribute call.
            void skill(uint32_t offset, int scale)
            {
                R.s32(a2, g.read<uint8_t>(player + team) * 105);
                R.s32(v1, squad + (R.u32(a2) << 8));
                const uint32_t record = R.u32(v1) + g.read<uint8_t>(player + slot) * 0x348;
                R.u64(v0, g.read<uint8_t>(record + offset));
                R.u64(a0, R(v0) & 127);
                R.s32(a1, scale);
            }

            // A byte lookahead can only take the nonnegative CVT.S.W path.
            // ADDA.S and MADD.S round separately and the final ACC holds Z.
            void predict(uint32_t other, uint32_t ticks, bool integerTarget)
            {
                c->f[4] = g.read<float>(other + velocityX);
                c->f[3] = g.read<float>(other + velocityZ);
                c->f[2] = ps2::fromInt(ticks);
                c->f[0] = 0;
                c->f[1] = g.read<float>(other + posX);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                const float x = ps2::add(c->f_acc, ps2::mul(c->f[4], c->f[2]));
                c->f[1] = g.read<float>(other + posZ);
                FPU_SET_ACC(c, ps2::add(c->f[0], c->f[1]));
                const float z = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
                if (integerTarget)
                {
                    R.s32(a1, ps2::truncToInt(x));
                    R.s32(a2, ps2::truncToInt(z));
                    c->f[0] = std::bit_cast<float>(R.u32(a2));
                }
                else
                {
                    c->f[14] = x;
                    c->f[15] = z;
                }
            }

            // The unsigned conversion halves a negative word, folds in bit
            // zero and doubles the rounded result. Keep the MTC1 bits in f0.
            void unsignedFloat(int source, int dest, uint32_t branch)
            {
                const uint32_t word = R.u32(source);
                if (int32_t(word) < 0)
                {
                    R.s32(v1, (word >> 1) | (word & 1));
                    R.u64(v0, word & 1);
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    const float half = ps2::fromInt(R.u32(v1));
                    c->f[dest] = ps2::add(half, half);
                }
                else
                {
                    delay(branch);
                    c->f[0] = std::bit_cast<float>(word);
                    c->f[dest] = ps2::fromInt(word);
                }
            }

            // The ID 255 maps directly to player 1, leaving HI/LO alone.
            // Otherwise DIV leaves both the quotient and the record index.
            uint32_t actorIndex(uint32_t id, uint32_t branch)
            {
                if (id == 255)
                    return 1;
                c->lo = id / 23;
                c->hi = id % 23;
                delay(branch);
                return uint32_t(c->hi);
            }

            uint32_t nearestOpponent() const
            {
                const uint32_t otherSide = g.read<uint8_t>(player + side) ^ 1;
                return g.read<uint8_t>(player + sideLists + 11 * otherSide);
            }

            Result dispatch()
            {
                PES6_CALL(setAttentionMode, 0xACA548);
                R.u64(a0, R(s4));
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0xACA554);
                R.u64(a0, g.read<uint8_t>(player + actorId));
                R.u64(v1, g.read<uint8_t>(carrier));
                if (R(a0) == R(v1))
                {
                    R.s32(a0, 0x590000);
                    R.u64(v1, g.read<uint8_t>(0x5926E4));
                    c->f[1] = g.read<float>(0x5926D8);
                    delay(0xACA588);
                    c->f[0] = ps2::fromInt(R.u32(v1));
                    if (R.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    {
                        R.s32(v1, 0x590000);
                        g.write(0x591E7C, uint32_t(0));
                    }
                }
                R.u64(v1, g.read<uint16_t>(player + step));
                R.u64(at, R(v1) < 7);
                if (!R(at))
                    return Result::Done;
                R.s32(a0, stepTable);
                R.s32(v1, g.read<uint32_t>(stepTable + 4 * R.u32(v1)));
                switch (R.u32(v1))
                {
                case 0xACA5EC: return enterControl();
                case 0xACA864: return waitForBall();
                case 0xACA8C4: return controlAtFoot();
                case 0xACAD18: return shieldBall();
                case 0xACB878: return Result::Done;
                case 0xACB3A0: return approachShieldPoint();
                case 0xACB63C: return approachKick();
                default:
                    c->pc = R.u32(v1);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0xACA5E4, 0,
                                                     PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
                    return enterControl();
                }
            }

            // Step 0. Start in motion 25 or idle. A non-carrier falls through to step 1.
            Result enterControl()
            {
                R.u64(a0, R(s4));
                g.write(player + posY, uint32_t(0));
                PES6_CALL(0xAF83C0, 0xACA5F0);
                R.u64(a0, R(s4));
                PES6_CALL(0xA439C0, 0xACA5F8);
                g.write(player + 0xA8, uint32_t(0));
                R.s32(v0, 255);
                g.write(player + queuedAction, uint16_t(R.u32(v0)));
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(carrier));
                if (R(v1) != R(v0))
                    goto stand;
                if (belowHeightLimit(a1))
                    goto checkPossession;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 25);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(a1))
                    goto checkPossession;
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACA6D4);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACA6E0);

            checkPossession:
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(owner));
                if (R(v1) != R(v0))
                    goto startPossession;
                R.u64(a0, R(s4));
                PES6_CALL(0xA19FE0, 0xACA6FC);

            startPossession:
                R.s32(v0, 3);
                g.write(player + movementMode, uint8_t(R.u32(v0)));
                R.s32(a3, squad);
                R.s32(t0, g.read<uint8_t>(player + team) * 105);
                R.s32(a2, squad + (R.u32(t0) << 8));
                R.s32(v0, 2);
                R.u64(a0, R(s4));
                R.s32(v1, g.read<uint32_t>(player + info));
                R.u64(a1, g.read<uint8_t>(R.u32(a2) + g.read<uint8_t>(player + slot) * 0x348 + 0x68) & 1);
                g.write(R.u32(v1) + 0x2D, uint8_t(R.u32(a1)));
                g.write(player + step, uint16_t(R.u32(v0)));
                PES6_CALL(0xA99200, 0xACA768);
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(testActionChange, 0xACA774);
                return Result::Done;

            stand:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (!R(v0))
                    goto setSkills;
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACA798);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACA7A4);

            setSkills:
                R.s32(v0, 1);
                g.write(player + movementMode, uint8_t(R.u32(v0)));
                skill(0x6A, 20);
                PES6_CALL(scaleAttribute, 0xACA7FC);
                g.write(player + 0x5F, uint8_t(R.u32(v0)));
                skill(0x6C, 50);
                PES6_CALL(scaleAttribute, 0xACA850);
                g.write(player + 0x61, uint8_t(R.u32(v0)));
                R.s32(v0, 1);
                g.write(player + step, uint16_t(R.u32(v0)));
                return waitForBall();
            }

            // Step 1. Face the ball, check possession and release a distant loose ball.
            Result waitForBall()
            {
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xACA864);
                PES6_CALL_NOP(0xA07A50, 0xACA86C);
                if (!R(v0))
                    goto faceBall;
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(owner));
                if (R(v1) == R(v0))
                    goto faceBall;
                R.u64(a0, R(s4));
                PES6_CALL(0x997E60, 0xACA890);
                if (!R(v0))
                    goto switchToSeven;
                R.s32(a0, 1);
                R.s32(v1, 48);
                g.write(player + actionClass, uint8_t(R.u32(a0)));
                delay(0xACA8AC);
                g.write(player + step, uint16_t(R.u32(v1)));
                return Result::Done;

            switchToSeven:
                R.s32(v1, 7);
                g.write(player + actionClass, uint8_t(R.u32(v1)));
                delay(0xACA8BC);
                g.write(player + step, uint16_t(0));
                return Result::Done;

            faceBall:
                R.u64(a1, g.read<uint16_t>(player + ballBearing));
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                PES6_CALL(updateTurn, 0xACB888);
                R.u64(a0, R(s4));
                PES6_CALL(0x9979F0, 0xACB890);
                if (!R(v0))
                    goto checkLooseBall;

            checkPossession:
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(owner));
                if (R(v1) == R(v0))
                    goto takePossession;

            testTransition:
                R.u64(a0, R(s4));
                PES6_CALL(0x997D60, 0xACB8B4);
                if (R(v0))
                    goto changeAction;
                R.u64(v1, g.read<uint8_t>(player + formationRole));
                if (!R(v1))
                    goto switchTo130;
                R.s32(a0, 7);
                R.s32(v1, 12);
                g.write(player + actionClass, uint8_t(R.u32(a0)));
                delay(0xACB8DC);
                g.write(player + step, uint16_t(R.u32(v1)));
                PES6_BACK(0xACB878);
                return Result::Done;

            switchTo130:
                R.s32(v1, 130);
                g.write(player + actionClass, uint8_t(R.u32(v1)));
                g.write(player + step, uint16_t(0));
                delay(0xACB8F0);
                g.write(player + 0x45, uint8_t(0));
                PES6_BACK(0xACB878);
                return Result::Done;

            checkLooseBall:
                R.u64(a0, R(s4));
                PES6_CALL(0xB17570, 0xACB8F8);
                if (R(v0))
                    return Result::Done;
                R.u64(a0, R(s4));
                PES6_CALL(0xA10C50, 0xACB908);
                if (R(v0))
                    return Result::Done;
                R.u64(a0, R(s4));
                PES6_CALL(0xA1DB30, 0xACB918);
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(carrier));
                if (R(v1) != R(v0))
                    goto refresh;
                R.s32(v1, ball());
                R.s32(v0, 5);
                R.u64(v1, g.read<uint16_t>(R.u32(v1) + 0x84));
                if (R(v1) != R(v0))
                    goto refresh;
                R.s32(v0, g.read<uint32_t>(player + ballDistance));
                R.u64(v0, R(v0) < 384);
                if (R(v0))
                    goto refresh;
                R.s32(v0, 0x590000u);
                g.write(carrier, uint8_t(0));

            refresh:
                R.u64(a0, R(s4));
                PES6_CALL(0xA99200, 0xACB960);
                PES6_BACK(0xACB8A0);
                goto checkPossession;

            takePossession:
                R.u64(a0, R(s4));
                PES6_CALL(0xA19FE0, 0xACB970);
                R.s32(v0, 2);
                delay(0xACB97C);
                g.write(player + step, uint16_t(R.u32(v0)));
                PES6_BACK(0xACB8B4);
                goto testTransition;

            changeAction:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(testActionChange, 0xACB988);
                PES6_BACK(0xACB878);
                return Result::Done;
            }

            // Step 2. Choose a stance, test the nearest opponent and attach the ball.
            Result controlAtFoot()
            {
                R.u64(v0, g.read<uint8_t>(player + side));
                R.u64(a0, R(v0) ^ 0x1);
                PES6_CALL(0xB27650, 0xACA8C8);
                if (int32_t(R.u32(v0)) > 0)
                    goto lookAtOpponent;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(setAttentionMode, 0xACA8DC);
                delay(0xACA8E4);
                R.s32(v0, 3);
                goto chooseMotion;

            lookAtOpponent:
                R.u64(v1, g.read<uint8_t>(player + side));
                R.s32(v0, 0x591E4F);
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, g.read<uint8_t>(R.u32(v0)));
                R.u64(a0, R(s4));
                PES6_CALL(setAttentionTarget, 0xACA908);
                R.s32(v0, 3);

            chooseMotion:
                g.write(player + movementMode, uint8_t(R.u32(v0)));
                R.u64(a1, g.read<uint16_t>(player + ballBearing));
                if (belowHeightLimit(a2))
                    goto tryIdle;
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                PES6_CALL(updateTurn, 0xACA9C0);
                if (R(v0))
                    goto refresh;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 25);
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(a1))
                    goto keepMotion25;
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACA9E4);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 2);
                PES6_CALL(setMotionBlend, 0xACA9F0);
                delay(0xACA9F8);
                R.u64(a0, R(s4));
                goto updateControl;

            keepMotion25:
                PES6_CALL_NOP(0x207BE0, 0xACAA00);
                goto refresh;

            tryIdle:
                R.u64(a0, R(s4));
                R.s32(a2, 1);
                PES6_CALL(updateTurn, 0xACAA14);
                if (R(v0))
                    goto refresh;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (!R(v0))
                    goto keepIdle;
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACAA38);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 2);
                PES6_CALL(setMotionBlend, 0xACAA44);
                goto refresh;

            keepIdle:
                PES6_CALL_NOP(0x207BE0, 0xACAA54);

            refresh:
                R.u64(a0, R(s4));

            updateControl:
                PES6_CALL_NOP(0xAAC070, 0xACAA60);
                R.u64(a0, R(s4));
                PES6_CALL(0xA99200, 0xACAA68);
                R.s32(v0, g.read<uint32_t>(player + ballDistance));
                R.u64(at, R(v0) < 384);
                if (!R(at))
                    goto checkBallZ;
                // s2 is the opponent. s1 is the bearing from that actor to us.
                R.s32(a0, actors);
                R.s32(a1, actorIndex(nearestOpponent(), 0xACAAB8) * game::kMatchPlayerSize);
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.s32(s2, R.u32(a0) + R.u32(a1));
                R.u64(a0, g.read<uint8_t>(predictionTime));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s2));
                R.u64(s1, g.read<uint16_t>(R.u32(v0) + bearings));
                predict(R.u32(s2), R.u32(a0), true);
                R.u64(a0, R(s4));
                PES6_CALL(distanceSquaredTo, 0xACAB8C);
                unsignedFloat(v0, 12, 0xACABA0);
                PES6_CALL_NOP(squareRoot, 0xACABC4);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a0, R(s4));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(s2));
                PES6_CALL(bearingToActor, 0xACABD8);
                R.u64(a0, g.read<uint16_t>(player + facing));
                R.u64(a1, R(v0));
                PES6_CALL(coarseDistance, 0xACABE4);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 48);
                if (R(v0))
                    goto checkBallZ;
                R.u64(v0, g.read<uint8_t>(R.u32(s2)));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + player);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + distancesSquared));
                R.u64(at, R(v0) < 25601);
                if (R(at))
                    goto chooseShield;
                R.u64(at, R(s0) < 256);
                if (!R(at))
                    goto checkBallZ;
                R.u64(a1, g.read<uint16_t>(R.u32(s2) + travel));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xACAC28);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 65);
                if (R(at))
                    goto chooseShield;

            checkBallZ:
                R.s32(v0, ball());
                c->f[0] = g.read<float>(R.u32(v0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v0)) <= 0)
                    goto negateZ;
                delay(0xACAC5C);
                R.u64(at, R.s(v0) < 2257);
                goto testReach;

            negateZ:
                R.s32(v0, 0u - R.u32(v0));
                R.u64(at, R.s(v0) < 2257);

            testReach:
                if (!R(at))
                    goto checkBoundary;

            checkOwner:
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(owner));
                if (R(v1) != R(v0))
                    goto checkAction;
                R.u64(a0, R(s4));
                PES6_CALL(0xA19FE0, 0xACAC88);

            checkAction:
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(testActionChange, 0xACAC94);
                R.u64(v1, R(v0) & 0xff);
                if (R(v1))
                    return Result::Done;
                R.s32(a1, ball());
                R.s32(v1, 11);
                R.u64(a0, g.read<uint16_t>(R.u32(a1) + 0x84));
                if (R(a0) != R(v1))
                    goto checkAttachment;
                R.u64(a0, g.read<uint8_t>(player + actorId));
                R.u64(v1, g.read<uint8_t>(game::kMatchTouchActors));
                if (R(a0) != R(v1))
                    goto checkAttachment;
                R.s32(v1, g.read<uint32_t>(R.u32(a1) + 0x50));
                R.u64(at, R.s(v1) < 3072);
                if (!R(at))
                    goto checkAttachment;
                R.s32(v1, g.read<uint32_t>(player + ballDistance));
                R.u64(at, R(v1) < 288);
                if (!R(at))
                    goto checkAttachment;
                R.s32(v1, 0x590000u);
                g.write(carrier, uint8_t(R.u32(a0)));

            checkAttachment:
                R.u64(a0, g.read<uint8_t>(player + actorId));
                R.u64(v1, g.read<uint8_t>(carrier));
                if (R(a0) == R(v1))
                    return Result::Done;
                R.s32(v1, 1);
                delay(0xACAD10);
                g.write(player + step, uint16_t(R.u32(v1)));
                return Result::Done;

            chooseShield:
                R.u64(a0, g.read<uint16_t>(R.u32(s2) + facing));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0xACB99C);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 16);
                if (!R(at))
                    goto startApproach;
                R.u64(a1, g.read<uint16_t>(player + facing));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0xACB9B8);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 32);
                if (!R(at))
                    goto startApproach;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 111);
                R.s32(a2, 6);
                PES6_CALL(setMotion, 0xACB9D8);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACB9E4);
                R.s32(a3, g.read<uint32_t>(player + info));
                R.s32(v0, 0x3F000000u);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.s32(a2, 255);
                R.s32(v1, 3);
                R.u64(a0, R(s4));
                R.s32(v0, 0x590000u);
                R.s32(a1, 22);
                c->f[0] = g.read<float>(R.u32(a3) + 0x28);
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write(R.u32(a3) + 0x28, c->f[0]);
                R.u64(v0, g.read<uint8_t>(predictionTime));
                g.write(player + countdown, uint8_t(R.u32(v0)));
                g.write(player + queuedAction, uint16_t(R.u32(a2)));
                g.write(player + 0x3C, uint16_t(0));
                R.u64(v0, g.read<uint8_t>(R.u32(s2)));
                g.write(player + opponentId, uint16_t(R.u32(v0)));
                g.write(player + step, uint16_t(R.u32(v1)));
                PES6_CALL(testActionChange, 0xACBA30);
                PES6_BACK(0xACB878);
                return Result::Done;

            startApproach:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 819);
                R.s32(a2, 10);
                PES6_CALL(setMotion, 0xACBA48);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 2);
                PES6_CALL(setMotionBlend, 0xACBA54);
                R.u64(t0, g.read<uint16_t>(player + facing));
                R.u64(a3, R(s1) & 0xffff);
                R.s32(v1, g.read<uint32_t>(player + info));
                R.s32(a2, 0x10000u);
                R.s32(a0, 0x8001);
                R.s32(v0, 0x590000u);
                R.s32(a1, 192);
                R.s32(a3, R.u32(t0) - R.u32(a3));
                R.s32(a2, R.u32(a3) + R.u32(a2));
                R.u64(a2, R(a2) & 0xffff);
                R.u64(a0, R.s(a2) < R.s(a0));
                g.write(R.u32(v1) + 0x2D, uint8_t(R.u32(a0)));
                R.u64(v0, g.read<uint8_t>(predictionTime));
                g.write(player + countdown, uint8_t(R.u32(v0)));
                R.u64(v0, g.read<uint16_t>(R.u32(s2) + ballBearing));
                R.s32(v0, R.u32(v0) + 0x8000);
                R.u64(s0, R(v0) & 0xffff);
                R.s32(v0, R.u32(s0) + 32767);
                R.u64(a0, R(s0));
                R.s32(v0, R.u32(v0) + 1);
                g.write(player + desiredTravel, uint16_t(R.u32(v0)));
                PES6_CALL(offsetX, 0xACBAB0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.u64(a0, R(s0));
                R.s32(a1, 192);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + 0x10);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(player + targetX, c->f[0]);
                PES6_CALL(offsetZ, 0xACBAD4);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(a0, ball());
                R.s32(v1, 255);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x590000u);
                c->f[0] = g.read<float>(R.u32(a0) + 0x18);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(player + targetZ, c->f[0]);
                g.write(player + queuedAction, uint16_t(R.u32(v1)));
                R.u64(v1, g.read<uint8_t>(R.u32(s2)));
                g.write(player + opponentId, uint16_t(R.u32(v1)));
                R.u64(v0, g.read<uint8_t>(owner));
                R.u64(v1, g.read<uint8_t>(player + actorId));
                if (R(v1) == R(v0))
                    goto clearFirstTouch;

            beginStepFive:
                g.write(player + movementMode, uint8_t(0));
                R.s32(v0, 5);
                g.write(player + 0x4D, uint8_t(0));
                delay(0xACBB24);
                g.write(player + step, uint16_t(R.u32(v0)));
                PES6_BACK(0xACAC40);
                goto checkBallZ;

            clearFirstTouch:
                R.s32(v1, ball());
                R.s32(v0, 0x590000u);
                g.write(owner, uint8_t(0));
                delay(0xACBB38);
                g.write(R.u32(v1) + 0x62, uint8_t(0));
                PES6_BACK(0xACBB18);
                goto beginStepFive;

            checkBoundary:
                R.u64(a1, g.read<uint16_t>(player + ballBearing));
                R.u64(a0, R(s4));
                PES6_CALL(0xB13270, 0xACBB44);
                if (R(v0))
                    return Result::Done;
                PES6_BACK(0xACAC74);
                goto checkOwner;
            }

            // Step 3. s1 holds the other actor, s3 the projected separation.
            // Turn in two stages and modulate motion 111 as the opponent closes.
            Result shieldBall()
            {
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(setAttentionMode, 0xACAD1C);
                R.s32(a0, actorIndex(g.read<uint16_t>(player + opponentId), 0xACAD40) * game::kMatchPlayerSize);
                R.s32(v0, actors);
                R.s32(v1, g.read<uint32_t>(player + ballDistanceSquared));
                R.s32(s1, R.u32(v0) + R.u32(a0));
                R.s32(v0, g.read<uint32_t>(R.u32(s1) + ballDistanceSquared));
                R.u64(at, R(v1) < R(v0));
                if (!R(at))
                    goto useBallBearing;
                c->f[3] = g.read<float>(R.u32(s1) + posX);
                R.s32(a0, ball());
                c->f[2] = g.read<float>(R.u32(s1) + velocityX);
                c->f[1] = g.read<float>(R.u32(s1) + posZ);
                c->f[0] = g.read<float>(R.u32(s1) + velocityZ);
                c->f[12] = ps2::add(c->f[3], c->f[2]);
                c->f[13] = ps2::add(c->f[1], c->f[0]);
                PES6_CALL(bearingToPoint, 0xACAD90);
                R.u64(v0, R(v0) & 0xffff);
                R.s32(v0, R.u32(v0) + 0x8000);
                delay(0xACADA4);
                R.u64(v0, R(v0) & 0xffff);
                goto faceTarget;

            useBallBearing:
                R.u64(v0, g.read<uint16_t>(player + ballBearing));

            faceTarget:
                R.u64(s0, R(v0) & 0xffff);
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xACADB4);
                R.u64(a0, g.read<uint16_t>(player + facing));
                R.u64(a1, R(s0));
                R.s32(a2, 4096);
                PES6_CALL(turnToward, 0xACADC4);
                R.u64(a1, g.read<uint16_t>(player + facing));
                R.u64(a0, R(v0) & 0xffff);
                delay(0xACADD4);
                R.u64(s5, 0);
                if (R(a1) == R(a0))
                    goto fineTurn;
                R.s32(s5, 1);

            fineTurn:
                R.s32(a2, 512);
                PES6_CALL(turnToward, 0xACADE0);
                g.write(player + facing, uint16_t(R.u32(v0)));
                R.s32(v0, 0x590000u);
                R.u64(a0, g.read<uint8_t>(predictionTime));
                predict(R.u32(s1), R.u32(a0), true);
                R.u64(a0, R(s4));
                PES6_CALL(distanceSquaredTo, 0xACAE8C);
                unsignedFloat(v0, 12, 0xACAEA0);
                PES6_CALL_NOP(squareRoot, 0xACAEC4);
                R.u64(v0, g.read<uint8_t>(player + actorId));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a1, g.read<uint16_t>(player + facing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.u64(s0, g.read<uint16_t>(R.u32(v0) + bearings));
                R.s32(s3, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + travel));
                PES6_CALL(coarseDistance, 0xACAEE8);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 48);
                if (R(v0))
                    goto checkTravel;
                R.s32(v0, 0x7FFF0000u);

            ignoreDistance:
                R.u64(s3, R(v0) | 0xffff);

            checkMotion:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xACAF08);
                R.u64(a0, g.read<uint8_t>(player + actionClass));
                R.s32(v1, 16);
                if (R(a0) == R(v1))
                    return Result::Done;
                R.u64(v0, g.read<uint8_t>(player + actorId));
                R.u64(a1, g.read<uint16_t>(R.u32(s1) + ballBearing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.u64(s2, g.read<uint16_t>(R.u32(v0) + bearings));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0xACAF34);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 9);
                if (!R(at))
                    goto checkSeparation;
                R.u64(at, R(s3) < 23104);
                if (!R(at))
                    goto checkSeparation;
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(game::kMatchTouchActors));
                if (R(v1) != R(v0))
                    goto checkSeparation;
                R.u64(v1, g.read<uint8_t>(R.u32(s1) + actionClass));
                R.s32(v0, 15);
                if (R(v1) == R(v0))
                    goto holdPosition;
                R.s32(v0, 12);
                if (R(v1) == R(v0))
                    goto holdPosition;
                delay(0xACAF88);
                g.write(player + speed, uint32_t(0));
                goto measureBall;

            holdPosition:
                R.s32(s5, 1);
                g.write(player + speed, uint32_t(0));

            measureBall:
                delay(0xACAF98);
                R.s32(s0, g.read<uint32_t>(player + ballDistanceSquared));
                goto checkRate;

            checkSeparation:
                R.s32(v0, 0xc400);
                R.u64(v0, R(s3) < R(v0));
                if (R(v0))
                    goto moveApart;
                g.write(player + speed, uint32_t(0));

            reloadDistance:
                R.s32(s0, g.read<uint32_t>(player + ballDistanceSquared));

            checkRate:
                R.s32(at, 0x10000u);
                R.u64(at, R(at) | 0x4400);
                R.u64(at, R(s0) < R(at));
                if (!R(at))
                    goto restoreRate;
                if (R(s5))
                    goto restoreRate;
                R.s32(v1, g.read<uint32_t>(player + info));
                R.s32(v0, 0x40C00000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000u)
                    goto restoreRate;
                g.write(R.u32(v1) + 0x28, uint32_t(0));

            checkMotionStart:
                R.s32(a0, g.read<uint32_t>(player + info));
                PES6_CALL(atMotionStart, 0xACAFF4);
                if (R(v0))
                    goto restartMotion;
                R.s32(at, 0xc401);

            checkRange:
                R.u64(at, R(s3) < R(at));
                if (!R(at))
                    goto outsideRange;
                R.s32(at, 0x40000u);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s0) < R(at));
                if (!R(at))
                    goto outsideRange;
                R.s32(v0, 0x590000u);
                R.s32(a0, ball());
                R.u64(v1, g.read<uint8_t>(0x5926E4));
                R.s32(v0, 0xC2C00000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) + R.u32(a0));
                c->f[1] = g.read<float>(R.u32(v0) + predictedY);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000u)
                    goto tryChange;
                R.u64(v0, g.read<uint8_t>(player + countdown));
                if (R(v0))
                    goto tryChange;
                R.s32(at, 0x10000u);
                R.u64(at, R(at) | 0x9000);
                R.u64(at, R(s0) < R(at));
                if (!R(at))
                    goto stopMotion;
                R.s32(at, 0x10000u);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s3) < R(at));
                if (!R(at))
                    goto stopMotion;
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(game::kMatchTouchActors));
                if (R(v1) == R(v0))
                    goto tryChange;
                delay(0xACB09C);
                R.s32(a0, g.read<uint32_t>(player + info));
                goto clearMotion;

            outsideRange:
                R.s32(v0, g.read<uint32_t>(0x591E7C));
                if (R(v0))
                    goto tryChange;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACB0BC);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 8);
                PES6_CALL(setMotionBlend, 0xACB0C8);
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    goto resetControl;
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xACB0E0);
                return Result::Done;

            tryChange:
                R.u64(a0, R(s4));
                R.s32(a1, 22);
                PES6_CALL(testActionChange, 0xACB0F4);
                if (R(v0))
                    return Result::Done;
                R.s32(v0, 0x590000u);
                R.u64(a0, g.read<uint8_t>(predictionTime));
                predict(R.u32(s1), R.u32(a0), true);
                R.u64(a0, R(s4));
                PES6_CALL(distanceSquaredTo, 0xACB1A4);
                unsignedFloat(v0, 12, 0xACB1B8);
                PES6_CALL_NOP(squareRoot, 0xACB1DC);
                R.s32(v0, g.read<uint32_t>(0x591E7C));
                if (R(v0))
                    goto checkQueue;
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    goto checkQueue;
                R.u64(a1, g.read<uint16_t>(R.u32(s1) + ballBearing));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0xACB208);
                R.u64(v1, R(v0) & 0xffff);
                R.u64(v1, R.s(v1) < 16);
                if (R(v1))
                    goto checkBearing;
                R.s32(v1, 2);

            returnToControl:
                delay(0xACB224);
                g.write(player + step, uint16_t(R.u32(v1)));
                return Result::Done;

            checkQueue:
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    goto checkOpponent;
                R.u64(a0, R(s4));
                PES6_CALL(0xA97770, 0xACB23C);
                R.u64(a1, g.read<uint8_t>(player + speedAdjustment));
                R.s32(v1, 4352);
                R.s32(a0, R.u32(a1) << 1);
                R.s32(a0, R.u32(a0) + R.u32(a1));
                R.s32(a0, R.u32(a0) << 2);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(at, R(v1) < R(v0));
                if (R(at))
                    goto commitQueue;
                R.s32(a0, ball());
                R.s32(v1, 0xC3200000u);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.read<float>(R.u32(a0) + predictedY);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000u)
                    return Result::Done;
                c->f[0] = g.read<float>(R.u32(a0) + 0x30);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(R.u32(v1)) <= 0)
                    goto negateZ;
                delay(0xACB29C);
                R.u64(at, R.s(v1) < 3760);
                goto testReach;

            negateZ:
                R.s32(v1, 0u - R.u32(v1));
                R.u64(at, R.s(v1) < 3760);

            testReach:
                if (!R(at))
                    return Result::Done;

            commitQueue:
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xACB2B4);
                return Result::Done;

            checkOpponent:
                R.u64(a0, R(s4));
                PES6_CALL(0xA07850, 0xACB2C4);
                if (!R(v0))
                    goto checkTurn;
                R.s32(a0, actors);
                R.s32(a1, actorIndex(nearestOpponent(), 0xACB30C) * game::kMatchPlayerSize);
                R.s32(v1, g.read<uint32_t>(0x591E7C));
                delay(0xACB334);
                R.s32(s0, R.u32(a0) + R.u32(a1));
                if (!R(v1))
                    goto checkTurn;
                R.u64(a0, R(s4));
                PES6_CALL(eightWayHeading, 0xACB33C);
                R.u64(v1, g.read<uint8_t>(R.u32(s0)));
                R.u64(a0, R(v0));
                R.s32(v0, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + player);
                R.u64(a1, g.read<uint16_t>(R.u32(v0) + bearings));
                PES6_CALL(coarseDistance, 0xACB354);
                R.u64(v1, R(v0) & 0xffff);
                R.u64(at, R.s(v1) < 41);
                if (R(at))
                    return Result::Done;

            checkTurn:
                R.s32(v1, g.read<uint32_t>(0x591E7C));
                if (!R(v1))
                    return Result::Done;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACB384);
                R.u64(a0, R(s4));
                R.s32(a1, 1);
                PES6_CALL(0xA9D880, 0xACB390);
                return Result::Done;

            checkTravel:
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + facing));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0xACBB60);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 64);
                if (R(v0))
                {
                    PES6_BACK(0xACAF08);
                    goto checkMotion;
                }
                delay(0xACBB78);
                R.s32(v0, 0x7FFF0000u);
                PES6_BACK(0xACAF04);
                goto ignoreDistance;

            moveApart:
                R.s32(s0, g.read<uint32_t>(player + ballDistance));
                R.u64(a0, R(s2));
                R.u64(a1, R(s0));
                PES6_CALL(offsetX, 0xACBB88);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.u64(a1, R(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + 0x10);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s2));
                PES6_CALL(offsetZ, 0xACBBB0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                R.u64(a1, R(s0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + 0x18);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s6, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a2, R(s6));
                PES6_CALL(distanceSquaredTo, 0xACBBDC);
                unsignedFloat(v0, 12, 0xACBBF0);
                PES6_CALL_NOP(squareRoot, 0xACBC14);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.u64(a0, R(s4));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                c->f[0] = std::bit_cast<float>(R.u32(s0));
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(s0, R.u32(v0) << 8);
                c->f[0] = std::bit_cast<float>(R.u32(s6));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(angleTo, 0xACBC3C);
                R.u64(at, R(s0) < 2049);
                delay(0xACBC48);
                g.write(player + travel, uint16_t(R.u32(v0)));
                if (!R(at))
                    goto accelerate;
                delay(0xACBC50);
                g.write(player + speed, uint32_t(0));
                PES6_BACK(0xACAFB4);
                goto reloadDistance;

            accelerate:
                R.u64(a0, R(s4));
                R.s32(a1, 2048);
                R.s32(a2, 8);
                PES6_CALL(adjustSpeed, 0xACBC60);
                delay(0xACBC68);
                R.s32(s5, 1);
                PES6_BACK(0xACAFB4);
                goto reloadDistance;

            restoreRate:
                R.s32(v1, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v0, g.read<uint32_t>(player + info));
                c->f[0] = g.read<float>(R.u32(v1));
                delay(0xACBC7C);
                g.write(R.u32(v0) + 0x28, c->f[0]);
                PES6_BACK(0xACAFF4);
                goto checkMotionStart;

            restartMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 111);
                R.s32(a2, 6);
                PES6_CALL(setMotion, 0xACBC8C);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACBC98);
                delay(0xACBCA0);
                R.s32(at, 0xc401);
                PES6_BACK(0xACB008);
                goto checkRange;

            resetControl:
                R.s32(v0, 2);
                R.u64(a0, R(s4));
                g.write(player + step, uint16_t(R.u32(v0)));
                R.u64(a1, 0);
                PES6_CALL(testActionChange, 0xACBCB4);
                PES6_BACK(0xACB878);
                return Result::Done;

            stopMotion:
                R.s32(a0, g.read<uint32_t>(player + info));

            clearMotion:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACBCCC);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 8);
                PES6_CALL(setMotionBlend, 0xACBCD8);
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    goto resumeControl;
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xACBCF0);
                PES6_BACK(0xACB878);
                return Result::Done;

            resumeControl:
                R.s32(v0, 2);
                R.u64(a0, R(s4));
                g.write(player + step, uint16_t(R.u32(v0)));
                R.u64(a1, 0);
                PES6_CALL(testActionChange, 0xACBD0C);
                PES6_BACK(0xACB878);
                return Result::Done;

            checkBearing:
                R.u64(a0, g.read<uint16_t>(player + ballBearing));
                R.u64(a1, g.read<uint16_t>(R.u32(s1) + ballBearing));
                PES6_CALL(coarseDistance, 0xACBD20);
                R.u64(v1, R(v0) & 0xffff);
                R.u64(v1, R.s(v1) < 16);
                if (R(v1))
                {
                    PES6_BACK(0xACB22C);
                    goto checkQueue;
                }
                delay(0xACBD38);
                R.s32(v1, 2);
                PES6_BACK(0xACB224);
                goto returnToControl;
            }

            // Step 5. Move to a point 192 units from the ball, then shield or turn.
            Result approachShieldPoint()
            {
                R.u64(a0, R(s4));
                PES6_CALL(updateActionCharge, 0xACB3A0);
                R.u64(a1, g.read<uint8_t>(player + 0x4D));
                R.u64(a0, R(s4));
                PES6_CALL(0xADA160, 0xACB3AC);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(setAttentionMode, 0xACB3B8);
                R.u64(a0, R(s4));
                PES6_CALL(0xAAC070, 0xACB3C0);
                R.s32(a0, actorIndex(g.read<uint16_t>(player + opponentId), 0xACB3E4) * game::kMatchPlayerSize);
                R.s32(v1, actors);
                R.s32(v0, g.read<uint32_t>(player + ballDistance));
                R.u64(at, R(v0) < 257);
                delay(0xACB40C);
                R.s32(s1, R.u32(v1) + R.u32(a0));
                if (!R(at))
                    goto predictOpponent;
                R.u64(v0, g.read<uint16_t>(R.u32(s1) + ballBearing));
                R.s32(v0, R.u32(v0) + 0x8000);
                R.u64(s0, R(v0) & 0xffff);

            placeTarget:
                R.u64(a0, R(s0));
                R.s32(a1, 192);
                PES6_CALL(offsetX, 0xACB428);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.u64(a0, R(s0));
                R.s32(a1, 192);
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + predictedX);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(player + targetX, c->f[0]);
                PES6_CALL(offsetZ, 0xACB44C);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v0, ball());
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v0) + predictedZ);
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write(player + targetZ, c->f[0]);
                R.u64(a0, g.read<uint16_t>(player + desiredTravel));
                R.u64(a1, g.read<uint16_t>(player + facing));
                R.s32(a2, 1280);
                PES6_CALL(turnToward, 0xACB474);
                g.write(player + facing, uint16_t(R.u32(v0)));
                c->f[12] = g.read<float>(player + targetX);
                c->f[13] = g.read<float>(player + targetZ);
                R.u64(a0, R(s4));
                PES6_CALL(angleTo, 0xACB488);
                R.u64(s0, R(v0) & 0xffff);
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xACB494);
                c->f[1] = g.read<float>(player + targetX);
                c->f[0] = g.read<float>(player + targetZ);
                c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(distanceSquaredTo, 0xACB4B4);
                unsignedFloat(v0, 12, 0xACB4C8);
                PES6_CALL_NOP(squareRoot, 0xACB4EC);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v0, R(a0) < 24);
                if (R(v0))
                    goto startShield;
                unsignedFloat(a0, 2, 0xACB518);
                R.s32(v0, 0x590000u);
                R.s32(v1, 0x4F000000u);
                c->f[1] = g.read<float>(R.u32(v0) + 0x1BEC);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                if (c->fcr31 & 0x800000u)
                    goto highBit;
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                delay(0xACB568);
                R.u64(at, R(a1) < 4353);
                goto clampSpeed;

            highBit:
                c->f[0] = ps2::sub(c->f[1], c->f[0]);
                R.s32(v0, 0x80000000u);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a1, R(a1) | R(v0));
                R.u64(at, R(a1) < 4353);

            clampSpeed:
                if (R(at))
                    goto approach;
                R.s32(a1, 4352);

            approach:
                R.u64(v0, g.read<uint8_t>(player + speedAdjustment));
                R.u64(a0, R(s4));
                R.s32(a2, R.u32(v0) + 12);
                PES6_CALL(adjustSpeed, 0xACB5A0);
                g.write(player + travel, uint16_t(R.u32(s0)));
                R.u64(v0, g.read<uint8_t>(player + actorId));

            checkAlignment:
                R.u64(a1, g.read<uint16_t>(player + facing));
                R.s32(v0, R.u32(v0) << 1);
                R.s32(v0, R.u32(v0) + R.u32(s1));
                R.u64(s0, g.read<uint16_t>(R.u32(v0) + bearings));
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + travel));
                PES6_CALL(coarseDistance, 0xACB5C0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 48);
                if (!R(at))
                    goto checkTransition;
                R.u64(a0, g.read<uint16_t>(R.u32(s1) + facing));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0xACB5DC);

            checkTransition:
                R.u64(a0, R(s4));
                PES6_CALL(checkDribbleMotion, 0xACB5E4);
                R.u64(a0, R(s4));
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xACB5F0);
                if (R(v0))
                    return Result::Done;
                R.u64(a0, g.read<uint16_t>(player + queuedAction));
                R.s32(v1, 255);
                if (R(a0) != R(v1))
                    goto checkMotion;
                R.u64(v1, g.read<uint8_t>(player + countdown));
                if (R(v1))
                    goto checkMotion;
                R.s32(v1, g.read<uint32_t>(0x591E7C));
                if (!R(v1))
                    goto checkMotion;
                R.s32(v1, 19);
                g.write(player + actionClass, uint8_t(R.u32(v1)));
                delay(0xACB634);
                g.write(player + step, uint16_t(0));
                return Result::Done;

            predictOpponent:
                R.s32(v0, 0x590000u);
                R.u64(a1, g.read<uint8_t>(0x5926E4));
                R.s32(a0, ball());
                predict(R.u32(s1), R.u32(a1), false);
                c->f[12] = g.read<float>(R.u32(a0) + predictedX);
                c->f[13] = g.read<float>(R.u32(a0) + predictedZ);
                PES6_CALL(bearingBetween, 0xACBDD0);
                delay(0xACBDD8);
                R.u64(s0, R(v0) & 0xffff);
                PES6_BACK(0xACB424);
                goto placeTarget;

            startShield:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 111);
                R.s32(a2, 6);
                PES6_CALL(setMotion, 0xACBDE8);
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACBDF4);
                R.s32(v0, 0x44800000u);
                R.s32(v1, 3);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                g.write(player + step, uint16_t(R.u32(v1)));
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s4));
                PES6_CALL(slowDown, 0xACBE20);
                delay(0xACBE28);
                R.u64(v0, g.read<uint8_t>(player + actorId));
                PES6_BACK(0xACB5B0);
                goto checkAlignment;

            checkMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
                PES6_CALL(atMotionStart, 0xACBE30);
                if (!R(v0))
                    return Result::Done;
                R.u64(a0, R(s4));
                PES6_CALL(0xA0C730, 0xACBE40);
                if (R(v0))
                    goto clearMotion;
                R.s32(v0, g.read<uint32_t>(0x591E7C));
                if (R(v0))
                    goto clearMotion;
                R.s32(a0, g.read<uint32_t>(player + info));
                R.s32(a1, 111);
                R.s32(a2, 6);
                PES6_CALL(setMotion, 0xACBE68);
                R.s32(v0, 3);
                g.write(player + step, uint16_t(R.u32(v0)));
                R.s32(a0, g.read<uint32_t>(player + info));

            blendMotion:
                R.s32(a1, 4);
                PES6_CALL(setMotionBlend, 0xACBE7C);
                PES6_BACK(0xACB878);
                return Result::Done;

            clearMotion:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(a1, 0);
                R.s32(a2, 6);
                PES6_CALL(setMotion, 0xACBE94);
                delay(0xACBE9C);
                R.s32(a0, g.read<uint32_t>(player + info));
                PES6_BACK(0xACBE7C);
                goto blendMotion;
            }

            // Step 6. Aim at the goal centre. Approach from 128 units behind the ball.
            // s0 is the approach bearing, s1 the distance and s2 the kick bearing.
            Result approachKick()
            {
                R.u64(v0, g.read<uint8_t>(player + side));
                R.u64(a0, R(v0) ^ 0x1);
                PES6_CALL(0xB27650, 0xACB640);
                if (int32_t(R.u32(v0)) > 0)
                    goto lookAtOpponent;
                R.u64(a0, R(s4));
                R.u64(a1, 0);
                PES6_CALL(setAttentionMode, 0xACB654);
                delay(0xACB65C);
                R.u64(a0, R(s4));
                goto prepareApproach;

            lookAtOpponent:
                R.u64(v1, g.read<uint8_t>(player + side));
                R.s32(v0, 0x591E4F);
                R.u64(v1, R(v1) ^ 0x1);
                R.s32(v1, R.u32(v1) << 1);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(a1, g.read<uint8_t>(R.u32(v0)));
                R.u64(a0, R(s4));
                PES6_CALL(setAttentionTarget, 0xACB680);
                R.u64(a0, R(s4));

            prepareApproach:
                g.write(player + movementMode, uint8_t(0));
                PES6_CALL(0xAAC070, 0xACB68C);
                R.u64(a0, R(s4));
                PES6_CALL(0xA99200, 0xACB694);
                R.s32(v1, g.read<int16_t>(player + goalDirection));
                R.s32(v0, 0x46520000u);
                R.u64(v0, R(v0) | 0x6400);
                R.s32(a0, ball());
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[13] = 0;
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[12] = ps2::mul(c->f[0], c->f[1]);
                PES6_CALL(bearingToPoint, 0xACB6C0);
                R.u64(s0, R(v0) & 0xffff);
                R.s32(a1, 128);
                R.u64(a0, R(s0));
                PES6_CALL(offsetX, 0xACB6D0);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.s32(v1, ball());
                R.u64(a0, R(s0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = g.read<float>(R.u32(v1) + predictedX);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s2, std::bit_cast<uint32_t>(c->f[0]));
                R.s32(a1, 128);
                PES6_CALL(offsetZ, 0xACB6F8);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a0, R(s4));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.s32(v0, ball());
                c->f[2] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[1] = g.read<float>(R.u32(v0) + predictedZ);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                c->f[0] = ps2::sub(c->f[1], c->f[2]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(angleTo, 0xACB728);
                R.s32(v1, g.read<int16_t>(player + goalDirection));
                c->f[0] = std::bit_cast<float>(R.u32(s2));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(v0, 0x46520000u);
                c->f[12] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.u64(v0, R(v0) | 0x6400);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[14] = ps2::mul(c->f[0], c->f[1]);
                c->f[0] = std::bit_cast<float>(R.u32(s1));
                c->f[15] = 0;
                c->f[13] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                PES6_CALL(bearingBetween, 0xACB764);
                R.u64(a1, R(s2));
                R.u64(a2, R(s1));
                R.u64(s2, R(v0) & 0xffff);
                R.u64(a0, R(s4));
                PES6_CALL(distanceSquaredTo, 0xACB778);
                unsignedFloat(v0, 12, 0xACB78C);
                PES6_CALL_NOP(squareRoot, 0xACB7B0);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(s1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(at, R(s1) < 193);
                if (!R(at))
                    goto steer;

            checkMotion:
                R.s32(v0, g.read<uint32_t>(player + info));
                R.u64(v0, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (R(v0))
                    goto checkDistance;
                R.u64(at, R(s1) < 41);
                if (R(at))
                    goto checkAction;

            checkDistance:
                R.u64(at, R(s1) < 321);
                if (R(at))
                    goto shortApproach;
                R.u64(a1, R(s0));
                R.u64(a2, R(s2));
                R.u64(a0, R(s4));
                R.s32(a3, 5376);
                R.u64(t0, R(s1));
                PES6_CALL(0xAF8870, 0xACB808);
                delay(0xACB810);
                R.u64(a0, R(s4));
                goto changeAction;

            shortApproach:
                R.u64(a1, R(s0));
                R.u64(a2, R(s2));
                R.u64(a0, R(s4));
                R.s32(a3, 4352);
                R.u64(t0, R(s1));
                PES6_CALL(0xAA8B90, 0xACB828);

            checkAction:
                R.u64(a0, R(s4));

            changeAction:
                R.s32(a1, 3);
                PES6_CALL(testActionChange, 0xACB834);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    goto kick;
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    goto tryDribble;

            checkCarrier:
                R.u64(v1, g.read<uint8_t>(player + actorId));
                R.u64(v0, g.read<uint8_t>(carrier));
                if (R(v1) == R(v0))
                    goto prepareKick;
                R.s32(v0, 1);
                delay(0xACB870);
                g.write(player + step, uint16_t(R.u32(v0)));
                goto kick;

            steer:
                R.u64(a0, R(s2));
                R.u64(a1, R(s0));
                R.s32(a2, 16384);
                PES6_CALL(turnToward, 0xACBEAC);
                delay(0xACBEB4);
                R.u64(s2, R(v0) & 0xffff);
                PES6_BACK(0xACB7D0);
                goto checkMotion;

            tryDribble:
                R.u64(a0, R(s4));
                PES6_CALL(tryDribbleTransition, 0xACBEBC);
                if (R(v0))
                    return Result::Done;
                PES6_BACK(0xACB858);
                goto checkCarrier;

            prepareKick:
                R.u64(a1, R(s1));
                R.u64(a0, R(s4));
                R.s32(a2, 64);
                PES6_CALL(0xA0FC40, 0xACBEDC);
                if (!R(v0))
                    goto kick;
                R.u64(v1, g.read<uint16_t>(player + queuedAction));
                R.s32(v0, 255);
                if (R(v1) != R(v0))
                    goto commitQueue;
                R.s32(v0, 0x590000u);
                R.s32(v1, ball());
                R.u64(a0, g.read<uint8_t>(R.u32(v0) + 0x26DF));
                R.s32(v0, 2);
                g.write(R.u32(v1) + 0x65, uint8_t(R.u32(a0)));
                delay(0xACBF10);
                g.write(player + step, uint16_t(R.u32(v0)));
                goto kick;

            commitQueue:
                R.s32(a0, g.read<uint32_t>(player + info));
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0xACBF20);
                R.u64(a0, R(s4));
                PES6_CALL(applyQueuedAction, 0xACBF28);

            kick:
                R.u64(a0, R(s4));
                PES6_CALL(startKick, 0xACBF30);
                PES6_BACK(0xACB878);
                return Result::Done;
            }
        };

        Result controlBall(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 0x80, 0x70, 7, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            ControlBall action{g, g.ctx(), {g.ctx()}, player};
            action.R.s32(a1, 1);
            action.R.u64(s4, action.R(a0));
            if (action.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0xACBF60);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass0Rewrites()
    {
        Rewrite r{"Pes6Player_ControlBall", "class0", 0xACA520, controlBall,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
