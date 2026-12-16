// 973EC0, second half of the distance update. The atomic orderByRange
// handles a whole sort. When the clock cannot cover it, start here with
// the two unsorted teams and the live 128-byte frame at 9741D0.
#include "game_types.h"
#include "ps2_runtime_macros.h"
#include "rewrite.h"

#include <algorithm>
#include <array>

namespace pes6::rewrite
{
    namespace
    {
        constexpr uint32_t teamSize = 11, empty = 255;
        struct Neighbours
        {
            uint32_t squared[23]; // indexed by player id, including the referee
            std::array<uint8_t, 2 * teamSize> ids;
        };
        constexpr uint32_t distances = 0x158, lists = distances + offsetof(Neighbours, ids);
        static_assert(lists == 0x1B4 && distances + sizeof(Neighbours) <= sizeof(game::MatchPlayer));

        // A sentinel terminates a team's pass. An invalid id could index
        // the list itself, so leave malformed lists to the translated loop.
        bool validTeams(const Neighbours &players)
        {
            for (unsigned side : {0u, teamSize})
            {
                bool ended = false;
                for (unsigned i = 0; i < teamSize; ++i)
                {
                    const auto id = players.ids[side + i];
                    if (id == empty) ended = true;
                    else if (ended || id >= std::size(players.squared)) return false;
                }
            }
            return true;
        }

        // All four backward branches can suspend. Reserve short runs of
        // branches without crossing a scheduler limit. Charge only the
        // edges actually taken, including a swap at the end of a pass.
        struct Order
        {
            Guest &g;
            uint32_t player;
            Neighbours players;

            uint32_t team = 0, pass = 0, limit = 0, index = 0, pair = 0;
            uint32_t left = 0, right = 0, leftDistance = 0;
            bool compared = false, exchange = false;
            uint32_t pending = 0, reserved = 0;

            void publish(uint32_t value)
            {
                auto *c = g.ctx();
                g.write(player + lists, players.ids);
                SET_GPR_U64(c, 1, exchange);
                SET_GPR_S32(c, 3, value);
                // Even an empty second list keeps the last comparison of
                // the first. With two empty lists the incoming lanes survive.
                if (compared)
                {
                    SET_GPR_S32(c, 4, leftDistance);
                    SET_GPR_U64(c, 5, left);
                }
                SET_GPR_U64(c, 7, right);
                SET_GPR_U64(c, 8, player + pair);
                SET_GPR_U64(c, 9, limit);
                SET_GPR_U64(c, 11, pass);
                SET_GPR_U64(c, 12, index);
                SET_GPR_U64(c, 13, player + team * teamSize);
                SET_GPR_U64(c, 14, team);
            }

            bool back(uint32_t lastDelay, uint32_t label, uint32_t value = 1)
            {
                if (pending == reserved)
                {
                    if (pending) g.backEdges(pending);
                    pending = 0;
                    reserved = g.canCharge(16) ? 16 : g.canCharge(1) ? 1 : 0;
                    if (!reserved)
                    {
                        publish(value);
                        g.ctx()->branch_pc = lastDelay;
                        g.ctx()->in_delay_slot = false;
                        return g.backEdge(label);
                    }
                }
                ++pending;
                return false;
            }

            bool orderTeam()
            {
                const auto base = team * teamSize;
                pass = 0;
                do
                {
                    limit = teamSize - 1 - pass;
                    index = 0;
                    exchange = true; // positive limit, survives a sentinel
                    // The pair and pass branches have nop delay slots. The
                    // translator retains the last nonempty slot in branch_pc.
                    uint32_t lastDelay = 0x9741E0;
                    do
                    {
                        pair = base + index;
                        right = players.ids[pair + 1];
                        if (right == empty) break;
                        left = players.ids[pair];
                        compared = true;
                        leftDistance = players.squared[left];
                        const auto rightDistance = players.squared[right];
                        // Strict unsigned comparison preserves the order of ties.
                        exchange = rightDistance < leftDistance;
                        if (exchange)
                        {
                            std::swap(players.ids[pair], players.ids[pair + 1]);
                            // Both bytes have changed. The index has not advanced.
                            lastDelay = 0x974258;
                            if (back(lastDelay, 0x974220, rightDistance)) return false;
                        }
                        if (++index == limit) break;
                        if (back(lastDelay, 0x9741E8)) return false;
                    } while (true);
                    if (++pass == teamSize - 1) return true;
                    if (back(lastDelay, 0x9741D8)) return false;
                } while (true);
            }

            Result run()
            {
                if (!orderTeam()) return Result::Resumed;
                ++team;
                if (back(0x974248, 0x9741D0) || !orderTeam()) return Result::Resumed;
                ++team;
                if (pending) g.backEdges(pending);
                publish(0);

                auto *c = g.ctx();
                const auto sp = GPR_U32(c, 29);
                SET_GPR_U64(c, 31, g.read<uint64_t>(sp + 112));
                for (int i = 0; i < 6; ++i)
                    SET_GPR_VEC(c, 16 + i, g.read<decltype(g.reg128(0))>(sp + 16 + 16 * i));
                c->f[20] = g.read<float>(sp);
                c->f[21] = g.read<float>(sp + 4);
                SET_GPR_U64(c, 29, sp + 128);
                c->branch_pc = 0x974284;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };
    }

    Result continuePlayerOrder(Guest &g)
    {
        auto *c = g.ctx();
        const auto player = GPR_U32(c, 16), sp = GPR_U32(c, 29);
        if (player < game::kMatchPlayers || player > game::kMatchPlayers + 22 * game::kMatchPlayerSize ||
            sp < 0x1000000 || sp > PS2_RAM_SIZE - 128 || (sp & 15) ||
            GPR_U64(c, 14) != 0 || GPR_U64(c, 13) != player ||
            GPR_U64(c, 6) != empty || GPR_U64(c, 10) != teamSize - 1)
            return Result::Declined;
        Order order{g, player, g.read<Neighbours>(player + distances)};
        if (!validTeams(order.players)) return Result::Declined;
        return order.run();
    }
}
