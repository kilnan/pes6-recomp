// Team tick 989920 calls 988E10 to renew the first two players to the ball.
// Addresses in comments are hexadecimal. Scores are unsigned, a strict
// improvement wins and the two selection passes use different tie policies.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstddef>

namespace pes6::rewrite
{
    namespace
    {
        enum { at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4,
               s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, sp, fp, ra };
        using game::MatchPlayer;
        constexpr uint32_t players = 0x58E5B0, stride = sizeof(MatchPlayer);
        constexpr uint32_t pair = 0x591E4F, possession = 0x591E4C;
        constexpr uint32_t firstSlot = 176, secondSlot = 160, savedSide = 192;
        constexpr uint32_t skipInactive = 208, count = 224, seed = 255;

        struct Chasers
        {
            Guest &g;
            uint32_t u(int r) const { return g.reg(r); }
            uint64_t value(int r) const { return g.reg64(r); }
            void set(int r, uint32_t x) const { SET_GPR_S32(g.ctx(), r, int32_t(x)); }
            void put(int r, uint64_t x) const { SET_GPR_U64(g.ctx(), r, x); }
            void load(int r, uint32_t offset) const { SET_GPR_VEC(g.ctx(), r, g.read<__m128i>(g.sp() + offset)); }
            uint32_t byte(uint32_t p) const { return g.read<uint8_t>(p); }
            uint32_t word(uint32_t p) const { return g.read<uint32_t>(p); }
            uint32_t ball() const { return word(u(gp) - 32252); }
            uint32_t side() const { return byte(u(s0) + offsetof(MatchPlayer, side)); }
            uint32_t teamState() const { return word(u(gp) - 31080); }
            bool less(float a, float b) const
            {
                const bool result = FPU_C_OLT_S(a, b);
                auto &flags = g.ctx()->fcr31;
                flags = result ? flags | 0x800000u : flags & ~0x800000u;
                return result;
            }

            // The input can be an encoded id or the sentinel 255. Only a
            // real id touches the EE division registers.
            uint32_t index(uint32_t id) const
            {
                if (id == 255) return 1;
                g.ctx()->lo = id / 23;
                g.ctx()->hi = id % 23;
                return id % 23;
            }

            // Save addresses, not copies of the output bytes. A nested call
            // can update the pair and the publication tests must see that.
            void readTeam()
            {
                const auto base = players + stride * index(byte(g.sp() + seed));
                set(fp, g.read<int16_t>(base + offsetof(MatchPlayer, goalDirection)));
                set(a2, pair);
                set(a1, pair + 1);
                set(v1, byte(base + offsetof(MatchPlayer, side)));
                g.write128(g.sp() + savedSide, g.reg128(v1));
                set(s4, 2 * u(v1));
                set(v1, pair + u(s4));
                g.write128(g.sp() + firstSlot, g.reg128(v1));
                set(s6, byte(u(v1)));
                set(v1, pair + 1 + u(s4));
                g.write128(g.sp() + secondSlot, g.reg128(v1));
                set(s7, byte(u(v1)));
                set(s0, base);
                g.write<uint32_t>(g.sp() + count, 10);

                // Include the keeper when already involved in play.
                const uint32_t keeper = base - stride;
                set(v1, byte(keeper));
                set(v0, byte(possession));
                bool include = u(v1) == u(v0);
                if (!include)
                {
                    set(v1, byte(keeper + 0x16));
                    include = u(v1) == 11;
                }
                if (!include)
                {
                    set(v1, byte(pair + 2 * side()));
                    include = u(v1) == 1 || u(v1) == 12;
                }
                set(v0, include ? 11 : 12);
                if (include)
                {
                    set(s0, keeper);
                    g.write<uint32_t>(g.sp() + count, 11);
                }
                put(a0, value(s0));
            }

            // In mode 5 check whether anyone in this range is available.
            // Two scans use the same test but different start indices and
            // checkpoint addresses. The first is for the depth count only.
            bool availability(bool depth)
            {
                const int start = depth ? s3 : s4;
                set(start, byte(u(depth ? s2 : s0)));
                set(a0, u(start));
                if (!g.call(0xAFBAB0, depth ? 0x989034 : 0x98956C)) return false;
                const auto first = u(start);
                const auto offset = first - (u(v0) & 255);
                set(a3, 11 - offset);
                set(t1, 0);
                set(t2, depth || !u(s5) ? 1 : 0);
                if (depth)
                {
                    set(v0, 11);
                    set(v1, offset);
                    set(at, int32_t(u(a3)) < 2);
                }
                else
                {
                    set(a0, offset);
                    set(v1, 11);
                    set(at, int32_t(u(t2)) < int32_t(u(a3)));
                }
                if (int32_t(u(t2)) < int32_t(u(a3)))
                {
                    set(t0, first + u(t2));
                    if (depth) set(v0, 1);
                    set(a0, 1);
                    set(a1, 23);
                    set(v1, players);
                    set(a2, 255);
                    for (;;)
                    {
                        const auto i = u(t2);
                        // The first loop's first division is in a delay slot.
                        if (depth || u(t0) != 255) index(i);
                        const auto id = u(t0) == 255 ? 1 : first + i % 23;
                        set(t4, id);
                        const auto p = players + stride * id;
                        if (byte(p + 0x16) == 255 || !byte(word(p + 4) + 0x2C))
                            set(t1, u(t1) + 1);
                        set(t2, i + 1);
                        set(t3, int32_t(u(t2)) < int32_t(u(a3)));
                        set(t0, u(t0) + 1);
                        if (!u(t3)) break;
                        if (g.backEdge(depth ? 0x989078 : 0x9895B4)) return false;
                    }
                }
                if (depth)
                {
                    set(at, u(t1) < 10);
                    set(s1, u(at));
                }
                else
                {
                    set(v1, word(g.sp() + count));
                    set(at, u(t1) < u(v1));
                    if (u(at)) g.write<uint32_t>(g.sp() + skipInactive, 1);
                }
                return true;
            }

            // Compare the number of active teammates behind the ball with
            // the number of threats. The current first chaser is not counted.
            bool teamDepth()
            {
                const auto counter = u(gp) - 19564;
                g.write<uint32_t>(u(gp) - 19560, 0);
                set(v0, byte(0xCB5397));
                if (!u(v0)) set(v0, byte(0xCB5308));
                if (!u(v0))
                {
                    set(v1, side() ^ 1);
                    set(v0, byte(teamState() + u(v1)));
                }
                if (u(v0))
                {
                    put(a0, value(s0));
                    if (!g.call(0x98F7E0, 0x9891A8)) return false;
                    if (value(v0))
                    {
                        set(v0, 1);
                        g.write<uint32_t>(u(gp) - 19560, 1);
                    }
                    if (g.backEdge(0x988FCC)) return false;
                }

                g.write<uint32_t>(counter, 0);
                set(a0, byte(u(s0)));
                if (!g.call(0xAFBAB0, 0x988FD0)) return false;
                set(v1, (u(v0) & 255) + 1);
                set(v0, 255);
                uint32_t first = 1;
                if (u(v1) != 255)
                {
                    set(a0, byte(u(s0)));
                    if (!g.call(0xAFBAB0, 0x988FEC)) return false;
                    first = (u(v0) & 255) + 1;
                }
                set(a0, first * stride);
                set(s2, players + u(a0));
                set(v1, byte(0x591C09));
                set(v0, 5);
                set(s1, 0);
                if (u(v1) == 5 && !availability(true)) return false;

                auto *f = g.ctx()->f;
                f[0] = std::bit_cast<float>(u(fp));
                f[2] = ps2::fromInt(int32_t(u(fp)));
                set(v0, ball() + 16);
                set(a2, 0x591E00);
                set(a1, 255);
                set(v1, 0);
                for (;;)
                {
                    const auto p = u(s2);
                    if (byte(word(p + 4) + 0x2C))
                    {
                        set(a3, byte(p));
                        if (u(a3) != byte(pair + 2 * side()))
                        {
                            const bool inactive = byte(p + 0x16) == 255;
                            if (!inactive || !u(s1))
                            {
                                if (inactive)
                                {
                                    set(a0, 255);
                                    if (g.backEdge(0x989170)) return false;
                                }
                                f[1] = ps2::mul(f[2], g.read<float>(p + 0xE0));
                                f[0] = ps2::mul(g.read<float>(u(v0)), f[2]);
                                if (less(f[1], f[0])) g.write(counter, word(counter) + 1);
                            }
                        }
                    }
                    set(v1, u(v1) + 1);
                    set(a0, u(v1) < 10);
                    set(s2, p + stride);
                    if (!u(a0)) break;
                    if (g.backEdge(0x989134)) return false;
                }
                set(a0, 3);
                g.write<uint32_t>(u(gp) - 19568, 0);
                if (!g.call(0x910CF0, 0x9891E4)) return false;
                set(a0, u(v0) & 255);
                set(v1, u(a0) < word(counter));
                if (u(v1))
                {
                    g.write<uint32_t>(u(gp) - 19568, 1);
                    if (g.backEdge(0x989200)) return false;
                }
                g.write<uint32_t>(counter, 0);
                set(a2, side());
                set(a1, stride * index(byte(pair + 2 * u(a2))));
                set(s1, players + u(a1));
                set(a0, u(a2) ^ 1);
                set(v1, byte(teamState() + u(a0)));
                if (!u(v1))
                {
                    set(v1, byte(0xCB5397));
                    if (!u(v1)) return true;
                    set(a0, 255);
                    if (!g.call(0x98ED30, 0x989280)) return false;
                    if ((u(v0) & 255) < 3) return true;
                }
                // Compare positions along the attack direction, with a 2 m margin.
                set(a0, ball());
                f[4] = ps2::fromInt(int32_t(u(fp)));
                f[3] = g.read<float>(u(a0) + 16);
                f[2] = g.read<float>(u(s1) + 0xE0);
                FPU_SET_ACC(g.ctx(), ps2::add(0.0f, 512.0f));
                f[1] = ps2::mul(f[4], f[3]);
                f[0] = ps2::add(g.ctx()->f_acc, ps2::mul(f[2], f[4]));
                if (less(f[1], f[0])) g.write<uint32_t>(counter, 1);
                return true;
            }

            // A changed pair is written one byte at a time. Each change has
            // its own checkpoint and the EE reloads the full saved pointer.
            bool publish(uint32_t first, uint32_t second, uint32_t afterFirst,
                         uint32_t afterSecond, bool owned)
            {
                if (!owned)
                {
                    load(v1, firstSlot);
                    set(v1, byte(u(v1)));
                }
                if (u(v1) != u(a0))
                {
                    load(v1, firstSlot);
                    g.write<uint8_t>(u(v1), first);
                    if (g.backEdge(afterFirst)) return false;
                }
                load(v1, secondSlot);
                set(a0, byte(u(v1)));
                set(v1, second & 255);
                if (u(a0) != u(v1))
                {
                    load(v1, secondSlot);
                    g.write<uint8_t>(u(v1), second);
                    if (g.backEdge(afterSecond)) return false;
                }
                return true;
            }

            // Loose ball. Near a scheduled event, on a bounce or when class
            // 70 is leading, prefer the predicted arrival order if available.
            bool loose()
            {
                set(a1, teamState());
                set(a0, word(u(a1) + 4));
                switch (u(a0))
                {
                case 5: case 6: case 9: case 10: case 11:
                {
                    const auto dt = word(u(a1) + 28) - word(0x591DC4);
                    set(at, int32_t(int32_t(dt) < 0 ? 0u - dt : dt) < 3);
                    if (u(at)) set(s5, 1);
                    break;
                }
                }
                auto *f = g.ctx()->f;
                f[1] = -896.0f;
                f[0] = g.read<float>(ball() + 0x7FC);
                if (less(f[0], f[1]))
                {
                    f[0] = g.read<float>(ball() + 0x800);
                    if (!less(f[0], f[1])) set(s5, 1);
                }
                set(a1, stride * index(u(s6) & 255));
                set(v1, 70);
                set(a0, byte(players + u(a1) + 0x16));
                if (u(a0) == 70) set(s5, 1);
                if (u(s5))
                {
                    load(v0, savedSide);
                    set(a0, u(v0) & 255);
                    set(a1, 0);
                    set(a2, 35);
                    if (!g.call(0x986DE0, 0x989818)) return false;
                    if (value(v0))
                    {
                        set(a1, byte(pair + 5 + u(s4)));
                        set(a0, byte(pair + 4 + u(s4)));
                        return publish(u(a0), u(a1), 0x989858, 0x98986C, false);
                    }
                    if (g.backEdge(0x989408)) return false;
                }

                // Otherwise consider the ten slots in order. A receive or
                // kick already in progress gets distance zero.
                set(s4, 0);
                for (;;)
                {
                    const auto action = byte(u(s0) + 0x16);
                    set(a0, action);
                    bool eligible = action == 25 || action == 19 || action == 11;
                    if (eligible)
                    {
                        set(v1, action);
                        set(s1, 0);
                    }
                    else
                    {
                        set(a0, byte(u(s0) + 0x24));
                        set(v1, 1);
                        if (u(a0) != 1)
                        {
                            put(a0, value(s0));
                            if (!g.call(0x905590, 0x989458)) return false;
                            set(a0, u(v0) & 255);
                            set(v1, 1);
                            eligible = u(a0) == 1;
                            if (eligible) put(s1, word(u(s0) + 0x114));
                        }
                    }
                    if (eligible)
                    {
                        set(at, value(s1) < value(s3));
                        if (u(at))
                        {
                            set(at, value(s3) < value(s2));
                            if (u(at))
                            {
                                put(s2, value(s3));
                                set(s7, u(s6) & 255);
                            }
                            set(s6, byte(u(s0)));
                            put(s3, value(s1));
                        }
                        else
                        {
                            set(at, value(s1) < value(s2));
                            if (u(at))
                            {
                                set(s7, byte(u(s0)));
                                put(s2, value(s1));
                            }
                        }
                    }
                    set(s4, u(s4) + 1);
                    set(v1, u(s4) < 10);
                    set(s0, u(s0) + stride);
                    if (!u(v1)) break;
                    if (g.backEdge(0x98940C)) return false;
                }
                set(a0, u(s6) & 255);
                set(v1, u(s7) & 255);
                if (u(a0) == u(v1))
                {
                    load(v1, firstSlot);
                    set(s7, byte(u(v1)));
                    if (u(a0) == u(s7))
                    {
                        load(v1, secondSlot);
                        set(s7, byte(u(v1)));
                    }
                }
                set(at, value(s1) < 0x7FFFFFFF);
                return !u(at) || publish(u(s6), u(s7), 0x9898B8, 0x9898CC, false);
            }

            // With possession, s4 is the unpenalized distance. A flagged
            // player pays 4096 only in the race for first place (s5).
            bool scorePlayer()
            {
                put(a0, value(s0));
                if (!g.call(0xBDB730, 0x9896A4)) return false;
                if (!value(v0)) return true;
                set(a0, byte(u(s0) + 0x16));
                set(v1, 255);
                if (u(a0) == 255)
                {
                    set(v1, word(g.sp() + skipInactive));
                    if (u(v1)) return true;
                    if (g.backEdge(0x9896C8)) return false;
                }
                set(a0, byte(u(s0)));
                set(v1, byte(possession));
                put(s5, word(u(s0) + 0x114));
                if (u(a0) == u(v1))
                {
                    set(s4, 0);
                    set(s5, 0);
                    if (g.backEdge(0x989740)) return false;
                }
                else
                {
                    set(a0, byte(u(s0) + 0x24));
                    set(v1, 1);
                    if (u(a0) != 1)
                    {
                        put(a0, value(s0));
                        if (!g.call(0x905590, 0x9897B0)) return false;
                        set(a0, u(v0) & 255);
                        set(v1, 1);
                        if (u(a0) == 1)
                        {
                            put(s5, value(s5) >> 8);
                            put(s4, value(s5));
                            if (g.backEdge(0x9896F8)) return false;
                        }
                        else if (g.backEdge(0x9896F0)) return false;
                    }
                    put(s4, value(s5));
                    set(v1, byte(u(s0) + 0x24));
                    if (u(v1))
                    {
                        put(a0, value(s0));
                        if (!g.call(0xA98F80, 0x989704)) return false;
                        set(a1, byte(u(s0) + 0x12));
                        set(a0, u(a1) * 11);
                        set(v1, byte(0x592943 + u(a0) + u(v0)));
                        if (u(v1)) put(s5, value(s5) + 4096);
                    }
                }
                set(at, value(s5) < value(s3));
                if (u(at))
                {
                    set(at, value(s1) < value(s2));
                    if (u(at))
                    {
                        put(s2, value(s1));
                        set(s7, u(s6) & 255);
                    }
                    set(s6, byte(u(s0)));
                    put(s3, value(s5));
                    put(s1, value(s4));
                }
                else
                {
                    set(at, value(s4) < value(s2));
                    if (u(at))
                    {
                        set(s7, byte(u(s0)));
                        put(s2, value(s4));
                    }
                }
                return true;
            }

            bool owned()
            {
                if (!g.call(0xA07B40, 0x989504)) return false;
                if (value(v0))
                {
                    set(v1, byte(0x591F14));
                    if (!u(v1))
                    {
                        put(a0, value(s0));
                        if (!g.call(0xA09950, 0x989524)) return false;
                        set(v1, 1);
                        if (value(v0) == 1)
                        {
                            set(a0, byte(g.sp() + seed));
                            return g.call(0x987EB0, 0x989538); // opposing last touch
                        }
                    }
                }
                set(s5, word(g.sp() + count) == 11);
                set(a0, byte(0x591C09));
                set(v1, 5);
                g.write<uint32_t>(g.sp() + skipInactive, 0);
                if (u(a0) == 5 && !availability(false)) return false;
                set(fp, 0);
                set(v1, 1);
                for (;;)
                {
                    if (!scorePlayer()) return false;
                    set(fp, u(fp) + 1);
                    set(v1, u(fp) < word(g.sp() + count));
                    set(s0, u(s0) + stride);
                    if (!u(v1)) break;
                    if (g.backEdge(0x9896A4)) return false;
                }
                load(v1, firstSlot);
                if (g.backEdge(0x989678)) return false;
                set(a0, byte(u(v1)));
                set(v1, u(s6) & 255);
                return publish(u(s6), u(s7), 0x989688, 0x98969C, true);
            }

            Result run()
            {
                const auto base = g.sp() - 256;
                if ((base & 15) || !Guest::isPlainRam(base, 256)) return Result::Declined;
                set(sp, base);
                g.write64(base + 144, value(ra));
                g.write128(base + 128, g.reg128(fp));
                for (int i = 0; i < 8; ++i) g.write128(base + 16 * i, g.reg128(s0 + i));
                g.write<uint8_t>(base + seed, u(a0));
                set(s5, 0);
                if (!g.call(0xA07B40, 0x988E40)) return Result::Resumed;
                if (value(v0))
                {
                    set(v1, 12);
                    set(a0, g.read<uint16_t>(ball() + 0x84));
                    if (u(a0) != 12)
                    {
                        readTeam();
                        if (!g.call(0xA09950, 0x988F88) || !teamDepth()) return Result::Resumed;
                        set(a0, 0x7FFF0000);
                        set(v1, byte(possession));
                        set(s1, 0x7FFFFFFF);
                        set(s2, 0x7FFFFFFF);
                        set(s3, 0x7FFFFFFF);
                        if (!(u(v1) ? owned() : loose())) return Result::Resumed;
                    }
                }
                put(ra, g.read<uint64_t>(base + 144));
                load(fp, 128);
                for (int i = 0; i < 8; ++i) load(s0 + i, 16 * i);
                set(sp, base + 256);
                g.ctx()->branch_pc = 0x989914;
                g.ctx()->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // 988E10. Update a side's first and second chasers from eligibility,
        // cursor selection, current possession and predicted interceptions.
        Result updateChasers(Guest &g)
        {
            return Chasers{g}.run();
        }
    }

    void addChaserPairRewrites()
    {
        Rewrite r{"Pes6Ai_UpdateChaserPair", "chaserpair", 0x988E10, updateChasers, false, 400000, 50000, 8192, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
