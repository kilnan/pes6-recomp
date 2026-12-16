// Share the verified frame, actor accessors and scheduler exits from rounds 4–5.
// This is the only one of the three units compiled by CMake.
#include "game_control.cpp"

namespace pes6::rewrite
{
    namespace
    {
#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // A09690. Most clips use the body angle. Two sets track different
        // bones, and the mirrored turns rotate it by 5/16 of a turn.
        Result motionFacing(Guest &g)
        {
            Contest p{{g}};
            if (!p.enter()) return Result::Declined;
            const auto actor = p.info();
            const auto clip = g.read<uint16_t>(actor + 48);
            p.word(a2, actor);
            p.word(v1, clip);
            p.word(v0, p.heading());
            switch (clip)
            {
            case 188: case 73: case 36: case 693: case 910: case 710: case 28:
            case 552: case 726: case 727: case 92: case 99: case 89: case 90:
            case 79: case 766: case 782:
                p.word(a1, 6);
                PES6_CALL(0x287230, 0xA09930);
                p.word(v0, g.reg(v0) & 0xFFFF);
                break;
            case 366: case 762:
            {
                const bool mirror = g.read<uint8_t>(actor + 45) != 0;
                p.word(a1, g.read<uint8_t>(actor + 45));
                p.word(a0, mirror ? -1 : 1);
                p.word(v1, mirror ? -20480 : 20480);
                p.word(v0, (g.reg(v0) + g.reg(v1)) & 0xFFFF);
                break;
            }
            case 787: case 367: case 192: case 566: case 780: case 774: case 728:
            case 729: case 741: case 54: case 91: case 200: case 183: case 3:
            case 193: case 304: case 57: case 58: case 31: case 565: case 86:
            case 29: case 62: case 76: case 74: case 267: case 77: case 61:
            case 88: case 46:
                p.word(a1, 0);
                PES6_CALL(0x287230, 0xA098F4);
                p.word(v0, g.reg(v0) & 0xFFFF);
                break;
            default: p.word(a1, 46); break;
            }
            return p.finish(0xA09940);
        }

        // A0B8A0. Running clips need no further check. Otherwise the
        // descriptor can veto a change, or the two headings must agree.
        Result turnAlignment(Guest &g)
        {
            Contest p{{g}};
            if (!p.enter()) return Result::Declined;
            p.copy(a1, a0);
            p.word(a0, p.info());
            const auto clip = g.read<uint16_t>(p.info() + 48);
            p.word(v1, clip);
            auto done = [&](bool yes) {
                p.word(v0, yes);
                return p.finish(0xA0BAAC);
            };
            switch (clip)
            {
            case 698: case 34: case 35: case 49: case 18: case 195: case 194:
            case 197: case 196: case 191: case 198: case 199: case 182: case 693:
            case 695: case 200:
                return done(true);
            case 110: case 109: case 106: case 107: case 704: case 692: case 554:
            case 187: case 183: case 3: case 104: case 190: case 17: case 20:
            case 22: case 23: case 21:
                p.word(a2, clip);
                return done(true);
            }
            p.word(v0, 200);
            p.word(a2, 1);
            const auto description = g.read<uint32_t>(p.info() + 4);
            p.word(a0, g.read<uint8_t>(description + 13) >> 1);
            if (g.reg(a0) == 1) return done(false);
            p.word(a0, 193);
            if (clip == 193) return done(false);
            p.word(a2, 0);
            p.word(a0, p.heading());
            p.word(a1, p.moveDir());
            PES6_CALL(0x9B30B0, 0xA0BA98);
            return done((g.reg(v0) & 65535) <= 32);
        }

        // 27AAB0. Propagate the two pose offsets to each linked actor,
        // including the referee. Pending or hidden actors keep their values.
        Result actorOffsets(Guest &g)
        {
            State r{g};
            if (!r.enter()) return Result::Declined;
            PES6_CALL(0x17E140, 0x27AAB8);
            if (g.reg64(v0))
            {
                auto &f = g.ctx()->f;
                f[1] = -1.0f / 32.0f;
                r.word(v1, 0xBD000000);
                r.word(a2, game::kMatchPlayers);
                r.word(a3, 23);
                while (true)
                {
                    r.word(a1, g.read<uint32_t>(g.reg(a2) + 4));
                    r.word(a0, g.read<uint32_t>(g.reg(a1)));
                    const auto model = g.reg(a0);
                    if (model)
                    {
                        r.word(v1, g.read<uint8_t>(model + 3));
                        if (!g.reg(v1)) r.word(v1, g.read<uint8_t>(model + 442));
                        if (!g.reg(v1))
                        {
                            r.word(v1, g.read<uint32_t>(model + 40));
                            if (g.reg(v1))
                            {
                                f[0] = ps2::mul(f[1], g.read<float>(g.reg(a1) + 32));
                                g.write(g.reg(v1) + 48, f[0]);
                                r.word(v1, g.read<uint32_t>(model + 40));
                                r.word(a0, g.read<uint32_t>(g.reg(a2) + 4));
                                f[0] = ps2::mul(f[1], g.read<float>(g.reg(a0) + 36));
                                g.write(g.reg(v1) + 52, f[0]);
                            }
                        }
                    }
                    r.word(a3, g.reg(a3) - 1);
                    r.word(a2, g.reg(a2) + game::kMatchPlayerSize);
                    if (!g.reg(a3)) break;
                    PES6_BACK(0x27AADC);
                }
            }
            return r.finish(0x27AB40);
        }

        // 279770. Resolve a gaze target. Special id 31 looks towards the
        // far end. An unavailable player falls back to the ball model.
        Result lookTarget(Guest &g)
        {
            Contest p{{g, 3, 0, 64}};
            if (!p.enter()) return Result::Declined;
            const auto out = g.reg(a1), base = g.sp();
            p.copy(s2, a1);
            p.word(a1, g.reg(a2) & 255);
            p.word(v1, 2);
            p.word(s1, 0);
            auto clear = [&] {
                for (int i = 0; i < 3; ++i) g.write<uint32_t>(out + 4 * i, 0);
            };
            auto finish = [&] { return p.finish(0x279918); };
            if (g.reg(a1) == 2)
            {
                const auto target = g.read<uint8_t>(p.info() + 10);
                p.word(a1, target);
                p.word(v1, 31);
                if (target == 31)
                {
                    p.word(v1, p.side() ? 0xC5351CCD : 0x45351CCD);
                    g.write(out, g.reg(v1));
                    p.word(v1, 0x424CCCCD);
                    g.write(out + 4, g.reg(v1));
                    g.write<uint32_t>(out + 8, 0);
                    PES6_BACK(0x279880);
                    return finish();
                }
                p.word(at, target < 23);
                if (target < 23)
                {
                    const auto other = g.read<uint32_t>(p.record(target) + 4);
                    p.word(a0, other);
                    p.word(v1, g.read<uint8_t>(other + 44));
                    if (g.reg(v1))
                    {
                        const auto model = g.read<uint32_t>(other);
                        p.word(s0, model);
                        p.word(v1, g.read<uint8_t>(model + 2));
                        const bool visible = g.reg(v1);
                        if (visible)
                        {
                            p.word(a0, g.read<uint8_t>(model + 1));
                            p.word(v1, 2);
                        }
                        if (!visible || g.reg(a0) != 2)
                        {
                            clear();
                            PES6_BACK(0x279880);
                            return finish();
                        }
                        // Follow the target's head using its live transform.
                        p.word(v0, g.read<uint32_t>(g.read<uint32_t>(model + 16) + 44));
                        p.word(a0, g.read<uint32_t>(g.reg(v0) + 4));
                        PES6_CALL(0x141000, 0x279828);
                        p.word(v1, g.read<uint32_t>(model + 16));
                        p.word(a0, base + 64);
                        p.word(a1, g.reg(v1) + 80);
                        p.word(a2, g.reg(v0) + 704);
                        PES6_CALL(0x103BB8, 0x27983C);
                        p.word(v1, 0x3E99999A);
                        p.f[0] = 0.3f;
                        for (int i = 0; i < 4; ++i)
                        {
                            p.f[1] = g.read<float>(base + 112 + 4 * i);
                            g.write(out + 4 * i, p.f[1]);
                        }
                        p.f[1] = g.read<float>(out + 4);
                        p.f[0] = ps2::sub(p.f[1], p.f[0]);
                        g.write(out + 4, p.f[0]);
                        return finish();
                    }
                }
            }
            p.word(s1, 1);
            p.word(v1, g.read<uint32_t>(p.ball()));
            if (!g.reg(v1)) clear();
            else for (int i = 0; i < 4; ++i)
            {
                p.f[0] = g.read<float>(g.reg(v1) + 128 + 4 * i);
                g.write(out + 4 * i, p.f[0]);
            }
            return finish();
        }

        // 207920. Progress between clip keys in ten-thousandths.
        Result motionProgress(Guest &g)
        {
            Contest p{{g, 2}};
            if (!p.enter()) return Result::Declined;
            const auto id = [&] { return g.read<uint16_t>(p.player + 48); };
            const auto frame = [&](int dst) { p.truncate(dst, 0, g.read<float>(p.player + 56)); };
            p.copy(s1, a0);
            p.word(a0, id());
            PES6_CALL(0x2082F0, 0x207934);
            p.copy(s0, v0);
            frame(v0);
            p.word(at, int64_t(g.reg64(s0)) < int64_t(g.reg64(v0)));
            if (!g.reg(at))
            {
                p.word(v0, 0);
                return p.finish(0x2079E0);
            }
            p.word(a0, id());
            PES6_CALL(0x2082C0, 0x207968);
            if (g.reg64(v0))
            {
                frame(v1);
                p.word(v0, int64_t(g.reg64(v1)) < int64_t(g.reg64(v0)));
                if (!g.reg(v0))
                {
                    p.word(v0, 10000);
                    PES6_BACK(0x207960);
                    return p.finish(0x2079E0);
                }
            }
            p.word(a0, id());
            PES6_CALL(0x208280, 0x20799C);
            frame(a0);
            p.word(a0, g.reg(a0) - g.reg(s0));
            p.word(v1, g.reg(a0) * 10000u);
            const int64_t numerator = int32_t(g.reg(v1)), span = int32_t(g.reg(v0));
            g.ctx()->lo = span ? int32_t(numerator / span) : (numerator < 0 ? 1 : -1);
            g.ctx()->hi = span ? numerator % span : numerator;
            p.move(v0, g.ctx()->lo);
            PES6_BACK(0x207960);
            return p.finish(0x2079E0);
        }

        // AB4A60. Three pairs of turning clips, each with a small-turn
        // and a large-turn half. The mirror bit chooses the turning side.
        Result steerRunningTurn(Guest &g)
        {
            Contest p{{g, 5}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0xAB510C); };
            const auto done = [&] { p.word(v0, 1); return finish(); };
            p.copy(s4, a0);
            p.copy(s3, a1);
            p.copy(s2, a2);
            p.word(a0, p.heading());
            PES6_CALL(0x9B3070, 0xAB4A88);
            const auto error = g.reg(v0) & 65535;
            p.word(s0, g.reg(s3) & 65535);
            p.word(a3, error);
            p.word(a0, p.info());
            p.word(a1, 0x8001);
            p.word(a2, (g.reg(s0) - p.heading()) & 65535);
            p.word(s1, g.reg(a2) <= 32768);
            const auto clip = g.read<uint16_t>(p.info() + 48);
            const auto mirror = [&] { return g.read<uint8_t>(p.info() + 45); };
            const auto timer = [&] { return p.byte(101); };
            const auto saveTimer = [&] { g.write<uint8_t>(p.player + 101, g.reg(v0)); };
            const auto extend = [&] { p.word(v0, timer() + 1); saveTimer(); };
            const auto locked = [&] {
                p.word(v1, timer());
                p.word(v0, g.read<uint8_t>(0x5926DE));
                p.word(at, g.reg(v0) < g.reg(v1));
                return g.reg(at) != 0;
            };
            // Preserve the key when switching within a pair, or carry a
            // normalized phase when the two clips have different lengths.
            const auto switchClip = [&](int next, uint32_t request, uint32_t commit, uint32_t progress = 0) {
                if (progress)
                {
                    if (!g.call(0x207920, progress)) return false;
                    p.word(a0, p.info());
                    if (next == 43) p.word(a2, g.reg(v0) + 1000);
                    else p.copy(a2, v0);
                }
                else
                {
                    p.f[1] = g.read<float>(p.info() + 56);
                    const bool upper = p.condition(2147483648.0f <= p.f[1]);
                    p.word(v0, upper ? 0x80000000u : 0x4F000000u);
                    p.truncate(a2, 0, upper ? ps2::sub(p.f[1], 2147483648.0f) : p.f[1]);
                    p.word(a2, g.reg(a2) & 65535);
                }
                p.word(a1, next);
                if (!g.call(progress ? 0x209540 : 0x209A00, request)) return false;
                p.word(a0, p.info());
                p.word(a1, 4);
                if (!g.call(0x207390, commit)) return false;
                p.word(v0, g.read<uint8_t>(0x5926E2));
                saveTimer();
                return true;
            };
            p.word(v1, clip);
            p.word(v0, clip);
            if (clip == 43 || clip == 194 || clip == 196)
            {
                p.word(v1, error);
                p.word(at, error <= 32);
                if (error <= 32)
                {
                    p.word(v0, timer());
                    if (!g.reg(v0)) return done();
                }
                else
                {
                    p.word(v0, mirror());
                    if ((g.reg(v0) == g.reg(s1)) == (clip == 194)) return done();
                    p.word(at, error <= 2048);
                    if (error <= 2048)
                    {
                        extend();
                        PES6_BACK(clip == 194 ? 0xAB4C6C : 0xAB4E64);
                    }
                    else if (!locked())
                    {
                        const bool ok = clip == 43 ? switchClip(45, 0xAB4B98, 0xAB4BA4)
                                      : clip == 194 ? switchClip(195, 0xAB4C4C, 0xAB4C58)
                                      : switchClip(197, 0xAB4CD0, 0xAB4CDC, 0xAB4CC0);
                        if (!ok) return Result::Resumed;
                    }
                    if (clip == 194) p.word(s1, g.reg(s1) ^ 1);
                }
            }
            else if (clip == 45 || clip == 195 || clip == 197)
            {
                p.word(v0, error);
                p.word(at, error <= 2048);
                if (error > 2048) p.word(v0, mirror());
                if (error > 2048 && (g.reg(v0) == g.reg(s1)) != (clip == 195)) extend();
                else if (clip == 197)
                {
                    const bool wait = locked();
                    if (wait) p.word(v0, mirror());
                    if (!wait || g.reg(v0) != g.reg(s1))
                    {
                        if (!switchClip(196, 0xAB5024, 0xAB5030)) return Result::Resumed;
                        PES6_BACK(0xAB4E64);
                    }
                }
                else if (!locked())
                {
                    const bool ok = clip == 45 ? switchClip(43, 0xAB4D44, 0xAB4D50, 0xAB4D34)
                                              : switchClip(194, 0xAB4DEC, 0xAB4DF8);
                    if (!ok) return Result::Resumed;
                }
                if (clip == 195) p.word(s1, g.reg(s1) ^ 1);
            }
            else p.word(v0, 43);

            // Limit the heading step. Some turns can take an additional
            // 512 angle units. A short recovery halves the step again.
            p.word(v0, mirror());
            bool capOnly = false;
            if (g.reg(v0) == g.reg(s1))
            {
                p.word(v0, p.byte(100));
                bool standard = g.reg(v0) != 0;
                if (!standard)
                {
                    PES6_CALL(0xA07B40, 0xAB5048);
                    if (g.reg64(v0))
                    {
                        p.word(v1, p.actionClass());
                        p.word(v0, 7);
                    }
                    standard = !g.reg64(v0) || g.reg(v1) == 7;
                    if (standard) PES6_BACK(0xAB4E80);
                }
                if (standard) p.word(a2, 768);
                else
                {
                    const auto speed = p.speed();
                    p.word(at, int32_t(speed) <= 4352);
                    if (g.reg(at)) p.word(a2, 1024);
                    else
                    {
                        p.product(0x2AAA'AAAB, int32_t(speed - 4352));
                        p.word(a0, 0);
                        p.word(a2, (1024 - uint32_t(g.ctx()->hi)) & 65535);
                    }
                    const auto live = g.read<uint16_t>(p.info() + 48);
                    p.word(v1, live);
                    if (live == 197 || live == 195 || live == 45)
                    {
                        p.word(v0, g.reg(a2) + 512);
                        p.word(a2, g.reg(v0) & 65535);
                        PES6_BACK(0xAB4E84);
                    }
                    else
                    {
                        p.word(v0, p.byte(99));
                        PES6_BACK(0xAB4E88);
                    }
                }
                p.word(v0, p.byte(99));
                if (g.reg(v0)) p.word(a2, g.reg(a2) >> 1);
                p.word(a1, p.heading());
                p.copy(a0, s3);
                PES6_CALL(0x9B3220, 0xAB4E9C);
                g.write<uint16_t>(p.player + 38, g.reg(v0));
            }
            // An opposing mirror skips just the turn, not synchronization.
            for (auto offset : {40, 66}) g.write<uint16_t>(p.player + offset, p.heading());
            if (p.byte(99))
            {
                p.word(v0, p.byte(99));
                p.word(at, int64_t(g.reg64(s2)) <= 5632);
                if (!g.reg(at)) p.word(s2, 5632);
                PES6_BACK(0xAB4F84);
                capOnly = true;
            }
            else if (p.moveDir() == g.reg(s0))
            {
                p.word(v0, p.moveDir());
                p.word(a0, p.heading());
                p.copy(a1, s3);
                PES6_CALL(0x9B30B0, 0xAB4ED4);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 48);
                capOnly = g.reg(at);
                if (capOnly)
                {
                    p.word(at, int64_t(g.reg64(s2)) <= 5632);
                    if (!g.reg(at)) p.word(s2, 5632);
                }
            }
            else p.word(v0, p.moveDir());

            // Decelerate to 95% while above the curve's speed limit.
            if (!capOnly)
            {
                p.word(a0, p.moveDir());
                p.copy(a1, s3);
                PES6_CALL(0x9B3070, 0xAB4F04);
                p.word(v1, (g.reg(v0) & 65535) >> 2);
                p.copy(a0, s2);
                p.word(v0, 5632);
                p.word(a1, 5632 - g.reg(v1));
                PES6_CALL(0xA13E50, 0xAB4F1C);
                p.copy(s2, v0);
                p.word(at, int64_t(g.reg64(s2)) < 4352);
                if (g.reg(at)) p.word(s2, 4352);
                p.word(a0, p.speed());
                p.word(at, int64_t(g.reg64(s2)) < int64_t(g.reg64(a0)));
                if (g.reg(at))
                {
                    const auto scaled = p.speed() * 95u;
                    p.product(0x51EB851F, int32_t(scaled));
                    p.word(a0, scaled >> 31);
                    p.word(v1, (int32_t(g.ctx()->hi) >> 5) + g.reg(a0));
                    g.write(p.player + 28, g.reg(v1));
                    p.word(v0, 0);
                    return finish();
                }
            }
            p.copy(a0, s2);
            p.word(a1, 3072);
            PES6_CALL(0xA1FE80, 0xAB4F88);
            p.copy(s2, v0);
            p.copy(a0, s4);
            p.copy(a1, s2);
            PES6_CALL(0xA9B270, 0xAB4F98);
            p.copy(a1, v0);
            p.copy(a0, s4);
            p.word(v0, p.byte(92));
            p.word(a2, g.reg(v0) + 32);
            PES6_CALL(0xAFB7C0, 0xAB4FAC);
            p.word(v0, 0);
            return finish();
        }

        // 987210 and 987EB0 use the same test for missing players in mode 5.
        // Leave the scan variables live for the two different EE loop heads.
        Result countMissing(Contest &p, bool fixedTen)
        {
            Guest &g = p.g;
            p.word(a0, g.reg(v0) & 255);
            p.word(a3, 11 - (g.reg(s3) - g.reg(a0)));
            p.word(t1, 0);
            if (fixedTen)
            {
                p.word(v1, 11 - g.reg(a3));
                p.word(v0, 11);
                p.word(at, int32_t(g.reg(a3)) < 2);
                p.word(t2, 1);
            }
            else
            {
                p.word(a0, 11 - g.reg(a3));
                p.word(v1, (g.reg(s5) & 255) != 0);
                p.word(t2, g.reg(v1) ^ 1);
                p.word(at, int32_t(g.reg(t2)) < int32_t(g.reg(a3)));
            }
            if (int32_t(g.reg(t2)) < int32_t(g.reg(a3)))
            {
                p.word(v1, game::kMatchPlayers);
                p.word(t0, g.reg(s3) + g.reg(t2));
                if (fixedTen) p.word(v0, 1);
                p.word(a0, 1);
                p.word(a1, 23);
                p.word(a2, 255);
                do
                {
                    p.word(t4, g.reg(t0) == 255 ? 1 : g.reg(s3) + p.slot(g.reg(t2)));
                    const auto candidate = game::kMatchPlayers + game::kMatchPlayerSize * g.reg(t4);
                    if (g.read<uint8_t>(candidate + 22) == 255 ||
                        !g.read<uint8_t>(g.read<uint32_t>(candidate + 4) + 44))
                        p.word(t1, g.reg(t1) + 1);
                    p.word(t2, g.reg(t2) + 1);
                    p.word(t3, int32_t(g.reg(t2)) < int32_t(g.reg(a3)));
                    p.word(t0, g.reg(t0) + 1);
                    if (!g.reg(t3)) break;
                    PES6_BACK(fixedTen ? 0x988178 : 0x987458);
                } while (true);
            }
            return Result::Done;
        }

        // 987210. Project each eligible candidate by 16 ticks, rank by
        // squared distance to the requested point, keep the first two ids.
        Result nearestProjectedPair(Guest &g)
        {
            Contest p{{g, 9, 16, 80, 2}};
            if (!p.enter()) return Result::Declined;
            const auto frame = g.sp();
            const auto side = g.reg(a0) & 255;
            const auto mode = g.reg64(a2);
            const bool limited = (g.reg(a1) & 128) != 0;
            p.copy(s5, a1);
            p.copy(s4, a2);
            p.word(v1, limited ? 128 : 0);
            p.f[21] = p.f[12];
            p.f[20] = p.f[13];
            g.write<uint8_t>(frame + 255, side);
            g.write<uint32_t>(frame + 224, limited);
            if (limited) p.word(s5, g.reg(s5) - 128);
            else PES6_BACK(0x98726C);
            const int32_t extra = int32_t(g.reg(s5));
            const uint32_t first = side ? 13 : 2;
            uint32_t start = 1;
            if (first - uint32_t(extra) != 255)
            {
                g.ctx()->lo = extra / 23;
                g.ctx()->hi = extra % 23;
                start = first - extra % 23;
            }
            p.word(s1, game::kMatchPlayers + game::kMatchPlayerSize * start);
            p.word(s0, mode == 3 ? 2 : mode == 2 ? 1 : 0);
            const bool filter = mode == 1 || mode == 2 || mode == 4;
            g.write<uint32_t>(frame + 192, filter);
            // 9873AC skips the replacement when distance >= 2560.
            // The search radius has a ten-metre minimum.
            const auto refId = g.read<uint8_t>(0xCB56BD + 11 * g.read<uint8_t>(g.reg(s1) + 19));
            const auto distance = g.read<int32_t>(p.record(refId) + 276);
            p.word(at, distance < 2560);
            const auto radius = uint32_t(std::max(distance, 2560));
            g.write(frame + 208, radius);
            g.write<uint32_t>(frame + 176, 0);
            p.word(a2, g.read<uint8_t>(g.reg(s1)));
            p.word(s7, 2 * side);
            const auto best = 0x591E53 + 2 * side;
            p.word(a1, best + 1);
            g.write<uint8_t>(best, g.reg(a2));
            g.write<uint8_t>(best + 1, g.reg(a2));
            p.word(s6, 0x7FFFFFFF);
            p.copy(s2, s6);
            p.word(v1, g.read<uint8_t>(0x591C09));
            if (g.reg(v1) == 5)
            {
                p.copy(s3, a2);
                p.copy(a0, s3);
                PES6_CALL(0xAFBAB0, 0x987410);
                if (countMissing(p, false) != Result::Done) return Result::Resumed;
                p.word(v1, ((g.reg(s5) + 9) & 255) + 1);
                p.word(at, g.reg(t1) < g.reg(v1));
                g.write<uint32_t>(frame + 176, g.reg(at));
            }
            const auto count = int32_t(g.reg(s5) + 10);
            p.word(s3, 0);
            p.word(v1, count > 0);
            if (count > 0)
            {
                p.word(v0, 0x591E00 + 2 * side);
                p.word(s7, best);
                p.word(fp, best + 1);
                while (true)
                {
                    const auto rec = g.reg(s1);
                    p.copy(a0, s1);
                    PES6_CALL(0xBDB8B0, 0x98753C);
                    auto eligible = [&] {
                        if (!g.reg64(v0)) return false;
                        p.word(v1, 4);
                        if (mode == 4)
                        {
                            p.word(a0, g.read<uint8_t>(rec));
                            p.word(v1, g.read<uint16_t>(0x59226E));
                            if (g.reg(a0) == g.reg(v1)) return false;
                        }
                        const auto cls = g.read<uint8_t>(rec + 22);
                        p.word(a0, cls);
                        switch (cls)
                        {
                        case 255: return !g.read<uint32_t>(frame + 176);
                        case 44: p.word(v1, 44); return false;
                        case 53:
                            p.word(a0, g.read<uint16_t>(rec + 24));
                            p.word(v1, 48);
                            return g.reg(a0) == 48;
                        case 79: case 70: case 20: return !filter;
                        case 27:
                            p.word(a0, 2 * g.read<uint8_t>(rec + 19));
                            p.word(a1, g.read<uint8_t>(rec));
                            if (g.reg(a1) == g.read<uint8_t>(0x591E4F + g.reg(a0)) && mode == 4)
                            {
                                p.word(v1, 4);
                                return false;
                            }
                        }
                        return true;
                    };
                    bool consider = eligible();
                    if (consider && limited)
                    {
                        p.word(a0, g.read<uint32_t>(rec + 276));
                        p.word(at, radius < g.reg64(a0));
                        consider = !g.reg(at);
                    }
                    if (consider)
                    {
                        auto &f = g.ctx()->f;
                        f[3] = 0; f[4] = 16;
                        f[5] = g.read<float>(rec + 240);
                        const float x = ps2::add(0, g.read<float>(rec + 224));
                        f[2] = ps2::sub(ps2::add(x, ps2::mul(16, f[5])), f[21]);
                        FPU_SET_ACC(g.ctx(), ps2::add(0, g.read<float>(rec + 232)));
                        const float z = ps2::add(g.ctx()->f_acc, ps2::mul(16, g.read<float>(rec + 248)));
                        p.truncate(v1, 1, f[2]);
                        p.truncate(a1, 0, ps2::sub(z, f[20]));
                        const int64_t dx = int32_t(g.reg(v1));
                        const uint64_t dz = g.reg(a1);
                        const uint64_t sum = uint64_t(dx * dx) + dz * dz;
                        g.ctx()->lo = int32_t(sum);
                        g.ctx()->hi = int32_t(sum >> 32);
                        p.word(a1, uint32_t(sum));
                        const auto role = g.read<uint8_t>(rec + 16);
                        p.word(a0, role);
                        if (role == 5 || role == 4 || role == 3 || role == 7 || role == 1)
                        {
                            consider = mode != 3;
                            if (mode == 2) p.word(a1, g.reg(a1) * 2);
                        }
                    }
                    if (consider)
                    {
                        const int64_t score = int64_t(g.reg64(a1));
                        p.word(at, int64_t(g.reg64(s2)) < score);
                        if (!g.reg(at))
                        {
                            p.word(a0, g.read<uint8_t>(best));
                            p.copy(s6, s2);
                            p.word(v1, g.read<uint8_t>(rec));
                            p.copy(s2, a1);
                            g.write<uint8_t>(best + 1, g.reg(a0));
                            g.write<uint8_t>(best, g.reg(v1));
                            PES6_BACK(0x987748);
                        }
                        else
                        {
                            p.word(at, int64_t(g.reg64(s6)) < score);
                            if (!g.reg(at))
                            {
                                p.copy(s6, a1);
                                g.write<uint8_t>(best + 1, g.read<uint8_t>(rec));
                            }
                        }
                    }
                    p.word(s3, g.reg(s3) + 1);
                    p.word(v1, int32_t(g.reg(s3)) < count);
                    p.word(s1, rec + game::kMatchPlayerSize);
                    if (!g.reg(v1)) break;
                    PES6_BACK(0x98753C);
                }
                PES6_BACK(0x987504);
            }
            p.word(a0, 5);
            p.word(v1, g.read<uint8_t>(0x591C09));
            if (g.reg(v1) == 5)
            {
                p.word(a0, side);
                PES6_CALL(0x9855F0, 0x987780);
                PES6_BACK(0x987518);
            }
            return p.finish(0x9877BC);
        }

        // A99F00. The saved frame belongs to the locomotion selector.
        // s1 is the player, s0 the requested heading, s2 its low half.
        Result finishLocomotion(Guest &g, uint32_t label)
        {
            Contest p{{g, 3}, g.reg(s1)};
            auto done = [&](int value) {
                p.word(v0, value);
                return p.finish(0xA9B0F4);
            };
            auto request = [&](int clip, int frame, uint32_t site) {
                p.word(a0, p.info());
                p.word(a1, clip);
                p.word(a2, frame);
                return g.call(0x209A00, site);
            };
            auto commit = [&](int blend, uint32_t site) {
                p.word(a0, p.info());
                p.word(a1, blend);
                return g.call(0x207390, site);
            };
            auto setAngle = [&](int offset, uint32_t value) {
                g.write<uint16_t>(p.player + offset, value);
            };
            switch (label)
            {
            case 0xA9A29C: // Clip 24, carry the running speed through the release.
            {
                if (g.reg64(v0) && !request(692, 2, 0xA9A2AC)) return Result::Resumed;
                p.word(a2, 105 * p.team());
                p.word(v1, 0x592980 + 26880 * p.team());
                p.word(v0, g.read<uint8_t>(g.reg(v1) + 840 * p.squadSlot() + 111));
                p.word(a0, g.reg(v0) & 127);
                p.word(a1, 50);
                PES6_CALL(0x288670, 0xA9A2FC);
                p.word(a3, 0x66666667);
                const auto rating = int32_t(g.reg(v0));
                p.word(a2, p.byte(94) + 40 - rating / 10);
                const int speed = 9 * (6400 - 12 * int(p.byte(92)));
                p.product(0x66666667, speed);
                p.word(v1, 0);
                p.word(v0, speed / 10);
                p.copy(a0, s1);
                p.word(a1, speed / 10);
                PES6_CALL(0xAFB7C0, 0xA9A368);
                return done(0);
            }
            case 0xA9A664: case 0xA9A6AC: // Finish 200 or the mirrored quarter-turn 192.
            {
                const bool quarter = label == 0xA9A6AC;
                setAngle(38, g.reg(v0));
                p.copy(a0, s1);
                PES6_CALL(0x930240, quarter ? 0xA9A6B0 : 0xA9A668);
                p.word(a0, p.info());
                PES6_CALL(0x207D10, quarter ? 0xA9A6B8 : 0xA9A670);
                if (!g.reg64(v0)) return done(0);
                if (!request(0, 0, quarter ? 0xA9AA9C : 0xA9AA88)) return Result::Resumed;
                if (quarter)
                {
                    p.word(a0, p.info());
                    p.word(v1, g.read<uint8_t>(p.info() + 45) ^ 1);
                    g.write<uint8_t>(p.info() + 45, g.reg(v1));
                    p.word(v1, p.angle(52));
                    setAngle(40, g.reg(v1));
                    setAngle(66, g.reg(v1));
                }
                return done(1);
            }
            case 0xA9A6DC: // Clip 183, slow to the walking limit as the turn finishes.
            {
                setAngle(38, g.reg(v0));
                p.copy(a0, s1);
                p.word(a1, 1024);
                PES6_CALL(0xB00970, 0xA9A6E4);
                p.word(a0, p.speed());
                p.word(a1, 1024);
                PES6_CALL(0xA1FE80, 0xA9A6F0);
                g.write(p.player + 28, g.reg(v0));
                p.word(v1, p.heading());
                p.word(v0, p.angle(54));
                if (p.heading() != p.angle(54))
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x207D10, 0xA9A70C);
                    if (!g.reg64(v0)) return done(0);
                }
                p.word(a1, p.angle(54));
                p.word(a0, p.heading());
                PES6_CALL(0x9B30B0, 0xA9A720);
                p.word(at, (g.reg(v0) & 65535) <= 32);
                if (g.reg(at))
                {
                    p.word(v0, p.angle(54));
                    setAngle(38, g.reg(v0));
                    PES6_BACK(0xA9A738);
                }
                p.word(v0, p.speed());
                p.word(at, int32_t(p.speed()) < 1024);
                if (g.reg(at))
                {
                    if (!request(0, 0, 0xA9A750)) return Result::Resumed;
                    g.write<uint32_t>(p.player + 28, 0);
                    return done(1);
                }
                if (!request(2, 16, 0xA9A768)) return Result::Resumed;
                g.write<uint8_t>(p.player + 65, 0);
                return done(0);
            }
            case 0xA9B028: // Carry the current speed after starting clip 200.
                p.word(v0, p.speed());
                g.write(p.player + 32, g.reg(v0));
                PES6_BACK(0xA9AC14);
                return done(0);
            case 0xA9AED8: // Choose a short side-step or rotate through the larger arc.
            {
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 48);
                const bool shortStep = g.reg(at);
                if (shortStep) setAngle(38, g.reg(s0));
                const auto delta = p.moveDir() - g.reg(s2);
                const auto mirror = (delta & 65535) <= 32768;
                g.write<uint8_t>(p.info() + 45, mirror);
                if (shortStep)
                {
                    p.word(a2, delta);
                    p.word(a1, delta & 65535);
                    p.word(v1, mirror);
                    p.word(v0, p.info());
                    p.word(a0, 276);
                    PES6_CALL(0x208310, 0xA9B058);
                    p.word(v0, 2 * g.read<uint8_t>(g.reg(v0) + 2));
                    if (!request(276, g.reg(v0), 0xA9B070)) return Result::Resumed;
                    p.word(a0, p.info());
                    PES6_BACK(0xA9AF8C);
                }
                else
                {
                    p.word(t1, delta);
                    p.word(t0, delta & 65535);
                    p.word(a3, mirror);
                    p.word(v1, mirror ? -16384 : 16384);
                    p.word(v0, p.moveDir() + g.reg(v1));
                    setAngle(52, g.reg(v0));
                    p.copy(a0, s0);
                    p.word(a1, p.angle(52));
                    p.word(a2, 6144);
                    PES6_CALL(0x9B32D0, 0xA9AF38);
                    setAngle(52, g.reg(v0));
                    p.copy(a0, s1);
                    p.word(a1, p.angle(52));
                    p.word(a2, 20);
                    PES6_CALL(0xAB3B70, 0xA9AF4C);
                    setAngle(56, g.reg(v0));
                    p.word(a0, 191);
                    PES6_CALL(0x208310, 0xA9AF58);
                    p.word(v0, 2 * g.read<uint8_t>(g.reg(v0) + 2) + 2);
                    if (!request(191, g.reg(v0), 0xA9AF74)) return Result::Resumed;
                    if (!commit(4, 0xA9AF80)) return Result::Resumed;
                }
                if (!commit(4, 0xA9AF8C)) return Result::Resumed;
                return done(0);
            }
            case 0xA9AC24: break;
            default: return Result::Declined;
            }

            // Reversal. Read the end key for the two slow turns. For a wide
            // turn outside the field bounds invert the choice of mirror side.
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) <= 64);
            if (g.reg(at))
            {
                p.word(v1, g.read<uint16_t>(p.info() + 48));
                p.word(v0, 193);
                const bool pivot = g.reg(v1) == 193;
                p.word(a0, pivot ? 1 : 2);
                PES6_CALL(0x208310, pivot ? 0xA9AC50 : 0xA9ACAC);
                p.copy(a0, s0);
                p.copy(s0, v0);
                if (!pivot) p.word(v0, p.moveDir() + 32768);
                p.word(a1, pivot ? p.heading() : (g.reg(v0) & 65535));
                p.word(a2, 8192);
                PES6_CALL(0x9B32D0, pivot ? 0xA9AC64 : 0xA9ACCC);
                setAngle(52, g.reg(v0));
                p.word(v0, 2 * g.read<uint8_t>(g.reg(s0) + 2));
                if (!request(pivot ? 1 : 2, g.reg(v0), pivot ? 0xA9AC80 : 0xA9ACE8))
                    return Result::Resumed;
                if (pivot)
                {
                    p.word(a1, p.byte(92));
                    p.word(a0, 12 * g.reg(a1));
                    p.word(v1, 3328 - g.reg(a0));
                    g.write(p.player + 32, g.reg(v1));
                    return done(0);
                }
                if (!commit(6, 0xA9ACF4)) return Result::Resumed;
                PES6_BACK(0xA9AC14);
                return done(0);
            }
            p.word(v0, p.speed());
            p.copy(a0, s1);
            g.write(p.player + 32, g.reg(v0));
            PES6_CALL(0xAF83C0, 0xA9AD08);
            auto inside = [&](int offset, uint32_t bound) {
                const auto pos = ps2::truncToInt(g.read<float>(p.player + offset));
                p.f[1] = ps2::fromInt(pos <= 0 ? int32_t(0u - pos) : pos);
                p.f[0] = std::bit_cast<float>(bound);
                return p.condition(FPU_C_OLT_S(p.f[1], p.f[0]));
            };
            const bool inField = inside(224, 0x4652E400) && inside(232, 0x4608E400);
            p.word(a2, p.heading());
            const bool clockwise = ((g.reg(s0) - p.heading()) & 65535) <= 32768;
            g.write<uint8_t>(p.info() + 45, clockwise != inField);
            p.word(v1, 12 * p.byte(92));
            p.word(v0, 5376 - g.reg(v1));
            p.word(at, int32_t(g.reg(v0)) < int32_t(p.speed()));
            const bool fast = g.reg(at);
            if (!request(fast ? 188 : 189, 0, fast ? 0xA9AE4C : 0xA9AE18)) return Result::Resumed;
            if (fast)
            {
                p.word(v1, p.info());
                p.word(v0, 0x3F99999A);
                p.f[1] = 1.2f;
                p.f[0] = ps2::mul(g.read<float>(p.info() + 40), p.f[1]);
                g.write(p.info() + 40, p.f[0]);
                PES6_BACK(0xA9AE20);
            }
            if (!commit(4, 0xA9AE24)) return Result::Resumed;
            p.copy(a0, s1);
            p.copy(a1, s0);
            PES6_CALL(0xB046A0, 0xA9AE30);
            setAngle(54, g.reg(s0));
            p.word(v0, p.moveDir());
            setAngle(52, g.reg(v0));
            PES6_BACK(0xA9AC14);
            return done(0);
        }

        // 987EB0. Choose the first chaser in ten outfield records. The
        // second pass reuses the saved pair, best score and goal bearing.
        Result chooseChaserPair(Guest &g)
        {
            Contest p{{g, 9, 0, 128}};
            if (!p.enter()) return Result::Declined;
            const auto frame = g.sp();
            const auto firstId = p.player & 255;
            p.word(s1, firstId);
            p.player = p.record(firstId);
            p.word(s2, p.player);
            g.write<uint8_t>(0xCB5641, 0);
            const auto pair = 0x591E4F + 2 * p.side();
            p.word(a1, 0x591E4F);
            p.word(a2, 2 * p.side());
            p.word(v0, pair);
            g.write128(frame + 192, g.reg128(v0));
            p.word(v0, pair + 1);
            g.write128(frame + 176, g.reg128(v0));
            const auto first = g.read<uint8_t>(pair);
            g.write<uint8_t>(frame + 208, first);
            g.write<uint8_t>(frame + 224, g.read<uint8_t>(pair + 1));
            p.word(s5, g.read<int16_t>(p.player + 20));
            p.word(a0, p.record(first));
            p.word(s0, 0);
            const auto tick = g.read<uint32_t>(0x591DC4);
            const auto period = g.read<uint8_t>(0x5926F0);
            g.ctx()->lo = period ? int32_t(tick / period) : -1;
            g.ctx()->hi = int32_t(period ? tick % period : tick);
            p.word(v0, g.ctx()->hi);
            p.word(at, g.reg64(v0) < 2);
            if (g.reg(at) && g.read<uint8_t>(g.reg(a0) + 477) == 37 && p.controlState() == 1)
            {
                p.word(v1, 1);
                p.word(v0, 1);
                PES6_CALL(0xC5F5D0, 0x987FE8);
            }
            p.word(a1, 2 * p.side());
            p.word(s7, 0x7FFFFFFF);
            p.word(s4, g.read<uint8_t>(pair));
            p.word(fp, 0);
            const auto leader = p.record(g.reg(s4));
            const auto cover = p.record(g.read<uint8_t>(pair + 1));
            p.word(v0, leader);
            p.word(a1, cover);
            p.word(a0, g.read<uint8_t>(cover + 22));
            // In class 67, preserve the unpenalized distance of the cover
            // player if he is close to the leader or already behind play.
            if (g.reg(a0) == 67)
            {
                const auto spacing = g.read<uint32_t>(leader + 344 + 4 * g.read<uint8_t>(cover));
                p.word(a0, g.read<uint32_t>(cover + 272));
                if (spacing <= 512 * 512 && g.reg64(a0) > 512 * 512)
                {
                    p.word(at, 0);
                    p.word(fp, 1);
                }
                else
                {
                    p.word(at, g.reg64(a0) <= 1024 * 1024);
                    if (!g.reg(at))
                    {
                        p.word(a1, g.read<uint16_t>(leader + 280));
                        p.word(a0, g.read<uint16_t>(leader + 268));
                        PES6_CALL(0x9B3070, 0x988100);
                        p.word(at, (g.reg(v0) & 65535) < 16384);
                        if (g.reg(at)) p.word(fp, 1);
                    }
                }
            }
            p.word(v1, g.read<uint8_t>(0x591C09));
            p.word(v0, 5);
            g.write<uint32_t>(frame + 256, 0);
            if (g.reg(v1) == 5)
            {
                p.word(s3, p.id());
                p.copy(a0, s3);
                PES6_CALL(0xAFBAB0, 0x988134);
                if (countMissing(p, true) != Result::Done) return Result::Resumed;
                p.word(at, g.reg(t1) < 10);
                if (g.reg(at))
                {
                    p.word(v0, 1);
                    g.write<uint32_t>(frame + 256, 1);
                }
            }
            const auto addCost = [&](uint32_t cost) { p.word(s3, g.reg(s3) + cost); };
            const auto restricted = [&] { return g.read<uint8_t>(0xCB5643); };
            const auto rivalFlag = [&] { return g.read<uint8_t>(g.read<uint32_t>(g.reg(gp) - 31080) + (p.side() ^ 1)); };
            const auto compare = [&] {
                p.word(at, g.reg64(s3) < g.reg64(s7));
                if (g.reg(at))
                {
                    p.copy(s7, s3);
                    g.write<uint8_t>(frame + 208, p.id());
                }
            };

            // Keep the incumbent unless another candidate wins after the
            // lateral offset, crossing angle and action penalties.
            auto score = [&]() -> Result {
                p.copy(a0, s2);
                PES6_CALL(0xBDB730, 0x98820C);
                if (!g.reg64(v0)) return Result::Done;
                p.word(v1, p.actionClass());
                p.word(v0, 255);
                if (p.actionClass() == 255)
                {
                    p.word(v0, g.read<uint32_t>(frame + 256));
                    if (g.reg(v0))
                    {
                        PES6_BACK(0x98847C);
                        return Result::Done;
                    }
                    p.word(v1, p.controlState());
                    PES6_BACK(0x988230);
                }
                p.word(v1, p.controlState());
                p.word(v0, 1);
                p.word(s3, p.ballDistance());
                if (p.controlState() != 1)
                {
                    p.copy(a0, s2);
                    PES6_CALL(0x905590, 0x98823C);
                    p.word(v1, g.reg(v0) & 255);
                    p.word(v0, 1);
                    if (g.reg(v1) == 1)
                    {
                        p.word(s3, g.reg(s3) >> 8);
                        compare();
                        return Result::Done;
                    }
                }
                p.copy(a0, s2);
                PES6_CALL(0x9975E0, 0x98825C);
                if (!g.reg64(v0) || p.actionClass() == 24 || p.actionClass() == 16 ||
                    (restricted() && p.id() == g.reg(s4))) return Result::Done;
                const auto ball = p.ball();
                p.f[1] = g.read<float>(ball + 24);
                p.truncate(v1, 0, ps2::sub(p.f[1], g.read<float>(p.player + 232)));
                if (int32_t(g.reg(v1)) <= 0) p.word(v1, 0u - g.reg(v1));
                p.word(v0, int32_t(g.reg(v1)) / 2);
                addCost(g.reg(v0));
                p.word(a0, g.read<uint16_t>(ball + 92));
                p.word(a1, p.ballBearing());
                PES6_CALL(0x9B3070, 0x9882E0);
                const auto gap = g.reg(v0) & 65535;
                p.word(a0, gap);
                p.word(v1, p.ballDistance());
                p.word(at, g.reg64(v1) < 385);
                bool anglePenalty = !g.reg(at);
                if (anglePenalty)
                {
                    p.word(v0, p.id());
                    if (p.id() == g.reg(s4))
                    {
                        p.word(at, g.reg64(v1) < 641);
                        anglePenalty = !g.reg(at);
                    }
                }
                if (anglePenalty)
                {
                    p.word(v1, gap);
                    p.word(at, gap <= 18432);
                    anglePenalty = g.reg(at);
                }
                if (anglePenalty)
                {
                    p.product(0x2AAAAAAB, gap);
                    p.word(v1, g.ctx()->hi);
                    p.word(v0, 18432 - g.reg(v1));
                    addCost(g.reg(v0));
                }
                else
                {
                    p.word(v0, p.byte(469));
                    if (g.reg(v0)) addCost(8192);
                }
                p.copy(a0, s2);
                PES6_CALL(0x983E90, 0x98835C);
                p.word(v1, g.reg(v0) & 255);
                const auto rank = g.reg(v1);
                if (rank <= 2) addCost(rank == 2 ? 1536 : rank == 1 ? 3072 : 8192);
                if (p.id() == g.reg(s4))
                {
                    p.word(v0, p.id());
                    p.copy(a0, s2);
                    PES6_CALL(0x988C60, 0x98871C);
                    if (!(g.reg(v0) & 255))
                    {
                        const uint64_t product = 0xAAAAAAABull * g.reg(s3);
                        g.ctx()->lo = int32_t(product);
                        g.ctx()->hi = int32_t(product >> 32);
                        p.word(s3, uint32_t(product >> 32) >> 1);
                    }
                    p.word(v0, p.owner());
                    if (g.reg(v0))
                    {
                        const auto owner = p.record(g.reg(v0));
                        p.word(a0, owner - game::kMatchPlayers);
                        p.word(v1, p.ballDistance());
                        p.word(v0, g.read<uint32_t>(owner + 276));
                        p.word(at, g.reg64(v1) < g.reg64(v0));
                        if (g.reg(at)) p.word(s3, g.reg(s3) >> 2);
                    }
                    PES6_BACK(0x988464);
                }
                else
                {
                    p.word(at, g.read<uint8_t>(0x591BBC) < 3);
                    if (!g.reg(at) && p.controlState() == 1 && !rivalFlag())
                    {
                        p.word(v1, p.side() ^ 1);
                        p.word(v0, 0);
                        p.copy(a0, s2);
                        PES6_CALL(0x983E90, 0x9883E0);
                        p.word(v1, g.reg(v0) & 255);
                        if (g.reg(v1) <= 2)
                        {
                            p.word(v0, restricted());
                            const auto cost = g.reg(v1) == 0 ? 8192u : g.reg(v1) == 1 ? 3072u : 1536u;
                            addCost(g.reg(v0) ? (g.reg(v1) == 0 ? 4096u : cost / 6) : cost);
                        }
                    }
                }
                compare();
                return Result::Done;
            };
            p.word(s6, 0);
            while (true)
            {
                if (score() != Result::Done) return Result::Resumed;
                p.word(s6, g.reg(s6) + 1);
                p.word(v0, g.reg(s6) < 10);
                p.player += game::kMatchPlayerSize;
                p.word(s2, p.player);
                if (!g.reg(v0)) break;
                PES6_BACK(0x98820C);
            }
            p.player = p.record(firstId);
            p.word(s2, p.player);
            p.word(a1, p.player - game::kMatchPlayers);
            p.word(a0, p.ball());
            p.word(v1, 0u - g.reg(s5));
            p.word(v0, 0x46526400);
            p.f[0] = std::bit_cast<float>(g.reg(v0));
            p.f[1] = ps2::fromInt(int32_t(g.reg(v1)));
            p.f[12] = g.read<float>(p.ball() + 16);
            p.f[13] = g.read<float>(p.ball() + 24);
            p.f[14] = ps2::mul(p.f[0], p.f[1]);
            p.f[15] = 0;
            PES6_CALL(0x9B34C0, 0x9884E8);
            p.word(v1, g.reg(v0) & 65535);
            g.write<uint16_t>(frame + 272, g.reg(v1));
            p.f[1] = std::abs(g.read<float>(p.ball() + 24));
            p.word(v1, 0x45A14000);
            p.f[0] = std::bit_cast<float>(g.reg(v1));
            bool checkDepth = !p.condition(FPU_C_OLE_S(p.f[1], p.f[0]));
            if (!checkDepth)
            {
                p.word(a0, p.side() ^ 1);
                p.word(v1, rivalFlag());
                if (g.reg(v1))
                {
                    p.copy(a0, s2);
                    PES6_CALL(0x98F750, 0x98853C);
                    checkDepth = g.reg64(v0);
                }
            }

            // In these phases, record whether both defenders are beyond
            // the ball on the longitudinal axis in their team's direction.
            if (checkDepth)
            {
                p.word(a0, 255);
                PES6_CALL(0x98ED30, 0x9887A4);
                const auto phase = g.reg(v0) & 255;
                p.word(a0, phase);
                if (phase == 2 || phase == 3 || phase == 5)
                {
                    const auto sign = ps2::fromInt(int32_t(g.reg(s5)));
                    const auto ahead = p.record(g.read<uint8_t>(frame + 208));
                    p.word(a1, ahead - game::kMatchPlayers);
                    p.word(a0, ahead);
                    p.word(v1, p.ball());
                    p.f[0] = ps2::mul(g.read<float>(ahead + 224), sign);
                    p.f[1] = g.read<float>(p.ball() + 16);
                    p.f[2] = ps2::mul(p.f[1], sign);
                    if (p.condition(FPU_C_OLT_S(p.f[2], p.f[0])))
                    {
                        const auto other = p.record(g.read<uint8_t>(frame + 224));
                        p.word(a0, other - game::kMatchPlayers);
                        p.word(v1, other);
                        p.f[1] = sign;
                        p.f[0] = ps2::mul(g.read<float>(other + 224), sign);
                        if (p.condition(FPU_C_OLT_S(p.f[2], p.f[0])))
                        {
                            p.word(a0, 1);
                            p.word(v1, 0xCB0000);
                            g.write<uint8_t>(0xCB5641, 1);
                        }
                    }
                    PES6_BACK(0x98854C);
                }
                else
                {
                    p.word(v1, 2);
                    p.word(a0, 0x7FFF0000);
                    PES6_BACK(0x988550);
                }
            }

            p.word(s4, 0x7FFFFFFF);
            p.word(s5, p.record(firstId));
            p.word(a1, g.reg(s5) - game::kMatchPlayers);
            p.word(a0, g.read<uint8_t>(0x591C09));
            p.word(v1, 5);
            g.write<uint32_t>(frame + 240, 0);
            if (g.reg(a0) == 5)
            {
                p.word(s1, g.read<uint8_t>(g.reg(s5)));
                p.copy(a0, s1);
                PES6_CALL(0xAFBAB0, 0x9885A4);
                p.word(a0, g.reg(s1) - (g.reg(v0) & 255));
                p.word(v1, 11);
                p.word(t1, 0);
                p.word(a3, 11 - g.reg(a0));
                p.word(at, int32_t(g.reg(a3)) < 2);
                p.word(t2, 1);
                if (!g.reg(at))
                {
                    p.word(v1, game::kMatchPlayers);
                    p.word(t0, g.reg(s1) + 1);
                    p.word(t4, 1);
                    p.word(a0, 1);
                    p.word(a1, 23);
                    p.word(a2, 255);
                    for (;;)
                    {
                        p.word(t5, g.reg(t0) == 255 ? 1 : g.reg(s1) + p.slot(g.reg(t2)));
                        const auto rec = game::kMatchPlayers + game::kMatchPlayerSize * g.reg(t5);
                        if (g.read<uint8_t>(rec + 22) == 255 ||
                            !g.read<uint8_t>(g.read<uint32_t>(rec + 4) + 44))
                            p.word(t1, g.reg(t1) + 1);
                        p.word(t2, g.reg(t2) + 1);
                        p.word(t3, int32_t(g.reg(t2)) < int32_t(g.reg(a3)));
                        p.word(t0, g.reg(t0) + 1);
                        if (!g.reg(t3)) break;
                        PES6_BACK(0x9885E8);
                    }
                }
                p.word(at, g.reg(t1) < 10);
                if (g.reg(at)) g.write<uint32_t>(frame + 240, 1);
            }
            p.word(s2, 0);
            p.word(s7, g.read<uint8_t>(frame + 208));
            p.word(v1, g.read<uint8_t>(frame + 224));
            g.write128(frame + 160, g.reg128(v1));

            // Cover selection. Penalise unavailable actions, favour the
            // previous cover and reward approaches aligned with the goal.
            const auto scoreCover = [&]() -> Result {
                p.copy(a0, s5);
                PES6_CALL(0xBDB730, 0x9888A0);
                if (g.reg64(v0))
                {
                    p.word(a0, p.actionClass());
                    p.word(v1, 255);
                    if (p.actionClass() == 255)
                    {
                        p.word(v1, g.read<uint32_t>(frame + 240));
                        if (g.reg(v1))
                        {
                            PES6_BACK(0x9886A0);
                            return Result::Done;
                        }
                        PES6_BACK(0x9888C0);
                    }
                    p.word(s3, p.ballDistance());
                    const auto action = p.actionClass();
                    if (action == 24 || action == 68 || action == 13 || action == 16) addCost(8192);
                    else
                    {
                        p.word(v0, 16);
                        p.copy(a0, s5);
                        PES6_CALL(0x9975E0, 0x988A98);
                        if (!g.reg64(v0)) addCost(8192);
                        PES6_BACK(0x988900);
                    }
                    p.word(v0, p.ballBearing() + 32768);
                    p.word(a0, g.read<uint16_t>(frame + 272));
                    p.word(a1, g.reg(v0) & 65535);
                    PES6_CALL(0x9B30B0, 0x988910);
                    p.word(s1, g.reg(v0) & 255);
                    p.copy(a0, s5);
                    p.copy(s6, s3);
                    PES6_CALL(0x983830, 0x988920);
                    p.word(a0, g.reg(v0) & 255);
                    const auto rank = g.reg(a0);
                    p.word(v1, rank == 3 ? 3 : rank == 2 ? 2 : 1);
                    if (rank == 0) addCost(8192);
                    if (rank == 1) addCost(3072);
                    if (rank == 2) addCost(1536);
                    if (rank == 3)
                    {
                        p.word(a0, 255);
                        PES6_CALL(0x98ED30, 0x988978);
                        p.word(a0, g.reg(v0) & 255);
                        p.word(v1, 5);
                        if (g.reg(a0) == 5)
                        {
                            p.copy(a1, s3);
                            p.copy(a2, s1);
                            p.copy(a0, s5);
                            PES6_CALL(0x988B20, 0x9889A0);
                            p.copy(s3, v0);
                        }
                    }
                    p.word(v1, p.id());
                    SET_GPR_VEC(g.ctx(), a0, g.read<__m128i>(frame + 160));
                    const bool incumbent = g.reg64(a0) == g.reg64(v1);
                    if (incumbent)
                    {
                        const auto now = g.read<uint32_t>(0x591DC4);
                        const auto rate = g.read<uint8_t>(0x5926F0);
                        g.ctx()->lo = rate ? int32_t(now / rate) : -1;
                        g.ctx()->hi = int32_t(rate ? now % rate : now);
                        p.word(a1, g.ctx()->hi);
                        if (g.reg64(a1) >= g.read<uint8_t>(0x5926DE))
                        {
                            const auto product = 0xCCCCCCCDull * g.reg(s3);
                            g.ctx()->lo = int32_t(product);
                            g.ctx()->hi = int32_t(product >> 32);
                            p.word(s3, uint32_t(product >> 32) >> 3);
                        }
                    }
                    if (incumbent || g.reg64(s3) < 768)
                    {
                        p.copy(a0, s1);
                        if (g.reg(a0) < 32)
                        {
                            const auto half = g.reg(s3) >> 1;
                            p.word(a1, half);
                            p.product(half, g.reg(a0));
                            p.word(a0, uint32_t(g.ctx()->lo) >> 5);
                            p.word(s3, half + g.reg(a0));
                        }
                    }
                    if (g.reg64(fp)) p.copy(s3, s6);
                    p.word(at, g.reg64(s4) < g.reg64(s3));
                    if (!g.reg(at))
                    {
                        p.copy(s4, s3);
                        p.word(s0, g.reg(v1) & 255);
                    }
                }
                PES6_BACK(0x9886A0);
                return Result::Done;
            };
            for (;;)
            {
                p.player = g.reg(s5);
                p.word(v1, p.id());
                if (g.reg(v1) != g.reg(s7) && scoreCover() != Result::Done) return Result::Resumed;
                p.word(s2, (g.reg(s2) + 1) & 255);
                p.word(v1, g.reg(s2) < 10);
                p.word(s5, g.reg(s5) + game::kMatchPlayerSize);
                if (!g.reg(v1)) break;
                PES6_BACK(0x988690);
            }
            p.word(a0, 5);
            p.word(v1, g.read<uint8_t>(0x591C09));
            if (g.reg(v1) == 5) p.word(v1, g.reg(s0) & 255);
            if (g.read<uint8_t>(0x591C09) != 5 || g.reg(v1))
            {
                g.write<uint8_t>(frame + 224, g.reg(s0));
                p.word(v1, restricted());
                if (g.reg(v1))
                {
                    p.word(v1, 0xCB0000);
                    g.write<uint8_t>(0xCB5643, 0);
                }
                PES6_BACK(0x9886DC);
            }

            SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(frame + 192));
            p.word(v1, g.read<uint8_t>(pair));
            if (g.reg(v1) != g.reg(s7))
            {
                p.word(a0, g.read<uint8_t>(frame + 208));
                SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(frame + 192));
                g.write<uint8_t>(pair, g.reg(a0));
                PES6_BACK(0x9886EC);
            }
            SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(frame + 176));
            p.word(a0, g.read<uint8_t>(pair + 1));
            p.word(v1, g.read<uint8_t>(frame + 224));
            if (g.reg(a0) != g.reg(v1))
            {
                p.copy(a0, v1);
                SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(frame + 176));
                g.write<uint8_t>(pair + 1, g.reg(a0));
                PES6_BACK(0x988704);
            }
            return p.finish(0x988B10);
        }

        // 207EE0. Decode a packed local XYZ sample, interpolate odd frames
        // before the last key and rotate the scaled offset into world space.
        Result motionPoint(Guest &g)
        {
            State r{g, 4, 0, 112};
            if (!r.enter()) return Result::Declined;
            const auto base = g.sp(), track = g.reg(a1), out = g.reg(a0);
            auto &f = g.ctx()->f;
            r.copy(s3, a0);
            r.copy(s2, a1);
            const auto bank = g.read<uint32_t>(g.reg(gp) - 32420);
            const auto clip = g.read<int16_t>(track + 4);
            const auto frame = g.read<uint32_t>(track + 8);
            const auto length = g.read<int32_t>(bank + 4 * clip + 0x2FD8);
            r.word(at, int32_t(frame + 2) < length);
            const bool blend = g.reg(at) && (frame & 1);
            const bool mirror = g.read<uint8_t>(track + 6) != 0;
            r.word(s1, base + 164);
            r.word(s0, base + 168);
            for (int axis = 0; axis < 3; ++axis)
            {
                auto sample = [&](int stream) {
                    const auto ptr = g.read<uint32_t>(track + stream);
                    return int32_t(g.read<int16_t>(ptr + 2 * axis));
                };
                int value = sample(16);
                if (blend) value += sample(20);
                if (axis || mirror) value = -value;
                g.write(base + 160 + 4 * axis, ps2::mul(ps2::fromInt(value), blend ? 0.5f : 1.0f));
            }

            // The clip's local forward axis is a quarter turn from the field.
            r.word(v1, g.read<uint16_t>(track + 12));
            r.word(v0, int16_t(g.reg(v1) + 16384));
            f[1] = std::bit_cast<float>(0x38C90FDBu);
            f[0] = ps2::mul(f[1], ps2::fromInt(int32_t(g.reg(v0))));
            f[12] = -f[0];
            r.word(a0, base + 80);
            r.word(a1, 0x375B30);
            r.word(a2, frame);
            PES6_CALL(0x1040A0, 0x2080D4);

            const auto actor = g.read<uint32_t>(track);
            const auto offset = g.read<uint32_t>(actor + 472);
            r.word(a3, 0x3F800000);
            f[7] = 0.2f;
            f[4] = g.read<float>(offset + 8);
            f[5] = g.read<float>(offset + 4);
            f[6] = ps2::mul(f[7], -g.read<float>(offset));
            f[3] = ps2::mul(f[7], -g.read<float>(base + 160));
            g.write(base + 164, ps2::mul(g.read<float>(base + 164), f[7]));
            g.write(base + 168, ps2::mul(g.read<float>(base + 168), f[7]));
            g.write(base + 160, f[3]);
            f[2] = ps2::mul(f[7], -f[5]);
            f[1] = ps2::mul(f[7], f[4]);
            for (auto index : {128u, 144u})
            {
                g.write(base + index, f[6]);
                g.write(base + index + 4, f[2]);
                g.write(base + index + 8, f[1]);
                g.write(base + index + 12, 1.0f);
            }
            r.word(v1, 16 * g.read<int16_t>(track + 14));
            f[1] = g.read<float>(actor + 140 + g.reg(v1));
            f[0] = ps2::mul(8.0f, f[1]);
            auto &vf = g.ctx()->vu0_vf;
            vf[4] = g.read<__m128>(base + 160);
            r.word(v0, std::bit_cast<uint32_t>(f[0]));
            vf[5] = _mm_castsi128_ps(g.reg128(v0));
            vf[6] = PS2_VMUL(vf[4], ps2::bc<0>(vf[5]));
            g.write128(base + 160, _mm_castps_si128(vf[6]));
            r.word(a0, base + 176);
            r.word(a1, base + 80);
            r.word(a2, base + 160);
            g.write(base + 172, 1.0f);
            PES6_CALL(0x103B88, 0x2081AC);

            r.word(v1, 0x40A00000);
            f[1] = 5.0f;
            f[0] = ps2::mul(f[1], -g.read<float>(base + 176));
            g.write(out, f[0]);
            f[0] = -ps2::mul(f[1], g.read<float>(base + 180));
            g.write(out + 4, f[0]);
            f[0] = ps2::mul(f[1], g.read<float>(base + 184));
            g.write(out + 8, f[0]);
            return r.finish(0x208200);
        }

        // A8C2B0. Keep the receiver only if both target directions agree
        // with the current facing. +72 is a player ID, 255 means invalid.
        Result startPassMotion(Guest &g)
        {
            Contest p{{g, 9, 48, 464, 3, 32}};
            if (!p.enter()) return Result::Declined;
            p.word(s3, g.read<int16_t>(p.player + 20));
            p.copy(s4, a0);
            PES6_CALL(0xAB4270, 0xA8C2EC);
            const auto kind = p.byte(76);
            p.word(v1, kind);
            p.word(v0, kind == 2 || kind == 3 ? kind : 1);
            p.f[22] = p.f[0];
            if (kind <= 3)
            {
                p.word(v0, g.read<uint32_t>(0x591E7C));
                if (g.reg(v0)) p.word(v0, p.controlState());
                if (g.read<uint32_t>(0x591E7C) && !p.controlState())
                {
                    p.word(v1, p.byte(72));
                    if (g.reg(v1)) p.word(v0, 255);
                    if (g.reg(v1) && g.reg(v1) != 255)
                    {
                        PES6_CALL(0xA07B40, 0xA8C360);
                        bool check = g.reg64(v0) != 0;
                        if (!check)
                        {
                            p.word(a0, 1);
                            PES6_CALL(0x9E1C90, 0xA8C370);
                            p.word(v1, g.reg(v0) & 255);
                            p.word(v0, 14);
                            if (g.reg(v1) == 14)
                            {
                                p.word(v1, 4);
                                p.word(v0, g.read<uint8_t>(0x5926FF));
                                check = g.reg(v0) == 4;
                            }
                        }
                        if (check)
                        {
                            p.copy(a0, s4);
                            PES6_CALL(0x99DFF0, 0xA8C39C);
                            p.word(a1, p.angle(558));
                            p.copy(a0, v0);
                            PES6_CALL(0x9B30B0, 0xA8C3A8);
                            p.word(v0, (g.reg(v0) & 65535) < 32);
                            if (g.reg(v0))
                            {
                                p.copy(a0, s4);
                                PES6_CALL(0x99DFF0, 0xA8C708);
                                p.word(a1, p.angle(552));
                                p.copy(a0, v0);
                                PES6_CALL(0x9B30B0, 0xA8C714);
                                p.word(v0, (g.reg(v0) & 65535) < 32);
                                if (!g.reg(v0)) p.word(v0, 255);
                                PES6_BACK(g.reg(v0) == 255 ? 0xA8C3C4 : 0xA8C3C8);
                            }
                            else p.word(v0, 255);
                            if (g.reg(v0) == 255) g.write<uint8_t>(p.player + 72, 255);
                        }
                    }
                }
                const auto receiver = p.byte(72);
                p.word(a0, receiver);
                if (receiver)
                {
                    p.word(v1, p.controlState());
                    p.word(v0, g.reg(v1) == 1 ? 1 : 255);
                }
                if (!receiver || receiver == 255 || p.controlState() == 1)
                {
                    p.copy(a0, s4);
                    PES6_CALL(0xA8AAB0, 0xA8C734);
                    g.write<uint8_t>(p.player + 72, g.reg(v0));
                    PES6_BACK(0xA8C3F0);
                }
            }
            p.copy(a0, s4);
            PES6_CALL(0xA87E80, 0xA8C3F4);
            return g.continueInOriginal(0xA8C3FC); // trajectory and clip selection
        }

        // BCBFA0. Decide whether this tick may advance the highlight state
        // machine. The replay/camera dispatch itself remains in the overlay.
        Result highlightTick(Guest &g)
        {
            State r{g, 2};
            if (!r.enter()) return Result::Declined;
            r.word(a0, g.read<uint8_t>(0x591C09));
            r.word(v1, 5);
            if (g.reg(a0) == 5) r.word(v1, 1);
            else
            {
                PES6_CALL(0x29A0A0, 0xBCC258);
                if (!g.reg64(v0))
                {
                    r.word(a0, 1);
                    PES6_CALL(0x9E1C90, 0xBCC290);
                    r.word(a0, g.reg(v0) & 255);
                    r.word(v1, g.reg(a0) == 8);
                }
                else r.word(v1, g.reg64(v0) != 2);
                PES6_BACK(0xBCBFC8);
            }
            if (g.reg(v1)) return r.finish(0xBCC4D0);
            return g.continueInOriginal(0xBCBFC8);
        }

        // A01560. Gate a pending action (+26) on ownership and animation
        // time. The no-request path can still trigger after the release key.
        Result checkPendingAction(Guest &g)
        {
            Contest p{{g, 9, 0, 144}};
            if (!p.enter()) return Result::Declined;
            const auto result = [&](bool yes) { p.word(v0, yes); return p.finish(0xA02024); };
            p.copy(s4, a0);
            p.word(v1, 12);
            p.word(a0, p.ball());
            if (g.read<uint16_t>(g.reg(a0) + 132) == 12 ||
                g.read<uint16_t>(g.reg(a0) + 164) == 12) return result(false);

            if (p.owner() && p.id() != p.owner())
            {
                p.f[1] = g.read<float>(0x5926D8);
                p.f[0] = 1.0f;
                if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0])) && !g.read<uint8_t>(0x591F1A))
                    g.write<uint16_t>(p.player + 26, 255);
            }

            bool mayExpire = true;
            if (p.actionClass() == 14 && p.id() == p.owner())
            {
                p.word(v1, p.id());
                p.word(v0, p.owner());
                p.copy(a0, s4);
                PES6_CALL(0x99DFF0, 0xA0162C);
                p.word(a1, p.angle(44));
                p.copy(a0, v0);
                PES6_CALL(0x9B30B0, 0xA01638);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) < 19);
                mayExpire = !g.reg(at);
            }
            p.word(a1, mayExpire);
            if (mayExpire)
            {
                if (p.actionClass() != 14) { p.word(v1, p.actionClass()); p.word(v0, 14); }
                else if (p.id() != p.owner()) { p.word(v1, p.id()); p.word(v0, p.owner()); }
                PES6_BACK(0xA01654);
            }
            p.word(a0, p.info());
            p.word(v0, 255);
            p.word(v1, p.angle(26));
            p.truncate(s3, 0, g.read<float>(p.info() + 56));
            if (g.reg(v1) != 255)
            {
                p.copy(a0, s4);
                PES6_CALL(0xA00E70, 0xA017D0);
                if (g.reg64(v0)) return result(false);
                return g.continueInOriginal(0xA017D8); // pending action dispatch
            }

            if (!g.read<uint32_t>(0x591E7C) || !mayExpire) return result(false);
            const auto squad = 0x592980 + 26880 * p.team() + 840 * p.squadSlot();
            const auto rating = g.read<uint8_t>(squad + 113) & 127;
            p.word(a1, 0x592980);
            p.word(a2, 105 * p.team());
            p.product(0x66666667, rating);
            p.word(v1, rating / 10);
            p.word(v0, 17);
            p.word(a0, 17 - rating / 10);
            PES6_CALL(0x2AE670, 0xA01744);
            p.f[1] = ps2::fromInt(int32_t(g.reg(v0)));
            p.f[0] = g.read<float>(0x5926D8);
            if (p.condition(FPU_C_OLT_S(p.f[0], p.f[1]))) return result(false);
            p.word(v1, p.id());
            if (p.id() != p.owner()) return result(false);
            p.word(v1, p.actionClass());
            if (p.actionClass() == 2) return result(false);
            const auto clip = g.read<uint32_t>(p.info() + 4);
            p.word(v0, 2 * g.read<uint8_t>(clip + 3));
            if (!g.reg(v0)) return result(false);
            p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s3)));
            if (!g.reg(at)) return result(false);
            p.copy(a0, s4);
            PES6_CALL(0x9F9150, 0xA017B0);
            return result(g.reg64(v0) != 0);
        }

        // AAC150. Only approach a live opponent when both body and travel
        // direction are aligned. Distance to the rival is cached at +344.
        Result contestedApproach(Guest &g)
        {
            Contest p{{g, 9, 16, 16, 2}};
            if (!p.enter()) return Result::Declined;
            const auto reject = [&] { p.word(v0, 0); return p.finish(0xAADAC8); };
            p.copy(s4, a0);
            p.copy(s3, a1);
            p.copy(s0, a2);
            if (p.byte(65)) return reject();
            p.word(v0, p.side() ^ 1);
            p.word(a0, g.reg(v0));
            p.copy(a1, s4);
            p.word(a2, 1);
            PES6_CALL(0x987BF0, 0xAAC1B0);
            const auto rival = p.record(g.read<uint8_t>(0x591E53 + p.rivalIndex()));
            p.word(v1, rival - game::kMatchPlayers);
            p.word(s2, rival);
            const auto actor = g.read<uint32_t>(rival + 4);
            p.word(a0, g.reg(v1) / 576);
            p.word(v0, g.read<uint8_t>(actor + 44));
            if (!g.reg(v0)) return reject();
            p.word(a1, p.moveDir());
            p.copy(a0, s3);
            PES6_CALL(0x9B30B0, 0xAAC21C);
            if ((g.reg(v0) & 65535) >= 48) return reject();
            p.word(v0, 1);
            p.word(a1, p.heading());
            p.copy(a0, s3);
            PES6_CALL(0x9B30B0, 0xAAC23C);
            if ((g.reg(v0) & 65535) >= 48) return reject();
            p.word(a0, p.moveDir());
            p.word(v0, p.player + 4 * g.read<uint8_t>(rival));
            p.word(s1, g.read<uint32_t>(g.reg(v0) + 344));
            p.copy(a1, s3);
            PES6_CALL(0x9B30B0, 0xAAC26C);
            p.word(v0, (g.reg(v0) & 65535) < 16);
            if (!g.reg(v0))
            {
                p.word(a0, p.value(88));
                const auto scaled = 95u * g.reg(a0);
                p.product(0x51EB851F, int32_t(scaled));
                p.word(v1, scaled >> 31);
                p.word(v0, (int32_t(g.ctx()->hi) >> 5) + g.reg(v1));
                p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s0)));
                if (g.reg(at)) p.copy(s0, v0);
            }
            p.copy(a0, s4);
            PES6_CALL(0xA09950, 0xAAC2C8);
            return g.continueInOriginal(0xAAC2D0); // challenge selection
        }

        // 985350. Two sides, each with a designated controller or a list of
        // eight assignments. Adjust the attack/defence level in [0,4]. Mark
        // a consumed press even when its level was already at the limit.
        Result adjustTeamLevel(Guest &g)
        {
            State r{g, 6};
            if (!r.enter()) return Result::Declined;
            const auto finish = [&] { return r.finish(0x9855E4); };
            PES6_CALL(0x2DCA30, 0x98536C);
            if (g.reg64(v0))
            {
                PES6_CALL(0x2DCA50, 0x985394);
                if (!g.reg64(v0)) return finish();
                PES6_BACK(0x98537C);
            }
            r.word(v1, g.read<uint8_t>(0x591DD9));
            if (g.reg(v1)) return finish();

            const auto press = [&](bool shared) {
                const auto pad = g.reg(shared ? s2 : s1);
                const auto level = 0x591EEE + g.reg(s0);
                r.word(a0, pad);
                r.word(a1, 0x2000000);
                if (!g.call(0x99F3A0, shared ? 0x985510 : 0x9853E4)) return false;
                const bool down = g.reg64(v0) != 0;
                if (!down)
                {
                    r.word(a0, pad);
                    r.word(a1, 0x1000000);
                    if (!g.call(0x99F3A0, shared ? 0x985574 : 0x985458)) return false;
                    if (!g.reg64(v0)) return !g.backEdge(shared ? 0x985558 : 0x985440);
                }
                const auto current = g.read<uint8_t>(level);
                if (down)
                {
                    if (current) g.write<uint8_t>(level, current - 1);
                }
                else
                {
                    r.word(a0, current);
                    if (!shared) r.word(a1, level);
                    r.word(v1, current < 4);
                    if (current < 4)
                    {
                        r.word(v1, current + 1);
                        g.write<uint8_t>(level, current + 1);
                        if (g.backEdge(shared ? 0x985598 : 0x985490)) return false;
                    }
                }
                r.word(a0, pad * 4);
                r.word(a1, 1);
                r.word(v1, 0xCB5EE0 + pad * 4);
                g.write<uint32_t>(g.reg(v1), 1);
                return down || !g.backEdge(shared ? 0x985558 : 0x985440);
            };
            r.word(s4, 0x592800);
            r.word(s0, 0);
            for (;;)
            {
                r.copy(a0, s0);
                PES6_CALL(0x2C7C40, 0x9853B8);
                r.word(a0, g.reg(v0) & 255);
                r.word(v1, 4);
                if (g.reg(a0) != 4)
                {
                    r.word(s1, g.read<uint8_t>(g.reg(s4) + 347));
                    r.word(at, g.reg(s1) < 8);
                    if (g.reg(at))
                    {
                        if (!press(false)) return Result::Resumed;
                    }
                    else
                    {
                        r.copy(a0, s0);
                        PES6_CALL(0x2C7D30, 0x9854C0);
                        if (!g.reg64(v0))
                        {
                            r.word(a0, g.reg(s0));
                            r.word(v1, 0x591E00 + g.reg(a0));
                            r.word(s1, g.reg(v1) + 238);
                            r.word(s3, 0x592800);
                            r.word(s5, 0);
                            for (;;)
                            {
                                r.word(s2, g.read<uint8_t>(g.reg(s3)));
                                r.word(at, g.reg(s2) < 8);
                                if (g.reg(at))
                                {
                                    r.word(v1, g.read<uint8_t>(g.reg(s3) + 1));
                                    if (g.reg(v1) == g.reg(s0) && !press(true)) return Result::Resumed;
                                }
                                r.word(s5, g.reg(s5) + 1);
                                r.word(v1, g.reg(s5) < 8);
                                r.word(s3, g.reg(s3) + 40);
                                if (!g.reg(v1)) break;
                                PES6_BACK(0x9854F0);
                            }
                        }
                        PES6_BACK(0x985440);
                    }
                }
                r.word(s0, g.reg(s0) + 1);
                r.word(v1, g.reg(s0) < 2);
                r.word(s4, g.reg(s4) + 1);
                if (!g.reg(v1)) return finish();
                PES6_BACK(0x9853B8);
            }
        }

        // C93860. Refresh only changed status bytes. Each set bit takes
        // the next icon on the panel, then all unused icons are hidden.
        Result teamIndicators(Guest &g)
        {
            State r{g, 9, 0, 16};
            if (!r.enter()) return Result::Declined;
            const auto finish = [&] { return r.finish(0xC93C60); };
            r.copy(s2, a1);
            r.copy(s1, a0);
            r.word(a0, 0);
            PES6_CALL(0x17A670, 0xC93894);
            r.word(v1, 12);
            if (g.reg64(v0) == 12) return finish();
            r.word(v1, g.read<uint8_t>(0xCCD074) & 1);
            if (!g.reg(v1)) return finish();
            const auto side = g.reg(s2) & 255, panel = g.reg(s1) & 255;
            r.word(s0, side);
            r.word(v0, 0x591EF2 + side);
            r.word(s3, g.read<uint8_t>(g.reg(v0)));
            PES6_CALL(0xC8B210, 0xC938CC);
            if (g.reg64(v0)) r.word(s3, 0);
            else
            {
                r.word(a0, panel);
                PES6_CALL(0xC72100, 0xC938DC);
                if (!g.reg64(v0)) r.word(s3, 0);
            }
            r.word(s2, side);
            const auto mode = g.read<uint8_t>(0x591F2C);
            if (side) r.word(at, mode < 2);
            if ((side ? mode < 2 : mode == 0 || mode == 2) &&
                g.read<uint8_t>(0x59295B + (side != 0)) == 255) r.word(s3, 0);

            const auto cache = 0xCCD908 + side * 4;
            r.word(v1, 0xCCD908);
            r.word(a1, cache);
            r.word(a0, g.read<uint32_t>(cache));
            if (int32_t(g.reg(a0)) >= 0)
            {
                r.word(v1, g.reg(s3));
                if (g.reg(v1) == g.reg(a0)) return finish();
            }
            r.word(s6, g.reg(s3));
            r.word(v0, panel);
            g.write(cache, g.reg(s6));
            r.word(s0, panel * 4);
            r.word(a0, side);
            PES6_CALL(0x2C7D30, 0xC93998);
            r.word(a1, 2);
            if (!g.reg64(v0))
            {
                r.word(a0, side);
                PES6_CALL(0x2C7BF0, 0xC939B0);
                r.word(a1, g.reg(v0) & 255);
            }
            const auto layout = g.reg(a1);
            r.word(a2, layout * 32);
            r.word(s4, 0);
            r.word(s3, 0);
            r.word(s2, 0xCA8B60 + panel * 32);
            r.word(v1, 0xCA8BA0);
            r.word(a0, layout * 8);
            r.word(s7, g.reg(v1) + g.reg(a0));
            r.word(a1, 0xCA8AE0);
            r.word(s1, g.reg(a1) + g.reg(a2));
            r.word(fp, g.reg(s7) + 4);
            const auto list = [&] { return g.read<uint32_t>(g.reg(gp) - 19132); };
            const auto icons = [&] { return g.read<uint32_t>(list()); };
            const auto enabled = [&] { return (g.read<uint16_t>(0x591DEE) >> 5) & 1; };
            const auto maskWord = [&](unsigned field, unsigned offset) {
                return g.read<uint32_t>(list() + field) + offset;
            };
            for (;;)
            {
                r.word(v1, g.reg(s6) & (1u << g.reg(s4)));
                if (g.reg(v1))
                {
                    const auto index = g.reg(s0) + g.reg(s3);
                    auto &f = g.ctx()->f;
                    f[0] = g.read<float>(g.reg(s2));
                    f[1] = g.read<float>(g.reg(s2) + 4);
                    f[2] = g.read<float>(g.reg(s7));
                    f[3] = g.read<float>(g.reg(fp));
                    if (list())
                    {
                        r.word(v0, icons());
                        r.word(v1, index);
                        r.word(s5, g.reg(v0) + index);
                        for (int i = 0; i != 4; ++i) g.write(g.sp() + 160 + i * 4, f[i]);
                        r.copy(a0, s5);
                        r.copy(a1, s1);
                        PES6_CALL(0xC894D0, 0xC93A48);
                        r.copy(a0, s5);
                        r.word(a1, g.sp() + 160);
                        PES6_CALL(0xC89590, 0xC93A54);
                    }
                    r.word(v1, list());
                    if (g.reg(v1))
                    {
                        const auto offset = (index >> 5) * 4, bit = 1u << (index & 31);
                        const auto addr = maskWord(20, offset);
                        g.write(addr, g.read<uint32_t>(addr) | bit);
                        r.word(t1, list());
                        r.word(t0, offset);
                        r.word(a3, 1);
                        r.word(a2, bit);
                        r.word(v1, icons());
                        const auto visible = (g.read<uint32_t>(maskWord(12, offset)) &
                                              g.read<uint32_t>(maskWord(20, offset)) & bit) != 0;
                        r.word(a0, g.reg(v1) + index);
                        r.word(v0, enabled() & visible);
                        r.copy(a1, v0);
                        PES6_CALL(0xC897C0, 0xC93B20);
                    }
                    r.word(s2, g.reg(s2) + 8);
                    r.word(s3, g.reg(s3) + 1);
                }
                r.word(s4, g.reg(s4) + 1);
                r.word(v1, g.reg(s4) < 4);
                r.word(s1, g.reg(s1) + 8);
                if (!g.reg(v1)) break;
                PES6_BACK(0xC939FC);
            }

            r.word(at, g.reg(s3) < 4);
            if (!g.reg(at)) return finish();
            r.word(v1, list());
            for (;;)
            {
                if (g.reg(v1))
                {
                    const auto index = g.reg(s0) + g.reg(s3);
                    const auto offset = (index >> 5) * 4, bit = 1u << (index & 31);
                    const auto addr = maskWord(20, offset);
                    g.write(addr, g.read<uint32_t>(addr) & ~bit);
                    r.word(t1, list());
                    r.word(a3, index);
                    r.word(a2, offset);
                    r.word(t0, icons());
                    r.word(v1, enabled());
                    r.word(v0, 0);
                    r.word(a0, g.reg(t0) + index);
                    r.word(a1, 0);
                    PES6_CALL(0xC897C0, 0xC93C20);
                }
                r.word(s3, g.reg(s3) + 1);
                r.word(v1, g.reg(s3) < 4);
                if (!g.reg(v1)) return finish();
                r.word(v1, list());
                PES6_BACK(0xC93B50);
            }
        }

        // 98ED90. Update the team phase byte (+525) of all 22 active
        // players. During a loose ball use the role's own reference point
        // or that of its opposite number before falling back to the owner.
        Result updateTeamPhases(Guest &g)
        {
            Contest p{{g, 3, 0, 32}};
            if (!p.enter()) return Result::Declined;
            const auto absWord = [](uint32_t x) { return int32_t(x) > 0 ? x : 0u - x; };
            const auto coord = [&](int reg, int offset) {
                p.truncate(reg, 0, g.read<float>(g.sp() + offset));
                return absWord(g.reg(reg));
            };
            const auto below = [&](uint32_t n, uint32_t limit) {
                p.f[1] = ps2::fromInt(int32_t(n));
                p.f[0] = std::bit_cast<float>(limit);
                p.word(v1, limit);
                return p.condition(FPU_C_OLT_S(p.f[1], p.f[0]));
            };
            const auto phase = [&] {
                const auto x = coord(a0, 92);
                p.word(at, int32_t(x) < 2305);
                if (g.reg(at)) return 1;
                if (!below(coord(v1, 88), 0x45894000) && !below(x, 0x45F0C800)) return 4;
                p.word(at, int32_t(x) < 5746);
                if (g.reg(at)) return 2;
                p.word(a0, x);
                p.f[1] = ps2::fromInt(int32_t(x));
                p.f[0] = std::bit_cast<float>(0x46006400);
                return p.condition(FPU_C_OLE_S(p.f[1], p.f[0])) ? 3 : 5;
            };
            const auto update = [&]() -> Result {
                p.word(v1, g.read<uint8_t>(p.info() + 44));
                if (!g.reg(v1)) return Result::Done;
                p.word(v0, p.owner());
                bool useOwner = g.reg(v0) != 0;
                if (!useOwner)
                {
                    p.word(a0, p.id());
                    if (p.id()) p.word(at, p.id() < 23);
                    useOwner = !p.id() || p.id() >= 23;
                }
                if (!useOwner)
                {
                    const auto role = p.byte(477);
                    p.word(v1, role);
                    p.word(v0, role < 36);
                    if (role >= 36) p.word(at, role < 55);
                    if (role >= 36 && role < 55) p.copy(s2, s1);
                    else
                    {
                        p.word(v0, role < 8);
                        if (role >= 8) p.word(at, role < 36);
                        if (role >= 8 && role < 36)
                        {
                            PES6_CALL(0xAFBA70, 0x98EE24);
                            p.word(v1, g.reg(v0) & 255);
                            p.word(v0, 255);
                            if (g.reg(v1) != 255)
                            {
                                p.word(a0, p.id());
                                PES6_CALL(0xAFBA70, 0x98EE3C);
                                p.word(v1, g.reg(v0) & 255);
                                g.ctx()->lo = g.reg(v1) / 23;
                                g.ctx()->hi = g.reg(v1) % 23;
                                p.word(a0, g.ctx()->hi);
                            }
                            else p.word(a0, 1);
                            p.word(v0, game::kMatchPlayers);
                            p.word(v1, game::kMatchPlayerSize * g.reg(a0));
                            p.word(s2, g.reg(v0) + g.reg(v1));
                        }
                        else
                        {
                            p.word(a0, 1);
                            PES6_CALL(0x98EC40, 0x98EFBC);
                            p.copy(s2, v0);
                            PES6_BACK(0x98EE6C);
                        }
                    }
                }
                else
                {
                    p.word(a0, 1);
                    PES6_CALL(0x98EC40, 0x98EFAC);
                    p.copy(s2, v0);
                    PES6_BACK(0x98EE6C);
                }
                p.copy(a0, s2);
                p.word(a1, g.sp() + 92);
                p.word(a2, g.sp() + 88);
                PES6_CALL(0x98EAD0, 0x98EE74);
                p.word(v1, coord(v1, 92));
                p.word(at, int32_t(g.reg(v1)) < 2304);
                if (!g.reg(at))
                {
                    p.copy(a0, s2);
                    p.word(a1, g.sp() + 84);
                    p.word(a2, g.sp() + 80);
                    PES6_CALL(0x98EAD0, 0x98EFD0);
                    PES6_CALL(0xB79380, 0x98EFD8);
                    if (g.reg64(v0))
                    {
                        p.word(v0, 0x590000);
                        p.word(a0, g.sp() + 76);
                        p.word(a1, g.sp() + 72);
                        p.word(a2, g.read<uint8_t>(0x591E4D));
                        PES6_CALL(0xB798F0, 0x98F064);
                        p.word(a0, g.read<uint8_t>(g.reg(s2) + 19));
                        PES6_BACK(0x98EFF8);
                    }
                    else
                    {
                        p.word(v1, p.ball());
                        p.f[0] = g.read<float>(p.ball() + 16);
                        g.write(g.sp() + 76, p.f[0]);
                        p.word(a0, g.read<uint8_t>(g.reg(s2) + 19));
                    }
                    // Phase zero applies in the attacking half, measured
                    // at the midpoint between the two longitudinal samples.
                    const auto side = g.reg(a0);
                    bool attack = false;
                    if (side <= 1)
                    {
                        p.f[3] = g.read<float>(g.sp() + 84);
                        p.f[2] = ps2::add(p.f[3], g.read<float>(g.sp() + 76));
                        p.f[1] = FPU_DIV_S(p.f[2], 2.f);
                        p.f[0] = 0;
                        if (!side)
                        {
                            attack = !p.condition(FPU_C_OLE_S(p.f[1], 0.f));
                            p.word(v1, attack ? 0x40000000 : 1);
                            PES6_BACK(attack ? 0x98F03C : 0x98F004);
                        }
                        else attack = p.condition(FPU_C_OLT_S(p.f[1], 0.f));
                    }
                    p.word(v1, attack);
                    if (attack)
                    {
                        p.word(v1, 0);
                        PES6_BACK(0x98EF90);
                        g.write<uint8_t>(p.player + 525, 0);
                        return Result::Done;
                    }
                    PES6_BACK(0x98EEA0);
                }
                p.word(v1, phase());
                g.write<uint8_t>(p.player + 525, g.reg(v1));
                return Result::Done;
            };
            p.word(s1, game::kMatchPlayers + game::kMatchPlayerSize);
            p.word(s0, 0);
            for (;;)
            {
                p.player = g.reg(s1);
                if (update() != Result::Done) return Result::Resumed;
                p.word(s0, g.reg(s0) + 1);
                p.word(v1, g.reg(s0) < 22);
                p.word(s1, g.reg(s1) + game::kMatchPlayerSize);
                if (!g.reg(v1)) return p.finish(0x98F0B4);
                PES6_BACK(0x98EDB0);
            }
        }

        // C72620. Refresh the player panel. The team level and the 132-unit
        // stamina bar each have their own cache, rectangle and icon per side.
        Result playerPanel(Guest &g)
        {
            Contest p{{g, 4, 0, 64}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0xC72930); };
            const auto side = [&] { return g.read<uint32_t>(g.reg(gp) - 19280); };
            const auto base = g.sp();
            const auto icon = [&](uint32_t slot, uint32_t ids) {
                for (int i = 0; i != 2; ++i)
                {
                    p.f[1 - i] = g.read<float>(ids + 4 * i);
                    g.write(base + slot + 4 * i, p.f[1 - i]);
                }
                return 0xCCCE4C + 4 * g.read<uint32_t>(base + slot + 4 * side());
            };
            PES6_CALL(0xC73390, 0xC72634);
            PES6_CALL(0xC72D00, 0xC7263C);
            p.word(a0, 0);
            PES6_CALL(0xC72940, 0xC72644);
            p.word(a3, side());
            p.word(a0, 4 * side());
            p.word(a1, 80 * side());
            p.word(a2, 0x591EEE + (side() ^ g.read<uint8_t>(0x591DCC)));
            p.word(v1, 0xCCBD6C + g.reg(a1));
            p.word(s1, g.read<uint8_t>(g.reg(a2)));
            p.word(v0, g.read<uint32_t>(g.reg(v1)));
            if (g.reg(s1) != g.reg(v0))
            {
                g.write(g.reg(v1), g.reg(s1));
                p.word(a2, g.reg(a0) + base);
                p.word(s0, g.reg(s1) * 8);
                p.word(v1, 0xCCBD30 + g.reg(a1));
                p.word(s2, g.read<uint32_t>(g.reg(v1)));
                p.word(a1, 0xCA8660 + g.reg(s0));
                p.word(v0, icon(136, 0xCA8700));
                p.word(s3, g.read<uint32_t>(g.reg(v0)));
                p.copy(a0, s3);
                PES6_CALL(0x1EE630, 0xC726E8);
                p.word(v0, g.reg(s1) + 5);
                p.copy(a0, s2);
                p.word(a1, base + 96);
                p.copy(a2, v0);
                p.word(a3, 2);
                PES6_CALL(0x1F6FC0, 0xC72700);
                p.copy(a0, s3);
                p.word(a1, base + 96);
                p.word(v1, g.read<int16_t>(0xCA8664 + g.reg(s0)));
                p.word(v0, g.read<int16_t>(0xCA8666 + g.reg(s0)));
                g.write(base + 104, ps2::fromInt(int32_t(g.reg(v1))));
                p.f[0] = ps2::fromInt(int32_t(g.reg(v0)));
                g.write(base + 108, p.f[0]);
                PES6_CALL(0x1EF370, 0xC72748);
            }

            PES6_CALL(0xC76ED0, 0xC72750);
            p.word(t1, ps2::truncToInt(ps2::mul(132.f, p.f[0])));
            p.f[1] = 0.2f;
            p.word(t0, p.condition(FPU_C_OLE_S(p.f[0], p.f[1])));
            p.word(a3, side() * 4);
            p.word(a1, side() * 80);
            p.word(a0, 0xCCBD74 + g.reg(a1));
            p.word(v1, g.read<uint32_t>(g.reg(a0)));
            if (g.reg(t1) == g.reg(v1)) return finish();
            p.word(a2, 1);
            for (auto flag : {0xCCBD57, 0xCCBD58})
            {
                p.word(v1, g.read<int8_t>(flag + g.reg(a1)));
                if (g.reg(v1) != 1) return finish();
            }
            g.write(g.reg(a0), g.reg(t1));
            p.word(a1, 0xCCBD7C + g.reg(a1));
            p.word(v1, icon(128, 0xCA8708));
            p.word(s0, g.read<uint32_t>(g.reg(v1)));
            g.write<uint8_t>(g.reg(a1), g.reg(t0));
            const auto rect = g.reg(t0) ? 0xCA86B8 : 0xCA86B0;
            for (int i = 0; i < 8; i += 2)
                g.write(base + 120 + i, g.read<int16_t>(rect + i));
            p.word(v1, g.read<int16_t>(rect + 4));
            p.word(v0, g.read<int16_t>(rect + 6));
            p.copy(a0, s0);
            p.word(a1, base + 120);
            PES6_CALL(0x1EE630, 0xC728A8);
            p.word(v1, 80 * side());
            p.word(v0, 0xCCBD30 + g.reg(v1));
            p.word(a0, g.read<uint32_t>(g.reg(v0)));
            p.word(a1, base + 80);
            p.word(a2, 0);
            p.word(a3, 2);
            PES6_CALL(0x1F6FC0, 0xC728D8);
            p.word(a2, side());
            p.word(v1, 0xCCBD74);
            p.word(v0, g.reg(v1) + 80 * g.reg(a2));
            p.copy(a0, s0);
            p.word(a1, base + 80);
            g.write(base + 92, 2.f);
            p.f[0] = ps2::fromInt(g.read<int32_t>(g.reg(v0)));
            g.write(base + 88, p.f[0]);
            PES6_CALL(0x1EF370, 0xC72914);
            return finish();
        }

        // 9F9150. Gather the receiver's squad attributes once per attempt.
        // Bit 1 of +568 is a latch, including attempts vetoed by the clip.
        Result receiveAttempt(Guest &g)
        {
            Contest p{{g, 9, 32, 896, 1, 16}};
            if (!p.enter()) return Result::Declined;
            const auto reject = [&] { p.word(v0, 0); return p.finish(0xA00890); };
            const auto save = [&](uint32_t at, uint32_t value) {
                p.word(v0, value);
                g.write128(g.sp() + at, g.reg128(v0));
            };
            p.copy(s4, a0);
            p.word(a2, 0x592980);
            p.word(a3, p.team());
            p.word(v1, 0x592980 + 26880 * p.team());
            p.word(v0, g.read<uint8_t>(g.reg(v1) + 840 * p.squadSlot() + 114));
            p.word(a0, g.reg(v0) & 127);
            p.word(a1, 40);
            PES6_CALL(0x288670, 0x9F91CC);
            g.write128(g.sp() + 544, g.reg128(v0));
            const auto row = 0x592980 + 26880 * p.team() + 840 * p.squadSlot();
            p.word(a0, p.decisionFlags());
            p.word(v1, g.reg(a0) & 2);
            p.word(a3, g.read<uint8_t>(row + 113));
            p.word(a2, g.read<uint8_t>(row + 104));
            p.word(a1, g.read<uint8_t>(row + 132));
            save(528, g.read<uint8_t>(row + 158) & 127);
            save(512, g.reg(a3) & 127);
            save(496, g.reg(a2) & 1);
            save(480, 1 + ((g.reg(a1) >> 3) & 7));
            if (g.reg(v1)) return reject();
            g.write<uint32_t>(p.player + 568, g.reg(a0) | 2);
            p.word(v1, g.read<uint16_t>(p.info() + 48));
            g.write<uint32_t>(g.sp() + 912, 0);
            if (g.reg(v1) == 478 || g.reg(v1) == 111) return reject();
            p.word(v0, 111);
            p.copy(a0, s4);
            PES6_CALL(0xA07850, 0x9F92A0);
            return g.continueInOriginal(0x9F92A8); // opponent and contact search
        }

        // AA5D60. Continue a pending turn, then compare the two requested
        // headings with each other and the actor. Handle fast approaches
        // here and delegate the specialised footwork states.
        Result positioningSteps(Guest &g)
        {
            Contest p{{g, 5}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0xAA6968); };
            p.copy(s2, a0);
            p.copy(s1, a1);
            p.copy(s0, a2);
            p.word(v0, p.byte(65));
            if (g.reg(v0))
            {
                p.word(a2, 256);
                PES6_CALL(0xAFF630, 0xAA5D90);
                if (g.reg64(v0)) return finish();
            }
            p.copy(a0, s1);
            p.copy(a1, s0);
            PES6_CALL(0x9B30B0, 0xAA5DA4);
            p.word(a0, p.heading());
            p.word(s4, g.reg(v0) & 65535);
            p.copy(a1, s1);
            PES6_CALL(0x9B3070, 0xAA5DB4);
            p.word(a0, p.heading());
            p.word(s3, g.reg(v0) & 65535);
            p.copy(a1, s0);
            PES6_CALL(0x9B3070, 0xAA5DC4);
            const auto state = p.angle(60);
            if (state == 24)
            {
                p.word(v1, state);
                p.word(v0, 24);
                p.copy(a0, s2);
                p.word(a1, 0);
                PES6_CALL(0x979270, 0xAA621C);
                if (!g.reg64(v0)) return finish();
                return g.continueInOriginal(0xAA6224);
            }
            if (state == 23 || state == 134 || state == 133 || state == 22 || state == 131 ||
                state == 132 || state == 147 || state == 129 || state == 130 || state == 128 ||
                int32_t(p.speed()) <= int32_t(6400 - 12 * p.byte(92)))
                return g.continueInOriginal(0xAA5DCC);
            p.word(v1, 12 * p.byte(92));
            p.word(at, 1);
            p.word(v0, 5376);
            p.copy(a2, s0);
            p.word(a3, 5376 - g.reg(v1));
            p.copy(a0, s2);
            p.word(a1, p.moveDir());
            p.word(t0, 2048);
            PES6_CALL(0xAFAF60, 0xAA6588);
            PES6_BACK(0xAA645C);
            return finish();
        }

        // A663B0. Preserve the two player evaluations and estimate the
        // 16-tick contact distance from the ball prediction arrays.
        Result predictPassContact(Guest &g)
        {
            Contest p{{g, 9, 32, 432, 3, 16}};
            if (!p.enter()) return Result::Declined;
            p.copy(s4, a0);
            p.word(v0, g.read<int16_t>(p.player + 20));
            p.f[22] = p.f[12];
            g.write128(g.sp() + 400, g.reg128(v0));
            p.word(v0, p.ballBearing());
            g.write<uint16_t>(g.sp() + 560, g.reg(v0));
            PES6_CALL(0xAA3540, 0xA663FC);
            g.write128(g.sp() + 384, g.reg128(v0));
            p.copy(a0, s4);
            PES6_CALL(0xA9B980, 0xA66408);
            g.write128(g.sp() + 368, g.reg128(v0));
            p.word(a0, p.ball());
            p.truncate(v0, 0, g.read<float>(p.ball() + 48));
            const auto z = g.reg(v0);
            p.word(v1, 1 + (int32_t(z) > 0 ? z : 0u - z));
            const int64_t n = int32_t(g.read<uint32_t>(p.ball() + 80) << 8);
            const int64_t divisor = int32_t(g.reg(v1));
            g.ctx()->lo = int32_t(n / divisor);
            g.ctx()->hi = int32_t(n % divisor);
            p.word(v0, g.ctx()->lo);
            g.write128(g.sp() + 352, g.reg128(v0));
            p.f[12] = p.f[22];
            p.word(a0, 16);
            PES6_CALL(0x9F4DC0, 0xA6644C);
            p.copy(s0, v0);
            p.word(v1, g.reg(s0) * 4);
            p.word(v0, p.ball() + g.reg(v1));
            p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
            p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
            p.copy(a0, s4);
            PES6_CALL(0x9B33A0, 0xA6647C);
            return g.continueInOriginal(0xA66484); // compare with the current chaser
        }

        // 907230. Find each side's three deepest players and the outfield
        // width. Then split that width in thirds and take the longitudinal
        // limits of each strip. The comparisons reverse at the other end.
        Result updateFormationLines(Guest &g)
        {
            Contest p{{g, 5, 32, 0, 7}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            const auto less = [&](float x, float y) { return p.condition(FPU_C_OLT_S(x, y)); };
            const auto le = [&](float x, float y) { return p.condition(FPU_C_OLE_S(x, y)); };
            const float limit = std::bit_cast<float>(0x46526400u);
            p.word(s4, 255);
            p.word(s3, 255);
            p.word(s2, 255);
            f[26] = limit;
            for (int end = 0; end < 2; ++end)
            {
                const auto team = game::kMatchPlayers + (1 + end * 11) * game::kMatchPlayerSize;
                const auto table = 0x591E00 + 4 * end;
                const auto store = [&](int off, float value) { g.write(table + off, value); };
                const auto load = [&](int off) { return g.read<float>(table + off); };
                const auto deeper = [&](float value, float prior) {
                    return end ? less(prior, value) : less(value, prior);
                };
                p.word(v0, end ? 0xC6526400 : 0x46526400);
                p.word(v1, end ? 0x46520000 : 0xC6526400);
                p.word(s0, team);
                p.word(s1, 0);
                f[20] = f[21] = 0;
                f[24] = f[22] = end ? -limit : limit;
                f[25] = end ? limit : -limit;
                // The second scan reuses the saved ids and third coordinate.
                for (;;)
                {
                    p.copy(a0, s0);
                    p.word(a1, 2);
                    p.word(a2, 0);
                    PES6_CALL(0x9143D0, end ? 0x907578 : 0x9072B4);
                    p.copy(a0, s0);
                    PES6_CALL(0xBDB8B0, end ? 0x907580 : 0x9072BC);
                    if (g.reg64(v0))
                    {
                        const auto id = g.read<uint8_t>(g.reg(s0));
                        f[0] = g.read<float>(g.reg(s0) + 224);
                        if (deeper(f[0], f[22]))
                        {
                            p.copy(s2, s3);
                            p.copy(s3, s4);
                            p.word(s4, id);
                            f[26] = f[24];
                            f[24] = f[22];
                            f[22] = f[0];
                        }
                        else if (deeper(f[0], f[24]))
                        {
                            p.copy(s2, s3);
                            p.word(s3, id);
                            f[26] = f[24];
                            f[24] = f[0];
                        }
                        else if (deeper(f[0], f[26]))
                        {
                            p.word(s2, id);
                            f[26] = f[0];
                        }
                        if (g.reg(s1))
                        {
                            if (deeper(f[25], f[0])) f[25] = f[0];
                            f[0] = g.read<float>(g.reg(s0) + 232);
                            if (end)
                            {
                                if (less(f[21], f[0])) f[21] = f[0];
                                if (!le(f[20], f[0])) f[20] = f[0];
                            }
                            else
                            {
                                if (!le(f[0], f[20])) f[20] = f[0];
                                if (less(f[0], f[21])) f[21] = f[0];
                            }
                        }
                    }
                    p.word(s1, g.reg(s1) + 1);
                    p.word(v0, g.reg(s1) < 11);
                    p.word(s0, g.reg(s0) + game::kMatchPlayerSize);
                    if (!g.reg(v0)) break;
                    PES6_BACK(end ? 0x907570 : 0x9072AC);
                }
                if (!end)
                {
                    f[0] = limit;
                    if (!less(f[24], f[0])) f[24] = f[22];
                }
                else
                {
                    p.word(v0, g.read<uint8_t>(0x591C09));
                    p.word(v1, 5);
                    if (g.reg(v0) == 5)
                    {
                        PES6_CALL(0xB29640, 0x907818);
                        if (!g.reg64(v0))
                        {
                            p.word(v0, 0x590000);
                            p.word(v1, 0x44800000);
                            f[0] = g.read<float>(0x591E80);
                            f[1] = 1024.f;
                            f[24] = ps2::add(f[1], f[0]);
                        }
                        PES6_BACK(0x90765C);
                    }
                    else if (le(f[24], -limit)) f[24] = f[22];
                    if (le(f[24], -limit)) f[24] = ps2::add(1024.f, g.read<float>(0x591E80));
                    if (le(limit, f[25])) f[25] = ps2::add(1024.f, g.read<float>(0x591E90));
                }
                store(0x80, f[25]);
                store(0x90, f[24]);
                store(0xE0, f[26]);
                store(0x98, f[21]);
                store(0xA0, f[20]);
                g.write<uint8_t>(0x591EE8 + end, g.reg(s3));
                g.write<uint8_t>(0x591EEC + end, g.reg(s2));
                f[1] = ps2::add(f[25], f[24]);
                f[0] = ps2::mul(0.5f, f[1]);
                store(0x88, f[0]);
                f[23] = f[22] = f[24];
                f[21] = f[20] = f[25];
                p.word(v0, 0x590000);
                p.word(v1, 0x590000);
                p.word(s0, 1);
                p.word(s1, team + game::kMatchPlayerSize);
                for (;;)
                {
                    p.copy(a0, s1);
                    PES6_CALL(0xBDB8B0, end ? 0x907750 : 0x90740C);
                    if (g.reg64(v0))
                    {
                        p.word(v1, end ? 0x590000 : 0x40400000);
                        p.word(end ? a0 : v0, end ? 0x40400000 : 0x590000);
                        f[4] = load(0x98);
                        f[2] = load(0xA0);
                        f[3] = g.read<float>(g.reg(s1) + 232);
                        f[1] = 3.f;
                        f[0] = ps2::sub(f[4], FPU_DIV_S(ps2::sub(f[4], f[2]), f[1]));
                        int band = 24;
                        if (end ? le(f[3], f[0]) : !less(f[3], f[0]))
                        {
                            f[0] = ps2::sub(f[2], FPU_DIV_S(ps2::sub(f[2], f[4]), f[1]));
                            band = (end ? less(f[3], f[0]) : !le(f[3], f[0])) ? 22 : 23;
                        }
                        const int opposite = band == 24 ? 25 : band - 2;
                        f[0] = g.read<float>(g.reg(s1) + 224);
                        if (end ? less(f[0], f[band]) : !le(f[0], f[band])) f[band] = f[0];
                        if (end ? !le(f[0], f[opposite]) : less(f[0], f[opposite])) f[opposite] = f[0];
                    }
                    p.word(s0, g.reg(s0) + 1);
                    p.word(end ? v1 : v0, g.reg(s0) < 11);
                    p.word(s1, g.reg(s1) + game::kMatchPlayerSize);
                    if (g.reg(s0) == 11) break;
                    PES6_BACK(end ? 0x907750 : 0x90740C);
                }
                store(0xA8, f[24]);
                store(0xB8, f[23]);
                store(0xB0, f[22]);
                store(0xD0, f[21]);
                store(0xC0, f[25]);
                store(0xC8, f[20]);
            }
            p.word(s0, 0);
            p.word(s1, 0x591E00);
            for (;;)
            {
                const auto id = g.read<uint8_t>(g.reg(s1) + 0xE8);
                p.word(a0, p.record(id));
                p.word(a1, g.read<uint8_t>(g.reg(a0) + 18));
                p.word(a2, 1);
                p.word(v1, g.read<uint8_t>(0x591E67 + g.reg(a1)));
                if (g.reg(v1) == 1)
                {
                    p.word(a1, 2);
                    PES6_CALL(0x9143D0, 0x907918);
                    p.word(s0, g.reg(s0) + 1);
                    PES6_BACK(0x907904);
                }
                else p.word(s0, g.reg(s0) + 1);
                p.word(v1, g.reg(s0) < 2);
                p.word(s1, g.reg(s1) + 1);
                if (!g.reg(v1)) return p.finish(0x907958);
                PES6_BACK(0x9078AC);
            }
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addMatchChoiceRewrites()
    {
        const auto install = [](const char *name, const char *group, uint32_t pc,
                                RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, group, pc, fn, false, 400000, 50000, 8192, returns, {}};
            r.image = pc >= 0x930000 ? "game" : pc >= 0x8F6000 ? "training_free" : nullptr;
            r.wholeRam = true;
            add(r);
        };
        install("Pes6Player_GetMotionFacing", "motionfacing", 0xA09690, motionFacing, 1u << v0);
        install("Pes6Player_TestTurnMotionAlignment", "motionfacing", 0xA0B8A0, turnAlignment, 1u << v0);
        install("Pes6Anim_ApplyActorOffsetsTask", "poseoffsets", 0x27AAB0, actorOffsets);
        install("Pes6Player_GetLookTargetPosition", "looktarget", 0x279770, lookTarget);
        install("Pes6Anim_GetMotionProgress", "clipprogress", 0x207920, motionProgress, 1u << v0);
        install("Pes6Player_SteerRunningTurn", "runsteer", 0xAB4A60, steerRunningTurn, 1u << v0);
        install("Pes6Ai_FindNearestPairToPoint", "projectedpair", 0x987210, nearestProjectedPair);
        install("Pes6Ai_SelectBallChaserPair", "chaserchoice", 0x987EB0, chooseChaserPair);
        install("Pes6Anim_ComputeMotionPoint", "motionpoint", 0x207EE0, motionPoint);
        install("Pes6Player_StartPassMotion", "passchoice", 0xA8C2B0, startPassMotion, 1u << v0);
        install("Pes6Replay_UpdateHighlightSequence", "highlighttick", 0xBCBFA0, highlightTick);
        install("Pes6Player_CheckPendingAction", "actionexpiry", 0xA01560, checkPendingAction, 1u << v0);
        install("Pes6Player_TryContestedApproach", "contestgate", 0xAAC150, contestedApproach, 1u << v0);
        install("Pes6Input_AdjustTeamAttackLevel", "teamlevel", 0x985350, adjustTeamLevel);
        install("Pes6Hud_UpdateTeamIndicatorIcons", "teamicons", 0xC93860, teamIndicators);
        install("Pes6Ai_UpdateTeamPhases", "teamphases", 0x98ED90, updateTeamPhases);
        install("Pes6Hud_UpdatePlayerPanel", "playerpanel", 0xC72620, playerPanel);
        install("Pes6Player_TryReceiveAction", "receivelatch", 0x9F9150, receiveAttempt, 1u << v0);
        install("Pes6Player_UpdatePositioningSteps", "positionsteps", 0xAA5D60, positioningSteps);
        install("Pes6Player_PredictPassContact", "passcontact", 0xA663B0, predictPassContact, 1u << v0);
        install("Pes6Ai_UpdateFormationLines", "teamlines", 0x907230, updateFormationLines);
    }

    Result continueLocomotionClip(Guest &, uint32_t);

    Result continueMatchChoice(Guest &g, uint32_t label)
    {
        switch (label)
        {
        case 0xA9A29C: case 0xA9A664: case 0xA9A6AC: case 0xA9A6DC:
        case 0xA9B028: case 0xA9AED8: case 0xA9AC24:
            return finishLocomotion(g, label);
        case 0xA9A420: case 0xA9A5C8: case 0xA9A784: case 0xA9A7D0: case 0xA9A8A4:
            return continueLocomotionClip(g, label);
        default: return Result::Declined;
        }
    }
}
