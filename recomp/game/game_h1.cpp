// Player restrictions, motion movement and squad slot counting (overlay "game"): hand-written rewrites of 0xA1B4A0
// (Pes6Player_IsActionRestricted), 0x936BC0 (Pes6Player_SampleMotionMovement) and 0xC23970
// (Pes6Ai_CountSquadSlotMatches). Hex offsets. Every write goes through the SET_GPR macros, so the upper 64 bits of
// each register are kept as the original keeps them.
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
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            int32_t i32(int r) const { return GPR_S32(c, r); }
            int64_t i64(int r) const { return GPR_S64(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }   // addiu, addu, sll, lw
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }          // lbu, lhu
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }            // daddu, dsrl32, andi, xori
            bool compare(bool condition)                                     // c.xx.s: the condition bit of FCR31
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // 0xA1B4A0. Pes6Player_IsActionRestricted(player) -> 1 when the player may not act on the ball in his current
        // action, 0 when he may. Inputs: player->info (+0x04, 0x80-byte record), info+0x2C active flag, info+0x30 motion
        // ID, info+0x38 animation frame (float), the motion record (info+0x04) with its window bytes, player->actionClass
        // (+0x16). Restricted when: the player is inactive; the motion record's kind (byte 13 >> 1) is 16; the motion is
        // in the fixed list below; motion 239 at a frame inside its window (2 * start, 2 * end; end 0 = always); or the
        // action class is in the restricted list or is 128 or above (classes 224, 253, 157, 130, 163 are never restricted).
        Result isActionRestricted(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = g.reg(a0);
            uint32_t info = 0, motion = 0;

            // a2 = player->info; inactive players (info+0x2C == 0) are restricted
            r.s32(a2, g.read<uint32_t>(player + 4));
            info = r.u32(a2);
            r.ze32(v0, g.read<uint8_t>(info + 0x2C));
            if (r.u32(v0) == 0)
            {
                r.s32(v0, 1);
                g.ret();
                return Result::Done;
            }

            // a1 = the motion record; kind = its byte 13 >> 1, 16 is restricted
            r.s32(a1, g.read<uint32_t>(info + 4));
            motion = r.u32(a1);
            r.s32(v0, 16);
            r.u64(v1, uint64_t(g.read<uint8_t>(motion + 13)) >> 1); // dsll32 24 / dsrl32 25: (byte << 56) >> 57
            if (r(v1) == r(v0))
            {
                r.s32(v0, 1);
                g.ret();
                return Result::Done;
            }

            // motion ID (info+0x30): 239 has a frame window, the others are a fixed list
            r.ze32(v0, g.read<uint16_t>(info + 0x30));
            r.s32(v1, 239);
            if (r(v0) == r(v1))
                goto motion239;

            {
                // the fixed list of restricted motions, in the original's compare order (v1 keeps the last constant)
                static const uint16_t kRestrictedMotions[] = {869, 882, 868, 544, 710, 232, 255, 12, 405, 690, 689, 398,
                                                              778, 776, 905, 674, 584, 585, 205, 644, 9, 1109, 1099, 733,
                                                              72, 775, 774, 278, 409};
                for (const uint16_t k : kRestrictedMotions)
                {
                    r.s32(v1, k);
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 1);
                        g.ret();
                        return Result::Done;
                    }
                }
            }
            // no restriction from the motion: the action class decides (its delay slot loads it)
            r.ze32(v0, g.read<uint8_t>(player + 0x16));
            goto actionClass;

        motion239:
            // (delay slot: v0 = the motion record's byte 3, the window's end)
            r.ze32(v0, g.read<uint8_t>(motion + 3));
            r.s32(v1, r.u32(v0) << 1); // sll v1, v0, 1
            if (r(v1) == 0)
            {
                r.s32(v0, 1);
                g.ret();
                return Result::Done;
            }
            r.ze32(v0, g.read<uint16_t>(motion + 8)); // window start (halfword)
            c->f[1] = g.read<float>(info + 0x38);     // lwc1 f1: the animation frame
            r.s32(v0, r.u32(v0) << 1);                // sll v0, v0, 1
            c->f[0] = float(int32_t(r.u32(v0)));       // mtc1 + cvt.s.w: the window's start
            if (r.compare(c->f[1] < c->f[0]))          // frame before the window: the action class decides
                goto classFromWindow;
            c->f[0] = float(int32_t(r.u32(v1)));       // mtc1 v1 + cvt.s.w: the window's end
            if (!r.compare(c->f[1] <= c->f[0]))        // frame after the window: the action class decides
                goto classFromWindow;
            r.s32(v0, 1);
            g.ret();
            return Result::Done;

        classFromWindow:
            r.ze32(v0, g.read<uint8_t>(player + 0x16));

        actionClass:
            {
                // classes never restricted (return 0): 224, 253, 157, 130, 163
                static const uint8_t kFreeClasses[] = {224, 253, 157, 130, 163};
                for (const uint8_t k : kFreeClasses)
                {
                    r.s32(v1, k);
                    if (r(v0) == r(v1))
                    {
                        r.u64(v0, 0); // daddu v0, zero, zero
                        g.ret();
                        return Result::Done;
                    }
                }
                // classes restricted (return 1)
                static const uint8_t kRestrictedClasses[] = {54, 79, 70, 255, 131, 144, 143, 173, 135, 140, 138, 137, 145,
                                                             53, 66, 41, 34, 33, 32, 31, 20, 18, 17, 16, 68, 13, 12, 48,
                                                             44, 40, 39, 38, 37, 36, 50, 71};
                for (const uint8_t k : kRestrictedClasses)
                {
                    r.s32(v1, k);
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 1);
                        g.ret();
                        return Result::Done;
                    }
                }
            }
            // any other class: restricted from 128 up (slti, xori 1, andi 255 of the original)
            r.u64(v0, uint64_t(r(v0)) < 128 ? 0u : 1u);
            g.ret();
            return Result::Done;
        }
    }

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra (as game_logic4.cpp).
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

            Result restoreAndReturn(uint32_t jrPc) const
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

        // mult / mult rd: the 64-bit product into HI/LO (sign-extended halves) and rd (low word), as the R5900 does
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }
        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs));
        }
        // maddu rd, lhs, rhs: HI:LO += unsigned lhs * unsigned rhs (32-bit operands), rd = the low word
        void multiplyAddUnsigned(R5900Context *c, int dest, uint32_t lhs, uint32_t rhs)
        {
            const uint64_t result = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(lhs) * uint64_t(rhs);
            c->lo = Ps2SignExt32ToU64(uint32_t(result));
            c->hi = Ps2SignExt32ToU64(uint32_t(result >> 32));
            SET_GPR_S32(c, dest, int32_t(result));
        }
        // a 32-bit FPU pattern <-> float, as the generated code moves them (mfc1 / mtc1, no conversion)
        float fromBits(uint32_t bits)
        {
            return std::bit_cast<float>(bits);
        }
        uint32_t toBits(float f)
        {
            return std::bit_cast<uint32_t>(f);
        }

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // 0x936BC0. Pes6Player_SampleMotionMovement(player, mode, applySpeed, turnStep, speedBlend). The player's
        // animation key for the current frame (the key table of the motion, two bytes per key: angle byte << 8, speed
        // byte) gives the direction and the speed. On an odd frame of a motion with a key pair (mode != 0) the angle is
        // interpolated between the two keys (0x9B3070, 0x9B32D0). Mode 128, 255 or other move moveDir (+0x28) and
        // heading (+0x26) by the angle (0x9B3220 for the rotation in the 255 and 128 cases); the value is copied to +0x42.
        // When applySpeed (a2) is set, the speed (+0x1C) moves towards the key's speed (scaled by the tick scale and
        // a speed factor) by at most one step, and the speed goes to the target when it is reached.
        Result sampleMotionMovement(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            int32_t frameIndex = 0;     // s2: the frame, truncated
            uint32_t tmpBits = 0;
            int32_t truncated = 0;
            // the motions whose frame is compared with the key's end (0x937058), in the original's order
            static const uint16_t kWindowMotions[] = {201, 12, 10, 212, 210, 137, 71, 68, 64, 76, 74, 267, 77, 28};
            if (!Guest::isPlainRam(g.reg(a0), 0x48))
                return Result::Declined;
            Frame frame{g, 160, 144, 9, 0};
            if (!frame.enter())
                return Result::Declined;

            // s4 = player, s3 = mode, s8 = applySpeed, s6 = turnStep, s5 = speedBlend (copies of the arguments)
            r.u64(s4, r(a0));
            r.u64(s8, r(a2));
            r.u64(s6, r(a3));
            r.u64(s5, r(t0));

            // the key table of the motion: v0 = the motion's key table from 0x208330, s0 = the key pair for the frame
            r.s32(v0, g.read<uint32_t>(r.u32(s4) + 4));
            r.ze32(a0, g.read<uint16_t>(r.u32(v0) + 48));
            r.u64(s3, r(a1));                     // (delay slot of the jal)
            PES6_CALL(0x208330, 0x936C04);

        label936c0c:
            r.s32(a0, g.read<uint32_t>(r.u32(s4) + 4));  // a0 = info
            c->f[0] = g.read<float>(r.u32(a0) + 56);     // the frame (f0)
            truncated = ps2::truncToInt(c->f[0]);        // trunc.w.s
            tmpBits = uint32_t(truncated);
            c->f[0] = fromBits(tmpBits);
            r.s32(s2, tmpBits);                          // s2 = the frame index (mfc1)
            frameIndex = int32_t(tmpBits);
            // v1 = the frame rounded to an even number: (s2 >> 1) for s2 >= 0, ((s2 + 1) >> 1) for s2 < 0; times 2
            r.s32(v1, frameIndex >> 1);                  // (delay slot of bgez)
            if (frameIndex < 0)
            {
                r.s32(v1, r.u32(s2) + 1);
                r.s32(v1, int32_t(r.u32(v1)) >> 1);
            }
        label936c30:
            r.s32(v1, r.u32(v1) << 1);
            r.ze32(a0, g.read<uint16_t>(r.u32(a0) + 48));  // a0 = the motion ID
            r.s32(s0, r.u32(v0) + r.u32(v1));              // s0 = the key pair of this frame
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420)); // the tick scale pointer's target: the table base
            r.ze32(a1, g.read<uint8_t>(r.u32(s0)));        // a1 = the key's angle byte
            r.s32(a0, r.u32(a0) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 12248)); // the motion's frame limit
            r.s32(a0, r.u32(a1) << 8);                      // a0 = the key's angle << 8
            r.s32(v1, r.u32(v1) - 2);
            r.u64(at, r.i64(s2) < r.i64(v1) ? 1 : 0);       // slt at, s2, v1
            r.u64(s1, r(a0) & 0xFFFFu);                     // andi s1, a0, 0xffff (delay slot)
            if (r(at) == 0)
                goto label936cc0;
            r.u64(a0, r(s2) & 1u);                          // andi a0, s2, 1 (delay slot)
            if (r.i32(s2) < 0)
            {
                if (r(a0) != 0)
                {
                    r.s32(a0, r.u32(a0) - 2);
                }
            }
            // (the odd frame: a0 == 1)
            r.s32(v1, 1);
            if (r(a0) != r(v1))
                goto label936cc0;
            if (r(s3) == 0)
                goto label936cc0;
            // the interpolated angle between this key and the next one
            r.ze32(v0, g.read<uint8_t>(r.u32(s0) + 2));
            r.u64(a0, r(s1));
            r.s32(v0, r.u32(v0) << 8);
            r.u64(s7, r(v0) & 0xFFFFu);
            r.u64(a1, r(s7));                               // (delay slot of the jal)
            PES6_CALL(0x9B3070, 0x936C9C);

        label936ca4:
            r.u64(v0, r(v0) & 0xFFFFu);
            r.u64(a0, r(s7));
            r.s32(v0, r.u32(v0) >> 1);
            r.u64(a1, r(s1));
            r.u64(a2, r(v0) & 0xFFFFu);                     // (delay slot of the jal)
            PES6_CALL(0x9B32D0, 0x936CB4);

        label936cbc:
            r.u64(s1, r(v0) & 0xFFFFu);

        label936cc0:
            if (r(s3) == 0)
                goto label936dc4;
            r.s32(v1, 128);
            if (r(s3) == r(v1))
                goto label936d40;
            r.s32(v1, 255);
            if (r(s3) == r(v1))
                goto label936ce8;
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 4));   // (delay slot of the b)
            goto label936d8c;

        label936ce8:
            // mode 255: the heading moves by the angle, and moveDir follows (+0x2D of the info: 0 subtracts)
            r.s32(v0, g.read<uint32_t>(r.u32(s4) + 4));
            r.ze32(v0, g.read<uint8_t>(r.u32(v0) + 45));
            if (r(v0) != 0)
                goto label936d1c;
            r.ze32(v1, g.read<uint16_t>(r.u32(s4) + 40));
            r.u64(v0, r(s1) & 0xFFFFu);
            r.ze32(a1, g.read<uint16_t>(r.u32(s4) + 38));
            r.s32(a2, 3072);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.u64(a0, r(v0) & 0xFFFFu);                     // (delay slot of the jal)
            PES6_CALL(0x9B3220, 0x936D0C);

        label936d14:
            g.write<uint16_t>(r.u32(s4) + 38, uint16_t(r.u32(v0)));
            goto label936dbc;

        label936d1c:
            r.ze32(v1, g.read<uint16_t>(r.u32(s4) + 40));
            r.u64(v0, r(s1) & 0xFFFFu);
            r.ze32(a1, g.read<uint16_t>(r.u32(s4) + 38));
            r.s32(a2, 3072);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            r.u64(a0, r(v0) & 0xFFFFu);                     // (delay slot of the jal)
            PES6_CALL(0x9B3220, 0x936D30);

        label936d38:
            g.write<uint16_t>(r.u32(s4) + 38, uint16_t(r.u32(v0)));
            goto label936dbc;

        label936d40:
            // mode 128: moveDir moves by (angle - turnStep) and the heading follows it
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 4));
            r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 45));
            if (r(v1) != 0)
                goto label936d6c;
            r.ze32(v1, g.read<uint16_t>(r.u32(s4) + 40));
            r.u64(a0, r(s1) & 0xFFFFu);
            r.s32(a0, r.u32(a0) - r.u32(s6));
            r.u64(a0, r(a0) & 0xFFFFu);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            g.write<uint16_t>(r.u32(s4) + 40, uint16_t(r.u32(v1)));
            goto label936dbc;

        label936d6c:
            r.ze32(v1, g.read<uint16_t>(r.u32(s4) + 40));
            r.u64(a0, r(s1) & 0xFFFFu);
            r.s32(a0, r.u32(a0) - r.u32(s6));
            r.u64(a0, r(a0) & 0xFFFFu);
            r.s32(v1, r.u32(v1) - r.u32(a0));
            g.write<uint16_t>(r.u32(s4) + 40, uint16_t(r.u32(v1)));
            goto label936dbc;

        label936d8c:
            // other modes: moveDir = heading +/- angle
            r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 45));
            if (r(v1) != 0)
                goto label936dac;
            r.ze32(a0, g.read<uint16_t>(r.u32(s4) + 38));
            r.u64(v1, r(s1) & 0xFFFFu);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            g.write<uint16_t>(r.u32(s4) + 40, uint16_t(r.u32(v1)));
            goto label936dbc;

        label936dac:
            r.ze32(a0, g.read<uint16_t>(r.u32(s4) + 38));
            r.u64(v1, r(s1) & 0xFFFFu);
            r.s32(v1, r.u32(a0) - r.u32(v1));
            g.write<uint16_t>(r.u32(s4) + 40, uint16_t(r.u32(v1)));

        label936dbc:
            r.ze32(v1, g.read<uint16_t>(r.u32(s4) + 40));
            g.write<uint16_t>(r.u32(s4) + 66, uint16_t(r.u32(v1)));

        label936dc4:
            // no speed part when applySpeed (a2) is 0
            if (r(s8) == 0)
                goto label93714c;
            r.ze32(v0, g.read<uint8_t>(r.u32(s0) + 1));     // the key's speed byte
            if (r(v0) == 0)
                goto label937134;
            r.s32(a1, g.read<uint32_t>(r.u32(s4) + 32));
            r.s32(v0, r.u32(v0) + 1);
            multiply(c, v1, a1, v0);                       // v1 = speed * (byte + 1), low word
            r.s32(v0, r.i32(v1) >> 8);                     // (delay slot of bgez)
            if (r.i32(v1) < 0)
            {
                r.s32(v0, r.u32(v1) + 255);
                r.s32(v0, r.i32(v0) >> 8);
            }

        label936df4:
            r.s32(a0, g.read<uint32_t>(r.u32(s4) + 4));
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
            r.ze32(a0, g.read<uint16_t>(r.u32(a0) + 48));
            r.s32(a0, r.u32(a0) << 2);
            r.s32(v1, r.u32(a0) + r.u32(v1));
            r.s32(v1, g.read<uint32_t>(r.u32(v1) + 12248));
            r.s32(v1, r.u32(v1) - 2);
            r.u64(at, r.i64(s2) < r.i64(v1) ? 1 : 0);
            if (r(at) == 0)
                goto label936e7c;
            r.u64(a0, r(s2) & 1u);                          // (delay slot of the bgez)
            if (r.i32(s2) < 0)
            {
                if (r(a0) != 0)
                {
                    r.s32(a0, r.u32(a0) - 2);
                }
            }
            r.s32(v1, 1);
            if (r(a0) != r(v1))
                goto label936e7c;
            // the second key of the pair (byte 3 of the key pair, scaled by the speed)
            r.ze32(v1, g.read<uint8_t>(r.u32(s0) + 3));
            if (r(v1) != 0)
                goto label936e50;
            r.u64(a0, 0);                                   // (daddu a0, zero, zero)
            goto label936e68;

        label936e50:
            r.s32(v1, r.u32(v1) + 1);
            multiply(c, v1, a1, v1);
            r.s32(a0, r.i32(v1) >> 8);                      // (delay slot of bgez)
            if (r.i32(v1) < 0)
            {
                r.s32(v1, r.u32(v1) + 255);
                r.s32(a0, r.i32(v1) >> 8);
            }

        label936e68:
            r.s32(v1, r.u32(v0) + r.u32(a0));
            r.s32(v0, r.i32(v1) >> 1);                      // (delay slot of bgez)
            if (r.i32(v1) < 0)
            {
                r.s32(v0, r.u32(v1) + 1);
                r.s32(v0, r.i32(v0) >> 1);
            }

        label936e7c:
            r.u64(s0, r(v0) << (32 + 8));                    // dsll32 s0, v0, 8
            r.s32(v1, r.u32(v0) << 8);
            r.u64(s0, uint64_t(r.i64(s0) >> (32 + 8)));      // (delay slot of bgez) dsra32 s0, s0, 8
            if (r.i32(v1) < 0)
            {
                r.s32(v0, r.u32(v1) + 255);
                r.s32(s0, r.i32(v0) >> 8);
            }

        label936e94:
            if (r(s5) == 0)
                goto label936ed0;
            r.s32(v0, g.read<uint32_t>(r.u32(s4) + 28));
            r.s32(v1, 10);
            r.s32(v1, r.u32(v1) - r.u32(s5));
            multiply(c, v0, v0, v1);
            multiplyAddUnsigned(c, v1, r.u32(s0), r.u32(s5));
            r.s32(v0, 0x66660000u);                          // lui v0, 0x6666
            r.u64(v0, r(v0) | 0x6667u);                      // ori v0, v0, 0x6667
            multiply(c, 0, v0, v1);                          // mult v0, v1 (HI/LO only)
            r.s32(v1, r.u32(v1) >> 31);
            r.u64(v0, c->hi);                                // mfhi v0
            r.s32(v0, r.i32(v0) >> 2);
            r.s32(s0, r.u32(v0) + r.u32(v1));

        label936ed0:
            r.s32(v0, g.read<uint32_t>(r.u32(s4) + 4));
            r.ze32(a0, g.read<uint16_t>(r.u32(v0) + 48));
            r.s32(s1, 1024);                                 // (delay slot of the jal)
            PES6_CALL(0xBC03A0, 0x936ED8);

        label936ee0:
            // the result of 0xBC03A0 selects the speed branch: these values write the speed and end
            r.s32(v1, 22);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 24);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 6);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 8);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 18);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 27);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 26);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 25);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 7);
            if (r(v0) == r(v1))
                goto label93713c;
            r.s32(v1, 21);
            if (r(v0) == r(v1))
                goto label93713c;

            // the motion's class (its ID in a0 against a list): the window or the normal target
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 4));
            r.s32(a1, 915);
            r.ze32(a0, g.read<uint16_t>(r.u32(v1) + 48));
            if (r(a0) == r(a1))
                goto label9370d4;
            r.s32(a1, 706);
            if (r(a0) == r(a1))
                goto label9370d4;
            r.s32(a1, 928);
            if (r(a0) == r(a1))
                goto label937088;
            r.s32(a1, 927);
            if (r(a0) == r(a1))
                goto label937088;
            r.s32(a1, 193);
            if (r(a0) == r(a1))
                goto label937088;
            r.s32(a1, 420);
            if (r(a0) == r(a1))
                goto label937088;
            // the rest of the list: the window check (937058)
            for (const uint16_t k : kWindowMotions)
            {
                r.s32(a1, k);
                if (r(a0) == r(a1))
                    goto label937058;
            }
            goto label937090;

        label937088:
            r.s32(s1, 512);
            goto label9370d4;

        label937058:
            // the frame is within the motion's window: the speed is the key's and the frame ends here
            r.s32(a0, g.read<uint32_t>(r.u32(v1) + 4));
            c->f[0] = g.read<float>(r.u32(v1) + 56);
            r.ze32(v1, g.read<uint16_t>(r.u32(a0) + 8));
            r.s32(v1, r.u32(v1) << 1);
            c->f[1] = fromBits(r.u32(v1));
            c->f[1] = float(int32_t(toBits(c->f[1])));
            if (!r.compare(c->f[0] <= c->f[1]))
                goto label9370d4;
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(s0));
            goto label93714c;

        label937090:
            PES6_CALL(0xA08020, 0x937090);                   // (the delay slot is a nop)

        label937098:
            if (r(v0) == 0)
                goto label9370d4;
            r.s32(a0, g.read<uint32_t>(r.u32(s4) + 4));
            r.s32(v1, g.read<uint32_t>(r.u32(a0) + 4));
            c->f[0] = g.read<float>(r.u32(a0) + 56);
            r.ze32(v1, g.read<uint16_t>(r.u32(v1) + 8));
            r.s32(v1, r.u32(v1) << 1);
            c->f[1] = fromBits(r.u32(v1));
            c->f[1] = float(int32_t(toBits(c->f[1])));
            if (!r.compare(c->f[0] <= c->f[1]))
                goto label9370d4;
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(s0));
            goto label93714c;

        label9370d4:
            c->f[0] = fromBits(r.u32(s1));                  // mtc1 s1, f0
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
            r.s32(a1, g.read<uint32_t>(r.u32(s4) + 28));    // the speed now
            c->f[1] = float(int32_t(toBits(c->f[0])));      // cvt.s.w f1, f0
            c->f[0] = g.read<float>(r.u32(v1));             // the tick scale (dt)
            c->f[0] = ps2::mul(c->f[1], c->f[0]);
            truncated = ps2::truncToInt(c->f[0]);
            c->f[0] = fromBits(uint32_t(truncated));
            r.s32(a2, uint32_t(truncated));                 // mfc1 a2, f0
            r.s32(a0, r.u32(a1) + r.u32(a2));
            r.u64(v1, r.i64(a0) < r.i64(s0) ? 1 : 0);
            if (r(v1) != 0)
                goto label937144;
            r.s32(v1, r.u32(s0) + r.u32(a2));
            r.u64(at, r.i64(v1) < r.i64(a1) ? 1 : 0);
            if (r(at) == 0)
                goto label937128;
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 28));
            r.s32(v1, r.u32(v1) - r.u32(a2));
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(v1));
            goto label93712c;

        label937128:
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(s0));
            goto label93712c;

        label937144:
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(a0));

        label93712c:
            return frame.restoreAndReturn(0x937174);

        label937134:
            r.u64(v0, 0);                                   // move v0, zero
            goto label936e7c;

        label93713c:
            g.write<uint32_t>(r.u32(s4) + 28, r.u32(s0));

        label93714c:
            return frame.restoreAndReturn(0x937174);
        }



        // div rs, rt (signed 32-bit): LO = quotient, HI = remainder, the R5900 results also for a zero divisor
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = int64_t(value);
                return;
            }
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        // 0xC23970. Pes6Ai_CountSquadSlotMatches(p, value): the squad slot of the byte at p (through 0xAFBAB0, taken
        // modulo 23 unless it is 255, which is slot 1) names a match player; over the 11 records from there (0x240
        // bytes each) and the 22 entries of the table at 0xCB5280 (64 bytes each), it counts the entries whose byte at
        // +0x6CC equals the record's byte +0 and whose word at +0x6BC equals the value. Returns the count.
        Result countSquadSlotMatches(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;

            // s2 = p, s1 = value, s0 = count
            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.ze32(a0, g.read<uint8_t>(r.u32(a0)));     // lbu a0, 0(a0)
            r.u64(s0, 0);                               // (delay slot of the jal)
            PES6_CALL(0xAFBAB0, 0xC23990);

        label_c23998:
            r.u64(v1, r(v0) & 0xFFu);                    // andi v1, v0, 0xff
            r.s32(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);                            // (delay slot of beql: taken)
                goto label_c239c0;
            }
            r.ze32(a0, g.read<uint8_t>(r.u32(s2)));      // (delay slot of the jal)
            PES6_CALL(0xAFBAB0, 0xC239A8);

        label_c239b0:
            r.u64(v1, r(v0) & 0xFFu);                    // andi v1, v0, 0xff
            r.s32(v0, 23);
            divide(c, r.i32(v1), r.i32(v0));             // div zero, v1, v0
            r.u64(a0, c->hi);                            // mfhi a0

        label_c239c0:
            // record = 0x58E5B0 + slot * 0x240 (slot * 9 * 64)
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000u);                        // lui v0, 0x59
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) - 6736);                 // addiu v0, v0, -6736
            r.s32(v1, r.u32(v1) << 6);
            r.s32(a0, 0xCB0000u);                        // lui a0, 0xcb
            r.u64(a2, 0);                                // move a2, zero
            r.s32(t0, r.u32(v0) + r.u32(v1));            // addu t0, v0, v1
            r.s32(a0, r.u32(a0) + 21152);                // addiu a0, a0, 21152: the table at 0xCB5280

        label_c239e4:
            // outer loop: the record's byte +0
            r.ze32(v1, g.read<uint8_t>(r.u32(t0)));      // lbu v1, 0(t0)
            r.u64(a3, 0);                                // move a3, zero
            r.u64(a1, r(a0));                            // move a1, a0

        label_c239f0:
            // inner loop: the table entry at a1
            r.ze32(v0, g.read<uint8_t>(r.u32(a1) + 0x6CC));
            if (r(v0) == r(v1))
            {
                r.s32(v0, g.read<uint32_t>(r.u32(a1) + 0x6BC));  // lw v0, 0x6BC(a1)
                if (r(v0) == r(s1))
                    r.s32(s0, r.u32(s0) + 1);                    // addiu s0, s0, 1
            }
            r.s32(a3, r.u32(a3) + 1);
            r.u64(v0, r.i64(a3) < 22 ? 1 : 0);          // slti v0, a3, 22
            const bool innerAgain = r(v0) != 0;
            r.s32(a1, r.u32(a1) + 64);                   // (delay slot of the bnez)
            if (innerAgain)
            {
                PES6_BACK(0xC23A18, 0xC239F0);
                goto label_c239f0;
            }

            r.s32(a2, r.u32(a2) + 1);
            r.u64(v0, r.i64(a2) < 11 ? 1 : 0);         // slti v0, a2, 11
            const bool outerAgain = r(v0) != 0;
            r.s32(t0, r.u32(t0) + 576);                  // (delay slot of the bnez): the next record
            if (outerAgain)
            {
                PES6_BACK(0xC23A28, 0xC239E4);
                goto label_c239e4;
            }

            r.u64(v0, r(s0));                            // move v0, s0
            return frame.restoreAndReturn(0xC23A44);
        }


    void addH1Rewrites()
    {
        auto add1 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h1", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 64, .maxCheckpoints = 4,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            add(r);
        };
        add1("Pes6Player_IsActionRestricted", 0xA1B4A0, isActionRestricted, 1u << v0);
        Rewrite sample{.name = "Pes6Player_SampleMotionMovement", .group = "h1", .addr = 0x936BC0, .run = sampleMotionMovement,
                       .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                       .stackBytes = 4096, .returns = 0, .writes = {}};
        sample.image = "game";
        sample.wholeRam = true;
        (void)sample; // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        Rewrite squad{.name = "Pes6Ai_CountSquadSlotMatches", .group = "h1", .addr = 0xC23970, .run = countSquadSlotMatches,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
        squad.image = "game";
        add(squad);
    }
}

#undef PES6_CALL
#undef PES6_BACK
