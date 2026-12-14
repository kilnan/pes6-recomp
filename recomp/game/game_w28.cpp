// Group w28: three functions of the match overlay, written by hand from their disassembly. Names are the
// game-side names of docs/function_names.tsv where there is one; the rest are inferred from what the code does
// (the role is not confirmed). The registers each function leaves (including the FPU, FCR31, HI/LO and the
// stack bytes) follow the original instruction by instruction; the cycles are the calls and the backward branches.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Scratch and saved registers as the game's code reads them: 32-bit results are sign-extended, as the
        // recompiled code leaves them.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // C.OLE.S and the other compares set the condition bit (23) of FCR31
            void compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            }
        };

        // The 32-byte frame of a function that keeps s0 and ra: ra is stored at sp+16 (sd), s0 whole at sp+0 (sq).
        // A scheduler stop leaves the frame live; the restore runs only on return.
        struct S0Frame
        {
            Guest &g;
            uint32_t sp = 0;

            bool enter()
            {
                sp = g.sp() - 32u;
                if ((sp & 15u) || !Guest::isPlainRam(sp, 32))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + 16, g.reg64(ra));
                g.write128(sp, g.reg128(s0));
                return true;
            }

            // ld ra / lq s0 / jr ra / addiu sp: the epilogue, returning to the caller
            Result restoreAndReturn(uint32_t jrPc)
            {
                auto *c = g.ctx();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp));
                SET_GPR_S32(c, spr, int32_t(sp + 32));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A guest call (JAL at callSite) and a backward branch (checkpoint at its target). The caller has already
        // executed the delay slot of the original.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // The height argument of the interception search (0xAABA00). The player's bytes 17 and 18 index a table at
        // 0x592980 (256 bytes per 105*b18, 840 per b17); the byte found there, shifted right by 2 and plus 148, is a
        // count N. The count times a slope (-544 or -420) is multiplied by the constant 0xB30F6353 (mult, so LO and
        // HI are set), and the high word plus the slope, shifted right by 7 and plus the slope's sign bit, is the
        // height limit.
        uint32_t heightCount(Guest &g, uint32_t player)
        {
            const uint32_t b17 = g.read<uint8_t>(player + 17);
            const uint32_t b18 = g.read<uint8_t>(player + 18);
            const uint32_t index = 0x592980u + 256u * (105u * b18) + 840u * b17;
            return (uint32_t(g.read<uint8_t>(index + 140)) >> 2) + 148u;
        }

        struct HeightLimit
        {
            int32_t shifted; // v0 after the sra
            uint32_t sign;   // v1: the slope's sign bit
            uint32_t arg;    // a1 for the call
        };

        HeightLimit heightLimit(R5900Context *c, int32_t slope)
        {
            const int64_t product = int64_t(int32_t(0xB30F6353u)) * int64_t(slope); // mult v0, slope
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            const uint32_t sum = uint32_t(int32_t(product >> 32)) + uint32_t(slope); // mfhi, addu
            HeightLimit h;
            h.shifted = int32_t(sum) >> 7;                 // sra 7
            h.sign = uint32_t(slope) >> 31;                // srl 31 of the slope
            h.arg = uint32_t(h.shifted) + h.sign;          // addu a1, v0, v1
            return h;
        }

        // 0xC855F0. Pes6Match_BlendSlotOffsetsByMode (name inferred: the role is not confirmed). A leaf. For the slot in
        // a0 it reads one 320-byte block per slot (from 0xCD0000): a mode word, four float inputs, two floats of a
        // second block; it blends them with a formula chosen by the mode (0..4, and an unchanged result otherwise)
        // and stores two floats, one per output block. All divisions are by 2.0.
        Result blendSlotOffsetsByMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t off = r.u32(a0) * 320u;  // sll/addu/sll: 5 * 64 bytes per slot
            constexpr uint32_t kBase = 0x00CD0000u;
            const uint32_t recA = kBase - 15872u + off;  // t0: its words at +16/+20 are the output-side inputs
            const uint32_t recB = kBase - 15628u + off;  // f0
            const uint32_t recC = kBase - 15624u + off;  // f7
            const uint32_t recD = kBase - 15792u + off;  // f3
            const uint32_t recE = kBase - 15788u + off;  // f6
            const uint32_t modeAt = kBase - 15836u + off;
            const uint32_t outX = kBase - 15776u + off;  // f5 is stored here
            const uint32_t outY = kBase - 15772u + off;  // f1 is stored here

            r.s32(t0, recA);
            r.s32(a3, recA + 16);
            r.s32(a2, recC);

            float &f0 = c->f[0], &f1 = c->f[1], &f2 = c->f[2], &f3 = c->f[3], &f4 = c->f[4];
            float &f5 = c->f[5], &f6 = c->f[6], &f7 = c->f[7];
            f0 = g.read<float>(recB);
            f7 = g.read<float>(recC);
            f6 = g.read<float>(recE);
            f3 = g.read<float>(recD);
            f2 = g.read<float>(recA + 216);
            f4 = g.read<float>(recA + 220);
            const int32_t mode = g.read<int32_t>(modeAt);
            const float two = std::bit_cast<float>(0x40000000u);

            switch (mode)
            {
            case 0:
            case 2:
                f1 = g.fdiv(f6, two);
                f0 = ps2::add(f4, f7);
                f1 = ps2::add(f1, f0);
                f0 = g.read<float>(recA + 20);
                f5 = g.read<float>(recA + 16);
                f1 = ps2::add(f0, f1);
                break;
            case 1:
                f0 = g.fdiv(f6, two);
                f5 = g.read<float>(recA + 16);
                f1 = g.read<float>(recA + 20);
                f0 = ps2::sub(f4, f0);
                f1 = ps2::add(f1, f0);
                break;
            case 3:
                f1 = two;
                f0 = g.fdiv(f3, f1);
                f3 = ps2::sub(f2, f0);
                f0 = g.fdiv(f7, f1);
                f0 = ps2::add(f4, f0);
                f2 = g.read<float>(recA + 16);
                f1 = g.read<float>(recA + 20);
                f5 = ps2::add(f2, f3);
                f1 = ps2::add(f1, f0);
                break;
            case 4:
                f0 = ps2::add(f2, f0);
                f2 = two;
                f1 = g.fdiv(f3, f2);
                f3 = ps2::add(f1, f0);
                f0 = g.fdiv(f7, f2);
                f0 = ps2::add(f4, f0);
                f2 = g.read<float>(recA + 16);
                f1 = g.read<float>(recA + 20);
                f5 = ps2::add(f2, f3);
                f1 = ps2::add(f1, f0);
                break;
            default:
                break; // other modes: f1 and f5 keep the caller's values
            }

            g.write<float>(outX, f5);
            g.write<float>(outY, f1);
            // the final integer registers: the output block's base and addresses
            r.s32(a0, kBase - 15772u);
            r.s32(a1, outX);
            r.s32(v1, outY);
            c->branch_pc = 0xC85764u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xAABD50. Pes6Ball_GetPlayerIntercept. The player's cached interception is checked first (0xA14EC0). While
        // its counter at +0x114 is below 289 the function returns at once; otherwise it asks 0xAABA00 for a new
        // interception with a height limit taken from the table above (slope 544 when the signed counter at +0x11C is
        // below 0x1000001, else 420).
        Result getPlayerIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            S0Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            r.u64(s0, r(a0)); // s0 = the player
            const uint32_t player = r.u32(s0);
            r.u64(a1, r(s0)); // the JAL's delay slot
            PES6_CALL(0xA14EC0, 0xAABD60);
            if (r(v0) != 0)
            {
                // a counter below 289 keeps the cached prediction: nothing more to do
                r.s32(v1, g.read<uint32_t>(player + 276));
                r.u64(at, r(v1) < 289);
                if (!r(at))
                    return frame.restoreAndReturn(0xAABEC8);
            }
            // the signed counter at +0x11C against 0x1000001 chooses the slope
            r.s32(v0, g.read<uint32_t>(player + 284));
            r.s32(at, 0x1000001);
            r.u64(at, r.s(v0) < r.s(at));
            r.s32(a2, g.read<uint8_t>(player + 18));
            const bool wideSlope = r(at) != 0;
            const int32_t count = int32_t(heightCount(g, player));
            const HeightLimit h = heightLimit(c, (wideSlope ? -544 : -420) * count);
            r.s32(v0, h.shifted);
            r.s32(v1, int32_t(h.sign));
            r.u64(at, wideSlope);
            r.u64(a0, r(s0));
            r.s32(a1, int32_t(h.arg));
            r.u64(a2, 0);
            if (wideSlope)
            {
                PES6_CALL(0xAABA00, 0xAABE20);
            }
            else
            {
                PES6_CALL(0xAABA00, 0xAABEB8);
            }
            return frame.restoreAndReturn(0xAABEC8);
        }

        // 0xAABED0. Pes6Ball_UpdateMotionIntercept. The owner record's class byte (+13, shifted right by 1) selects the
        // motion classes 6..8; for them a float at the owner (+56) is compared with a value built from the inner record's
        // halfword at +8, and when it is not above that the table-driven values at 0x5926E0 are stored into the
        // motion record (+0x1454, +0x145C) and the function calls 0xA15540. Otherwise (and when the cached prediction
        // is still valid) the function asks 0xA14EC0 and, if it has none, recomputes the interception with the height
        // limit of 0xAABD50 (slope 420) through 0xAABA00. The role is inferred.
        Result updateMotionIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            S0Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            r.s32(v0, 8);
            const uint32_t player = r.u32(a0);
            const uint32_t owner = g.read<uint32_t>(player + 4);
            r.s32(a1, owner);
            r.u64(s0, r(a0));
            const uint32_t motion = g.read<uint32_t>(owner + 4);
            r.s32(a0, motion);
            const uint32_t cls = uint32_t(g.read<uint8_t>(motion + 13)) >> 1;
            r.s32(v1, cls);
            // v0 holds the last class constant the original's tests loaded
            r.s32(v0, cls == 8 ? 8 : cls == 7 ? 7 : 6);
            const bool matched = cls == 6 || cls == 7 || cls == 8;
            if (matched)
            {
                const uint32_t h = g.read<uint16_t>(motion + 8);
                r.s32(v0, int32_t((h << 1) + 4));
                c->f[0] = g.read<float>(owner + 56);
                c->f[1] = FPU_CVT_S_W(int32_t((h << 1) + 4));
                const bool ahead = FPU_C_OLE_S(c->f[0], c->f[1]);
                r.compare(ahead);
                if (ahead)
                {
                    // the motion record's two floats (table 0x5926E0 selects the entry), then 0xA15540
                    const uint32_t ptr = g.read<uint32_t>(r.u32(gp) - 32252u);
                    r.s32(a3, ptr);
                    const uint32_t entry = uint32_t(g.read<uint8_t>(0x005926E0u)) * 4u;
                    r.s32(v1, 4);
                    r.u64(a0, r(s0));
                    r.u64(a1, r(s0));
                    c->f[0] = g.read<float>(ptr + entry + 1148);
                    g.write<float>(ptr + 5204, c->f[0]);
                    c->f[0] = g.read<float>(ptr + entry + 2940);
                    g.write<float>(ptr + 5212, c->f[0]);
                    r.s32(v0, ptr);
                    r.s32(a2, ptr);
                    r.s32(a3, ptr);
                    g.write<uint8_t>(ptr + 104, 4); // the sb in the JAL's delay slot
                    PES6_CALL(0xA15540, 0xAABF90);
                    return frame.restoreAndReturn(0xAAC05C);
                }
            }
            // not matched, or not ahead: the cached prediction first (0xA14EC0)
            r.u64(a0, r(s0));
            r.u64(a1, r(s0));
            PES6_CALL(0xA14EC0, 0xAABFA4);
            if (r(v0) != 0)
                return frame.restoreAndReturn(0xAAC05C);
            // no cached prediction: a new one with the slope-420 height limit (as 0xAABD50), a2 = 1
            const uint32_t count = heightCount(g, player);
            const HeightLimit h = heightLimit(c, -420 * int32_t(count));
            r.s32(v0, h.shifted);
            r.s32(v1, int32_t(h.sign));
            r.u64(a0, r(s0));
            r.s32(a1, int32_t(h.arg));
            r.u64(a2, 1);
            PES6_CALL(0xAABA00, 0xAAC044);
            PES6_BACK(0xAAC04C, 0xAABFB4);
            return frame.restoreAndReturn(0xAAC05C);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addW28Rewrites()
    {
        auto reg = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w28", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        reg("Pes6Match_BlendSlotOffsetsByMode", 0xC855F0, blendSlotOffsetsByMode);
        reg("Pes6Ball_GetPlayerIntercept", 0xAABD50, getPlayerIntercept, 1u << v0);
        reg("Pes6Ball_UpdateMotionIntercept", 0xAABED0, updateMotionIntercept, 1u << v0);
    }
}
