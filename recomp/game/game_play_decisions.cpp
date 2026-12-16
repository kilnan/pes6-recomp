// Player decisions, motion sampling and restart dispatch. Each live EE frame
// is left in place on a scheduler exit, including the saved upper halves.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdlib>

namespace pes6::rewrite
{
    namespace
    {
        enum { at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7,
               s0, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, sp, fp, ra };
        using game::MatchPlayer;

        struct State
        {
            Guest &g;
            void word(int r, uint32_t n) const { SET_GPR_S32(g.ctx(), r, int32_t(n)); }
            void move(int r, uint64_t n) const { SET_GPR_U64(g.ctx(), r, n); }
            void copy(int r, int from) const { move(r, g.reg64(from)); }
            bool condition(bool yes) const
            {
                auto &flags = g.ctx()->fcr31;
                flags = yes ? flags | 0x800000u : flags & ~0x800000u;
                return yes;
            }
            void product(int32_t x, int32_t y) const
            {
                const int64_t n = int64_t(x) * y;
                g.ctx()->lo = int32_t(n);
                g.ctx()->hi = int32_t(n >> 32);
            }

            // Stack layout, low to high: local bytes, s0..s7, optional fp, ra.
            int saved = 0;
            uint32_t locals = 0;
            uint32_t tail = 0; // local vector buffers above ra
            int floats = 0; // f20 upward, saved below the vector registers
            uint32_t floatBase = 0;
            uint32_t size() const { return locals + 16 * (saved + 1); }
            bool enter() const
            {
                const auto base = g.sp() - size() - tail;
                if ((base & 15) || !Guest::isPlainRam(base, size() + tail)) return false;
                word(sp, base);
                for (int i = 0; i < floats; ++i)
                    g.write(base + floatBase + 4 * i, g.fpr(20 + i));
                g.write64(base + size() - 16, g.reg64(ra));
                for (int i = 0; i < saved; ++i)
                    g.write128(base + locals + 16 * i, g.reg128(i == 8 ? fp : s0 + i));
                return true;
            }
            Result finish(uint32_t jr) const
            {
                const auto base = g.sp();
                for (int i = 0; i < floats; ++i)
                    g.ctx()->f[20 + i] = g.read<float>(base + floatBase + 4 * i);
                move(ra, g.read<uint64_t>(base + size() - 16));
                for (int i = 0; i < saved; ++i)
                    SET_GPR_VEC(g.ctx(), (i == 8 ? fp : s0 + i), g.read<__m128i>(base + locals + 16 * i));
                word(sp, base + size() + tail);
                return leaf(jr);
            }
            Result leaf(uint32_t jr) const
            {
                g.ctx()->branch_pc = jr;
                g.ctx()->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // BE9C30. Second-level restart states. A request to change state
        // normally takes effect on the next tick. Setup runs straight through.
        Result updateRestart(Guest &g)
        {
            State r{g};
            if (!r.enter()) return Result::Declined;
            const auto next = [&](int state, uint32_t site) {
                r.word(a0, 2);
                r.word(a1, state);
                return g.call(0x9E1D30, site);
            };
            r.word(a0, 2);
            PES6_CALL(0x9E1C90, 0xBE9C38);
            const auto stage = g.reg(v0) & 255;
            r.word(v1, stage);
            r.word(v0, stage);
            switch (stage)
            {
            default:
            case 0:
            case 1:
                r.word(a0, 2);
                r.word(v0, 1);
                if (stage != 1)
                {
                    if (stage && !next(0, 0xBE9CE0)) return Result::Resumed;
                    r.word(v1, 5);
                    r.word(v0, g.read<uint8_t>(0x591F24));
                    if (g.reg(v0) == 5)
                    {
                        r.word(v1, 1);
                        r.word(v0, 0x590000);
                        g.write<uint8_t>(0x591F24, 1);
                        PES6_BACK(0xBE9CFC);
                    }
                    if (!next(1, 0xBE9D00)) return Result::Resumed;
                }
                r.word(v0, g.read<uint8_t>(0xCBCC6A));
                if (g.reg(v0))
                {
                    PES6_CALL(0xB793D0, 0xBE9D18);
                    r.word(a0, 2);
                    PES6_CALL(0xB7B920, 0xBE9D20);
                    PES6_CALL(0xB7B8B0, 0xBE9D28);
                    r.word(a0, 255);
                    PES6_CALL(0xB7B8C0, 0xBE9D30);
                    r.word(v0, 0x590000);
                    r.word(a0, g.read<uint8_t>(0x5926FF));
                    PES6_CALL(0xB78FC0, 0xBE9D3C);
                }
                r.word(a0, 0);
                PES6_CALL(0xB78E60, 0xBE9D44);
                if (!next(2, 0xBE9D50)) return Result::Resumed;
                break;
            case 2:
                r.word(a0, 2);
                r.word(v0, 7);
                PES6_CALL(0xBEA9D0, 0xBE9D60);
                if (!next(9, 0xBE9D6C)) return Result::Resumed;
                break;
            case 7: // initialise the presentation
                PES6_CALL(0x288350, 0xBE9D7C);
                PES6_CALL(0x2CA1B0, 0xBE9D84);
                PES6_CALL(0x93FDF0, 0xBE9D8C);
                if (!next(8, 0xBE9D98)) return Result::Resumed;
                break;
            case 8:
                PES6_CALL(0x93FD30, 0xBE9DA8);
                if (!g.reg64(v0) && !next(14, 0xBE9DBC)) return Result::Resumed;
                break;
            case 9:
                r.word(a0, 0);
                PES6_CALL(0xB78E60, 0xBE9DCC);
                PES6_CALL(0xBEA8B0, 0xBE9DD4);
                break;
            case 10: // restart ready, with or without a presentation
                PES6_CALL(0xB79600, 0xBE9DE4);
                if (!g.reg64(v0)) break;
                r.word(v0, g.read<uint8_t>(0x5926FF));
                if (!g.reg(v0))
                {
                    if (!next(7, 0xBE9EB0)) return Result::Resumed;
                    PES6_BACK(0xBE9E94);
                    break;
                }
                PES6_CALL(0xBE86B0, 0xBE9E04);
                if (g.reg64(v0) && !next(19, 0xBE9E18)) return Result::Resumed;
                break;
            case 11:
                PES6_CALL(0xBEA660, 0xBE9E28);
                if (g.reg64(v0) && !next(14, 0xBE9E3C)) return Result::Resumed;
                break;
            case 14: PES6_CALL(0xBEA1D0, 0xBE9E4C); break;
            case 15: PES6_CALL(0xBE9F30, 0xBE9E5C); break;
            case 16: PES6_CALL(0xBEA2E0, 0xBE9E6C); break;
            case 18: PES6_CALL(0xBF06F0, 0xBE9E7C); break;
            case 19: PES6_CALL(0xBEA590, 0xBE9E8C); break;
            }
            return r.finish(0xBE9EC4);
        }

        // 131B90. Blend the linked lists of local poses. If neither source
        // has a translation track, keep the first translation on tagged nodes.
        Result blendLocalPoses(Guest &g)
        {
            State r{g, 4, 16, 0, 2};
            if (!r.enter()) return Result::Declined;
            auto f = g.ctx()->f;
            r.copy(s3, a2);
            r.copy(s1, a0);
            r.copy(s0, a1);
            const auto dest = g.reg(s1);
            f[21] = f[12];
            const int flags = g.read<int8_t>(dest + 29);
            if (g.read<int8_t>(dest + 31))
                r.word(v0, flags | 0x40);
            else
            {
                r.word(v1, flags);
                r.word(v0, flags & ~0x40);
            }
            g.write<uint8_t>(dest + 29, g.reg(v0));
            r.copy(a0, s0);
            PES6_CALL(0x131D40, 0x131BE8);
            r.copy(a0, s3);
            PES6_CALL(0x131D40, 0x131BF0);
            r.copy(a0, s0);
            PES6_CALL(0x131F10, 0x131BF8);
            r.copy(a0, s3);
            PES6_CALL(0x131F10, 0x131C00);
            r.word(v1, g.read<int8_t>(dest + 29));
            r.word(v0, (g.reg(v1) & ~63u) | 1);
            g.write<uint8_t>(dest + 29, g.reg(v0));
            r.word(s2, g.read<uint32_t>(dest));
            r.word(a0, g.read<uint32_t>(g.reg(s0) + 4));
            r.word(s1, g.read<uint32_t>(g.reg(s0)));
            r.word(s0, g.read<uint32_t>(g.reg(s3)));
            PES6_CALL(0x1314B0, 0x131C28);
            if (!g.reg64(v0))
            {
                r.word(a0, g.read<uint32_t>(g.reg(s3) + 4));
                PES6_CALL(0x1314B0, 0x131C90);
                if (g.reg64(v0)) PES6_BACK(0x131C38);
            }
            const bool selective = !g.reg64(v0);
            if (g.reg64(s2))
            {
                r.word(v0, 0x3F800000);
                f[0] = 1.0f;
                f[20] = ps2::sub(f[0], f[21]);
                auto sources = [&](uint32_t field, float fraction) {
                    r.word(a0, g.reg(s2) + field);
                    r.word(a1, g.reg(s1) + field);
                    r.word(a2, g.reg(s0) + field);
                    f[12] = fraction;
                };
                for (;;)
                {
                    sources(80, f[21]);
                    PES6_CALL(0x12B770, selective ? 0x131CC4 : 0x131C5C);
                    if (selective) r.word(v1, g.read<uint32_t>(g.reg(s2) + 264));
                    if (selective && g.reg64(v1))
                    {
                        const auto translation = g.read<__m128i>(g.reg(s1) + 64);
                        SET_GPR_VEC(g.ctx(), v1, translation);
                        g.write128(g.reg(s2) + 64, translation);
                    }
                    else
                    {
                        sources(64, f[20]);
                        PES6_CALL(0x103D80, selective ? 0x131D00 : 0x131C70);
                        if (selective) PES6_BACK(0x131CE0);
                    }
                    for (int node : {s2, s0, s1})
                        r.word(node, g.read<uint32_t>(g.reg(node) + 260));
                    if (!g.reg64(s2)) break;
                    PES6_BACK(selective ? 0x131CB8 : 0x131C50);
                }
            }
            if (selective) PES6_BACK(0x131C88);
            return r.finish(0x131D2C);
        }

        // A replay sample holds an 11-bit motion id, time, optional mirror
        // and a signed yaw. Clip setup and yaw keep separate EE call sites.
        struct SamplePose
        {
            Guest &g;
            State r{g};
            float *f = g.ctx()->f;

            bool evaluate(int dest, uint32_t sample, uint32_t bindSite, uint32_t evaluateSite)
            {
                g.write<uint8_t>(g.reg(dest) + 31, 0);
                const auto motion = g.read<uint16_t>(sample + 16) & 0x7FF;
                f[12] = g.read<float>(sample + 24);
                r.word(v1, 4 * motion);
                r.word(v0, g.read<uint32_t>(g.reg(gp) - 32420) + g.reg(v1));
                r.word(a1, g.read<uint32_t>(g.reg(v0) + 6028));
                r.copy(a0, dest);
                if (!g.call(0x1AFD80, bindSite)) return false;
                r.copy(a0, dest);
                r.word(a1, 0);
                if (!g.call(0x1314F0, evaluateSite)) return false;
                r.word(v0, (g.read<uint8_t>(sample + 15) >> 2) & 1);
                return true;
            }

            bool rotate(int dest, uint32_t sample, int scratch, uint32_t mirrorSite,
                        uint32_t yawSite, uint32_t applySite, bool chain)
            {
                if (g.reg(v0))
                {
                    r.copy(a0, dest);
                    if (!g.call(0x132280, mirrorSite)) return false;
                }
                constexpr uint32_t turnScale = 0xB8C90FDB; // -2*pi / 65536
                r.word(v1, g.read<int16_t>(sample + 20));
                r.word(v0, turnScale);
                r.word(a0, g.sp() + scratch);
                r.word(a1, 0x375B30);
                f[chain ? 0 : 1] = std::bit_cast<float>(turnScale);
                f[chain ? 1 : 0] = float(int32_t(g.reg(v1)));
                f[12] = ps2::mul(f[chain ? 0 : 1], f[chain ? 1 : 0]);
                if (!g.call(0x1040A0, yawSite)) return false;
                r.copy(a0, dest);
                r.word(a1, g.sp() + scratch);
                return g.call(0x132110, applySite);
            }
        };

        // 940600. Reconstruct the pose from the start of the linked
        // transition, accumulate intervening key samples, then blend forward.
        Result replayTransition(Guest &g)
        {
            State r{g, 7, 16, 192, 1};
            if (!r.enter()) return Result::Declined;
            SamplePose pose{g};
            auto f = g.ctx()->f;
            r.copy(s4, a1); // accumulated pose
            r.copy(s3, a2); // next sample
            r.copy(s0, a0);
            PES6_CALL(0x9B42E0, 0x940630);
            r.copy(s5, v0);
            r.word(s6, g.reg(s0) & 255);
            r.copy(s2, s5);
            r.word(s0, 36 * g.reg(s6));
            for (;;)
            {
                r.word(v1, g.read<uint32_t>(g.reg(s2) + 4));
                r.word(v0, (g.read<uint8_t>(g.reg(v1) + g.reg(s0) + 15) >> 3) & 1);
                if (!g.reg(v0)) break;
                r.word(v0, g.read<uint32_t>(g.reg(s2)));
                if (g.reg64(s2) == g.reg64(v0)) break;
                r.copy(s2, v0);
                PES6_BACK(0x940650);
            }
            r.word(s1, g.reg(v1) + g.reg(s0));
            if (!pose.evaluate(s4, g.reg(s1), 0x940928, 0x940934)) return Result::Resumed;
            PES6_BACK(g.reg(v0) ? 0x940680 : 0x940688);
            if (!pose.rotate(s4, g.reg(s1), 272, 0x940680, 0x9406B0, 0x9406BC, true))
                return Result::Resumed;

            auto weight = [&](int dst, int value) {
                f[1] = float(value);
                f[0] = 256.0f;
                f[dst] = g.fdiv(f[1], f[0]);
            };
            bool first = true;
            while (g.reg64(s2) != g.reg64(s5))
            {
                if (!first) PES6_BACK(0x9406CC);
                first = false;
                r.word(s2, g.read<uint32_t>(g.reg(s2) + 8));
                r.word(v0, g.read<uint32_t>(g.reg(s2) + 4));
                r.word(s1, g.reg(v0) + g.reg(s0));
                r.word(v0, g.read<uint8_t>(g.reg(s1) + 15) & 3);
                const bool key = g.reg(v0) != 0;
                if (!key)
                {
                    const auto next = g.read<uint32_t>(g.reg(s2) + 8);
                    const auto record = g.read<uint32_t>(next + 4) + g.reg(s0);
                    r.word(v0, g.read<uint8_t>(record + 15) & 3);
                    if (!g.reg(v0) && g.reg64(s2) != g.reg64(s5))
                    {
                        PES6_BACK(0x9407D8);
                        continue;
                    }
                }
                r.word(v0, 0x43800000);
                weight(20, g.read<uint8_t>(g.reg(s1) + 6));
                if (!key) PES6_BACK(0x940730);
                if (!pose.evaluate(s3, g.reg(s1), 0x940750, 0x94075C) ||
                    !pose.rotate(s3, g.reg(s1), 208, 0x940778, 0x9407A8, 0x9407B4, true))
                    return Result::Resumed;
                f[12] = f[20];
                r.copy(a0, s4);
                r.copy(a1, s4);
                r.copy(a2, s3);
                g.write<uint8_t>(g.reg(s4) + 31, 0);
                PES6_CALL(0x131B90, 0x9407CC);
            }

            const auto future = g.read<uint32_t>(g.reg(s5) + 8);
            r.word(v0, g.read<uint32_t>(future + 4));
            r.word(s1, g.reg(v0) + g.reg(s0));
            if (!pose.evaluate(s3, g.reg(s1), 0x940A04, 0x940A10)) return Result::Resumed;
            PES6_BACK(g.reg(v0) ? 0x9407E8 : 0x9407F0);
            if (!pose.rotate(s3, g.reg(s1), 144, 0x9407E8, 0x940818, 0x940824, true))
                return Result::Resumed;
            r.word(v1, g.read<uint32_t>(g.reg(s5) + 8));
            r.word(a2, g.read<uint32_t>(g.reg(v1) + 4));
            r.word(a1, g.reg(a2) + g.reg(s0));
            r.word(a0, g.read<uint8_t>(g.reg(a1) + 15));
            r.word(v1, (g.reg(a0) >> 3) & 1);
            if (g.reg(v1))
            {
                const int amount = g.read<uint8_t>(g.reg(a1) + 6);
                if (g.reg(a0) & 3)
                {
                    r.word(v0, 0x43800000);
                    weight(12, amount);
                }
                else
                {
                    const auto now = g.read<uint32_t>(g.reg(s5) + 4) + g.reg(s0);
                    r.word(v1, amount);
                    r.word(v0, amount - g.read<uint8_t>(now + 6));
                    weight(12, int32_t(g.reg(v0)));
                }
                r.copy(a1, s4);
                r.copy(a0, s3);
                r.copy(a2, s3);
                g.write<uint8_t>(g.reg(s3) + 31, 0);
                PES6_CALL(0x131B90, 0x9408F4);
            }
            return r.finish(0x940A58);
        }

        // Project a reference point onto the two foot bones in PS2 order.
        // The last multiply-add writes vf8 but leaves ACC at the third term.
        void alignFeet(Guest &g, const State &r, uint32_t root)
        {
            auto *ctx = g.ctx();
            auto vf = ctx->vu0_vf;
            for (int foot = 0; foot < 2; ++foot)
            {
                const auto point = g.read<std::array<float, 4>>(0xC9A300);
                const auto matrix = (root & ~15u) + 3264 + 272 * foot;
                for (int axis = 0; axis < 4; ++axis)
                    vf[4 + axis] = g.read<__m128>(matrix + 16 * axis);
                auto term = [&](int axis) { return PS2_VMUL(vf[4 + axis], _mm_set1_ps(point[axis])); };
                ctx->vu0_acc = PS2_VADD(PS2_VADD(term(0), term(1)), term(2));
                vf[8] = PS2_VADD(ctx->vu0_acc, term(3));
                g.write128(0xCB5280 + 16 * foot, _mm_castps_si128(vf[8]));
            }
            auto f = ctx->f;
            r.word(v0, 0xCB0000);
            r.word(v1, 0xCB0000);
            f[2] = g.read<float>(0xCB5284);
            f[3] = g.read<float>(0xCB5294);
            const float height = r.condition(FPU_C_OLE_S(f[2], f[3])) ? f[3] : f[2];
            f[0] = 0;
            if (!r.condition(FPU_C_OLE_S(height, f[0])))
            {
                r.word(v0, 0x40000000);
                f[1] = g.read<float>(root + 68);
                f[0] = ps2::sub(f[1], g.fdiv(height, 2.0f));
                g.write(root + 68, f[0]);
            }
        }

        // 93FE50. Choose linked or independent samples, handle skipped
        // samples and mirror flags, then blend and correct the root height.
        Result interpolatePlayer(Guest &g)
        {
            State r{g, 6, 16, 128, 2};
            if (!r.enter()) return Result::Declined;
            auto f = g.ctx()->f;
            r.copy(s4, a0);
            const auto player = g.reg(s4);
            auto model = [&] { return g.read<uint32_t>(g.read<uint32_t>(player + 4)); };
            const auto binding = g.read<uint32_t>(model() + 16);
            r.word(a1, g.read<int8_t>(player));
            r.word(a2, g.read<uint32_t>(binding + 12));
            r.word(v0, g.read<uint32_t>(binding + 16));
            r.word(v1, g.reg(a2) + 8 * g.read<int8_t>(binding + 9));
            r.word(s3, g.read<uint32_t>(g.reg(v1) + 4));
            r.word(s2, g.read<uint32_t>(g.reg(v0) + 4));
            r.word(s1, g.read<uint32_t>(g.reg(v0) + 12));
            r.word(a0, 0);
            PES6_CALL(0x9B41B0, 0x93FEAC);
            r.copy(s5, v0);
            r.word(a1, g.read<int8_t>(player));
            r.word(a0, 1);
            PES6_CALL(0x9B41B0, 0x93FEBC);
            r.copy(s0, v0);
            PES6_CALL(0x9B4310, 0x93FEC4);
            f[21] = f[0];
            const auto current = g.read<uint8_t>(g.reg(s5) + 15);
            const auto next = g.read<uint8_t>(g.reg(s0) + 15);
            const int nowWeight = g.read<uint8_t>(g.reg(s5) + 6);
            const int nextWeight = g.read<uint8_t>(g.reg(s0) + 6);
            r.word(v1, (current >> 3) & 1);
            if ((current & next & 8) && !(current & 16))
            {
                r.word(v0, nowWeight);
                f[1] = ps2::add(float(nowWeight), float(nextWeight));
                f[0] = g.fdiv(float(nextWeight), f[1]);
            }
            else if ((current & 8) && !(next & 8))
            {
                r.word(v1, 0x437F0000);
                f[2] = float(nowWeight);
                f[1] = g.fdiv(f[2], 255.0f);
                f[0] = ps2::mul(ps2::sub(1.0f, f[1]), f[21]);
            }
            else if (next & 8)
            {
                f[1] = float(nextWeight);
                f[0] = ps2::mul(g.fdiv(f[1], 255.0f), f[21]);
            }
            else f[0] = 1.0f;

            f[20] = 1.0f;
            r.word(v0, 0x3F800000);
            r.word(a0, g.read<uint8_t>(player));
            if (r.condition(FPU_C_OLT_S(f[0], f[20])))
            {
                r.copy(a1, s2);
                r.copy(a2, s1);
                PES6_CALL(0x940600, 0x9400E4);
            }
            else
            {
                PES6_CALL(0x940A60, 0x9400F4);
                const auto mode = g.reg(v0) & 255;
                r.word(v1, mode);
                r.word(v0, 2);
                int start = 0, end = 1;
                uint32_t first = 0x940228, second = 0x940238;
                if (mode == 2 || mode == 4)
                {
                    if (mode == 2) { first = 0x940150; second = 0x940160; }
                    else { first = 0x9401C8; second = 0x9401D8; end = 2; }
                    r.word(v0, 0x40000000);
                    f[0] = 2.0f;
                    f[21] = g.fdiv(f[21], f[0]);
                }
                else if (mode == 3 || mode == 5)
                {
                    if (mode == 3) { first = 0x940190; second = 0x9401A0; }
                    else { first = 0x940208; second = 0x940218; }
                    start = -1;
                    r.word(v1, 0x40000000);
                    r.word(v0, 0x3F000000);
                    f[0] = .5f;
                    f[1] = g.fdiv(f[21], 2.0f);
                    f[21] = ps2::add(f[1], f[0]);
                }
                r.word(a1, g.read<int8_t>(player));
                r.word(a0, start);
                PES6_CALL(0x9B41B0, first);
                r.copy(s0, v0);
                r.word(a1, g.read<int8_t>(player));
                r.word(a0, end);
                PES6_CALL(0x9B41B0, second);
                r.copy(s5, v0);
                SamplePose pose{g};
                if (!pose.evaluate(s2, g.reg(s0), 0x940264, 0x940270) ||
                    !pose.rotate(s2, g.reg(s0), 192, 0x94028C, 0x9402BC, 0x9402C8, false) ||
                    !pose.evaluate(s1, g.reg(s5), 0x9402F0, 0x9402FC) ||
                    !pose.rotate(s1, g.reg(s5), 128, 0x940318, 0x940348, 0x940354, false))
                    return Result::Resumed;
            }
            r.word(v0, g.read<uint8_t>(model() + 5));
            const bool flagged = g.reg(v0) != 0;
            if (!flagged) r.word(v0, g.read<uint32_t>(g.reg(s3) + 4));
            const bool retain = !flagged && g.reg64(v0);
            r.copy(a2, s1);
            r.copy(a0, s2);
            r.copy(a1, s2);
            f[12] = f[21];
            g.write<uint8_t>(g.reg(s2) + 31, 0);
            PES6_CALL(0x131B90, retain ? 0x9404B0 : 0x94038C);
            r.word(s0, g.read<uint32_t>(g.reg(s2)));
            r.copy(a0, s2);
            PES6_CALL(0x132500, retain ? 0x9404BC : 0x940398);
            alignFeet(g, r, g.reg(s0));
            if (retain) r.word(v0, 0x3ECCCCCD);
            f[12] = retain ? .4f : f[20];
            r.copy(a0, s3);
            r.copy(a1, retain ? s3 : s2);
            r.copy(a2, s2);
            g.write<uint8_t>(g.reg(s3) + 31, 0);
            PES6_CALL(0x131B90, retain ? 0x9405C0 : 0x940494);
            return r.finish(0x9405EC);
        }

        // Shared player inputs. Squad slot and team are independent of side.
        struct Contest : State
        {
            uint32_t player = g.reg(a0);
            float *f = g.ctx()->f;
            uint32_t byte(uint32_t offset) const { return g.read<uint8_t>(player + offset); }
            uint32_t angle(uint32_t offset) const { return g.read<uint16_t>(player + offset); }
            uint32_t value(uint32_t offset) const { return g.read<uint32_t>(player + offset); }
            uint32_t id() const { return byte(offsetof(MatchPlayer, id)); }
            uint32_t formationRole() const { return byte(offsetof(MatchPlayer, formationRole)); }
            uint32_t squadSlot() const { return byte(offsetof(MatchPlayer, slot)); }
            uint32_t team() const { return byte(offsetof(MatchPlayer, team)); }
            uint32_t side() const { return byte(offsetof(MatchPlayer, side)); }
            uint32_t actionClass() const { return byte(offsetof(MatchPlayer, actionClass)); }
            uint32_t controlState() const { return byte(offsetof(MatchPlayer, controlState)); }
            uint32_t info() const { return value(offsetof(MatchPlayer, info)); }
            uint32_t speed() const { return value(offsetof(MatchPlayer, speed)); }
            uint32_t heading() const { return angle(offsetof(MatchPlayer, heading)); }
            uint32_t moveDir() const { return angle(offsetof(MatchPlayer, moveDir)); }
            uint32_t ballBearing() const { return angle(0x10C); }
            uint32_t ballDistanceSquared() const { return value(0x110); }
            uint32_t ballDistance() const { return value(0x114); }
            uint32_t decisionFlags() const { return value(0x238); }
            uint32_t ball() const { return g.read<uint32_t>(g.reg(gp) - 32252); }
            uint32_t owner() const { return g.read<uint8_t>(0x591E4C); }
            uint32_t rivalIndex() const { return (side() ^ 1) * 2; }
            uint32_t rival() const { return g.read<uint8_t>(0x591E4F + rivalIndex()); }
            uint32_t slot(uint32_t id) const
            {
                if (id == 255) return 1;
                g.ctx()->lo = id / 23;
                g.ctx()->hi = id % 23;
                return id % 23;
            }
            uint32_t record(uint32_t id) const { return 0x58E5B0 + 576 * slot(id); }
            void truncate(int dest, int source, float x)
            {
                const auto n = ps2::truncToInt(x);
                f[source] = std::bit_cast<float>(int32_t(n));
                word(dest, n);
            }
            bool rating(uint32_t field, int threshold, uint32_t site, bool extraArg = false)
            {
                const auto squad = team();
                const auto base = 0x592980 + 26880 * squad;
                word(v1, base);
                word(v0, g.read<uint8_t>(base + 840 * squadSlot() + field));
                if (extraArg) word(a3, squad);
                word(a2, extraArg ? 0x592980 : 105 * squad);
                word(a1, threshold);
                word(a0, g.reg(v0) & 127);
                return g.call(0x288670, site);
            }
            Result answer(uint32_t result, uint32_t jr)
            {
                word(v0, result);
                return finish(jr);
            }
        };

        // AEA150. Reject duplicate tackles, bad launch angles and balls out of
        // reach. The contact solver after the paired approach test stays in EE.
        Result slideTackle(Guest &g)
        {
            constexpr uint32_t difficultyTable = 0xCAB440;
            for (int i = 0; i < 6; ++i)
            {
                const auto target = g.read<uint32_t>(difficultyTable + i * 4);
                if (target != 0xAEA448 && target != 0xAEA458) return Result::Declined;
            }
            Contest p{{g, 9, 32, 160, 5}};
            if (!p.enter()) return Result::Declined;
            const auto reject = [&] { return p.answer(0, 0xAEBB58); };
            auto f = p.f;
            p.word(fp, 0);
            p.copy(s4, a0);
            PES6_CALL(0xAA00C0, 0xAEA194);
            p.word(v1, g.reg(v0) & 255);
            p.word(v0, 255);
            if (g.reg(v1) == 255) p.word(a0, 1);
            else
            {
                p.copy(a0, s4);
                PES6_CALL(0xAA00C0, 0xAEA1AC);
                const auto id = g.reg(v0) & 255;
                g.ctx()->lo = id / 23;
                g.ctx()->hi = id % 23;
                p.word(a0, id % 23);
            }
            p.word(v1, 576 * g.reg(a0));
            p.word(s0, 0x58E5B0 + g.reg(v1));
            const auto target = g.reg(s0);
            p.word(v0, p.value(344 + 4 * g.read<uint8_t>(target)));
            p.word(at, g.reg64(v0) <= 384 * 384);
            p.word(a1, g.read<uint16_t>(target + 268));
            if (g.reg(at))
            {
                p.word(a0, p.ballBearing());
                PES6_CALL(0x9B30B0, 0xAEA204);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 32);
                if (g.reg(at))
                {
                    p.word(v1, g.read<uint8_t>(target + 22));
                    p.word(v0, 13);
                    if (g.reg(v1) == 13) return reject();
                }
            }
            p.copy(a0, s4);
            PES6_CALL(0x997EB0, 0xAEA234);
            if (g.reg64(v0)) return reject();
            p.copy(a0, s4);
            PES6_CALL(0xA07A00, 0xAEA24C);
            if (g.reg64(v0))
            {
                p.word(a0, 50);
                PES6_CALL(0xBBB780, 0xAEA29C);
                if (g.reg64(v0)) return reject();
                PES6_BACK(0xAEA25C);
            }
            p.word(v1, p.actionClass());
            p.word(v0, 65);
            p.word(fp, g.reg(v1) == 65);
            p.word(a0, p.byte(92));
            p.word(a1, p.speed());
            p.word(v1, 12 * g.reg(a0));
            p.word(v0, 4352 - g.reg(v1));
            p.word(at, int64_t(g.reg64(a1)) < int64_t(g.reg64(v0)));
            if (g.reg(at)) return reject();
            p.word(a0, p.heading());
            p.word(a1, p.moveDir());
            PES6_CALL(0x9B30B0, 0xAEA2B4);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) <= 24);
            if (!g.reg(at)) return reject();

            if (!p.rating(107, 20, 0xAEA318)) return Result::Resumed;
            p.word(v0, g.reg(v0) & 255);
            g.write128(g.sp() + 256, g.reg128(v0));
            if (!p.rating(129, 40, 0xAEA370)) return Result::Resumed;
            p.word(a2, g.reg(v0) & 255);
            p.word(a1, p.team() * 15);
            p.word(a0, g.reg(a1) * 24);
            p.word(v1, g.read<uint8_t>(0x5A2182 + g.reg(a0)));
            auto chance = g.reg(a2);
            if (!g.reg(v1)) chance += 50;
            if (g.reg(v1) == 2) chance /= 2;
            if (!g.read<uint8_t>(0x591DCD)) chance /= 2;
            p.word(s2, std::min(chance, 99u));
            const auto level = g.read<uint8_t>(0x591BBC);
            p.word(at, level < 6);
            if (level < 6 && g.read<uint32_t>(difficultyTable + 4 * level) == 0xAEA448 && !g.reg(fp))
                return reject();
            p.word(v1, 576 * p.slot(p.rival()));
            p.word(v0, 0x58E5B0);
            p.word(s3, g.reg(v0) + g.reg(v1));
            p.copy(a0, s4);
            PES6_CALL(0xAB4270, 0xAEA4A4);
            f[12] = f[0];
            p.word(a0, 16);
            PES6_CALL(0x9F4DC0, 0xAEA4B0);
            p.word(v1, p.ball());
            p.copy(s5, v0);
            p.word(v0, 4 * g.reg(s5));
            g.write128(g.sp() + 240, g.reg128(v0));
            p.word(v0, g.reg(v0) + g.reg(v1));
            f[22] = g.read<float>(g.reg(v0) + 1148);
            f[20] = g.read<float>(g.reg(v0) + 2940);
            f[21] = g.read<float>(g.reg(v0) + 2044);
            const auto aim = [&](int actor, uint32_t site) {
                f[12] = f[22];
                f[13] = f[20];
                p.copy(a0, actor);
                return g.call(0x9B3480, site);
            };
            if (!aim(s4, 0xAEA4E0)) return Result::Resumed;
            p.word(s1, g.reg(v0) & 65535);
            if (!aim(s3, 0xAEA4F4)) return Result::Resumed;
            g.write<uint16_t>(g.sp() + 288, g.reg(v0));
            p.truncate(s6, 0, f[20]);
            p.truncate(s7, 0, f[22]);
            p.copy(a0, s4);
            p.copy(a1, s7);
            p.copy(a2, s6);
            PES6_CALL(0x9B33A0, 0xAEA518);
            p.copy(s0, v0);
            p.copy(a0, s3);
            p.copy(a1, s7);
            p.copy(a2, s6);
            PES6_CALL(0x9B33A0, 0xAEA52C);
            g.write128(g.sp() + 224, g.reg128(v0));
            p.word(v0, 0xC3200000);
            f[0] = -160.0f;
            if (p.condition(FPU_C_OLT_S(f[21], f[0]))) return reject();
            p.copy(a0, s4);
            PES6_CALL(0xA07A00, 0xAEA558);
            if (g.reg64(v0))
            {
                p.word(a1, g.read<uint16_t>(g.reg(s3) + 38));
                p.word(a0, p.heading());
                PES6_CALL(0x9B30B0, 0xAEA56C);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 96);
                if (g.reg(at)) return reject();
            }
            p.word(a0, p.id());
            p.word(a1, g.read<uint8_t>(g.reg(s3)));
            p.word(a2, g.sp() + 320);
            PES6_CALL(0xAE5920, 0xAEA594);
            if (!g.reg64(v0)) return reject();
            return g.continueInOriginal(0xAEA59C);
        }

        // AAE520. Compute the meeting heading and speed allowance, retain
        // travel direction in a close contest and test the approach before
        // the clip-specific handling in EE.
        Result steerToIntercept(Guest &g)
        {
            Contest p{{g, 9, 0, 80}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            p.copy(s5, a2);
            p.word(v0, g.reg(s5) & 255);
            p.copy(s3, a1);
            p.copy(s4, a0);
            p.word(v1, p.info());
            g.write128(g.sp() + 208, g.reg128(v0));
            p.word(v0, p.ball());
            f[12] = g.read<float>(g.reg(v0) + 5204);
            f[13] = g.read<float>(g.reg(v0) + 5212);
            p.truncate(s6, 0, g.read<float>(g.reg(v1) + 56));
            g.write<uint8_t>(g.sp() + 239, g.reg(a3));
            PES6_CALL(0x9B3480, 0xAAE57C);
            p.word(s2, g.reg(v0) & 65535);
            PES6_CALL(0xA07B40, 0xAAE584);
            p.word(s1, g.reg64(v0) ? p.ballBearing() : g.reg(s2));
            const auto mode = g.read<uint8_t>(g.sp() + 239);
            p.word(v1, mode);
            if (mode == 3)
            {
                p.word(v0, 3);
                p.copy(a0, s2);
                p.word(a1, p.angle(66));
                p.word(a2, 4096);
                PES6_CALL(0x9B32D0, 0xAAE5D0);
                p.word(s2, g.reg(v0) & 65535);
            }
            if (mode == 4)
            {
                p.word(v0, p.speed());
                p.word(v1, g.read<uint32_t>(p.ball() + 80));
                p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(v1)));
                if (g.reg(at))
                {
                    p.copy(a0, s1);
                    p.copy(a1, s2);
                    p.word(a2, 6144);
                    PES6_CALL(0x9B32D0, 0xAAE600);
                    p.word(s1, g.reg(v0) & 65535);
                }
            }

            // Close to the ball, avoid turning across the first opponent.
            // Class 16 yields the role to the second chaser.
            f[1] = g.read<float>(0x5926D8);
            f[0] = float(g.read<uint8_t>(0x5926E4));
            if (p.condition(FPU_C_OLE_S(f[1], f[0])) && p.id() != p.owner())
            {
                p.word(v0, p.owner());
                p.word(v1, p.id());
                p.word(a0, p.heading());
                p.word(a1, p.ballBearing());
                PES6_CALL(0x9B30B0, 0xAAE66C);
                if ((g.reg(v0) & 65535) >= 8)
                {
                    p.word(at, p.ballDistance() < 384);
                    if (g.reg(at))
                    {
                        const auto first = p.rival();
                        const bool missing = g.read<uint8_t>(0x591C09) == 5 && (!first || first > 22);
                        if (missing)
                        {
                            p.word(a0, 0);
                            p.word(v0, 0x57E40000);
                        }
                        else
                        {
                            p.word(a1, p.rivalIndex());
                            p.word(a0, p.record(first));
                            if (g.read<uint8_t>(g.reg(a0) + 22) == 16)
                                p.word(a0, p.record(g.read<uint8_t>(0x591E50 + g.reg(a1))));
                            p.word(v0, p.value(344 + 4 * g.read<uint8_t>(g.reg(a0))));
                        }
                        p.word(at, int64_t(g.reg64(v0)) < 65536);
                        if (g.reg(at)) p.word(s2, p.moveDir());
                    }
                }
            }

            p.word(v1, p.id());
            p.word(v0, p.owner());
            if (g.reg(v1) == g.reg(v0))
            {
                if (!p.rating(115, 40, 0xAAE824)) return Result::Resumed;
                p.word(v1, p.value(88));
                p.word(a0, 4 * (99 - g.reg(v0)));
                p.word(v0, g.reg(v1) - 64);
                p.word(fp, g.reg(v0) - g.reg(a0));
            }
            else p.word(fp, p.value(88));
            p.copy(a0, s4);
            PES6_CALL(0xA0C8D0, 0xAAE84C);
            const bool restricted = g.reg64(v0);
            p.word(at, int64_t(g.reg64(s3)) < (restricted ? 6400 : 6656));
            if (g.reg(at)) p.word(s5, 0);
            else if (!restricted)
            {
                p.word(v1, g.read<uint16_t>(p.info() + 48));
                p.word(v0, g.reg(v1) == 109 ? 109 : 106);
                if (g.reg(v1) == g.reg(v0)) p.word(s5, 0);
            }
            p.copy(a0, s3);
            p.copy(a1, fp);
            PES6_CALL(0xA13E50, 0xAAE8B4);

            g.write<uint16_t>(p.player + 50, g.reg(s2));
            p.copy(s3, v0);
            p.word(a0, p.heading());
            p.copy(a1, s2);
            PES6_CALL(0x9B30B0, 0xAAE8C8);
            p.word(s7, g.reg(v0) & 65535);
            p.word(v0, p.ball());
            p.truncate(a1, 1, g.read<float>(g.reg(v0) + 5204));
            p.truncate(a2, 0, g.read<float>(g.reg(v0) + 5212));
            p.copy(a0, s4);
            PES6_CALL(0x9B33A0, 0xAAE8F0);
            const auto d2 = g.reg(v0);
            if (int64_t(g.reg64(v0)) < 0)
            {
                p.word(v1, (d2 >> 1) | (d2 & 1));
                p.word(v0, d2 & 1);
                f[0] = std::bit_cast<float>(g.reg(v1));
                f[12] = ps2::add(float(g.reg(v1)), float(g.reg(v1)));
            }
            else
            {
                f[0] = std::bit_cast<float>(d2);
                f[12] = float(int32_t(d2));
            }
            p.word(a0, p.side()); // Rival-side index input, live across sqrt.
            PES6_CALL(0x1CD9E0, 0xAAE928);
            p.word(v0, p.ballDistance());
            g.write128(g.sp() + 192, g.reg128(v0));
            p.truncate(s0, 0, f[0]);
            p.word(a0, p.slot(p.rival()));
            p.word(v1, 576 * g.reg(a0));
            p.word(a0, g.reg(v1));
            p.word(v0, 0x58E5B0 + g.reg(a0));
            p.word(v1, p.formationRole());
            g.write128(g.sp() + 176, g.reg128(v0));
            if (!g.reg(v1)) p.word(v0, p.actionClass() < 128);
            if (g.reg(v1) || g.reg(v0))
            {
                // Decide whether to clear the fast-approach flag. An unowned
                // ball can also trigger a contest with the nearest opponent.
                p.word(v0, p.owner());
                bool won = false;
                if (!g.reg(v0))
                {
                    p.word(a3, 105 * p.team());
                    p.word(a2, 0x592980);
                    const auto stats = g.reg(a2) + 256 * g.reg(a3) + 840 * p.squadSlot();
                    const int reach = 148 + (g.read<uint8_t>(stats + 140) >> 2);
                    p.word(v0, p.ball());
                    p.word(a1, -432 * reach);
                    p.word(a0, 1);
                    p.product(int32_t(0xB30F6353), int32_t(g.reg(a1)));
                    p.word(v1, (int32_t(g.ctx()->hi + g.reg(a1)) >> 7) + 1);
                    f[0] = g.read<float>(g.reg(v0) + 2044);
                    f[1] = float(int32_t(g.reg(v1)));
                    if (!p.condition(FPU_C_OLT_S(f[0], f[1])))
                    {
                        p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                        p.copy(a0, s1);
                        PES6_CALL(0x9B30B0, 0xAAF78C);
                        p.word(v0, (g.reg(v0) & 65535) < 112);
                        if (!g.reg(v0))
                        {
                            p.word(a1, p.heading());
                            p.copy(a0, s1);
                            PES6_CALL(0x9B30B0, 0xAAF7A8);
                            p.word(v0, g.reg(v0) & 65535);
                            p.word(at, g.reg(v0) <= 32);
                            if (g.reg(at))
                            {
                                p.word(v1, g.read<uint32_t>(p.ball() + 80));
                                p.word(v0, 384 + int32_t(g.reg(v1)) / 64);
                                p.word(at, int64_t(g.reg64(s0)) < int64_t(g.reg64(v0)));
                                if (g.reg(at))
                                {
                                    const auto rival = g.read<uint32_t>(g.sp() + 176);
                                    p.word(v1, g.read<uint32_t>(rival + 276));
                                    SET_GPR_VEC(g.ctx(), v0, g.read<__m128i>(g.sp() + 192));
                                    p.word(v0, g.reg(v0) + 256);
                                    won = g.reg64(v0) < g.reg64(v1);
                                }
                            }
                        }
                    }
                }
                if (won) p.word(s5, 0);
                else
                {
                    p.word(at, int64_t(g.reg64(s0)) < 512);
                    if (g.reg(at))
                    {
                        p.word(v1, p.ball());
                        p.word(v0, g.read<uint32_t>(g.reg(v1) + 252 + 4 * g.read<uint8_t>(0x5926F0)));
                        p.word(at, int64_t(g.reg64(v0)) < 4096);
                        if (g.reg(at))
                        {
                            p.truncate(v0, 0, g.read<float>(g.reg(v1) + 48));
                            if (int64_t(g.reg64(v0)) <= 0) p.word(v0, 0u - g.reg(v0));
                            p.word(at, int64_t(g.reg64(v0)) <= 3008);
                            if (!g.reg(at))
                            {
                                p.word(a1, g.read<uint16_t>(g.reg(v1) + 88));
                                p.copy(a0, s1);
                                PES6_CALL(0x9B30B0, 0xAAF870);
                                p.word(v0, (g.reg(v0) & 65535) < 16);
                                if (!g.reg(v0)) p.word(s5, 0);
                            }
                        }
                    }
                }
                PES6_BACK(0xAAE9B4);
            }
            p.copy(a0, s4);
            p.copy(a1, s2);
            p.copy(a2, s3);
            PES6_CALL(0xAAC150, 0xAAE9BC);
            if (g.reg64(v0)) return p.finish(0xAAFFC0);
            return g.continueInOriginal(0xAAE9C4);
        }

        // A1DB30. Gate the reassignment once per player, classify the chaser
        // by side and role, and reject unsuitable phases and ball trajectories.
        // Changes to the other players after the intercept test stay in EE.
        Result reassignChasers(Guest &g)
        {
            Contest p{{g, 9, 48, 208, 5, 16}};
            if (!p.enter()) return Result::Declined;
            const auto keep = [&] { return p.answer(1, 0xA1FE78); };
            auto f = p.f;
            p.copy(s4, a0);
            constexpr uint32_t checked = 0x40000;
            p.word(v1, checked);
            p.word(a0, p.decisionFlags());
            if (g.reg(a0) & checked) return keep();
            p.word(v1, g.reg(a0) | checked);
            g.write(p.player + 568, g.reg(v1));
            p.word(a0, 1);
            p.word(v0, g.read<uint8_t>(0x5926FD));
            if (g.reg(v0) != 1)
            {
                PES6_CALL(0x9E1C90, 0xA1E2F4);
                p.word(v1, g.reg(v0) & 255);
                p.word(v0, g.reg(v1) != 5);
                PES6_BACK(0xA1DC20);
            }
            else
            {
                p.word(v0, g.read<uint8_t>(0xCBCC62));
                if (!g.reg(v0))
                {
                    p.word(v1, 5);
                    p.word(v0, g.read<uint8_t>(0x5926FE));
                    if (g.reg(v0) == 5)
                    {
                        const auto id = g.read<uint8_t>(0xCBD269);
                        p.word(a0, id == 255 ? 1 : p.slot(id));
                        p.word(v1, g.reg(a0) * 576);
                        p.word(v0, 0x58E5B0);
                        p.word(a1, 2);
                        p.word(a2, 0);
                        p.word(a0, g.reg(v0) + g.reg(v1));
                        PES6_CALL(0xBC2B50, 0xA1DC04);
                    }
                    else p.word(v0, 0);
                }
                else p.word(v0, 0);
            }
            // Both routes join at A1DC20. Zero keeps the current assignment.
            if (!g.reg64(v0)) return keep();
            p.word(v0, g.read<uint8_t>(0x591F14));
            if (g.reg(v0) && g.read<uint8_t>(p.ball() + 98)) return keep();

            // The previous touch can overrule the special control mode.
            auto previousSide = [&] {
                p.word(a1, g.read<uint8_t>(0x591E19));
                if (g.reg(a1) != 255)
                {
                    p.word(a0, p.side());
                    p.word(a2, p.side() != g.read<uint8_t>(p.record(g.reg(a1)) + 19));
                }
                p.word(v1, g.reg(a1) == 255 ? 255 : (g.reg(a1) % 23) * 576);
                p.word(v0, 1);
                return g.reg(a2) == 1;
            };
            p.word(v0, p.controlState());
            p.word(a2, 1);
            bool controlled = g.reg(v0) == 1;
            if (controlled)
            {
                p.word(v1, g.read<uint16_t>(p.ball() + 132));
                p.word(v0, 3);
                if (g.reg(v1) == 3) controlled = previousSide();
            }
            if (controlled) p.word(s5, 1);
            else
            {
                p.word(a0, p.id());
                PES6_CALL(0xAFBAB0, 0xA1DCD8);
                p.word(v1, g.reg(v0) & 255);
                p.word(v0, 255);
                if (g.reg(v1) != 255)
                {
                    p.word(a0, p.id());
                    PES6_CALL(0xAFBAB0, 0xA1DCF0);
                    const auto id = g.reg(v0) & 255;
                    g.ctx()->lo = id / 23;
                    g.ctx()->hi = id % 23;
                    p.word(a0, id % 23);
                }
                else p.word(a0, 1);
                p.word(v1, 576 * g.reg(a0));
                p.word(v0, 0x58E5B0);
                p.word(s1, g.reg(v0) + g.reg(v1));
                p.copy(a0, s4);
                PES6_CALL(0x998290, 0xA1DD2C);
                p.copy(s0, v0);
                p.copy(a0, s1);
                PES6_CALL(0x998290, 0xA1DD38);
                if (g.reg64(s0) == g.reg64(v0))
                {
                    p.copy(a0, s1);
                    PES6_CALL(0x9D8B80, 0xA1E324);
                    if (g.reg64(v0))
                    {
                        p.word(s5, 2);
                        PES6_BACK(0xA1DD4C);
                    }
                    else
                    {
                        PES6_BACK(0xA1DD48);
                        p.word(s5, 0);
                    }
                }
                else p.word(s5, 0);
            }

            // Test the side-relative prediction at 128 animation frames.
            p.word(a0, 128);
            PES6_CALL(0x2AE670, 0xA1DD4C);
            p.word(v1, g.read<int16_t>(p.player + 20));
            p.word(a1, 4 * g.reg(v0));
            p.word(a0, p.ball());
            p.word(v0, g.reg(a0) + g.reg(a1));
            f[0] = std::bit_cast<float>(0xC6506400u);
            f[2] = float(int32_t(g.reg(v1)));
            f[1] = ps2::mul(f[2], g.read<float>(g.reg(v0) + 1148));
            if (!p.condition(FPU_C_OLE_S(f[1], f[0])))
            {
                p.copy(a0, s4);
                PES6_CALL(0x997CC0, 0xA1DD8C);
                p.word(a2, 1);
                if (g.reg64(v0) == 1)
                {
                    if (p.controlState() != 1 && p.owner() && previousSide()) return keep();
                    p.word(s5, 1);
                }
            }
            p.word(v0, p.ball());
            p.word(a0, g.read<uint16_t>(g.reg(v0) + 132));
            const auto phase = g.reg(a0);
            p.word(v1, phase == 2 || phase == 6 ? phase : 3);
            bool checkAngle = phase == 2 || phase == 6;
            if (phase == 3)
            {
                p.word(a0, 255);
                p.word(v1, 0x590000);
                p.word(a1, g.read<uint8_t>(0x591E19));
                if (g.reg(a1) == 255)
                {
                    p.word(a0, 1);
                    PES6_BACK(0xA1DEC4);
                }
                else
                {
                    p.word(a2, p.side());
                    p.word(a1, p.slot(g.reg(a1)));
                    p.word(a0, g.reg(a2) != g.read<uint8_t>(0x58E5B0 + 576 * g.reg(a1) + 19));
                }
                p.word(v1, 1);
                checkAngle = !g.reg(a0);
                if (!checkAngle)
                {
                    p.word(v1, g.read<uint32_t>(0x591F38));
                    p.word(a0, 32767);
                    checkAngle = g.reg64(v1) != 32767;
                }
            }
            if (checkAngle)
            {
                p.word(a0, p.ballBearing());
                p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                PES6_CALL(0x9B30B0, 0xA1DEE8);
                p.word(v0, (g.reg(v0) & 65535) < 64);
                if (!g.reg(v0))
                {
                    p.word(v0, 0x590000);
                    p.word(v1, 255);
                    p.word(a0, g.read<uint8_t>(0x591E19));
                    if (g.reg(a0) == 255)
                    {
                        p.word(v0, 1);
                        PES6_BACK(0xA1DF64);
                    }
                    else
                    {
                        p.word(a1, p.side());
                        p.word(a0, p.slot(g.reg(a0)));
                        p.word(v1, 576 * g.reg(a0));
                        p.word(v0, g.reg(a1) != g.read<uint8_t>(0x58E5B0 + g.reg(v1) + 19));
                    }
                    if (!g.reg(v0)) return keep();
                }
            }
            p.copy(a0, s4);
            p.copy(a1, s4);
            PES6_CALL(0xA14EC0, 0xA1DF78);
            return g.continueInOriginal(0xA1DF80);
        }

        // A2C060. Select the rival, try a change to class 1 or 15 and
        // compare the heading and run-up. The later zone tests stay in EE.
        Result chaseTransition(Guest &g)
        {
            Contest p{{g, 9}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](int result) { return p.answer(result, 0xA2D760); };
            const auto release = [&] {
                g.write<uint8_t>(p.player + 22, 1);
                g.write<uint16_t>(p.player + 24, 0);
                return answer(1);
            };
            const auto approach = [&](uint32_t site) {
                p.copy(a0, s4);
                if (!g.call(0xAF6840, site)) return Result::Resumed;
                return answer(g.reg(v0) & 255);
            };
            p.copy(s4, a0);
            p.copy(s3, a1);
            if (!p.rating(107, 20, 0xA2C0DC, true)) return Result::Resumed;
            p.copy(s1, v0);
            if (!p.rating(129, 40, 0xA2C130)) return Result::Resumed;
            p.copy(s0, v0);
            p.word(s6, p.value(172));
            p.word(s5, 0);
            p.word(a1, 576 * p.slot(p.rival()));
            p.word(a0, 0x58E5B0);
            p.word(s2, g.reg(a0) + g.reg(a1));
            p.word(v1, p.actionClass());
            p.word(v0, 22);
            if (g.reg(v1) == 22)
            {
                p.word(v1, p.byte(74));
                p.word(v0, 1);
                if (g.reg(v1) == 1 && p.byte(70))
                {
                    p.word(v0, p.owner());
                    if (!g.reg(v0))
                    {
                        p.copy(a0, s4);
                        p.copy(a1, s2);
                        PES6_CALL(0xA14EC0, 0xA2C47C);
                        p.copy(a0, s4);
                        PES6_CALL(0xA1DB30, 0xA2C484);
                        p.word(v0, g.reg(v0) & 255);
                        if (!g.reg(v0)) return release();
                        p.word(s5, 1);
                        PES6_BACK(0xA2C1D0);
                    }
                    p.word(at, int64_t(g.reg64(s1)) < 51);
                    if (!g.reg(at)) return answer(0);
                }
            }

            p.word(v0, p.controlState());
            if (!g.reg(v0))
            {
                p.copy(a0, s4);
                PES6_CALL(0x997EB0, 0xA2C4AC);
                if (g.reg64(v0))
                {
                    p.copy(a0, s4);
                    p.word(a1, 20);
                    PES6_CALL(0xA02250, 0xA2C4C0);
                    if (g.reg64(v0)) return answer(1);
                    p.word(v1, p.value(176));
                    p.word(v0, g.reg(v1) & 0x40000);
                    if (g.reg(v0))
                    {
                        p.word(v1, 4);
                        g.write<uint8_t>(p.player + 22, 15);
                        g.write<uint16_t>(p.player + 24, 4);
                        return answer(1);
                    }
                }
                PES6_BACK(0xA2C1F0);
            }
            p.word(v0, p.owner());
            if (!g.reg(v0))
            {
                p.copy(a0, s4);
                p.copy(a1, s2);
                PES6_CALL(0xA14EC0, 0xA2C204);
                if (!g.reg64(s5))
                {
                    p.copy(a0, s4);
                    PES6_CALL(0xA1DB30, 0xA2C214);
                    p.word(v0, g.reg(v0) & 255);
                    if (!g.reg(v0)) return release();
                }
            }
            p.word(a0, p.heading());
            p.copy(a1, s3);
            PES6_CALL(0x9B30B0, 0xA2C23C);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) < 80);
            if (!g.reg(at)) return answer(0);
            p.word(v0, p.byte(70));
            if (g.reg(v0))
            {
                p.word(v0, p.controlState());
                if (g.reg(v0))
                {
                    p.word(v0, g.read<uint8_t>(0x591BBC));
                    p.word(at, g.reg(v0) < 3);
                    if (g.reg(at)) return answer(0);
                }
                return approach(0xA2C4FC);
            }

            // During a short run-up away from the touchline, the score
            // changes the minimum separation required to close the gap.
            p.word(a0, p.value(164));
            p.word(v0, g.read<uint8_t>(0x591BE4) * 20);
            p.word(at, int64_t(g.reg64(a0)) < int64_t(g.reg64(v0)));
            p.word(a1, g.reg(at));
            p.word(v1, p.ball());
            p.word(v0, g.read<uint32_t>(g.reg(v1) + 80));
            if (!g.reg(v0))
            {
                p.word(v0, p.ballDistance());
                p.word(at, g.reg64(v0) < 1024);
                if (g.reg(at)) p.word(a1, 0);
            }
            if (g.reg(a1))
            {
                auto f = p.f;
                const auto z = ps2::truncToInt(g.read<float>(g.reg(v1) + 24));
                f[1] = float(int32_t(z > 0 ? uint32_t(z) : 0u - uint32_t(z)));
                p.word(v0, 0x45B14000);
                f[0] = std::bit_cast<float>(0x45B14000u);
                if (p.condition(FPU_C_OLT_S(f[1], f[0])))
                {
                    p.word(a1, p.moveDir());
                    p.word(a0, g.read<uint16_t>(g.reg(s2) + 40));
                    PES6_CALL(0x9B30B0, 0xA2C320);
                    p.word(v0, (g.reg(v0) & 65535) < 16);
                    if (!g.reg(v0))
                    {
                        const auto score = g.read<uint32_t>(0xCB3300) + 8;
                        const auto team = p.team();
                        p.word(a1, score);
                        p.word(v1, g.read<int16_t>(score + 756 * team) + 2);
                        p.word(v0, g.read<int16_t>(score + 756 * (team ^ 1)));
                        p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(v1)));
                        bool test = true;
                        if (g.reg(at))
                        {
                            p.copy(a0, s2);
                            PES6_CALL(0xA9BA00, 0xA2C398);
                            p.word(at, int64_t(g.reg64(v0)) < 0x1900000);
                            test = g.reg(at);
                        }
                        if (test)
                        {
                            p.copy(a0, s2);
                            PES6_CALL(0xA9BA00, 0xA2C3B0);
                            p.word(at, int64_t(g.reg64(v0)) < 0x1000001);
                            if (!g.reg(at)) return approach(0xA2C3CC);
                        }
                    }
                }
            }
            p.word(a1, p.team() * 15);
            p.word(a0, g.reg(a1) * 24);
            p.word(v1, g.read<uint8_t>(0x5A2182 + g.reg(a0)));
            auto chance = g.reg(s0);
            if (!g.reg(v1)) chance += 50;
            if (g.reg(v1) == 2) chance = int32_t(chance) / 2;
            p.word(s2, std::min(chance & 255, 99u));
            p.word(v0, p.byte(98));
            if (g.reg(v0)) return answer(0);
            p.word(a0, p.id());
            p.word(s5, 0);
            PES6_CALL(0x98ED30, 0xA2C50C);
            return g.continueInOriginal(0xA2C514);
        }

        // Both reception paths try the same action before choosing a trap.
        bool tryFacingAction(Contest &p, int actor, uint32_t site)
        {
            auto &g = p.g;
            p.word(t0, 105 * p.team());
            p.word(v1, 0x592980 + 256 * g.reg(t0));
            p.word(v0, g.read<uint8_t>(g.reg(v1) + 840 * p.squadSlot() + 104) & 1);
            p.copy(a0, actor);
            p.copy(a1, v0);
            p.word(a2, p.heading());
            p.word(a3, 0);
            return g.call(0xA1FEA0, site);
        }

        // B00DF0. Reception eligibility, forced trap, obstruction and
        // height-dependent actions. The final choice of contact stays in EE.
        Result receiveBall(Guest &g)
        {
            Contest p{{g, 9, 32, 400, 2, 16}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](int result) { return p.answer(result, 0xB03AD0); };
            auto f = p.f;
            p.copy(s6, a2);
            p.copy(s4, a0);
            p.copy(s3, a1);
            p.word(v0, p.controlState());
            g.write(g.sp() + 588, g.reg(a3));
            if (!g.reg(v0))
            {
                PES6_CALL(0x997EB0, 0xB00E3C);
                if (!g.reg64(v0))
                {
                    p.word(a1, p.heading());
                    p.copy(a0, s4);
                    p.word(a2, 0x100000);
                    PES6_CALL(0xAA3740, 0xB00E54);
                    p.word(a0, g.reg(v0) & 65535);
                    PES6_CALL(0x99E430, 0xB00E5C);
                    p.word(v1, 0x590000);
                    g.write(0x591E7C, g.reg(v0));
                }
            }
            p.copy(a0, s4);
            PES6_CALL(0xA07850, 0xB00E6C);
            if (g.reg64(v0))
            {
                p.word(a1, p.ballBearing());
                p.copy(a0, s4);
                PES6_CALL(0xB13270, 0xB00F00);
                return p.finish(0xB03AD0);
            }
            p.copy(a0, s4);
            PES6_CALL(0xAB38D0, 0xB00E7C);
            for (int kind : {36, 38, 9, 8, 65, 10, 4, 6, 5})
            {
                p.word(v1, kind);
                if (g.reg64(v0) == uint64_t(kind)) return answer(0);
            }
            p.copy(a0, s4);
            PES6_CALL(0xA0E1A0, 0xB00F10);
            if (!g.reg64(v0)) return answer(0);
            p.copy(a0, s4);
            p.word(a1, 0);
            PES6_CALL(0xB0FA80, 0xB00F28);
            if (g.reg64(v0)) return answer(0);
            p.copy(a0, s4);
            PES6_CALL(0xAB4270, 0xB00F40);
            f[20] = f[0];
            if (p.actionClass() == 11)
            {
                p.word(v0, 5888 - 12 * p.byte(92));
                p.word(v1, 12 * p.byte(92));
                p.word(at, int32_t(g.reg(v0)) < int32_t(p.speed()));
                if (g.reg(at))
                {
                    p.word(a0, p.angle(44));
                    p.copy(a1, s3);
                    PES6_CALL(0x9B30B0, 0xB00F84);
                    p.word(v0, g.reg(v0) & 65535);
                    p.word(at, g.reg(v0) <= 48);
                    if (g.reg(at) && p.angle(26) != 255)
                    {
                        p.word(v1, p.angle(26));
                        return answer(0);
                    }
                }
            }
            if (!tryFacingAction(p, s4, 0xB01008)) return Result::Resumed;
            if (g.reg64(v0)) return answer(1);

            p.word(a0, 6);
            f[12] = f[20];
            PES6_CALL(0x9F4DC0, 0xB01020);
            g.write(g.sp() + 584, g.reg(v0));
            p.word(s5, 4 * g.reg(v0));
            p.word(a3, 15 * p.team());
            p.word(a2, 26880 * p.team());
            const auto attributes = 0x592980 + g.reg(a2) + 840 * p.squadSlot();
            const int height = 148 + (g.read<uint8_t>(attributes + 140) >> 2);
            const int scaled = -144 * height;
            p.product(int32_t(0xB30F6353), scaled);
            p.word(a1, scaled);
            p.word(a0, 1);
            p.word(v1, ((int32_t(g.ctx()->hi) + scaled) >> 7) + 1);
            p.word(v0, p.ball() + g.reg(s5));
            f[1] = float(int32_t(g.reg(v1)));
            f[0] = g.read<float>(g.reg(v0) + 2044);
            if (p.condition(FPU_C_OLT_S(f[0], f[1])) && g.read<uint32_t>(g.sp() + 588))
            {
                p.word(v0, g.read<uint32_t>(g.sp() + 588));
                p.copy(a0, s4);
                PES6_CALL(0xB07850, 0xB010E0);
                if (g.reg64(v0)) return answer(1);
                p.copy(a0, s4);
                PES6_CALL(0xB09470, 0xB010F8);
                if (g.reg64(v0)) return answer(1);
            }
            p.word(v0, p.ball());
            p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
            p.word(a0, p.ballBearing());
            PES6_CALL(0x9B30B0, 0xB01118);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) <= 16);
            if (g.reg(at))
            {
                p.copy(a0, s4);
                PES6_CALL(0xA07C60, 0xB01130);
                if (g.reg64(v0)) return answer(0);
            }
            g.write<uint16_t>(g.sp() + 528, p.ballBearing());
            p.word(v0, p.ball());
            p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
            p.word(a0, g.read<uint16_t>(g.sp() + 528));
            PES6_CALL(0x9B30B0, 0xB01158);
            return g.continueInOriginal(0xB01160);
        }

        // B17570. Test both predicted positions, compare the nearest rival
        // and choose reception, immediate control or the normal trap.
        Result controlLooseBall(Guest &g)
        {
            Contest p{{g, 4}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](int result) { return p.answer(result, 0xB17B9C); };
            auto f = p.f;
            p.word(v1, p.id());
            p.word(v0, g.read<uint8_t>(0x591E18));
            p.copy(s3, a0);
            if (g.reg(v1) == g.reg(v0)) return answer(0);
            p.word(v0, p.owner());
            if (g.reg(v0))
            {
                PES6_CALL(0xA09950, 0xB175AC);
                p.word(a1, 1);
                if (g.reg64(v0) == 1)
                {
                    p.word(a0, p.owner());
                    p.word(a1, p.slot(g.reg(a0)));
                    p.word(v1, 576 * g.reg(a1));
                    p.word(v0, 0x58E5B0);
                    p.word(s1, g.reg(v0) + g.reg(v1));
                    p.copy(a0, s3);
                    PES6_CALL(0x99DFF0, 0xB175F8);
                    p.word(s0, g.reg(v0) & 65535);
                    p.copy(a0, s0);
                    p.word(a1, 512);
                    PES6_CALL(0xBBB990, 0xB17608);
                    p.word(v1, p.ball());
                    p.copy(a0, s0);
                    f[1] = float(int32_t(g.reg(v0)));
                    p.truncate(s0, 0, ps2::add(g.read<float>(g.reg(v1) + 1188), f[1]));
                    p.word(a1, 512);
                    PES6_CALL(0xBBB990, 0xB17630);
                    f[1] = float(int32_t(g.reg(v0)));
                    p.copy(a0, s1);
                    p.word(v0, p.ball());
                    p.truncate(a2, 0, ps2::add(g.read<float>(g.reg(v0) + 2980), f[1]));
                    p.copy(a1, s0);
                    PES6_CALL(0x9B33A0, 0xB17658);
                    p.word(at, g.reg64(v0) <= 512 * 512);
                    if (g.reg(at)) return answer(0);
                }
            }

            // A high ball at all three sample times cannot be taken here.
            p.word(a0, p.ball());
            p.word(v1, g.reg(a0) + 2044);
            f[1] = -768.0f;
            const auto high = [&] {
                f[0] = g.read<float>(g.reg(v0));
                return p.condition(FPU_C_OLT_S(f[0], f[1]));
            };
            p.copy(v0, v1);
            if (high())
            {
                p.word(v0, g.reg(v1) + 4 * g.read<uint8_t>(0x5926E6));
                if (high())
                {
                    p.word(v0, g.reg(v1) + 4 * g.read<uint8_t>(0x5926EE));
                    if (high()) return answer(0);
                }
            }
            p.word(v0, p.ballDistance());
            p.word(at, g.reg64(v0) < 897);
            if (!g.reg(at))
            {
                for (int i = 0; i < 2; ++i)
                {
                    const auto tick = g.read<uint8_t>(i ? 0x5926E6 : 0x5926EE);
                    p.word(v1, p.ball());
                    p.word(v0, g.reg(v1) + 4 * tick);
                    p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
                    p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
                    p.copy(a0, s3);
                    PES6_CALL(0x9B33A0, i ? 0xB17784 : 0xB17738);
                    p.move(v1, g.reg(v0));
                    p.word(v0, g.reg(v1) < 768 * 768);
                    if (g.reg(v0))
                    {
                        PES6_BACK(0xB17704);
                        break;
                    }
                    if (i)
                    {
                        p.word(v0, 1);
                        PES6_BACK(0xB176DC);
                        return answer(0);
                    }
                }
            }
            p.word(v0, 0);
            PES6_BACK(0xB176DC);
            p.word(v0, p.side() ^ 1);
            p.copy(a1, s3);
            p.word(a2, 1);
            p.word(a0, g.reg(v0) & 255);
            PES6_CALL(0x987BF0, 0xB177B8);
            p.word(a0, p.slot(g.read<uint8_t>(0x591E53 + p.rivalIndex())));
            p.word(s2, 0x58E5B0 + 576 * g.reg(a0));
            const auto rival = g.reg(s2);
            const auto other = [&] { return g.read<uint8_t>(rival); };
            const auto separation = [&] { return p.value(344 + 4 * other()); };
            const auto compare = [&](uint32_t x, uint32_t y, uint32_t site, uint32_t limit) {
                p.word(a0, x);
                p.word(a1, y);
                if (!g.call(0x9B30B0, site)) return false;
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= limit);
                return true;
            };
            p.word(v1, other());
            p.word(v0, separation());
            p.word(at, g.reg64(v0) <= 256 * 256);
            if (g.reg(at))
            {
                p.word(v0, p.player + 2 * other());
                if (!compare(p.ballBearing(), p.angle(296 + 2 * other()), 0xB17974, 80))
                    return Result::Resumed;
                if (g.reg(at)) return answer(0);
                PES6_BACK(0xB17830);
            }
            p.word(v0, separation());
            p.word(at, g.reg64(v0) <= 320 * 320);
            if (g.reg(at))
            {
                p.copy(a0, s2);
                PES6_CALL(0xA07FC0, 0xB17854);
                if (g.reg64(v0))
                {
                    p.word(v0, p.player + 2 * other());
                    if (!compare(p.ballBearing(), p.angle(296 + 2 * other()), 0xB17874, 32))
                        return Result::Resumed;
                    if (g.reg(at))
                    {
                        p.word(v1, p.ballDistanceSquared());
                        p.word(v0, separation());
                        p.word(at, g.reg64(v1) < g.reg64(v0));
                        if (!g.reg(at)) return answer(0);
                        p.word(v0, g.read<uint32_t>(p.ball() + 80));
                        p.word(at, int64_t(g.reg64(v0)) < 1024);
                        if (!g.reg(at)) return answer(0);
                        p.word(a1, p.ballBearing());
                        p.copy(a0, s3);
                        PES6_CALL(0xA15770, 0xB178C4);
                        return p.finish(0xB17B9C);
                    }
                }
            }

            p.word(s1, p.ballDistance());
            p.word(s0, g.read<uint32_t>(rival + 276));
            if (!tryFacingAction(p, s3, 0xB17930)) return Result::Resumed;
            if (g.reg64(v0)) return answer(1);
            p.word(v0, p.owner());
            if (g.reg(v0))
            {
                p.word(v1, p.ballDistanceSquared());
                p.word(v0, g.read<uint32_t>(rival + 272));
                p.word(at, g.reg64(v0) < g.reg64(v1));
                if (g.reg(at)) return answer(0);
            }
            p.copy(a0, s3);
            PES6_CALL(0xA09950, 0xB1799C);
            p.word(v1, 1);
            if (g.reg64(v0) == 1)
            {
                p.word(at, int64_t(g.reg64(s0)) < int64_t(g.reg64(s1)));
                if (g.reg(at))
                {
                    p.word(v0, rival + 2 * p.id());
                    const auto heading = [&] { return g.read<uint16_t>(rival + 38); };
                    if (!compare(heading(), g.read<uint16_t>(g.reg(v0) + 296), 0xB179CC, 64))
                        return Result::Resumed;
                    if (g.reg(at))
                    {
                        if (!compare(p.heading(), heading(), 0xB179E8, 48)) return Result::Resumed;
                        if (g.reg(at)) return answer(0);
                    }
                }
            }
            p.copy(a0, s3);
            PES6_CALL(0xA0E1A0, 0xB17A08);
            if (!g.reg64(v0)) return answer(0);
            p.word(v1, g.read<uint8_t>(0x591F24));
            p.word(s0, p.ballBearing());
            if (g.reg(v1) != 3 && g.reg(v1) != 6 && g.reg(v1) != 1)
            {
                p.word(v0, 12);
                p.word(v1, g.read<uint16_t>(p.ball() + 132));
                if (g.reg(v1) != 12)
                {
                    p.copy(a0, s3);
                    p.copy(a1, s0);
                    p.copy(a2, s0);
                    p.word(a3, 0);
                    PES6_CALL(0xB00DF0, 0xB17A64);
                    if (g.reg64(v0)) return answer(1);
                }
            }
            p.word(v1, p.id());
            p.word(a0, p.owner());
            if (g.reg(a0) && g.reg(a0) != g.reg(v1))
            {
                p.word(a0, p.slot(g.reg(a0)));
                p.word(v1, 576 * g.reg(a0));
                p.word(v0, g.read<uint32_t>(0x58E5B0 + g.reg(v1) + 276));
                p.word(at, g.reg64(v0) < 576);
                if (g.reg(at)) return answer(0);
            }

            // Directional input gets the first chance at immediate control.
            p.word(v0, g.read<uint32_t>(0x591E7C));
            bool tryRun = !g.reg(v0);
            if (!tryRun)
            {
                p.copy(a0, s3);
                PES6_CALL(0x99DFF0, 0xB17B4C);
                p.word(a0, p.moveDir());
                p.copy(a1, v0);
                PES6_CALL(0x9B30B0, 0xB17B58);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 64);
                if (!g.reg(at))
                {
                    PES6_BACK(0xB17AF0);
                    tryRun = true;
                }
                else
                {
                    p.copy(a0, s3);
                    p.word(a1, 1);
                    PES6_CALL(0xB0B280, 0xB17B74);
                    if (g.reg64(v0)) return answer(1);
                    PES6_BACK(0xB17B38);
                }
            }
            if (tryRun)
            {
                p.word(v0, p.speed());
                p.word(at, int64_t(g.reg64(v0)) < 4353);
                if (!g.reg(at))
                {
                    if (!compare(p.heading(), p.moveDir(), 0xB17B04, 32)) return Result::Resumed;
                    if (g.reg(at))
                    {
                        p.copy(a0, s3);
                        p.word(a1, 0);
                        PES6_CALL(0xB0B280, 0xB17B20);
                        if (g.reg64(v0)) return answer(1);
                    }
                }
            }
            p.copy(a0, s3);
            p.copy(a1, s0);
            PES6_CALL(0xB13270, 0xB17B3C);
            return p.finish(0xB17B9C);
        }

        // A46AB0. Class 27 owns the loose-ball approach. Dispatch each
        // substate at its own call site. Longer clip-specific paths rejoin
        // the EE after their first decision, with the live frame intact.
        [[maybe_unused]] Result meetLooseBall(Guest &g)
        {
            Contest p{{g, 9, 16, 160, 3}};
            if (!p.enter()) return Result::Declined;
            const auto actor = [&](uint32_t target, uint32_t site) {
                p.copy(a0, s4);
                return g.call(target, site);
            };
            const auto finish = [&]() {
                if (!actor(0xAA1110, 0xA49DA8)) return Result::Resumed;
                return p.finish(0xA4E700);
            };
            const auto setByte = [&](int field, int n) { g.write<uint8_t>(p.player + field, n); };
            const auto setHalf = [&](int field, int n) { g.write<uint16_t>(p.player + field, n); };
            auto f = p.f;
            p.word(a1, 1);
            p.copy(s4, a0);
            PES6_CALL(0x27A600, 0xA46AEC);
            p.word(v1, p.controlState());
            p.word(s7, g.reg(v1) != 1);
            if (g.reg(v1) == 1)
            {
                p.word(at, g.read<uint8_t>(0x591BBC) < 2);
                p.word(s7, !g.reg(at));
            }
            p.word(s2, p.ballBearing());
            p.word(fp, 1);
            p.copy(a0, s4);
            p.word(a1, -300);
            g.write<uint32_t>(p.player + 148, 1);
            g.write<uint16_t>(g.sp() + 334, g.reg(s2));
            PES6_CALL(0xA99360, 0xA46B38);

            const auto stage = p.angle(24);
            p.word(v1, stage);
            p.word(v0, stage);
            switch (stage)
            {
            case 1: // check the opposing chaser
                p.word(v0, p.side() ^ 1);
                p.word(a1, g.reg(v0) & 255);
                if (!actor(0x98F0C0, 0xA46F14)) return Result::Resumed;
                return g.continueInOriginal(0xA46F1C);
            case 2: case 8:
                if (!actor(0xA52900, 0xA47384)) return Result::Resumed;
                p.word(v0, p.ball());
                p.word(s6, p.ballDistanceSquared());
                p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                p.copy(a0, s2);
                PES6_CALL(0x9B30B0, 0xA47398);
                return g.continueInOriginal(0xA473A0);
            case 3:
                p.copy(v0, fp);
                setByte(102, 1);
                f[1] = std::bit_cast<float>(p.value(152));
                f[0] = std::bit_cast<float>(p.value(156));
                f[21] = float(int32_t(p.value(152)));
                f[20] = float(int32_t(p.value(156)));
                if (!actor(0x997D60, 0xA477C4)) return Result::Resumed;
                if (!g.reg64(v0)) return g.continueInOriginal(0xA477CC);
                p.copy(v0, fp);
                setByte(22, 1);
                setHalf(24, 0);
                return finish();
            case 32: case 33: case 34:
                if (!actor(0xA09950, 0xA477E4)) return Result::Resumed;
                return g.continueInOriginal(0xA477EC);
            case 40:
                if (!actor(0xA09950, 0xA4788C)) return Result::Resumed;
                return g.continueInOriginal(0xA47894);
            case 48:
                p.word(v1, 255);
                setHalf(26, 255);
                setByte(77, 0);
                setByte(81, 0);
                p.word(v0, 2 * g.read<uint8_t>(0x591BE4));
                setByte(98, g.reg(v0));
                if (!actor(0xA09950, 0xA485D0)) return Result::Resumed;
                if (g.reg64(v0) != 1) return g.continueInOriginal(0xA485D8);
                p.copy(v1, fp);
                setByte(102, 1);
                setHalf(24, p.angle(24) + 1);
                p.word(v0, p.ball());
                f[12] = g.read<float>(g.reg(v0) + 5204);
                f[13] = g.read<float>(g.reg(v0) + 5212);
                if (!actor(0xA997C0, 0xA48600)) return Result::Resumed;
                p.word(a1, 18);
                if (!actor(0xA02250, 0xA4860C)) return Result::Resumed;
                return finish();
            case 49:
                p.word(v1, 2);
                setByte(102, 2);
                p.word(v0, p.owner());
                if (!g.reg(v0))
                {
                    if (!actor(0xA14020, 0xA4DB68)) return Result::Resumed;
                    if (!g.reg64(v0)) return g.continueInOriginal(0xA4DB70);
                    PES6_BACK(0xA48634);
                }
                p.word(v1, g.read<int16_t>(p.player + 20));
                p.word(v0, p.ball());
                f[0] = 0;
                f[2] = float(int32_t(g.reg(v1)));
                f[1] = ps2::mul(f[2], g.read<float>(g.reg(v0) + 16));
                p.word(s5, p.ballDistanceSquared());
                p.copy(a1, s4);
                if (p.condition(FPU_C_OLE_S(f[1], f[0])))
                {
                    if (!actor(0xA14EC0, 0xA489CC)) return Result::Resumed;
                    return g.continueInOriginal(0xA489D4);
                }
                if (!actor(0xA14EC0, 0xA48660)) return Result::Resumed;
                return g.continueInOriginal(0xA48668);
            case 64:
                if (!actor(0xAAC070, 0xA48D2C)) return Result::Resumed;
                p.copy(a1, s2);
                if (!actor(0xA507D0, 0xA48D38)) return Result::Resumed;
                return finish();
            case 96:
                g.write<uint32_t>(p.player + 168, 0);
                setByte(102, 1);
                p.word(v0, p.ball());
                p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                p.copy(a0, s2);
                PES6_CALL(0x9B30B0, 0xA48D5C);
                return g.continueInOriginal(0xA48D64);
            case 98:
                p.word(v0, p.ball());
                p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                p.word(a0, p.heading());
                PES6_CALL(0x9B30B0, 0xA499A8);
                return g.continueInOriginal(0xA499B0);
            case 160:
                if (!actor(0x930240, 0xA49D70)) return Result::Resumed;
                p.word(a0, p.info());
                PES6_CALL(0x207D10, 0xA49D78);
                if (g.reg64(v0))
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x2084C0, 0xA4E6A8);
                    p.copy(v1, fp);
                    setByte(102, 1);
                    g.write<uint32_t>(p.player + 168, 32767);
                    p.word(v0, p.value(172));
                    setHalf(24, g.reg(v0));
                    PES6_BACK(0xA49D88);
                }
                p.word(a1, 22);
                if (!actor(0xA02250, 0xA49D8C)) return Result::Resumed;
                if (!g.reg64(v0) && !actor(0xB17570, 0xA49D9C)) return Result::Resumed;
                return finish();
            default:
                if (stage) g.write<uint32_t>(p.player + 172, 255);
                break;
            }

            // Initial approach. Try a keeper action, free running, then a
            // direct intervention before computing a new meeting point.
            setByte(102, 2);
            setByte(68, 0);
            if (!p.rating(106, 20, 0xA46C50)) return Result::Resumed;
            setByte(95, g.reg(v0));
            if (!p.rating(108, 50, 0xA46CA4)) return Result::Resumed;
            setByte(97, g.reg(v0));
            p.word(v0, p.formationRole());
            if (!g.reg(v0))
            {
                p.word(a1, 0);
                if (!actor(0x9BF770, 0xA46CC0)) return Result::Resumed;
                if (g.reg64(v0))
                {
                    if (!actor(0xA0D0F0, 0xA46CD0)) return Result::Resumed;
                    if (!g.reg64(v0))
                    {
                        if (!actor(0x997EF0, 0xA46CE0)) return Result::Resumed;
                        if (!g.reg64(v0))
                        {
                            p.word(v0, 130);
                            p.truncate(v1, 0, g.read<float>(p.player + 224));
                            setHalf(462, g.reg(v1));
                            p.truncate(v1, 0, g.read<float>(p.player + 232));
                            setHalf(464, g.reg(v1));
                            setByte(69, 0);
                            setByte(22, 130);
                            setHalf(24, 0);
                            return finish();
                        }
                    }
                }
            }
            if (!actor(0xA0D0F0, 0xA46D2C)) return Result::Resumed;
            if (!g.reg64(v0))
            {
                if (!actor(0xA09230, 0xA46D3C)) return Result::Resumed;
                if (!g.reg64(v0))
                {
                    p.word(v1, 255);
                    p.word(v0, 7);
                    setHalf(26, 255);
                    setByte(22, 7);
                    setHalf(24, 0);
                    return finish();
                }
            }
            p.copy(a1, s2);
            if (!actor(0xA26180, 0xA46D68)) return Result::Resumed;
            if (g.reg64(v0)) return finish();
            if (!actor(0xA9EEC0, 0xA46D78)) return Result::Resumed;
            p.word(a1, 1);
            if (!actor(0xA9E2C0, 0xA46D84)) return Result::Resumed;
            p.word(v0, p.owner());
            if (!g.reg(v0))
            {
                if (!actor(0xA14020, 0xA46D9C)) return Result::Resumed;
                if (!g.reg64(v0))
                {
                    p.word(a1, -768);
                    if (!actor(0xAABCE0, 0xA46DB0)) return Result::Resumed;
                    return g.continueInOriginal(0xA46DB8);
                }
            }
            for (int field : {78, 80, 81, 69}) setByte(field, 0);
            for (int field : {462, 464, 48, 46}) setHalf(field, 0);
            p.word(v0, 32767);
            for (int field : {108, 112})
            {
                p.truncate(v1, 0, g.read<float>(p.player + field));
                g.write(p.player + field + 44, g.reg(v1));
            }
            g.write<uint32_t>(p.player + 160, 32767);
            g.write<uint32_t>(p.player + 168, 32767);
            if (!actor(0xA0BAC0, 0xA49E0C)) return Result::Resumed;
            setHalf(58, g.reg64(v0) ? 4 : 128);
            setByte(62, 0);
            setHalf(60, 0);
            setByte(77, 0);
            setByte(98, 0);
            p.word(v0, g.read<uint8_t>(0x5926E0));
            setByte(99, g.reg(v0));
            p.word(a1, 17);
            g.write<uint32_t>(p.player + 148, 0);
            if (!actor(0xA02250, 0xA49E54)) return Result::Resumed;
            if (!g.reg64(v0) && !actor(0xB17570, 0xA49E64)) return Result::Resumed;
            if (g.reg64(v0))
            {
                PES6_BACK(0xA49DA4);
                return finish();
            }
            p.copy(a1, s4);
            if (!actor(0xA14EC0, 0xA49E78) || !actor(0xA15250, 0xA49E80)) return Result::Resumed;
            return g.continueInOriginal(0xA49E88);
        }

        // 2802C0. Reject unreachable contact, choose a squared reach for
        // this motion and ball height, then select the contact handler.
        Result resolveContact(Guest &g)
        {
            Contest p{{g, 7, 16, 0, 1}};
            if (!p.enter()) return Result::Declined;
            const auto reject = [&] { return p.answer(0, 0x282F78); };
            auto f = p.f;
            p.copy(s4, a0);
            p.copy(s1, a1);
            PES6_CALL(0x2DCA30, 0x2802EC);
            if (g.reg64(v0))
            {
                PES6_CALL(0x8481D0, 0x280E54);
                if (g.reg64(v0))
                {
                    p.word(v0, g.read<int8_t>(0x8B142D));
                    if (!g.reg(v0))
                    {
                        p.word(v1, p.id());
                        if (g.reg(v1) != 1) return reject();
                        p.word(v0, 12);
                    }
                }
                PES6_BACK(0x2802FC);
            }

            // The multiply-high division also leaves HI/LO live at the
            // distance call. The ball's vertical coordinate increases down.
            const auto stature = [&] {
                p.word(a3, 105 * p.team());
                const auto row = 0x592980 + 256 * g.reg(a3) + 840 * p.squadSlot();
                return 148 + (g.read<uint8_t>(row + 140) >> 2);
            };
            const auto limit = [&](int scaled) {
                p.product(int32_t(0xB30F6353), scaled);
                const int n = ((int32_t(g.ctx()->hi) + scaled) >> 7) + (scaled < 0);
                f[0] = float(n);
                return n;
            };
            p.word(a0, p.ball());
            const int height = stature();
            p.word(v0, height);
            f[1] = g.read<float>(g.reg(a0) + 20);
            const auto above = [&](int scale) {
                p.word(a2, -scale * height);
                p.word(a1, 1);
                p.word(v1, limit(-scale * height));
                return p.condition(FPU_C_OLT_S(f[1], f[0]));
            };
            const auto motion = p.info();
            const auto clip = g.read<uint16_t>(motion + 48);
            if (above(464))
            {
                p.word(a1, clip);
                p.word(v1, clip == 868 ? 868 : 882);
                if (clip != 868 && clip != 882) return reject();
                if (above(528)) return reject();
            }
            const auto type = [&] { return g.read<uint8_t>(g.read<uint32_t>(motion + 4) + 13) >> 1; };
            if (clip == 788 || type() == 8 || type() == 7 || type() == 6 ||
                clip == 868 || clip == 882 || clip == 47 || clip == 111)
                p.word(s1, 176 * 176);
            else if (above(64))
            {
                p.word(at, g.read<int32_t>(g.reg(a0) + 80) < 24576);
                p.word(s1, g.reg(at) ? 112 * 112 : 128 * 128);
            }
            p.word(v1, 1);
            p.word(v0, limit(-384 * height));
            if (p.condition(FPU_C_OLT_S(f[1], f[0]))) p.word(s1, 72 * 72);
            p.truncate(a1, 1, g.read<float>(p.player + 224));
            p.truncate(a2, 0, g.read<float>(p.player + 232));
            PES6_CALL(0x9B3350, 0x28057C);
            p.copy(s0, v0);
            g.write<uint8_t>(0x5922D7, 255);
            p.word(a2, 0x592980);
            p.word(v0, p.ball());
            p.word(s5, 1);
            p.word(a1, -360 * stature());
            p.word(a0, 1);
            p.word(v1, limit(int32_t(g.reg(a1))));
            f[2] = g.read<float>(g.reg(v0) + 20);
            bool deflect = p.condition(FPU_C_OLT_S(f[2], f[0]));
            if (!deflect)
            {
                p.word(v1, g.read<uint32_t>(g.reg(v0) + 80));
                p.word(at, int64_t(g.reg64(v1)) < 18433);
                deflect = !g.reg(at);
            }
            if (deflect)
            {
                p.copy(a0, s4);
                p.word(a1, 24);
                PES6_CALL(0x27DA80, 0x280E9C);
                return p.finish(0x282F78);
            }
            const auto tryContact = [&](uint32_t site) {
                p.word(a2, p.heading());
                p.copy(a0, s4);
                p.word(a1, 24);
                p.word(a3, 0);
                p.word(t0, 0);
                p.word(t1, 254);
                p.word(t2, 1);
                return g.call(0x9C1230, site);
            };
            p.word(v1, g.reg(s1) & 65535);
            p.word(at, g.reg64(v1) < g.reg64(s0));
            if (g.reg(at))
            {
                p.word(v1, p.id());
                p.word(v0, p.owner());
                if (g.reg(v1) != g.reg(v0))
                {
                    p.copy(a0, s4);
                    PES6_CALL(0xA0D0F0, 0x280674);
                    if (!g.reg64(v0))
                    {
                        p.word(at, g.reg64(s0) <= 288 * 288);
                        if (!g.reg(at)) return reject();
                    }
                }
                if (!tryContact(0x2806B8)) return Result::Resumed;
                if (!g.reg64(v0)) return reject();
                p.word(s5, 0);
            }
            else
            {
                p.word(a0, p.byte(102) - 4);
                p.word(at, g.reg64(a0) < 2);
                bool special = false;
                if (g.reg(at))
                {
                    f[0] = -64.0f;
                    special = p.condition(FPU_C_OLT_S(f[2], f[0]));
                    if (!special)
                    {
                        p.word(at, g.reg64(s0) < 2705);
                        special = !g.reg(at);
                    }
                }
                const auto id = g.read<uint16_t>(p.info() + 48);
                if (id == 38 || id == 49) special = false;
                if ((id == 50 || id == 52) && g.reg64(s0) >= 1600) special = true;
                const auto early = [&](uint32_t tick) {
                    f[1] = g.read<float>(0x5926D8);
                    f[0] = float(g.read<uint8_t>(tick));
                    return p.condition(FPU_C_OLE_S(f[1], f[0]));
                };
                if (g.read<uint16_t>(g.reg(v0) + 132) == 11 && early(0x5926E4)) special = true;
                if (p.id() == p.owner() && early(0x5926EC)) special = true;
                p.word(v1, special);
                p.word(v0, 0xC3000000);
                f[0] = -128.0f;
                if (p.condition(FPU_C_OLT_S(f[2], f[0])) || special)
                {
                    if (!tryContact(0x280EC4)) return Result::Resumed;
                    if (!g.reg64(v0)) return reject();
                    p.word(s5, 0);
                    PES6_BACK(0x28083C);
                }
                p.word(v1, g.read<uint16_t>(p.info() + 48));
                switch (g.reg(v1))
                {
                case 111: case 17: case 554: case 692: p.word(s5, 0); break;
                }
            }
            p.word(v0, 0x590000);
            p.copy(a0, s4);
            p.word(s6, g.read<uint16_t>(0x59226E));
            p.word(a1, 8);
            PES6_CALL(0x9983C0, 0x28088C);
            return g.continueInOriginal(0x280894);
        }

        // A02250. Select the action-change policy through the live table.
        // Keep pending requests whose handler is not decoded entirely in EE.
        Result changeAction(Guest &g)
        {
            Contest p{{g, 3}};
            const auto request = g.reg(a1) & 255;
            const auto target = request < 24 ? g.read<uint32_t>(0xCAAC60 + 4 * request) : 0xA04F08u;
            const bool pending = p.angle(26) != 255;
            switch (target)
            {
            case 0xA033A4: case 0xA03DA8: case 0xA04074: case 0xA04504:
                if (pending) return Result::Declined;
                break;
            case 0xA022D0: case 0xA025E4: case 0xA02754: case 0xA02A74:
            case 0xA02D14: case 0xA02F10: case 0xA0303C: case 0xA031F4:
            case 0xA0346C: case 0xA036FC: case 0xA03800: case 0xA03C78:
            case 0xA0458C: case 0xA04C24: case 0xA04EBC: case 0xA04ED4:
            case 0xA04F08: break;
            default: return Result::Declined;
            }
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            const auto answer = [&](int result) { return p.answer(result, 0xA06F84); };
            const auto actor = [&](uint32_t callee, uint32_t site) {
                p.copy(a0, s0);
                return g.call(callee, site);
            };
            const auto start = [&](uint32_t callee, uint32_t site) {
                if (!actor(callee, site)) return Result::Resumed;
                return g.continueInOriginal(site + 8);
            };
            const auto choose = [&](uint32_t test, uint32_t pick) {
                if (!actor(0xA18050, test)) return false;
                p.word(a1, g.reg(v0) & 255);
                return actor(0xA06F90, pick);
            };
            const auto commit = [&](int code, uint32_t site, int result) {
                p.word(v0, code);
                g.write<uint16_t>(p.player + 26, code);
                if (!actor(0xA020E0, site)) return Result::Resumed;
                return answer(result);
            };
            p.copy(s1, a1);
            p.copy(s0, a0);
            p.word(v1, p.actionClass());
            p.word(v0, 16);
            if (g.reg(v1) == 16)
            {
                PES6_CALL(0xA07B40, 0xA0228C);
                if (!g.reg64(v0)) return answer(0);
            }
            else if (g.reg(v1) == 20) return answer(0);
            p.word(at, request < 24);
            if (request >= 24) return answer(0);
            p.word(v1, 0xCAAC60);
            p.word(v0, target);
            switch (target)
            {
            case 0xA025E4:
            case 0xA04ED4:
            {
                // Both policies choose the same classes. Their return codes
                // differ once the action has already been committed.
                const bool late = target == 0xA04ED4;
                if (late)
                {
                    if (!p.controlState()) return answer(0);
                    p.word(v0, p.owner());
                    if (g.reg(v0))
                    {
                        p.word(v1, p.id());
                        if (g.reg(v1) != g.reg(v0)) return answer(0);
                    }
                    if (!choose(0xA06E30, 0xA06E3C)) return Result::Resumed;
                }
                else if (!choose(0xA025E4, 0xA025F0)) return Result::Resumed;
                const auto code = g.reg(v0) & 255;
                p.word(v1, code);
                switch (code)
                {
                case 12: case 42: case 30: case 31: case 66: case 41:
                case 33: case 32: case 34: case 39: case 68: case 13:
                    if (!late)
                    {
                        p.word(v1, 255);
                        g.write<uint16_t>(p.player + 26, 255);
                    }
                    return answer(1);
                case 36: case 38: return commit(5, late ? 0xA06F60 : 0xA02724, !late);
                case 40: case 37:
                    if (!late) return commit(code, 0xA0273C, 1);
                    break;
                case 4: case 10: case 9: case 8: case 6: case 5:
                    return commit(code, late ? 0xA06F48 : 0xA0273C, !late);
                }
                if (late)
                {
                    p.word(v0, 5);
                    PES6_BACK(0xA04F08);
                }
                else p.word(v1, 13);
                return answer(0);
            }
            case 0xA022D0: case 0xA02A74: case 0xA02D14: case 0xA02F10:
            case 0xA033A4: case 0xA03DA8: case 0xA04074: case 0xA04504:
            case 0xA04EBC:
                p.word(v1, p.angle(26));
                p.word(v0, 255);
                switch (target)
                {
                case 0xA022D0:
                    if (pending) return start(0xA01560, 0xA0247C);
                    if (!choose(0xA022E0, 0xA022EC)) return Result::Resumed;
                    return g.continueInOriginal(0xA022F4);
                case 0xA02A74:
                    if (pending) return start(0xA01560, 0xA02A84);
                    if (!choose(0xA02A9C, 0xA02AA8)) return Result::Resumed;
                    return g.continueInOriginal(0xA02AB0);
                case 0xA02D14:
                    if (!pending) return start(0x9F4330, 0xA02D60);
                    if (!actor(0xA009E0, 0xA02D24)) return Result::Resumed;
                    p.word(a1, p.byte(77));
                    if (!actor(0xADA160, 0xA02D30)) return Result::Resumed;
                    return start(0xA01560, 0xA02D38);
                case 0xA04EBC:
                    if (pending) return answer(0);
                    return start(0x9F4330, 0xA06CD4);
                case 0xA02F10:
                    if (pending)
                    {
                        p.word(a0, p.info());
                        PES6_CALL(0x207D10, 0xA02F70);
                        return g.continueInOriginal(0xA02F78);
                    }
                    break;
                }
                p.word(a1, 1);
                if (target == 0xA033A4) return start(0xA06F90, 0xA05624);
                if (target == 0xA03DA8) return start(0xA06F90, 0xA06198);
                if (target == 0xA04074) return start(0xA06F90, 0xA064E4);
                if (target == 0xA04504) return start(0xA06F90, 0xA067AC);
                return start(0xA06F90, 0xA02F24);
            case 0xA02754: return start(0x9F4330, 0xA02754);
            case 0xA0303C: return start(0x9F4330, 0xA0303C);
            case 0xA031F4:
                if (!choose(0xA031F4, 0xA03200)) return Result::Resumed;
                return g.continueInOriginal(0xA03208);
            case 0xA036FC:
                if (!choose(0xA036FC, 0xA03708)) return Result::Resumed;
                return g.continueInOriginal(0xA03710);
            case 0xA03800:
                PES6_CALL(0xA07A50, 0xA03800);
                return g.continueInOriginal(0xA03808);
            case 0xA03C78:
                p.word(v1, g.read<uint16_t>(p.info() + 48));
                if (g.reg(v1) == 923) return answer(0);
                p.word(v1, p.value(176) & 0xA00);
                p.word(v0, 0xA00);
                if (g.reg(v1) == 0xA00)
                {
                    p.word(v1, p.id());
                    p.word(v0, p.owner());
                    if (g.reg(v1) != g.reg(v0) && p.byte(80) != 1)
                    {
                        p.word(v1, g.read<uint8_t>(0x591BE4));
                        p.word(a0, 32);
                        g.write<uint8_t>(p.player + 70, g.reg(v1));
                        g.write<uint8_t>(p.player + 22, 1);
                        g.write<uint16_t>(p.player + 24, 32);
                        return answer(1);
                    }
                }
                p.word(a0, p.byte(80));
                if (g.reg(a0) != 1)
                {
                    p.word(v1, p.id());
                    p.word(v0, g.read<uint8_t>(0x591E18));
                    if (g.reg(v1) != g.reg(v0) && g.reg(a0) != 3)
                    {
                        p.word(v0, 3);
                        return start(0xA09950, 0xA03D10);
                    }
                }
                p.word(v1, p.byte(80));
                p.word(v0, g.reg(v1) == 1 ? 1 : 3);
                if (g.reg(v1) != 1 && g.reg(v1) != 3)
                {
                    p.word(v1, p.actionClass());
                    p.word(v0, 11);
                    if (g.reg(v1) == 11)
                    {
                        p.word(v0, p.controlState());
                        if (!g.reg(v0))
                        {
                            p.word(v0, p.value(168));
                            if (g.reg(v0)) return start(0x997EB0, 0xA03D80);
                        }
                    }
                }
                p.word(s1, 0);
                PES6_CALL(0xA07B40, 0xA05D20);
                return g.continueInOriginal(0xA05D28);
            case 0xA0346C: case 0xA0458C: case 0xA04C24:
                p.word(v1, p.value(176) & 0xA00);
                p.word(v0, 0xA00);
                if (g.reg(v1) == 0xA00)
                {
                    p.word(a0, g.read<uint8_t>(0x591BE4));
                    p.word(v1, 32);
                    g.write<uint8_t>(p.player + 70, g.reg(a0));
                    g.write<uint8_t>(p.player + 22, 1);
                    g.write<uint16_t>(p.player + 24, 32);
                    return answer(1);
                }
                if (target == 0xA0458C)
                {
                    p.word(v0, p.value(148));
                    if (g.reg(v0))
                    {
                        p.word(v1, 2 * p.side());
                        p.word(v0, g.read<uint8_t>(0x591E4F + g.reg(v1)));
                        if (p.id() == g.reg(v0)) return start(0xA1DB30, 0xA045D0);
                        return start(0xAA32C0, 0xA04664);
                    }
                    p.word(v0, p.formationRole());
                    if (g.reg(v0))
                    {
                        p.word(v0, 0x590000);
                        p.word(v1, 0x42000000);
                        f[1] = g.read<float>(0x5926D8);
                        f[0] = 32.0f;
                        if (!p.condition(FPU_C_OLT_S(f[1], f[0]))) return start(0x997EF0, 0xA069AC);
                        PES6_BACK(0xA04814);
                    }
                    auto inside = [&](uint32_t addr) {
                        const int n = ps2::truncToInt(g.read<float>(addr));
                        f[1] = float(int32_t(n > 0 ? uint32_t(n) : 0u - uint32_t(n)));
                        p.word(v0, 0x460B6400);
                        f[0] = std::bit_cast<float>(0x460B6400u);
                        return p.condition(FPU_C_OLE_S(f[1], f[0]));
                    };
                    if (!inside(p.player + 232) && !inside(p.ball() + 2940))
                    {
                        p.word(v1, 24);
                        g.write<uint8_t>(p.player + 22, 24);
                        g.write<uint16_t>(p.player + 24, 0);
                        return answer(1);
                    }
                    return start(0xAEA150, 0xA048AC);
                }
                p.word(v1, p.angle(26));
                p.word(v0, 255);
                if (target == 0xA04C24)
                    return pending ? start(0xA01560, 0xA04D84) : start(0x9F4330, 0xA04C48);
                if (!pending) return start(0x9F4330, 0xA03490);
                p.word(a1, p.ballBearing());
                return start(0xA26180, 0xA03608);
            default: return answer(0);
            }
        }

        // A35BF0. Shared challenge tick for classes 15 and 67. Evaluate
        // pressing input, apply its extra energy cost and refresh the pair.
        Result challengeForBall(Guest &g)
        {
            Contest p{{g, 9, 16, 64, 4}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            p.word(a1, -200);
            p.copy(s4, a0);
            PES6_CALL(0xA99360, 0xA35C30);
            p.copy(a0, s4);
            p.word(a1, 1);
            PES6_CALL(0x27A600, 0xA35C3C);
            p.word(v0, p.angle(24));
            p.word(s3, p.ballBearing());
            if (!g.reg(v0))
            {
                if (!p.rating(107, 20, 0xA35F9C)) return Result::Resumed;
                const auto level = g.read<uint8_t>(0x591BBC);
                p.word(a0, 5 * level);
                p.word(v1, 100 * level);
                p.word(v0, g.reg(v1) + g.reg(v0));
                g.write(p.player + 152, g.reg(v0));
                PES6_BACK(0xA35C50);
            }
            p.word(v0, p.actionClass());
            p.copy(a0, s4);
            p.word(s1, p.ballDistanceSquared());
            g.write128(g.sp() + 192, g.reg128(v0));
            PES6_CALL(0xA2D930, 0xA35C5C);
            p.word(v1, 0x590000);
            g.write(0x5922A8, g.reg(v0));
            const auto press = [&](uint32_t clock, int drain, uint32_t site) {
                p.word(v0, g.read<uint8_t>(clock));
                p.copy(a0, s4);
                p.word(a1, drain);
                p.word(s7, 1);
                g.write<uint8_t>(p.player + 80, g.reg(v0));
                return g.call(0xA99360, site);
            };

            if (p.controlState())
            {
                p.word(s7, 0);
                if (p.angle(24))
                {
                    p.copy(a0, s4);
                    f[1] = std::bit_cast<float>(p.value(156));
                    f[0] = std::bit_cast<float>(p.value(160));
                    f[12] = float(int32_t(p.value(156)));
                    f[13] = float(int32_t(p.value(160)));
                    p.word(v0, p.angle(24));
                    PES6_CALL(0x9B3480, 0xA35C9C);
                }
                else p.word(v0, p.moveDir());
                f[0] = std::bit_cast<float>(g.reg(s1));
                p.word(s0, g.reg(v0) & 65535);
                f[12] = float(int32_t(g.reg(s1)));
                PES6_CALL(0x1CD9E0, 0xA35CAC);
                p.copy(a2, s0);
                p.copy(a0, s4);
                p.truncate(a3, 0, f[0]);
                p.copy(a1, s3);
                PES6_CALL(0xA334D0, 0xA35CC4);
                if (g.reg64(v0) && !press(0x5926EC, -200, 0xA35CE8)) return Result::Resumed;
            }
            else
            {
                bool immediate = (p.value(176) & 0x800) != 0;
                if (immediate && !p.owner())
                {
                    p.word(v0, 0);
                    p.word(a0, 48);
                    PES6_CALL(0x2AE670, 0xA35D18);
                    f[1] = float(int32_t(g.reg(v0)));
                    f[0] = g.read<float>(0x5926D8);
                    immediate = !p.condition(FPU_C_OLT_S(f[0], f[1]));
                }
                if (immediate)
                {
                    if (!press(0x5926EC, -200, 0xA35FE0)) return Result::Resumed;
                    PES6_BACK(0xA35D44);
                }
                else
                {
                    p.word(v0, p.ball());
                    p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                    p.copy(a0, s3);
                    PES6_CALL(0x9B30B0, 0xA35FF8);
                    p.copy(a0, s4);
                    p.word(s7, 0);
                    PES6_CALL(0x997D60, 0xA36004);
                    if (!g.reg64(v0))
                    {
                        p.word(a1, p.ballDistance());
                        p.copy(a0, s4);
                        PES6_CALL(0xA35490, 0xA36018);
                        if (g.reg64(v0) && !press(0x5926E4, -300, 0xA3603C)) return Result::Resumed;
                    }
                    PES6_BACK(0xA35D44);
                }
            }

            // Already facing the owned ball within 1/16 turn.
            p.word(v1, p.id());
            p.word(v0, p.owner());
            if (g.reg(v1) == g.reg(v0))
            {
                p.word(a1, p.ballBearing());
                p.word(a0, p.heading());
                PES6_CALL(0x9B30B0, 0xA36050);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 16);
                if (g.reg(at))
                {
                    p.copy(a0, s4);
                    p.word(a1, 1);
                    PES6_CALL(0xA9D880, 0xA3606C);
                    return p.finish(0xA37D44);
                }
                PES6_BACK(0xA35D58);
            }
            p.word(a1, p.rival());
            p.word(v1, 0x58E5B0);
            p.word(a0, 576 * p.slot(g.reg(a1)));
            p.word(s0, g.reg(v1) + g.reg(a0));
            p.copy(s2, s0);
            p.word(v0, p.value(168));
            if (g.reg(v0))
            {
                p.word(v0, g.reg(v0) - 1);
                g.write(p.player + 168, g.reg(v0));
                PES6_BACK(0xA35DF0);
            }
            p.word(a0, p.side());
            p.word(a1, 0);
            PES6_CALL(0x987A90, 0xA35DF4);
            return g.continueInOriginal(0xA35DFC);
        }

        // 90AD50. Free-running mode in training_free. The sprint bit wins.
        // Otherwise test the restriction at +513, the side-to-ball separation
        // and a distance-dependent heading limit, returning mode 0, 1 or 3.
        Result freeRunMode(Guest &g)
        {
            Contest p{{g, 8}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](uint32_t mode) { return p.answer(mode, 0x90B098); };
            p.copy(s7, a2);
            p.copy(s6, a1);
            p.copy(s5, t2);
            p.copy(s4, a0);
            p.copy(s3, a3);
            p.copy(s2, t0);
            p.copy(s1, t1);
            if (p.value(176) & 0x800) return answer(4);

            const auto kind = g.reg(s5) & 255;
            p.word(s0, kind);
            p.word(v0, 0);
            PES6_CALL(0xC26720, kind ? 0x90AE78 : 0x90ADB0);
            auto f = p.f;
            if (!g.reg64(v0))
            {
                const auto restriction = p.byte(513);
                p.word(at, restriction < 2);
                if (g.reg(at)) return answer(0);
                p.word(at, restriction < 3 && kind < 4);
                if (g.reg(at))
                {
                    int32_t range = g.reg(s1);
                    if (kind)
                    {
                        p.word(v1, 5 * g.reg(s1));
                        range = int32_t(g.reg(v1)) / 4;
                    }
                    f[1] = float(range);
                    f[0] = std::bit_cast<float>(0x4C9154CEu);
                    if (!p.condition(FPU_C_OLE_S(f[1], f[0]))) return answer(0);
                    const auto delta = ps2::sub(g.read<float>(p.player + 232), g.read<float>(p.ball() + 24));
                    const int32_t gap = FPU_CVT_W_S(delta);
                    f[1] = float(gap > 0 ? gap : int32_t(0u - uint32_t(gap)));
                    f[0] = std::bit_cast<float>(0x45B5DAABu);
                    if (!p.condition(FPU_C_OLE_S(f[1], f[0]))) return answer(0);
                }
            }

            // Mode 1 tests the full distance. Other modes shorten it to
            // four fifths, preserving the guest multiply's high and low words.
            p.copy(a0, s4);
            p.copy(a1, s6);
            p.copy(a2, s7);
            p.copy(a3, s3);
            p.copy(t1, s1);
            p.copy(t2, s5);
            if (kind == 1)
            {
                p.word(v0, 1);
                p.copy(t0, s2);
                PES6_CALL(0x90B0A0, 0x90AF80);
            }
            else
            {
                const int32_t scaled = g.reg(s2) << 2;
                p.product(0x66666667, scaled);
                p.word(v1, scaled < 0);
                p.word(v0, int32_t(g.ctx()->hi) >> 1);
                p.word(t0, g.reg(v0) + g.reg(v1));
                PES6_CALL(0x90B0A0, 0x90AFCC);
            }
            if (g.reg64(v0)) return answer(1);
            if (kind != 1)
            {
                p.word(at, p.byte(513) < 5);
                if (!g.reg(at))
                {
                    p.word(at, int64_t(g.reg64(s2)) <= 0x240000);
                    if (!g.reg(at) && !p.byte(469)) return answer(3);
                }
            }
            p.word(s0, g.reg(s3) & 65535);
            if (g.reg(s0) < 32 || p.byte(469)) return answer(3);
            p.word(v0, 0);
            f[0] = std::bit_cast<float>(g.reg(s2));
            f[12] = float(int32_t(g.reg(s2)));
            PES6_CALL(0x1CD9E0, 0x90B034);
            const int32_t distance = FPU_CVT_W_S(f[0]);
            f[0] = std::bit_cast<float>(distance);
            p.word(v1, distance);
            return answer(int32_t(g.reg(s0)) < int32_t(12 * g.reg(v1)) ? 3 : 1);
        }

        // C6ACA0. Sweep the segment between previous and current ball positions
        // in 128 steps near the goal line. Hand possible hits back to the EE at
        // the start of the same step, before any response or random draw.
        Result sweepGoalFrame(Guest &g)
        {
            State b{g, 6, 48, 32, 9};
            if (!b.enter()) return Result::Declined;
            const auto finish = [&] { return b.finish(0xC6C488); };
            const auto magnitude = [](float x) {
                const int32_t n = FPU_CVT_W_S(x);
                return float(n > 0 ? n : int32_t(0u - uint32_t(n)));
            };
            const auto ball = g.read<uint32_t>(g.reg(gp) - 32252);
            b.word(a0, ball);
            auto f = g.ctx()->f;
            f[18] = g.read<float>(ball + 16);
            f[1] = magnitude(f[18]);
            f[0] = 13398.0f;
            b.word(v1, std::bit_cast<uint32_t>(f[0]));
            if (b.condition(FPU_C_OLT_S(f[1], f[0]))) return finish();
            b.word(v1, g.read<uint8_t>(0x591E18));
            if (g.reg(v1)) return finish();

            f[17] = g.read<float>(ball + 20);
            f[16] = g.read<float>(ball + 24);
            f[24] = g.read<float>(ball + 32);
            f[23] = g.read<float>(ball + 36);
            f[19] = g.read<float>(ball + 40);
            g.write(g.sp() + 176, g.read<uint32_t>(ball + 80));
            // The four centres are (13440,951), (13440,-640),
            // (13465,8729) and (14200,1112). The first and last two
            // use |x| and |z|. The crossbar uses |x| and signed height.
            f[12] = 13440.0f;
            f[11] = 951.0f;
            f[6] = -640.0f;
            f[4] = 13465.0f;
            f[3] = 8729.0f;
            f[0] = 14200.0f;
            f[26] = 1112.0f;
            f[10] = 1600.0f;
            f[2] = 1024.0f;
            f[13] = 128.0f;
            f[1] = -384.0f;
            f[5] = 991.0f;
            f[7] = 1.4f;
            f[8] = 311.0f;
            f[9] = -676.0f;
            f[25] = -704.0f;
            b.word(a2, 0x590000);
            b.word(v1, 128);
            b.word(a1, 1);
            // The first square is signed mult, the second is maddu. The
            // low word is the distance, both halves survive a scheduler exit.
            const auto squared = [&](int32_t dx, int32_t dz) {
                const uint64_t sum = uint64_t(int64_t(dx) * dx) + uint64_t(uint32_t(dz)) * uint32_t(dz);
                g.ctx()->hi = int32_t(sum >> 32);
                g.ctx()->lo = int32_t(sum);
                b.word(a3, uint32_t(sum));
                return float(int32_t(sum));
            };
            for (int step = 1; step <= 128; ++step)
            {
                const auto interpolate = [&](float current, float previous) {
                    FPU_SET_ACC(g.ctx(), FPU_MUL_S(current, float(step)));
                    const float n = FPU_ADD_S(g.ctx()->f_acc, FPU_MUL_S(previous, float(128 - step)));
                    return FPU_DIV_S(n, f[13]);
                };
                f[22] = interpolate(f[18], f[24]);
                f[21] = interpolate(f[17], f[23]);
                f[20] = interpolate(f[16], f[19]);
                f[15] = magnitude(f[22]);
                f[14] = magnitude(f[20]);

                const int32_t x = FPU_CVT_W_S(FPU_SUB_S(f[15], f[12]));
                const int32_t z = FPU_CVT_W_S(FPU_SUB_S(f[14], f[11]));
                b.word(t1, uint32_t(x) * uint32_t(x));
                if (b.condition(FPU_C_OLE_S(squared(x, z), f[10])))
                    return g.continueInOriginal(0xC6AE08);
                const int32_t height = FPU_CVT_W_S(FPU_SUB_S(f[21], f[6]));
                const float bar = float(int32_t(g.reg(t1) + uint32_t(height) * uint32_t(height)));
                if (b.condition(FPU_C_OLE_S(bar, f[10])))
                    return g.continueInOriginal(0xC6AE08);

                const int32_t cornerX = FPU_CVT_W_S(FPU_SUB_S(f[15], f[4]));
                const int32_t cornerZ = FPU_CVT_W_S(FPU_SUB_S(f[14], f[3]));
                b.word(t0, cornerZ);
                f[27] = squared(cornerX, cornerZ);
                if (b.condition(FPU_C_OLE_S(f[27], f[2]))) return g.continueInOriginal(0xC6AE08);
                b.word(a3, g.read<uint8_t>(ball + 103));
                if (!g.reg(a3))
                {
                    const int32_t backX = FPU_CVT_W_S(FPU_SUB_S(f[15], f[0]));
                    const int32_t backZ = FPU_CVT_W_S(FPU_SUB_S(f[14], f[26]));
                    b.word(t0, backZ);
                    f[15] = std::bit_cast<float>(backX);
                    f[14] = squared(backX, backZ);
                    if (b.condition(FPU_C_OLE_S(f[14], f[10]))) return g.continueInOriginal(0xC6AE08);
                }
                b.word(a1, step + 1);
                b.word(at, step < 128);
                if (step < 128) PES6_BACK(0xC6AE08);
            }
            return finish();
        }

        // A18050. Cached priority to control the ball. Choose the owner or
        // a projected rival and apply the delay for the last touch and ball
        // phase. The overtaking and final intercept tests continue in EE.
        Result controlPriority(Guest &g)
        {
            Contest p{{g, 9, 16, 16, 3}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](bool yes) { return p.answer(yes, 0xA1908C); };
            auto f = p.f;
            p.copy(s4, a0);
            p.word(v1, p.decisionFlags());
            if (g.reg(v1) & 4) return answer(g.reg(v1) & 8);
            p.word(v0, g.reg(v1) | 4);
            p.word(a1, 0);
            g.write(p.player + 568, g.reg(v0));
            PES6_CALL(0xB0FA80, 0xA180AC);
            if (g.reg64(v0)) return answer(false);
            p.word(v1, p.id());
            if (g.reg(v1) == p.owner())
            {
                p.word(v1, p.decisionFlags() | 8);
                g.write(p.player + 568, g.reg(v1));
                return answer(true);
            }
            p.word(v0, p.controlState());
            if (!g.reg(v0))
            {
                p.copy(a0, s4);
                PES6_CALL(0x9979F0, 0xA18A54);
                if (g.reg64(v0)) return answer(false);
                PES6_BACK(0xA180DC);
            }

            // Slot 255 means no previous touch. Keep the quotient and
            // remainder from each real lookup, even on an early rejection.
            const auto lastTouch = [&] { return g.read<uint8_t>(0x591E19); };
            const auto otherSide = [&] {
                p.word(a0, lastTouch());
                p.word(v1, 255);
                if (g.reg(a0) == 255) return true;
                p.word(a1, p.side());
                p.word(a0, p.slot(g.reg(a0)));
                p.word(v1, 576 * g.reg(a0));
                return g.reg(a1) != g.read<uint8_t>(0x58E5B0 + g.reg(v1) + 19);
            };
            p.word(a2, p.owner());
            p.word(s1, p.ballDistance());
            auto target = g.reg(a2);
            if (!target || !otherSide())
            {
                p.word(v0, p.side() ^ 1);
                p.word(a1, 1);
                p.word(a0, g.reg(v0));
                PES6_CALL(0x987A90, 0xA18198);
                target = g.read<uint8_t>(0x591E53 + p.rivalIndex());
            }
            p.word(a0, p.slot(target));
            p.word(v1, 576 * g.reg(a0));
            p.word(s2, 0x58E5B0 + g.reg(v1));
            const auto rival = g.reg(s2);
            p.word(s0, g.read<uint32_t>(rival + 276));
            p.word(v0, p.owner());
            if (g.reg(v0))
            {
                p.word(v1, g.read<uint8_t>(rival));
                if (g.reg(v1) == g.reg(v0))
                {
                    p.word(v1, otherSide());
                    if (g.reg(v1))
                    {
                        p.word(v0, g.reg(s1) + 128);
                        p.word(at, g.reg64(v0) < g.reg64(s0));
                        if (g.reg(at))
                        {
                            p.word(v0, p.ball());
                            p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                            p.word(a0, p.heading());
                            PES6_CALL(0x9B30B0, 0xA1828C);
                            return g.continueInOriginal(0xA18294);
                        }
                    }
                }
                p.word(at, g.reg64(s0) < g.reg64(s1));
                if (g.reg(at)) return answer(false);
            }

            p.word(v1, p.ball());
            const auto phase = g.read<uint16_t>(g.reg(v1) + 132);
            p.word(v0, phase);
            if (phase == 15)
            {
                p.word(a1, p.id());
                if (g.reg(a1) == lastTouch())
                {
                    p.word(a1, 0x590000);
                    f[1] = g.read<float>(0x5926D8);
                    f[0] = float(g.read<uint8_t>(0x5926EC));
                    if (p.condition(FPU_C_OLE_S(f[1], f[0]))) return answer(false);
                }
            }

            // Four call sites use the same rating correction, with distinct
            // phase delays and distinct return PCs for scheduler resumes.
            p.word(t0, lastTouch());
            p.word(a1, 1);
            if (g.reg(t0) != 255)
            {
                p.word(a3, p.side());
                p.word(a2, p.slot(g.reg(t0)));
                p.word(a1, g.reg(a3) != g.read<uint8_t>(0x58E5B0 + 576 * g.reg(a2) + 19));
            }
            p.word(a0, 1);
            bool fast = false;
            if (g.reg(a1))
            {
                p.word(v1, g.read<uint32_t>(g.reg(v1) + 80));
                p.word(v1, int64_t(g.reg64(v1)) < 8192);
                fast = !g.reg(v1);
            }
            if (fast || p.id() != g.reg(t0))
            {
                const uint32_t rate = !fast ? 0xA188DC : phase == 1 ? 0xA1878C : phase == 11 ? 0xA186EC : 0xA1882C;
                const int delay = !fast ? 12 : phase == 1 ? 32 : phase == 11 ? 12 : 18;
                if (!p.rating(112, 50, rate)) return Result::Resumed;
                const int32_t gap = 99u - g.reg(v0);
                p.product(0x66666667, gap);
                p.word(v1, gap < 0);
                p.word(v0, gap / 20);
                p.word(a0, g.reg(v0) + delay);
                PES6_CALL(0x2AE670, rate + 48);
                f[1] = float(int32_t(g.reg(v0)));
                f[0] = g.read<float>(0x5926D8);
                if (p.condition(FPU_C_OLE_S(f[0], f[1]))) return answer(false);
            }
            if (otherSide())
            {
                p.word(at, g.reg64(s0) < g.reg64(s1));
                p.word(s6, g.reg(at) ? 0x100000 : 0x240000);
            }
            else p.word(s6, 0x240000);
            p.word(v1, 576 * p.slot(p.rival()));
            p.word(v0, 0x58E5B0);
            p.copy(a0, s4);
            p.word(a1, g.reg(v0) + g.reg(v1));
            PES6_CALL(0xA14EC0, 0xA18A04);
            if (!g.reg64(v0))
            {
                p.copy(a0, s4);
                PES6_CALL(0xAAC070, 0xA18A6C);
                return answer(false);
            }
            p.word(v1, p.value(180));
            p.word(v0, g.reg(v1) & 0x20000);
            p.word(s2, g.read<uint8_t>(p.ball() + 104));
            if (g.reg(v0))
            {
                p.copy(a0, s4);
                PES6_CALL(0xAEBCD0, 0xA18A2C);
                if (g.reg64(v0)) return answer(false);
            }
            p.word(a0, 16);
            PES6_CALL(0x2AE670, 0xA18A7C);
            return g.continueInOriginal(0xA18A84);
        }

        // A0FC40. Test whether to switch locomotion. Each clip family uses
        // a different distance allowance. Clips 706..708 can instead restart
        // the motion at key zero, after checking the clip clock.
        Result locomotionTransition(Guest &g)
        {
            Contest p{{g, 4}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](bool yes) { return p.answer(yes, 0xA10154); };
            auto f = p.f;
            p.copy(s3, a0);
            p.copy(s2, a1);
            p.copy(s1, a2);
            const auto motion = p.info();
            p.truncate(s0, 0, g.read<float>(motion + 56));
            const auto clip = g.read<uint16_t>(motion + 48);
            const auto distance = int64_t(g.reg64(s2));
            const auto running = [](unsigned id) { return (id >= 17 && id <= 19) || id == 36; };
            p.word(v1, clip);
            if (clip == 192 || clip == 699) return answer(false);
            if (clip == 922 || clip == 200 || clip == 188 || clip == 111)
                return answer(int32_t(g.reg(s1) + 256) >= distance);
            if (running(clip))
            {
                p.word(v0, clip);
                p.word(a1, p.heading());
                p.word(a0, p.ballBearing());
                PES6_CALL(0x9B30B0, 0xA0FD08);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 10);
                if (g.reg(at))
                {
                    p.word(v0, p.ball());
                    p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
                    p.word(a0, p.ballBearing());
                    PES6_CALL(0x9B30B0, 0xA0FD28);
                    if ((g.reg(v0) & 65535) >= 96)
                    {
                        p.word(v1, p.speed());
                        p.word(s1, 256);
                        p.word(at, distance < 256 + int32_t(g.reg(v1)) / 64);
                        if (g.reg(at)) return answer(true);
                    }
                }
            }

            // Coarse reach, then a clip-specific inner threshold.
            const int32_t speed = p.speed();
            p.word(v1, speed);
            p.word(a0, speed / 128);
            p.word(at, int32_t(2 * g.reg(s1) + g.reg(a0)) < distance);
            if (g.reg(at) || p.byte(65)) return answer(false);
            p.word(a0, p.info());
            const auto id = g.read<uint16_t>(g.reg(a0) + 48);
            const auto firstKey = [&] {
                return 2u * g.read<uint8_t>(g.read<uint32_t>(g.reg(a0) + 4) + 2);
            };
            p.word(v0, id);
            if (id == 193 || id == 1 || id == 107 || id == 2 || id == 420)
            {
                if (id == 420) p.word(s1, 32);
                else p.word(a2, g.reg(s1) + 32);
                p.product(0x66666667, speed);
                p.word(a1, speed < 0);
                p.word(v1, (id == 420 ? 32 : g.reg(a2)) + speed / 80);
            }
            else if (running(id))
            {
                p.word(s1, 320);
                p.word(a1, speed / 64);
                p.word(v1, 320 + g.reg(a1));
            }
            else
            {
                if ((id == 276 || id == 282) && int64_t(g.reg64(s0)) < firstKey()) p.word(s1, 16);
                p.word(a2, g.reg(s1) - 8);
                p.word(a1, speed / 256);
                p.word(v1, g.reg(a2) + g.reg(a1));
            }
            p.word(at, distance < int64_t(g.reg64(v1)));
            if (g.reg(at)) return answer(true);

            p.word(v1, id == 922 ? 922 : 192);
            if (id == 922 || id == 192) return answer(true);
            p.word(a3, 200);
            if (id == 200) return answer(true);
            p.word(v1, 188);
            if (id == 188) return answer(true);
            p.word(v1, id == 708 ? 708 : 707);
            if (id != 708 && id != 707) p.word(a2, 706);
            if (id >= 706 && id <= 708)
            {
                if (id != 708)
                {
                    f[1] = g.read<float>(g.reg(a0) + 56);
                    f[0] = 8.0f;
                    p.word(v0, 0x41000000);
                    if (!p.condition(FPU_C_OLT_S(f[1], f[0])))
                    {
                        p.word(v0, 3 * g.reg(s1));
                        p.word(at, int64_t(g.reg64(v0)) < distance);
                        if (g.reg(at)) return answer(false);
                    }
                }
                PES6_CALL(0x207D10, 0xA0FFC0);
                if (!g.reg64(v0)) return answer(true);
                p.word(a0, p.info());
                p.word(a1, 0);
                p.word(a2, 0);
                PES6_CALL(0x209A00, 0xA10108);
                p.word(a0, p.info());
                p.word(a1, 4);
                PES6_CALL(0x207390, 0xA10114);
                return answer(false);
            }

            p.word(a1, 2 * g.reg(s1));
            p.word(at, int64_t(g.reg64(a1)) < distance);
            if (g.reg(at)) return answer(false);
            switch (id)
            {
            case 978: case 1: case 2:
                p.word(v1, id);
                p.word(at, firstKey() < int64_t(g.reg64(s0)));
                return answer(g.reg(at));
            case 276:
                p.word(v1, id);
                p.word(at, int64_t(g.reg64(s1)) < 32);
                if (g.reg(at))
                {
                    p.word(v1, 3 * g.reg(s1));
                    p.word(at, int32_t(g.reg(v1)) / 2 < distance);
                    if (g.reg(at)) return answer(false);
                }
                if (int64_t(g.reg64(s0)) >= firstKey()) return answer(true);
                p.word(v0, 1);
                PES6_BACK(0xA100C0);
                return answer(false);
            case 899: case 897: case 274: case 0: case 302: case 423: case 107:
                p.word(v1, id == 0 ? 274 : id);
                p.word(at, int64_t(g.reg64(s1)) < distance);
                return answer(!g.reg(at));
            default:
                p.word(v1, 107);
                return answer(false);
            }
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlayDecisionRewrites()
    {
        auto install = [](const char *name, const char *group, uint32_t pc, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, group, pc, fn, false, 400000, 50000, 8192, returns, {}};
            r.image = pc == 0x90AD50 ? "training_free" : pc >= 0x930000 ? "game" : nullptr;
            r.wholeRam = true;
            add(r);
        };
        install("Pes6MatchFlow_UpdateLevel2", "restartlevel", 0xBE9C30, updateRestart);
        install("Pes6Anim_BlendLocalPoses", "poseblend", 0x131B90, blendLocalPoses);
        install("Pes6Replay_BuildTransitionPose", "posechain", 0x940600, replayTransition);
        install("Pes6Replay_InterpolatePlayerPose", "poseplayer", 0x93FE50, interpolatePlayer);
        install("Pes6Player_TrySlideTackle", "slidegate", 0xAEA150, slideTackle, 1u << v0);
        install("Pes6Player_SteerToBallIntercept", "meetsteer", 0xAAE520, steerToIntercept);
        install("Pes6Ai_ReassignBallChasers", "reassign", 0xA1DB30, reassignChasers, 1u << v0);
        install("Pes6Player_TryChaseTransition", "chasechange", 0xA2C060, chaseTransition, 1u << v0);
        install("Pes6Player_TryReceiveBall", "receivegate", 0xB00DF0, receiveBall, 1u << v0);
        install("Pes6Player_TryControlLooseBall", "loosecontrol", 0xB17570, controlLooseBall, 1u << v0);
        // Excluded: all 8958 human calls resumed, no completed call (REWRITE §52).
        // install("Pes6Player_MeetLooseBall", "meetloose", 0xA46AB0, meetLooseBall);
        install("Pes6Ball_ResolvePlayerContact", "contactreach", 0x2802C0, resolveContact, 1u << v0);
        install("Pes6Player_TestActionChange", "changeaction", 0xA02250, changeAction, 1u << v0);
        install("Pes6Player_ChallengeForBall", "presstick", 0xA35BF0, challengeForBall);
        install("Pes6Ai_SelectFreeRunMode", "freerunmode", 0x90AD50, freeRunMode, 1u << v0);
        install("Pes6Ball_SweepGoalFrame", "goalsweep", 0xC6ACA0, sweepGoalFrame);
        install("Pes6Player_TestBallControlPriority", "controlpriority", 0xA18050, controlPriority, 1u << v0);
        install("Pes6Player_TestLocomotionTransition", "runtransition", 0xA0FC40, locomotionTransition, 1u << v0);
    }
}
