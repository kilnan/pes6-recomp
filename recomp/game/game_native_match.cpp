// Fixed-point geometry, player distances and availability. Keep the squad
// layout and predicate shared with the original BDB730 experiment.
#include "game_native_roster.cpp"
#include "ps2_math.h"

#include <algorithm>
#include <bit>
#include <optional>

namespace pes6::rewrite
{
    namespace
    {
        using game::MatchPlayer;
        using game::guestRead;

        struct Point { float x, z; };
        struct Delta { int32_t x, z; };

        Point position(const uint8_t *ram, uint32_t player)
        {
            return {guestRead<float>(ram, player + offsetof(MatchPlayer, posX)),
                    guestRead<float>(ram, player + offsetof(MatchPlayer, posZ))};
        }

        Delta offset(Point from, Point to)
        {
            return {ps2::truncToInt(ps2::sub(to.x, from.x)), ps2::truncToInt(ps2::sub(to.z, from.z))};
        }

        struct Bearing
        {
            int32_t angle, tableAngle;
            uint32_t axis, octant, major, ratio, remainder;
            bool reflected;
        };

        // 1CD6B0. Reduce the pitch delta to an octant. The normal playing
        // range needs at most one backward edge. Defer the scaling loop,
        // INT_MIN, and modified jump tables before changing any guest state.
        std::optional<Bearing> bearing(const uint8_t *ram, int32_t north, int32_t east)
        {
            const uint32_t x = east < 0 ? 0u - uint32_t(east) : uint32_t(east);
            const uint32_t y = north < 0 ? 0u - uint32_t(north) : uint32_t(north);
            const uint32_t major = std::max(x, y), minor = std::min(x, y);
            if (major == 0) return Bearing{};
            if (major > INT32_MAX || minor >= 0x800000) return std::nullopt;
            const bool steep = y > x;
            const uint32_t octant = east < 0 ? (north < 0 ? 4 + steep : 3 - steep)
                                             : (north < 0 ? 7 - steep : unsigned(steep));
            constexpr uint32_t targets[] = {0x1CD7C8, 0x1CD7D4, 0x1CD7E8, 0x1CD7F8,
                                            0x1CD80C, 0x1CD820, 0x1CD834};
            if (octant < 7 && guestRead<uint32_t>(ram, 0x3D2880 + 4 * octant) != targets[octant])
                return std::nullopt;
            const uint32_t numerator = minor << 8, ratio = numerator / major;
            const int32_t sample = guestRead<int16_t>(ram, 0x3D2670 + 2 * ratio);
            const int32_t axis = int32_t((octant + 1) / 2) * 16384;
            const int32_t direction = (octant & 1) ? axis - sample : axis + sample;
            return Bearing{octant == 7 ? int32_t(uint16_t(direction)) : direction, sample,
                           uint32_t(axis), octant, major, ratio, numerator % major, east < 0 || north < 0};
        }

        void publishBearing(Guest &g, const Bearing &b)
        {
            auto *c = g.ctx();
            if (b.reflected) g.backEdges(1);
            SET_GPR_S32(c, 2, b.angle);
            SET_GPR_U64(c, 6, b.octant);
            SET_GPR_U64(c, 1, b.major != 0 && b.octant < 7);
            if (!b.major) return; // identical points preserve v1 and HI/LO
            SET_GPR_U64(c, 3, (b.octant & 1) ? b.axis : 0x3D2880);
            SET_GPR_S32(c, 4, b.tableAngle);
            SET_GPR_U64(c, 5, b.major);
            c->lo = b.ratio;
            c->hi = b.remainder;
        }

        Result finish(Guest &g, uint32_t jr)
        {
            g.ctx()->branch_pc = jr;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        Result pitchBearing(Guest &g)
        {
            auto *c = g.ctx();
            const auto north = GPR_S32(c, 4), east = GPR_S32(c, 5);
            if (GPR_U64(c, 4) != uint64_t(int64_t(north)) || GPR_U64(c, 5) != uint64_t(int64_t(east)))
                return Result::Declined;
            const auto result = bearing(g.rdram(), north, east);
            if (!result || (result->reflected && !g.canCharge(1))) return Result::Declined;
            publishBearing(g, *result);
            return finish(g, 0x1CD85C);
        }

        NativeVariant pitch{0x1CD6B0, "nativepitch", pitchBearing};
        NativeVariant roster{0xBDB730, "nativeroster", nativeRoster};

        // An angle wrapper stores its incoming ra below sp. The callee
        // has no frame and preserves ra. The wrapper masks its return.
        void angleResult(Guest &g, Delta d, const Bearing &b, uint64_t savedRa)
        {
            auto *c = g.ctx();
            g.write64(GPR_U32(c, 29) - 16, savedRa);
            c->f[0] = std::bit_cast<float>(d.x);
            c->f[1] = std::bit_cast<float>(d.z);
            g.direct(pitch);
            publishBearing(g, b);
            if (!b.major)
            {
                SET_GPR_U64(c, 4, 0);
                SET_GPR_U64(c, 5, 0);
            }
            SET_GPR_U64(c, 2, uint16_t(b.angle));
            SET_GPR_U64(c, 29, GPR_U32(c, 29));
            SET_GPR_U64(c, 31, savedRa);
        }

        template<bool playerSource>
        Result angle(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = GPR_U32(c, 4), top = GPR_U32(c, 29);
            if ((top & 15) || top < 0x1000010 || top > PS2_RAM_SIZE || !g.linked(pitch))
                return Result::Declined;
            Point from{c->f[12], c->f[13]}, to{c->f[14], c->f[15]};
            if constexpr (playerSource)
            {
                if (!Guest::isPlainRam(player, sizeof(MatchPlayer)) || player + sizeof(MatchPlayer) > top - 16)
                    return Result::Declined;
                to = from;
                from = position(g.rdram(), player);
            }
            const auto d = offset(from, to);
            const auto b = bearing(g.rdram(), int32_t(0u - uint32_t(d.z)), d.x);
            if (!b || !g.canCharge(b->reflected, 1)) return Result::Declined;
            angleResult(g, d, *b, GPR_U64(c, 31));
            return finish(g, playerSource ? 0x9B34B8 : 0x9B34F0);
        }

        NativeVariant playerAngle{0x9B3480, "nativepitch", angle<true>};

        // 9B33A0. The first square is signed, the second is an unsigned
        // multiply-add. The distinction is observable in the high product.
        struct PointDistance { float dx; Delta whole; uint64_t square; };
        PointDistance distanceTo(Point player, Delta target)
        {
            const float dx = ps2::sub(player.x, ps2::fromInt(target.x));
            const float dz = ps2::sub(player.z, ps2::fromInt(target.z));
            const Delta whole{ps2::truncToInt(dx), ps2::truncToInt(dz)};
            const int64_t x = whole.x;
            const uint64_t z = uint32_t(whole.z);
            return {dx, whole, uint64_t(x * x) + z * z};
        }

        void publishDistance(R5900Context *c, Point player, Delta target)
        {
            const auto d = distanceTo(player, target);
            c->f[0] = std::bit_cast<float>(d.whole.z);
            c->f[1] = std::bit_cast<float>(d.whole.x);
            c->f[2] = d.dx;
            c->f[3] = player.x;
            c->lo = uint64_t(int64_t(int32_t(d.square)));
            c->hi = uint64_t(int64_t(int32_t(d.square >> 32)));
            SET_GPR_U64(c, 2, c->lo);
            SET_GPR_S32(c, 3, d.whole.z);
        }

        Result distance(Guest &g)
        {
            auto *c = g.ctx();
            const auto player = GPR_U32(c, 4);
            if (!Guest::isPlainRam(player, sizeof(MatchPlayer))) return Result::Declined;
            publishDistance(c, position(g.rdram(), player), {GPR_S32(c, 5), GPR_S32(c, 6)});
            return finish(g, 0x9B33DC);
        }
        NativeVariant pointDistance{0x9B33A0, "nativepitch", distance};

        struct Turn { uint32_t units; bool forward; };
        Turn shortest(uint16_t from, uint16_t to)
        {
            const uint32_t diff = uint16_t(to - from);
            return {std::min(diff, 65536 - diff), diff <= 32768};
        }

        template<bool coarse>
        Result headingGap(Guest &g)
        {
            auto *c = g.ctx();
            const uint16_t to = GPR_U32(c, 5);
            const auto turn = shortest(uint16_t(GPR_U32(c, 4)), to);
            SET_GPR_U64(c, 5, to);
            SET_GPR_U64(c, 1, turn.forward);
            SET_GPR_U64(c, 2, coarse ? turn.units >> 8 : turn.units);
            SET_GPR_U64(c, 3, coarse && !turn.forward ? turn.units : 65536);
            return finish(g, coarse ? 0x9B30F8 : 0x9B30A0);
        }

        struct Projection { uint32_t offset; int64_t product; };
        Projection component(const uint8_t *ram, uint16_t phase, int32_t magnitude)
        {
            const uint32_t index = 2u * (phase >> 7);
            return {index, int64_t(magnitude) * guestRead<int16_t>(ram, 0xCB16C0 + index)};
        }

        template<bool cosine>
        Result projected(Guest &g)
        {
            auto *c = g.ctx();
            const uint16_t phase = GPR_U32(c, 4) - (cosine ? 0x4000u : 0);
            const Projection p = component(g.rdram(), phase, GPR_S32(c, 5));
            c->lo = uint64_t(int64_t(int32_t(p.product)));
            c->hi = uint64_t(p.product >> 32);
            SET_GPR_U64(c, 3, p.offset);
            SET_GPR_S32(c, 2, int32_t(p.product) >> 12);
            return finish(g, cosine ? 0xBBB9B8 : 0xBBB9E0);
        }

        struct Eligibility { Availability status; uint32_t teamOffset; uint8_t action; };

        std::optional<Eligibility> eligibility(const uint8_t *ram, uint32_t player)
        {
            if (player < game::kMatchPlayers || player > game::kMatchPlayers + 22 * sizeof(MatchPlayer) ||
                guestRead<uint8_t>(ram, 0x591C09) == 5) return std::nullopt;
            const auto info = guestRead<uint32_t>(ram, player + offsetof(MatchPlayer, info));
            const auto team = guestRead<uint8_t>(ram, player + offsetof(MatchPlayer, team));
            const auto slot = guestRead<uint8_t>(ram, player + offsetof(MatchPlayer, slot));
            if (info < 0x100000 || info >= 0x1000000 - 0x2C || team > 1 || slot >= slotsPerTeam)
                return std::nullopt;
            const uint32_t teamOffset = team * slotsPerTeam * sizeof(SquadRecord);
            const uint32_t row = squadBase + teamOffset + slot * sizeof(SquadRecord);
            return Eligibility{availability(guestRead<uint8_t>(ram, info + 0x2C) == 1, {ram, row}),
                               teamOffset, guestRead<uint8_t>(ram, player + offsetof(MatchPlayer, actionClass))};
        }

        // BDB8B0 adds an action-class gate and saves one more register.
        void publishRoster(Guest &g, const Eligibility &row, bool onPitch)
        {
            auto *c = g.ctx();
            const auto top = GPR_U32(c, 29);
            g.write64(top - 16, GPR_U64(c, 31));
            if (onPitch) g.write128(top - 32, g.reg128(18));
            g.write128(top - (onPitch ? 48 : 32), g.reg128(17));
            g.write128(top - (onPitch ? 64 : 48), g.reg128(16));
            if (row.status != Availability::Inactive)
            {
                const uint32_t field = row.status == Availability::NotSelected ? offsetof(SquadRecord, selected)
                                     : row.status == Availability::Excluded ? offsetof(SquadRecord, excluded)
                                     : offsetof(SquadRecord, unavailable);
                SET_GPR_U64(c, 4, squadBase + field);
                SET_GPR_U64(c, 5, row.teamOffset >> 8);
                SET_GPR_U64(c, 3, squadBase + field + row.teamOffset);
            }
            const bool active = row.status == Availability::Active;
            if (onPitch && active) SET_GPR_U64(c, 3, row.action);
            SET_GPR_U64(c, 2, active && (!onPitch || row.action != 255));
            SET_GPR_U64(c, 29, top);
        }

        Result onPitch(Guest &g)
        {
            const auto top = g.sp();
            if (top < 0x1000040 || top > PS2_RAM_SIZE || (top & 15)) return Result::Declined;
            const auto row = eligibility(g.rdram(), g.reg(4));
            if (!row) return Result::Declined;
            publishRoster(g, *row, true);
            return finish(g, 0xBDBA50);
        }

        // The distances section of MatchPlayer, relative to +10C.
        struct Nearby
        {
            uint16_t ball, pad;
            uint32_t square, range;
            struct Goal { uint16_t heading, pad; uint32_t square; } goal[2];
            uint16_t direction[24];
            uint32_t distance[23];
            uint8_t ids[22];
        };
        constexpr uint32_t nearBase = 0x10C;
        static_assert(nearBase + offsetof(Nearby, goal) == 0x118 && sizeof(Nearby::Goal) == 8);
        static_assert(nearBase + offsetof(Nearby, direction) == 0x128);
        static_assert(nearBase + offsetof(Nearby, distance) == 0x158);
        static_assert(nearBase + offsetof(Nearby, ids) == 0x1B4);

        struct Range
        {
            float dz, zSquare, square;
            int32_t truncated;
            bool high;
        };

        // Unlike distanceTo(), player-to-player range is rounded only
        // after adding the two squares, with a split unsigned conversion.
        Range rangeBetween(Point p, Point q)
        {
            const float dx = ps2::sub(p.x, q.x), dz = ps2::sub(p.z, q.z);
            const float zSquare = ps2::mul(dz, dz);
            const float square = ps2::add(zSquare, ps2::mul(dx, dx));
            constexpr float split = 2147483648.0f;
            const bool high = FPU_C_OLE_S(split, square);
            return {dz, zSquare, square, ps2::truncToInt(high ? ps2::sub(square, split) : square), high};
        }

        // Stable distance order. The swap and non-final iteration both
        // branch backwards. Retain the last comparison even across a
        // sentinel-only second team (a0 and a1 survive that case).
        struct Order
        {
            uint8_t ids[22];
            uint32_t edges = 19; // nine pass transitions per team plus the team switch
            uint8_t left = 0, right = 0;
            uint32_t leftDistance = 0;
            bool compared = false, swapped = false;
        };

        Order orderByRange(const uint8_t *ram, uint32_t player)
        {
            Order order;
            const auto base = player + nearBase;
            const auto square = [=](uint8_t id) {
                return guestRead<uint32_t>(ram, base + offsetof(Nearby, distance) + id * 4);
            };
            for (unsigned i = 0; i < 22; ++i)
                order.ids[i] = guestRead<uint8_t>(ram, base + offsetof(Nearby, ids) + i);
            for (unsigned side : {0u, 11u})
                for (unsigned end = 10; end; --end)
                    for (unsigned i = 0; i < end; ++i)
                    {
                        auto &a = order.ids[side + i], &b = order.ids[side + i + 1];
                        order.right = b;
                        if (b == 255) break;
                        order.compared = true;
                        order.left = a;
                        order.leftDistance = square(a);
                        order.swapped = square(b) < order.leftDistance;
                        if (order.swapped)
                        {
                            std::swap(a, b);
                            ++order.edges;
                        }
                        if (i + 1 < end) ++order.edges;
                    }
            return order;
        }

        // Adapter for 973EC0. A call or back edge outside the budget sees
        // exactly the current arguments, saved frame and ABI scratch lanes.
        struct Proximity
        {
            Guest &g;
            R5900Context *c;
            uint32_t player;
            uint32_t base;
            void word(int reg, uint32_t value) { SET_GPR_S32(c, reg, value); }
            void move(int reg, uint64_t value) { SET_GPR_U64(c, reg, value); }
            bool back(uint32_t branch, uint32_t label)
            {
                c->branch_pc = branch;
                c->in_delay_slot = false;
                return g.backEdge(label);
            }
            bool call(uint32_t target, uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }
            bool direction(Point to, uint32_t site)
            {
                move(4, GPR_U64(c, 16));
                c->f[12] = to.x;
                c->f[13] = to.z;
                if (g.linked(playerAngle) && g.linked(pitch))
                {
                    const auto d = offset(position(g.rdram(), player), to);
                    const auto b = bearing(g.rdram(), int32_t(0u - uint32_t(d.z)), d.x);
                    if (b && g.canCharge(b->reflected, 2))
                    {
                        g.direct(playerAngle);
                        angleResult(g, d, *b, site + 8);
                        return true;
                    }
                }
                return call(playerAngle.pc, site);
            }
            bool square(Delta target, uint32_t site)
            {
                move(4, GPR_U64(c, 16));
                word(5, target.x);
                word(6, target.z);
                if (!g.linked(pointDistance) || !g.canCharge(0, 1)) return call(pointDistance.pc, site);
                g.direct(pointDistance);
                word(31, site + 8);
                publishDistance(c, position(g.rdram(), player), target);
                return true;
            }
            bool available(uint32_t other)
            {
                word(4, other);
                if (g.linked(roster))
                {
                    const auto row = eligibility(g.rdram(), other);
                    if (row && g.canCharge(0, 1))
                    {
                        g.direct(roster);
                        word(31, 0x9740A8);
                        publishRoster(g, *row, false);
                        return true;
                    }
                }
                return call(roster.pc, 0x9740A0);
            }

            bool addPlayer(uint32_t other, uint32_t list, uint32_t count)
            {
                const auto id = g.read<uint8_t>(other);
                word(3, id);
                word(2, list + count);
                g.write(list + count + nearBase + offsetof(Nearby, ids), id);
                const auto p = position(g.rdram(), player), q = position(g.rdram(), other);
                c->f[3] = p.z;
                c->f[2] = ps2::sub(p.z, q.z);
                const int32_t north = ps2::truncToInt(c->f[2]), east = ps2::truncToInt(ps2::sub(q.x, p.x));
                c->f[1] = std::bit_cast<float>(north);
                c->f[0] = std::bit_cast<float>(east);
                word(4, north);
                word(5, east);
                word(19, count + 1);
                const auto b = bearing(g.rdram(), north, east);
                if (b && g.linked(pitch) && g.canCharge(b->reflected, 1))
                {
                    g.direct(pitch);
                    word(31, 0x9740F4);
                    publishBearing(g, *b);
                }
                else if (!call(pitch.pc, 0x9740EC)) return false;
                g.write<uint16_t>(base + offsetof(Nearby, direction) + 2 * g.read<uint8_t>(other), GPR_U32(c, 2));

                const auto now = position(g.rdram(), player);
                const auto d = rangeBetween(now, position(g.rdram(), other));
                c->f[4] = now.z;
                c->f[3] = d.dz;
                c->f[2] = now.x;
                c->f[1] = d.square;
                c->f[0] = std::bit_cast<float>(d.truncated);
                FPU_SET_ACC(c, d.zSquare);
                c->fcr31 = (c->fcr31 & ~0x800000u) | (d.high ? 0x800000u : 0);
                const uint32_t result = uint32_t(d.truncated) | (d.high ? 0x80000000u : 0);
                word(4, result);
                g.write(base + offsetof(Nearby, distance) + 4 * g.read<uint8_t>(other), result);
                return true;
            }

            bool teams()
            {
                word(20, 0);
                word(17, player);
                for (uint32_t team = 0; team < 2; ++team)
                {
                    const uint32_t list = player + 11 * team;
                    uint32_t other = game::kMatchPlayers + (1 + 11 * team) * game::kMatchPlayerSize;
                    uint32_t count = 0;
                    word(19, 0);
                    word(18, other);
                    word(21, 0);
                    for (uint32_t slot = 0; slot < 11; ++slot)
                    {
                        if (!available(other)) return false;
                        if (GPR_U64(c, 2) && other != player)
                        {
                            if (!addPlayer(other, list, count)) return false;
                            ++count;
                        }
                        other += game::kMatchPlayerSize;
                        word(21, slot + 1);
                        word(3, slot < 10);
                        word(18, other);
                        if (slot < 10 && back(0x974178, 0x9740A0)) return false;
                    }
                    word(1, count < 11);
                    if (count < 11) word(4, 255);
                    while (count < 11)
                    {
                        g.write<uint8_t>(list + nearBase + offsetof(Nearby, ids) + count, 255);
                        word(19, ++count);
                        word(3, count < 11);
                        if (count < 11 && back(0x9741A4, 0x974190)) return false;
                    }
                    word(20, team + 1);
                    word(3, team == 0);
                    word(17, list + 11);
                    if (!team && back(0x9741B8, 0x974078)) return false;
                }
                return true;
            }

            Result sorted()
            {
                word(14, 0);
                word(13, player);
                word(6, 255);
                word(10, 10);
                const auto order = orderByRange(g.rdram(), player);
                // No mutations by the local sort. The translated loop can
                // still take a checkpoint at any swap or pass boundary.
                if (!g.canCharge(order.edges)) return g.continueInOriginal(0x9741D0);
                g.backEdges(order.edges);
                g.write(base + offsetof(Nearby, ids), order.ids);
                word(1, order.right == 255 || order.swapped);
                word(3, 0);
                if (order.compared)
                {
                    word(4, order.leftDistance);
                    word(5, order.left);
                }
                word(7, order.right);
                word(8, player + 11);
                word(9, 1);
                word(11, 10);
                word(12, order.right != 255);
                word(13, player + 22);
                word(14, 2);
                return leave();
            }

            Result leave()
            {
                const uint32_t sp = GPR_U32(c, 29);
                move(31, g.read<uint64_t>(sp + 112));
                for (int i = 0; i < 6; ++i)
                    SET_GPR_VEC(c, 16 + i, g.read<decltype(g.reg128(0))>(sp + 16 + 16 * i));
                c->f[20] = g.read<float>(sp);
                c->f[21] = g.read<float>(sp + 4);
                word(29, sp + 128);
                return finish(g, 0x974284);
            }

            Result refresh()
            {
                const uint32_t top = GPR_U32(c, 29);
                if ((top & 15) || top < 0x10000B0 || top > PS2_RAM_SIZE ||
                    GPR_U64(c, 4) != player || player < game::kMatchPlayers ||
                    player > game::kMatchPlayers + 22 * sizeof(MatchPlayer) ||
                    GPR_U32(c, 28) != 0x3EF370) return Result::Declined;
                const auto ball = g.read<uint32_t>(game::kBallPtr);
                if (!Guest::isPlainRam(ball, 0x1000) || ball > 0xFFF000) return Result::Declined;
                const auto sp = top - 128;
                g.write64(sp + 112, GPR_U64(c, 31));
                for (int i = 0; i < 6; ++i) g.write128(sp + 16 + 16 * i, g.reg128(16 + i));
                g.write(sp, c->f[20]);
                g.write(sp + 4, c->f[21]);
                word(29, sp);
                word(16, player);
                bool full = true;
                if (!GPR_U64(c, 5))
                {
                    const auto id = g.read<uint8_t>(player);
                    const auto parity = g.read<uint32_t>(0x591DC4) & 1;
                    word(3, parity);
                    if (parity != (id & 1))
                    {
                        const auto pair = 2 * g.read<uint8_t>(player + offsetof(MatchPlayer, side));
                        word(3, pair);
                        full = id == g.read<uint8_t>(0x591E4F + pair) || id == g.read<uint8_t>(0x591E50 + pair);
                    }
                }
                word(17, full);
                word(2, ball);
                if (!direction({g.read<float>(ball + 16), g.read<float>(ball + 24)}, 0x973F68))
                    return Result::Resumed;
                g.write<uint16_t>(base, GPR_U32(c, 2));
                const auto sample = 4 * g.read<uint8_t>(0x5926DC);
                word(3, sample);
                const auto forecast = g.read<uint32_t>(game::kBallPtr) + sample;
                word(2, forecast);
                const Delta target{ps2::truncToInt(g.read<float>(forecast + 0x47C)),
                                   ps2::truncToInt(g.read<float>(forecast + 0xB7C))};
                c->f[1] = std::bit_cast<float>(target.x);
                c->f[0] = std::bit_cast<float>(target.z);
                if (!square(target, 0x973FA0)) return Result::Resumed;
                const uint32_t squared = GPR_U32(c, 2);
                g.write(base + offsetof(Nearby, square), squared);
                const bool high = squared > INT32_MAX;
                const uint32_t folded = high ? (squared >> 1) | (squared & 1) : squared;
                if (high)
                {
                    word(3, folded);
                    word(2, squared & 1);
                }
                c->f[0] = std::bit_cast<float>(folded);
                c->f[12] = ps2::fromInt(int32_t(folded));
                if (high) c->f[12] = ps2::add(c->f[12], c->f[12]);
                if (!call(0x1CD9E0, 0x973FDC)) return Result::Resumed;
                const auto range = ps2::truncToInt(c->f[0]);
                word(3, range);
                c->f[0] = std::bit_cast<float>(range);
                g.write(base + offsetof(Nearby, range), range);
                if (!GPR_U64(c, 17)) return leave();

                const auto side = g.read<int16_t>(player + offsetof(MatchPlayer, goalDirection));
                word(3, side);
                word(2, 0x46526400);
                c->f[0] = std::bit_cast<float>(0x46526400u);
                c->f[1] = ps2::fromInt(side);
                c->f[21] = ps2::mul(c->f[0], c->f[1]);
                c->f[20] = FPU_NEG_S(c->f[21]);
                for (int end = 0; end < 2; ++end)
                {
                    const auto goal = base + offsetof(Nearby, goal) + end * sizeof(Nearby::Goal);
                    if (!direction({FPU_MOV_S(c->f[20 + end]), 0}, end ? 0x97404C : 0x974020))
                        return Result::Resumed;
                    const auto x = ps2::truncToInt(c->f[20 + end]);
                    c->f[0] = std::bit_cast<float>(x);
                    g.write<uint16_t>(goal, GPR_U32(c, 2));
                    if (!square({x, 0}, end ? 0x974064 : 0x974038)) return Result::Resumed;
                    g.write<uint32_t>(goal + 4, GPR_U32(c, 2));
                }
                if (!teams()) return Result::Resumed;
                return sorted();
            }
        };

        Result distances(Guest &g)
        {
            const uint32_t player = g.reg(4);
            return Proximity{g, g.ctx(), player, player + nearBase}.refresh();
        }
    }

    NativeVariant *nativeMatch(uint32_t pc)
    {
        static NativeVariant variants[] = {
            {0xBDB8B0, "nativepitch", onPitch},
            {0x9B34C0, "nativepitch", angle<false>},
            {0x9B3070, "nativepitch", headingGap<false>}, {0x9B30B0, "nativepitch", headingGap<true>},
            {0xBBB990, "nativepitch", projected<true>}, {0xBBB9C0, "nativepitch", projected<false>},
            {0x973EC0, "nativepitch", distances},
        };
        for (auto *v : {&roster, &pitch, &playerAngle, &pointDistance}) if (v->pc == pc) return v;
        for (auto &v : variants) if (v.pc == pc) return &v;
        return nullptr;
    }
}
