// Follow-ups to the live match decisions. Reuse the same EE frame and
// player views as the entry paths. Only this unit is in the build list.
#include "game_match_choices.cpp"

namespace pes6::rewrite
{
    namespace
    {
#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(label) do { if (g.backEdge(label)) return Result::Resumed; } while (0)

        // BCBFA0. Both entry paths scan the same 150 frames of 23 actor
        // samples. The first special clip determines which bank to request.
        struct Highlight : State
        {
            uint32_t phase() const { return g.reg(gp) - 19440; }
            void setPhase(int id) const { g.write<uint32_t>(phase(), id); }

            bool waitForResource(uint32_t retry)
            {
                const auto ticks = phase() + 20;
                word(v0, g.read<uint32_t>(ticks));
                word(at, g.reg64(v0) < 40);
                if (g.reg(at))
                {
                    word(v0, g.reg(v0) + 1);
                    g.write(ticks, g.reg(v0));
                    return true;
                }
                word(a0, 1);
                return g.call(0xB27430, retry) && !g.backEdge(retry == 0xBCC2D0 ? 0xBCC028 :
                                                            retry == 0xBCC3F8 ? 0xBCC094 : 0xBCC0F4);
            }

            bool presentation(uint32_t site, int enabled)
            {
                word(a0, enabled);
                if (!g.call(0x17E120, site)) return false;
                word(a0, enabled);
                if (!g.call(0x182B30, site + 8)) return false;
                word(a0, enabled);
                return g.call(0x182B20, site + 16);
            }

            bool selectBank(bool manual)
            {
                if (!presentation(manual ? 0xBCC154 : 0xBCC2F8, 0)) return false;
                const auto clips = 0xCBD390u;
                word(a0, clips);
                word(v1, clips + 4 * g.read<uint8_t>(0xCBD311));
                word(a1, g.read<uint32_t>(g.reg(v1)));
                copy(a3, a1);
                word(t1, 0);
                bool found = false;
                for (;;)
                {
                    word(t0, 0);
                    copy(a2, a3);
                    for (;;)
                    {
                        const auto clip = g.read<uint16_t>(g.reg(a2) + 64) >> 5;
                        move(v1, uint64_t(g.read<uint16_t>(g.reg(a2) + 64)) << 48);
                        word(a0, clip);
                        word(v1, clip < 1482);
                        if (!g.reg(v1))
                        {
                            word(at, clip < 1506);
                            if (g.reg(at))
                            {
                                word(s1, g.read<uint16_t>(g.reg(a3) + 620));
                                found = true;
                                break;
                            }
                        }
                        word(t0, g.reg(t0) + 1);
                        word(v1, g.reg(t0) < 23);
                        word(a2, g.reg(a2) + 24);
                        if (!g.reg(v1)) break;
                        if (g.backEdge(manual ? 0xBCC198 : 0xBCC340)) return false;
                    }
                    if (found) break;
                    word(t1, g.reg(t1) + 1);
                    word(v1, g.reg(t1) < 150);
                    word(a3, g.reg(a3) + 624);
                    if (!g.reg(v1))
                    {
                        word(s1, 65535);
                        if (g.backEdge(manual ? 0xBCC1D8 : 0xBCC380)) return false;
                        break;
                    }
                    if (g.backEdge(manual ? 0xBCC190 : 0xBCC334)) return false;
                }

                word(v1, 65535);
                bool change = false;
                if (g.reg(s1) != 65535)
                {
                    const auto site = manual ? 0xBCC48Cu : 0xBCC3C0u;
                    copy(a0, s1);
                    if (!g.call(0x208250, site)) return false;
                    copy(s0, v0);
                    word(a0, 4);
                    if (!g.call(0x1A5F20, site + 12)) return false;
                    change = g.reg64(s0) != g.reg64(v0);
                    if (change)
                    {
                        copy(a0, s1);
                        if (!g.call(0x208250, site + 28)) return false;
                        copy(a0, v0);
                        if (!g.call(0xB79620, site + 36)) return false;
                    }
                    else if (g.backEdge(manual ? 0xBCC1E4 : 0xBCC38C)) return false;
                }
                word(v1, change ? 4 : 5);
                setPhase(g.reg(v1));
                if (!manual) return !g.backEdge(0xBCC048);
                if (change && g.backEdge(0xBCC1EC)) return false;
                g.write<uint32_t>(phase() + 20, 0);
                return true;
            }

            Result advance()
            {
                constexpr uint32_t table = 0xCB2340;
                const auto state = g.read<uint8_t>(phase());
                const auto target = state < 15 ? g.read<uint32_t>(table + 4 * state) : 0;
                // Validate the live dispatch address before touching the frame.
                constexpr uint32_t entries[] = {0xBCBFFC, 0xBCC00C, 0xBCC068, 0xBCC078, 0xBCC0B0,
                    0xBCC0B8, 0xBCC0D8, 0xBCC110, 0xBCC120, 0xBCC140, 0xBCC1F4, 0xBCC204,
                    0xBCC218, 0xBCC248, 0xBCC250};
                if (state < 15 && std::find(std::begin(entries), std::end(entries), target) == std::end(entries))
                    return Result::Declined;
                word(at, state < 15);
                word(v1, state);
                if (state >= 15) return finish(0xBCC4D0);
                word(a0, table);
                word(v1, target);
                switch (target)
                {
                case 0xBCBFFC: PES6_CALL(0xBCBE10, 0xBCBFFC); break;
                case 0xBCC00C:
                    if (!waitForResource(0xBCC2D0)) return Result::Resumed;
                    PES6_CALL(0x17F900, 0xBCC028);
                    if (!g.reg64(v0)) break;
                    word(a0, g.read<uint8_t>(phase()));
                    word(v1, 3);
                    if (g.reg(a0) != 3)
                    {
                        word(a0, 9);
                        PES6_CALL(0x2727C0, 0xBCC2E0);
                        PES6_CALL(0x186220, 0xBCC2E8);
                        word(a0, 1);
                        PES6_CALL(0xB25F80, 0xBCC2F0);
                        if (!selectBank(false)) return Result::Resumed;
                    }
                    word(a0, g.read<uint8_t>(phase()));
                    word(v1, 3);
                    if (g.reg(a0) != 3) break;
                    word(a0, 0);
                    PES6_CALL(0xBCA720, 0xBCC058);
                    break;
                case 0xBCC068: PES6_CALL(0xBCBC40, 0xBCC068); break;
                case 0xBCC078:
                    if (!waitForResource(0xBCC3F8)) return Result::Resumed;
                    PES6_CALL(0xB79600, 0xBCC094);
                    if (!g.reg64(v0)) { word(a0, 0); break; }
                    word(v1, 5);
                    word(a0, 1);
                    setPhase(5);
                    PES6_BACK(0xBCC0A8);
                    [[fallthrough]];
                case 0xBCC0B0:
                    word(v0, 0xCC0000);
                    g.write<uint8_t>(0xCBD312, 0);
                    [[fallthrough]];
                case 0xBCC0B8:
                    PES6_CALL(0xBCB550, 0xBCC0B8);
                    if (g.reg64(v0)) PES6_CALL(0x182AD0, 0xBCC0C8);
                    break;
                case 0xBCC0D8:
                    if (!waitForResource(0xBCC418)) return Result::Resumed;
                    PES6_CALL(0x93FD30, 0xBCC0F4);
                    if (g.reg64(v0)) { word(v1, 0); break; }
                    word(a0, 0);
                    PES6_CALL(0xB27430, 0xBCC428);
                    if (!presentation(0xBCC430, 1)) return Result::Resumed;
                    word(a0, 16);
                    PES6_CALL(0x2562B0, 0xBCC448);
                    g.write<uint8_t>(phase() + 36, 0);
                    setPhase(8);
                    word(v1, 1);
                    PES6_BACK(0xBCC108);
                    [[fallthrough]];
                case 0xBCC110:
                    PES6_CALL(0xBCB420, 0xBCC110);
                    if (!g.reg64(v0)) break;
                    [[fallthrough]];
                case 0xBCC120:
                    PES6_CALL(0xBCAE60, 0xBCC120);
                    PES6_CALL(0x99F490, 0xBCC128);
                    PES6_CALL(0x9A7240, 0xBCC130);
                    break;
                case 0xBCC140:
                    word(a0, 1);
                    word(a1, 16);
                    PES6_CALL(0x152130, 0xBCC144);
                    if (g.reg64(v0) && !selectBank(true)) return Result::Resumed;
                    break;
                case 0xBCC1F4: PES6_CALL(0xBCACB0, 0xBCC1F4); break;
                case 0xBCC204:
                    PES6_CALL(0x1B0390, 0xBCC204);
                    word(v1, 13);
                    setPhase(13);
                    break;
                case 0xBCC218:
                    PES6_CALL(0x17F900, 0xBCC218);
                    if (!g.reg64(v0)) break;
                    word(v0, 14);
                    word(a0, 18);
                    setPhase(14);
                    PES6_CALL(0x2562B0, 0xBCC230);
                    PES6_CALL(0x1B0330, 0xBCC238);
                    break;
                case 0xBCC248: PES6_CALL(0xBCAC10, 0xBCC248); break;
                case 0xBCC250: break;
                }
                return finish(0xBCC4D0);
            }
        };

        // AA5D60. s1 is the desired body heading and s0 the direction to
        // travel. s3 is the fine turn to s1, s4 the coarse gap between the
        // two requests. +52 holds the turn target and +56 its step.
        struct Positioning : Contest
        {
            Result done() { return finish(0xAA6968); }
            void setState(int state) { g.write<uint16_t>(player + 60, state); }
            void point(int direction) { g.write<uint16_t>(player + 38, direction); }
            uint32_t bank() { return g.read<uint32_t>(g.reg(gp) - 32420); }
            uint32_t clip() { return g.read<uint16_t>(info() + 48); }
            float firstKey() { return ps2::fromInt(2 * g.read<uint8_t>(g.read<uint32_t>(info() + 4) + 1)); }
            void divideTurn(int dst, int angle, int ticks)
            {
                g.ctx()->lo = ticks ? angle / ticks : -1;
                g.ctx()->hi = ticks ? angle % ticks : angle;
                move(dst, g.ctx()->lo);
            }
            bool duration(uint32_t site, bool remaining = true)
            {
                const auto actor = info();
                word(v0, bank() + 4 * clip());
                word(v1, remaining ? g.read<uint32_t>(g.reg(v0) + 12248) : 4 * clip());
                f[12] = g.read<float>(actor + 40);
                if (remaining)
                {
                    truncate(v0, 0, g.read<float>(actor + 56));
                    word(a0, g.reg(v1) - g.reg(v0));
                }
                else word(a0, g.read<uint32_t>(g.reg(v0) + 12248));
                return g.call(0x9F4DC0, site);
            }

            // A turn with no key left takes the full angle this frame.
            bool turnRate(uint32_t site, int target, int ticks, int dst, uint32_t noKeys, uint32_t resume)
            {
                if (!duration(site)) return false;
                const bool last = !g.reg64(v0);
                if (!last && !duration(site + 56)) return false;
                word(a0, heading());
                copy(a1, target);
                if (!last) copy(ticks, v0);
                if (!g.call(0x9B3070, last ? noKeys : site + 72)) return false;
                word(dst, g.reg(v0) & 65535);
                if (last)
                {
                    if (g.backEdge(resume)) return false;
                }
                else divideTurn(dst, g.reg(dst), int32_t(g.reg(ticks)));
                g.write<uint16_t>(player + 56, g.reg(dst));
                return true;
            }

            bool start(int id, int blend, uint32_t site)
            {
                word(a1, id);
                word(a2, 0);
                if (!g.call(0x209A00, site)) return false;
                word(a0, info());
                word(a1, blend);
                return g.call(0x207390, site + 12);
            }

            Result approach(bool fast)
            {
                word(a1, moveDir());
                word(v0, 5376);
                copy(a2, s0);
                word(a3, 5376 - g.reg(v1));
                copy(a0, s2);
                word(t0, 2048);
                PES6_CALL(0xAFAF60, fast ? 0xAA6588 : 0xAA65A8);
                if (fast) PES6_BACK(0xAA645C);
                return done();
            }

            Result startTurn(bool wide)
            {
                if (!start(wide ? 747 : 748, wide ? 6 : 4, wide ? 0xAA6638 : 0xAA671C))
                    return Result::Resumed;
                const auto delta = g.reg(s1) - heading();
                word(wide ? a2 : a3, heading());
                word(wide ? a1 : a2, uint16_t(g.reg(s1)) - heading());
                word(v0, info());
                word(v1, uint16_t(delta) <= 32768);
                g.write<uint8_t>(info() + 45, g.reg(v1));
                g.write<uint16_t>(player + 52, g.reg(s1));
                if (wide)
                {
                    if (!turnRate(0xAA66A0, s1, s0, v1, 0xAA670C, 0xAA66FC)) return Result::Resumed;
                    word(v1, 23);
                }
                else
                {
                    g.write<uint16_t>(player + 40, g.reg(s1));
                    word(a0, heading());
                    copy(a1, s1);
                    PES6_CALL(0x9B3070, 0xAA6768);
                    word(s0, g.reg(v0) & 65535);
                    if (!duration(0xAA678C, false)) return Result::Resumed;
                    divideTurn(a0, g.reg(s0), int32_t(g.reg(v0)));
                    word(v1, 134);
                    g.write<uint16_t>(player + 56, g.reg(a0));
                }
                setState(g.reg(v1));
                return done();
            }

            Result walkFromRest()
            {
                word(a0, info());
                if (!start(908, 8, 0xAA65EC)) return Result::Resumed;
                g.write<uint16_t>(player + 40, heading());
                word(v1, g.read<uint8_t>(0x591BE4));
                word(v0, 2 * g.reg(v1));
                word(a0, 3 * g.reg(v1));
                PES6_CALL(0xBBB8C0, 0xAA6614);
                word(a0, 128);
                word(v1, g.read<uint8_t>(0x591BE4) + g.reg(v0));
                g.write<uint8_t>(player + 98, g.reg(v1));
                setState(128);
                return done();
            }

            Result pivotFromBackstep()
            {
                word(a1, 914);
                word(a2, 0);
                PES6_CALL(0x209A00, 0xAA6808);
                word(a0, uint16_t(g.reg(s1) - g.reg(s0)));
                word(v0, info());
                word(v1, g.reg(a0) <= 32768);
                g.write<uint8_t>(info() + 45, g.reg(v1));
                g.write<uint16_t>(player + 52, g.reg(s1));
                if (!turnRate(0xAA6864, s1, s0, v1, 0xAA68FC, 0xAA68C0)) return Result::Resumed;
                word(a2, g.read<uint8_t>(info() + 45));
                product(angle(56), g.reg(a2) ? -1 : 1);
                word(a1, g.ctx()->lo & 65535);
                word(v1, 132);
                word(a0, heading() - g.reg(a1));
                point(g.reg(a0));
                setState(132);
                return done();
            }

            Result brakeOrWalk()
            {
                word(a0, info());
                word(v0, 913);
                word(v1, clip());
                if (g.reg(v1) == 913) return pivotFromBackstep();
                word(v0, speed());
                word(at, int32_t(speed()) <= 1024);
                bool walk = g.reg(at);
                if (!walk)
                {
                    word(v0, g.reg(s3));
                    word(at, g.reg(v0) <= 8192);
                    if (g.reg(at))
                    {
                        word(a1, moveDir());
                        word(a0, heading());
                        PES6_CALL(0x9B30B0, 0xAA62C8);
                        word(v0, g.reg(v0) & 65535);
                        word(at, g.reg(v0) <= 32);
                        walk = g.reg(at);
                    }
                }
                if (walk)
                {
                    word(a0, info());
                    f[12] = g.read<float>(info() + 56);
                    word(a1, 908);
                    PES6_CALL(0x208970, 0xAA6914);
                    word(v1, 128);
                }
                else
                {
                    copy(a1, s0);
                    copy(a0, s2);
                    PES6_CALL(0x97A6D0, 0xAA692C);
                    word(v1, 24);
                }
                setState(g.reg(v1));
                PES6_BACK(0xAA6800);
                return done();
            }

            Result reverse()
            {
                if (clip() == 915 || clip() == 908)
                {
                    word(v0, moveDir() + 32768);
                    g.write<uint16_t>(player + 52, g.reg(v0));
                    word(a2, angle(52));
                    word(a1, uint16_t(g.reg(s0)) - angle(52));
                    g.write<uint8_t>(info() + 45, uint16_t(g.reg(a1)) > 32768);
                    word(s3, angle(52));
                    if (!turnRate(0xAA636C, s3, s3, v0, 0xAA6940, 0xAA63C8)) return Result::Resumed;
                    word(a0, g.read<uint8_t>(info() + 45) ? -1 : 1);
                    product(angle(56), int32_t(g.reg(a0)));
                    word(a1, g.ctx()->lo & 65535);
                    word(v1, 1664);
                    word(v0, 22);
                    point(heading() - g.reg(a1));
                    g.write<uint32_t>(player + 32, 1664);
                    setState(22);
                }
                else word(v0, 908);
                word(v0, int32_t(speed()) < 1024);
                if (g.reg(v0))
                {
                    word(a0, info());
                    if (!start(913, 6, 0xAA6434)) return Result::Resumed;
                    g.write<uint16_t>(player + 40, g.reg(s1));
                    g.write<uint32_t>(player + 32, 1664);
                    word(v1, 131);
                }
                else
                {
                    copy(a1, s0);
                    copy(a0, s2);
                    PES6_CALL(0x97A6D0, 0xAA641C);
                    word(v1, 24);
                }
                setState(g.reg(v1));
                return done();
            }

            Result choose()
            {
                const auto pace = int32_t(speed());
                word(a0, byte(92));
                word(v1, 12 * byte(92));
                word(a2, speed());
                word(v0, 6400 - g.reg(v1));
                word(at, pace > int32_t(g.reg(v0)));
                if (g.reg(at)) return approach(true);
                word(a0, info());
                word(v0, 18);
                word(a1, clip());
                if (g.reg(a1) == 18) return approach(false);
                word(v1, g.reg(s4));
                word(at, g.reg(v1) < 96);
                if (!g.reg(at)) return reverse();

                word(v0, pace < 1024);
                if (g.reg(v0))
                {
                    word(v0, g.reg(s3));
                    word(at, g.reg(v0) < 24576);
                    if (!g.reg(at)) return startTurn(true);
                    word(at, g.reg(v0) < 8192);
                    if (!g.reg(at)) return startTurn(false);
                    word(at, g.reg(v1) < 57);
                    if (g.reg(at)) return walkFromRest();
                    PES6_BACK(0xAA6284);
                }
                word(at, pace <= 3072);
                if (g.reg(at)) return brakeOrWalk();

                // At speed, wait for the back half of the stride to mirror.
                word(a0, heading());
                word(a1, moveDir());
                PES6_CALL(0x9B30B0, 0xAA67B0);
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) <= 16);
                if (!g.reg(at))
                {
                    PES6_BACK(0xAA6290);
                    return brakeOrWalk();
                }
                word(a0, info());
                PES6_CALL(0x207920, 0xAA67C8);
                word(at, int64_t(g.reg64(v0)) < 5000);
                if (g.reg(at))
                {
                    word(v0, info());
                    word(v1, 1);
                    g.write<uint8_t>(info() + 45, 1);
                }
                word(a0, info());
                word(a1, 711);
                word(a2, 0);
                PES6_CALL(0x209A00, 0xAA67F0);
                word(v1, 133);
                setState(133);
                return done();
            }

            Result walking()
            {
                PES6_CALL(0x207BE0, 0xAA5E6C);
                word(v1, speed());
                word(at, int32_t(speed()) <= 1024);
                if (!g.reg(at))
                {
                    word(v0, g.reg(s3));
                    word(at, g.reg(v0) <= 18432);
                    if (!g.reg(at))
                    {
                        copy(a1, s1);
                        copy(a0, s2);
                        PES6_CALL(0x97A6D0, 0xAA5E98);
                        word(v1, 129);
                        setState(129);
                        return done();
                    }
                }
                f[1] = g.read<float>(info() + 56);
                f[0] = firstKey();
                if (!condition(FPU_C_OLT_S(f[1], f[0])))
                {
                    word(v0, int32_t(speed()) < 832);
                    if (!g.reg(v0)) word(v0, g.reg(s3) < 2048);
                    if (!g.reg(v0))
                    {
                        g.write<uint16_t>(player + 52, g.reg(s1));
                        setState(130);
                        copy(a0, s2);
                        word(v0, byte(92));
                        word(a1, 1664);
                        word(a2, g.reg(v0) + 32);
                        PES6_CALL(0xAFB7C0, 0xAA6494);
                        return done();
                    }
                    PES6_BACK(0xAA5ED8);
                }
                word(v0, 0x41400000);
                f[0] = 12.0f;
                if (!condition(FPU_C_OLT_S(f[1], f[0])))
                {
                    word(a1, heading());
                    copy(a0, s1);
                    word(a2, 32);
                    PES6_CALL(0x9B3220, 0xAA64A8);
                    point(g.reg(v0));
                    word(v0, heading());
                    g.write<uint16_t>(player + 40, g.reg(v0));
                    PES6_BACK(0xAA5EF0);
                }
                copy(a0, s2);
                PES6_CALL(0x930240, 0xAA5EF0);
                word(v1, g.reg(s4));
                word(at, g.reg(v1) < 96);
                return g.reg(at) ? done() : choose();
            }

            Result turningWalk()
            {
                PES6_CALL(0x207BE0, 0xAA5F20);
                word(a0, angle(52));
                word(a1, heading());
                word(a2, 165);
                PES6_CALL(0x9B3220, 0xAA5F30);
                point(g.reg(v0));
                copy(a0, s2);
                word(v0, heading());
                g.write<uint16_t>(player + 40, g.reg(v0));
                PES6_CALL(0x930240, 0xAA5F44);
                word(v1, angle(52));
                word(a1, heading());
                bool reset = heading() == angle(52);
                if (!reset)
                {
                    word(a1, 32769);
                    word(a0, uint16_t(g.reg(s1) - heading()) <= 32768);
                    word(v1, uint16_t(angle(52) - heading()) <= 32768);
                    reset = g.reg(a0) != g.reg(v1);
                }
                if (reset)
                {
                    word(v1, 128);
                    setState(128);
                    PES6_BACK(0xAA5F90);
                }
                // The branch at AA5F90 updates the target in its delay
                // slot even on the first frame back in ordinary walking.
                g.write<uint16_t>(player + 52, g.reg(s1));
                return done();
            }

            Result doubleStep()
            {
                f[0] = g.read<float>(info() + 40);
                f[1] = 2.f;
                word(v0, 0x40000000);
                f[0] = ps2::mul(f[0], f[1]);
                g.write(info() + 40, f[0]);
                word(a0, info());
                PES6_CALL(0x209810, 0xAA5FD8);
                word(v1, info());
                f[2] = 2.f;
                f[1] = 1024.f;
                f[0] = g.fdiv(g.read<float>(info() + 40), f[2]);
                g.write(info() + 40, f[0]);
                word(v0, bank());
                truncate(a1, 0, ps2::mul(f[1], g.read<float>(bank())));
                copy(a0, s2);
                PES6_CALL(0xB00970, 0xAA6014);
                word(a0, info());
                word(v1, 0x40000000);
                f[0] = 2.f;
                f[1] = g.read<float>(info() + 56);
                return condition(FPU_C_OLE_S(f[1], f[0])) ? choose() : done();
            }

            Result backstep()
            {
                word(v0, g.reg(s4));
                word(at, g.reg(v0) < 89);
                if (g.reg(at)) return choose();
                PES6_CALL(0x207BE0, 0xAA60A4);
                word(a0, info());
                PES6_CALL(0x207D10, 0xAA60AC);
                if (g.reg64(v0))
                {
                    word(v1, info());
                    word(v0, 2 * g.read<uint8_t>(g.read<uint32_t>(info() + 4) + 1));
                    f[0] = ps2::fromInt(g.reg(v0));
                    g.write(info() + 56, f[0]);
                    PES6_BACK(0xAA60BC);
                }
                word(a1, heading());
                word(v0, uint16_t(g.reg(s1)) + 32768);
                word(a2, 1024);
                word(a0, uint16_t(g.reg(v0)));
                PES6_CALL(0x9B3220, 0xAA60D0);
                point(g.reg(v0));
                copy(a0, s2);
                PES6_CALL(0x930240, 0xAA60DC);
                return done();
            }

            Result turnToTarget(bool pivot)
            {
                word(a1, heading());
                word(a2, angle(56));
                word(a0, angle(52));
                const auto site = pivot ? 0xAA6058u : 0xAA6194u;
                PES6_CALL(0x9B32D0, site);
                point(g.reg(v0));
                copy(a0, s2);
                PES6_CALL(0x930240, site + 12);
                word(a0, info());
                PES6_CALL(0x207D10, site + 20);
                if (!g.reg64(v0)) return done();
                word(a0, info());
                if (pivot)
                {
                    word(a1, 908);
                    word(a2, 0);
                    PES6_CALL(0x209540, 0xAA64D8);
                }
                else PES6_CALL(0x208610, 0xAA6550);
                word(v1, 128);
                setState(128);
                PES6_BACK(pivot ? 0xAA607C : 0xAA61B8);
                return done();
            }

            Result wideTurn()
            {
                PES6_CALL(0x207D10, 0xAA61D0);
                if (g.reg64(v0))
                {
                    word(a0, info());
                    PES6_CALL(0x208610, 0xAA6564);
                    word(v1, 128);
                    setState(128);
                    return done();
                }
                word(a1, g.read<uint8_t>(info() + 45));
                product(angle(56), g.reg(a1) ? -1 : 1);
                word(v1, g.ctx()->lo & 65535);
                copy(a0, s2);
                word(v0, heading() - g.reg(v1));
                point(g.reg(v0));
                PES6_CALL(0x930240, 0xAA620C);
                return done();
            }

            Result slowDown()
            {
                const auto scaled = speed() * 97u;
                product(0x51EB851F, int32_t(scaled));
                word(v1, scaled >> 31);
                word(v0, (int32_t(g.ctx()->hi) >> 5) + g.reg(v1));
                g.write(player + 28, g.reg(v0));
                word(a0, speed());
                word(a1, 1792);
                PES6_CALL(0xA1FE80, 0xAA6158);
                g.write(player + 28, g.reg(v0));
                word(a0, info());
                PES6_CALL(0x207D10, 0xAA6164);
                if (!g.reg64(v0)) return done();
                word(a0, info());
                word(a1, 908);
                word(a2, 0);
                PES6_CALL(0x209540, 0xAA6530);
                word(a0, info());
                word(a1, 4);
                PES6_CALL(0x207390, 0xAA653C);
                word(v1, 128);
                setState(128);
                PES6_BACK(0xAA6174);
                return done();
            }

            Result update()
            {
                const auto state = angle(60);
                word(v1, state);
                word(v0, state);
                switch (state)
                {
                case 129:
                    copy(a0, s2);
                    word(a1, 0);
                    PES6_CALL(0x979270, 0xAA5F98);
                    if (g.reg64(v0))
                    {
                        g.write<uint32_t>(player + 28, 0);
                        setState(0);
                        PES6_BACK(0xAA5FA8);
                    }
                    return done();
                case 22:
                    copy(a0, s2);
                    PES6_CALL(0x937180, 0xAA60EC);
                    word(a0, info());
                    PES6_CALL(0x207D10, 0xAA60F4);
                    if (g.reg64(v0))
                    {
                        word(a0, info());
                        word(a1, 913);
                        word(a2, 18);
                        PES6_CALL(0x209A00, 0xAA6510);
                        word(a0, 1664);
                        word(v1, 131);
                        g.write<uint32_t>(player + 32, 1664);
                        setState(131);
                        PES6_BACK(0xAA6104);
                    }
                    return done();
                default: break;
                }
                // A different live clip invalidates the remembered step.
                if (state == 128 || state == 130 || state == 147 || state == 131 || state == 23)
                    word(a0, info());
                word(v1, clip());
                switch (state)
                {
                case 128: word(v0, 908); if (clip() == 908) return walking(); break;
                case 130: word(v0, 908); if (clip() == 908) return turningWalk(); break;
                case 147: word(v0, 274); if (clip() == 274) return doubleStep(); break;
                case 132: word(v0, 914); if (clip() == 914) return turnToTarget(true); break;
                case 131: word(v0, 913); if (clip() == 913) return backstep(); break;
                case 133: word(v0, 711); if (clip() == 711) return slowDown(); break;
                case 134: word(v0, 748); if (clip() == 748) return turnToTarget(false); break;
                case 23:  word(v0, 747); if (clip() == 747) return wideTurn(); break;
                }
                return choose();
            }
        };

        // A01560. A pending action is speculative. Keep the nine original
        // quadword spills, including the upper halves from v0. Failure rolls
        // back the aim, speed and parameters but keeps the retry counters.
        struct PendingAction : Contest
        {
            void request(uint16_t code) { g.write(player + 26, code); }
            Result done(bool ok) { word(v0, ok); return finish(0xA02024); }
            Result accept()
            {
                word(v1, 255);
                request(255);
                return done(true);
            }
            void spill(int offset, uint32_t n)
            {
                word(v0, n);
                g.write128(g.sp() + offset, g.reg128(v0));
            }
            Result restore(bool backward = false)
            {
                if (backward) PES6_BACK(0xA01D1C);
                g.write<uint8_t>(player + 74, g.reg(s2));
                word(v0, 0);
                g.write(player + 144, g.reg(s1));
                g.write(player + 148, g.reg(s0));
                g.write(player + 152, g.reg(s5));
                g.write(player + 156, g.reg(s6));
                g.write(player + 160, g.reg(s7));
                g.write(player + 164, g.reg(fp));
                const auto reload = [&](int offset) {
                    SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(g.sp() + offset));
                    return g.reg(v1);
                };
                g.write(player + 168, reload(288));
                g.write<uint16_t>(player + 44, reload(272));
                g.write<uint16_t>(player + 46, reload(256));
                g.write<uint16_t>(player + 48, reload(240));
                g.write<uint8_t>(player + 78, reload(224));
                g.write<uint8_t>(player + 79, reload(208));
                g.write<uint8_t>(player + 80, reload(192));
                g.write<uint16_t>(player + 462, reload(176));
                g.write<uint16_t>(player + 464, reload(160));
                return finish(0xA02024);
            }
            bool testBlock(uint32_t site)
            {
                copy(a1, s3);
                copy(a0, s4);
                return g.call(0xA011A0, site);
            }
            bool scaleSpeed(uint32_t site)
            {
                word(a0, speed());
                word(a1, value(88));
                return g.call(0xA13E50, site);
            }
            bool ballAngle(uint32_t site)
            {
                word(v0, ball());
                word(a1, g.read<uint16_t>(ball() + 88));
                word(a0, ballBearing());
                if (!g.call(0x9B30B0, site)) return false;
                word(v0, g.reg(v0) & 65535);
                return true;
            }

            Result tryControl()
            {
                copy(a0, s4);
                word(a1, 0);
                PES6_CALL(0xA41BE0, 0xA018D0);
                word(v1, g.reg(v0) & 255);
                word(v0, 255);
                if (g.reg(v1) != 255) { request(255); return done(true); }

                if (!scaleSpeed(0xA01D88)) return Result::Resumed;
                g.write(player + 164, g.reg(v0));
                copy(a0, s4);
                word(v0, ballDistance());
                g.write<uint16_t>(player + 462, g.reg(v0));
                PES6_CALL(0xAD9C60, 0xA01D9C);
                g.write<uint8_t>(player + 78, 0);
                word(v0, value(176) & 0x4000);
                if (g.reg(v0))
                {
                    word(v0, 3);
                    g.write<uint8_t>(player + 76, 3);
                    PES6_BACK(0xA01DB8);
                }
                copy(a0, s4); word(a1, 0);
                PES6_CALL(0xADA450, 0xA01DBC);
                copy(a0, s4); word(a1, 0);
                PES6_CALL(0xADA530, 0xA01DC8);
                copy(a0, s4); word(a1, 0);
                PES6_CALL(0xADA3C0, 0xA01DD4);
                if (!testBlock(0xA01DE0)) return Result::Resumed;
                if (g.reg64(v0)) return restore(true);
                word(v1, id());
                word(v0, owner());
                if (id() == owner())
                {
                    word(v0, value(176) & 0x8000);
                    if (g.reg(v0))
                    {
                        word(v0, byte(77) < 64);
                        if (g.reg(v0)) return restore(true);
                    }
                }
                copy(a0, s4);
                PES6_CALL(0xAE02D0, 0xA01E24);
                return g.reg64(v0) ? accept() : restore(true);
            }

            Result tryStrike()
            {
                g.write<uint8_t>(player + 74, 0);
                g.write<uint8_t>(player + 78, 0);
                if (!scaleSpeed(0xA01900)) return Result::Resumed;
                g.write(player + 152, g.reg(v0));
                word(v0, 256);
                g.write<uint32_t>(player + 160, 256);
                g.write<uint32_t>(player + 156, 0);
                if (!testBlock(0xA0191C)) return Result::Resumed;
                if (g.reg64(v0)) return restore();
                copy(a0, s4);
                PES6_CALL(0xA6B470, 0xA0192C);
                return g.reg64(v0) ? accept() : restore();
            }

            Result startPass(bool backward)
            {
                if (backward) PES6_BACK(0xA01A08);
                if (!testBlock(0xA01A0C)) return Result::Resumed;
                if (g.reg64(v0)) return restore();
                copy(a0, s4);
                PES6_CALL(0xA8C2B0, 0xA01A1C);
                if (g.reg64(v0))
                {
                    word(v0, 255);
                    copy(a0, s4);
                    request(255);
                    PES6_CALL(0xA8BE30, 0xA01F4C);
                    return done(true);
                }
                // During the lead-in to these clips the pass can still switch.
                word(a0, info());
                const auto clip = g.read<uint16_t>(info() + 48);
                if (clip != 835 && clip != 844 && clip != 838) return restore();
                const auto descriptor = g.read<uint32_t>(info() + 4);
                f[0] = g.read<float>(info() + 56);
                f[1] = ps2::fromInt(2 * g.read<uint16_t>(descriptor + 8));
                if (!condition(FPU_C_OLT_S(f[0], f[1]))) return restore();
                g.write<uint8_t>(player + 22, 5);
                g.write<uint16_t>(player + 24, 91);
                return accept();
            }

            Result tryPass()
            {
                if (!ballAngle(0xA01954)) return Result::Resumed;
                word(at, g.reg(v0) < 81);
                if (g.reg(at))
                {
                    word(v0, byte(544) + 1);
                    g.write<uint8_t>(player + 544, g.reg(v0));
                    PES6_BACK(0xA0196C);
                }
                word(a0, id());
                word(v0, owner());
                if (id() != owner())
                {
                    word(v1, byte(544));
                    word(v0, 2 * g.read<uint8_t>(0x591BE4));
                    word(at, g.reg(v0) < g.reg(v1));
                    if (g.reg(at)) { word(v1, 255); request(255); return done(false); }
                    PES6_BACK(0xA01980);
                }
                word(v0, g.read<uint8_t>(0x591E19));
                if (id() != g.reg(v0)) word(v0, 1);
                g.write<uint8_t>(player + 78, id() != g.read<uint8_t>(0x591E19));
                g.write<uint8_t>(player + 80, 0);
                if (!scaleSpeed(0xA019A4)) return Result::Resumed;
                g.write<uint16_t>(player + 46, g.reg(v0));
                word(v1, byte(76));
                word(v0, 8);
                if (g.reg(v1) == 8)
                {
                    copy(a0, s4);
                    PES6_CALL(0xA716B0, 0xA01E84);
                    if (g.reg64(v0)) return restore(true);
                    PES6_BACK(0xA019C8);
                }
                else g.write<uint32_t>(player + 552, heading());
                word(v1, value(176));
                const auto flags = g.reg(v1);
                if (!(flags & 0x5000))
                {
                    word(v1, byte(545));
                    word(v0, g.read<uint8_t>(0x591BE4) >> 2);
                    word(at, g.reg(v1) < g.reg(v0));
                    if (g.reg(at))
                    {
                        word(v0, 255);
                        g.write<uint8_t>(player + 545, 255);
                    }
                    return startPass(false);
                }
                word(v0, byte(36));
                if (g.reg(v0)) return startPass(true);
                word(v1, id());
                word(v0, owner());
                if (id() != owner())
                {
                    if (!ballAngle(0xA01EC4)) return Result::Resumed;
                    word(at, g.reg(v0) < 17);
                    if (!g.reg(at)) return startPass(true);
                }

                word(v1, ball());
                word(v0, ball() + 4 * g.read<uint8_t>(0x5926E2));
                f[12] = g.read<float>(g.reg(v0) + 1148);
                f[13] = g.read<float>(g.reg(v0) + 2940);
                copy(a0, s4);
                PES6_CALL(0xAA3210, 0xA01EF8);
                word(v1, 0x24000);
                word(v0, int64_t(g.reg64(v0)) < 0x24000);
                if (g.reg(v0)) return startPass(true);
                word(v1, byte(545));
                word(v0, g.read<uint8_t>(0x591BE4) >> 2);
                word(at, g.reg(v0) < g.reg(v1));
                if (g.reg(at)) return startPass(true);
                word(v0, 255);
                if (g.reg(v1) != 255)
                {
                    word(v0, g.reg(v1) + 1);
                    g.write<uint8_t>(player + 545, g.reg(v0));
                }
                return restore(true);
            }

            // Compare the predicted field coordinate after truncation. The
            // original leaves the positive magnitude and the limit in f1/f0.
            bool inside(uint32_t offset, uint32_t limit)
            {
                truncate(v0, 0, g.read<float>(offset));
                const auto magnitude = int32_t(g.reg(v0)) > 0 ? g.reg(v0) : 0u - g.reg(v0);
                f[1] = ps2::fromInt(int32_t(magnitude));
                word(v0, limit);
                f[0] = std::bit_cast<float>(limit);
                return condition(FPU_C_OLE_S(f[1], f[0]));
            }

            Result tryShot()
            {
                word(v0, byte(36));
                if (!g.reg(v0))
                {
                    word(v0, g.read<uint32_t>(0x591E7C));
                    if (g.reg(v0))
                    {
                        copy(a0, s4);
                        PES6_CALL(0x99DFF0, 0xA01AC0);
                        word(v0, g.reg(v0) & 65535);
                        g.write(player + 548, g.reg(v0));
                    }
                }
                copy(a0, s4);
                PES6_CALL(0xA68CC0, 0xA01AD0);
                if (g.reg64(v0)) return accept();
                word(v1, byte(76));
                word(v0, 4);
                if (g.reg(v1) != 4)
                {
                    word(v0, byte(257));
                    if (g.reg(v0)) word(v0, angle(254));
                    else
                    {
                        copy(a0, s4);
                        PES6_CALL(0x99DFF0, 0xA01B04);
                    }
                    word(a1, heading());
                    word(a0, g.reg(v0) & 65535);
                    word(a2, 20480);
                    PES6_CALL(0x9B32D0, 0xA01B14);
                    word(v0, g.reg(v0) & 65535);
                    g.write(player + 552, g.reg(v0));
                }
                word(a1, angle(42));
                word(a0, heading());
                PES6_CALL(0x9B30B0, 0xA01B28);
                word(v1, ball());
                word(a0, g.reg(v0) & 127);
                if (!inside(ball() + 2940 + 4 * g.read<uint8_t>(0x5926FC), 0x46086400))
                {
                    word(v1, g.reg(a0));
                    if (g.reg(v1) >= 32)
                    {
                        word(at, g.reg(v1) < 97);
                        if (g.reg(at))
                        {
                            word(v1, g.read<int16_t>(player + 20));
                            f[2] = ps2::fromInt(int32_t(g.reg(v1)));
                            f[1] = ps2::mul(f[2], g.read<float>(player + 224));
                            f[0] = 4096.f;
                            if (!condition(FPU_C_OLE_S(f[1], f[0]))) request(9);
                            return restore();
                        }
                    }
                }
                // Test the queued shot, or transfer it to class 9.
                if (!testBlock(0xA01F6C)) return Result::Resumed;
                if (g.reg64(v0)) return restore(true);
                word(v1, id());
                word(v0, owner());
                if (id() == owner())
                {
                    copy(a0, s4);
                    PES6_CALL(0xA68E40, 0xA01F90);
                    if (g.reg64(v0))
                    {
                        word(v0, byte(77) < 128);
                        if (g.reg(v0)) return restore(true);
                    }
                }
                copy(a0, s4);
                PES6_CALL(0xA6FCB0, 0xA01FB0);
                word(v1, byte(72));
                word(v0, 128);
                if (g.reg(v1) == 128) { word(v0, 9); request(9); return restore(true); }
                word(v1, actionClass());
                if (actionClass() == 42) return done(true);
                word(v0, 8);
                return actionClass() == 8 ? accept() : restore(true);
            }

            Result tryFollowUp()
            {
                word(v0, byte(36));
                g.write<uint8_t>(player + (g.reg(v0) ? 78 : 76), 0);
                if (!scaleSpeed(0xA01BF4)) return Result::Resumed;
                g.write(player + 164, g.reg(v0));
                g.write<uint32_t>(player + 168, heading());
                g.write<uint8_t>(player + 544, byte(544) + 1);
                if (!byte(36))
                {
                    word(v1, byte(544));
                    if (byte(544) >= g.read<uint8_t>(0x5926DE) && (value(180) & 0x2000))
                    {
                        g.write<uint8_t>(player + 545, byte(545) + 1);
                    }
                    g.write<uint8_t>(player + 76, byte(545));
                }
                else word(v1, byte(544));
                word(v0, g.read<uint8_t>(0x5926E4));
                word(at, g.reg(v1) < g.reg(v0));
                if (g.reg(at))
                {
                    word(v1, ball());
                    if (inside(ball() + 1148 + 4 * g.read<uint8_t>(0x5926E2), 0x4651E400))
                    {
                        word(v0, owner());
                        if (g.reg(v0))
                        {
                            word(a0, heading());
                            word(a1, g.read<uint16_t>(ball() + 88));
                            PES6_CALL(0x9B30B0, 0xA01CDC);
                            word(v0, (g.reg(v0) & 65535) < 32);
                            if (g.reg(v0)) return restore();
                        }
                    }
                }
                copy(a0, s4);
                PES6_CALL(0xA95300, 0xA01CF4);
                return actionClass() == 9 ? accept() : restore();
            }

            Result dispatch()
            {
                word(v1, 9);
                word(a0, angle(26));
                word(s2, byte(74));
                word(s1, value(144)); word(s0, value(148));
                word(s5, value(152)); word(s6, value(156));
                word(s7, value(160)); word(fp, value(164));
                spill(288, value(168));
                spill(272, angle(44)); spill(256, angle(46)); spill(240, angle(48));
                spill(224, byte(78)); spill(208, byte(79)); spill(192, byte(80));
                spill(176, g.read<int16_t>(player + 462));
                spill(160, g.read<int16_t>(player + 464));
                const auto code = g.reg(a0);
                if (code != 9) word(v0, code);
                switch (code)
                {
                case 4: return tryControl();
                case 10: case 37: case 40: case 65: return tryStrike();
                case 5: case 6: case 36: case 38: return tryPass();
                case 8: return tryShot();
                case 9: return tryFollowUp();
                default: return restore();
                }
            }
        };

        // AAC150. A close challenge first limits the pace, then dispatches
        // on the actor's current motion. Leave the specialised tackle clips
        // on their existing entry points with the same back-edge budget.
        Result approachChallenge(Guest &g)
        {
            Contest p{{g, 9, 16, 16, 2}, g.reg(s4)};
            const auto result = [&](bool ok) { p.word(v0, ok); return p.finish(0xAADAC8); };
            p.word(v1, 1);
            if (g.reg64(v0) == 1)
            {
                if (!p.rating(112, 50, 0xAAC324)) return Result::Resumed;
                p.product(0x66666667, int32_t(g.reg(v0)));
                p.word(a1, g.reg(v0) >> 31);
                p.word(a0, g.ctx()->hi);
                p.word(v1, g.read<uint8_t>(0x5926FC));
                p.word(v0, g.reg(v1) - ((int32_t(g.reg(a0)) >> 3) + g.reg(a1)));
                p.f[0] = g.read<float>(0x5926D8);
                p.f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                if (p.condition(FPU_C_OLE_S(p.f[0], p.f[1])))
                {
                    p.word(a1, p.speed());
                    p.copy(a0, s0);
                    PES6_CALL(0xA13E50, 0xAAC37C);
                    p.copy(s0, v0);
                }
            }
            p.word(a1, p.value(88));
            p.copy(a0, s0);
            PES6_CALL(0xA13E50, 0xAAC9AC);
            p.copy(s0, v0);
            p.word(a1, 5376);
            p.copy(a0, s0);
            PES6_CALL(0xA1FE80, 0xAAC9BC);
            p.copy(a0, s4);
            p.copy(a1, v0);
            PES6_CALL(0xA9B270, 0xAAC9C8);
            p.copy(s0, v0);
            const auto motion = g.read<uint16_t>(p.info() + 48);
            p.word(v1, motion);
            p.word(v0, motion);
            switch (motion)
            {
            case 40:
                p.word(a1, p.byte(92));
                PES6_BACK(0xAAC824);
                return g.continueInOriginal(0xAAC824);
            case 763:
                p.copy(a0, s4);
                PES6_BACK(0xAAC78C);
                return g.continueInOriginal(0xAAC78C);
            case 558: case 41: case 39: case 42:
                PES6_BACK(0xAAC3AC);
                return g.continueInOriginal(0xAAC3AC);
            case 559: case 44:
                PES6_BACK(0xAAC38C);
                p.copy(a0, s4);
                PES6_CALL(0x937180, 0xAAC38C);
                p.word(a0, p.info());
                PES6_CALL(0x207D10, 0xAAC394);
                if (g.reg64(v0))
                {
                    p.word(a0, p.info());
                    PES6_CALL(0x208610, 0xAACA44);
                    p.word(a0, p.info());
                    p.word(a1, 4);
                    PES6_CALL(0x207390, 0xAACA50);
                    PES6_BACK(0xAAC3A4);
                }
                return result(true);
            default: break;
            }

            // Require both axes within 12 coarse units before testing the
            // rival's distance and the relative direction of the two actors.
            p.word(v0, 44);
            p.word(a1, p.moveDir());
            PES6_BACK(0xAAC988);
            p.copy(a0, s3);
            PES6_CALL(0x9B30B0, 0xAAC988);
            p.word(v0, (g.reg(v0) & 65535) < 12);
            if (!g.reg(v0)) return result(false);
            p.word(a1, p.heading());
            p.copy(a0, s3);
            PES6_CALL(0x9B30B0, 0xAAD058);
            p.word(v0, (g.reg(v0) & 65535) < 12);
            if (!g.reg(v0)) return result(false);
            PES6_CALL(0xA07A50, 0xAAD078);
            if (g.reg64(v0)) return result(false);
            p.move(s6, g.reg(s1));
            p.word(v0, g.reg(s6) < 0x24000);
            if (!g.reg(v0)) return result(false);
            p.word(a0, p.moveDir());
            p.copy(a1, s3);
            PES6_CALL(0x9B30B0, 0xAAD0AC);
            p.word(fp, g.reg(v0) & 65535);
            if (g.reg(fp) >= 40) return result(false);
            p.word(a1, g.read<uint16_t>(g.reg(s2) + 38));
            p.word(v0, p.player + 2 * g.read<uint8_t>(g.reg(s2)));
            p.word(s5, g.read<uint16_t>(g.reg(v0) + 296));
            p.word(a0, p.heading());
            PES6_CALL(0x9B30B0, 0xAAD0DC);
            if ((g.reg(v0) & 65535) < 64) return g.continueInOriginal(0xAAD0E4);
            p.word(at, 0);
            return result(false);
        }

        // 9F9150. Resolve the rival and own-side chaser before attempting
        // a catch. The height gate uses the packed six-bit squad field.
        Result receiveGates(Guest &g)
        {
            Contest p{{g, 9, 32, 896, 1, 16}, g.reg(s4)};
            const auto result = [&](bool ok) { p.word(v0, ok); return p.finish(0xA00890); };
            if (g.reg64(v0))
            {
                const auto rival = p.record(p.byte(436 + 11 * (p.side() ^ 1)));
                p.word(v1, 0x58E5B0);
                p.word(a0, rival - g.reg(v1));
                p.word(v0, g.read<uint32_t>(0x591E7C));
                p.word(s0, rival);
                if (g.reg(v0))
                {
                    p.copy(a0, s4);
                    PES6_CALL(0x99DFF0, 0x9F930C);
                    p.word(v1, g.read<uint8_t>(rival));
                    p.copy(a0, v0);
                    p.word(v0, p.player + 2 * g.reg(v1));
                    p.word(a1, g.read<uint16_t>(g.reg(v0) + 296));
                    PES6_CALL(0x9B30B0, 0x9F9324);
                    p.word(at, (g.reg(v0) & 65535) <= 40);
                    if (g.reg(at)) return result(false);
                }
            }

            p.word(a0, p.actionClass());
            switch (p.actionClass())
            {
            case 251: case 4: case 65: case 10: case 9: case 8: case 6: case 5: return result(false);
            case 2: break;
            default:
                p.word(v1, p.angle(26));
                if (g.reg(v1) != 255) return result(false);
                p.word(v0, 255);
                PES6_BACK(0x9F93B4);
            }
            if (p.actionClass() != 14)
            {
                p.word(a0, 2 * p.side());
                p.word(v1, g.read<uint8_t>(0x591E4F + g.reg(a0)));
                if (p.id() != g.reg(v1))
                {
                    const auto chaser = p.record(g.reg(v1));
                    p.word(a0, chaser - 0x58E5B0);
                    p.word(v1, p.ballDistanceSquared());
                    p.word(at, g.read<uint32_t>(chaser + 272) < g.reg(v1));
                    if (g.reg(at)) return result(false);
                }
            }
            p.word(at, p.ballDistance() <= 2048);
            if (!g.reg(at)) return result(false);

            const auto row = 0x592980 + 26880 * p.team() + 840 * p.squadSlot();
            const auto height = 148 + (g.read<uint8_t>(row + 140) >> 2);
            p.word(a2, 0x592980);
            p.word(a3, 105 * p.team());
            p.word(a1, -64 * height);
            p.product(int32_t(0xB30F6353), int32_t(g.reg(a1)));
            p.word(a0, 1);
            p.word(v1, (int32_t(uint32_t(g.ctx()->hi) + g.reg(a1)) >> 7) + 1);
            p.word(v0, p.ball());
            p.f[0] = g.read<float>(p.ball() + 2044);
            p.f[1] = ps2::fromInt(int32_t(g.reg(v1)));
            if (p.condition(FPU_C_OLT_S(p.f[0], p.f[1])))
            {
                p.word(a0, 0x590000);
                p.word(v1, g.read<uint8_t>(0x5926E8));
                p.f[1] = g.read<float>(0x5926D8);
                p.f[0] = ps2::fromInt(g.reg(v1));
                if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0]))) return result(false);
                PES6_BACK(0x9F94DC);
            }
            p.word(v1, g.read<uint16_t>(p.ball() + 132));
            if (g.reg(v1) == 16) return result(false);
            p.word(v0, 5);
            if (g.reg(v1) == 5)
            {
                p.word(v0, p.speed());
                p.word(at, int32_t(p.speed()) <= 1600);
                if (!g.reg(at))
                {
                    p.word(v1, 0x590000);
                    p.word(v0, g.read<uint8_t>(0x5926E0));
                    p.f[1] = g.read<float>(0x5926D8);
                    p.f[0] = ps2::fromInt(g.reg(v0));
                    if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0]))) return result(false);
                }
            }
            p.copy(a0, s4);
            PES6_CALL(0xB17430, 0x9F95C4);
            if (g.reg64(v0)) return result(false);
            p.word(v0, 0x590000);
            p.word(v1, g.read<uint32_t>(0x591E7C));
            if (g.reg(v1))
            {
                p.copy(a0, s4);
                PES6_CALL(0x99E0C0, 0x9F98F0);
                p.word(v1, p.actionClass());
                p.word(s3, g.reg(v0) & 65535);
                p.word(v0, 2);
                if (p.actionClass() == 2)
                {
                    p.word(a1, p.angle(44));
                    p.copy(a0, s3);
                    PES6_CALL(0x9B30B0, 0x9F9910);
                    p.word(v0, g.reg(v0) & 65535);
                    p.word(at, g.reg(v0) < 15);
                    if (g.reg(at)) return result(false);
                }
                PES6_BACK(0x9F96C0);
            }
            else
            {
                p.word(v0, p.value(176) & 0x200);
                if (!g.reg(v0)) { PES6_BACK(0x9F95E4); return result(false); }
                p.word(v1, p.actionClass());
                p.word(v0, 64);
                if (p.actionClass() == 64) return result(false);
                p.copy(a0, s4);
                PES6_CALL(0xA9C660, 0x9F9618);
                p.word(a0, p.heading());
                p.word(v0, (g.reg(v0) + 2048) & 0xF000);
                p.copy(s3, v0);
                p.copy(a1, s3);
                PES6_CALL(0x9B30B0, 0x9F9634);
                p.word(at, (g.reg(v0) & 65535) < 24);
                if (g.reg(at))
                {
                    p.word(v1, g.read<uint16_t>(p.info() + 48));
                    if (g.reg(v1) == 47 || g.reg(v1) == 793) return result(false);
                    p.word(v0, g.read<uint32_t>(p.ball() + 80));
                    if (int32_t(g.reg(v0)) < 1024) p.word(v0, p.speed());
                    p.word(at, int32_t(g.reg(v0)) < 1024);
                    if (g.reg(at)) return result(false);
                    p.word(a1, p.heading());
                    p.copy(a0, s4);
                    PES6_CALL(0xA15770, 0x9F96A4);
                    return result(g.reg64(v0) != 0);
                }
                p.word(v0, 1);
                g.write<uint32_t>(g.sp() + 912, 1);
            }
            return g.continueInOriginal(0x9F96C0); // sample the incoming trajectory
        }

        // Convert an unsigned squared distance with the guest's odd-bit
        // rounding, then use the game's square-root call at its own site.
        bool passDistance(Contest &p, uint32_t site, int dest)
        {
            auto &g = p.g;
            const auto squared = g.reg(v0);
            const bool high = int64_t(g.reg64(v0)) < 0;
            const auto magnitude = high ? (squared >> 1) | (squared & 1) : squared;
            if (high)
            {
                p.word(v0, squared & 1);
                p.word(v1, magnitude);
            }
            p.f[0] = std::bit_cast<float>(magnitude);
            p.f[12] = ps2::fromInt(int32_t(magnitude));
            if (high) p.f[12] = ps2::add(p.f[12], p.f[12]);
            if (!g.call(0x1CD9E0, site)) return false;
            p.truncate(dest, 0, p.f[0]);
            return true;
        }

        // A663B0. The two candidate samples are separated by a frame-table
        // interval. If neither is within three metres, reject immediately.
        Result comparePassChasers(Guest &g)
        {
            Contest p{{g, 9, 32, 432, 3, 16}, g.reg(s4)};
            const auto reject = [&] { p.word(v0, 0); return p.finish(0xA68CB0); };
            const auto distance = [&](int playerReg, uint32_t site) {
                p.truncate(a1, 1, g.read<float>(g.reg(v0) + 1148));
                p.truncate(a2, 0, g.read<float>(g.reg(v0) + 2940));
                p.copy(a0, playerReg);
                return g.call(0x9B33A0, site);
            };
            p.word(at, g.reg64(v0) < 0x90000);
            if (!g.reg(at))
            {
                p.word(v1, p.ball());
                p.word(v0, p.ball() + 4 * (g.reg(s0) - g.read<uint8_t>(0x5926E0)));
                if (!distance(s4, 0xA682D4)) return Result::Resumed;
                p.word(v1, 0x90000);
                if (g.reg64(v0) >= 0x90000) return reject();
                p.word(v0, 1);
                PES6_BACK(0xA66494);
            }

            // Compare against the other member of the chaser pair.
            const auto pair = 0x591E4F + 2 * p.side();
            const bool leading = p.id() == g.read<uint8_t>(pair);
            const auto slot = p.slot(g.read<uint8_t>(pair + leading));
            p.word(a0, slot);
            p.word(v1, 576 * slot);
            p.word(v0, game::kMatchPlayers);
            p.word(s0, g.reg(v0) + g.reg(v1));
            if (leading) PES6_BACK(0xA664E8);
            p.word(a0, 8);
            p.f[12] = p.f[22];
            PES6_CALL(0x9F4DC0, 0xA664EC);
            p.word(a0, p.ballBearing());
            p.word(a1, g.read<uint16_t>(g.reg(s0) + 268));
            p.copy(s1, v0);
            PES6_CALL(0x9B30B0, 0xA664FC);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) < 33);
            if (!g.reg(at)) return g.continueInOriginal(0xA66514);

            const auto search = [&]() -> Result {
                PES6_BACK(0xA66514);
                return g.continueInOriginal(0xA66514);
            };
            p.word(v1, p.ball());
            p.f[0] = -544.f;
            p.word(s2, 4 * g.reg(s1));
            p.word(v0, p.ball() + g.reg(s2));
            p.f[1] = g.read<float>(g.reg(v0) + 2044);
            if (p.condition(FPU_C_OLE_S(p.f[1], p.f[0]))) return search();
            p.copy(a0, s0);
            PES6_CALL(0xA07FC0, 0xA68358);
            if (!g.reg64(v0)) return search();
            p.word(s1, p.ball());
            const auto predicted = g.reg(s2) + g.reg(s1);
            p.word(v0, predicted);
            if (!distance(s4, 0xA68388) || !passDistance(p, 0xA683BC, s1)) return Result::Resumed;
            // The second sample still uses the pre-call ball base in s1.
            p.word(v0, predicted);
            if (!distance(s0, 0xA683E8) || !passDistance(p, 0xA6841C, v0)) return Result::Resumed;
            p.word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s1)));
            if (!g.reg(at)) return search();
            p.word(v1, p.value(344 + 4 * g.read<uint8_t>(g.reg(s0))));
            p.word(v0, g.reg64(v1) < 65536);
            if (g.reg(v0)) return search();
            p.copy(a0, s0);
            PES6_CALL(0xAB38D0, 0xA6845C);
            p.word(v1, 10);
            if (g.reg64(v0) == 10) return reject();
            p.word(v1, 37);
            if (g.reg64(v0) == 37) return reject();
            SET_GPR_VEC(g.ctx(), v0, g.read<__m128i>(g.sp() + 384));
            PES6_BACK(0xA66518);
            return g.continueInOriginal(0xA66518);
        }

        // A8C2B0. Resolve the pass bearing from a player or from the ball
        // prediction. Kind 8 reuses the stored parameters. No recipient
        // and no cached aim still needs the original target search.
        Result aimPass(Guest &g)
        {
            Contest p{{g, 9, 48, 464, 3, 32}, g.reg(s4)};
            const auto target = p.byte(72);
            if (target == 0 || target == 255)
            {
                if (p.byte(76) != 8) return Result::Declined;
                p.word(v1, 8);
                p.word(v0, 8);
                p.word(s0, p.value(548));
                p.word(s1, p.angle(552));
                PES6_BACK(0xA8C4EC);
                return g.continueInOriginal(0xA8C4EC);
            }
            p.f[1] = g.read<float>(p.player + 156);
            p.f[0] = g.read<float>(p.player + 160);
            p.word(v1, p.id());
            p.word(v0, p.owner());
            p.f[21] = ps2::fromInt(int32_t(p.value(156)));
            p.f[20] = ps2::fromInt(int32_t(p.value(160)));
            if (p.id() == p.owner())
            {
                p.word(v1, p.ball());
                p.word(v0, p.ball() + 4 * g.read<uint8_t>(0x5926E0));
                p.f[12] = g.read<float>(g.reg(v0) + 1148);
                p.f[13] = g.read<float>(g.reg(v0) + 2940);
                p.f[14] = p.f[21];
                p.f[15] = p.f[20];
                PES6_CALL(0x9B34C0, 0xA8C764);
                p.word(s1, g.reg(v0) & 65535);
                PES6_BACK(0xA8C448);
            }
            else
            {
                p.copy(a0, s4);
                p.f[12] = p.f[21];
                p.f[13] = p.f[20];
                PES6_CALL(0x9B3480, 0xA8C43C);
                p.word(s1, g.reg(v0) & 65535);
            }
            p.truncate(a1, 0, p.f[21]);
            p.truncate(a2, 0, p.f[20]);
            p.word(a0, p.ball());
            PES6_CALL(0x9B3350, 0xA8C458);
            if (!passDistance(p, 0xA8C48C, s0)) return Result::Resumed;
            p.word(v0, p.byte(36));
            if (!g.reg(v0))
            {
                p.word(v0, p.byte(76) - 5);
                p.word(at, g.reg64(v0) < 2);
                if (g.reg(at))
                {
                    p.word(v1, p.actionClass());
                    p.word(v0, 5);
                    if (p.actionClass() != 5) p.word(v0, p.value(176) & 0x400 ? 3 : 1);
                    g.write<uint8_t>(p.player + 76, p.actionClass() == 5 ? 0 : g.reg(v0));
                }
            }
            return g.continueInOriginal(0xA8C4EC); // pass-kind table, swing and clip
        }

        // 908560. The level at +0x201 is a request, subject to two squad
        // checks after each role decision. s0 is a squared distance.
        struct RunEffort : Contest
        {
            uint32_t level() { return byte(0x201); }
            void setLevel(uint32_t n) { g.write<uint8_t>(player + 0x201, n); }
            float field(uint32_t offset) { return g.read<float>(player + offset); }
            Result done() { return finish(0x90AD40); }

            // The designated player receives a ten-point bonus. The second
            // lookup below the cap is a separate guest call in each branch.
            bool squadScore(uint32_t first, int output)
            {
                const auto lookup = [&](uint32_t site) {
                    product(team(), 139);
                    word(s2, squadSlot() == g.read<uint8_t>(0x591A96 + team() * 139) ? 10 : 0);
                    const auto row = 0x592980 + team() * 26880 + squadSlot() * 840;
                    word(a2, 15 * team());
                    word(v1, 15 * squadSlot());
                    word(a1, 60);
                    word(v0, g.read<uint8_t>(row + 130));
                    word(a0, g.reg(v0) & 127);
                    return g.call(0x288670, site);
                };
                if (!lookup(first)) return false;
                const auto total = g.reg(s2) + g.reg(v0);
                word(output == s3 ? v0 : v1, total);
                word(at, int32_t(total) < 100);
                if (g.reg(at))
                {
                    if (!lookup(first + 0x98)) return false;
                    word(output, g.reg(s2) + g.reg(v0));
                }
                else word(output, 99);
                return true;
            }

            Result adjust()
            {
                const bool attacking = g.read<uint8_t>(0x591E67 + team()) == 1;
                if (!squadScore(attacking ? 0x909E8C : 0x90A044, s3)) return Result::Resumed;
                word(s2, byte(92));
                if (!rating(attacking ? 107 : 106, 20, attacking ? 0x909F7C : 0x90A134))
                    return Result::Resumed;
                const auto sum = g.reg(v0) + g.reg(s3);
                product(0x66666667, int32_t(sum));
                word(v1, sum >> 31);
                word(v0, (int32_t(g.ctx()->hi) >> (attacking ? 1 : 2)) + g.reg(v1));
                word(at, int32_t(g.reg(v0)) < int32_t(g.reg(s2)));
                if (g.reg(at))
                {
                    word(v0, level());
                    word(at, level() < 5);
                    if (!g.reg(at))
                    {
                        word(v0, level() - 1);
                        setLevel(g.reg(v0));
                    }
                }

                if (!squadScore(0x90A1FC, a0)) return Result::Resumed;
                word(a1, byte(92));
                product(0x66666667, int32_t(g.reg(a0)));
                word(a0, g.reg(a0) >> 31);
                word(v1, (int32_t(g.ctx()->hi) >> 1) + g.reg(a0) + 12);
                word(at, int32_t(g.reg(v1)) < int32_t(g.reg(a1)));
                if (!g.reg(at)) return done();
                word(at, g.reg64(s0) <= 0x900000);
                if (g.reg(at)) return done();
                word(v1, ballDistanceSquared());
                word(at, g.reg64(v1) <= 0x1000000);
                if (g.reg(at)) return done();
                word(v1, level());
                word(at, level() < 3);
                if (!g.reg(at))
                {
                    word(v1, level() - 1);
                    setLevel(g.reg(v1));
                }
                return done();
            }

            Result update(int n, bool backward = false)
            {
                word(v0, n);
                setLevel(n);
                if (backward) PES6_BACK(0x909DF8);
                return adjust();
            }

            Result support()
            {
                const auto d = g.reg64(s0);
                f[0] = g.read<float>(ball() + 24);
                const auto z = FPU_CVT_W_S(ps2::sub(field(232), f[0]));
                f[1] = ps2::fromInt(int32_t(z > 0 ? uint32_t(z) : 0u - uint32_t(z)));
                f[0] = std::bit_cast<float>(0x46086400u);
                if (!condition(FPU_C_OLT_S(f[1], f[0])))
                {
                    word(at, d <= 0x400000);
                    return update(g.reg(at) ? 2 : 4);
                }
                if (level() < 4) return update(4, true);
                word(at, d <= 0x400000);
                if (!g.reg(at)) return update(g.read<uint8_t>(0xCB5397) ? 6 : 5, true);
                word(at, d < 0x100000);
                return update(g.reg(at) ? 2 : 4);
            }

            Result cover()
            {
                const auto d = g.reg64(s0);
                word(a0, byte(0x1DE));
                if (g.reg(a0) == 3 || g.reg(a0) == 5)
                {
                    word(v1, g.reg(a0));
                    if (d < 0x400000) return update(1, true);
                    word(at, d < 0x900000);
                    return update(g.reg(at) ? 2 : 4);
                }
                word(v1, d < 0x400000);
                if (g.reg(v1))
                {
                    setLevel(2);
                    PES6_BACK(0x909DF8);
                    return adjust();
                }
                word(a0, team());
                word(v1, g.read<uint8_t>(0x591E67 + team()));
                if (g.reg(v1) != 1) return update(4);
                word(v1, 4 * side());
                f[1] = g.read<float>(0x591E90 + g.reg(v1));
                const auto x = FPU_CVT_W_S(ps2::sub(field(108), f[1]));
                f[0] = std::bit_cast<float>(int32_t(x));
                word(at, int32_t(x > 0 ? uint32_t(x) : 0u - uint32_t(x)) < 4096);
                return update(g.reg(at) ? 5 : 4);
            }

            // Roles tracking a line also check whether an opponent is
            // inside a ten-metre or eight-metre radius of the assigned spot.
            Result trackLine()
            {
                const auto d = g.reg64(s0);
                word(v0, d < 0x400000);
                if (g.reg(v0))
                {
                    f[1] = ps2::mul(field(108), f[20]);
                    f[0] = ps2::mul(field(224), f[20]);
                    if (condition(FPU_C_OLT_S(f[1], f[0])))
                    {
                        word(v0, side() ^ 1);
                        word(a1, 100);
                        word(a0, g.reg(v0) & 255);
                        PES6_CALL(0x9042C0, 0x90A540);
                        f[1] = ps2::mul(f[20], f[0]);
                        f[0] = ps2::mul(field(224), f[20]);
                        if (!condition(FPU_C_OLE_S(f[1], f[0])))
                        {
                            word(v0, level());
                            word(at, level() < 5);
                            if (!g.reg(at)) return update(level() - 1, true);
                        }
                    }
                    PES6_BACK(0x908DB8);
                }
                word(at, d <= 0x40000);
                if (!g.reg(at))
                {
                    f[12] = field(108);
                    f[0] = ps2::mul(f[12], f[20]);
                    f[1] = ps2::mul(field(224), f[20]);
                    if (condition(FPU_C_OLT_S(f[1], f[0])))
                    {
                        word(a0, side());
                        f[13] = field(112);
                        word(a1, 2560);
                        PES6_CALL(0x990750, 0x908DF0);
                        word(v0, g.reg(v0) & 255);
                        if (!g.reg(v0)) return update(6);
                        copy(a0, s1);
                        PES6_CALL(0x905270, 0x90A57C);
                        if (g.reg64(v0)) return update(6, true);
                        word(a0, side());
                        word(v0, g.read<uint8_t>(g.read<uint32_t>(g.reg(gp) - 0x7968) + side()));
                        if (g.reg(v0)) return update(6, true);
                        f[12] = field(108);
                        f[13] = field(112);
                        word(a1, 2048);
                        PES6_CALL(0x990750, 0x90A5AC);
                        word(v0, g.reg(v0) & 255);
                        if (!g.reg(v0)) return update(5, true);
                        word(at, d <= 0x1000000);
                        if (!g.reg(at)) return update(5, true);
                        PES6_BACK(0x908E10);
                    }
                }
                word(v0, ballDistanceSquared());
                word(at, g.reg64(v0) < 0x900000);
                if (g.reg(at))
                {
                    word(at, d <= 0x400000);
                    if (!g.reg(at)) return update(5);
                }
                word(at, d < 0x100000);
                if (!g.reg(at) || speed()) return update(4, true);
                word(v1, 4 * side());
                f[0] = ps2::mul(field(224), f[20]);
                f[1] = ps2::mul(f[20], g.read<float>(0x591E88 + g.reg(v1)));
                return update(condition(FPU_C_OLT_S(f[0], f[1])) ? 1 : 2);
            }

            Result decide()
            {
                const auto mode = byte(0x1DD);
                // Keep the frame untouched for the remaining tactical modes.
                switch (mode)
                {
                case 1: case 2: case 6: case 7: case 9: case 10: case 11:
                case 19: case 20: case 22: case 23: case 28: case 34: case 36:
                case 40: case 43: case 44: case 45: case 47: case 50: break;
                default: return Result::Declined;
                }
                if (g.reg64(v0)) word(at, 0);
                word(v1, mode);
                const auto d = g.reg64(s0);
                if (mode == 34)
                {
                    word(at, d <= 0x100000);
                    if (g.reg(at)) return update(2, true);
                    word(v1, byte(0x1DE));
                    return update(g.reg(v1) == 5 ? 4 : 5);
                }
                word(a0, 53);
                if (mode == 36 || mode == 40)
                {
                    setLevel(4);
                    word(v0, byte(16));
                    word(at, g.reg(v0) < 10);
                    if (!g.reg(at)) return adjust();
                    word(at, d <= 0x900000);
                    if (!g.reg(at)) return update(5);
                    return adjust();
                }
                if (mode == 45)
                {
                    word(at, d <= 0x900000);
                    return update(g.reg(at) ? 4 : 5);
                }
                if (mode == 6) return update(1);
                if (mode == 1) return update(4);
                word(v0, 1);
                word(a1, 2);
                if (mode == 2)
                {
                    word(v1, actionClass());
                    if (actionClass() == 53)
                    {
                        setLevel(1);
                        PES6_BACK(0x909DF8);
                        return adjust();
                    }
                    word(a0, team());
                    const bool attack = g.read<uint8_t>(0x591E67 + team()) != 0;
                    word(v1, ball());
                    f[1] = ps2::mul(f[20], field(224));
                    f[0] = ps2::mul(g.read<float>(ball() + 16), f[20]);
                    const bool drop = attack ? !condition(FPU_C_OLE_S(f[1], f[0]))
                                             : condition(FPU_C_OLT_S(f[1], f[0]));
                    return update(drop ? 1 : 4);
                }
                if (mode == 43)
                {
                    word(a0, mode);
                    word(at, d <= 0x400000);
                    if (!g.reg(at))
                    {
                        word(s2, id());
                        word(a0, side());
                        PES6_CALL(0x914930, 0x90A608);
                        word(v0, g.reg(v0) & 255);
                        if (g.reg(v0) != g.reg(s2)) return update(6, true);
                        PES6_BACK(0x908EBC);
                    }
                    word(at, d < 0x100000);
                    return update(g.reg(at) ? 2 : 4);
                }
                if (mode == 19 || mode == 22 || mode == 23 || mode == 28)
                {
                    word(a0, mode);
                    return trackLine();
                }
                if (mode == 47)
                {
                    word(a0, mode);
                    if (d < 0x240000) return update(4, true);
                }
                else if (mode == 44) word(a0, mode);
                else
                {
                    word(a0, 7);
                    if (mode == 7) return cover();
                    if (mode == 9 || mode == 10 || mode == 11) return support();
                    if (mode == 20)
                    {
                        const auto dist = ballDistanceSquared();
                        const bool high = int32_t(dist) < 0;
                        if (high) word(v1, (dist >> 1) | (dist & 1));
                        f[1] = ps2::fromInt(int32_t(high ? g.reg(v1) : dist));
                        if (high) f[1] = ps2::add(f[1], f[1]);
                        f[0] = std::bit_cast<float>(0x4C9154CEu);
                        if (condition(FPU_C_OLE_S(f[1], f[0]))) return update(4, true);
                        if (d < 0x100000) return update(1, true);
                        word(at, d < 0x400000);
                        return g.reg(at) ? update(2) : update(4, true);
                    }
                }
                const auto limit = mode == 50 ? 6u : mode == 47 ? 5u : 4u;
                word(v0, level());
                word(at, level() < limit);
                return g.reg(at) ? update(level() + 1) : adjust();
            }
        };

        // AEA150. The ball-carrier path is sampled on a tick modulus. For
        // a loose ball compare the nominated chaser with the tackler, then
        // decide whether the approach warrants the special challenge.
        Result tacklePriority(Guest &g)
        {
            Contest p{{g, 9, 32, 160, 5}, g.reg(s4)};
            const auto reject = [&] { return p.answer(0, 0xAEBB58); };
            const auto difficulty = g.read<uint8_t>(0x591BBC);
            const auto primary = g.read<uint8_t>(0x591E4F + 2 * p.side());
            const auto possession = g.read<uint16_t>(p.ball() + 132);
            const auto tick = g.read<uint32_t>(0x591DC4);
            const auto period = g.read<uint8_t>(0x5926E1);
            const auto row = 0x592980 + 26880 * p.team() + 840 * p.squadSlot();
            const bool onCarrier = p.owner() && possession != 5;
            const bool due = g.reg64(fp) || (period ? tick % period : tick) == 0;
            // Keep the goal-area projection and the alternate tackle search
            // on the old path. Decline before the first scratch spill.
            if (difficulty >= 2 && !p.owner() && p.id() == primary) return Result::Declined;
            if (onCarrier && due && !(g.read<uint8_t>(row + 134) & 8)) return Result::Declined;

            p.word(a0, difficulty);
            p.word(v0, uint16_t(5 - difficulty));
            p.word(v1, difficulty < 2);
            g.write128(g.sp() + 208, g.reg128(v0));
            p.word(a0, p.owner());
            if (p.owner()) p.word(v1, possession);
            if (onCarrier)
            {
                if (!g.reg64(fp))
                {
                    p.word(v1, tick);
                    g.ctx()->lo = int32_t(period ? tick / period : 0xFFFFFFFFu);
                    g.ctx()->hi = int32_t(period ? tick % period : tick);
                    if (!due) return reject();
                }
                p.word(a1, 105 * p.team());
                p.word(v1, 0x592980 + 26880 * p.team());
                p.word(a0, 1);
                p.word(v0, 1);
                return g.continueInOriginal(0xAEAC40);
            }

            p.word(a0, p.side());
            p.word(v1, 4 * p.side());
            p.f[1] = g.read<float>(p.player + 224);
            p.truncate(v0, 0, ps2::sub(p.f[1], g.read<float>(0x591E80 + g.reg(v1))));
            const auto x = int32_t(g.reg(v0)) > 0 ? g.reg(v0) : 0u - g.reg(v0);
            if (int32_t(x) < 1024) return reject();

            const auto rival = g.reg(s3);
            p.word(a1, g.read<uint8_t>(rival));
            p.word(fp, 0);
            p.word(a0, primary);
            p.word(v1, p.id());
            p.word(v0, p.angle(296 + 2 * g.reg(a1)));
            g.write<uint16_t>(g.sp() + 272, g.reg(v0));
            if (p.id() != primary)
            {
                p.word(v1, p.slot(primary) * 576);
                p.word(v0, game::kMatchPlayers);
                p.copy(a2, s6);
                p.word(s6, g.reg(v0) + g.reg(v1));
                p.copy(a1, s7);
                p.copy(a0, s6);
                PES6_CALL(0x9B33A0, 0xAEA924);
                p.word(v1, g.read<uint32_t>(g.reg(s6) + 272));
                p.word(a0, p.ballDistanceSquared());
                p.word(at, g.reg64(v1) < g.reg64(a0));
                if (g.reg(at)) return reject();
                p.word(at, int64_t(g.reg64(v0)) <= 0x24000);
                if (g.reg(at)) return reject();
            }
            p.word(a0, p.team());
            p.word(v0, 1);
            p.word(v1, g.read<uint8_t>(0x591E67 + p.team()));
            if (g.reg(v1) == 1)
            {
                p.word(v1, p.ballDistanceSquared());
                p.word(v0, g.read<uint32_t>(rival + 272));
                p.word(at, g.reg64(v0) < g.reg64(v1));
                if (g.reg(at))
                {
                    p.word(a1, p.heading());
                    p.word(a0, p.ballBearing());
                    PES6_CALL(0x9B30B0, 0xAEA98C);
                    p.word(at, (g.reg(v0) & 65535) < 13);
                    if (g.reg(at) && p.value(344 + 4 * g.read<uint8_t>(rival)) >= 0x9000 &&
                        p.ballDistanceSquared() >= 0x24000)
                    {
                        p.word(at, p.ballDistanceSquared() <= 0x79000);
                        if (g.reg(at))
                        {
                            p.word(v1, p.ballDistanceSquared());
                            p.word(v0, 0);
                            p.word(a1, g.read<uint16_t>(g.sp() + 272));
                            p.copy(a0, s1);
                            PES6_CALL(0x9B30B0, 0xAEA9F4);
                            p.word(v1, g.reg(v0) & 65535);
                            if (g.reg(v1) >= 16)
                            {
                                p.word(at, g.reg(v1) < 57);
                                if (g.reg(at))
                                {
                                    p.word(v0, 0);
                                    p.word(a1, g.read<uint16_t>(rival + 38));
                                    p.word(a0, p.ballBearing());
                                    PES6_CALL(0x9B30B0, 0xAEAA1C);
                                    if ((g.reg(v0) & 65535) >= 16) p.word(fp, 1);
                                }
                            }
                        }
                    }
                }
            }

            p.word(v1, g.read<uint16_t>(p.ball() + 132));
            p.word(v0, 5);
            if (g.reg(v1) == 5)
            {
                p.word(v0, difficulty < 3);
                if (!g.reg(v0))
                {
                    p.copy(a0, s4);
                    PES6_CALL(0x98F290, 0xAEAA68);
                    return g.continueInOriginal(0xAEAA70);
                }
            }
            if (!g.reg64(fp))
            {
                p.copy(a0, s4);
                PES6_CALL(0x98F290, 0xAEAF8C);
                if (g.reg64(v0))
                {
                    p.copy(a0, s4);
                    p.copy(a1, s5);
                    p.word(a2, 0x9000);
                    PES6_CALL(0xA1C2A0, 0xAEAFA4);
                    if (g.reg64(v0)) return reject();
                }
                PES6_BACK(0xAEAB14);
            }
            return g.continueInOriginal(0xAEAB14);
        }

        // AAE520. After the contested approach fails, continue an active
        // run, plant or turn before searching for another interception.
        struct InterceptStep : Contest
        {
            Result done() { return finish(0xAAFFC0); }
            Result restart()
            {
                copy(a0, s4);
                copy(a1, s2);
                copy(a2, s0);
                PES6_CALL(0xAFF630, 0xAAED4C);
                if (g.reg64(v0)) return done();
                return g.continueInOriginal(0xAAED54);
            }
            Result running()
            {
                word(a1, heading());
                copy(a0, s2);
                word(a2, 256);
                PES6_CALL(0x9B3220, 0xAAEAB8);
                g.write<uint16_t>(player + 38, g.reg(v0));
                word(a0, speed());
                word(at, int64_t(g.reg64(s3)) < int64_t(g.reg64(a0)));
                if (g.reg(at))
                {
                    const auto scaled = speed() * 97u;
                    product(0x51EB851F, int32_t(scaled));
                    word(v1, scaled >> 31);
                    word(v0, (int32_t(g.ctx()->hi) >> 5) + g.reg(v1));
                    g.write(player + 28, g.reg(v0));
                }
                else
                {
                    word(v0, 6400);
                    word(v1, 12 * byte(92));
                    word(a1, 6400 - g.reg(v1));
                    copy(a0, s3);
                    PES6_CALL(0xA13E50, 0xAAF8B8);
                    copy(a1, v0);
                    copy(a0, s4);
                    word(v0, byte(92));
                    word(a2, byte(92) + 32);
                    PES6_CALL(0xAFB7C0, 0xAAF8CC);
                    PES6_BACK(0xAAEB08);
                }
                word(a0, info());
                PES6_CALL(0x207D10, 0xAAEB08);
                const bool ended = g.reg64(v0) != 0;
                word(a0, info());
                if (ended) PES6_CALL(0x208610, 0xAAF8DC);
                else
                {
                    word(v1, 0x41600000);
                    f[0] = 14.f;
                    f[1] = g.read<float>(info() + 56);
                    if (condition(FPU_C_OLE_S(f[1], f[0]))) return done();
                    word(a0, heading());
                    copy(a1, s2);
                    PES6_CALL(0x9B30B0, 0xAAEB38);
                    word(v1, (g.reg(v0) & 65535) < 16);
                    if (g.reg(v1)) return done();
                    word(a0, info());
                    word(a1, 692);
                    word(a2, 5000);
                    PES6_CALL(0x209540, 0xAAEB58);
                }
                word(a0, info());
                word(a1, 4);
                PES6_CALL(0x207390, ended ? 0xAAF8E8 : 0xAAEB64);
                if (ended) PES6_BACK(0xAAEB6C);
                return done();
            }

            Result turning()
            {
                word(a1, heading());
                copy(a0, s2);
                word(a2, 512);
                PES6_CALL(0x9B3220, 0xAAEBB0);
                g.write<uint16_t>(player + 38, g.reg(v0));
                g.write<uint16_t>(player + 40, heading());
                if (!rating(111, 50, 0xAAEC0C)) return Result::Resumed;
                product(0x66666667, int32_t(g.reg(v0)));
                word(v1, (int32_t(g.ctx()->hi) >> 2) + (g.reg(v0) >> 31));
                word(v0, byte(94) + 48);
                copy(a0, s4);
                copy(a1, s3);
                word(a2, g.reg(v0) - g.reg(v1));
                PES6_CALL(0xAFB7C0, 0xAAEC44);
                word(a0, info());
                PES6_CALL(0x207D10, 0xAAEC4C);
                if (!g.reg64(v0)) return done();
                word(v1, id());
                word(v0, owner());
                bool matched = false;
                if (id() == owner())
                {
                    word(a1, 0x592980);
                    word(a2, 105 * team());
                    word(a0, info());
                    word(a3, g.read<uint8_t>(info() + 45));
                    word(v1, 0x592980 + 26880 * team());
                    word(v0, g.read<uint8_t>(g.reg(v1) + 840 * squadSlot() + 104) & 1);
                    matched = g.reg(a3) == g.reg(v0);
                }
                word(v0, value(88) - 768);
                word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s3)));
                if (matched && !g.reg(at))
                {
                    word(a1, 20);
                    word(a2, 0);
                    PES6_CALL(0x209A00, 0xAAF8FC);
                    PES6_BACK(0xAAECE4);
                }
                else word(a1, g.reg(at) ? 17 : 20);
                copy(a0, s4);
                PES6_CALL(0xAB30B0, matched ? 0xAAECE4 : 0xAAED24);
                word(a0, info());
                word(a1, g.reg(v0) & 65535);
                word(a2, matched ? 0 : 5000);
                if (matched) PES6_CALL(0x209A00, 0xAAECF4);
                else PES6_CALL(0x209540, 0xAAED34);
                return done();
            }

            Result steer()
            {
                word(v1, info());
                word(a0, g.read<uint16_t>(info() + 48));
                word(v0, g.reg(a0));
                switch (g.reg(a0))
                {
                case 49: return turning();
                case 36:
                    word(v0, int64_t(g.reg64(s6)) < 4);
                    if (g.reg(v0)) return restart();
                    word(v0, 2 * g.read<uint8_t>(g.read<uint32_t>(info() + 4) + 3));
                    word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s6)));
                    if (g.reg(at)) return restart();
                    copy(a0, s4);
                    PES6_CALL(0x937180, 0xAAEB98);
                    return done();
                case 19:
                    f[1] = g.read<float>(info() + 56);
                    word(v0, 0x41200000);
                    f[0] = 10.f;
                    if (!condition(FPU_C_OLT_S(f[1], f[0]))) return restart();
                    copy(a0, s4);
                    copy(a1, s2);
                    copy(a2, s1);
                    copy(a3, s3);
                    copy(t0, s0);
                    PES6_CALL(0xAF8870, 0xAAEAA0);
                    return done();
                case 18: return running();
                default: break;
                }
                word(v0, 19);
                PES6_CALL(0xBC03A0, 0xAAEA04);
                const auto phase = g.reg64(v0);
                if (phase < 34 || phase > 37) { word(v1, 36); return restart(); }
                word(v1, phase);
                copy(a0, s4);
                if (phase >= 36) PES6_CALL(0x930240, 0xAAEA44);
                else
                {
                    PES6_CALL(0x930240, 0xAAEA54);
                    word(a0, info());
                    PES6_CALL(0x207D10, 0xAAEA5C);
                    if (g.reg64(v0))
                    {
                        word(a0, info());
                        PES6_CALL(0x208610, 0xAAF890);
                        PES6_BACK(0xAAEA6C);
                    }
                }
                return done();
            }
        };

        // A14020. A late claim can keep the previously predicted point,
        // lock a new one for a few ticks (+68), or wait out a delay based
        // on the vertical speed of the ball and the player's attributes.
        struct ApproachTiming : Contest
        {
            Result answer(bool yes) { return Contest::answer(yes, 0xA14EB4); }
            Result lock(int ticks)
            {
                word(v1, ticks);
                g.write<uint8_t>(player + 68, ticks);
                return answer(true);
            }
            Result usePoint(bool clear = false)
            {
                if (clear) g.write<uint8_t>(player + 68, 0);
                g.write(player + 108, f[23]);
                g.write(player + 112, f[22]);
                return answer(true);
            }
            bool early(int ticks, bool inclusive = false)
            {
                word(v1, 0x590000);
                word(v0, g.read<uint8_t>(0x5926DC + ticks));
                f[0] = ps2::fromInt(g.reg(v0));
                f[1] = g.read<float>(0x5926D8);
                return condition(inclusive ? FPU_C_OLE_S(f[1], f[0]) : FPU_C_OLT_S(f[1], f[0]));
            }
            bool direction(uint32_t from, uint32_t site, uint32_t limit)
            {
                word(a0, from);
                copy(a1, s0);
                if (!g.call(0x9B30B0, site)) return false;
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < limit);
                return true;
            }

            Result timedClaim()
            {
                word(v0, ball());
                truncate(s2, 0, g.read<float>(ball() + 48));
                const auto absolute = int32_t(g.reg(s2)) > 0 ? g.reg(s2) : 0u - g.reg(s2);
                word(s2, absolute);
                word(v0, byte(92) >> 1);
                word(s4, g.reg(v0) + 6);
                copy(a0, s1);
                PES6_CALL(0xA349D0, 0xA149E0);
                const auto base = g.reg(s4) - g.reg(v0);
                product(int32_t(0xAE4C415D), int32_t(absolute));
                const auto scaled = (int32_t(uint32_t(g.ctx()->hi) + absolute) >> 7) + int32_t(absolute >> 31);
                word(s2, base + scaled / 8);
                word(v1, 0x592980 + 26880 * team());
                word(a1, 105 * team());
                word(a0, g.reg(v1) + 840 * squadSlot());
                word(v0, g.read<uint8_t>(g.reg(a0) + 156) & 127);
                word(at, g.reg(v0) < 95);
                if (g.reg(at))
                {
                    word(v1, g.read<uint16_t>(ball() + 132));
                    word(v0, 11);
                    if (g.reg(v1) == 11)
                    {
                        word(v0, g.read<uint8_t>(g.reg(a0) + 112));
                        word(a1, 50);
                        word(a0, g.reg(v0) & 127);
                        PES6_CALL(0x288670, 0xA14A94);
                        word(a0, 99 - g.reg(v0));
                        product(0x66666667, int32_t(g.reg(a0)));
                        word(v1, g.reg(a0) >> 31);
                        word(v0, (int32_t(g.ctx()->hi) >> 2) + g.reg(v1));
                        word(s2, g.reg(s2) + g.reg(v0));
                    }
                }
                word(v0, owner());
                if (!g.reg(v0))
                {
                    // Aligned body and travel allow a four-frame head start.
                    if (!direction(heading(), 0xA14DBC, 33)) return Result::Resumed;
                    if (g.reg(at))
                    {
                        if (!direction(moveDir(), 0xA14DD8, 33)) return Result::Resumed;
                        if (g.reg(at))
                        {
                            word(v1, speed());
                            word(v0, int32_t(speed()) < 2048);
                            if (!g.reg(v0))
                            {
                                word(at, g.reg64(s3) < 0x900000);
                                if (g.reg(at)) word(at, int32_t(speed()) < 4352);
                            }
                            if (g.reg(at) && !early(8)) word(s2, g.reg(s2) - 4);
                        }
                    }
                    PES6_BACK(0xA14AD8);
                }
                if (byte(36))
                {
                    word(at, g.read<uint8_t>(0x591BBC) < 3);
                    if (g.reg(at) && int32_t(g.reg(s2)) <= 0) word(s2, 0);
                }
                if (id() == g.read<uint8_t>(0x591E19))
                {
                    if (!early(10, true)) return answer(true);
                    if (!direction(heading(), 0xA14E6C, 33)) return Result::Resumed;
                    if (g.reg(at)) { PES6_BACK(0xA14B60); return answer(true); }
                    PES6_BACK(0xA14B68);
                }
                if (early(4)) return answer(false);
                const auto last = g.read<uint8_t>(0x591E19);
                bool otherSide = last == 255;
                word(a0, last);
                if (!otherSide)
                {
                    word(a1, side());
                    word(a0, slot(last));
                    otherSide = side() != g.read<uint8_t>(game::kMatchPlayers + 576 * g.reg(a0) + 19);
                }
                if (otherSide)
                {
                    word(a0, ball());
                    if (g.read<uint16_t>(ball() + 132) == 6)
                    {
                        f[1] = g.read<float>(ball() + 48);
                        f[0] = 0.f;
                        if (!condition(FPU_C_OLE_S(f[1], f[0])))
                        {
                            word(at, int32_t(g.reg(s2)) < 24);
                            if (g.reg(at)) word(s2, 24);
                        }
                    }
                }
                word(v1, byte(36));
                const bool controlled = g.reg(v1) == 1;
                const auto index = controlled ? g.read<uint8_t>(0x591BBC) : 4;
                word(v0, g.read<uint8_t>(g.sp() + 120 + index));
                word(a0, g.reg(s2) + g.reg(v0));
                PES6_CALL(0x2AE670, controlled ? 0xA14CB0 : 0xA14C68);
                f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                f[0] = g.read<float>(0x5926D8);
                if (condition(FPU_C_OLE_S(f[0], f[1]))) return answer(false);
                return usePoint(true);
            }

            Result incoming()
            {
                word(v0, ball());
                word(a1, g.read<uint16_t>(ball() + 88));
                copy(a0, s0);
                PES6_CALL(0x9B30B0, 0xA14CF4);
                word(v0, (g.reg(v0) & 65535) < 80);
                if (!g.reg(v0))
                {
                    word(v0, ball());
                    word(v1, g.read<uint32_t>(ball() + 80));
                    word(at, int32_t(g.reg(v1)) < 16384);
                    if (g.reg(at))
                    {
                        word(v0, speed());
                        word(at, int32_t(speed()) <= 6656);
                        if (g.reg(at))
                        {
                            word(v0, int32_t(g.reg(v1)) < 4096);
                            if (g.reg(v0) || !early(8, true))
                            {
                                word(v0, g.reg(s2));
                                word(at, g.reg(v0) < 57);
                                if (!g.reg(at)) word(v0, byte(68));
                                if (g.reg(at) || g.reg(v0))
                                {
                                    word(v1, g.read<uint8_t>(0x5926E6));
                                    g.write<uint8_t>(player + 68, g.reg(v1));
                                    return usePoint();
                                }
                            }
                        }
                    }
                }
                PES6_BACK(0xA149B8);
                return timedClaim();
            }

            Result decide()
            {
                f[0] = ps2::fromInt(int32_t(g.reg(v0)));
                if (!condition(FPU_C_OLT_S(f[20], f[0]))) return usePoint(true);
                word(v1, id());
                word(v0, g.read<uint8_t>(0x591E19));
                if (g.reg(v1) == g.reg(v0))
                {
                    word(v1, ball());
                    word(a0, g.read<uint16_t>(ball() + 132));
                    if (g.reg(a0) != 11)
                    {
                        f[0] = ps2::fromInt(g.read<uint8_t>(0x5926E2));
                        if (condition(FPU_C_OLE_S(f[20], f[0])) && g.reg(a0) != 15) return answer(false);
                        return usePoint();
                    }
                }
                word(a0, ball());
                word(v0, 0xC2C00000);
                f[0] = -96.f;
                f[1] = g.read<float>(ball() + 2044);
                if (!condition(FPU_C_OLE_S(f[1], f[0])))
                {
                    word(at, g.reg64(s3) <= 25600);
                    if (g.reg(at))
                    {
                        word(v0, g.read<uint8_t>(0x5926F0));
                        f[0] = ps2::fromInt(g.reg(v0));
                        if (!condition(FPU_C_OLT_S(f[20], f[0]))) return usePoint();
                        word(v0, g.read<uint32_t>(ball() + 80));
                        word(at, int32_t(g.reg(v0)) < 6144);
                        if (g.reg(at)) return usePoint();
                    }
                }

                word(a0, heading());
                copy(a1, s0);
                PES6_CALL(0x9B30B0, 0xA1484C);
                word(s2, g.reg(v0) & 65535);
                word(v0, owner());
                if (!g.reg(v0))
                {
                    word(at, g.reg(s2) < 41);
                    if (g.reg(at) && !early(16))
                    {
                        copy(a0, s1);
                        PES6_CALL(0xAA3540, 0xA148C0);
                        word(at, int64_t(g.reg64(v0)) < 0x40000);
                        if (g.reg(at)) return lock(64);
                    }
                }
                if (!owner())
                {
                    word(at, g.reg(s2) < 65);
                    if (g.reg(at) && !early(32, true))
                    {
                        word(at, g.reg64(s3) < 0x100000);
                        if (g.reg(at)) return lock(64);
                    }
                }
                return early(8) ? timedClaim() : incoming();
            }
        };

        struct BallAction : Contest
        {
            Result pick(int code) { return answer(code, 0xA07840); }
            Result challenge()
            {
                g.write<uint8_t>(player + 22, 13);
                g.write<uint16_t>(player + 24, 0);
                return pick(13);
            }
            bool lateTouch(bool equal)
            {
                word(v1, 0x590000);
                word(v0, g.read<uint8_t>(0x5926EC));
                f[0] = ps2::fromInt(g.reg(v0));
                f[1] = g.read<float>(0x5926D8);
                return condition(equal ? FPU_C_OLE_S(f[1], f[0]) : FPU_C_OLT_S(f[1], f[0]));
            }
            Result lastChoice()
            {
                word(v1, id());
                word(a0, owner());
                if (id() == owner())
                {
                    word(v1, value(176) & 0xA00);
                    if (g.reg(v1) == 0xA00) return pick(255);
                }
                word(v1, value(176));
                word(v0, g.reg(v1) & 0x40000);
                if (g.reg(v0))
                {
                    bool allow = !g.reg(a0);
                    if (!allow)
                    {
                        copy(a0, s4);
                        PES6_CALL(0xA09950, 0xA077FC);
                        word(v1, 1);
                        allow = g.reg64(v0) == 1;
                        if (allow)
                        {
                            word(v1, value(176));
                            PES6_BACK(0xA077DC);
                        }
                        else PES6_BACK(0xA07524);
                    }
                    if (allow)
                    {
                        word(v1, value(176) & 0xA00);
                        return pick(g.reg(v1) == 0xA00 ? 255 : 15);
                    }
                }
                if (!(value(176) & 0x800)) return pick(255);
                word(v1, actionClass());
                if (actionClass() == 3) return pick(255);
                if (owner()) return pick(3);
                return pick(lateTouch(false) ? 255 : 3);
            }
            Result rangeChoice(uint32_t site)
            {
                copy(a0, s4);
                PES6_CALL(0xA9BA00, site);
                word(at, int64_t(g.reg64(v0)) <= 0x10000000);
                return pick(g.reg(at) ? 9 : 10);
            }

            // Buffered directional commands use one of eight control
            // records. The far end of the pitch favours a longer motion.
            Result requested()
            {
                const auto mask = g.reg(s1);
                if (mask & 0x4000) return pick(5);
                if (mask & 0x1000) return pick(6);
                if (!(mask & 0x2000)) return lastChoice();
                word(v0, value(176) & 0x400);
                if (g.reg(v0)) return rangeChoice(0xA07114);
                word(a0, byte(71));
                word(a1, 0);
                word(v1, g.reg(a0) < 8 ? g.read<uint8_t>(0x591971 + g.reg(a0) * 36) : 0);
                if (g.reg(v1) == 3 || g.reg(v1) == 4)
                {
                    word(v0, g.reg(v1));
                    PES6_BACK(0xA0720C);
                }
                else
                {
                    word(a0, g.read<int16_t>(player + 20));
                    word(v1, ball());
                    word(v0, 0x46106400);
                    f[2] = std::bit_cast<float>(g.reg(v0));
                    f[1] = ps2::fromInt(int32_t(g.reg(a0)));
                    f[0] = ps2::mul(f[1], g.read<float>(ball() + 1148));
                    bool far = !condition(FPU_C_OLE_S(f[0], f[2]));
                    if (!far)
                    {
                        f[0] = g.read<float>(player + 224);
                        f[1] = ps2::mul(f[1], f[0]);
                        far = !condition(FPU_C_OLE_S(f[1], f[2]));
                    }
                    if (far)
                    {
                        word(a1, 1);
                        PES6_BACK(0xA0720C);
                    }
                    else if (byte(36) && !byte(72))
                    {
                        f[0] = 0.f;
                        if (condition(FPU_C_OLT_S(f[1], f[0]))) return pick(10);
                        word(a1, 2);
                    }
                }
                word(a0, g.reg(a1) & 255);
                word(v1, 8);
                return pick(g.reg(a0) ? 9 : 8);
            }

            bool highBall(bool close)
            {
                const auto height = 148 + (g.read<uint8_t>(0x592980 + team() * 26880 + squadSlot() * 840 + 140) >> 2);
                const auto scaled = -height * (close ? 160 : 384);
                product(close ? int32_t(0xB60B60B7) : int32_t(0xB30F6353), scaled);
                word(a0, 1);
                word(a1, scaled);
                word(a2, 105 * team());
                if (close)
                {
                    word(a3, 105 * team());
                    word(a2, 0x592980);
                    word(v1, g.ctx()->hi);
                }
                else word(v0, ball());
                const auto limit = (int32_t(uint32_t(g.ctx()->hi) + scaled) >> 7) + 1;
                word(close ? v0 : v1, limit);
                f[1] = ps2::fromInt(limit);
                f[0] = g.read<float>(ball() + 2044);
                return condition(close ? FPU_C_OLT_S(f[0], f[1]) : FPU_C_OLE_S(f[0], f[1]));
            }
            Result automatic()
            {
                const auto mask = g.reg(s1);
                word(v0, 0x20000);
                word(s0, mask & g.reg(v0));
                if (g.reg(s0))
                {
                    copy(a0, s4);
                    PES6_CALL(0xAEBCD0, 0xA07768);
                    if (g.reg64(v0)) return challenge();
                    PES6_BACK(0xA07230);
                }
                word(v0, ball());
                word(s2, 0);
                f[1] = std::bit_cast<float>(g.read<uint32_t>(ball() + 48) & 0x7FFFFFFFu);
                word(v1, 0x45BC0000);
                f[0] = std::bit_cast<float>(g.reg(v1));
                if (!condition(FPU_C_OLE_S(f[1], f[0])) || highBall(true)) word(s2, 1);

                if (g.reg(s2))
                {
                    word(v0, mask & 0x2000);
                    if (g.reg(v0))
                    {
                        word(at, int64_t(g.reg64(s3)) < 3072);
                        if (g.reg(at))
                        {
                            word(v0, owner());
                            if (g.reg(v0))
                            {
                                copy(a0, s4);
                                PES6_CALL(0xA09950, 0xA07334);
                                word(v1, 1);
                                if (g.reg64(v0) == 1)
                                {
                                    copy(a1, s3);
                                    copy(a0, s4);
                                    PES6_CALL(0xAEBB60, 0xA0734C);
                                    return g.reg64(v0) ? challenge() : pick(255);
                                }
                            }
                            return rangeChoice(0xA07364);
                        }
                    }
                }
                else if (g.reg(s0))
                {
                    copy(a1, s3);
                    copy(a0, s4);
                    PES6_CALL(0xAEBB60, 0xA0739C);
                    return g.reg64(v0) ? challenge() : pick(255);
                }

                if ((mask & 0x4000) && !owner())
                {
                    word(v0, 0);
                    copy(a0, s4);
                    PES6_CALL(0xA09950, 0xA073D0);
                    word(v1, 1);
                    bool testHeight = g.reg64(v0) == 1;
                    if (!testHeight)
                    {
                        word(v1, g.read<uint16_t>(ball() + 132));
                        testHeight = g.reg(v1) == 11 || g.reg(v1) == 15;
                        if (g.reg(v1) == 15) { word(v0, 15); PES6_BACK(0xA073E4); }
                        else if (g.reg(v1) == 11) { word(v0, byte(36)); PES6_BACK(0xA073E8); }
                        else { word(v0, 11); PES6_BACK(0xA074A4); }
                    }
                    if (testHeight && !byte(36))
                    {
                        word(at, uint64_t(int64_t(int32_t(ballDistance()))) <= 1024);
                        if (!g.reg(at) && !highBall(false)) return pick(255);
                    }
                    if (g.reg(s2)) return pick(5);
                }
                if (g.reg(s2) && (mask & 0x1000) && !owner()) return pick(6);
                return lastChoice();
            }

            Result commands()
            {
                if (g.reg64(s2))
                {
                    word(a0, byte(71));
                    const bool enabled = g.reg(a0) < 8 && g.read<uint8_t>(0x591974 + g.reg(a0) * 36);
                    if (enabled) word(v1, 36 * g.reg(a0));
                    if (!enabled || ballDistance() < 640)
                    {
                        word(v1, value(176) & 0x400);
                        word(v0, value(180) | g.reg(v1));
                        copy(a0, s4);
                        g.write(player + 176, g.reg(v0));
                        PES6_CALL(0xA6D390, 0xA076F4);
                        if (!g.reg64(v0))
                        {
                            copy(a0, s4);
                            PES6_CALL(0xA6D2E0, 0xA07710);
                            if (g.reg64(v0)) PES6_BACK(0xA07704);
                            else
                            {
                                copy(a0, s4);
                                word(a1, 1);
                                PES6_CALL(0xA427F0, 0xA07724);
                                g.write(player + 176, g.reg(s0));
                                if (g.reg64(v0)) return pick(5);
                                PES6_BACK(0xA070C0);
                            }
                        }
                        if (g.reg64(v0))
                        {
                            g.write(player + 176, g.reg(s0));
                            return pick(8);
                        }
                    }
                }
                word(v1, value(180));
                word(v0, 0xFFF00);
                word(s1, g.reg(v1) & g.reg(v0));
                if (!g.reg(s1)) return lastChoice();
                word(s3, ballDistance());
                return g.reg64(s2) ? requested() : automatic();
            }

            Result immediate()
            {
                if (g.reg64(s2))
                {
                    word(v1, g.read<int16_t>(player + 20));
                    word(v0, ball());
                    f[0] = 0.f;
                    f[2] = ps2::fromInt(int32_t(g.reg(v1)));
                    f[1] = ps2::mul(f[2], g.read<float>(ball() + 16));
                    if (!condition(FPU_C_OLT_S(f[1], f[0]))) return pick(4);
                    word(v0, value(180) & 0x8000);
                    if (g.reg(v0)) return pick(10);
                }
                copy(a0, s4);
                copy(a1, s2);
                PES6_CALL(0xA41BE0, 0xA0768C);
                word(v0, g.reg(v0) & 255);
                word(v1, 255);
                if (g.reg(v0) != 255) return pick(g.reg(v0));
                word(v0, value(180) & 0x8000);
                if (g.reg(v0))
                {
                    word(v0, owner());
                    if (!g.reg(v0))
                    {
                        word(v0, value(292));
                        word(at, g.reg64(v0) < 0x2400000);
                        if (g.reg(at)) return pick(4);
                    }
                }
                PES6_BACK(0xA0706C);
                return commands();
            }

            Result decide()
            {
                copy(s4, a0);
                copy(s2, a1);
                word(s0, value(176));
                if (g.reg(s0) & 0x100) return pick(255);
                if (!byte(16))
                {
                    word(v1, 5);
                    if (g.read<uint8_t>(0x591F24) == 5) return pick(255);
                }
                word(v1, g.reg(s0) & 0xA00);
                if (g.reg(v1) == 0xA00) word(s2, 0);
                word(v0, value(180) & 0x8000);
                if (g.reg(v0)) return immediate();
                word(v0, byte(36));
                if (g.reg(v0))
                {
                    copy(a0, s4);
                    PES6_CALL(0xA16300, 0xA075AC);
                    if (g.reg64(v0)) return immediate();
                    PES6_BACK(0xA07018);
                }
                word(v0, byte(36));
                if (!g.reg(v0))
                {
                    word(v0, owner());
                    if (!g.reg(v0))
                    {
                        word(a1, side());
                        copy(a0, s4);
                        PES6_CALL(0x98F0C0, 0xA07038);
                        if (!g.reg64(v0))
                        {
                            word(a1, side());
                            copy(a0, s4);
                            PES6_CALL(0x98F0C0, 0xA07608);
                            move(v0, g.reg64(v0) ^ 1);
                            bool retry = false;
                            if (g.reg64(v0) && lateTouch(true))
                            {
                                word(v1, g.read<uint16_t>(ball() + 132));
                                word(v0, 11);
                                retry = g.reg(v1) == 11;
                            }
                            if (!retry) { PES6_BACK(0xA0706C); return commands(); }
                            PES6_BACK(0xA07048);
                        }
                        word(v1, id());
                        word(v0, g.read<uint8_t>(0x591E19));
                        if (g.reg(v1) != g.reg(v0))
                        {
                            word(v0, value(176) & 0x8000);
                            if (g.reg(v0)) return immediate();
                        }
                    }
                }
                return commands();
            }
        };

        // A06F90. Select a pending ball action from live and buffered
        // controls. Code 255 means no choice. A challenge sets class 13.
        Result chooseBallAction(Guest &g)
        {
            BallAction p{{{g, 5}}};
            if (!p.enter()) return Result::Declined;
            return p.decide();
        }

        // The HUD keeps 320-byte marker records and separate 44-byte
        // requests. A change to either text key invalidates a paired label.
        constexpr uint32_t markerBase = 0xCCC200;

        // C83110. Refresh the HUD marker label only when the mode or a lookup key changes. Copy 48
        // bytes and scale both extents by 0.75.
        Result updateMarkerLabel(Guest &g)
        {
            State r{g, 6, 0, 16};
            if (!r.enter()) return Result::Declined;
            r.copy(s1, a0);
            const auto marker = markerBase + 320 * g.reg(s1);
            const auto request = 0xCCCC50 + 44 * g.reg(s1);
            const auto mode = g.read<uint32_t>(request);
            const bool changed = mode != g.read<uint32_t>(marker);
            r.word(s0, marker - markerBase);
            r.word(a3, 44 * g.reg(s1));
            r.word(a2, 11 * g.reg(s1));
            r.word(a1, changed);
            if (mode != 1 && mode != 2)
            {
                r.word(v1, 2);
                r.copy(a0, s1);
                PES6_CALL(0xC83450, 0xC83190);
                return r.finish(0xC83440);
            }
            const bool pair = mode == 2;
            const auto first = g.read<uint32_t>(request + 4);
            r.word(a0, request + (pair ? 8 : 4));
            r.word(s2, marker + 160);
            r.word(v1, g.read<uint32_t>(marker + 160));
            if (pair)
            {
                r.word(a2, request + 4);
                r.word(s5, first);
                r.word(s4, g.read<uint32_t>(request + 8));
                if (first == g.reg(v1))
                {
                    r.word(v1, g.read<uint32_t>(marker + 164));
                    if (!changed && g.reg(s4) == g.reg(v1)) return r.finish(0xC83440);
                }
            }
            else
            {
                r.word(s4, first);
                if (!changed && first == g.reg(v1)) return r.finish(0xC83440);
            }

            // Both lookups return an ID and write a pointer plus two extents.
            const auto text = g.sp() + (pair ? 116 : 112);
            const auto height = text + 8;
            r.word(v1, markerBase);
            r.word(v0, mode);
            r.word(s3, marker);
            r.copy(a0, s4);
            g.write(marker, mode);
            if (pair)
            {
                r.copy(a1, s5);
                r.word(a2, text);
                r.word(a3, 0);
                r.word(t0, height + 2);
                r.word(t1, height);
                PES6_CALL(0x20D0E0, 0xC8321C);
            }
            else
            {
                r.word(a1, text);
                r.word(a2, 0);
                r.word(a3, height + 2);
                r.word(t0, height);
                PES6_CALL(0x20C9E0, 0xC83354);
            }
            g.write(marker + 160, first);
            r.copy(s2, v0);
            r.word(a0, marker + 168);
            r.word(a1, g.read<uint32_t>(text));
            r.word(a2, 48);
            if (pair)
            {
                r.word(v0, marker + 164);
                g.write(marker + 164, g.reg(s4));
            }
            PES6_CALL(0x1C4730, pair ? 0xC83244 : 0xC8336C);
            auto *f = g.ctx()->f;
            r.word(v1, 0x3F400000);
            f[1] = .75f;
            for (int i = 0; i < 2; ++i)
            {
                f[0] = ps2::mul(f[1], ps2::fromInt(g.read<uint16_t>(height + 2 - 2 * i)));
                g.write(marker + 244 + 4 * i, f[0]);
            }
            r.word(v0, marker + 248);
            r.copy(a0, s1);
            PES6_CALL(0xC85950, pair ? 0xC832E4 : 0xC8340C);
            r.word(v1, marker + 232);
            g.write(marker + 232, g.reg(s2));
            return r.finish(0xC83440);
        }

        // C85950. Start above the marker, centred on X. Shift the rectangle
        // inside the viewport with per-marker margins on the clipped edges.
        Result layoutMarkerLabel(Guest &g)
        {
            State r{g, 3, 32, 0, 7};
            if (!r.enter()) return Result::Declined;
            auto *f = g.ctx()->f;
            const auto offset = g.reg(a0) * 320;
            const auto marker = markerBase + offset;
            r.word(a2, offset);
            r.word(a1, marker);
            r.word(a0, marker + 248);
            r.word(s2, marker + 160);
            r.word(s1, g.read<uint8_t>(marker + 308));
            r.word(s0, g.read<uint8_t>(marker + 309));
            const auto width = g.read<int16_t>(0x3F7794);
            r.word(v1, width);
            r.word(v0, -width);
            f[25] = g.read<float>(marker + 244);
            f[20] = g.read<float>(marker + 20);
            f[2] = 2.f;
            f[23] = g.fdiv(FPU_NEG_S(f[25]), f[2]);
            f[3] = g.fdiv(ps2::fromInt(-width), f[2]);
            f[1] = g.fdiv(f[25], f[2]);
            f[0] = g.read<float>(marker + 16);
            f[24] = g.read<float>(marker + 248);
            f[5] = ps2::sub(f[0], f[1]);
            f[4] = ps2::add(f[0], f[1]);
            f[21] = ps2::sub(f[20], f[24]);
            f[22] = FPU_NEG_S(f[24]);
            const auto inset = [&](float bound, float step, float count, bool lower) {
                g.ctx()->f_acc = ps2::add(0.f, bound);
                const auto margin = ps2::mul(step, count);
                return lower ? ps2::add(g.ctx()->f_acc, margin) : ps2::sub(g.ctx()->f_acc, margin);
            };
            const bool left = r.condition(FPU_C_OLT_S(f[5], f[3]));
            if (!left)
            {
                f[0] = ps2::fromInt(width);
                f[3] = g.fdiv(f[0], f[2]);
            }
            if (left || !r.condition(FPU_C_OLE_S(f[4], f[3])))
            {
                r.word(v0, 0x41600000);
                f[2] = 14.f;
                f[1] = ps2::fromInt(g.reg(s0));
                f[0] = ps2::sub(inset(f[3], f[2], f[1], left), left ? f[5] : f[4]);
                f[23] = ps2::add(f[23], f[0]);
            }
            PES6_CALL(0x1E5410, 0xC85AEC);
            f[1] = FPU_NEG_S(f[0]);
            r.word(v0, 0x40000000);
            f[0] = g.fdiv(f[1], 2.f);
            if (r.condition(FPU_C_OLT_S(f[21], f[0])))
            {
                r.word(v0, 0x41700000);
                f[20] = 15.f;
                f[0] = std::bit_cast<float>(g.reg(s1));
                f[26] = ps2::fromInt(g.reg(s1));
                PES6_CALL(0x1E5410, 0xC85B50);
                r.word(v1, 0x40000000);
                f[1] = g.fdiv(FPU_NEG_S(f[0]), 2.f);
                f[0] = ps2::sub(inset(f[1], f[20], f[26], true), f[21]);
                f[22] = ps2::add(f[22], f[0]);
            }
            else
            {
                r.word(v0, 0xC1800000);
                f[26] = -16.f;
                f[0] = std::bit_cast<float>(g.reg(s0));
                f[21] = ps2::fromInt(g.reg(s0));
                PES6_CALL(0x1E5410, 0xC85BB8);
                r.word(v1, 0x40000000);
                f[1] = g.fdiv(f[0], 2.f);
                f[0] = inset(f[1], f[26], f[21], false);
                if (!r.condition(FPU_C_OLT_S(f[20], f[0])))
                {
                    r.word(v0, 0x41700000);
                    f[26] = 15.f;
                    f[0] = std::bit_cast<float>(g.reg(s1));
                    f[21] = ps2::fromInt(g.reg(s1));
                    PES6_CALL(0x1E5410, 0xC85C20);
                    r.word(v1, 0x40000000);
                    f[1] = g.fdiv(f[0], 2.f);
                    f[0] = ps2::sub(inset(f[1], f[26], f[21], false), f[20]);
                    f[22] = ps2::add(f[22], f[0]);
                }
            }
            g.write(marker + 216, f[23]);
            g.write(marker + 220, f[22]);
            g.write(marker + 224, f[25]);
            g.write(marker + 228, f[24]);
            return r.finish(0xC85C8C);
        }

        // 2871C0. Write the live ball XYZ coordinates or use the replay position snapshot.
        Result ballRenderPosition(Guest &g)
        {
            State r{g, 1};
            if (!r.enter()) return Result::Declined;
            r.copy(s0, a0);
            PES6_CALL(0x270570, 0x2871CC);
            if (g.reg64(v0))
            {
                r.copy(a0, s0);
                PES6_CALL(0x9B4010, 0x287208);
                PES6_BACK(0x287200);
            }
            else
            {
                for (int axis = 0; axis < 12; axis += 4)
                {
                    r.word(v1, g.read<uint32_t>(g.reg(gp) - 32252));
                    g.ctx()->f[0] = g.read<float>(g.reg(v1) + 16 + axis);
                    g.write(g.reg(s0) + axis, g.ctx()->f[0]);
                }
            }
            return r.finish(0x28721C);
        }

        // A2C060 after the timing draw. s0 becomes the predicted longitudinal
        // ball coordinate, s2 the closest rival, s3 the approach direction.
        struct ChaseDecision : Contest
        {
            Result answer(uint32_t yes) { return Contest::answer(yes, 0xA2D760); }
            Result challenge()
            {
                word(v1, 4);
                g.write<uint8_t>(player + 22, 15);
                g.write<uint16_t>(player + 24, 4);
                return answer(1);
            }
            uint32_t difficulty() { return g.read<uint8_t>(0x591BBC); }
            uint32_t sign() { return g.read<int16_t>(player + 20); }
            uint32_t infoBase() { return 0x592980 + team() * 26880; }
            uint32_t stat(uint32_t field) { return g.read<uint8_t>(infoBase() + 840 * squadSlot() + field); }
            bool below(int reg, int limit)
            {
                word(at, int64_t(g.reg64(reg)) < limit);
                return g.reg(at);
            }
            bool nearBall(unsigned limit)
            {
                word(v0, ballDistance());
                word(at, g.reg64(v0) < limit);
                return g.reg(at);
            }
            bool closeAngle(uint32_t from, uint32_t to, int limit, uint32_t site, uint32_t fn = 0x9B30B0)
            {
                word(a0, from);
                word(a1, to);
                if (!g.call(fn, site)) return false;
                word(v0, g.reg(v0) & 65535);
                below(v0, limit);
                return true;
            }
            bool ballAngle(uint32_t from, int limit, uint32_t site)
            {
                word(v0, ball());
                return closeAngle(from, g.read<uint16_t>(ball() + 88), limit, site);
            }
            void lateral(int reg)
            {
                truncate(reg, 0, g.read<float>(ball() + 24));
                if (int32_t(g.reg(reg)) <= 0) word(reg, 0u - g.reg(reg));
            }
            bool inZone(int reg, uint32_t bound, bool strict = false)
            {
                f[1] = ps2::fromInt(int32_t(g.reg(reg)));
                word(v0, bound);
                f[0] = std::bit_cast<float>(bound);
                return condition(strict ? FPU_C_OLT_S(f[1], f[0]) : FPU_C_OLE_S(f[1], f[0]));
            }
            bool goalMouth()
            {
                if (!inZone(s0, 0xC6206400, true)) return false;
                word(v0, ball());
                lateral(v0);
                return inZone(v0, 0x45914000, true);
            }
            Result fallbackAction()
            {
                word(a1, 105 * team());
                word(a0, 0x592980);
                word(v1, infoBase());
                word(v0, (stat(137) >> 3) & 3);
                if (!g.reg(v0))
                {
                    copy(a0, s4);
                    PES6_CALL(0x992380, 0xA2D704);
                    if (g.reg64(v0)) return challenge();
                    PES6_BACK(0xA2D014);
                }
                word(v1, g.read<uint16_t>(info() + 48));
                if (g.reg(v1) == 719 || g.reg(v1) == 718) return answer(0);
                word(v0, 718);
                copy(a0, s4);
                PES6_CALL(0xAF6840, 0xA2D72C);
                return answer(g.reg(v0) & 255);
            }

            // Two levels share the final alignment test. The less aggressive
            // level also accepts a match against the owner's assigned player.
            Result alignment(bool medium)
            {
                if (!medium)
                {
                    word(v0, ball());
                    if (!closeAngle(g.reg(s3), g.read<uint16_t>(ball() + 92), 81, 0xA2D5F8))
                        return Result::Resumed;
                    if (g.reg(at)) return answer(0);
                }
                word(v1, ball());
                lateral(v0);
                if (!inZone(v0, 0x45A14000) || !inZone(s0, medium ? 0xC6006400 : 0xC5E0C800))
                {
                    if (!closeAngle(g.read<uint16_t>(g.reg(v1) + 88), g.reg(s3), 49,
                                    medium ? 0xA2D120 : 0xA2D6E4)) return Result::Resumed;
                    if (g.reg(at)) return answer(0);
                    PES6_BACK(medium ? 0xA2CD60 : 0xA2D678);
                }
                if (medium)
                {
                    word(v0, ballDistance());
                    word(v0, g.reg64(v0) < 512);
                }
                if (medium ? g.reg(v0) != 0 : nearBall(512))
                {
                    if (!ballAngle(moveDir(), 17, medium ? 0xA2D144 : 0xA2D690)) return Result::Resumed;
                    if (g.reg(at))
                    {
                        if (!ballAngle(ballBearing(), 81, medium ? 0xA2D164 : 0xA2D6B0)) return Result::Resumed;
                        if (g.reg(at)) return challenge();
                    }
                    if (medium) { PES6_BACK(0xA2CD70); }
                }
                if (medium)
                {
                    if (nearBall(384)) return challenge();
                    word(v0, 0x590000);
                    word(s0, owner());
                    word(a0, id());
                    PES6_CALL(0xAFBA70, 0xA2D19C);
                    word(v0, g.reg(v0) & 255);
                    if (g.reg(s0) == g.reg(v0))
                    {
                        word(v0, 15);
                        PES6_BACK(0xA2CD84);
                        return challenge();
                    }
                }
                PES6_BACK(0xA2CFC0);
                return fallbackAction();
            }
            Result mediumPressure()
            {
                const auto table = 360 * team();
                word(v1, g.read<uint8_t>(0x5A216F + table));
                word(a1, g.read<uint8_t>(0x5A2183 + table));
                word(v0, g.reg(v1) + 33);
                word(a0, g.reg(v0) & 255);
                PES6_CALL(0x290B80, 0xA2CB70);
                word(a1, g.reg(v0) & 255);
                word(a0, 0);
                // The byte draw is divided by fourteen, then scaled by 160.
                word(v0, (g.reg(a1) / 14) * 160);
                f[2] = ps2::fromInt(g.reg(v0));
                f[1] = ps2::add(4224.f, f[2]);
                condition(false);
                truncate(v1, 0, f[1]);
                product(g.reg(v1), g.reg(v1));
                word(s1, g.ctx()->lo);
                word(s2, 0);
                if (goalMouth()) return challenge();
                const auto opposing = [&] {
                    word(v1, side() ^ 1);
                    word(v0, g.read<uint8_t>(g.read<uint32_t>(g.reg(gp) - 31080) + g.reg(v1)));
                    return g.reg(v0) != 0;
                };
                if (opposing())
                {
                    word(a0, id());
                    PES6_CALL(0x98ED30, 0xA2D0E8);
                    word(v1, g.reg(v0) & 255);
                    word(v0, 5);
                    if (g.reg(v1) == 5)
                    {
                        word(s2, 1);
                        PES6_BACK(0xA2CCF0);
                        return challenge();
                    }
                    PES6_BACK(0xA2CC8C);
                }
                if (!opposing())
                {
                    word(v1, sign());
                    word(v0, 0u - sign());
                    word(a0, ball());
                    word(a2, 0);
                    f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                    truncate(a1, 0, ps2::mul(std::bit_cast<float>(0x46526400u), f[1]));
                    PES6_CALL(0x9B3350, 0xA2CCD8);
                    word(at, g.reg64(v0) < g.reg64(s1));
                    if (g.reg(at)) return challenge();
                }
                return alignment(true);
            }

            bool blocking() { return actionClass() == 15 || actionClass() == 67; }
            uint32_t rivalClass() { return g.read<uint8_t>(g.reg(s2) + 22); }
            uint32_t rivalBearing() { return g.read<uint16_t>(g.reg(s2) + 296 + 2 * id()); }
            Result deepDefence()
            {
                word(v0, g.read<uint8_t>(0xCB5308));
                const bool marked = g.reg(v0);
                word(v0, ball());
                lateral(s0);
                word(v1, sign());
                word(v0, 0u - sign());
                copy(a0, s4);
                f[0] = std::bit_cast<float>(0x46526400u);
                f[1] = ps2::fromInt(int32_t(g.reg(v0)));
                f[12] = ps2::mul(f[0], f[1]);
                f[13] = 0;
                PES6_CALL(0x9B3480, marked ? 0xA2D31C : 0xA2D3D8);
                word(v1, int32_t(g.reg(s0)) / 4 + 6144);
                copy(a1, v0);
                word(v0, 0xACE0000);
                copy(a0, s4);
                word(a2, g.reg(v1) & 65535);
                word(t0, 2);
                word(a3, 0xACE8370);
                PES6_CALL(0x990590, marked ? 0xA2D34C : 0xA2D408);
                word(v0, g.reg(v0) & 255);
                const bool covered = below(v0, 2);
                if (marked)
                {
                    if (covered)
                    {
                        word(v0, ball());
                        if (!closeAngle(g.read<uint16_t>(ball() + 88), heading(), 65, 0xA2D36C))
                            return Result::Resumed;
                        if (g.reg(at)) return answer(0);
                    }
                }
                else
                {
                    if (covered)
                    {
                        word(v0, g.reg(s2) + 2 * id());
                        if (!closeAngle(rivalBearing(), moveDir(), 16385, 0xA2D430, 0x9B3070))
                            return Result::Resumed;
                    }
                    const bool facing = covered && g.reg(at);
                    if (!facing)
                    {
                        word(a0, 576 * slot(owner()));
                        word(s2, game::kMatchPlayers + g.reg(a0));
                    }
                    word(v1, ball());
                    lateral(v0);
                    if (!inZone(v0, 0x45428000))
                    {
                        if (!closeAngle(g.read<uint16_t>(ball() + 88), heading(), 65,
                                        facing ? 0xA2D560 : 0xA2D4E0)) return Result::Resumed;
                        if (g.reg(at))
                        {
                            if (facing) return answer(0);
                            word(v1, g.reg(s2) + 2 * id());
                            if (!ballAngle(rivalBearing(), 65, 0xA2D50C)) return Result::Resumed;
                            if (!g.reg(at)) return answer(0);
                        }
                    }
                }
                if (!nearBall(513)) return answer(0);
                if (blocking() || rivalClass() != 2) return challenge();
                word(v1, 2);
                return answer(0);
            }
            Result highPressure()
            {
                word(v1, actionClass());
                if (actionClass() == 15 && nearBall(512))
                {
                    if (!ballAngle(moveDir(), 49, 0xA2CDC0)) return Result::Resumed;
                    if (g.reg(at)) return answer(1);
                }
                word(a0, actionClass());
                if (actionClass() == 22 && byte(74) == 2) return challenge();
                word(v1, g.reg(s5) & 65535);
                if (below(v1, 65)) return answer(0);
                if (below(v1, 97))
                {
                    word(v0, value(284));
                    word(at, g.reg64(v0) <= 0x2400000);
                    if (!g.reg(at)) return answer(0);
                }
                word(v0, ballDistance());
                word(a1, g.reg64(v0) < 512);
                if (!g.reg(a1)) word(a1, owner());
                if (g.reg(a1))
                {
                    word(t1, 105 * team());
                    word(a1, ball());
                    const auto scaled = -96 * (148 + int((stat(140) >> 2) & 63));
                    word(t0, scaled);
                    product(int32_t(0xB30F6353), scaled);
                    word(a3, 1);
                    word(a2, (int32_t(uint32_t(g.ctx()->hi) + scaled) >> 7) + 1);
                    f[0] = g.read<float>(ball() + 2044);
                    f[1] = ps2::fromInt(int32_t(g.reg(a2)));
                    if (condition(FPU_C_OLT_S(f[0], f[1]))) return challenge();
                }
                if (below(v1, 113))
                {
                    word(at, g.reg64(v0) < 1025);
                    if (!g.reg(at)) return answer(0);
                }
                if (owner() && (blocking() || rivalClass() != 2))
                {
                    if (!below(s6, 9))
                    {
                        word(v0, value(344 + 4 * g.read<uint8_t>(g.reg(s2))));
                        word(at, g.reg64(v0) < 0x40000);
                        if (g.reg(at))
                        {
                            word(v0, value(284));
                            word(at, g.reg64(v0) <= 0x1900000);
                            if (!g.reg(at)) return challenge();
                            word(v0, g.reg(s2) + 2 * id());
                            if (!closeAngle(g.read<uint16_t>(g.reg(s2) + 38), rivalBearing(), 64, 0xA2D220))
                                return Result::Resumed;
                            if (g.reg(at))
                            {
                                word(v0, 15);
                                PES6_BACK(0xA2D200);
                                return challenge();
                            }
                        }
                    }
                    PES6_BACK(0xA2CF80);
                }
                if (!below(s0, -4095) && (blocking() || rivalClass() != 2) &&
                    nearBall(1024) && below(s1, 50) && !below(s6, 49)) return challenge();
                word(v0, 0x590000);
                word(s1, owner());
                word(a0, id());
                PES6_CALL(0xAFBA70, 0xA2D288);
                word(v0, g.reg(v0) & 255);
                if (g.reg(s1) == g.reg(v0)) return challenge();
                if (inZone(s0, 0xC5E0C800, true) && g.reg(s1)) return deepDefence();
                return alignment(false);
            }
            Result pressure()
            {
                word(a0, sign());
                word(a1, difficulty());
                word(v1, ball());
                word(v0, 5);
                f[1] = ps2::fromInt(int32_t(g.reg(a0)));
                truncate(s0, 0, ps2::mul(f[1], g.read<float>(g.reg(v1) + 1148)));
                auto level = difficulty();
                if (level >= 4) level = 3;
                else if (level == 3)
                {
                    word(v0, 4);
                    word(a0, 3);
                    if (below(s1, 41))
                    {
                        copy(a0, s4);
                        PES6_CALL(0x98F620, 0xA2D0D0);
                        if (g.reg64(v0)) { PES6_BACK(0xA2C9BC); }
                        else
                        {
                            level = 2;
                            word(a1, level);
                            PES6_BACK(0xA2C9C8);
                        }
                    }
                }
                else if (level && int64_t(g.reg64(s1)) >= 70) ++level;
                if (controlState() == 2)
                {
                    word(at, level < 2);
                    if (g.reg(at)) level = 2;
                }
                word(a1, 576 * slot(rival()));
                word(a0, game::kMatchPlayers);
                word(s2, g.reg(a0) + g.reg(a1));
                word(v1, level);
                if (level == 3) return highPressure();
                if (level == 2) return mediumPressure();
                if (!level) return answer(0);
                if (goalMouth()) return challenge();
                if (!inZone(s0, 0xC5D26400))
                {
                    word(v0, ball());
                    if (!closeAngle(g.read<uint16_t>(ball() + 92), heading(), 57, 0xA2CB18))
                        return Result::Resumed;
                    if (g.reg(at)) return answer(0);
                }
                return fallbackAction();
            }
            Result decide()
            {
                word(at, int64_t(g.reg64(v0)) < int64_t(g.reg64(s7)));
                if (g.reg(at)) word(s0, 1);
                else
                {
                    bool compare = true;
                    word(v0, controlState());
                    if (g.reg(v0))
                    {
                        word(v0, (g.reg(s2) & 255) < 2);
                        compare = !g.reg(v0);
                        if (compare) word(v1, side());
                        PES6_BACK(compare ? 0xA2C84C : 0xA2C89C);
                    }
                    if (compare)
                    {
                        word(v1, 2 * side());
                        word(v0, g.read<uint16_t>(0x591F00 + g.reg(v1)) < 128);
                        if (!g.reg(v0))
                        {
                            word(v0, sign());
                            f[2] = ps2::fromInt(int32_t(g.reg(v0)));
                            f[1] = ps2::mul(f[2], g.read<float>(g.reg(s5) + 224));
                            f[0] = ps2::mul(f[2], g.read<float>(player + 224));
                            if (condition(FPU_C_OLT_S(f[1], f[0]))) word(s0, 1);
                        }
                    }
                }
                if (g.reg64(s0))
                {
                    word(v0, 1);
                    g.write<uint8_t>(player + 72, 1);
                    PES6_BACK(0xA2C8A4);
                }
                copy(a0, fp);
                copy(a1, s3);
                PES6_CALL(0x9B30B0, 0xA2C8A8);
                word(s5, g.reg(v0) & 65535);
                word(v0, difficulty());
                if (below(v0, 3) && g.read<uint32_t>(ball() + 80) && !nearBall(513) && below(s5, 113))
                    return answer(0);
                word(v1, sign());
                word(v0, 0xC5800000);
                f[0] = -4096.f;
                f[2] = ps2::fromInt(int32_t(g.reg(v1)));
                f[1] = ps2::mul(f[2], g.read<float>(player + 224));
                if (!condition(FPU_C_OLE_S(f[1], f[0])))
                {
                    copy(a0, s4);
                    PES6_CALL(0xA17170, 0xA2D0A8);
                    if (g.reg64(v0)) return challenge();
                    PES6_BACK(0xA2C92C);
                }
                return pressure();
            }
        };

        // A02250. Several policies take the same set of terminal codes.
        // Which code is queued, committed or mapped to class 5 depends on
        // the request, not just on the chosen action.
        struct ActionPolicy : Contest
        {
            Result answer(bool yes) { return Contest::answer(yes, 0xA06F84); }
            Result setClass(unsigned kind)
            {
                g.write<uint8_t>(player + 22, kind);
                g.write<uint16_t>(player + 24, 0);
                return answer(true);
            }
            bool terminal(unsigned code)
            {
                switch (code)
                {
                case 12: case 42: case 30: case 31: case 66: case 41:
                case 33: case 32: case 34: case 68: case 13: return true;
                default: return false;
                }
            }
            bool movement(unsigned code) { return code >= 4 && code <= 10 && code != 7; }
            bool actor(uint32_t fn, uint32_t pc)
            {
                copy(a0, s0);
                return g.call(fn, pc);
            }
            Result request(unsigned code, uint32_t site, bool success)
            {
                word(v0, code);
                g.write<uint16_t>(player + 26, code);
                if (!actor(0xA020E0, site)) return Result::Resumed;
                return answer(success);
            }
            Result selected(uint32_t label)
            {
                const auto code = g.reg(v0) & 255;
                word(v1, code);
                const bool remap = (code >= 36 && code <= 38) || code == 40;
                if (terminal(code) || code == 39) return answer(true);
                if (remap)
                {
                    word(v1, 5);
                    return setClass(5);
                }
                if (label == 0xA03710) return answer(false);
                if (movement(code) || code == 15) return setClass(code);
                word(v1, 3);
                word(v0, g.read<uint32_t>(0x591E7C));
                if (!g.reg64(v0)) return answer(false);
                if (code == 3) return setClass(1);
                word(v1, id());
                word(v0, owner());
                if (id() != owner()) return setClass(1);
                word(a1, 1);
                if (!actor(0xA9D880, 0xA05614)) return Result::Resumed;
                PES6_BACK(0xA0339C);
                return answer(true);
            }
            Result openPlay(bool pending)
            {
                if (!pending)
                {
                    const auto code = g.reg(v0) & 255;
                    word(v0, code);
                    word(v1, code);
                    if (code >= 36 && code <= 39) return request(code, 0xA0246C, true);
                    if (terminal(code)) return answer(true);
                    if (movement(code) || code == 15) return setClass(code);
                    word(v1, 3);
                    if (code == 3)
                    {
                        word(v0, byte(98));
                        if (!g.reg(v0))
                        {
                            word(v1, id());
                            word(v0, g.read<uint8_t>(0x591E18));
                            const bool first = g.reg(v1) == g.reg(v0);
                            if (!first)
                            {
                                word(v0, g.read<uint32_t>(0x591E7C));
                                if (g.reg64(v0))
                                {
                                    word(v0, owner());
                                    if (g.reg(v1) != g.reg(v0)) return setClass(1);
                                }
                            }
                            if (first || g.reg64(v0))
                            {
                                word(a1, 1);
                                if (!actor(0xA9D880, first ? 0xA04F10 : 0xA04F20)) return Result::Resumed;
                                return answer(true);
                            }
                        }
                    }
                }
                if (!actor(0x997D60, 0xA02488)) return Result::Resumed;
                if (g.reg64(v0)) return g.continueInOriginal(0xA02490);
                word(v1, 7);
                return setClass(7);
            }
            bool changeClip(uint32_t site)
            {
                word(a1, 554);
                word(a2, 0);
                if (!g.call(0x209540, site)) return false;
                word(a0, info());
                word(a1, 8);
                if (!g.call(0x207390, site + 12)) return false;
                word(v0, moveDir());
                g.write<uint16_t>(player + 38, moveDir());
                word(a1, heading());
                return actor(0xA97CD0, site + 32);
            }
            Result onMove(bool pending)
            {
                if (pending && g.reg64(v0)) return answer(true);
                const auto code = pending ? 255u : g.reg(v0) & 255;
                word(v1, code);
                word(v0, code);
                word(a0, code);
                if (terminal(code)) return answer(true);
                if (code >= 36 && code <= 40)
                {
                    word(v1, 5);
                    return setClass(5);
                }
                if (movement(code))
                {
                    word(a0, g.read<uint16_t>(info() + 48));
                    if (g.reg(a0) == 46) return request(code, 0xA052C4, false);
                    return setClass(code);
                }
                word(a0, 4);
                word(v1, code == 3 ? 3 : 15);
                bool receive = code == 3;
                if (code == 15)
                {
                    word(v0, value(176) & 0x800);
                    if (g.reg(v0))
                    {
                        move(v0, ballDistanceSquared());
                        word(at, g.reg64(v0) <= 0x64000);
                        receive = !g.reg(at);
                    }
                }
                if (receive)
                {
                    word(v0, g.read<uint32_t>(0x591E7C));
                    if (g.reg64(v0))
                    {
                        if (!actor(0x9F9150, 0xA02C14)) return Result::Resumed;
                        if (g.reg64(v0)) return answer(true);
                        const auto scaled = int32_t(value(84) << 3);
                        product(0x66666667, scaled);
                        word(v1, scaled < 0);
                        word(a0, speed());
                        word(v0, int32_t(speed()) < scaled / 10);
                        if (!g.reg(v0))
                        {
                            word(a0, info());
                            word(v1, g.read<uint16_t>(info() + 48));
                            if (g.reg(v1) == 46)
                            {
                                word(v0, 46);
                                if (!changeClip(0xA05290)) return Result::Resumed;
                                word(v1, 25);
                                PES6_BACK(0xA02C8C);
                            }
                            word(v1, 25);
                            return setClass(25);
                        }
                    }
                }
                if (!actor(0xA42990, 0xA02CE0) || !actor(0xA42380, 0xA02CE8)) return Result::Resumed;
                if (!g.reg64(v0)) return g.continueInOriginal(0xA02CF0);
                word(a0, info());
                word(v0, 46);
                word(v1, g.read<uint16_t>(info() + 48));
                if (g.reg(v1) == 46)
                {
                    if (!changeClip(0xA052D4)) return Result::Resumed;
                    PES6_BACK(0xA02D0C);
                }
                return answer(true);
            }
        };

        // B13270. Select the arrival bearing at the predicted sample. The
        // unadjusted bearing (+670) is retained for the clip search.
        Result prepareTrapHeading(Guest &g)
        {
            Contest p{{g, 9, 48, 592, 3, 32}, g.reg(s2)};
            const auto frame = g.sp();
            const auto reject = [&] { return p.answer(0, 0xB17424); };
            const auto ballAngle = [&] { return g.read<uint16_t>(p.ball() + 88); };
            const auto opposite = [&] { return ballAngle() + 32768; };
            const auto compare = [&](uint32_t x, uint32_t y, uint32_t site) {
                p.word(a0, x);
                p.word(a1, y);
                return g.call(0x9B30B0, site);
            };
            switch (g.reg64(v0))
            {
            case 1:
                p.word(v1, p.angle(24));
                if (g.reg(v1) == 33)
                {
                    p.word(v1, 10 - g.read<uint8_t>(0x5926E0));
                    if (g.read<uint32_t>(frame + 768) != g.reg(v1) && p.byte(81)) return reject();
                }
                break;
            case 37: case 36: case 40: case 38: case 39: case 9:
            case 8: case 65: case 10: case 4: case 6: case 5:
                p.copy(v1, v0);
                g.write(frame + 720, 1u);
                break;
            case 27:
                p.word(v1, 27);
                if (p.byte(81))
                {
                    p.word(v0, p.ball());
                    if (!compare(p.heading(), ballAngle(), 0xB136B0)) return Result::Resumed;
                    p.word(at, (g.reg(v0) & 65535) < 49);
                    if (g.reg(at)) return reject();
                }
                break;
            default: p.word(v1, 27); break;
            }
            p.word(s3, 4 * g.reg(s0));
            p.word(v0, p.ball() + g.reg(s3));
            p.f[12] = g.read<float>(g.reg(v0) + 1148);
            p.f[13] = g.read<float>(g.reg(v0) + 2940);
            p.copy(a0, s2);
            PES6_CALL(0x9B3480, 0xB1372C);
            p.word(v1, p.ball());
            g.write<uint16_t>(frame + 704, g.reg(v0));
            p.word(v0, g.reg(v0) & 65535);
            g.write<uint16_t>(frame + 670, g.reg(v0));
            if (!compare(g.reg(v0), ballAngle(), 0xB13748)) return Result::Resumed;
            if ((g.reg(v0) & 65535) >= 112)
            {
                p.word(v0, p.ball());
                p.copy(a0, s6);
                p.word(a1, ballAngle());
                PES6_CALL(0x9B30B0, 0xB13768);
                if ((g.reg(v0) & 65535) >= 112) g.write<uint16_t>(frame + 704, opposite());
            }
            p.word(v0, opposite());
            p.copy(a0, s6);
            p.word(a1, g.reg(v0) & 65535);
            PES6_CALL(0x9B30B0, 0xB137A8);
            p.word(v0, g.reg(v0) & 65535);
            p.word(at, g.reg(v0) < 17);
            if (g.reg(at))
            {
                p.copy(a0, s6);
                p.word(a1, p.heading());
                PES6_CALL(0x9B30B0, 0xB137C4);
                p.word(v0, g.reg(v0) & 65535);
                p.word(at, g.reg(v0) < 17);
                if (g.reg(at)) p.word(v0, p.heading());
                else
                {
                    p.word(v0, opposite());
                    p.copy(a0, s6);
                    p.word(a1, g.reg(v0) & 65535);
                    p.word(a2, 2048);
                    PES6_CALL(0x9B32D0, 0xB137FC);
                }
                g.write<uint16_t>(frame + 704, g.reg(v0));
            }
            p.copy(a0, s2);
            PES6_CALL(0xA07850, 0xB13808);
            return g.continueInOriginal(0xB13810);
        }

        // B04740. Fit clip 802 to a lateral approach. Estimate the contact
        // point once, then refine the turn if the player is already running.
        struct LateralContact : Contest
        {
            Result answer(bool yes) { return Contest::answer(yes, 0xB04BFC); }
            bool angleToContact(uint32_t from, uint32_t site)
            {
                word(a0, from);
                copy(a1, s3);
                return g.call(0x9B30B0, site);
            }
            bool project(uint32_t site)
            {
                word(t0, g.reg(s5) & 255);
                copy(a0, s4);
                word(a1, 802);
                word(a2, 0);
                copy(a3, s2);
                if (!g.call(0x9B36C0, site)) return false;
                word(v1, ball());
                word(v0, ball() + g.reg(s0));
                f[12] = g.read<float>(0x591E6C);
                f[13] = g.read<float>(0x591E74);
                f[14] = g.read<float>(g.reg(v0) + 1148);
                f[15] = g.read<float>(g.reg(v0) + 2940);
                if (!g.call(0x9B34C0, site + 36)) return false;
                word(s3, g.reg(v0) & 65535);
                return true;
            }
            Result fit()
            {
                word(v1, ball());
                word(v0, ball() + g.reg(s0));
                f[1] = g.read<float>(g.reg(v0) + 2940);
                f[3] = g.read<float>(g.reg(v0) + 1148);
                f[0] = ps2::sub(g.read<float>(0x591E74), f[1]);
                f[2] = ps2::sub(g.read<float>(0x591E6C), f[3]);
                g.ctx()->f_acc = ps2::mul(f[0], f[0]);
                f[12] = ps2::add(g.ctx()->f_acc, ps2::mul(f[2], f[2]));
                PES6_CALL(0x1CD9E0, 0xB04B20);
                word(v0, 0x590000);
                word(v1, g.reg(s1) + 1);
                f[2] = ps2::fromInt(ps2::truncToInt(f[0]));
                f[1] = ps2::mul(g.read<float>(0x591BEC), f[2]);
                truncate(s0, 0, g.fdiv(f[1], ps2::fromInt(int32_t(g.reg(v1)))));
                word(at, int32_t(g.reg(s0)) < 6401);
                if (!g.reg(at)) return answer(false);
                word(a0, info());
                word(a1, 802);
                word(a2, 2);
                PES6_CALL(0x209A00, 0xB04B74);
                word(a0, info());
                word(a1, 3);
                PES6_CALL(0x207390, 0xB04B80);
                copy(a1, s1);
                copy(a0, s4);
                g.write<uint16_t>(player + 38, g.reg(s2));
                PES6_CALL(0xAB3C60, 0xB04B90);
                copy(a0, s4);
                g.write(info() + 40, f[0]);
                word(v0, info());
                g.write<uint8_t>(info() + 45, g.reg(s5));
                g.write<uint16_t>(player + 40, g.reg(s3));
                g.write(player + 28, g.reg(s0));
                g.write<uint8_t>(player + 102, 0);
                g.write<uint8_t>(player + 81, 0);
                PES6_CALL(0xA9D570, 0xB04BB8);
                word(v1, 48);
                g.write<uint8_t>(player + 22, 14);
                g.write<uint16_t>(player + 24, 48);
                return answer(true);
            }
            Result choose()
            {
                word(a1, heading());
                copy(a0, s4);
                word(s3, ballBearing());
                copy(a2, s1);
                PES6_CALL(0xAB3DC0, 0xB04924);
                word(s2, g.reg(v0) & 65535);
                word(s5, ballDistance());
                if (!angleToContact(heading(), 0xB04938)) return Result::Resumed;
                word(a0, g.reg(v0) & 65535);
                word(v1, g.reg(a0) < 32);
                if (g.reg(v1)) return answer(false);
                if (int32_t(g.reg(s5)) >= 32)
                {
                    word(at, g.reg(a0) < 56);
                    if (g.reg(at))
                    {
                        word(at, int32_t(g.reg(s5)) < 96);
                        if (!g.reg(at)) return answer(false);
                    }
                }
                word(t1, heading());
                word(v1, (g.reg(s3) - heading()) & 65535);
                word(v0, 8001);
                word(s5, g.reg(v1) < 8001);
                if (!project(0xB049AC)) return Result::Resumed;
                word(v0, speed());
                word(at, int32_t(speed()) < 1025);
                if (!g.reg(at))
                {
                    if (!angleToContact(heading(), 0xB049F0)) return Result::Resumed;
                    if ((g.reg(v0) & 65535) >= 48) return answer(false);
                    word(v0, 1);
                }
                if (!angleToContact(g.reg(s2), 0xB04A14)) return Result::Resumed;
                if ((g.reg(v0) & 65535) >= 48) return answer(false);
                word(v0, 1);
                if (!angleToContact(moveDir(), 0xB04A34)) return Result::Resumed;
                word(v1, g.reg(v0) & 65535);
                word(v0, speed());
                word(at, int32_t(speed()) < 1025);
                if (!g.reg(at))
                {
                    word(s6, g.reg(v1));
                    word(at, g.reg(s6) < 8);
                    if (!g.reg(at))
                    {
                        copy(a1, s3);
                        copy(a2, s2);
                        copy(a0, s4);
                        word(a3, 4096);
                        PES6_CALL(0x9F4E50, 0xB04A98);
                        word(s2, g.reg(v0) & 65535);
                        if (!project(0xB04AB4)) return Result::Resumed;
                        PES6_BACK(0xB04A60);
                    }
                    word(at, g.reg(s6) < 24);
                    if (!g.reg(at) || (!owner() && g.reg(s6) >= 8)) return answer(false);
                }
                return fit();
            }
            Result start()
            {
                if (!enter()) return Result::Declined;
                copy(s4, a0);
                word(v1, g.read<uint16_t>(info() + 48));
                if (g.reg(v1) == 724 || g.reg(v1) == 478) return answer(false);
                word(v0, 478);
                PES6_CALL(0xAB4270, 0xB04794);
                f[12] = f[0];
                word(a0, 802);
                word(a1, 2);
                PES6_CALL(0x9F4B70, 0xB047A4);
                copy(s1, v0);
                word(v1, id());
                word(v0, owner());
                if (id() == owner())
                {
                    word(v0, ball());
                    word(a1, g.read<uint16_t>(ball() + 88));
                    word(a0, heading());
                    PES6_CALL(0x9B30B0, 0xB048E0);
                    word(v0, g.reg(v0) & 65535);
                    word(at, g.reg(v0) < 32);
                    PES6_BACK(g.reg(at) ? 0xB047C4 : 0xB048D4);
                    if (!g.reg(at)) return answer(false);
                }
                word(v1, id());
                if (id() == g.read<uint8_t>(0x591E18)) return answer(false);
                word(v0, ball());
                word(s0, g.reg(s1) * 4);
                word(t0, 105 * team());
                const auto rating = g.read<uint8_t>(0x592980 + 26880 * team() + 840 * squadSlot() + 140);
                const auto scaled = -96 * (148 + int((rating >> 2) & 63));
                word(a3, scaled);
                product(int32_t(0xB30F6353), scaled);
                move(a1, g.ctx()->hi); // live when the height test rejects the approach
                word(a2, 1);
                word(a0, (int32_t(uint32_t(g.ctx()->hi) + scaled) >> 7) + 1);
                f[0] = g.read<float>(ball() + g.reg(s0) + 2044);
                f[1] = ps2::fromInt(int32_t(g.reg(a0)));
                if (condition(FPU_C_OLE_S(f[0], f[1]))) return answer(false);
                word(a0, 0x590000);
                word(a1, owner());
                if (!owner())
                {
                    word(v0, g.read<uint32_t>(ball() + 80));
                    word(a0, speed());
                    word(at, int32_t(speed()) < int32_t(g.reg(v0)));
                    if (g.reg(at)) return answer(false);
                    PES6_BACK(0xB04890);
                }
                if (g.reg(v1) == g.reg(a1))
                {
                    word(v0, g.read<uint32_t>(0x591E7C));
                    if (g.reg64(v0))
                    {
                        copy(a0, s4);
                        PES6_CALL(0x99DFF0, 0xB048A8);
                        word(a0, heading());
                        copy(a1, v0);
                        PES6_CALL(0x9B30B0, 0xB048B4);
                        word(v0, (g.reg(v0) & 65535) < 14);
                        if (!g.reg(v0)) return answer(false);
                    }
                }
                return choose();
            }
        };

        // B04740. Fit motion 802 to a lateral approach. Test ball height and bearing, choose a
        // leading side and reject a required speed above 6400.
        Result startLateralContact(Guest &g)
        {
            return LateralContact{{{g, 7}}}.start();
        }

        // 208310. Look up the descriptor in the current animation resource.
        Result motionDescriptor(Guest &g)
        {
            State r{g};
            r.word(v1, g.read<uint32_t>(g.reg(gp) - 32420));
            r.word(v0, g.read<uint32_t>(g.reg(v1) + 6028 + 4 * g.reg(a0)));
            return r.leaf(0x20831C);
        }

        // 131B60. Divide the clip time by the global animation scale at gp minus 23508.
        Result clipTime(Guest &g)
        {
            g.ctx()->f[0] = g.fdiv(g.fpr(12), g.read<float>(g.reg(gp) - 23508));
            return State{g}.leaf(0x131B74);
        }

        // A9E2C0. Survey the other eleven players. The reach tests update
        // the prediction shared by both teams. Restore its two coordinates
        // after the scan, including when no player accepts the challenge.
        struct ContestResponse : Contest
        {
            uint32_t other() { return g.reg(s1); }
            uint32_t otherId() { return g.read<uint8_t>(other()); }
            uint32_t otherClass() { return g.read<uint8_t>(other() + 22); }
            uint32_t gap() { return value(344 + 4 * otherId()); }
            uint32_t count() { return g.read<uint8_t>(ball() + 104); }
            bool actor(int reg, uint32_t fn, uint32_t site)
            {
                copy(a0, reg);
                return g.call(fn, site);
            }
            bool pair(int left, int right, uint32_t site)
            {
                copy(a1, right);
                return actor(left, 0xA14EC0, site);
            }
            bool rivalTime(bool trap)
            {
                const auto opponent = rival();
                if (trap)
                {
                    if (opponent != 255)
                    {
                        g.ctx()->lo = opponent / 23;
                        g.ctx()->hi = opponent % 23;
                        word(a1, opponent % 23);
                    }
                }
                else word(a0, slot(opponent));
                word(v1, 576 * g.reg(trap ? a1 : a0));
                word(v0, game::kMatchPlayers);
                copy(a1, s3);
                word(a0, g.reg(v0) + g.reg(v1));
                if (!g.call(0xA14EC0, trap ? 0xA9E82C : 0xA9E748)) return false;
                word(v0, ball());
                word(trap ? s4 : s6, count());
                if (!pair(s3, s1, trap ? 0xA9E840 : 0xA9E75C)) return false;
                if (trap)
                {
                    word(v1, count());
                    word(at, g.reg(s4) < g.reg(v1));
                }
                else
                {
                    word(v0, ball());
                    word(s4, count());
                    if (!pair(s1, s3, 0xA9E770)) return false;
                    word(v1, ballDistance());
                    word(at, g.reg64(v1) < 385);
                    if (g.reg(at)) return true;
                    word(at, g.reg(s6) < g.reg(s4));
                    if (g.reg(at))
                    {
                        word(a0, count());
                        word(v1, g.reg(a0) + g.read<uint8_t>(0x5926E4));
                        word(at, g.reg(v1) < g.reg(s4));
                    }
                }
                return true;
            }
            bool distanceTo(uint32_t x, uint32_t z, uint32_t site)
            {
                truncate(a1, 1, g.read<float>(x));
                truncate(a2, 0, g.read<float>(z));
                return actor(s1, 0x9B33A0, site);
            }
            bool notify(uint32_t site)
            {
                word(a1, id());
                if (!actor(s1, 0xC237B0, site)) return false;
                return !g.backEdge(0xA9E94C);
            }
            void assign(bool projected)
            {
                g.write<uint8_t>(other() + 72, id());
                if (!projected) g.write<uint8_t>(other() + 98, 16);
                g.write<uint8_t>(other() + 22, 69);
                g.write<uint16_t>(other() + 24, 0);
                word(v0, actionClass());
                g.write(other() + 144, g.reg(v0));
            }
            bool farResponse()
            {
                if (!g.reg64(s7)) return !g.backEdge(0xA9E94C);
                word(v1, owner());
                if (g.reg(v1) || !g.reg64(s5)) return !g.backEdge(0xA9E94C);
                word(v0, ball());
                if (!distanceTo(ball() + 5204, ball() + 5212, 0xA9EB3C)) return false;
                word(at, g.reg64(v0) <= 0x100000);
                if (!g.reg(at)) return !g.backEdge(0xA9E94C);
                word(at, int32_t(g.reg(s4)) < 0x400000);
                if (!g.reg(at)) return !g.backEdge(0xA9E94C);
                if (!actor(s1, 0xA1B4A0, 0xA9EB68)) return false;
                word(v1, g.reg(v0) & 255);
                if (g.reg(v1)) return !g.backEdge(0xA9E94C);
                word(v1, otherClass());
                word(v0, 7);
                if (g.reg(v1) == 7) return notify(0xA9EB90);
                word(v0, ball());
                f[12] = g.read<float>(ball() + 5204);
                f[13] = g.read<float>(ball() + 5212);
                if (!actor(s1, 0x9B3480, 0xA9EBAC)) return false;
                word(a1, ball());
                word(a0, (g.reg(v0) & 65535) + 32768);
                g.write<uint16_t>(other() + 46, g.reg(a0));
                g.write<uint8_t>(other() + 74, 1);
                for (int axis : {0, 8})
                {
                    truncate(v1, 0, g.read<float>(g.reg(a1) + 5204 + axis));
                    g.write(other() + 148 + axis / 2, g.reg(v1));
                }
                word(v1, id());
                assign(true);
                return notify(0xA9EC18);
            }
            bool nearResponse()
            {
                word(v1, player + 2 * otherId());
                word(a1, angle(296 + 2 * otherId()));
                const auto reach = int32_t(g.reg(s4));
                word(v0, reach < 0x40000);
                if (!g.reg(v0))
                {
                    word(v0, g.read<uint32_t>(other() + 28));
                    word(at, int32_t(g.reg(v0)) < 6401);
                    if (!g.reg(at)) word(v0, reach < 0x64000);
                    if (g.reg(at) || !g.reg(v0))
                    {
                        word(v0, ballDistance());
                        word(v0, g.reg64(v0) < 288);
                        if (!g.reg(v0))
                        {
                            word(v1, id());
                            word(v0, owner());
                            const bool own = id() == owner();
                            if (own) word(v0, reach < 0x51000);
                            if (!own || !g.reg(v0))
                            {
                                word(a0, heading());
                                if (!g.call(0x9B30B0, 0xA9E974)) return false;
                                word(v1, g.reg(v0) & 65535);
                                word(at, g.reg(v1) < 65);
                                if (!g.reg(at)) return !g.backEdge(0xA9E94C);
                            }
                        }
                    }
                }
                if (!actor(s3, 0xA09950, 0xA9EA24)) return false;
                word(v1, 1);
                if (g.reg64(v0) == 1)
                {
                    word(v0, g.read<uint32_t>(other() + 28));
                    if (g.backEdge(0xA9E998)) return false;
                    word(at, int32_t(g.reg(v0)) < 4353);
                    if (!g.reg(at))
                    {
                        word(v0, ball());
                        word(a1, g.read<uint16_t>(ball() + 88));
                        word(a0, g.read<uint16_t>(other() + 40));
                        if (!g.call(0x9B30B0, 0xA9E9AC)) return false;
                        word(v1, g.reg(v0) & 65535);
                        word(at, g.reg(v1) < 33);
                        if (g.reg(at)) return !g.backEdge(0xA9E94C);
                    }
                }
                else if (g.backEdge(0xA9E9C4)) return false;
                word(v1, otherClass());
                word(v0, 7);
                if (g.reg(v1) == 7)
                {
                    word(at, reach <= 0x40000);
                    if (!g.reg(at))
                    {
                        word(v0, g.read<uint32_t>(other() + 276));
                        word(at, g.reg64(v0) < 385);
                        if (!g.reg(at))
                        {
                            word(v1, id());
                            word(v0, owner());
                            if (id() != owner()) return notify(0xA9EA10);
                            word(v1, ball());
                            word(v0, ball() + 4 * g.read<uint8_t>(0x5926EC));
                            if (!distanceTo(g.reg(v0) + 1148, g.reg(v0) + 2940, 0xA9EA6C)) return false;
                            word(at, g.reg64(v0) <= 0x24000);
                            if (!g.reg(at))
                            {
                                if (g.backEdge(0xA9EA0C)) return false;
                                return notify(0xA9EA10);
                            }
                        }
                    }
                }
                word(v0, ball());
                word(a0, g.read<uint16_t>(ball() + 88));
                word(a1, g.read<uint16_t>(other() + 268));
                if (!g.call(0x9B30B0, 0xA9EAE0)) return false;
                const bool aligned = (g.reg(v0) & 65535) < 80;
                word(v0, aligned ? 1 : 2);
                if (g.backEdge(aligned ? 0xA9EA9C : 0xA9EA94)) return false;
                g.write<uint8_t>(other() + 74, aligned ? 0 : 2);
                word(v1, 16);
                assign(false);
                return notify(0xA9EAC8);
            }
            bool candidate()
            {
                word(v1, g.read<uint8_t>(g.read<uint32_t>(other() + 4) + 44));
                if (!g.reg(v1) || g.reg64(s3) == g.reg64(s1)) return true;
                if (!actor(s1, 0x997EF0, 0xA9E614)) return false;
                if (g.reg64(v0)) return true;
                word(v1, gap());
                word(at, g.reg64(v1) < 0x90000);
                if (!g.reg(at)) return true;
                if (!g.reg(s2))
                {
                    word(a0, id());
                    word(v1, owner());
                    if (id() != owner()) return true;
                }
                word(a0, otherClass());
                word(v1, otherClass());
                switch (otherClass())
                {
                case 157: case 130:
                    if (!g.reg64(s0)) return true;
                    break;
                case 11: case 67: case 15: case 24: case 21: case 7: break;
                case 22: case 23:
                    if (!rivalTime(false)) return false;
                    if (ballDistance() >= 385 && g.reg(at)) return true;
                    break;
                case 27:
                    if (!actor(s3, 0xA09950, 0xA9E7BC)) return false;
                    word(a1, 1);
                    if (g.reg64(v0) == 1) return true;
                    word(a0, g.read<uint16_t>(other() + 24));
                    word(v1, 64);
                    if (g.reg(a0) == 64) return true;
                    if (!rivalTime(true)) return false;
                    if (g.reg(at)) return true;
                    break;
                default: return true;
                }
                word(v1, ballDistance());
                word(at, g.reg64(v1) < 385);
                if (!g.reg(at) && !g.reg64(fp))
                {
                    word(v0, side() ^ 1);
                    word(a1, g.reg(v0));
                    if (!actor(s1, 0x98F0C0, 0xA9E890)) return false;
                    if (g.reg64(v0)) return true;
                }
                word(a0, otherId());
                SET_GPR_VEC(g.ctx(), v1, g.read<__m128i>(g.sp() + 176));
                if (g.reg(a0) == g.reg(v1)) return true;
                word(v1, player + 4 * otherId());
                word(s4, gap());
                word(at, int32_t(g.reg(s4)) <= 0x240000);
                return g.reg(at) ? nearResponse() : farResponse();
            }
            Result done() { return finish(0xA9EC58); }
            Result scan()
            {
                word(v1, actionClass());
                word(s5, 0);
                word(s1, 255);
                switch (actionClass())
                {
                case 5:
                    word(v1, angle(24));
                    if (g.reg(v1) >= 128 && g.reg(v1) <= 130) word(s5, 1);
                    word(s1, byte(72));
                    break;
                case 27: word(s5, 1); break;
                case 8: case 6: word(s1, byte(72)); break;
                default: break;
                }
                word(v0, ball());
                f[21] = g.read<float>(ball() + 5204);
                f[20] = g.read<float>(ball() + 5212);
                word(a0, id());
                PES6_CALL(0xAFBAB0, 0xA9E598);
                word(a0, g.reg(v0) & 255);
                word(v1, 255);
                if (g.reg(a0) != 255)
                {
                    word(a0, id());
                    PES6_CALL(0xAFBAB0, 0xA9E5B0);
                    const auto start = g.reg(v0) & 255;
                    g.ctx()->lo = start / 23;
                    g.ctx()->hi = start % 23;
                    word(a0, start % 23);
                }
                else word(a0, 1);
                word(v1, g.reg(s1) & 255);
                word(s2, 0);
                g.write128(g.sp() + 176, g.reg128(v1));
                word(fp, g.reg(s0) & 255);
                word(a0, 576 * g.reg(a0));
                word(v1, game::kMatchPlayers);
                word(s1, game::kMatchPlayers + g.reg(a0));
                for (;;)
                {
                    if (!candidate()) return Result::Resumed;
                    word(s2, g.reg(s2) + 1);
                    word(v1, g.reg(s2) < 11);
                    word(s1, g.reg(s1) + 576);
                    if (!g.reg(v1)) break;
                    PES6_BACK(0xA9E5FC);
                }
                word(v1, ball());
                g.write(g.reg(v1) + 5204, f[21]);
                word(v1, ball());
                g.write(g.reg(v1) + 5212, f[20]);
                return done();
            }
            Result start()
            {
                if (!enter()) return Result::Declined;
                copy(s7, a1);
                copy(s3, a0);
                PES6_CALL(0xA07B40, 0xA9E2F8);
                if (!g.reg64(v0)) return done();
                word(v1, owner());
                if (g.reg(v1))
                {
                    if (!actor(s3, 0xA09950, 0xA9E35C)) return Result::Resumed;
                    word(v1, 1);
                    if (g.reg64(v0) == 1) return done();
                    PES6_BACK(0xA9E318);
                }
                word(a1, side() * 2);
                word(a0, id());
                word(v1, g.read<uint8_t>(0x591E4F + g.reg(a1)));
                if (g.reg(v1) != id())
                {
                    word(v1, g.read<uint8_t>(0x591E50 + g.reg(a1)));
                    if (g.reg(v1) != id()) return done();
                }
                const auto kind = g.read<uint8_t>(g.read<uint32_t>(info() + 4) + 13) >> 1;
                word(s0, 0);
                if (kind == 3 || kind == 4)
                {
                    word(v1, actionClass());
                    word(v0, 12);
                    word(s0, actionClass() != 12);
                }
                else
                {
                    word(v1, kind);
                    word(v0, 4);
                }
                if (!actor(s3, 0xA09950, 0xA9E3C4)) return Result::Resumed;
                const auto zone = g.read<uint16_t>(ball() + 132);
                if (g.reg64(v0) == 1)
                {
                    if (g.reg(s0)) return scan();
                    word(v1, ballDistance());
                    word(at, g.reg64(v1) < 289);
                    if (g.reg(at)) return scan();
                    word(a0, zone);
                    switch (zone)
                    {
                    case 8: case 2: case 3: case 4: case 15: word(v1, zone); return done();
                    default: word(v1, owner()); if (g.reg(v1)) return done();
                    }
                }
                else
                {
                    word(a2, ball());
                    word(a0, zone);
                    if (zone == 11 || zone == 15)
                    {
                        word(a1, ballDistance());
                        word(at, g.reg64(a1) < 385);
                        if (!g.reg(at) && !g.reg(s0))
                        {
                            word(a0, 0x590000);
                            word(v1, g.read<uint8_t>(0x5926FC));
                            f[1] = g.read<float>(0x5926D8);
                            f[0] = ps2::fromInt(g.reg(v1));
                            if (condition(FPU_C_OLE_S(f[1], f[0]))) return done();
                            word(at, g.reg64(a1) < 512);
                            if (!g.reg(at)) return done();
                            word(v1, g.read<int32_t>(ball() + 80) < 8192);
                            if (!g.reg(v1)) return done();
                        }
                    }
                }
                return scan();
            }
        };

        // A9E2C0. Scan eleven candidate players near a challenge. Assign class 69, the initiator
        // and a projected contact point when eligible, then restore the ball prediction.
        Result assignContestResponse(Guest &g)
        {
            return ContestResponse{{{g, 9, 16, 16, 2}}}.start();
        }

        // BC44F0. Split the two signed score cases into the flags that
        // accompany the zone tests. Only the live expiry window needs the
        // possession and restart rules. Both clocks are signed halfwords.
        Result endZoneClock(Guest &g)
        {
            State r{g, 9, 0, 112};
            constexpr uint32_t counter = 0xCBD2C8;
            const auto delta = int32_t(g.reg(s2));
            const auto magnitude = delta > 0 ? delta : -delta; // signed byte at entry
            const bool far = magnitude >= 26;
            const bool open = far && !g.read<uint8_t>(0x591E67 + (delta <= 0));
            const bool ahead = int64_t(g.reg64(v0)) > 0;
            const auto phase = g.read<uint8_t>(0x591DCD);
            const bool live = phase > 0 && phase < 4;
            r.word(v1, open && !ahead && live);
            g.write128(g.sp() + 176, g.reg128(v1));
            r.word(a3, open && ahead && phase);
            r.word(t0, open && ahead && live);
            r.copy(v1, t0);
            g.write128(g.sp() + 160, g.reg128(v1));
            r.word(v1, magnitude);
            r.word(at, !far || (!ahead && phase && phase < 4));
            if (far) r.word(v0, ahead ? 0 : phase);
            r.word(a0, far && !ahead);
            r.word(a1, g.reg(a0) && phase);
            r.word(a2, g.reg(a1) && phase < 4);
            r.copy(fp, a2);
            if (g.reg64(s0) <= 4)
            {
                r.word(v0, g.read<uint32_t>(g.sp() + 256));
                if (g.reg(v0))
                {
                    PES6_BACK(0xBC4918);
                    r.word(a1, g.read<int16_t>(counter + 4) + 1);
                    r.word(a0, g.read<uint8_t>(0x591BE4));
                    g.write<uint16_t>(counter + 4, g.reg(a1));
                    r.word(v0, g.read<int16_t>(counter + 4));
                    r.word(v1, 120 * g.reg(a0));
                    r.word(at, int32_t(g.reg(v1)) < int32_t(g.reg(v0)));
                    if (g.reg(at))
                    {
                        r.word(s3, 1);
                        r.word(s4, 1);
                    }
                    PES6_BACK(0xBC4920);
                    if (!g.reg(at)) return g.continueInOriginal(0xBC4920);
                    r.word(v0, 1);
                    return r.finish(0xBC54D8);
                }
                PES6_BACK(0xBC4908);
            }
            g.write<uint16_t>(counter, 0);
            r.word(v0, 0);
            return r.finish(0xBC54D8);
        }

        // A10C50. A second chaser can yield to the first even after beating
        // the rival to the ball. The prediction is shared and must survive
        // all of the calls that try alternative contact points.
        struct ContestEntry : Contest
        {
            Result answer(bool yes) { return Contest::answer(yes, 0xA114F8); }
            Result restore(bool yes)
            {
                word(v1, ball());
                g.write(g.reg(v1) + 5204, f[21]);
                word(v1, ball());
                g.write(g.reg(v1) + 5212, f[20]);
                return answer(yes);
            }
            uint32_t last() { return g.read<uint8_t>(0x591E19); }
            uint32_t other() { return g.reg(s4); }
            uint32_t otherId() { return g.read<uint8_t>(other()); }
            uint32_t pitchState() { return g.read<uint16_t>(ball() + 132); }
            bool chaseDistance(int reg, uint32_t site)
            {
                word(v0, ball());
                truncate(a1, 1, g.read<float>(g.reg(v0) + 5204));
                truncate(a2, 0, g.read<float>(g.reg(v0) + 5212));
                copy(a0, reg);
                return g.call(0x9B33A0, site);
            }
            bool checkRival(bool second)
            {
                word(v1, rivalIndex());
                word(v0, 0x591E4F + second + g.reg(v1));
                word(a0, g.read<uint8_t>(g.reg(v0)));
                if (!g.call(0xB274B0, second ? 0xA110E8 : 0xA11050)) return false;
                if (!g.reg64(v0))
                {
                    if (!second) word(s4, 0);
                    return true;
                }
                const auto n = slot(g.read<uint8_t>(0x591E4F + second + rivalIndex()));
                word(a0, second ? n : 576 * n);
                word(v1, second ? 576 * n : game::kMatchPlayers);
                word(v0, second ? game::kMatchPlayers : 16);
                word(s4, game::kMatchPlayers + 576 * n);
                return true;
            }
            Result commit()
            {
                word(a0, 2 * side());
                word(v1, id());
                word(v0, g.read<uint8_t>(0x591E50 + g.reg(a0)));
                if (g.reg(v1) == g.reg(v0))
                {
                    word(a0, slot(g.read<uint8_t>(0x591E4F + g.reg(a0))));
                    word(v1, 576 * g.reg(a0));
                    word(v0, game::kMatchPlayers);
                    word(s4, g.reg(v0) + g.reg(v1));
                    if (other() != player)
                    {
                        if (!chaseDistance(s4, 0xA113A0)) return Result::Resumed;
                        word(at, g.reg64(v0) < g.reg64(s1));
                        if (g.reg(at)) return restore(false);
                    }
                }
                word(v1, actionClass());
                if (actionClass() == 15)
                {
                    word(v0, byte(78) + 2);
                    g.write<uint8_t>(player + 78, g.reg(v0));
                    PES6_BACK(0xA11424);
                }
                else
                {
                    word(v0, owner());
                    if (!owner())
                    {
                        word(v0, g.read<uint32_t>(other() + 276));
                        word(v1, ballDistance());
                        word(at, g.reg64(v1) < g.reg64(v0));
                    }
                    if (!owner() && g.reg(at))
                    {
                        word(v0, 27);
                        copy(a0, s0);
                        g.write<uint8_t>(player + 22, 27);
                        f[12] = f[21];
                        f[13] = f[20];
                        g.write<uint16_t>(player + 24, 0);
                        PES6_CALL(0xA997C0, 0xA11414);
                        g.write(player + 172, 255u);
                    }
                    else
                    {
                        word(v0, 15);
                        g.write<uint8_t>(player + 22, 15);
                        g.write<uint16_t>(player + 24, 0);
                        PES6_BACK(0xA11424);
                    }
                }
                return restore(true);
            }
            bool closing()
            {
                word(v0, speed());
                word(at, int32_t(speed()) < 5889);
                if (g.reg(at)) return true;
                word(v0, value(344 + 4 * otherId()));
                word(at, g.reg64(v0) <= 0x19000);
                if (!g.reg(at)) return true;
                word(v0, g.read<uint32_t>(other() + 28));
                word(at, int32_t(g.reg(v0)) < 3201);
                if (g.reg(at)) return true;
                word(v0, g.read<uint32_t>(other() + 276) + 64);
                word(v1, ballDistance());
                word(at, g.reg64(v1) < g.reg64(v0));
                if (!g.reg(at)) return true;
                word(a1, g.read<uint16_t>(other() + 40));
                word(a0, moveDir());
                if (!g.call(0x9B30B0, 0xA112CC)) return false;
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 49);
                if (!g.reg(at)) return true;
                word(v0, player + 2 * otherId());
                word(a1, g.read<uint16_t>(g.reg(v0) + 296));
                copy(a0, s2);
                if (!g.call(0x9B30B0, 0xA112F4)) return false;
                word(v0, g.reg(v0) & 65535);
                word(at, g.reg(v0) < 81);
                if (g.reg(at)) word(s3, 2);
                return true;
            }
            Result contest()
            {
                f[21] = g.read<float>(ball() + 5204);
                f[20] = g.read<float>(ball() + 5212);
                if (!checkRival(false)) return Result::Resumed;
                if (!other()) return answer(false);
                word(v1, g.read<uint8_t>(other() + 22));
                copy(a0, s4);
                const bool skip = g.reg(v1) == 16;
                if (!skip) PES6_CALL(0x9975E0, 0xA110C0);
                if ((skip || !g.reg64(v0)) && !checkRival(true)) return Result::Resumed;
                copy(a0, s4);
                copy(a1, s0);
                PES6_CALL(0xA14EC0, 0xA11150);
                if (!g.reg64(v0))
                {
                    const auto attribute = g.read<uint8_t>(0x592980 + 26880 * team() + 840 * squadSlot() + 140);
                    const int weighted = -420 * (148 + (attribute >> 2));
                    product(int32_t(0xB30F6353), weighted);
                    word(v1, 1);
                    word(v0, int32_t(uint32_t(g.ctx()->hi) + weighted) >> 7);
                    copy(a0, s4);
                    copy(a1, s0);
                    word(a2, g.read<uint32_t>(other() + 28));
                    word(a3, 0);
                    word(t0, 192);
                    word(t1, g.reg(v0) + 1);
                    PES6_CALL(0xAA9F90, 0xA111F8);
                    word(v1, g.read<uint8_t>(other() + 22));
                    word(v0, 7);
                    if (g.reg(v1) == 7)
                    {
                        copy(a0, s4);
                        copy(a1, s0);
                        PES6_CALL(0xA15540, 0xA11214);
                    }
                }
                word(a0, ball());
                truncate(a1, 0, f[21]);
                truncate(a2, 0, f[20]);
                word(s3, 0);
                PES6_CALL(0x9B3350, 0xA11450);
                copy(s1, v0);
                word(v0, owner());
                if (g.reg(v0))
                {
                    word(v0, 0x100000);
                    PES6_BACK(0xA11224);
                    word(s1, g.reg(s1) + g.reg(v0));
                }
                else { PES6_BACK(0xA11228); }
                copy(a0, s0);
                f[12] = f[21];
                f[13] = f[20];
                PES6_CALL(0x9B3480, 0xA11230);
                word(s2, g.reg(v0) & 65535);
                bool testClosing = true;
                if (g.reg64(s1) < 0x100000 || (owner() && g.reg64(s1) < 0x400000))
                {
                    word(v0, 1);
                    word(a0, ball());
                    truncate(a1, 1, g.read<float>(g.reg(a0) + 5204));
                    truncate(a2, 0, g.read<float>(g.reg(a0) + 5212));
                    PES6_CALL(0x9B3350, 0xA11490);
                    word(at, g.reg64(v0) < g.reg64(s1));
                    testClosing = g.reg(at);
                    if (!testClosing) word(s3, 1);
                    PES6_BACK(testClosing ? 0xA1126C : 0xA11310);
                }
                if (testClosing && !closing()) return Result::Resumed;
                return g.reg(s3) ? commit() : restore(false);
            }
            Result start()
            {
                if (!enter()) return Result::Declined;
                copy(s0, a0);
                PES6_CALL(0xB29CB0, 0xA10C74);
                if (g.reg64(v0))
                {
                    word(a0, 0x5E3934);
                    PES6_CALL(0xB2A340, 0xA10C88);
                    word(v1, 4);
                    if (g.reg64(v0) != 4) return answer(false);
                }
                copy(a0, s0);
                PES6_CALL(0xB27440, 0xA10CA4);
                if (!g.reg64(v0) || byte(70)) return answer(false);
                word(v1, 255);
                word(a0, last());
                if (last() != 255)
                {
                    word(a1, side());
                    word(a0, slot(last()));
                    word(v1, 576 * g.reg(a0));
                    if (side() == g.read<uint8_t>(game::kMatchPlayers + g.reg(v1) + 19))
                    {
                        word(a0, ball());
                        word(v1, pitchState());
                        if (pitchState() == 1)
                        {
                            word(v0, 1);
                            word(a1, g.read<uint16_t>(ball() + 88));
                            word(a0, ballBearing());
                            PES6_CALL(0x9B30B0, 0xA10D3C);
                            if ((g.reg(v0) & 65535) >= 112) return answer(false);
                        }
                    }
                }
                if (!chaseDistance(s0, 0xA10D78)) return Result::Resumed;
                word(at, g.reg64(v0) <= 0x24000);
                if (!g.reg(at))
                {
                    word(a0, 32767);
                    word(v1, g.read<uint32_t>(0x591F38));
                    if (g.reg(v1) != 32767) return answer(false);
                }
                word(a2, id());
                word(v1, last());
                const bool recent = id() == last();
                if (recent)
                {
                    word(at, int32_t(speed()) < 4352);
                    if (g.reg(at))
                    {
                        word(at, ballDistance() < 384);
                        if (g.reg(at))
                        {
                            word(at, g.read<int32_t>(ball() + 80) < 3584);
                            if (g.reg(at)) return answer(false);
                        }
                    }
                }
                word(a0, int32_t(speed()) < 4352);
                if (g.reg(a0))
                {
                    if (recent)
                    {
                        word(a0, 5);
                        word(a1, pitchState());
                        if (pitchState() == 5) return answer(false);
                    }
                    PES6_BACK(0xA10E10);
                }
                word(a0, controlState());
                word(a1, 1);
                if (controlState() == 1)
                {
                    word(a0, g.read<uint8_t>(0x591BBC));
                    if (g.reg(a0) == 1) return answer(false);
                }
                if (!recent)
                {
                    word(a0, owner());
                    if (!g.reg(a0))
                    {
                        word(a1, 0x590000);
                        word(a0, g.read<uint8_t>(0x5926F0));
                        f[1] = g.read<float>(0x5926D8);
                        f[0] = ps2::fromInt(g.reg(a0));
                        if (condition(FPU_C_OLE_S(f[1], f[0]))) return answer(false);
                    }
                    PES6_BACK(0xA10E40);
                }
                word(a0, 255);
                if (last() == 255) return contest();
                word(a2, side());
                word(a1, slot(last()));
                word(a0, 576 * g.reg(a1));
                if (g.read<uint8_t>(game::kMatchPlayers + g.reg(a0) + 19) != side()) return contest();
                word(v1, owner());
                if (g.reg(v1)) return answer(false);
                word(a0, 32767);
                word(v1, g.read<uint32_t>(0x591F38));
                if (g.reg(v1) != 32767) return answer(false);
                word(a0, pitchState());
                switch (pitchState())
                {
                case 8: case 6: case 5: case 3: case 9: case 4: case 2: case 1: case 15: break;
                default: return contest();
                }
                word(v1, pitchState());
                word(at, g.reg64(v0) <= 0x24000);
                if (g.reg(at)) return contest();
                copy(a0, s0);
                PES6_CALL(0x98F7E0, 0xA10F50);
                if (!g.reg64(v0)) return answer(false);
                word(s1, ball());
                word(v0, g.read<int32_t>(ball() + 80) < 4096);
                if (!g.reg(v0))
                {
                    f[12] = g.read<float>(g.reg(s1) + 5204);
                    f[13] = g.read<float>(g.reg(s1) + 5212);
                    copy(a0, s0);
                    PES6_CALL(0x9B3480, 0xA10F7C);
                    word(a1, g.read<uint16_t>(g.reg(s1) + 88));
                    copy(a0, v0);
                    PES6_CALL(0x9B30B0, 0xA10F88);
                    word(at, (g.reg(v0) & 65535) < 33);
                    if (!g.reg(at)) return answer(false);
                }
                return contest();
            }
        };

        // A10C50. Compare the player with both opposing chasers at the projected point. Yield to a
        // closer teammate or enter class 15 or 27, restoring the prediction.
        Result enterBallContest(Guest &g)
        {
            return ContestEntry{{{g, 5, 16, 0, 2}}}.start();
        }

        // C72D00. Four independently cached visibility flags in a side's
        // 80-byte panel. Refresh a group only when its requested bit changes.
        struct PlayerPanel : State
        {
            static constexpr uint32_t panels = 0xCD0000 - 17104;
            static constexpr uint32_t handles = 0xCD0000 - 12724;
            static constexpr uint32_t layout = 0xCB0000;
            uint32_t side() { return g.read<uint32_t>(g.reg(gp) - 19280); }
            uint32_t panel() { return panels + 80 * side(); }
            float *f = g.ctx()->f;
            uint32_t pair(int offset, int stack, unsigned index)
            {
                f[1] = g.read<float>(layout + offset);
                f[0] = g.read<float>(layout + offset + 4);
                g.write(g.sp() + stack, f[1]);
                g.write(g.sp() + stack + 4, f[0]);
                return g.read<uint32_t>(g.sp() + stack + 4 * index);
            }
            bool show(int flag, uint32_t site)
            {
                word(a0, g.read<uint32_t>(g.reg(s2)));
                word(a1, g.reg(flag) & 255);
                return g.call(0x1EF900, site);
            }
            bool showRun(int flag, uint32_t site, int offset, int stack, unsigned size)
            {
                const auto counter = flag == s0 ? s1 : s3;
                const auto compare = flag == s4 ? v0 : v1;
                word(counter, 0);
                word(v1, 4 * pair(offset, stack, side()));
                word(v0, handles - 28 + g.reg(v1));
                word(s2, g.reg(v0) + 28);
                for (;;)
                {
                    if (!show(flag, site)) return false;
                    word(counter, g.reg(counter) + 1);
                    word(compare, g.reg(counter) < size);
                    word(s2, g.reg(s2) + 4);
                    if (!g.reg(compare)) return true;
                    if (g.backEdge(site - 4)) return false;
                }
            }
            bool identity()
            {
                word(a0, 1);
                if (!g.call(0xC72940, 0xC72E54)) return false;
                if (!showRun(s4, 0xC72EA0, -31272, 248, 8)) return false;
                word(v1, handles + 4 * pair(-31216, 216, side()));
                word(v0, g.read<uint8_t>(panels + 28) & 1);
                word(a0, g.read<uint32_t>(g.reg(v1)));
                // Bit zero at +28 suppresses only the extra identity element.
                word(a1, g.reg(v0) ? 0 : g.reg(s4));
                if (!g.call(0x1EF900, 0xC72F0C)) return false;
                word(a2, side());
                word(a0, side() * 5);
                word(a1, side() * 80);
                word(v1, panel() + 29);
                g.write<uint8_t>(g.reg(v1), g.reg(s4));
                return true;
            }
            bool level()
            {
                word(t0, panels + 60 + g.reg(a1));
                word(a3, side() ^ g.read<uint8_t>(0x591DCC));
                word(s3, g.read<uint8_t>(0x591EEE + g.reg(a3)));
                word(s2, 8 * g.reg(s3));
                word(v1, panels + g.reg(a1));
                g.write(g.reg(t0), g.reg(s3));
                for (int i = 0; i < 8; i += 4)
                {
                    f[0] = g.read<float>(layout - 30976 + i);
                    g.write(g.sp() + 208 + i, f[0]);
                }
                word(a2, g.read<uint32_t>(g.sp() + 208 + 4 * side()));
                word(a1, layout - 31136 + g.reg(s2));
                word(s6, g.read<uint32_t>(g.reg(v1)));
                word(v0, handles + 4 * g.reg(a2));
                word(s4, g.read<uint32_t>(g.reg(v0)));
                copy(a0, s4);
                if (!g.call(0x1EE630, 0xC72FC4)) return false;
                word(v0, g.reg(s3) + 5);
                copy(a0, s6);
                word(a2, g.reg(v0) & 65535);
                word(a1, g.sp() + 176);
                word(a3, 2);
                if (!g.call(0x1F6FC0, 0xC72FDC)) return false;
                copy(a0, s4);
                word(a1, g.sp() + 176);
                word(v1, g.read<int16_t>(layout - 31132 + g.reg(s2)));
                word(v0, g.read<int16_t>(layout - 31130 + g.reg(s2)));
                g.write(g.sp() + 184, ps2::fromInt(int32_t(g.reg(v1))));
                f[0] = ps2::fromInt(int32_t(g.reg(v0)));
                g.write(g.sp() + 188, f[0]);
                if (!g.call(0x1EF370, 0xC73024)) return false;
                if (!showRun(s1, 0xC73070, -31152, 240, 2)) return false;
                word(a2, side());
                word(a0, 80 * side());
                word(v1, panel() + 32);
                g.write<uint8_t>(g.reg(v1), g.reg(s1));
                return true;
            }
            bool meter()
            {
                if (!g.call(0xC76ED0, 0xC73118)) return false;
                word(t0, ps2::truncToInt(ps2::mul(132.f, f[0])));
                f[1] = .2f;
                word(a3, condition(FPU_C_OLE_S(f[0], f[1])));
                word(a2, 1);
                word(a1, 4 * side());
                word(v1, 5 * side());
                word(a0, 80 * side());
                if (g.read<int8_t>(panel() + 39) == 1 && g.read<int8_t>(panel() + 40) == 1)
                {
                    g.write(panel() + 68, g.reg(t0));
                    g.write<uint8_t>(panel() + 76, g.reg(a3));
                    const auto h = handles + 4 * pair(-30968, 200, side());
                    word(s1, g.read<uint32_t>(h));
                    const auto rect = layout - (g.reg(a3) ? 31048 : 31056);
                    for (int i = 0; i < 8; i += 2)
                    {
                        const auto component = g.read<int16_t>(rect + i);
                        if (i >= 4) word(i == 4 ? v1 : v0, component);
                        g.write<int16_t>(g.sp() + 192 + i, component);
                    }
                    copy(a0, s1);
                    word(a1, g.sp() + 192);
                    if (!g.call(0x1EE630, 0xC73264)) return false;
                    word(v1, 80 * side());
                    word(v0, panel());
                    word(a0, g.read<uint32_t>(panel()));
                    word(a1, g.sp() + 160);
                    word(a2, 0);
                    word(a3, 2);
                    if (!g.call(0x1F6FC0, 0xC73294)) return false;
                    word(a2, side());
                    g.write(g.sp() + 172, 2.f);
                    word(v1, panels + 68);
                    copy(a0, s1);
                    word(a1, g.sp() + 160);
                    word(v0, panel() + 68);
                    f[0] = ps2::fromInt(g.read<int32_t>(g.reg(v0)));
                    g.write(g.sp() + 168, f[0]);
                    if (!g.call(0x1EF370, 0xC732D0)) return false;
                }
                if (!showRun(s0, 0xC7331C, -31040, 224, 4)) return false;
                word(a1, side());
                word(a0, side() * 80);
                word(v1, panel() + 38);
                g.write<uint8_t>(g.reg(v1), g.reg(s0));
                return true;
            }
            Result refresh()
            {
                if (!enter()) return Result::Declined;
                PES6_CALL(0xC8B210, 0xC72D28);
                const auto base = panel();
                const auto flag = [&](int i) { return g.read<int8_t>(base + i); };
                const auto allowed = !g.reg64(v0);
                word(a2, side());
                word(a1, side() * 80);
                word(t4, g.read<uint8_t>(base + 41));
                const auto mask = g.reg(t4) & allowed;
                word(s4, mask & flag(30) & flag(31));
                word(s6, flag(32));
                word(s1, mask & flag(33) & flag(34));
                word(s7, flag(35));
                word(t3, flag(37));
                word(s5, mask & flag(36) & flag(37));
                word(fp, flag(38));
                word(t2, flag(40));
                word(t1, flag(39) & flag(40));
                word(t0, allowed & g.reg(t1));
                word(s0, mask & g.reg(t1));
                word(a3, panels + 29);
                word(a0, base + 29);
                word(v1, flag(29));
                if (g.reg64(v1) != g.reg64(s4) && !identity()) return Result::Resumed;
                if (g.reg64(s6) != g.reg64(s1) && !level()) return Result::Resumed;
                if (g.reg64(s7) != g.reg64(s5))
                {
                    word(v1, handles);
                    word(v0, handles + 4 * pair(-31008, 232, g.reg(a2)));
                    word(a0, g.read<uint32_t>(g.reg(v0)));
                    word(a1, g.reg(s5) & 255);
                    PES6_CALL(0x1EF900, 0xC730E8);
                    word(a1, side());
                    word(a0, 80 * side());
                    word(v1, panel() + 35);
                    g.write<uint8_t>(g.reg(v1), g.reg(s5));
                }
                if (g.reg64(fp) != g.reg64(s0) && !meter()) return Result::Resumed;
                return finish(0xC7337C);
            }
        };

        // C72D00. Update four cached HUD visibility flags per side, the attack level indicator and
        // the meter when a flag changes.
        Result refreshPlayerPanel(Guest &g)
        {
            return PlayerPanel{{g, 9, 0, 96}}.refresh();
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    // Only explicit handoffs from a rewrite arrive here. A scheduler stop
    // must keep its original dispatch target and the live frame underneath.
    Result continueMatchStep(Guest &g, uint32_t label)
    {
        switch (label)
        {
        case 0xBCBFC8: return Highlight{{g, 2}}.advance();
        case 0xAA5DCC: return Positioning{{{g, 5}, g.reg(s2)}}.update();
        case 0xAA6224: return Positioning{{{g, 5}, g.reg(s2)}}.choose();
        case 0xA017D8: return PendingAction{{{g, 9, 0, 144}, g.reg(s4)}}.dispatch();
        case 0xAAC2D0: return approachChallenge(g);
        case 0x9F92A8: return receiveGates(g);
        case 0xA66484: return comparePassChasers(g);
        case 0xA8C3FC: return aimPass(g);
        case 0x9086A4: return RunEffort{{{g, 4, 16, 0, 2}, g.reg(s1)}}.decide();
        case 0xAEA59C: return tacklePriority(g);
        case 0xAAE9C4: return InterceptStep{{{g, 9, 0, 80}, g.reg(s4)}}.steer();
        case 0xA14650: return ApproachTiming{{{g, 5, 16, 16, 4}, g.reg(s1)}}.decide();
        case 0xA2C830: return ChaseDecision{{{g, 9}, g.reg(s4)}}.decide();
        case 0xA022F4: case 0xA02484: return ActionPolicy{{{g, 3}, g.reg(s0)}}.openPlay(label == 0xA02484);
        case 0xA02AB0: case 0xA02A8C: return ActionPolicy{{{g, 3}, g.reg(s0)}}.onMove(label == 0xA02A8C);
        case 0xA03208: case 0xA03710: return ActionPolicy{{{g, 3}, g.reg(s0)}}.selected(label);
        case 0xB135F0: return prepareTrapHeading(g);
        case 0xBC46F8: return endZoneClock(g);
        default: return Result::Declined;
        }
    }

    void addMatchFollowupRewrites()
    {
        const auto install = [](const char *name, const char *group, uint32_t pc,
                                RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, group, pc, fn, false, 400000, 50000, 8192, returns, {}};
            r.image = pc >= 0x930000 ? "game" : pc >= 0x8F6000 ? "training_free" : nullptr;
            r.wholeRam = true;
            add(r);
        };
        install("Pes6Player_ChooseBallAction", "ballchoice", 0xA06F90, chooseBallAction, 1u << v0);
        install("Pes6Hud_UpdateMarkerLabel", "markerlabel", 0xC83110, updateMarkerLabel);
        install("Pes6Ball_GetRenderPosition", "ballxyz", 0x2871C0, ballRenderPosition);
        install("Pes6Hud_LayoutMarkerLabel", "markerbox", 0xC85950, layoutMarkerLabel);
        install("Pes6Player_TryLateralContact802", "lateralcontact", 0xB04740, startLateralContact, 1u << v0);
        install("Pes6Anim_GetMotionDescriptor", "motiondesc", 0x208310, motionDescriptor, 1u << v0);
        install("Pes6Anim_ScaleClipTime", "cliptime", 0x131B60, clipTime);
        install("Pes6Player_AssignBallContestResponse", "contestresponse", 0xA9E2C0, assignContestResponse);
        install("Pes6Player_TryEnterBallContest", "entercontest", 0xA10C50, enterBallContest, 1u << v0);
        install("Pes6Hud_RefreshPlayerPanelElements", "panelvisibility", 0xC72D00, refreshPlayerPanel);
    }
}
