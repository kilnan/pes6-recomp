// Match overlay ("game"): small functions of the match state, the player records and the heading helpers
// (docs/REWRITE.md §1-§4). Every rewrite leaves the registers it touches as the original does: the low 64 bits
// through SET_GPR_* (the upper half is kept), 128-bit copies through SET_GPR_VEC, HI/LO after mult and div,
// the stack bytes the original writes below sp, and the cycles: 32 per backward branch, through Guest::backEdge.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, s0 = 16, s1 = 17, gp = 28, spr = 29, ra = 31
        };

        // Register writes as the recompiled code makes them: the low 64 bits only (the upper half is kept).
        inline void setS32(R5900Context *c, int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
        inline void setZe32(R5900Context *c, int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
        inline void setU64(R5900Context *c, int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        inline uint32_t u32(const R5900Context *c, int r) { return GPR_U32(c, r); }
        inline uint64_t u64(const R5900Context *c, int r) { return GPR_U64(c, r); }

        // mult rd form (also in HI/LO): LO and HI are the sign-extended low and high words of the product, the
        // destination gets the low word.
        void multiply(R5900Context *c, int dest, int32_t lhs, int32_t rhs)
        {
            const int64_t product = int64_t(lhs) * int64_t(rhs);
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            setS32(c, dest, uint32_t(product));
        }

        // div: LO = quotient, HI = remainder; a zero divisor gives the R5900's results (-1 or 1, dividend in HI).
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = dividend < 0 ? 1u : ~uint64_t(0);
                c->hi = uint64_t(int64_t(dividend));
                return;
            }
            if (divisor == -1 && dividend == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
                return;
            }
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        // ---------------------------------------------------------------- 0xA439C0
        // Clears the match event latches (0x5922C4..0x5922F5, 0x5922D8) and the flag at record +0x102, then, when the
        // record's owner is of kind 744 or 745 and the record's tag byte equals the byte at 0x591E4C, latches the
        // event (3 at 0x5922F0, the byte at 0x5926E4, the halfword at record +0x2C). Returns 0.
        // The role is inferred from the globals written (match event latches); the names are unknown.
        Result resetEventLatches(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t rec = u32(c, a0);

            g.write<uint32_t>(rec + 0x9C, 0);
            g.write<uint8_t>(0x5922C4, 0);
            g.write<uint8_t>(0x5922C5, 0);
            g.write<uint8_t>(0x5922C6, 0);
            g.write<uint8_t>(0x5922C7, 0);
            g.write<uint8_t>(0x5922C8, 0);
            g.write<uint32_t>(0x5922D8, 0);
            g.write<uint8_t>(0x5922EC, 0);
            g.write<uint8_t>(0x5922EE, 0);
            g.write<uint8_t>(0x5922F0, 0);
            g.write<uint8_t>(0x5922F4, 0);
            g.write<uint8_t>(0x5922F5, 0);
            g.write<uint8_t>(rec + 0x102, 0);

            // the owner record's kind (halfword at +0x30 of the record pointed to by +4)
            const uint32_t owner = g.read<uint32_t>(rec + 4);
            const uint32_t kind = g.read<uint16_t>(owner + 0x30);
            setZe32(c, a1, kind);
            if (kind == 744 || kind == 745)
            {
                const uint8_t tag = g.read<uint8_t>(rec);
                setZe32(c, v1, tag);
                if (tag == g.read<uint8_t>(0x591E4C))
                {
                    // matching event: latch 3, then the byte at 0x5926E4 and the record's halfword at +0x2C
                    g.write<uint8_t>(0x5922F0, 3);
                    const uint8_t value = g.read<uint8_t>(0x5926E4);
                    setZe32(c, a1, value);
                    g.write<uint8_t>(0x5922F1, value);
                    const uint16_t half = g.read<uint16_t>(rec + 0x2C);
                    setZe32(c, v1, half);
                    g.write<uint16_t>(0x5922F2, half);
                }
            }
            else
            {
                setS32(c, v1, 744);
            }
            setU64(c, v0, 0);
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------- 0xB341F0
        // Turns a heading: the owner's u16 heading at +0x26 moves by the angle a1, folded to a signed 16-bit value
        // (the 0x8000 split), the sign taken from the body record's byte at +0x2D; the new heading is stored at +0x28.
        // Then the owner's word at +0x20 is multiplied by a2 and divided by a divisor (0xFFFF or 255, from the part
        // record's flag), stored at +0x1C. Role inferred from the fields; the names are unknown.
        Result turnHeadingLimited(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t owner = u32(c, a0);
            const uint32_t body = g.read<uint32_t>(owner + 4);
            setS32(c, t0, body);
            const uint32_t part = g.read<uint32_t>(body + 4);
            setS32(c, a3, part);

            // a part with a nonzero scale (+0x1A) and bit 0 of +0x0D set keeps the full divisor 0xFFFF; otherwise the
            // angle is shifted up one byte and the divisor is 255 (the rest of the path is then the step below 0x220)
            const uint32_t scale = g.read<uint16_t>(part + 0x1A);
            setZe32(c, v1, scale);
            bool flagged = false;
            if (scale != 0)
            {
                const uint32_t flag = g.read<uint8_t>(part + 0x0D) & 1u;
                setU64(c, v1, flag);
                flagged = flag != 0;
            }
            if (flagged)
            {
                setU64(c, v1, 0xFFFF);
                setU64(c, a1, u64(c, a1) & 0xFFFF);
            }
            else
            {
                setU64(c, a1, u64(c, a1) & 0xFFFF);
                setU64(c, v1, 255);
                setS32(c, a1, u32(c, a1) << 8);
                setU64(c, a1, u64(c, a1) & 0xFFFF);
                if (g.backEdge(0xB34220)) // the backward branch to 0x220 is a checkpoint
                    return Result::Resumed;
            }

            // 0x220: the angle as a 16-bit value; below 0x8000 it turns one way, otherwise the other way
            const uint64_t angle = u64(c, a1) & 0xFFFF;
            setU64(c, t1, angle);
            setU64(c, a1, 0x8000);
            const bool small = int64_t(angle) < int64_t(0x8000);
            setU64(c, a1, small ? 1 : 0);
            // the direction byte of the body record: read on both paths (in the delay slot or after it)
            const uint32_t direction = g.read<uint8_t>(u32(c, t0) + 0x2D);
            setZe32(c, t0, direction);

            if (small)
            {
                // 0x294: heading += angle, with the sign -1 when the direction byte is set (movn copies all 128 bits)
                setS32(c, a3, 1);
                setS32(c, a1, 0xFFFFFFFFu);
                if (u64(c, t0) != 0)
                    SET_GPR_VEC(c, a3, GPR_VEC(c, a1));
                multiply(c, a3, int32_t(u32(c, t1)), int32_t(u32(c, a3)));
                setZe32(c, a1, g.read<uint16_t>(owner + 0x26));
                setS32(c, a1, u32(c, a1) + u32(c, a3));
                g.write<uint16_t>(owner + 0x28, uint16_t(u32(c, a1)));
                if (g.backEdge(0xB34260)) // the backward branch to 0x260 is a checkpoint
                    return Result::Resumed;
            }
            else
            {
                // 0x234: the other way round, the complement 0x10000 - angle, same sign rule
                setS32(c, a1, 0x10000u);
                setS32(c, a1, 0x10000u - uint32_t(angle));
                setS32(c, a3, 1);
                setU64(c, t1, u64(c, a1) & 0xFFFF);
                setS32(c, a1, 0xFFFFFFFFu);
                if (u64(c, t0) != 0)
                    SET_GPR_VEC(c, a3, GPR_VEC(c, a1));
                multiply(c, a3, int32_t(u32(c, t1)), int32_t(u32(c, a3)));
                setZe32(c, a1, g.read<uint16_t>(owner + 0x26));
                setS32(c, a1, u32(c, a1) - u32(c, a3));
                g.write<uint16_t>(owner + 0x28, uint16_t(u32(c, a1)));
            }

            // 0x260: owner->+0x1C = (owner->+0x20 * a2) / divisor
            setS32(c, a1, g.read<uint32_t>(owner + 0x20));
            setU64(c, a2, u64(c, a2) & 0xFFFF);
            multiply(c, a1, int32_t(u32(c, a1)), int32_t(u32(c, a2)));
            setU64(c, v1, u64(c, v1) & 0xFFFF);
            divide(c, int32_t(u32(c, a1)), int32_t(u32(c, v1)));
            setU64(c, v1, c->lo);
            g.write<uint32_t>(owner + 0x1C, u32(c, v1));
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------- 0x99DFF0
        // Pes6Player_GetEightWayHeading. The global at 0x591E7C is a mask of eight directions; with it set, the
        // frame holds a copy of the eight int16 entries at 0xC9A3D0, and the mask is searched in the table at 0xCAA2E0
        // (eight words): the copy's entry at the matching index is the heading. Without the mask, the record's kind
        // (the owner at +4, halfword +0x30) selects a field, rounded to the next eighth turn when it is 2-or-not.
        Result eightWayHeading(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t rec = u32(c, a0);
            const int32_t mask = g.read<int32_t>(0x591E7C);
            const uint32_t frame = g.sp() - 16;
            if (mask != 0 && !Guest::isPlainRam(frame, 16))
                return Result::Declined;
            setS32(c, a3, uint32_t(mask));

            if (mask == 0)
            {
                const uint32_t owner = g.read<uint32_t>(rec + 4);
                setS32(c, v1, owner);
                const uint32_t kind = g.read<uint16_t>(owner + 0x30);
                setS32(c, v0, 0x2B7);
                setZe32(c, v1, kind);
                uint32_t heading;
                if (kind == 0x2B7)
                {
                    heading = g.read<uint16_t>(rec + 0x34);
                }
                else
                {
                    const uint32_t mode = g.read<uint8_t>(rec + 0x16);
                    setZe32(c, v1, mode);
                    setS32(c, v0, 2);
                    if (mode != 2)
                    {
                        // round the heading to the nearest eighth turn: (heading + 0x1000) & 0xE000
                        setS32(c, v0, g.read<uint16_t>(rec + 0x26) + 0x1000u);
                        setU64(c, v0, u64(c, v0) & 0xE000);
                        heading = uint32_t(u64(c, v0) & 0xFFFF);
                    }
                    else
                    {
                        heading = g.read<uint16_t>(rec + 0x2C);
                    }
                }
                setZe32(c, v0, heading);
                g.ret();
                return Result::Done;
            }

            // the frame: eight halfwords copied from the table at 0xC9A3D0 (four pairs)
            setS32(c, spr, frame);
            uint32_t src = 0xC9A3D0u, dst = frame;
            int32_t left = 4;
            setS32(c, a1, dst);
            setS32(c, a2, src);
            setS32(c, a0, uint32_t(left));
            for (;;)
            {
                const int32_t lo = g.read<int16_t>(src);
                setS32(c, v1, uint32_t(lo));
                --left;
                setS32(c, a0, uint32_t(left));
                const int32_t hi = g.read<int16_t>(src + 2);
                setS32(c, v0, uint32_t(hi));
                g.write<uint16_t>(dst, uint16_t(lo));
                g.write<uint16_t>(dst + 2, uint16_t(hi));
                src += 4;
                setS32(c, a2, src);
                dst += 4;
                setS32(c, a1, dst); // the delay slot of the loop's branch
                if (left <= 0)
                    break;
                if (g.backEdge(0x99E014)) // the loop's backward branch: a checkpoint
                    return Result::Resumed;
            }

            // search the eight table words for the mask; idx counts the mismatches
            setU64(c, a0, 0);
            uint32_t idx = 0;
            uint32_t entry = 0xCAA2E0u;
            setS32(c, v1, entry);
            for (;;)
            {
                const int32_t value = g.read<int32_t>(entry);
                setS32(c, v0, uint32_t(value));
                if (mask == value)
                {
                    // found: the copied halfword at index idx is the heading
                    setS32(c, v0, idx << 1);
                    setS32(c, v0, u32(c, v0) + frame);
                    const uint32_t heading = g.read<uint16_t>(u32(c, v0));
                    setZe32(c, v0, heading);
                    setS32(c, spr, frame + 16);
                    g.ret();
                    return Result::Done;
                }
                ++idx;
                setS32(c, a0, idx);
                const bool more = idx < 8;
                setU64(c, v0, more ? 1 : 0);
                entry += 4;
                setS32(c, v1, entry); // the delay slot of the loop's branch: always executed
                if (!more)
                    break;
                if (g.backEdge(0x99E040)) // checkpoint
                    return Result::Resumed;
            }
            setU64(c, v0, 0xFFFF);
            setS32(c, spr, frame + 16);
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------- 0xBC0A60
        // A switch on the low 16 bits of a0 minus 0x5CA: the 17 cases of the jump table at 0xCB1DF0 each give a small
        // value (0..0x2D); any other code gives 0xFFFF. Role inferred (code to slot index); the names are unknown.
        int caseValue(uint32_t label)
        {
            switch (label)
            {
            case 0xBC0A90u: return 0x10;
            case 0xBC0A98u: return 0x22;
            case 0xBC0AA0u: return 0x24;
            case 0xBC0AA8u: return 0x25;
            case 0xBC0AB0u: return 0x00;
            case 0xBC0AB8u: return 0x15;
            case 0xBC0AC0u: return 0x07;
            case 0xBC0AC8u: return 0x26;
            case 0xBC0AD0u: return 0x2A;
            case 0xBC0AD8u: return 0x2B;
            case 0xBC0AE0u: return 0x2D;
            case 0xBC0AE8u: return 0x2C;
            case 0xBC0AF0u: return 0x27;
            case 0xBC0AF8u: return 0x0E;
            case 0xBC0B00u: return 0x0F;
            case 0xBC0B08u: return 0x0D;
            case 0xBC0B10u: return 0x0A;
            default: return -1;
            }
        }

        Result mapCode5CA(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t code = uint32_t(u64(c, a0) & 0xFFFF);
            const int32_t index = int32_t(code - 0x5CAu);
            if (uint64_t(int64_t(index)) >= 17u)
            {
                setU64(c, at, 0);
                setU64(c, v0, 0xFFFF);
                g.ret();
                return Result::Done;
            }
            const uint32_t slot = 0xCB1DF0u + 4u * uint32_t(index);
            const int value = caseValue(g.read<uint32_t>(slot));
            if (value < 0)
                return Result::Declined; // an entry that is not one of the cases: the original decides
            setU64(c, at, 1);
            setS32(c, v1, 0xCB1DF0u);
            setS32(c, v0, uint32_t(value));
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------- 0x962990
        // A record of kind 4 (halfword +0x1A) whose timer (word +0x124) is below 0x900001 acts when the global byte at
        // 0x591E4C is clear and the float at the configuration record (gp - 0x7DFC) passes its two bounds: it calls
        // 0x9B3070 with the record's +0x26 and +0x120 halfwords, and when the result is at least 0x6001 it sets the
        // record's kind to 0xFF and returns 1. Otherwise it returns 0. Role inferred; the names are unknown.
        void setCond(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
        }

        Result kind4Action(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 0x20;
            if ((frame & 15) || !Guest::isPlainRam(frame, 0x20))
                return Result::Declined;
            const uint32_t rec = u32(c, a0);

            // the frame: ra at +0x10, s0 (128 bits) at +0; then s0 = a0 (the delay slot of the first branch)
            setS32(c, v0, 4);
            setS32(c, spr, frame);
            g.write<uint64_t>(frame + 0x10, u64(c, ra));
            g.write128(frame, GPR_VEC(c, s0));
            setU64(c, s0, u64(c, a0));

            // return with v0 = result: restore ra and s0, pop the frame
            auto leave = [&](uint64_t result) {
                setU64(c, v0, result);
                setU64(c, ra, g.read<uint64_t>(frame + 0x10));
                SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
                setS32(c, spr, frame + 0x20);
                g.ret();
                return Result::Done;
            };

            const uint32_t kind = g.read<uint16_t>(rec + 0x1A);
            setZe32(c, v1, kind);
            if (kind != 4)
                return leave(0);

            // the timer of the record against 0x900001
            const uint32_t timer = g.read<uint32_t>(rec + 0x124);
            setS32(c, v0, timer);
            setS32(c, at, 0x900000u);
            setU64(c, at, u64(c, at) | 1);
            setU64(c, at, u64(c, v0) < u64(c, at) ? 1 : 0);
            if (u64(c, at) != 0)
                return leave(0);

            // the global byte: when set, the call path is taken directly
            const uint32_t flagByte = g.read<uint8_t>(0x591E4C);
            setZe32(c, v0, flagByte);
            if (flagByte == 0)
            {
                // the configuration record (gp - 0x7DFC) and its two floats: -256.0f bounds the first test
                const uint32_t cfg = g.read<uint32_t>(u32(c, gp) - 0x7DFC);
                setS32(c, v1, cfg);
                setS32(c, v0, 0xC3800000u);
                uint32_t bits = 0xC3800000u;
                std::memcpy(&c->f[0], &bits, 4);
                c->f[1] = g.read<float>(cfg + 0x7FC);
                const bool high = FPU_C_OLE_S(c->f[1], c->f[0]);
                setCond(c, high);
                bool zeroPath = high;
                if (!high)
                {
                    c->f[0] = g.read<float>(cfg + 0x30);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    setS32(c, v0, 0x453C0000u);
                    bits = 0x453C0000u;
                    std::memcpy(&c->f[0], &bits, 4);
                    const bool below = FPU_C_OLT_S(c->f[1], c->f[0]);
                    setCond(c, below);
                    zeroPath = !below;
                }
                if (zeroPath)
                {
                    // 0x48: v0 = 0 and the backward branch to 0x962A14 (a checkpoint), then the return
                    setU64(c, v0, 0);
                    if (g.backEdge(0x962A14))
                        return Result::Resumed;
                    return leave(0);
                }
            }

            // 0x10: v0 = 1; the call of 0x9B3070 with a1 = +0x120 and a0 = +0x26 (the delay slot)
            setS32(c, v0, 1);
            setZe32(c, a1, g.read<uint16_t>(rec + 0x120));
            setZe32(c, a0, g.read<uint16_t>(rec + 0x26));
            if (!g.call(0x9B3070, 0x962A20))
                return Result::Resumed;

            // 0x28: the callee's result as a halfword; below 0x6001 the record is left alone
            const uint64_t result = u64(c, v0) & 0xFFFF;
            setU64(c, v0, result);
            setU64(c, at, int64_t(result) < 0x6001 ? 1 : 0);
            if (u64(c, at) != 0)
                return leave(0);
            setS32(c, v1, 0xFF);
            setS32(c, v0, 1);
            g.write<uint16_t>(rec + 0x1A, 0xFF);
            return leave(1);
        }

        // ---------------------------------------------------------------- 0xC11C80
        // Calls 0xC17E10 with a0 = a1 (its second argument goes on as a1 = a2), then indexes a 0xD8-step table with the
        // call's result byte (below 18) and the byte of a1 (below 11), and returns the address of the entry: 3456 * a1 +
        // 96 * byte + 0xEC past the first argument. When the indexes are out of range (or a1 >= 2) the second index is
        // taken as zero, and the table is read at the zero entry. Role inferred from the indexes; the names are unknown.
        Result slotAfterCall(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 0x30;
            if ((frame & 15) || !Guest::isPlainRam(frame, 0x30))
                return Result::Declined;

            // the frame: ra at +0x20, s1 and s0 (128 bits) at +0x10 and +0
            setS32(c, spr, frame);
            g.write<uint64_t>(frame + 0x20, u64(c, ra));
            g.write128(frame + 0x10, GPR_VEC(c, s1));
            g.write128(frame, GPR_VEC(c, s0));
            setU64(c, s1, u64(c, a0));
            setU64(c, s0, u64(c, a1));
            setU64(c, a1, u64(c, a2));
            setU64(c, a0, u64(c, s0)); // the delay slot of the call: a0 = s0
            if (!g.call(0xC17E10, 0xC11C9C))
                return Result::Resumed;

            // 0xC11CA4: the table index from s0 (the first byte) and the call's result byte
            setU64(c, v1, u64(c, s0) & 0xFF);
            setU64(c, a0, u64(c, v0) & 0xFF);
            setS32(c, v0, u32(c, v1) << 3);
            setU64(c, at, int64_t(u64(c, v1)) < 2 ? 1 : 0);
            setS32(c, v0, u32(c, v0) + u32(c, v1));
            setS32(c, v0, u32(c, v0) << 1);
            setS32(c, v0, u32(c, v0) + u32(c, s1));
            setS32(c, v0, u32(c, a0) + u32(c, v0));
            // the byte of the entry (+0x98) is loaded in the delay slot of the test below
            setZe32(c, a2, g.read<uint8_t>(u32(c, v0) + 0x98));
            bool zeroEntry = u64(c, at) == 0; // first byte at least 2
            if (!zeroEntry)
            {
                setU64(c, v0, u64(c, a2) & 0xFF);
                setU64(c, at, int64_t(u64(c, v0)) < 11 ? 1 : 0);
                zeroEntry = u64(c, at) == 0;
                if (!zeroEntry)
                {
                    setU64(c, at, int64_t(u64(c, a0)) < 18 ? 1 : 0);
                    zeroEntry = u64(c, at) == 0;
                }
            }

            if (zeroEntry)
            {
                // 0xD20: the entry of zero: a2 = 0, s0 = 0, then the backward branch to 0xCE8 (a checkpoint)
                setU64(c, a2, 0);
                setU64(c, s0, 0);
                if (g.backEdge(0xC11CE8))
                    return Result::Resumed;
            }

            // 0xCE8: the result from the two bytes: 3456 * a1 + 96 * a2 + 0xEC + s1
            setU64(c, a1, u64(c, s0) & 0xFF);
            setU64(c, v1, u64(c, a2) & 0xFF);
            setS32(c, a0, u32(c, a1) << 3);
            setS32(c, v0, u32(c, v1) << 1);
            setS32(c, v0, u32(c, v0) + u32(c, v1));
            setS32(c, a0, u32(c, a0) + u32(c, a1));
            setS32(c, v1, u32(c, a0) << 2);
            setS32(c, v0, u32(c, v0) << 5);
            setS32(c, v1, u32(c, v1) - u32(c, a0));
            setS32(c, v1, u32(c, v1) << 7);
            setS32(c, v1, u32(c, s1) + u32(c, v1));
            setS32(c, v0, u32(c, v1) + u32(c, v0));
            setS32(c, v0, u32(c, v0) + 0xECu);

            // return: restore ra, s1 and s0, pop the frame
            setU64(c, ra, g.read<uint64_t>(frame + 0x20));
            SET_GPR_VEC(c, s1, g.read<__m128i>(frame + 0x10));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            setS32(c, spr, frame + 0x30);
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------- 0x990750
        // Counts, among the 11 records that follow record block (a0 & 0xFF) * 11 (+1 when that is 0xFE; the index
        // is then 1, otherwise its remainder by 23 + 1), the active ones (sub-record byte +0x2C) whose float offsets
        // (f12 - +0xE0, f13 - +0xE8, truncated) are both within the radius a1 in absolute value. Returns the count
        // masked to a byte. Role inferred (neighbour count); the names are unknown.
        Result countNearbyRecords(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t id = uint32_t(u64(c, a0) & 0xFF);
            setU64(c, a0, id);
            const uint32_t x = id * 11u;
            setS32(c, a0, x);
            setS32(c, v0, 0xFF);
            setS32(c, v1, x + 1);
            if (x + 1 == 0xFF)
            {
                setS32(c, a0, 1); // branch-likely taken: its delay slot runs
            }
            else
            {
                setS32(c, v0, 0x17);
                divide(c, int32_t(x), 23);
                setU64(c, v0, c->hi);
                setS32(c, a0, u32(c, v0) + 1);
            }
            const uint32_t first = u32(c, a0);

            // 0x784: the record block at 0x58E5B0 + 576 * first; eleven records of 576 bytes
            setS32(c, v0, 0x58E5B0u);
            const uint32_t base = 0x58E5B0u + 576u * first;
            setS32(c, v1, base);
            setU64(c, a2, 0);
            setU64(c, a0, 0);
            uint32_t count = 0;
            uint32_t k = 0;
            uint32_t rec = base;
            for (;;)
            {
                const uint32_t sub = g.read<uint32_t>(rec + 4);
                setS32(c, v0, sub);
                const uint32_t active = g.read<uint8_t>(sub + 0x2C);
                setZe32(c, v0, active);
                if (active != 0)
                {
                    // x offset: f12 - record float +0xE0, truncated; |d| below the radius a1
                    c->f[0] = g.read<float>(rec + 0xE0);
                    c->f[0] = ps2::sub(c->f[12], c->f[0]);
                    c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                    setS32(c, v0, std::bit_cast<uint32_t>(c->f[0]));
                    if (int32_t(u32(c, v0)) <= 0)
                        setS32(c, v0, 0u - u32(c, v0)); // blezl: the negation is in the delay slot
                    setU64(c, at, uint64_t(int64_t(int32_t(u32(c, v0)))) < u64(c, a1) ? 1 : 0);
                    if (u64(c, at) != 0)
                    {
                        // y offset: f13 - record float +0xE8, the same test
                        c->f[0] = g.read<float>(rec + 0xE8);
                        c->f[0] = ps2::sub(c->f[13], c->f[0]);
                        c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));
                        setS32(c, v0, std::bit_cast<uint32_t>(c->f[0]));
                        if (int32_t(u32(c, v0)) <= 0)
                            setS32(c, v0, 0u - u32(c, v0));
                        setU64(c, at, uint64_t(int64_t(int32_t(u32(c, v0)))) < u64(c, a1) ? 1 : 0);
                        if (u64(c, at) != 0)
                        {
                            ++count;
                            setS32(c, a0, count);
                        }
                    }
                }
                ++k;
                setS32(c, a2, k);
                const bool more = k < 11;
                setU64(c, v0, more ? 1 : 0);
                rec += 0x240;
                setS32(c, v1, rec); // the delay slot of the loop's branch: always executed
                if (!more)
                    break;
                if (g.backEdge(0x9907A4)) // checkpoint
                    return Result::Resumed;
            }
            setU64(c, v0, u64(c, a0) & 0xFF);
            g.ret();
            return Result::Done;
        }
    }

    void addW15Rewrites()
    {
        auto w15 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, uint32_t stackBytes, bool wholeRam) {
            Rewrite r{.name = name, .group = "w15", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        w15("Pes6Match_ResetEventLatches", 0xA439C0, resetEventLatches, 1u << v0, 0, true);
        w15("Pes6Player_TurnHeadingLimited", 0xB341F0, turnHeadingLimited, 0, 0, true);
        w15("Pes6Player_GetEightWayHeading", 0x99DFF0, eightWayHeading, 1u << v0, 16, false);
        w15("Pes6Lookup_MapCode5CAToIndex", 0xBC0A60, mapCode5CA, 1u << v0, 0, false);
        w15("Pes6Player_CountNearbyRecords", 0x990750, countNearbyRecords, 1u << v0, 0, false);
        w15("Pes6Player_ConsumeKind4Action", 0x962990, kind4Action, 1u << v0, 4096, true);
        w15("Pes6Table_LookupRecordByCallResult", 0xC11C80, slotAfterCall, 1u << v0, 4096, false);
    }
}
