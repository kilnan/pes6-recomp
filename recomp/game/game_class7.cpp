// The resident actor loop 0x27AB50 -> 0x27ADB0 blends controllers -> 0x1314F0
// advances a clip -> 0x130370 picks an interval -> 0x130BC0/0x1304E0 load keys
// -> 0x1316F0 interpolates the pose. Upstream, 0xACFAB0 dispatches class 7 here
// in game.ovl. Motion changes go through the table, including frame remapping.
//
// Player at 58E5B0 + id*240 (offsets hex). +04 points to animation info
// (+30 motion, +38 frame). +18 is the sub-action, +1A the queued action.
// +1C speed, +26 facing and +28 travel are distinct. +6C/+70 hold the float
// aim, copied to +88/+8C. The range test uses truncated coordinates, while
// angleTo takes floats. +90 is clamped against speed limits reduced by 12
// per point of +5C. +10C/+110 are the bearing and distance measure to the ball.
// s3 holds the player, s4 the squared aim distance, s6 initially the ball distance.
// The upper part of the 0x100-byte frame holds X/Z outputs for bearing tests.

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
            step = 0x18,
            queuedAction = 0x1A,
            speed = 0x1C,
            savedSpeed = 0x20,
            facing = 0x26,
            travel = 0x28,
            desiredTravel = 0x2C,
            brakingTurn = 0x2E,
            desiredFacing = 0x30,
            turnTarget = 0x34,
            turnStep = 0x38,
            strideMode = 0x3A,
            turnTimer = 0x41,
            savedHeading = 0x42,
            speedAdjustment = 0x5C,
            countdown = 0x62,
            movementMode = 0x66,
            aimX = 0x6C,
            aimZ = 0x70,
            savedAimX = 0x88,
            savedAimZ = 0x8C,
            targetSpeed = 0x90,
            aimBearing = 0xA0,
            commands = 0xB0,
            pendingCommands = 0xB8,
            posX = 0xE0,
            posY = 0xE4,
            posZ = 0xE8,
            ballBearing = 0x10C,
            ballDistance = 0x110,
            goalDistance = 0x11C,
            nearThreshold = 0x1CC,
            beyondLine = 0x203,
        };

        enum Routine : uint32_t
        {
            clampFrame = 0x207BE0,
            atMotionStart = 0x207D10,
            switchMotion = 0x208970,
            setMotion = 0x209A00,
            sampleMovement = 0x930240,
            sampleAction = 0x937180,
            steerLocomotion = 0x97C490,
            updateTransition = 0x97CC00,
            testIntervention = 0x97CD90,
            updateFreeRun = 0x97CF20,
            updateFreeJog = 0x97D840,
            headingDistance = 0x9B3070,
            coarseDistance = 0x9B30B0,
            turnAtTickRate = 0x9B3220,
            turnToward = 0x9B32D0,
            distanceSquaredTo = 0x9B33A0,
            angleTo = 0x9B3480,
            updateTurn = 0xA11DD0,
            minSigned = 0xA13E50,
            slowDown = 0xB00970,
        };

        struct Movement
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

            // Squad attributes at 592980 + team*6900 + slot*348. Keep the
            // intermediate slot and team offsets that reach the scaling call.
            void scaleAttribute(uint32_t offset, int scale, uint32_t site)
            {
                R.s32(a1, scale);
                R.s32(a2, byte(team) * 105);
                R.s32(v1, 0x592980 + (R.u32(a2) << 8));
                R.s32(v0, g.read<uint8_t>(R.u32(v1) + byte(slot) * 0x348 + offset));
                R.u64(a0, R(v0) & 0x7f);
                delay(site);
            }

            // The facing and travel paths test the same restart codes in
            // different orders. Keep the last constant tested in v0.
            bool restartBearing(int first)
            {
                R.s32(v0, 0x590000);
                R.s32(v1, first);
                const int restart = g.read<uint8_t>(0x591F24);
                R.s32(a0, restart);
                if (restart == first)
                    return true;
                R.s32(v0, 3);
                if (restart == 3)
                    return true;
                const int other = first == 1 ? 6 : 1;
                R.s32(v0, other);
                if (restart == other)
                    return true;
                R.s32(v0, 2);
                return restart == 2;
            }

            // Seven sub-actions use the same test behind the goal line. Within
            // 256 units of a post, aim at x=0 on the same side of that post.
            // Truncate before taking magnitudes, keeping the EE wrap at INT_MIN.
            static int32_t magnitude(float coordinate)
            {
                const int32_t n = ps2::truncToInt(coordinate);
                return n > 0 ? n : int32_t(0u - uint32_t(n));
            }

            bool aimAroundPost()
            {
                constexpr uint32_t goalLine = 0x46526400, post = 0x446DC000;
                c->f[2] = g.read<float>(player + posZ);
                R.s32(v1, magnitude(c->f[2]));
                R.u64(a1, R(v0) & 0xffff);
                c->f[1] = ps2::fromInt(magnitude(g.read<float>(player + posX)));
                R.s32(v0, goalLine);
                c->f[0] = std::bit_cast<float>(goalLine);
                if (R.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return false;

                const float postZ = std::bit_cast<float>(post);
                c->f[1] = ps2::sub(ps2::fromInt(int32_t(R.u32(v1))), postZ);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                R.s32(v0, magnitude(c->f[1]));
                R.u64(at, R.s(v0) < 257);
                if (!R(at))
                    return false;

                const int offset = R.compare(FPU_C_OLT_S(c->f[1], 0.0f)) ? -256 : 256;
                const int sideSign = R.compare(FPU_C_OLT_S(c->f[2], 0.0f)) ? -1 : 1;
                R.s32(v1, offset);
                R.s32(v0, post);
                R.u64(a0, R(s3));
                c->f[12] = 0.0f;
                c->f[2] = ps2::fromInt(sideSign);
                c->f[1] = postZ;
                const float targetZ = ps2::mul(ps2::add(postZ, ps2::fromInt(offset)), c->f[2]);
                const int32_t z = ps2::truncToInt(targetZ);
                c->f[0] = std::bit_cast<float>(z);
                c->f[13] = ps2::fromInt(z);
                return true;
            }

            // movn copies the full vector, even though the product only uses
            // the signed low word. Mirrored clips reverse the turning increment.
            void mirroredTurn(int amount)
            {
                R.s32(v1, 1);
                R.s32(v0, -1);
                R.s32(a0, g.read<uint8_t>(word(info) + 0x2D));
                if (R(a0))
                    SET_GPR_VEC(c, v1, g.reg128(v0));
                multiply(amount, v1, v1);
            }

            Result dispatch()
            {
                R.s32(v0, 2);
                R.u64(s3, R(a0));
                R.u64(s1, 0);
                g.write<uint8_t>(player + movementMode, 2);
                PES6_CALL(0x27A5F0, 0x97DF58);
                R.u64(v0, R(v0) & 0xff);
                if (!R(v0))
                {
                    R.u64(a0, R(s3));
                    R.s32(a1, 1);
                    PES6_CALL(0x27A600, 0x97DF70);
                }

                const int32_t x = ps2::truncToInt(g.read<float>(player + aimX));
                const int32_t z = ps2::truncToInt(g.read<float>(player + aimZ));
                c->f[1] = std::bit_cast<float>(x);
                c->f[0] = std::bit_cast<float>(z);
                R.s32(a1, x);
                R.s32(a2, z);
                R.u64(a0, R(s3));
                PES6_CALL(distanceSquaredTo, 0x97DF90);
                R.s32(v1, half(queuedAction));
                R.u64(s4, R(v0));
                R.s32(v0, 255);
                if (R(v1) != 255)
                    g.write<uint16_t>(player + queuedAction, 255);
                R.s32(s6, word(ballDistance));
                c->f[0] = g.read<float>(player + aimX);
                R.u64(a0, R(s3));
                R.s32(a1, -100);
                g.write(player + savedAimX, c->f[0]);
                c->f[0] = g.read<float>(player + aimZ);
                g.write(player + savedAimZ, c->f[0]);
                PES6_CALL(0xA99360, 0x97DFC4);

                // Only the matching comparison's likely slot executes.
                R.s32(v0, half(step));
                switch (R.u32(v0))
                {
                case 12:
                    R.s32(v1, 12);
                    return prepareRun();
                case 1:
                    R.s32(v1, 1);
                    return followAim();
                case 4:
                    R.s32(v1, 4);
                    delay(0x97E0B8);
                    R.s32(v1, word(info));
                    return startTravelTurn();
                case 5:
                    R.s32(v1, 5);
                    return brakeAndTurn();
                case 7:
                    R.s32(v1, 7);
                    delay(0x97E0A0);
                    R.u64(a0, R(s3));
                    return switchLocomotion();
                case 8:
                    R.s32(v1, 8);
                    delay(0x97E094);
                    R.u64(a0, R(s3));
                    return advanceMotion();
                case 10:
                    R.s32(v1, 10);
                    delay(0x97E088);
                    R.u64(a0, R(s3));
                    return updateApproach();
                case 11:
                    R.s32(v1, 11);
                    delay(0x97E07C);
                    R.u64(a0, R(s3));
                    return alignFacing();
                case 64:
                    R.s32(v1, 64);
                    delay(0x97E070);
                    R.s32(a0, word(info));
                    return remapRunCycle();
                case 23:
                    R.s32(v1, 23);
                    delay(0x97E064);
                    R.s32(a0, word(info));
                    return changeStride();
                case 13:
                    R.s32(v1, 13);
                    delay(0x97E058);
                    R.u64(a0, R(s3));
                    return adjustApproachSpeed();
                case 27:
                    R.s32(v1, 27);
                    delay(0x97E04C);
                    R.u64(a0, R(s3));
                    return trackMotionBearing();
                case 28:
                    R.s32(v1, 28);
                    delay(0x97E040);
                    R.s32(a1, byte(side));
                    return setSideTarget();
                case 29:
                    R.s32(v1, 29);
                    return followSideTarget();
                case 32:
                    R.s32(v1, 32);
                    delay(0x97E028);
                    R.u64(a1, R(s4));
                    return freeRun();
                case 33:
                    R.s32(v1, 33);
                    delay(0x97E01C);
                    R.u64(a1, R(s4));
                    return continueFreeRun();
                case 40:
                    R.s32(v1, 40);
                    delay(0x97E010);
                    R.u64(a1, R(s4));
                    return freeJog();
                case 26:
                    R.s32(v1, 26);
                    delay(0x97E004);
                    R.s32(a0, half(turnTarget));
                    return turnToHeading();
                case 48:
                    R.s32(v1, 48);
                    delay(0x97DFF8);
                    R.s32(v0, half(turnTarget));
                    return turnAtRate();
                case 49:
                    R.s32(v1, 49);
                    delay(0x97DFEC);
                    R.s32(a0, half(facing));
                    return finishTurn();
                case 9:
                    R.s32(v1, 9);
                    delay(0x97DFE0);
                    R.u64(a0, R(s3));
                    return brakeToHeading();
                case 128:
                    R.s32(v1, 128);
                    return applyActionMotion();
                default:
                    R.s32(v1, 12);
                    R.s32(v0, 128);
                    g.write<uint16_t>(player + strideMode, 128);
                    return prepareRun();
                }
            }

            // 0x97E0E0  Step 12
            Result prepareRun()
            {
                scaleAttribute(0x6A, 20, 0x97E128);
                PES6_CALL_NOP(0x288670, 0x97E128);
                g.write<uint8_t>(player + 0x5F, R.u32(v0));
                scaleAttribute(0x6C, 50, 0x97E17C);
                PES6_CALL_NOP(0x288670, 0x97E17C);
                g.write<uint8_t>(player + 0x61, R.u32(v0));
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1F24));
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                    goto L97E1C8;
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                    goto L97E1C8;
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                    goto L97E1C8;
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto L97E1C8;
                R.s32(v0, half(ballBearing));
                goto L97E208;

            L97E1C8:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L97E208;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 252);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 248);
                PES6_CALL(0xB798F0, 0x97E1E4);
                c->f[12] = g.read<float>(g.sp() + 0xFC);
                c->f[13] = g.read<float>(g.sp() + 0xF8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x97E1F4);
                R.u64(v0, R(v0) & 0xffff);

            L97E208:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.s32(v0, 255);
                g.write<uint8_t>(player + 0x4A, R.u32(v0));
                c->f[12] = g.read<float>(player + aimX);
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x97E21C);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v0, word(speed));
                R.u64(v0, R.s(v0) < 2048);
                if (R(v0))
                {
                    R.s32(v0, half(desiredTravel));
                    delay(0x981334);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0x97E238);
                    goto L97E238;
                }

            L97E238:
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 2816);
                R.s32(v0, word(targetSpeed));
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(v0, R.s(v0) < R.s(v1));
                if (R(v0))
                    g.write<uint32_t>(player + targetSpeed, R.u32(v1));

                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 6400);
                R.s32(v0, word(targetSpeed));
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at))
                    goto L98133C;
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                    goto L98133C;

            L97E298:
                g.write<uint32_t>(player + posY, 0);
                R.s32(s1, 1);
                g.write<uint8_t>(player + turnTimer, 0);
                g.write<uint8_t>(player + countdown, 0);
                setStep(R.u32(s1));
                return followAim();

            L98133C:
                delay(0x98133C);
                g.write<uint32_t>(player + targetSpeed, R.u32(v1));
                PES6_BACK(0x97E298);
                goto L97E298;
            }

            // 0x97E2AC  Step 1. Actor ID and tick parity alternate the
            // bearing update between facing the ball and aiming at the run target.
            Result followAim()
            {
                R.u64(a0, R(s3));
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x97E2B0);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(a0, word(targetSpeed));
                R.s32(v1, 12 * R.u32(a1));
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(minSigned, 0x97E2D0);
                R.s32(a1, byte(speedAdjustment));
                R.u64(a0, R(v0));
                R.s32(v1, 4864);
                R.s32(v0, 12 * R.u32(a1));
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(0xA1FE80, 0x97E2F0);
                R.u64(s0, R(v0));
                R.s32(v1, byte(actorId));
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(a0, R(v0) & 0x1);
                R.u64(v0, R(v1) & 0x1);
                if (R.s(v1) >= 0)
                    goto L97E320;
                if (!R(v0))
                    goto L97E320;
                R.s32(v0, R.u32(v0) - 2);

            L97E320:
                if (R(a0) == R(v0))
                    goto L981344;
                if (R(s1))
                    goto L981344;
                if (restartBearing(1))
                    goto L97E370;
                R.s32(v0, half(ballBearing));
                goto L97E3B0;

            L981344:
                c->f[12] = g.read<float>(player + aimX);
                R.s32(s1, half(desiredFacing));
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x981350);
                if (aimAroundPost())
                {
                    PES6_CALL(angleTo, 0x981464);
                    goto L98146C;
                }
                goto L981474;

            L97E370:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L97E3B0;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 244);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 240);
                PES6_CALL(0xB798F0, 0x97E38C);
                c->f[12] = g.read<float>(g.sp() + 0xF4);
                c->f[13] = g.read<float>(g.sp() + 0xF0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x97E39C);
                R.u64(v0, R(v0) & 0xffff);

            L97E3B0:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(s1, R(v0) & 0xffff);
                R.s32(s2, half(aimBearing));

            L97E3BC:
                g.write<uint16_t>(player + desiredTravel, R.u32(s2));
                R.s32(v1, 295);
                R.s32(a0, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(v1))
                {
                    delay(0x97E3CC);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(sampleMovement, 0x97EB20);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97EB28);
                    if (R(v0))
                    {
                        delay(0x97EB30);
                        R.s32(a0, word(info));
                        PES6_CALL_NOP(0x208610, 0x9815D4);
                        R.s32(a2, word(info));
                        R.s32(v0, 0x590000u);
                        R.s32(v1, 32);
                        R.s32(a0, g.read<uint8_t>(R.u32(a2) + 0x2D));
                        R.u64(a0, R(a0) ^ 0x1);
                        g.write<uint8_t>(R.u32(a2) + 0x2D, R.u32(a0));
                        R.s32(a0, half(turnTarget));
                        g.write<uint16_t>(player + travel, R.u32(a0));
                        g.write<uint16_t>(player + savedHeading, R.u32(a0));
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                        R.s32(v0, R.u32(v0) >> 1);
                        g.write<uint8_t>(player + countdown, R.u32(v0));
                        setStep(R.u32(v1));
                        R.s32(a0, word(info));
                        R.s32(a1, 6);
                        PES6_CALL(0x207390, 0x981614);
                        PES6_BACK(0x97EB38);
                        goto L97EB38;
                    }
                    goto L97EB38;
                }
                R.s32(v1, 898);
                if (R(v0) == R(v1))
                    goto L97EB00;
                R.s32(v1, 899);
                if (R(v0) == R(v1))
                    goto L97EB00;
                R.s32(v1, 192);
                if (R(v0) == R(v1))
                    goto L97EAB0;
                R.s32(v1, 922);
                if (R(v0) == R(v1))
                    goto L97EAB0;
                R.s32(v1, 107);
                if (R(v0) == R(v1))
                {
                    R.s32(s2, half(turnTarget));
                    R.s32(a0, half(facing));
                    R.s32(s0, half(turnStep));
                    R.u64(a1, R(s2));
                    PES6_CALL(headingDistance, 0x97EA2C);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s0) < R.s(v0));
                    if (!R(at))
                    {
                        g.write<uint16_t>(player + facing, R.u32(s2));
                        goto L97EA6C;
                    }
                    mirroredTurn(s0);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97EA6C;
                }
                R.s32(v1, 190);
                if (R(v0) == R(v1))
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 182);
                    PES6_CALL(switchMotion, 0x97E9F4);
                    R.s32(v0, 0x590000u);
                    R.s32(v1, 8);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                    R.u64(a0, R(s3));
                    R.s32(v0, R.u32(v0) >> 1);
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    setStep(R.u32(v1));
                    PES6_CALL(testIntervention, 0x97EA14);
                    return Result::Done;
                }
                R.s32(v1, 200);
                if (R(v0) == R(v1))
                {
                    R.s32(v0, byte(turnTimer));
                    if (!R(v0))
                        return adjustSpeed();
                    R.s32(v0, R.u32(v0) + 1);
                    g.write<uint8_t>(player + turnTimer, R.u32(v0));
                    R.s32(a1, half(facing));
                    R.s32(a2, half(turnStep));
                    R.s32(a0, half(turnTarget));
                    PES6_CALL(turnToward, 0x97E910);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s3));
                    PES6_CALL(sampleMovement, 0x97E91C);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E924);
                    if (!R(v0))
                        goto L97E9E4;
                    g.write<uint8_t>(player + countdown, 0);
                    R.u64(a1, 0);
                    R.s32(a0, word(info));
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x97E940);
                    R.s32(v1, word(info));
                    R.s32(v0, 6);
                    g.write<uint8_t>(R.u32(v1) + 0x2D, 0);
                    R.s32(v1, half(turnTarget));
                    g.write<uint16_t>(player + travel, R.u32(v1));
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    R.s32(v1, byte(0x201));
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        goto L97E9D8;
                    }
                    R.s32(v0, 5);
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                        goto L97E9D8;
                    }
                    R.s32(v0, 4);
                    if (R(v1) == R(v0))
                        goto L97E9B8;
                    R.s32(v0, 1);
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                        goto L97E9D8;
                    }
                    if (!R(v1))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                        goto L97E9D8;
                    }
                    goto L97E9B8;
                }
                R.s32(v1, 20);
                if (R(v0) == R(v1))
                    goto L97E8C4;
                R.s32(v1, 17);
                if (R(v0) == R(v1))
                    goto L97E8C4;
                R.s32(v1, 18);
                if (R(v0) == R(v1))
                {
                    delay(0x97E444);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(sampleMovement, 0x97E894);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E89C);
                    if (!R(v0))
                        goto L97E8B4;
                    R.s32(a0, word(info));
                    PES6_CALL(0x208610, 0x97E8AC);
                    goto L97E8B4;
                }
                R.s32(v1, 197);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 196);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 195);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 194);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 45);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 43);
                if (R(v0) == R(v1))
                    return selectTurn();
                R.s32(v1, 697);
                if (R(v0) == R(v1))
                    goto L97E7C4;
                R.s32(v1, 693);
                if (R(v0) == R(v1))
                    goto L97E7C4;
                R.s32(v1, 695);
                if (R(v0) == R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                    g.write<uint8_t>(player + turnTimer, R.u32(v0));
                    R.s32(a1, half(facing));
                    R.s32(a2, half(turnStep));
                    R.s32(a0, half(turnTarget));
                    PES6_CALL(turnToward, 0x97E790);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s3));
                    PES6_CALL(sampleMovement, 0x97E79C);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E7A4);
                    if (R(v0))
                    {
                        g.write<uint8_t>(player + turnTimer, 0);
                        R.s32(a0, word(info));
                        PES6_CALL(0x208610, 0x981558);
                        R.s32(a0, word(info));
                        R.s32(a1, 6);
                        PES6_CALL(0x207390, 0x981564);
                        PES6_BACK(0x97E7B4);
                        goto L97E7B4;
                    }
                    goto L97E7B4;
                }
                R.s32(v1, 698);
                if (R(v0) == R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                    g.write<uint8_t>(player + turnTimer, R.u32(v0));
                    R.s32(a1, half(facing));
                    R.s32(a2, half(turnStep));
                    R.s32(a0, half(turnTarget));
                    PES6_CALL(turnToward, 0x97E748);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s3));
                    PES6_CALL(sampleMovement, 0x97E754);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E75C);
                    if (R(v0))
                    {
                        g.write<uint8_t>(player + turnTimer, 0);
                        R.s32(a0, word(info));
                        PES6_CALL(0x208610, 0x98153C);
                        R.s32(a0, word(info));
                        R.s32(a1, 4);
                        PES6_CALL(0x207390, 0x981548);
                        PES6_BACK(0x97E76C);
                        goto L97E76C;
                    }
                    goto L97E76C;
                }
                R.s32(v1, 707);
                if (R(v0) == R(v1))
                {
                    delay(0x97E4C8);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(sampleAction, 0x97E704);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E70C);
                    if (!R(v0))
                    {
                        delay(0x97E714);
                        R.u64(a0, R(s3));
                        PES6_CALL_NOP(testIntervention, 0x98152C);
                        return Result::Done;
                    }
                    R.s32(a0, word(info));
                    R.u64(a1, 0);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x97E724);
                    return adjustSpeed();
                }
                R.s32(v1, 289);
                if (R(v0) == R(v1))
                {
                    delay(0x97E4D4);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(sampleMovement, 0x97E694);
                    R.s32(a0, half(turnTarget));
                    R.u64(a1, R(s2));
                    PES6_CALL(coarseDistance, 0x97E6A0);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(v0, R.s(v0) < 40);
                    if (R(v0))
                    {
                        delay(0x97E6B0);
                        R.s32(a0, word(info));
                        PES6_CALL_NOP(atMotionStart, 0x97E6CC);
                        if (!R(v0))
                        {
                            delay(0x97E6D4);
                            R.u64(a0, R(s3));
                            goto L98151C;
                        }
                        R.s32(a0, word(info));
                        PES6_CALL(0x208610, 0x97E6DC);
                        R.s32(v1, word(info));
                        R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                        R.u64(v0, R(v0) ^ 0x1);
                        g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                        R.s32(v0, half(turnTarget));
                        g.write<uint16_t>(player + travel, R.u32(v0));
                        g.write<uint16_t>(player + savedHeading, R.u32(v0));
                        return adjustSpeed();
                    }
                    R.s32(a0, word(info));
                    R.s32(a1, 4);
                    PES6_CALL(0x207390, 0x97E6BC);
                    return adjustSpeed();
                }
                R.s32(v1, 288);
                if (R(v0) == R(v1))
                {
                    delay(0x97E4E0);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(sampleMovement, 0x97E638);
                    R.s32(a0, half(turnTarget));
                    R.u64(a1, R(s2));
                    PES6_CALL(coarseDistance, 0x97E644);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 40);
                    if (!R(at))
                    {
                        R.s32(a0, word(info));
                        R.s32(a1, 4);
                        PES6_CALL(0x207390, 0x9814FC);
                        delay(0x981504);
                        g.write<uint8_t>(player + turnTimer, 0);
                        PES6_BACK(0x97EB48);
                        return adjustSpeed();
                    }
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E65C);
                    if (!R(v0))
                    {
                        delay(0x97E664);
                        R.u64(a0, R(s3));
                        PES6_CALL_NOP(testIntervention, 0x98150C);
                        return Result::Done;
                    }
                    R.s32(a0, word(info));
                    PES6_CALL(0x208610, 0x97E66C);
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    R.u64(v0, R(v0) ^ 0x1);
                    g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                    R.s32(v0, half(facing));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    g.write<uint16_t>(player + savedHeading, R.u32(v0));
                    return adjustSpeed();
                }
                R.s32(v1, 184);
                if (R(v0) == R(v1))
                {
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, -1);
                    R.s32(v0, half(turnStep));
                    R.s32(a0, 1);
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a0, R(s3));
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_CALL(sampleMovement, 0x97E5E8);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E5F0);
                    if (!R(v0))
                    {
                        delay(0x97E5F8);
                        R.u64(a0, R(s3));
                        PES6_CALL_NOP(testIntervention, 0x9814EC);
                        return Result::Done;
                    }
                    R.s32(a0, word(info));
                    PES6_CALL(0x208610, 0x97E600);
                    R.s32(a0, word(info));
                    R.s32(a1, 6);
                    PES6_CALL(0x207390, 0x97E60C);
                    R.s32(v0, half(facing));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    g.write<uint16_t>(player + savedHeading, R.u32(v0));
                    R.s32(v1, word(info));
                    R.s32(v0, g.read<uint8_t>(R.u32(v1) + 0x2D));
                    R.u64(v0, R(v0) ^ 0x1);
                    g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(v0));
                    g.write<uint8_t>(player + turnTimer, 0);
                    return adjustSpeed();
                }
                R.s32(v1, 186);
                if (R(v0) == R(v1))
                {
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, -1);
                    R.s32(v0, half(turnStep));
                    R.s32(a0, 1);
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a0, R(s3));
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_CALL(sampleMovement, 0x97E584);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E58C);
                    if (!R(v0))
                    {
                        delay(0x97E594);
                        R.u64(a0, R(s3));
                        PES6_CALL_NOP(testIntervention, 0x9814DC);
                        return Result::Done;
                    }
                    R.s32(a0, word(info));
                    PES6_CALL(0x208610, 0x97E59C);
                    R.s32(a0, word(info));
                    R.s32(a1, 6);
                    PES6_CALL(0x207390, 0x97E5A8);
                    R.s32(v0, half(facing));
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    g.write<uint16_t>(player + savedHeading, R.u32(v0));
                    g.write<uint8_t>(player + turnTimer, 0);
                    return adjustSpeed();
                }
                R.s32(v1, 185);
                if (R(v0) == R(v1))
                {
                    R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, -1);
                    R.s32(v0, half(turnStep));
                    R.s32(a0, 1);
                    if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                    multiply(v0, a0, v1);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a0, R(s3));
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_CALL(sampleMovement, 0x97E538);
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97E540);
                    if (!R(v0))
                    {
                        delay(0x97E548);
                        R.u64(a0, R(s3));
                        PES6_CALL_NOP(testIntervention, 0x9814CC);
                        return Result::Done;
                    }
                    R.u64(a0, R(s3));
                    PES6_CALL(0xAF7010, 0x97E550);
                    return adjustSpeed();
                }
                R.s32(v0, word(speed));
                return compareStoppingDistance();

            L98146C:
                R.u64(v0, R(v0) & 0xffff);
                goto L9814B0;

            L981474:
                if (restartBearing(6))
                    goto L9814BC;

            L9814AC:
                R.u64(v0, R(a1) & 0xffff);

            L9814B0:
                R.u64(s2, R(v0) & 0xffff);
                delay(0x9814B4);
                g.write<uint32_t>(player + aimBearing, R.u32(s2));
                PES6_BACK(0x97E3BC);
                goto L97E3BC;

            L97EB38:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97EB38);
                return Result::Done;

            L97EB00:
                R.s32(a1, half(desiredFacing));
                R.u64(a0, R(s3));
                R.s32(a2, 1);
                PES6_CALL(updateTurn, 0x97EB08);
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97EB10);
                return Result::Done;

            L97EAB0:
                R.s32(a1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.s32(v1, -1);
                R.s32(v0, half(turnStep));
                R.s32(a0, 1);
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, v1);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xffff);
                R.u64(a0, R(s3));
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));
                PES6_CALL(sampleMovement, 0x97EAD8);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97EAE0);
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    R.u64(a1, 0);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x9815B4);
                    R.s32(v1, half(turnTarget));
                    R.s32(v0, 4);
                    g.write<uint16_t>(player + travel, R.u32(v1));
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    delay(0x9815CC);
                    setStep(R.u32(v0));
                    PES6_BACK(0x97EAF0);
                    goto L97EAF0;
                }

            L97EAF0:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97EAF0);
                return Result::Done;

            L97EA6C:
                R.s32(v0, 0x590000u);
                R.s32(v1, 255);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                R.u64(a0, R(s3));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(v0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(sampleMovement, 0x97EA88);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97EA90);
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    R.s32(a1, 692);
                    R.u64(a2, 0);
                    PES6_CALL(0x209540, 0x98158C);
                    R.s32(a0, word(info));
                    R.s32(a1, 4);
                    PES6_CALL(0x207390, 0x981598);
                    g.write<uint8_t>(player + countdown, 0);
                    R.s32(v0, 128);
                    delay(0x9815A8);
                    g.write<uint16_t>(player + strideMode, R.u32(v0));
                    PES6_BACK(0x97EB48);
                    return adjustSpeed();
                }
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                return adjustSpeed();

            L97E9E4:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E9E4);
                return Result::Done;

            L97E9D8:
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(v0, 5);
                setStep(R.u32(v0));
                goto L97E9E4;

            L97E9B8:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L97E9D8;

            L97E8C4:
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 704);
                PES6_CALL(switchMotion, 0x97E8C8);
                R.s32(v0, 0x590000u);
                R.s32(v1, 8);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.u64(a0, R(s3));
                R.s32(v0, R.u32(v0) >> 3);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                setStep(R.u32(v1));
                PES6_CALL(testIntervention, 0x97E8E8);
                return Result::Done;

            L97E8B4:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E8B4);
                return Result::Done;

            L97E7C4:
                R.s32(a0, half(turnTarget));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0x97E7C8);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 25);
                if (R(at))
                {
                    g.write<uint16_t>(player + turnTarget, R.u32(s2));
                    R.s32(a1, half(turnTarget));
                    R.u64(a0, R(s3));
                    PES6_CALL(0xB046A0, 0x981578);
                    PES6_BACK(0x97E7E0);
                    goto L97E7E0;
                }

            L97E7E0:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x97E7E0);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97E7E8);
                if (!R(v0))
                    goto L97E800;
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0x97E7F8);

            L97E800:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E800);
                return Result::Done;

            L97E7B4:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E7B4);
                return Result::Done;

            L97E76C:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E76C);
                R.u64(ra, g.read<uint64_t>(g.sp() + 0x90));
                return Result::Done;

            L98151C:
                PES6_CALL_NOP(testIntervention, 0x98151C);
                return Result::Done;

            L9814BC:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x9814BC);
                delay(0x9814C4);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x9814AC);
                goto L9814AC;
            }

            // 0x97E810
            Result selectTurn()
            {
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 4864);
                R.u64(a0, R(s0));
                R.s32(v1, 12 * R.u32(a1));
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(0xA1FE80, 0x97E828);
                R.s32(a1, half(turnTarget));
                R.u64(a0, R(s3));
                R.u64(a2, R(v0));
                PES6_CALL(0xAB4A60, 0x97E838);
                if (R(v0))
                    return adjustSpeed();
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97E848);
                R.s32(v1, word(speed));
                R.s32(a1, g.read<int16_t>(player + nearThreshold));
                multiply(v1, v1, a0);
                R.s32(v1, 0x2AAA0000u);
                R.u64(v1, R(v1) | 0xaaab);
                multiply(v1, a0);
                R.s32(a0, R.u32(a0) >> 31);
                R.u64(v1, c->hi);
                R.s32(v1, int32_t(R.u32(v1)) >> 9);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(v1, R.u32(a1) + R.u32(v1));
                R.u64(at, R(v1) < R(s4));
                if (!R(at))
                    return adjustSpeed();
                return Result::Done;
            }

            // 0x97EB48
            Result adjustSpeed()
            {
                R.s32(v0, word(speed));
                return compareStoppingDistance();
            }

            // 0x97EB4C
            Result compareStoppingDistance()
            {
                // Add speed squared / 3072 to the signed proximity threshold.
                // The reciprocal multiply also leaves HI/LO for the next call.
                R.s32(a0, g.read<int16_t>(player + nearThreshold));
                multiply(v0, v0, v1);
                R.s32(v0, 0x2AAA0000u);
                R.u64(v0, R(v0) | 0xaaab);
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 9);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(a0) + R.u32(v0));
                R.u64(v0, R(s4) < R(v0));
                if (R(v0))
                {
                    R.u64(a1, R(s1));
                    R.u64(a0, R(s3));
                    g.write<uint32_t>(player + pendingCommands, 0);
                    PES6_CALL(0x97A6D0, 0x981628);
                    R.s32(v0, 11);
                    delay(0x981634);
                    setStep(R.u32(v0));
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.u64(a0, R(s2));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0x97EB88);
                R.s32(a0, word(info));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(v0, 276);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    R.s32(v0, byte(turnTimer));
                    if (R(v0))
                    {
                        R.s32(a0, half(turnTarget));
                        R.s32(a1, half(facing));
                        R.s32(a2, 4096);
                        PES6_CALL(turnAtTickRate, 0x981748);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        R.s32(a0, word(speed));
                        R.s32(v0, 0x51EB0000u);
                        R.u64(v0, R(v0) | 0x851f);
                        R.s32(v1, R.u32(a0) << 4);
                        R.s32(a0, R.u32(v1) - R.u32(a0));
                        R.s32(v1, R.u32(a0) << 2);
                        R.s32(v1, R.u32(v1) - R.u32(a0));
                        R.s32(v1, R.u32(v1) << 1);
                        multiply(v0, v1);
                        R.s32(v1, R.u32(v1) >> 31);
                        R.u64(v0, c->hi);
                        R.s32(v0, int32_t(R.u32(v0)) >> 5);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        g.write<uint32_t>(player + speed, R.u32(v0));
                        R.s32(a0, word(info));
                        PES6_CALL(atMotionStart, 0x981790);
                        if (R(v0))
                            goto L9817CC;
                        R.s32(v0, word(speed));
                        R.u64(at, R.s(v0) < 257);
                        if (R(at))
                            goto L9817CC;
                        R.s32(v0, 0x590000u);
                        R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                        g.write<uint8_t>(player + turnTimer, R.u32(v0));
                        R.s32(v0, byte(countdown));
                        R.s32(v0, R.u32(v0) + 1);
                        delay(0x9817C4);
                        g.write<uint8_t>(player + countdown, R.u32(v0));
                        PES6_BACK(0x97F170);
                        return compareTravel();
                    }
                    goto L97F148;
                }
                R.s32(v0, 182);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, g.read<uint32_t>(R.u32(a0) + 0x4));
                    c->f[0] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1));
                    R.s32(v0, R.u32(v0) << 1);
                    c->f[1] = std::bit_cast<float>(R.u32(v0));
                    c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                    R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                    if (c->fcr31 & 0x800000)
                    {
                        R.s32(a0, half(turnTarget));
                        R.s32(a1, half(facing));
                        R.s32(a2, 4096);
                        PES6_CALL(turnAtTickRate, 0x9816B0);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        R.s32(v1, 4864);
                        R.s32(v0, half(turnTarget));
                        R.u64(a0, R(s3));
                        g.write<uint16_t>(player + travel, R.u32(v0));
                        R.s32(a2, byte(speedAdjustment));
                        R.s32(a1, R.u32(a2) << 1);
                        R.s32(v0, R.u32(a2) >> 1);
                        R.s32(a1, R.u32(a1) + R.u32(a2));
                        R.s32(a2, R.u32(v0) + 16);
                        R.s32(v0, R.u32(a1) << 2);
                        R.s32(a1, R.u32(v1) - R.u32(v0));
                        PES6_CALL(0xAFB7C0, 0x9816E4);
                        R.s32(v1, word(info));
                        R.s32(v0, 0x40000000u);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                        R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                        if (c->fcr31 & 0x800000)
                            goto L98172C;
                        R.s32(v0, 0x40C00000u);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                        if (!(c->fcr31 & 0x800000))
                            goto L98172C;
                        R.s32(v0, word(speed));
                        R.s32(v0, R.u32(v0) + 128);
                        g.write<uint32_t>(player + speed, R.u32(v0));
                        goto L98172C;
                    }
                    R.s32(v1, half(travel));
                    R.s32(v0, 0x590000u);
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                    if (R(v0))
                        goto L97F11C;
                    R.s32(at, 0x400000u);
                    R.u64(at, R(at) | 0x1);
                    R.u64(at, R(s6) < R(at));
                    if (R(at))
                        return compareTravel();
                    goto L97F11C;
                }
                R.s32(v0, 367);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(s0, half(turnStep));
                    R.s32(a1, half(turnTarget));
                    PES6_CALL(headingDistance, 0x97F048);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s0) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(turnTarget));
                        delay(0x98168C);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x97F088);
                        goto L97F088;
                    }
                    mirroredTurn(s0);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97F088;
                }
                R.s32(v0, 109);
                if (R(v1) == R(v0))
                    goto L97EFCC;
                R.s32(v0, 106);
                if (R(v1) == R(v0))
                    goto L97EFCC;
                R.s32(v0, 103);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(turnTarget));
                    R.s32(a2, half(turnStep));
                    R.s32(a1, half(facing));
                    PES6_CALL(turnToward, 0x97EF6C);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s3));
                    PES6_CALL(sampleMovement, 0x97EF78);
                    R.s32(v1, half(turnTarget));
                    R.s32(v0, 0x590000u);
                    g.write<uint16_t>(player + travel, R.u32(v1));
                    R.s32(v1, half(travel));
                    g.write<uint16_t>(player + savedHeading, R.u32(v1));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x97EF9C);
                    if (!R(v0))
                        return compareTravel();
                    R.s32(a0, word(info));
                    R.s32(a1, 182);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x97EFB4);
                    g.write<uint8_t>(player + countdown, 0);
                    R.s32(v0, 128);
                    g.write<uint16_t>(player + strideMode, R.u32(v0));
                    return compareTravel();
                }
                R.s32(v0, 183);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(s5, half(turnStep));
                    R.s32(a1, half(0x36));
                    PES6_CALL(headingDistance, 0x97EED4);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s5) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(0x36));
                        delay(0x981674);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x97EF14);
                        goto L97EF14;
                    }
                    mirroredTurn(s5);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97EF14;
                }
                R.s32(v0, 105);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(s0, half(turnStep));
                    R.s32(a1, half(turnTarget));
                    PES6_CALL(headingDistance, 0x97EDD4);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s0) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(turnTarget));
                        delay(0x98164C);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x97EE14);
                        goto L97EE14;
                    }
                    mirroredTurn(s0);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97EE14;
                }
                R.s32(v0, 104);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(s5, half(turnStep));
                    R.s32(a1, half(turnTarget));
                    PES6_CALL(headingDistance, 0x97ED3C);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s5) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(turnTarget));
                        delay(0x981644);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x97ED7C);
                        goto L97ED7C;
                    }
                    mirroredTurn(s5);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97ED7C;
                }
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(s5, half(turnStep));
                    R.s32(a1, half(turnTarget));
                    PES6_CALL(headingDistance, 0x97EC20);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s5) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(turnTarget));
                        delay(0x98163C);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x97EC60);
                        goto L97EC60;
                    }
                    mirroredTurn(s5);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L97EC60;
                }
                R.s32(v0, word(speed));
                return testTravelSpeed();

            L9817CC:
                g.write<uint8_t>(player + turnTimer, 0);
                g.write<uint32_t>(player + speed, 0);
                delay(0x9817D4);
                g.write<uint8_t>(player + countdown, 0);
                PES6_BACK(0x97F148);

            L97F148:
                R.u64(v1, R(s0) & 0xffff);
                R.u64(v0, R.s(v1) < 36);
                if (R(v0))
                    goto L97F168;
                R.u64(at, R.s(v1) < 101);
                if (!R(at))
                    goto L97F168;
                R.u64(s0, 41);

            L97F168:
                R.s32(v0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                return compareTravel();

            L98172C:
                R.s32(v0, half(travel));
                R.u64(a0, R(s3));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(testIntervention, 0x981734);
                return Result::Done;

            L97F11C:
                R.u64(v1, R(s0) & 0xffff);
                R.u64(v0, R.s(v1) < 18);
                if (R(v0))
                    return compareTravel();
                R.u64(at, R.s(v1) < 85);
                if (!R(at))
                    return compareTravel();
                R.u64(s0, 50);
                return compareTravel();

            L97F088:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x97F088);
                R.s32(a0, half(turnTarget));
                R.s32(v0, 0x590000u);
                R.s32(v1, 255);
                g.write<uint16_t>(player + travel, R.u32(a0));
                R.s32(a0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(a0));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97F0B4);
                if (R(v0))
                {
                    delay(0x97F0BC);
                    R.s32(a0, word(info));
                    PES6_CALL_NOP(0x2084C0, 0x981694);
                    R.s32(v1, 128);
                    g.write<uint16_t>(player + strideMode, R.u32(v1));
                    delay(0x9816A4);
                    g.write<uint8_t>(player + countdown, 0);
                    PES6_BACK(0x97F0C4);
                    goto L97F0C4;
                }

            L97F0C4:
                return Result::Done;

            L97EFCC:
                R.s32(a0, half(turnTarget));
                R.s32(a1, half(facing));
                R.s32(a2, 2048);
                PES6_CALL(turnAtTickRate, 0x97EFD4);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s3));
                R.s32(v0, half(turnTarget));
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(sampleMovement, 0x97EFF0);
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97F004);
                if (!R(v0))
                {
                    delay(0x97F00C);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(testIntervention, 0x98167C);
                    return Result::Done;
                }
                R.s32(a0, word(info));
                R.s32(v0, 0x41A00000u);
                c->f[12] = std::bit_cast<float>(R.u32(v0));
                R.s32(a1, 704);
                PES6_CALL(switchMotion, 0x97F020);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x97F02C);
                g.write<uint8_t>(player + countdown, 0);
                R.s32(v0, 128);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                return compareTravel();

            L97EF14:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x97EF14);
                R.s32(a0, half(travel));
                R.s32(v1, 255);
                R.s32(v0, 0x590000u);
                g.write<uint16_t>(player + savedHeading, R.u32(a0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97EF38);
                if (!R(v0))
                    return compareTravel();
                R.s32(a0, word(info));
                R.s32(a1, 2);
                R.s32(a2, 22);
                PES6_CALL(setMotion, 0x97EF50);
                R.s32(v0, 128);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                g.write<uint8_t>(player + countdown, 0);
                return compareTravel();

            L97EE14:
                R.s32(a0, half(turnTarget));
                R.s32(a1, half(travel));
                R.s32(a2, 8192);
                PES6_CALL(turnAtTickRate, 0x97EE1C);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v1, half(travel));
                R.s32(v0, 4352);
                g.write<uint16_t>(player + savedHeading, R.u32(v1));
                R.s32(a1, byte(speedAdjustment));
                R.s32(a0, word(targetSpeed));
                R.s32(v1, 12 * R.u32(a1));
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(minSigned, 0x97EE48);
                R.s32(a0, word(info));
                R.s32(v1, 0x40C00000u);
                c->f[0] = std::bit_cast<float>(R.u32(v1));
                c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    R.u64(a1, R(v0));
                    R.u64(a0, R(s3));
                    R.s32(v0, byte(speedAdjustment));
                    R.s32(a2, R.u32(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0x97EE94);
                    goto L97EE9C;
                }
                R.u64(a1, R(v0));
                R.u64(a0, R(s3));
                R.s32(v0, byte(speedAdjustment));
                R.s32(v0, R.u32(v0) >> 1);
                R.s32(a2, R.u32(v0) + 16);
                PES6_CALL(0xAFB7C0, 0x97EE7C);
                goto L97EE9C;

            L97ED7C:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x97ED7C);
                R.s32(a0, half(turnTarget));
                R.s32(v0, 0x590000u);
                R.s32(v1, 255);
                g.write<uint16_t>(player + travel, R.u32(a0));
                R.s32(a0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(a0));
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97EDA8);
                if (!R(v0))
                    return compareTravel();
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0x97EDB8);
                R.s32(v0, 128);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                g.write<uint8_t>(player + countdown, 0);
                return compareTravel();

            L97EC60:
                R.s32(a1, half(turnTarget));
                R.u64(a0, R(s3));
                PES6_CALL(0xA97C60, 0x97EC64);
                R.s32(a0, half(turnTarget));
                R.s32(a1, half(travel));
                R.s32(a2, 8192);
                PES6_CALL(turnAtTickRate, 0x97EC74);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, half(travel));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                R.s32(v1, half(travel));
                R.s32(v0, half(turnTarget));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                    R.s32(v1, 0x44800000u);
                    c->f[1] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = g.read<float>(R.u32(v0));
                    c->f[0] = ps2::mul(c->f[1], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                    R.u64(a0, R(s3));
                    PES6_CALL(slowDown, 0x97ECEC);
                    goto L97ECF4;
                }
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 5376);
                R.s32(a0, word(targetSpeed));
                R.s32(v1, 12 * R.u32(a1));
                R.s32(a1, R.u32(v0) - R.u32(v1));
                PES6_CALL(minSigned, 0x97ECB0);
                R.u64(a1, R(v0));
                R.u64(a0, R(s3));
                R.s32(v0, byte(speedAdjustment));
                R.s32(a2, R.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0x97ECC4);
                goto L97ECF4;

            L97EE9C:
                R.s32(v0, 0x590000u);
                R.s32(v1, 255);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97EEB0);
                if (R(v0))
                {
                    delay(0x97EEB8);
                    R.s32(a0, word(info));
                    PES6_CALL_NOP(0x208610, 0x981654);
                    R.s32(v1, 23);
                    R.s32(v0, 0x590000u);
                    setStep(R.u32(v1));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                    delay(0x98166C);
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    PES6_BACK(0x97EEC0);
                    goto L97EEC0;
                }

            L97EEC0:
                R.u64(a0, R(s3));
                PES6_CALL(testIntervention, 0x97EEC0);
                return Result::Done;

            L97ECF4:
                R.s32(v0, 0x590000u);
                R.s32(v1, 255);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26DE));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                g.write<uint16_t>(player + strideMode, R.u32(v1));
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x97ED08);
                if (!R(v0))
                    return compareTravel();
                R.s32(a0, word(info));
                R.s32(a1, 182);
                R.s32(a2, 42);
                PES6_CALL(setMotion, 0x97ED20);
                R.s32(v0, 128);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                g.write<uint8_t>(player + countdown, 0);
                return compareTravel();
            }

            // 0x97F170
            Result compareTravel()
            {
                R.s32(v0, word(speed));
                return testTravelSpeed();
            }

            // 0x97F174
            Result testTravelSpeed()
            {
                R.u64(at, R.s(v0) < 1025);
                if (R(at))
                {
                    R.u64(v0, 0);
                    goto L97F18C;
                }
                R.s32(a1, half(travel));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0x97F184);

            L97F18C:
                R.u64(s7, R(v0) & 0xffff);
                R.u64(at, R.s(s7) < 80);
                if (!R(at))
                    goto L97F1BC;
                R.s32(at, 0x20000u);
                R.u64(at, R(at) | 0x4000);
                R.u64(at, R(s4) < R(at));
                if (!R(at))
                    return measureFacingError();
                R.u64(v0, R.s(s7) < 16);
                if (R(v0))
                    return measureFacingError();

            L97F1BC:
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 1025);
                if (R(at))
                    return chooseTravel();
                R.s32(v0, byte(beyondLine));
                if (R(v0))
                    return chooseTravel();
                R.u64(a0, R(s3));
                PES6_CALL(0xC26720, 0x97F1D8);
                if (R(v0))
                    return chooseTravel();
                R.s32(v0, word(goalDistance));
                R.s32(at, 0x1900000u);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at))
                    return chooseTravel();
                R.u64(a0, R(s3));
                PES6_CALL(0x905170, 0x97F200);
                R.u64(v0, R(v0) & 0xff);
                if (R(v0))
                    return chooseTravel();
                R.s32(v0, byte(0x201));
                R.u64(at, R.s(v0) < 5);
                if (R(at))
                    goto L9817DC;
                R.s32(at, 0x90000u);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s4) < R(at));
                if (R(at))
                    goto L9817DC;
                return chooseTravel();

            L9817DC:
                g.write<uint32_t>(player + pendingCommands, 0);
                R.s32(v0, 10);
                delay(0x9817E4);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();
            }

            // 0x97F238
            Result chooseTravel()
            {
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 1025);
                if (!R(at))
                {
                    R.u64(a1, R(s1));
                    R.u64(a0, R(s3));
                    PES6_CALL(0x97BAB0, 0x9817EC);
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.u64(v0, R.s(s7) < 96);
                if (R(v0))
                    return measureFacingError();
                g.write<uint16_t>(player + travel, R.u32(s2));
                g.write<uint32_t>(player + speed, 0);
                return measureFacingError();
            }

            // 0x97F25C
            Result measureFacingError()
            {
                R.s32(a0, half(facing));
                R.u64(a1, R(s2));
                PES6_CALL(headingDistance, 0x97F260);
                R.u64(s5, R(v0) & 0xffff);
                R.s32(v0, byte(countdown));
                if (R(v0))
                {
                    PES6_CALL_NOP(0xA07B40, 0x9817FC);
                    if (R(v0))
                    {
                        PES6_BACK(0x97F440);
                        return selectStride();
                    }
                    PES6_BACK(0x97F278);
                    goto L97F278;
                }

            L97F278:
                R.s32(v0, 0x590000u);
                R.s32(at, 0x100000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s4) < R(at));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                if (R(at))
                    goto L97F2B8;
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                    goto L97F2B8;
                R.u64(v0, R(s0) & 0xffff);
                R.u64(at, R.s(v0) < 97);
                if (R(at))
                    goto L97F2B8;
                R.u64(s0, 96);

            L97F2B8:
                R.u64(t1, R(s6));
                R.u64(a0, R(s3));
                R.u64(a1, R(s2));
                R.u64(a2, R(s0));
                R.u64(a3, R(s5));
                R.u64(t0, R(s4));
                R.s32(t2, 3);
                R.u64(s6, 0);
                PES6_CALL(0x90AD50, 0x97F2D4);
                g.write<uint8_t>(player + 0x4A, R.u32(v0));
                R.s32(v1, byte(0x4A));
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                {
                    R.u64(v0, R(s0) & 0xffff);
                    R.u64(at, R.s(v0) < 97);
                    if (R(at))
                    {
                        delay(0x97F36C);
                        R.s32(a0, half(travel));
                        R.s32(v0, half(facing));
                        if (R(v0) != R(a0))
                            return reviewStride();
                        R.s32(at, 0x20000u);
                        R.u64(at, R(at) | 0x4001);
                        R.u64(at, R(s4) < R(at));
                        if (R(at))
                            return reviewStride();
                        R.u64(a1, R(s2));
                        PES6_CALL(coarseDistance, 0x97F39C);
                        R.u64(v0, R(v0) & 0xffff);
                        R.u64(at, R.s(v0) < 11);
                        if (!R(at))
                            return reviewStride();
                        R.s32(a0, byte(speedAdjustment));
                        R.s32(v0, 5376);
                        R.s32(a1, word(speed));
                        R.s32(v1, 12 * R.u32(a0));
                        R.s32(v0, R.u32(v0) - R.u32(v1));
                        R.u64(v0, R.s(a1) < R.s(v0));
                        if (R(v0))
                            return reviewStride();
                        R.s32(v0, 0x590000u);
                        R.u64(s6, 1);
                        R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                        R.s32(v0, 7);
                        g.write<uint8_t>(player + countdown, R.u32(v1));
                        setStep(R.u32(v0));
                        return reviewStride();
                    }
                    delay(0x97F374);
                    R.u64(s0, 96);
                    return reviewStride();
                }
                if (!R(v1))
                {
                    R.s32(v0, word(speed));
                    R.u64(at, R.s(v0) < 1024);
                    R.u64(s6, 1);
                    if (!R(at))
                        goto L981814;
                    R.u64(at, R(s4) < 16384);
                    if (!R(at))
                        goto L981814;
                    R.s32(v0, 10);
                    delay(0x97F360);
                    setStep(R.u32(v0));
                    return reviewStride();
                }
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto L97F324;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                    goto L97F324;
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                    return reviewStride();
                return reviewStride();

            L981814:
                R.s32(a1, half(travel));
                R.u64(a0, R(s1));
                PES6_CALL(coarseDistance, 0x981818);
                R.u64(a2, R(v0));
                R.u64(a0, R(s3));
                R.u64(a1, R(s2));
                R.u64(a3, R(s4));
                PES6_CALL(steerLocomotion, 0x98182C);
                R.s32(v1, half(travel));
                R.s32(v0, 13);
                g.write<uint16_t>(player + savedHeading, R.u32(v1));
                delay(0x981840);
                setStep(R.u32(v0));
                PES6_BACK(0x97F3F4);
                return reviewStride();

            L97F324:
                R.s32(v0, 0x590000u);
                R.u64(s6, 1);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v1, R.u32(v1) >> 1);
                R.s32(v0, 32);
                g.write<uint8_t>(player + countdown, R.u32(v1));
                delay(0x97F33C);
                setStep(R.u32(v0));
                return reviewStride();
            }

            // 0x97F3F4
            Result reviewStride()
            {
                if (R(s6))
                    return checkIntervention();
                R.u64(v0, R(s0) & 0xffff);
                R.u64(at, R.s(v0) < 85);
                if (!R(at))
                {
                    delay(0x97F404);
                    g.write<uint16_t>(player + strideMode, 0);
                    return selectStride();
                }
                R.u64(at, R.s(v0) < 85);
                if (!R(at))
                {
                    R.s32(v0, 1);
                    delay(0x981848);
                    g.write<uint16_t>(player + strideMode, R.u32(v0));
                    PES6_BACK(0x97F440);
                    return selectStride();
                }
                R.u64(at, R.s(v0) < 49);
                if (!R(at))
                {
                    R.s32(v0, 2);
                    delay(0x981850);
                    g.write<uint16_t>(player + strideMode, R.u32(v0));
                    PES6_BACK(0x97F440);
                    return selectStride();
                }
                R.u64(at, R.s(v0) < 23);
                if (R(at))
                {
                    delay(0x97F428);
                    R.s32(v0, 4);
                    g.write<uint16_t>(player + strideMode, R.u32(v0));
                    return selectStride();
                }
                R.s32(v0, 3);
                delay(0x97F434);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                return selectStride();
            }

            // 0x97F440
            Result selectStride()
            {
                R.s32(v1, half(strideMode));
                R.s32(v0, 255);
                if (R(v1) == R(v0))
                    return checkIntervention();
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                {
                    R.u64(v0, R(s5) & 0xffff);
                    R.u64(at, R.s(v0) < 4096);
                    if (!R(at))
                    {
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x981BA8);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.s32(a1, word(speed));
                    R.u64(at, R.s(a1) < 1025);
                    if (!R(at))
                    {
                        R.u64(at, R.s(v0) < 1025);
                        if (R(at))
                        {
                            R.u64(v1, R(s2) & 0xffff);
                            goto L981B68;
                        }
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x981B58);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.s32(a0, byte(speedAdjustment));
                    R.s32(v0, 6400);
                    R.s32(v1, R.u32(a0) << 1);
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    R.s32(a0, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v0) - R.u32(a0));
                    R.u64(at, R.s(a1) < R.s(v0));
                    if (!R(at))
                        goto L981B28;
                    R.s32(v1, word(targetSpeed));
                    R.s32(v0, 4864);
                    R.s32(v0, R.u32(v0) - R.u32(a0));
                    R.u64(at, R.s(v0) < R.s(v1));
                    if (R(at))
                        goto L981B28;
                    R.s32(a0, word(info));
                    c->f[12] = 0.0f;
                    R.s32(a1, 191);
                    PES6_CALL(switchMotion, 0x97F770);
                    R.s32(v0, 23);
                    setStep(R.u32(v0));
                    R.u64(a0, R(s3));
                    goto L97F784;
                }
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                {
                    R.u64(s0, R(s5) & 0xffff);
                    R.u64(at, R.s(s0) < 4096);
                    if (!R(at))
                    {
                        R.s32(a0, half(travel));
                        R.u64(a1, R(s2));
                        PES6_CALL(coarseDistance, 0x981A04);
                        R.u64(v0, R(v0) & 0xffff);
                        R.u64(at, R.s(v0) < 16);
                        if (!R(at))
                        {
                            PES6_BACK(0x97F64C);
                            goto L97F64C;
                        }
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x981A2C);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    goto L97F64C;
                }
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(facing));
                    R.u64(a1, R(s1));
                    PES6_CALL(headingDistance, 0x97F5C4);
                    R.u64(v1, R(s5) & 0xffff);
                    R.u64(v0, R.s(v1) < 4096);
                    if (R(v0))
                    {
                        R.s32(v0, word(speed));
                        R.u64(at, R.s(v0) < 1025);
                        if (!R(at))
                        {
                            R.u64(at, R.s(v1) < 1025);
                            goto L981970;
                        }
                        R.s32(a0, byte(speedAdjustment));
                        R.s32(v0, 4864);
                        R.s32(a1, word(targetSpeed));
                        R.s32(v1, 12 * R.u32(a0));
                        R.s32(v0, R.u32(v0) - R.u32(v1));
                        R.u64(at, R.s(v0) < R.s(a1));
                        if (R(at))
                        {
                            R.s32(a0, word(info));
                            goto L9818FC;
                        }
                        R.s32(a0, word(info));
                        R.s32(a1, 105);
                        R.u64(a2, 0);
                        PES6_CALL(setMotion, 0x9818EC);
                        R.s32(v1, word(targetSpeed));
                        goto L98190C;
                    }
                    R.u64(at, R.s(v1) < 12288);
                    if (!R(at))
                    {
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x9819F4);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.s32(a0, half(facing));
                    R.u64(a1, R(s1));
                    PES6_CALL(coarseDistance, 0x97F5EC);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 85);
                    if (!R(at))
                    {
                        R.u64(a1, R(s1));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        R.u64(a2, R(s2));
                        PES6_CALL(0x97BD60, 0x9819D8);
                        delay(0x9819E0);
                        g.write<uint16_t>(player + turnTarget, R.u32(s2));
                        PES6_BACK(0x97F634);
                        goto L97F634;
                    }
                    R.s32(v1, word(info));
                    R.s32(v0, 276);
                    R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                    if (R(v1) == R(v0))
                        goto L97F630;
                    R.u64(a1, R(s1));
                    R.u64(a3, R(s5));
                    R.u64(t0, R(s4));
                    R.u64(a0, R(s3));
                    R.u64(a2, R(s2));
                    PES6_CALL(0x97BD60, 0x97F628);
                    goto L97F630;
                }
                if (!R(v1))
                {
                    R.s32(a0, half(facing));
                    R.u64(a1, R(s1));
                    PES6_CALL(headingDistance, 0x97F484);
                    R.u64(v0, R(s5) & 0xffff);
                    R.u64(at, R.s(v0) < 4096);
                    if (!R(at))
                    {
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x9818A0);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.s32(a1, word(speed));
                    R.u64(at, R.s(a1) < 1025);
                    if (!R(at))
                    {
                        R.u64(at, R.s(v0) < 1025);
                        if (!R(at))
                        {
                            R.u64(a1, R(s1));
                            goto L981858;
                        }
                        R.s32(a0, byte(speedAdjustment));
                        R.s32(v0, 6400);
                        R.s32(v1, R.u32(a0) << 1);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        R.s32(a0, R.u32(v1) << 2);
                        R.s32(v0, R.u32(v0) - R.u32(a0));
                        R.u64(at, R.s(a1) < R.s(v0));
                        if (!R(at))
                            goto L981874;
                        R.s32(v1, word(targetSpeed));
                        R.s32(v0, 4864);
                        R.s32(v0, R.u32(v0) - R.u32(a0));
                        R.u64(at, R.s(v0) < R.s(v1));
                        if (R(at))
                            goto L981874;
                        R.s32(a0, word(info));
                        c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                        R.s32(a1, 191);
                        PES6_CALL(switchMotion, 0x97F5AC);
                        g.write<uint16_t>(player + turnTarget, R.u32(s2));
                        R.s32(v0, 23);
                        delay(0x97F5BC);
                        setStep(R.u32(v0));
                        return checkIntervention();
                    }
                    R.s32(a0, byte(speedAdjustment));
                    R.s32(v0, 4864);
                    R.s32(a1, word(targetSpeed));
                    R.s32(v1, 12 * R.u32(a0));
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    R.u64(at, R.s(v0) < R.s(a1));
                    if (R(at))
                    {
                        R.s32(a0, word(info));
                        R.s32(a1, 104);
                        R.u64(a2, 0);
                        PES6_CALL(setMotion, 0x97F4F0);
                        R.s32(v1, word(targetSpeed));
                        goto L97F4FC;
                    }
                    R.s32(a0, word(info));
                    R.s32(a1, 105);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x97F4DC);
                    R.s32(v1, word(targetSpeed));
                    goto L97F4FC;
                }
                R.u64(v0, R(s5) & 0xffff);
                R.u64(at, R.s(v0) < 4096);
                if (!R(at))
                {
                    R.u64(a1, R(s1));
                    R.u64(a2, R(s2));
                    R.u64(a3, R(s5));
                    R.u64(t0, R(s4));
                    R.u64(a0, R(s3));
                    PES6_CALL(0x97BD60, 0x981CF4);
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(a1, word(speed));
                R.u64(at, R.s(a1) < 1025);
                if (!R(at))
                {
                    delay(0x97F7D0);
                    R.u64(at, R.s(s7) < 48);
                    if (!R(at))
                    {
                        PES6_BACK(0x97F7D8);
                        goto L97F7D8;
                    }
                    R.s32(a1, half(facing));
                    R.u64(a0, R(s2));
                    R.s32(a2, 1024);
                    PES6_CALL(turnAtTickRate, 0x981BC8);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s2));
                    R.s32(a1, half(travel));
                    R.s32(a2, 3584);
                    PES6_CALL(turnAtTickRate, 0x981BDC);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    R.u64(a0, R(s3));
                    R.s32(v0, byte(speedAdjustment));
                    R.s32(a1, word(targetSpeed));
                    R.s32(a2, R.u32(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0x981BF4);
                    R.s32(a0, word(info));
                    R.s32(v0, 279);
                    R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                    if (R(v1) == R(v0))
                        goto L981CB0;
                    R.s32(v0, 915);
                    if (R(v1) == R(v0))
                        goto L981CB0;
                    R.s32(a2, byte(speedAdjustment));
                    R.s32(v0, 6400);
                    R.s32(a1, word(speed));
                    R.s32(v1, R.u32(a2) << 1);
                    R.s32(v1, R.u32(v1) + R.u32(a2));
                    R.s32(a2, R.u32(v1) << 2);
                    R.s32(v0, R.u32(v0) - R.u32(a2));
                    R.u64(at, R.s(a1) < R.s(v0));
                    if (!R(at))
                        goto L981C78;
                    R.s32(v1, word(targetSpeed));
                    R.s32(v0, 4864);
                    R.s32(v0, R.u32(v0) - R.u32(a2));
                    R.u64(at, R.s(v0) < R.s(v1));
                    if (R(at))
                        goto L981C78;
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 696);
                    PES6_CALL(switchMotion, 0x981C60);
                    g.write<uint16_t>(player + turnTarget, R.u32(s2));
                    R.s32(v0, 23);
                    delay(0x981C70);
                    setStep(R.u32(v0));
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }

            L97F7D8:
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(v1, R.u32(a0) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a0));
                R.s32(a0, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(a1) < R.s(v0));
                if (!R(at))
                    goto L97F830;
                R.s32(v1, word(targetSpeed));
                R.s32(v0, 4864);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at))
                    goto L97F830;
                R.s32(a0, word(info));
                R.s32(a1, 696);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x97F81C);
                R.s32(v0, 23);
                setStep(R.u32(v0));
                goto L97F84C;

            L981B68:
                R.u64(v0, R(s1) & 0xffff);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                R.u64(a2, R(s2));
                R.s32(v0, 0x10000u);
                R.u64(a3, R(s1));
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.u64(a0, R(s3));
                R.s32(v0, 0x8001);
                R.u64(v1, R(v1) & 0xffff);
                R.u64(a1, R.s(v1) < R.s(v0));
                PES6_CALL(updateTransition, 0x981B8C);
                PES6_BACK(0x981320);
                return checkIntervention();

            L981B28:
                R.s32(a0, word(info));
                R.s32(a1, 182);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981B30);
                delay(0x981B38);
                R.u64(a0, R(s3));
                PES6_BACK(0x97F784);

            L97F784:
                R.u64(a1, R(s2));
                PES6_CALL(0xB046A0, 0x97F784);
                R.u64(v0, R(s1) & 0xffff);
                R.u64(v1, R(s2) & 0xffff);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                R.s32(v0, 0x10000u);
                R.s32(v0, R.u32(v1) + R.u32(v0));
                R.u64(a0, R(v0) & 0xffff);
                R.s32(v1, 0x8001);
                R.s32(v0, word(info));
                R.u64(v1, R.s(a0) < R.s(v1));
                g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(v1));
                delay(0x97F7B4);
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                return checkIntervention();

            L97F64C:
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 1025);
                if (!R(at))
                {
                    R.u64(at, R.s(s0) < 1025);
                    if (!R(at))
                    {
                        R.u64(a1, R(s1));
                        R.u64(a2, R(s2));
                        R.u64(a3, R(s5));
                        R.u64(t0, R(s4));
                        R.u64(a0, R(s3));
                        PES6_CALL(0x97BD60, 0x981AE8);
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.u64(a0, R(s2) & 0xffff);
                    R.u64(v1, R(s1) & 0xffff);
                    R.s32(a0, R.u32(a0) - R.u32(v1));
                    R.s32(a1, byte(speedAdjustment));
                    R.s32(v1, 0x10000u);
                    R.s32(a0, R.u32(a0) + R.u32(v1));
                    R.s32(v1, 0x8001);
                    R.u64(a0, R(a0) & 0xffff);
                    R.u64(s0, R.s(a0) < R.s(v1));
                    R.s32(v1, 6400);
                    R.s32(a0, 12 * R.u32(a1));
                    R.s32(v1, R.u32(v1) - R.u32(a0));
                    R.u64(at, R.s(v0) < R.s(v1));
                    if (!R(at))
                        goto L981AF8;
                    R.s32(v1, word(targetSpeed));
                    R.s32(v0, 4864);
                    R.s32(v0, R.u32(v0) - R.u32(a0));
                    R.u64(at, R.s(v0) < R.s(v1));
                    if (R(at))
                        goto L981AF8;
                    R.s32(a0, word(info));
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 191);
                    PES6_CALL(switchMotion, 0x981AC0);
                    R.s32(v1, word(info));
                    R.s32(v0, 23);
                    g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(s0));
                    delay(0x981AD4);
                    setStep(R.u32(v0));
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 6400);
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (!R(at))
                    goto L981A3C;
                R.s32(v1, word(targetSpeed));
                R.s32(v0, 4864);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at))
                    goto L981A3C;
                R.s32(a0, word(info));
                c->f[12] = 0.0f;
                R.s32(a1, 191);
                PES6_CALL(switchMotion, 0x97F6A0);
                R.s32(v0, 23);
                setStep(R.u32(v0));
                R.u64(a0, R(s3));

            L97F6B4:
                R.u64(a1, R(s2));
                PES6_CALL(0xB046A0, 0x97F6B4);
                R.u64(v0, R(s1) & 0xffff);
                R.u64(v1, R(s2) & 0xffff);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                R.s32(a0, word(info));
                R.s32(v0, 0x10000u);
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, 0x8001);
                R.u64(v1, R(v1) & 0xffff);
                R.u64(a1, R.s(v1) < R.s(v0));
                R.s32(v0, 0x3F990000u);
                R.u64(v1, R(v0) | 0x999a);
                g.write<uint8_t>(R.u32(a0) + 0x2D, R.u32(a1));
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                R.s32(v0, 255);
                R.s32(v1, word(info));
                c->f[0] = g.read<float>(R.u32(v1) + 0x28);
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(R.u32(v1) + 0x28, c->f[0]);
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                delay(0x97F708);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                return checkIntervention();

            L981970:
                if (R(at))
                {
                    R.u64(v1, R(s2) & 0xffff);
                    R.u64(v0, R(s1) & 0xffff);
                    R.s32(v1, R.u32(v1) - R.u32(v0));
                    R.u64(a2, R(s2));
                    R.s32(v0, 0x10000u);
                    R.u64(a3, R(s1));
                    R.s32(v1, R.u32(v1) + R.u32(v0));
                    R.u64(a0, R(s3));
                    R.s32(v0, 0x8001);
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a1, R.s(v1) < R.s(v0));
                    PES6_CALL(updateTransition, 0x9819BC);
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.u64(a1, R(s1));
                R.u64(a2, R(s2));
                R.u64(a3, R(s5));
                R.u64(t0, R(s4));
                R.u64(a0, R(s3));
                PES6_CALL(0x97BD60, 0x981988);
                PES6_BACK(0x981320);
                return checkIntervention();

            L9818FC:
                R.s32(a1, 104);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981900);
                R.s32(v1, word(targetSpeed));

            L98190C:
                R.s32(v0, 0x3F990000u);
                R.u64(v0, R(v0) | 0x999a);
                R.u64(a0, R(s3));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a1, R(s2));
                g.write<uint32_t>(player + savedSpeed, R.u32(v1));
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x28);
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(R.u32(v0) + 0x28, c->f[0]);
                PES6_CALL(0xB046A0, 0x981930);
                R.s32(a3, half(facing));
                R.u64(a2, R(s2) & 0xffff);
                R.s32(v1, word(info));
                R.s32(a1, 0x10000u);
                R.s32(a0, 0x8001);
                R.s32(v0, 255);
                R.s32(a2, R.u32(a2) - R.u32(a3));
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.u64(a1, R(a1) & 0xffff);
                R.u64(a0, R.s(a1) < R.s(a0));
                g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(a0));
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                delay(0x981968);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L97F634:
                R.s32(v0, 255);
                delay(0x97F638);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                return checkIntervention();

            L97F630:
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                goto L97F634;

            L981858:
                R.u64(a2, R(s2));
                R.u64(a3, R(s5));
                R.u64(t0, R(s4));
                R.u64(a0, R(s3));
                PES6_CALL(0x97BD60, 0x981864);
                PES6_BACK(0x981320);
                return checkIntervention();

            L981874:
                R.s32(v0, word(info));
                R.u64(a2, R(s2));
                R.u64(a3, R(s1));
                R.s32(a1, g.read<uint8_t>(R.u32(v0) + 0x2D));
                R.u64(a0, R(s3));
                PES6_CALL(updateTransition, 0x981884);
                PES6_BACK(0x981320);
                return checkIntervention();

            L97F4FC:
                R.s32(v0, 0x3F990000u);
                R.u64(v0, R(v0) | 0x999a);
                R.u64(a0, R(s3));
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                R.u64(a1, R(s2));
                g.write<uint32_t>(player + savedSpeed, R.u32(v1));
                R.s32(v0, word(info));
                c->f[0] = g.read<float>(R.u32(v0) + 0x28);
                c->f[0] = ps2::mul(c->f[0], c->f[1]);
                g.write<float>(R.u32(v0) + 0x28, c->f[0]);
                PES6_CALL(0xB046A0, 0x97F520);
                R.s32(a3, half(facing));
                R.u64(a2, R(s2) & 0xffff);
                R.s32(v1, word(info));
                R.s32(a1, 0x10000u);
                R.s32(a0, 0x8001);
                R.s32(v0, 255);
                R.s32(a2, R.u32(a2) - R.u32(a3));
                R.s32(a1, R.u32(a2) + R.u32(a1));
                R.u64(a1, R(a1) & 0xffff);
                R.u64(a0, R.s(a1) < R.s(a0));
                g.write<uint8_t>(R.u32(v1) + 0x2D, R.u32(a0));
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                delay(0x97F558);
                g.write<uint16_t>(player + strideMode, R.u32(v0));
                return checkIntervention();

            L981CB0:
                R.s32(a1, 909);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981CB4);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x981CC0);
                R.s32(v0, 27);
                delay(0x981CCC);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L981C78:
                R.u64(v0, R.s(a1) < 1024);
                if (R(v0))
                {
                    R.s32(a1, 106);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x981CD4);
                    R.s32(v0, 64);
                    delay(0x981CE0);
                    setStep(R.u32(v0));
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 692);
                PES6_CALL(switchMotion, 0x981C88);
                PES6_BACK(0x981320);
                return checkIntervention();

            L97F830:
                R.u64(at, R.s(a1) < 1024);
                if (!R(at))
                {
                    R.s32(a0, word(info));
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 692);
                    PES6_CALL(switchMotion, 0x981C9C);
                    R.s32(v0, 64);
                    delay(0x981CA8);
                    setStep(R.u32(v0));
                    PES6_BACK(0x97F84C);
                    goto L97F84C;
                }
                R.s32(a0, word(info));
                R.s32(a1, 106);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x97F844);

            L97F84C:
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x97F850);
                delay(0x97F858);
                g.write<uint16_t>(player + turnTarget, R.u32(s2));
                return checkIntervention();

            L981AF8:
                R.s32(a0, word(info));
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 182);
                PES6_CALL(switchMotion, 0x981B00);
                R.u64(a1, R(s0) & 0xff);
                R.u64(a2, R(s2));
                R.u64(a3, R(s1));
                R.u64(a0, R(s3));
                PES6_CALL(updateTransition, 0x981B14);
                R.s32(v0, 64);
                delay(0x981B20);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L981A3C:
                R.s32(a0, word(info));
                R.s32(a1, 182);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981A44);
                delay(0x981A4C);
                R.u64(a0, R(s3));
                PES6_BACK(0x97F6B4);
                goto L97F6B4;
            }

            // 0x97F860  Step 4
            Result startTravelTurn()
            {
                R.s32(v0, 897);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) == R(v0))
                    goto L981D04;
                if (!R(v1))
                    goto L981D04;
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                delay(0x97F888);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L97F89C;
                if (!R(v0))
                    goto L97F89C;
                R.s32(v0, R.u32(v0) - 2);

            L97F89C:
                if (R(a0) != R(v0))
                {
                    if (restartBearing(1))
                        goto L981D50;
                    R.s32(v0, half(ballBearing));
                    goto L981D90;
                }
                R.s32(s1, half(desiredFacing));

            L97F8A8:
                PES6_CALL_NOP(0xA07B40, 0x97F8A8);
                if (!R(v0))
                    goto L981DC4;
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.u64(v0, R.s(v1) < 1482);
                if (R(v0))
                    goto L97F8E8;
                R.u64(at, R.s(v1) < 1506);
                if (!R(at))
                    goto L97F8E8;
                R.s32(a1, 447);
                R.u64(a2, 0);
                R.s32(a3, 8);
                PES6_CALL(0x207780, 0x97F8E0);

            L97F8E8:
                R.s32(v1, word(ballDistance));
                R.s32(v0, 0x400000u);
                R.u64(v0, R(v1) < R(v0));
                if (R(v0))
                {
                    R.s32(a0, word(info));
                    goto L981DA0;
                }
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0x97F900);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(v0, R.s(v0) < 64);
                if (R(v0))
                    goto L981DC4;
                R.s32(a0, word(info));
                goto L981DA0;

            L981D04:
                R.s32(v0, 5);
                delay(0x981D08);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L981D50:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L981D90;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 236);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 232);
                PES6_CALL(0xB798F0, 0x981D6C);
                c->f[12] = g.read<float>(g.sp() + 0xEC);
                c->f[13] = g.read<float>(g.sp() + 0xE8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x981D7C);
                R.u64(v0, R(v0) & 0xffff);

            L981D90:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                delay(0x981D94);
                R.u64(s1, R(v0) & 0xffff);
                PES6_BACK(0x97F8A8);
                goto L97F8A8;

            L981DC4:
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x981DC8);
                R.s32(a0, word(info));
                R.u64(s0, R(v0) & 0xffff);
                PES6_CALL(clampFrame, 0x981DD4);
                R.s32(v0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(v0) + 0x30));
                if (!R(v1))
                {
                    R.s32(v0, 5);
                    setStep(R.u32(v0));
                    goto L981F28;
                }
                R.s32(v0, 447);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, byte(countdown));
                    if (R(v0))
                        goto L981F28;
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1F24));
                    if (R(v0))
                    {
                        R.u64(v0, R(s0) & 0xffff);
                        R.u64(v0, R.s(v0) < 4096);
                        if (R(v0))
                            goto L981F28;
                        goto L981E3C;
                    }
                    R.u64(v0, R(s0) & 0xffff);
                    R.u64(at, R.s(v0) < 8192);
                    if (!R(at))
                        goto L981E3C;
                    goto L981F28;
                }
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                goto L981F2C;

            L981DA0:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981DA4);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x981DB0);
                R.s32(v0, 5);
                delay(0x981DBC);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L981F28:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));

            L981F2C:
                R.s32(v1, 0x44800000u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s3));
                PES6_CALL(slowDown, 0x981F44);
                R.s32(v0, word(speed));
                if (!R(v0))
                {
                    R.s32(v0, half(facing));
                    delay(0x982008);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0x981F58);
                    goto L981F58;
                }

            L981F58:
                R.s32(v0, byte(countdown));
                if (R(v0))
                {
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(v0, byte(beyondLine));
                R.s32(v1, 0x10000u);
                R.u64(at, R(v1) < R(s4));
                if (!R(at))
                {
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(v0, word(speed));
                if (R(v0))
                {
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(a0, g.read<int16_t>(player + nearThreshold));
                R.s32(v0, 0x66660000u);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, 12 * R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(at, R(v0) < R(s4));
                if (!R(at))
                {
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                c->f[12] = g.read<float>(player + aimX);
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x981FC8);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, half(facing));
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, byte(0x4A));
                if (R.s(v0) <= 0)
                {
                    R.s32(v0, 40);
                    setStep(R.u32(v0));
                    goto L981FF8;
                }
                R.s32(v0, 32);
                setStep(R.u32(v0));
                goto L981FF8;

            L981E3C:
                R.s32(a1, half(facing));
                R.u64(a0, R(s1));
                R.s32(a2, 24576);
                PES6_CALL(turnToward, 0x981E44);
                R.s32(a0, word(info));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(a1, 900);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x981E58);
                g.write<uint16_t>(player + turnTarget, R.u32(s0));
                R.u64(a3, R(s0) & 0xffff);
                R.s32(t0, half(facing));
                R.s32(a2, 0x10000u);
                R.s32(v0, word(info));
                R.s32(v1, 0x8001);
                R.u64(a1, R(s0));
                R.u64(a0, R(s3));
                R.s32(a3, R.u32(a3) - R.u32(t0));
                R.s32(a2, R.u32(a3) + R.u32(a2));
                R.u64(a2, R(a2) & 0xffff);
                R.u64(v1, R.s(a2) < R.s(v1));
                g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(v1));
                PES6_CALL(0xB046A0, 0x981E90);
                R.s32(v1, 26);
                R.s32(v0, 6);
                setStep(R.u32(v1));
                R.s32(v1, byte(0x201));
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L981F1C;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L981F1C;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L981EFC;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L981F1C;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L981F1C;
                }
                goto L981EFC;

            L981FF8:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                delay(0x982000);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L981F1C:
                g.write<uint8_t>(player + countdown, R.u32(v0));
                goto L981F28;

            L981EFC:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L981F1C;
            }

            // 0x97F920  Step 5
            Result brakeAndTurn()
            {
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L97F944;
                if (!R(v0))
                    goto L97F944;
                R.s32(v0, R.u32(v0) - 2);

            L97F944:
                if (R(a0) != R(v0))
                    goto L982010;
                R.s32(v1, byte(0x201));
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L97F9C8;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L97F9C8;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L97F9A8;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L97F9C8;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L97F9C8;
                }
                goto L97F9A8;

            L982010:
                if (restartBearing(1))
                    goto L982050;
                R.s32(v0, half(ballBearing));
                goto L982090;

            L97F9C8:
                R.s32(v1, byte(countdown));
                R.u64(v0, R(v0) & 0xff);
                R.s32(v0, R.u32(v0) - 1);
                if (R(v1) == R(v0))
                    goto L982010;
                R.s32(s1, half(desiredFacing));

            L97F9E0:
                R.s32(a0, word(info));
                PES6_CALL(clampFrame, 0x97F9E0);
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x97F9EC);
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                R.u64(s0, R(v0) & 0xffff);
                if (!R(v1))
                    goto L97FA28;
                R.s32(v0, 447);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 4);
                    setStep(R.u32(v0));
                    goto L97FA28;
                }
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x97FA20);

            L97FA28:
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s3));
                PES6_CALL(slowDown, 0x97FA44);
                R.s32(v0, word(speed));
                if (!R(v0))
                {
                    R.s32(v0, half(facing));
                    delay(0x98209C);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0x97FA58);
                    goto L97FA58;
                }

            L97FA58:
                R.s32(v0, byte(beyondLine));
                R.s32(v1, 0x10000u);
                R.u64(a1, R(s0) & 0xffff);
                R.u64(at, R.s(a1) < 8193);
                if (R(at))
                    goto L97FA8C;
                R.s32(at, 0x100000u);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(s4) < R(at));
                if (R(at))
                    goto L97FB14;
                if (!R(v0))
                    goto L97FB14;

            L97FA8C:
                R.u64(at, R(v1) < R(s4));
                if (!R(at))
                    goto L97FB14;
                R.s32(v0, word(speed));
                if (R(v0))
                    goto L97FB14;
                R.s32(a0, g.read<int16_t>(player + nearThreshold));
                R.s32(v0, 0x66660000u);
                R.u64(v0, R(v0) | 0x6667);
                R.s32(v1, 12 * R.u32(a0));
                multiply(v0, v1);
                R.s32(v1, R.u32(v1) >> 31);
                R.u64(v0, c->hi);
                R.s32(v0, int32_t(R.u32(v0)) >> 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.u64(at, R(v0) < R(s4));
                if (!R(at))
                    goto L97FB14;
                R.s32(v0, half(facing));
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v0, byte(0x4A));
                if (R.s(v0) <= 0)
                {
                    R.s32(v0, 40);
                    setStep(R.u32(v0));
                    goto L97FB04;
                }
                R.s32(v0, 32);
                setStep(R.u32(v0));
                goto L97FB04;

            L97F9A8:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L97F9C8;

            L982050:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L982090;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 228);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 224);
                PES6_CALL(0xB798F0, 0x98206C);
                c->f[12] = g.read<float>(g.sp() + 0xE4);
                c->f[13] = g.read<float>(g.sp() + 0xE0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x98207C);
                R.u64(v0, R(v0) & 0xffff);

            L982090:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                delay(0x982094);
                R.u64(s1, R(v0) & 0xffff);
                PES6_BACK(0x97F9E0);
                goto L97F9E0;

            L97FB14:
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (!R(v1))
                    goto L97FB38;
                R.s32(v0, 447);
                if (R(v1) == R(v0))
                    goto L97FB38;
                delay(0x97FB30);
                R.u64(a0, R(s3));
                return leaveFreeMovement();

            L97FB04:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                delay(0x97FB0C);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                return checkIntervention();

            L97FB38:
                R.s32(v0, byte(countdown));
                if (R(v0))
                    return checkIntervention();
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1F24));
                if (R(v0))
                {
                    delay(0x97FB4C);
                    R.u64(v0, R.s(a1) < 4096);
                    if (R(v0))
                        return checkIntervention();
                    goto L97FB70;
                }
                R.u64(at, R.s(a1) < 8192);
                if (!R(at))
                    goto L97FB70;
                return checkIntervention();

            L97FB70:
                R.s32(v0, 447);
                if (R(v1) == R(v0))
                {
                    R.s32(a1, 900);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x9820A4);
                    PES6_BACK(0x97FBA4);
                    goto L97FBA4;
                }
                R.u64(v0, R.s(a1) < 12288);
                if (R(v0))
                {
                    R.s32(a1, 897);
                    R.u64(a2, 0);
                    PES6_CALL(setMotion, 0x97FB9C);
                    goto L97FBA4;
                }
                R.s32(a1, 899);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x97FB8C);
                g.write<uint16_t>(player + turnTarget, R.u32(s1));
                goto L97FBA8;

            L97FBA4:
                g.write<uint16_t>(player + turnTarget, R.u32(s1));

            L97FBA8:
                R.u64(a3, R(s1) & 0xffff);
                R.s32(t0, half(facing));
                R.s32(a2, 0x10000u);
                R.s32(v0, word(info));
                R.s32(v1, 0x8001);
                R.u64(a1, R(s1));
                R.u64(a0, R(s3));
                R.s32(a3, R.u32(a3) - R.u32(t0));
                R.s32(a2, R.u32(a3) + R.u32(a2));
                R.u64(a2, R(a2) & 0xffff);
                R.u64(v1, R.s(a2) < R.s(v1));
                g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(v1));
                PES6_CALL(0xB046A0, 0x97FBD4);
                R.s32(v1, 26);
                R.s32(v0, 6);
                setStep(R.u32(v1));
                R.s32(v1, byte(0x201));
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L97FC60;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L97FC60;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L97FC40;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L97FC60;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L97FC60;
                }
                goto L97FC40;

            L97FC60:
                delay(0x97FC60);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                return checkIntervention();

            L97FC40:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L97FC60;
            }

            // 0x97FC68  Step 7
            Result switchLocomotion()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0x97FC68);
                if (restartBearing(1))
                    goto L97FCB0;
                R.s32(s1, half(ballBearing));
                goto L97FCF0;

            L97FCB0:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(s1, half(ballBearing));
                    goto L97FCF0;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 220);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 216);
                PES6_CALL(0xB798F0, 0x97FCCC);
                c->f[12] = g.read<float>(g.sp() + 0xDC);
                c->f[13] = g.read<float>(g.sp() + 0xD8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x97FCDC);
                R.u64(s1, R(v0) & 0xffff);

            L97FCF0:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1E4C));
                if (R(v0))
                    goto L9820B4;
                R.s32(v0, 0x590000u);
                R.s32(v1, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26EC));
                c->f[1] = g.read<float>(R.u32(v1) + 0x26D8);
                if (R.s(v0) < 0)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 0x1);
                    R.u64(v1, R(v1) | R(v0));
                    c->f[0] = std::bit_cast<float>(R.u32(v1));
                    c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = ps2::add(c->f[0], c->f[0]);
                    goto L97FD3C;
                }
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[0] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                goto L97FD3C;

            L9820B4:
                c->f[12] = g.read<float>(player + aimX);
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x9820BC);
                if (aimAroundPost())
                {
                    PES6_CALL(angleTo, 0x9821D0);
                    goto L9821D8;
                }
                goto L9821E0;

            L97FD3C:
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    goto L9820B4;
                R.s32(s0, half(travel));

            L97FD4C:
                R.s32(a0, half(facing));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0x97FD50);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 23);
                if (!R(at))
                    goto L97FED4;
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 5376);
                R.s32(a1, word(speed));
                R.s32(v1, 12 * R.u32(a0));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(v0, R.s(a1) < R.s(v0));
                if (R(v0))
                    goto L97FED4;
                R.s32(v1, word(info));
                R.s32(v0, 21);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                {
                    R.s32(v0, 32);
                    goto L97FDA8;
                }
                R.s32(v0, 24);

            L97FDA8:
                R.u64(s2, R(v0) & 0xffff);
                R.u64(a0, R(s0));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0x97FDB0);
                R.u64(v1, R(v0) & 0xffff);
                R.u64(v0, R(s2) & 0xffff);
                R.u64(at, R.s(v0) < R.s(v1));
                if (!R(at))
                {
                    R.s32(a0, word(info));
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 17);
                    PES6_CALL(switchMotion, 0x98223C);
                    R.s32(a2, byte(team));
                    R.s32(a0, 0x590000u);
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
                    R.u64(a0, R(v0) & 0x7f);
                    PES6_CALL(0x288670, 0x98228C);
                    R.s32(v1, 0x66660000u);
                    R.u64(v1, R(v1) | 0x6667);
                    multiply(v1, v0);
                    R.s32(a2, R.u32(v0) >> 31);
                    R.u64(v1, c->hi);
                    R.s32(v0, byte(0x5E));
                    R.s32(a1, word(0x58));
                    R.u64(a0, R(s3));
                    R.s32(v1, int32_t(R.u32(v1)) >> 2);
                    R.s32(v1, R.u32(v1) + R.u32(a2));
                    R.s32(v0, R.u32(v0) + 40);
                    R.s32(a2, R.u32(v0) - R.u32(v1));
                    PES6_CALL(0xAFB7C0, 0x9822C4);
                    PES6_BACK(0x97FF90);
                    R.s32(a1, half(facing));
                    goto L97FF94;
                }
                R.u64(a0, R(s0));
                R.u64(a1, R(s1));
                PES6_CALL(coarseDistance, 0x97FDD0);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 117);
                if (!R(at))
                {
                    delay(0x97FDE0);
                    R.s32(v0, word(info));
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x2D));
                    goto L97FE10;
                }
                R.u64(v1, R(s0) & 0xffff);
                R.u64(v0, R(s1) & 0xffff);
                R.s32(v1, R.u32(v1) - R.u32(v0));
                R.s32(v0, 0x10000u);
                R.s32(v1, R.u32(v1) + R.u32(v0));
                R.s32(v0, 0x8001);
                R.u64(v1, R(v1) & 0xffff);
                delay(0x97FE04);
                R.u64(v0, R.s(v1) < R.s(v0));
                goto L97FE10;

            L9821D8:
                R.u64(v0, R(v0) & 0xffff);
                goto L98221C;

            L9821E0:
                if (restartBearing(6))
                    goto L982228;

            L982218:
                R.u64(v0, R(a1) & 0xffff);

            L98221C:
                R.u64(s0, R(v0) & 0xffff);
                delay(0x982220);
                g.write<uint32_t>(player + aimBearing, R.u32(s0));
                PES6_BACK(0x97FD4C);
                goto L97FD4C;

            L97FED4:
                R.s32(a0, word(info));
                R.s32(v0, 190);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 704);
                    PES6_CALL(switchMotion, 0x97FEFC);
                    R.s32(v1, byte(0x201));
                    goto L97FF08;
                }
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 182);
                PES6_CALL(switchMotion, 0x97FEEC);
                R.s32(v1, byte(0x201));
                goto L97FF08;

            L97FF94:
                R.u64(a0, R(s0));
                R.s32(a2, 256);
                PES6_CALL(turnAtTickRate, 0x97FF98);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s0));
                R.s32(a1, half(travel));
                R.s32(a2, 384);
                PES6_CALL(turnAtTickRate, 0x97FFAC);
                g.write<uint16_t>(player + travel, R.u32(v0));
                R.s32(v1, half(travel));
                R.u64(v0, R(s4) < 16384);
                delay(0x97FFC0);
                g.write<uint16_t>(player + savedHeading, R.u32(v1));
                if (R(v0))
                {
                    g.write<uint32_t>(player + pendingCommands, 0);
                    R.u64(a0, R(s1));
                    R.u64(a1, R(s0));
                    g.write<uint16_t>(player + desiredTravel, R.u32(s0));
                    PES6_CALL(coarseDistance, 0x9822F0);
                    g.write<uint16_t>(player + brakingTurn, R.u32(v0));
                    R.s32(a0, word(info));
                    R.s32(v0, 190);
                    R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                    if (R(v1) != R(v0))
                    {
                        c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                        R.s32(a1, 704);
                        PES6_CALL(switchMotion, 0x982324);
                        goto L98232C;
                    }
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 182);
                    PES6_CALL(switchMotion, 0x982314);
                    goto L98232C;
                }
                R.s32(v0, byte(countdown));
                if (R(v0))
                    return checkIntervention();
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (!R(v0))
                {
                    g.write<uint32_t>(player + pendingCommands, 0);
                    goto L98234C;
                }
                R.s32(at, 0x40000u);
                R.u64(at, R(s4) < R(at));
                if (!R(at))
                    return checkIntervention();
                g.write<uint32_t>(player + pendingCommands, 0);
                goto L98234C;

            L97FE10:
                R.s32(a0, word(info));
                R.u64(a2, R(v0) & 0xff);
                R.s32(a1, 190);
                R.s32(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) != R(a1))
                {
                    PES6_CALL_NOP(0x208750, 0x9822D4);
                    delay(0x9822DC);
                    R.s32(a2, byte(team));
                    PES6_BACK(0x97FE44);
                    goto L97FE44;
                }
                R.s32(v1, g.read<uint8_t>(R.u32(a0) + 0x2D));
                R.u64(v0, R(a2) & 0xff);
                if (R(v1) == R(v0))
                    goto L97FE40;
                R.s32(a1, 17);
                PES6_CALL(0x208750, 0x97FE38);

            L97FE40:
                R.s32(a2, byte(team));

            L97FE44:
                R.s32(a0, 0x590000u);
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
                R.u64(a0, R(v0) & 0x7f);
                PES6_CALL(0x288670, 0x97FE88);
                R.s32(v1, 0x66660000u);
                R.u64(v1, R(v1) | 0x6667);
                multiply(v1, v0);
                R.s32(a2, R.u32(v0) >> 31);
                R.u64(a1, c->hi);
                R.s32(v1, byte(0x5E));
                R.s32(v0, word(0x58));
                R.u64(a0, R(s3));
                R.s32(a1, int32_t(R.u32(a1)) >> 2);
                R.s32(a1, R.u32(a1) + R.u32(a2));
                R.s32(v1, R.u32(v1) + 40);
                R.s32(a2, R.u32(v1) - R.u32(a1));
                R.s32(a1, R.u32(v0) - 1024);
                PES6_CALL(0xAFB7C0, 0x97FEC4);
                R.s32(a1, half(facing));
                goto L97FF94;

            L982228:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x982228);
                delay(0x982230);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x982218);
                goto L982218;

            L97FF08:
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L97FF80;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L97FF80;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L97FF60;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L97FF80;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L97FF80;
                }
                goto L97FF60;

            L98232C:
                R.s32(v0, 0x590000u);
                R.s32(v1, 8);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v0) >> 1);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                delay(0x982340);
                setStep(R.u32(v1));
                PES6_BACK(0x981320);
                return checkIntervention();

            L98234C:
                R.s32(v0, 190);
                R.s32(a0, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 704);
                    PES6_CALL(switchMotion, 0x982374);
                    goto L98237C;
                }
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 182);
                PES6_CALL(switchMotion, 0x982364);
                goto L98237C;

            L97FF80:
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(v0, 1);
                delay(0x97FF88);
                setStep(R.u32(v0));
                return checkIntervention();

            L97FF60:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L97FF80;

            L98237C:
                R.s32(v0, 0x590000u);
                R.s32(v1, 8);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v0, R.u32(v0) >> 1);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                delay(0x982390);
                setStep(R.u32(v1));
                PES6_BACK(0x981320);
                return checkIntervention();
            }

            // 0x97FFFC  Step 8
            Result advanceMotion()
            {
                R.s32(a1, -200);
                PES6_CALL(0xA99360, 0x97FFFC);
                R.s32(a0, word(info));
                PES6_CALL(clampFrame, 0x980004);
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.u64(a0, R(s3));
                R.s32(v1, 12 * R.u32(a1));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint32_t>(player + savedSpeed, R.u32(v0));
                PES6_CALL(sampleMovement, 0x980028);
                R.s32(v0, byte(countdown));
                if (!R(v0))
                    goto L9800BC;
                c->f[0] = g.read<float>(player + posX);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (R.s(v0) <= 0)
                    R.s32(v0, 0u - R.u32(v0));

                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x46520000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                    goto L9800BC;
                c->f[0] = g.read<float>(player + posZ);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (R.s(v0) <= 0)
                    R.s32(v0, 0u - R.u32(v0));

                c->f[0] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[0]));
                R.s32(v0, 0x46080000u);
                R.u64(v0, R(v0) | 0x6400);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000)
                    goto L9800D8;

            L9800BC:
                R.u64(at, R(s4) < 16384);
                if (!R(at))
                {
                    R.s32(v0, 12);
                    setStep(R.u32(v0));
                    goto L9800D8;
                }
                R.s32(v0, 10);
                setStep(R.u32(v0));

            L9800D8:
                R.s32(v0, half(travel));
                delay(0x9800DC);
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                return checkIntervention();
            }

            // 0x9800E4  Step 10
            Result updateApproach()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x9800E4);
                R.s32(v0, byte(0x1D5));
                if (R(v0))
                {
                    if (restartBearing(1))
                        goto L9823D8;
                    R.s32(v0, half(ballBearing));
                    goto L982418;
                }
                R.s32(a1, half(ballBearing));

            L9800FC:
                R.u64(a0, R(s3));
                PES6_CALL(0x97A6D0, 0x9800FC);
                R.s32(v0, 11);
                delay(0x980108);
                setStep(R.u32(v0));
                return checkIntervention();

            L9823D8:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L982418;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 212);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 208);
                PES6_CALL(0xB798F0, 0x9823F4);
                c->f[12] = g.read<float>(g.sp() + 0xD4);
                c->f[13] = g.read<float>(g.sp() + 0xD0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x982404);
                R.u64(v0, R(v0) & 0xffff);

            L982418:
                delay(0x982418);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x9800FC);
                goto L9800FC;
            }

            // 0x980110  Step 11
            Result alignFacing()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x980110);
                R.s32(at, 0x100000u);
                R.u64(at, R(s4) < R(at));
                if (!R(at))
                {
                    R.u64(a0, R(s3));
                    R.u64(a1, 0);
                    PES6_CALL(0x979270, 0x980144);
                    if (!R(v0))
                        goto L980160;
                    R.s32(v0, 12);
                    delay(0x980158);
                    setStep(R.u32(v0));
                    return checkIntervention();
                }
                R.u64(a0, R(s3));
                R.s32(a1, 1);
                PES6_CALL(0x979270, 0x98012C);
                if (!R(v0))
                    goto L980160;
                return checkIntervention();

            L980160:
                R.s32(v0, g.read<int16_t>(player + nearThreshold));
                R.u64(at, R(v0) < R(s4));
                if (!R(at))
                    return checkIntervention();
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 1024);
                if (!R(at))
                    return checkIntervention();
                R.u64(a1, R(s4));
                R.u64(a0, R(s3));
                PES6_CALL(0x904240, 0x980184);
                if (!R(v0))
                    return checkIntervention();
                R.s32(v1, word(info));
                R.s32(v0, 910);
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                delay(0x9801A0);
                R.u64(s0, 0);
                if (R(v1) == R(v0))
                {
                    R.s32(s0, 1);
                    goto L9801B4;
                }
                delay(0x9801A8);
                R.u64(a0, R(s3));
                PES6_CALL_NOP(0xA0C990, 0x982420);
                if (!R(v0))
                {
                    PES6_BACK(0x9801B4);
                    goto L9801B4;
                }
                delay(0x982430);
                R.s32(s0, 1);
                PES6_BACK(0x9801B4);

            L9801B4:
                R.s32(a1, 1);
                if (R(s0) != R(a1))
                    return checkIntervention();
                R.s32(a0, word(info));
                R.s32(v0, 910);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                {
                    delay(0x9801CC);
                    R.u64(a0, R(s3));
                    PES6_CALL_NOP(0xA09690, 0x980228);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L980234;
                }
                R.s32(v0, 897);
                if (R(v1) == R(v0))
                    goto L980234;
                R.s32(v0, 899);
                if (R(v1) == R(v0))
                    goto L980234;
                R.s32(v0, 182);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, g.read<uint8_t>(R.u32(a0) + 0x2D));
                    R.s32(v1, -1);
                    R.s32(v0, half(facing));
                    if (R(a0)) SET_GPR_VEC(c, a1, g.reg128(v1));
                    R.s32(v1, R.u32(a1) << 1);
                    R.s32(v1, R.u32(v1) + R.u32(a1));
                    R.s32(v1, R.u32(v1) << 11);
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L980234;
                }
                R.s32(v0, 12);
                goto L980238;

            L980234:
                R.s32(v0, 12);

            L980238:
                delay(0x980238);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x980240  Step 64
            Result remapRunCycle()
            {
                R.s32(v0, 182);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto L980270;
                R.s32(v0, 692);
                if (R(v1) == R(v0))
                    goto L980270;
                R.s32(v0, 704);
                if (R(v1) == R(v0))
                    goto L980270;
                R.u64(a0, R(s3));
                goto L98027C;

            L980270:
                PES6_CALL_NOP(clampFrame, 0x980270);
                R.u64(a0, R(s3));

            L98027C:
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x98027C);
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L9802A8;
                if (!R(v0))
                    goto L9802A8;
                R.s32(v0, R.u32(v0) - 2);

            L9802A8:
                if (R(a0) == R(v0))
                {
                    c->f[12] = g.read<float>(player + aimX);
                    R.s32(s2, half(desiredFacing));
                    c->f[13] = g.read<float>(player + aimZ);
                    R.u64(a0, R(s3));
                    PES6_CALL(angleTo, 0x982440);
                    if (aimAroundPost())
                    {
                        PES6_CALL(angleTo, 0x982554);
                        goto L98255C;
                    }
                    goto L982564;
                }
                if (restartBearing(1))
                    goto L9802F0;
                R.s32(v0, half(ballBearing));
                goto L980330;

            L98255C:
                R.u64(v0, R(v0) & 0xffff);
                goto L9825A0;

            L982564:
                if (restartBearing(6))
                    goto L9825AC;

            L98259C:
                R.u64(v0, R(a1) & 0xffff);

            L9825A0:
                R.u64(s1, R(v0) & 0xffff);
                delay(0x9825A4);
                g.write<uint32_t>(player + aimBearing, R.u32(s1));
                PES6_BACK(0x98033C);
                goto L98033C;

            L9802F0:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L980330;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 204);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 200);
                PES6_CALL(0xB798F0, 0x98030C);
                c->f[12] = g.read<float>(g.sp() + 0xCC);
                c->f[13] = g.read<float>(g.sp() + 0xC8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x98031C);
                R.u64(v0, R(v0) & 0xffff);

            L980330:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(s2, R(v0) & 0xffff);
                R.s32(s1, half(aimBearing));

            L98033C:
                R.u64(a0, R(s1));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0x980340);
                R.s32(a0, half(facing));
                R.u64(s5, R(v0) & 0xffff);
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x980350);
                R.s32(a1, half(travel));
                R.u64(s0, R(v0) & 0xffff);
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0x980360);
                R.s32(a0, half(travel));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x98036C);
                R.u64(t1, R(s6));
                R.u64(a0, R(s3));
                R.u64(a1, R(s1));
                R.u64(a2, R(s5));
                R.u64(a3, R(s0));
                R.u64(t0, R(s4));
                R.s32(t2, 3);
                PES6_CALL(0x90AD50, 0x98038C);
                g.write<uint8_t>(player + 0x4A, R.u32(v0));
                R.s32(v1, byte(0x4A));
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                {
                    delay(0x9803A0);
                    R.s32(a0, half(travel));
                    R.s32(v0, half(facing));
                    if (R(v0) != R(a0))
                        goto L980488;
                    R.s32(at, 0x20000u);
                    R.u64(at, R(at) | 0x4001);
                    R.u64(at, R(s4) < R(at));
                    if (R(at))
                        goto L980488;
                    R.u64(a1, R(s1));
                    PES6_CALL(coarseDistance, 0x98042C);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 11);
                    if (!R(at))
                        goto L980488;
                    R.s32(a0, byte(speedAdjustment));
                    R.s32(v0, 5376);
                    R.s32(a1, word(speed));
                    R.s32(v1, 12 * R.u32(a0));
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    R.u64(v0, R.s(a1) < R.s(v0));
                    if (R(v0))
                        goto L980488;
                    R.s32(v0, 0x590000u);
                    R.s32(v1, 7);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                    R.s32(a0, 2);
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    delay(0x980480);
                    setStep(R.u32(v1));
                    goto L98048C;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x90000u);
                    R.u64(v0, R(s4) < R(v0));
                    if (R(v0))
                    {
                        R.s32(a0, half(travel));
                        R.u64(a1, R(s1));
                        PES6_CALL(coarseDistance, 0x9825BC);
                        R.u64(v0, R(v0) & 0xffff);
                        R.u64(at, R.s(v0) < 33);
                        if (!R(at))
                        {
                            PES6_BACK(0x9803FC);
                            goto L9803FC;
                        }
                        delay(0x9825D4);
                        R.u64(a0, 0);
                        PES6_BACK(0x98048C);
                        goto L98048C;
                    }
                    goto L9803FC;
                }
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto L9803D0;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                    goto L9803D0;
                delay(0x9803C8);
                R.u64(a0, 0);
                goto L98048C;

            L9825AC:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x9825AC);
                delay(0x9825B4);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x98259C);
                goto L98259C;

            L980488:
                R.u64(a0, 0);

            L98048C:
                R.s32(v0, 2);
                if (R(a0) == R(v0))
                    return checkIntervention();
                if (!R(a0))
                {
                    R.s32(a0, half(facing));
                    R.s32(a1, half(travel));
                    PES6_CALL(coarseDistance, 0x9825DC);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 9);
                    if (!R(at))
                    {
                        PES6_BACK(0x9804A0);
                        goto L9804A0;
                    }
                    R.u64(v0, R(s0) & 0xffff);
                    R.u64(v0, R.s(v0) < 4096);
                    if (R(v0))
                    {
                        PES6_BACK(0x9804A0);
                        goto L9804A0;
                    }
                    R.u64(a1, R(s2));
                    R.u64(a2, R(s1));
                    R.u64(a3, R(s0));
                    R.u64(t0, R(s4));
                    R.u64(a0, R(s3));
                    PES6_CALL(0x97BD60, 0x982614);
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }

            L9804A0:
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 6400);
                R.s32(a0, word(speed));
                R.s32(v1, R.u32(a1) << 1);
                R.s32(v1, R.u32(v1) + R.u32(a1));
                R.s32(a1, R.u32(v1) << 2);
                R.s32(v0, R.u32(v0) - R.u32(a1));
                R.u64(at, R.s(a0) < R.s(v0));
                if (!R(at))
                    goto L982624;
                R.s32(v1, word(targetSpeed));
                R.s32(v0, 4864);
                R.s32(v0, R.u32(v0) - R.u32(a1));
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at))
                    goto L982624;
                R.s32(a0, word(info));
                R.s32(v0, 692);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) != R(v0))
                {
                    c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                    R.s32(a1, 191);
                    PES6_CALL(switchMotion, 0x980508);
                    R.s32(a0, word(info));
                    goto L980514;
                }
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                R.s32(a1, 696);
                PES6_CALL(switchMotion, 0x9804F8);
                R.s32(a0, word(info));
                goto L980514;

            L9803FC:
                R.s32(v0, 13);
                R.s32(a0, 2);
                delay(0x980404);
                setStep(R.u32(v0));
                goto L98048C;

            L9803D0:
                R.s32(v0, 0x590000u);
                R.s32(v1, 32);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(a0, 2);
                R.s32(v0, R.u32(v0) >> 1);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                delay(0x9803E8);
                setStep(R.u32(v1));
                goto L98048C;

            L982624:
                R.u64(v0, R(s5) & 0xffff);
                R.u64(at, R.s(v0) < 23);
                if (!R(at))
                {
                    R.u64(v1, R(s1) & 0xffff);
                    R.u64(v0, R(s2) & 0xffff);
                    R.s32(v1, R.u32(v1) - R.u32(v0));
                    R.u64(a2, R(s1));
                    R.s32(v0, 0x10000u);
                    R.u64(a3, R(s2));
                    R.s32(v1, R.u32(v1) + R.u32(v0));
                    R.u64(a0, R(s3));
                    R.s32(v0, 0x8001);
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a1, R.s(v1) < R.s(v0));
                    PES6_CALL(updateTransition, 0x98270C);
                    delay(0x982714);
                    R.s32(v0, g.read<int16_t>(player + nearThreshold));
                    PES6_BACK(0x9826CC);
                    goto L9826CC;
                }
                R.u64(at, R.s(a0) < 4353);
                if (R(at))
                    goto L98265C;
                R.s32(a0, word(info));
                R.s32(a1, 692);
                R.s32(v0, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v0) == R(a1))
                    goto L98265C;
                c->f[12] = g.read<float>(R.u32(a0) + 0x38);
                PES6_CALL(switchMotion, 0x982654);

            L98265C:
                R.s32(a1, half(facing));
                R.u64(a0, R(s1));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0x982664);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.s32(v1, half(facing));
                R.s32(v0, 704);
                g.write<uint16_t>(player + travel, R.u32(v1));
                g.write<uint16_t>(player + savedHeading, R.u32(s1));
                R.s32(v1, word(targetSpeed));
                g.write<uint32_t>(player + savedSpeed, R.u32(v1));
                R.s32(v1, word(info));
                R.s32(v1, g.read<uint16_t>(R.u32(v1) + 0x30));
                if (R(v1) != R(v0))
                    goto L98271C;
                R.s32(a0, byte(speedAdjustment));
                R.s32(v0, 4352);
                R.s32(a1, word(speed));
                R.s32(v1, 12 * R.u32(a0));
                R.s32(v0, R.u32(v0) - R.u32(v1));
                R.u64(at, R.s(a1) < R.s(v0));
                if (!R(at))
                    goto L98271C;
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x9826C0);

            L9826C8:
                R.s32(v0, g.read<int16_t>(player + nearThreshold));

            L9826CC:
                R.u64(at, R(s4) < R(v0));
                if (!R(at))
                {
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                g.write<uint32_t>(player + pendingCommands, 0);
                R.s32(v0, 10);
                delay(0x9826E0);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L980514:
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x980514);
                R.s32(v0, 23);
                delay(0x980520);
                setStep(R.u32(v0));
                return checkIntervention();

            L98271C:
                R.s32(v0, byte(speedAdjustment));
                R.u64(a0, R(s3));
                R.s32(a1, word(targetSpeed));
                R.s32(a2, R.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0x982728);
                PES6_BACK(0x9826C8);
                goto L9826C8;
            }

            // 0x980528  Step 23
            Result changeStride()
            {
                PES6_CALL_NOP(clampFrame, 0x980528);
                R.u64(a0, R(s3));
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x980534);
                R.s32(v0, byte(0x3F));
                if (!R(v0))
                {
                    R.s32(a0, half(facing));
                    R.s32(a1, half(travel));
                    PES6_CALL(coarseDistance, 0x982738);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 9);
                    if (!R(at))
                    {
                        PES6_BACK(0x980548);
                        goto L980548;
                    }
                    R.s32(v0, 0x590000u);
                    R.s32(v1, byte(actorId));
                    R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                    R.u64(v0, R(v1) & 0x1);
                    R.u64(a0, R(a0) & 0x1);
                    if (R.s(v1) >= 0)
                        goto L982774;
                    if (!R(v0))
                        goto L982774;
                    R.s32(v0, R.u32(v0) - 2);
                    goto L982774;
                }

            L980548:
                R.s32(s2, half(desiredFacing));
                R.s32(s1, half(aimBearing));

            L980550:
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x980554);
                R.s32(a0, half(travel));
                R.u64(s7, R(v0) & 0xffff);
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x980564);
                R.u64(s8, R(v0) & 0xffff);
                R.u64(a0, R(s1));
                R.u64(a1, R(s2));
                PES6_CALL(coarseDistance, 0x980574);
                R.u64(s0, R(v0) & 0xffff);
                R.u64(t1, R(s6));
                R.u64(a0, R(s3));
                R.u64(a1, R(s1));
                R.u64(a2, R(s0));
                R.u64(a3, R(s7));
                R.u64(t0, R(s4));
                R.s32(t2, 3);
                R.s32(s5, 1);
                PES6_CALL(0x90AD50, 0x98059C);
                g.write<uint8_t>(player + 0x4A, R.u32(v0));
                R.s32(v1, byte(0x4A));
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                {
                    delay(0x9805B0);
                    R.s32(a0, half(travel));
                    R.s32(v0, half(facing));
                    if (R(v0) != R(a0))
                        goto L980688;
                    R.s32(at, 0x20000u);
                    R.u64(at, R(at) | 0x4001);
                    R.u64(at, R(s4) < R(at));
                    if (R(at))
                        goto L980688;
                    R.u64(a1, R(s1));
                    PES6_CALL(coarseDistance, 0x980634);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(v0) < 11);
                    if (!R(at))
                        goto L980688;
                    R.s32(a0, byte(speedAdjustment));
                    R.s32(v0, 5376);
                    R.s32(a1, word(speed));
                    R.s32(v1, 12 * R.u32(a0));
                    R.s32(v0, R.u32(v0) - R.u32(v1));
                    R.u64(v0, R.s(a1) < R.s(v0));
                    if (R(v0))
                        goto L980688;
                    R.s32(v0, 0x590000u);
                    R.s32(v1, 7);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                    g.write<uint8_t>(player + countdown, R.u32(v0));
                    setStep(R.u32(v1));
                    goto L980688;
                }
                if (!R(v1))
                {
                    R.s32(at, 0x90000u);
                    R.u64(at, R(s4) < R(at));
                    if (!R(at))
                    {
                        R.s32(v0, 13);
                        delay(0x982990);
                        setStep(R.u32(v0));
                        PES6_BACK(0x98068C);
                        goto L98068C;
                    }
                    delay(0x98060C);
                    R.u64(s5, 0);
                    goto L98068C;
                }
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto L9805E0;
                R.u64(v0, R(s5));
                if (R(v1) == R(v0))
                    goto L9805E0;
                delay(0x9805D8);
                R.u64(s5, 0);
                goto L98068C;

            L982774:
                if (R(a0) == R(v0))
                {
                    c->f[12] = g.read<float>(player + aimX);
                    R.s32(s2, half(desiredFacing));
                    c->f[13] = g.read<float>(player + aimZ);
                    R.u64(a0, R(s3));
                    PES6_CALL(angleTo, 0x982814);
                    if (aimAroundPost())
                    {
                        PES6_CALL(angleTo, 0x982928);
                        goto L982930;
                    }
                    goto L982938;
                }
                if (restartBearing(1))
                    goto L9827BC;
                R.s32(v0, half(ballBearing));
                goto L9827FC;

            L980688:
                R.u64(s5, 0);

            L98068C:
                R.s32(v0, 2);
                if (R(s5) == R(v0))
                    return checkIntervention();
                if (R(s5))
                    goto L9829B4;
                R.u64(v0, R(s7) & 0xffff);
                R.u64(v0, R.s(v0) < 4096);
                if (R(v0))
                    goto L9829B4;
                R.u64(v0, R(s8) & 0xffff);
                R.u64(v0, R.s(v0) < 4096);
                if (R(v0))
                    goto L9829B4;
                R.s32(a0, word(info));
                PES6_CALL(0x207920, 0x9806C0);
                if (R.s(v0) > 0)
                {
                    R.u64(a1, R(s2));
                    R.u64(a2, R(s1));
                    R.u64(a3, R(s7));
                    R.u64(t0, R(s4));
                    R.u64(a0, R(s3));
                    PES6_CALL(0x97BD60, 0x9829A4);
                    PES6_BACK(0x981320);
                    return checkIntervention();
                }
                R.s32(v0, 1);
                g.write<uint8_t>(player + countdown, R.u32(v0));
                goto L9829B4;

            L9805E0:
                R.s32(v0, 0x590000u);
                R.s32(s5, 2);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1BE4));
                R.s32(v1, R.u32(v1) >> 1);
                R.s32(v0, 32);
                g.write<uint8_t>(player + countdown, R.u32(v1));
                delay(0x9805F8);
                setStep(R.u32(v0));
                goto L98068C;

            L982930:
                R.u64(v0, R(v0) & 0xffff);
                goto L982974;

            L982938:
                if (restartBearing(6))
                    goto L982980;

            L982970:
                R.u64(v0, R(a1) & 0xffff);

            L982974:
                R.u64(s1, R(v0) & 0xffff);
                delay(0x982978);
                g.write<uint32_t>(player + aimBearing, R.u32(s1));
                PES6_BACK(0x980550);
                goto L980550;

            L9827BC:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L9827FC;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 196);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 192);
                PES6_CALL(0xB798F0, 0x9827D8);
                c->f[12] = g.read<float>(g.sp() + 0xC4);
                c->f[13] = g.read<float>(g.sp() + 0xC0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x9827E8);
                R.u64(v0, R(v0) & 0xffff);

            L9827FC:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.s32(s1, half(aimBearing));
                delay(0x982804);
                R.u64(s2, R(v0) & 0xffff);
                PES6_BACK(0x980550);
                goto L980550;

            L9829B4:
                R.s32(a1, half(travel));
                R.u64(a0, R(s2));
                PES6_CALL(coarseDistance, 0x9829B8);
                R.s32(a1, half(facing));
                R.u64(a0, R(s1));
                R.s32(a2, 512);
                PES6_CALL(turnAtTickRate, 0x9829C8);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s1));
                R.s32(a1, half(travel));
                R.s32(a2, 1024);
                PES6_CALL(turnAtTickRate, 0x9829DC);
                g.write<uint16_t>(player + travel, R.u32(v0));
                g.write<uint16_t>(player + savedHeading, R.u32(s1));
                R.s32(a0, word(targetSpeed));
                R.s32(a1, 4096);
                PES6_CALL(0xA1FE80, 0x9829F0);
                R.s32(a1, byte(speedAdjustment));
                R.u64(a0, R(v0));
                R.s32(v1, 4864);
                R.s32(v0, 12 * R.u32(a1));
                R.s32(a1, R.u32(v1) - R.u32(v0));
                PES6_CALL(minSigned, 0x982A10);
                R.s32(v1, word(info));
                R.u64(a1, R(v0));
                R.s32(v0, g.read<uint32_t>(R.u32(v1) + 0x4));
                c->f[0] = g.read<float>(R.u32(v1) + 0x38);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x1));
                R.s32(v0, R.u32(v0) << 1);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                R.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (!(c->fcr31 & 0x800000))
                {
                    delay(0x982A40);
                    R.s32(v0, byte(speedAdjustment));
                    PES6_BACK(0x9806EC);
                    R.u64(a0, R(s3));
                    R.s32(a2, R.u32(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0x9806F0);
                    R.s32(a0, word(info));
                    R.s32(v0, 696);
                    R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                    if (R(v1) != R(v0))
                    {
                        delay(0x980704);
                        R.u64(v0, R(s0) & 0xffff);
                        R.u64(at, R.s(v0) < 14);
                        if (!R(at))
                            goto L9807A4;
                        c->f[1] = g.read<float>(R.u32(a0) + 0x38);
                        R.s32(v0, 0x4F000000u);
                        c->f[0] = std::bit_cast<float>(R.u32(v0));
                        R.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                        if (c->fcr31 & 0x800000)
                        {
                            c->f[0] = ps2::sub(c->f[1], c->f[0]);
                            goto L980784;
                        }
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));
                        R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                        R.u64(a2, R(a2) & 0xffff);
                        goto L98079C;
                    }
                    R.u64(v0, R(s0) & 0xffff);
                    R.u64(at, R.s(v0) < 31);
                    if (R(at))
                        goto L9807A4;
                    R.u64(v1, R(s1) & 0xffff);
                    R.u64(v0, R(s2) & 0xffff);
                    R.s32(v1, R.u32(v1) - R.u32(v0));
                    R.s32(a1, 191);
                    R.s32(v0, 0x10000u);
                    R.s32(v1, R.u32(v1) + R.u32(v0));
                    R.s32(v0, 0x8001);
                    R.u64(v1, R(v1) & 0xffff);
                    R.u64(a2, R.s(v1) < R.s(v0));
                    PES6_CALL(0x208750, 0x98073C);
                    goto L9807A4;
                }
                PES6_BACK(0x9806DC);
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x9806DC);
                delay(0x9806E4);
                R.s32(v0, g.read<int16_t>(player + nearThreshold));
                goto L9807A8;

            L982980:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x982980);
                delay(0x982988);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x982970);
                goto L982970;

            L9807A4:
                R.s32(v0, g.read<int16_t>(player + nearThreshold));

            L9807A8:
                R.u64(v0, R(s4) < R(v0));
                if (R(v0))
                {
                    g.write<uint32_t>(player + pendingCommands, 0);
                    R.s32(v0, word(speed));
                    if (R(v0))
                    {
                        R.s32(v0, 10);
                        delay(0x982B7C);
                        setStep(R.u32(v0));
                        PES6_BACK(0x981320);
                        return checkIntervention();
                    }
                    R.s32(v1, half(facing));
                    R.s32(v0, 6);
                    g.write<uint16_t>(player + desiredTravel, R.u32(v1));
                    R.s32(v1, byte(0x201));
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(s0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                        goto L982AE0;
                    }
                    R.s32(v0, 5);
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(s0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                        goto L982AE0;
                    }
                    R.s32(v0, 4);
                    if (R(v1) == R(v0))
                        goto L982AC0;
                    R.s32(v0, 1);
                    if (R(v1) == R(v0))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(s0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                        goto L982AE0;
                    }
                    if (!R(v1))
                    {
                        R.s32(v0, 0x590000u);
                        R.s32(s0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                        goto L982AE0;
                    }
                    goto L982AC0;
                }
                R.s32(v0, 0x90000u);
                R.u64(v0, R(s4) < R(v0));
                if (R(v0))
                    return checkIntervention();
                R.s32(v0, byte(countdown));
                if (R(v0))
                    return checkIntervention();
                R.s32(a1, byte(speedAdjustment));
                R.s32(v0, 4352);
                R.s32(v1, word(speed));
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (!R(at))
                    return checkIntervention();
                R.s32(v1, word(targetSpeed));
                R.s32(v0, 4864);
                R.s32(v0, R.u32(v0) - R.u32(a0));
                R.u64(at, R.s(v0) < R.s(v1));
                if (R(at))
                {
                    R.s32(v1, 6400);
                    goto L982B88;
                }
                R.u64(v0, R(s4) << 32);
                R.s32(at, 0x240000u);
                R.u64(v0, R(v0) >> 32);
                R.u64(at, R(at) | 0x1);
                R.u64(at, R(v0) < R(at));
                if (R(at))
                    return checkIntervention();
                R.s32(v1, 6400);
                goto L982B88;

            L980784:
                R.s32(v0, 0x80000000u);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a2, R(a2) | R(v0));
                R.u64(a2, R(a2) & 0xffff);

            L98079C:
                R.s32(a1, 696);
                PES6_CALL(setMotion, 0x98079C);
                goto L9807A4;

            L982AE0:
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L982B58;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L982B58;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L982B38;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L982B58;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L982B58;
                }
                goto L982B38;

            L982AC0:
                R.s32(v0, 0x590000u);
                R.s32(s0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L982AE0;

            L982B88:
                R.s32(v0, 1);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                g.write<uint32_t>(player + targetSpeed, R.u32(v1));
                delay(0x982B94);
                setStep(R.u32(v0));
                PES6_BACK(0x981320);
                return checkIntervention();

            L982B58:
                R.u64(v0, R(v0) & 0xff);
                R.s32(a0, R.u32(v0) << 1);
                PES6_CALL(0xBBB8C0, 0x982B5C);
                R.u64(a0, R(s0) & 0xff);
                R.s32(v1, 4);
                R.s32(v0, R.u32(a0) + R.u32(v0));
                g.write<uint8_t>(player + countdown, R.u32(v0));
                delay(0x982B74);
                setStep(R.u32(v1));
                PES6_BACK(0x981320);
                return checkIntervention();

            L982B38:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L982B58;
            }

            // 0x980834  Step 13
            Result adjustApproachSpeed()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x980834);
                R.s32(v1, word(info));
                R.s32(v0, g.read<uint16_t>(R.u32(v1) + 0x30));
                R.s32(v0, R.u32(v0) - 188);
                R.u64(at, R(v0) < 2);
                if (!R(at))
                    goto L980884;
                c->f[1] = g.read<float>(R.u32(v1) + 0x38);
                R.s32(v0, 0x41A00000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (c->fcr31 & 0x800000)
                {
                    R.s32(a0, half(facing));
                    R.s32(s0, half(turnStep));
                    R.s32(a1, half(0x36));
                    PES6_CALL(headingDistance, 0x982BA0);
                    R.u64(v0, R(v0) & 0xffff);
                    R.u64(at, R.s(s0) < R.s(v0));
                    if (!R(at))
                    {
                        R.s32(v0, half(0x36));
                        delay(0x982BF0);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        PES6_BACK(0x982BE0);
                        goto L982BE0;
                    }
                    mirroredTurn(s0);
                    R.s32(v0, half(facing));
                    R.u64(v1, R(v1) & 0xffff);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    goto L982BE0;
                }
                g.write<uint32_t>(player + speed, 0);

            L980874:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x980874);
                if (!R(v0))
                    return checkIntervention();

            L980884:
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L9808A8;
                if (!R(v0))
                    goto L9808A8;
                R.s32(v0, R.u32(v0) - 2);

            L9808A8:
                if (R(a0) == R(v0))
                {
                    c->f[12] = g.read<float>(player + aimX);
                    R.s32(s0, half(desiredFacing));
                    c->f[13] = g.read<float>(player + aimZ);
                    R.u64(a0, R(s3));
                    PES6_CALL(angleTo, 0x982C00);
                    if (aimAroundPost())
                    {
                        PES6_CALL(angleTo, 0x982D14);
                        goto L982D1C;
                    }
                    goto L982D24;
                }
                if (restartBearing(1))
                    goto L9808F0;
                R.s32(v0, half(ballBearing));
                goto L980930;

            L982BE0:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x982BE0);
                PES6_BACK(0x980874);
                goto L980874;

            L982D1C:
                R.u64(v0, R(v0) & 0xffff);
                goto L982D60;

            L982D24:
                if (restartBearing(6))
                    goto L982D6C;

            L982D5C:
                R.u64(v0, R(a1) & 0xffff);

            L982D60:
                R.u64(s1, R(v0) & 0xffff);
                delay(0x982D64);
                g.write<uint32_t>(player + aimBearing, R.u32(s1));
                PES6_BACK(0x98093C);
                goto L98093C;

            L9808F0:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L980930;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 188);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 184);
                PES6_CALL(0xB798F0, 0x98090C);
                c->f[12] = g.read<float>(g.sp() + 0xBC);
                c->f[13] = g.read<float>(g.sp() + 0xB8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x98091C);
                R.u64(v0, R(v0) & 0xffff);

            L980930:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(s1, half(aimBearing));

            L98093C:
                R.u64(a0, R(s1));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0x980940);
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x98094C);
                R.s32(a1, half(travel));
                R.u64(a0, R(s0));
                PES6_CALL(coarseDistance, 0x980958);
                R.s32(a0, half(travel));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x980964);
                R.u64(a1, R(s0));
                R.u64(a0, R(s3));
                PES6_CALL(0xA0BB20, 0x980970);
                if (R(v0))
                    return checkIntervention();
                R.s32(v0, 40);
                delay(0x980984);
                setStep(R.u32(v0));
                return checkIntervention();

            L982D6C:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x982D6C);
                delay(0x982D74);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x982D5C);
                goto L982D5C;
            }

            // 0x98098C  Step 27
            Result trackMotionBearing()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x98098C);
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L9809B8;
                if (!R(v0))
                    goto L9809B8;
                R.s32(v0, R.u32(v0) - 2);

            L9809B8:
                if (R(a0) == R(v0))
                {
                    c->f[12] = g.read<float>(player + aimX);
                    R.s32(s0, half(desiredFacing));
                    c->f[13] = g.read<float>(player + aimZ);
                    R.u64(a0, R(s3));
                    PES6_CALL(angleTo, 0x982D84);
                    if (aimAroundPost())
                    {
                        PES6_CALL(angleTo, 0x982E98);
                        goto L982EA0;
                    }
                    goto L982EA8;
                }
                if (restartBearing(1))
                    goto L980A00;
                R.s32(v0, half(ballBearing));
                goto L980A40;

            L982EA0:
                R.u64(v0, R(v0) & 0xffff);
                goto L982EE4;

            L982EA8:
                if (restartBearing(6))
                    goto L982EF0;

            L982EE0:
                R.u64(v0, R(a1) & 0xffff);

            L982EE4:
                R.u64(s1, R(v0) & 0xffff);
                delay(0x982EE8);
                g.write<uint32_t>(player + aimBearing, R.u32(s1));
                PES6_BACK(0x980A4C);
                goto L980A4C;

            L980A00:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L980A40;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 180);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 176);
                PES6_CALL(0xB798F0, 0x980A1C);
                c->f[12] = g.read<float>(g.sp() + 0xB4);
                c->f[13] = g.read<float>(g.sp() + 0xB0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x980A2C);
                R.u64(v0, R(v0) & 0xffff);

            L980A40:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(s1, half(aimBearing));

            L980A4C:
                R.u64(a0, R(s1));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0x980A50);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(v0) < 23);
                if (!R(at))
                {
                    R.u64(v1, R(s1) & 0xffff);
                    R.u64(v0, R(s0) & 0xffff);
                    R.s32(v1, R.u32(v1) - R.u32(v0));
                    R.s32(v0, 0x10000u);
                    R.s32(v0, R.u32(v1) + R.u32(v0));
                    R.u64(a0, R(v0) & 0xffff);
                    R.s32(v1, 0x8001);
                    R.s32(v0, word(info));
                    R.u64(v1, R.s(a0) < R.s(v1));
                    delay(0x982F20);
                    g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(v1));
                    PES6_BACK(0x980A68);
                    goto L980A68;
                }

            L980A68:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x980A68);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x980A70);
                if (!R(v0))
                    return checkIntervention();
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0x980A80);
                R.s32(v0, 1);
                delay(0x980A8C);
                setStep(R.u32(v0));
                return checkIntervention();

            L982EF0:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x982EF0);
                delay(0x982EF8);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x982EE0);
                goto L982EE0;
            }

            // 0x980A94  Step 28
            Result setSideTarget()
            {
                R.s32(v1, -1);
                R.s32(v0, 1);
                c->f[0] = g.read<float>(player + posX);
                if (R(a1)) SET_GPR_VEC(c, v1, g.reg128(v0));
                R.s32(v0, R.u32(v1) << 3);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 2);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                R.s32(v0, R.u32(v0) << 4);
                c->f[1] = std::bit_cast<float>(R.u32(v0));
                c->f[1] = ps2::fromInt(std::bit_cast<int32_t>(c->f[1]));
                c->f[0] = ps2::add(c->f[0], c->f[1]);
                g.write<float>(player + aimX, c->f[0]);
                c->f[0] = g.read<float>(player + posZ);
                g.write<float>(player + aimZ, c->f[0]);
                c->f[12] = g.read<float>(player + aimX);
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x980ADC);
                R.u64(v0, R(v0) & 0xffff);
                g.write<uint32_t>(player + aimBearing, R.u32(v0));
                c->f[12] = g.read<float>(player + aimX);
                c->f[13] = g.read<float>(player + aimZ);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x980AF4);
                g.write<uint16_t>(player + desiredTravel, R.u32(v0));
                R.s32(v0, 0x590000u);
                R.s32(v1, g.read<uint8_t>(R.u32(v0) + 0x1F24));
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                    goto L980B40;
                R.s32(v0, 3);
                if (R(v1) == R(v0))
                    goto L980B40;
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                    goto L980B40;
                R.s32(v0, 2);
                if (R(v1) == R(v0))
                    goto L980B40;
                R.s32(v0, half(ballBearing));
                goto L980B80;

            L980B40:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L980B80;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 172);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 168);
                PES6_CALL(0xB798F0, 0x980B5C);
                c->f[12] = g.read<float>(g.sp() + 0xAC);
                c->f[13] = g.read<float>(g.sp() + 0xA8);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x980B6C);
                R.u64(v0, R(v0) & 0xffff);

            L980B80:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                g.write<uint8_t>(player + turnTimer, 0);
                g.write<uint8_t>(player + countdown, 0);
                R.s32(v0, word(speed));
                R.u64(v0, R.s(v0) < 2048);
                if (R(v0))
                {
                    R.s32(v0, half(desiredTravel));
                    delay(0x982F28);
                    g.write<uint16_t>(player + travel, R.u32(v0));
                    PES6_BACK(0x980B9C);
                    goto L980B9C;
                }

            L980B9C:
                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 2816);
                R.s32(v0, word(targetSpeed));
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(v0, R.s(v0) < R.s(v1));
                if (R(v0))
                    g.write<uint32_t>(player + targetSpeed, R.u32(v1));

                R.s32(a1, byte(speedAdjustment));
                R.s32(v1, 6400);
                R.s32(v0, word(targetSpeed));
                R.s32(a0, 12 * R.u32(a1));
                R.s32(v1, R.u32(v1) - R.u32(a0));
                R.u64(at, R.s(v1) < R.s(v0));
                if (R(at))
                    goto L982F30;
                R.s32(v0, word(commands));
                R.u64(v0, R(v0) & 0x800);
                if (R(v0))
                    goto L982F30;

            L980BFC:
                R.s32(v0, 40);
                setStep(R.u32(v0));
                return followSideTarget();

            L982F30:
                delay(0x982F30);
                g.write<uint32_t>(player + targetSpeed, R.u32(v1));
                PES6_BACK(0x980BFC);
                goto L980BFC;
            }

            // 0x980C04  Step 29
            Result followSideTarget()
            {
                R.u64(a0, R(s3));
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x980C08);
                R.u64(a0, R(s3));
                R.s32(a1, 1);
                PES6_CALL(0x979270, 0x980C14);
                R.s32(v0, word(speed));
                R.u64(at, R.s(v0) < 1024);
                if (!R(at))
                    return checkIntervention();
                R.s32(v0, 40);
                delay(0x980C30);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x980C38  Step 32
            Result freeRun()
            {
                R.u64(a2, R(s6));
                R.u64(a0, R(s3));
                PES6_CALL(updateFreeRun, 0x980C3C);
                return checkIntervention();
            }

            // 0x980C4C  Step 33
            Result continueFreeRun()
            {
                R.u64(a2, R(s6));
                R.u64(a0, R(s3));
                PES6_CALL(updateFreeRun, 0x980C50);
                return checkIntervention();
            }

            // 0x980C60  Step 40
            Result freeJog()
            {
                R.u64(a2, R(s6));
                R.u64(a0, R(s3));
                PES6_CALL(updateFreeJog, 0x980C64);
                return checkIntervention();
            }

            // 0x980C74  Step 26
            Result turnToHeading()
            {
                R.s32(a2, half(turnStep));
                R.s32(a1, half(facing));
                PES6_CALL(turnToward, 0x980C78);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x980C84);
                R.s32(v0, g.read<int16_t>(player + nearThreshold));
                R.u64(at, R(v0) < R(s4));
                if (!R(at))
                    goto L980CCC;
                R.u64(a1, R(s4));
                R.u64(a0, R(s3));
                PES6_CALL(0x904240, 0x980CA0);
                if (!R(v0))
                    goto L980CCC;
                R.u64(a0, R(s3));
                PES6_CALL(0xA0C990, 0x980CB0);
                if (!R(v0))
                    goto L980CCC;
                R.s32(v0, 12);
                delay(0x980CC4);
                setStep(R.u32(v0));
                return checkIntervention();

            L980CCC:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x980CCC);
                if (!R(v0))
                    return checkIntervention();
                R.s32(v1, byte(0x201));
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L980D58;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L980D58;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L980D38;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L980D58;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L980D58;
                }
                goto L980D38;

            L980D58:
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(a0, word(info));
                R.s32(v0, 897);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto L980D98;
                R.s32(v0, 899);
                if (R(v1) == R(v0))
                    goto L980D98;
                R.s32(v0, 900);
                R.s32(a1, 447);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x980D84);
                R.s32(v0, 4);
                delay(0x980D90);
                setStep(R.u32(v0));
                return checkIntervention();

            L980D38:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L980D58;

            L980D98:
                R.u64(a1, 0);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x980D9C);
                R.s32(v0, 5);
                delay(0x980DA8);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x980DB0  Step 48
            Result turnAtRate()
            {
                R.s32(a2, 1024);
                R.s32(a1, half(facing));
                R.s32(v0, R.u32(v0) + 32767);
                R.s32(v0, R.u32(v0) + 1);
                R.u64(a0, R(v0) & 0xffff);
                PES6_CALL(turnAtTickRate, 0x980DC0);
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.u64(a0, R(s3));
                R.s32(v0, word(targetSpeed));
                g.write<uint32_t>(player + savedSpeed, R.u32(v0));
                PES6_CALL(sampleMovement, 0x980DD4);
                R.s32(v0, half(turnTarget));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                R.s32(a0, word(info));
                c->f[0] = g.read<float>(R.u32(a0) + 0x38);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(v0, R.s(v0) < 20);
                if (R(v0))
                    return checkIntervention();
                R.s32(a1, 3);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x980E08);
                R.s32(a1, half(turnTarget));
                R.u64(a0, R(s3));
                PES6_CALL(0xB046A0, 0x980E14);
                R.s32(t0, half(travel));
                R.s32(a2, 0x10000u);
                R.s32(a3, half(ballBearing));
                R.s32(a1, 0x8001);
                R.s32(v0, word(info));
                R.s32(a0, 1);
                R.s32(v1, -1);
                R.s32(a3, R.u32(t0) - R.u32(a3));
                R.s32(a2, R.u32(a3) + R.u32(a2));
                R.u64(a2, R(a2) & 0xffff);
                R.u64(a1, R.s(a2) < R.s(a1));
                g.write<uint8_t>(R.u32(v0) + 0x2D, R.u32(a1));
                R.s32(a1, word(info));
                R.s32(v0, half(turnStep));
                R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, a0);
                R.s32(v1, half(facing));
                R.u64(a0, R(a0) & 0xffff);
                R.s32(v0, 49);
                R.s32(v1, R.u32(v1) - R.u32(a0));
                g.write<uint16_t>(player + facing, R.u32(v1));
                delay(0x980E74);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x980E7C  Step 49
            Result finishTurn()
            {
                R.s32(s0, half(turnStep));
                R.s32(a1, half(turnTarget));
                PES6_CALL(headingDistance, 0x980E80);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(s0) < R.s(v0));
                if (!R(at))
                {
                    R.s32(v0, half(turnTarget));
                    delay(0x982F38);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_BACK(0x980EC0);
                    goto L980EC0;
                }
                mirroredTurn(s0);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xffff);
                R.s32(v0, R.u32(v0) - R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));

            L980EC0:
                R.u64(a0, R(s3));
                PES6_CALL(sampleMovement, 0x980EC0);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x980EC8);
                if (!R(v0))
                    return checkIntervention();
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0x980ED8);
                R.s32(v0, 12);
                delay(0x980EE4);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x980EEC  Step 9. Brake and reduce the mirrored turn increment
            // to seven tenths per tick once the motion passes frame 14.
            Result brakeToHeading()
            {
                R.s32(a1, -100);
                PES6_CALL(0xA99360, 0x980EEC);
                R.s32(v0, g.read<uint32_t>(R.u32(gp) - 0x7EA4));
                R.s32(v1, 0x44800000u);
                c->f[1] = std::bit_cast<float>(R.u32(v1));
                c->f[0] = g.read<float>(R.u32(v0));
                c->f[0] = ps2::mul(c->f[1], c->f[0]);
                c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                R.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                R.u64(a0, R(s3));
                PES6_CALL(slowDown, 0x980F10);
                R.s32(a1, word(info));
                R.s32(a0, 1);
                R.s32(v0, half(brakingTurn));
                R.s32(v1, -1);
                R.s32(a1, g.read<uint8_t>(R.u32(a1) + 0x2D));
                if (R(a1)) SET_GPR_VEC(c, a0, g.reg128(v1));
                multiply(v0, a0, a0);
                R.s32(v1, half(facing));
                R.s32(v0, 0x41600000u);
                c->f[0] = std::bit_cast<float>(R.u32(v0));
                R.u64(v0, R(a0) & 0xffff);
                R.s32(v0, R.u32(v1) - R.u32(v0));
                g.write<uint16_t>(player + facing, R.u32(v0));
                R.s32(v0, word(info));
                c->f[1] = g.read<float>(R.u32(v0) + 0x38);
                R.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                if (!(c->fcr31 & 0x800000))
                {
                    R.s32(a0, half(brakingTurn));
                    R.s32(v0, 0x66660000u);
                    R.u64(v0, R(v0) | 0x6667);
                    R.s32(v1, R.u32(a0) << 3);
                    R.s32(v1, R.u32(v1) - R.u32(a0));
                    multiply(v0, v1);
                    R.s32(v1, R.u32(v1) >> 31);
                    R.u64(v0, c->hi);
                    R.s32(v0, int32_t(R.u32(v0)) >> 2);
                    R.s32(v0, R.u32(v0) + R.u32(v1));
                    delay(0x982F68);
                    g.write<uint16_t>(player + brakingTurn, R.u32(v0));
                    PES6_BACK(0x980F60);
                    goto L980F60;
                }

            L980F60:
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x980F60);
                if (!R(v0))
                    return checkIntervention();
                R.s32(a0, word(info));
                R.s32(a1, 447);
                R.u64(a2, 0);
                PES6_CALL(setMotion, 0x980F78);
                R.s32(v1, byte(0x201));
                R.s32(v0, 6);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E0));
                    goto L980FFC;
                }
                R.s32(v0, 5);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E2));
                    goto L980FFC;
                }
                R.s32(v0, 4);
                if (R(v1) == R(v0))
                    goto L980FDC;
                R.s32(v0, 1);
                if (R(v1) == R(v0))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E6));
                    goto L980FFC;
                }
                if (!R(v1))
                {
                    R.s32(v0, 0x590000u);
                    R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E8));
                    goto L980FFC;
                }
                goto L980FDC;

            L980FFC:
                g.write<uint8_t>(player + countdown, R.u32(v0));
                R.s32(v0, 4);
                delay(0x981004);
                setStep(R.u32(v0));
                return checkIntervention();

            L980FDC:
                R.s32(v0, 0x590000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) + 0x26E4));
                goto L980FFC;
            }

            // 0x98100C  Step 128
            Result applyActionMotion()
            {
                R.s32(v0, 0x590000u);
                R.s32(v1, byte(actorId));
                R.s32(a0, g.read<uint32_t>(R.u32(v0) + 0x1DC4));
                R.u64(v0, R(v1) & 0x1);
                R.u64(a0, R(a0) & 0x1);
                if (R.s(v1) >= 0)
                    goto L981030;
                if (!R(v0))
                    goto L981030;
                R.s32(v0, R.u32(v0) - 2);

            L981030:
                if (R(a0) == R(v0))
                {
                    c->f[12] = g.read<float>(player + aimX);
                    R.s32(s0, half(desiredFacing));
                    c->f[13] = g.read<float>(player + aimZ);
                    R.u64(a0, R(s3));
                    PES6_CALL(angleTo, 0x982F78);
                    if (aimAroundPost())
                    {
                        PES6_CALL(angleTo, 0x98308C);
                        goto L983094;
                    }
                    goto L98309C;
                }
                if (restartBearing(1))
                    goto L981078;
                R.s32(v0, half(ballBearing));
                goto L9810B8;

            L983094:
                R.u64(v0, R(v0) & 0xffff);
                goto L9830D8;

            L98309C:
                if (restartBearing(6))
                    goto L9830E4;

            L9830D4:
                R.u64(v0, R(a1) & 0xffff);

            L9830D8:
                R.u64(s1, R(v0) & 0xffff);
                delay(0x9830DC);
                g.write<uint32_t>(player + aimBearing, R.u32(s1));
                PES6_BACK(0x9810C4);
                goto L9810C4;

            L981078:
                R.s32(v0, 0xCC0000u);
                R.s32(v0, g.read<uint8_t>(R.u32(v0) - 0x339E));
                if (R(v0))
                {
                    R.s32(v0, half(ballBearing));
                    goto L9810B8;
                }
                R.s32(v0, 0x590000u);
                R.s32(a0, R.u32(spr) + 164);
                R.s32(a2, g.read<uint8_t>(R.u32(v0) + 0x1E4D));
                R.s32(a1, R.u32(spr) + 160);
                PES6_CALL(0xB798F0, 0x981094);
                c->f[12] = g.read<float>(g.sp() + 0xA4);
                c->f[13] = g.read<float>(g.sp() + 0xA0);
                R.u64(a0, R(s3));
                PES6_CALL(angleTo, 0x9810A4);
                R.u64(v0, R(v0) & 0xffff);

            L9810B8:
                g.write<uint16_t>(player + desiredFacing, R.u32(v0));
                R.u64(s0, R(v0) & 0xffff);
                R.s32(s1, half(aimBearing));

            L9810C4:
                R.s32(a0, half(facing));
                R.u64(a1, R(s1));
                PES6_CALL(headingDistance, 0x9810C8);
                R.u64(a0, R(s1));
                R.u64(a1, R(s0));
                PES6_CALL(coarseDistance, 0x9810D4);
                R.s32(a0, word(info));
                R.s32(v0, 193);
                R.s32(v1, g.read<uint16_t>(R.u32(a0) + 0x30));
                if (R(v1) == R(v0))
                    goto L981270;
                R.s32(v0, 19);
                if (R(v1) == R(v0))
                    goto L981270;
                R.s32(v0, 711);
                if (R(v1) == R(v0))
                {
                    PES6_CALL_NOP(atMotionStart, 0x9811CC);
                    if (!R(v0))
                    {
                        R.s32(a0, half(turnTarget));
                        R.s32(a1, half(facing));
                        R.s32(a2, 2048);
                        PES6_CALL(turnAtTickRate, 0x9811FC);
                        g.write<uint16_t>(player + facing, R.u32(v0));
                        R.s32(a0, half(turnTarget));
                        R.s32(a1, half(travel));
                        R.s32(a2, 2048);
                        PES6_CALL(turnAtTickRate, 0x981210);
                        g.write<uint16_t>(player + travel, R.u32(v0));
                        R.s32(a0, word(speed));
                        R.s32(v0, 0x51EB0000u);
                        R.u64(v0, R(v0) | 0x851f);
                        R.s32(v1, R.u32(a0) << 1);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        R.s32(v1, R.u32(v1) << 5);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        multiply(v0, v1);
                        R.s32(v1, R.u32(v1) >> 31);
                        R.u64(v0, c->hi);
                        R.s32(v0, int32_t(R.u32(v0)) >> 5);
                        R.s32(v0, R.u32(v0) + R.u32(v1));
                        g.write<uint32_t>(player + speed, R.u32(v0));
                        R.s32(a0, word(speed));
                        R.s32(a1, 1920);
                        PES6_CALL(0xA1FE80, 0x981258);
                        g.write<uint32_t>(player + speed, R.u32(v0));
                        goto L981264;
                    }
                    R.s32(a0, word(info));
                    R.s32(a1, 915);
                    R.s32(a2, 18);
                    PES6_CALL(setMotion, 0x9811E4);
                    R.s32(v0, 13);
                    setStep(R.u32(v0));
                    goto L981264;
                }
                R.s32(v0, 914);
                if (R(v1) == R(v0))
                {
                    R.s32(a0, half(turnTarget));
                    R.s32(a2, half(turnStep));
                    R.s32(a1, half(facing));
                    PES6_CALL(turnToward, 0x981174);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    R.u64(a0, R(s3));
                    R.s32(v0, byte(speedAdjustment));
                    R.s32(a1, 1408);
                    R.s32(v0, R.u32(v0) >> 1);
                    R.s32(a2, R.u32(v0) + 16);
                    PES6_CALL(0xAFB7C0, 0x981190);
                    R.s32(v0, half(travel));
                    g.write<uint16_t>(player + savedHeading, R.u32(v0));
                    R.s32(a0, word(info));
                    PES6_CALL(atMotionStart, 0x9811A0);
                    if (!R(v0))
                        return checkProximity();
                    R.s32(a0, word(info));
                    R.s32(a1, 915);
                    R.s32(a2, 40);
                    PES6_CALL(setMotion, 0x9811B8);
                    R.s32(v0, 13);
                    delay(0x9811C4);
                    setStep(R.u32(v0));
                    return checkProximity();
                }
                R.s32(v0, 559);
                if (R(v1) == R(v0))
                    goto L981134;
                R.s32(v0, 44);
                if (R(v1) == R(v0))
                    goto L981134;
                delay(0x98112C);
                R.s32(v0, 10);
                setStep(R.u32(v0));
                return checkProximity();

            L9830E4:
                R.u64(a0, R(s3));
                PES6_CALL(0xBA1DF0, 0x9830E4);
                delay(0x9830EC);
                R.u64(a1, R(v0) & 0xffff);
                PES6_BACK(0x9830D4);
                goto L9830D4;

            L981270:
                R.s32(a1, half(turnTarget));
                R.s32(s0, half(turnStep));
                R.s32(a0, half(facing));
                PES6_CALL(headingDistance, 0x981278);
                R.u64(v0, R(v0) & 0xffff);
                R.u64(at, R.s(s0) < R.s(v0));
                if (!R(at))
                {
                    R.s32(v0, half(turnTarget));
                    delay(0x9830F4);
                    g.write<uint16_t>(player + facing, R.u32(v0));
                    PES6_BACK(0x9812B8);
                    goto L9812B8;
                }
                mirroredTurn(s0);
                R.s32(v0, half(facing));
                R.u64(v1, R(v1) & 0xffff);
                R.s32(v0, R.u32(v0) + R.u32(v1));
                g.write<uint16_t>(player + facing, R.u32(v0));

            L9812B8:
                R.s32(v0, half(travel));
                R.u64(a0, R(s3));
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                PES6_CALL(sampleMovement, 0x9812C0);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x9812C8);
                if (!R(v0))
                    return checkProximity();
                R.s32(a0, word(info));
                PES6_CALL(0x2084C0, 0x9812D8);
                R.s32(v0, byte(0x4A));
                if (R.s(v0) <= 0)
                {
                    R.s32(v0, 40);
                    delay(0x9812F8);
                    setStep(R.u32(v0));
                    return checkProximity();
                }
                R.s32(v0, 32);
                delay(0x9812F0);
                setStep(R.u32(v0));
                return checkProximity();

            L981264:
                R.s32(v0, half(travel));
                delay(0x981268);
                g.write<uint16_t>(player + savedHeading, R.u32(v0));
                return checkProximity();

            L981134:
                R.u64(a0, R(s3));
                PES6_CALL(sampleAction, 0x981134);
                R.s32(a0, word(info));
                PES6_CALL(atMotionStart, 0x98113C);
                if (!R(v0))
                    return checkProximity();
                R.s32(v0, 12);
                setStep(R.u32(v0));
                R.s32(a0, word(info));
                PES6_CALL(0x208610, 0x981154);
                R.s32(a0, word(info));
                R.s32(a1, 4);
                PES6_CALL(0x207390, 0x981160);
                delay(0x981168);
                R.s32(v0, g.read<int16_t>(player + nearThreshold));
                return testProximity();
            }

            // 0x981304
            Result checkProximity()
            {
                R.s32(v0, g.read<int16_t>(player + nearThreshold));
                return testProximity();
            }

            // 0x981308
            Result testProximity()
            {
                R.u64(at, R(s4) < R(v0));
                if (!R(at))
                    return checkIntervention();
                g.write<uint32_t>(player + pendingCommands, 0);
                R.s32(v0, 10);
                setStep(R.u32(v0));
                return checkIntervention();
            }

            // 0x981320
            Result checkIntervention()
            {
                R.u64(a0, R(s3));
                return leaveFreeMovement();
            }

            // 0x981324
            Result leaveFreeMovement()
            {
                PES6_CALL_NOP(testIntervention, 0x981324);
                return Result::Done;
            }
        };

        Result freeMovement(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            Frame frame{g, 256, 144, 9, 0};
            if (!Guest::isPlainRam(player, sizeof(game::MatchPlayer)) || !frame.enter())
                return Result::Declined;
            Movement movement{g, g.ctx(), {g.ctx()}, player};
            if (movement.dispatch() == Result::Resumed)
                return Result::Resumed;
            return frame.leafReturn(0x983124);
        }
#undef PES6_BACK
#undef PES6_CALL
#undef PES6_CALL_NOP
    }

    void addClass7Rewrites()
    {
        // Resumable. The frame is 256 bytes plus the guest callees' frames.
        Rewrite r{"Pes6Player_FreeMovement", "class7", 0x97DF20, freeMovement,
                  false, 800000, 100000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
