// Closed portions of the ball forecast and actor clock. Keep all guest
// pointers as EE offsets, including outgoing arguments in the stack.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <array>
#include <bit>
#include <optional>

namespace pes6::rewrite
{
    namespace
    {
        using game::guestRead;
        using game::Pes6Ball;
        constexpr uint32_t globalBase = 0x3EF370;
        constexpr uint32_t replayWord = globalBase - 21936, bankWord = globalBase - 32420;
        static_assert(globalBase - 32252 == game::kBallPtr);

        Result finish(Guest &g, uint32_t jr)
        {
            g.ctx()->branch_pc = jr;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        void condition(R5900Context *c, bool result)
        {
            c->fcr31 = (c->fcr31 & ~0x800000u) | (result ? 0x800000u : 0);
        }

        int32_t replayFlag(const uint8_t *ram) { return guestRead<int32_t>(ram, replayWord); }

        Result replay(Guest &g)
        {
            auto *c = g.ctx();
            if (GPR_U32(c, 28) != globalBase) return Result::Declined;
            SET_GPR_S32(c, 2, replayFlag(g.rdram()));
            return finish(g, 0x2DCA30);
        }
        NativeVariant replayReader{0x2DCA30, "nativeball", replay};

        struct Rest
        {
            int32_t speed;
            float vertical, height;
        };

        // 285100, state zero in ordinary time. All coordinates except y,
        // including the spin and curl held for a future kick, are unchanged.
        std::optional<Rest> restingBall(const uint8_t *ram, uint32_t state)
        {
            if (guestRead<game::BallState>(ram, state) != game::BallState::Dead || replayFlag(ram))
                return std::nullopt;
            return Rest{0, 0.0f, -28.0f};
        }

        using SavedPlayers = std::array<uint8_t, 128>;
        static_assert(sizeof(SavedPlayers) == 8 * 16);
        SavedPlayers preserved(const R5900Context *c)
        {
            SavedPlayers copy;
            std::memcpy(copy.data(), &c->r[16], copy.size());
            return copy;
        }

        // At entry the forecast caller already has its arguments in place.
        // No stops for the eleven zero-fill branches or the replay query.
        void applyRest(Guest &g, Rest rest)
        {
            auto *c = g.ctx();
            const auto top = GPR_U32(c, 29), frame = top - 528;
            std::array<float, 8> floats;
            std::memcpy(floats.data(), &c->f[20], sizeof(floats));
            g.write(frame, floats);
            g.write(frame + 32, preserved(c));
            g.write128(frame + 160, g.reg128(30));
            g.write64(frame + 176, GPR_U64(c, 31));
            g.write(frame + 216, GPR_U32(c, 5));
            g.write(frame + 220, GPR_U32(c, 4));
            g.write(frame + 512, std::array<uint32_t, 3>{});
            g.backEdges(11);
            g.direct(replayReader);
            c->f[0] = 0;
            condition(c, FPU_C_EQ_S(0.0f, FPU_MOV_S(c->f[12])));
            SET_GPR_U64(c, 2, 0);
            SET_GPR_S32(c, 3, std::bit_cast<int32_t>(rest.height));
            SET_GPR_U64(c, 4, 0);
            SET_GPR_U64(c, 29, top);
            g.write(GPR_U32(c, 6), rest.speed);
            g.write(GPR_U32(c, 7), rest.vertical);
            g.write(GPR_U32(c, 9), rest.height);
        }

        Result integrate(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t top = GPR_U32(c, 29);
            if (GPR_U32(c, 28) != globalBase || top < 0x1000210 || top > PS2_RAM_SIZE - 32 ||
                (top & 15) || !g.linked(replayReader)) return Result::Declined;
            // Keep the writes and the state byte disjoint from the frame.
            for (int i : {5, 6, 7, 9})
            {
                const auto p = GPR_U32(c, i);
                if (p < 0x100000 || p > 0xFFFFFC) return Result::Declined;
            }
            const auto rest = restingBall(g.rdram(), GPR_U32(c, 5));
            if (!rest || !g.canCharge(11, 1)) return Result::Declined;
            applyRest(g, *rest);
            return finish(g, 0x286A58);
        }
        NativeVariant physics{0x285100, "nativeball", integrate};

        // Private integrator state at ball+1440. +12..13 are padding.
        struct Sample
        {
            int32_t spin, speed;
            float vertical;
            uint16_t curl;
            uint8_t curlDirection, state;
            uint16_t heading, pad;
            float x, y, z;
        };
        static_assert(offsetof(Sample, vertical) == 8 && offsetof(Sample, curl) == 12);
        static_assert(offsetof(Sample, state) == 15 && offsetof(Sample, heading) == 16);
        static_assert(offsetof(Sample, x) == 20 && sizeof(Sample) == 32);
        constexpr uint32_t scratch = 0x1440;
        struct Forecast
        {
            uint8_t live[0xFC];
            int32_t speed[224];
            float x[224], y[224], z[224];
            uint16_t heading[224];
            int32_t vertical[224];
            uint8_t gap[4];
            Sample current;
        };
        static_assert(offsetof(Forecast, x) == 0x47C && offsetof(Forecast, y) == 0x7FC);
        static_assert(offsetof(Forecast, z) == 0xB7C && offsetof(Forecast, heading) == 0xEFC);
        static_assert(offsetof(Forecast, vertical) == 0x10BC && offsetof(Forecast, current) == scratch);

        Sample seed(const uint8_t *ram, uint32_t ball)
        {
            return {guestRead<int32_t>(ram, ball + offsetof(Pes6Ball, spin)),
                    guestRead<int32_t>(ram, ball + offsetof(Pes6Ball, speed)),
                    guestRead<float>(ram, ball + offsetof(Pes6Ball, vy)),
                    guestRead<uint16_t>(ram, ball + offsetof(Pes6Ball, curl)),
                    guestRead<uint8_t>(ram, ball + offsetof(Pes6Ball, curlDir)),
                    guestRead<uint8_t>(ram, ball + offsetof(Pes6Ball, state)),
                    guestRead<uint16_t>(ram, ball + offsetof(Pes6Ball, dir)),
                    guestRead<uint16_t>(ram, ball + scratch + offsetof(Sample, pad)),
                    guestRead<float>(ram, ball + 16), guestRead<float>(ram, ball + 20),
                    guestRead<float>(ram, ball + 24)};
        }

        // 284EA0. Use the same typed integrator for the dead part of a
        // forecast. A moving ball, hook or approaching deadline takes the
        // real checkpoint with a complete live frame.
        Result forecast(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t top = GPR_U32(c, 29), ball = g.read<uint32_t>(game::kBallPtr);
            if ((top & 15) || top < 0x10002C0 || top > PS2_RAM_SIZE ||
                GPR_U32(c, 28) != globalBase || GPR_U64(c, 4) > 224 ||
                ball < 0x400000 || ball > 0x1000000 - sizeof(Forecast) ||
                !Guest::isPlainRam(g.read<uint32_t>(bankWord), 4)) return Result::Declined;

            const uint32_t sp = top - 176, state = ball + scratch, count = GPR_U32(c, 4);
            g.write64(sp + 160, GPR_U64(c, 31));
            g.write(sp + 32, preserved(c));
            SET_GPR_U64(c, 29, sp);
            SET_GPR_U64(c, 23, count);
            SET_GPR_U64(c, 20, 0);
            SET_GPR_U64(c, 1, count != 0);
            const auto initial = seed(g.rdram(), ball);
            g.write(state, initial);
            c->f[0] = initial.vertical;
            SET_GPR_U64(c, 4, ball);
            SET_GPR_U64(c, 3, ball);
            constexpr uint32_t columns[] = {offsetof(Forecast, x), offsetof(Forecast, heading),
                offsetof(Forecast, vertical), offsetof(Forecast, speed), 0, offsetof(Forecast, y), offsetof(Forecast, z)};
            for (int i : {0, 1, 2, 3, 5, 6}) SET_GPR_U64(c, 16 + i, ball + columns[i]);
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto bank = g.read<uint32_t>(bankWord);
                if (!Guest::isPlainRam(bank, 4)) return g.continueInOriginal(0x284F78);
                const std::array<uint64_t, 4> extra{state, state + 12, state + 14, 0};
                g.write(sp, extra);
                SET_GPR_U64(c, 2, bank);
                SET_GPR_U64(c, 3, state + 12);
                SET_GPR_U64(c, 4, 1);
                SET_GPR_U64(c, 5, state + 15);
                SET_GPR_U64(c, 6, state + 4);
                SET_GPR_U64(c, 7, state + 8);
                SET_GPR_U64(c, 8, state + 20);
                SET_GPR_U64(c, 9, state + 24);
                SET_GPR_U64(c, 10, state + 28);
                SET_GPR_U64(c, 11, state + 16);
                c->f[0] = g.read<float>(bank);
                c->f[1] = 1.0f;
                c->f[12] = ps2::mul(1.0f, c->f[0]);
                const auto rest = restingBall(g.rdram(), state + offsetof(Sample, state));
                if (rest && g.linked(physics) && g.linked(replayReader) && g.canCharge(11, 2))
                {
                    g.direct(physics);
                    SET_GPR_U64(c, 31, 0x284FD0);
                    applyRest(g, *rest);
                }
                else
                {
                    c->branch_pc = 0x284FC8;
                    c->in_delay_slot = false;
                    if (!g.call(physics.pc, 0x284FC8)) return Result::Resumed;
                    if (g.read<uint32_t>(game::kBallPtr) != ball || GPR_U32(c, 28) != globalBase)
                        return g.continueInOriginal(0x284FD0);
                }

                const auto step = g.read<Sample>(state);
                g.write(GPR_U32(c, 17), step.heading);
                g.write(GPR_U32(c, 19), step.speed);
                g.write(GPR_U32(c, 18), ps2::truncToInt(step.vertical));
                g.write(GPR_U32(c, 16), step.x);
                g.write(GPR_U32(c, 21), step.y);
                g.write(GPR_U32(c, 22), step.z);
                c->f[0] = step.z;
                SET_GPR_U64(c, 4, ball);
                SET_GPR_U64(c, 20, i + 1);
                SET_GPR_U64(c, 3, i + 1 < count);
                for (int j : {0, 1, 2, 3, 5, 6})
                    SET_GPR_U64(c, 16 + j, ball + columns[j] + (i + 1) * (j == 1 ? 2 : 4));
                if (i + 1 < count)
                {
                    c->branch_pc = 0x285040;
                    c->in_delay_slot = false;
                    if (g.backEdge(0x284F78)) return Result::Resumed;
                }
            }
            const auto saved = g.read<SavedPlayers>(sp + 32);
            std::memcpy(&c->r[16], saved.data(), saved.size());
            SET_GPR_U64(c, 31, g.read<uint64_t>(sp + 160));
            SET_GPR_U64(c, 29, top);
            return finish(g, 0x28506C);
        }

        // The part of an actor consumed by the two clip clocks.
        struct Actor
        {
            uint32_t owner, descriptor;
            uint8_t pad08[32];
            float step;
            uint8_t pad2C[4];
            uint16_t motion, pad32, tick, pad36;
            float frame;
            uint8_t pad3C[16], blend, pad4D[3], changed, reset;
        };
        static_assert(offsetof(Actor, descriptor) == 4 && offsetof(Actor, step) == 0x28);
        static_assert(offsetof(Actor, motion) == 0x30 && offsetof(Actor, tick) == 0x34);
        static_assert(offsetof(Actor, frame) == 0x38 && offsetof(Actor, blend) == 0x4C);
        static_assert(offsetof(Actor, changed) == 0x50 && offsetof(Actor, reset) == 0x51);

        struct Clip { uint8_t flags, start, end; };
        static_assert(sizeof(Clip) == 3 && offsetof(Clip, end) == 2);
        struct Bank
        {
            const uint8_t *ram;
            uint32_t base;
            std::optional<uint32_t> descriptor(uint32_t motion) const
            {
                if (motion > UINT16_MAX || !Guest::isPlainRam(base, 0x1790 + motion * 4)) return std::nullopt;
                return guestRead<uint32_t>(ram, base + 0x178C + motion * 4);
            }
        };

        Result descriptor(Guest &g)
        {
            auto *c = g.ctx();
            if (GPR_U32(c, 28) != globalBase) return Result::Declined;
            const Bank bank{g.rdram(), g.read<uint32_t>(bankWord)};
            const auto clip = bank.descriptor(GPR_U32(c, 4));
            if (!clip) return Result::Declined;
            SET_GPR_U64(c, 3, bank.base);
            SET_GPR_S32(c, 2, *clip);
            return finish(g, 0x20831C);
        }
        NativeVariant clipReader{0x208310, "nativeclip", descriptor};

        struct Advance
        {
            uint16_t tick;
            float frame;
            bool within, negative;
        };
        Advance advanceFrame(const Actor &actor, float length, bool loop)
        {
            auto frame = ps2::add(actor.frame, actor.step);
            uint16_t tick = actor.tick + 1;
            if (FPU_C_OLE_S(length, ps2::add(0.001f, frame)))
            {
                frame = loop ? ps2::sub(frame, length) : length;
                if (loop && FPU_C_OLT_S(frame, 0.0f)) frame = 0;
                tick = 0x7FFF;
            }
            return {tick, frame, FPU_C_OLE_S(frame, length), FPU_C_OLT_S(frame, 0.0f)};
        }

        // 209830. A blend can call 207360 and replace the clip. Admit the
        // no-blend path only, with disjoint inputs and an exact JAL budget.
        Result advanceClip(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t p = GPR_U32(c, 4), top = GPR_U32(c, 29);
            if ((top & 15) || top < 0x1000020 || top > PS2_RAM_SIZE || GPR_U32(c, 28) != globalBase ||
                !Guest::isPlainRam(p, sizeof(Actor)) || p + sizeof(Actor) > top - 32 ||
                !g.linked(clipReader)) return Result::Declined;
            const auto actor = g.read<Actor>(p);
            if (actor.blend) return Result::Declined;
            const Bank bank{g.rdram(), g.read<uint32_t>(bankWord)};
            const auto clip = bank.descriptor(actor.motion);
            const uint32_t index = 4 * actor.motion;
            if (!clip || !Guest::isPlainRam(*clip, 1) || !Guest::isPlainRam(bank.base, 0x2FDC + index))
                return Result::Declined;
            // None of the live bank reads may alias the spill or actor stores.
            const auto disjoint = [=](uint32_t a) {
                return a + 4 <= top - 32 && (a + 4 <= p || a >= p + sizeof(Actor));
            };
            if (!disjoint(bankWord) || !disjoint(bank.base + 0x178C + index) ||
                !disjoint(bank.base + 0x2FD8 + index) || !disjoint(*clip)) return Result::Declined;
            const float length = ps2::fromInt(g.read<int32_t>(bank.base + 0x2FD8 + index));
            const bool stopped = FPU_C_EQ_S(actor.step, 0.0f);
            const auto next = advanceFrame(actor, length, g.read<uint8_t>(*clip) & 1);
            const bool reset = !stopped && (!next.within || next.negative);
            if (!g.canCharge(reset, 1)) return Result::Declined;

            g.write64(top - 16, GPR_U64(c, 31));
            g.write128(top - 32, g.reg128(16));
            g.direct(clipReader);
            SET_GPR_U64(c, 29, top);
            SET_GPR_S32(c, 2, *clip);
            if (actor.descriptor != *clip) g.write(p + offsetof(Actor, descriptor), *clip);
            if (stopped)
            {
                SET_GPR_S32(c, 3, actor.descriptor);
                SET_GPR_U64(c, 4, actor.motion);
                c->f[0] = 0;
                c->f[1] = actor.step;
                condition(c, true);
            }
            else
            {
                SET_GPR_U64(c, 3, bank.base + index);
                SET_GPR_U64(c, 4, index);
                SET_GPR_U64(c, 5, 0);
                c->f[2] = length;
                c->f[1] = next.frame;
                c->f[0] = next.within ? 0.0f : length;
                condition(c, next.within && next.negative);
                g.write<uint8_t>(p + offsetof(Actor, reset), 0);
                g.write<uint16_t>(p + offsetof(Actor, tick), reset ? 0 : next.tick);
                g.write(p + offsetof(Actor, frame), reset ? 0.0f : next.frame);
                if (reset) g.backEdges(1);
            }
            return finish(g, 0x2099F0);
        }

        struct Clamp
        {
            bool tested, earlier, start, beforeEnd;
            float threshold;
            uint32_t edges;
        };
        Clamp bounds(const Actor &actor, Clip clip, float rate)
        {
            const bool first = actor.tick == 0x7FFF;
            const bool tested = !first && !actor.blend && !actor.reset;
            const float threshold = tested ? ps2_fdiv(actor.step, rate) : 0;
            const bool earlier = tested && FPU_C_OLT_S(actor.frame, threshold);
            const bool start = first || (earlier && !actor.changed);
            const bool beforeEnd = FPU_C_OLT_S(actor.frame, float(2 * clip.end));
            return {tested, earlier, start, beforeEnd, threshold, uint32_t(!start || first) + uint32_t(start && (clip.flags & 1))};
        }

        Result clampClip(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t p = GPR_U32(c, 4);
            if (GPR_U32(c, 28) != globalBase || !Guest::isPlainRam(p, sizeof(Actor))) return Result::Declined;
            const auto actor = g.read<Actor>(p);
            const auto clock = g.read<uint32_t>(bankWord);
            if (!Guest::isPlainRam(clock, 4) || !Guest::isPlainRam(actor.descriptor, sizeof(Clip)))
                return Result::Declined;
            const float rate = g.read<float>(clock);
            const auto clip = g.read<Clip>(actor.descriptor);
            const auto step = bounds(actor, clip, rate);
            if (step.edges && !g.canCharge(step.edges)) return Result::Declined;
            g.backEdges(step.edges);
            if (step.tested)
            {
                c->f[2] = actor.step;
                c->f[1] = step.threshold;
                c->f[0] = actor.frame;
                if (rate == 0) c->fcr31 |= 0x100000u;
                condition(c, step.earlier);
            }
            if (step.start)
            {
                SET_GPR_U64(c, 5, actor.descriptor);
                SET_GPR_U64(c, 3, (clip.flags & 1) ? 1 : clip.start);
                if (clip.flags & 1)
                {
                    g.write<float>(p + offsetof(Actor, frame), 0);
                    return finish(g, 0x207CFC);
                }
                if (!clip.start) return finish(g, 0x207CFC);
            }
            else
            {
                SET_GPR_U64(c, 6, actor.descriptor);
                SET_GPR_U64(c, 5, clip.end);
                SET_GPR_U64(c, 3, 2 * clip.end);
                c->f[1] = actor.frame;
                c->f[0] = float(2 * clip.end);
                condition(c, step.beforeEnd);
                if (step.beforeEnd) return finish(g, 0x207CFC);
                SET_GPR_U64(c, 3, clip.start);
                SET_GPR_U64(c, 1, clip.start < clip.end);
                if (clip.start >= clip.end) return finish(g, 0x207CFC);
            }
            SET_GPR_U64(c, 3, 2 * clip.start);
            c->f[0] = float(2 * clip.start);
            g.write(p + offsetof(Actor, frame), c->f[0]);
            return finish(g, 0x207CFC);
        }
    }

    NativeVariant *nativeClock(uint32_t pc)
    {
        static NativeVariant variants[] = {
            {0x284EA0, "nativeball", forecast},
            {0x209830, "nativeclip", advanceClip},
            {0x207BE0, "nativeclip", clampClip},
        };
        for (auto *v : {&physics, &replayReader, &clipReader}) if (v->pc == pc) return v;
        for (auto &v : variants) if (v.pc == pc) return &v;
        return nullptr;
    }
}
