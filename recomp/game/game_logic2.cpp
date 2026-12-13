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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // 208210. Map a resource ID (including the replay's animation banks)
        // to its slot. Only a miss advances the table pointer, even on slot 204.
        Result findResourceIndex(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const auto match = g.read<uint32_t>(r.u32(gp) - 32420);
            r.s32(a1, g.read<uint32_t>(match + 0x4824));
            r.u64(v0, 0);
            for (;;)
            {
                r.s32(v1, g.read<uint32_t>(r.u32(a1)));
                if (r(a0) == r(v1)) break;
                r.s32(v0, r.u32(v0) + 1);
                r.u64(v1, r(v0) < 205);
                r.s32(a1, r.u32(a1) + 4);
                if (!r(v1)) break;
                PES6_BACK(0x208234, 0x20821C);
            }
            g.ret();
            return Result::Done;
        }

        // 284EA0. Predict the next a0 ticks without advancing the live ball.
        // Six parallel arrays have room for 224 samples. The caller supplies the count.
        Result predictTrajectory(Guest &g)
        {
            using Ball = game::Pes6Ball;
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 176, 160, 8, 0};
            if (!frame.enter()) return Result::Declined;
            const auto ball = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            enum : uint32_t {
                spin = 0x1440, speed = 0x1444, vy = 0x1448, curl = 0x144C,
                curlDir = 0x144E, state = 0x144F, dir = 0x1450, xyz = 0x1454
            };
            r.u64(s7, r(a0));
            r.u64(at, r.s(s7) > 0);
            r.u64(s4, 0);

            // Seed the integrator's private copy even for a zero-length forecast.
            for (unsigned i = 0; i < 12; i += 4)
            {
                const auto p = ball();
                g.write(p + xyz + i, g.read<float>(p + offsetof(Ball, pos) + i));
            }
            const auto copy = [&](uint32_t dst, uint32_t src, auto field) {
                const auto p = ball();
                g.write(p + dst, g.read<decltype(field)>(p + src));
            };
            copy(dir, offsetof(Ball, dir), uint16_t{});
            copy(curl, offsetof(Ball, curl), uint16_t{});
            copy(curlDir, offsetof(Ball, curlDir), uint8_t{});
            copy(speed, offsetof(Ball, speed), uint32_t{});
            f[0] = g.read<float>(ball() + offsetof(Ball, vy));
            g.write(ball() + vy, f[0]);
            copy(state, offsetof(Ball, state), uint8_t{});
            r.s32(a0, ball());
            g.write(r.u32(a0) + spin, g.read<uint32_t>(r.u32(a0) + offsetof(Ball, spin)));
            r.s32(v1, ball());
            r.s32(s1, r.u32(v1) + 0xEFC);
            r.s32(s3, r.u32(v1) + 0xFC);
            r.s32(s2, r.u32(v1) + 0x10BC);
            r.s32(s0, r.u32(v1) + offsetof(Ball, unk_47C));
            r.s32(s5, r.u32(v1) + 0x7FC);
            r.s32(s6, r.u32(v1) + offsetof(Ball, unk_B7C));
            if (!r(at)) return frame.leafReturn(0x28506C);
            for (;;)
            {
                // Prediction mode, one scaled tick. The last four arguments are
                // sign-extended pointers and a null pointer in the outgoing frame.
                const auto p = ball();
                f[1] = 1.0f;
                r.s32(a0, 1);
                r.s32(v0, p + spin);
                g.write64(g.sp(), r(v0));
                r.s32(v1, p + curl);
                g.write64(g.sp() + 8, r(v1));
                r.s32(v0, p + curlDir);
                g.write64(g.sp() + 16, r(v0));
                g.write64(g.sp() + 24, 0);
                r.s32(a1, p + state);
                r.s32(a2, p + speed);
                r.s32(a3, p + vy);
                r.s32(t0, p + xyz);
                r.s32(t1, p + xyz + 4);
                r.s32(t2, p + xyz + 8);
                r.s32(t3, p + dir);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32420));
                f[0] = g.read<float>(r.u32(v0));
                f[12] = ps2::mul(f[1], f[0]);
                PES6_CALL(0x285100, 0x284FC8);

                // Direction is a halfword. Only vertical speed loses its fraction.
                r.s32(s4, r.u32(s4) + 1);
                r.u64(v1, r.s(s4) < r.s(s7));
                g.write(r.u32(s1), g.read<uint16_t>(ball() + dir));
                r.s32(s1, r.u32(s1) + 2);
                g.write(r.u32(s3), g.read<uint32_t>(ball() + speed));
                r.s32(s3, r.u32(s3) + 4);
                g.write(r.u32(s2), ps2::truncToInt(g.read<float>(ball() + vy)));
                r.s32(s2, r.u32(s2) + 4);
                unsigned axis = 0;
                for (int out : {s0, s5, s6})
                {
                    r.s32(a0, ball());
                    f[0] = g.read<float>(r.u32(a0) + xyz + axis);
                    g.write(r.u32(out), f[0]);
                    r.s32(out, r.u32(out) + 4);
                    axis += 4;
                }
                if (!r(v1)) break;
                PES6_BACK(0x285040, 0x284F78);
            }
            return frame.leafReturn(0x28506C);
        }

        // 1CD6B0. Fixed-point atan2(-deltaZ, deltaX). A full turn is 65536.
        Result pitchBearing(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const bool left = int32_t(r.u32(a1)) < 0;
            const bool below = int32_t(r.u32(a0)) < 0;
            if (left) r.s32(a1, 0u - r.u32(a1));
            if (below) r.s32(a0, 0u - r.u32(a0));
            const bool steep = r.s(a1) < r.s(a0);
            r.u64(at, steep);
            if (left)
            {
                r.s32(a2, below ? (steep ? 5 : 4) : (steep ? 2 : 3));
                PES6_BACK(below ? 0x1CD76C : 0x1CD754, 0x1CD6C4);
            }
            else if (below)
            {
                r.s32(a2, steep ? 6 : 7);
                PES6_BACK(0x1CD734, 0x1CD6C8);
            }
            else r.u64(a2, steep);

            // Reduce to the first octant. The coincident case leaves HI/LO alone.
            if (steep)
            {
                r.u64(v0, r(a1));
                r.u64(a1, r(a0));
                r.u64(a0, r(v0));
            }
            if (!r(a1))
            {
                if (!r(a0))
                {
                    r.u64(v0, 0);
                    g.ret();
                    return Result::Done;
                }
                PES6_BACK(0x1CD774, 0x1CD6E4);
                r.s32(a1, 1);
            }

            // Scale both coordinates together before forming the 8-bit ratio.
            r.u64(at, r.s(a0) < 0x1000000);
            while (!r(at))
            {
                r.s32(a0, int32_t(r.u32(a0)) >> 1);
                r.s32(a1, int32_t(r.u32(a1)) >> 1);
                r.u64(at, r.s(a0) < 0x1000000);
                if (r(at)) break;
                PES6_BACK(0x1CD714, 0x1CD700);
            }
            const int64_t numerator = int32_t(r.u32(a0) << 8);
            const int64_t divisor = int32_t(r.u32(a1));
            c->lo = divisor ? int32_t(numerator / divisor) : (numerator < 0 ? 1 : -1);
            c->hi = divisor ? numerator % divisor : numerator;
            r.u64(at, r(a2) < 7);
            r.s32(a0, g.read<int16_t>(0x3D2670 + 2 * uint32_t(c->lo)));

            // Reflect the table angle about the nearest axis. Octant seven is
            // the default arm and alone explicitly masks the result to 16 bits.
            if (!r(at))
            {
                r.s32(v1, 65536);
                r.s32(v0, (0u - r.u32(a0)) & 65535);
            }
            else
            {
                r.s32(v1, 0x3D2880);
                r.s32(v0, g.read<uint32_t>(r.u32(v1) + 4 * r.u32(a2)));
                const auto angle = r.u32(a0);
                switch (r.u32(v0))
                {
                case 0x1CD7C8: r.s32(v0, angle); break;
                case 0x1CD7D4: r.s32(v1, 16384); r.s32(v0, 16384 - angle); break;
                case 0x1CD7E8: r.s32(v0, 16384 + angle); break;
                case 0x1CD7F8: r.s32(v1, 32768); r.s32(v0, 32768 - angle); break;
                case 0x1CD80C: r.s32(v0, 32768 + angle); break;
                case 0x1CD820: r.s32(v1, 49152); r.s32(v0, 49152 - angle); break;
                case 0x1CD834: r.s32(v0, 49152 + angle); break;
                default:
                    c->pc = r.u32(v0);
                    if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0x1CD7C0, 0,
                                                     PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                        return Result::Resumed;
                    r.s32(v0, int16_t(r.u32(a0)));
                    break;
                }
            }
            g.ret();
            return Result::Done;
        }

        // 1398B0. Reserve space for match draw packets. A 768 KiB arena is
        // followed by 256 {packet start, VIF1 mark} pairs and five control words.
        Result allocGraphicsRing(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t arena = 0x43C880, tags = arena + 0xC0000;
            constexpr uint32_t head = tags + 0x800, tail = head + 4, serial = head + 8;
            constexpr uint32_t cursor = head + 12, limit = head + 16, page = 0x500000;
            const auto word = [&](uint32_t p) { return g.read<uint32_t>(p); };
            const auto packet = [&](uint32_t i) { return word(tags + i * 8); };
            const auto mark = [&](uint32_t pc) {
                c->pc = pc;
                return g.rt()->Load32(g.rdram(), c, 0x10003C30);
            };

            // No saved ra. Each of the 17 spilled page bases includes v0's
            // incoming high half, also picked up by t7 on the slow paths.
            const auto sp = g.sp() - 416;
            if ((sp & 15) || !Guest::isPlainRam(sp, 416)) return Result::Declined;
            r.s32(spr, sp);
            for (int i = 0; i <= 8; ++i)
                g.write128(sp + 16 * i, g.reg128(i == 8 ? s8 : s0 + i));
            r.s32(s5, (r.u32(a0) + 127) & ~127u);
            for (int reg : {v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, s8})
                r.s32(reg, page);
            for (unsigned off = 144; off < 416; off += 16)
                g.write128(sp + off, g.reg128(v0));
            r.s32(s3, arena);
            r.s32(s4, tags);
            r.s32(t9, tags + 4);

            for (;;)
            {
                // Return the old cursor. The next packet also starts on a 128-byte boundary.
                r.s32(v0, word(cursor));
                r.s32(s0, word(limit));
                r.s32(t7, r.u32(s0) - r.u32(v0));
                r.u64(at, r.s(t7) < r.s(s5));
                if (!r(at))
                {
                    r.s32(a0, r.u32(v0) + r.u32(s5));
                    g.write(cursor, r.u32(a0));
                    break;
                }

                // Blocked by an older packet. Retire completed tags using one
                // sample of MARK, retrying the allocation with the new limit.
                if (r(s0) != tags)
                {
                    SET_GPR_VEC(c, t7, g.read<__m128i>(sp + 400));
                    r.s32(v0, 0x10000000);
                    r.s32(s1, 0xC0000);
                    r.s32(v0, mark(0x1399FC));
                    r.s32(s0, word(tail));
                    for (bool initial = true; ; initial = false)
                    {
                        r.s32(t7, arena + 8 * r.u32(s0));
                        r.s32(s1, word(r.u32(t7) + 0xC0004));
                        r.u64(at, r.s(v0) < r.s(s1));
                        if (r(at)) break;
                        // The first failed test falls through into the increment.
                        if (!initial) PES6_BACK(0x139A40, 0x139A20);
                        r.s32(s0, (r.u32(s0) + 1) & 255);
                    }
                    const bool empty = word(head) == r.u32(s0);
                    g.write(tail, r.u32(s0));
                    if (!empty)
                    {
                        r.s32(s0, r.u32(t7) + 0xC0000);
                        r.s32(t7, word(r.u32(s0)));
                        r.s32(v0, word(cursor));
                    }
                    const bool blocked = !empty && r(t7) >= r(v0);
                    r.s32(v0, page);
                    g.write(limit, blocked ? r.u32(t7) : tags);
                    PES6_BACK(blocked ? 0x139A78 : 0x139A84, 0x1399B8);
                    continue;
                }

                // End of arena. An unused current tag can be moved to the start.
                SET_GPR_VEC(c, t7, g.read<__m128i>(sp + 336));
                r.s32(at, 0xC0000);
                r.s32(s0, tags + 8 * word(head));
                r.s32(t7, word(r.u32(s0)));
                if (r(v0) == r(t7))
                {
                    g.write(r.u32(s0), arena);
                    r.s32(t7, word(tail));
                    const bool empty = word(head) == r.u32(t7);
                    g.write(cursor, arena);
                    if (!empty) r.s32(t7, packet(r.u32(t7)));
                    r.s32(v0, page);
                    g.write(limit, empty ? tags : r.u32(t7));
                    PES6_BACK(empty ? 0x139B7C : 0x139B6C, 0x1399B8);
                    continue;
                }

                // Wrap a nonempty packet. A full tag queue must yield until
                // the consumer advances, with a fresh MARK on each retry.
                g.write(cursor, tags);
                r.s32(s2, (word(head) + 1) & 255);
                g.write(cursor, arena);
                r.s32(t7, packet(word(tail)));
                r.s32(v0, page);
                g.write(limit, r.u32(t7));
                PES6_BACK(0x139BB0, 0x139AD0);
                r.s32(s7, word(tail));
                if (r(s2) == r(s7))
                {
                    r.s32(t8, word(head));
                    r.s32(t7, word(cursor));
                    for (;;)
                    {
                        r.s32(v0, 0x10000000);
                        r.s32(s1, mark(0x139AF4));
                        r.s32(s6, r.u32(s7) * 8);
                        r.s32(s0, arena + r.u32(s6));
                        r.s32(v0, word(tags + r.u32(s6) + 4));
                        r.u64(at, r.s(s1) < r.s(v0));
                        while (!r(at))
                        {
                            r.s32(s7, (r.u32(s7) + 1) & 255);
                            r.s32(s6, r.u32(s7) * 8);
                            r.s32(v0, word(tags + r.u32(s6) + 4));
                            r.u64(at, r.s(s1) < r.s(v0));
                            if (!r(at)) PES6_BACK(0x139B30, 0x139B18);
                        }
                        g.write(tail, r.u32(s7));
                        if (r(t8) != r(s7)) r.s32(s0, packet(r.u32(s7)));
                        if (r(t8) == r(s7) || r(s0) < r(t7))
                        {
                            r.s32(v0, page);
                            g.write(limit, tags);
                            PES6_BACK(0x139C34, 0x139BE8);
                        }
                        else
                        {
                            r.u64(v0, 0);
                            g.write(limit, r.u32(s0));
                        }
                        r.s32(s7, word(tail));
                        if (r(s2) != r(s7)) break;
                        PES6_BACK(0x139BEC, 0x139AF0);
                    }
                }

                // Publish the new tag before retrying the space check.
                r.s32(s0, word(cursor));
                r.s32(s1, arena + r.u32(s2) * 8);
                g.write(head, r.u32(s2));
                r.s32(v0, tags + r.u32(s2) * 8);
                g.write(r.u32(v0), r.u32(s0));
                r.s32(t7, word(serial) + 1);
                g.write(serial, r.u32(t7));
                g.write(r.u32(v0) + 4, r.u32(t7));
                PES6_BACK(0x139C28, 0x1399B8);
            }
            for (int i = 8; i >= 0; --i)
                SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + 16 * i));
            r.s32(spr, sp + 416);
            c->branch_pc = 0x139C64;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        enum PlayerField : uint32_t {
            actorId = 0, info = 4, slot = 0x11, team = 0x12, side = 0x13,
            speed = 0x1C, contactTimer = 0x25, facing = 0x26, travel = 0x28,
            movementMode = 0x66, posX = 0xE0, posZ = 0xE8
        };
        constexpr uint32_t actors = 0x58E5B0, actorStride = 0x240;

        void truncate(Regs r, int dst, int fp, float value)
        {
            const int32_t n = ps2::truncToInt(value);
            r.c->f[fp] = std::bit_cast<float>(n);
            r.s32(dst, n);
        }

        // Test a pair's body centres, then bone 16 for certain extended poses.
        // On a miss go straight to the next pair. A hit leaves distance in s1
        // and the separation axis (first towards second) in s0.
        Result contactAxis(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            const auto first = r.u32(s5), second = r.u32(s3);
            constexpr unsigned poses[] = {116, 112, 961, 657, 382, 161, 160, 156, 557, 405};
            r.s32(v0, g.read<uint16_t>(g.read<uint32_t>(first + info) + 0x30));
            bool extendFirst = false, extendSecond = false;
            for (int i = 0; i < 10; ++i)
            {
                r.s32(t4 - i, poses[i]);
                if (r(v0) == poses[i]) { extendFirst = true; break; }
            }
            if (!extendFirst)
            {
                r.s32(v0, g.read<uint16_t>(r.u32(t5) + 0x30));
                for (auto pose : poses) extendSecond |= r(v0) == pose;
            }
            f[1] = g.read<float>(first + posZ);
            f[3] = g.read<float>(first + posX);
            f[0] = ps2::sub(f[1], g.read<float>(second + posZ));
            f[2] = ps2::sub(f[3], g.read<float>(second + posX));
            FPU_SET_ACC(c, ps2::mul(f[0], f[0]));
            f[12] = ps2::add(c->f_acc, ps2::mul(f[2], f[2]));
            PES6_CALL(0x1CD9E0, extendFirst ? 0xAFC3E4 : extendSecond ? 0xAFC1A8 : 0xAFC290);
            truncate(r, s1, 0, f[0]);
            r.u64(at, r(s1) < 137);
            if (r(at))
            {
                r.u64(a0, r(s5));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B33F0, extendFirst ? 0xAFC4A8 : extendSecond ? 0xAFC268 : 0xAFC2B4);
                r.s32(s0, r.u32(v0) & 65535);
                if (extendFirst) PES6_BACK(0xAFC4B0, 0xAFC2C0);
            }
            else if (extendFirst || extendSecond)
            {
                // Bone world position is shared scratch. Use the integer square
                // for contact and the original float coordinates for its angle.
                constexpr uint32_t boneX = 0x591E6C, boneZ = boneX + 8;
                r.u64(a0, r(extendFirst ? s5 : s3));
                r.s32(a1, 16);
                PES6_CALL(0x27D0B0, extendFirst ? 0xAFC408 : 0xAFC1CC);
                r.s32(v1, 0x590000);
                r.s32(v0, 0x590000);
                truncate(r, a1, 1, g.read<float>(boneX));
                truncate(r, a2, 0, g.read<float>(boneZ));
                r.u64(a0, r(extendFirst ? s3 : s5));
                PES6_CALL(0x9B33A0, extendFirst ? 0xAFC430 : 0xAFC1F4);
                const bool high = int32_t(r.u32(v0)) < 0;
                if (high)
                {
                    r.s32(v1, (r.u32(v0) >> 1) | (r.u32(v0) & 1));
                    r.s32(v0, r.u32(v0) & 1);
                }
                const auto square = r.u32(high ? v1 : v0);
                f[0] = std::bit_cast<float>(square);
                f[12] = ps2::fromInt(square);
                if (high) f[12] = ps2::add(f[12], f[12]);
                PES6_CALL(0x1CD9E0, extendFirst ? 0xAFC464 : 0xAFC228);
                truncate(r, s1, 0, f[0]);
                r.u64(at, r(s1) < 137);
                if (!r(at))
                {
                    if (extendFirst) PES6_BACK(0xAFC47C, 0xAFC38C);
                    return Result::Done;
                }
                r.s32(v0, 0x590000);
                f[12] = g.read<float>(boneX);
                f[13] = g.read<float>(boneZ);
                if (extendFirst)
                {
                    r.s32(v1, 0x590000);
                    f[14] = g.read<float>(second + posX);
                    f[15] = g.read<float>(second + posZ);
                    PES6_CALL(0x9B34C0, 0xAFC498);
                }
                else
                {
                    r.u64(a0, r(s5));
                    PES6_CALL(0x9B3480, 0xAFC258);
                }
                r.s32(s0, r.u32(v0) & 65535);
                if (extendFirst) PES6_BACK(0xAFC4A0, 0xAFC2C0);
            }
            return Result::Done;
        }

        // Attribute +6C (low seven bits) and the two directional contact
        // tests determine how much of the overlap each player absorbs.
        Result contactBias(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const auto rating = [&](int player, bool split = false) {
                const auto p = r.u32(player);
                const auto teamScale = 15 * g.read<uint8_t>(p + team);
                const auto squad = 0x592980 + (7 * teamScale << 8);
                const auto index = g.read<uint8_t>(p + slot);
                if (split)
                {
                    r.s32(a3, teamScale);
                    r.s32(a2, 7 * teamScale << 8);
                    r.s32(v1, 15 * index);
                }
                else
                {
                    r.s32(a2, 7 * teamScale);
                    r.s32(v1, squad);
                }
                r.s32(v0, g.read<uint8_t>(squad + 0x348 * index + 0x6C));
                r.s32(a0, r.u32(v0) & 127);
                r.s32(a1, 50);
            };
            // Only opponents acquire the three-tick contact timer.
            if (g.read<uint8_t>(r.u32(s5) + side) != g.read<uint8_t>(r.u32(s3) + side))
            {
                rating(s5);
                PES6_CALL(0x288670, 0xAFC318);
                r.s32(s2, r.u32(v0) - 20);
                rating(s3);
                PES6_CALL(0x288670, 0xAFC36C);
                r.u64(at, r.s(v0) < r.s(s2));
                if (!r(at)) g.write<uint8_t>(r.u32(s5) + contactTimer, 3);
                else
                {
                    rating(s3);
                    PES6_CALL(0x288670, 0xAFC4FC);
                    r.s32(s2, r.u32(v0) - 20);
                    rating(s5);
                    PES6_CALL(0x288670, 0xAFC550);
                    r.u64(at, r.s(v0) < r.s(s2));
                    if (!r(at)) g.write<uint8_t>(r.u32(s3) + contactTimer, 3);
                }
            }

            // Start with half the overlap plus two. Bias is in thousandths.
            r.s32(s6, ((136u - r.u32(s1)) >> 1) + 2);
            rating(s3, true);
            PES6_CALL(0x288670, 0xAFC898);
            r.u64(s2, r(v0));
            rating(s5);
            PES6_CALL(0x288670, 0xAFC8EC);
            r.s32(v1, r.u32(s2) - r.u32(v0));
            r.s32(v0, r.u32(v1) * 4);
            r.s32(s2, r.u32(v0) + r.u32(v1));
            r.u64(a0, r(s3));
            r.u64(a1, r(s5));
            PES6_CALL(0xAFBB00, 0xAFC904);
            r.s32(v1, r(v0) == 2 ? 2 : 1);
            if (r(v0) == 1 || r(v0) == 2)
            {
                r.s32(s2, r.u32(s2) + (r(v0) == 2 ? 500 : 1000));
                PES6_BACK(r(v0) == 2 ? 0xAFC910 : 0xAFC91C, r(v0) == 2 ? 0xAFC584 : 0xAFC570);
                r.u64(at, r.s(s2) < 801);
                if (!r(at)) r.s32(s2, 800);
            }
            else
            {
                r.u64(a0, r(s5));
                PES6_BACK(0xAFC924, 0xAFC598);
                r.u64(a1, r(s3));
                PES6_CALL(0xAFBB00, 0xAFC598);
                r.s32(v1, r(v0) == 2 ? 2 : 1);
                if (r(v0) == 1 || r(v0) == 2)
                {
                    r.s32(s2, r.u32(s2) - (r(v0) == 2 ? 500 : 1000));
                    r.u64(at, r.s(s2) < -800);
                    if (r(at)) r.s32(s2, -800);
                }
            }
            return Result::Done;
        }

        // Move one player away from the other. The second player gets the
        // complementary weight. Runners deflect along a corrected axis.
        template<bool first>
        Result separatePlayer(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            constexpr int self = first ? s5 : s3, other = first ? s3 : s5;
            const auto p = r.u32(self), q = r.u32(other), sp = g.sp();
            const auto heading = [&](uint32_t actor) { return g.read<uint16_t>(actor + travel); };
            const auto velocity = [&](uint32_t actor) { return g.read<uint32_t>(actor + speed); };
            r.s32(a0, g.read<uint16_t>(p + facing));
            r.s32(a1, heading(p));
            PES6_CALL(0x9B30B0, first ? 0xAFC5E8 : 0xAFC710);
            r.u64(at, (r.u32(v0) & 65535) < 33);
            bool running = false;
            if (r(at))
            {
                r.s32(a0, velocity(p));
                r.u64(at, r.s(a0) < 4353);
                running = !r(at);
                if (r(at))
                {
                    const auto anim = g.read<uint32_t>(p + info);
                    const auto clip = g.read<uint32_t>(anim + 4);
                    r.s32(v1, g.read<uint8_t>(clip + 13) >> 1);
                    if (r(v1) != 9 && r(v1) != 10)
                    {
                        r.u64(at, r.s(a0) < 2049);
                        running = !r(at);
                    }
                }
            }

            // The unsigned reciprocal multiply divides by 1000 (2000 for
            // runners). Both signed halves of its product survive the calls.
            const uint32_t weight = first ? 1000 + r.u32(s2) : 1000 - r.u32(s2);
            const uint32_t weighted = r.u32(s6) * weight;
            const uint64_t product = 0x10624DD3ull * weighted;
            c->lo = int32_t(product);
            c->hi = int32_t(product >> 32);
            const auto amount = uint32_t(c->hi) >> (running ? 7 : 6);
            if (first)
            {
                r.s32(s8, r.u32(s0) & 65535);
                g.write<uint32_t>(sp + 240, 32768);
                r.s32(v0, r.u32(s8) + 32768);
            }
            if (!running)
            {
                // A nearly stationary player takes only half the normal push.
                constexpr int push = first ? s4 : s2;
                if (first)
                {
                    g.write<uint16_t>(sp + 208, r(v0));
                    r.s32(v1, velocity(p));
                }
                else
                {
                    r.u64(v1, c->hi);
                    r.s32(v0, velocity(p));
                }
                r.u64(at, r.s(first ? v1 : v0) < 256);
                r.s32(push, r(at) ? amount / 2 : amount);
                if (r(at)) r.u64(v0, r(push));
                const auto axis = [&]() -> uint64_t { return first ? g.read<uint16_t>(sp + 208) : r(s0); };
                r.u64(a0, axis());
                r.u64(a1, r(push));
                PES6_CALL(0xBBB990, first ? 0xAFC6BC : 0xAFC7D0);
                f[1] = ps2::fromInt(int32_t(r.u32(v0)));
                f[0] = ps2::add(g.read<float>(p + posX), f[1]);
                r.u64(a0, axis());
                r.u64(a1, r(push));
                g.write(p + posX, f[0]);
                PES6_CALL(0xBBB9C0, first ? 0xAFC6DC : 0xAFC7F0);
                f[1] = ps2::fromInt(int32_t(r.u32(v0)));
                f[0] = ps2::add(g.read<float>(p + posZ), f[1]);
                r.u64(a2, axis());
                r.u64(a0, r(self));
                r.u64(a1, r(other));
                r.u64(a3, r(s1));
                g.write(p + posZ, f[0]);
                PES6_CALL(0xAFCBF0, first ? 0xAFC704 : 0xAFC818);
                return Result::Done;
            }

            // Compare travel headings. For a crossing run, either turn away
            // from the opponent's path or constrain the push relative to ours.
            if (first)
            {
                r.u64(v1, c->hi);
                g.write128(sp + 192, g.reg128(v0));
                g.write(sp + 256, amount);
                r.s32(s4, r.u32(v0) & 65535);
            }
            else
            {
                r.s32(v1, weighted);
                r.u64(v0, c->hi);
                r.s32(s4, r.u32(s0) & 65535);
                r.s32(s6, amount);
            }
            r.s32(a0, heading(r.u32(s5)));
            r.s32(a1, heading(r.u32(s3)));
            PES6_CALL(0x9B30B0, first ? 0xAFC96C : 0xAFCAAC);
            const auto crossing = r.u32(v0) & 65535;
            if (first)
            {
                r.s32(v0, crossing);
                g.write128(sp + 176, g.reg128(v0));
            }
            else r.s32(s2, crossing);
            r.u64(v0, crossing < 48);
            if (!r(v0))
            {
                r.u64(a0, r(s0));
                r.s32(a1, heading(p));
                PES6_CALL(0x9B30B0, first ? 0xAFC98C : 0xAFCAC8);
                const auto offset = r.u32(v0) & 65535;
                if (first) r.u64(at, offset < 33);
                bool turn = first ? offset < 33 : offset >= 96;
                if (turn)
                {
                    if (first) SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 176));
                    r.u64(at, crossing < 97);
                    if (r(at)) r.u64(at, int32_t(velocity(q)) < 2049);
                    else turn = false;
                    turn = turn && !r(at);
                }
                if (turn)
                {
                    if (first)
                    {
                        r.s32(v0, heading(q) + 32768);
                        r.s32(a0, r.u32(v0) & 65535);
                        r.u64(a1, r(s4));
                        r.s32(a2, 8192);
                    }
                    else
                    {
                        r.s32(v1, heading(q));
                        r.s32(v0, r.u32(v1) + g.read<uint32_t>(sp + 240));
                        r.u64(a0, r(s0));
                        r.s32(a1, r.u32(v0) & 65535);
                        r.s32(a2, 12288);
                    }
                    PES6_CALL(0x9B32D0, first ? 0xAFC9E8 : 0xAFCB1C);
                    r.s32(s4, r.u32(v0) & 65535);
                }
                else
                {
                    r.s32(a1, heading(p));
                    r.u64(a0, r(first ? s4 : s0));
                    r.s32(a2, 14336);
                    r.s32(v1, (r.u32(a1) - r.u32(first ? s4 : s8)) & 65535);
                    r.s32(v0, first ? 32769 : g.read<uint32_t>(sp + 240));
                    r.u64(a3, first ? r.s(v1) < r.s(v0) : r.s(v1) <= r.s(v0));
                    PES6_CALL(0x9B3190, first ? 0xAFCA78 : 0xAFCBA8);
                    r.s32(s4, r.u32(v0) & 65535);
                    PES6_BACK(first ? 0xAFCA80 : 0xAFCBB0, first ? 0xAFC9F4 : 0xAFCB28);
                }
            }

            // Project the deflection on X/Z, but notify contact along the
            // original axis. Keep the first component in f20 across the call.
            const auto push = [&]() -> uint64_t { return first ? g.read<uint32_t>(sp + 256) : r(s6); };
            r.u64(a0, r(s4));
            r.u64(a1, push());
            PES6_CALL(0xBBB990, first ? 0xAFC9F8 : 0xAFCB2C);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[20] = ps2::fromInt(int32_t(r.u32(v0)));
            r.u64(a0, r(s4));
            r.u64(a1, push());
            PES6_CALL(0xBBB9C0, first ? 0xAFCA0C : 0xAFCB40);
            f[1] = ps2::fromInt(int32_t(r.u32(v0)));
            r.u64(a0, r(self));
            r.u64(a1, r(other));
            r.u64(a3, r(s1));
            if (first)
            {
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 192));
                r.s32(a2, r.u32(v0) & 65535);
            }
            else r.u64(a2, r(s0));
            g.write(p + posX, ps2::add(g.read<float>(p + posX), f[20]));
            f[0] = ps2::add(g.read<float>(p + posZ), f[1]);
            g.write(p + posZ, f[0]);
            PES6_CALL(0xAFCBF0, first ? 0xAFCA44 : 0xAFCB74);
            if (first)
            {
                r.s32(a1, heading(q));
                PES6_BACK(0xAFCA4C, 0xAFC710);
            }
            else
            {
                r.u64(a0, r(s3));
                PES6_BACK(0xAFCB7C, 0xAFC824);
            }
            return Result::Done;
        }

        // AFBFD0. After the action update, age contact timers and separate
        // each eligible pair once, in actor order. The outer count lives in RAM.
        Result resolvePlayerOverlaps(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 272, 160, 9, 1};
            if (!frame.enter()) return Result::Declined;
            r.s32(a1, actors);
            r.u64(a0, 0);
            for (;;)
            {
                r.s32(v1, g.read<uint8_t>(r.u32(a1) + contactTimer));
                if (r(v1))
                {
                    r.s32(v1, r.u32(v1) - 1);
                    g.write<uint8_t>(r.u32(a1) + contactTimer, r(v1));
                    PES6_BACK(0xAFC3BC, 0xAFC018);
                }
                r.s32(a0, r.u32(a0) + 1);
                r.u64(at, r.s(a0) < 23);
                r.s32(a1, r.u32(a1) + actorStride);
                if (!r(at)) break;
                PES6_BACK(0xAFC024, 0xAFC00C);
            }
            const auto count = g.sp() + 224;
            g.write<uint32_t>(count, 0);
            r.s32(s5, actors);
            for (;;)
            {
                const auto p = r.u32(s5);
                if (g.read<uint8_t>(g.read<uint32_t>(p + info) + 0x2C))
                {
                    r.s32(a0, 255);
                    if (g.read<uint8_t>(p + movementMode) != 255)
                    {
                        r.s32(a1, g.read<uint8_t>(p + actorId) + 1);
                        if (r(a1) == 255) r.s32(a1, 1);
                        r.s32(a0, r.u32(a1) * actorStride);
                        r.s32(s3, actors + r.u32(a0));
                        r.s32(s7, g.read<uint8_t>(r.u32(s3) + actorId));
                        r.u64(at, r.s(s7) < 23);
                        while (r(at))
                        {
                            r.s32(t5, g.read<uint32_t>(r.u32(s3) + info));
                            bool hit = false;
                            r.s32(v1, g.read<uint8_t>(r.u32(t5) + 0x2C));
                            if (r(v1))
                            {
                                r.s32(a0, g.read<uint8_t>(r.u32(s3) + movementMode));
                                r.s32(v1, 255);
                                if (r(a0) != 255)
                                {
                                    if (contactAxis(g) == Result::Resumed) return Result::Resumed;
                                    hit = r(s1) < 137;
                                }
                            }
                            if (hit)
                            {
                                if (contactBias(g) == Result::Resumed ||
                                    separatePlayer<true>(g) == Result::Resumed ||
                                    separatePlayer<false>(g) == Result::Resumed) return Result::Resumed;
                                // Charge both players for the contact.
                                r.u64(a0, r(s3));
                                r.s32(a1, -200);
                                PES6_CALL(0xA99360, 0xAFC824);
                                r.u64(a0, r(s5));
                                r.s32(a1, -200);
                                PES6_CALL(0xA99360, 0xAFC830);
                            }
                            r.s32(s7, r.u32(s7) + 1);
                            if (hit) PES6_BACK(0xAFC838, 0xAFC390);
                            r.u64(at, r.s(s7) < 23);
                            r.s32(s3, r.u32(s3) + actorStride);
                            if (r(at)) PES6_BACK(0xAFC394, 0xAFC090);
                        }
                    }
                }
                const auto next = g.read<uint32_t>(count) + 1;
                g.write(count, next);
                r.u64(v1, int32_t(next) < 22);
                r.s32(s5, r.u32(s5) + actorStride);
                if (!r(v1)) break;
                PES6_BACK(0xAFC3AC, 0xAFC038);
            }
            return frame.leafReturn(0xAFCBE0);
        }

        // 953400. Eight directional penalties for the CPU restart/possession
        // logic. The frame holds seven {range, half-angle, cost} triples at
        // +256 and the maximum penalty per 45-degree sector at +352.
        constexpr uint32_t velX = 0xF0, velZ = 0xF8, bearings = 0x128, distances = 0x158;
        constexpr uint32_t owner = 0x591E4C, firstChaser = 0x591E4F;

        void product64(R5900Context *c, uint64_t value)
        {
            c->lo = int32_t(value);
            c->hi = int32_t(value >> 32);
        }

        // Interpolate the cone and cost between adjacent distance bands.
        // s3 is the difference from the sector centre. Only the inner cone
        // can raise the score, but the outer falloff still calls the interpolator.
        Result scoreSector(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            const auto sp = g.sp();
            r.s32(v0, g.read<uint16_t>(sp + 208));
            r.s32(a0, g.read<uint16_t>(sp + 240));
            r.u64(a1, r(v0));
            PES6_CALL(0x9B3070, 0x953990);
            r.s32(s3, r.u32(v0) & 65535);
            r.u64(s0, 0);
            r.s32(a1, 1);
            r.s32(a0, sp + 268);
            for (;;)
            {
                r.s32(v1, g.read<uint32_t>(r.u32(a0)));
                r.s32(v0, g.read<uint32_t>(sp + 192));
                r.u64(at, r(v0) < r(v1));
                if (r(at))
                {
                    const auto band = sp + 256 + 12 * r.u32(a1);
                    r.s32(s2, band);
                    r.s32(a1, g.read<uint32_t>(band - 12));
                    const auto into = r.u32(v0) - r.u32(a1);
                    r.s32(a0, 5 * into);
                    r.s32(v0, r.u32(v1) - r.u32(a1));
                    r.s32(v1, 100 * into);
                    c->lo = r(v0) ? int32_t(r.u32(v1) / r.u32(v0)) : -1;
                    c->hi = int32_t(r(v0) ? r.u32(v1) % r.u32(v0) : r.u32(v1));
                    r.u64(s7, c->lo);
                    const auto interpolate = [&](uint32_t field) {
                        f[2] = g.read<float>(band - 12 + field);
                        f[1] = g.read<float>(band + field);
                        f[0] = std::bit_cast<float>(r.u32(s7));
                        f[12] = ps2::fromInt(std::bit_cast<int32_t>(f[2]));
                        f[13] = ps2::fromInt(std::bit_cast<int32_t>(f[1]));
                        f[14] = ps2::fromInt(int32_t(r.u32(s7)));
                    };
                    interpolate(4);
                    PES6_CALL(0x9835C0, 0x953A18);
                    f[1] = std::bit_cast<float>(0x4F000000u);
                    const bool high = r.compare(FPU_C_OLE_S(f[1], f[0]));
                    r.s32(v0, high ? 0x80000000u : 0x4F000000u);
                    r.s32(v1, uint16_t(ps2::truncToInt(high ? ps2::sub(f[0], f[1]) : f[0])));
                    r.u64(s0, r(v1));
                    interpolate(8);
                    PES6_CALL(0x9835C0, 0x953A7C);
                    truncate(r, s2, 0, f[0]);
                    r.s32(a0, r.u32(s0) & 65535);
                    r.s32(v1, r.u32(s3) & 65535);
                    const bool inner = r(v1) < r(a0);
                    r.s32(v0, r.u32(a0) + 4096);
                    if (!inner) r.u64(at, r(v1) < r(v0));
                    if (inner || r(at))
                    {
                        if (!inner) r.s32(v1, r.u32(v1) + 4096);
                        const auto scaled = r.u32(v1) * (inner ? 20 : 80);
                        c->lo = r(a0) ? int32_t(scaled / r.u32(a0)) : -1;
                        c->hi = r(a0) ? scaled % r.u32(a0) : scaled;
                        f[1] = std::bit_cast<float>(r.u32(s2));
                        f[12] = ps2::fromInt(int32_t(r.u32(s2)));
                        f[13] = 0;
                        r.s32(v0, uint32_t(c->lo) + (inner ? 0 : 20));
                        f[0] = std::bit_cast<float>(r.u32(v0));
                        f[14] = ps2::fromInt(int32_t(r.u32(v0)));
                        PES6_CALL(0x9835C0, inner ? 0x95412C : 0x953ADC);
                        truncate(r, s2, 0, f[0]);
                        if (inner) PES6_BACK(0x95413C, 0x953AF0);
                    }
                    if (!r(s2)) r.s32(s2, 1);
                    break;
                }
                r.s32(a1, r.u32(a1) + 1);
                r.u64(v0, r.s(a1) < 7);
                r.s32(a0, r.u32(a0) + 12);
                if (!r(v0)) break;
                PES6_BACK(0x953B08, 0x9539A8);
            }
            r.s32(v1, r.u32(s3) & 65535);
            r.u64(at, r(v1) < (r.u32(s0) & 65535));
            if (r(at))
            {
                r.s32(v0, g.read<uint32_t>(r.u32(s6)));
                r.u64(at, r.s(v0) < r.s(s2));
                if (r(at)) g.write(r.u32(s6), r.u32(s2));
            }
            return Result::Done;
        }

        // Project a dangerous opponent. Close players use current positions,
        // intermediate ones half the horizon, distant ones the whole horizon.
        Result scoreOpponent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            const auto sp = g.sp(), p = r.u32(s1), q = r.u32(s5);
            const auto id = [&] { return g.read<uint8_t>(q); };
            const auto range = [&] { return g.read<uint32_t>(p + distances + 4 * id()); };
            const auto bearing = [&] { return g.read<uint16_t>(p + bearings + 2 * id()); };
            r.s32(v1, 0x591E00 + 2 * (g.read<uint8_t>(p + side) ^ 1));
            r.s32(a0, id());
            bool priority = r(a0) == g.read<uint8_t>(r.u32(v1) + 79) ||
                            r(a0) == g.read<uint8_t>(r.u32(v1) + 80);
            if (!priority)
            {
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 176));
                priority = r(a0) == r(v0) || !g.read<uint8_t>(q + 0x10);
            }
            if (priority)
            {
                r.s32(v0, range());
                r.u64(s0, r(v0) < 0x24000 ? 2 : 1);
                r.u64(at, r(v0) < 0x10000);
                if (r(at)) r.u64(s0, 0);
                PES6_BACK(r(at) ? 0x954104 : 0x9540FC, 0x95370C);
            }
            else
            {
                r.s32(v1, g.read<uint8_t>(p));
                r.s32(v0, g.read<uint8_t>(owner));
                if (r(v1) != r(v0)) return Result::Done;
                r.u64(s0, 0);
            }
            r.u64(a0, r(s5));
            PES6_CALL(0xBDB8B0, 0x95370C);
            if (!r(v0)) return Result::Done;
            r.s32(v1, r.u32(s0) & 255);
            if (!r(v1))
            {
                f[22] = g.read<float>(q + posX);
                f[21] = g.read<float>(q + posZ);
                r.s32(v0, range());
            }
            else
            {
                // Preserve both the last ADDAs and the unsigned second square.
                const bool full = r(v1) == 1;
                const auto advance = [&](uint32_t actor, uint32_t axis, float divisor) {
                    const auto delta = ps2::mul(g.read<float>(actor + axis + 16), f[20]);
                    return g.fdiv(delta, divisor);
                };
                if (full)
                {
                    f[3] = 2;
                    f[6] = 0;
                    f[7] = g.read<float>(q + velX);
                    f[2] = advance(p, posX, f[3]);
                    f[1] = ps2::add(g.read<float>(p + posX), f[2]);
                    FPU_SET_ACC(c, ps2::add(f[6], g.read<float>(q + posX)));
                    f[22] = ps2::add(c->f_acc, ps2::mul(f[7], f[20]));
                    r.s32(v0, ps2::truncToInt(ps2::sub(f[1], f[22])));
                    f[4] = g.read<float>(q + posZ);
                    f[5] = g.read<float>(q + velZ);
                    f[1] = advance(p, posZ, f[3]);
                    FPU_SET_ACC(c, ps2::add(f[6], f[4]));
                    f[21] = ps2::add(c->f_acc, ps2::mul(f[5], f[20]));
                    f[0] = ps2::add(g.read<float>(p + posZ), f[1]);
                }
                else
                {
                    f[5] = 2;
                    f[4] = 4;
                    f[22] = ps2::add(g.read<float>(q + posX), advance(q, posX, f[5]));
                    f[21] = ps2::add(g.read<float>(q + posZ), advance(q, posZ, f[5]));
                    f[3] = advance(p, posX, f[4]);
                    f[1] = advance(p, posZ, f[4]);
                    f[2] = ps2::add(g.read<float>(p + posX), f[3]);
                    f[0] = ps2::add(g.read<float>(p + posZ), f[1]);
                    truncate(r, v0, 2, ps2::sub(f[2], f[22]));
                }
                truncate(r, v1, 0, ps2::sub(f[0], f[21]));
                const int64_t dx = int32_t(r.u32(v0));
                const uint64_t dz = r.u32(v1);
                product64(c, uint64_t(dx * dx) + dz * dz);
                r.u64(v0, c->lo);
            }
            r.u64(at, r(v0) < 0x1440000);
            if (!r(at)) return Result::Done;
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[12] = ps2::fromInt(int32_t(r.u32(v0)));
            PES6_CALL(0x1CD9E0, 0x95388C);
            truncate(r, v0, 0, f[0]);
            r.u64(at, r(v0) < 512);
            g.write(sp + 192, r.u32(v0));
            if (r(at))
            {
                f[0] = 2;
                f[20] = g.fdiv(f[23], f[0]);
            }
            else f[20] = FPU_MOV_S(f[23]);

            // Increase effective range for opponents facing away from the player.
            r.s32(v0, p + 2 * id());
            r.s32(a1, bearing());
            r.s32(a0, g.read<uint16_t>(q + facing));
            PES6_CALL(0x9B3070, 0x9538E0);
            r.s32(a0, r.u32(v0) & 65535);
            r.u64(at, r(a0) < 12288);
            if (r(at))
            {
                product64(c, 0x2AAAAAABull * (12288 - r.u32(a0)));
                r.s32(v1, uint32_t(c->hi) >> 2);
                r.s32(v0, g.read<uint32_t>(sp + 192) + r.u32(v1));
                g.write(sp + 192, r.u32(v0));
            }
            if (r(s0))
            {
                f[3] = g.read<float>(p + posX);
                f[4] = g.read<float>(p + velX);
                f[0] = g.read<float>(p + posZ);
                f[1] = g.read<float>(p + velZ);
                f[2] = 0;
                f[14] = FPU_MOV_S(f[22]);
                FPU_SET_ACC(c, ps2::add(f[2], f[3]));
                f[12] = ps2::add(c->f_acc, ps2::mul(f[4], f[20]));
                FPU_SET_ACC(c, ps2::add(f[2], f[0]));
                f[15] = FPU_MOV_S(f[21]);
                f[13] = ps2::add(c->f_acc, ps2::mul(f[1], f[20]));
                PES6_CALL(0x9B34C0, 0x95395C);
            }
            else r.s32(v0, bearing());
            g.write<uint16_t>(sp + 240, r(v0));
            r.u64(s6, r(s4));
            g.write<uint32_t>(sp + 224, 0);
            g.write<uint32_t>(sp + 208, 0);
            for (;;)
            {
                if (scoreSector(g) == Result::Resumed) return Result::Resumed;
                g.write(sp + 208, g.read<uint32_t>(sp + 208) + 8192u);
                const auto next = g.read<uint32_t>(sp + 224) + 1;
                g.write(sp + 224, next);
                r.u64(v0, int32_t(next) < 8);
                r.s32(s6, r.u32(s6) + 4);
                if (!r(v0)) break;
                PES6_BACK(0x953B54, 0x953988);
            }
            return Result::Done;
        }

        // First discourage directions approaching a line in eight ticks,
        // then close sectors outright near the goal lines and touchlines.
        Result scorePitchEdges(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            const auto p = r.u32(s1), scores = g.sp() + 352;
            const auto approach = [&](uint32_t axis, uint32_t bits) {
                f[2] = g.read<float>(p + axis);
                f[4] = g.read<float>(p + axis + 16);
                f[3] = 8;
                f[0] = std::bit_cast<float>(bits);
                FPU_SET_ACC(c, ps2::add(0, f[2]));
                f[1] = ps2::add(c->f_acc, ps2::mul(f[3], f[4]));
                return bits >> 31 ? r.compare(FPU_C_OLT_S(f[1], f[0]))
                                  : !r.compare(FPU_C_OLE_S(f[1], f[0]));
            };
            if (approach(posX, 0x46226400))
            {
                for (int sector : {0, 1, 7})
                {
                    if (sector) r.s32(v1, scores + 4 * sector);
                    r.s32(v0, g.read<uint32_t>(scores + 4 * sector));
                    if (r.s(v0) <= 0)
                    {
                        r.s32(v0, r.u32(v0) + 1);
                        g.write(scores + 4 * sector, r.u32(v0));
                        if (!sector) PES6_BACK(0x95414C, 0x953BB0);
                        if (sector == 1) PES6_BACK(0x954154, 0x953BC0);
                    }
                }
            }
            for (int edge = 0; edge < 3; ++edge)
            {
                constexpr uint32_t thresholds[] = {0xC6226400, 0xC5B0C800, 0x45B0C800};
                constexpr unsigned start[] = {3, 1, 5};
                constexpr uint32_t bump[] = {0x95415C, 0x95416C, 0x95417C};
                constexpr uint32_t loop[] = {0x953C2C, 0x953C94, 0x953CFC};
                constexpr uint32_t nextSector[] = {0x953C14, 0x953C78, 0x953CE0};
                if (!approach(edge ? posZ : posX, thresholds[edge])) continue;
                r.s32(v1, start[edge]);
                r.s32(a0, scores + start[edge] * 4);
                for (;;)
                {
                    r.s32(v0, g.read<uint32_t>(r.u32(a0)));
                    if (r.s(v0) <= 0)
                    {
                        r.s32(v0, r.u32(v0) + 1);
                        g.write(r.u32(a0), r.u32(v0));
                        PES6_BACK(bump[edge], loop[edge] - 12);
                    }
                    r.s32(v1, r.u32(v1) + 1);
                    r.u64(at, r.u32(v1) < start[edge] + 3);
                    r.s32(a0, r.u32(a0) + 4);
                    if (!r(at)) break;
                    PES6_BACK(loop[edge], nextSector[edge]);
                }
            }

            // Faster players need more braking room. The first margin applies
            // only to straight runs, the second also affects diagonal runs.
            const auto speedLimit = [&] { return 6400u - 12 * g.read<uint8_t>(p + 0x5C); };
            r.s32(a0, g.read<uint32_t>(p + speed));
            r.s32(a1, speedLimit());
            r.s32(v1, 5 * r.u32(a1));
            r.s32(v0, r.u32(v1) / 4);
            r.u64(at, r.s(v0) < r.s(a0));
            if (r(at))
            {
                r.s32(s0, 1024);
                PES6_BACK(0x954188, 0x953D58);
            }
            else
            {
                r.u64(at, r.s(a1) < r.s(a0));
                r.s32(s0, r(at) ? 512 : 0);
            }
            r.u64(a0, r(s1));
            PES6_CALL(0x98F7E0, 0x953D58);
            if (r(v0)) r.s32(s0, r.u32(s0) + 512);
            const auto outside = [&](uint32_t axis, uint32_t bits, float margin) {
                f[1] = std::bit_cast<float>(bits);
                f[2] = g.read<float>(p + axis);
                if (bits >> 31)
                {
                    f[0] = ps2::add(f[1], margin);
                    return r.compare(FPU_C_OLT_S(f[2], f[0]));
                }
                f[0] = ps2::sub(f[1], margin);
                return !r.compare(FPU_C_OLE_S(f[2], f[0]));
            };
            const auto close = [&](unsigned sector) { g.write<uint32_t>(scores + 4 * sector, 99); };
            const auto margin = ps2::fromInt(int32_t(r.u32(s0)));
            if (outside(posX, 0x463A6400, margin))
            {
                r.s32(v1, 99);
                close(0);
                PES6_BACK(0x954190, 0x953DB8);
            }
            if (outside(posX, 0xC63A6400, margin))
            {
                r.s32(v1, 99);
                close(4);
                PES6_BACK(0x954198, 0x953E04);
            }
            r.s32(a3, g.read<uint8_t>(p + 0x5C));
            r.s32(a2, 12 * r.u32(a3));
            const auto sum = g.read<uint32_t>(p + speed) + speedLimit();
            product64(c, int64_t(int32_t(sum)) * 0x2AAAAAAB);
            r.s32(a1, sum >> 31);
            r.u64(a0, c->hi);
            r.s32(v1, (int32_t(c->hi) >> 2) + r.u32(a1));
            constexpr uint32_t lines[] = {0x46426400, 0xC6426400, 0xC5E0C800,
                                          0xC5F0C800, 0x45E0C800, 0x45F0C800};
            constexpr uint32_t sites[] = {0x9541A4, 0x9541B0, 0x9541B8, 0x9541C4, 0x9541CC, 0x9541D8};
            constexpr uint32_t resume[] = {0x953E90, 0x953EDC, 0x953F28, 0x953F74, 0x953FC0, 0x95400C};
            for (int i = 0; i < 6; ++i)
            {
                if (i) r.s32(a0, lines[i]);
                auto distance = r.u32(v1);
                const bool high = int32_t(distance) < 0;
                if (high)
                {
                    r.s32(i == 5 ? v1 : a0, distance & 1);
                    distance = (distance >> 1) | (distance & 1);
                    r.s32(i == 5 ? a0 : a1, distance);
                }
                float buffer = ps2::fromInt(int32_t(distance));
                if (high) buffer = ps2::add(buffer, buffer);
                if (!outside(i < 2 ? posX : posZ, lines[i], buffer)) continue;
                r.s32(i == 5 ? v1 : a0, 99);
                switch (i)
                {
                case 0: close(1); close(7); break;
                case 1: close(3); close(5); break;
                case 2: close(2); break;
                case 3: close(1); close(3); break;
                case 4: close(6); break;
                case 5: close(5); close(7); break;
                }
                PES6_BACK(sites[i], resume[i]);
            }

            // A fast loose ball adds a final restriction at the outer edges.
            if (!g.read<uint8_t>(owner))
            {
                const auto ball = g.read<uint32_t>(r.u32(gp) - 32252);
                r.s32(v1, g.read<uint32_t>(ball + offsetof(game::Pes6Ball, speed)));
                r.u64(at, r.s(v1) < 24577);
                if (!r(at))
                {
                    f[1] = FPU_ABS_S(g.read<float>(p + posX));
                    f[0] = std::bit_cast<float>(0x464A6400u);
                    if (!r.compare(FPU_C_OLE_S(f[1], f[0])))
                    {
                        r.s32(v1, 99);
                        close(2);
                        close(5);
                        PES6_BACK(0x9541E4, 0x954054);
                    }
                    f[1] = FPU_ABS_S(g.read<float>(p + posZ));
                    f[0] = std::bit_cast<float>(0x46006400u);
                    if (!r.compare(FPU_C_OLE_S(f[1], f[0]))) { close(0); close(4); }
                }
            }
            return Result::Done;
        }

        Result buildDirectionPenalties(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 384, 160, 9, 4};
            if (!frame.enter()) return Result::Declined;
            const auto sp = g.sp(), p = r.u32(a0);
            r.u64(s1, r(a0));
            r.s32(a0, sp + 256);
            r.s32(a1, 0xC9A310);
            r.s32(v1, 21);
            for (;;)
            {
                r.s32(v0, g.read<uint32_t>(r.u32(a1)));
                g.write(r.u32(a0), r.u32(v0));
                r.s32(v1, r.u32(v1) - 1);
                r.s32(a0, r.u32(a0) + 4);
                r.s32(a1, r.u32(a1) + 4);
                if (!r(v1)) break;
                PES6_BACK(0x953464, 0x953450);
            }

            // Choose a projection horizon from proximity to a scheduled event
            // or current speed. Small draws come from the match's random table.
            r.u64(a0, r(s1));
            PES6_CALL(0x967760, 0x95346C);
            const auto event = g.read<uint32_t>(r.u32(gp) - 31080);
            f[1] = 6;
            r.u64(a1, 0);
            if (g.read<uint8_t>(event + 8) == g.read<uint8_t>(p))
            {
                const auto type = g.read<uint32_t>(event + 4);
                if (type == 4 || type == 5)
                {
                    const auto delta = g.read<uint32_t>(event + 28) - g.read<uint32_t>(0x591DC4);
                    const auto gap = int32_t(delta) <= 0 ? 0u - delta : delta;
                    if (int32_t(gap) < 15)
                    {
                        r.s32(v1, gap);
                        r.s32(v0, 1);
                        r.u64(a1, 1);
                        f[1] = ps2::add(f[1], ps2::fromInt(int32_t(15 - gap)));
                    }
                }
            }
            if (!r(a1))
            {
                r.s32(v1, g.read<uint32_t>(p + speed));
                r.s32(v0, int32_t(r.u32(v1)) / 1024);
                f[1] = ps2::add(f[1], ps2::fromInt(int32_t(r.u32(v0))));
            }
            truncate(r, a0, 0, f[1]);
            r.u64(at, r.s(a0) < 33);
            if (r(at)) r.s32(v0, g.read<uint8_t>(0x5926DC + r.u32(a0)));
            else PES6_CALL(0x2AE670, 0x95355C);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[20] = ps2::fromInt(int32_t(r.u32(v0)));
            f[23] = FPU_MOV_S(f[20]);
            r.s32(s4, sp + 352);
            for (int i = 0; i < 8; ++i) g.write<uint32_t>(sp + 352 + 4 * i, 0);

            // Locate the nearest outfielder and the first opposing actor.
            r.u64(a0, r(s1));
            r.s32(a1, 1);
            r.s32(a2, 1);
            PES6_CALL(0x98FFA0, 0x95359C);
            r.s32(a0, g.read<uint8_t>(p));
            r.s32(s0, r.u32(v0) & 255);
            PES6_CALL(0xAFBA70, 0x9535A8);
            r.s32(v1, r.u32(v0) & 255);
            r.s32(v0, 255);
            if (r(v1) == 255) r.s32(a0, 1);
            else
            {
                r.s32(a0, g.read<uint8_t>(p));
                PES6_CALL(0xAFBA70, 0x9535C0);
                c->lo = (r.u32(v0) & 255) / 23;
                c->hi = (r.u32(v0) & 255) % 23;
                r.u64(a0, c->hi);
            }
            r.s32(s5, actors + actorStride * r.u32(a0));

            // Lower squad attribute +72 extends all six upper range cutoffs.
            r.s32(a3, 15 * g.read<uint8_t>(p + team));
            r.s32(a2, 7 * r.u32(a3) << 8);
            r.s32(v1, 15 * g.read<uint8_t>(p + slot));
            r.s32(v0, g.read<uint8_t>(0x592980 + r.u32(a2) + 56 * r.u32(v1) + 0x72));
            r.s32(a0, r.u32(v0) & 127);
            r.s32(a1, 40);
            PES6_CALL(0x288670, 0x953638);
            r.s32(v1, r.u32(s0) & 255);
            g.write128(sp + 176, g.reg128(v1));
            r.u64(s8, 0);
            const auto extra = 4 * (99u - r.u32(v0));
            for (int i = 0; i < 6; ++i)
            {
                const auto entry = sp + 268 + 12 * i;
                const auto cutoff = g.read<uint32_t>(entry) + extra;
                if (i < 5) r.s32(t1 - i, cutoff);
                g.write(entry, cutoff);
            }
            for (;;)
            {
                if (scoreOpponent(g) == Result::Resumed) return Result::Resumed;
                r.s32(s8, r.u32(s8) + 1);
                r.u64(v0, r.s(s8) < 11);
                r.s32(s5, r.u32(s5) + actorStride);
                if (!r(v0)) break;
                PES6_BACK(0x953B68, 0x9536A8);
            }
            if (scorePitchEdges(g) == Result::Resumed) return Result::Resumed;

            // Publish one byte per sector, capped at 99.
            r.s32(a3, 0xCB52A0);
            r.u64(a2, 0);
            r.s32(v1, 99);
            for (;;)
            {
                r.s32(a0, g.read<uint32_t>(r.u32(s4)));
                r.u64(at, r.s(a0) < 100);
                if (!r(at)) g.write<uint32_t>(r.u32(s4), 99);
                r.s32(a1, g.read<uint32_t>(r.u32(s4)));
                r.s32(a2, r.u32(a2) + 1);
                r.u64(a0, r.s(a2) < 8);
                g.write<uint8_t>(r.u32(a3) + 0xD4, r(a1));
                r.s32(s4, r.u32(s4) + 4);
                r.s32(a3, r.u32(a3) + 1);
                if (!r(a0)) break;
                PES6_BACK(0x9540BC, 0x954094);
            }
            return frame.leafReturn(0x954228);
        }

        // AA9F90. Search the forecast built by 284EA0. s4 player, s3 search
        // mode, s2 candidate tick, s1 fallback tick, s5 byte offset, s6 height,
        // s7 ball speed, s8 approach angle, s0 squared distance to the sample.
        // f22/f21/f20 are the candidate X/Y/Z. Some modes share late exits
        // and retry paths. Keep those labels explicit to preserve checkpoints.
        Result findInterceptStep(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 416, 160, 9, 3};
            if (!frame.enter()) return Result::Declined;
            const auto sp = g.sp(), p = r.u32(a0);
            bool goal = false;
            const auto word = [&](uint32_t a) { return g.read<uint32_t>(a); };
            const auto byte = [&](uint32_t a) { return g.read<uint8_t>(a); };
            const auto half = [&](uint32_t a) { return g.read<uint16_t>(a); };
            const auto fl = [&](uint32_t a) { return g.read<float>(a); };
            const auto ball = [&] { return word(r.u32(gp) - 32252); };
            const auto sample = [&] { return ball() + r.u32(s5); };
            const auto mode = [&](int n) { return r(s3) == uint64_t(n); };
            const auto loadQ = [&](int reg, unsigned off) {
                SET_GPR_VEC(c, reg, g.read<__m128i>(sp + off));
            };
            const auto asFloat = [&](int reg) { return ps2::fromInt(int32_t(r.u32(reg))); };
            const auto absWord = [](uint32_t n) { return int32_t(n) <= 0 ? 0u - n : n; };
            const auto divide = [&](int32_t n, int32_t d) {
                c->lo = d ? int32_t(int64_t(n) / d) : (n < 0 ? 1 : -1);
                c->hi = d ? int64_t(n) % d : n;
            };
            const auto square = [&](int reg) {
                const int64_t n = int32_t(r.u32(reg));
                product64(c, n * n);
                r.u64(reg, c->lo);
            };
            const auto sqrtInput = [&] {
                const bool high = int32_t(r.u32(v0)) < 0;
                if (high)
                {
                    r.s32(v1, (r.u32(v0) >> 1) | (r.u32(v0) & 1));
                    r.s32(v0, r.u32(v0) & 1);
                }
                f[0] = std::bit_cast<float>(r.u32(high ? v1 : v0));
                f[12] = asFloat(high ? v1 : v0);
                if (high) f[12] = ps2::add(f[12], f[12]);
            };
            const auto less = [&](float x, float y) { return r.compare(FPU_C_OLT_S(x, y)); };
            const auto le = [&](float x, float y) { return r.compare(FPU_C_OLE_S(x, y)); };
            const auto threshold = [&](uint32_t bits) { return std::bit_cast<float>(bits); };
            const auto timing = [&](unsigned offset) {
                r.s32(v0, byte(0x5926DC + offset));
                f[1] = fl(0x5926D8);
                f[0] = asFloat(v0);
                return le(f[1], f[0]);
            };
            const auto drawTime = [&] {
                f[1] = asFloat(v0);
                r.s32(v0, 0x590000);
                f[0] = fl(0x5926D8);
            };
            // Player height in squad +8C, converted to a negative Y threshold
            // with a different reach multiplier for each interception test.
            const auto reachHeight = [&](int scale, bool initial) {
                const auto teamIndex = 105 * byte(p + team);
                const auto record = 0x592980 + 256 * teamIndex + 0x348 * byte(p + slot);
                const int height = 148 + (byte(record + 0x8C) >> 2);
                const int scaled = -scale * height;
                product64(c, int64_t(int32_t(0xB30F6353u)) * scaled);
                const int limit = (int32_t(uint32_t(c->hi) + scaled) >> 7) + 1;
                if (initial)
                {
                    r.s32(t0, teamIndex);
                    r.s32(a3, 0x592980);
                    r.s32(a2, scaled);
                    r.s32(a1, 1);
                    r.u64(a0, c->hi);
                    r.s32(v1, limit);
                }
                else
                {
                    r.s32(a2, teamIndex);
                    r.s32(a1, 0x592980);
                    r.s32(a0, scaled);
                    r.s32(v1, 1);
                    r.u64(v0, r.s(s6) < limit);
                }
            };
            const auto rememberHeight = [&] {
                r.s32(v1, ball() + 0x7C);
                r.s32(v0, word(r.u32(v1)));
                if (!r(v0)) g.write(r.u32(v1), r.u32(s6));
            };

            // Minimum pursuit speed depends on action. Save the per-tick
            // movement budget and choose an initial stride from ball range.
            r.u64(s4, r(a0));
            r.u64(s3, r(a3));
            g.write(sp + 412, r.u32(t0));
            g.write(sp + 408, r.u32(t1));
            r.s32(v1, byte(p + 0x16));
            const int minimum = r(v1) == 7 || r(v1) == 16 ? 2048 : 5376;
            if (r.s(a2) < minimum) r.s32(a2, minimum);
            f[1] = asFloat(a2);
            f[0] = g.fdiv(f[1], fl(0x591BEC));
            g.write<uint32_t>(ball() + 0x7C, 0);
            r.s32(a0, (word(p + 0x114) >> 8) + 1);
            r.u64(at, r.s(a0) < 33);
            truncate(r, v0, 0, f[0]);
            g.write128(sp + 272, g.reg128(v0));
            if (r(at)) r.s32(v0, byte(0x5926DC + r.u32(a0)));
            else PES6_CALL(0x2AE670, 0xAAA068);
            g.write(sp + 304, r.u32(v0));
            r.u64(a0, r(s4));
            PES6_CALL(0xA0F130, 0xAAA074);
            r.u64(v0, r(v0) != 0);
            g.write128(sp + 256, g.reg128(v0));
            if (r(v0))
            {
                r.s32(v0, word(sp + 408));
                g.write(sp + 368, r.u32(v0));
                r.s32(a0, byte(p));
                if (r(a0))
                {
                    PES6_CALL(0xAFBAB0, 0xAAA0A0);
                    r.s32(a0, byte(p) - (r.u32(v0) & 255));
                }
                const auto index = r.u32(a0);
                r.s32(a1, 33 * byte(p + team));
                r.s32(v1, 0x591F45 + 12 * r.u32(a1));
                r.s32(v0, r.u32(v1) + 36 * index);
                r.s32(a2, 1);
                g.write<uint32_t>(sp + 352, 0);
                g.write<uint8_t>(r.u32(v0), 1);
            }
            else
            {
                g.write<int32_t>(sp + 368, -640);
                r.s32(v0, 1);
                g.write<uint32_t>(sp + 352, 1);
            }
            r.u64(a0, r(s4));
            r.s32(a1, -384);
            PES6_CALL(0x9F42B0, 0xAAA10C);
            g.write128(sp + 240, g.reg128(v0));
            r.s32(v0, ball());
            r.s32(a1, half(r.u32(v0) + 0x58));
            r.s32(a0, half(p + travel));
            PES6_CALL(0x9B30B0, 0xAAA120);

            // Some searches compare the race with the opposing chaser.
            // If that player is in action 16 use the second choice.
            if (mode(8) || mode(3) || mode(2) || mode(11))
            {
                const auto offset = 2 * (byte(p + side) ^ 1);
                const auto id = byte(firstChaser + offset);
                if (byte(0x591C09) == 5) r.u64(at, id > 0 && id < 23);
                if (byte(0x591C09) == 5 && !r(at))
                    g.write<uint32_t>(sp + 384, 0x57E40000);
                else
                {
                    const auto actor = [&](unsigned i) {
                        if (i == 255) return actors + actorStride;
                        divide(i, 23);
                        return actors + actorStride * uint32_t(c->hi);
                    };
                    auto opponent = actor(id);
                    if (byte(opponent + 0x16) == 16) opponent = actor(byte(firstChaser + offset + 1));
                    g.write(sp + 384, word(p + distances + 4 * byte(opponent)));
                }
            }
            else g.write<uint32_t>(sp + 384, 0);

            // Start slightly before the earliest plausible meeting tick.
            r.s32(v1, word(ball() + 0x50));
            r.s32(v0, word(p + speed));
            r.s32(a1, 6400);
            r.s32(a0, r.u32(v1) + r.u32(v0));
            PES6_CALL(0xA1FE80, 0xAAA280);
            r.s32(v1, int32_t(r.u32(v0)) / 16 + 1);
            r.s32(v0, word(p + 0x114));
            c->lo = r(v1) ? int32_t(r.u32(v0) / r.u32(v1)) : -1;
            c->hi = int32_t(r(v1) ? r.u32(v0) % r.u32(v1) : r.u32(v0));
            r.u64(s0, c->lo);
            r.s32(a0, 224);
            PES6_CALL(0x2AE670, 0xAAA2A8);
            r.u64(a0, r(s0));
            r.s32(a1, r.u32(v0) - 8);
            PES6_CALL(0xA13E50, 0xAAA2B4);
            r.u64(a0, r(v0));
            r.s32(a1, 1);
            PES6_CALL(0xA1FE80, 0xAAA2C0);
            r.u64(s2, r(v0));
            r.u64(s1, r(s2));
            r.s32(a0, 224);
            r.s32(v0, ball());
            g.write<uint8_t>(r.u32(v0) + 0x68, r(s2));
            PES6_CALL(0x2AE670, 0xAAA2D8);
            r.u64(at, r.s(s2) < r.s(v0));
            if (!r(at)) goto exhausted;

        candidate:
            // Expose the candidate point to distance and heading helpers.
            r.s32(s5, 4 * r.u32(s2));
            g.write(ball() + 0x78, r.u32(s2));
            for (unsigned axis = 0; axis < 3; ++axis)
            {
                r.s32(a0, ball());
                r.s32(v1, sample());
                f[0] = fl(r.u32(v1) + 0x47C + 0x380 * axis);
                g.write(r.u32(a0) + 0x1454 + 4 * axis, f[0]);
            }

            // Mode 32 checks pace and vertical reach before the timing test
            // shared with mode 6. Other modes require distinct approach angles.
            if (mode(32))
            {
                r.s32(v1, ball());
                r.s32(v0, sample());
                r.s32(a0, word(p + 0x58) + 512);
                r.s32(a1, word(sample() + 0xFC));
                r.u64(at, r.s(a0) < r.s(a1));
                if (r(at)) goto advance;
                r.u64(a0, r.s(s2) < 32);
                if (!r(a0))
                {
                    r.u64(a0, r.s(a1) < 5376);
                    if (r(a0)) goto coordinates;
                }
                reachHeight(160, true);
                f[0] = fl(ball() + 0x1458);
                f[1] = asFloat(v1);
                if (less(f[0], f[1]))
                {
                    r.u64(v0, int32_t(word(sample() + 0x10BC)) < -1504);
                    if (r(v0)) goto advance;
                }
                r.u64(a0, r(s4));
                PES6_CALL(0xA09950, 0xAAA44C);
                r.s32(v1, 1);
                if (r(v0) == 1) goto coordinates;
            }
            if (mode(6) || mode(32))
            {
                r.s32(a1, ball());
                r.s32(v1, half(ball() + 0x6E));
                r.s32(v0, r.u32(s2) + byte(0x5926FC));
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at)) goto advance;
                r.s32(v0, r.u32(s2) + word(sp + 304));
                r.u64(at, r.s(v0) < r.s(v1));
                if (!r(at)) goto coordinates;
                f[12] = fl(ball() + 0x1454);
                f[13] = fl(ball() + 0x145C);
                r.u64(a0, r(s4));
                PES6_CALL(0x9B3480, 0xAAA49C);
                r.s32(a0, half(p + 0x2A));
                r.u64(a1, r(v0));
                PES6_CALL(0x9B30B0, 0xAAA4A8);
                if ((r.u32(v0) & 65535) >= 4) goto advance;
            }
            else if (mode(11) || mode(34) || mode(10))
            {
                r.s32(v0, ball());
                f[12] = fl(ball() + 0x1454);
                f[13] = fl(ball() + 0x145C);
                r.u64(a0, r(s4));
                PES6_CALL(0x9B3480, mode(11) ? 0xAAA4D0 : mode(34) ? 0xAAA524 : 0xAAA578);
                r.s32(a1, r.u32(v0) & 65535);
                if (mode(11)) r.u64(s0, r(a1));
                if (mode(10)) r.s32(v0, ball());
                r.s32(a0, mode(10) ? half(ball() + 0x58) : half(p + 0x2A));
                PES6_CALL(0x9B30B0, mode(11) ? 0xAAA4E0 : mode(34) ? 0xAAA530 : 0xAAA588);
                r.s32(v0, r.u32(v0) & 65535);
                r.u64(at, r(v0) < (mode(11) ? 96u : mode(34) ? 16u : 33u));
                if (mode(11))
                {
                    if (!r(at)) goto coordinates;
                    r.s32(a0, half(p + facing));
                    r.u64(a1, r(s0));
                    PES6_CALL(0x9B30B0, 0xAAA4FC);
                    if ((r.u32(v0) & 65535) >= 32) goto advance;
                }
                else
                {
                    if (mode(34) && !r(at)) goto advance;
                    if (mode(10) && r(at)) goto coordinates;
                    r.s32(v1, half(ball() + 0x6E));
                    r.s32(v0, r.u32(s2) + word(sp + 304));
                    r.u64(at, r.s(v0) < r.s(v1));
                    if (r(at)) goto advance;
                }
            }

        coordinates:
            r.s32(v0, ball());
            f[22] = fl(ball() + 0x1454);
            f[21] = fl(ball() + 0x1458);
            f[20] = fl(ball() + 0x145C);
            truncate(r, v1, 0, f[22]);
            g.write(sp + 336, r.u32(v1));
            truncate(r, s6, 0, f[21]);
            truncate(r, v1, 0, f[20]);
            g.write(sp + 320, r.u32(v1));
            r.s32(v1, absWord(word(sp + 336)));
            g.write128(sp + 224, g.reg128(v1));
            r.s32(v1, absWord(word(sp + 320)));
            g.write128(sp + 208, g.reg128(v1));
            r.s32(a0, sample());
            r.s32(v1, 2);
            r.s32(s7, word(sample() + 0xFC));

            // Goal-mouth and boundary crossings use direct travel time.
            if (mode(2))
            {
                loadQ(v1, 224);
                f[1] = asFloat(v1);
                r.s32(v1, 0x464E6400);
                f[0] = threshold(r.u32(v1));
                if (!less(f[1], f[0]))
                {
                    loadQ(v1, 208);
                    r.u64(at, r.s(v1) < 961);
                    if (r(at))
                    {
                        r.u64(at, r.s(s6) < -703);
                        if (!r(at)) goto goalTime;
                        r.s32(v1, 0x464F6400);
                        f[0] = threshold(r.u32(v1));
                        if (!less(f[1], f[0])) goto goalTime;
                    }
                }
            }
            for (int axis = 0; axis < 2; ++axis)
            {
                f[1] = ps2::fromInt(int32_t(absWord(ps2::truncToInt(fl(ball() + 16 + 8 * axis)))));
                r.s32(v1, axis ? 0x4607E400 : 0x4651E400);
                f[0] = threshold(r.u32(v1));
                if (!le(f[1], f[0])) continue;
                loadQ(v1, axis ? 208 : 224);
                f[1] = asFloat(v1);
                r.s32(v1, axis ? 0x46086400 : 0x46526400);
                f[0] = threshold(r.u32(v1));
                if (!less(f[1], f[0])) goto boundaryTime;
            }
            goto approach;

        boundaryTime:
            rememberHeight();
            goal = false;
            goto directTime;
        goalTime:
            goal = true;
        directTime:
            {
                truncate(r, a1, 0, f[22]);
                truncate(r, a2, 0, f[20]);
                r.u64(a0, r(s4));
                PES6_CALL(0x9B33A0, goal ? 0xAAA868 : 0xAAA78C);
                sqrtInput();
                PES6_CALL(0x1CD9E0, goal ? 0xAAA89C : 0xAAA7C0);
                truncate(r, v1, 0, f[0]);
                loadQ(v0, 272);
                divide(r.u32(v1), r.u32(v0));
                r.u64(s0, c->lo);
                if (goal) rememberHeight();
                r.s32(a0, 224);
                PES6_CALL(0x2AE670, goal ? 0xAAA8D4 : 0xAAA7E0);
                r.s32(v0, r.u32(v0) - 1);
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at))
                {
                    r.s32(a0, 224);
                    PES6_CALL(0x2AE670, goal ? 0xAAA8FC : 0xAAA90C);
                    r.s32(s0, r.u32(v0) - 1);
                    PES6_BACK(goal ? 0xAAA904 : 0xAAA914, goal ? 0xAAA8EC : 0xAAA7F8);
                }
                r.s32(v1, ball());
                r.u64(v0, r(s0));
                g.write<uint8_t>(r.u32(v1) + 0x68, r(s0));
                return frame.leafReturn(0xAAB9EC);
            }

        advance:
            // Advance both the full search index and the public byte counter.
            r.s32(v0, word(sp + 304));
            r.s32(a0, 224);
            r.s32(a1, ball());
            r.s32(s2, r.u32(s2) + r.u32(v0));
            r.s32(v1, r.u32(v0) & 255);
            r.s32(v0, byte(ball() + 0x68) + r.u32(v1));
            g.write<uint8_t>(ball() + 0x68, r(v0));
            PES6_CALL(0x2AE670, 0xAAA824);
            r.u64(v0, r.s(s2) < r.s(v0));
            if (r(v0))
            {
                PES6_BACK(0xAAA830, 0xAAA2EC);
                goto candidate;
            }
        exhausted:
            r.s32(a0, 224);
            PES6_CALL(0x2AE670, 0xAAA838);
            r.s32(v0, r.u32(v0) - 1);
            r.u64(at, r.s(s2) < r.s(v0));
            if (!r(at))
            {
                r.s32(a0, 224);
                PES6_CALL(0x2AE670, 0xAAB9A0);
                r.s32(v1, r.u32(v0) - 1);
                r.s32(v0, ball());
                g.write<uint8_t>(ball() + 0x68, r(v1));
                PES6_BACK(0xAAB9B0, 0xAAA850);
            }
            goto accept;


#define RETRY(site) do { PES6_BACK(site, 0xAAA808); goto advance; } while (0)
        approach:
            // Compare the sample's direction with the line of pursuit. Mode
            // zero can suppress this turn cost when possession is settled.
            r.u64(a0, r(s4));
            f[12] = FPU_MOV_S(f[22]);
            f[13] = FPU_MOV_S(f[20]);
            PES6_CALL(0x9B3480, 0xAAA924);
            g.write<uint16_t>(sp + 288, r(v0));
            {
                bool checkAngle = r(s3) || word(sp + 352);
                if (!checkAngle && !byte(owner))
                {
                    r.s32(v1, 0x590000);
                    checkAngle = timing(16);
                }
                if (checkAngle)
                {
                    r.s32(v1, 2 * r.u32(s2));
                    r.s32(v0, ball() + r.u32(v1));
                    r.s32(a0, half(r.u32(v0) + 0xEFC));
                    r.s32(a1, half(sp + 288));
                    PES6_CALL(0x9B30B0, 0xAAB36C);
                    r.s32(s8, r.u32(v0) & 65535);
                }
                else r.u64(s8, 0);
                if (!timing(32))
                {
                    if (checkAngle) PES6_BACK(0xAAB3B8, 0xAAAA54);
                    goto measure;
                }
                r.u64(a0, r(s4));
                PES6_CALL(0xA09950, checkAngle ? 0xAAB3C0 : 0xAAA9E4);
                r.s32(v1, 1);
                if (r(v0) != 1)
                {
                    if (checkAngle) PES6_BACK(0xAAB3CC, 0xAAAA54);
                    goto measure;
                }
                r.s32(v0, word(p + speed));
                r.u64(at, r.s(v0) < 4353);
                if (r(at))
                {
                    if (checkAngle) PES6_BACK(0xAAB3DC, 0xAAAA54);
                    goto measure;
                }
                r.s32(v0, ball());
                r.s32(a0, half(ball() + 0x58));
                r.s32(a1, half(p + travel));
                PES6_CALL(0x9B30B0, checkAngle ? 0xAAB3EC : 0xAAAA10);
                r.s32(v0, r.u32(v0) & 65535);
                r.u64(at, r(v0) < 49);
                if (!r(at))
                {
                    if (checkAngle) PES6_BACK(0xAAB3FC, 0xAAAA54);
                    goto measure;
                }
                r.s32(a1, half(sp + 288));
                r.s32(a0, half(p + 0x42));
                PES6_CALL(0x9B30B0, checkAngle ? 0xAAB408 : 0xAAAA2C);
                r.s32(v0, r.u32(v0) & 65535);
                r.u64(at, r(v0) < 65);
                if (checkAngle)
                {
                    if (!r(at)) PES6_BACK(0xAAB418, 0xAAAA54);
                    else
                    {
                        r.u64(v0, r(v0) < 32);
                        if (!r(v0)) RETRY(0xAAB42C);
                        PES6_BACK(0xAAB424, 0xAAAA54);
                    }
                }
                else if (r(at))
                {
                    r.u64(at, r(v0) < 32);
                    if (!r(at)) RETRY(0xAAAA48);
                }
            }

        measure:
            // Tighten the search stride as the player approaches. Modes 35
            // and 36 use 512-unit bins, all other searches use 256.
            truncate(r, a1, 0, f[22]);
            truncate(r, a2, 0, f[20]);
            r.u64(a0, r(s4));
            PES6_CALL(0x9B33A0, 0xAAAA64);
            r.u64(s0, r(v0));
            {
                const bool wide = mode(35) || mode(36);
                r.s32(v0, mode(35) ? 35 : 36);
                r.u64(at, r.s(s0) < (wide ? 0x1000000 : 0x24000));
                if (wide && r(at))
                {
                    r.u64(at, r.s(s6) < -511);
                    if (!r(at)) r.u64(at, r.s(s0) < 0x400000);
                }
                if (r(at)) g.write<uint32_t>(sp + 304, 1);
                else
                {
                    const int bin = wide ? 512 : 256;
                    f[0] = threshold(r.u32(s0));
                    f[12] = asFloat(s0);
                    PES6_CALL(0x1CD9E0, wide ? 0xAAB438 : 0xAAB4E0);
                    truncate(r, v1, 0, f[0]);
                    r.s32(v0, int32_t(r.u32(v1)) / bin);
                    r.u64(at, r.s(v0) < 33);
                    const bool cached = r(at);
                    f[0] = threshold(r.u32(s0));
                    f[12] = asFloat(s0);
                    PES6_CALL(0x1CD9E0, wide ? (cached ? 0xAAB46C : 0xAAB4A8)
                                            : (cached ? 0xAAB514 : 0xAAB550));
                    truncate(r, v0, 0, f[0]);
                    const auto n = int32_t(r.u32(v0));
                    if (cached)
                    {
                        r.s32(v1, n / bin);
                        r.s32(v0, byte(0x5926DC + r.u32(v1)));
                    }
                    else
                    {
                        r.s32(a0, n / bin);
                        if (n < 0) r.s32(v0, r.u32(v0) + bin - 1);
                        PES6_CALL(0x2AE670, wide ? 0xAAB4CC : 0xAAB574);
                    }
                    if (!wide) r.s32(v0, r.u32(v0) + 1);
                    g.write(sp + 304, r.u32(v0));
                    PES6_BACK(wide ? 0xAAB4D4 : 0xAAB580, 0xAAAAE0);
                }
            }

            // Reject unreachable heights. Discount time spent turning before
            // testing the squared radius (movement budget plus allowance).
            if (mode(36))
            {
                r.s32(v0, r.u32(s8) & 65535);
                r.u64(at, r(v0) < 96);
                if (!r(at)) RETRY(0xAAAAF4);
            }
            r.u64(v0, r.s(s6) < int32_t(word(sp + 368)));
            if (r(v0)) RETRY(0xAAAB04);
            r.s32(v1, 2 * r.u32(s2));
            r.s32(v0, ball() + r.u32(v1));
            r.s32(a0, half(r.u32(v0) + 0xEFC));
            r.s32(a1, half(p + 0x2A));
            PES6_CALL(0x9B30B0, 0xAAAB1C);
            r.s32(v0, r.u32(v0) & 65535);
            g.write128(sp + 192, g.reg128(v0));
            r.s32(v0, word(p + 0x114));
            r.u64(at, r(v0) < 257);
            if (r(at)) r.u64(a1, 0);
            else
            {
                r.s32(a1, half(sp + 288));
                r.s32(a0, half(p + travel));
                PES6_CALL(0x9B30B0, 0xAAB588);
                r.s32(v1, r.u32(v0) & 65535);
                product64(c, int64_t(int32_t(word(p + speed))) * r.s(v1));
                r.u64(v0, c->lo);
                r.s32(a1, int32_t(r.u32(v0)) / 32768);
                if (r.s(v0) < 0) r.s32(v0, r.u32(v0) + 32767);
                r.u64(at, r.s(s2) < r.s(a1));
                if (r(at)) r.u64(a1, 0);
                PES6_BACK(r(at) ? 0xAAB5B8 : 0xAAB5B0, 0xAAAB40);
            }
            if (mode(7) || mode(4) || mode(11))
            {
                loadQ(v0, 192);
                r.s32(v1, r.u32(v0) & 65535);
                r.u64(v0, r(v1) < 40);
                if (r(v0)) PES6_BACK(0xAAB5CC, 0xAAAB64);
                else if (r(v1) >= 89)
                {
                    r.u64(at, 0);
                    PES6_BACK(0xAAB5D8, 0xAAAB64);
                }
                else if (r.s(s7) < 8193)
                {
                    r.u64(at, 1);
                    PES6_BACK(0xAAB5E4, 0xAAAB64);
                }
                else
                {
                    r.s32(v0, r.u32(s8) & 65535);
                    r.u64(at, r(v0) < 68);
                    if (!r(at)) PES6_BACK(0xAAB5F4, 0xAAAB64);
                    else
                    {
                        r.u64(at, r(v0) < 17);
                        if (r(at)) PES6_BACK(0xAAB600, 0xAAAB64);
                        else
                        {
                            r.s32(a0, 896);
                            PES6_BACK(0xAAB608, 0xAAAB68);
                            goto radius;
                        }
                    }
                }
            }
            r.s32(a0, word(sp + 412));
        radius:
            loadQ(v0, 272);
            r.s32(v1, r.u32(s2) - r.u32(a1));
            r.s32(v0, r.u32(a0) + r.u32(v0) * r.u32(v1));
            square(v0);
            r.s32(v1, 2);
            if (mode(2))
            {
                r.s32(a0, ball());
                r.s32(v1, sample());
                f[0] = ps2::fromInt(int32_t(word(sp + 408) + 128));
                f[1] = fl(sample() + 0x7FC);
                if (less(f[1], f[0]))
                {
                    r.u64(v1, int32_t(word(sample() + 0x10BC)) < -3008);
                    if (r(v1)) RETRY(0xAAABB8);
                }
            }
            if (!r(s1)) r.u64(s1, r(s2));
            r.s32(v1, word(sp + 352));
            if (r(v1))
            {
                if (mode(35) || mode(36)) r.u64(v1, r(s3));
                else r.u64(v1, (r.u32(s8) & 65535) < 72);
            }
            if (word(sp + 352) && !r(v1) && r.s(s0) >= 0x40001)
            {
                r.u64(at, 0);
                r.s32(a0, ball());
                r.s32(v1, 0xC3C00000);
                f[0] = -384;
                f[1] = fl(ball() + 0x7FC);
                if (!le(f[1], f[0]))
                {
                    r.s32(v1, 0x45BC0000);
                    f[1] = FPU_ABS_S(fl(ball() + 0x30));
                    f[0] = 6016;
                    if (less(f[1], f[0]))
                    {
                        r.s32(a0, 0x590000);
                        r.s32(v1, byte(0x5926EC));
                        f[1] = fl(0x5926D8);
                        f[0] = asFloat(v1);
                        if (le(f[1], f[0])) RETRY(0xAAAC90);
                        loadQ(v1, 240);
                        r.u64(v1, r.s(s6) < r.s(v1));
                        if (r(v1)) RETRY(0xAAACA0);
                    }
                }
            }
            r.u64(at, r.s(v0) < r.s(s0));
            if (r(at)) RETRY(0xAAACAC);
            rememberHeight();
            if (mode(35) || mode(36) || mode(10)) goto accept;

            // Loose, slowly rolling balls are reachable without a turn check.
            r.s32(v0, 0x590000);
            r.s32(v1, byte(owner));
            if (!r(v1))
            {
                r.s32(v0, 8);
                if (mode(8)) PES6_BACK(0xAAB618, 0xAAACFC);
                else
                {
                    r.u64(at, r.s(s7) < 2049);
                    if (!r(at)) PES6_BACK(0xAAB624, 0xAAACFC);
                    else
                    {
                        f[1] = asFloat(s6);
                        r.s32(v0, 0xC2600000);
                        f[0] = -56;
                        if (less(f[1], f[0])) PES6_BACK(0xAAB644, 0xAAACFC);
                        else
                        {
                            r.s32(v0, word(sample() + 0x10BC));
                            r.u64(at, r.s(v0) < 1504);
                            if (r(at)) goto accept;
                            PES6_BACK(0xAAB65C, 0xAAACFC);
                        }
                    }
                }
                r.s32(v0, r.u32(s8) & 65535);
                r.u64(at, r(v0) < 69);
                if (!r(at))
                {
                    r.u64(at, r.s(s0) < 0x40001);
                    if (!r(at))
                    {
                        loadQ(v0, 256);
                        if (!r(v0))
                        {
                            r.s32(v0, word(ball() + 0x50));
                            r.u64(at, r.s(v0) < 5121);
                            if (!r(at))
                            {
                                r.s32(v1, 0x590000);
                                if (timing(24)) RETRY(0xAAAD88);
                            }
                        }
                    }
                }
            }
            r.s32(s8, r.u32(s8) & 65535);
            r.u64(at, r(s8) < 65);
            if (!r(at))
            {
                r.s32(v0, word(sp + 408));
                f[0] = asFloat(v0);
                if (!le(f[0], f[21])) RETRY(0xAAADB4);
            }
            r.s32(v0, int32_t(r.u32(s7)) / 256);
            square(v0);
            g.write128(sp + 176, g.reg128(v0));
            loadQ(v0, 256);
            if (!r(v0))
            {
                r.s32(v1, 0x42000000);
                f[1] = fl(0x5926D8);
                f[0] = 32;
                if (!less(f[1], f[0]) && r.s(s0) < 0x40000) goto accept;
                r.u64(at, int32_t(word(ball() + 0x50)) < 8192);
                if (r(at) && r.s(s0) < 0x40000) goto accept;
                loadQ(v0, 176);
                r.u64(v0, r.s(s0) < r.s(v0));
                if (r(v0)) goto accept;
                r.u64(at, r(s8) < 65);
                if (!r(at)) RETRY(0xAAAE48);
                goto accept;
            }


            // Final mode-specific tests. The table maps several modes to
            // the same exit. Dispatch on the loaded address, as in the ELF.
            if (mode(0) || mode(7)) goto accept;
            r.u64(at, r(s3) < 10);
            if (!r(at)) goto accept;
            r.s32(v1, 0xCAB310);
            r.s32(v0, word(r.u32(v1) + 4 * r.u32(s3)));
            switch (r.u32(v0))
            {
            case 0xAAAE94: goto accept;
            case 0xAAAE9C: goto checkFlight;
            case 0xAAAEC0: goto requiredPace;
            case 0xAAAFCC: goto deepBall;
            case 0xAAB04C: goto highBall;
            case 0xAAB174: goto deepRace;
            case 0xAAB1A0: goto compareChaser;
            case 0xAAB234: goto nearGoal;
            default:
                c->pc = r.u32(v0);
                if (!g.rt()->dispatchGuestBranch(g.rdram(), c, c->pc, 0xAAAE8C, 0,
                                                 PS2Runtime::GuestBranchKind::IndirectJump, "JR"))
                    return Result::Resumed;
                goto accept;
            }

        checkFlight:
            // Fast balls at a wide angle can require another pace estimate.
            r.s32(v0, word(sp + 408));
            f[0] = asFloat(v0);
            if (less(f[21], f[0])) goto accept;
            r.s32(a0, 72);
            PES6_CALL(0x2AE670, 0xAAB674);
            drawTime();
            if (!less(f[0], f[1])) goto accept;
            r.u64(v0, int32_t(word(ball() + 0x50)) < 8192);
            if (r(v0)) goto accept;
            r.u64(at, r(s8) < 112);
            if (!r(at))
            {
                r.s32(a0, 24);
                PES6_CALL(0x2AE670, 0xAAB6F0);
                drawTime();
                if (le(f[0], f[1])) PES6_BACK(0xAAB70C, 0xAAB6B8);
                else
                {
                    loadQ(v0, 256);
                    if (r(v0)) goto accept;
                    PES6_BACK(0xAAB718, 0xAAB6B8);
                }
            }
            r.u64(at, r.s(s7) < 12289);
            if (!r(at)) PES6_BACK(0xAAB6BC, 0xAAAEC0);
            else
            {
                r.s32(a0, 24);
                PES6_CALL(0x2AE670, 0xAAB6C4);
                drawTime();
                if (!less(f[0], f[1])) goto accept;
                PES6_BACK(0xAAB6E0, 0xAAAEC0);
            }

        requiredPace:
            r.s32(a1, word(sp + 336));
            r.s32(a2, word(sp + 320));
            r.u64(a0, r(s4));
            PES6_CALL(0x9B33A0, 0xAAAEC8);
            sqrtInput();
            PES6_CALL(0x1CD9E0, 0xAAAEFC);
            f[2] = ps2::fromInt(ps2::truncToInt(f[0]));
            r.s32(v1, word(sample() + 0xFC));
            r.s32(a0, r.u32(s2) + 1);
            f[1] = ps2::mul(fl(0x591BEC), f[2]);
            truncate(r, s7, 0, g.fdiv(f[1], asFloat(a0)));
            if (r.s(v1) < 4096) goto accept;
            r.s32(v0, word(p + 0x114));
            r.u64(at, r(v0) < 513);
            if (!r(at))
            {
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0xAAB72C);
                r.u64(v0, r.s(s1) < r.s(v0));
                if (r(v0)) PES6_BACK(0xAAB738, 0xAAAF60);
                else
                {
                    r.s32(a0, byte(p + 0x5C));
                    r.s32(v1, 12 * r.u32(a0));
                    r.s32(v0, 4352 - r.u32(v1));
                    r.u64(at, r.s(s7) < r.s(v0));
                    if (!r(at)) PES6_BACK(0xAAB75C, 0xAAAF60);
                    else
                    {
                        r.s32(v0, word(sample() + 0xFC));
                        r.u64(at, r.s(v0) < 9216);
                        if (r(at)) goto accept;
                        PES6_BACK(0xAAB774, 0xAAAF60);
                    }
                }
            }
            r.s32(v1, ball());
            r.u64(v0, int32_t(word(sample() + 0xFC)) < 15360);
            if (r(v0))
            {
                r.s32(a1, half(ball() + 0x58));
                r.s32(a0, half(p + 0x10C));
                PES6_CALL(0x9B30B0, 0xAAB784);
                r.u64(v0, (r.u32(v0) & 65535) < 120);
                if (r(v0)) PES6_BACK(0xAAB794, 0xAAAF78);
                else
                {
                    r.s32(a0, 96);
                    PES6_CALL(0x2AE670, 0xAAB79C);
                    f[2] = asFloat(v0);
                    r.s32(v0, 0x590000);
                    f[1] = asFloat(s1);
                    f[0] = ps2::add(f[1], fl(0x5926D8));
                    if (less(f[0], f[2])) PES6_BACK(0xAAB7C8, 0xAAAF78);
                    else
                    {
                        reachHeight(96, false);
                        if (r(v0)) PES6_BACK(0xAAB854, 0xAAAF78);
                        else
                        {
                            r.s32(v0, word(sample() + 0x10BC));
                            r.u64(at, r.s(v0) < -1504);
                            if (r(at)) goto accept;
                            PES6_BACK(0xAAB86C, 0xAAAF78);
                        }
                    }
                }
            }
            goto fastBall;

        deepBall:
            loadQ(v0, 224);
            f[1] = asFloat(v0);
            r.s32(v0, 0x4615E400);
            f[0] = threshold(r.u32(v0));
            if (less(f[1], f[0])) RETRY(0xAAAFF0);
        fastBall:
            // A fast, relatively flat ball crossing the player's path.
            r.s32(v1, sample());
            if (int32_t(word(sample() + 0xFC)) < 8192) goto accept;
            r.u64(at, int32_t(absWord(word(sample() + 0x10BC))) < 12033);
            if (!r(at)) goto accept;
            loadQ(v0, 176);
            r.u64(v0, r.s(s0) < r.s(v0));
            if (r(v0)) goto accept;
            r.u64(at, r(s8) < 65);
            if (!r(at))
            {
                const auto arm = word(0xCAB310 + 4 * r.u32(s3));
                RETRY(arm == 0xAAAFCC ? 0xAAB03C : 0xAAAFBC);
            }
            goto accept;

        highBall:
            // Compare height to the player's reach, and range to one tick
            // of ball travel, before accepting a difficult approach.
            loadQ(v0, 176);
            if (r.s(s0) < r.s(v0)) goto accept;
            r.u64(at, r(s8) < 65);
            if (r(at)) goto accept;
            r.s32(v0, 0x590000);
            r.s32(v1, 0x42C00000);
            f[1] = fl(0x5926D8);
            f[0] = 96;
            if (less(f[1], f[0])) RETRY(0xAAB080);
            r.u64(at, r.s(s0) < 0x24001);
            if (!r(at))
            {
                reachHeight(336, false);
                if (!r(v0)) goto accept;
            }
            loadQ(v0, 256);
            if (r(v0))
            {
                r.u64(at, r.s(s7) < 4096);
                if (r(at))
                {
                    r.u64(at, r.s(s6) < -384);
                    if (!r(at)) goto accept;
                }
            }
            loadQ(v0, 176);
            r.u64(at, r.s(s0) < r.s(v0));
            if (!r(at)) RETRY(0xAAB164);
            goto accept;

        deepRace:
            loadQ(v0, 224);
            f[1] = asFloat(v0);
            r.s32(v0, 0x4615E400);
            f[0] = threshold(r.u32(v0));
            if (less(f[1], f[0])) RETRY(0xAAB198);
        compareChaser:
            r.s32(v0, word(p + 0x114));
            r.u64(at, r(v0) < 3073);
            if (!r(at)) goto accept;
            r.u64(at, r(s8) < 96);
            if (r(at) && r(v0) >= 2049) { r.u64(at, 0); goto accept; }
            r.u64(at, r.s(s0) < 0x190001);
            if (!r(at))
            {
                r.s32(v1, 0x640000);
                if (int32_t(word(sp + 384)) < 0x640000) goto accept;
            }
            r.s32(v1, 0x400000);
            if (int32_t(word(sp + 384)) < 0x400000) goto accept;
            r.s32(v1, word(p + speed));
            r.u64(at, int32_t(word(p + 0x58) - 512) < r.s(v1));
            if (r(at))
            {
                r.u64(at, r.s(s0) < 0x400000);
                if (r(at)) goto accept;
            }

        nearGoal:
            // Near the goal line account for the crossbar band, the width
            // of the goal and whether an opposing chaser can get there first.
            loadQ(v0, 224);
            f[1] = asFloat(v0);
            r.s32(v0, 0x46156400);
            f[0] = threshold(r.u32(v0));
            if (le(f[1], f[0])) goto goalRange;
            f[0] = threshold(0x46511400);
            if (!le(f[1], f[0]))
            {
                f[1] = asFloat(s6);
                f[0] = -624;
                if (less(f[1], f[0]))
                {
                    f[0] = -708;
                    if (!le(f[1], f[0]))
                    {
                        loadQ(v0, 208);
                        f[1] = asFloat(v0);
                        f[0] = threshold(0x4478C000);
                        if (less(f[1], f[0])) goto accept;
                    }
                }
            }
            r.s32(v0, word(sample() + 0xFC));
            r.u64(at, r.s(v0) < 8193);
            if (r(at)) goto accept;
            r.s32(v1, r.u32(s0) + 0x40000);
            r.s32(v0, word(sp + 384));
            r.u64(at, r.s(v0) < r.s(v1));
            if (r(at))
            {
                r.s32(a0, 40);
                PES6_CALL(0x2AE670, 0xAAB318);
                drawTime();
                if (!less(f[0], f[1]))
                {
                    r.s32(v0, word(sample() + 0xFC));
                    r.u64(at, r.s(v0) < 12289);
                    if (r(at)) goto accept;
                }
            }
        goalRange:
            r.u64(a0, r(s4));
            PES6_CALL(0x9B9BA0, 0xAAB88C);
            r.s32(a0, r.u32(v0) + 22);
            PES6_CALL(0x2AE670, 0xAAB894);
            drawTime();
            if (!less(f[0], f[1]))
            {
                r.s32(v1, ball());
                r.s32(a0, byte(0x5926EC));
                r.s32(v0, ball() + 4 * (r.u32(s2) + r.u32(a0)));
                f[0] = fl(0x591E70);
                f[2] = fl(r.u32(v0) + 0x7FC);
                f[1] = ps2::add(16, f[2]);
                if (less(f[1], f[0])) goto accept;
            }
            r.u64(at, r(s8) < 65);
            if (r(at)) goto accept;
            loadQ(v0, 176);
            if (r.s(s0) < r.s(v0)) goto accept;
            r.u64(at, r.s(s7) < 5121);
            if (r(at)) goto accept;
            loadQ(v0, 192);
            r.s32(v0, r.u32(v0) & 65535);
            r.u64(at, r(v0) < 97);
            if (!r(at)) RETRY(0xAAB930);
            r.s32(v1, g.read<int16_t>(p + 0x14));
            r.s32(v0, 0xC6526400);
            FPU_SET_ACC(c, ps2::add(0, f[22]));
            f[0] = ps2::sub(f[20], 0);
            f[2] = asFloat(v1);
            f[1] = ps2::sub(c->f_acc, ps2::mul(threshold(r.u32(v0)), f[2]));
            FPU_SET_ACC(c, ps2::mul(f[0], f[0]));
            f[12] = ps2::add(c->f_acc, ps2::mul(f[1], f[1]));
            PES6_CALL(0x1CD9E0, 0xAAB964);
            r.s32(v0, 0x4470C000);
            f[1] = ps2::fromInt(ps2::truncToInt(f[0]));
            f[0] = threshold(r.u32(v0));
            if (!less(f[1], f[0])) RETRY(0xAAB988);
        accept:
            r.u64(v0, r(s1));
            return frame.leafReturn(0xAAB9EC);
#undef RETRY
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addLogic2Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "logic2", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = addr != 0x208210 && addr != 0x1CD6B0;
            add(r);
        };
        logic("Pes6Match_FindResourceIndex", 0x208210, findResourceIndex, 1u << v0);
        logic("Pes6Ball_PredictTrajectory", 0x284EA0, predictTrajectory);
        logic("Pes6Math_PitchBearing", 0x1CD6B0, pitchBearing, 1u << v0);
        logic("Pes6GfxRing_Alloc", 0x1398B0, allocGraphicsRing, 1u << v0);
        logic("Pes6Player_ResolveOverlaps", 0xAFBFD0, resolvePlayerOverlaps);
        logic("Pes6Ball_FindInterceptStep", 0xAA9F90, findInterceptStep, 1u << v0);
        logic("Pes6Ai_BuildDirectionPenalties", 0x953400, buildDirectionPenalties);
    }
}
