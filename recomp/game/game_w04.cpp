// Match overlay: the small flag and table helpers the match interface and the sound/HUD code call a lot. Most read or
// test-and-clear one bit of a byte in the flag block at 0xCBBE64..0xCBBF10; the others read a few globals of the
// overlay. All of them are leaves or call one HUD routine. Hex offsets from the original's own load/store offsets.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The original builds the high half of its addresses in v0/v1 with `lui 0xCC` (or 0xCD, 0x59): the base is the
        // same for every access, the field is the signed 16-bit offset of the load or store (the flag block).
        constexpr uint32_t kFlagBlock = 0x00CC0000u;

        // ---------------------------------------------------------------------------------------------------------------
        // Test and clear one flag bit (bit 0). Pes6MatchIf_TakeFlag_*: returns the old bit and clears it in the byte.
        // The bit-0 form keeps a1 = 0 (andi a1,zero,1) and leaves the old byte in a2. Role inferred from the
        // consumers (Pes6Hud_DispatchRequests consumes such flags); the byte is a match-interface request flag.
        // ---------------------------------------------------------------------------------------------------------------
        template <int32_t offset>
        Result takeFlagBit0(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t addr = kFlagBlock + uint32_t(offset);
            const uint8_t old = g.read<uint8_t>(addr);
            const uint8_t cleared = old & 0xFEu;
            SET_GPR_U64(c, a1, 0);                       // andi a1,zero,1
            SET_GPR_U64(c, a2, old);                     // the byte as read
            SET_GPR_U64(c, a0, cleared);                 // (old & ~1) | 0
            SET_GPR_U64(c, v0, old & 1u);                // the old flag
            SET_GPR_S32(c, v1, int32_t(kFlagBlock));     // the base of the store
            g.write<uint8_t>(addr, cleared);
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Test and clear flag bit N (N = 1, 2, 6) of the same kind of byte. a1 keeps the byte shifted up so that the
        // old bit is its top bit (dsll32 by 63 - N); v0 gets that bit back with dsrl32 by 63.
        // ---------------------------------------------------------------------------------------------------------------
        template <int bit, int32_t offset>
        Result takeFlagBit(Guest &g)
        {
            static_assert(bit >= 1 && bit <= 7);
            auto *c = g.ctx();
            const uint32_t addr = kFlagBlock + uint32_t(offset);
            const uint8_t old = g.read<uint8_t>(addr);
            const uint8_t cleared = uint8_t(old & ~(1u << bit));
            const uint64_t shifted = uint64_t(old) << (63 - bit);
            SET_GPR_U64(c, a1, shifted);                  // the byte, shifted so the flag is bit 63
            SET_GPR_U64(c, v0, shifted >> 63);            // the old flag
            SET_GPR_U64(c, a0, cleared);                  // old with the flag cleared
            SET_GPR_S32(c, v1, int32_t(kFlagBlock));
            g.write<uint8_t>(addr, cleared);
            g.ret();
            return Result::Done;
        }

        // 0xC00FC0. Pes6Match_TwoWordsZero (role inferred): 1 when the two words at 0xCBD890 and 0xCBD894 are both zero;
        // the second word is only read when the first is zero. Only v0 is written.
        Result twoWordsZero(Guest &g)
        {
            auto *c = g.ctx();
            uint64_t result = 0;
            if (g.read<uint32_t>(kFlagBlock - 10096u) == 0)
                result = g.read<uint32_t>(kFlagBlock - 10092u) == 0 ? 1u : 0u;
            SET_GPR_U64(c, v0, result);
            g.ret();
            return Result::Done;
        }

        // 0xBEC520. Pes6Match_ClampByte (role inferred): the byte at gp-0x4BC3 is kept when it is 1..22, otherwise it
        // is set to 255 (a backward branch: a checkpoint of the original). The byte is returned in v0 either way.
        Result clampByteTo255(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t addr = g.reg(gp) - 0x4BC3u;
            const uint8_t value = g.read<uint8_t>(addr);
            SET_GPR_ZE32(c, v0, value);
            bool inRange = false;
            if (value != 0)
            {
                inRange = value < 23;                    // slti at,v0,23 (only when v0 != 0)
                SET_GPR_U64(c, at, inRange ? 1u : 0u);
            }
            if (!inRange)
            {
                SET_GPR_S32(c, v0, 255);
                g.write<uint8_t>(addr, 255);             // the delay slot of the backward `b`
                // the backward branch to 0xBEC538: 32 cycles, a checkpoint; the original resumes at the byte reload
                if (g.backEdge(0xBEC538u))
                    return Result::Resumed;
            }
            // 0xBEC538: reload the byte into v0 and return
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(addr));
            g.ret();
            return Result::Done;
        }

        // 0xC18EE0. Pes6Sound_FlagClearAndSituationNot8 (role inferred): 1 when the flag byte at 0xCCAF71 is zero and the
        // situation byte at 0x591F24 is not 8; 0 otherwise. Only v0 is written.
        Result flagClearAndSituationNot8(Guest &g)
        {
            auto *c = g.ctx();
            uint64_t result = 0;
            if (g.read<uint8_t>(0x00CD0000u - 20623u) == 0)
                result = g.read<uint8_t>(0x00590000u + 7972u) != 8 ? 1u : 0u;
            SET_GPR_U64(c, v0, result);
            g.ret();
            return Result::Done;
        }

        // 0xC76FF0. Pes6Match_PointerByteIsOne (role inferred): the pointer at 0xCCBE08; when non-zero, 1 if the byte at
        // its +0x2C is 1, else 0. a0 is left at 0xCCBE00 and v1 at the pointer, as the original leaves them.
        Result pointerByteIsOne(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t pointer = g.read<uint32_t>(0x00CCBE08u);
            SET_GPR_S32(c, v1, int32_t(pointer));
            SET_GPR_S32(c, a0, int32_t(0x00CCBE00u));
            uint64_t result = 0;
            if (pointer != 0)
                result = g.read<uint8_t>(pointer + 0x2Cu) == 1 ? 1u : 0u;
            SET_GPR_U64(c, v0, result);
            g.ret();
            return Result::Done;
        }

        // 0xBC8B60. Pes6Match_ReadU16Record52 (role inferred): the u16 at the head of record (index & 0xFF) of a table of
        // 52-byte records at 0xCBD3E0. v1 keeps 52 * index, a0 the index (andi a0,a0,0xff).
        Result readU16Record52(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t index = g.reg(a0) & 0xFFu;
            SET_GPR_U64(c, a0, index);
            const uint32_t offset = index * 52u;          // sll/addu chain: 2a, 3a, 12a, 13a, 52a
            SET_GPR_S32(c, v1, int32_t(offset));
            SET_GPR_ZE32(c, v0, g.read<uint16_t>(kFlagBlock - 11296u + offset));
            g.ret();
            return Result::Done;
        }

        // 0xC787C0. Pes6Hud_UpdateComponent6: clears the word at gp-0x4B34 (the original's sw zero in the delay slot), then
        // if the word at gp-0x4B30 is set, calls 0xC788B0 (the component's shared display update). Its frame is 16
        // bytes: ra at +0. The call is a checkpoint; if it stops, the original resumes at the return address.
        Result hudComponent6Update(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 16u;
            if (!Guest::isPlainRam(frame, 16))
                return Result::Declined;
            // addiu sp,sp,-16 ; sd ra,0(sp)
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame, g.reg64(ra));
            // addiu v1,gp,-19248 ; lw v1,0(v1) ; sw zero,-19252(gp) (the delay slot, run on both paths)
            g.write<uint32_t>(g.reg(gp) - 19252u, 0);
            const uint32_t instance = g.read<uint32_t>(g.reg(gp) - 19248u);
            SET_GPR_S32(c, v1, int32_t(instance));
            if (instance != 0)
            {
                // jal 0xC788B0 (ra = 0xC787E0)
                if (!g.call(0xC788B0u, 0xC787D8u))
                    return Result::Resumed;
            }
            // ld ra,0(sp) ; jr ra ; addiu sp,sp,16 (the delay slot)
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame));
            SET_GPR_S32(c, spr, int32_t(frame + 16u));
            g.ret();
            return Result::Done;
        }
    }

    void addW04Rewrites()
    {
        // leaves with no guest call and no backward branch: atomic, their whole cost is the call's 8 cycles (as in game_s13)
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w04", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = 8, .maxCheckpoints = 0,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // functions with a backward branch: resumable at it (as in game_h1)
        auto looping = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w04", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 64, .maxCheckpoints = 4,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // functions with a guest call: resumable at every call (as in game_logic1)
        auto calling = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w04", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };

        leaf("Pes6MatchIf_TakeFlag_CBBE72", 0xB26A30, takeFlagBit0<-16782>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE71", 0xB26AD0, takeFlagBit0<-16783>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBF10_Bit6", 0xB242F0, takeFlagBit<6, -16624>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBEE0_Bit1", 0xB24BB0, takeFlagBit<1, -16672>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBEBC_Bit2", 0xB251C0, takeFlagBit<2, -16708>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBEAC_Bit2", 0xB255D0, takeFlagBit<2, -16724>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE9C_Bit1", 0xB25950, takeFlagBit<1, -16740>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE9C_Bit2", 0xB259C0, takeFlagBit<2, -16740>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE90_Bit2", 0xB25AD0, takeFlagBit<2, -16752>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBECC_Bit1", 0xB25EA0, takeFlagBit<1, -16692>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE80_Bit2", 0xB260F0, takeFlagBit<2, -16768>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE78_Bit1", 0xB268B0, takeFlagBit<1, -16776>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE73_Bit1", 0xB26950, takeFlagBit<1, -16781>, 1u << v0);
        leaf("Pes6MatchIf_TakeFlag_CBBE64_Bit1", 0xB26C70, takeFlagBit<1, -16796>, 1u << v0);
        leaf("Pes6Match_TwoWordsZero", 0xC00FC0, twoWordsZero, 1u << v0);
        leaf("Pes6Sound_FlagClearAndSituationNot8", 0xC18EE0, flagClearAndSituationNot8, 1u << v0);
        leaf("Pes6Match_PointerByteIsOne", 0xC76FF0, pointerByteIsOne, 1u << v0);
        leaf("Pes6Match_ReadU16Record52", 0xBC8B60, readU16Record52, 1u << v0);
        looping("Pes6Match_ClampByte", 0xBEC520, clampByteTo255, 1u << v0);
        calling("Pes6Hud_UpdateComponent6", 0xC787C0, hudComponent6Update);
    }
}
