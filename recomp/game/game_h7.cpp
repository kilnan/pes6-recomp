// Group h7: attention mode, motion commit, morph tracks, skeleton world pose (main ELF) and two match-overlay
// routines (nearest pair to a point, footstep effects). Written by hand from work/gen and work/dis.
// Every function keeps the guest registers (also scratch ones, 128-bit upper halves untouched as the original
// leaves them), the frame bytes, the FPU/VU0 state and the cycle charges of the original. Hex offsets.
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

        // Register access in the game's terms: 64-bit low halves, 32-bit sign-extended writes.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        float asFloat(uint32_t bits) { return std::bit_cast<float>(bits); }
        uint32_t asBits(float f) { return std::bit_cast<uint32_t>(f); }

        // Global pointers (gp-relative): the ball object (its +0x14 is the ball height) and a float table entry.
        constexpr int32_t gpBall = -0x7DFC;
        constexpr int32_t gpFramesPerStep = -0x7EA4;

        // 27A600. Set the "attention" (gaze) mode of a player's auxiliary controller (player+4, mode byte +9).
        // A request for mode 1 is overridden while the match state is 1: mode 4 when the ball is low enough
        // (ball Y < -512 for the first test), or mode 4/5 from the facing-angle difference computed by 9B30B0
        // (angle < 5 -> 5, >= 112 and ball Y < -376 -> 4). Entering mode 5 raises the flag at +0x74.
        Result setAttentionMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0)); // player
            r.u64(s0, r(a1)); // requested mode
            r.s32(a0, 1);
            PES6_CALL(0x9E1C90, 0x27A618); // current match state (level 1)
            const uint32_t player = r.u32(s1);

            bool angleTest = false;
            r.u64(v1, r(v0) & 0xff);
            r.s32(a0, 1);
            if (r(v1) == r(a0)) // state 1: open play, mode 1 may be rewritten
            {
                r.u64(v1, r(s0) & 0xff);
                if (r(v1) == r(a0)) // requested mode is 1
                {
                    r.s32(v1, g.read<uint32_t>(player + 0x114));
                    r.u64(at, r(v1) < 320 ? 1 : 0);
                    if (r(at))
                    {
                        // ball low enough (Y < -512): mode 4
                        r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpBall));
                        r.s32(v1, 0xC4000000u);
                        c->f[0] = asFloat(r.u32(v1));
                        c->f[1] = g.read<float>(r.u32(a0) + 0x14);
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                            r.u64(s0, 4);
                        else
                            angleTest = true;
                    }
                    else
                        angleTest = true;
                }
            }

            if (angleTest)
            {
                // facing-angle difference from 9B30B0(player+0x26, player+0x10C)
                r.ze32(a1, g.read<uint16_t>(player + 0x10C));
                r.ze32(a0, g.read<uint16_t>(player + 0x26));
                PES6_CALL(0x9B30B0, 0x27A6A8);
                r.u64(a1, r(v0) & 0xff);
                r.u64(at, r.s(a1) < 112 ? 1 : 0);
                bool settled = false;
                if (!r(at)) // angle >= 112: ball height decides between mode 4 and the small-angle test
                {
                    r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpBall));
                    r.s32(v1, 0xC3C00000u);
                    c->f[0] = asFloat(r.u32(v1));
                    c->f[1] = g.read<float>(r.u32(a0) + 0x14);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.u64(s0, 4);
                        PES6_BACK(0x27A6EC, 0x27A670);
                        settled = true;
                    }
                    else
                        PES6_BACK(0x27A6E4, 0x27A6C0);
                }
                if (!settled)
                {
                    r.u64(at, r.s(a1) < 5 ? 1 : 0);
                    if (r(at))
                    {
                        r.u64(s0, 5);
                        PES6_BACK(0x27A6CC, 0x27A670);
                    }
                    else
                        PES6_BACK(0x27A6C4, 0x27A670);
                }
            }

            // store the mode in the auxiliary controller; mode 5 from a clear byte raises +0x74
            r.s32(a1, g.read<uint32_t>(player + 4));
            r.ze32(v1, g.read<uint8_t>(r.u32(a1) + 9));
            bool clearFlag = r(v1) != 0;
            if (!clearFlag)
            {
                r.u64(a0, r(s0) & 0xff);
                r.s32(v1, 5);
                clearFlag = r(a0) != r(v1);
                if (!clearFlag)
                {
                    r.s32(v1, 1);
                    g.write<uint8_t>(r.u32(a1) + 0x74, uint8_t(r.u32(v1)));
                }
            }
            if (clearFlag)
            {
                g.write<uint8_t>(r.u32(a1) + 0x74, 0);
                PES6_BACK(0x27A6F4, 0x27A698);
            }
            r.s32(v1, g.read<uint32_t>(player + 4));
            g.write<uint8_t>(r.u32(v1) + 9, uint8_t(r.u32(s0)));
            return frame.restoreAndReturn(0x27A708);
        }

        // 133C00. Bind a morph track to an actor's channel block (a0), or clear the binding and the weights (a1 = 0).
        // Channel block: +0 track, +5 channel count, +7 started flag, +8 time, +0xC weight array (one float per channel).
        Result setMorphTrack(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t block = r.u32(a0), track = r.u32(a1);

            if (track)
            {
                // a track is bound only when its channel count matches the block's
                r.ze32(a2, g.read<uint8_t>(track + 5));
                r.ze32(v1, g.read<uint8_t>(block + 5));
                if (r(a2) == r(v1))
                {
                    g.write<uint32_t>(block, track);
                    r.s32(v1, 1);
                    g.write<uint32_t>(block + 8, 0);
                    g.write<uint8_t>(block + 7, uint8_t(r.u32(v1)));
                }
                c->branch_pc = 0x133D2C;
                g.ret();
                return Result::Done;
            }

            // no track: unbind, then zero the weights of every channel
            g.write<uint32_t>(block, 0);
            if (block)
            {
                r.ze32(a1, g.read<uint8_t>(block + 5));
                r.s32(t1, g.read<uint32_t>(block + 0xC));
                r.u64(at, r.s(a1) > 0 ? 1 : 0);
                r.u64(t0, 0);
                if (r(at))
                {
                    r.u64(at, r.s(a1) < 9 ? 1 : 0);
                    r.s32(a0, r.u32(a1) - 8);
                    if (!r(at))
                    {
                        // nine or more channels: blocks of eight words first (the compiler's unrolled form)
                        r.u64(at, r.s(a1) < 0 ? 1 : 0);
                        r.u64(a3, 0);
                        r.u64(v1, 0);
                        r.s32(at, 0x7FFF0000u);
                        r.u64(at, r(at) | 0xFFFF);
                        r.u64(at, r.s(a1) < r.s(at) ? 1 : 0);
                        r.s32(v1, 1);
                        r.s32(v1, 0x80000000u);
                        PES6_BACK(0x133D18, 0x133C74);
                        r.u64(v1, r(a1) & r(v1));
                        r.s32(a2, 1);
                        r.s32(a3, 1);
                        r.u64(a2, r(t1));
                        for (;;)
                        {
                            for (uint32_t i = 0; i < 8; ++i)
                                g.write<uint32_t>(r.u32(a2) + 4 * i, 0);
                            r.s32(t0, r.u32(t0) + 8);
                            r.u64(v1, r.s(t0) < r.s(a0) ? 1 : 0);
                            r.s32(a2, r.u32(a2) + 32);
                            if (!r(v1)) break;
                            PES6_BACK(0x133CCC, 0x133CA4);
                        }
                    }
                    // remaining channels one by one
                    r.u64(at, r.s(t0) < r.s(a1) ? 1 : 0);
                    if (r(at))
                    {
                        r.s32(v1, r.u32(t0) << 2);
                        r.s32(a0, r.u32(t1) + r.u32(v1));
                        for (;;)
                        {
                            r.s32(t0, r.u32(t0) + 1);
                            g.write<uint32_t>(r.u32(a0), 0);
                            r.u64(v1, r.s(t0) < r.s(a1) ? 1 : 0);
                            r.s32(a0, r.u32(a0) + 4);
                            if (!r(v1)) break;
                            PES6_BACK(0x133D00, 0x133CEC);
                        }
                    }
                }
            }
            c->branch_pc = 0x133D2C;
            g.ret();
            return Result::Done;
        }

        // 207390. Commit a motion change on an actor (a0), param a1 (low byte). The actor's current frame is saved as
        // an integer, the saved descriptor (+0x52/+0x54/+0x58/+0x5A) is restored into the live fields, 208310 builds
        // the new motion record (stored at +4), and the playback state (frame, speed, step) is reinitialised.
        // The first commit after a reset (byte +0x5C clear) also flips the animation buffer (controller+9 ^= 1).
        Result commitMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 4, 1};
            if (!frame.enter()) return Result::Declined;

            const uint32_t actor = r.u32(a0);
            r.s32(v1, 1);
            r.s32(v0, g.read<uint32_t>(actor));        // controller
            c->f[20] = g.read<float>(actor + 0x28);    // saved playback time
            r.s32(a2, g.read<uint32_t>(r.u32(v0) + 0x10)); // buffer owner
            g.write<uint8_t>(actor + 0x4D, uint8_t(r.u32(v1)));
            g.write<uint8_t>(actor + 0x4E, uint8_t(r.u32(v1)));
            r.ze32(v0, g.read<uint8_t>(actor + 0x5C));
            r.u64(s3, r(a0));
            if (!r(v0))
            {
                // first commit: mark it and flip the buffer byte, then go through the body
                g.write<uint8_t>(actor + 0x5C, uint8_t(r.u32(v1)));
                r.s32(v0, uint32_t(int32_t(int8_t(g.read<uint8_t>(r.u32(a2) + 9)))));
                r.u64(v0, r(v0) ^ 1);
                g.write<uint8_t>(r.u32(a2) + 9, uint8_t(r.u32(v0)));
                PES6_BACK(0x20757C, 0x2073D0);
            }

            // current frame (float at +0x38) as an unsigned 16-bit integer; values >= 2^31 are biased first
            c->f[1] = g.read<float>(actor + 0x38);
            r.s32(v0, 0x4F000000u); // 2^31
            c->f[0] = asFloat(r.u32(v0));
            const bool big = r.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
            r.u64(s2, r(a1) & 0xff);
            if (!big)
            {
                c->f[0] = asFloat(uint32_t(FPU_CVT_W_S(c->f[1])));
                r.u64(v1, uint64_t(int64_t(int32_t(asBits(c->f[0])))));
                r.u64(v1, r(v1) & 0xFFFF);
            }
            else
            {
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                r.s32(v0, 0x80000000u);
                c->f[0] = asFloat(uint32_t(FPU_CVT_W_S(c->f[0])));
                r.u64(v1, uint64_t(int64_t(int32_t(asBits(c->f[0])))));
                r.u64(v1, r(v1) | r(v0));
                r.u64(v1, r(v1) & 0xFFFF);
            }

            // restore the saved descriptor into the live fields
            r.ze32(s0, g.read<uint16_t>(actor + 0x30)); // current motion id
            r.u64(s1, r(v1) & 0xFFFF);                  // frame as integer
            r.ze32(v0, g.read<uint16_t>(actor + 0x52));
            r.u64(a0, r(s0));
            g.write<uint16_t>(actor + 0x3C, uint16_t(r.u32(v0)));
            c->f[0] = g.read<float>(actor + 0x54);
            g.write<float>(actor + 0x40, c->f[0]);
            r.ze32(v0, g.read<uint16_t>(actor + 0x58));
            g.write<uint16_t>(actor + 0x44, uint16_t(r.u32(v0)));
            r.ze32(v0, g.read<uint8_t>(actor + 0x5A));
            g.write<uint8_t>(actor + 0x46, uint8_t(r.u32(v0)));
            PES6_CALL(0x208310, 0x207440);

            // the new record, the motion id, and the frame (s1 is a 16-bit value, never negative) as a float
            g.write<uint32_t>(actor + 4, r.u32(v0));
            g.write<uint16_t>(actor + 0x30, uint16_t(r.u32(s0)));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(s1)));
            g.write<float>(actor + 0x38, c->f[0]);
            r.u64(a0, r(s2) & 0xff);
            g.write<uint16_t>(actor + 0x34, 0);

            // steps per frame: a0 / (int)(*gp-0x7EA4), unsigned; the step counter byte (+0x4C) keeps the larger
            r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpFramesPerStep));
            c->f[0] = g.read<float>(r.u32(v1));
            c->f[0] = asFloat(uint32_t(FPU_CVT_W_S(c->f[0])));
            r.s32(v1, asBits(c->f[0]));
            if (r.u32(v1) != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(r.u32(a0) / r.u32(v1))));
                c->hi = uint64_t(int64_t(int32_t(r.u32(a0) % r.u32(v1))));
            }
            else
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(r.u32(a0))));
            }
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C));
            r.u64(a0, c->lo);
            r.u64(a0, r(a0) & 0xff);
            r.u64(v1, r.s(v1) < r.s(a0) ? 1 : 0);
            if (r(v1))
                g.write<uint8_t>(actor + 0x4C, uint8_t(r.u32(a0)));

            // 1 / steps, stored at +0x48 (DZ flag when the counter is 0)
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C));
            c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v1)));
            r.s32(v1, 0x3F800000u);
            c->f[0] = asFloat(r.u32(v1));
            c->f[0] = g.fdiv(c->f[0], c->f[1]);
            g.write<float>(actor + 0x48, c->f[0]);

            // plus 0.1 / steps (1.0 / steps / 10.0)
            r.ze32(v1, g.read<uint8_t>(actor + 0x4C));
            c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v1)));
            r.s32(v1, 0x3F800000u);
            r.s32(a0, 0x41200000u);
            c->f[1] = asFloat(r.u32(v1));
            c->f[0] = asFloat(r.u32(a0));
            c->f[1] = g.fdiv(c->f[1], c->f[2]);
            r.s32(v1, 1);
            c->f[1] = g.fdiv(c->f[1], c->f[0]);
            c->f[0] = g.read<float>(actor + 0x48);
            c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
            g.write<float>(actor + 0x48, c->f[0]);
            g.write<uint8_t>(actor + 0x51, uint8_t(r.u32(v1)));
            g.write<float>(actor + 0x28, c->f[20]);
            g.write<uint8_t>(actor + 0x4F, 0);
            return frame.restoreAndReturn(0x20759C);
        }

        // 131DB0. Resolve the world pose of a skeleton (a0; flags in the signed byte +0x1D: 1 = local transforms
        // present, 2 = world pose valid, 4 = accumulated matrices present). Nodes: first at +0, next +0x104,
        // parent +0x108; local rotation +0x50 / position +0x40, world rotation +0x60 / position +0x70.
        Result resolveWorldPose(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 2, 1};
            if (!frame.enter()) return Result::Declined;

            r.s32(a1, uint32_t(int32_t(int8_t(g.read<uint8_t>(r.u32(a0) + 0x1D)))));
            r.u64(v1, r(a1) & 2);
            r.u64(s1, r(a0));
            const uint32_t skel = r.u32(s1);
            if (r(v1))
                return frame.restoreAndReturn(0x131F08); // already resolved

            r.u64(v1, r(a1) & 1);
            if (r(v1))
            {
                // compose every node's world rotation/position from its parent's
                r.s32(s0, g.read<uint32_t>(skel));
                if (r(s0))
                {
                    r.s32(v1, 0x3F800000u);
                    c->f[20] = asFloat(r.u32(v1)); // w = 1.0
                    do
                    {
                        const uint32_t node = r.u32(s0);
                        r.s32(v1, g.read<uint32_t>(node + 0x108));
                        if (!r(v1))
                        {
                            // root: world rotation = local rotation, position = local position
                            c->f[3] = g.read<float>(node + 0x50);
                            c->f[2] = g.read<float>(node + 0x54);
                            c->f[1] = g.read<float>(node + 0x58);
                            c->f[0] = g.read<float>(node + 0x5C);
                            g.write<float>(node + 0x60, c->f[3]);
                            g.write<float>(node + 0x64, c->f[2]);
                            g.write<float>(node + 0x68, c->f[1]);
                            g.write<float>(node + 0x6C, c->f[0]);
                            SET_GPR_VEC(c, v1, g.read<__m128i>((node + 0x40) & ~15u));
                            g.write128((node + 0x70) & ~15u, g.reg128(v1));
                            g.write<float>(node + 0x7C, c->f[20]);
                        }
                        else
                        {
                            // world rotation = compose(parent world, local); position rotated by the parent, plus parent's
                            r.s32(a1, r.u32(v1) + 0x60);
                            r.s32(a0, node + 0x60);
                            r.s32(a2, node + 0x50);
                            PES6_CALL(0x12BFE0, 0x131E38);
                            r.s32(v0, g.read<uint32_t>(node + 0x108));
                            r.s32(a0, node + 0x70);
                            r.s32(a2, node + 0x40);
                            r.s32(a1, r.u32(v0) + 0x60);
                            PES6_CALL(0x12BF70, 0x131E4C);
                            r.s32(v1, g.read<uint32_t>(node + 0x108));
                            c->vu0_vf[4] = _mm_castsi128_ps(g.read<__m128i>((node + 0x70) & ~15u));
                            c->vu0_vf[5] = _mm_castsi128_ps(g.read<__m128i>((r.u32(v1) + 0x70) & ~15u));
                            c->vu0_vf[6] = ps2::vadd(c->vu0_vf[4], c->vu0_vf[5]);
                            g.write128((node + 0x70) & ~15u, _mm_castps_si128(c->vu0_vf[6]));
                            g.write<float>(node + 0x7C, c->f[20]);
                        }
                        r.s32(s0, g.read<uint32_t>(node + 0x104));
                        if (!r(s0)) break;
                        PES6_BACK(0x131E74, 0x131DF4);
                    } while (true);
                }
                r.s32(v1, uint32_t(int32_t(int8_t(g.read<uint8_t>(skel + 0x1D)))));
                r.u64(v1, r(v1) | 6);
                g.write<uint8_t>(skel + 0x1D, uint8_t(r.u32(v1)));
                return frame.restoreAndReturn(0x131F08);
            }

            r.u64(v1, r(a1) & 4);
            if (r(v1))
            {
                // accumulated matrices exist: extract rotation (12BBD0) and take the position from the matrix row
                r.s32(s0, g.read<uint32_t>(skel));
                if (r(s0))
                {
                    do
                    {
                        const uint32_t node = r.u32(s0);
                        r.s32(a0, node + 0x60);
                        r.u64(a1, r(s0));
                        PES6_CALL(0x12BBD0, 0x131EA8);
                        for (uint32_t i = 0; i < 4; ++i)
                        {
                            c->f[0] = g.read<float>(node + 0x30 + 4 * i);
                            g.write<float>(node + 0x70 + 4 * i, c->f[0]);
                        }
                        r.s32(s0, g.read<uint32_t>(node + 0x104));
                        if (!r(s0)) break;
                        PES6_BACK(0x131ED4, 0x131EA4);
                    } while (true);
                }
                r.s32(v1, uint32_t(int32_t(int8_t(g.read<uint8_t>(skel + 0x1D)))));
                r.u64(v1, r(v1) | 2);
                g.write<uint8_t>(skel + 0x1D, uint8_t(r.u32(v1)));
                return frame.restoreAndReturn(0x131F08);
            }

            // nothing to resolve from: build the accumulated matrices (1314F0, a1 = 0)
            r.u64(a1, 0);
            PES6_CALL(0x1314F0, 0x131EF0);
            return frame.restoreAndReturn(0x131F08);
        }

        // div (signed) with the PS2's LO/HI results, as the recompiled code does it
        void divideSigned(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor != 0)
            {
                if (divisor == -1 && dividend == INT32_MIN)
                {
                    c->lo = uint64_t(int64_t(INT32_MIN));
                    c->hi = 0;
                }
                else
                {
                    c->lo = uint64_t(int64_t(dividend / divisor));
                    c->hi = uint64_t(int64_t(dividend % divisor));
                }
            }
            else
            {
                c->lo = dividend < 0 ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        constexpr uint32_t kPlayerRecords = 0x58E5B0, kPlayerRecordSize = 0x240;

        // 987210 (overlay). Rank the players of a side by squared distance from a point (f12 = x, f13 = z) after
        // projecting each 16 ticks ahead (pos + 16*vel), and leave the best and second-best player ids in the byte
        // pairs 0x591E53/54 + 2*side. a0 = side, a1 = candidate window (bit 0x80: only players nearer than the
        // reference player's distance, capped at 2560), a2 = mode (3: skip role-weighted ones, 2/1: double the
        // distance of the weighted roles, 4/1: a second skip flag). Scans (a1 & 0x7F) + 10 consecutive records.
        Result findNearestPairToPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 256, 160, 9, 2};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = r.u32(spr);
            // frame slots
            constexpr uint32_t kSide = 0xFF, kLimited = 0xE0, kModeFlag = 0xC0, kRefDistance = 0xD0, kFewFree = 0xB0;

            r.u64(s5, r(a1));
            r.u64(v1, r(s5) & 0x80);
            r.u64(s4, r(a2));
            g.write<uint8_t>(sp + kSide, uint8_t(r.u32(a0)));
            c->f[21] = c->f[12];
            c->f[20] = c->f[13];
            if (r(v1))
            {
                r.s32(v1, 1);
                r.s32(s5, r.u32(s5) - 128);
                g.write<uint32_t>(sp + kLimited, r.u32(v1));
            }
            else
            {
                g.write<uint32_t>(sp + kLimited, 0);
                PES6_BACK(0x987520, 0x98726C);
            }

            // first record of the scan: side 0 starts at slot 2, side 1 at 13, moved back by (window % 23)
            r.ze32(v1, g.read<uint8_t>(sp + kSide));
            r.s32(a1, r(v1) ? 13 : 2);
            r.s32(v1, 255);
            r.s32(a0, r.u32(a1) - r.u32(s5));
            if (r(a0) == r(v1))
                r.s32(a1, 1);
            else
            {
                r.s32(v1, 23);
                divideSigned(c, int32_t(r.u32(s5)), 23);
                r.u64(v1, c->hi);
                r.s32(a1, r.u32(a1) - r.u32(v1));
            }
            r.s32(a0, r.u32(a1) << 3);
            r.s32(v1, 0x590000);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v1, r.u32(v1) - 6736);
            r.s32(a0, r.u32(a0) << 6);
            r.s32(s1, r.u32(v1) + r.u32(a0));


            // mode: s0 = 2 for mode 3, 1 for mode 2; the stored flag is set for modes 1, 2 and 4
            r.s32(v1, 3);
            r.u64(s0, 0);
            g.write<uint32_t>(sp + kModeFlag, 0);
            if (r(s4) == r(v1))
                r.s32(s0, 2);
            else
            {
                r.s32(v1, 2);
                if (r(s4) == r(v1))
                {
                    r.s32(s0, 1);
                    g.write<uint32_t>(sp + kModeFlag, r.u32(s0));
                }
                else
                {
                    r.s32(v1, 1); // the compare chain ends with v1 = 1 for modes 4, 1, 0 and the rest
                    if (r(s4) == 4 || r(s4) == 1)
                        g.write<uint32_t>(sp + kModeFlag, r.u32(v1));
                }
            }

            // reference distance: the player named by the slot table (0xCB56BD + 11 * slot of the first record),
            // its +0x114 capped at 2560
            r.ze32(a2, g.read<uint8_t>(r.u32(s1) + 0x13));
            r.s32(a0, 0xCB56BD);
            r.s32(v1, 255);
            r.s32(a1, r.u32(a2) << 2);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a1, r.u32(a1) << 1);
            r.s32(a1, r.u32(a1) + r.u32(a2));
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.ze32(a0, g.read<uint8_t>(r.u32(a0)));
            if (r(a0) == r(v1))
                r.s32(a1, 1);
            else
            {
                r.s32(v1, 23);
                divideSigned(c, int32_t(r.u32(a0)), 23);
                r.u64(a1, c->hi);
            }
            r.s32(a0, r.u32(a1) << 3);
            r.s32(v1, 0x590000);
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.s32(v1, r.u32(v1) - 6460);
            r.s32(a0, r.u32(a0) << 6);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            r.u64(at, r.s(v1) < 2560 ? 1 : 0);
            g.write<uint32_t>(sp + kRefDistance, r.u32(v1));
            if (!r(at))
            {
                r.s32(v1, 2560);
                g.write<uint32_t>(sp + kRefDistance, r.u32(v1));
            }

            // both result slots start with this record's player; best/second distances start at INT_MAX
            r.ze32(v1, g.read<uint8_t>(sp + kSide));
            r.ze32(a2, g.read<uint8_t>(r.u32(s1)));
            g.write<uint32_t>(sp + kFewFree, 0);
            r.s32(s7, r.u32(v1) << 1);
            r.s32(v1, 0x590000);
            r.s32(v1, r.u32(v1) + 7763);
            r.s32(a0, r.u32(v1) + r.u32(s7));
            r.s32(v1, 0x590000);
            g.write<uint8_t>(r.u32(a0), uint8_t(r.u32(a2)));
            r.s32(v1, r.u32(v1) + 7764);
            r.s32(a0, 5);
            r.s32(a1, r.u32(v1) + r.u32(s7));
            r.s32(v1, 0x7FFF0000);
            g.write<uint8_t>(r.u32(a1), uint8_t(r.u32(a2)));
            r.u64(s6, r(v1) | 0xFFFF);
            r.s32(v1, 0x590000);
            r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 0x1C09)); // game mode
            r.u64(s2, r(s6));
            if (r(v1) == r(a0)) // mode 5: count how many of the neighbouring slots are free
            {
                r.u64(s3, r(a2) & 0xff);
                r.u64(a0, r(s3));
                PES6_CALL(0xAFBAB0, 0x987410);
                r.u64(a0, r(v0) & 0xff);
                r.s32(v1, 11);
                r.s32(a0, r.u32(s3) - r.u32(a0));
                r.s32(a3, r.u32(v1) - r.u32(a0));
                r.u64(v1, r(s5) & 0xff);
                r.u64(v1, r(v1) != 0 ? 1 : 0);
                r.u64(t2, r(v1) ^ 1);
                r.u64(at, r.s(t2) < r.s(a3) ? 1 : 0);
                r.u64(t1, 0);
                if (r(at))
                {
                    // slot (s3 + n) % 23 counts as free when its state byte (+0x16) is 255 or its controller's
                    // byte +0x2C is clear
                    r.s32(v1, 0x590000);
                    r.s32(t0, r.u32(s3) + r.u32(t2));
                    r.s32(a0, 1);
                    r.s32(a1, 23);
                    r.s32(v1, r.u32(v1) - 6736);
                    r.s32(a2, 255);
                    // t4 = slot record index for the offset in t2, unless the probe register already equals 255
                    auto slotIndex = [&](int probe) {
                        if (r(probe) == r(a2))
                            r.u64(t4, r(a0));
                        else
                        {
                            divideSigned(c, int32_t(r.u32(t2)), int32_t(r.u32(a1)));
                            r.u64(t3, c->hi);
                            r.s32(t4, r.u32(s3) + r.u32(t3));
                        }
                    };
                    auto recordOf = [&](int index) {
                        r.s32(t3, r.u32(index) << 3);
                        r.s32(t3, r.u32(t3) + r.u32(index));
                        r.s32(t3, r.u32(t3) << 6);
                        r.s32(t3, r.u32(v1) + r.u32(t3));
                    };
                    for (;;)
                    {
                        slotIndex(t0);
                        recordOf(t4);
                        r.ze32(t3, g.read<uint8_t>(r.u32(t3) + 0x16));
                        bool free = r(t3) == r(a2);
                        if (!free)
                        {
                            r.s32(t3, r.u32(s3) + r.u32(t2));
                            slotIndex(t3);
                            recordOf(t4);
                            r.s32(t3, g.read<uint32_t>(r.u32(t3) + 4));
                            r.ze32(t3, g.read<uint8_t>(r.u32(t3) + 0x2C));
                            free = r(t3) == 0;
                        }
                        if (free)
                            r.s32(t1, r.u32(t1) + 1);
                        r.s32(t2, r.u32(t2) + 1);
                        r.u64(t3, r.s(t2) < r.s(a3) ? 1 : 0);
                        r.s32(t0, r.u32(t0) + 1);
                        if (!r(t3)) break;
                        PES6_BACK(0x9874CC, 0x987458);
                    }
                }
                r.s32(v1, r.u32(s5) + 9);
                r.u64(v1, r(v1) & 0xff);
                r.s32(v1, r.u32(v1) + 1);
                r.u64(at, r.s(t1) < r.s(v1) ? 1 : 0);
                if (r(at))
                {
                    r.s32(v1, 1);
                    g.write<uint32_t>(sp + kFewFree, r.u32(v1));
                }
            }

            // scan the records
            r.s32(v1, r.u32(s5) + 10);
            r.u64(v1, r.s(v1) > 0 ? 1 : 0);
            r.u64(s3, 0);
            if (r(v1))
            {
                r.s32(v0, 0x590000);
                r.s32(v0, r.u32(v0) + 7680);
                r.s32(v0, r.u32(v0) + r.u32(s7));
                r.s32(s7, r.u32(v0) + 83); // address of the best-id byte
                r.s32(s8, r.u32(v0) + 84); // address of the second-id byte
                for (;;)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0xBDB8B0, 0x98753C); // on the pitch?
                    const uint32_t rec = r.u32(s1);
                    bool consider = r(v0) != 0;

                    // mode 4 excludes the player named at 0x59226E
                    if (consider)
                    {
                        r.s32(v1, 4);
                        if (r(s4) == r(v1))
                        {
                            r.ze32(a0, g.read<uint8_t>(rec));
                            r.s32(v1, 0x590000);
                            r.ze32(v1, g.read<uint16_t>(r.u32(v1) + 0x226E));
                            if (r(a0) == r(v1)) consider = false;
                        }
                    }
                    // eligibility by the record's state byte (+0x16)
                    if (consider)
                    {
                        r.ze32(a0, g.read<uint8_t>(rec + 0x16));
                        auto isState = [&](uint32_t k) { r.s32(v1, k); return r(a0) == r(v1); };
                        if (isState(255))
                        {
                            r.s32(v1, g.read<uint32_t>(sp + kFewFree));
                            consider = r(v1) == 0;
                        }
                        else if (isState(27))
                        {
                            r.ze32(a0, g.read<uint8_t>(rec + 0x13));
                            r.s32(v1, 0x590000);
                            r.ze32(a1, g.read<uint8_t>(rec));
                            r.s32(v1, r.u32(v1) + 7680);
                            r.s32(a0, r.u32(a0) << 1);
                            r.s32(v1, r.u32(v1) + r.u32(a0));
                            r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 79));
                            if (r(a1) == r(v1))
                            {
                                r.s32(v1, 4);
                                consider = r(s4) != r(v1);
                            }
                        }
                        else if (isState(44))
                            consider = false;
                        else if (isState(53))
                        {
                            r.ze32(a0, g.read<uint16_t>(rec + 0x18));
                            r.s32(v1, 48);
                            consider = r(a0) == r(v1);
                        }
                        else if (isState(79) || isState(70) || isState(20))
                        {
                            r.s32(v1, g.read<uint32_t>(sp + kModeFlag));
                            consider = r(v1) == 0;
                        }
                    }
                    if (consider)
                    {
                        r.s32(v1, g.read<uint32_t>(sp + kLimited));
                        if (r(v1)) // limited: only players within the reference distance
                        {
                            r.s32(a0, g.read<uint32_t>(rec + 0x114));
                            r.s32(v1, g.read<uint32_t>(sp + kRefDistance));
                            r.u64(at, r(v1) < r(a0) ? 1 : 0);
                            if (r(at)) consider = false;
                        }
                    }
                    if (consider)
                    {
                        // squared distance of the position projected 16 ticks ahead (f20 = z, f21 = x)
                        r.s32(v1, 0x41800000u);
                        c->f[2] = g.read<float>(rec + 0xE0);
                        c->f[5] = g.read<float>(rec + 0xF0);
                        c->f[0] = g.read<float>(rec + 0xE8);
                        c->f[3] = asFloat(0);
                        c->f[1] = g.read<float>(rec + 0xF8);
                        c->f[4] = asFloat(r.u32(v1));
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[3], c->f[2]));
                        c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[5]));
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[3], c->f[0]));
                        c->f[2] = FPU_SUB_S(c->f[2], c->f[21]);
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[1]));
                        c->f[0] = FPU_SUB_S(c->f[0], c->f[20]);
                        c->f[1] = asFloat(uint32_t(FPU_CVT_W_S(c->f[2])));
                        c->f[0] = asFloat(uint32_t(FPU_CVT_W_S(c->f[0])));
                        r.s32(v1, asBits(c->f[1])); // dx
                        r.s32(a1, asBits(c->f[0])); // dz
                        {
                            const int64_t sq = int64_t(int32_t(r.u32(v1))) * int64_t(int32_t(r.u32(v1)));
                            c->lo = uint64_t(int64_t(int32_t(sq)));
                            c->hi = uint64_t(int64_t(int32_t(sq >> 32)));
                            r.s32(v1, uint32_t(sq));
                        }
                        r.ze32(a0, g.read<uint8_t>(rec + 0x10)); // role
                        r.s32(v1, 5);
                        {
                            // maddu a1, a1, a1: dx*dx + dz*dz as the unsigned multiply-add leaves it, result in a1
                            const uint64_t acc = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(r.u32(a1)) * uint64_t(r.u32(a1));
                            c->lo = Ps2SignExt32ToU64(uint32_t(acc));
                            c->hi = Ps2SignExt32ToU64(uint32_t(acc >> 32));
                            r.s32(a1, uint32_t(acc));
                        }
                        // roles 5, 4, 3, 7, 1 are the weighted ones
                        bool weighted = r(a0) == r(v1);
                        for (uint32_t role : {4u, 3u, 7u, 1u})
                        {
                            if (weighted) break;
                            r.s32(v1, role);
                            weighted = r(a0) == r(v1);
                        }
                        if (weighted)
                        {
                            r.s32(v1, 2);
                            if (r(s0) == r(v1))
                                consider = false; // mode 3: weighted roles do not take part
                            else
                            {
                                r.s32(v1, 1);
                                if (r(s0) == r(v1)) // mode 2: their distance counts double
                                    r.s32(a1, r.u32(a1) << 1);
                            }
                        }
                    }
                    if (consider)
                    {
                        // insert into the best / second-best pair
                        r.u64(at, r.s(s2) < r.s(a1) ? 1 : 0);
                        if (!r(at))
                        {
                            r.ze32(a0, g.read<uint8_t>(r.u32(s7)));
                            r.u64(s6, r(s2)); // the old best becomes second
                            r.ze32(v1, g.read<uint8_t>(rec));
                            r.u64(s2, r(a1));
                            g.write<uint8_t>(r.u32(s8), uint8_t(r.u32(a0)));
                            g.write<uint8_t>(r.u32(s7), uint8_t(r.u32(v1)));
                            PES6_BACK(0x987774, 0x987748);
                        }
                        else
                        {
                            r.u64(at, r.s(s6) < r.s(a1) ? 1 : 0);
                            if (!r(at))
                            {
                                r.ze32(v1, g.read<uint8_t>(rec));
                                r.u64(s6, r(a1));
                                g.write<uint8_t>(r.u32(s8), uint8_t(r.u32(v1)));
                            }
                        }
                    }

                    // next record
                    r.s32(s3, r.u32(s3) + 1);
                    r.s32(v1, r.u32(s5) + 10);
                    r.u64(v1, r.s(s3) < r.s(v1) ? 1 : 0);
                    r.s32(s1, r.u32(s1) + kPlayerRecordSize);
                    if (!r(v1)) break;
                    PES6_BACK(0x987754, 0x98753C);
                }
                PES6_BACK(0x98775C, 0x987504);
            }

            // in game mode 5 hand over to 9855F0 (a0 = side)
            r.s32(v1, 0x590000);
            r.s32(a0, 5);
            r.ze32(v1, g.read<uint8_t>(r.u32(v1) + 0x1C09));
            if (r(v1) == r(a0))
            {
                r.ze32(a0, g.read<uint8_t>(sp + kSide));
                PES6_CALL(0x9855F0, 0x987780);
                PES6_BACK(0x987788, 0x987518);
            }
            return frame.restoreAndReturn(0x9877BC);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addH7Rewrites()
    {
        auto h7 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "h7", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        h7("Pes6Player_SetAttentionMode", 0x27A600, setAttentionMode);
        h7("Pes6Anim_SetMorphTrack", 0x133C00, setMorphTrack);
        h7("Pes6Anim_CommitMotion", 0x207390, commitMotion, 1u << v0);
        h7("Pes6Skel_ResolveWorldPose", 0x131DB0, resolveWorldPose);
        // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        // h7("Pes6Ai_FindNearestPairToPoint", 0x987210, findNearestPairToPoint);
    }
}
