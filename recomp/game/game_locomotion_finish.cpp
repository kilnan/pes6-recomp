// The remaining clip exits share Locomotion::choose and the saved EE frame.
// This file replaces game_locomotion.cpp in the build.
#include "game_locomotion.cpp"

namespace pes6::rewrite
{
    namespace
    {
        struct ClipExit : Locomotion
        {
            using Locomotion::Locomotion;

            int key() const
            {
                return 2 * g.read<uint8_t>(g.read<uint32_t>(actor() + 4) + 2);
            }

            Result applyHeading(int angle, uint32_t site)
            {
                g.write<uint16_t>(player + 38, angle);
                set(a0, player);
                if (!call(0x930240, site)) return Result::Resumed;
                return done(0);
            }

            Result pivot() // 193
            {
                set(v0, bank());
                set(v1, 0x43800000);
                c->f[1] = 256.f;
                const auto loss = ps2::truncToInt(ps2::mul(c->f[1], g.read<float>(bank())));
                c->f[0] = std::bit_cast<float>(int32_t(loss));
                set(a1, loss);
                set(a0, player);
                if (!call(0xB00970, 0xA9A43C)) return Result::Resumed;
                set(a0, actor());
                set(v0, 0x41000000);
                c->f[0] = 8.f;
                c->f[1] = g.read<float>(actor() + 56);
                if (compare(FPU_C_OLT_S(c->f[1], c->f[0])) || !set(at, set(v0, speed()) < 4352))
                    return done(0);
                return reset(0xA9A474);
            }

            Result sideStep() // 276
            {
                set(a0, actor());
                if (g.reg64(v0))
                {
                    if (!request(0xA9A9EC, 0, 0) || !commit(0xA9A9F8, 4)) return Result::Resumed;
                    return done(1);
                }
                c->f[1] = g.read<float>(actor() + 56);
                c->f[0] = ps2::fromInt(set(v0, key()));
                if (!compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    const auto sign = g.read<uint8_t>(actor() + 45) ? -1 : 1;
                    set(v1, sign * 16384);
                    set(v0, travel() + word(v1));
                    set(a0, desired);
                    set(a1, uint16_t(word(v0)));
                    set(a2, 4608);
                    if (!call(0x9B32D0, 0xA9AA28)) return Result::Resumed;
                    set(a1, facing());
                    set(a0, uint16_t(word(v0)));
                    set(a2, 2048);
                    if (!call(0x9B3220, 0xA9AA38)) return Result::Resumed;
                    return applyHeading(word(v0), 0xA9AA44);
                }
                set(v1, speed());
                if (!set(v0, speed() < 2048))
                {
                    set(v0, 0x41000000);
                    c->f[0] = 8.f;
                    if (!compare(FPU_C_OLT_S(c->f[1], c->f[0]))) return choose();
                }
                set(v0, speed() / 1024);
                set(s2, word(v0) + 1);
                set(a1, 0);
                set(a3, uint8_t(word(s2)));
                set(a2, 0);
                if (!call(0x207780, 0xA9AA74)) return Result::Resumed;
                g.write<uint8_t>(player + 63, word(s2));
                if (!back(0xA9AA7C, 0xA9A92C)) return Result::Resumed;
                return choose();
            }

            Result spin() // 188, 189
            {
                if (g.reg64(v0))
                {
                    g.write<uint32_t>(player + 28, 0);
                    return reset(0xA9AAD8);
                }
                set(a1, g.read<uint8_t>(actor() + 45));
                const auto delta = g.read<uint16_t>(player + 56) * (word(a1) ? -1 : 1);
                c->lo = delta;
                c->hi = delta < 0 ? -1 : 0;
                set(v1, uint16_t(delta));
                set(v0, facing() + word(v1));
                return applyHeading(word(v0), 0xA9A7B8);
            }

            Result trackBall(bool first) // 1, 2
            {
                if (g.reg64(v0))
                {
                    if (!request(first ? 0xA9AB10 : 0xA9AAEC, 0, 0) ||
                        !commit(first ? 0xA9AB1C : 0xA9AAF8, 2)) return Result::Resumed;
                    g.write<uint32_t>(player + 28, 0);
                    return done(1);
                }
                const auto aim = [&](uint32_t site, int step) {
                    set(a0, g.read<uint16_t>(player + 268));
                    set(a1, facing());
                    set(a2, step);
                    if (!call(0x9B32D0, site)) return false;
                    runHeading(word(v0));
                    return true;
                };
                if (first && !aim(0xA9A8B4, 8192)) return Result::Resumed;
                set(v1, actor());
                c->f[0] = g.read<float>(actor() + 56);
                c->f[1] = ps2::fromInt(set(v0, key()));
                if (!compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                {
                    set(a0, g.read<uint16_t>(player + 52));
                    set(a1, facing());
                    set(a2, first ? 1024 : 4096);
                    if (!call(0x9B3220, first ? 0xA9A8F4 : 0xA9A80C)) return Result::Resumed;
                    return applyHeading(word(v0), first ? 0xA9A900 : 0xA9A818);
                }
                if (first) return done(1);

                // Clip 2 holds the release key at 70 percent of current speed.
                const int32_t scaled = int32_t(7u * uint32_t(speed()));
                const auto product = int64_t(0x66666667) * scaled;
                c->hi = int32_t(product >> 32);
                c->lo = int32_t(product);
                set(v1, uint32_t(scaled) >> 31);
                wantSpeed(set(v0, scaled / 10));
                if (!aim(0xA9A85C, 6144)) return Result::Resumed;
                set(v1, actor());
                c->f[0] = ps2::fromInt(set(v0, key()));
                g.write(actor() + 56, c->f[0]);
                if (!commit(0xA9A88C, 2)) return Result::Resumed;
                return done(0);
            }
        };
    }

    Result continueLocomotionClip(Guest &g, uint32_t label)
    {
        // Motion captures its player from a0 on entry. Here it lives in s1.
        const auto argument = g.reg64(a0);
        SET_GPR_U64(g.ctx(), a0, g.reg64(s1));
        ClipExit step(g);
        step.wide(a0, argument);
        step.desired = step.word(s0);
        step.frame = step.word(s2);
        switch (label)
        {
        case 0xA9A420: return step.pivot();
        case 0xA9A5C8: return step.sideStep();
        case 0xA9A784: return step.spin();
        case 0xA9A7D0: return step.trackBall(false);
        case 0xA9A8A4: return step.trackBall(true);
        default: return Result::Declined;
        }
    }
}
