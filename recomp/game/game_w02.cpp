// Wave 02: small overlay functions of the match (game.ovl). Most are one-line readers of a flag, a table entry or a
// pointer chain; a few combine two of them, one calls the locomotion update. Names are inferred from what each function
// does; where the role of the data is not known, the comment says so. All addresses are in the overlay ("game").
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstdint>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9,
            gp = 28, spr, s8, ra = 31
        };

        // The jr ra that ends a leaf (jrPc), its delay slot already run by the caller. The JAL that reached it has
        // been charged by its dispatch, so the leaf adds nothing of its own.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            g.ctx()->branch_pc = jrPc;
            g.ctx()->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // A guest call as the original makes it (JAL at site): the call can stop here, and the original resumes at site + 8.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // ----- constants: lui/addiu pairs and the gp-relative and pointer-chain addresses, each written as the original
        // computes it (the sum of the upper and lower halves of the instruction pair).
        constexpr uint32_t kFlagCBCD90 = 0xCC0000u - 0x3270u;     // byte, match flag (role not known)
        constexpr uint32_t kFlagCBD750 = 0xCC0000u - 0x28B0u;     // byte, match flag (role not known)
        constexpr uint32_t kFlagCAF54 = 0xCD0000u - 0x50ACu;      // byte, HUD flag (role not known)
        constexpr uint32_t kFlagCBBF0D = 0xCC0000u - 0x40F3u;     // byte, bit 0 used (role not known)
        constexpr uint32_t kFlagCBBF0C = 0xCC0000u - 0x40F4u;     // byte, bit 0 used (role not known)
        constexpr uint32_t kPointerCBE04 = 0xCD0000u - 0x41FCu;   // word, a pointer to a record (its byte +0x12 is read)
        constexpr uint32_t kFlag5A3034 = 0x5A0000u + 0x3034u;     // byte, a switch (1 = on)
        constexpr uint32_t kFlagCD074 = 0xCD0000u - 0x2F8Cu;      // byte, bit field (bits 3, 4-5 read below)
        constexpr uint32_t kWordCCD8A0 = 0xCD0000u - 0x2760u;     // word, a flag word (bit 4 set below)
        constexpr uint32_t kPairCAF70 = 0xCD0000u - 0x5090u;      // byte pair at CAF70/CAF71 (role not known)
        constexpr uint32_t kTableCAF24 = 0xCD0000u - 0x50DCu;     // byte table, indexed by an 8-bit value
        constexpr uint32_t kSidePairs = 0x590000u + 0x1E4Fu;      // u8[2][2] (0x591E4F): two player ids per side
        constexpr uint32_t kByteTable5926FD = 0x590000u + 0x26FDu; // byte (0x5926FD), copied into CAF71 (role not known)
        constexpr uint32_t kSlotTableCBCA00 = 0xCC0000u - 0x3600u; // 8-byte entries, indexed by player id % 23
        constexpr uint32_t kOwnerRecordOffset = 0x28D;            // the play-event tracker's status byte
        constexpr uint32_t kGpTrackerPointer = uint32_t(-0x7968); // gp-relative pointer to the play-event tracker
        constexpr uint32_t kGpFlagOffset = uint32_t(-0x4BF0);     // gp-relative byte (nonzero = set)

        // ----- single-byte readers --------------------------------------------------------------------------------

        // B96680. Returns the byte at 0xCBCD90 (match flag; role inferred from the reader only).
        Result readFlagCBCD90(Guest &g)
        {
            SET_GPR_ZE32(g.ctx(), v0, g.read<uint8_t>(kFlagCBCD90));
            return leafReturn(g, 0xB96684);
        }

        // BC8CF0. Returns 1 when the gp-relative byte gp-0x4BF0 is nonzero (role inferred).
        Result isGpFlagSet(Guest &g)
        {
            const uint8_t flag = g.read<uint8_t>(g.reg(gp) + kGpFlagOffset);
            SET_GPR_U64(g.ctx(), v0, uint64_t(flag != 0)); // sltu v0, zero, v0
            return leafReturn(g, 0xBC8CF4);
        }

        // BF6280. Returns the byte at 0xCBD750 (match flag; role inferred).
        Result readFlagCBD750(Guest &g)
        {
            SET_GPR_ZE32(g.ctx(), v0, g.read<uint8_t>(kFlagCBD750));
            return leafReturn(g, 0xBF6284);
        }

        // C18720. Returns the byte at 0xCCAF54 (HUD flag; role inferred).
        Result readFlagCAF54(Guest &g)
        {
            SET_GPR_ZE32(g.ctx(), v0, g.read<uint8_t>(kFlagCAF54));
            return leafReturn(g, 0xC18724);
        }

        // B24830. Returns bit 0 of the byte at 0xCBBF0D (role inferred).
        Result flagCBBF0DBit0(Guest &g)
        {
            SET_GPR_U64(g.ctx(), v0, uint64_t(g.read<uint8_t>(kFlagCBBF0D) & 1u));
            return leafReturn(g, 0xB24838);
        }

        // B24B20. Returns bit 0 of the byte at 0xCBBF0C (role inferred).
        Result flagCBBF0CBit0(Guest &g)
        {
            SET_GPR_U64(g.ctx(), v0, uint64_t(g.read<uint8_t>(kFlagCBBF0C) & 1u));
            return leafReturn(g, 0xB24B28);
        }

        // 996180. Pes6Match_HasCurrentPossessionEvent: bit 0 of the status byte of the current play-event tracker
        // (the pointer at gp-0x7968, byte +0x28D).
        Result hasCurrentPossessionEvent(Guest &g)
        {
            const uint32_t tracker = g.read<uint32_t>(g.reg(gp) + kGpTrackerPointer);
            const uint8_t status = g.read<uint8_t>(tracker + kOwnerRecordOffset);
            SET_GPR_U64(g.ctx(), v0, uint64_t(status & 1u));
            return leafReturn(g, 0x996188);
        }

        // C76F80. Returns the byte at +0x12 of the record the pointer at 0xCCBE04 names (record role inferred).
        Result readByteViaPointerCBE04(Guest &g)
        {
            const uint32_t record = g.read<uint32_t>(kPointerCBE04);
            SET_GPR_ZE32(g.ctx(), v0, g.read<uint8_t>(record + 0x12));
            return leafReturn(g, 0xC76F88);
        }

        // 9B43B0. Returns 1 when the byte at 0x5A3034 is exactly 1: the xori/sltiu pair of the original leaves
        // (b ^ 1) < 1, i.e. b == 1 (role inferred).
        Result isFlag5A3034One(Guest &g)
        {
            const uint64_t flag = uint64_t(g.read<uint8_t>(kFlag5A3034)) ^ 1u;
            SET_GPR_U64(g.ctx(), v0, uint64_t(flag < 1));
            return leafReturn(g, 0x9B43BC);
        }

        // C8B1C0. Returns bit 3 of the byte at 0xCCD074 (the dsll32 28 / dsrl32 31 pair shifts it to bit 0).
        Result flagCD074Bit3(Guest &g)
        {
            const uint64_t field = g.read<uint8_t>(kFlagCD074);
            SET_GPR_U64(g.ctx(), v0, (field >> 3) & 1u);
            return leafReturn(g, 0xC8B1CC);
        }

        // C8B210. Returns 1 when bits 4-5 of the byte at 0xCCD074 are not both zero (the dsll32 26 / dsrl32 30 pair
        // extracts them, then slt v0, zero, v0 tests them; role inferred).
        Result flagCD074Bits45NonZero(Guest &g)
        {
            const uint64_t field = (uint64_t(g.read<uint8_t>(kFlagCD074)) >> 4) & 3u;
            SET_GPR_U64(g.ctx(), v0, uint64_t(int64_t(0) < int64_t(field)));
            return leafReturn(g, 0xC8B220);
        }

        // ----- small arithmetic on a0 -------------------------------------------------------------------------------

        // a0 & 0xFF below 12 gives 12, else 1; at keeps the comparison. (The original is a beql: its delay slot runs only
        // on the "not below 12" path, which is the value 1.) Role inferred.
        Result byteBelowTwelveGivesTwelve(Guest &g)
        {
            auto *c = g.ctx();
            const uint64_t value = GPR_U64(c, a0) & 0xFFu;
            const bool below = int64_t(value) < 12;
            SET_GPR_U64(c, at, uint64_t(below));
            SET_GPR_S32(c, v0, below ? 12 : 1);
            return leafReturn(g, 0xAFBA84);
        }

        // AFBAB0. The mirror of the one above: a0 & 0xFF below 12 gives 1, else 12; at keeps the comparison.
        Result byteBelowTwelveGivesOne(Guest &g)
        {
            auto *c = g.ctx();
            const uint64_t value = GPR_U64(c, a0) & 0xFFu;
            const bool below = int64_t(value) < 12;
            SET_GPR_U64(c, at, uint64_t(below));
            SET_GPR_S32(c, v0, below ? 1 : 12);
            return leafReturn(g, 0xAFBAC4);
        }

        // A1FE80. Signed 64-bit maximum of a0 and a1: at = (a0 < a1); a0 takes a1 when it is larger; v0 = a0.
        Result max64Signed(Guest &g)
        {
            auto *c = g.ctx();
            const bool less = int64_t(GPR_U64(c, a0)) < int64_t(GPR_U64(c, a1));
            SET_GPR_U64(c, at, uint64_t(less));
            if (less)
                SET_GPR_U64(c, a0, GPR_U64(c, a1));
            SET_GPR_U64(c, v0, GPR_U64(c, a0));
            return leafReturn(g, 0xA1FE90);
        }

        // B27400. Returns the first of the two player ids that side a0 owns: the byte at 0x591E4F + 2*a0 (the per-side
        // pairs of the match, kSidePairs in game_types.h; role inferred). v1 keeps the doubled index.
        Result sidePlayerLookup(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t index = g.reg(a0) << 1;
            SET_GPR_S32(c, v1, int32_t(index));
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(kSidePairs + index));
            return leafReturn(g, 0xB27410);
        }

        // C17D50. Returns the byte of table 0xCCAF24 indexed by a0 & 0xFF; v1 keeps the index (role inferred).
        Result tableByteCAF24(Guest &g)
        {
            auto *c = g.ctx();
            const uint64_t index = GPR_U64(c, a0) & 0xFFu;
            SET_GPR_U64(c, v1, index);
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(kTableCAF24 + uint32_t(index)));
            return leafReturn(g, 0xC17D60);
        }

        // B2A420. The 8-byte entry of player id a0 in the table at 0xCBCA00: the id is reduced modulo 23 (the number of
        // match records per side, index = id % 23), the entry is 8 * remainder. Sets LO = quotient, HI = remainder
        // as divu does (both sign-extended 32-bit).
        Result slotEntryByPlayerId(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t id = g.reg(a0);
            const uint32_t quotient = id / 23u, remainder = id % 23u;
            c->lo = uint64_t(int64_t(int32_t(quotient)));
            c->hi = uint64_t(int64_t(int32_t(remainder)));
            SET_GPR_U64(c, v1, c->hi);                                       // mfhi v1
            SET_GPR_S32(c, v1, int32_t(g.reg(v1) << 3));                     // sll v1, v1, 3
            SET_GPR_S32(c, v0, int32_t(kSlotTableCBCA00 + g.reg(v1)));       // addu v0, v0, v1 (the delay slot)
            return leafReturn(g, 0xB2A438);
        }

        // C90BE0. Sets bit 4 of the 32-bit word at 0xCCD8A0 and leaves the new value in a0 (sign-extended, as lw
        // loaded it, then ori); v1 = 0xCD0000 (role inferred: a flag word of the HUD).
        Result setFlag10CCD8A0(Guest &g)
        {
            auto *c = g.ctx();
            SET_GPR_S32(c, v1, int32_t(0xCD0000u));
            const uint32_t word = g.read<uint32_t>(kWordCCD8A0);
            SET_GPR_S32(c, a0, int32_t(word));
            SET_GPR_U64(c, a0, GPR_U64(c, a0) | 0x10u);
            g.write<uint32_t>(kWordCCD8A0, GPR_U32(c, a0));                  // sw a0 (the delay slot)
            return leafReturn(g, 0xC90BF0);
        }

        // C18EC0. Returns 1 when the two bytes at 0xCCAF70 and 0xCCAF71 differ; v1 = the second byte (role inferred).
        Result pairDiffersCAF70(Guest &g)
        {
            auto *c = g.ctx();
            const uint8_t second = g.read<uint8_t>(kPairCAF70 + 1);
            SET_GPR_ZE32(c, v1, second);
            const uint8_t first = g.read<uint8_t>(kPairCAF70);
            SET_GPR_U64(c, v0, uint64_t(first) ^ GPR_U64(c, v1));
            SET_GPR_U64(c, v0, uint64_t(int64_t(0) < int64_t(GPR_U64(c, v0)))); // slt v0, zero, v0 (delay slot)
            return leafReturn(g, 0xC18ED4);
        }

        // C18F20. Shifts the pair at 0xCCAF70: byte 0 takes the old byte 1, byte 1 takes the byte at 0x5926FD (a one-step
        // shift of the pair with a new value in; the second store is the delay slot). a1 = 0xCCAF70, a0 = old byte 1,
        // v1 = the byte from 0x5926FD. Role inferred from the shape.
        Result shiftPairCAF70(Guest &g)
        {
            auto *c = g.ctx();
            SET_GPR_S32(c, a1, int32_t(kPairCAF70));
            const uint8_t mode = g.read<uint8_t>(kByteTable5926FD);
            SET_GPR_ZE32(c, v1, mode);
            const uint8_t oldSecond = g.read<uint8_t>(kPairCAF70 + 1);
            SET_GPR_ZE32(c, a0, oldSecond);
            g.write<uint8_t>(kPairCAF70, oldSecond);
            g.write<uint8_t>(kPairCAF70 + 1, mode);
            return leafReturn(g, 0xC18F38);
        }

        // A99EE0. Calls the locomotion update Pes6Player_UpdateLocomotionMotion (0xA99F00) with a0 as it is and a1 = 0,
        // and returns 1 when it returned something nonzero. Its frame is 16 bytes with ra at sp+0 (the original's
        // addiu/sd/jal ... ld/sltu/jr/addiu). The call is a resumable checkpoint.
        Result locomotionChanged(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 16u;
            if ((frame & 15u) || !Guest::isPlainRam(frame, 16)) return Result::Declined;
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame, g.reg64(ra));
            SET_GPR_U64(c, a1, 0);                                          // the jal's delay slot: a1 = 0 first
            PES6_CALL(0xA99F00, 0xA99EE8);
            // back from the callee: ra from the frame, v0 tested, sp popped in the jr's delay slot
            SET_GPR_U64(c, ra, g.read<uint64_t>(g.sp()));
            SET_GPR_U64(c, v0, uint64_t(GPR_U64(c, v0) != 0));
            SET_GPR_S32(c, spr, int32_t(g.sp() + 16u));
            return leafReturn(g, 0xA99EF8);
        }
    }

    void addW02Rewrites()
    {
        auto overlay = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w02", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        overlay("Pes6Match_ReadFlagCBCD90", 0xB96680, readFlagCBCD90, 1u << v0);
        overlay("Pes6Match_IsGpFlagSet", 0xBC8CF0, isGpFlagSet, 1u << v0);
        overlay("Pes6Match_ReadFlagCBD750", 0xBF6280, readFlagCBD750, 1u << v0);
        overlay("Pes6Hud_ReadFlagCAF54", 0xC18720, readFlagCAF54, 1u << v0);
        overlay("Pes6Match_HasCurrentPossessionEvent", 0x996180, hasCurrentPossessionEvent, 1u << v0);
        overlay("Pes6Hud_FlagCBBF0DBit0", 0xB24830, flagCBBF0DBit0, 1u << v0);
        overlay("Pes6Hud_FlagCBBF0CBit0", 0xB24B20, flagCBBF0CBit0, 1u << v0);
        overlay("Pes6Hud_ReadByteViaPointerCBE04", 0xC76F80, readByteViaPointerCBE04, 1u << v0);
        overlay("Pes6Match_IsFlag5A3034One", 0x9B43B0, isFlag5A3034One, 1u << v0);
        overlay("Pes6Math_Max64Signed", 0xA1FE80, max64Signed, 1u << v0);
        overlay("Pes6Hud_FlagCD074Bit3", 0xC8B1C0, flagCD074Bit3, 1u << v0);
        overlay("Pes6Util_ByteBelowTwelveGivesTwelve", 0xAFBA70, byteBelowTwelveGivesTwelve, 1u << v0);
        overlay("Pes6Util_ByteBelowTwelveGivesOne", 0xAFBAB0, byteBelowTwelveGivesOne, 1u << v0);
        overlay("Pes6Match_SidePlayerLookup", 0xB27400, sidePlayerLookup, 1u << v0);
        overlay("Pes6Table_ByteAtCAF24", 0xC17D50, tableByteCAF24, 1u << v0);
        overlay("Pes6Hud_FlagCD074Bits45NonZero", 0xC8B210, flagCD074Bits45NonZero, 1u << v0);
        overlay("Pes6Hud_SetFlag10CCD8A0", 0xC90BE0, setFlag10CCD8A0);
        overlay("Pes6Hud_PairDiffersCAF70", 0xC18EC0, pairDiffersCAF70, 1u << v0);
        overlay("Pes6Player_UpdateLocomotionChanged", 0xA99EE0, locomotionChanged, 1u << v0);
        overlay("Pes6Match_SlotEntryByPlayerId", 0xB2A420, slotEntryByPlayerId, 1u << v0);
        overlay("Pes6Hud_ShiftPairCAF70", 0xC18F20, shiftPairCAF70);
    }
}
