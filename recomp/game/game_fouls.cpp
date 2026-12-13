// The resident actor loop 0x27AB50 -> 0x27ADB0 -> 0x1314F0 advances clips, selects an
// interval (0x130370), decodes keys (0x130BC0/0x1304E0) and blends poses (0x1316F0).
// The game overlay uses the same actors (58E5B0, stride 240) for contacts and decisions.
// Actor +00 ID, +04 info, +11 squad slot, +12 team, +13 side, +E0/E4/E8 position.
// Squad 0x592980 + team*0x6900 + slot*0x348, +D5/D6 yellow/red, +E4/E6 old/new points.
// B98BC4..B98C10 and B94CC8..B94CF8 multiply both indices by 15 then 7,
// shifting team by another 8 bits and slot by 3 (32 slots per team).
// 0xB9CC30 supplies the contact to 0xB98610. The referee tick consumes the pending foul
// at CBCDD0. Flags +00/+08 have word timers +04/+0C. Bytes +10..14 hold type, sanction,
// offender ID, victim ID and pad plus one. +16 shortens advantage, +18 is a u16 delay,
// +1E a byte countdown and +20 a word age. All addresses and offsets are hexadecimal.
#include "ps2_math.h"
#include "rewrite.h"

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

        // The caller has already executed the delay slot. A nop leaves branch_pc alone.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        constexpr uint32_t actors = 0x58E5B0, actorStride = 0x240, actorCount = 23;

        constexpr uint32_t foul = 0xCBCDD0, advantage = foul, pending = foul + 8;
        constexpr uint32_t offender = foul + 0x12, victim = foul + 0x13, delay = foul + 0x18;
        constexpr uint32_t timing = 0x591BE4, possession = 0x591E19, highCC = 0xCC0000;
        constexpr uint32_t squad = 0x592980, teamStride = 0x6900, slotStride = 0x348;
        constexpr uint32_t yellows = squad + 0xD5, reds = squad + 0xD6;

        // Signed MULT leaves both words independently sign-extended, even for small dividends.
        void multiply(R5900Context *c, int32_t x, int32_t y)
        {
            const int64_t product = int64_t(x) * y;
            c->lo = int64_t(int32_t(product));
            c->hi = int64_t(int32_t(product >> 32));
        }

        uint32_t actorIndex(R5900Context *c, uint8_t id)
        {
            if (id == 255)
                return 1;
            c->lo = id / actorCount;
            c->hi = id % actorCount;
            return uint32_t(c->hi);
        }

        Result leafReturn(Guest &g)
        {
            // 0xB98590 has a nop delay slot.
            g.ret();
            return Result::Done;
        }

        Result advantageWindow(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            R.u64(v1, g.read<uint16_t>(delay) != 0);
            if (R(v1))
                return leafReturn(g);
            R.u64(v1, g.read<uint8_t>(pending));
            if (R(v1))
                return leafReturn(g);
            if (g.read<uint8_t>(advantage))
            {
                const auto id = g.read<uint8_t>(offender);
                const uint32_t index = actorIndex(c, id);
                if (id != 255)
                {
                    c->branch_pc = 0xB984C4;
                    c->in_delay_slot = false;
                }
                R.s32(t0, actors + actorStride * index);
                R.s32(a3, g.read<uint32_t>(advantage + 4) + 1);
                R.u64(a2, g.read<uint8_t>(foul + 0x16));
                g.write(advantage + 4, R.u32(a3));
                multiply(c, 0x66666667, R.u32(a2));
                R.u64(a1, 0);
                R.s32(a0, R.u32(a2) / 10);
                R.s32(v1, 8 - R.u32(a0));
                R.u64(at, R(v1) < R(a3));
                if (R(at))
                {
                    R.s32(a0, 1);
                    R.s32(v1, highCC);
                    g.write<uint8_t>(pending, 1);
                    g.write<uint32_t>(pending + 4, 0);
                    PES6_BACK(0xB9857C, 0xB98554);
                }
                else
                {
                    R.u64(a0, g.read<uint8_t>(R.u32(t0)));
                    if (g.read<uint8_t>(possession) == R(a0))
                        g.write<uint8_t>(advantage, 0);
                }
            }
            R.u64(v1, g.read<uint8_t>(pending));
            if (R(v1))
            {
                R.s32(v1, highCC);
                g.write<uint8_t>(advantage, 0);
                PES6_BACK(0xB98588, 0xB98564);
            }
            return leafReturn(g);
        }

        Result foulTick(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            const auto countdown = g.read<uint8_t>(foul + 0x1E);
            if (countdown)
                g.write<uint8_t>(foul + 0x1E, countdown - 1);
            R.s32(v0, highCC);
            R.s32(v1, g.read<uint32_t>(foul + 0x20) + 1);
            g.write(foul + 0x20, R.u32(v1));
            PES6_CALL(0xB98470, 0xB985D4);
            if (!g.call(0xB97E60, 0xB985DC) || !g.call(0xB970C0, 0xB985E4))
                return Result::Resumed;
            R.u64(a0, R(v0));
            R.s32(a1, 0xCBCD90);
            PES6_CALL(0xB966A0, 0xB985F4);
            return frame.leafReturn(0xB98600);
        }

        Result countCard(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t player = R.u32(a0);
            const bool red = R(a1) == 4;
            Frame frame{g, 16, 0, 0, 0};
            if (!Guest::isPlainRam(player, 19) || !frame.enter())
                return Result::Declined;
            if (red || R(a1) == 3)
            {
                const auto team = g.read<uint8_t>(player + 18);
                const auto slot = g.read<uint8_t>(player + 17);
                R.u64(a2, team);
                R.s32(a1, red ? reds : yellows);
                R.s32(a0, 105 * team);
                R.s32(v1, R.u32(a1) + teamStride * team + slotStride * slot);
                R.s32(v0, g.read<uint8_t>(R.u32(v1)) + 1);
                g.write<uint8_t>(R.u32(v1), R.u32(v0));
                PES6_CALL(0x9A1580, red ? 0xB94D58 : 0xB94D00);
            }
            else
                R.s32(v1, R(a1) == 2 ? 2 : 1);
            return frame.leafReturn(0xB94D64);
        }

        Result checkDismissal(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t player = R.u32(a0);
            Frame frame{g, 16, 0, 0, 0};
            if (!Guest::isPlainRam(player, 19) || !frame.enter())
                return Result::Declined;
            R.u64(a1, g.read<uint8_t>(player + 17));
            R.u64(v1, g.read<uint8_t>(player + 18));
            R.s32(t1, 105 * R.u32(a1));
            R.s32(a3, teamStride * R.u32(v1));
            R.s32(t0, slotStride * R.u32(a1));
            const uint32_t offset = R.u32(a3) + R.u32(t0);
            R.u64(a2, g.read<uint8_t>(yellows + offset));
            R.u64(at, R(a2) < 2);
            if (R(at))
                R.u64(a2, g.read<uint8_t>(reds + offset));
            R.u64(t2, !R(at) || R(a2) != 0);
            if (R(t2))
            {
                R.u64(v0, g.read<uint8_t>(player + 16));
                R.u64(a0, R(v1));
                R.u64(a2, R(v0) == 0);
                PES6_CALL(0xB94B20, 0xB94B00);
                if (g.backEdge(0xB94AF0))
                    return Result::Resumed;
            }
            return frame.leafReturn(0xB94B10);
        }

        void clearFoul(Guest &g, Regs R)
        {
            R.s32(v1, highCC);
            R.s32(a0, highCC);
            g.write<uint8_t>(advantage, 0);
            g.write<uint8_t>(pending, 0);
            g.write<uint16_t>(delay, 0);
        }

        // The box test truncates before taking the absolute value, including negu's wrap.
        bool ballInBox(Guest &g, Regs R)
        {
            auto &f = R.c->f;
            R.s32(v1, g.read<uint32_t>(R.u32(gp) - 32252));
            auto coordinate = [&](uint32_t offset, uint32_t limit) {
                const int32_t n = ps2::truncToInt(g.read<float>(R.u32(v1) + offset));
                f[1] = ps2::fromInt(n > 0 ? n : int32_t(0u - uint32_t(n)));
                R.s32(v0, limit);
                std::memcpy(&f[0], &limit, 4);
            };
            coordinate(16, 0x46106400); // 9241
            if (R.compare(FPU_C_OLE_S(f[1], f[0])))
                return false;
            coordinate(24, 0x45A14000); // 5160
            return R.compare(FPU_C_OLT_S(f[1], f[0]));
        }

        // Two copies of the delay calculation, with distinct call sites and resume labels.
        Result setWhistleDelay(Guest &g, bool severe)
        {
            auto *c = g.ctx();
            Regs R{c};
            if (ballInBox(g, R))
            {
                R.u64(a1, g.read<uint8_t>(R.u32(s1) + 19));
                R.u64(a0, R(s1));
                PES6_CALL(0x98F0C0, severe ? 0xB97FEC : 0xB981A0);
                if (R(v0))
                    R.s32(a0, 1);
                else
                {
                    const auto rate = g.read<uint8_t>(timing);
                    multiply(c, 0x2AAAaaab, rate);
                    R.u64(v1, 0);
                    R.s32(v0, rate / 6);
                    R.u64(a0, R(v0));
                    PES6_CALL(0xBBB8C0, severe ? 0xB980B8 : 0xB983A8);
                    R.u64(a1, g.read<uint8_t>(timing));
                    multiply(c, 0x66666667, R.u32(a1));
                    R.s32(v1, R.u32(a1) / 10);
                    R.s32(a0, R.u32(v1) + R.u32(v0));
                    PES6_BACK(severe ? 0xB980E8 : 0xB983D8, severe ? 0xB98024 : 0xB981D8);
                }
            }
            else
            {
                R.u64(v0, g.read<uint8_t>(timing));
                R.s32(a0, R.u32(v0) / 4);
                PES6_CALL(0xBBB8C0, severe ? 0xB9800C : 0xB981C0);
                R.s32(v1, g.read<uint8_t>(timing) / 2);
                R.s32(a0, R.u32(v1) + R.u32(v0));
            }
            R.s32(v1, highCC);
            g.write<uint16_t>(delay, R.u32(a0));
            if (!severe)
                PES6_BACK(0xB981DC, 0xB9802C);
            return Result::Done;
        }

        // 0xB981E4. A valid 591E4C takes priority over the possession ID.
        Result whistleBySide(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            R.s32(a0, g.read<uint32_t>(R.u32(gp) - 32252));
            const auto state = g.read<uint16_t>(R.u32(a0) + 132);
            R.u64(a1, state);
            const bool usePossession = (state >= 1 && state <= 4) || state == 8;
            if (usePossession)
            {
                R.u64(a0, g.read<uint8_t>(possession));
                R.u64(v1, g.read<uint8_t>(victim));
                if (R(a0) == R(v1))
                {
                    R.s32(a0, 1);
                    R.s32(v1, g.read<uint32_t>(pending + 4));
                    if (R(v1) == 1)
                    {
                        clearFoul(g, R);
                        PES6_BACK(0xB98420, 0xB9802C);
                        return Result::Done;
                    }
                }
                if (g.backEdge(0xB98228))
                    return Result::Resumed;
            }
            R.u64(a2, 0);
            auto validActor = [&](uint32_t address, uint32_t site) {
                R.u64(v1, g.read<uint8_t>(address));
                R.u64(at, R(v1) > 0 && R(v1) < actorCount);
                R.u64(a0, R(at));
                c->branch_pc = site;
                c->in_delay_slot = false;
                return R(at) != 0;
            };
            const bool primary = validActor(0x591E4C, 0xB98238);
            if (primary)
            {
                R.u64(a0, R(v1));
                PES6_BACK(0xB98430, 0xB98258);
            }
            else
            {
                if (g.backEdge(0xB98298))
                    return Result::Resumed;
                R.s32(v1, usePossession ? state : 4);
            }
            if (primary || (usePossession && validActor(possession, 0xB982E8)))
            {
                R.u64(a1, actorIndex(c, R.u32(v1)));
                R.s32(a0, actorStride * R.u32(a1));
                R.s32(v1, actors);
                R.s32(a2, actors + R.u32(a0));
                c->branch_pc = primary ? 0xB98290 : 0xB98324;
                R.u64(a0, g.read<uint8_t>(R.u32(a2) + 19));
                R.u64(v1, g.read<uint8_t>(R.u32(s1) + 19));
                if (R(a0) == R(v1))
                {
                    R.u64(v0, g.read<uint8_t>(timing));
                    R.s32(a0, R.u32(v0) / 4);
                    PES6_CALL(0xBBB8C0, 0xB98440);
                    R.s32(v1, highCC);
                    g.write<uint16_t>(delay, R.u32(v0));
                    PES6_BACK(0xB9844C, 0xB9802C);
                    return Result::Done;
                }
                R.u64(v1, g.read<uint8_t>(R.u32(s0) + 19));
                if (R(a0) == R(v1))
                {
                    clearFoul(g, R);
                    PES6_BACK(0xB98380, 0xB9802C);
                    return Result::Done;
                }
            }
            return g.backEdge(0xB9802C) ? Result::Resumed : Result::Done;
        }

        Result scheduleWhistle(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            R.u64(v1, g.read<uint16_t>(delay) != 0);
            if (R(v1))
                return frame.leafReturn(0xB98460);
            if (g.read<uint8_t>(pending))
            {
                R.s32(s1, actors + actorStride * actorIndex(c, g.read<uint8_t>(offender)));
                R.s32(a0, actors);
                R.s32(a1, actorStride * actorIndex(c, g.read<uint8_t>(victim)));
                R.s32(s0, actors + R.u32(a1));
                R.s32(v0, highCC);
                R.s32(v1, g.read<uint32_t>(pending + 4) + 1);
                g.write(pending + 4, R.u32(v1));
                PES6_CALL(0x9B2B30, 0xB97F28);
                if (R(v0)) // ball out
                {
                    R.s32(a0, 1);
                    R.s32(v1, highCC);
                    g.write<uint16_t>(delay, 1);
                    PES6_BACK(0xB98090, 0xB98064);
                }
                else
                {
                    R.u64(v0, g.read<uint8_t>(foul + 0x16));
                    R.u64(at, R(v0) < 41);
                    const bool severe = !R(at);
                    if (!severe)
                    {
                        R.u64(a0, R(s0));
                        PES6_CALL(0xA07F50, 0xB980F0);
                    }
                    const auto result = !severe && R(v0) ? whistleBySide(g) : setWhistleDelay(g, severe);
                    if (result == Result::Resumed)
                        return result;
                    R.s32(a0, 2 * g.read<uint8_t>(timing));
                    R.s32(v1, g.read<uint32_t>(pending + 4));
                    R.u64(at, R(a0) < R(v1));
                    if (R(at))
                        clearFoul(g, R);
                }
            }
            R.u64(v1, g.read<uint16_t>(delay));
            R.u64(at, R(v1) != 0);
            if (R(at))
            {
                R.s32(v1, highCC);
                g.write<uint8_t>(pending, 0);
            }
            return frame.leafReturn(0xB98460);
        }

        // 0xB98970. The compiler unrolled four adjustments twice. The original and
        // adjusted halfword tables both survive in the frame. f3..f0 temporarily hold
        // the profile factors in reverse order, then the divisions overwrite them.
        void prepareThresholds(Guest &g, Regs R)
        {
            const uint32_t sp = g.sp(), profile = R.u32(v0) + 14;
            constexpr int16_t points[] = {35, 50, 100, 100};
            constexpr int16_t minimum[] = {10, 40, 40, 100};
            auto &f = R.c->f;
            R.s32(s1, sp + 218);
            R.s32(s7, sp + 220);
            R.s32(s6, sp + 222);
            R.s32(s8, sp + 202);
            for (int i = 0; i < 4; ++i)
            {
                g.write(sp + 208 + 2 * i, points[i]);
                g.write(sp + 216 + 2 * i, points[i]);
                g.write(sp + 192 + 2 * i, minimum[i]);
                g.write(sp + 200 + 2 * i, minimum[i]);
            }
            f[5] = 0.5f;
            f[6] = 2.0f;
            auto adjustment = [&](float factor, float half) {
                return ps2::truncToInt(ps2::mul(f[5], ps2::mul(factor, half)));
            };
            for (int i = 0; i < 4; ++i)
            {
                const float parameter = ps2::fromInt(g.read<uint8_t>(profile + i));
                f[3 - i] = g.fdiv(ps2::sub(49.5f, parameter), 49.5f);
                const int delta = adjustment(f[3 - i], g.fdiv(ps2::fromInt(points[i]), f[6]));
                g.write<int16_t>(sp + 216 + 2 * i, points[i] + delta);
                if (i == 3)
                    R.s32(t4, delta);
            }
            R.s32(t5, 100);
            R.s32(t3, 100);
            R.s32(t7, squad + 0xE4 + teamStride * g.read<uint8_t>(R.u32(s4) + 18));
            R.s32(t6, R.u32(t7) + slotStride * g.read<uint8_t>(R.u32(s4) + 17));
            R.s32(s2, g.read<int16_t>(R.u32(t6)));
            R.s32(s3, int16_t(R.u32(s0) + R.u32(s2)));
            R.s32(s5, 1);
            R.s32(t1, 10);
            R.s32(a3, 40);
            R.s32(a1, 40);
            R.u64(a0, g.read<uint8_t>(0x591DCD));
            constexpr int deltaRegs[] = {t2, t0, a2, v1};
            for (int i = 0; i < 4; ++i)
            {
                f[4 - i] = g.fdiv(ps2::fromInt(minimum[i]), f[6]);
                const int delta = adjustment(f[3 - i], f[4 - i]);
                R.s32(deltaRegs[i], delta);
                g.write<int16_t>(sp + 200 + 2 * i, minimum[i] + delta);
                if (i == 3)
                {
                    std::memcpy(&f[0], &delta, 4); // trunc.w.s
                    R.s32(v0, minimum[i] + delta);
                }
            }
            R.c->branch_pc = 0xB98D50;
            R.c->in_delay_slot = false;
        }

        // s0 severity, s2 previous points, s3 proposed points, s5 sanction.
        Result gradeSanction(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp();
            prepareThresholds(g, R);
            bool allowWarning = !R(a0);
            if (R(a0) == 1)
            {
                if (!g.call(0x9A01D0, 0xB98D60))
                    return Result::Resumed;
                R.s32(a0, 15 * R.u32(v0));
                R.s32(v1, 0x590000);
                R.s32(v0, g.read<uint32_t>(0x591E0C));
                allowWarning = R(a0) < R(v0);
                R.u64(v0, allowWarning);
            }
            auto less = [&](int lhs, int rhs) {
                R.u64(at, R.s(lhs) < R.s(rhs));
                return R(at) != 0;
            };
            if (allowWarning)
            {
                R.s32(v0, g.read<int16_t>(sp + 216));
                bool warn = false;
                if (less(s2, v0))
                {
                    R.s32(v1, int16_t(R.u32(s3)));
                    if (!less(v1, v0))
                    {
                        R.s32(v0, g.read<int16_t>(R.u32(s1)));
                        if (less(v1, v0))
                        {
                            R.s32(v0, g.read<int16_t>(sp + 200));
                            warn = less(v0, s0);
                        }
                    }
                }
                if (warn)
                {
                    R.s32(s5, 2);
                    PES6_BACK(0xB99034, 0xB98D84);
                }
                else if (g.backEdge(0xB98D84))
                    return Result::Resumed;
            }

            // First yellow excludes a simultaneous crossing of the red threshold.
            const uint32_t player = R.u32(s4);
            const uint32_t team = g.read<uint8_t>(player + 18);
            const uint32_t slot = g.read<uint8_t>(player + 17);
            R.s32(a1, 105 * team);
            R.s32(v1, yellows + teamStride * team);
            R.s32(a0, yellows);
            R.u64(v0, g.read<uint8_t>(R.u32(v1) + slotStride * slot));
            const bool booked = R(v0) != 0;
            // Delay slots visible at the backward branch from 0xB99048.
            if (booked)
                c->branch_pc = 0xB98DC8;
            const int threshold = booked ? a0 : a1;
            const int total = booked ? v1 : a0;
            R.s32(threshold, g.read<int16_t>(R.u32(booked ? s7 : s1)));
            if (less(s2, threshold))
            {
                R.s32(total, int16_t(R.u32(s3)));
                bool crossed = !less(total, threshold);
                if (crossed && !booked)
                {
                    R.s32(v1, g.read<int16_t>(R.u32(s6)));
                    crossed = less(total, v1);
                }
                if (crossed)
                {
                    R.s32(v1, g.read<int16_t>(booked ? sp + 204 : R.u32(s8)));
                    if (less(v1, s0))
                    {
                        R.s32(s5, 3);
                        c->branch_pc = booked ? 0xB98E5C : 0xB98E14;
                    }
                    else
                    {
                        R.s32(v1, R.u32(threshold) - 1);
                        R.s32(s3, int16_t(R.u32(v1)));
                        c->branch_pc = booked ? 0xB98E54 : 0xB98E20;
                    }
                }
            }
            R.s32(a0, g.read<int16_t>(R.u32(s6)));
            if (less(s2, a0))
            {
                R.s32(v1, int16_t(R.u32(s3)));
                if (!less(v1, a0))
                {
                    R.s32(v1, g.read<int16_t>(sp + 206));
                    if (less(v1, s0))
                    {
                        R.s32(s5, 4);
                        c->branch_pc = 0xB98EA4;
                    }
                    else
                    {
                        if (!booked)
                            R.s32(s5, 3);
                        R.s32(s3, int16_t(R.u32(a0) - 1));
                        c->branch_pc = 0xB98EC0;
                    }
                }
            }
            R.s32(v1, 5);
            R.u64(v0, g.read<uint8_t>(0x591C09));
            if (R(v0) == 5)
            {
                R.s32(s5, 1);
                PES6_BACK(0xB99050, 0xB98EC8);
            }
            else if (g.backEdge(0xB98EC8))
                return Result::Resumed;
            R.u64(at, R.s(s5) > 0 && R.s(s5) < 5);
            if (!R(at))
            {
                R.s32(s5, 1);
                PES6_BACK(0xB99058, 0xB98EE0);
            }
            return Result::Done;
        }

        // 0xB98734. The random reduction changes sign with the team. MOVN copies
        // all 128 bits of v1, including the upper half left by the random routine.
        void adjustSeverity(Regs R)
        {
            auto *c = R.c;
            R.s32(a0, 1);
            R.s32(v1, -1);
            if (R(a1))
                SET_GPR_VEC(c, a0, GPR_VEC(c, v1));
            const int32_t roll = int32_t(R(a1) ? 0u - R.u32(v0) : R.u32(v0));
            multiply(c, 0x38E38E39, roll);
            R.s32(a0, roll < 0);
            R.s32(v1, c->hi);
            c->f[1] = 2.5f;
            const int16_t steps = int16_t((R.s(v1) >> 1) + R.s(a0));
            const int32_t change = ps2::truncToInt(ps2::mul(c->f[1], ps2::fromInt(steps)));
            std::memcpy(&c->f[0], &change, 4);
            const int16_t severity = int16_t(R.u32(s2) - int16_t(change));
            R.s32(s2, severity < 0 ? 0 : severity);
        }

        // 0xB98F6C. Minor contacts on the matching side get a further profile test.
        Result minorContact(Guest &g, Regs R)
        {
            auto *c = g.ctx();
            R.s32(v0, g.read<int16_t>(R.u32(s4) + 20));
            c->f[12] = c->f[20];
            c->f[13] = c->f[22];
            R.s32(s5, 0u - R.u32(v0));
            PES6_CALL(0xBDBB60, 0xB98F74);
            if (R(s5) == R(v0))
            {
                R.u64(a0, 0);
                PES6_CALL(0xBA9400, 0xB98F84);
                R.u64(s5, R(v0));
                R.s32(a0, 99);
                PES6_CALL(0xBBB8C0, 0xB98F90);
                R.u64(v1, g.read<uint8_t>(R.u32(s5) + 18));
                R.u64(v0, R.s(v1) < R.s(v0));
                if (!R(v0))
                    R.u64(at, R.s(s0) < 9);
                if (R(v0) || R(at))
                    R.s32(s2, int16_t(R.u32(s2) - 10));
                R.s32(v0, int16_t(R.u32(s2)));
                if (R.s(v0) < 0)
                {
                    R.u64(s2, 0);
                    PES6_BACK(0xB98FD0, 0xB987D0);
                    return Result::Done;
                }
            }
            return g.backEdge(0xB987D0) ? Result::Resumed : Result::Done;
        }

        // 0xB987F4. Type zero starts one of the two timers. Other types
        // supply a delay directly. The pad table has eight 40-byte entries.
        Result recordContact(Guest &g, Regs R)
        {
            auto *c = g.ctx();
            for (int i = 0; i < 3; ++i)
                g.write(0x591E58 + i * 4, c->f[20 + i]);
            SET_GPR_VEC(c, v0, g.read<__m128i>(g.sp() + 176));
            g.write<uint8_t>(offender, R.u32(v0));
            g.write<uint8_t>(victim, R.u32(s1));
            g.write<uint8_t>(advantage, !R(s3) && R(s7));
            g.write<uint32_t>(advantage + 4, 0);
            g.write<uint8_t>(pending, !R(s3) && !R(s7));
            g.write<uint32_t>(pending + 4, 0);
            if (R(s3))
                g.write<uint16_t>(delay, R.u32(s6));
            if (!R(s8))
            {
                g.write<uint8_t>(foul + 0x15, 0);
                const auto actor = actors + actorStride * actorIndex(c, R.u32(s1));
                const auto info = g.read<uint32_t>(actor + 4);
                const auto attributes = g.read<uint32_t>(info + 4);
                g.write(foul + 0x16, g.read<uint8_t>(attributes + 12));
            }
            g.write<uint8_t>(foul + 0x10, R.u32(s3));
            g.write<uint8_t>(foul + 0x14, 0);
            R.u64(a0, 0);
            R.s32(v1, 0x592800);
            for (;;)
            {
                if (R(s1) == g.read<uint8_t>(R.u32(v1) + 16))
                {
                    R.s32(v0, highCC);
                    R.s32(v1, g.read<uint8_t>(R.u32(v1)) + 1);
                    g.write<uint8_t>(foul + 0x14, R.u32(v1));
                    break;
                }
                R.s32(a0, R.u32(a0) + 1);
                R.u64(v0, R(a0) < 8);
                R.s32(v1, R.u32(v1) + 40);
                if (!R(v0))
                    break;
                PES6_BACK(0xB98960, 0xB98924);
            }
            R.u64(a0, 0);
            PES6_CALL(0xBA9400, 0xB98968);
            return Result::Done;
        }

        // 0xB98610 (offender, victim, type, severity, delay, advantage).
        Result registerFoul(Guest &g)
        {
            auto *c = g.ctx();
            Regs R{c};
            Frame frame{g, 240, 160, 9, 3};
            if (!Guest::isPlainRam(R.u32(a0), 236) || !Guest::isPlainRam(R.u32(a1), 236) || !frame.enter())
                return Result::Declined;
            auto reject = [&]() {
                R.u64(v0, 0);
                return frame.leafReturn(0xB99094);
            };
            R.u64(s7, R(t1));
            R.u64(s6, R(t0));
            R.u64(s4, R(a0));
            R.u64(s3, R(a2));
            R.u64(s2, R(a3));
            R.s32(v1, int16_t(R.u32(s2)));
            R.u64(at, R.s(v1) > 0);
            R.u64(s8, g.read<uint8_t>(foul + 0x24));
            g.write<uint8_t>(foul + 0x24, 0);
            if (!R(at) || g.read<uint8_t>(0x5926FD))
                return reject();
            R.u64(at, g.read<uint16_t>(delay) || g.read<uint16_t>(0xCBD2A0));
            if (R(at))
                return reject();

            // Unknown types retain the three words already in the frame.
            const uint32_t point = R(s3) > 3 ? g.sp() : R.u32(R(s3) == 1 ? s4 : a1);
            for (int i = 0; i < 3; ++i)
                c->f[20 + i] = g.read<float>(point + 224 + i * 4);
            R.u64(v0, g.read<uint8_t>(R.u32(s4)));
            R.u64(s1, g.read<uint8_t>(R.u32(a1)));
            R.s32(a0, g.read<int8_t>(R.u32(gp) - 19484));
            g.write128(g.sp() + 176, g.reg128(v0));
            PES6_CALL(0xBBB8C0, 0xB9872C);
            if (R(v0))
            {
                R.u64(a1, g.read<uint8_t>(R.u32(s4) + 18));
                adjustSeverity(R);
            }
            R.s32(s0, int16_t(R.u32(s2)));
            if (R.s(s0) < 20 && minorContact(g, R) == Result::Resumed)
                return Result::Resumed;
            R.s32(v1, 5);
            R.u64(v0, g.read<uint8_t>(0x591C09));
            if (R(v0) == 5)
            {
                if (!g.call(0xB297D0, 0xB98FD8))
                    return Result::Resumed;
                if (!R(v0))
                    return reject();
                R.s32(s2, 1);
                PES6_BACK(0xB98FE8, 0xB987E4);
            }
            R.s32(s0, int16_t(R.u32(s2)));
            if (R.s(s0) <= 0)
                return reject();
            if (recordContact(g, R) == Result::Resumed || gradeSanction(g) == Result::Resumed)
                return Result::Resumed;

            // 0xB98EE0. Only propose the points here. The restart commits them.
            g.write<uint8_t>(foul + 0x11, R.u32(s5));
            const auto team = g.read<uint8_t>(R.u32(s4) + 18);
            const auto ticks = 4 * g.read<uint8_t>(timing);
            const auto slot = g.read<uint8_t>(R.u32(s4) + 17);
            R.s32(a3, 105 * team);
            g.write<uint16_t>(squad + 0xE6 + teamStride * team + slotStride * slot, R.u32(s3));
            multiply(c, 0x55555556, ticks);
            R.u64(a2, 0);
            R.s32(a1, c->hi);
            g.write<uint32_t>(foul + 0x20, 0);
            R.s32(a0, highCC);
            R.s32(v0, 1);
            R.s32(v1, ticks / 3);
            g.write<uint8_t>(foul + 0x1E, R.u32(v1));
            return frame.leafReturn(0xB99094);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addFoulRewrites()
    {
        Rewrite leaf{"Pes6Foul_AdvantageWindow", "fouls", 0xB98470, advantageWindow,
                     false, 64, 2, 0, 0, {{foul, 16}}};
        leaf.image = "game";
        add(leaf);

        // Calls are resumable. Include callees' indirect writes in the comparison.
        auto referee = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t stack, uint32_t returns = 0) {
            Rewrite r{name, "fouls", addr, fn, false, 400000, 50000, stack, returns, {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        referee("Pes6Foul_ScheduleWhistle", 0xB97E60, scheduleWhistle, 1024);
        referee("Pes6Foul_Tick", 0xB985A0, foulTick, 4096);
        referee("Pes6Foul_Register", 0xB98610, registerFoul, 1024, 1u << v0);
        referee("Pes6Foul_CountCard", 0xB94C80, countCard, 512);
        referee("Pes6Foul_CheckDismissal", 0xB94A70, checkDismissal, 1024);
    }
}
