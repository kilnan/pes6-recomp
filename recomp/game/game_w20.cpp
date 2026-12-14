// Group w20: three leaf functions of the match overlay (no guest call, no I/O). Each runs atomically and charges what the
// original charges: 8 cycles for the call and 32 per backward branch taken. Role names are inferred from the arithmetic
// (the game's own names are not known here); the comments say what each block computes.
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
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, t8 = 24
        };

        // FCR31 condition flag, set by every C.cond.S; the branch that reads it follows in the original.
        void setCondition(R5900Context *c, bool cond)
        {
            c->fcr31 = cond ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
        }

        // 0xA99850 (Pes6Match_BlendLevelPairClamped, role inferred). The level is the global byte at 0x5926FC (0..255).
        // first  = a0.f224 + a0.f240 * level, second = a0.f232 + a0.f248 * level, each sum taken through the FPU
        // accumulator (ADDA then MADD). first is clamped to +-bound1, second to +-bound2; both go to a0+0x6C and a0+0x70.
        Result blendLevelPair(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t obj = g.reg(a0);
            if (!Guest::isPlainRam(obj, 0x100)) return Result::Declined;

            const uint8_t levelByte = g.read<uint8_t>(0x5926FCu);
            const float level = ps2::fromInt(int32_t(levelByte));
            const float bound1 = std::bit_cast<float>(0x46522400u);  // +13446.x (the negation is the sign flip)
            const float bound2 = std::bit_cast<float>(0x46082400u);  // +8712.x

            const float f224 = g.read<float>(obj + 224);
            const float f232 = g.read<float>(obj + 232);
            const float f240 = g.read<float>(obj + 240);
            const float f248 = g.read<float>(obj + 248);

            // first: accumulator = 0 + f224, then accumulator + f240 * level
            const float acc1 = ps2::add(0.0f, f224);
            float first = ps2::add(acc1, ps2::mul(f240, level));
            // second: accumulator = 0 + f232 (the accumulator the original leaves), then + f248 * level
            const float acc2 = ps2::add(0.0f, f232);
            float second = ps2::add(acc2, ps2::mul(f248, level));
            c->f_acc = acc2;

            // clamps: each comparison sets the flag, and the original skips the move when the flag says so
            bool cond = first <= bound1;
            setCondition(c, cond);
            if (!cond) first = bound1;
            cond = first < -bound1;
            setCondition(c, cond);
            if (cond) first = -bound1;
            cond = second <= bound2;
            setCondition(c, cond);
            if (!cond) second = bound2;
            cond = second < -bound2;
            setCondition(c, cond);
            if (cond) second = -bound2;

            g.write<float>(obj + 108, first);
            g.write<float>(obj + 112, second);

            // the scratch registers as the original leaves them
            c->f[0] = std::bit_cast<float>(0xC6082400u); // the last constant loaded (-bound2)
            c->f[1] = second;
            c->f[2] = f232;
            c->f[3] = level;
            c->f[4] = f248;
            c->f[5] = first;
            SET_GPR_ZE32(c, a2, levelByte);
            SET_GPR_S32(c, v1, int32_t(0xC6082400u));
            c->branch_pc = 0xA99958u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0x9A9F50 (Pes6Geometry_PointBetweenEdgePairs, role inferred). a0 = point (x, y, z). a1 = a record of four
        // pointers: +0 = A, +4 = D, +8 = B, +12 = C. Pair one (A, B): the point's offsets dx, dy, dz from record B and
        // the span dw of record A against B; dw == 0 gives 0, and so does dy < (((A8 - B8) / dw) * dz). Pair two (C, D)
        // the same way: dw2 == 0 gives 0, else the result is 1 when dy2 <= (((D8 - C8) / dw2) * dz2), else 0.
        // The offsets of the pair in use are kept in the 16-byte frame below sp (the caller's sp minus 16).
        Result pointBetweenEdgePairs(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 16;
            if (!Guest::isPlainRam(frame, 16)) return Result::Declined;

            struct Offsets
            {
                float dx, dy, dz, dw;
            };
            const uint32_t point = g.reg(a0);
            const uint32_t records = g.reg(a1);
            const uint32_t ptrA = g.read<uint32_t>(records + 0);
            const uint32_t ptrD = g.read<uint32_t>(records + 4);
            const uint32_t ptrB = g.read<uint32_t>(records + 8);
            const uint32_t ptrC = g.read<uint32_t>(records + 12);
            const float px = g.read<float>(point + 0);
            const float py = g.read<float>(point + 4);
            const float pz = g.read<float>(point + 8);

            // the registers every exit leaves: f6 = 0, f7..f9 = the point, f2..f5 = the offsets, a2/a3 = the frame slots
            auto finish = [&](uint32_t result, uint32_t v1Value, float f0, float f1, const Offsets &o) {
                c->f[0] = f0;
                c->f[1] = f1;
                c->f[2] = o.dw;
                c->f[3] = o.dz;
                c->f[4] = o.dy;
                c->f[5] = o.dx;
                c->f[6] = 0.0f;
                c->f[7] = pz;
                c->f[8] = py;
                c->f[9] = px;
                SET_GPR_S32(c, v0, int32_t(result));
                SET_GPR_S32(c, v1, int32_t(v1Value));
                SET_GPR_S32(c, a2, int32_t(frame + 8));
                SET_GPR_S32(c, a3, int32_t(frame + 4));
                c->branch_pc = 0x9AA054u;
                c->in_delay_slot = false;
                g.ret();
            };

            // pair one: record A against record B
            const float b4 = g.read<float>(ptrB + 4);
            const float b8 = g.read<float>(ptrB + 8);
            const float b12 = g.read<float>(ptrB + 12);
            const float a8 = g.read<float>(ptrA + 8);
            const float a12 = g.read<float>(ptrA + 12);
            const Offsets first{ps2::sub(px, b4), ps2::sub(py, b8), ps2::sub(pz, b12), ps2::sub(a12, b12)};
            g.write<float>(frame + 0, first.dx);
            g.write<float>(frame + 4, first.dy);
            g.write<float>(frame + 8, first.dz);

            bool cond = first.dw == 0.0f;
            setCondition(c, cond);
            if (cond)
            {
                finish(0, ptrB, b12, a12, first);
                return Result::Done;
            }
            const float slope1 = ps2::mul(g.fdiv(ps2::sub(a8, b8), first.dw), first.dz);
            cond = first.dy < slope1;
            setCondition(c, cond);
            if (cond)
            {
                finish(0, ptrB, slope1, a8, first);
                return Result::Done;
            }

            // pair two: record C against record D
            const float c4 = g.read<float>(ptrC + 4);
            const float c8 = g.read<float>(ptrC + 8);
            const float c12 = g.read<float>(ptrC + 12);
            const float d8 = g.read<float>(ptrD + 8);
            const float d12 = g.read<float>(ptrD + 12);
            const Offsets second{ps2::sub(px, c4), ps2::sub(py, c8), ps2::sub(pz, c12), ps2::sub(d12, c12)};
            g.write<float>(frame + 0, second.dx);
            g.write<float>(frame + 4, second.dy);
            g.write<float>(frame + 8, second.dz);

            cond = second.dw == 0.0f;
            setCondition(c, cond);
            if (cond)
            {
                finish(0, ptrC, c12, d12, second);
                return Result::Done;
            }
            const float slope2 = ps2::mul(g.fdiv(ps2::sub(d8, c8), second.dw), second.dz);
            cond = second.dy <= slope2;
            setCondition(c, cond);
            finish(cond ? 1u : 0u, ptrC, slope2, d8, second);
            return Result::Done;
        }

        // 0x998290 (Pes6Player_ResolveRoleSlot, role inferred). a0 = a player record: byte +0 is a role code, byte +18 an
        // index r. Pass one searches the 8 entries of the 40-byte table at 0x592800 for the code (entry byte +16): a hit
        // at k returns k, or 255 when the entry's byte +3 is below 2. Otherwise pass two runs up to 8 turns over the byte
        // map at 0x592940+r. A turn takes the entry T that the map names; when that entry's byte +3 is 1 it looks up a
        // 576-byte cell at 0x58E5B0 + 576*t4, where t4 = byte +16 of the entry mod 23 (1 when that byte is 255; LO/HI get
        // the division). T is returned when the entry's byte +4 is zero, the cell's byte 0 matches neither global byte
        // (0x591E19, 0x591E4C) and the cell's byte +16 is zero. Otherwise the map takes the entry's byte +2 and the next
        // turn runs. When all 8 turns continue, 255 is returned.
        Result resolveRoleSlot(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t player = g.reg(a0);
            const uint8_t code = g.read<uint8_t>(player);

            // backward branches taken: one per turn that continues (turns 0..6 of each pass)
            uint32_t backs = 0;

            // pass one
            for (uint32_t k = 0; k < 8; ++k)
            {
                const uint32_t entry = 0x592800u + 40u * k;
                if (code == g.read<uint8_t>(entry + 16))
                {
                    const uint8_t row = g.read<uint8_t>(0x592803u + 40u * k);
                    const bool low = row < 2;
                    SET_GPR_S32(c, a0, int32_t(40u * k));
                    SET_GPR_S32(c, a2, int32_t(entry));
                    SET_GPR_ZE32(c, v1, row);
                    SET_GPR_U64(c, at, low ? 1u : 0u);
                    SET_GPR_S32(c, v0, low ? 255 : int32_t(k));
                    g.backEdges(backs);
                    c->branch_pc = 0x9983ACu;
                    c->in_delay_slot = false;
                    g.ret();
                    return Result::Done;
                }
                if (k < 7) ++backs;
            }

            // pass two: the global bytes it compares against, and the registers it may leave
            const uint8_t a2Byte = g.read<uint8_t>(0x591E19u);
            const uint8_t a3Byte = g.read<uint8_t>(0x591E4Cu);
            uint32_t entryAddr = g.reg(t8);
            uint32_t cell = g.reg(t2);
            uint32_t mod = g.reg(t4);
            bool cellSet = false, modSet = false;

            // the exit: v0 = the result, t1 = the last byte read, t0 = the turn count, v1 = the map cell
            auto finish = [&](uint32_t result, uint32_t t1Value, uint32_t turns, uint32_t mapAddr) {
                SET_GPR_S32(c, v0, int32_t(result));
                SET_GPR_S32(c, v1, int32_t(mapAddr));
                SET_GPR_S32(c, a1, 0x592800);
                SET_GPR_ZE32(c, a2, a2Byte);
                SET_GPR_ZE32(c, a3, a3Byte);
                SET_GPR_S32(c, t0, int32_t(turns));
                SET_GPR_ZE32(c, t1, t1Value);
                SET_GPR_S32(c, t3, 0x58E5B0);
                SET_GPR_S32(c, t5, 23);
                SET_GPR_S32(c, t6, 255);
                SET_GPR_S32(c, t7, 1);
                SET_GPR_S32(c, t8, int32_t(entryAddr));
                if (cellSet) SET_GPR_S32(c, t2, int32_t(cell));
                if (modSet) SET_GPR_U64(c, t4, uint64_t(mod));
                g.backEdges(backs);
                c->branch_pc = 0x9983ACu;
                c->in_delay_slot = false;
                g.ret();
            };

            for (uint32_t turn = 0; turn < 8; ++turn)
            {
                const uint32_t mapAddr = 0x592940u + g.read<uint8_t>(player + 18);
                const uint8_t entryIndex = g.read<uint8_t>(mapAddr);
                entryAddr = 0x592800u + 40u * entryIndex;

                const uint8_t kind = g.read<uint8_t>(entryAddr + 3);
                if (kind != 1)
                {
                    finish(entryIndex, kind, turn, mapAddr);
                    return Result::Done;
                }

                // the mod-23 index of the entry's +16 byte (255 gives 1); the division sets LO and HI
                const uint8_t slot = g.read<uint8_t>(entryAddr + 16);
                if (slot == 255)
                {
                    mod = 1;
                }
                else
                {
                    mod = slot % 23u;
                    c->lo = uint64_t(int64_t(int32_t(slot / 23u)));
                    c->hi = uint64_t(int64_t(int32_t(slot % 23u)));
                }
                modSet = true;
                cell = 0x58E5B0u + 576u * mod;
                cellSet = true;

                if (g.read<uint8_t>(entryAddr + 4) == 0)
                {
                    const uint8_t first = g.read<uint8_t>(cell);
                    if (first != a3Byte && first != a2Byte && g.read<uint8_t>(cell + 16) == 0)
                    {
                        finish(entryIndex, 0, turn, mapAddr);
                        return Result::Done;
                    }
                }

                // the map cell takes the entry's +2 byte; the loop branch is taken while the turn count is below 8
                const uint8_t next = g.read<uint8_t>(entryAddr + 2);
                g.write<uint8_t>(mapAddr, next);
                if (turn == 7)
                {
                    finish(255, next, 8, mapAddr);
                    return Result::Done;
                }
                ++backs;
            }
            return Result::Done; // not reached: the last turn returns above
        }
    }

    void addW20Rewrites()
    {
        auto w20 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t maxCycles, uint32_t maxCheckpoints,
                      uint32_t stackBytes, uint32_t returns, bool wholeRam) {
            Rewrite r{.name = name, .group = "w20", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = maxCycles, .maxCheckpoints = maxCheckpoints,
                      .stackBytes = stackBytes, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = wholeRam;
            add(r);
        };
        w20("Pes6Match_BlendLevelPairClamped", 0xA99850, blendLevelPair, 8, 0, 0, 0, true);
        w20("Pes6Geometry_PointBetweenEdgePairs", 0x9A9F50, pointBetweenEdgePairs, 8, 0, 16, 1u << v0, false);
        w20("Pes6Player_ResolveRoleSlot", 0x998290, resolveRoleSlot, 8 + 32 * 14, 14, 0, 1u << v0, true);
    }
}
