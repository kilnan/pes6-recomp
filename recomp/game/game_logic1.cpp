// Match overlay. Keep live loop counters in the guest registers at every scheduler stop.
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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        enum Field : uint32_t
        {
            actorId = 0, info = 4, role = 0x10, slot = 0x11, team = 0x12, side = 0x13,
            direction = 0x14, action = 0x16, facing = 0x26, posX = 0xE0, posZ = 0xE8,
            ballBearing = 0x10C, ballDistance = 0x110, ballRange = 0x114,
            ownGoalBearing = 0x118, goalDistance = 0x11C, farGoalBearing = 0x120,
            farGoalDistance = 0x124, playerBearings = 0x128, playerDistances = 0x158,
            nearestIds = 0x1B4
        };
        constexpr uint32_t actors = 0x58E5B0, actorStride = 0x240;
        constexpr uint32_t bearingTo = 0x9B3480, distanceSquared = 0x9B33A0;

        // trunc.w.s followed by mfc1 leaves the integer bits in both registers.
        void truncate(Regs r, int dst, int fp, float value)
        {
            const int32_t n = ps2::truncToInt(value);
            r.c->f[fp] = std::bit_cast<float>(n);
            r.s32(dst, n);
        }

        // 973EC0. Ball every tick. Refresh goals and both proximity lists on alternate
        // ticks, except for the side's two ball chasers and explicitly forced updates.
        Result updatePlayerDistances(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 128, 112, 6, 2};
            if (!frame.enter()) return Result::Declined;
            r.u64(s0, r(a0));
            const uint32_t player = r.u32(s0);
            r.u64(s1, 1);
            if (!r(a1))
            {
                const auto id = g.read<uint8_t>(player + actorId);
                r.s32(v1, g.read<uint32_t>(0x591DC4) & 1);
                if (r(v1) != (id & 1))
                {
                    r.s32(v1, 2 * g.read<uint8_t>(player + side));
                    const uint32_t chasers = 0x591E4F + r.u32(v1);
                    r.u64(s1, id == g.read<uint8_t>(chasers) || id == g.read<uint8_t>(chasers + 1));
                }
            }

            // Bearing uses the live ball. Range uses the selected X/Z trajectory sample.
            const auto ball = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            r.s32(v0, ball());
            f[12] = g.read<float>(r.u32(v0) + offsetof(game::Pes6Ball, pos));
            f[13] = g.read<float>(r.u32(v0) + offsetof(game::Pes6Ball, pos) + 8);
            r.u64(a0, r(s0));
            PES6_CALL(bearingTo, 0x973F68);
            g.write<uint16_t>(player + ballBearing, r(v0));
            r.s32(v1, 4 * g.read<uint8_t>(0x5926DC));
            r.s32(v0, ball() + r.u32(v1));
            truncate(r, a1, 1, g.read<float>(r.u32(v0) + offsetof(game::Pes6Ball, unk_47C)));
            truncate(r, a2, 0, g.read<float>(r.u32(v0) + offsetof(game::Pes6Ball, unk_B7C)));
            r.u64(a0, r(s0));
            PES6_CALL(distanceSquared, 0x973FA0);
            g.write<uint32_t>(player + ballDistance, r(v0));
            r.s32(v0, r.u32(v0));

            // Convert an unsigned square to float, folding the lost bit into bit 0.
            const bool large = r.s(v0) < 0;
            if (large)
            {
                r.s32(v1, (r.u32(v0) >> 1) | (r.u32(v0) & 1));
                r.s32(v0, r.u32(v0) & 1);
            }
            const auto square = r.u32(large ? v1 : v0);
            f[0] = std::bit_cast<float>(square);
            f[12] = ps2::fromInt(square);
            if (large) f[12] = ps2::add(f[12], f[12]);
            PES6_CALL(0x1CD9E0, 0x973FDC); // sqrt
            truncate(r, v1, 0, f[0]);
            g.write<uint32_t>(player + ballRange, r(v1));
            if (!r(s1)) return frame.leafReturn(0x974284);

            // The two goal centres are opposite points on the X axis.
            r.s32(v1, g.read<int16_t>(player + direction));
            r.s32(v0, 0x46526400);
            f[0] = std::bit_cast<float>(r.u32(v0));
            f[1] = ps2::fromInt(int32_t(r.u32(v1)));
            f[21] = ps2::mul(f[0], f[1]);
            f[20] = FPU_NEG_S(f[21]);
            for (int end = 0; end < 2; ++end)
            {
                f[13] = 0;
                f[12] = FPU_MOV_S(f[20 + end]);
                r.u64(a0, r(s0));
                PES6_CALL(bearingTo, end ? 0x97404C : 0x974020);
                truncate(r, a1, 0, f[20 + end]);
                g.write<uint16_t>(player + (end ? farGoalBearing : ownGoalBearing), r(v0));
                r.u64(a0, r(s0));
                r.u64(a2, 0);
                PES6_CALL(distanceSquared, end ? 0x974064 : 0x974038);
                g.write<uint32_t>(player + (end ? farGoalDistance : goalDistance), r(v0));
            }

            // Collect the other active players. s1 addresses this team's list,
            // s2 walks the actors, s3 counts accepted IDs and s5 counts slots.
            r.u64(s4, 0);
            r.u64(s1, r(s0));
            for (;;)
            {
                r.u64(s3, 0);
                r.s32(s2, actors + (r(s4) ? 12 : 1) * actorStride);
                r.u64(s5, 0);
                for (;;)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0xBDB730, 0x9740A0);
                    if (r(v0) && r(s0) != r(s2))
                    {
                        const auto other = r.u32(s2);
                        r.s32(v1, g.read<uint8_t>(other + actorId));
                        r.s32(v0, r.u32(s1) + r.u32(s3));
                        g.write<uint8_t>(r.u32(v0) + nearestIds, r(v1));

                        // Heading uses integer deltas in pitch coordinates (inverted Z).
                        f[3] = g.read<float>(player + posZ);
                        f[2] = ps2::sub(f[3], g.read<float>(other + posZ));
                        f[0] = ps2::sub(g.read<float>(other + posX), g.read<float>(player + posX));
                        truncate(r, a0, 1, f[2]);
                        truncate(r, a1, 0, f[0]);
                        r.s32(s3, r.u32(s3) + 1);
                        PES6_CALL(0x1CD6B0, 0x9740EC);
                        const auto id = g.read<uint8_t>(other + actorId);
                        g.write<uint16_t>(player + playerBearings + 2 * id, r(v0));

                        // Re-read positions for the unrounded square. Preserve the FPU
                        // accumulator and compare bit, including the unsigned conversion.
                        f[0] = std::bit_cast<float>(0x4F000000u);
                        f[4] = g.read<float>(player + posZ);
                        f[3] = ps2::sub(f[4], g.read<float>(other + posZ));
                        f[2] = g.read<float>(player + posX);
                        f[1] = ps2::sub(f[2], g.read<float>(other + posX));
                        FPU_SET_ACC(c, ps2::mul(f[3], f[3]));
                        f[1] = ps2::add(c->f_acc, ps2::mul(f[1], f[1]));
                        const bool high = r.compare(FPU_C_OLE_S(f[0], f[1]));
                        truncate(r, a0, 0, high ? ps2::sub(f[1], f[0]) : f[1]);
                        if (high) r.u64(a0, r(a0) | 0xFFFFFFFF80000000ull);
                        const auto index = g.read<uint8_t>(other + actorId);
                        g.write<uint32_t>(player + playerDistances + 4 * index, r(a0));
                    }
                    r.s32(s5, r.u32(s5) + 1);
                    r.u64(v1, r.s(s5) < 11);
                    r.s32(s2, r.u32(s2) + actorStride);
                    if (!r(v1)) break;
                    PES6_BACK(0x974178, 0x9740A0);
                }

                // Fill unused slots so the sort can stop at the first sentinel.
                r.u64(at, r.s(s3) < 11);
                if (r(at))
                {
                    r.s32(a0, 255);
                    for (;;)
                    {
                        g.write<uint8_t>(r.u32(s1) + nearestIds + r.u32(s3), 255);
                        r.s32(s3, r.u32(s3) + 1);
                        r.u64(v1, r.s(s3) < 11);
                        if (!r(v1)) break;
                        PES6_BACK(0x9741A4, 0x974190);
                    }
                }
                r.s32(s4, r.u32(s4) + 1);
                r.u64(v1, r.s(s4) < 2);
                r.s32(s1, r.u32(s1) + 11);
                if (!r(v1)) break;
                PES6_BACK(0x9741B8, 0x974078);
            }

            // Stable bubble sort within each team. A swap itself jumps backwards,
            // before the index advances, and is a separate scheduler checkpoint.
            r.u64(t6, 0);
            r.u64(t5, r(s0));
            r.s32(a2, 255);
            r.s32(t2, 10);
            for (;;)
            {
                r.u64(t3, 0);
                for (;;)
                {
                    r.s32(t1, r.u32(t2) - r.u32(t3));
                    r.u64(at, r.s(t1) > 0);
                    r.u64(t4, 0);
                    while (r.s(t4) < r.s(t1))
                    {
                        r.s32(t0, r.u32(t5) + r.u32(t4));
                        const auto pair = r.u32(t0) + nearestIds;
                        r.s32(a3, g.read<uint8_t>(pair + 1));
                        if (r(a3) == r(a2)) break;
                        r.s32(a1, g.read<uint8_t>(pair));
                        r.s32(v1, g.read<uint32_t>(player + playerDistances + 4 * r.u32(a3)));
                        r.s32(a0, g.read<uint32_t>(player + playerDistances + 4 * r.u32(a1)));
                        r.u64(at, r(v1) < r(a0));
                        if (r(at))
                        {
                            g.write<uint8_t>(pair, r(a3));
                            g.write<uint8_t>(pair + 1, r(a1));
                            PES6_BACK(0x974258, 0x974220);
                        }
                        r.s32(t4, r.u32(t4) + 1);
                        r.u64(v1, r.s(t4) < r.s(t1));
                        if (!r(v1)) break;
                        PES6_BACK(0x974228, 0x9741E8);
                    }
                    r.s32(t3, r.u32(t3) + 1);
                    r.u64(v1, r.s(t3) < 10);
                    if (!r(v1)) break;
                    PES6_BACK(0x974238, 0x9741D8);
                }
                r.s32(t6, r.u32(t6) + 1);
                r.u64(v1, r.s(t6) < 2);
                r.s32(t5, r.u32(t5) + 11);
                if (!r(v1)) break;
                PES6_BACK(0x974248, 0x9741D0);
            }
            return frame.leafReturn(0x974284);
        }

        // 99DCB0. Build the eight virtual controllers consumed by the match scene.
        // Each 24-byte pad holds four button masks followed by eight analog bytes.
        Result buildVirtualPads(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 272, 112, 7, 0};
            if (!frame.enter()) return Result::Declined;
            const auto sp = g.sp();
            constexpr uint32_t readers = 0xC9A450, buttonMap = 0xC9A3E0, analogMap = 0xCAA300;
            constexpr uint32_t pads = 0xCB62B0;
            r.s32(v1, 0xCA0000);
            r.u64(s0, 0);
            r.u64(at, 1);
            // The four function pointers travel through the floating-point registers.
            for (int i = 0; i < 4; ++i)
            {
                c->f[3 - i] = g.read<float>(readers + 4 * i);
                g.write(sp + 256 + 4 * i, c->f[3 - i]);
            }
            r.s32(s3, sp + 244);
            r.s32(s2, sp + 248);
            r.s32(s6, sp + 252);
            for (;;)
            {
                r.s32(a1, 24 * r.u32(s0));
                r.s32(s4, pads + r.u32(a1));
                r.u64(s5, 0);
                r.u64(v1, 1);
                for (int i = 0; i < 4; ++i)
                    g.write<uint32_t>(sp + 240 + 4 * i, r.u32(s4) + 4 * i);

                // Read one physical button mask at a time, clearing its virtual destination first.
                for (;;)
                {
                    const auto entry = sp + 4 * r.u32(s5);
                    r.u64(a0, r(s0));
                    r.s32(s1, g.read<uint32_t>(entry + 240));
                    r.s32(v0, g.read<uint32_t>(entry + 256));
                    g.write<uint32_t>(r.u32(s1), 0);
                    PES6_CALL(r.u32(v0), 0x99DDCC);

                    // Copy the 28 source bit numbers in pairs into the guest frame.
                    r.u64(t0, 0);
                    r.s32(a3, buttonMap);
                    r.s32(a2, sp + 128);
                    r.s32(a1, 14);
                    for (;;)
                    {
                        r.s32(a0, g.read<uint32_t>(r.u32(a3)));
                        r.s32(v1, g.read<uint32_t>(r.u32(a3) + 4));
                        g.write<uint32_t>(r.u32(a2), r(a0));
                        g.write<uint32_t>(r.u32(a2) + 4, r(v1));
                        r.s32(a1, r.u32(a1) - 1);
                        r.s32(a3, r.u32(a3) + 8);
                        r.s32(a2, r.u32(a2) + 8);
                        if (!r(a1)) break;
                        PES6_BACK(0x99DE00, 0x99DDE8);
                    }

                    // Gather into virtual button order, then apply this pad's controls.
                    r.u64(at, 1);
                    r.s32(a0, 1);
                    for (;;)
                    {
                        const auto source = g.read<uint32_t>(sp + 128 + 4 * r.u32(a1));
                        r.s32(v1, 1u << (source & 31));
                        if (r(v0) & r(v1)) r.u64(t0, r(t0) | (1u << r.u32(a1)));
                        r.s32(a1, r.u32(a1) + 1);
                        r.u64(v1, r.s(a1) < 28);
                        if (!r(v1)) break;
                        PES6_BACK(0x99DE50, 0x99DE20);
                    }
                    g.write<uint32_t>(r.u32(s1), r(t0));
                    r.s32(a1, r.u32(t0));
                    r.u64(a0, r(s0));
                    PES6_CALL(0x2B9280, 0x99DE60);
                    r.s32(s5, r.u32(s5) + 1);
                    r.u64(v1, r.s(s5) < 4);
                    g.write<uint32_t>(r.u32(s1), r(v0));
                    if (!r(v1)) break;
                    PES6_BACK(0x99DE70, 0x99DDB8);
                }
                PES6_BACK(0x99DE78, 0x99DD60);

                // Of 24 physical channels, only destinations below eight are sampled.
                r.u64(s5, 0);
                r.u64(at, 1);
                for (;;)
                {
                    r.s32(a0, 4 * r.u32(s5));
                    r.s32(s1, g.read<uint32_t>(analogMap + r.u32(a0)));
                    r.u64(v1, r.s(s1) < 8);
                    if (r(v1))
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s5));
                        PES6_CALL(0x154160, 0x99DE84);
                        r.s32(v1, r.u32(s4) + r.u32(s1));
                        g.write<uint8_t>(r.u32(v1) + 16, r(v0));
                        PES6_BACK(0x99DE90, 0x99DD90);
                    }
                    r.s32(s5, r.u32(s5) + 1);
                    r.u64(v1, r.s(s5) < 24);
                    if (!r(v1)) break;
                    PES6_BACK(0x99DD98, 0x99DD70);
                }
                r.s32(s0, r.u32(s0) + 1);
                r.u64(v1, r.s(s0) < 8);
                if (!r(v1)) break;
                PES6_BACK(0x99DDA8, 0x99DD1C);
            }
            return frame.leafReturn(0x99DEB8);
        }

        // BDB730 / BDB8B0. The on-pitch test inlines the same squad checks with
        // a different frame and call sites. It also excludes action class 255.
        template<bool onPitch>
        Result rosterActive(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, onPitch ? 64u : 48u, onPitch ? 48u : 32u, onPitch ? 3 : 2, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr int playerReg = onPitch ? s2 : s1;
            r.u64(playerReg, r(a0));
            if (onPitch) r.u64(s1, 0);
            r.u64(s0, 0);
            const auto player = r.u32(playerReg);
            const auto object = g.read<uint32_t>(player + info);

            // Squad records are 0x348 bytes, 32 per team. Leave the intermediate
            // team multiplier and both field bases live even for a failed test.
            auto squadByte = [&](uint32_t field) {
                r.s32(a1, 105 * g.read<uint8_t>(player + team));
                r.s32(a0, 0x592980 + field);
                r.s32(v1, r.u32(a0) + (r.u32(a1) << 8));
                return g.read<uint8_t>(r.u32(v1) + 0x348 * g.read<uint8_t>(player + slot));
            };
            if (g.read<uint8_t>(object + 0x2C) == 1 && squadByte(0xD4) == 1 && squadByte(0xF8) == 0)
            {
                // In mode 5, bypass the last availability flag if both probes return zero.
                r.s32(v1, 5);
                r.s32(v0, g.read<uint8_t>(0x591C09));
                bool exempt = false;
                if (r(v0) == 5)
                {
                    PES6_CALL(0xB29E20, onPitch ? 0xBDB9A0 : 0xBDB818);
                    if (!r(v0))
                    {
                        PES6_CALL(0xB29C50, onPitch ? 0xBDB9B0 : 0xBDB828);
                        exempt = !r(v0);
                    }
                }
                r.u64(s0, exempt || squadByte(0x14) == 0);
            }
            if (onPitch && r(s0))
            {
                r.s32(v1, g.read<uint8_t>(player + action));
                r.u64(s1, r(v1) != 255);
            }
            r.u64(v0, r(onPitch ? s1 : s0));
            return frame.leafReturn(onPitch ? 0xBDBA50 : 0xBDB8A8);
        }

        // 99D5E0. Both passes skip the keeper. The formation bank has a 360-byte
        // team stride, active page index at +1, and 82 bytes per page.
        Result refreshFormationRoles(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t lineups = 0x591A90, formations = 0x5A2020;
            const auto page = [&](uint32_t base) {
                return base + 82 * g.read<uint8_t>(base + 1);
            };
            const auto firstOutfielder = [&] {
                // s1 is 0 or 11. Both passes perform the division, including HI/LO.
                c->lo = r.u32(s1) / 23;
                c->hi = r.u32(s1) % 23;
                r.s32(a1, c->hi + 2);
                r.s32(a0, actorStride * r.u32(a1));
                r.s32(v1, actors);
                return actors + r.u32(a0);
            };
            r.u64(s4, 0);
            for (;;)
            {
                r.s32(s1, 11 * r.u32(s4));
                r.s32(s0, r.u32(s1) + 2);
                r.s32(s5, firstOutfielder());
                r.u64(s3, 0);

                // Match the squad slot against positions 1..10 of the lineup.
                // Keep scanning after a hit, as a second match can replace the role.
                for (;;)
                {
                    r.u64(s2, 1);
                    for (;;)
                    {
                        r.s32(a3, g.read<uint8_t>(r.u32(s5) + team));
                        r.s32(v1, r.u32(s2));
                        r.s32(a2, g.read<uint8_t>(r.u32(s5) + slot));
                        c->lo = 139 * r.u32(a3);
                        c->hi = 0;
                        r.s32(a1, c->lo);
                        r.s32(a0, g.read<uint8_t>(lineups + r.u32(a1) + 7 + r.u32(v1)));
                        if (r(a2) == r(a0))
                        {
                            r.s32(a2, formations + 360 * r.u32(a3));
                            r.s32(v0, page(r.u32(a2)) + r.u32(v1));
                            r.s32(a1, g.read<uint8_t>(r.u32(v0) + 28));
                            r.u64(a0, r(s5));
                            PES6_CALL(0x2875F0, 0x99D7F4); // actor +10 = role
                            PES6_BACK(0x99D7FC, 0x99D688);
                        }
                        r.s32(s2, (r.u32(s2) + 1) & 255);
                        r.u64(v1, r.s(s2) < 11);
                        if (!r(v1)) break;
                        PES6_BACK(0x99D694, 0x99D658);
                    }
                    r.s32(s3, (r.u32(s3) + 1) & 255);
                    r.u64(v1, r.s(s3) < 10);
                    r.s32(s5, r.u32(s5) + actorStride);
                    if (!r(v1)) break;
                    PES6_BACK(0x99D6A8, 0x99D654);
                }

                // Resolve each assigned role back to its two formation coordinates.
                // AI stores them as two parallel ten-byte arrays per team.
                r.s32(t0, firstOutfielder());
                r.u64(a3, 0);
                r.u64(a1, 1);
                r.s32(v1, formations);
                r.s32(a0, 0xCB52A0);
                for (;;)
                {
                    const auto teamId = g.read<uint8_t>(r.u32(t0) + team);
                    r.s32(t6, r.u32(a0) + r.u32(a3));
                    r.s32(t4, g.read<uint8_t>(r.u32(t0) + role));
                    r.u64(a2, r(a1));
                    r.s32(t2, r.u32(t6) + 20 * teamId);
                    r.s32(t5, page(r.u32(v1) + 360 * teamId));
                    for (;;)
                    {
                        r.s32(t3, r.u32(a2));
                        r.s32(t1, g.read<uint8_t>(r.u32(t5) + 28 + r.u32(t3)));
                        if (r(t4) == r(t1))
                        {
                            const auto coords = r.u32(t5) + 6 + 2 * r.u32(t3);
                            r.s32(t3, g.read<uint8_t>(coords));
                            r.s32(t1, g.read<uint8_t>(coords + 1));
                            g.write<uint8_t>(r.u32(t2) + 0x3A4, r(t3));
                            g.write<uint8_t>(r.u32(t2) + 0x3AE, r(t1));
                            PES6_BACK(0x99D81C, 0x99D770);
                        }
                        r.s32(a2, (r.u32(a2) + 1) & 255);
                        r.u64(t1, r.s(a2) < 11);
                        if (!r(t1)) break;
                        PES6_BACK(0x99D77C, 0x99D758);
                    }
                    r.s32(a3, (r.u32(a3) + 1) & 255);
                    r.u64(a2, r.s(a3) < 10);
                    r.s32(t0, r.u32(t0) + actorStride);
                    if (!r(a2)) break;
                    PES6_BACK(0x99D790, 0x99D6FC);
                }
                r.s32(s4, (r.u32(s4) + 1) & 255);
                r.u64(v1, r.s(s4) < 2);
                if (!r(v1)) break;
                PES6_BACK(0x99D7A4, 0x99D604);
            }
            return frame.leafReturn(0x99D844);
        }

        // 9B4D70. The ring pointer addresses a four-byte header. Offsets below
        // include that header: 23 actor records at +4, ball rotation at +832,
        // XYZ at +840, two resource IDs at +848 and two status bytes at +852.
        Result recordFrame(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 160, 112, 7, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t cursor = 0x5A3030, stride = 852;
            constexpr uint16_t absent = 32767;
            const auto index = [&] { return g.read<uint16_t>(cursor); };
            const auto ring = [&] { return g.read<uint32_t>(r.u32(gp) - 32228); };
            const auto ball = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            // Every frame offset fits in 32 bits. Preserve both EE multiply units.
            const auto offset = [&] {
                c->hi = 0;
                return uint32_t(c->lo = index() * stride);
            };
            const auto offset1 = [&] {
                c->hi1 = 0;
                return uint32_t(c->lo1 = index() * stride);
            };
            const auto actorRecord = [&] { return ring() + offset() + r.u32(s3); };

            // An absolute sample becomes a backwards displacement in sixteenths
            // once its successor exists. The sentinel leaves an absent sample alone.
            auto previousDelta = [&](uint32_t dst, uint32_t xyz, uint32_t x, uint32_t y, uint32_t z) {
                if (g.read<uint16_t>(dst) == absent) return;
                const uint32_t cache[] = {x, y, z};
                f[2] = 16.0f;
                for (int i = 0; i < 3; ++i)
                {
                    f[1] = FPU_NEG_S(g.read<float>(xyz + 4 * i));
                    f[0] = ps2::mul(f[2], ps2::add(f[1], g.read<float>(cache[i])));
                    g.write<uint16_t>(dst + 2 * i, ps2::truncToInt(f[0]));
                }
            };

            // Start the frame, wrapping the previous index before slot zero. The
            // owner % 23 at 9B4DCC is dead: the stride multiply replaces HI/LO.
            r.s32(a0, index());
            r.s32(a1, r(a0) ? r.u32(a0) - 1 : 299);
            r.s32(v1, ring());
            r.s32(v0, stride);
            g.write<uint16_t>(r.u32(gp) - 19524, r(a0));
            r.s32(a0, 1);
            c->hi = 0;
            c->lo = stride * r.u32(a1);
            r.s32(s5, c->lo);
            r.s32(s4, actors);
            r.u64(s6, 0);
            r.u64(s3, 0);
            r.s32(s2, 0xCBAF50);
            r.s32(s1, 0xCBAEF0);
            r.s32(s0, 0xCBAE90);
            g.write<uint8_t>(r.u32(v1), 1);
            for (;;)
            {
                const auto actor = r.u32(s4);
                const auto anim = g.read<uint32_t>(actor + info);
                const auto rec = actorRecord();
                if (g.read<uint8_t>(anim + 0x2C))
                {
                    // Current clip, mirror and blend flags. Blend weight is stored
                    // as a byte, with a special value of one for an unblended pose.
                    const auto motion = g.read<uint16_t>(anim + 0x30) & 0x7FF;
                    g.write<uint16_t>(rec + 20, (g.read<uint16_t>(rec + 20) & 0xF800) | motion);
                    auto flags = g.read<uint8_t>(rec + 19);
                    flags = (flags & ~4) | ((g.read<uint8_t>(anim + 0x2D) & 1) << 2);
                    g.write<uint8_t>(rec + 19, flags);
                    const bool blend = g.read<uint8_t>(anim + 0x4C) != 0;
                    flags = (flags & ~8) | (blend ? 8 : 0);
                    g.write<uint8_t>(rec + 19, flags);
                    uint8_t weight = 1;
                    if (blend)
                    {
                        f[2] = g.read<float>(anim + 0x48);
                        f[1] = ps2::mul(255.0f, f[2]);
                        f[0] = std::bit_cast<float>(0x4F000000u);
                        const bool high = r.compare(FPU_C_OLE_S(f[0], f[1]));
                        weight = uint8_t(ps2::truncToInt(high ? ps2::sub(f[1], f[0]) : f[1]));
                    }
                    g.write<uint8_t>(rec + 10, weight);

                    // Consume the one-shot animation flag. t3..t6 survive into the
                    // attention getters with the original partial packed values.
                    r.s32(t5, rec);
                    r.s32(t4, (flags & ~3) | (g.read<uint8_t>(anim + 0x4D) & 3));
                    g.write<uint8_t>(rec + 19, r(t4));
                    r.s32(t6, g.read<uint8_t>(anim + 0x4E));
                    r.s32(t3, (r.u32(t6) & 1) << 4);
                    g.write<uint8_t>(rec + 19, (r.u32(t4) & ~16u) | r.u32(t3));
                    g.write<uint8_t>(anim + 0x4E, 0);
                    g.write(rec + 28, g.read<float>(anim + 0x38));
                    g.write(rec + 24, g.read<uint16_t>(actor + facing));

                    // Record the new absolute position and finish the last frame.
                    for (int i = 0; i < 3; ++i)
                        g.write<uint16_t>(rec + 4 + 2 * i, ps2::truncToInt(g.read<float>(actor + posX + 4 * i)));
                    previousDelta(ring() + r.u32(s5) + r.u32(s3) + 4, actor + posX,
                                  r.u32(s2), r.u32(s1), r.u32(s0));
                    f[2] = g.read<float>(actor + posX);
                    f[1] = g.read<float>(actor + posX + 4);
                    f[0] = g.read<float>(actor + posZ);
                    g.write(r.u32(s2), f[2]);
                    g.write(r.u32(s1), f[1]);
                    g.write(r.u32(s0), f[0]);
                    g.write<uint8_t>(rec + 18, 0);
                    g.write<uint8_t>(anim + 0x5B, 0);

                    // Previous clip occupies bits 13..23 of the shared motion word.
                    // Bit 12 is only set here, never cleared by the opposite case.
                    r.s32(t1, rec);
                    r.s32(t2, g.read<uint16_t>(anim + 0x3C));
                    g.write<uint32_t>(rec + 20, (g.read<uint32_t>(rec + 20) & 0xFF001FFFu)
                                                 | ((r.u32(t2) & 0x7FF) << 13));
                    r.s32(t0, g.read<uint8_t>(anim + 0x46));
                    auto clipFlags = (g.read<uint8_t>(rec + 21) & ~8) | ((r.u32(t0) & 1) << 3);
                    g.write<uint8_t>(rec + 21, clipFlags);
                    const auto attention = g.read<uint8_t>(anim + 8);
                    if (attention)
                    {
                        r.u64(at, attention < 128);
                        if (r(at)) g.write<uint8_t>(rec + 21, clipFlags | 16);
                    }
                    r.s32(a3, anim);
                    r.s32(a2, stride);
                    r.u64(a0, r(s4));
                    f[0] = g.read<float>(anim + 0x40);
                    g.write(rec + 32, f[0]);
                    r.s32(v1, offset1());
                    r.s32(v0, rec);
                    r.s32(a1, g.read<uint16_t>(anim + 0x44));
                    g.write<uint16_t>(rec + 26, r(a1));
                    PES6_CALL(0x27A5F0, 0x9B52E4);

                    // Pack the attention mode and target into one byte, then save
                    // the auxiliary byte and both 16-bit parameters.
                    for (int part = 0; part < 2; ++part)
                    {
                        r.s32(a3, index());
                        r.s32(a2, actorRecord());
                        r.s32(v1, part ? (r.u32(v0) & 31) << 3 : r.u32(v0) & 7);
                        r.u64(a0, r(s4));
                        r.s32(a1, g.read<uint8_t>(r.u32(a2) + 13));
                        r.s32(v0, (r.u32(a1) & (part ? 7 : 248)) | r.u32(v1));
                        g.write<uint8_t>(r.u32(a2) + 13, r(v0));
                        PES6_CALL(part ? 0x27A510 : 0x27A5A0, part ? 0x9B5360 : 0x9B5320);
                    }
                    for (int part = 0; part < 2; ++part)
                    {
                        r.s32(a2, index());
                        r.u64(a0, r(s4));
                        r.s32(a1, offset());
                        r.s32(v1, ring() + r.u32(a1) + r.u32(s3));
                        if (part) g.write<uint16_t>(r.u32(v1) + 14, r(v0));
                        else g.write<uint8_t>(r.u32(v1) + 12, r(v0));
                        PES6_CALL(part ? 0x27A530 : 0x27A540, part ? 0x9B53B0 : 0x9B5388);
                    }

                    // The last four bytes come from the actor's model.
                    r.s32(t1, offset());
                    const auto dst = ring() + r.u32(t1) + r.u32(s3);
                    g.write<uint16_t>(dst + 16, r(v0));
                    r.s32(a1, g.read<uint32_t>(actor + info));
                    r.s32(a0, g.read<uint32_t>(r.u32(a1)));
                    r.s32(t0, r.u32(a0));
                    r.s32(a3, r.u32(a0));
                    r.s32(a2, r.u32(a0));
                    offset1();
                    g.write<uint8_t>(dst + 36, g.read<uint32_t>(r.u32(a0) + 28));
                    for (int i = 0; i < 3; ++i)
                        g.write<uint8_t>(dst + 37 + i, g.read<uint8_t>(r.u32(a0) + 32 + i));
                    r.s32(v1, g.read<uint8_t>(r.u32(a0) + 34));
                    r.u64(at, r(v1) < 251);
                }
                else
                {
                    // Inactive actor: leave the rest of the reused slot intact.
                    r.s32(t1, offset());
                    r.s32(t2, absent);
                    r.s32(t0, 8729);
                    r.s32(a1, -2048);
                    r.s32(a2, 274);
                    r.s32(a3, offset1());
                    r.s32(a0, index());
                    r.s32(v1, rec);
                    g.write<uint16_t>(rec + 4, absent);
                    g.write<uint16_t>(rec + 8, 8729);
                    g.write<uint16_t>(rec + 20, (g.read<uint16_t>(rec + 20) & 0xF800) | 274);
                }
                r.s32(s6, r.u32(s6) + 1);
                r.u64(v0, r.s(s6) < 23);
                r.s32(s3, r.u32(s3) + 36);
                for (int reg : {s2, s1, s0}) r.s32(reg, r.u32(reg) + 4);
                r.s32(s4, r.u32(s4) + actorStride);
                if (!r(v0)) break;
                PES6_BACK(0x9B5528, 0x9B4E14);
            }

            // Resolve resources 4 and 5 for playback.
            r.s32(a0, 4);
            PES6_CALL(0x1A5F20, 0x9B5530);
            r.u64(a0, r(v0));
            PES6_CALL(0x208210, 0x9B5538);
            r.s32(a2, ring());
            r.s32(a1, index());
            r.s32(a0, 5);
            r.s32(v1, offset() + r.u32(a2));
            g.write<uint16_t>(r.u32(v1) + 848, r(v0));
            PES6_CALL(0x1A5F20, 0x9B555C);
            r.u64(a0, r(v0));
            PES6_CALL(0x208210, 0x9B5564);
            r.s32(t1, ring());
            const auto current = r.u32(t1) + offset();
            g.write<uint16_t>(current + 850, r(v0));

            // Ball sample and previous displacement use the same encoding as actors.
            r.s32(t0, ball());
            const auto xyz = r.u32(t0) + offsetof(game::Pes6Ball, pos);
            const auto lastX = r.u32(gp) - 19528;
            for (int i = 0; i < 3; ++i)
                g.write<uint16_t>(current + 840 + 2 * i, ps2::truncToInt(g.read<float>(xyz + 4 * i)));
            previousDelta(ring() + r.u32(s5) + 840, xyz, lastX, lastX - 4, lastX - 8);
            for (int i = 0; i < 3; ++i)
                g.write(lastX - 4 * i, g.read<float>(xyz + 4 * i));
            g.write<uint8_t>(current + 846, g.read<uint16_t>(r.u32(t0) + 0x84));

            // Ball model +40: VFTOI15 on all four lanes. Both vectors remain in RAM.
            r.s32(a3, g.read<uint32_t>(r.u32(t0)));
            r.s32(a2, ring() + offset1());
            for (int i = 0; i < 4; ++i)
            {
                f[3 - i] = g.read<float>(r.u32(a3) + 0x40 + 4 * i);
                g.write(g.sp() + 144 + 4 * i, f[3 - i]);
            }
            c->vu0_vf[4] = _mm_castsi128_ps(g.read<__m128i>(g.sp() + 144));
            const auto fixed = _mm_cvttps_epi32(_mm_mul_ps(c->vu0_vf[4], _mm_set1_ps(32768.0f)));
            c->vu0_vf[5] = _mm_castsi128_ps(fixed);
            g.write128(g.sp() + 128, fixed);
            for (int i = 0; i < 4; ++i)
            {
                r.s32(a1 - i, g.read<uint32_t>(g.sp() + 128 + 4 * i));
                g.write<uint16_t>(current + 832 + 2 * i, r(a1 - i));
            }
            PES6_CALL(0x9A7200, 0x9B5760);

            // Stamp both status bytes, remember the match tick and wrap at 300.
            for (int i = 0; i < 2; ++i)
            {
                r.s32(a1, ring());
                r.s32(a0, index());
                r.s32(v1, offset() + r.u32(a1));
                g.write<uint8_t>(r.u32(v1) + 852 + i, r(v0));
                PES6_CALL(i ? 0x9A7200 : 0x255E50, i ? 0x9B57A0 : 0x9B5780);
            }
            g.write<uint8_t>(r.u32(gp) - 19516, r(v0));
            r.s32(a0, 300);
            r.s32(a2, g.read<uint32_t>(0x591DC4));
            g.write<uint32_t>(r.u32(gp) - 19520, r(a2));
            r.s32(a1, index() + 1);
            g.write<uint16_t>(cursor, r(a1));
            const auto next = index();
            c->lo = next / 300;
            c->hi = next % 300;
            r.u64(v1, c->hi);
            r.s32(v0, 0x5A0000);
            g.write<uint16_t>(cursor, r(v1));
            PES6_CALL(0x9A33B0, 0x9B57E4);
            return frame.leafReturn(0x9B580C);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addLogic1Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "logic1", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Player_UpdateBallGoalAndPlayerDistances", 0x973EC0, updatePlayerDistances);
        logic("Pes6Match_BuildVirtualPads", 0x99DCB0, buildVirtualPads);
        logic("Pes6Player_IsOnPitch", 0xBDB8B0, rosterActive<true>, 1u << v0);
        logic("Pes6Player_IsRosterActive", 0xBDB730, rosterActive<false>, 1u << v0);
        logic("Pes6Replay_RecordFrame", 0x9B4D70, recordFrame);
        logic("Pes6Ai_RefreshFormationRoles", 0x99D5E0, refreshFormationRoles);
    }
}
