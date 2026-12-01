// Phase 4: the players' motion primitives, from the intent to the speed (+0x1C) and the direction (+0x28)
// (docs/GAME_PLAYERS.md §6-§7, docs/REWRITE.md §25). All in game.ovl. There is no single "movement" function: each
// action handler of 0xACFAB0 (game_actions.cpp) writes +0x1C/+0x28 itself, with these helpers:
//   0x9B3070  Pes6Heading_Distance        |a - b| on the circle (u16, 0x10000 = full turn)
//   0x9B30B0  Pes6Heading_DistanceCoarse  the same / 256
//   0x9B3220  Pes6Heading_TurnTowardRate  current -> target by at most step*60/rate (rate = 0x591DF0, the tick rate)
//   0x9B32D0  Pes6Heading_TurnToward      current -> target by at most step
//   0x9B3480  Pes6Player_AngleTo          the heading from the player's position (+0xE0/+0xE8) to (x, z)
//   0xB00970  Pes6Player_SlowDown         +0x1C -= n, not below 0
//   0xA13E50  Pes6_MinS32
//   0xA70990  Pes6Player_StickTarget      the target heading +0x228 from the intent: the left stick (+0xFC) when the
//                                         dash bit (+0xB0 & 0x400) is accepted by 0xA427F0, else the right stick
//                                         (+0xFE) or the facing (+0x26) for a pad with the right-stick option
// Leaves are rewritten without checkpoints (they have none); every line leaves a register as the original does.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, spr = 29, ra = 31
        };
        constexpr uint32_t kHi59 = 0x00590000u;

        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            R5900Context *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // the common head of the two distances: v0 = (b - a + 0x10000) & 0xFFFF, v1 = 0x10000, at = v0 < 0x8001
        void distanceHead(Regs &R)
        {
            R.u64(a1, R(a1) & 0xFFFFu);
            R.u64(v0, R(a0) & 0xFFFFu);
            R.s32(v1, 0x00010000u);
            R.s32(v0, R.u32(a1) - R.u32(v0));
            R.s32(v0, R.u32(v0) + R.u32(v1));
            R.u64(at, 0x8001u);
            R.u64(v0, R(v0) & 0xFFFFu);
            R.u64(at, R.s(v0) < R.s(at) ? 1u : 0u);
        }

        // 0x9B3070 (a0, a1 headings): the shorter way between them
        Result headingDistance(Guest &g)
        {
            Regs R{g.ctx()};
            distanceHead(R);
            if (R(at) == 0u)
            {
                R.s32(v0, R.u32(v1) - R.u32(v0));
                R.u64(v0, R(v0) & 0xFFFFu);
            }
            return leafReturn(g, 0x009B30A0u);
        }

        // 0x9B30B0: the same in 1/256 of a turn
        Result headingDistanceCoarse(Guest &g)
        {
            Regs R{g.ctx()};
            distanceHead(R);
            if (R(at) != 0u)
            {
                R.s32(v0, R.u32(v0) >> 8); // (bnezl's delay slot)
                R.u64(v0, R(v0) & 0xFFFFu);
                return leafReturn(g, 0x009B30F8u);
            }
            R.s32(v1, R.u32(v1) - R.u32(v0));
            R.s32(v0, uint32_t(int32_t(R.u32(v1)) >> 8)); // (bgez's delay slot)
            if (int32_t(R.u32(v1)) < 0)
            {
                R.s32(v0, R.u32(v1) + 255u);
                R.s32(v0, uint32_t(int32_t(R.u32(v0)) >> 8));
            }
            R.u64(v0, R(v0) & 0xFFFFu); // (b's delay slot)
            return leafReturn(g, 0x009B30F8u);
        }

        // the turn of 0x9B3250 / 0x9B32D0 (a0 target, a1 current, a2 step); jrPc = its jr ra
        Result turnToward(Guest &g, uint32_t base)
        {
            Regs R{g.ctx()};
            R.u64(t0, R(a1) & 0xFFFFu);
            R.u64(v0, R(a0) & 0xFFFFu);
            R.s32(v0, R.u32(v0) - R.u32(t0));
            R.s32(a3, 0x00010000u);
            R.s32(v0, R.u32(v0) + R.u32(a3));
            R.u64(at, 0x8000u);
            R.u64(a1, R(v0) & 0xFFFFu);
            R.u64(at, R.s(a1) < R.s(at) ? 1u : 0u);
            if (R(at) != 0u)
            {
                // the target is ahead (counter-clockwise): + step, or the target when within it
                R.u64(v0, R(a2) & 0xFFFFu);
                R.u64(at, R.s(v0) < R.s(a1) ? 1u : 0u);
                if (R(at) != 0u)
                {
                    R.s32(v0, R.u32(t0) + R.u32(v0)); // (bnezl's delay slot)
                    R.u64(a0, R(v0) & 0xFFFFu);
                    R.u64(v0, R(a0));
                }
                else
                    R.u64(v0, R(a0));
            }
            else
            {
                // behind: - step
                R.u64(v1, R(a2) & 0xFFFFu); // (beqzl's delay slot)
                R.s32(v0, R.u32(a3) - R.u32(a1));
                R.u64(at, R.s(v1) < R.s(v0) ? 1u : 0u);
                if (R(at) != 0u)
                {
                    R.s32(v0, R.u32(t0) - R.u32(v1)); // (bnezl's delay slot)
                    R.s32(v0, R.u32(v0) + R.u32(a3));
                    R.u64(a0, R(v0) & 0xFFFFu);
                    R.u64(v0, R(a0));
                }
                else
                    R.u64(v0, R(a0));
            }
            return leafReturn(g, base + 0x74u);
        }
        Result headingTurnToward(Guest &g) { return turnToward(g, 0x009B32D0u); }

        // 0x9B3220: the step scaled to the tick rate first (step*60/rate, when 0x591DF0 != 0)
        Result headingTurnTowardRate(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            R.s32(v0, kHi59);
            R.ze32(v0, g.read<uint8_t>(0x00591DF0u));
            if (R(v0) != 0u)
            {
                R.u64(a2, R(a2) & 0xFFFFu);
                R.u64(v0, R(v0) & 0xFFu);
                R.s32(v1, R.u32(a2) << 4);
                R.s32(v1, R.u32(v1) - R.u32(a2));
                R.s32(v1, R.u32(v1) << 2);
                const int32_t n = int32_t(R.u32(v1)), d = int32_t(R.u32(v0)); // div (d is 1..255)
                c->lo = uint64_t(int64_t(int32_t(n / d)));
                c->hi = uint64_t(int64_t(int32_t(n % d)));
                R.u64(v0, c->lo);
                R.u64(a2, R(v0) & 0xFFFFu);
            }
            return turnToward(g, 0x009B3250u);
        }

        // 0x9B3480 (a0 the player, f12/f13 = x, z): atan2 (0x1CD6B0, fixed point) of -(z - pz), x - px
        Result angleTo(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 16u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 16u) || !Guest::isPlainRam(p + 0xE0u, 12u))
                return Result::Declined;
            R.s32(spr, sp);
            g.write64(sp + 0, g.reg64(ra));
            c->f[1] = g.read<float>(p + 0xE8u);
            c->f[0] = g.read<float>(p + 0xE0u);
            c->f[1] = ps2::sub(c->f[13], c->f[1]);
            c->f[0] = ps2::sub(c->f[12], c->f[0]);
            const int32_t zi = ps2::truncToInt(c->f[1]), xi = ps2::truncToInt(c->f[0]);
            std::memcpy(&c->f[1], &zi, 4);
            std::memcpy(&c->f[0], &xi, 4);
            R.s32(v0, uint32_t(zi));
            R.s32(a1, uint32_t(xi));
            R.s32(a0, 0u - R.u32(v0)); // (the call's delay slot)
            c->branch_pc = 0x009B34A8u;
            c->in_delay_slot = false;
            if (!g.call(0x001CD6B0u, 0x009B34A8u))
                return Result::Resumed;
            R.u64(ra, g.read<uint64_t>(sp + 0));
            R.u64(v0, R(v0) & 0xFFFFu);
            R.s32(spr, sp + 16u);
            return leafReturn(g, 0x009B34B8u);
        }

        // 0xB00970 (a0 the player, a1 n): the speed +0x1C slowed by n, not below 0
        Result slowDown(Guest &g)
        {
            Regs R{g.ctx()};
            const uint32_t p = R.u32(a0);
            if (!Guest::isPlainRam(p + 0x1Cu, 4u))
                return Result::Declined;
            R.s32(v1, g.read<uint32_t>(p + 0x1Cu));
            R.u64(at, R.s(a1) < R.s(v1) ? 1u : 0u);
            if (R(at) != 0u)
            {
                R.s32(v1, R.u32(v1) - R.u32(a1));
                g.write<uint32_t>(p + 0x1Cu, R.u32(v1));
            }
            else
                g.write<uint32_t>(p + 0x1Cu, 0u);
            return leafReturn(g, 0x00B0098Cu);
        }

        // 0xA13E50: min(a0, a1) (signed, 64-bit compare as slt)
        Result minS32(Guest &g)
        {
            Regs R{g.ctx()};
            R.u64(at, R.s(a1) < R.s(a0) ? 1u : 0u);
            if (R(at) != 0u)
                R.u64(a0, R(a1));
            R.u64(v0, R(a0));
            return leafReturn(g, 0x00A13E60u);
        }

#define PES6_BACK(branchPc, head)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return Result::Resumed;                                                                                    \
    } while (0)

        // 0xA70990 (a0 the player): the target heading +0x228 (and +0x224 = +0x228 = the facing +0x26 to start with,
        // +0x4C = 0; 0x5922D6 = 0). The dash bit (+0xB0 & 0x400) accepted by 0xA427F0(p, 1): the left stick +0xFC.
        // Else, for a pad (+0x47 < 8) with the option 0x591972 + 36*pad: when 0x591974 + 36*pad is 0 the button bit
        // +0xB0 & 2 decides, else the right stick's strength +0x101; then the right stick +0xFE (strength != 0) or
        // the facing. +0x4C = 4 when a target was set.
        Result stickTarget(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            R.s32(spr, sp);
            R.s32(v1, kHi59);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            g.write<uint8_t>(p + 0x4Cu, 0);
            R.ze32(a1, g.read<uint16_t>(p + 0x26u));
            g.write<uint32_t>(p + 0x224u, R.u32(a1));
            R.ze32(a1, g.read<uint16_t>(p + 0x26u));
            g.write<uint32_t>(p + 0x228u, R.u32(a1));
            g.write<uint8_t>(0x005922D6u, 0);
            R.s32(v1, g.read<uint32_t>(p + 0xB0u));
            R.u64(v1, R(v1) & 0x400u);
            const bool dash = R(v1) != 0u;
            R.u64(s0, R(a0)); // (bnez's delay slot)
            bool useLeft = false;
            if (dash)
            {
                R.s32(a1, 1);
                c->branch_pc = 0x00A70AB4u;
                c->in_delay_slot = false;
                if (!g.call(0x00A427F0u, 0x00A70AB4u))
                    return Result::Resumed;
                if (R(v0) == 0u)
                {
                    PES6_BACK(0x00A70ABCu, 0x00A709C8u);
                    R.u64(v1, 0);
                }
                else
                {
                    R.u64(v1, 1); // (b's delay slot)
                    PES6_BACK(0x00A70AC4u, 0x00A709CCu);
                    useLeft = true;
                }
            }
            else
                R.u64(v1, 0);
            if (useLeft)
            {
                R.ze32(a0, g.read<uint16_t>(p + 0xFCu));
                R.s32(v1, 4);
                g.write<uint32_t>(p + 0x228u, R.u32(a0));
                g.write<uint8_t>(p + 0x4Cu, 4); // (b's delay slot)
                PES6_BACK(0x00A70AD8u, 0x00A70AACu);
                R.u64(ra, g.read<uint64_t>(sp + 16)); // (0xA70AAC: b's delay slot)
            }
            else
            {
                // the right-stick option of the pad
                R.ze32(a1, g.read<uint8_t>(p + 0x47u));
                R.u64(v1, R.s(a1) < 8 ? 1u : 0u);
                if (R(v1) != 0u)
                {
                    R.s32(a0, R.u32(a1) << 3);
                    R.s32(v1, kHi59);
                    R.s32(a0, R.u32(a0) + R.u32(a1));
                    R.s32(v1, R.u32(v1) + 6514u);
                    R.s32(a0, R.u32(a0) << 2);
                    R.s32(v1, R.u32(v1) + R.u32(a0));
                    R.ze32(v1, g.read<uint8_t>(R.u32(v1)));
                }
                else
                    R.u64(v1, 0);
                if (R(v1) == 0u)
                {
                    R.u64(v1, 0); // (b's delay slot)
                    PES6_BACK(0x00A70AE0u, 0x00A70A7Cu);
                }
                else
                {
                    R.u64(v1, R.s(a1) < 8 ? 1u : 0u);
                    if (R(v1) != 0u)
                    {
                        R.u64(a1, R(a1) & 0xFFu);
                        R.s32(v1, kHi59);
                        R.s32(a0, R.u32(a1) << 3);
                        R.s32(v1, R.u32(v1) + 6516u);
                        R.s32(a0, R.u32(a0) + R.u32(a1));
                        R.s32(a0, R.u32(a0) << 2);
                        R.s32(v1, R.u32(v1) + R.u32(a0));
                        R.ze32(v1, g.read<uint8_t>(R.u32(v1)));
                    }
                    else
                        R.u64(v1, 0);
                    if (R(v1) != 0u)
                    {
                        R.ze32(v1, g.read<uint8_t>(p + 0x101u));
                        R.u64(v1, R(v1) != 0u ? 1u : 0u);
                    }
                    else
                    {
                        R.s32(v1, g.read<uint32_t>(p + 0xB0u));
                        R.u64(v1, R(v1) & 0x2u);
                        R.u64(v1, R(v1) != 0u ? 1u : 0u);
                    }
                }
                // 0xA70A7C
                if (R(v1) != 0u)
                {
                    R.ze32(v1, g.read<uint8_t>(p + 0x101u));
                    if (R(v1) != 0u)
                        R.ze32(v1, g.read<uint16_t>(p + 0xFEu));
                    else
                        R.ze32(v1, g.read<uint16_t>(p + 0x26u));
                    g.write<uint32_t>(p + 0x228u, R.u32(v1));
                    R.s32(v1, 4);
                    g.write<uint8_t>(p + 0x4Cu, 4);
                }
                R.u64(ra, g.read<uint64_t>(sp + 16));
            }
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            return leafReturn(g, 0x00A70AF0u);
        }
#undef PES6_BACK
    }

    void addMotionRewrites()
    {
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns) {
            Rewrite r{name, "motion", addr, fn, false, 8, 2, 0, returns, {}};
            r.image = "game";
            return r;
        };
        add(leaf("Pes6Heading_Distance", 0x009B3070u, &headingDistance, 1u << 2));
        add(leaf("Pes6Heading_DistanceCoarse", 0x009B30B0u, &headingDistanceCoarse, 1u << 2));
        add(leaf("Pes6Heading_TurnTowardRate", 0x009B3220u, &headingTurnTowardRate, 1u << 2));
        add(leaf("Pes6Heading_TurnToward", 0x009B32D0u, &headingTurnToward, 1u << 2));
        add(leaf("Pes6_MinS32", 0x00A13E50u, &minS32, 1u << 2));
        Rewrite slow = leaf("Pes6Player_SlowDown", 0x00B00970u, &slowDown, 0);
        slow.argOutBytes[0] = 32;
        add(slow);
        // with calls (resumable): through the table
        Rewrite angle{"Pes6Player_AngleTo", "motion", 0x009B3480u, &angleTo, false, 2000, 64, 64, 1u << 2, {}};
        angle.image = "game";
        angle.wholeRam = true;
        add(angle);
        // 0xA70990: written but not registered: no run we have calls it (only 0xA020E0, from the handlers of the
        // classes 15/22/67; 0 calls in the base run, the full CPU match and shoot_right.txt to vb6000). To register
        // and check when a pad script reaches it (REWRITE.md §25).
        (void)&stickTarget;
        // Rewrite stick{"Pes6Player_StickTarget", "motion", 0x00A70990u, &stickTarget, false, 4000, 64, 64, 0, {}};
        // stick.image = "game";
        // stick.wholeRam = true;
        // add(stick);
    }
}
