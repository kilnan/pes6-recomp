// Group w01: small leaf functions of the match overlay (game.ovl). Each one is a leaf: no guest call, no backward
// branch, no stack use, no RAM write. Four return at once; eleven read one value and return it in v0 (a player field
// through a0, or a match global at a fixed address or gp-relative). Their names come from docs/function_names.tsv where
// known; the others are named after what they read, and their role is inferred.
//
// Skipped (documented in the report): 0x9BD890, 0xC707A0, 0xC7A1A0, 0xC87770, 0x987A80 are bare tail jumps (`j`) into
// another function, which must return to our caller with ra unchanged; the Guest API has no tail-call primitive (call
// sets ra = callSite + 8). 0xADA160 is a large function (a prologue, then calls and branches), not a leaf.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            v0 = 2, a0 = 4, gp = 28, ra = 31
        };

        // Player record fields used here (the same offsets as game_logic1.cpp).
        constexpr uint32_t kOwnGoalBearing = 0x118;      // u16: bearing of the player's own goal
        constexpr uint32_t kGoalDistanceSquared = 0x11C; // s32: cached squared planar distance to the own goal
        constexpr uint32_t kFarGoalBearing = 0x120;      // u16: bearing of the far goal

        // Match globals read by the getters below (absolute addresses in the overlay's data).
        constexpr uint32_t kGlobalWordCB76A4 = 0x00CB76A4u; // s32
        constexpr uint32_t kGlobalByteCBA91F = 0x00CBA91Fu; // s8
        constexpr uint32_t kGlobalByte5A3034 = 0x005A3034u; // u8: countdown byte (role inferred)
        constexpr uint32_t kGlobalByte5A3032 = 0x005A3032u; // u8: neighbour of the countdown byte (role inferred)
        constexpr uint32_t kGlobalByteCBAA0B = 0x00CBAA0Bu; // u8
        constexpr uint32_t kGlobalByteCBBE60 = 0x00CBBE60u; // u8
        constexpr uint32_t kGpWordOffset = 0x4BECu;         // s32 at gp - 0x4BEC

        // Ends a leaf: the `jr ra` at jrSite. The 8 cycles of the call were charged by the dispatch that entered it,
        // and a leaf makes no other checkpoint, so nothing else is charged here. Only v0 changes.
        Result returnToCaller(Guest &g, uint32_t jrSite)
        {
            auto *c = g.ctx();
            c->branch_pc = jrSite;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // v0 as the load in the original's jr delay slot leaves it: lw and lb sign-extend, lbu and lhu zero-extend.
        Result returnSigned(Guest &g, int32_t value, uint32_t jrSite)
        {
            SET_GPR_S32(g.ctx(), v0, value);
            return returnToCaller(g, jrSite);
        }

        Result returnUnsigned(Guest &g, uint32_t value, uint32_t jrSite)
        {
            SET_GPR_ZE32(g.ctx(), v0, value);
            return returnToCaller(g, jrSite);
        }

        // ---- empty returns: a bare `jr ra` (its delay slot is a nop); no effect on the machine ----

        // B25D90. Empty hook (role inferred: nothing to do).
        Result emptyB25D90(Guest &g) { return returnToCaller(g, 0xB25D90u); }

        // C13AA0. Empty hook (role inferred: nothing to do).
        Result emptyC13AA0(Guest &g) { return returnToCaller(g, 0xC13AA0u); }

        // C99790. Empty hook (role inferred: nothing to do).
        Result emptyC99790(Guest &g) { return returnToCaller(g, 0xC99790u); }

        // C997A0. Empty hook (role inferred: nothing to do).
        Result emptyC997A0(Guest &g) { return returnToCaller(g, 0xC997A0u); }

        // ---- player record getters: a0 = the player ----

        // A9B980. Pes6Player_GetOwnGoalDistanceSquared (docs/function_names.tsv): lw v0, 0x11C(a0).
        Result getOwnGoalDistanceSquared(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            return returnSigned(g, g.read<int32_t>(player + kGoalDistanceSquared), 0xA9B980u);
        }

        // A9C640. Pes6Player_GetOwnGoalBearing (role inferred from the field name in game_logic1.cpp): lhu v0, 0x118(a0).
        Result getOwnGoalBearing(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            return returnUnsigned(g, g.read<uint16_t>(player + kOwnGoalBearing), 0xA9C640u);
        }

        // A9C660. Pes6Player_GetFarGoalBearing (role inferred from the field name in game_logic1.cpp): lhu v0, 0x120(a0).
        Result getFarGoalBearing(Guest &g)
        {
            const uint32_t player = g.reg(a0);
            return returnUnsigned(g, g.read<uint16_t>(player + kFarGoalBearing), 0xA9C660u);
        }

        // C132C0. Pes6Match_GetEventKind (docs/function_names.tsv): lbu v0, 2(a0), the event-kind byte of an event record.
        Result getEventKind(Guest &g)
        {
            const uint32_t event = g.reg(a0);
            return returnUnsigned(g, g.read<uint8_t>(event + 2), 0xC132C0u);
        }

        // ---- match globals (no argument) ----

        // BC8D30. Reads the s32 global at gp - 0x4BEC (role inferred: a match-level word).
        Result getGpWord(Guest &g)
        {
            return returnSigned(g, g.read<int32_t>(g.reg(gp) - kGpWordOffset), 0xBC8D30u);
        }

        // 9A2A70. Reads the s32 global at 0xCB76A4 (role inferred).
        Result getWordCB76A4(Guest &g)
        {
            return returnSigned(g, g.read<int32_t>(kGlobalWordCB76A4), 0x9A2A74u);
        }

        // 9A7200. Reads the s8 global at 0xCBA91F, sign-extended (role inferred).
        Result getSignedByteCBA91F(Guest &g)
        {
            return returnSigned(g, int32_t(g.read<int8_t>(kGlobalByteCBA91F)), 0x9A7204u);
        }

        // 9B43D0. Reads the u8 countdown at 0x5A3034 (role inferred).
        Result getCountdown5A3034(Guest &g)
        {
            return returnUnsigned(g, g.read<uint8_t>(kGlobalByte5A3034), 0x9B43D4u);
        }

        // 9B4440. Reads the u8 at 0x5A3032 (role inferred: neighbour of the countdown at 0x5A3034).
        Result getByte5A3032(Guest &g)
        {
            return returnUnsigned(g, g.read<uint8_t>(kGlobalByte5A3032), 0x9B4444u);
        }

        // 9B4670. Reads the u8 global at 0xCBAA0B (role inferred).
        Result getByteCBAA0B(Guest &g)
        {
            return returnUnsigned(g, g.read<uint8_t>(kGlobalByteCBAA0B), 0x9B4674u);
        }

        // B27420. Reads the u8 global at 0xCBBE60 (role inferred).
        Result getByteCBBE60(Guest &g)
        {
            return returnUnsigned(g, g.read<uint8_t>(kGlobalByteCBBE60), 0xB27424u);
        }
    }

    void addW01Rewrites()
    {
        // Leaves: no checkpoint and no stack, so the atomic gate only needs the dispatch's 8 cycles and a little margin.
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w01", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = 16, .maxCheckpoints = 1,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            add(r);
        };
        leaf("Pes6Empty_ReturnB25D90", 0xB25D90, emptyB25D90);
        leaf("Pes6Empty_ReturnC13AA0", 0xC13AA0, emptyC13AA0);
        leaf("Pes6Empty_ReturnC99790", 0xC99790, emptyC99790);
        leaf("Pes6Empty_ReturnC997A0", 0xC997A0, emptyC997A0);

        const uint32_t v0Result = 1u << v0;
        leaf("Pes6Player_GetOwnGoalDistanceSquared", 0xA9B980, getOwnGoalDistanceSquared, v0Result);
        leaf("Pes6Player_GetOwnGoalBearing", 0xA9C640, getOwnGoalBearing, v0Result);
        leaf("Pes6Player_GetFarGoalBearing", 0xA9C660, getFarGoalBearing, v0Result);
        leaf("Pes6Match_GetEventKind", 0xC132C0, getEventKind, v0Result);
        leaf("Pes6Global_GetWordGpMinus4BEC", 0xBC8D30, getGpWord, v0Result);
        leaf("Pes6Global_GetWordCB76A4", 0x9A2A70, getWordCB76A4, v0Result);
        leaf("Pes6Global_GetSignedByteCBA91F", 0x9A7200, getSignedByteCBA91F, v0Result);
        leaf("Pes6Global_GetCountdown5A3034", 0x9B43D0, getCountdown5A3034, v0Result);
        leaf("Pes6Global_GetByte5A3032", 0x9B4440, getByte5A3032, v0Result);
        leaf("Pes6Global_GetByteCBAA0B", 0x9B4670, getByteCBAA0B, v0Result);
        leaf("Pes6Global_GetByteCBBE60", 0xB27420, getByteCBBE60, v0Result);
    }
}
