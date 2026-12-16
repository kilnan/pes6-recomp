// Corrections for the match and player predicates left parked after the first sweep.
// Reuse w17's frame, register helpers and tetrahedron calculation.
#include "game_w17.cpp"

namespace pes6::rewrite
{
    namespace
    {
        using game::MatchPlayer;

        bool stopOnBackEdge(Guest &g, uint32_t site, uint32_t resumePc)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(resumePc);
        }

        bool dispatch(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // The attacking zone uses the active side, longitudinal bands, and
        // the central strip when the ball is beyond the last band.
        Result attackingZone(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const auto state = g.read<uint32_t>(r.u32(gp) - 31080);
            if (!Guest::isPlainRam(state + 8, 1)) return Result::Declined;
            const auto mode = g.read<uint8_t>(state + 8);
            const auto finish = [&](int zone) {
                r.s32(v0, zone);
                return returnFrom(g, 0x992EDC);
            };
            if (!mode)
            {
                r.u64(v1, 0);
                return finish(0);
            }

            const auto side = uint8_t(r(a0));
            const auto row = mode == 255 ? 1 : mode % 23;
            const auto offset = 576 * row;
            if (mode != 255) divide32(c, mode, 23);
            r.u64(a0, side);
            r.s32(v1, offset);
            if (g.read<uint8_t>(0x58E5C3 + offset) != side) return finish(0);

            const auto x = ps2::mul(c->f[12], side ? -1.0f : 1.0f);
            c->f[1] = x;
            c->f[0] = 9241.0f;
            if (!r.compare(FPU_C_LE_S(x, c->f[0])))
            {
                c->f[2] = FPU_ABS_S(c->f[13]);
                c->f[0] = 5160.0f;
                r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (r.compare(FPU_C_LT_S(c->f[2], c->f[0]))) return finish(2);
                if (stopOnBackEdge(g, 0x992ED0, 0x992E7C)) return Result::Resumed;
            }
            c->f[0] = 7680.0f;
            if (!r.compare(FPU_C_LE_S(x, c->f[0]))) return finish(1);
            c->f[0] = 3840.0f;
            return finish(r.compare(FPU_C_LE_S(x, c->f[0])) ? 0 : 3);
        }

        // The tetrahedron leaf also leaves P.y and P.x in f12 and f14.
        Result tetrahedronWithOrigin(Guest &g)
        {
            const auto origin = g.reg(a0);
            if (!Guest::isPlainRam(origin, 12)) return Result::Declined;
            const auto originX = g.read<float>(origin);
            const auto originY = g.read<float>(origin + 4);
            const auto result = tetrahedronGate(g);
            if (result == Result::Done)
            {
                g.ctx()->f[12] = originY;
                g.ctx()->f[14] = originX;
            }
            return result;
        }

        // An active record passes either the ball holder test or the
        // action-state test. Class 27 also checks ball range and motion.
        Result classifyActiveRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const auto record = r.u32(a0);
            const auto finish = [&](bool result) {
                r.u64(v0, result);
                return returnFrom(g, 0x96767C);
            };
            if (!g.read<uint8_t>(record + offsetof(MatchPlayer, controlState))) return finish(false);

            const auto holder = g.read<uint8_t>(game::kMatchFeetOwner);
            r.u64(a1, holder);
            if (holder)
            {
                const auto playerId = g.read<uint8_t>(record + offsetof(MatchPlayer, id));
                r.u64(v1, playerId);
                return finish(holder == playerId);
            }

            const auto action = g.read<uint8_t>(record + offsetof(MatchPlayer, actionClass));
            if (action != 27)
            {
                r.u64(v1, action);
                return finish(action == 11 || action == 2 || action == 14 || action == 25 || action == 19);
            }
            const auto slot = g.read<uint8_t>(record + 18);
            r.u64(v1, slot);
            if (g.read<uint8_t>(0x591E67 + slot)) return finish(false);
            const bool withinBallRange = g.read<uint32_t>(record + 0x114) < 1536;
            r.u64(at, withinBallRange);
            if (!withinBallRange) return finish(false);

            const auto ball = g.read<uint32_t>(r.u32(gp) - 32252);
            r.s32(v1, ball);
            c->f[0] = -256.0f;
            c->f[1] = g.read<float>(ball + 0x7FC);
            if (!r.compare(FPU_C_LE_S(c->f[1], c->f[0])))
            {
                c->f[1] = FPU_ABS_S(g.read<float>(ball + offsetof(game::Pes6Ball, vy)));
                c->f[0] = std::bit_cast<float>(0x453C0000u); // 3008.0
                if (r.compare(FPU_C_LT_S(c->f[1], c->f[0]))) return finish(true);
            }
            r.u64(v0, 0);
            if (stopOnBackEdge(g, 0x967674, 0x967658)) return Result::Resumed;
            return finish(false);
        }

        // Resolve the referenced player, then use its action flags and pitch
        // position to choose a range test or delegate to the full check.
        Result checkEntryRange(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s0, r(a0));
            if (!dispatch(g, 0xBF6270, 0xB9ECEC)) return Result::Resumed;
            r.u64(a0, r(v0));
            if (!dispatch(g, 0xB2A420, 0xB9ECF4)) return Result::Resumed;

            const auto reference = r.u32(v0);
            const auto entry = g.read<uint32_t>(reference + 4);
            const auto kind = g.read<uint8_t>(entry + 18);
            const auto action = kind == 4 ? g.read<uint8_t>(entry + 12) : 4;
            r.s32(a1, entry);
            r.u64(a0, kind);
            r.s32(v1, action);
            r.s32(a3, 1);
            r.s32(a2, 1024);

            if (kind != 4 || action == 1)
            {
                r.s32(a2, 512);
                r.u64(a3, 0);
                if (stopOnBackEdge(g, 0xB9EDB8, 0xB9ED90)) return Result::Resumed;
            }
            else
            {
                const auto position = g.read<uint32_t>(reference);
                c->f[1] = FPU_ABS_S(g.read<float>(position + 232));
                c->f[0] = 8473.0f;
                bool extended = false;
                if (!r.compare(FPU_C_LE_S(c->f[1], c->f[0])))
                {
                    r.s32(v1, 2);
                    extended = g.read<uint8_t>(0xCBCD8C) <= 2;
                }
                r.u64(v0, extended);
                if (extended)
                {
                    r.s32(a2, 1536);
                    r.u64(a3, 0);
                }
            }

            if (r(a3))
            {
                r.u64(a0, r(s0));
                if (!dispatch(g, 0xB3AE50, 0xB9EDD0)) return Result::Resumed;
                r.u64(v0, r(v0) != 0);
            }
            else
            {
                const auto playerEntry = g.read<uint32_t>(r.u32(s0) + 4);
                const bool close = uint64_t(int64_t(g.read<int32_t>(playerEntry + 56))) < r(a2);
                r.u64(v0, close);
                if (close)
                {
                    r.u64(a0, r(s0));
                    if (!dispatch(g, 0xB89C70, 0xB9EDC0)) return Result::Resumed;
                    if (stopOnBackEdge(g, 0xB9EDC8, 0xB9EDAC)) return Result::Resumed;
                }
                r.u64(v0, 0);
            }
            return frame.restoreAndReturn(0xB9EDE4);
        }

        // Only the two listed kinds consult the per-record flags. All records
        // still admit the two fixed kinds when that flags test is false.
        Result testPairKind(Guest &g)
        {
            Regs r{g.ctx()};
            const auto record = r.u32(a0);
            const auto kind = g.read<uint8_t>(record + 2);
            constexpr uint32_t kinds = 0xCB3410;
            r.u64(a1, kind);
            unsigned index = 0;
            for (; index < 2; ++index)
            {
                if (g.read<uint8_t>(kinds + index) == kind) break;
                if (index == 0)
                {
                    r.s32(a2, 1);
                    r.s32(v1, kinds + 1);
                    r.u64(v0, 1);
                    if (stopOnBackEdge(g, 0xC12888, 0xC12870)) return Result::Resumed;
                }
            }
            r.s32(a2, index);
            r.s32(v1, kinds + index);
            bool flagged = false;
            if (index < 2)
            {
                uint32_t flags = 5;
                if (r(a0) != uint64_t(-1))
                {
                    const auto key = g.read<uint16_t>(record);
                    r.u64(v1, key);
                    flags = 0xCC48C5 + key;
                }
                flagged = (g.read<uint8_t>(flags) & 3) != 0;
            }
            r.u64(v0, flagged || kind == 2 || kind == 0x21);
            return returnFrom(g, 0xC128EC);
        }

        // Track a minimum per X band. The estimate uses the player's Z and
        // the scale at +0xF8. The low band has its own checkpoint after the update.
        Result trackPitchBandMinima(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kFirstPlayer = game::kMatchPlayers, kStride = game::kMatchPlayerSize;
            constexpr uint32_t kLow = 0xCBD250, kMiddle = 0xCBD254, kHigh = 0xCBD258;
            constexpr int kPlayerCount = 23;
            const auto clock = g.read<uint32_t>(r.u32(gp) - 32420);
            if (!Guest::isPlainRam(clock, 4)) return Result::Declined;
            c->f[0] = g.read<float>(clock);
            c->f[6] = g.fdiv(c->f[0], 60.0f);
            g.write<float>(kHigh, 100.0f);
            g.write<float>(kMiddle, 100.0f);
            g.write<float>(kLow, 100.0f);

            c->f[5] = 8729.0f;
            c->f[2] = -5386.0f;
            c->f[1] = 5386.0f;
            c->f[4] = 0.0f;
            r.s32(v1, 1);
            r.s32(a0, kPlayerCount);
            for (const int reg : {a2, a3, t0, t1, t2, t3}) r.s32(reg, 0xCC0000);
            r.s32(t6, kFirstPlayer);
            r.s32(t7, 255);
            r.u64(a1, 0);

            for (int index = 0; index < kPlayerCount; ++index)
            {
                const auto player = kFirstPlayer + kStride * index;
                const auto motion = g.read<uint32_t>(player + offsetof(MatchPlayer, info));
                const auto enabled = g.read<uint8_t>(motion + 44);
                divide32(c, index, kPlayerCount);
                r.s32(t5, player);
                r.u64(t4, enabled);
                if (enabled)
                {
                    const auto acrossPitch = g.read<float>(player + offsetof(MatchPlayer, posZ));
                    c->f[3] = 0.0f;
                    if (r.compare(FPU_C_LT_S(acrossPitch, c->f[5])))
                    {
                        c->f[0] = g.read<float>(player + 0xF8);
                        const auto remaining = ps2::sub(c->f[5], acrossPitch);
                        c->f[3] = g.fdiv(ps2::mul(c->f[6], remaining), c->f[0]);
                    }
                    const auto alongPitch = g.read<float>(player + offsetof(MatchPlayer, posX));
                    const bool low = r.compare(FPU_C_LT_S(alongPitch, c->f[2]));
                    const auto bucket = low ? kLow : (r.compare(FPU_C_LT_S(alongPitch, c->f[1])) ? kMiddle : kHigh);
                    c->f[0] = g.read<float>(bucket);
                    const bool better = r.compare(FPU_C_LT_S(c->f[3], c->f[0]));
                    if (better) g.write<float>(bucket, c->f[3]);
                    if (low && stopOnBackEdge(g, better ? 0xBBD98C : 0xBBD984, 0xBBD964))
                        return Result::Resumed;
                }
                const bool more = index + 1 < kPlayerCount;
                r.s32(a1, index + 1);
                r.u64(t4, more);
                if (more && stopOnBackEdge(g, 0xBBD970, 0xBBD8C8)) return Result::Resumed;
            }
            return returnFrom(g, 0xBBD994);
        }
    }

    void addMatchMetricRewrites()
    {
        const auto install = [](const char *name, uint32_t address, RewriteFn fn, uint32_t returns = 1u << v0,
                                uint32_t stack = 0, bool whole = false, std::vector<Region> writes = {}) {
            Rewrite rewrite{name, "matchmetrics", address, fn, false, 400000, 50000, stack, returns, std::move(writes)};
            rewrite.image = "game";
            rewrite.wholeRam = whole;
            add(rewrite);
        };
        install("Pes6Player_ClassifyRecord", 0x967560, classifyActiveRecord);
        install("Pes6Match_ClassifyAttackingZone", 0x992DF0, attackingZone);
        install("Pes6Geom_TetrahedronGate", 0x9A9B30, tetrahedronWithOrigin, 0, 64);
        install("Pes6Player_RangeCheckEntry", 0xB9ECE0, checkEntryRange, 1u << v0, 4096, true);
        install("Pes6Match_TrackBucketMinima", 0xBBD840, trackPitchBandMinima, 0, 0, false, {{0xCBD250, 12}});
        install("Pes6Player_KindInPairTableTest", 0xC12860, testPairKind);
    }
}
