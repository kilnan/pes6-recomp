// 285100, prediction mode. The live ball tick also rotates the model and
// can draw a random hop. Keep it and any interruptible step in game_ball.
#include "game_types.h"
// Share the existing typed projection and octant calculation in one
// translation unit, as game_native_match does for the roster predicate.
#include "game_native_match.cpp"
#include "rewrite.h"

#include <algorithm>
#include <array>
#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        using game::BallState;
        using game::guestRead;
        using game::Pes6Ball;

        // Private copy used by 284EA0. Preserve vertical velocity on grass,
        // along with the curl direction, heading and the two padding bytes.
        struct Sample
        {
            int32_t spin, speed;
            float vertical;
            uint16_t curl;
            uint8_t curlDirection;
            BallState state;
            uint16_t heading, pad;
            float x, y, z;
        };
        static_assert(offsetof(Sample, speed) == 4 && offsetof(Sample, vertical) == 8);
        static_assert(offsetof(Sample, curl) == 12 && offsetof(Sample, curlDirection) == 14);
        static_assert(offsetof(Sample, state) == 15 && offsetof(Sample, heading) == 16);
        static_assert(offsetof(Sample, x) == 20 && offsetof(Sample, y) == 24);
        static_assert(offsetof(Sample, z) == 28 && sizeof(Sample) == 32);
        constexpr uint32_t scratch = 0x1440, gp = 0x3EF370, replay = gp - 21936;
        constexpr uint32_t dragScale = 0x591BF8, waves = 0xCB16C0;

        // The guest passes separate pointers. Require the exact contiguous
        // layout, disjoint from the stack, globals and projection table.
        bool isForecast(const Guest &g, uint32_t ball, uint32_t top)
        {
            auto *c = g.ctx();
            if (GPR_U32(c, 4) == 0 || GPR_U32(c, 28) != gp ||
                (top & 15) || top < 0x1000220 || top > PS2_RAM_SIZE - 32 ||
                ball < 0x400000 || ball > 0x1000000 - scratch - sizeof(Sample))
                return false;
            const auto p = ball + scratch;
            const auto overlaps = [p](uint32_t start, uint32_t size) {
                return p < start + size && start < p + sizeof(Sample);
            };
            return !overlaps(0x591BE4, 32) && !overlaps(0x5A24AC, 12) && !overlaps(waves, 1024) &&
                   GPR_U32(c, 5) == p + 15 && GPR_U32(c, 6) == p + 4 &&
                   GPR_U32(c, 7) == p + 8 && GPR_U32(c, 8) == p + 20 &&
                   GPR_U32(c, 9) == p + 24 && GPR_U32(c, 10) == p + 28 &&
                   GPR_U32(c, 11) == p + 16 && g.read<uint32_t>(top) == p &&
                   g.read<uint32_t>(top + 8) == p + 12 && g.read<uint32_t>(top + 16) == p + 14 &&
                   !g.read<uint32_t>(replay);
        }

        // BBB990 / BBB9C0. Each component uses the signed low product,
        // including the wrap before the arithmetic shift. Read the live table.
        int32_t project(const uint8_t *ram, uint16_t phase, int32_t magnitude)
        {
            return int32_t(component(ram, phase, magnitude).product) >> 12;
        }

        struct Roll
        {
            Sample next;
            int32_t zSpeed, beforeDrag;
            int64_t square;
            float dragDivisor, drag;
            bool softened, condition, divideByZero;
        };

        // One prediction, with all conversions at the boundaries used by
        // the game. Speeds are in 1/256 pitch units per tick.
        Roll roll(const uint8_t *ram, Sample s, float resistance, float step)
        {
            const float dt = step == 0 ? 1.0f : step;
            const int32_t slip = int32_t(uint32_t(s.speed) - uint32_t(s.spin));
            const int32_t speed = ps2::truncToInt(ps2::sub(float(s.speed), ps2::mul(dt, ps2_fdiv(float(slip), 32))));
            s.spin = ps2::truncToInt(ps2::add(float(s.spin), ps2::mul(float(speed / 20 + 384), dt)));

            const int32_t dx = project(ram, uint16_t(s.heading - 0x4000), speed);
            const int32_t dz = project(ram, s.heading, speed);
            s.x = ps2::add(s.x, ps2_fdiv(ps2::mul(dt, float(dx)), 256));
            s.z = ps2::add(s.z, ps2_fdiv(ps2::mul(dt, float(dz)), 256));
            s.y = -28;
            s.curl = 0;

            // Ground resistance. The high-speed branch leaves the dt==0
            // comparison in FCR31, the low-speed branch compares against 2.
            bool condition = step == 0;
            if (speed <= 16384)
            {
                resistance = ps2::sub(resistance, ps2_fdiv(float(speed), 600));
                condition = resistance < 2;
                if (condition) resistance = 2;
            }
            const float loss = ps2_fdiv(ps2::mul(float(speed), dt), resistance);
            int32_t beforeDrag = ps2::truncToInt(ps2::sub(float(speed), loss));
            if (beforeDrag >= 20) beforeDrag -= 20;

            // Above 0x5800 only a third of the excess counts towards drag.
            const bool softened = beforeDrag > 22528;
            const int32_t effective = softened ? 22528 + (beforeDrag - 22528) / 3 : beforeDrag;
            const int64_t square = int64_t(effective) * effective;
            const float divisor = guestRead<float>(ram, dragScale);
            const float drag = ps2_fdiv(float(int32_t(square)), divisor);
            s.speed = ps2::truncToInt(ps2::sub(float(beforeDrag), ps2::mul(dt, drag)));
            s.spin = std::min(s.speed, s.spin);
            if (s.speed < 256) s.state = BallState::Dead;
            return {s, dz, beforeDrag, square, divisor, drag, softened, condition,
                    resistance == 0 || divisor == 0};
        }

        // No callback or stop can observe the intermediate stores. Keep all
        // 528-byte frame spills, including the zeroed 12-byte local vector.
        void spill(Guest &g, uint32_t frame)
        {
            auto *c = g.ctx();
            std::array<uint8_t, 32> floats;
            std::array<uint8_t, 128> players;
            std::memcpy(floats.data(), &c->f[20], floats.size());
            std::memcpy(players.data(), &c->r[16], players.size());
            g.write(frame, floats);
            g.write(frame + 32, players);
            g.write128(frame + 160, g.reg128(30));
            g.write64(frame + 176, GPR_U64(c, 31));
            g.write(frame + 216, GPR_U32(c, 5));
            g.write(frame + 220, GPR_U32(c, 4));
            g.write(frame + 512, std::array<uint32_t, 3>{});
        }

        void publishRoll(Guest &g, uint32_t p, const Roll &r)
        {
            auto *c = g.ctx();
            g.write(p, r.next);
            const bool stopped = r.next.state == BallState::Dead;
            SET_GPR_U64(c, 1, stopped);
            SET_GPR_S32(c, 2, r.zSpeed);
            SET_GPR_S32(c, 3, stopped ? int32_t(p + 15) : r.next.speed);
            SET_GPR_S32(c, 4, r.next.speed);
            SET_GPR_S32(c, 5, r.beforeDrag);
            c->lo = uint64_t(int64_t(int32_t(r.square)));
            c->hi = uint64_t(r.square >> 32);
            c->f[0] = std::bit_cast<float>(r.next.speed);
            c->f[1] = float(r.beforeDrag);
            c->f[2] = r.softened ? r.drag : r.dragDivisor;
            c->f[3] = r.softened ? float(int32_t(r.square)) : std::bit_cast<float>(int32_t(r.square));
            c->f_acc = ps2::add(0, c->f[1]);
            c->fcr31 = (c->fcr31 & ~0x800000u) | (r.condition ? 0x800000u : 0);
            if (r.divideByZero) c->fcr31 |= 0x100000;
        }

        struct Wind
        {
            float north;
            int32_t northUnits, eastUnits;
            Bearing direction;
        };

        // 2953D0 measures a horizontal wind vector in thousandths, reversing
        // the second axis to match the pitch bearing convention.
        std::optional<Wind> readWind(const uint8_t *ram)
        {
            const float north = ps2::mul(-1000, guestRead<float>(ram, 0x5A24B4));
            const float east = ps2::mul(1000, guestRead<float>(ram, 0x5A24B0));
            const auto n = ps2::truncToInt(north), e = ps2::truncToInt(east);
            const auto b = bearing(ram, n, e);
            if (!b) return std::nullopt;
            return Wind{north, n, e, *b};
        }

        // Wind vector to a 16-bit direction on the pitch.
        Result windDirection(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t top = GPR_U32(c, 29);
            if (top < 0x1000010 || top > PS2_RAM_SIZE || (top & 15) || !g.linked(pitch))
                return Result::Declined;
            const auto w = readWind(g.rdram());
            if (!w || !g.canCharge(w->direction.reflected, 1)) return Result::Declined;
            g.write64(top - 16, GPR_U64(c, 31));
            c->f[0] = std::bit_cast<float>(w->eastUnits);
            c->f[1] = std::bit_cast<float>(w->northUnits);
            c->f[2] = w->north;
            c->f[3] = -1000;
            SET_GPR_S32(c, 3, std::bit_cast<int32_t>(-1000.0f));
            SET_GPR_S32(c, 4, w->northUnits);
            SET_GPR_S32(c, 5, w->eastUnits);
            g.direct(pitch); // 295410
            publishBearing(g, w->direction);
            SET_GPR_U64(c, 2, uint16_t(w->direction.angle));
            SET_GPR_U64(c, 29, top);
            return finish(g, 0x295420);
        }

        // Wind magnitude byte scaled by 0.3, as a single-precision value.
        Result windStrength(Guest &g)
        {
            auto *c = g.ctx();
            const auto strength = g.read<uint8_t>(0x5A24AC);
            SET_GPR_U64(c, 2, strength);
            SET_GPR_U64(c, 3, 0x3E99999A);
            c->f[1] = 0.3f;
            c->f[0] = ps2::mul(0.3f, float(strength));
            return finish(g, 0x295580);
        }

        // Single-precision square root used to combine horizontal and vertical speeds.
        Result magnitudeRoot(Guest &g)
        {
            g.ctx()->f[0] = FPU_SQRT_S(g.ctx()->f[12]);
            return finish(g, 0x1CD9F4);
        }

        NativeVariant windAngle{0x2953D0, "nativeforecast", windDirection};
        NativeVariant windSpeed{0x295540, "nativeforecast", windStrength};
        NativeVariant root{0x1CD9E0, "nativeforecast", magnitudeRoot};

        struct Flight
        {
            Sample next;
            std::optional<Wind> wind;
            int32_t windStep, combined, unclamped, speedSquared;
            int64_t product;
            float energy, vertical, horizontalDrag;
            bool softened, divideByZero;
        };

        // Airborne predictions end here on the first possible contact with
        // the ground. Let the full integrator decide the bounce from entry.
        std::optional<Flight> fly(const uint8_t *ram, Sample s, float step)
        {
            const float dt = step == 0 ? 1.0f : step;
            const auto speed = s.speed;
            const float verticalTravel = ps2::mul(ps2_fdiv(s.vertical, 256), dt);
            s.y = ps2::add(ps2::add(0, s.y), verticalTravel);
            if (!(s.y <= -28) || (!(s.vertical <= 0) &&
                ps2::sub(-28, ps2_fdiv(ps2::mul(s.vertical, dt), 1024)) <= s.y))
                return std::nullopt;

            if (s.curl)
            {
                const float turn = ps2_fdiv(ps2::mul(ps2::mul(2048, dt), float(speed)),
                                            float(7 * 4096 * s.curl));
                const auto angle = ps2::truncToInt(turn >= 0x1p31f ? ps2::sub(turn, 0x1p31f) : turn);
                const auto delta = uint16_t(angle);
                s.heading = uint16_t(s.curlDirection ? s.heading + delta : s.heading - delta);
            }
            const auto dx = project(ram, uint16_t(s.heading - 0x4000), speed);
            const auto dz = project(ram, s.heading, speed);
            s.x = ps2::add(ps2::add(0, s.x), ps2::mul(dt, ps2_fdiv(float(dx), 256)));
            s.z = ps2::add(ps2::add(0, s.z), ps2::mul(dt, ps2_fdiv(float(dz), 256)));

            std::optional<Wind> wind;
            int32_t windStep = 0;
            bool divideByZero = false;
            if (s.y < -64)
            {
                wind = readWind(ram);
                if (!wind) return std::nullopt;
                const auto ticks = guestRead<uint8_t>(ram, 0x591BE4);
                const float strength = ps2::mul(0.3f, float(guestRead<uint8_t>(ram, 0x5A24AC)));
                divideByZero = ticks == 0;
                windStep = ps2::truncToInt(ps2_fdiv(ps2::mul(256, strength), float(10 * ticks)));
                const auto heading = uint16_t(wind->direction.angle);
                const auto wx = project(ram, uint16_t(heading - 0x4000), windStep);
                const auto wz = project(ram, heading, windStep);
                s.x = ps2::add(ps2::add(0, s.x), ps2::mul(dt, float(wx)));
                s.z = ps2::add(ps2::add(0, s.z), ps2::mul(dt, float(wz)));
            }

            // Spin alters the vertical acceleration before quadratic drag.
            const float liftScale = guestRead<float>(ram, 0x591C00);
            const float spin = float(int32_t(int64_t(s.spin) * speed));
            const float lift = ps2_fdiv(ps2::mul(float(speed), ps2_fdiv(spin, liftScale)), 24576);
            const float vy = ps2::add(s.vertical, ps2::mul(dt, ps2::add(188, lift)));
            const int32_t square = int32_t(int64_t(speed) * speed);
            const float energy = ps2::add(ps2::add(0, float(square)), ps2::mul(vy, vy));
            int32_t combined = ps2::truncToInt(FPU_SQRT_S(energy));
            const bool softened = combined > 22528;
            if (softened) combined -= 9011;
            const int64_t product = int64_t(combined) * speed;
            const float divisor = guestRead<float>(ram, dragScale);
            divideByZero |= liftScale == 0 || divisor == 0;
            const float drag = ps2_fdiv(float(int32_t(product)), divisor);
            const int32_t unclamped = ps2::truncToInt(ps2::sub(float(speed), ps2::mul(dt, drag)));
            s.speed = std::max(0, unclamped);
            const float verticalDrag = ps2_fdiv(ps2::mul(float(combined), vy), divisor);
            s.vertical = ps2::sub(ps2::add(0, vy), ps2::mul(dt, verticalDrag));
            return Flight{s, wind, windStep, combined, unclamped, square, product, energy, vy,
                          drag, softened, divideByZero};
        }

        void publishFlight(Guest &g, uint32_t p, const Flight &f, int32_t speed)
        {
            auto *c = g.ctx();
            g.write(p, f.next);
            SET_GPR_U64(c, 1, !f.softened);
            SET_GPR_S32(c, 2, f.speedSquared);
            SET_GPR_S32(c, 3, f.unclamped);
            SET_GPR_S32(c, 4, f.unclamped);
            SET_GPR_S32(c, 5, speed);
            SET_GPR_S32(c, 6, f.combined);
            c->lo = uint64_t(int64_t(int32_t(f.product)));
            c->hi = uint64_t(f.product >> 32);
            c->f[0] = f.next.vertical;
            c->f[1] = ps2::mul(float(f.combined), f.vertical);
            c->f[2] = float(f.combined);
            c->f[3] = 0;
            c->f[4] = f.horizontalDrag;
            c->f[12] = f.energy;
            c->f_acc = ps2::add(0, f.vertical);
            c->fcr31 |= 0x800000;
            if (f.divideByZero) c->fcr31 |= 0x100000;
        }

    }

    NativeVariant *forecastHelper(uint32_t pc)
    {
        for (auto *v : {&windAngle, &windSpeed, &root})
            if (v->pc == pc) return v;
        return nullptr;
    }

    void addForecastRewrites()
    {
        add({"Pes6Match_WindDirection", "nativeforecast", 0x2953D0, windDirection, false, 40, 2, 16, 1 << 2, {}});
        add({"Pes6Match_WindStrength", "nativeforecast", 0x295540, windStrength, false, 0, 0, 0, 0, {}});
        add({"Pes6Math_MagnitudeRoot", "nativeforecast", 0x1CD9E0, magnitudeRoot, false, 0, 0, 0, 0, {}});
    }

    Result nativeForecastStep(Guest &g)
    {
        auto *c = g.ctx();
        const uint32_t top = GPR_U32(c, 29), ball = g.read<uint32_t>(game::kBallPtr);
        const uint32_t p = ball + scratch;
        static const auto &stationary = *nativeClock(0x285100);
        if (!isForecast(g, ball, top)) return stationary.run(g);
        const auto s = g.read<Sample>(p);
        if (s.state == BallState::Dead) return stationary.run(g);

        static const auto &query = *nativeClock(0x2DCA30);
        static const auto &cosine = *nativeMatch(0xBBB990);
        static const auto &sine = *nativeMatch(0xBBB9C0);
        if (!g.linked(query) || !g.linked(cosine) || !g.linked(sine)) return Result::Declined;

        if (s.state == BallState::Rolling)
        {
            if (!g.canCharge(11, 3)) return Result::Declined;
            const auto result = roll(g.rdram(), s, g.read<float>(ball + offsetof(Pes6Ball, rollResist)), c->f[12]);
            spill(g, top - 528);
            g.backEdges(11);
            g.direct(query);  // 2851BC
            g.direct(cosine); // 2864D0
            g.direct(sine);   // 286508
            publishRoll(g, p, result);
        }
        else if (s.state == BallState::Air)
        {
            if (!g.linked(root)) return Result::Declined;
            const auto f = fly(g.rdram(), s, c->f[12]);
            if (!f) return Result::Declined;
            if (f->wind && (!g.linked(windAngle) || !g.linked(pitch) || !g.linked(windSpeed)))
                return Result::Declined;
            const bool reflected = f->wind && f->wind->direction.reflected;
            if (!g.canCharge(11 + reflected, f->wind ? 9 : 4)) return Result::Declined;
            const auto frame = top - 528;
            spill(g, frame);
            g.backEdges(11);
            g.direct(query);
            g.direct(cosine); // 285630
            g.direct(sine);   // 285680
            if (f->wind)
            {
                g.direct(windAngle); // 2856D0
                g.write64(frame - 16, 0x2856D8);
                g.direct(pitch);     // 295410
                if (reflected) g.backEdges(1);
                g.direct(windSpeed); // 2856D8
                g.write(frame + 192, f->windStep);
                g.direct(cosine);    // 285724
                g.direct(sine);      // 285750
            }
            g.direct(root); // 285FC4
            publishFlight(g, p, *f, s.speed);
        }
        else return Result::Declined;

        SET_GPR_U64(c, 29, top);
        return finish(g, 0x286A58);
    }
}
