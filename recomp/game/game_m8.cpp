// Match overlay, batch m8: six player-state functions, rewritten by hand.
// Every register the original leaves is reproduced (including scratch ones) and every scheduler checkpoint
// (calls through the table, backward branches including unconditional `b`) is a real checkpoint here too.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cmath>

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
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
            // lui + ori
            void constant(int r, uint32_t hi, uint32_t lo)
            {
                s32(r, hi << 16);
                u64(r, (*this)(r) | lo);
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

        // the ball object: *(Pes6Ball **)(gp - 0x7DFC)
        uint32_t ballOf(Guest &g, Regs &r) { return g.read<uint32_t>(r.u32(gp) - 0x7DFC); }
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
        float bitsToFloat(uint32_t v) { return std::bit_cast<float>(v); }

        // 0xA513C0 Pes6Player_StartBallApproach(player, a1, a2, a3): unless 0xA14EC0 objects, plan the player's run
        // to the ball (0xAA9F90 with a1..a3 and -player.unk90), clamp the ball's predicted point (ball+0x1454/0x145C)
        // to the pitch bounds, copy the ball's tick into player+0x50, steer (0xA4E850, 0xA15540, 0xA15300) and
        // store the target height at ball+0x7C. Returns 1 (0 when 0xA14EC0 refused).
        Result startBallApproach(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 96, 80, 4, 3};
            if (!frame.enter()) return Result::Declined;
            r.u64(s3, r(a1));
            r.u64(s2, r(a2));
            r.u64(s1, r(a3));
            r.u64(s0, r(a0));
            r.u64(a1, r(s0));
            const uint32_t player = r.u32(s0);
            PES6_CALL(0xA14EC0, 0xA513F4);

            if (r(v0))
            {
                // refused: keep the cached word player+0xA0 as the ball's +0x7C and finish with 0
                r.s32(v1, g.read<uint32_t>(player + 0xA0));
                r.u64(a0, r(s0));
                r.s32(v0, ballOf(g, r));
                g.write<uint32_t>(r.u32(v0) + 0x7C, r.u32(v1));
                PES6_CALL(0xA515A0, 0xA51568);
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA51594);
            }

            // plan the approach
            r.s32(v0, g.read<uint32_t>(player + 0x90));
            r.u64(a2, r(s3));
            r.u64(a3, r(s2));
            r.u64(t0, r(s1));
            r.u64(a0, r(s0));
            r.u64(a1, r(s0));
            r.s32(t1, 0u - r.u32(v0));
            PES6_CALL(0xAA9F90, 0xA5141C);

            // the ball's tick byte goes to the player
            r.s32(v1, ballOf(g, r));
            r.constant(v0, 0x4652, 0x6400); // +13465.0 (upper bound of the predicted X)
            f[0] = bitsToFloat(r.u32(v0));
            r.s32(v0, g.read<uint8_t>(r.u32(v1) + 0x68));
            g.write<uint8_t>(player + 0x50, r.u32(v0));

            // clamp predicted X (ball+0x1454) to [-13465, 13465]
            r.s32(v0, ballOf(g, r));
            f[1] = g.read<float>(r.u32(v0) + 0x1454);
            const bool xInside = r.compare(f[1] <= f[0]);
            r.s32(v1, r.u32(v0) + 0x1454);
            if (!xInside)
            {
                g.write<float>(r.u32(v1), f[0]);
                PES6_BACK(0xA51540, 0xA51470);
            }
            else
            {
                r.constant(v0, 0xC652, 0x6400);
                f[0] = bitsToFloat(r.u32(v0));
                if (r.compare(f[1] < f[0]))
                    g.write<float>(r.u32(v1), f[0]);
            }

            // clamp predicted Z (ball+0x145C) to [-8601, 8601]
            r.s32(a0, ballOf(g, r));
            r.constant(v0, 0x4608, 0x6400);
            f[0] = bitsToFloat(r.u32(v0));
            f[1] = g.read<float>(r.u32(a0) + 0x145C);
            const bool zInside = r.compare(f[1] <= f[0]);
            r.s32(v1, r.u32(a0) + 0x145C);
            if (!zInside)
            {
                g.write<float>(r.u32(v1), f[0]);
                PES6_BACK(0xA51548, 0xA514B0);
            }
            else
            {
                r.constant(v0, 0xC608, 0x6400);
                f[0] = bitsToFloat(r.u32(v0));
                if (r.compare(f[1] < f[0]))
                    g.write<float>(r.u32(v1), f[0]);
            }

            // load the clamped prediction
            r.s32(v0, ballOf(g, r));
            r.u64(a0, r(s0));
            f[22] = g.read<float>(r.u32(v0) + 0x1454);
            r.s32(s1, g.read<uint8_t>(r.u32(v0) + 0x68));
            f[20] = g.read<float>(r.u32(v0) + 0x1458);
            f[21] = g.read<float>(r.u32(v0) + 0x145C);
            r.s32(a1, 1);
            PES6_CALL(0xA4E850, 0xA514C8);
            if (r(v0))
            {
                // flag the player (+0xA8 = 0x7FFF)
                r.s32(v0, 0x7FFF);
                g.write<uint32_t>(player + 0xA8, r.u32(v0));
                PES6_BACK(0xA51550, 0xA514D8);
            }
            r.u64(a0, r(s0));
            r.u64(a1, r(s0));
            PES6_CALL(0xA15540, 0xA514DC);
            f[12] = f[22];
            r.u64(a2, r(s1));
            f[14] = f[21];
            r.u64(a0, r(s0));
            r.u64(a1, r(s0));
            f[13] = f[20];
            PES6_CALL(0xA15300, 0xA514F8);

            // target height (cvt.w.s of the ball's Y) into ball+0x7C
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[20]));
            r.s32(v0, ballOf(g, r));
            r.u64(a0, r(s0));
            r.s32(v1, std::bit_cast<uint32_t>(f[0]));
            g.write<uint32_t>(r.u32(v0) + 0x7C, r.u32(v1));
            PES6_CALL(0xA515A0, 0xA51510);

            // modes 0 and 3 keep the player's +0x3E, any other mode clears it
            r.s32(v1, g.read<uint16_t>(player + 0x3A));
            r.s32(v0, 3);
            if (r(v1) != r(v0) && r(v1) != 0)
            {
                g.write<uint8_t>(player + 0x3E, 0);
                PES6_BACK(0xA51558, 0xA51538);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xA51594);
        }

        // 0x9AC830 Pes6Player_ResolveMoveRequest(player, mode, mask, flags): turns a movement request into a
        // contact/response. `mode` (signed byte): 1 = 0x9AE900 into the player's block +0x30, -1 = 0x9ADB60, any
        // other = clear the block (+0x30..0x38) and stop. 0x9ACB20 classifies it (s1, 0 = nothing to do); the bits
        // of s1 not in `mask` (s2) pick a response (0x9ACA70 + 0x9AD400, then a sound/effect code 6..11 for
        // 0x2849D0/0x9945C0). With no bits left, each axis of the player's velocity copy (stack +0x70..0x78)
        // that opposes the live velocity (+0x24/28/2C) triggers the same response with s1. Returns s1.
        Result resolveMoveRequest(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 128, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(v0, 1);
            r.u64(s5, r(a0));
            r.u64(s4, r(a1));
            r.u64(s3, r(a2));
            r.u64(s2, r(a3));
            const uint32_t player = r.u32(s5);
            const uint32_t sp = g.sp();
            f[2] = g.read<float>(player + 0x24);
            r.u64(s0, int64_t(int8_t(r(s4)))); // dsll32/dsra32: the signed mode byte
            f[1] = g.read<float>(player + 0x28);
            f[0] = g.read<float>(player + 0x2C);
            g.write<float>(sp + 112, f[2]);
            g.write<float>(sp + 116, f[1]);
            g.write<float>(sp + 120, f[0]);

            if (r(s0) == r(v0))
            {
                // mode 1
                r.s32(a0, player + 0x30);
                r.u64(a1, r(s5));
                r.u64(a2, r(s2));
                PES6_CALL(0x9AE900, 0x9AC8C0);
                r.s32(v0, r.u32(v0) & 0xFF);
                PES6_BACK(0x9AC8C8, 0x9AC8A4);
            }
            else
            {
                r.s32(v0, uint32_t(-1));
                if (r(s0) == r(v0))
                {
                    // mode -1
                    r.s32(a0, player + 0x30);
                    r.u64(a1, r(s5));
                    PES6_CALL(0x9ADB60, 0x9AC8D0);
                    r.s32(v0, r.u32(v0) & 0xFF);
                    PES6_BACK(0x9AC8D8, 0x9AC8A4);
                }
                else
                {
                    // any other mode: no response block
                    g.write<uint32_t>(player + 0x30, 0);
                    r.u64(v0, 0);
                    g.write<uint32_t>(player + 0x34, 0);
                    g.write<uint32_t>(player + 0x38, 0);
                }
            }

            // 0x9AC8A4: nothing from the first stage -> return it
            r.s32(v1, r.u32(v0) & 0xFF);
            if (!r(v1))
                return frame.restoreAndReturn(0x9ACA68);

            // classify
            r.u64(a0, r(s5));
            r.u64(a1, r(s4));
            r.u64(a2, r(v0));
            PES6_CALL(0x9ACB20, 0x9AC8E4);
            r.s32(s1, r.u32(v0) & 0xFF);
            if (!r(s1))
            {
                r.u64(v0, r(s1));
                return frame.restoreAndReturn(0x9ACA68);
            }
            r.u64(a1, r(s2));
            r.u64(a0, r(s5));
            PES6_CALL(0x9AD9F0, 0x9AC900);

            // bits of s1 that the mask does not allow
            r.s32(v0, r.u32(s3) & 0xFF);
            r.u64(v0, r(s1) & r(v0));
            r.s32(v0, r.u32(v0) & 0xFF);
            r.u64(v0, ~r(v0));
            r.u64(v0, r(s1) & r(v0));
            r.s32(s2, r.u32(v0) & 0xFF);

            if (r(s2))
            {
                // some disallowed bits: respond to them, pick the effect code from the mode and the bits
                r.u64(a0, r(s4));
                r.u64(a1, r(s2));
                PES6_CALL(0x9ACA70, 0x9AC974);
                r.u64(a1, r(v0));
                r.u64(a0, r(s5));
                PES6_CALL(0x9AD400, 0x9AC980);
                r.s32(v0, 1);
                r.s32(v1, r.u32(s2) & 0xFF);
                const bool modeOne = r(s0) == r(v0);
                r.s32(v0, r.u32(v1) & 0x18);
                if (r(v0))
                    r.u64(s0, modeOne ? 9 : 6);
                else
                {
                    r.s32(v0, r.u32(v1) & 0x4);
                    r.u64(s0, r(v0) ? (modeOne ? 10 : 7) : (modeOne ? 11 : 8));
                }
                PES6_CALL(0x2849D0, 0x9AC9D4);
                r.u64(a0, r(s0));
                PES6_CALL(0x9945C0, 0x9AC9DC);
                f[1] = g.read<float>(sp + 112);
                PES6_BACK(0x9AC9E4, 0x9AC92C);
            }
            else
                f[1] = g.read<float>(sp + 112);

            // 0x9AC92C: no disallowed bits left. An axis of the saved velocity that opposes the live one
            // (product <= 0 and the saved component != 0) gets the response with all of s1.
            const auto finish = [&]() {
                r.u64(v0, r(s1));
                return frame.restoreAndReturn(0x9ACA68);
            };
            // 0x9AC958: respond to s1 (a0 = mode already set by the caller)
            const auto respondToS1 = [&]() -> Result {
                r.u64(a1, r(s1));
                PES6_CALL(0x9ACA70, 0x9AC958);
                r.u64(a0, r(s5));
                r.u64(a1, r(v0));
                PES6_CALL(0x9AD400, 0x9AC964);
                return Result::Done;
            };

            // X axis
            f[2] = bitsToFloat(0);
            if (!r.compare(f[2] == f[1]))
            {
                f[0] = g.read<float>(player + 0x24);
                f[0] = ps2::mul(f[1], f[0]);
                if (r.compare(f[0] <= f[2]))
                {
                    r.u64(a0, r(s4));
                    if (respondToS1() == Result::Resumed) return Result::Resumed;
                    return finish();
                }
            }

            // Y axis
            f[2] = g.read<float>(sp + 116);
            f[1] = bitsToFloat(0);
            if (!r.compare(f[1] == f[2]))
            {
                f[0] = g.read<float>(player + 0x28);
                f[0] = ps2::mul(f[2], f[0]);
                if (r.compare(f[0] <= f[1]))
                {
                    PES6_BACK(0x9ACA10, 0x9AC954);
                    r.u64(a0, r(s4));
                    if (respondToS1() == Result::Resumed) return Result::Resumed;
                    return finish();
                }
            }

            // Z axis
            f[2] = g.read<float>(sp + 120);
            f[1] = bitsToFloat(0);
            if (r.compare(f[1] == f[2]))
            {
                PES6_BACK(0x9ACA28, 0x9AC96C);
                return finish();
            }
            f[0] = g.read<float>(player + 0x2C);
            f[0] = ps2::mul(f[2], f[0]);
            if (!r.compare(f[0] <= f[1]))
            {
                PES6_BACK(0x9ACA3C, 0x9AC96C);
                return finish();
            }
            r.u64(a0, r(s4));
            PES6_BACK(0x9ACA44, 0x9AC958);
            if (respondToS1() == Result::Resumed) return Result::Resumed;
            return finish();
        }

        // 0xB863E0 Pes6Focus_UpdateTarget(ref): `ref` points to the focus record F (*ref). Two entries of the
        // record table are looked up through F+0x13 (stride 11) and 0xBF6270/0xB2A420; the one whose word +0x158
        // is below 0x100001 decides which object supplies the focus point (its +0xE0/+0xE8 go to F+0x6C/+0x70,
        // then 0xBD3CF0 consumes them). Then the focus state halfword F+0x18 is chosen: 127 (idle), 9, or an
        // 0xBD3BA0/0xBD3BE0 transition, from the second word (s1 vs 0xE10000), the match clock words
        // 0xCBCB14/0xCBCB18 and the first word (s0 vs 0x100000/0x400000).
        Result updateFocusTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s5, r(a0));
            r.s32(a0, g.read<uint32_t>(r.u32(s5)));
            r.s32(v1, g.read<uint8_t>(r.u32(a0) + 0x13));
            r.s32(v0, r.u32(v1) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) + r.u32(a0));
            r.s32(s0, g.read<uint8_t>(r.u32(v0) + 0x1B4));
            PES6_CALL(0xBF6270, 0xB86420);
            r.u64(a0, r(v0));
            PES6_CALL(0xB2A420, 0xB86428);
            r.u64(s4, r(v0));
            r.s32(a0, r.u32(s0) & 0xFF);
            PES6_CALL(0xB2A420, 0xB86434);
            r.s32(s2, g.read<uint32_t>(r.u32(s5)));
            r.u64(s3, r(v0));
            PES6_CALL(0xBF6270, 0xB86440);
            r.s32(v1, r.u32(v0) << 2);
            r.s32(at, 0x100000);
            r.s32(v0, r.u32(s0) & 0xFF);
            r.s32(v1, r.u32(v1) + r.u32(s2));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(s2));
            r.u64(at, r(at) | 1);
            r.s32(s0, g.read<uint32_t>(r.u32(v0) + 0x158));
            r.u64(at, r(s0) < r(at));
            r.s32(s1, g.read<uint32_t>(r.u32(v1) + 0x158));

            // the focus point comes from s4's object when word 0 is small, else from s3's
            const int source = r(at) ? s4 : s3;
            r.s32(v0, g.read<uint32_t>(r.u32(source)));
            f[0] = g.read<float>(r.u32(v0) + 0xE0);
            g.write<float>(r.u32(s2) + 0x6C, f[0]);
            r.s32(v1, g.read<uint32_t>(r.u32(source)));
            r.s32(v0, g.read<uint32_t>(r.u32(s5)));
            f[0] = g.read<float>(r.u32(v1) + 0xE8);
            g.write<float>(r.u32(v0) + 0x70, f[0]);

            r.s32(v0, g.read<uint32_t>(r.u32(s5)));
            f[12] = g.read<float>(r.u32(v0) + 0x6C);
            f[13] = g.read<float>(r.u32(v0) + 0x70);
            r.u64(a0, r(s5));
            PES6_CALL(0xBD3CF0, 0xB864BC);

            // a focus state of 9: two transitions, then state 9
            const auto startNineState = [&]() -> Result {
                r.u64(a0, r(s5));
                r.s32(a1, 5);
                r.u64(a2, 0);
                PES6_CALL(0xBD3BA0, 0xB86540);
                r.u64(a0, r(s5));
                r.s32(a1, 2);
                PES6_CALL(0xBD3BE0, 0xB8654C);
                r.s32(v1, g.read<uint32_t>(r.u32(s5)));
                r.s32(a0, 9);
                g.write<uint16_t>(r.u32(v1) + 0x18, r.u32(a0));
                return Result::Done;
            };
            // the same for the second variant (different return addresses, tested at 0xB865C4)
            const auto startNineStateLate = [&]() -> Result {
                r.u64(a0, r(s5));
                r.s32(a1, 5);
                r.u64(a2, 0);
                PES6_CALL(0xBD3BA0, 0xB865EC);
                r.u64(a0, r(s5));
                r.s32(a1, 2);
                PES6_CALL(0xBD3BE0, 0xB865F8);
                r.s32(v1, g.read<uint32_t>(r.u32(s5)));
                r.s32(a0, 9);
                g.write<uint16_t>(r.u32(v1) + 0x18, r.u32(a0));
                return Result::Done;
            };

            r.s32(v1, 0xE10000);
            r.u64(v1, r(s1) < r(v1));
            if (r(v1))
            {
                // second word below 0xE10000: state 9
                if (startNineState() == Result::Resumed) return Result::Resumed;
                PES6_BACK(0xB8655C, 0xB86530);
                return frame.restoreAndReturn(0xB86628);
            }

            r.s32(v1, 0xCC0000);
            r.s32(a0, 0xCC0000);
            r.s32(v1, g.read<uint32_t>(r.u32(v1) - 13544));
            r.s32(a0, g.read<uint32_t>(r.u32(a0) - 13548));
            r.s32(v1, r.u32(v1) >> 1);
            r.u64(at, r(v1) < r(a0));
            if (r(at))
            {
                // the clock word is behind: ask 0xBBB8C0 about the replay/slot at 0x591BE4
                r.s32(v0, 0x590000);
                r.s32(v1, g.read<uint8_t>(r.u32(v0) + 0x1BE4));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xBBB8C0, 0xB86570);
                if (r(v0))
                    PES6_BACK(0xB86578, 0xB864F4);
                else
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(s5)));
                    r.s32(a0, 127);
                    g.write<uint16_t>(r.u32(v1) + 0x18, r.u32(a0));
                    PES6_BACK(0xB86588, 0xB86530);
                    return frame.restoreAndReturn(0xB86628);
                }
            }

            // 0xB864F4
            r.s32(a0, g.read<uint32_t>(r.u32(s5)));
            r.s32(v1, g.read<uint8_t>(r.u32(a0) + 0x10));
            if (!r(v1))
            {
                // role 0: idle (127) when the focus is within 0x458C42AB of centre
                f[0] = g.read<float>(r.u32(a0) + 0xE0);
                f[1] = std::fabs(f[0]);
                r.constant(v1, 0x458C, 0x42AB);
                f[0] = bitsToFloat(r.u32(v1));
                if (r.compare(f[1] < f[0]))
                {
                    r.s32(v1, 127);
                    g.write<uint16_t>(r.u32(a0) + 0x18, r.u32(v1));
                }
                return frame.restoreAndReturn(0xB86628);
            }

            r.s32(v1, 0x100000);
            r.u64(v1, r(s0) < r(v1));
            if (r(v1))
            {
                // first word below 0x100000
                r.s32(v0, 0x590000);
                r.s32(v1, g.read<uint8_t>(r.u32(v0) + 0x1BE4));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xBBB8C0, 0xB865D0);
                if (r(v0))
                    return frame.restoreAndReturn(0xB86628);
                if (startNineStateLate() == Result::Resumed) return Result::Resumed;
                PES6_BACK(0xB86608, 0xB86530);
                return frame.restoreAndReturn(0xB86628);
            }
            r.s32(at, 0x400000);
            r.u64(at, r(s0) < r(at));
            if (!r(at))
                return frame.restoreAndReturn(0xB86628);
            // 0x100000 <= first word < 0x400000
            r.u64(a0, r(s5));
            r.s32(a1, 1);
            PES6_CALL(0xBD3BE0, 0xB865B4);
            PES6_BACK(0xB865BC, 0xB86530);
            return frame.restoreAndReturn(0xB86628);
        }

        // 0xC1EFF0 Pes6Player_TestKeeperIntervention(player): returns 1 when the positioning keeper should
        // intervene (0 = no). Needs the player's +0x4A flag. The ball's action (ball+0x84: 3 / 4 / 11 / other)
        // picks a lead time s1 (from 0x9B9BA0/0x2AE670, scaled by the ball speed >> 13 for actions 4 and others).
        // A ball more than 704.25 wide of the keeper in X, or farther than 0x40000 squared units / not within
        // 112 of the keeper's heading, can still be dismissed; then class 130 keepers inside the penalty line
        // (-9241 * heading), a ball close enough and a clear 0x591E4C flag intervene.
        Result testKeeperIntervention(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s2, r(a0));
            const uint32_t player = r.u32(s2);
            r.s32(v0, g.read<uint8_t>(r.u32(a0) + 0x4A));
            r.u64(s0, 0);
            if (!r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xC1F26C);
            }

            // lead time s1 by ball action
            r.s32(v1, ballOf(g, r));
            r.s32(v0, 3);
            r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0x84));
            const auto leadFromSpeed = [&](uint32_t bias, uint32_t site1, uint32_t site2) -> Result {
                // ball speed (ball+0x50) / 8192, rounded toward zero, + bias; then + 0x9B9BA0(player)
                r.s32(v1, g.read<uint32_t>(r.u32(v0) + 0x50));
                r.s32(v0, uint32_t(int32_t(r.u32(v1)) >> 13));
                if (int32_t(r.u32(v1)) < 0)
                {
                    r.s32(v0, r.u32(v1) + 8191);
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 13));
                }
                r.s32(s1, r.u32(v0) + bias);
                r.u64(a0, r(s2));
                PES6_CALL(0x9B9BA0, site1);
                r.s32(a0, r.u32(s1) + r.u32(v0));
                PES6_CALL(0x2AE670, site2);
                r.u64(s1, r(v0));
                return Result::Done;
            };
            const auto leadFromConstant = [&](uint32_t add, uint32_t site1, uint32_t site2) -> Result {
                PES6_CALL(0x9B9BA0, site1);
                r.s32(a0, r.u32(v0) + add);
                PES6_CALL(0x2AE670, site2);
                r.u64(s1, r(v0));
                return Result::Done;
            };
            Result leadResult;
            if (r(v1) == r(v0))
                leadResult = leadFromConstant(6, 0xC1F090, 0xC1F098); // action 3
            else
            {
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    r.s32(v0, ballOf(g, r));
                    leadResult = leadFromSpeed(18, 0xC1F078, 0xC1F080); // action 4
                }
                else
                {
                    r.s32(v0, 11);
                    if (r(v1) == r(v0))
                        leadResult = leadFromConstant(20, 0xC1F048, 0xC1F050); // action 11
                    else
                    {
                        r.s32(v0, ballOf(g, r));
                        leadResult = leadFromSpeed(20, 0xC1F0C0, 0xC1F0C8); // any other action
                    }
                }
            }
            if (leadResult == Result::Resumed) return Result::Resumed;

            // |player+0xE8| as a float against 704.25
            f[0] = g.read<float>(player + 0xE8);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(v0, std::bit_cast<uint32_t>(f[0]));
            if (int32_t(r.u32(v0)) <= 0)
                r.s32(v0, 0u - r.u32(v0));
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            r.constant(v0, 0x4430, 0x1000);
            f[0] = bitsToFloat(r.u32(v0));
            if (!r.compare(f[1] <= f[0]))
            {
                // far side: is the ball's predicted point within 0x40000 (squared) of the player?
                r.s32(v0, ballOf(g, r));
                f[1] = g.read<float>(r.u32(v0) + 0x1454);
                f[0] = g.read<float>(r.u32(v0) + 0x145C);
                f[1] = std::bit_cast<float>(ps2::truncToInt(f[1]));
                f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
                r.s32(a1, std::bit_cast<uint32_t>(f[1]));
                r.s32(a2, std::bit_cast<uint32_t>(f[0]));
                r.u64(a0, r(s2));
                PES6_CALL(0x9B33A0, 0xC1F214);
                r.s32(v1, 0x40000);
                r.u64(v0, r(v0) < r(v1));
                if (r(v0))
                    PES6_BACK(0xC1F224, 0xC1F114);
                else
                {
                    // and within 112 of the ball's heading
                    r.s32(v0, ballOf(g, r));
                    r.s32(a1, g.read<uint16_t>(r.u32(v0) + 0x58));
                    r.s32(a0, g.read<uint16_t>(player + 0x10C));
                    PES6_CALL(0x9B30B0, 0xC1F234);
                    r.s32(v0, r.u32(v0) & 0xFFFF);
                    r.u64(at, int64_t(r.s(v0)) < 113);
                    if (r(at))
                    {
                        r.u64(v0, 0);
                        return frame.restoreAndReturn(0xC1F26C);
                    }
                    PES6_BACK(0xC1F244, 0xC1F114);
                }
            }

            // 0xC1F114: class 130 and the penalty-line test
            const auto returnIntervene = [&]() {
                r.u64(v0, r(s0));
                return frame.restoreAndReturn(0xC1F26C);
            };
            const auto forceIntervene = [&]() {
                r.s32(s0, 1);
                PES6_BACK(0xC1F254, 0xC1F1EC);
                return returnIntervene();
            };
            r.s32(v1, g.read<uint8_t>(player + 0x16));
            r.s32(v0, 130);
            if (r(v1) != r(v0))
                return forceIntervene();
            r.s32(v1, int32_t(int16_t(g.read<uint16_t>(player + 0x14))));
            r.constant(v0, 0xC610, 0x6400);
            f[1] = g.read<float>(player + 0xE0);
            f[0] = bitsToFloat(r.u32(v0));
            f[2] = bitsToFloat(r.u32(v1));
            f[2] = ps2::fromInt(std::bit_cast<int32_t>(f[2]));
            f[1] = ps2::mul(f[2], f[1]);
            if (!r.compare(f[1] < f[0]))
                return returnIntervene();
            r.u64(a0, r(s2));
            PES6_CALL(0xA09950, 0xC1F154);
            r.s32(v1, 1);
            if (r(v0) != r(v1))
                return returnIntervene();
            r.s32(v0, g.read<uint32_t>(player + 0x114));
            r.u64(at, r(v0) < 1025);
            bool timeChecked = false;
            if (r(at))
            {
                // the 0x5926E8 count (a byte: never negative) against the 0x5926D8 limit
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x26E8));
                f[1] = g.read<float>(r.u32(v1) + 0x26D8);
                f[0] = std::bit_cast<float>(r.u32(v0));
                f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
                if (!r.compare(f[1] < f[0]))
                    return returnIntervene();
                timeChecked = true;
            }
            (void)timeChecked;
            // 0xC1F1C0: the lead time against the same limit
            f[0] = std::bit_cast<float>(r.u32(s1));
            r.s32(v0, 0x590000);
            f[1] = g.read<float>(r.u32(v0) + 0x26D8);
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            if (!r.compare(f[1] < f[0]))
                return returnIntervene();
            r.s32(v0, 0x590000);
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E4C));
            if (!r(v0))
                return forceIntervene();
            return returnIntervene();
        }

        // 0xA19D40 Pes6Player_CanReachBallInTime(player, classId, a2, a3, t0, f12): estimates whether `player`
        // can still get to the ball's predicted point (ball +0x47C/+0xB7C at the index 0x9F4B70 returns) with the
        // given move class. s0 = the angle tolerance (4096 for classes 684 and 179, else 3584), s7 = a distance
        // allowance (96 for classes 236 and 203, else 49); `time` s2 = 256 * distance * 0x591BEC / (0x930080 result).
        // Fast pass: close (< 32 units of the ball's heading) and in range -> 1. Otherwise the player's heading
        // (+0x26/+0x28 against two targets), its turn (+0x1C + 1024 vs s0) and the three angle limits decide;
        // the last test returns (time >= s0). Returns 0 / 1.
        Result canReachBallInTime(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 160, 144, 8, 1};
            if (!frame.enter()) return Result::Declined;
            r.u64(s5, r(t0));
            r.u64(s4, r(a0));
            r.u64(s3, r(a1));
            r.u64(s2, r(a2));
            r.u64(s1, r(a3));
            const uint32_t player = r.u32(s4);
            r.u64(a0, r(s3));
            f[20] = f[12];
            r.u64(a1, r(s2));
            PES6_CALL(0x9F4B70, 0xA19D88);
            r.u64(s6, r(v0));

            // tolerances by move class
            r.s32(v1, r.u32(s3) & 0xFFFF);
            r.s32(v0, 684);
            if (r(v1) == r(v0))
                r.s32(s0, 4096);
            else
            {
                r.s32(v0, 179);
                r.s32(s0, r(v1) == r(v0) ? 4096 : 3584);
            }
            r.s32(v0, 236);
            if (r(v1) == r(v0))
                r.u64(s7, 96);
            else
            {
                r.s32(v0, 203);
                r.u64(s7, r(v1) == r(v0) ? 96 : 49);
            }
            r.s32(a0, r.u32(s3) & 0xFFFF);
            PES6_CALL(0x208310, 0xA19DD8);

            r.u64(t0, r(s5));
            r.u64(a0, r(s4));
            r.u64(a1, r(s3));
            r.u64(a2, 0);
            r.u64(a3, r(s1));
            PES6_CALL(0x9B36C0, 0xA19DF0);

            // bearing from the match target point (0x591E6C/0x591E74) to the ball's predicted point
            r.s32(v0, 0x590000);
            r.s32(v1, 0x590000);
            r.s32(a0, ballOf(g, r));
            f[13] = g.read<float>(r.u32(v0) + 0x1E74);
            r.s32(s6, r.u32(s6) << 2);
            r.s32(v0, r.u32(s6) + r.u32(a0));
            f[14] = g.read<float>(r.u32(v0) + 0x47C);
            f[15] = g.read<float>(r.u32(v0) + 0xB7C);
            f[12] = g.read<float>(r.u32(v1) + 0x1E6C);
            PES6_CALL(0x9B34C0, 0xA19E18);
            r.s32(s5, r.u32(v0) & 0xFFFF);

            // distance: sqrt-style helper 0x1CD9E0 on dx*dx + dz*dz
            r.s32(v1, 0x590000);
            r.s32(v0, 0x590000);
            r.s32(a0, ballOf(g, r));
            f[0] = g.read<float>(r.u32(v0) + 0x1E74);
            f[2] = g.read<float>(r.u32(v1) + 0x1E6C);
            r.s32(v0, r.u32(s6) + r.u32(a0));
            f[1] = g.read<float>(r.u32(v0) + 0xB7C);
            f[3] = g.read<float>(r.u32(v0) + 0x47C);
            f[0] = ps2::sub(f[0], f[1]);
            f[2] = ps2::sub(f[2], f[3]);
            c->f_acc = ps2::mul(f[0], f[0]);
            f[12] = ps2::add(c->f_acc, ps2::mul(f[2], f[2]));
            PES6_CALL(0x1CD9E0, 0xA19E50);

            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.u64(a1, r(s3));
            r.u64(a0, r(s4));
            r.u64(a2, 0);
            r.s32(s3, std::bit_cast<uint32_t>(f[0]));
            f[13] = f[20];
            f[0] = std::bit_cast<float>(r.u32(s2));
            f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            PES6_CALL(0x930080, 0xA19E74);

            // time = 256 * (distance * 0x591BEC) / result
            f[1] = std::bit_cast<float>(r.u32(s3));
            r.s32(v1, 0x590000);
            f[0] = g.read<float>(r.u32(v1) + 0x1BEC);
            r.s32(a0, g.read<uint16_t>(player + 0x26));
            f[1] = ps2::fromInt(std::bit_cast<int32_t>(f[1]));
            r.s32(a1, g.read<uint16_t>(player + 0x28));
            r.s32(v1, 0x43800000);
            f[2] = ps2::mul(f[1], f[0]);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = std::bit_cast<float>(r.u32(v1));
            f[0] = ps2::fromInt(std::bit_cast<int32_t>(f[0]));
            f[1] = ps2::mul(f[1], f[2]);
            f[0] = g.fdiv(f[1], f[0]);
            f[0] = std::bit_cast<float>(ps2::truncToInt(f[0]));
            r.s32(s2, std::bit_cast<uint32_t>(f[0]));
            PES6_CALL(0x9B30B0, 0xA19EC0);
            r.s32(v0, r.u32(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 32);
            bool reachable = false;
            if (r(at))
            {
                // already facing the ball's predicted heading: a close pass is judged on the player's +0x1C
                r.s32(v0, g.read<uint32_t>(player + 0x1C));
                r.u64(at, r.s(v0) < 5633);
                if (!r(at))
                    reachable = true;
                else
                {
                    r.u64(at, r.s(v0) < 4609);
                    if (!r(at))
                    {
                        r.s32(v0, r.u32(v0) - 512);
                        r.u64(at, r.s(v0) < r.s(s2));
                        reachable = r(at) != 0;
                    }
                }
            }
            if (reachable)
            {
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xA19FD4);
            }

            // heading difference between the two player angles (+0x26 / +0x28)
            r.s32(a1, g.read<uint16_t>(player + 0x28));
            r.s32(a0, g.read<uint16_t>(player + 0x26));
            PES6_CALL(0x9B30B0, 0xA19F10);
            r.s32(v0, r.u32(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 66);
            if (!r(at))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA19FD4);
            }
            r.s32(v0, g.read<uint32_t>(player + 0x1C));
            r.s32(v0, r.u32(v0) + 1024);
            r.u64(at, r.s(v0) < r.s(s0));
            if (!r(at))
            {
                r.s32(a0, g.read<uint16_t>(player + 0x26));
                r.u64(a1, r(s1));
                r.s32(s3, r.u32(s7) & 0xFFFF);
                PES6_CALL(0x9B30B0, 0xA19F48);
                r.s32(v0, r.u32(v0) & 0xFFFF);
                r.u64(at, r.s(s3) < r.s(v0));
                if (!r(at))
                {
                    r.s32(a0, g.read<uint16_t>(player + 0x26));
                    r.u64(a1, r(s5));
                    PES6_CALL(0x9B30B0, 0xA19F68);
                    r.s32(v0, r.u32(v0) & 0xFFFF);
                    r.u64(at, r.s(s3) < r.s(v0));
                    if (!r(at))
                    {
                        r.s32(a0, g.read<uint16_t>(player + 0x28));
                        r.u64(a1, r(s5));
                        PES6_CALL(0x9B30B0, 0xA19F88);
                        r.s32(v0, r.u32(v0) & 0xFFFF);
                        r.u64(at, r.s(v0) < 41);
                        if (r(at))
                        {
                            r.u64(v0, r.s(s2) < r.s(s0));
                            r.u64(v0, r(v0) ^ 1);
                            return frame.restoreAndReturn(0xA19FD4);
                        }
                    }
                }
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0xA19FD4);
        }

        // The action classes (player+0x16) that the chain of 0xA1B990 tests, in order, with the register the
        // original loads each constant into (the register keeps the last constant tested).
        struct ClassTest
        {
            int reg;
            uint8_t value;
        };
        // an exact class here means "not restricted-out": the player is not a chaser candidate (result 0)
        constexpr ClassTest kRejectedClasses[] = {{v0, 157}, {a0, 130}, {v0, 163}, {v0, 253}};
        // an exact class here means the player is restricted (result 1)
        constexpr ClassTest kRestrictedClasses[] = {
            {v0, 72}, {v0, 50}, {v0, 79}, {v0, 70}, {v1, 255}, {v0, 147}, {v0, 131}, {v0, 144},
            {a2, 143}, {a2, 173}, {a2, 135}, {a2, 140}, {a2, 138}, {a2, 137}, {a2, 145}, {a2, 54},
            {a2, 67}, {a2, 15}, {a2, 53}, {a2, 26}, {a2, 28}, {a2, 42}, {a2, 41}, {a2, 40},
            {a2, 39}, {a2, 38}, {a2, 37}, {a2, 36}, {a2, 34}, {a2, 33}, {a2, 32}, {a2, 66},
            {a2, 31}, {a2, 30}, {a2, 46}, {a2, 44}, {a2, 51}, {a2, 20}, {a2, 18}, {a2, 17},
            {a2, 16}, {a2, 68}, {a2, 13}, {a2, 12}, {a2, 11}, {a2, 65}, {a2, 10}, {a2, 9},
            {a2, 8}, {a2, 6}, {a2, 4}, {a2, 251}, {a2, 2}, {a2, 14}, {a2, 64}};

        // 0xA1B990 Pes6Player_IsChaseRestricted(player): 1 when the player cannot be picked as the ball chaser.
        // Players whose info+0x2C is 0 are restricted; so are those 0xA1B4A0 (IsActionRestricted) flags and those
        // whose action class (+0x16) is in kRestrictedClasses. Classes 157/130/163/253 are free. Class 5 looks at
        // the animation (+0x18) and the ball's owner byte; class 48 at 0x591C09 and 0xB29B50; class 24 at the
        // opposing side's actor and the motion at info+0x30 (706/36/709); 27 is free; every other class is
        // restricted when it is 131 or higher.
        Result isChaseRestricted(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const auto leave = [&](uint32_t value) {
                r.s32(v0, value);
                return frame.restoreAndReturn(0xA1BE20);
            };
            r.s32(v0, g.read<uint32_t>(r.u32(a0) + 4));
            r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x2C));
            r.u64(s0, r(a0));
            const uint32_t player = r.u32(s0);
            if (!r(v0))
                return leave(1);
            PES6_CALL(0xA1B4A0, 0xA1B9B4);
            if (r(v0))
                return leave(1);

            r.s32(a1, g.read<uint8_t>(player + 0x16));
            const uint32_t actionClass = r.u32(a1);
            for (const ClassTest &t : kRejectedClasses)
            {
                r.s32(t.reg, t.value);
                if (actionClass == t.value)
                    return leave(0);
            }
            for (const ClassTest &t : kRestrictedClasses)
            {
                r.s32(t.reg, t.value);
                if (actionClass == t.value)
                    return leave(1);
            }
            r.s32(a2, 5);

            if (actionClass == 5)
            {
                // the animation id decides (0xA1BD70)
                r.s32(a1, g.read<uint16_t>(player + 0x18));
                const uint32_t animation = r.u32(a1);
                if (animation == r.u32(v0) || animation == r.u32(a0))
                    return leave(0);
                r.s32(v0, 129);
                if (animation == 129)
                    return leave(0);
                r.s32(v0, 128);
                if (animation == 128)
                    return leave(0);
                r.s32(v1, 1);
                if (animation == 1)
                    return leave(0);
                r.s32(v0, ballOf(g, r));
                r.s32(v0, g.read<uint16_t>(r.u32(v0) + 0xA4));
                if (r(v0) != r(v1))
                    return leave(1);
                r.s32(v0, 0x590000);
                r.s32(v1, g.read<uint8_t>(player));
                r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1E1A));
                if (r(v1) != r(v0))
                    return leave(1);
                return leave(0);
            }

            r.s32(v0, 48);
            if (actionClass == 48)
            {
                // 0xA1BD58: the byte 0x591C09 against 5 selects a 0xB29B50 test
                r.s32(v0, 0x590000);
                r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x1C09));
                if (r(v0) != r(a2))
                    return leave(1);
                PES6_CALL(0xB29B50, 0xA1BDF4);
                if (!r(v0))
                {
                    PES6_BACK(0xA1BDFC, 0xA1BD68);
                    return leave(1);
                }
                return leave(0);
            }

            r.s32(v0, 24);
            if (actionClass == 24)
            {
                // 0xA1BCC4: compare the player's side with the owner side of actor 0x591E19 % 23
                r.s32(v0, 0x590000);
                r.s32(a0, g.read<uint8_t>(r.u32(v0) + 0x1E19));
                if (r(a0) == r(v1))
                    r.s32(v0, 1);
                else
                {
                    r.s32(a1, g.read<uint8_t>(player + 0x13));
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
                    r.u64(a0, c->hi);
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v0, r.u32(v0) - 6736);
                    r.s32(v1, r.u32(v1) << 6);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, g.read<uint8_t>(r.u32(v0) + 0x13)); // actors[a0].side
                    if (r(a1) != r(v0))
                        r.s32(v0, 1);
                    else
                        r.u64(v0, 0);
                }
                if (!r(v0))
                    return leave(0);
                r.s32(v1, g.read<uint32_t>(player + 4));
                r.s32(v0, 706);
                r.s32(v1, g.read<uint16_t>(r.u32(v1) + 0x30));
                if (r(v1) == r(v0))
                    return leave(0);
                r.s32(v0, 36);
                if (r(v1) == r(v0))
                    return leave(0);
                r.s32(v0, 709);
                if (r(v1) == r(v0))
                    return leave(0);
                return leave(1);
            }

            r.s32(v0, 27);
            if (actionClass == 27)
                return leave(0);
            // every other class: restricted from 131 up
            r.s32(v0, r.s(a1) < 131);
            r.u64(v0, r(v0) ^ 1);
            r.s32(v0, r.u32(v0) & 0xFF);
            return frame.restoreAndReturn(0xA1BE20);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addM8Rewrites()
    {
        auto m8 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m8", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m8("Pes6Player_StartBallApproach", 0xA513C0, startBallApproach, 1u << v0);
        m8("Pes6Player_ResolveMoveRequest", 0x9AC830, resolveMoveRequest, 1u << v0);
        m8("Pes6Focus_UpdateTarget", 0xB863E0, updateFocusTarget);
        m8("Pes6Player_TestKeeperIntervention", 0xC1EFF0, testKeeperIntervention, 1u << v0);
        m8("Pes6Player_CanReachBallInTime", 0xA19D40, canReachBallInTime, 1u << v0);
        m8("Pes6Player_IsChaseRestricted", 0xA1B990, isChaseRestricted, 1u << v0);
    }
}
