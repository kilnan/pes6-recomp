// One explicit experiment at BDB730. See docs/NATIVE_REWRITES.md.
#include "game_types.h"
#include "rewrite.h"
#include "ps2_runtime_macros.h"

namespace pes6::rewrite
{
    namespace
    {
        constexpr uint32_t squadBase = 0x592980, slotsPerTeam = 32;
        struct SquadRecord
        {
            uint8_t pad0[0x14], unavailable, pad15[0xD4 - 0x15];
            uint8_t selected, padD5[0xF8 - 0xD5], excluded, padF9[0x348 - 0xF9];
        };
        static_assert(sizeof(SquadRecord) == 0x348 && offsetof(SquadRecord, unavailable) == 0x14);
        static_assert(offsetof(SquadRecord, selected) == 0xD4 && offsetof(SquadRecord, excluded) == 0xF8);

        struct RosterView
        {
            const uint8_t *ram;
            uint32_t record;
            uint8_t flag(uint32_t offset) const { return game::guestRead<uint8_t>(ram, record + offset); }
        };

        // The reason also identifies the last field read, needed only at the EE boundary.
        enum class Availability { Inactive, NotSelected, Excluded, Unavailable, Active };

        Availability availability(bool objectActive, RosterView row)
        {
            if (!objectActive) return Availability::Inactive;
            if (row.flag(offsetof(SquadRecord, selected)) != 1) return Availability::NotSelected;
            if (row.flag(offsetof(SquadRecord, excluded))) return Availability::Excluded;
            if (row.flag(offsetof(SquadRecord, unavailable))) return Availability::Unavailable;
            return Availability::Active;
        }
    }

    Result nativeRoster(Guest &g)
    {
        using game::MatchPlayer;
        auto *ctx = g.ctx();
        const uint32_t player = GPR_U32(ctx, 4);
        const uint32_t top = GPR_U32(ctx, 29);
        // Keep the frame disjoint from the match tables. Mode 5 has real guest calls.
        if (top < 0x1000030 || top > PS2_RAM_SIZE || (top & 15) ||
            player < game::kMatchPlayers || player > game::kMatchPlayers + 22 * game::kMatchPlayerSize ||
            g.read<uint8_t>(0x591C09) == 5)
            return Result::Declined;

        const auto info = g.read<uint32_t>(player + offsetof(MatchPlayer, info));
        const auto team = g.read<uint8_t>(player + offsetof(MatchPlayer, team));
        const auto slot = g.read<uint8_t>(player + offsetof(MatchPlayer, slot));
        if (info < 0x100000 || info >= 0x1000000 - 0x2C || team > 1 || slot >= slotsPerTeam)
            return Result::Declined;

        const uint32_t teamOffset = team * slotsPerTeam * sizeof(SquadRecord);
        const uint32_t record = squadBase + teamOffset + slot * sizeof(SquadRecord);
        const auto status = availability(g.read<uint8_t>(info + 0x2C) == 1, {g.rdram(), record});

        // The caller can see these 40 bytes. No simulated save/restore of live registers.
        g.write64(top - 16, GPR_U64(ctx, 31));
        g.write128(top - 32, g.reg128(17));
        g.write128(top - 48, g.reg128(16));
        if (status != Availability::Inactive)
        {
            const uint32_t field = status == Availability::NotSelected ? offsetof(SquadRecord, selected)
                                 : status == Availability::Excluded ? offsetof(SquadRecord, excluded)
                                 : offsetof(SquadRecord, unavailable);
            SET_GPR_S32(ctx, 4, squadBase + field);
            SET_GPR_S32(ctx, 5, teamOffset >> 8);
            SET_GPR_S32(ctx, 3, squadBase + field + teamOffset);
        }
        SET_GPR_U64(ctx, 2, status == Availability::Active);
        SET_GPR_S32(ctx, 29, int32_t(top));
        ctx->branch_pc = 0xBDB8A8;
        ctx->in_delay_slot = false;
        g.ret();
        return Result::Done;
    }
}
