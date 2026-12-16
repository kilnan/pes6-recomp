// The same EE frame and player accessors as the open-play decisions.
// CMake compiles the two together, once (see REWRITE §53).
#include "game_play_decisions.cpp"

namespace pes6::rewrite
{
    namespace
    {
#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // C20600. Select the keeper's movement routine from the live mode table.
        // In the alignment mode both requested headings must be within 16 units
        // of the current facing before the short step with clip 701.
        Result keeperMovement(Guest &g)
        {
            Contest p{{g, 5}};
            const auto cls = p.actionClass();
            const auto current = p.angle(0x3A);
            const bool early = p.controlState() == 1 && g.read<uint8_t>(0x591BBC) < 2;
            const auto mode = (early && !current) || (cls == 163 && current == 4) ? 2 : current;
            const auto target = mode < 9 ? g.read<uint32_t>(0xCB3700 + 4 * mode) : 0xC206EC;
            switch (target)
            {
            case 0xC20690: case 0xC206B0: case 0xC206CC: case 0xC206EC:
            case 0xC2070C: case 0xC2072C: case 0xC2077C: break;
            default: return Result::Declined;
            }
            if (!p.enter()) return Result::Declined;
            p.copy(s4, a0);
            p.copy(s3, a1);
            p.copy(s2, a2);
            p.copy(s1, a3);
            p.copy(s0, t0);
            if (mode != current) g.write<uint16_t>(p.player + 0x3A, mode);
            p.word(at, mode < 9);
            if (mode < 9)
            {
                p.word(v1, 0xCB3700);
                p.word(v0, target);
            }
            else
            {
                p.word(v1, cls == 163 ? current : cls);
                p.word(v0, mode);
                PES6_BACK(0xC206EC);
            }
            auto moveKeeper = [&](uint32_t routine, uint32_t site) {
                p.copy(a0, s4);
                p.copy(a1, s3);
                p.copy(a2, s2);
                p.copy(a3, s1);
                p.copy(t0, s0);
                return g.call(routine, site);
            };
            switch (target)
            {
            case 0xC20690:
                if (!moveKeeper(0xAA7B70, 0xC206A0)) return Result::Resumed;
                break;
            case 0xC206B0:
                p.copy(a0, s4);
                p.copy(a1, s1);
                p.word(a2, 1);
                p.word(a3, 0);
                PES6_CALL(0xAAE520, 0xC206BC);
                break;
            case 0xC206CC:
                if (!moveKeeper(0xAFAF60, 0xC206DC)) return Result::Resumed;
                break;
            case 0xC206EC:
                if (!moveKeeper(0xAF8870, 0xC206FC)) return Result::Resumed;
                break;
            case 0xC2070C:
                if (!moveKeeper(0xAA74B0, 0xC2071C)) return Result::Resumed;
                break;
            case 0xC2072C:
                for (int direction : {s2, s3})
                {
                    p.copy(a0, direction);
                    p.word(a1, p.heading());
                    PES6_CALL(0x9B30B0, direction == s2 ? 0xC20730 : 0xC2074C);
                    p.word(v0, g.reg(v0) & 0xFFFF);
                    p.word(at, g.reg(v0) <= 16);
                    if (!g.reg(at))
                    {
                        if (!moveKeeper(0xAA7B70, 0xC207F4)) return Result::Resumed;
                        PES6_BACK(0xC207B0);
                        return p.finish(0xC20818);
                    }
                }
                p.copy(a0, s4);
                p.copy(a1, s3);
                p.word(a2, 701);
                PES6_CALL(0xAA4A30, 0xC2076C);
                break;
            case 0xC2077C:
                p.word(v1, cls);
                p.word(v0, 157);
                p.copy(a0, s4);
                p.copy(a1, s3);
                p.copy(a2, s2);
                if (cls == 157) PES6_CALL(0xAA3980, 0xC20794);
                else PES6_CALL(0xAA5D60, 0xC207A8);
                break;
            }
            return p.finish(0xC20818);
        }

        // C76CF0. Publish the current cursor and player/actor pointers for
        // the HUD. An empty pad clears its payload, then clears the full row.
        Result cursorRecord(Guest &g)
        {
            constexpr uint32_t cursor = 0xCCBDE0;
            State r{g, 3};
            if (!r.enter()) return Result::Declined;
            r.copy(s2, a0);
            r.word(s1, cursor);
            const auto port = int64_t(g.reg64(s2));
            if (port >= 0) r.word(at, port < 8);
            if (port >= 0 && port < 8)
            {
                const auto row = 40 * uint32_t(port);
                r.word(s0, row);
                r.word(v0, 0x592810 + row);
                const auto id = g.read<uint8_t>(g.reg(v0));
                r.word(v1, id);
                r.word(at, id < 23);
                if (id < 23)
                {
                    const auto player = 0x58E5B0 + 576u * id;
                    g.write<uint32_t>(cursor + 8, id);
                    g.ctx()->lo = 0;
                    g.ctx()->hi = id;
                    r.word(a0, id);
                    g.write(cursor + 12, player);
                    const auto actor = g.read<uint32_t>(player + 4);
                    g.write(cursor + 16, actor);
                    g.write(cursor + 20, actor ? g.read<uint32_t>(actor) : 0u);
                    g.write(cursor, uint32_t(port));
                    r.word(v1, g.read<uint8_t>(0x592800 + row));
                    g.write(cursor + 4, g.reg(v1));
                    r.word(v0, 1);
                    return r.finish(0xC76E4C);
                }
                r.word(a0, cursor + 8);
                r.word(a1, 0);
                r.word(a2, 16);
                PES6_CALL(0x1C48E8, 0xC76DBC);
                g.write<int32_t>(cursor + 8, -1);
                g.write<uint32_t>(cursor + 12, 0x58E5B0);
                r.word(v0, 1);
                r.word(v1, 0x590000);
            }
            r.word(a0, cursor);
            r.word(a1, 0);
            r.word(a2, 24);
            PES6_CALL(0x1C48E8, 0xC76E0C);
            r.word(v0, -1);
            g.write<int32_t>(cursor, -1);
            g.write<int32_t>(cursor + 4, -1);
            r.word(a0, cursor + 8);
            r.word(a1, 0);
            r.word(a2, 16);
            PES6_CALL(0x1C48E8, 0xC76E28);
            r.word(v1, -1);
            g.write<int32_t>(cursor + 8, -1);
            r.word(v0, 0);
            return r.finish(0xC76E4C);
        }

        // 2DCA30. Read the replay flag used by the match and ball clocks.
        Result replayFlag(Guest &g)
        {
            State r{g};
            r.word(v0, g.read<uint32_t>(g.reg(gp) - 21936));
            return r.leaf(0x2DCA30);
        }

        // 1A5F20. Resolve a loaded animation bank. A pending bank returns zero.
        Result loadedBank(Guest &g)
        {
            State r{g};
            const auto bank = g.read<uint32_t>(0x3AFD40) + 24 * g.reg(a0);
            r.word(v1, bank);
            r.word(v0, g.read<uint32_t>(bank + 8) ? g.read<uint32_t>(bank + 4) : 0);
            return r.leaf(0x1A5F48);
        }

        // 207BE0. On entry into a clip, reset to its start key. During
        // playback, wrap to the start only when there is a positive loop.
        Result clampFrame(Guest &g)
        {
            State r{g};
            const auto actor = g.reg(a0);
            auto f = g.ctx()->f;
            const auto key = g.read<int16_t>(actor + 52);
            r.word(a1, key);
            bool start = key == 32767;
            if (!start && !g.read<uint8_t>(actor + 76) && !g.read<uint8_t>(actor + 81))
            {
                const auto clock = g.read<uint32_t>(g.reg(gp) - 32420);
                f[2] = g.read<float>(actor + 40);
                f[0] = g.read<float>(actor + 56);
                f[1] = g.fdiv(f[2], g.read<float>(clock));
                start = r.condition(FPU_C_OLT_S(f[0], f[1])) && !g.read<uint8_t>(actor + 80);
                if (start) r.word(v1, 1);
            }
            if (!start || key == 32767)
            {
                r.word(v1, start);
                PES6_BACK(0x207C40);
            }
            const auto descriptor = g.read<uint32_t>(actor + 4);
            if (start)
            {
                r.word(a1, descriptor);
                r.word(v1, g.read<uint8_t>(descriptor) & 1);
                if (g.reg(v1))
                {
                    g.write<uint32_t>(actor + 56, 0);
                    PES6_BACK(0x207CCC);
                    return r.leaf(0x207CFC);
                }
                r.word(v1, g.read<uint8_t>(descriptor + 1));
                if (!g.reg(v1)) return r.leaf(0x207CFC);
            }
            else
            {
                r.word(a2, descriptor);
                f[1] = g.read<float>(actor + 56);
                const auto end = g.read<uint8_t>(descriptor + 2);
                r.word(a1, end);
                r.word(v1, 2 * end);
                f[0] = float(2 * end);
                if (r.condition(FPU_C_OLT_S(f[1], f[0]))) return r.leaf(0x207CFC);
                r.word(v1, g.read<uint8_t>(descriptor + 1));
                r.word(at, g.reg(v1) < end);
                if (!g.reg(at)) return r.leaf(0x207CFC);
            }
            r.word(v1, 2 * g.reg(v1));
            f[0] = float(g.reg(v1));
            g.write(actor + 56, f[0]);
            return r.leaf(0x207CFC);
        }

        // 130970. Read two XYZ translations, preserving the raw float bits,
        // the padding between vectors and the six stack temporaries.
        Result translationPair(Guest &g)
        {
            constexpr uint32_t first = 0x3FB788, second = first + 4;
            State r{g};
            const auto dst = g.reg(a0);
            const auto x = g.read<uint32_t>(first), y = g.read<uint32_t>(second);
            if (!Guest::isPlainRam(dst + 160, 28) || !Guest::isPlainRam(g.sp() - 32, 32))
                return Result::Declined;
            r.word(t0, x);
            r.word(a3, x + 12);
            g.write(first, x + 12);
            g.write(second, y + 12);
            for (unsigned i = 0; i < 6; ++i)
            {
                const auto bits = g.read<uint32_t>((i < 3 ? x : y) + 4 * (i % 3));
                g.write(g.sp() - 4 * (i + 1), bits);
                g.write(dst + 160 + 4 * i + (i >= 3 ? 4 : 0), bits);
                if (i == 4) r.word(a2, bits & 0xFFFF0000);
                if (i == 5)
                {
                    r.word(a1, bits & 0xFFFF0000);
                    r.word(v1, bits);
                    g.ctx()->f[0] = std::bit_cast<float>(bits);
                }
            }
            return r.leaf(0x130A44);
        }

        bool switchableClass(unsigned cls)
        {
            switch (cls)
            {
            case 255: case 79: case 70: case 20: case 17: return false;
            default: return true;
            }
        }

        // L1 can force a switch, except for a player in a protected action.
        // Compare the two players' approach times before queuing the request.
        Result manualCursor(Guest &g, uint32_t row)
        {
            Contest p{{g}};
            p.word(a1, 0x58E5B0);
            p.word(a2, 576 * p.slot(g.read<uint8_t>(row + 16)));
            p.word(s4, g.reg(a1) + g.reg(a2));
            p.player = g.reg(s4);
            p.word(a0, g.read<uint8_t>(0x5926FF));
            if (g.reg(a0) == 4 && p.actionClass() == 48)
            {
                p.word(a0, 48);
                return Result::Done;
            }
            p.word(a1, p.team());
            p.word(a0, g.read<uint8_t>(0x591E67 + p.team()));
            p.word(v1, 1);
            bool protectedAction = true;
            if (g.reg(a0) == 1)
            {
                p.word(a0, g.read<uint16_t>(p.ball() + 132));
                p.word(v1, 11);
                protectedAction = g.reg(a0) == 11;
                if (protectedAction) PES6_BACK(0x999310);
                else
                {
                    p.word(v1, 0);
                    PES6_BACK(0x999470);
                }
            }
            if (protectedAction)
            {
                p.word(v1, g.read<uint8_t>(p.info() + 44));
                if (!g.reg(v1))
                {
                    PES6_BACK(0x999374);
                    protectedAction = false;
                }
                else
                {
                    p.word(a0, p.actionClass());
                    protectedAction = switchableClass(g.reg(a0));
                    if (protectedAction)
                    {
                        p.word(a0, p.id());
                        p.word(v1, p.owner());
                        if (g.reg(a0) == g.reg(v1))
                        {
                            p.word(v1, 1);
                            PES6_BACK(0x999470);
                        }
                        else
                        {
                            p.word(a0, p.actionClass());
                            switch (g.reg(a0))
                            {
                            case 15: case 25: case 19: case 64: case 14: case 2: case 3: case 1:
                            case 65: case 10: case 8: case 6: case 5: case 11: case 4: case 27: break;
                            default: protectedAction = false; break;
                            }
                        }
                    }
                }
            }
            if (protectedAction)
            {
                p.word(v1, p.ballDistance() < 512);
                if (g.reg(v1)) return Result::Done;
                p.word(a0, p.side());
                p.word(a1, 1);
                PES6_CALL(0x987A90, 0x99948C);
                p.copy(a0, s4);
                PES6_CALL(0xAB4370, 0x999494);
                p.word(a0, p.id());
                p.word(v1, p.owner());
                p.copy(s1, v0);
                if (g.reg(a0) == g.reg(v1))
                {
                    p.word(a0, 40);
                    PES6_CALL(0x2AE670, 0x99B058);
                    p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s1)));
                    if (!g.reg(at))
                    {
                        PES6_BACK(0x9995E8);
                        return Result::Done;
                    }
                    PES6_BACK(0x9994B0);
                }
                p.word(v1, g.read<uint8_t>(0x5926F4));
                p.word(at, int64_t(g.reg64(v1)) < int64_t(g.reg64(s1)));
                if (!g.reg(at))
                {
                    p.word(a0, p.side() * 2);
                    p.word(a1, p.id());
                    p.word(v1, g.read<uint8_t>(0x591E53 + g.reg(a0)));
                    if (g.reg(v1) == g.reg(a1)) return Result::Done;
                }
                p.word(a1, p.id());
                const bool own = p.owner() == p.id();
                p.word(v1, 0x591E00 + 2 * (p.side() ^ !own));
                p.word(a0, g.read<uint8_t>(g.reg(v1) + 79));
                if (!own || g.reg(a0) == g.reg(a1))
                {
                    if (own) p.word(a0, g.read<uint8_t>(g.reg(v1) + 80));
                    PES6_BACK(0x99951C);
                }
                if (g.reg(a0) != 255)
                {
                    p.word(v1, 576 * p.slot(g.reg(a0)));
                    p.word(v0, 0x58E5B0);
                    p.word(s0, g.reg(v0) + g.reg(v1));
                    p.copy(a0, s0);
                    PES6_CALL(0xAB4370, 0x999564);
                    p.word(a0, p.side());
                    p.word(v1, g.read<uint8_t>(g.reg(s0) + 19));
                    const bool same = g.reg(a0) == g.reg(v1);
                    if (!same) p.word(at, int64_t(g.reg64(s1)) < 49);
                    if (same || g.reg(at))
                    {
                        p.word(a0, g.reg(v0) - g.reg(s1));
                        p.word(v1, g.read<uint8_t>(0x5926EC));
                        p.word(same ? at : v1, int64_t(g.reg64(a0)) < int64_t(g.reg64(v1)));
                        if (!g.reg(same ? at : v1)) return Result::Done;
                    }
                }
            }
            g.write<uint8_t>(row + 14, 0);
            g.write<uint8_t>(row + 13, 2);
            p.word(a0, 0x592800 + g.read<uint8_t>(row + 1));
            const auto counter = g.reg(a0) + 345;
            g.write<uint8_t>(counter, g.read<uint8_t>(counter) + 1);
            return Result::Done;
        }

        // Automatic selection starts with checks on the current player and
        // chooses the point used to score candidates. The three searches
        // have different live frames, hence three separate resume labels.
        Result automaticCursor(Guest &g, uint32_t row, uint32_t &search)
        {
            Contest p{{g}};
            auto f = p.f;
            p.word(a1, 576 * p.slot(g.read<uint8_t>(row + 16)));
            p.word(a0, 0x58E5B0);
            p.word(s1, 0);
            p.word(s0, g.reg(a0) + g.reg(a1));
            p.player = g.reg(s0);
            p.word(v1, g.read<uint8_t>(0x591F24));
            p.word(at, g.reg(v1) < 9);
            if (g.reg(at))
            {
                p.word(a0, 0xCAA260);
                p.word(v1, g.read<uint32_t>(g.reg(a0) + 4 * g.reg(v1)));
                const auto gate = g.reg(v1);
                bool locked = gate == 0x9996C0;
                if (gate == 0x9996C8)
                {
                    PES6_CALL(0xBF3FC0, 0x9996C8);
                    if (g.reg64(v0))
                    {
                        p.word(a0, p.id());
                        p.word(v1, g.read<uint8_t>(0x591E4E));
                        locked = g.reg(a0) == g.reg(v1);
                    }
                }
                if (!locked && (gate == 0x9996C8 || gate == 0x9996F4))
                {
                    p.word(a0, p.id());
                    p.word(v1, g.read<uint8_t>(0x591E4D));
                    locked = g.reg(a0) == g.reg(v1);
                }
                if (locked)
                {
                    p.word(s1, 1);
                    g.write<uint8_t>(row + 13, 0);
                    PES6_BACK(0x99AFF0);
                    return Result::Done;
                }
            }
            const auto within = [&](uint32_t value, uint32_t bound) {
                if (int32_t(value) < 0) value = -value;
                f[1] = FPU_CVT_S_W(int32_t(value));
                p.word(v1, bound);
                f[0] = std::bit_cast<float>(bound);
                return p.condition(FPU_C_OLE_S(f[1], f[0]));
            };
            p.truncate(a1, 0, g.read<float>(p.player + 224));
            bool valid = within(g.reg(a1), 0x46546400);
            if (valid)
            {
                p.word(a0, p.actionClass());
                if (g.reg(a0) != 11 && g.reg(a0) != 27)
                {
                    p.truncate(v1, 0, g.read<float>(p.player + 232));
                    valid = within(g.reg(v1), 0x460A6400);
                }
                if (valid && g.reg(a0) == 24) valid = within(g.reg(a1), 0x46526400);
                valid = valid && g.read<uint8_t>(p.info() + 44) && switchableClass(p.actionClass());
            }
            if (!valid && g.read<uint8_t>(row + 3) != 1)
            {
                g.write<uint8_t>(row + 14, 0);
                g.write<uint8_t>(row + 13, 2);
                g.write<uint8_t>(row + 15, g.read<uint8_t>(0x5926E8));
            }
            p.word(a2, 576 * p.slot(g.read<uint8_t>(row + 12)));
            p.word(s1, 0x58E5B0 + g.reg(a2));
            p.copy(s0, s1);
            p.player = g.reg(s1);
            p.word(a1, p.ball());
            p.word(a0, g.read<uint16_t>(p.ball() + 132));
            const auto trajectory = [&](uint32_t base) {
                f[21] = g.read<float>(base + 1148);
                f[20] = g.read<float>(base + 2940);
            };
            const auto stored = [&](uint32_t address) {
                f[1] = g.read<float>(address);
                f[0] = g.read<float>(address + 4);
                f[21] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[1]));
                f[20] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[0]));
            };
            constexpr uint32_t invalid = 32767;
            switch (g.reg(a0))
            {
            case 1:
                p.word(v1, g.read<uint16_t>(p.ball() + 110));
                p.word(at, g.reg(v1) < 2);
                if (g.reg(at)) trajectory(p.ball());
                else
                {
                    p.word(a0, 0x590000);
                    stored(0x591F1C);
                }
                break;
            case 2: case 8: case 10:
            {
                p.word(v1, g.read<uint32_t>(0x591F38));
                p.word(a0, invalid);
                bool usePoint = g.reg(v1) == invalid;
                if (usePoint)
                {
                    p.copy(a0, s1);
                    PES6_CALL(0xA09950, 0x99B0B4);
                    usePoint = g.reg64(v0);
                    if (usePoint) PES6_BACK(0x99995C);
                    else
                    {
                        p.word(v1, g.read<uint8_t>(row + 13));
                        PES6_BACK(0x999948);
                    }
                }
                if (!usePoint && !g.read<uint8_t>(row + 13))
                {
                    g.write<uint8_t>(row + 13, 255);
                    break;
                }
                p.word(v1, invalid);
                p.word(v0, g.read<uint32_t>(0x591F30));
                if (g.reg(v0) == invalid)
                {
                    p.word(v1, p.ball());
                    p.word(v0, g.reg(v1) + 4 * g.read<uint8_t>(0x5926F0));
                    trajectory(g.reg(v0));
                    PES6_BACK(0x999984);
                }
                else
                {
                    p.word(v0, 0x590000);
                    stored(0x591F30);
                }
                p.copy(a0, s1);
                PES6_CALL(0xA09950, 0x999984);
                if (g.reg64(v0) == 1)
                {
                    f[0] = FPU_CVT_S_W(256 * g.read<int16_t>(p.player + 20));
                    f[21] = ps2::sub(f[21], f[0]);
                }
                break;
            }
            case 3:
                p.word(a0, invalid);
                if (g.read<uint32_t>(0x591F38) != invalid && !g.read<uint8_t>(row + 13))
                    g.write<uint8_t>(row + 13, 255);
                else trajectory(p.ball() + 4 * g.read<uint8_t>(0x5926F0));
                break;
            default:
                if (!p.owner()) p.word(a0, invalid);
                if (!p.owner() && g.read<uint32_t>(0x591F30) != invalid) stored(0x591F30);
                else trajectory(p.ball());
                break;
            }
            p.word(v1, g.read<uint8_t>(row + 13));
            p.word(a2, 2);
            if (g.reg(v1) == 2)
            {
                p.word(a0, p.controlState());
                p.word(v1, 1);
                if (g.reg(a0) == 1) g.write<uint8_t>(row + 13, 0);
                else
                {
                    p.copy(a0, s1);
                    p.word(s5, 0);
                    PES6_CALL(0xA09950, 0x99A3DC);
                    search = 0x99A3E4;
                }
                return Result::Done;
            }
            p.word(a1, 1);
            if (g.reg(v1) == 1)
            {
                p.word(v1, p.controlState());
                if (g.reg(v1) == 1) return Result::Done;
                p.word(a0, p.id());
                p.word(v1, p.owner());
                if (g.reg(a0) != g.reg(v1))
                {
                    p.word(v1, 0x7FFF0000);
                    p.word(s4, 0);
                    p.word(s5, 0x7FFFFFFF);
                    search = 0x99A07C;
                }
                return Result::Done;
            }
            if (g.reg(v1))
            {
                g.write<uint8_t>(row + 13, 0);
                return Result::Done;
            }
            if (g.read<uint8_t>(0x591F24)) return Result::Done;
            const auto mode = g.read<uint8_t>(row + 3);
            p.word(a0, mode);
            if (mode < 3) return Result::Done;
            if (mode == 3)
            {
                if (p.owner()) return Result::Done;
                p.word(v1, p.ball());
                p.word(v0, p.ball() + 4 * g.read<uint8_t>(0x5926E4));
                p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
                p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
                p.copy(a0, s1);
                PES6_CALL(0x9B33A0, 0x999B1C);
                p.word(at, g.reg64(v0) <= 256 * 256);
                if (!g.reg(at)) return Result::Done;
            }
            p.word(a0, p.controlState());
            if (g.reg(a0) == 1) return Result::Done;
            p.word(a0, invalid);
            if (g.read<uint32_t>(0x591F38) != invalid)
            {
                g.write<uint8_t>(row + 13, 0);
                return Result::Done;
            }
            p.word(a1, mode);
            p.word(a0, 8);
            p.word(s6, 0x7FFFFFFF);
            p.word(s5, 0);
            p.truncate(fp, 0, f[20]);
            p.word(s7, 8 - mode);
            p.word(v1, g.reg(s7) * 64);
            g.write128(g.sp() + 192, g.reg128(v1));
            p.truncate(v1, 0, f[21]);
            g.write(g.sp() + 208, g.reg(v1));
            search = 0x999B94;
            return Result::Done;
        }

        // 999150. Age both teams' switch delays, then read the eight L1
        // controls. The automatic scan alternates odd/even pads every tick.
        // Only the three player-ranking searches remain in EE.
        Result updateCursors(Guest &g)
        {
            constexpr uint32_t rows = 0x592800, pads = 0xCB62B0;
            for (int i = 0; i < 9; ++i)
            {
                const auto gate = g.read<uint32_t>(0xCAA260 + 4 * i);
                if (gate != 0x9996C0 && gate != 0x9996C8 && gate != 0x9996F4 && gate != 0x99970C)
                    return Result::Declined;
            }
            State r{g, 9, 16, 80, 2};
            if (!r.enter()) return Result::Declined;
            r.word(a1, rows);
            r.word(a3, 0);
            for (unsigned team = 0; team < 2; ++team)
            {
                r.word(a2, 0);
                for (unsigned i = 0; i < 11; ++i)
                {
                    const auto timer = rows + 323 + 11 * team + i;
                    r.word(a0, timer);
                    const auto left = g.read<uint8_t>(timer);
                    if (left)
                    {
                        r.word(v1, left - 1);
                        g.write<uint8_t>(timer, left - 1);
                        PES6_BACK(0x9991B0);
                    }
                    r.word(a2, i + 1);
                    r.word(v1, i < 10);
                    if (i < 10) PES6_BACK(0x999198);
                }
                r.word(a3, team + 1);
                r.word(v1, !team);
                r.word(a1, rows + 11 * (team + 1));
                if (!team) PES6_BACK(0x999190);
            }
            const auto tick = g.read<uint32_t>(0x591DC4);
            g.ctx()->lo = tick / 30;
            g.ctx()->hi = tick % 30;
            r.word(v1, tick % 30);
            r.word(a0, 30);
            if (!(tick % 30))
            {
                r.word(a1, 0);
                r.word(a2, rows);
                r.word(v1, 10);
                for (unsigned team = 0; team < 2; ++team)
                {
                    const auto timer = rows + 345 + team;
                    const auto left = g.read<uint8_t>(timer);
                    r.word(a0, left);
                    r.word(at, left <= 10);
                    if (left > 10)
                    {
                        g.write<uint8_t>(timer, 10);
                        PES6_BACK(0x999220);
                    }
                    else if (left) g.write<uint8_t>(timer, left - 1);
                    r.word(a1, team + 1);
                    r.word(a0, !team);
                    r.word(a2, rows + team + 1);
                    if (!team) PES6_BACK(0x9991FC);
                }
            }

            r.word(s2, 0);
            r.word(s3, rows);
            for (unsigned i = 0; i < 8; ++i)
            {
                const auto row = rows + 40 * i;
                const auto pad = g.read<uint8_t>(row);
                const auto delay = g.read<uint8_t>(row + 15);
                const auto enabled = g.read<uint8_t>(row + 3);
                r.word(a1, pad);
                r.word(at, pad < 8);
                if (pad < 8 && delay)
                {
                    r.word(v1, delay - 1);
                    g.write<uint8_t>(row + 15, delay - 1);
                    PES6_BACK(0x9995E8);
                }
                else if (pad < 8 && enabled)
                {
                    r.word(a1, 24 * pad);
                    r.word(a0, g.read<uint32_t>(pads + 24 * pad) & 0x400);
                    if (g.reg(a0) && manualCursor(g, row) == Result::Resumed) return Result::Resumed;
                }
                r.word(s2, i + 1);
                r.word(s3, row + 40);
                r.word(v1, i < 7);
                if (i < 7) PES6_BACK(0x99923C);
            }

            const auto parity = g.read<uint32_t>(0x591DC4) & 1;
            r.word(at, 1);
            r.word(s2, parity);
            r.word(s3, rows + 40 * parity);
            r.word(a0, 40 * parity);
            r.word(v1, rows);
            for (unsigned i = parity; i < 8; i += 2)
            {
                const auto row = rows + 40 * i;
                r.word(a0, 255);
                if (g.read<uint8_t>(row) != 255 && g.read<uint8_t>(row + 3))
                {
                    const auto delay = g.read<uint8_t>(row + 14);
                    r.word(v1, delay);
                    if (delay)
                    {
                        r.word(v1, delay - 1);
                        g.write<uint8_t>(row + 14, delay - 1);
                        g.write<uint8_t>(row + 13, 255);
                        PES6_BACK(0x999650);
                    }
                    uint32_t search = 0;
                    if (automaticCursor(g, row, search) == Result::Resumed) return Result::Resumed;
                    if (search) return g.continueInOriginal(search);
                }
                r.word(s2, i + 2);
                r.word(s3, row + 80);
                r.word(v1, i + 2 < 8);
                if (i + 2 < 8) PES6_BACK(0x999628);
            }
            return r.finish(0x99B4DC);
        }

        // 937180 compares 372 nonzero clip IDs in sequence. Index their
        // behaviours directly. A group also determines the last scratch
        // constants visible to the callee (and at scheduler exits).
        enum ClipArgs { Key, Angle, Shift, Aim, Variant, Final };
        enum ClipOp { Unlisted, Original, Still, Step, IdleGate, AfterStart,
                      TurnOrMove, Release, TurnThenMove, CheckMovement, AfterEnd, TurnAndMove };
        struct ClipRule
        {
            ClipArgs args;
            ClipOp op;
            uint32_t site;
        };
        constexpr auto clipRules = [] {
            std::array<ClipRule, 1434> rules{};
            auto set = [&](std::initializer_list<int> ids, ClipArgs args, ClipOp op, uint32_t site = 0) {
                for (int id : ids)
                {
                    if (rules[id].op != Unlisted) throw "duplicate action clip";
                    rules[id] = {args, op, site};
                }
            };
            // Bespoke turning and contact solvers still enter through EE.
            set({7, 8, 9, 10, 12, 14, 37, 89, 98, 99, 120, 121, 122, 130, 150, 157, 160, 161, 166, 167, 168,
                          170, 171, 172, 175, 176, 178, 205, 207, 221, 224, 225, 226, 230, 232, 241, 243, 244, 245,
                          247, 248, 249, 250, 251, 258, 280, 304, 356, 358, 366, 376, 380, 386, 391, 393, 394, 395,
                          397, 398, 400, 405, 410, 412, 415, 416, 417, 430, 434, 437, 448, 449, 458, 460, 461, 465,
                          471, 479, 486, 492, 493, 494, 495, 496, 497, 506, 550, 556, 563, 570, 572, 574, 575, 584,
                          585, 608, 609, 611, 612, 653, 654, 671, 672, 674, 675, 689, 690, 691, 706, 729, 750, 756,
                          762, 765, 768, 769, 774, 775, 777, 779, 788, 793, 804, 808, 810, 826, 828, 835, 838, 839,
                          841, 842, 843, 844, 845, 858, 860, 864, 868, 870, 872, 895, 902, 903, 904, 905, 906, 907,
                          916, 917, 919, 921, 925, 927, 928, 938, 942, 943, 982, 983}, Key, Original);
            // Identical movement calls at distinct scheduler sites.
            set({364}, Variant, Step, 0x938AA4);
            set({72, 561}, Aim, Step, 0x938C88);
            set({425, 426, 427, 428, 429, 605, 871}, Aim, Step, 0x939134);
            set({126, 127, 128, 264, 265, 707}, Shift, Step, 0x93975C);
            set({36, 408, 709}, Shift, Step, 0x9397C8);
            set({4, 5}, Shift, Step, 0x939888);
            set({368}, Shift, Step, 0x939930);
            set({382, 383, 389, 498, 721}, Shift, Step, 0x939A18);
            set({80, 557, 559, 920, 923}, Angle, Step, 0x939BE4);
            set({44, 560}, Shift, Step, 0x939BE4);
            set({543, 544, 545, 546, 547}, Angle, Step, 0x939C5C);
            set({568}, Key, Step, 0x93B2A4);
            // Stop/idle check before the clip-specific adjustment.
            set({597}, Angle, IdleGate, 0x939FA8);
            set({213}, Angle, IdleGate, 0x939FE4);
            set({214}, Angle, IdleGate, 0x93A04C);
            set({220, 222, 581}, Angle, IdleGate, 0x93A0B4);
            set({201}, Angle, IdleGate, 0x93A0F0);
            set({209, 210, 399, 515, 773}, Angle, IdleGate, 0x93A204);
            set({255, 256, 275, 278, 409, 668}, Angle, IdleGate, 0x93A384);
            set({263, 651, 652}, Angle, IdleGate, 0x93A3D0);
            set({237, 253}, Angle, IdleGate, 0x93A410);
            set({776, 778}, Angle, IdleGate, 0x93A448);
            set({236}, Angle, IdleGate, 0x93A4E0);
            set({549}, Angle, IdleGate, 0x93A518);
            set({203, 548}, Angle, IdleGate, 0x93A550);
            set({259}, Angle, IdleGate, 0x93A588);
            set({260, 722}, Angle, IdleGate, 0x93A5F0);
            set({13}, Angle, IdleGate, 0x93A6C0);
            set({551}, Angle, IdleGate, 0x93A6F8);
            set({442, 443, 444, 445, 446, 517, 683, 684, 685, 686, 687, 688}, Angle, IdleGate, 0x93A890);
            set({360}, Angle, IdleGate, 0x93A8EC);
            set({516}, Angle, IdleGate, 0x93A948);
            set({396}, Angle, IdleGate, 0x93A9A4);
            set({305}, Angle, IdleGate, 0x93A9F0);
            set({208}, Angle, IdleGate, 0x93AA44);
            set({212}, Angle, IdleGate, 0x93AA90);
            set({582}, Angle, IdleGate, 0x93AADC);
            set({583}, Angle, IdleGate, 0x93AB24);
            set({234, 262}, Angle, IdleGate, 0x93AB7C);
            set({233}, Angle, IdleGate, 0x93ABE4);
            set({223}, Angle, IdleGate, 0x93AC4C);
            set({252}, Angle, IdleGate, 0x93ACC4);
            set({218, 235, 712}, Angle, IdleGate, 0x93AD0C);
            set({418}, Angle, IdleGate, 0x93AD48);
            set({15, 403, 757}, Angle, IdleGate, 0x93AD7C);
            set({202}, Angle, IdleGate, 0x93B00C);
            set({580}, Angle, IdleGate, 0x93B044);
            set({261}, Key, IdleGate, 0x93B1A8);
            set({934}, Key, IdleGate, 0x93B210);
            // Grouped frame and turn rules.
            set({0, 302, 447, 908}, Key, Still);
            set({293, 298, 365, 381, 388, 588, 591, 593}, Angle, AfterStart);
            set({153, 454, 480, 797, 798, 799, 800, 801, 840, 850, 859}, Aim, TurnOrMove, 0x938E38);
            set({371, 373, 869, 882}, Aim, TurnOrMove, 0x939168);
            set({378, 451, 452, 453, 791, 792, 803, 805, 807, 809, 812, 813, 814, 815}, Aim, Release);
            set({836, 837}, Aim, Release);
            set({179, 180, 181, 577, 578}, Aim, TurnThenMove, 0x939514);
            set({457, 816, 817, 818, 861, 865, 866, 877, 878, 879, 880, 881, 883, 884, 885, 886, 918}, Aim, TurnThenMove, 0x9393BC);
            set({286, 890}, Aim, TurnThenMove, 0x9393BC);
            set({204, 206, 211, 215, 216, 217, 219, 227, 228}, Angle, CheckMovement);
            set({231, 586, 929, 935}, Angle, CheckMovement);
            set({119, 123, 124, 133, 134, 138, 141, 142, 144, 149, 151, 152, 362, 450, 573}, Variant, AfterEnd, 0x93B3BC);
            set({135}, Aim, AfterEnd, 0x93B3CC);
            set({125, 136, 139}, Final, AfterEnd, 0x93B38C);
            set({238, 246}, Angle, TurnAndMove, 0x93AFD8);
            set({239, 240, 587}, Angle, TurnAndMove, 0x93AFF4);
            return rules;
        }();
        static_assert(std::count_if(clipRules.begin(), clipRules.end(),
            [](ClipRule rule) { return rule.op != Unlisted; }) == 373);

        // 937180. Apply action motion at the current key. Some actions turn
        // until the release key, others step only after the end of the clip.
        Result actionMotion(Guest &g)
        {
            Contest p{{g, 4}};
            const auto actor = p.info();
            const auto id = g.read<uint16_t>(actor + 48);
            const bool standard = id < clipRules.size();
            const auto rule = standard ? clipRules[id] : ClipRule{};
            if (rule.op == Original || !p.enter()) return Result::Declined;
            p.word(t1, actor);
            p.word(t2, id);
            p.word(at, standard);
            p.copy(s2, a0);
            const auto finish = [&] { return p.finish(0x93C1B0); };
            if (!standard)
            {
                PES6_CALL(0x93C1C0, 0x93B2B4);
                return finish();
            }

            const auto desc = g.read<uint32_t>(actor + 4);
            const auto key = g.read<uint16_t>(desc + 8);
            p.word(t0, desc);
            p.f[1] = g.read<float>(actor + 56);
            p.truncate(s1, 0, p.f[1]);
            p.word(s0, 2 * key);
            const auto args = rule.op == Unlisted ? Final : rule.args;
            p.word(a1, args >= Aim ? 180 : key);
            if (args >= Angle) p.word(a3, 10);
            if (args >= Shift) p.word(a2, 44);
            if (args >= Variant) p.word(t3, args == Variant ? id : 465);
            p.word(v1, rule.op == Unlisted ? 653 : !id ? 447 : id == 44 ? 559 :
                     id == 180 ? 872 : args == Variant ? 130 : id);

            const auto afterKey = [&] {
                p.word(at, int64_t(g.reg64(s1)) > int64_t(g.reg64(s0)));
                return g.reg(at) != 0;
            };
            const auto turn = [&](uint32_t site) {
                p.copy(a0, s2);
                p.word(a1, p.angle(56));
                return g.call(0xA00960, site);
            };
            const auto step = [&](uint32_t site, uint32_t back = 0) {
                p.copy(a0, s2);
                PES6_CALL(0x930240, site);
                if (back) PES6_BACK(back);
                return finish();
            };
            switch (rule.op)
            {
            case Step:
                return step(rule.site);
            case IdleGate:
                PES6_CALL(0xAB3CB0, rule.site);
                if (g.reg64(v0)) return finish();
                return g.continueInOriginal(rule.site + 8);
            case AfterStart:
                p.word(a0, actor);
                PES6_CALL(0x207D10, 0x939BF4);
                return g.reg64(v0) ? finish() : step(0x93B7A0);
            case TurnOrMove:
                if (afterKey()) return step(rule.site + 16);
                if (!turn(rule.site)) return Result::Resumed;
                break;
            case Release:
            {
                const bool keepContact = id == 836 || id == 837;
                p.word(a0, actor);
                PES6_CALL(0x207D10, keepContact ? 0x9390E4 : 0x9390CC);
                if (g.reg64(v0)) return finish();
                if (!turn(keepContact ? 0x93B4FC : 0x93B4CC)) return Result::Resumed;
                if (afterKey())
                    return keepContact ? step(0x93B518, 0x93B510) : step(0x93B4E8, 0x93B4E0);
                if (!keepContact) g.write<uint8_t>(p.player + 102, 0);
                break;
            }
            case TurnThenMove:
                if (id == 286 || id == 890) PES6_CALL(0xAB3990, 0x9393B0);
                if (!turn(rule.site)) return Result::Resumed;
                if (afterKey())
                    return rule.site == 0x939514 ? step(0x93B64C, 0x939528) : step(0x93B608, 0x9393D0);
                break;
            case CheckMovement:
                if (id == 231 || id == 586 || id == 929 || id == 935)
                    PES6_CALL(0xAB3990, 0x939F0C);
                if (!afterKey() && !turn(0x939F24)) return Result::Resumed;
                p.word(v0, p.info());
                p.word(a0, g.read<uint16_t>(g.reg(v0) + 48));
                PES6_CALL(0xA08020, 0x939F30);
                if (g.reg64(v0) || afterKey()) return step(0x93B8DC, 0x93B2AC);
                break;
            case AfterEnd:
                p.word(v1, 2 * g.read<uint8_t>(desc + 2));
                p.word(at, int64_t(g.reg64(s1)) > g.reg(v1));
                if (g.reg(at))
                {
                    const auto back = rule.site == 0x93B38C ? 0x938968 :
                                      rule.site == 0x93B3BC ? 0x938B54 : 0x938BB4;
                    return step(rule.site, back);
                }
                break;
            case TurnAndMove:
                if (!turn(rule.site)) return Result::Resumed;
                return step(rule.site + 8);
            default: break; // no movement key for this clip
            }
            return finish();
        }

        // Convert a squared distance like the EE unsigned-to-float sequence.
        // On the high half of the range the low bit rounds the half up.
        void distanceArgument(Contest &p)
        {
            const auto squared = p.g.reg(v0);
            const bool high = squared >> 31;
            const auto n = high ? (squared >> 1) | (squared & 1) : squared;
            if (high)
            {
                p.word(v0, squared & 1);
                p.word(v1, n);
            }
            p.f[0] = std::bit_cast<float>(n);
            p.f[12] = FPU_CVT_S_W(int32_t(n));
            if (high) p.f[12] = ps2::add(p.f[12], p.f[12]);
        }

        // A813A0. Class 11 receiver. Measure the pass target and the first
        // predicted ball point, initialise the run, then check for a change
        // of action. The other chase phases keep the measured distances.
        [[maybe_unused]] Result runToPass(Guest &g)
        {
            Contest p{{g, 9, 16, 64, 2}};
            if (!p.enter()) return Result::Declined;
            p.copy(s4, a0);
            p.word(a1, 1);
            PES6_CALL(0x27A600, 0xA813D8);
            p.word(s3, p.ballBearing());
            p.word(v0, 0x590000);
            p.f[1] = g.read<float>(0x591F1C);
            p.f[0] = g.read<float>(0x591F20);
            p.f[12] = FPU_CVT_S_W(std::bit_cast<int32_t>(p.f[1]));
            p.f[13] = FPU_CVT_S_W(std::bit_cast<int32_t>(p.f[0]));
            p.copy(a0, s4);
            PES6_CALL(0x9B3480, 0xA813FC);
            p.word(s2, g.reg(v0) & 65535);
            p.word(v1, 0x590000);
            p.word(v0, 0x590000);
            p.word(a1, g.read<uint32_t>(0x591F1C));
            p.word(a2, g.read<uint32_t>(0x591F20));
            p.copy(a0, s4);
            PES6_CALL(0x9B33A0, 0xA81418);
            distanceArgument(p);
            PES6_CALL(0x1CD9E0, 0xA81450);
            p.truncate(s1, 0, p.f[0]);
            p.word(v0, p.ball());
            p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
            p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
            p.copy(a0, s4);
            PES6_CALL(0x9B33A0, 0xA8147C);
            distanceArgument(p);
            PES6_CALL(0x1CD9E0, 0xA814B4);
            p.truncate(s6, 0, p.f[0]);
            p.copy(a0, s4);
            p.word(a1, -200);
            PES6_CALL(0xA99360, 0xA814C8);

            const auto phase = p.angle(24);
            if (phase != 0 && phase != 24) return g.continueInOriginal(0xA814D0);
            p.word(v1, phase);
            p.copy(a0, s4);
            if (!phase)
            {
                p.word(v0, 1);
                g.write<uint16_t>(p.player + 60, 0);
                PES6_CALL(0xA9D7F0, 0xA81584);
                g.write<uint8_t>(p.player + 77, 0);
                g.write<uint32_t>(p.player + 228, 0);
                p.word(v0, 255);
                p.copy(a0, s4);
                g.write<uint16_t>(p.player + 26, 255);
                PES6_CALL(0xA99850, 0xA8159C);
                p.copy(a0, s4);
                PES6_CALL(0xA9EEC0, 0xA815A4);
                p.word(v0, 255);
                p.copy(a0, s4);
                g.write<uint16_t>(p.player + 26, 255);
                g.write<uint8_t>(p.player + 100, 0);
                g.write<uint8_t>(p.player + 80, 0);
                PES6_CALL(0x997EB0, 0xA815BC);
                g.write(p.player + 168, g.reg(v0));
                p.copy(a1, s3);
                g.write<uint8_t>(p.player + 62, 0);
                p.word(v0, 5);
                g.write<uint8_t>(p.player + 102, 5);
                p.copy(a0, s4);
                PES6_CALL(0xA7EC90, 0xA815D8);
                p.word(v0, p.angle(24) + 1);
                g.write<uint16_t>(p.player + 24, g.reg(v0));
            }
            else
            {
                p.word(v0, 24);
                p.word(a1, -200);
                PES6_CALL(0xA99360, 0xA8514C);
                p.copy(a0, s4);
                p.word(a1, 256);
                PES6_CALL(0xA00960, 0xA85158);
                p.word(a0, p.info());
                PES6_CALL(0x207D10, 0xA85160);
                if (g.reg64(v0))
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x2084C0, 0xA878A8);
                    g.write<uint8_t>(p.player + 80, 0);
                    p.word(v0, 21);
                    g.write<uint16_t>(p.player + 24, 21);
                    PES6_BACK(0xA85430);
                }
                else
                {
                    p.copy(a0, s4);
                    PES6_CALL(0x930240, 0xA85170);
                }
            }
            p.copy(a0, s4);
            PES6_CALL(0xAABED0, 0xA85434);
            p.copy(a0, s4);
            PES6_CALL(0xA009E0, 0xA8543C);
            p.copy(a0, s4);
            p.word(a1, p.byte(77));
            PES6_CALL(0xADA160, 0xA85448);
            p.copy(a0, s4);
            p.word(a1, 7);
            PES6_CALL(0xA02250, 0xA85454);
            return p.finish(0xA87940);
        }

        // 27DA80. Reject players beyond 1.5 m. Replay eligibility, action,
        // frame and last touch select the response passed to the ball solver.
        Result contactMode(Guest &g)
        {
            Contest p{{g, 9, 16, 0, 2}};
            if (!p.enter()) return Result::Declined;
            p.copy(s4, a0);
            p.word(at, p.ballDistance() <= 384);
            const auto reject = [&] { return p.answer(0, 0x27E774); };
            if (!g.reg(at)) return reject();
            p.word(v0, p.ball());
            p.word(s5, g.read<uint32_t>(g.reg(v0) + 80));
            p.word(s6, g.read<uint16_t>(g.reg(v0) + 88));
            p.word(s3, 24);
            PES6_CALL(0x2DCA30, 0x27DAD8);
            if (g.reg64(v0))
            {
                PES6_CALL(0x8481D0, 0x27E12C);
                const bool restricted = g.reg64(v0);
                if (restricted) p.word(v0, g.read<int8_t>(0x8B142D));
                if (restricted && !g.reg64(v0))
                {
                    p.word(v1, p.id());
                    p.word(v0, p.id() == 1 ? 1 : 12);
                    if (p.id() != 1 && p.id() != 12) return reject();
                }
                PES6_BACK(0x27DAE8);
            }
            const auto actor = p.info();
            const auto clip = g.read<uint16_t>(actor + 48);
            const auto last = g.read<uint8_t>(0x591E19);
            const auto recent = [&] {
                p.f[0] = float(g.read<uint8_t>(0x5926E4));
                p.f[1] = g.read<float>(0x5926D8);
                return p.condition(FPU_C_OLE_S(p.f[1], p.f[0]));
            };
            const auto frame = [&](float limit, bool inclusive) {
                p.f[0] = limit;
                p.f[1] = g.read<float>(actor + 56);
                return p.condition(inclusive ? FPU_C_OLE_S(p.f[1], limit) : FPU_C_OLT_S(p.f[1], limit));
            };
            switch (p.actionClass())
            {
            case 32: case 31: case 66: case 41: case 42: case 30:
                p.word(s3, 21);
                break;
            case 135:
                p.word(s3, 20);
                break;
            case 34:
                if (p.angle(24) >= 2 || (recent() && p.id() != last)) break;
                if (frame(FPU_CVT_S_W(int32_t(p.value(152))), false)) break;
                if (frame(16, false) || p.id() == last) p.word(s3, 23);
                break;
            case 36: case 37:
                if (p.angle(24) >= 4 || (recent() && p.id() != last)) break;
                p.word(a0, p.id());
                if (p.id() != p.owner() && frame(12, true)) break;
                p.word(at, p.value(572) < 4096);
                if (!g.reg(at)) break;
                p.word(v1, actor);
                if (frame(12, false) || !frame(16, true))
                {
                    p.word(v0, last);
                    if (p.id() != last)
                    {
                        PES6_BACK(0x27DE60);
                        break;
                    }
                    PES6_BACK(0x27DD50);
                }
                p.word(s3, 23);
                break;
            case 38: case 39: case 40:
                if (g.read<uint8_t>(g.read<uint32_t>(actor + 4) + 13) >> 1)
                    if (frame(10, false) || p.id() == last) p.word(s3, 23);
                break;
            default:
                switch (clip)
                {
                case 852: case 454: case 840: case 845: case 841: case 839: case 835:
                case 836: case 837: case 828: case 831: case 825: case 746:
                    p.word(s3, 18);
                }
            }
            if (clip == 400) p.word(s3, 24);
            p.word(v1, clip);
            p.word(v0, 400);
            p.copy(a0, s4);
            PES6_CALL(0x27E780, 0x27DE74);
            return g.continueInOriginal(0x27DE7C);
        }

        // BA74A0. The referee tracks the current phase and ball, chooses
        // a running or stopping mode and blends a changed clip over eight
        // frames. Special gestures and a fresh steering decision use EE.
        Result refereeMovement(Guest &g)
        {
            Contest p{{g, 7}};
            if (!p.enter()) return Result::Declined;
            p.word(a1, 0);
            p.copy(s4, a0);
            PES6_CALL(0x973EC0, 0xBA74C8);
            p.word(v0, p.info());
            p.word(s6, g.read<uint16_t>(g.reg(v0) + 48));
            p.word(a0, 1);
            PES6_CALL(0x9E1C90, 0xBA74D8);
            const auto state = g.reg(v0) & 255;
            p.word(a0, state);
            switch (state)
            {
            case 10:
                p.word(a0, 4);
                p.word(v1, g.read<uint8_t>(0x5926FE));
                if (g.reg(v1) != 4) break;
                p.word(a0, 1);
                p.word(v1, g.read<uint8_t>(0x5926FD));
                if (g.reg(v1) != 1) break;
                p.copy(a0, s4);
                p.word(a1, 2);
                PES6_CALL(0x27A600, 0xBA7548);
                p.word(v0, 0x590000);
                p.word(a1, g.read<uint8_t>(0x591E4D));
                p.copy(a0, s4);
                PES6_CALL(0x27A5B0, 0xBA7558);
                break;
            case 5: case 12:
                p.word(v1, state);
                p.word(a1, 1);
                PES6_CALL(0xBF6280, 0xBA7568);
                if (g.reg64(v0) != g.reg64(a1)) p.word(v1, 16);
                p.copy(a0, s4);
                if (g.reg64(v0) == g.reg64(a1) || g.reg64(v0) == 16 || !g.reg64(v0))
                {
                    p.word(a1, 0);
                    PES6_CALL(0x27A600, 0xBA759C);
                }
                else PES6_CALL(0x27A600, 0xBA75AC);
                break;
            default:
                p.word(v1, state == 14 ? 14 : 10);
                p.copy(a0, s4);
                p.word(a1, 1);
                PES6_CALL(0x27A600, state == 14 ? 0xBA75CC : 0xBA75BC);
                break;
            }
            const auto phase = p.angle(24);
            const auto finish = [&]() -> Result {
                p.word(a0, p.info());
                p.word(v1, g.read<uint16_t>(g.reg(a0) + 48));
                if (g.reg(s6) != g.reg(v1))
                {
                    p.word(a1, 8);
                    PES6_CALL(0x207390, 0xBA8178);
                    PES6_BACK(0xBA7E78);
                }
                return p.finish(0xBA81A4);
            };
            p.word(a0, p.info());
            p.word(v1, phase == 0 ? 49 : phase);
            switch (phase)
            {
            case 0:
                PES6_CALL(0x209820, 0xBA76DC);
                p.word(a0, p.info());
                PES6_CALL(0x207BE0, 0xBA76E4);
                p.word(a1, p.byte(92) * 16);
                p.word(a0, 7342 - g.reg(a1));
                g.write(p.player + 88, g.reg(a0));
                g.write<uint8_t>(p.player + 94, 129);
                g.write<uint32_t>(p.player + 28, 0);
                if (g.read<uint8_t>(p.ball() + 98))
                {
                    g.write<uint8_t>(p.player + 98, 0);
                    g.write<uint16_t>(p.player + 24, 16);
                }
                return finish();
            case 48:
                PES6_CALL(0x209820, 0xBA7870);
                p.copy(a0, s4);
                p.word(a1, 0);
                PES6_CALL(0x979270, 0xBA787C);
                if (g.reg64(v0))
                {
                    g.write<uint8_t>(p.player + 98, 2 * g.read<uint8_t>(0x5926E4));
                    g.write<uint16_t>(p.player + 24, 49);
                }
                return finish();
            case 49:
                PES6_CALL(0x209820, 0xBA772C);
                p.word(a0, p.info());
                PES6_CALL(0x207BE0, 0xBA7734);
                PES6_CALL(0xB96680, 0xBA773C);
                return g.continueInOriginal(0xBA7744);
            case 50:
                PES6_CALL(0x209820, 0xBA763C);
                p.word(a0, p.info());
                PES6_CALL(0x207BE0, 0xBA7644);
                return g.continueInOriginal(0xBA764C);
            case 51:
                PES6_CALL(0x209820, 0xBA7C70);
                p.copy(a0, s4);
                PES6_CALL(0x930240, 0xBA7C78);
                return g.continueInOriginal(0xBA7C80);
            case 52:
                PES6_CALL(0x209820, 0xBA7DA4);
                p.copy(a0, s4);
                p.word(a1, 90);
                PES6_CALL(0xA9DFF0, 0xBA7DB0);
                return g.continueInOriginal(0xBA7DB8);
            case 64:
                p.copy(a0, s4);
                PES6_CALL(0x930240, 0xBA7E34);
                p.word(a0, p.info());
                PES6_CALL(0x207D10, 0xBA7E3C);
                if (g.reg64(v0))
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x208610, 0xBA7E4C);
                    p.word(a0, p.info());
                    p.word(a1, 4);
                    PES6_CALL(0x207390, 0xBA7E58);
                    g.write<uint16_t>(p.player + 24, 16);
                }
                return finish();
            case 16: break;
            default: return finish();
            }

            // Compare the old heading to the new target and to the ball's
            // predicted position. Preserve both rounded target coordinates.
            PES6_CALL(0x209820, 0xBA78A8);
            p.word(v0, 3);
            p.copy(a0, s4);
            g.write<uint8_t>(p.player + 102, 3);
            auto loadTarget = [&] {
                p.f[1] = std::bit_cast<float>(ps2::truncToInt(g.read<float>(p.player + 108)));
                p.f[0] = std::bit_cast<float>(ps2::truncToInt(g.read<float>(p.player + 112)));
                p.f[12] = FPU_CVT_S_W(std::bit_cast<int32_t>(p.f[1]));
                p.f[13] = FPU_CVT_S_W(std::bit_cast<int32_t>(p.f[0]));
            };
            loadTarget();
            PES6_CALL(0x9B3480, 0xBA78D0);
            p.word(s5, g.reg(v0) & 65535);
            p.copy(a0, s4);
            p.word(a1, 0);
            PES6_CALL(0xBA65E0, 0xBA78E0);
            p.word(v1, 4 * g.read<uint8_t>(0x5926DC));
            p.word(v0, p.ball() + g.reg(v1));
            p.truncate(s1, 1, g.read<float>(p.player + 108));
            p.truncate(s0, 0, g.read<float>(p.player + 112));
            p.f[12] = g.read<float>(g.reg(v0) + 1148);
            p.f[13] = g.read<float>(g.reg(v0) + 2940);
            p.copy(a0, s4);
            PES6_CALL(0x9B3480, 0xBA791C);
            p.word(s3, g.reg(v0) & 65535);
            p.copy(a0, s4);
            p.f[1] = std::bit_cast<float>(g.reg(s1));
            p.f[0] = std::bit_cast<float>(g.reg(s0));
            p.f[12] = FPU_CVT_S_W(int32_t(g.reg(s1)));
            p.f[13] = FPU_CVT_S_W(int32_t(g.reg(s0)));
            PES6_CALL(0x9B3480, 0xBA7938);
            p.copy(a1, s1);
            p.copy(a2, s0);
            p.word(s2, g.reg(v0) & 65535);
            p.copy(a0, s4);
            PES6_CALL(0x9B33A0, 0xBA794C);
            distanceArgument(p);
            PES6_CALL(0x1CD9E0, 0xBA7980);
            p.truncate(s1, 0, p.f[0]);
            p.word(at, int64_t(g.reg64(s1)) < 256);
            p.word(s0, g.reg(at));
            if (!g.reg(at))
            {
                p.word(v0, int32_t(p.speed()) < 4096);
                if (!g.reg(v0))
                {
                    p.copy(a0, s5);
                    p.copy(a1, s2);
                    PES6_CALL(0x9B30B0, 0xBA79BC);
                    p.word(v0, (g.reg(v0) & 65535) < 104);
                    if (!g.reg(v0)) p.word(s0, 2);
                }
            }

            // Within one metre or turning sharply at running speed, stop.
            if (g.reg(s0))
            {
                g.write<uint16_t>(p.player + 58, 0);
                p.word(a0, 1);
                g.write<uint8_t>(p.player + 98, 0);
                PES6_CALL(0x9E1C90, 0xBA7EEC);
                p.word(v1, g.reg(v0) & 255);
                p.word(v0, g.reg(v1) == 1 ? p.ballBearing() : p.heading());
                g.write<uint16_t>(p.player + 44, g.reg(v0));
                p.copy(a1, v0);
                p.copy(a0, s4);
                PES6_CALL(0x97A6D0, 0xBA7F18);
                p.word(v1, 48);
                g.write<uint16_t>(p.player + 24, 48);
                PES6_BACK(0xBA7E68);
                return finish();
            }
            p.word(a0, 1);
            PES6_CALL(0x9E1C90, 0xBA79E0);
            const auto flow = g.reg(v0) & 255;
            if (flow == 10 || flow == 12 || flow == 14)
                return g.continueInOriginal(0xBA79E8);
            p.word(a0, flow);
            p.word(a1, 1);
            if (flow != 1)
            {
                p.word(v1, 10);
                p.word(v0, 12);
            }
            PES6_CALL(0xB96680, 0xBA7B54);
            if (g.reg64(v0) || !p.byte(62)) return g.continueInOriginal(0xBA7B5C);

            // Reuse a still valid direction. Speed decreases with +5C.
            const auto mode = p.angle(58);
            p.word(v1, mode);
            p.copy(a0, s4);
            p.copy(a1, s2);
            switch (mode)
            {
            case 0: case 3: case 4:
                p.copy(a2, s3);
                p.copy(t0, s1);
                p.word(v0, mode == 4 ? 5376 : 6400);
                p.word(v1, 12 * p.byte(92));
                p.word(a3, g.reg(v0) - g.reg(v1));
                if (mode == 4) PES6_CALL(0xAA8B90, 0xBA7C48);
                else PES6_CALL(0xAA74B0, 0xBA7BF0);
                break;
            case 6: case 10:
                p.word(v0, mode);
                p.copy(a2, s3);
                if (mode == 6) PES6_CALL(0xAA5D60, 0xBA7C04);
                else PES6_CALL(0xAA3980, 0xBA7C18);
                break;
            default:
                p.word(v0, mode == 8 ? 8 : 3);
                p.word(a2, 701);
                PES6_CALL(0xAA4A30, 0xBA7C60);
            }
            return finish();
        }

        // A1DF80, after the cached intercept probe in reassignChasers.
        // The keeper and the first chaser have dedicated checks. Only the
        // second chaser repeats the point search on his assigned tick.
        Result reassignAtIntercept(Guest &g)
        {
            Contest p{{g, 9, 48, 208, 5, 16}, g.reg(s4)};
            const auto keep = [&] { return p.answer(1, 0xA1FE78); };
            const auto ball = p.ball();
            p.word(v0, ball);
            p.word(v1, g.read<uint8_t>(ball + 103));
            if (g.reg(v1)) return keep();
            p.word(s1, g.read<uint8_t>(ball + 104));
            const auto last = g.read<uint8_t>(0x591E19);
            p.word(a0, 255);
            p.word(a1, last);
            p.word(v1, 1);
            if (last == 255) PES6_BACK(0xA1DFF4);
            else
            {
                p.word(a2, p.side());
                p.word(a1, p.slot(last));
                p.word(a0, g.reg(a1) * 576);
                p.word(v1, p.side() != g.read<uint8_t>(0x58E5B0 + g.reg(a0) + 19));
            }
            if (!g.reg(v1))
            {
                p.word(v1, g.read<uint32_t>(ball + 80));
                p.word(at, int64_t(g.reg64(v1)) < 10241);
                if (!g.reg(at))
                {
                    p.word(a0, g.read<uint16_t>(ball + 132));
                    if (g.reg(a0) == 4)
                    {
                        p.word(a0, p.actionClass());
                        if (g.reg(a0) != 27 && g.reg(a0) != 22)
                        {
                            p.word(v1, 22);
                            return keep();
                        }
                    }
                }
            }
            p.word(a2, p.id());
            if (p.id() == 1 || p.id() == 12)
            {
                p.word(v1, p.id());
                p.copy(a0, s4);
                PES6_CALL(0x997EB0, 0xA1E35C);
                if (!g.reg64(v0)) return keep();
                return g.continueInOriginal(0xA1E364);
            }
            p.word(a0, p.side() * 2);
            p.word(v1, g.read<uint8_t>(0x591E4F + g.reg(a0)));
            if (p.id() == g.reg(v1))
            {
                p.copy(a0, s4);
                PES6_CALL(0xB27440, 0xA1E960);
                if (!g.reg64(v0)) return keep();
                return g.continueInOriginal(0xA1E968);
            }
            p.word(v1, g.read<uint8_t>(0x591E50 + g.reg(a0)));
            if (p.id() != g.reg(v1)) return keep();
            p.word(v1, g.read<uint8_t>(0x5926F4));
            p.word(a0, 0x590000);
            p.f[1] = g.read<float>(0x5926D8);
            p.f[0] = float(g.reg(v1));
            if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0]))) return keep();
            const auto period = g.read<uint8_t>(0x5926E4);
            const auto tick = g.read<uint32_t>(0x591DC4);
            p.word(a1, period);
            p.word(a0, period ? p.id() % period : p.id());
            g.ctx()->lo = int32_t(period ? tick / period : ~0u);
            g.ctx()->hi = int32_t(period ? tick % period : tick);
            p.move(v1, g.ctx()->hi);
            if (g.reg64(a0) != g.reg64(v1)) return keep();
            p.word(a0, 32767);
            p.word(v1, g.read<uint32_t>(0x591F38));
            if (g.reg(v1) == 32767) return keep();

            p.word(v1, 0x590000);
            p.word(a1, 0);
            p.word(a2, 2);
            g.write(ball + 5204, g.read<float>(0x59227C));
            p.f[0] = g.read<float>(0x592280);
            g.write(ball + 5212, p.f[0]);
            p.f[12] = g.read<float>(ball + 5204);
            p.f[13] = g.read<float>(ball + 5212);
            p.copy(a0, s4);
            PES6_CALL(0x985770, 0xA1E148);
            return g.continueInOriginal(0xA1E150);
        }

        // A2C514, after the team phase query in chaseTransition. Check
        // cover in our half and close-down angles before the timing test.
        Result chaseInZone(Guest &g)
        {
            Contest p{{g, 9}, g.reg(s4)};
            const auto challenge = [&] {
                p.word(v1, 4);
                g.write<uint8_t>(p.player + 22, 15);
                g.write<uint16_t>(p.player + 24, 4);
                return p.answer(1, 0xA2D760);
            };
            const auto approach = [&](uint32_t site) {
                p.copy(a0, s4);
                if (!g.call(0xAF6840, site)) return Result::Resumed;
                return p.answer(g.reg(v0) & 255, 0xA2D760);
            };
            const auto towardGoal = [&](bool reverse) {
                const auto sign = g.read<int16_t>(p.player + 20);
                p.word(v1, sign);
                p.word(v0, reverse ? 0xC6526400 : -sign);
                p.copy(a0, s4);
                p.f[0] = std::bit_cast<float>(reverse ? 0xC6526400u : 0x46526400u);
                p.f[1] = FPU_CVT_S_W(reverse ? sign : -sign);
                p.f[13] = 0;
                p.f[12] = ps2::mul(p.f[0], p.f[1]);
            };

            p.word(v0, g.reg(v0) & 255);
            p.word(at, g.reg(v0) < 5);
            if (g.reg(at))
            {
                p.copy(a0, s4);
                PES6_CALL(0x98F7E0, 0xA2C524);
                if (g.reg64(v0))
                {
                    p.copy(a0, s4);
                    p.word(a1, 0x400000);
                    PES6_CALL(0x9909D0, 0xA2C538);
                    if (g.reg64(v0))
                    {
                        p.truncate(s0, 0, g.read<float>(p.ball() + 24));
                        if (int64_t(g.reg64(s0)) <= 0) p.word(s0, 0u - g.reg(s0));
                        towardGoal(false);
                        PES6_CALL(0x9B3480, 0xA2C58C);
                        p.word(v1, int32_t(g.reg(s0)) / 4 + 6144);
                        p.copy(a1, v0);
                        p.word(v0, 0xACE0000);
                        p.copy(a0, s4);
                        p.word(a2, g.reg(v1) & 65535);
                        p.word(t0, 2);
                        p.word(a3, 0xACE8370);
                        PES6_CALL(0x990590, 0xA2C5BC);
                        p.word(v0, g.reg(v0) & 255);
                        p.word(at, g.reg(v0) < 2);
                        if (g.reg(at)) p.word(s5, 1);
                    }
                }
            }
            p.word(v0, g.read<uint8_t>(0xCB53C5));
            if (!g.reg(v0)) p.word(s5, 1);
            p.copy(a0, s4);
            PES6_CALL(0x990DB0, 0xA2C5EC);
            if (!g.reg64(v0))
            {
                if (g.reg64(s5)) return approach(0xA2D04C);
                PES6_BACK(0xA2C5FC);
            }
            p.word(v0, p.controlState());
            if (!g.reg(v0)) return approach(0xA2D05C);
            towardGoal(true);
            PES6_CALL(0x9B3480, 0xA2C62C);
            p.word(fp, g.reg(v0) & 65535);
            p.f[1] = g.read<float>(0x5926D8);
            p.word(v0, g.read<uint8_t>(0x5926EC));
            p.f[0] = float(g.reg(v0));
            if (!p.condition(FPU_C_OLT_S(p.f[1], p.f[0])) && p.byte(72))
            {
                p.word(v1, int32_t(p.value(164)) / 8);
                p.word(v0, g.reg(v1) + 256 + 4 * (g.reg(s2) & 255));
                p.word(a0, p.ballDistance());
                p.word(at, g.reg64(a0) < g.reg64(v0));
                if (g.reg(at))
                {
                    const auto owner = p.owner();
                    if (!owner)
                    {
                        p.word(v0, p.ball());
                        p.word(a0, g.read<uint16_t>(g.reg(v0) + 88));
                        PES6_BACK(0xA2C75C);
                    }
                    else
                    {
                        const auto record = p.record(owner);
                        p.word(v1, g.read<uint32_t>(record + 28));
                        p.word(a0, g.read<uint16_t>(record + 38));
                        if (!g.reg(v1) && !g.read<uint8_t>(0xCB5308)) return challenge();
                        p.word(v0, g.read<uint32_t>(p.ball() + 80));
                        if (!g.reg(v0)) return challenge();
                        if (!g.reg(v1))
                        {
                            p.word(v0, p.speed());
                            if (!g.reg(v0)) return challenge();
                        }
                    }
                    p.copy(a1, s3);
                    PES6_CALL(0x9B30B0, 0xA2C75C);
                    if ((g.reg(v0) & 65535) >= 96) return challenge();
                }
            }
            const auto teammate = g.read<uint8_t>(0x591E50 + 2 * p.side());
            p.word(a0, 576 * p.slot(teammate));
            p.word(s5, 0x58E5B0 + g.reg(a0));
            auto level = g.read<uint8_t>(0x591BBC);
            p.word(s0, 0);
            if (p.controlState() == 2)
            {
                p.word(at, level < 2);
                if (level < 2) level = 2;
            }
            p.word(s2, level);
            p.word(s7, p.value(164));
            const auto delay = g.read<uint16_t>(0xCAADD0 + 2 * level);
            const auto scale = g.read<uint8_t>(0x591BE4);
            p.word(v1, delay);
            p.product(scale, delay);
            p.word(v0, scale * delay);
            p.word(a0, g.reg(v0) & 65535);
            PES6_CALL(0x2AE670, 0xA2C828);
            return g.continueInOriginal(0xA2C830);
        }

        // 908560. Decide the initial off-ball run level. The second random
        // draw supplies a tick threshold. The later role-specific tuning
        // reads the mode and counters left by these gates.
        Result runLevel(Guest &g)
        {
            Contest p{{g, 4, 16, 0, 2}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0x90AD40); };
            p.copy(s1, a0);
            p.copy(s0, a1);
            const auto sign = g.read<int16_t>(p.player + 20);
            p.word(v0, sign);
            p.f[0] = std::bit_cast<float>(int32_t(sign));
            p.f[20] = FPU_CVT_S_W(sign);
            PES6_CALL(0xC26720, 0x908590);
            if (g.reg64(v0)) return finish();
            p.copy(a0, s1);
            PES6_CALL(0xA1B990, 0x9085A0);
            if (g.reg64(v0)) return finish();
            p.copy(a0, s1);
            PES6_CALL(0xC26720, 0x9085B0);
            if (!g.reg64(v0))
            {
                p.word(a0, 8);
                PES6_CALL(0xBBB8C0, 0x9085C0);
                p.word(at, int64_t(g.reg64(v0)) < 33);
                p.word(a0, 8);
                if (g.reg(at))
                {
                    PES6_CALL(0xBBB8C0, 0x9085D4);
                    p.word(v1, 0x5926DC);
                    p.word(v0, g.read<uint8_t>(g.reg(v1) + g.reg(v0)));
                }
                else
                {
                    PES6_CALL(0xBBB8C0, 0x9085F0);
                    p.copy(a0, v0);
                    PES6_CALL(0x2AE670, 0x9085F8);
                }
                p.word(v1, g.read<uint8_t>(0xCB52C8));
                p.word(at, int64_t(g.reg64(v1)) < int64_t(g.reg64(v0)));
                if (g.reg(at))
                {
                    p.copy(a0, s1);
                    PES6_CALL(0x98F7E0, 0x908614);
                    if (!g.reg64(v0))
                    {
                        p.word(a1, p.team());
                        p.word(a0, g.read<uint8_t>(0x591E67 + p.team()));
                        bool close = g.reg(a0) == 1;
                        if (!close)
                        {
                            p.word(a0, 4 * p.side());
                            p.f[1] = g.read<float>(0x591E90 + g.reg(a0));
                            p.truncate(v1, 0, ps2::sub(g.read<float>(p.player + 224), p.f[1]));
                            if (int64_t(g.reg64(v1)) <= 0) p.word(v1, 0u - g.reg(v1));
                            close = int64_t(g.reg64(v1)) < 4096;
                            p.word(at, close);
                        }
                        if (close)
                        {
                            p.word(v1, 1);
                            g.write<uint8_t>(p.player + 0x201, 1);
                            return finish();
                        }
                    }
                }
            }
            p.copy(a0, s1);
            PES6_CALL(0xC26720, 0x90869C);
            if (g.reg64(v0) && p.byte(0x201) < 4)
            {
                p.word(at, 1);
                p.word(v1, 4);
                g.write<uint8_t>(p.player + 0x201, 4);
                return finish();
            }
            return g.continueInOriginal(0x9086A4);
        }

        // A11DD0. Continue a mirrored turn, brake toward a close heading,
        // or request a new turn clip. One revolution is 65536 heading units.
        Result turnToHeading(Guest &g)
        {
            Contest p{{g, 4}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](bool active) { return p.answer(active, 0xA121A8); };
            const auto request = [&](unsigned id, int start, int blend, uint32_t site, uint32_t commit) {
                p.word(a0, p.info());
                p.word(a1, id);
                p.word(a2, start);
                if (!g.call(0x209A00, site)) return false;
                p.word(a0, p.info());
                p.word(a1, blend);
                return g.call(0x207390, commit);
            };
            const auto steps = [&](uint32_t site) {
                const auto actor = p.info();
                p.word(v1, 4 * g.read<uint16_t>(actor + 48));
                const auto bank = g.read<uint32_t>(g.reg(gp) - 32420);
                p.word(v0, g.read<uint32_t>(bank + g.reg(v1) + 12248));
                p.f[12] = g.read<float>(actor + 40);
                p.word(a0, g.reg(v0) - 2);
                return g.call(0x9F4DC0, site);
            };
            const auto turnRate = [&](int32_t gap, int32_t count) {
                g.ctx()->lo = count ? gap / count : -1;
                g.ctx()->hi = count ? gap % count : gap;
                p.move(v0, g.ctx()->lo);
                g.write<uint16_t>(p.player + 56, g.reg(v0));
            };
            p.copy(s3, a0);
            p.copy(s2, a1);
            p.copy(s1, a2);
            PES6_CALL(0xB29CB0, 0xA11DF0);
            if (g.reg64(v0))
            {
                p.word(a0, 0x5E3934);
                PES6_CALL(0xB2A340, 0xA11FC0);
                p.word(v1, 4);
                if (g.reg64(v0) != 4) return answer(false);
                PES6_BACK(0xA11E00);
            }
            if (!p.speed())
            {
                p.word(v0, p.heading());
                g.write<uint16_t>(p.player + 66, g.reg(v0));
                PES6_BACK(0xA11E0C);
            }
            const auto clip = g.read<uint16_t>(p.info() + 48);
            p.word(v1, clip);
            p.word(v0, 898);
            if (clip >= 897 && clip <= 899)
            {
                // MOVN copies the upper half too, still visible after a0 is
                // overwritten with the player pointer.
                const bool mirror = g.read<uint8_t>(p.info() + 45);
                p.word(a1, g.read<uint8_t>(p.info() + 45));
                p.word(v1, -1);
                if (mirror) SET_GPR_VEC(g.ctx(), a0, g.reg128(v1));
                p.product(p.angle(56), mirror ? -1 : 1);
                p.word(v1, g.ctx()->lo & 65535);
                p.word(v0, p.heading() - g.reg(v1));
                p.copy(a0, s3);
                g.write<uint16_t>(p.player + 38, g.reg(v0));
                PES6_CALL(0x930240, 0xA11E68);
                p.word(a0, p.info());
                PES6_CALL(0x207D10, 0xA11E70);
                if (g.reg64(v0))
                {
                    if (!request(0, 0, 4, 0xA11FE8, 0xA11FF4)) return Result::Resumed;
                    g.write<uint32_t>(p.player + 28, 0);
                    PES6_BACK(0xA11E80);
                }
                p.word(a0, p.angle(52));
                p.copy(a1, s2);
                PES6_CALL(0x9B30B0, 0xA11E84);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 32);
                if (g.reg(at)) return answer(true);
            }

            p.word(a0, p.heading());
            p.copy(a1, s2);
            PES6_CALL(0x9B3070, 0xA11EA8);
            const auto gap = g.reg(v0) & 65535;
            p.word(s0, gap);
            p.word(at, gap <= 6144);
            bool brake = g.reg(at);
            if (!brake)
            {
                p.word(v0, p.owner());
                if (!g.reg(v0))
                {
                    p.word(v1, 0x590000);
                    p.word(v0, g.read<uint8_t>(0x5926E8));
                    p.f[0] = float(g.reg(v0));
                    p.f[1] = g.read<float>(0x5926D8);
                    if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0])))
                    {
                        p.word(at, gap <= 16384);
                        brake = g.reg(at);
                    }
                }
            }
            if (brake)
            {
                if (g.reg64(s1))
                {
                    p.word(a0, p.info());
                    const auto id = g.read<uint16_t>(g.reg(a0) + 48);
                    p.word(v1, id);
                    if (id && id != 274 && id != 25)
                    {
                        p.word(v0, 25);
                        if (!request(0, 0, 6, 0xA11F70, 0xA11F7C)) return Result::Resumed;
                    }
                }
                p.word(v0, g.read<uint32_t>(g.reg(gp) - 32420));
                p.word(v1, 0x44800000);
                p.f[1] = 1024;
                p.truncate(a1, 0, ps2::mul(p.f[1], g.read<float>(g.reg(v0))));
                p.copy(a0, s3);
                PES6_CALL(0xB00970, 0xA11FA0);
                if (!p.speed())
                {
                    p.word(v0, p.heading());
                    g.write<uint16_t>(p.player + 40, g.reg(v0));
                    PES6_BACK(0xA11FB4);
                }
                return answer(false);
            }

            const auto delta = uint16_t(g.reg(s2) - p.heading());
            p.word(v1, delta <= 32768);
            p.word(at, gap < 24576);
            g.write<uint8_t>(p.info() + 45, g.reg(v1));
            g.write<uint16_t>(p.player + 52, g.reg(s2));
            if (gap >= 24576)
            {
                p.word(v0, p.info());
                p.word(a0, p.info());
                p.word(a1, 898);
                p.word(a2, 8);
                PES6_CALL(0x209A00, 0xA120A4);
                p.word(a2, g.read<uint8_t>(p.info() + 45));
                p.word(v1, -1);
                if (g.reg(a2)) SET_GPR_VEC(g.ctx(), a0, g.reg128(v1));
                p.word(v1, g.reg(a2) ? uint16_t(-10240) : 10240);
                p.word(v0, p.heading() - g.reg(v1));
                g.write<uint16_t>(p.player + 38, g.reg(v0));
                p.word(a0, p.info());
                p.word(a1, 4);
                PES6_CALL(0x207390, 0xA120E0);
                p.copy(a0, s3);
                p.word(a1, 180);
                PES6_CALL(0xA9DFF0, 0xA120EC);
                g.write<uint16_t>(p.player + 56, g.reg(v0));
                PES6_BACK(0xA12094);
            }
            else if (gap >= 12288)
            {
                p.word(v0, 0);
                if (!request(899, 0, 4, 0xA12050, 0xA1205C)) return Result::Resumed;
                if (!steps(0xA12080)) return Result::Resumed;
                turnRate(gap, int32_t(g.reg(v0)));
            }
            else
            {
                p.word(v0, 1);
                if (!request(897, 0, 4, 0xA12100, 0xA1210C)) return Result::Resumed;
                p.word(v0, p.info());
                p.word(a0, 50);
                p.word(s0, g.reg(v0) + 40);
                PES6_CALL(0xBBB8C0, 0xA1211C);
                p.word(v1, g.reg(v0) + 100);
                p.word(v0, 0x42C80000);
                p.f[2] = FPU_CVT_S_W(int32_t(g.reg(v1)));
                p.f[1] = ps2::mul(g.read<float>(g.reg(s0)), p.f[2]);
                p.f[0] = g.fdiv(p.f[1], 100);
                g.write(g.reg(s0), p.f[0]);
                if (!steps(0xA12168)) return Result::Resumed;
                p.copy(s0, v0);
                p.word(a0, p.heading());
                p.copy(a1, s2);
                PES6_CALL(0x9B3070, 0xA12178);
                turnRate(g.reg(v0) & 65535, int32_t(g.reg(s0)));
                PES6_BACK(0xA12094);
            }
            return answer(true);
        }

        // C552F0. Refine the keeper point relative to goal, the marked
        // attacker and the ball. Modes 21..25 use different depth and width.
        Result adjustKeeperPoint(Guest &g)
        {
            Contest p{{g, 7, 16, 0, 3}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            p.copy(s6, a2);
            p.copy(s4, a0);
            p.copy(s3, a1);
            const auto finish = [&] { return p.finish(0xC55C3C); };
            p.word(v0, p.owner());
            if (g.reg(v0))
            {
                PES6_CALL(0xA09950, 0xC55338);
                if (!g.reg64(v0))
                {
                    p.word(a1, p.slot(p.owner()));
                    p.word(a0, 576 * g.reg(a1));
                    p.word(v1, g.read<uint32_t>(0x58E5B0 + g.reg(a0) + 276));
                    p.word(at, g.reg64(v1) < 512);
                    if (g.reg(at))
                    {
                        p.word(v1, p.ballDistance());
                        p.word(at, g.reg64(v1) < 512);
                        if (g.reg(at))
                        {
                            // Both players within two metres. Extrapolate one step.
                            for (unsigned axis : {0, 8})
                            {
                                p.word(v1, p.ball());
                                f[1] = g.read<float>(p.player + 224 + axis);
                                f[0] = ps2::add(f[1], g.read<float>(p.player + 240 + axis));
                                g.write(g.reg(v1) + 5204 + axis, f[0]);
                            }
                            return finish();
                        }
                    }
                }
            }

            f[20] = g.read<float>(p.ball() + 5212);
            f[22] = g.read<float>(p.ball() + 5204);
            p.word(a0, 0x58E5B0);
            p.word(a1, 576 * p.slot(p.byte(469)));
            p.word(s2, g.reg(a0) + g.reg(a1));
            const auto attacker = g.reg(s2);
            const auto sign = g.read<int16_t>(p.player + 20);
            const auto goalDir = [&] { return p.angle(42); };
            p.word(v1, sign);
            p.word(v0, 0xC63E6400);
            f[0] = std::bit_cast<float>(g.reg(v0));
            f[1] = ps2::mul(FPU_CVT_S_W(sign), f[22]);
            bool nearAxis = false;
            if (!p.condition(FPU_C_OLT_S(f[1], f[0])))
            {
                p.word(a1, p.ballBearing());
                p.word(a0, goalDir());
                PES6_CALL(0x9B30B0, 0xC55860);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) < 49);
                nearAxis = g.reg(at);
                if (!nearAxis) PES6_BACK(0xC55448);
            }
            p.word(v1, sign);
            p.word(v0, nearAxis ? 0xC6506400 : 0xC6516400);
            f[0] = std::bit_cast<float>(g.reg(v0));
            f[1] = FPU_CVT_S_W(sign);
            f[21] = ps2::mul(f[0], f[1]);
            if (nearAxis) PES6_BACK(0xC55468);
            f[13] = 0;
            f[14] = f[22];
            f[15] = f[20];
            f[12] = f[21];
            PES6_CALL(0x9B34C0, 0xC55474);
            p.word(a0, goalDir());
            p.word(s0, g.reg(v0) & 65535);
            p.copy(a1, s0);
            PES6_CALL(0x9B3070, 0xC55484);
            p.word(v1, goalDir());
            p.copy(a1, s0);
            p.word(a2, (g.reg(v0) & 65535) >> 2);
            p.word(v0, goalDir() + 32768);
            p.word(a0, g.reg(v0) & 65535);
            PES6_CALL(0x9B32D0, 0xC554A8);
            p.word(a0, goalDir());
            p.word(s1, g.reg(v0) & 65535);
            p.copy(a1, s1);
            PES6_CALL(0x9B3070, 0xC554B8);
            p.word(s0, g.reg(v0) & 65535);

            // Compare the attacker's direction with both sides of the goal.
            for (int side : {1, -1})
            {
                p.copy(a0, s2);
                p.word(v0, side > 0 ? 0x45128000 : 0xC5128000);
                f[13] = std::bit_cast<float>(g.reg(v0));
                f[12] = f[21];
                PES6_CALL(0x9B3480, side > 0 ? 0xC554D4 : 0xC554FC);
                p.word(a0, g.read<uint16_t>(attacker + 38));
                p.copy(a1, v0);
                PES6_CALL(0x9B30B0, side > 0 ? 0xC554E0 : 0xC55508);
                if (side > 0) p.word(s5, g.reg(v0) & 65535);
            }
            p.word(a0, p.ball());
            p.word(v1, g.read<uint32_t>(g.reg(a0) + 80));
            p.word(at, int64_t(g.reg64(v1)) < 6145);
            p.word(a1, g.reg(v0) & 65535);
            int bias = 0;
            if (!g.reg(at))
            {
                p.word(v0, g.reg(s5) < 56);
                if (!g.reg(v0))
                {
                    p.copy(v0, a1);
                    p.word(at, g.reg(v0) < 45);
                    if (g.reg(at)) bias = -128;
                }
                if (!bias)
                {
                    PES6_BACK(0xC55524);
                    p.word(at, 0);
                    p.word(v0, g.reg(a1) < 56);
                    if (!g.reg(v0))
                    {
                        p.copy(v0, s5);
                        p.word(at, g.reg(v0) < 45);
                        if (g.reg(at)) bias = 128;
                    }
                }
            }
            if (!bias)
            {
                p.word(v0, goalDir() + 32768);
                p.copy(a1, s1);
                p.word(a2, 1024);
                p.word(a0, g.reg(v0) & 65535);
                PES6_CALL(0x9B32D0, 0xC5592C);
                p.word(s1, g.reg(v0) & 65535);
            }
            f[0] = 0;
            f[1] = g.read<float>((bias ? g.reg(a0) : p.ball()) + 24);
            const int lateral = (p.condition(FPU_C_OLT_S(f[1], f[0])) ? -1 : 1) * int(g.reg(s0));
            p.product(0x2AAAAAAB, lateral);
            p.word(v1, lateral < 0);
            p.word(v0, lateral / 96 + bias);
            f[0] = std::bit_cast<float>(g.reg(v0));
            f[20] = FPU_CVT_S_W(int32_t(g.reg(v0)));
            if (bias != 128) PES6_BACK(0xC555AC);
            p.word(a1, goalDir());
            p.copy(a0, s1);
            p.word(a2, 14336);
            PES6_CALL(0x9B32D0, 0xC555B4);
            p.word(s0, g.reg(v0) & 65535);
            p.copy(a0, s2);
            PES6_CALL(0xA9BA00, 0xC555C0);
            f[0] = std::bit_cast<float>(g.reg(v0));
            f[12] = FPU_CVT_S_W(int32_t(g.reg(v0)));
            PES6_CALL(0x1CD9E0, 0xC555CC);
            p.truncate(s1, 0, f[0]);
            const auto mode = g.reg(s6) & 255;
            const auto depth = int32_t(g.reg(s3));
            p.word(v1, mode);
            auto placeX = [&](uint32_t site, int reach) {
                p.copy(a0, s0);
                p.word(a1, reach);
                if (!g.call(0xBBB990, site)) return false;
                f[0] = ps2::add(f[21], FPU_CVT_S_W(int32_t(g.reg(v0))));
                g.write(p.ball() + 5204, f[0]);
                return true;
            };
            // Keep the high word of scaled products at the call boundary.
            const auto scaled = [&](int32_t factor, int32_t value, int shift) {
                p.product(factor, value);
                p.word(v1, value < 0);
                p.word(v0, int32_t(g.ctx()->hi) >> shift);
                return g.reg(v0) + g.reg(v1);
            };
            switch (mode)
            {
            case 21:
                if (!placeX(0xC55640, scaled(0x55555556, depth, 0))) return Result::Resumed;
                p.word(v0, p.ball());
                break;
            case 23:
            {
                p.word(v0, 23);
                p.copy(a0, s2);
                PES6_CALL(0xA9C660, 0xC556AC);
                p.word(v1, p.id());
                p.copy(a1, v0);
                p.word(v0, attacker + 2 * p.id());
                p.word(a0, g.read<uint16_t>(g.reg(v0) + 296));
                PES6_CALL(0x9B3070, 0xC556C4);
                p.copy(s3, v0);
                p.word(v0, p.value(344 + 4 * g.read<uint8_t>(attacker)));
                distanceArgument(p);
                PES6_CALL(0x1CD9E0, 0xC55710);
                p.truncate(a1, 0, f[0]);
                p.copy(a0, s3);
                PES6_CALL(0xBBB990, 0xC55720);
                p.word(v1, g.reg(s1) - 640);
                p.word(at, int64_t(g.reg64(v1)) < int64_t(g.reg64(v0)));
                if (g.reg(at)) p.word(s3, 640);
                else
                {
                    const auto lead = g.reg(s1) - g.reg(v0);
                    p.word(s1, scaled(0x51EB851F, 95 * lead, 5));
                    p.copy(a0, s4);
                    PES6_CALL(0xA9B980, 0xC559C4);
                    p.word(at, int64_t(g.reg64(v0)) <= 0x900000);
                    if (!g.reg(at)) p.word(s1, scaled(0x66666667, 9 * g.reg(s1), 2));
                    p.copy(a0, s1);
                    p.word(a1, 512);
                    PES6_CALL(0xA1FE80, 0xC55A0C);
                    p.copy(s3, v0);
                    PES6_BACK(0xC5573C);
                }
                if (!placeX(0xC55740, int32_t(g.reg(s3)))) return Result::Resumed;
                p.word(v0, p.ball());
                break;
            }
            case 24:
                p.word(v0, depth < 0 ? depth + 1 : 24);
                if (!placeX(0xC55774, depth / 2)) return Result::Resumed;
                p.word(s3, scaled(0x51EB851F, 60u * depth, 5));
                break;
            case 25:
                p.word(s3, scaled(0x66666667, 8u * depth, 2));
                if (!placeX(0xC557E8, int32_t(g.reg(s3)))) return Result::Resumed;
                p.word(v0, p.ball());
                break;
            default:
                p.word(v0, depth < 0 ? depth + 7 : mode == 22 ? 22 : 21);
                if (!placeX(0xC55678, depth / 8)) return Result::Resumed;
                p.word(v1, p.ball());
                p.word(v0, depth / 2);
                p.copy(s3, v0);
            }
            p.copy(a1, s3);
            p.copy(a0, s0);
            PES6_CALL(0xBBB9C0, 0xC5580C);
            p.word(v1, p.ball());
            p.copy(a1, s2);
            p.copy(a0, s4);
            f[0] = ps2::add(f[20], FPU_CVT_S_W(int32_t(g.reg(v0))));
            g.write(g.reg(v1) + 5212, f[0]);
            PES6_CALL(0x9B9AE0, 0xC5582C);
            p.word(s1, g.reg(v0) & 65535);
            p.word(v1, p.owner());
            if (!g.reg(v1)) return finish();

            p.copy(a0, s4);
            PES6_CALL(0xA09950, 0xC55A1C);
            p.word(v1, 1);
            if (g.reg64(v0) == 1)
            {
                p.copy(v1, s1);
                p.word(at, g.reg(v1) < 13);
                if (g.reg(at))
                {
                    // Aligned with the ball. Stay at least 70% of the
                    // keeper-to-goal distance away from the goal centre.
                    p.truncate(a1, 0, f[21]);
                    p.copy(a0, s4);
                    p.word(a2, 0);
                    PES6_CALL(0x9B33A0, 0xC55A4C);
                    distanceArgument(p);
                    PES6_CALL(0x1CD9E0, 0xC55A84);
                    p.word(v0, p.ball());
                    p.truncate(s1, 0, f[0]);
                    f[1] = g.read<float>(p.ball() + 5212);
                    f[0] = ps2::sub(0, f[1]);
                    f[2] = ps2::sub(f[21], g.read<float>(p.ball() + 5204));
                    g.ctx()->f_acc = ps2::mul(f[0], f[0]);
                    f[12] = ps2::add(g.ctx()->f_acc, ps2::mul(f[2], f[2]));
                    PES6_CALL(0x1CD9E0, 0xC55AB4);
                    p.truncate(a1, 0, f[0]);
                    const auto n = int32_t(g.reg(s1) * 70);
                    p.product(0x51EB851F, n);
                    p.word(a0, n < 0);
                    p.word(v1, int32_t(g.ctx()->hi) >> 5);
                    p.word(s1, g.reg(v1) + g.reg(a0));
                    p.word(at, int64_t(g.reg64(a1)) < int64_t(g.reg64(s1)));
                    if (g.reg(at))
                    {
                        if (!placeX(0xC55B08, int32_t(g.reg(s1)))) return Result::Resumed;
                        p.word(v0, p.ball());
                        p.copy(a0, s0);
                        p.copy(a1, s1);
                        PES6_CALL(0xBBB9C0, 0xC55B28);
                        p.word(v1, p.ball());
                        f[0] = FPU_CVT_S_W(int32_t(g.reg(v0)));
                        g.write(g.reg(v1) + 5212, f[0]);
                    }
                }
            }
            PES6_BACK(0xC55844);
            p.word(v1, p.owner());
            if (!g.reg(v1)) return finish();
            p.copy(a0, s4);
            PES6_CALL(0xA09950, 0xC55B44);
            if (g.reg64(v0)) return finish();
            // Quantise the point on a 64 by 256 grid, using signed remainder.
            for (unsigned axis : {0, 8})
            {
                const auto pos = p.ball() + 5204 + axis;
                const auto value = ps2::add(g.read<float>(pos), axis ? 128.f : 32.f);
                p.word(a1, pos);
                p.word(a0, ps2::truncToInt(value));
                p.word(v1, int32_t(g.reg(a0)) % (axis ? 256 : 64));
                f[axis ? 1 : 2] = FPU_CVT_S_W(int32_t(g.reg(v1)));
                f[axis ? 0 : 1] = ps2::sub(value, f[axis ? 1 : 2]);
                g.write(pos, f[axis ? 0 : 1]);
            }
            PES6_BACK(0xC55854);
            return finish();
        }

        // 9DA300. Choose the reference point and one of the keeper's modes
        // 21..25. The two side lists use the same fallback player (slot 1).
        Result chooseKeeperMode(Guest &g)
        {
            Contest p{{g, 7, 16, 0, 2}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            p.copy(s2, a0);
            p.copy(s1, a1);
            const auto phase = [&] { return g.read<uint16_t>(p.ball() + 132); };
            const auto first = phase();
            if (first < 1 || first > 3)
            {
                p.word(v1, first);
                p.word(a1, 1);
                p.word(v0, p.side() ^ 1);
                p.copy(a0, v0);
                PES6_CALL(0x987A90, 0x9DA630);
                p.word(v1, p.slot(g.read<uint8_t>(0x591E53 + p.rivalIndex())) * 576);
                p.word(v0, 0x58E5B0);
                p.copy(a0, s2);
                p.word(a1, g.reg(v0) + g.reg(v1));
                PES6_CALL(0x9D8D90, 0x9DA690);
                p.copy(s3, v0);
                PES6_BACK(0x9DA3BC);
            }
            else
            {
                p.word(v0, 0x58E5B0);
                p.word(v1, 576 * p.slot(p.rival()));
                p.word(s3, g.reg(v0) + g.reg(v1));
            }
            const auto opponent = g.reg(s3);
            p.word(a1, g.read<uint8_t>(opponent));
            p.copy(a0, s2);
            p.word(a2, 5);
            PES6_CALL(0x90BA50, 0x9DA3C4);
            p.word(a0, p.ball());
            p.word(v0, 1);
            p.word(v1, phase());
            bool inReach = g.reg(v1) == 1;
            if (inReach)
            {
                p.word(v0, g.read<uint16_t>(p.ball() + 110));
                p.word(at, g.reg(v0) < 2);
                inReach = !g.reg(at);
                if (inReach)
                {
                    p.word(v0, 0x590000);
                    p.word(a1, g.read<uint32_t>(0x591F1C));
                    p.word(a2, g.read<uint32_t>(0x591F20));
                    p.copy(a0, s2);
                    PES6_CALL(0x9B33A0, 0x9DA400);
                    p.word(at, g.reg64(v0) < 512 * 512);
                    inReach = g.reg(at);
                }
            }
            const auto cachedPoint = [&] {
                p.word(v0, p.ball());
                f[21] = g.read<float>(p.ball() + 5204);
                f[20] = g.read<float>(p.ball() + 5212);
            };
            const auto opponentDistance2 = [&] { return p.value(344 + 4 * g.read<uint8_t>(opponent)); };
            const auto teamFlag = [&] { return g.read<uint8_t>(0x591E67 + p.team()); };
            if (inReach)
            {
                p.copy(a0, s2);
                p.copy(a1, s2);
                PES6_CALL(0xA14EC0, 0x9DA41C);
                if (!g.reg64(v0))
                {
                    p.word(v0, 0x590000);
                    p.word(a2, p.value(88));
                    p.copy(a0, s2);
                    p.copy(a1, s2);
                    p.word(a3, 0);
                    p.truncate(t1, 0, g.read<float>(0x591E70));
                    p.word(t0, 256);
                    PES6_CALL(0xAA9F90, 0x9DA6C0);
                    p.copy(a0, s2);
                    p.copy(a1, s2);
                    PES6_CALL(0xA15540, 0x9DA6CC);
                    p.word(v0, p.ball());
                    PES6_BACK(0x9DA430);
                }
                cachedPoint();
            }
            else
            {
                // In open play follow the opponent, otherwise sample the ball
                // trajectory at a frame chosen by the possession and turn tests.
                p.copy(a0, s2);
                p.word(s0, 0);
                PES6_CALL(0xA09950, 0x9DA6E0);
                unsigned flags = !g.reg64(v0) && g.read<uint32_t>(opponent + 276) > 1024;
                p.word(a1, p.owner());
                if (g.reg(a1)) flags |= 2;
                p.word(a0, p.ball());
                if (g.read<uint8_t>(p.ball() + 112) == 3) flags |= 4;
                if (g.read<uint32_t>(0x591F30) == 32767) flags |= 8;
                p.word(at, p.ballDistance() <= 6144);
                if (!g.reg(at)) flags |= 16;
                p.word(v1, opponentDistance2());
                p.word(v0, g.reg64(v1) < 4096 * 4096);
                if (!g.reg(v0)) flags |= 32;
                p.word(s0, flags);
                bool centered = false;
                if (!flags)
                {
                    p.word(v1, phase());
                    p.word(v0, 4);
                    if (g.reg(v1) == 4)
                    {
                        p.word(a0, -640);
                        p.word(a1, 0);
                        PES6_CALL(0x284380, 0x9DA864);
                        cachedPoint();
                    }
                    else
                    {
                        f[20] = g.read<float>(opponent + 232);
                        f[21] = g.read<float>(opponent + 224);
                        p.truncate(v0, 0, f[20]);
                        if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
                        f[1] = FPU_CVT_S_W(int32_t(g.reg(v0)));
                        p.word(v0, 0x446AC000);
                        f[0] = std::bit_cast<float>(g.reg(v0));
                        centered = p.condition(FPU_C_OLT_S(f[1], f[0]));
                        if (centered) f[20] = 0;
                    }
                }
                else
                {
                    const bool fixed = p.owner() && !teamFlag();
                    bool projected = fixed || p.angle(48);
                    if (!projected)
                    {
                        p.word(v0, 0);
                        if (p.owner()) p.word(v1, p.team());
                        p.word(a1, g.read<uint16_t>(opponent + 268));
                        p.word(a0, g.read<uint16_t>(p.ball() + 88));
                        PES6_CALL(0x9B30B0, 0x9DA880);
                        p.word(v0, (g.reg(v0) & 65535) < 96);
                        projected = g.reg(v0);
                        if (!projected)
                        {
                            p.word(v0, g.read<uint32_t>(opponent + 276));
                            p.word(at, g.reg64(v0) < 321);
                            projected = g.reg(at);
                        }
                        if (projected) PES6_BACK(0x9DA840);
                    }
                    if (projected)
                    {
                        p.word(v1, p.ball());
                        p.word(v0, p.ball() + 4 * g.read<uint8_t>(fixed ? 0x5926E0 : 0x5926E4));
                        f[20] = g.read<float>(g.reg(v0) + 2940);
                        f[21] = g.read<float>(g.reg(v0) + 1148);
                    }
                    else
                    {
                        f[20] = g.read<float>(opponent + 232);
                        f[21] = g.read<float>(opponent + 224);
                    }
                }
                if (centered)
                {
                    p.word(v1, g.read<int16_t>(p.player + 20));
                    PES6_BACK(0x9DA43C);
                }
                else PES6_BACK(0x9DA438);
            }

            // Clamp the reference X, then recover the angle and squared gap
            // from the goal. The second square is an unsigned MADDU on EE.
            const auto sign = [&] { return g.read<int16_t>(p.player + 20); };
            p.word(v1, sign());
            f[0] = std::bit_cast<float>(0xC6512400u);
            f[2] = FPU_CVT_S_W(sign());
            f[1] = ps2::mul(f[2], f[21]);
            if (p.condition(FPU_C_OLT_S(f[1], f[0]))) f[21] = ps2::mul(f[0], f[2]);
            f[1] = std::bit_cast<float>(0xC6516400u);
            f[13] = 0;
            f[12] = ps2::mul(f[1], f[2]);
            p.truncate(v0, 0, ps2::sub(f[12], f[21]));
            p.truncate(v1, 0, ps2::sub(0, f[20]));
            const int64_t dx = int32_t(g.reg(v0));
            const uint64_t dz = g.reg(v1);
            const uint64_t gap2 = dx * dx + dz * dz;
            g.ctx()->lo = int32_t(gap2);
            g.ctx()->hi = int32_t(gap2 >> 32);
            p.word(s6, gap2);
            f[14] = f[21];
            f[15] = f[20];
            PES6_CALL(0x9B34C0, 0x9DA4A8);
            p.word(s5, g.reg(v0) & 65535);
            const auto distance2 = opponentDistance2();
            p.word(v0, distance2);
            if (int32_t(distance2) < 0)
            {
                p.word(v0, distance2 & 1);
                p.word(v1, (distance2 >> 1) | g.reg(v0));
                f[0] = std::bit_cast<float>(g.reg(v1));
                f[12] = FPU_CVT_S_W(int32_t(g.reg(v1)));
                f[12] = ps2::add(f[12], f[12]);
            }
            else
            {
                f[0] = std::bit_cast<float>(distance2);
                f[12] = FPU_CVT_S_W(int32_t(distance2));
            }
            PES6_CALL(0x1CD9E0, 0x9DA4F4);
            p.truncate(s4, 0, f[0]);
            p.truncate(v0, 0, g.read<float>(p.player + 232));
            if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
            f[1] = FPU_CVT_S_W(int32_t(g.reg(v0)));
            p.word(v0, 0x447AC000);
            f[0] = std::bit_cast<float>(g.reg(v0));
            bool atGoal = p.condition(FPU_C_OLE_S(f[1], f[0]));
            if (atGoal)
            {
                p.word(v1, sign());
                f[1] = g.read<float>(p.player + 224);
                f[2] = std::bit_cast<float>(0xC6526400u);
                f[3] = FPU_CVT_S_W(sign());
                FPU_SET_ACC(g.ctx(), ps2::add(0, f[1]));
                p.truncate(v0, 0, ps2::sub(g.ctx()->f_acc, ps2::mul(f[2], f[3])));
                if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
                p.word(at, int32_t(g.reg(v0)) <= 640);
                atGoal = g.reg(at);
            }
            p.word(s0, atGoal);
            p.copy(a1, s3);
            p.copy(a0, s2);
            PES6_CALL(0x9B9AE0, 0x9DA5B0);
            p.word(s3, g.reg(v0) & 65535);
            const auto mode = [&] { return g.read<uint8_t>(g.reg(s1)); };
            const auto save = [&] {
                p.word(v1, p.ball());
                g.write(g.reg(v1) + 5204, f[21]);
                p.word(v1, p.ball());
                g.write(g.reg(v1) + 5212, f[20]);
                return p.finish(0x9DABA0);
            };
            const auto choose = [&](uint32_t value) {
                p.word(v1, value);
                g.write<uint8_t>(g.reg(s1), value);
                PES6_BACK(0x9DA614);
                return save();
            };
            p.word(a0, mode());
            if (g.reg(a0) < 21 || g.reg(a0) > 25)
            {
                p.word(v1, g.read<uint8_t>(0x5926DC));
                g.write<uint8_t>(p.player + 62, g.reg(v1));
                PES6_BACK(0x9DA600);
            }
            p.word(a0, p.byte(62));
            p.word(v1, g.read<uint8_t>(0x5926DC));
            if (g.reg(a0) != g.reg(v1)) return save();

            // Close challenges and the goal-line test have priority. A wide
            // turn at the post re-enters the close-challenge decision.
            p.copy(a0, s2);
            PES6_CALL(0xA09950, 0x9DA8C4);
            const int32_t distance = g.reg(s4);
            p.word(v1, g.reg64(v0) == 1 ? distance < 3072 : 1);
            bool challenge = g.reg64(v0) == 1 && g.reg(v1);
            if (!challenge && atGoal)
            {
                challenge = int32_t(g.reg(s6)) < 2048;
                p.word(v1, challenge);
                if (challenge) PES6_BACK(0x9DA910);
                else
                {
                    PES6_BACK(0x9DA8EC);
                    p.word(a1, p.angle(42));
                    p.copy(a0, s5);
                    PES6_CALL(0x9B30B0, 0x9DA8F8);
                    p.word(v1, g.reg(v0) & 65535);
                    p.word(at, g.reg(v1) <= 40);
                    challenge = !g.reg(at);
                }
            }
            if (challenge)
            {
                p.copy(a0, s2);
                PES6_CALL(0xA09950, 0x9DA910);
                p.word(v1, 1);
                if (g.reg64(v0) != 1)
                {
                    p.word(at, distance < 4096);
                    challenge = g.reg(at);
                }
            }
            const auto targetDistance = [&](uint32_t site, int threshold) {
                p.word(v1, g.read<int16_t>(p.player + 462));
                f[0] = ps2::sub(FPU_CVT_S_W(int32_t(g.reg(v0))), f[20]);
                f[1] = ps2::sub(FPU_CVT_S_W(int32_t(g.reg(v1))), f[21]);
                FPU_SET_ACC(g.ctx(), ps2::mul(f[0], f[0]));
                f[12] = ps2::add(g.ctx()->f_acc, ps2::mul(f[1], f[1]));
                if (!g.call(0x1CD9E0, site)) return false;
                p.truncate(v1, 0, f[0]);
                p.word(at, int32_t(g.reg(v1)) <= threshold);
                return true;
            };
            if (challenge)
            {
                p.word(a0, mode());
                if (g.reg(a0) == 23)
                {
                    p.word(v1, g.reg(s3));
                    p.word(at, g.reg(v1) < 9);
                    challenge = g.reg(at);
                    if (challenge)
                    {
                        p.word(v1, 21);
                        PES6_BACK(0x9DA944);
                    }
                    else PES6_BACK(0x9DA9D8);
                }
            }
            if (challenge)
            {
                const bool moving = g.reg(a0) == 21 || g.reg(a0) == 22;
                p.word(v1, g.reg(a0) == 21 ? 21 : 22);
                if (moving)
                {
                    p.word(a0, p.actionClass());
                    p.word(v1, 130);
                    if (g.reg(a0) != 130) PES6_BACK(0x9DA958);
                    else
                    {
                        p.word(v1, p.speed());
                        p.word(at, int32_t(g.reg(v1)) < 1024);
                        if (!g.reg(at))
                        {
                            PES6_BACK(0x9DA614);
                            return save();
                        }
                        p.word(v0, g.read<int16_t>(p.player + 464));
                        PES6_BACK(0x9DA95C);
                    }
                }
                p.word(v0, g.read<int16_t>(p.player + 464));
                if (!targetDistance(0x9DA980, 4096)) return Result::Resumed;
                if (!g.reg(at))
                {
                    p.word(v1, p.owner());
                    if (g.reg(v1)) return choose(21);
                    p.copy(a0, s2);
                    PES6_CALL(0xA09950, 0x9DAAB4);
                    if (!g.reg64(v0))
                    {
                        PES6_BACK(0x9DA9B0);
                        return choose(21);
                    }
                    p.word(a0, p.side());
                    p.word(v1, g.read<uint8_t>(0x591EFD + p.side()));
                    if (g.reg(v1))
                    {
                        p.word(v1, 21);
                        PES6_BACK(0x9DA9B4);
                        return choose(21);
                    }
                    PES6_BACK(0x9DA9BC);
                }
                p.word(v1, p.owner());
                if (g.reg(v1))
                {
                    p.copy(a0, s2);
                    PES6_CALL(0xA09950, 0x9DAAE8);
                    p.word(v1, 1);
                    if (g.reg64(v0) == 1)
                    {
                        p.word(a1, p.ballBearing());
                        p.word(a0, p.angle(42));
                        PES6_CALL(0x9B30B0, 0x9DAB00);
                        p.word(v1, g.reg(v0) & 65535);
                        p.word(at, g.reg(v1) <= 40);
                        if (!g.reg(at)) return choose(25);
                    }
                    PES6_BACK(0x9DA9CC);
                }
                return choose(22);
            }
            if (distance < 5120 || g.reg(s3) >= 48)
            {
                p.word(a1, p.team());
                p.word(a0, teamFlag());
                if (g.reg(a0) != 1) p.word(a0, phase());
                if ((teamFlag() == 1 || g.reg(a0) == 11) && g.reg(s3) >= 4) return choose(23);
            }
            p.word(v1, p.owner());
            if (!g.reg(v1))
            {
                p.word(v0, g.read<int16_t>(p.player + 464));
                if (!targetDistance(0x9DAB4C, 6656)) return Result::Resumed;
                if (g.reg(at)) return choose(25);
                PES6_BACK(0x9DAA54);
            }
            return choose(24);
        }

        // 2794B0. Build two bone transforms from the current pose and aim a
        // point 30 units along the second bone's X axis. Return the remaining
        // Y/Z angle after the two local rotations through the output pointer.
        Result localLookAngle(Guest &g)
        {
            State r{g, 5, 16, 384, 2};
            if (!r.enter()) return Result::Declined;
            const auto base = g.sp();
            auto *ctx = g.ctx();
            auto f = ctx->f;
            auto vf = ctx->vu0_vf;
            r.copy(s4, a0);
            r.copy(s3, a1);
            r.copy(s2, a2);
            r.word(v0, g.read<uint32_t>(g.reg(s4) + 44));
            r.word(a0, g.read<uint32_t>(g.reg(v0) + 4));
            r.word(s1, g.reg(s4) + 80);
            PES6_CALL(0x141000, 0x2794E8);
            r.copy(s0, v0);
            const auto pose = [&](bool first) {
                const auto dst = base + (first ? 432 : 368);
                const auto skeleton = g.read<uint32_t>(g.reg(s4) + 40);
                const auto bones = g.read<uint32_t>(g.read<uint32_t>(skeleton + 4));
                const auto src = (bones & ~15u) + (first ? 1632 : 4352);
                const auto translation = g.reg(s0) + (first ? 432 : 1072);
                r.word(a0, dst);
                r.copy(a1, s1);
                r.copy(a2, a0);
                if (!first) r.word(s1, dst + 48);
                r.word(first ? v1 : v0, 0x3F800000);
                const auto regs = first ? std::array{t2, t1, t0, a3} : std::array{t1, t0, a3, v1};
                for (int i = 0; i < 4; ++i)
                    SET_GPR_VEC(ctx, regs[i], g.read<__m128i>(src + 16 * i));
                for (int i = 0; i < 4; ++i) g.write128(dst + 16 * i, g.reg128(regs[i]));
                for (int i = 0; i < 3; ++i)
                {
                    f[0] = g.read<float>(translation + 4 * i);
                    g.write(dst + 48 + 4 * i, f[0]);
                }
                g.write(dst + 60, 1.f);
                return g.call(0x103BB8, first ? 0x279548 : 0x2795A8);
            };
            if (!pose(true) || !pose(false)) return Result::Resumed;
            const auto scaleAxis = [&](unsigned axis, unsigned out) {
                vf[4] = g.read<__m128>(base + axis);
                vf[5] = _mm_castsi128_ps(g.reg128(v0));
                vf[6] = PS2_VMUL(vf[4], ps2::bc<0>(vf[5]));
                g.write128(base + out, _mm_castps_si128(vf[6]));
            };
            r.word(v0, 0x41F00000);
            r.word(v1, base + 368);
            f[21] = 30.f;
            scaleAxis(368, 352);
            vf[4] = g.read<__m128>(base + 416);
            vf[5] = g.read<__m128>(base + 352);
            vf[6] = PS2_VADD(vf[4], vf[5]);
            g.write128(g.reg(s3) & ~15u, _mm_castps_si128(vf[6]));
            r.word(v0, base + 192);
            vf[4] = g.read<__m128>(g.reg(s3) & ~15u);
            vf[5] = g.read<__m128>(base + 416);
            vf[6] = PS2_VSUB(vf[4], vf[5]);
            g.write128(base + 192, _mm_castps_si128(vf[6]));
            r.word(a0, base + 112);
            r.word(a1, base + 432);
            PES6_CALL(0x103C88, 0x2795F8);
            const auto transform = [&](unsigned matrix, unsigned vec, unsigned dst, bool direction) {
                const auto point = g.read<std::array<float, 4>>(base + vec);
                for (int i = 0; i < 4; ++i) vf[4 + i] = g.read<__m128>(base + matrix + i * 16);
                auto term = [&](int i) { return PS2_VMUL(vf[4 + i], _mm_set1_ps(point[i])); };
                ctx->vu0_acc = PS2_VADD(term(0), term(1));
                vf[8] = PS2_VADD(ctx->vu0_acc, term(2));
                if (!direction)
                {
                    ctx->vu0_acc = vf[8];
                    vf[8] = PS2_VADD(ctx->vu0_acc, term(3));
                }
                g.write128(base + dst, _mm_castps_si128(vf[8]));
            };
            r.word(v1, base + 112);
            r.word(v0, base + 192);
            r.word(a0, base + 176);
            transform(112, 192, 176, true);
            r.word(s1, base + 180);
            r.word(s0, base + 184);
            f[13] = g.read<float>(base + 180);
            f[12] = g.read<float>(base + 184);
            PES6_CALL(0x11D610, 0x27963C);
            f[20] = f[0];
            f[1] = g.read<float>(base + 184);
            f[0] = g.read<float>(base + 180);
            FPU_SET_ACC(ctx, ps2::mul(f[1], f[1]));
            f[13] = FPU_SQRT_S(ps2::add(ctx->f_acc, ps2::mul(f[0], f[0])));
            f[0] = g.read<float>(base + 176);
            f[12] = FPU_NEG_S(f[0]);
            PES6_CALL(0x11D610, 0x279664);
            r.word(a0, base + 208);
            r.word(a1, 0x375B30);
            f[12] = f[0];
            PES6_CALL(0x103F50, 0x279678);
            r.word(a0, base + 208);
            r.copy(a1, a0);
            f[12] = FPU_NEG_S(f[20]);
            PES6_CALL(0x1040A0, 0x279688);
            r.word(a0, base + 208);
            r.word(a1, 0x3AB960);
            r.copy(a2, a0);
            PES6_CALL(0x103BB8, 0x27969C);
            r.word(a0, base + 208);
            r.copy(a1, a0);
            PES6_CALL(0x103CD0, 0x2796A8);
            r.word(v0, std::bit_cast<uint32_t>(f[21]));
            r.word(v1, base + 272);
            scaleAxis(384, 272);
            r.word(a0, base + 288);
            r.word(a1, base + 432);
            PES6_CALL(0x103C88, 0x2796D4);
            r.word(v1, base + 272);
            r.word(v0, base + 208);
            transform(288, 272, 272, false);
            transform(208, 272, 272, false);
            f[13] = g.read<float>(base + 276);
            f[12] = g.read<float>(base + 280);
            PES6_CALL(0x11D610, 0x27973C);
            g.write(g.reg(s2), f[0]);
            return r.finish(0x279768);
        }

        // 1A3C90. The behaviour callback can supply any subset of direction,
        // pitch and yaw (bits 0..2) or skip angle correction entirely (bit 3).
        Result updateCameraAngles(Guest &g)
        {
            State r{g, 0, 16, 0, 1};
            if (!r.enter()) return Result::Declined;
            auto *ctx = g.ctx();
            auto vf = ctx->vu0_vf;
            auto f = ctx->f;
            r.word(v1, g.read<uint32_t>(g.reg(gp) - 23268));
            if (const auto callback = g.reg(v1))
            {
                r.word(ra, 0x1A3CB0);
                ctx->pc = callback;
                if (!g.rt()->dispatchGuestBranch(g.rdram(), ctx, callback, 0x1A3CA8, 0x1A3CB0,
                                                   PS2Runtime::GuestBranchKind::IndirectCall, "JALR"))
                    return Result::Resumed;
            }
            constexpr unsigned direction = 0x5205C0;
            const auto flags = g.reg(gp) - 23264;
            const auto mask = [&] { return g.read<uint32_t>(flags); };
            const auto normalize = [&](bool pitch) {
                const int result = pitch ? v1 : v0;
                vf[6] = PS2_VSUB(g.read<__m128>(0x5205A0), g.read<__m128>(0x520590));
                g.write128(direction, _mm_castps_si128(vf[6]));
                vf[4] = vf[6];
                vf[5] = ps2::keepW(vf[4], PS2_VMUL(vf[4], vf[4]));
                vf[5] = _mm_move_ss(vf[5], PS2_VADD(vf[5], ps2::bc<1>(vf[5])));
                vf[5] = _mm_move_ss(vf[5], PS2_VADD(vf[5], ps2::bc<2>(vf[5])));
                SET_GPR_VEC(ctx, result, _mm_castps_si128(vf[5]));
                f[0] = 0;
                f[1] = _mm_cvtss_f32(vf[5]);
                if (r.condition(FPU_C_EQ_S(f[0], f[1])))
                {
                    r.word(pitch ? a1 : a0, 0x461C4000);
                    g.write(0x5205B0, 10000.f);
                    g.write(direction + 8, 1.f);
                }
                else
                {
                    for (int i = a0; i <= (pitch ? t1 : t0); ++i) r.word(i, 0x520000);
                    f[3] = FPU_SQRT_S(f[1]);
                    g.write(0x5205B0, f[3]);
                    for (int i = 0; i < 3; ++i)
                    {
                        f[2 - i] = g.fdiv(g.read<float>(direction + i * 4), f[3]);
                        g.write(direction + i * 4, f[2 - i]);
                    }
                }
                r.word(pitch ? a0 : v1, mask());
                g.write(direction + 12, 0u);
                r.word(result, mask() | 1);
                g.write(flags, g.reg(result));
            };
            r.word(a0, mask());
            r.word(v1, mask() & 8);
            if (g.reg(v1)) return r.finish(0x1A4140);
            r.word(v1, mask() & 2);
            if (!g.reg(v1))
            {
                if (!(mask() & 1)) normalize(true);
                r.word(v1, 0x520000);
                r.word(a0, 0x3F800000);
                f[1] = g.read<float>(direction + 4);
                f[0] = 1.f;
                if (!r.condition(FPU_C_OLT_S(f[1], f[0]))) g.write(0x5205D0, 0xBFC90FDBu);
                else
                {
                    r.word(v1, 0xBF800000);
                    f[0] = -1.f;
                    if (r.condition(FPU_C_OLE_S(f[1], f[0]))) g.write(0x5205D0, 0x3FC90FDBu);
                    else
                    {
                        f[12] = FPU_NEG_S(f[1]);
                        PES6_CALL(0x11D5F8, 0x1A3E10);
                        g.write(0x5205D0, f[0]);
                    }
                }
                g.write(flags, mask() | 2);
            }
            // Outside the pitch limit, derive yaw only when needed. The
            // positive and negative corrections call through different sites.
            r.word(a0, 0x3FC60000);
            f[0] = g.read<float>(0x5205D0);
            r.word(v1, 0x3FC6D3F2);
            f[20] = std::bit_cast<float>(g.reg(v1));
            const bool low = r.condition(FPU_C_OLE_S(f[0], f[20]));
            if (low)
            {
                r.word(v1, 0xBFC6D3F2);
                f[20] = std::bit_cast<float>(g.reg(v1));
                if (!r.condition(FPU_C_OLT_S(f[0], f[20]))) return r.finish(0x1A4140);
            }
            r.word(v1, mask());
            r.word(v0, mask() & 4);
            if (!g.reg(v0))
            {
                if (!(mask() & 1)) normalize(false);
                r.word(v0, 0x520000);
                f[12] = g.read<float>(direction);
                f[1] = 0;
                bool vertical = r.condition(FPU_C_EQ_S(f[1], f[12]));
                if (vertical)
                {
                    f[0] = g.read<float>(direction + 8);
                    vertical = r.condition(FPU_C_EQ_S(f[1], f[0]));
                }
                if (vertical) g.write(0x5205D4, f[1]);
                else
                {
                    f[13] = g.read<float>(direction + 8);
                    PES6_CALL(0x11D610, low ? 0x1A410C : 0x1A3F88);
                    g.write(0x5205D4, f[0]);
                }
                g.write(flags, mask() | 4);
            }
            r.word(v0, 0x520000);
            f[13] = g.read<float>(0x5205D4);
            f[12] = f[20];
            PES6_CALL(0x1A4C80, low ? 0x1A4130 : 0x1A3FAC);
            return r.finish(0x1A4140);
        }

        // 270630. The owner can follow a player further upfield with a
        // lateral separation over 3072. A wide turn selects target 31.
        Result ownerAttention(Contest &p)
        {
            auto &g = p.g;
            p.word(v0, 1);
            if (g.reg(s2) != 1) return Result::Done;
            p.word(v1, p.id());
            p.word(v0, p.owner());
            if (g.reg(v1) != g.reg(v0)) return Result::Done;
            p.word(v0, p.ball());
            p.word(a1, g.read<uint16_t>(p.ball() + 92));
            p.word(a0, p.heading());
            PES6_CALL(0x9B30B0, 0x27088C);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) <= 48);
            if (!g.reg(at))
            {
                p.word(v0, p.value(4));
                p.word(v1, 30);
                p.copy(a0, s1);
                p.word(a1, 31);
                g.write<uint8_t>(g.reg(v0) + 8, 30);
                PES6_CALL(0x27A5B0, 0x270B58);
                PES6_BACK(0x270A1C);
                return Result::Done;
            }
            p.word(a0, 0x592980);
            p.word(a1, 105 * p.team());
            p.word(v1, g.reg(a0) + 256 * g.reg(a1));
            p.word(v0, g.read<uint8_t>(g.reg(v1) + 840 * p.squadSlot() + 124) >> 7);
            p.word(s5, g.read<int16_t>(p.player + 20));
            if (!g.reg(v0)) return Result::Done;
            p.copy(a0, s1);
            p.word(a1, 0x240000);
            PES6_CALL(0x9909D0, 0x2708FC);
            p.word(v0, g.reg(v0) & 255);
            if (g.reg(v0)) return Result::Done;
            p.word(a0, p.id());
            PES6_CALL(0xAFBA70, 0x270910);
            p.word(v1, g.reg(v0) & 255);
            p.word(v0, 255);
            if (g.reg(v1) != 255)
            {
                p.word(a0, p.id());
                PES6_CALL(0xAFBA70, 0x270928);
                const auto n = g.reg(v0) & 255;
                g.ctx()->lo = n / 23;
                g.ctx()->hi = n % 23;
                p.word(a0, n % 23);
            }
            else p.word(a0, 1);
            p.word(v1, 576 * g.reg(a0));
            p.word(s0, 0x58E5B0 + g.reg(v1));
            p.word(s3, 0);
            auto f = p.f;
            for (;;)
            {
                const auto other = g.reg(s0);
                p.word(v0, g.read<uint8_t>(g.read<uint32_t>(other + 4) + 44));
                if (g.reg(v0))
                {
                    p.word(s6, g.read<uint8_t>(other));
                    p.copy(a0, s1);
                    PES6_CALL(0x27A5A0, 0x27097C);
                    p.word(v0, g.reg(v0) & 255);
                    if (g.reg(s6) != g.reg(v0))
                    {
                        f[2] = FPU_CVT_S_W(int32_t(g.reg(s5)));
                        f[1] = ps2::mul(f[2], g.read<float>(p.player + 224));
                        f[0] = ps2::mul(g.read<float>(other + 224), f[2]);
                        if (p.condition(FPU_C_OLT_S(f[1], f[0])))
                        {
                            f[1] = g.read<float>(p.player + 232);
                            p.truncate(v0, 0, ps2::sub(f[1], g.read<float>(other + 232)));
                            if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
                            p.word(at, int32_t(g.reg(v0)) <= 3072);
                            if (!g.reg(at))
                            {
                                p.word(v0, p.value(4));
                                p.word(v1, 20);
                                g.write<uint8_t>(g.reg(v0) + 8, 20);
                                p.word(a1, g.read<uint8_t>(other));
                                p.copy(a0, s1);
                                PES6_CALL(0x27A5B0, 0x2709FC);
                                break;
                            }
                        }
                    }
                }
                p.word(s3, g.reg(s3) + 1);
                p.word(v0, g.reg(s3) < 10);
                p.word(s0, other + 576);
                if (!g.reg(v0)) break;
                PES6_BACK(0x270968);
            }
            return Result::Done;
        }

        // Secondary selection. An explicit assignment at +0x1D5 takes
        // precedence over the ten-player scan for a target near goal.
        Result teamAttention(Contest &p)
        {
            auto &g = p.g;
            p.word(a0, 5);
            PES6_CALL(0xBBB8C0, 0x270A20);
            if (g.reg64(v0)) return Result::Done;
            p.word(a1, p.team());
            p.word(a0, g.read<uint8_t>(0x591E67 + p.team()));
            p.word(v1, 1);
            if (g.reg(a0) != 1) return Result::Done;
            p.word(v1, p.byte(469));
            if (g.reg(v1))
            {
                p.word(v0, p.value(4));
                p.word(v1, 30);
                g.write<uint8_t>(g.reg(v0) + 8, 30);
                p.word(a1, p.byte(469));
                p.copy(a0, s1);
                PES6_CALL(0x27A5B0, 0x270B78);
                return Result::Done;
            }
            p.word(v1, p.byte(16));
            if (g.reg(v1)) return Result::Done;
            p.word(a0, 255);
            PES6_CALL(0x98ED30, 0x270A68);
            p.word(a0, g.reg(v0) & 255);
            if (g.reg(a0) != 4 && g.reg(s2) != 2)
            {
                p.word(v1, 2);
                return Result::Done;
            }
            p.word(a0, g.read<uint16_t>(p.ball() + 132));
            p.word(v1, 3);
            if (g.reg(a0) == 3) return Result::Done;
            PES6_CALL(0x9634B0, 0x270AA0);
            if (!g.reg64(v0)) return Result::Done;
            p.word(v0, p.value(4));
            p.word(v1, 30);
            p.copy(a0, s1);
            p.word(a1, 0);
            g.write<uint8_t>(g.reg(v0) + 8, 30);
            PES6_CALL(0x27A5B0, 0x270AC0);
            p.word(a0, p.id());
            PES6_CALL(0xAFBA70, 0x270AC8);
            p.word(a0, g.reg(v0) & 255);
            p.word(v1, 255);
            if (g.reg(a0) != 255)
            {
                p.word(a0, p.id());
                PES6_CALL(0xAFBA70, 0x270AE0);
                const auto n = g.reg(v0) & 255;
                g.ctx()->lo = n / 23;
                g.ctx()->hi = n % 23;
                p.word(a1, n % 23);
            }
            else p.word(a1, 1);
            p.word(a0, 576 * g.reg(a1));
            p.word(s3, 0x58E5B0 + g.reg(a0));
            p.word(s0, 0);
            auto f = p.f;
            for (;;)
            {
                const auto other = g.reg(s3);
                p.word(v1, g.read<uint8_t>(g.read<uint32_t>(other + 4) + 44));
                if (g.reg(v1))
                {
                    p.copy(a0, s1);
                    PES6_CALL(0x27A5A0, 0x270B88);
                    p.word(v0, g.reg(v0) & 255);
                    bool select = !g.reg(v0);
                    if (!select)
                    {
                        p.word(a0, 2);
                        PES6_CALL(0xBBB8C0, 0x270BB8);
                        if (g.reg64(v0))
                        {
                            p.word(a0, g.read<int16_t>(p.player + 20));
                            p.word(v1, 0xC6106400);
                            f[0] = std::bit_cast<float>(g.reg(v1));
                            f[2] = FPU_CVT_S_W(int32_t(g.reg(a0)));
                            f[1] = ps2::mul(g.read<float>(other + 224), f[2]);
                            if (p.condition(FPU_C_OLT_S(f[1], f[0])))
                            {
                                f[1] = FPU_ABS_S(g.read<float>(other + 232));
                                p.word(v1, 0x45128000);
                                f[0] = std::bit_cast<float>(g.reg(v1));
                                select = p.condition(FPU_C_OLT_S(f[1], f[0]));
                                if (select) PES6_BACK(0x270BA0);
                            }
                        }
                    }
                    if (select)
                    {
                        p.word(a1, g.read<uint8_t>(other));
                        p.copy(a0, s1);
                        PES6_CALL(0x27A5B0, 0x270BA4);
                    }
                    PES6_BACK(0x270B30);
                }
                p.word(s0, g.reg(s0) + 1);
                p.word(v1, g.reg(s0) < 10);
                p.word(s3, other + 576);
                if (!g.reg(v1)) return Result::Done;
                PES6_BACK(0x270B20);
            }
        }

        // The byte at auxiliary +8 is a countdown. Values below 128 request
        // mode 2, 128 permits a new target and 255 starts a long cooldown.
        Result updateAttention(Guest &g)
        {
            Contest p{{g, 7}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0x270C48); };
            p.word(v1, g.read<int8_t>(0x591DB5));
            if (g.reg(v1)) return finish();
            PES6_CALL(0x9B45F0, 0x270664);
            if (g.reg64(v0)) return finish();
            PES6_CALL(0xBC8D30, 0x27067C);
            if (g.reg64(v0)) return finish();
            p.word(s2, 0);
            PES6_CALL(0x29A0A0, 0x27068C);
            if (!g.reg64(v0))
            {
                p.word(a0, 0);
                PES6_CALL(0x9E1C90, 0x270784);
                p.word(v1, g.reg(v0) & 255);
                p.word(v0, 4);
                if (g.reg(v1) == 4)
                {
                    p.word(v0, 0x590000);
                    p.word(v1, 3);
                    p.word(a0, g.read<uint8_t>(0x591F24));
                    if (g.reg(a0) != 3) p.word(v0, 1);
                    if (g.reg(a0) == 3 || g.reg(a0) == 1) p.word(s2, 2);
                    else if (!g.reg(a0)) p.word(s2, 1);
                }
                PES6_BACK(0x27069C);
            }
            p.word(s4, 0);
            p.word(s1, 0x58E7F0);
            for (;;)
            {
                p.player = g.reg(s1);
                p.copy(a0, s1);
                p.word(a1, 0);
                PES6_CALL(0x27A600, 0x2706AC);
                if (g.reg(s2))
                {
                    p.word(a0, p.value(4));
                    p.word(v1, g.read<uint8_t>(g.reg(a0) + 44));
                }
                if (!g.reg(s2) || !g.reg(v1))
                {
                    p.word(v1, p.value(4));
                    p.word(a0, 128);
                    g.write<uint8_t>(g.reg(v1) + 8, 128);
                    PES6_BACK(0x27076C);
                }
                else
                {
                    const auto timer = g.reg(a0) + 8;
                    const auto ticks = g.read<uint8_t>(timer);
                    p.word(a1, ticks);
                    p.word(a2, timer);
                    if (!ticks)
                    {
                        // The owner check also leaves a1 at zero, so the
                        // second zero test always takes the cooldown branch.
                        p.word(v1, p.value(4));
                        p.word(a0, 255);
                        g.write<uint8_t>(g.reg(v1) + 8, 255);
                        PES6_BACK(0x27076C);
                    }
                    else if (ticks < 128)
                    {
                        p.word(at, 1);
                        p.word(v0, ticks - 1);
                        p.copy(a0, s1);
                        g.write<uint8_t>(timer, ticks - 1);
                        p.word(a1, 2);
                        PES6_CALL(0x27A600, 0x2706F0);
                    }
                    else if (ticks > 128)
                    {
                        p.word(at, 0);
                        p.word(v1, ticks - 1);
                        g.write<uint8_t>(timer, ticks - 1);
                    }
                    else
                    {
                        p.word(at, 1);
                        p.word(a0, 5);
                        PES6_CALL(0xBBB8C0, 0x2707EC);
                        if (!g.reg64(v0))
                        {
                            p.word(a0, p.actionClass());
                            switch (g.reg(a0))
                            {
                            case 0: case 1: case 2: case 3: case 7: case 128: case 130: case 163:
                                p.word(v1, g.reg(a0) ? g.reg(a0) : 1);
                                if (ownerAttention(p) == Result::Resumed || teamAttention(p) == Result::Resumed)
                                    return Result::Resumed;
                                break;
                            default: p.word(v1, 1); break;
                            }
                        }
                        PES6_BACK(0x27076C);
                    }
                }
                p.word(s4, g.reg(s4) + 1);
                p.word(v1, g.reg(s4) < 22);
                p.word(s1, p.player + 576);
                if (!g.reg(v1)) return finish();
                PES6_BACK(0x2706A8);
            }
        }

        // B13270. One trap attempt per tick. Check the reachable height, the
        // sampled ball positions and the nearest opponent before preparing
        // the search for compatible left/right contact motions.
        Result tryTrap(Guest &g)
        {
            Contest p{{g, 9, 48, 592, 3, 32}};
            if (!p.enter()) return Result::Declined;
            const auto answer = [&](bool ok) { return p.answer(ok, 0xB17424); };
            const auto frame = g.sp();
            auto f = p.f;
            p.copy(s6, a1);
            p.copy(s2, a0);
            p.word(v1, p.decisionFlags());
            if (g.reg(v1) & 1) return answer(false);
            p.word(v0, g.reg(v1) | 1);
            g.write(p.player + 568, g.reg(v0));
            PES6_CALL(0xA0E1A0, 0xB132C8);
            if (!g.reg64(v0)) return answer(false);
            p.copy(a0, s2);
            p.word(a1, 0);
            PES6_CALL(0xB0FA80, 0xB132E0);
            if (g.reg64(v0)) return answer(false);
            p.copy(a0, s2);
            PES6_CALL(0xA07C00, 0xB132F8);
            if (!g.reg64(v0))
            {
                p.word(v0, p.speed());
                p.word(at, int32_t(g.reg(v0)) <= 4096);
                if (!g.reg(at))
                {
                    p.copy(a0, s2);
                    PES6_CALL(0xB07850, 0xB13318);
                    if (g.reg64(v0)) return answer(true);
                }
            }

            // Packed height is stored in the upper six bits. Reproduce the
            // signed multiply-high conversion including the HI/LO results.
            const auto profile = 0x592980 + 26880 * p.team() + 840 * p.squadSlot();
            const auto height = 148 + (g.read<uint8_t>(profile + 140) >> 2);
            const int32_t scaled = -144 * height;
            p.word(a3, 105 * p.team());
            p.word(a2, scaled);
            p.word(a1, 1);
            p.product(int32_t(0xB30F6353), scaled);
            p.word(a0, (int32_t(uint32_t(g.ctx()->hi) + scaled) >> 7) + 1);
            f[1] = FPU_CVT_S_W(int32_t(g.reg(a0)));
            p.word(v1, p.ball() + 4 * g.read<uint8_t>(0x5926E6));
            f[0] = g.read<float>(g.reg(v1) + 2044);
            if (!p.condition(FPU_C_OLE_S(f[0], f[1])))
            {
                p.truncate(v0, 0, g.read<float>(p.ball() + 48));
                if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
                p.word(at, int32_t(g.reg(v0)) < 2256);
                if (g.reg(at))
                {
                    p.word(v1, p.id());
                    if (p.id() == g.read<uint8_t>(0x591E19)) return answer(false);
                }
            }
            const auto distance = [&](uint32_t index, uint32_t site) {
                p.word(v1, p.ball());
                p.word(v0, g.reg(v1) + 4 * g.read<uint8_t>(index));
                p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
                p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
                p.copy(a0, s2);
                return g.call(0x9B33A0, site);
            };
            if (!distance(0x5926E4, 0xB1344C)) return Result::Resumed;
            p.word(at, g.reg64(v0) <= 1280 * 1280);
            if (!g.reg(at)) return answer(false);
            const auto nearest = p.record(p.byte(436 + 11 * (p.side() ^ 1)));
            p.word(v0, nearest);
            p.word(s0, g.read<uint8_t>(nearest));
            g.write128(frame + 480, g.reg128(v0));
            if (!distance(0x5926DE, 0xB134EC)) return Result::Resumed;
            p.word(v1, p.value(344 + 4 * g.reg(s0)));
            p.word(at, g.reg64(v1) < g.reg64(v0));
            if (g.reg(at))
            {
                p.word(v0, p.player + 2 * g.reg(s0));
                p.word(a1, p.angle(296 + 2 * g.reg(s0)));
                p.copy(a0, s6);
                PES6_CALL(0x9B30B0, 0xB13518);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 16);
                if (g.reg(at)) return answer(false);
            }
            p.copy(a0, s2);
            PES6_CALL(0xAA3540, 0xB13538);
            g.write(frame + 620, g.reg(v0));
            g.write(frame + 624, p.speed());
            const auto scaledSpeed = p.speed() * 8;
            p.product(0x66666667, int32_t(scaledSpeed));
            p.word(a1, scaledSpeed >> 31);
            p.word(a0, g.ctx()->hi);
            p.word(v1, g.read<uint32_t>(0x591E7C));
            g.write(frame + 720, 0u);
            g.write(frame + 752, 0u);
            p.word(v0, (int32_t(g.reg(a0)) >> 2) + g.reg(a1));
            g.write(frame + 640, g.reg(v0));
            if (!g.reg(v1))
            {
                p.word(v0, p.value(176) & 512);
                if (g.reg(v0))
                {
                    p.copy(a0, s2);
                    PES6_CALL(0xA9C660, 0xB1359C);
                    p.copy(a0, v0);
                    PES6_CALL(0x99E430, 0xB135A4);
                    p.word(v1, 1);
                    g.write(frame + 752, 1u);
                    g.write(0x591E7C, g.reg(v0));
                }
            }
            p.copy(a0, s2);
            PES6_CALL(0xAB4270, 0xB135BC);
            g.write(frame + 768, 10u);
            f[20] = f[0];
            p.word(v0, g.reg(s6) & 65535);
            g.write128(frame + 464, g.reg128(v0));
            p.word(a0, 10);
            f[12] = f[20];
            PES6_CALL(0x9F4DC0, 0xB135DC);
            p.copy(s0, v0);
            p.copy(a0, s2);
            PES6_CALL(0xAB38D0, 0xB135E8);
            return g.continueInOriginal(0xB135F0);
        }

        // A14020. Keep a predicted point within the pitch. The last touch,
        // heading, speed and nearest opponent can override the normal arrival
        // rule. A successful early check may store the sampling frame at +44h.
        Result approachReadiness(Guest &g)
        {
            Contest p{{g, 5, 16, 16, 4}};
            if (!p.enter()) return Result::Declined;
            auto f = p.f;
            p.copy(s1, a0);
            p.word(a1, 0xC9A4F8);
            p.word(a0, g.sp() + 120);
            for (int i = 6; i >= 0; --i)
            {
                p.word(v0, g.read<int8_t>(g.reg(a1)));
                p.word(v1, i);
                g.write<uint8_t>(g.reg(a0), g.reg(v0));
                p.word(a1, g.reg(a1) + 1);
                p.word(a0, g.reg(a0) + 1);
                if (i) PES6_BACK(0xA14060);
            }
            const auto answer = [&](bool yes) { return p.answer(yes, 0xA14EB4); };
            const auto setFrame = [&](uint32_t index) {
                p.word(v1, index);
                g.write<uint8_t>(p.player + 68, index);
                return answer(true);
            };
            const auto cancel = [&] {
                g.write<uint8_t>(p.player + 68, 0);
                return answer(false);
            };
            const auto phase = [&] { return g.read<uint16_t>(p.ball() + 132); };
            const auto last = g.read<uint8_t>(0x591E19);
            const auto before = [&](uint32_t sample, bool equal = false) {
                f[0] = FPU_CVT_S_W(g.read<uint8_t>(sample));
                f[1] = g.read<float>(0x5926D8);
                return p.condition(equal ? FPU_C_OLE_S(f[1], f[0]) : FPU_C_OLT_S(f[1], f[0]));
            };
            if (p.id() == last && !before(0x5926E0) && (phase() == 15 || phase() == 5))
            {
                p.word(v1, phase());
                return answer(true);
            }
            p.word(a2, p.ball());
            p.word(v1, phase());
            p.word(v0, 11);
            if (phase() == 11)
            {
                p.word(a0, 0x592980);
                p.word(a1, 105 * p.team());
                p.word(v1, g.reg(a0) + 256 * g.reg(a1));
                p.word(v0, (g.read<uint8_t>(g.reg(v1) + 840 * p.squadSlot() + 156) & 127) < 95);
                if (!g.reg(v0))
                {
                    p.word(a0, p.ballBearing());
                    p.word(a1, g.read<uint16_t>(p.ball() + 88));
                    PES6_CALL(0x9B30B0, 0xA14164);
                    p.word(v0, g.reg(v0) & 65535);
                    p.word(at, g.reg(v0) <= 32);
                    if (g.reg(at))
                    {
                        p.word(a1, p.heading());
                        p.word(a0, p.ballBearing());
                        PES6_CALL(0x9B30B0, 0xA14180);
                        p.word(v0, g.reg(v0) & 65535);
                        p.word(at, g.reg(v0) <= 48);
                        if (g.reg(at))
                        {
                            p.word(at, int32_t(p.speed()) < 1024);
                            if (g.reg(at)) return setFrame(g.read<uint8_t>(0x5926E4));
                        }
                    }
                }
            }

            p.word(v1, p.ball());
            f[21] = g.read<float>(p.ball() + 5204);
            f[20] = g.read<float>(p.ball() + 5212);
            p.word(a0, g.read<uint8_t>(0x5926FC));
            f[3] = FPU_CVT_S_W(g.reg(a0));
            f[4] = g.read<float>(p.player + 248);
            const auto project = [&](unsigned pos, float rate) {
                FPU_SET_ACC(g.ctx(), ps2::add(0, g.read<float>(p.player + pos)));
                return ps2::add(g.ctx()->f_acc, ps2::mul(rate, f[3]));
            };
            f[23] = project(224, g.read<float>(p.player + 240));
            f[22] = project(232, f[4]);
            f[2] = g.read<float>(p.player + 232);
            f[1] = 0;
            const auto bound = [&](float &position, float limit) {
                if (!p.condition(FPU_C_OLE_S(position, limit))) position = limit;
                f[0] = -limit;
                if (p.condition(FPU_C_OLT_S(position, f[0]))) position = f[0];
            };
            bound(f[23], 13449.f);
            bound(f[22], 8713.f);
            p.word(v0, p.speed());
            p.word(at, int32_t(g.reg(v0)) <= 2048);
            if (!g.reg(at))
            {
                p.word(a0, p.ballBearing());
                p.word(a1, p.angle(40));
                PES6_CALL(0x9B30B0, 0xA1476C);
                p.word(v0, (g.reg(v0) & 65535) < 104);
                if (!g.reg(v0))
                {
                    p.word(v1, p.speed());
                    p.word(v0, 0x590000);
                    f[0] = g.read<float>(0x5926D8);
                    f[1] = FPU_CVT_S_W(int32_t(g.reg(v1)) / 1024);
                    if (p.condition(FPU_C_OLE_S(f[0], f[1]))) return cancel();
                }
                PES6_BACK(0xA142DC);
            }

            p.word(v0, p.owner());
            if (g.reg(v0))
            {
                p.word(a1, last);
                bool other = last == 255;
                if (!other)
                {
                    p.word(a2, p.side());
                    p.word(a1, p.slot(last));
                    other = p.side() != g.read<uint8_t>(0x58E5B0 + g.reg(a1) * 576 + 19);
                }
                p.word(v1, other ? 5 : 1);
                if (other) p.word(a0, phase());
                if (other && g.reg(a0) == 5)
                {
                    p.word(a0, 0x590000);
                    p.word(v1, g.read<uint8_t>(0x5926E0));
                    if (before(0x5926E0)) return cancel();
                }
            }
            p.word(a0, p.owner());
            if (p.id() != p.owner())
            {
                p.word(v0, g.read<uint8_t>(0x5926DE));
                p.word(v1, 0x590000);
                if (before(0x5926DE, true)) return cancel();
                PES6_BACK(0xA143CC);
            }
            if (p.byte(68)) return answer(true);
            if (!g.reg(a0))
            {
                p.word(v1, phase());
                if (g.reg(v1) != 11)
                {
                    p.word(v1, 0x590000);
                    bool testRival = !before(0x5926E2);
                    if (testRival && p.controlState())
                    {
                        p.word(at, g.read<uint8_t>(0x591BBC) < 3);
                        testRival = !g.reg(at);
                    }
                    if (testRival)
                    {
                        p.word(v1, 5);
                        if (g.read<uint8_t>(0x591C09) == 5)
                        {
                            p.word(v1, p.rivalIndex());
                            p.word(at, p.rival() > 0 && p.rival() < 23);
                            testRival = g.reg(at);
                        }
                    }
                    if (testRival)
                    {
                        p.word(a0, p.slot(p.rival()));
                        p.word(v1, 576 * g.reg(a0));
                        p.word(s0, 0x58E5B0 + g.reg(v1));
                        p.word(v0, p.value(344 + 4 * g.read<uint8_t>(g.reg(s0))));
                        p.word(at, g.reg64(v0) <= 512 * 512);
                        if (g.reg(at))
                        {
                            p.copy(a0, s0);
                            p.copy(a1, s1);
                            PES6_CALL(0xA14EC0, 0xA14524);
                            if (g.reg64(v0))
                            {
                                p.word(v0, p.ball());
                                f[12] = g.read<float>(p.ball() + 5204);
                                f[13] = g.read<float>(p.ball() + 5212);
                                p.copy(a0, s0);
                                PES6_CALL(0x9B3480, 0xA14540);
                                p.word(a0, g.read<uint16_t>(g.reg(s0) + 40));
                                p.word(a1, g.reg(v0) & 65535);
                                PES6_CALL(0x9B30B0, 0xA1454C);
                                p.word(v0, g.reg(v0) & 65535);
                                p.word(at, g.reg(v0) <= 32);
                                if (g.reg(at)) return setFrame(g.read<uint8_t>(0x5926E4));
                            }
                        }
                    }
                }
            }
            p.word(v1, p.ball());
            g.write(p.ball() + 5204, f[21]);
            p.word(v1, p.ball());
            g.write(p.ball() + 5212, f[20]);
            p.move(s3, p.ballDistanceSquared());
            p.word(s0, p.ballBearing());
            if (!p.owner())
            {
                p.word(v1, 0x590000);
                if (!before(0x5926F0))
                {
                    p.word(v0, g.read<uint8_t>(0x5926F0));
                    p.truncate(a1, 1, g.read<float>(p.player + 108));
                    p.truncate(a2, 0, g.read<float>(p.player + 112));
                    p.copy(a0, s1);
                    PES6_CALL(0x9B33A0, 0xA145FC);
                    p.word(at, g.reg64(v0) <= 64 * 64);
                    if (g.reg(at)) return setFrame(64);
                }
            }
            p.word(v0, g.read<uint8_t>(0x591E18));
            if (!g.reg(v0)) p.word(v0, p.owner());
            if (g.reg(v0))
            {
                g.write<uint8_t>(p.player + 68, 0);
                g.write(p.player + 108, f[23]);
                g.write(p.player + 112, f[22]);
                return answer(true);
            }
            p.word(v0, 0x590000);
            f[20] = g.read<float>(0x5926D8);
            p.word(a0, 80);
            PES6_CALL(0x2AE670, 0xA14648);
            return g.continueInOriginal(0xA14650);
        }

        // 97CD90. After a boundary correction, switch to idle, running or
        // class 22. The marked player goes through a separate reset.
        Result resetMovement(Guest &g)
        {
            Contest p{{g, 1}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0x97CF10); };
            const auto select = [&](uint32_t cls) {
                g.write<uint8_t>(p.player + 22, cls);
                g.write<uint16_t>(p.player + 24, 0);
            };
            p.copy(s0, a0);
            p.truncate(v1, 0, g.read<float>(p.player + 224));
            if (int32_t(g.reg(v1)) < 0) p.word(v1, -g.reg(v1));
            p.f[1] = FPU_CVT_S_W(int32_t(g.reg(v1)));
            p.word(v1, 0x46526400);
            p.f[0] = std::bit_cast<float>(g.reg(v1));
            if (!p.condition(FPU_C_OLE_S(p.f[1], p.f[0])))
            {
                p.copy(a0, s0);
                PES6_CALL(0xAA1110, 0x97CEB4);
                PES6_BACK(0x97CDE8);
            }
            p.word(v1, g.read<uint8_t>(0x591F14));
            if (g.reg(v1)) return finish();
            p.word(v1, p.id());
            p.word(v0, g.read<uint8_t>(0x591E18));
            if (g.reg(v1) == g.reg(v0))
            {
                p.copy(a0, s0);
                p.word(a1, 1);
                g.write<uint16_t>(p.player + 58, 0);
                PES6_CALL(0xA9D880, 0x97CECC);
                PES6_BACK(0x97CEAC);
                return finish();
            }
            PES6_CALL(0xA07B40, 0x97CE0C);
            if (!g.reg64(v0)) return finish();
            p.copy(a0, s0);
            PES6_CALL(0x997D60, 0x97CE1C);
            if (!g.reg64(v0)) return finish();
            p.word(v1, p.speed());
            if (p.controlState())
            {
                p.word(v1, g.reg(v1) != 0);
                select(g.reg(v1));
            }
            else if (!g.reg(v1))
            {
                select(0);
                PES6_BACK(0x97CEAC);
            }
            else
            {
                p.word(v1, p.owner());
                if (!g.reg(v1))
                {
                    p.word(a0, g.read<uint16_t>(p.ball() + 132));
                    p.word(v1, 1);
                }
                if (p.owner() || g.reg(a0) == 1)
                {
                    p.copy(a0, s0);
                    PES6_CALL(0xA09950, 0x97CEE8);
                    if (!g.reg64(v0))
                    {
                        p.word(v1, 1);
                        select(1);
                        PES6_BACK(0x97CEAC);
                        return finish();
                    }
                    PES6_BACK(0x97CE68);
                }
                p.word(v1, g.read<uint8_t>(0x591BE4) >> 2);
                p.word(a0, 22);
                g.write<uint8_t>(p.player + 79, g.reg(v1));
                select(22);
            }
            return finish();
        }

        // C7F590. Component 5 has two 88-byte instances. A pending request
        // changes visibility or refreshes the variant. The fade controller at
        // +4 updates both the parent and child even on ticks with no request.
        Result hudComponentFive(Guest &g)
        {
            State r{g, 1};
            if (!r.enter()) return Result::Declined;
            const auto current = [&] { return g.read<uint32_t>(g.reg(gp) - 19200); };
            const auto instance = [&] { return 0xCCC080 + current() * 88; };
            const auto flags = [&] { return g.read<uint8_t>(instance() + 16); };
            const auto live = [&] { return g.read<uint8_t>(instance() + 84) & 1; };
            const auto object = [&] { return g.read<uint32_t>(instance()); };
            const auto mark = [&](bool active) {
                r.word(a2, current());
                r.word(a1, instance());
                r.word(a0, g.read<uint8_t>(g.reg(a1) + 84));
                r.word(v1, active);
                r.word(v0, (g.reg(a0) & ~1u) | active);
                g.write<uint8_t>(g.reg(a1) + 84, g.reg(v0));
            };
            const auto apply = [&](uint32_t site, bool fade) {
                r.word(a0, object());
                r.copy(a1, s0);
                if (!g.call(fade ? 0x2F9010 : 0x2F9040, site)) return false;
                r.word(v1, 88 * current());
                r.word(v0, instance());
                r.word(a0, object());
                r.word(a1, 0);
                if (!g.call(0x2F9320, site + 48)) return false;
                r.copy(a0, v0);
                r.word(a1, 0);
                if (!g.call(0x2F96F0, site + 60)) return false;
                r.word(a0, g.read<uint32_t>(g.reg(v0) + 12));
                r.word(a1, g.reg(s0) & 255);
                return g.call(fade ? 0x1ED8F0 : 0x1EDAE0, site + 72);
            };
            const auto variant = [&](uint32_t site) {
                r.move(v0, uint64_t(flags()) << 60);
                r.word(s0, g.reg64(v0) >> 63);
                return apply(site, false);
            };
            r.word(a1, instance());
            if (flags() & 1)
            {
                g.write<uint8_t>(instance() + 16, flags() & ~1u);
                r.word(a0, 0);
                r.word(v1, 1);
                r.word(v0, live());
                if (!(flags() & 2))
                {
                    if (live())
                    {
                        r.word(a0, object());
                        PES6_CALL(0x2F9110, 0xC7F60C);
                        g.write(instance(), 0u);
                        mark(false);
                    }
                }
                else if (!live())
                {
                    PES6_CALL(0xC7F940, 0xC7F664);
                    if (int64_t(g.reg64(v0)) > 0)
                    {
                        r.word(v1, instance());
                        if (!variant(0xC7F6A8)) return Result::Resumed;
                        mark(true);
                    }
                }
            }
            if ((flags() & 4) && live())
            {
                g.write<uint8_t>(instance() + 16, flags() & ~4u);
                r.word(v1, 0);
                if (!variant(0xC7F7A8)) return Result::Resumed;
            }
            r.word(a1, current());
            r.word(v0, 1);
            r.word(v1, live());
            if (g.reg(v1))
            {
                r.copy(a0, a1);
                PES6_CALL(0xC8B230, 0xC7F830);
                r.word(a0, current());
            }
            else r.copy(a0, a1);
            const auto fadeState = [&](uint32_t target, uint32_t site) {
                r.word(v1, 88 * g.reg(a0));
                r.word(v0, 0xCCC080 + g.reg(v1));
                r.word(a0, g.reg(v0) + 4);
                return g.call(target, site);
            };
            if (!fadeState(0x2D5870, 0xC7F85C)) return Result::Resumed;
            r.word(v1, 1);
            if (g.reg64(v0) == 1)
            {
                r.word(a0, current());
                if (!fadeState(0x2D58A0, 0xC7F894)) return Result::Resumed;
                r.word(a2, current());
                r.word(v1, 1);
                r.word(a1, instance());
                r.word(a0, live());
                r.copy(s0, v0);
                if (g.reg(a0) && !apply(0xC7F8D8, true)) return Result::Resumed;
            }
            return r.finish(0xC7F930);
        }

        // 979270. Complete the twenty remaining movement exits from
        // FreeMovement::stopRun. A shared commit preserves the call sites,
        // which also identify the restart rule for each family of clips.
        Result finishFreeRun(Guest &g, uint32_t label)
        {
            Contest p{{g, 4}, g.reg(s3)};
            const auto answer = [&](bool ready) { return p.answer(ready, 0x97A6BC); };
            uint32_t request;
            unsigned restart = 5;
            bool stopSpeed = true;
            switch (label)
            {
            case 0x9795DC: request = 0x979BB0; break; // hold and await the next tick
            case 0x979624: request = 0x979BE8; break;
            case 0x979654: request = 0x979C08; break;
            case 0x97970C: request = 0x979C40; break;
            case 0x979724: request = 0x979C74; break;
            case 0x97976C: request = 0x979D24; break;
            case 0x97979C: request = 0x979DD4; break;
            case 0x9797D0: request = 0x979E84; break;
            case 0x979820: request = 0x979F34; restart = 4; break;
            case 0x979854: request = 0x979FE4; restart = 4; break;
            case 0x979884: request = 0x97A094; break;
            case 0x9798B4: request = 0x97A144; stopSpeed = false; break;
            case 0x9798CC: request = 0x97A1F0; stopSpeed = false; restart = 4; break;
            case 0x9798F8: request = 0x97A2A8; break;
            case 0x979918: request = 0x97A2C8; break;
            case 0x979A00: request = 0x97A324; stopSpeed = false; break;
            case 0x979A44: request = 0x97A3D8; break;
            case 0x979A88: request = 0x97A488; stopSpeed = false; restart = 4; break;
            case 0x979AB8: request = 0x97A540; stopSpeed = false; break;
            case 0x979AD0: request = 0x97A600; break;
            default: return Result::Declined;
            }
            if (label == 0x9798CC)
            {
                p.word(a0, p.info());
                p.word(v0, 0x41C00000);
                p.f[0] = 24.f;
                p.f[1] = g.read<float>(p.info() + 56);
                if (p.condition(FPU_C_OLT_S(p.f[1], p.f[0]))) return answer(false);
            }
            else
            {
                if (label == 0x9795DC || label == 0x979724 || label == 0x9798F8 ||
                    label == 0x979918 || label == 0x979AD0)
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x207D10, label);
                }
                if (!g.reg64(v0)) return answer(false);
            }

            const bool clearFirst = label == 0x979624 || label == 0x979A44;
            if (clearFirst) g.write(p.player + 28, 0u);
            if (label == 0x9798F8)
            {
                p.word(v0, 129);
                g.write<uint16_t>(p.player + 60, 129);
            }
            p.word(a0, p.info());
            p.word(a1, label == 0x979918 ? 0 : g.reg(s1) & 65535);
            p.word(a2, 0);
            PES6_CALL(0x209A00, request);
            if (label == 0x979918)
            {
                PES6_BACK(0x979928);
                return answer(false);
            }
            p.word(a0, p.info());
            p.copy(a1, s0);
            PES6_CALL(0x207390, request + 12);
            if (label == 0x9795DC)
            {
                g.write<uint8_t>(p.player + 63, g.read<uint8_t>(0x5926DE));
                g.write<uint8_t>(p.player + 65, 0);
                p.word(v0, p.moveDir());
                g.write<uint16_t>(p.player + 66, g.reg(v0));
                PES6_BACK(0x9795EC);
                return answer(false);
            }
            if (label == 0x9798F8)
            {
                p.word(a1, 0);
                PES6_BACK(0x979908);
                return answer(false);
            }
            if (stopSpeed && !clearFirst) g.write(p.player + 28, 0u);
            if (label == 0x979A88 || label == 0x979AB8)
            {
                if (label == 0x979AB8) g.write<uint8_t>(p.info() + 45, 0);
                const auto goal = p.angle(52);
                g.write<uint16_t>(p.player + 40, goal);
                g.write<uint16_t>(p.player + 66, goal);
            }
            if (g.reg64(s2) && label != 0x979624 && label != 0x979654)
            {
                if (label == 0x97970C)
                {
                    p.word(v0, 5);
                    g.write<uint16_t>(p.player + 24, 5);
                    PES6_BACK(0x979C5C);
                }
                else
                {
                    const auto level = p.byte(513);
                    p.word(v1, level);
                    const auto delay = level == 0 ? 12 : level == 1 ? 10 : level == 5 ? 6 : level == 6 ? 4 : 8;
                    g.write<uint8_t>(p.player + 98, g.read<uint8_t>(0x5926DC + delay));
                    g.write<uint16_t>(p.player + 24, restart);
                }
            }
            return answer(true);
        }

        // C877A0. Consume match HUD requests in producer order. The getters
        // clear pending bits, so independent requests must all be polled even
        // when they feed the same component. Values survive dispatch in the
        // saved registers or in the caller's scratch area above the RA slot.
        Result hudRequests(Guest &g)
        {
            State r{g, 4, 16, 48, 1};
            if (!r.enter()) return Result::Declined;
            auto f = g.ctx()->f;
            const auto pending = [&] { return g.reg64(v0) != 0; };
            const auto options = [&] { return g.read<uint16_t>(0x591DEE); };
            const auto side = [&] {
                r.word(v1, g.read<uint8_t>(0x591DCC));
                r.move(a0, g.reg64(v1) ^ g.reg64(v0));
            };
            const auto enable = [&](uint32_t mask) {
                if (pending()) r.word(v0, (options() & mask) != 0);
                r.word(a0, pending());
            };
            const auto readAndSet = [&](uint32_t read, uint32_t set, uint32_t site) {
                if (!g.call(read, site)) return false;
                r.copy(a0, v0);
                return g.call(set, site + 8);
            };
            const auto setPair = [&](uint32_t first, uint32_t second, uint32_t set, uint32_t site) {
                if (!g.call(first, site)) return false;
                r.copy(s0, v0);
                if (!g.call(second, site + 8)) return false;
                r.copy(a0, s0);
                r.copy(a1, v0);
                return g.call(set, site + 20);
            };
            PES6_CALL(0xB27420, 0xC877B8);
            if (pending())
            {
                PES6_CALL(0x1BDB60, 0xC877C8);
                r.word(a0, 1);
                PES6_CALL(0x1BDAB0, 0xC877D0);
            }
            else PES6_CALL(0x1BDB10, 0xC877E0);
            PES6_CALL(0xB26F20, 0xC877E8);
            if (pending())
            {
                PES6_CALL(0xB26EF0, 0xC877F8);
                r.copy(s1, v0);
                PES6_CALL(0xB26EC0, 0xC87800);
                r.copy(s0, v0);
                PES6_CALL(0xB26EA0, 0xC87808);
                r.copy(s2, v0);
                if (g.reg64(s1)) PES6_CALL(0xC8A8D0, 0xC87818);
                if (g.reg64(s0)) PES6_CALL(0xC8A6E0, 0xC87828);
                r.copy(a0, s2);
                PES6_CALL(0xC8AA10, 0xC87834);
            }
            PES6_CALL(0xB26DD0, 0xC8783C);
            if (pending())
            {
                PES6_CALL(0xB26DB0, 0xC8784C);
                if (pending())
                {
                    PES6_CALL(0xC7F1F0, 0xC8785C);
                    PES6_CALL(0xC7F300, 0xC87864);
                }
                else PES6_CALL(0xC7F170, 0xC87874);
            }
            PES6_CALL(0xB27110, 0xC8787C);
            if (pending())
            {
                PES6_CALL(0xB270D0, 0xC8788C);
                r.copy(s0, v0);
                PES6_CALL(0xB270E0, 0xC87894);
                if (!g.reg64(s0)) PES6_CALL(0xC784B0, 0xC878A4);
                else if (pending()) PES6_CALL(0xC78430, 0xC878BC);
                else
                {
                    r.word(at, int64_t(g.reg64(s0)) < 3);
                    if (!g.reg(at)) r.word(s0, 2);
                    r.word(a0, g.sp() + 120);
                    r.word(a1, g.sp() + 112);
                    r.word(a2, g.sp() + 104);
                    PES6_CALL(0xB27060, 0xC878E0);
                    r.copy(a0, s0);
                    r.word(a1, g.sp() + 120);
                    r.word(a2, g.sp() + 112);
                    r.word(a3, g.sp() + 104);
                    PES6_CALL(0xC78510, 0xC878F4);
                    PES6_CALL(0xC78710, 0xC878FC);
                }
            }

            // Per-side meters and visibility options.
            PES6_CALL(0xB26D20, 0xC87904);
            if (pending()) PES6_CALL(0xC92560, 0xC87914);
            PES6_CALL(0xB26C70, 0xC8791C);
            if (pending())
            {
                PES6_CALL(0xB26C50, 0xC8792C);
                r.copy(s0, v0);
                PES6_CALL(0xB26C40, 0xC87934);
                f[20] = f[0];
                PES6_CALL(0xB26C30, 0xC8793C);
                if (g.reg64(s0))
                {
                    f[12] = f[20];
                    side();
                    PES6_CALL(0xC92F60, 0xC87958);
                }
                else
                {
                    r.word(a0, 0);
                    PES6_CALL(0xC92E80, 0xC87968);
                }
            }
            PES6_CALL(0xB26B90, 0xC87970);
            if (pending())
            {
                PES6_CALL(0xB26B70, 0xC87980);
                r.copy(s0, v0);
                PES6_CALL(0xB26B50, 0xC87988);
                r.copy(a1, s0);
                side();
                PES6_CALL(0xC92EF0, 0xC8799C);
            }
            PES6_CALL(0xB26AD0, 0xC879A4);
            if (pending())
            {
                PES6_CALL(0xB26AB0, 0xC879B4);
                enable(16);
                PES6_CALL(0xC70720, 0xC879DC);
            }
            PES6_CALL(0xB26A30, 0xC879E4);
            if (pending())
            {
                PES6_CALL(0xB26A10, 0xC879F4);
                enable(8);
                PES6_CALL(0xC706F0, 0xC87A1C);
            }
            PES6_CALL(0xB269B0, 0xC87A24);
            if (pending()) PES6_CALL(0xC90BE0, 0xC87A34);
            PES6_CALL(0xB26950, 0xC87A3C);
            if (pending())
            {
                r.word(v0, options());
                r.word(a0, g.reg(v0) & 1);
                PES6_CALL(0xC90C60, 0xC87A54);
            }
            PES6_CALL(0xB268F0, 0xC87A5C);
            if (pending() && !readAndSet(0xB268E0, 0xC88D80, 0xC87A6C)) return Result::Resumed;
            PES6_CALL(0xB268B0, 0xC87A7C);
            if (pending() && !readAndSet(0xC88D20, 0xB26880, 0xC87A8C)) return Result::Resumed;
            PES6_CALL(0xB26760, 0xC87A9C);
            if (pending())
            {
                PES6_CALL(0xB266F0, 0xC87AAC);
                r.copy(s1, v0);
                PES6_CALL(0xB266D0, 0xC87AB4);
                r.copy(s0, v0);
                if (g.reg64(s1)) PES6_CALL(0xC8AC20, 0xC87AC4);
                if (g.reg64(s0) && !readAndSet(0xC8AB20, 0xB266A0, 0xC87AD4)) return Result::Resumed;
            }
            PES6_CALL(0xB265B0, 0xC87AE4);
            if (pending())
            {
                PES6_CALL(0xB26590, 0xC87AF4);
                r.copy(s1, v0);
                PES6_CALL(0xB26570, 0xC87AFC);
                r.copy(s0, v0);
                r.copy(a0, s1);
                PES6_CALL(0xC92370, 0xC87B08);
                r.copy(a0, s1);
                PES6_CALL(0xC81F90, 0xC87B10);
                if (g.reg64(s1) && g.reg64(s0)) PES6_CALL(0xC92310, 0xC87B28);
            }
            PES6_CALL(0xB263F0, 0xC87B30);
            if (pending())
            {
                PES6_CALL(0xB263C0, 0xC87B40);
                r.copy(s1, v0);
                PES6_CALL(0xB263A0, 0xC87B48);
                r.copy(s0, v0);
                PES6_CALL(0xB26370, 0xC87B50);
                if (g.reg64(s1))
                {
                    PES6_CALL(0x2D3EB0, 0xC87B60);
                    r.word(a0, g.reg(s0) & 255);
                    PES6_CALL(0x2D39A0, 0xC87B68);
                }
                else if (pending())
                {
                    r.word(a0, 0);
                    PES6_CALL(0x2D39A0, 0xC87B80);
                    PES6_CALL(0x2D3BC0, 0xC87B88);
                }
                else
                {
                    r.word(a0, g.reg(s0) & 255);
                    PES6_CALL(0x2D39A0, 0xC87B98);
                }
            }
            PES6_CALL(0xB262F0, 0xC87BA0);
            if (pending())
            {
                PES6_CALL(0xB262D0, 0xC87BB0);
                r.word(a0, g.reg(v0) & 255);
                PES6_CALL(0x2D3820, 0xC87BB8);
            }
            PES6_CALL(0xB262D0, 0xC87BC0);
            if (pending())
            {
                r.word(a0, 0);
                PES6_CALL(0xC81F90, 0xC87BD0);
            }
            PES6_CALL(0xB26250, 0xC87BD8);
            if (pending() && !readAndSet(0xB26230, 0x2D3CB0, 0xC87BE8)) return Result::Resumed;

            // Component refresh and panel transitions.
            PES6_CALL(0xB26140, 0xC87BF8);
            if (pending())
            {
                PES6_CALL(0xB26120, 0xC87C08);
                if (pending())
                {
                    if (!readAndSet(0xB260C0, 0xC81810, 0xC87C18)) return Result::Resumed;
                    PES6_CALL(0xB260F0, 0xC87C28);
                }
                else PES6_CALL(0xC81B20, 0xC87C38);
            }
            PES6_CALL(0xB260F0, 0xC87C40);
            if (pending())
            {
                PES6_CALL(0xB26120, 0xC87C50);
                if (pending() && !readAndSet(0xB260C0, 0xC81810, 0xC87C60)) return Result::Resumed;
            }
            PES6_CALL(0xB25CC0, 0xC87C70);
            if (pending())
            {
                PES6_CALL(0xB25CA0, 0xC87C80);
                r.word(a0, pending());
                PES6_CALL(0xC71FC0, pending() ? 0xC87C90 : 0xC87CA0);
            }
            PES6_CALL(0xB25C20, 0xC87CA8);
            if (pending() && !readAndSet(0xB25C00, 0xC82150, 0xC87CB8)) return Result::Resumed;
            PES6_CALL(0xB25BA0, 0xC87CC8);
            if (pending()) PES6_CALL(0xC82290, 0xC87CD8);
            PES6_CALL(0xB25AD0, 0xC87CE0);
            if (pending())
            {
                if (!readAndSet(0xB25A90, 0xC7CD50, 0xC87CF0)) return Result::Resumed;
                PES6_CALL(0xC7B920, 0xC87D00);
            }
            PES6_CALL(0xB25AA0, 0xC87D08);
            if (pending() && !readAndSet(0xB25A80, 0xC7CB70, 0xC87D18)) return Result::Resumed;
            PES6_CALL(0xB25A50, 0xC87D28);
            r.copy(s1, v0);
            PES6_CALL(0xB25A20, 0xC87D30);
            r.copy(s0, v0);
            if (g.reg64(s1)) PES6_CALL(0xC7CD10, 0xC87D40);
            if (g.reg64(s0)) PES6_CALL(0xC7CDB0, 0xC87D50);
            PES6_CALL(0xB259C0, 0xC87D58);
            if (pending())
            {
                if (!readAndSet(0xB259B0, 0xC7B8C0, 0xC87D68)) return Result::Resumed;
                PES6_CALL(0xC7CDB0, 0xC87D78);
            }
            PES6_CALL(0xB25980, 0xC87D80);
            r.copy(s1, v0);
            PES6_CALL(0xB25950, 0xC87D88);
            r.copy(s0, v0);
            if (g.reg64(s1)) PES6_CALL(0xC7B880, 0xC87D98);
            if (g.reg64(s0)) PES6_CALL(0xC7B920, 0xC87DA8);
            PES6_CALL(0xB257A0, 0xC87DB0);
            if (pending())
            {
                PES6_CALL(0xB25780, 0xC87DC0);
                if (!readAndSet(0xB25770, 0xC764E0, 0xC87DC8)) return Result::Resumed;
                r.copy(a0, v0);
                PES6_CALL(0xC88660, 0xC87DD8);
            }
            PES6_CALL(0xB25680, 0xC87DE0);
            if (pending())
            {
                PES6_CALL(0xB25660, 0xC87DF0);
                r.copy(s1, v0);
                PES6_CALL(0xB25650, 0xC87DF8);
                r.copy(s0, v0);
                r.copy(a0, s1);
                PES6_CALL(0xC87510, 0xC87E04);
                if (g.reg64(s1))
                {
                    r.copy(a0, s0);
                    PES6_CALL(0xC87630, 0xC87E14);
                }
            }
            PES6_CALL(0xB255D0, 0xC87E1C);
            if (pending()) PES6_CALL(0xC87680, 0xC87E2C);
            PES6_CALL(0xB251F0, 0xC87E34);
            if (pending())
            {
                PES6_CALL(0xB25180, 0xC87E44);
                r.copy(s0, v0);
                PES6_CALL(0xB25170, 0xC87E4C);
                r.copy(a0, s0);
                if (pending()) PES6_CALL(0xC80380, 0xC87E5C);
                else PES6_CALL(0xC80390, 0xC87E6C);
            }
            PES6_CALL(0xB251C0, 0xC87E74);
            if (pending())
            {
                PES6_CALL(0xB25160, 0xC87E84);
                r.copy(s1, v0);
                PES6_CALL(0xB25140, 0xC87E8C);
                r.copy(s0, v0);
                r.copy(a0, s1);
                PES6_CALL(0xC803E0, 0xC87E98);
                r.copy(a0, s0);
                PES6_CALL(0xC803B0, 0xC87EA0);
            }
            PES6_CALL(0xB25190, 0xC87EA8);
            if (pending())
            {
                PES6_CALL(0xB250F0, 0xC87EB8);
                r.copy(s0, v0);
                PES6_CALL(0xB250E0, 0xC87EC0);
                PES6_CALL(0xB25110, 0xC87EC8);
                if (pending()) PES6_CALL(0xC803A0, 0xC87ED8);
                else
                {
                    r.copy(a0, s0);
                    PES6_CALL(0xC80410, g.reg64(s0) ? 0xC87EF0 : 0xC87F00);
                }
            }
            PES6_CALL(0xB25060, 0xC87F08);
            if (pending() && !readAndSet(0xB25040, 0xC93DB0, 0xC87F18)) return Result::Resumed;
            PES6_CALL(0xB24C80, 0xC87F28);
            if (pending())
            {
                PES6_CALL(0xB24C50, 0xC87F38);
                r.copy(s2, v0);
                PES6_CALL(0xB24C00, 0xC87F40);
                r.copy(s3, v0);
                PES6_CALL(0xB24BE0, 0xC87F48);
                r.copy(s1, v0);
                PES6_CALL(0xB24B30, 0xC87F50);
                r.copy(s0, v0);
                PES6_CALL(0xB24C20, 0xC87F58);
                r.word(v1, 1);
                if (g.reg64(s1) == 1) PES6_CALL(0xC7A140, 0xC87F6C);
                else if (g.reg64(s0) == 1) PES6_CALL(0xC7A1B0, 0xC87F84);
                else if (g.reg64(s2) == 1) PES6_CALL(0xC7A260, 0xC87F9C);
                else if (g.reg64(v0) == 1) PES6_CALL(0xC79E60, 0xC87FB4);
                else
                {
                    r.copy(a0, s3);
                    PES6_CALL(0xC7A020, 0xC87FC4);
                }
            }
            PES6_CALL(0xB24BB0, 0xC87FCC);
            if (pending() && !readAndSet(0xB24BA0, 0xC7A0F0, 0xC87FDC)) return Result::Resumed;
            PES6_CALL(0xB24B70, 0xC87FEC);
            if (pending())
            {
                PES6_CALL(0xB24B60, 0xC87FFC);
                if (int64_t(g.reg64(v0)) < 0) PES6_CALL(0xC79EB0, 0xC8801C);
                else
                {
                    r.copy(a0, v0);
                    PES6_CALL(0xC79F10, 0xC8800C);
                }
            }
            PES6_CALL(0xB25EA0, 0xC88024);
            if (pending())
            {
                PES6_CALL(0xB25E90, 0xC88034);
                if (pending()) PES6_CALL(0x2D9280, 0xC88044);
                else PES6_CALL(0x2D9230, 0xC88054);
            }
            PES6_CALL(0xB25E70, 0xC8805C);
            if (pending())
            {
                PES6_CALL(0xB25E50, 0xC8806C);
                r.word(a0, pending());
                PES6_CALL(0x2D9080, pending() ? 0xC8807C : 0xC8808C);
            }

            // Player IDs 1..22, two independent sides, then replay slots.
            PES6_CALL(0xB25E20, 0xC88094);
            if (pending())
            {
                PES6_CALL(0xB25E00, 0xC880A4);
                r.copy(s2, v0);
                PES6_CALL(0xB25DF0, 0xC880AC);
                r.copy(s1, v0);
                PES6_CALL(0xB25DE0, 0xC880B4);
                r.copy(s0, v0);
                r.word(a0, g.sp() + 136);
                r.word(a1, g.sp() + 132);
                r.word(a2, g.sp() + 143);
                r.word(a3, g.sp() + 142);
                PES6_CALL(0xB25DA0, 0xC880CC);
                r.copy(a0, s2);
                PES6_CALL(0xC7D680, 0xC880D4);
                r.copy(a0, s2);
                PES6_CALL(0xC81F90, 0xC880DC);
                const auto player = [&](int reg) {
                    if (int64_t(g.reg64(reg)) <= 0) return false;
                    r.word(at, g.reg64(reg) < 23);
                    return g.reg(at) != 0;
                };
                if (g.reg64(s2) && player(s1))
                {
                    r.copy(a0, s1);
                    PES6_CALL(0xC7D5B0, 0xC88108);
                    if (player(s0))
                    {
                        r.copy(a0, s0);
                        PES6_CALL(0xC7D4F0, 0xC8812C);
                    }
                    r.word(a0, g.read<uint32_t>(g.sp() + 136));
                    if (int32_t(g.reg(a0)) >= 0)
                    {
                        r.word(a2, g.read<uint8_t>(g.sp() + 143));
                        r.word(a3, g.read<uint8_t>(g.sp() + 142));
                        r.word(a1, g.read<uint32_t>(g.sp() + 132));
                        PES6_CALL(0xC7D400, 0xC88148);
                    }
                }
            }
            PES6_CALL(0xB245D0, 0xC88150);
            if (pending() && !setPair(0xB245B0, 0xB24590, 0xC7BEC0, 0xC88160)) return Result::Resumed;
            PES6_CALL(0xB244F0, 0xC8817C);
            if (pending() && !setPair(0xB244D0, 0xB244B0, 0xC6F940, 0xC8818C)) return Result::Resumed;
            PES6_CALL(0xB242F0, 0xC881A8);
            if (pending())
            {
                r.word(s1, 0);
                for (;;)
                {
                    r.copy(a0, s1);
                    PES6_CALL(0xB242A0, 0xC881BC);
                    if (pending())
                    {
                        r.copy(a0, s1);
                        PES6_CALL(0xB24250, 0xC881CC);
                        r.copy(s0, v0);
                        r.copy(a0, s1);
                        PES6_CALL(0xB24200, 0xC881D8);
                        r.copy(a0, s0);
                        r.copy(a2, v0);
                        r.copy(a1, s1);
                        PES6_CALL(0xC6F420, 0xC881E8);
                    }
                    r.word(s1, g.reg(s1) + 1);
                    r.word(v0, g.reg(s1) < 2);
                    if (!pending()) break;
                    PES6_BACK(0xC881BC);
                }
            }
            PES6_CALL(0xB24130, 0xC88200);
            if (pending())
            {
                PES6_CALL(0xB24110, 0xC88210);
                if (pending())
                {
                    PES6_CALL(0xC6DF20, 0xC88220);
                    PES6_CALL(0xC6E060, 0xC88228);
                }
                else PES6_CALL(0xC6DEC0, 0xC88238);
            }
            PES6_CALL(0x2DCA30, 0xC88240);
            if (!pending()) return r.finish(0xC88310);
            PES6_CALL(0xB23F30, 0xC88250);
            if (pending())
            {
                PES6_CALL(0xB23EF0, 0xC88260);
                r.copy(s0, v0);
                r.word(s1, 0);
                for (;;)
                {
                    r.move(v0, g.reg64(s0) & (1u << g.reg(s1)));
                    if (pending())
                    {
                        r.copy(a0, s1);
                        PES6_CALL(0xB23ED0, 0xC88284);
                        r.copy(a1, v0);
                        r.copy(a0, s1);
                        PES6_CALL(0xC773D0, 0xC88290);
                    }
                    r.word(s1, g.reg(s1) + 1);
                    r.word(v0, g.reg(s1) < 4);
                    if (!pending()) break;
                    PES6_BACK(0xC88274);
                }
            }
            PES6_CALL(0xB23E20, 0xC882A8);
            if (pending())
            {
                PES6_CALL(0xB23DB0, 0xC882B8);
                r.copy(s1, v0);
                PES6_CALL(0xB23D90, 0xC882C0);
                r.copy(s0, v0);
                PES6_CALL(0xB23D80, 0xC882C8);
                r.copy(a0, s1);
                r.copy(a1, s0);
                r.copy(a2, v0);
                PES6_CALL(0x87B490, 0xC882D8);
                PES6_CALL(0xB23DD0, 0xC882E0);
                if (pending()) PES6_CALL(0x87B440, 0xC882F0);
            }
            return r.finish(0xC88310);
        }

        // BC44F0. Set up the side, direction and two nested end zones used
        // in a late-match decision. The table of outcomes after the score
        // comparison still runs in EE.
        Result matchZoneDecision(Guest &g)
        {
            Contest p{{g, 9, 0, 112}};
            if (!p.enter()) return Result::Declined;
            p.word(s4, 0);
            p.word(s3, 0);
            PES6_CALL(0x9B2B30, 0xBC4520);
            p.copy(s0, v0);
            p.word(s2, g.read<int8_t>(g.reg(gp) - 19484));
            p.word(s1, int32_t(g.reg(s2)) <= 0);
            const auto opposite = g.read<uint8_t>(0x58E802) ^ g.reg(s1);
            p.word(s5, 1);
            if (opposite)
            {
                p.word(v0, -1);
                SET_GPR_VEC(g.ctx(), s5, g.reg128(v0));
            }
            p.word(v1, p.ball());
            p.truncate(a0, 0, g.read<float>(p.ball() + 16));
            const auto x = int32_t(g.reg(a0)) > 0 ? g.reg(a0) : -g.reg(a0);
            const auto zone = [&](int32_t length, int32_t width, unsigned slot) {
                bool inside = false;
                if (int32_t(x) >= length)
                {
                    p.truncate(v0, 0, g.read<float>(p.ball() + 24));
                    const auto z = int32_t(g.reg(v0)) > 0 ? g.reg(v0) : -g.reg(v0);
                    inside = int32_t(z) < width;
                    p.word(at, inside);
                }
                p.word(v0, inside);
                g.write128(g.sp() + slot, g.reg128(v0));
            };
            zone(7241, 6161, 240);
            p.word(a0, x);
            zone(9241, 5161, 224);
            p.word(a1, !g.reg(v0));
            g.write(g.sp() + 256, 0u);
            p.word(s6, 0);
            if (!g.read<uint32_t>(0x591E0C) && !g.read<uint16_t>(0xCBCDE8) && !g.read<uint16_t>(0xCBD2A0))
            {
                const auto ticks = g.read<int16_t>(0x591E10);
                p.word(a0, ticks);
                if (!ticks) g.write(g.sp() + 256, 1u);
                p.word(at, ticks < 3 * g.read<uint8_t>(0x591BE4));
                p.copy(s6, at);
            }
            p.word(v1, g.read<uint8_t>(0x591DCD));
            p.word(v0, g.reg(v1) == 2 ? 2 : 3);
            p.word(s7, g.reg(v1) == 2 || g.reg(v1) == 3);
            PES6_CALL(0x292B10, 0xBC46BC);
            p.copy(fp, v0);
            PES6_CALL(0x292AA0, 0xBC46C4);
            g.write128(g.sp() + 208, g.reg128(v0));
            PES6_CALL(0x292A30, 0xBC46CC);
            g.write128(g.sp() + 192, g.reg128(v0));
            PES6_CALL(0x2929C0, 0xBC46D4);
            p.copy(a0, s1);
            p.copy(a1, fp);
            SET_GPR_VEC(g.ctx(), a2, g.read<__m128i>(g.sp() + 208));
            SET_GPR_VEC(g.ctx(), a3, g.read<__m128i>(g.sp() + 192));
            p.copy(t0, v0);
            p.copy(t1, s7);
            PES6_CALL(0xBDBD60, 0xBC46F0);
            return g.continueInOriginal(0xBC46F8);
        }

        // A315B0. Choose a chase bearing using the rival's projected motion,
        // displace the intercept along it, then clamp against the goal and
        // touchlines. All angles wrap at 65536.
        Result adjustChasePoint(Guest &g)
        {
            Contest p{{g, 7, 16, 0, 2}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0xA31D18); };
            auto f = p.f;
            p.copy(s4, a0);
            p.copy(s3, a1);
            p.copy(s2, a2);
            const auto opponent = p.record(p.rival());
            const auto ballAngle = [&] { return g.read<uint16_t>(p.ball() + 88); };
            const auto ballSpeed = [&] { return g.read<int32_t>(p.ball() + 80); };
            const auto goalLine = [&] {
                p.word(v1, g.read<int16_t>(p.player + 20));
                p.word(v0, 0xC6526400);
                f[0] = std::bit_cast<float>(g.reg(v0));
                f[1] = FPU_CVT_S_W(int32_t(g.reg(v1)));
                f[14] = ps2::mul(f[0], f[1]);
                f[15] = 0;
            };
            p.word(s0, opponent);
            p.word(s1, p.angle(42) ^ 32768);
            p.word(v0, p.ball());
            f[21] = g.read<float>(p.ball() + 5204);
            f[20] = g.read<float>(p.ball() + 5212);
            const uint32_t scaled = g.read<uint32_t>(opponent + 28) * 1800;
            p.product(0x78787879, int32_t(scaled));
            p.word(a1, scaled >> 31);
            p.word(a0, (int32_t(g.ctx()->hi) >> 12) + g.reg(a1));
            p.word(s5, g.reg(a0) & 65535);
            p.word(v1, ballSpeed());
            p.word(at, ballSpeed() <= 2048);
            if (!g.reg(at))
            {
                p.word(a0, ballAngle());
                p.copy(a1, s1);
                PES6_CALL(0x9B30B0, 0xA316A4);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) < 64);
                if (g.reg(at))
                {
                    p.word(v0, p.ball());
                    p.copy(a1, s1);
                    p.word(a0, ballAngle());
                    p.copy(a2, s5);
                    PES6_CALL(0x9B32D0, 0xA316C8);
                    p.word(s1, g.reg(v0) & 65535);
                }
            }

            // Project the point with the other player's velocity and measure
            // the bearing from our own goal. Large errors can be blended away.
            p.word(a1, g.read<uint8_t>(0x5926E0));
            p.word(a0, p.ball());
            f[4] = g.read<float>(opponent + 240);
            f[3] = g.read<float>(opponent + 248);
            f[2] = FPU_CVT_S_W(g.reg(a1));
            const auto project = [&](unsigned axis, float rate) {
                FPU_SET_ACC(g.ctx(), ps2::add(0, g.read<float>(p.ball() + 5204 + axis)));
                return ps2::add(g.ctx()->f_acc, ps2::mul(rate, f[2]));
            };
            f[12] = project(0, f[4]);
            f[13] = project(8, f[3]);
            goalLine();
            PES6_CALL(0x9B34C0, 0xA31BD8);
            p.word(s5, g.reg(v0) & 65535);
            p.copy(a0, s2);
            p.copy(a1, s1);
            PES6_CALL(0x9B30B0, 0xA31BE8);
            p.word(v1, g.reg(v0) & 65535);
            p.word(v0, g.read<uint32_t>(0x5922A8));
            p.word(at, int32_t(g.reg(v0)) < 3);
            const bool early = g.reg(at);
            if (!early) PES6_BACK(0xA316E8);
            else
            {
                p.copy(v0, v1);
                PES6_BACK(0xA316DC);
                p.word(at, g.reg(v0) < 73);
            }
            bool blend = false;
            if (early && !g.reg(at))
            {
                p.word(v1, g.read<uint8_t>(opponent));
                p.word(v0, g.read<uint8_t>(0x591E19));
                if (g.reg(v1) == g.reg(v0))
                {
                    p.word(v1, p.ball());
                    p.word(v0, ballSpeed());
                    p.word(at, ballSpeed() <= 2048);
                    if (!g.reg(at))
                    {
                        p.word(a1, p.angle(42));
                        p.word(a0, ballAngle());
                        PES6_CALL(0x9B30B0, 0xA3171C);
                        p.word(v0, (g.reg(v0) & 65535) < 40);
                        if (!g.reg(v0))
                        {
                            p.word(v1, p.value(284));
                            p.word(v0, g.reg64(v1) < 0x1900000);
                            blend = !g.reg(v0);
                        }
                    }
                }
            }
            if (blend)
            {
                p.truncate(v0, 0, g.read<float>(p.ball() + 2940));
                if (int32_t(g.reg(v0)) < 0) p.word(v0, -g.reg(v0));
                f[2] = std::bit_cast<float>(0x46086400u);
                f[1] = g.fdiv(ps2::mul(2048.f, ps2::sub(f[2], FPU_CVT_S_W(int32_t(g.reg(v0))))), f[2]);
                f[0] = 2147483648.f;
                const bool high = p.condition(FPU_C_OLE_S(f[0], f[1]));
                p.word(v0, high ? 0x80000000u : 0x4F000000u);
                p.truncate(v1, 0, high ? ps2::sub(f[1], f[0]) : f[1]);
                p.word(v1, g.reg(v1) & 65535);
                p.copy(s6, v1);
                p.copy(a0, s5);
                p.copy(a1, s1);
                p.word(a2, 2048);
                PES6_CALL(0x9B32D0, 0xA317F0);
                p.word(a1, g.reg(v0) & 65535);
                p.word(v0, p.ball());
                p.word(a0, ballAngle());
                p.copy(a2, s6);
                PES6_CALL(0x9B32D0, 0xA31804);
                p.word(s1, g.reg(v0) & 65535);
            }
            else p.copy(s1, s5);
            p.copy(a0, s1);
            p.copy(a1, s2);
            PES6_CALL(0x9B3070, 0xA3181C);
            p.copy(a0, s4);
            PES6_CALL(0xA09950, 0xA31824);
            p.word(v1, 1);
            bool fromBall = false;
            if (g.reg64(v0) == 1)
            {
                PES6_CALL(0xAB4460, 0xA31C10);
                p.word(at, int64_t(g.reg64(v0)) < 2);
                if (!g.reg(at))
                {
                    p.word(v1, g.read<uint16_t>(p.ball() + 132));
                    p.word(v0, 1);
                    fromBall = g.reg(v1) == 1;
                }
                if (fromBall)
                {
                    p.word(v0, 0);
                    PES6_BACK(0xA3183C);
                }
                else PES6_BACK(0xA31838);
            }
            if (!fromBall)
            {
                p.word(v0, 1);
                p.word(a1, p.angle(42));
                p.copy(a0, s2);
                PES6_CALL(0x9B30B0, 0xA3184C);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) <= 56);
                if (g.reg(at))
                {
                    p.word(v0, ballSpeed());
                    p.word(at, ballSpeed() <= 3072);
                    if (!g.reg(at))
                    {
                        p.copy(a0, s4);
                        PES6_CALL(0xA9C640, 0xA31878);
                        p.copy(a0, s2);
                        p.copy(a1, v0);
                        PES6_CALL(0x9B30B0, 0xA31884);
                        p.word(v0, (g.reg(v0) & 65535) < 112);
                        if (!g.reg(v0))
                        {
                            p.word(v0, p.ball());
                            p.word(a1, ballAngle());
                            p.copy(a0, s2);
                            PES6_CALL(0x9B30B0, 0xA318A4);
                            p.word(v1, (g.reg(v0) & 65535) < 120);
                            if (!g.reg(v1))
                            {
                                p.word(v1, g.reg(s3) & 65535);
                                p.word(at, g.reg(v1) < 1024);
                                if (g.reg(at))
                                {
                                    for (unsigned axis : {0, 8})
                                    {
                                        p.word(v1, p.ball());
                                        f[1] = g.read<float>(p.player + 224 + axis);
                                        f[0] = ps2::add(f[1], g.read<float>(p.player + 240 + axis));
                                        g.write(p.ball() + 5204 + axis, f[0]);
                                    }
                                    return finish();
                                }
                            }
                        }
                    }
                }
            }

            // Select the origin of the offset. The live ball is integer
            // valued, the predicted position and the cached point are floats.
            if (fromBall)
            {
                f[2] = g.read<float>(0x591F1C);
                f[12] = FPU_CVT_S_W(std::bit_cast<int32_t>(f[2]));
                f[13] = FPU_CVT_S_W(g.read<int32_t>(0x591F20));
                goalLine();
                PES6_CALL(0x9B34C0, 0xA31C78);
                p.word(s1, g.reg(s3) & 65535);
                p.word(s0, g.reg(v0) & 65535);
                p.copy(a0, s0);
                p.copy(a1, s1);
                PES6_CALL(0xBBB990, 0xA31C8C);
                p.word(v1, g.read<uint32_t>(0x591F1C));
                p.word(a2, p.ball());
                p.copy(a0, s0);
                p.copy(a1, s1);
                p.word(v0, g.reg(v1) + g.reg(v0));
                f[0] = FPU_CVT_S_W(int32_t(g.reg(v0)));
                g.write(p.ball() + 5204, f[0]);
                PES6_CALL(0xBBB9C0, 0xA31CB8);
                p.word(a0, p.ball());
                p.word(v1, g.read<uint32_t>(0x591F20) + g.reg(v0));
                f[0] = FPU_CVT_S_W(int32_t(g.reg(v1)));
                g.write(p.ball() + 5212, f[0]);
                PES6_BACK(0xA31A5C);
            }
            else if (p.owner())
            {
                p.word(v0, p.owner());
                p.word(s2, p.ball());
                p.word(s3, g.reg(s3) & 65535);
                p.copy(a0, s1);
                p.copy(a1, s3);
                PES6_CALL(0xBBB990, 0xA31914);
                f[1] = FPU_CVT_S_W(int32_t(g.reg(v0)));
                p.copy(a0, s1);
                f[0] = ps2::add(g.read<float>(g.reg(s2) + 1148), f[1]);
                g.write(g.reg(s2) + 5204, f[0]);
                p.word(s1, p.ball());
                p.copy(a1, s3);
                PES6_CALL(0xBBB9C0, 0xA31938);
                f[1] = FPU_CVT_S_W(int32_t(g.reg(v0)));
                f[0] = ps2::add(g.read<float>(g.reg(s1) + 2940), f[1]);
                g.write(g.reg(s1) + 5212, f[0]);
                p.word(v1, g.read<uint32_t>(opponent + 292));
                p.word(at, g.reg64(v1) <= 0x2400000);
                if (!g.reg(at))
                {
                    p.truncate(v1, 0, f[20]);
                    if (int32_t(g.reg(v1)) < 0) p.word(v1, -g.reg(v1));
                    if (int32_t(g.reg(v1)) >= 512)
                    {
                        f[1] = g.read<float>(p.ball() + 5212);
                        const bool left = p.condition(FPU_C_OLE_S(f[1], g.read<float>(opponent + 232)));
                        f[0] = left ? ps2::sub(f[1], 128.f) : ps2::add(f[1], 128.f);
                        g.write(p.ball() + 5212, f[0]);
                    }
                }
            }
            else
            {
                f[12] = f[21];
                f[13] = f[20];
                goalLine();
                PES6_CALL(0x9B34C0, 0xA31A0C);
                p.word(s1, g.reg(s3) & 65535);
                p.word(s0, g.reg(v0) & 65535);
                p.copy(a0, s0);
                p.copy(a1, s1);
                PES6_CALL(0xBBB990, 0xA31A20);
                f[0] = ps2::add(f[21], FPU_CVT_S_W(int32_t(g.reg(v0))));
                p.copy(a0, s0);
                p.copy(a1, s1);
                p.word(v0, p.ball());
                g.write(p.ball() + 5204, f[0]);
                PES6_CALL(0xBBB9C0, 0xA31A40);
                f[0] = ps2::add(f[20], FPU_CVT_S_W(int32_t(g.reg(v0))));
                g.write(p.ball() + 5212, f[0]);
            }
            p.word(a0, g.read<int16_t>(p.player + 20));
            p.word(a1, p.ball());
            f[0] = std::bit_cast<float>(0xC6516400u);
            f[2] = FPU_CVT_S_W(int32_t(g.reg(a0)));
            f[1] = ps2::mul(f[2], g.read<float>(p.ball() + 5204));
            p.word(v1, p.ball() + 5204);
            if (p.condition(FPU_C_OLT_S(f[1], f[0])))
            {
                f[0] = ps2::mul(f[0], f[2]);
                g.write(g.reg(v1), f[0]);
                PES6_BACK(0xA31A90);
            }
            p.word(a0, p.ball() + 5212);
            f[2] = g.read<float>(g.reg(a0));
            p.truncate(v1, 0, f[2]);
            if (int32_t(g.reg(v1)) < 0) p.word(v1, -g.reg(v1));
            f[1] = FPU_CVT_S_W(int32_t(g.reg(v1)));
            p.word(v1, 0x46076400);
            f[0] = std::bit_cast<float>(g.reg(v1));
            if (!p.condition(FPU_C_OLE_S(f[1], f[0])))
            {
                f[1] = p.condition(FPU_C_OLT_S(f[2], 0.f)) ? -1.f : 1.f;
                f[0] = ps2::mul(f[0], f[1]);
                g.write(g.reg(a0), f[0]);
            }
            return finish();
        }

        // C788B0. Component 6 has a 68-byte record with a fade controller
        // at +4, step at +16 and hold timer at +20. The parent, its first
        // child and all text objects share a variant and an opacity.
        Result hudComponentSix(Guest &g)
        {
            constexpr uint32_t table = 0xCB4C70;
            for (unsigned i = 0; i < 8; ++i)
            {
                switch (g.read<uint32_t>(table + 4 * i))
                {
                case 0xC78CF0: case 0xC78D14: case 0xC78E50: case 0xC78E7C:
                case 0xC78FA8: case 0xC78FD8: case 0xC78FFC: case 0xC79028: break;
                default: return Result::Declined;
                }
            }
            State r{g, 3, 16, 0, 1};
            if (!r.enter()) return Result::Declined;
            auto f = g.ctx()->f;
            const auto current = [&] { return g.read<uint32_t>(g.reg(gp) - 19252); };
            const auto record = [&] { return 0xCCBE90 + 68 * current(); };
            const auto flags = [&] { return g.read<uint8_t>(record() + 28); };
            const auto live = [&] { return g.read<uint8_t>(record() + 64) & 1; };
            const auto object = [&] { return g.read<uint32_t>(record()); };
            const auto mark = [&](bool active) {
                r.word(a2, current());
                r.word(v1, active);
                r.word(a1, record());
                r.word(a0, g.read<uint8_t>(g.reg(a1) + 64));
                r.word(v0, (g.reg(a0) & ~1u) | active);
                g.write<uint8_t>(g.reg(a1) + 64, g.reg(v0));
                r.word(s0, active ? 0 : 255);
            };
            const auto address = [&](uint32_t offset = 0) {
                r.word(v1, 68 * current());
                r.word(v0, record() + offset);
            };
            // Each of the six paths uses the same relative call sites. Count
            // is queried again after updating each child, including the last.
            const auto apply = [&](uint32_t site, uint32_t value, int index, bool variant) {
                r.word(a0, object());
                r.word(a1, value);
                if (!g.call(variant ? 0x2F9040 : 0x2F8FE0, site)) return false;
                const auto child = [&](uint32_t start, bool text) {
                    address();
                    r.word(a0, object());
                    r.word(a1, text);
                    if (!g.call(0x2F9320, start)) return false;
                    r.copy(a0, v0);
                    r.word(a1, text ? g.reg(index) : 0);
                    if (!g.call(0x2F96F0, start + 12)) return false;
                    r.word(a0, g.read<uint32_t>(g.reg(v0) + 12));
                    r.word(a1, value & 255);
                    const auto set = text ? (variant ? 0x1DF4F0 : 0x1DF420) : (variant ? 0x1EDAE0 : 0x1ED8F0);
                    return g.call(set, start + 24);
                };
                if (!child(site + 40, false)) return false;
                const auto count = site + 104;
                address(12);
                r.word(a0, g.read<uint32_t>(record() + 12));
                r.word(index, 0);
                if (!g.call(0x2F9070, count)) return false;
                const int last = index == s0 ? v1 : v0;
                r.word(last, g.reg(v0) - 1);
                if (int32_t(g.reg(last)) < 0) return true;
                for (;;)
                {
                    if (!child(count + 52, true)) return false;
                    address();
                    r.word(a0, g.read<uint32_t>(record() + 12));
                    r.word(index, g.reg(index) + 1);
                    if (!g.call(0x2F9070, count + 116)) return false;
                    r.word(last, g.reg(v0) - 1);
                    r.word(at, int32_t(g.reg(last)) < int32_t(g.reg(index)));
                    if (g.reg(at)) return true;
                    r.word(a0, current());
                    if (g.backEdge(count + 24)) return false;
                }
            };
            const auto variant = [&](uint32_t site, int value, int index) {
                r.move(v0, uint64_t(flags()) << 60);
                r.word(value, g.reg64(v0) >> 63);
                return apply(site, g.reg(value), index, true);
            };
            r.word(s0, g.read<uint32_t>(record() + 16));
            if (flags() & 1)
            {
                r.word(a1, record());
                r.word(a0, 0);
                r.word(v1, 1);
                g.write<uint8_t>(record() + 28, flags() & ~1u);
                r.word(v0, live());
                if (!(flags() & 2))
                {
                    if (live())
                    {
                        r.word(a0, object());
                        PES6_CALL(0x2F9110, 0xC78940);
                        g.write(record(), 0u);
                        mark(false);
                    }
                }
                else if (!live())
                {
                    PES6_CALL(0xC79360, 0xC78994);
                    if (int64_t(g.reg64(v0)) > 0)
                    {
                        r.word(v1, record());
                        if (!variant(0xC789D0, s0, s1)) return Result::Resumed;
                        mark(true);
                    }
                }
            }
            if ((flags() & 4) && live())
            {
                g.write<uint8_t>(record() + 28, flags() & ~4u);
                r.word(v1, 0);
                if (!variant(0xC78B6C, s1, s2)) return Result::Resumed;
            }
            if (live())
            {
                r.word(a1, current());
                r.word(a0, current() * 68);
                r.word(v0, 1);
                r.word(v1, 1);
                PES6_CALL(0xC8B230, 0xC78C90);
            }
            r.word(a1, current());
            r.word(a0, record());
            r.word(v0, 1);
            r.word(v1, live());
            if (g.reg(v1))
            {
                r.word(at, g.reg64(s0) < 8);
                if (g.reg(at))
                {
                    r.word(v1, table);
                    r.word(v0, g.read<uint32_t>(table + 4 * g.reg(s0)));
                    const auto start = [&](uint32_t site, uint32_t level, uint32_t duration) {
                        r.word(s1, record() + 4);
                        r.copy(a0, s1);
                        r.word(a1, level);
                        if (!g.call(0x2D5980, site)) return false;
                        r.copy(a0, s1);
                        r.word(a1, duration);
                        return g.call(0x2D5960, site + 12);
                    };
                    bool advance = true;
                    switch (g.reg(v0))
                    {
                    case 0xC78CF0:
                        if (!start(0xC78CF8, 0, 0)) return Result::Resumed;
                        break;
                    case 0xC78D14:
                        if (!apply(0xC78D18, 0, s1, false)) return Result::Resumed;
                        address();
                        if (!start(0xC78E34, 255, 16)) return Result::Resumed;
                        break;
                    case 0xC78E50:
                    case 0xC78FFC:
                        r.word(a0, record() + 4);
                        r.word(s1, 0);
                        PES6_CALL(0x2D5870, g.reg(v0) == 0xC78E50 ? 0xC78E54 : 0xC79000);
                        advance = !g.reg64(v0);
                        r.word(s1, advance);
                        r.word(v0, 1);
                        break;
                    case 0xC78E7C:
                        if (!apply(0xC78E80, 255, s1, false)) return Result::Resumed;
                        address();
                        r.word(a1, 0);
                        r.word(a0, record() + 20);
                        PES6_CALL(0x2D5630, 0xC78F98);
                        break;
                    case 0xC78FA8:
                        r.word(a0, record() + 20);
                        r.word(s1, 0);
                        PES6_CALL(0x2D55B0, 0xC78FAC);
                        r.word(v1, 1);
                        advance = g.reg64(v0) == 1;
                        r.word(s1, advance);
                        r.word(v0, 1);
                        break;
                    case 0xC78FD8:
                        if (!start(0xC78FE0, 0, 16)) return Result::Resumed;
                        break;
                    case 0xC79028:
                        if (!apply(0xC7902C, 0, s1, false)) return Result::Resumed;
                        break;
                    }
                    if (advance) r.word(s0, g.reg(s0) + 1);
                }
            }
            r.word(a1, current());
            r.word(v1, record() + 16);
            r.word(v0, record());
            g.write(g.reg(v1), g.reg(s0));
            r.word(a0, record() + 4);
            PES6_CALL(0x2D5870, 0xC79150);
            r.word(v1, 1);
            if (g.reg64(v0) == 1)
            {
                address();
                r.word(a0, record() + 4);
                PES6_CALL(0x2D58A0, 0xC79180);
                r.word(a2, current());
                r.word(v1, 1);
                r.word(a1, record());
                r.word(a0, live());
                r.copy(s1, v0);
                if (g.reg(a0) && !apply(0xC791BC, g.reg(s1), s0, false)) return Result::Resumed;
            }
            r.word(a2, current());
            r.word(v1, 1);
            r.word(a1, record());
            r.word(a0, live());
            if (g.reg(a0))
            {
                f[3] = g.read<float>(0x3FB10C);
                f[2] = ps2::add(f[3], g.read<float>(0x3FB110));
                r.word(v1, 0x40000000);
                r.word(v0, 0x451C4000);
                f[20] = g.fdiv(f[2], 2.f);
                f[1] = 2500.f;
                f[0] = ps2::sub(f[20], f[1]);
                if (r.condition(FPU_C_OLT_S(f[0], f[3]))) f[20] = ps2::add(f[1], f[3]);
                r.word(a0, object());
                f[12] = f[20];
                PES6_CALL(0x2F9370, 0xC7932C);
                r.copy(a0, v0);
                PES6_CALL(0x1D7880, 0xC79338);
            }
            return r.finish(0xC79354);
        }

        // 27D0B0. Compute the world position used by animated contact tests.
        // Ordinary bones use a pose matrix. Auxiliary nodes have per-row
        // scales and 272-byte records. The model uses a reflected X axis.
        Result boneWorldPosition(Guest &g)
        {
            Contest p{{g, 7, 16, 144, 1}};
            if (!p.enter()) return Result::Declined;
            const auto finish = [&] { return p.finish(0x27D2DC); };
            const auto frame = g.sp();
            auto f = p.f;
            p.word(v1, 2);
            p.copy(s4, a1);
            p.copy(s5, a0);
            p.word(s3, g.read<uint32_t>(p.info()));
            p.word(a1, g.read<uint8_t>(g.reg(s3) + 1));
            if (g.reg(a1) != 2) return finish();
            p.word(s2, g.read<uint32_t>(g.reg(s3) + 16));
            p.word(v0, g.read<uint32_t>(g.read<uint32_t>(g.reg(s2) + 40) + 4));
            p.word(s1, g.read<uint32_t>(g.reg(v0)));
            p.word(a1, frame + 144);
            PES6_CALL(0x270530, 0x27D104);
            p.word(s0, frame + 148);
            p.word(s6, frame + 152);
            p.word(v1, 0xBE4CCCCD);
            p.word(v0, 0x3E4CCCCD);
            f[4] = -0.2f;
            f[2] = 0.2f;
            f[3] = ps2::mul(g.read<float>(frame + 144), f[4]);
            f[1] = ps2::mul(g.read<float>(frame + 148), f[2]);
            f[0] = ps2::mul(g.read<float>(frame + 152), f[2]);
            g.write(frame + 144, f[3]);
            g.write(frame + 148, f[1]);
            g.write(frame + 152, f[0]);
            PES6_CALL(0x270570, 0x27D14C);
            p.word(v1, (g.reg64(v0) ? 0 : p.heading()) + 16384);
            p.word(v0, int16_t(g.reg(v1)));
            p.word(a0, frame + 160);
            p.word(a1, 0x375B30);
            f[1] = std::bit_cast<float>(0x38C90FDBu);
            f[0] = ps2::mul(f[1], FPU_CVT_S_W(int32_t(g.reg(v0))));
            f[12] = FPU_NEG_S(f[0]);
            PES6_CALL(0x1040A0, 0x27D198);
            f[20] = 1.f;
            f[2] = g.read<float>(frame + 144);
            f[1] = g.read<float>(frame + 148);
            f[0] = g.read<float>(frame + 152);
            g.write(frame + 208, f[2]);
            g.write(frame + 212, f[1]);
            g.write(frame + 216, f[0]);
            g.write(frame + 220, f[20]);
            p.word(v0, g.read<uint32_t>(g.reg(s2) + 48));
            p.word(a0, g.read<uint32_t>(g.reg(v0)));
            PES6_CALL(0x141390, 0x27D1C8);
            p.word(v1, g.reg64(v0) == 13 ? 13 : 8);
            if (g.reg64(v0) == g.reg(v1)) p.word(v0, g.reg(v0) - 1);
            p.word(at, int64_t(g.reg64(s4)) < int64_t(g.reg64(v0)));
            if (g.reg(at))
            {
                p.word(v0, g.read<uint32_t>(g.reg(s2) + 48));
                p.word(a0, g.read<uint32_t>(g.reg(v0) + 4));
                PES6_CALL(0x141000, 0x27D1FC);
                p.word(v1, 64 * g.reg(s4));
                p.word(a0, frame + 224);
                p.word(a2, g.reg(v0) + g.reg(v1));
                p.word(a1, frame + 160);
                PES6_CALL(0x103BB8, 0x27D210);
            }
            else
            {
                const auto bone = g.reg(s4);
                p.word(a0, frame + 224);
                p.word(v0, g.reg(s3) + 16 * bone);
                p.word(v1, g.reg(s1) + 272 * bone);
                auto vf = g.ctx()->vu0_vf;
                const auto scale = g.read<std::array<float, 4>>((g.reg(v0) & ~15u) + 128);
                vf[8] = _mm_loadu_ps(scale.data());
                for (int i = 0; i < 4; ++i)
                {
                    const auto row = g.read<__m128>((g.reg(v1) & ~15u) + 16 * i);
                    vf[4 + i] = PS2_VMUL(row, _mm_set1_ps(scale[i]));
                }
                for (int i = 0; i < 4; ++i) g.write128(frame + 224 + 16 * i, _mm_castps_si128(vf[4 + i]));
                p.word(a1, frame + 160);
                p.copy(a2, a0);
                g.write(frame + 284, f[20]);
                PES6_CALL(0x103BB8, 0x27D270);
            }
            p.word(a1, 0x590000);
            p.word(a0, 0x590000);
            p.word(v1, 0x590000);
            f[4] = -5.f;
            f[2] = 5.f;
            f[3] = ps2::mul(f[4], g.read<float>(frame + 272));
            f[1] = ps2::mul(f[2], g.read<float>(frame + 276));
            f[0] = ps2::mul(f[2], g.read<float>(frame + 280));
            g.write(0x591E6C, f[3]);
            g.write(0x591E70, f[1]);
            g.write(0x591E74, f[0]);
            return finish();
        }

        // B0B6B0. Screen a candidate motion against the sampled ball path.
        // Publish the required speed and bearing before the facing test. The
        // motion-specific limits and contact solution follow in the guest.
        Result motionBallContact(Guest &g)
        {
            Contest p{{g, 9, 16, 272, 1}};
            if (!p.enter()) return Result::Declined;
            const auto frame = g.sp();
            auto f = p.f;
            p.copy(fp, a2);
            p.copy(s4, a0);
            p.copy(s3, t2);
            p.copy(s1, t1);
            p.copy(s0, t3);
            g.write<uint16_t>(frame + 446, g.reg(a1));
            g.write(0x592288, 0u);
            f[20] = f[12];
            g.write(frame + 440, g.reg(a3));
            g.write(frame + 436, g.reg(t0));
            const auto motion = g.reg(a1) & 65535;
            p.word(s2, motion);
            const auto clip = [&] { return g.read<uint16_t>(p.info() + 48); };
            const auto reject = [&] { return p.answer(0, 0xB0F4F8); };
            if (clip() == motion) return reject();
            p.copy(v0, t0);
            p.copy(a2, s0);
            p.word(t0, g.reg(v0) & 255);
            p.copy(a3, fp);
            PES6_CALL(0x9B36C0, 0xB0B734);
            f[0] = std::bit_cast<float>(g.reg(s1));
            p.word(a1, motion);
            p.copy(a2, s0);
            p.copy(a0, s4);
            f[12] = FPU_CVT_S_W(int32_t(g.reg(s1)));
            f[13] = f[20];
            PES6_CALL(0x930080, 0xB0B750);
            p.copy(s6, v0);
            p.word(v1, p.ball());
            p.word(v0, g.reg(s3) * 4);
            g.write128(frame + 320, g.reg128(v0));
            p.word(v0, g.reg(v0) + g.reg(v1));
            f[1] = g.read<float>(g.reg(v0) + 2940);
            f[3] = g.read<float>(g.reg(v0) + 1148);
            f[0] = ps2::sub(g.read<float>(0x591E74), f[1]);
            f[2] = ps2::sub(g.read<float>(0x591E6C), f[3]);
            FPU_SET_ACC(g.ctx(), ps2::mul(f[0], f[0]));
            f[12] = ps2::add(g.ctx()->f_acc, ps2::mul(f[2], f[2]));
            PES6_CALL(0x1CD9E0, 0xB0B794);
            f[3] = FPU_CVT_S_W(ps2::truncToInt(f[0]));
            p.word(a1, 0x590000);
            p.word(a3, 0x43800000);
            p.word(a0, 0x590000);
            p.word(v1, 0x590000);
            p.word(a2, p.ball());
            SET_GPR_VEC(g.ctx(), v0, g.read<__m128i>(frame + 320));
            p.word(v0, g.reg(v0) + g.reg(a2));
            f[2] = ps2::mul(g.read<float>(0x591BEC), f[3]);
            f[1] = ps2::mul(256.f, f[2]);
            p.truncate(s1, 0, g.fdiv(f[1], FPU_CVT_S_W(int32_t(g.reg(s6)))));
            f[13] = g.read<float>(0x591E74);
            f[14] = g.read<float>(g.reg(v0) + 1148);
            f[15] = g.read<float>(g.reg(v0) + 2940);
            f[12] = g.read<float>(0x591E6C);
            PES6_CALL(0x9B34C0, 0xB0B7F4);
            p.word(a0, p.heading());
            p.word(s5, g.reg(v0) & 65535);
            p.copy(a1, s5);
            PES6_CALL(0x9B30B0, 0xB0B804);
            p.word(s0, g.reg(v0) & 65535);
            p.copy(a0, fp);
            p.copy(a1, s5);
            PES6_CALL(0x9B30B0, 0xB0B814);
            p.word(v0, g.reg(v0) & 65535);
            g.write128(frame + 304, g.reg128(v0));
            g.write(0x592260, g.reg(s1));
            g.write<uint16_t>(0x59226E, g.reg(s5));
            p.word(v0, motion);
            p.copy(a0, v0);
            PES6_CALL(0x208310, 0xB0B838);
            p.word(a0, p.heading());
            p.copy(a1, fp);
            g.write(frame + 348, g.reg(v0));
            PES6_CALL(0x9B30B0, 0xB0B848);
            if ((g.reg(v0) & 65535) >= 80)
            {
                switch (motion)
                {
                case 234: case 233: case 221: case 236: case 259: case 261: break;
                default:
                    p.word(v1, clip());
                    switch (g.reg(v1))
                    {
                    case 464: case 463: case 189: case 188: break;
                    default: return reject();
                    }
                }
            }
            p.word(v0, p.ball());
            p.word(a1, g.read<uint16_t>(g.reg(v0) + 88));
            p.word(a0, p.moveDir());
            PES6_CALL(0x9B30B0, 0xB0B8F0);
            return g.continueInOriginal(0xB0B8F8);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    // A continuation receives an already saved frame. Never intercept a
    // scheduler resume, which must still run through the guest dispatch table.
    Result continuePlayerDecision(Guest &g, uint32_t label)
    {
        if (label >= 0x9795DC && label <= 0x979AD0) return finishFreeRun(g, label);
        switch (label)
        {
        case 0xA1DF80: return reassignAtIntercept(g);
        case 0xA2C514: return chaseInZone(g);
        default: return Result::Declined;
        }
    }

    void addControlRewrites()
    {
        auto install = [](const char *name, const char *group, uint32_t pc, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, group, pc, fn, false, 400000, 50000, 8192, returns, {}};
            r.image = pc >= 0x930000 ? "game" : pc >= 0x8F6000 ? "training_free" : nullptr;
            r.wholeRam = true;
            if (pc == 0x2DCA30 || pc == 0x1A5F20 || pc == 0xC76CF0)
            {
                r.wholeRam = false;
                r.stackBytes = pc == 0xC76CF0 ? 64 : 0;
                if (pc == 0xC76CF0) r.writes.push_back({0xCCBDE0, 24});
            }
            if (pc == 0x207BE0 || pc == 0x130970)
            {
                r.wholeRam = false;
                r.stackBytes = 32;
                r.regionsFor = [](const uint8_t *, const R5900Context *ctx, std::vector<Region> &out) {
                    out.push_back({GPR_U32(ctx, a0) + 56, 4});
                };
                if (pc == 0x130970)
                {
                    r.writes.push_back({0x3FB788, 8});
                    r.regionsFor = [](const uint8_t *, const R5900Context *ctx, std::vector<Region> &out) {
                        out.push_back({GPR_U32(ctx, a0) + 160, 28});
                    };
                }
            }
            add(r);
        };
        install("Pes6Player_DispatchKeeperMovement", "keepermove", 0xC20600, keeperMovement, 1u << v0);
        install("Pes6Pad_BuildCursorRecord", "cursorrow", 0xC76CF0, cursorRecord, 1u << v0);
        install("Pes6Match_ReplayFlag", "replayflag", 0x2DCA30, replayFlag, 1u << v0);
        install("Pes6Anim_GetLoadedBank", "clipbank", 0x1A5F20, loadedBank, 1u << v0);
        install("Pes6Anim_ClampMotionFrame", "clipclock", 0x207BE0, clampFrame);
        install("Pes6Anim_ReadTranslationPair", "clipclock", 0x130970, translationPair);
        install("Pes6Pad_UpdateSwitchCursors", "switchpads", 0x999150, updateCursors);
        install("Pes6Player_ApplyActionMotion", "actionmotion", 0x937180, actionMotion);
        // Excluded. g08 resumed all 6,024 CPU and 4,184 human calls at checkpoints.
        // install("Pes6Player_RunToReceivePass", "passrun", 0xA813A0, runToPass);
        install("Pes6Ball_ChooseContactResponse", "ballresponse", 0x27DA80, contactMode, 1u << v0);
        install("Pes6Referee_UpdateMovement", "refmove", 0xBA74A0, refereeMovement);
        install("Pes6Ai_UpdateFreeRunLevel", "runlevel", 0x908560, runLevel);
        install("Pes6Player_UpdateTurnToHeading", "headingturn", 0xA11DD0, turnToHeading, 1u << v0);
        install("Pes6Ai_AdjustKeeperPoint", "keeperpoint", 0xC552F0, adjustKeeperPoint);
        install("Pes6Keeper_ChooseTargetMode", "keepermode", 0x9DA300, chooseKeeperMode);
        install("Pes6Player_ComputeLocalLookAngle", "lookangle", 0x2794B0, localLookAngle);
        install("Pes6Camera_UpdateViewAngles", "viewangles", 0x1A3C90, updateCameraAngles);
        install("Pes6Player_UpdateAttentionTargets", "attention", 0x270630, updateAttention);
        install("Pes6Player_TryStartTrap", "trapstart", 0xB13270, tryTrap, 1u << v0);
        install("Pes6Player_TestBallApproachReadiness", "approachready", 0xA14020, approachReadiness, 1u << v0);
        install("Pes6Player_ResetMovementClass", "resetmove", 0x97CD90, resetMovement);
        install("Pes6Hud_UpdateComponent5Instance", "hudfive", 0xC7F590, hudComponentFive);
        install("Pes6Hud_DispatchRequests", "hudrequests", 0xC877A0, hudRequests);
        install("Pes6Match_EvaluateEndZones", "endzones", 0xBC44F0, matchZoneDecision);
        install("Pes6Ai_AdjustChaseInterceptPoint", "chasepoint", 0xA315B0, adjustChasePoint);
        install("Pes6Hud_UpdateComponent6Instance", "hudsix", 0xC788B0, hudComponentSix);
        install("Pes6Player_ComputeBoneWorldPosition", "bonepoint", 0x27D0B0, boneWorldPosition);
        install("Pes6Player_TestMotionBallContact", "motioncontact", 0xB0B6B0, motionBallContact, 1u << v0);
    }
}
