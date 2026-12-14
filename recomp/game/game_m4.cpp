// Match overlay, group m4: goal net, keeper positioning and ball-into-goal tests, running heading.
// Every function leaves the guest machine as the original does: the registers it touches (low 64 bits; the upper
// halves are never written by these functions), FCR31's condition bit, the stack bytes below sp, the emulated cycles
// (8 per call, 32 per backward branch, each of them a scheduler checkpoint).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cmath>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.xx.s: the FPU condition bit
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A guest call / a backward branch of the original (its delay slot already executed): a checkpoint where the
        // scheduler may stop us; the guest registers must hold the original's values at that point.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // ------------------------------------------------------------------------------------------------------
        // 9A7910  Pes6Match_IntegrateGoalNetNodes(a0 = net, f12 = time step)
        //
        // The goal net is 239 nodes of 32 bytes starting at net+0x70. A node holds a pointer to its vertex (XYZ
        // floats), a displacement per axis at +0x10/+0x14/+0x18 and two enable bytes at +0x1C/+0x1D. For every node
        // whose two flags are both non-zero each displacement is clamped to [-20, 20] and added to the vertex,
        // scaled by |step|. Every node's second flag is then set to 1.
        //   step == 0   nothing to do
        //   step == 1   vertex += displacement (plain add)
        //   otherwise   vertex += displacement * |step| (multiply-add on the FPU accumulator)
        // The original is one loop per variant with a branch-back after every clamp, and each of those backward
        // branches is a checkpoint with a state of its own.
        Result integrateGoalNetNodes(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t nodeCount = 239, nodeStride = 32;
            constexpr uint32_t vertexPtr = 0, disp = 0x10, flagA = 0x1C, flagB = 0x1D;

            uint32_t node = g.reg(a0) + 0x70;
            r.s32(v0, node);
            const float step = c->f[12] = std::fabs(c->f[12]);
            c->f[4] = 0.0f;
            if (r.compare(c->f[4] == step))
            {
                r.s32(v0, 1);
                c->branch_pc = 0x9A7B80;
                g.ret();
                return Result::Done;
            }
            const bool unit = (c->f[0] = 1.0f, r.compare(c->f[0] == step)); // step == 1.0 takes the plain-add loop
            const float limit = 20.0f;
            c->f[3] = limit;
            c->f[2] = -limit;
            r.s32(v1, 0xC1A00000u);
            r.s32(a0, 1);
            r.u64(a2, 0);

            // checkpoint after an axis clamp: where the original resumes and the branch it came from
            struct Retry { uint32_t site, head; };
            static constexpr Retry mulHigh[3] = {{0x9A7B50, 0x9A7980}, {0x9A7B60, 0x9A79B8}, {0x9A7B70, 0x9A79F0}};
            static constexpr Retry mulLow[3] = {{0x9A7B58, 0x9A7990}, {0x9A7B68, 0x9A79C8}, {0x9A7B78, 0x9A7A00}};
            static constexpr Retry addHigh[3] = {{0, 0}, {0x9A7B30, 0x9A7AA8}, {0x9A7B40, 0x9A7AE0}}; // x: no branch
            static constexpr Retry addLow[3] = {{0x9A7B28, 0x9A7A80}, {0x9A7B38, 0x9A7AB8}, {0x9A7B48, 0x9A7AF0}};
            const uint32_t loopHead = unit ? 0x9A7A4C : 0x9A795C, loopSite = unit ? 0x9A7B14 : 0x9A7A24;

            for (uint32_t index = 0; index < nodeCount; ++index, node += nodeStride)
            {
                const uint32_t a = g.read<uint8_t>(node + flagA), b = g.read<uint8_t>(node + flagB);
                r.u64(a1, a);
                r.u64(v1, a & b);
                if (a & b)
                {
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        const uint32_t slot = node + disp + 4 * axis;
                        float value = c->f[0] = g.read<float>(slot);
                        // above +20: store +20 (original: bc1f to a stub, or a likely delay slot in the add loop)
                        if (!r.compare(value <= limit))
                        {
                            g.write<float>(slot, limit);
                            const Retry &t = unit ? addHigh[axis] : mulHigh[axis];
                            if (t.site) PES6_BACK(t.site, t.head);
                        }
                        // below -20: store -20
                        value = c->f[0] = g.read<float>(slot);
                        if (r.compare(value < -limit))
                        {
                            g.write<float>(slot, -limit);
                            const Retry &t = unit ? addLow[axis] : mulLow[axis];
                            PES6_BACK(t.site, t.head);
                        }
                        // vertex[axis] += displacement
                        const uint32_t vertex = g.read<uint32_t>(node + vertexPtr);
                        r.s32(v1, vertex);
                        const float shift = c->f[1] = g.read<float>(slot);
                        const float old = c->f[0] = g.read<float>(vertex + 4 * axis);
                        float result;
                        if (unit)
                            result = ps2::add(old, shift);
                        else
                        {
                            c->f_acc = ps2::add(c->f[4], old);
                            result = ps2::add(c->f_acc, ps2::mul(shift, step));
                        }
                        c->f[0] = result;
                        g.write<float>(vertex + 4 * axis, result);
                    }
                }
                g.write<uint8_t>(node + flagB, 1);
                r.u64(a2, index + 1);
                r.u64(v1, index + 1 < nodeCount ? 1 : 0);
                r.s32(v0, node + nodeStride);
                if (index + 1 < nodeCount) PES6_BACK(loopSite, loopHead);
            }
            if (unit) PES6_BACK(0x9A7B1C, 0x9A7A30); // "b" back to the common exit
            r.s32(v0, 1);
            c->branch_pc = 0x9A7B80;
            g.ret();
            return Result::Done;
        }

        void setFloatBits(R5900Context *c, int f, uint32_t bits) { c->f[f] = std::bit_cast<float>(bits); }

        // lw + "unsigned int to float" as the compiler emits it: values with the top bit set are halved (keeping the
        // low bit), converted and doubled. Leaves v0 = raw (or its low bit), v1 = the halved value, f0 = the integer
        // bits and f1 = the float.
        float loadUnsignedAsFloat(Guest &g, Regs &r, uint32_t addr)
        {
            auto *c = g.ctx();
            const uint32_t raw = g.read<uint32_t>(addr);
            r.s32(v0, raw);
            if (int32_t(raw) < 0)
            {
                r.s32(v1, raw >> 1);
                r.s32(v0, raw & 1);
                const uint32_t folded = (raw >> 1) | (raw & 1);
                r.s32(v1, folded);
                setFloatBits(c, 0, folded);
                c->f[1] = FPU_CVT_S_W(int32_t(folded));
                c->f[1] = ps2::add(c->f[1], c->f[1]);
            }
            else
            {
                setFloatBits(c, 0, raw);
                c->f[1] = FPU_CVT_S_W(int32_t(raw));
            }
            return c->f[1];
        }

        // ------------------------------------------------------------------------------------------------------
        // C20350  Pes6Player_TestKeeperPositionRange(a0 = keeper, a1 = ball distance, a2 = tight-limit flag)
        //
        // Does the keeper meet the conditions of the "positioned in goal" mode? Returns v0 = 1 or 0. Only the order of
        // the checks matters: the guest functions it asks (9D8B80, 9B33A0, AA32C0, A09950, 98F6C0) are called in the
        // original order and their results gate the later tests.
        Result testKeeperPositionRange(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t gpGlobal = uint32_t(-32252); // gp-relative pointer to the match state
            const uint32_t keeper = g.reg(a0);
            const auto leave = [&](uint64_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0xC205F0);
            };

            r.u64(s2, r(a0));
            r.u64(s1, r(a1));
            r.u64(v0, g.read<uint8_t>(keeper + 0x24));
            r.u64(s0, r(a2));
            if (!r(v0))
            {
                // keeper not yet enabled: a negative answer of 9D8B80 rejects at once
                PES6_CALL(0x9D8B80, 0xC2048C);
                if (r(v0)) return leave(0);
                PES6_BACK(0xC20494, 0xC20378);
            }

            // goal distance too large (limit 0x46726400 as a float)
            loadUnsignedAsFloat(g, r, keeper + 0x114);
            r.s32(v0, 0x46726400u);
            setFloatBits(c, 0, 0x46726400u);
            if (!r.compare(c->f[1] <= c->f[0])) return leave(1);

            // the position test with the keeper's heading through 9B33A0, against a limit chosen by a2
            const bool tight = r(s0) != 0;
            r.s32(v1, int16_t(g.read<uint16_t>(keeper + 20)));
            r.s32(v0, 0xC6526400u);
            r.u64(a0, r(s2));
            setFloatBits(c, 0, 0xC6526400u);
            setFloatBits(c, 1, r.u32(v1));
            c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v1)));
            c->f[0] = ps2::mul(c->f[0], c->f[1]);
            setFloatBits(c, 0, uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(a2, 0);
            PES6_CALL(0x9B33A0, tight ? 0xC203F8 : 0xC20444);
            const uint32_t reach = tight ? 0x01000001u : 0x00C40001u;
            r.s32(at, reach);
            r.u64(at, r(v0) < r(at) ? 1 : 0);
            if (!r(at)) return leave(0);

            PES6_CALL(0xAA32C0, 0xC20468); // a0 = keeper (set in the delay slot)
            r.u64(s0, r(v0));
            r.s32(at, 0x01440000u);
            r.u64(at, r.s(s0) < r.s(at) ? 1 : 0);
            if (r(at)) return leave(0);
            r.u64(a0, r(s2));
            PES6_CALL(0xA09950, 0xC204A4);
            if (!r(v0))
            {
                // second look at the kick-off style flag of the match state
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpGlobal));
                r.s32(v0, 11);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + 132));
                if (r(v1) == r(v0))
                {
                    r.u64(at, r.s(s1) < 4096 ? 1 : 0);
                    if (r(at))
                    {
                        r.s32(v0, g.read<uint32_t>(keeper + 272));
                        r.u64(v0, r(s1) < r(v0) ? 1 : 0);
                        if (r(v0)) return leave(1);
                        r.s32(at, 0x01000001u);
                        r.u64(at, r.s(s0) < r.s(at) ? 1 : 0);
                        if (!r(at)) return leave(1);
                        PES6_BACK(0xC20540, 0xC204B4);
                    }
                    else
                        PES6_BACK(0xC2051C, 0xC204B4);
                }
                else
                    PES6_BACK(0xC20510, 0xC204B4);
            }

            // goal distance within the shorter limit (0x46526400) hands over to the keeper-in-goal tests
            loadUnsignedAsFloat(g, r, keeper + 0x114);
            r.s32(v0, 0x46526400u);
            setFloatBits(c, 0, 0x46526400u);
            if (!r.compare(c->f[1] <= c->f[0])) return leave(1);
            r.u64(a0, r(s2));
            PES6_CALL(0x98F6C0, 0xC20550);
            if (r(v0))
            {
                // ball close enough to the line scaled by the keeper heading: reject when the speed term is smaller
                r.s32(a0, int16_t(g.read<uint16_t>(keeper + 20)));
                r.s32(v0, 0x44800000u);
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpGlobal));
                setFloatBits(c, 1, r.u32(v0));
                setFloatBits(c, 0, 0);
                c->f[2] = g.read<float>(keeper + 224);
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                setFloatBits(c, 1, r.u32(a0));
                c->f[0] = g.read<float>(r.u32(v1) + 16);
                c->f[3] = FPU_CVT_S_W(int32_t(r.u32(a0)));
                c->f[1] = ps2::mul(c->f[0], c->f[3]);
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[2], c->f[3]));
                if (r.compare(c->f[1] < c->f[0])) return leave(0);
            }
            r.s32(v0, 0x590000u);
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + 0x1E4C)); // 0x591E4C: a match flag
            if (!r(v0)) return leave(0);
            r.u64(a0, r(s2));
            PES6_CALL(0xA09950, 0xC205BC);
            if (r(v0))
            {
                PES6_BACK(0xC205C4, 0xC205B4);
                return leave(0);
            }
            r.s32(v0, g.read<uint32_t>(keeper + 276));
            r.u64(at, r(v0) < 4097 ? 1 : 0);
            if (r(at))
            {
                PES6_BACK(0xC205D4, 0xC205B4);
                return leave(0);
            }
            return leave(1);
        }

        // div by a positive constant: LO = quotient, HI = remainder (both sign-extended), as the CPU leaves them
        void divideBy(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(dividend / divisor));
            c->hi = uint64_t(int64_t(dividend % divisor));
        }

        // ------------------------------------------------------------------------------------------------------
        // 993A80  Pes6Ai_TestSideAttackOpportunity(a0 = side)
        //
        // Picks the player record that stands for the other side's controller slot, then checks the ball (slow
        // enough), the reference player's reach and counts the players of one 11-record block that stand close to
        // the ball line; returns v0 = 1 (press the attack) or 0. All records are 0x240 bytes from 0x58E5B0. Record
        // numbers come from "x mod 23, 255 = none -> 1" arithmetic.
        Result testSideAttackOpportunity(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t gpMatch = uint32_t(-32252); // gp-relative pointer to the match state
            constexpr uint32_t recordBase = 0x58E5B0, recordSize = 0x240;
            constexpr uint32_t flagTable = 0x591E67; // per-team flag, indexed by the record's team byte (+0x12)
            constexpr uint32_t scaleTable = 0x591E90; // per-class scale of the reference player (float)
            const auto leave = [&](uint64_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0x993D70);
            };
            // "x mod 23 (255 -> 1)": the record number; the remainder of the division stays in HI/LO
            const auto wrapIndex = [&](uint32_t x) { return x == 255 ? 1u : uint32_t((divideBy(c, int32_t(x), 23), c->hi)); };

            // 1. the reference record: slot 11 * (side ^ 1), plus one, wrapped
            const uint32_t slot = 11 * ((r.u32(a0) & 0xFF) ^ 1);
            uint32_t index;
            if (slot + 1 == 255)
                index = 1;
            else
            {
                divideBy(c, int32_t(slot), 23);
                index = uint32_t(c->hi) + 1;
            }
            const uint32_t reference = recordBase + 9 * index * 64;
            const uint32_t teamFlag = g.read<uint8_t>(g.read<uint8_t>(reference + 0x12) + flagTable);
            r.s32(v1, g.read<uint8_t>(reference + 0x12));
            r.s32(s0, reference);
            if (!teamFlag)
            {
                r.s32(a0, 9 * index * 64);
                return leave(0);
            }
            r.s32(v0, teamFlag);
            r.s32(a0, reference);
            PES6_CALL(0x98F7E0, 0x993B04);
            if (!r(v0)) return leave(0);
            r.u64(a0, r(s0));
            PES6_CALL(0x98F6C0, 0x993B1C);
            if (r(v0)) return leave(0);

            // 2. the ball must be slow enough: |ball speed| <= 5160
            r.s32(a3, g.read<uint32_t>(r.u32(gp) + gpMatch));
            const uint32_t match = r.u32(a3);
            c->f[0] = g.read<float>(match + 24);
            c->f[1] = std::fabs(c->f[0]);
            r.s32(v0, 0x45A14000u);
            setFloatBits(c, 0, 0x45A14000u);
            if (!r.compare(c->f[1] <= c->f[0])) return leave(0);
            r.s32(v0, 0x590000);
            r.u64(a2, g.read<uint8_t>(0x591E4C)); // a record number (the match's special player), 0 = none
            if (!r(a2)) return leave(0);

            // 3. scale = heading * per-class factor; too negative rejects
            const int32_t heading = int16_t(g.read<uint16_t>(reference + 20));
            const uint32_t klass = g.read<uint8_t>(reference + 19);
            r.s32(a1, heading);
            r.s32(v0, 0xC5D26400u);
            r.s32(v1, scaleTable);
            r.u64(a0, klass);
            setFloatBits(c, 4, r.u32(v0));
            setFloatBits(c, 0, uint32_t(heading));
            c->f[6] = FPU_CVT_S_W(heading);
            r.s32(v0, scaleTable + 4 * klass);
            c->f[0] = ps2::mul(g.read<float>(scaleTable + 4 * klass), c->f[6]);
            if (r.compare(c->f[0] < c->f[4])) return leave(0);

            // 4. count the players of the block that stand near the ball line (+/-5120) and in front
            r.s32(v1, 0x43800000u);
            r.s32(v0, 0x45A00000u);
            setFloatBits(c, 3, r.u32(v1));
            setFloatBits(c, 0, r.u32(v0));
            r.u64(t0, 0);
            r.u64(t1, 0);
            r.s32(a1, match + 16);
            r.s32(a0, match + 24);
            for (uint32_t player = reference, n = 0; n < 11; ++n, player += recordSize)
            {
                const uint32_t info = g.read<uint32_t>(player + 4);
                const uint32_t inPlay = g.read<uint8_t>(info + 44);
                r.s32(v0, info);
                r.u64(v0, inPlay);
                if (inPlay)
                {
                    c->f[2] = g.read<float>(player + 224);
                    c->f[1] = g.read<float>(match + 16);
                    c->f[5] = ps2::mul(c->f[2], c->f[6]);
                    c->f[2] = ps2::mul(c->f[1], c->f[6]);
                    c->f[1] = ps2::add(c->f[3], c->f[5]);
                    bool counted = false;
                    if (!r.compare(c->f[2] <= c->f[1]))
                    {
                        c->f[2] = g.read<float>(player + 232);
                        c->f[1] = std::fabs(ps2::sub(c->f[2], g.read<float>(match + 24)));
                        if (r.compare(c->f[1] < c->f[0]))
                        {
                            r.s32(t0, r.u32(t0) + 1);
                            counted = true;
                        }
                        else
                            PES6_BACK(0x993C28, 0x993BF8); // re-test the second condition
                    }
                    if (!counted && !r.compare(c->f[4] <= c->f[5]))
                        r.s32(t0, r.u32(t0) + 1);
                }
                r.s32(t1, n + 1);
                r.u64(v0, n + 1 < 11 ? 1 : 0);
                r.s32(s0, player + recordSize);
                if (n + 1 < 11) PES6_BACK(0x993C40, 0x993BC8);
            }
            r.u64(at, r.s(t0) < 3 ? 1 : 0);
            if (!r(at)) return leave(0);

            // 5. the record of the special player and the limit stored for the other side's slot
            const uint32_t special = wrapIndex(r.u32(a2));
            const uint32_t specialRecord = recordBase + 576 * special;
            const uint32_t other = (g.read<uint8_t>(specialRecord + 19) ^ 1) * 11;
            const uint32_t timer = g.read<uint32_t>(specialRecord + 272) + 0x10000;
            const uint32_t limitIndex = wrapIndex(g.read<uint8_t>(0xCB56BC + other));
            const uint32_t limit = g.read<uint32_t>(0x58E6C0 + 576 * limitIndex);
            r.u64(a0, limitIndex);
            r.s32(s0, specialRecord);
            r.s32(v1, 576 * limitIndex);
            r.s32(a2, 0xCB56BC);
            r.u64(a3, g.read<uint8_t>(specialRecord + 19) ^ 1);
            r.s32(a1, timer);
            r.s32(v0, limit);
            r.u64(at, uint64_t(int64_t(int32_t(limit))) < uint64_t(int64_t(int32_t(timer))) ? 1 : 0);

            if (!r(at))
            {
                // limit not below the timer: the special player decides through 9909D0 and the 990590 cone test
                r.u64(a0, r(s0));
                r.s32(a1, 0x100000);
                PES6_CALL(0x9909D0, 0x993D24);
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                {
                    r.u64(a1, g.read<uint16_t>(specialRecord + 38));
                    r.u64(a0, r(s0));
                    r.s32(a2, 12288);
                    r.s32(a3, 0x240000);
                    r.u64(t0, 1);
                    PES6_CALL(0x990590, 0x993D4C);
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0))
                    {
                        PES6_BACK(0x993D58, 0x993D38);
                        r.u64(v0, 0);
                        PES6_BACK(0x993D38, 0x993CFC);
                    }
                    else
                    {
                        r.s32(v0, 1);
                        PES6_BACK(0x993D60, 0x993CFC);
                    }
                }
                else
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x993D38, 0x993CFC);
                }
            }
            else
                r.u64(v0, 0);

            // verdict: a "yes" from the cone test stands; otherwise the flag at CB5397 decides
            if (r(v0)) return leave(1);
            r.s32(v0, 0xCB0000);
            r.u64(v0, g.read<uint8_t>(0xCB5397));
            return leave(r(v0) ? 1 : 0);
        }

        // |x| as the 32-bit "blezl v0 / negu v0" pair leaves it in v0
        uint32_t negateIfNotPositive(int32_t v) { return v <= 0 ? uint32_t(0) - uint32_t(v) : uint32_t(v); }

        // ------------------------------------------------------------------------------------------------------
        // 9BD8A0  Pes6Player_IsBallHeadingIntoGoal(a0 = ball) -> v0 = 1 / 0
        //
        // A kick with curl: the ball's heading (+0x58 of the match state, bent by the curl amount +0x6A towards the
        // side given by +0x6C) is turned into a distance along the goal line with the sin/cos pair BBB990/BBB9C0.
        // The point where the ball would cross the goal line is compared with the goal mouth, with a random
        // allowance (2AE670), and a table of upcoming ball positions is scanned for a sample inside the posts
        // (lateral limit 1248).
        Result isBallHeadingIntoGoal(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 3, 4};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t gpMatch = uint32_t(-32252), gpRandom = uint32_t(-32420);
            const auto leave = [&](uint64_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0x9BDBA8);
            };
            // int(float) with the PS2 conversion, then the original's "abs through blezl/negu"
            const auto absInt = [&](float f) {
                const int32_t i = ps2::truncToInt(f);
                setFloatBits(c, 1, uint32_t(i));
                return negateIfNotPositive(i);
            };

            r.u64(s2, r(a0));
            const uint32_t ball = g.reg(a0);
            r.s32(a0, g.read<uint32_t>(r.u32(gp) + gpMatch));
            const uint32_t match = r.u32(a0);

            // 1. the heading bent by the curl: s1 = heading +/- 0xC000 / curl (16 bit)
            const uint32_t curl = g.read<uint16_t>(match + 106);
            r.u64(v1, curl);
            if (!curl)
                r.u64(s1, g.read<uint16_t>(match + 88));
            else
            {
                const uint32_t direction = g.read<uint8_t>(match + 108), heading = g.read<uint16_t>(match + 88);
                r.u64(v0, direction);
                r.u64(v0, curl);
                r.u64(a0, heading);
                r.u64(v1, 0xC000);
                divideBy(c, 0xC000, int32_t(curl));
                r.u64(v0, c->lo);
                r.s32(v0, direction ? heading + r.u32(v0) : heading - r.u32(v0));
                r.u64(s1, r(v0) & 0xFFFF);
            }

            // 2. 9B30B0(heading, angle of the ball + 0x8000) gives the sample index in s0 (must be < 61)
            r.s32(v0, g.read<uint16_t>(ball + 42) + 32768u);
            r.u64(a0, r(s1));
            r.u64(a1, r(v0) & 0xFFFF);
            PES6_CALL(0x9B30B0, 0x9BD92C);
            r.u64(s0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(s0) < 61 ? 1 : 0);
            if (!r(v0)) return leave(0);
            r.s32(v1, int16_t(g.read<uint16_t>(ball + 20)));

            // 3. the goal-line distance: f23 = -13465.0 (opposite goal x) * ball height factor, BBB990/BBB9C0 = sin/cos
            r.s32(v0, 0xC6526400u);
            r.u64(a0, r(s1));
            setFloatBits(c, 0, r.u32(v0));
            r.s32(a1, 12288);
            setFloatBits(c, 1, r.u32(v1));
            c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v1)));
            c->f[23] = ps2::mul(c->f[0], c->f[1]);
            PES6_CALL(0xBBB990, 0x9BD96C);
            r.s32(v0, r.u32(v0) + 1);
            r.u64(a0, r(s1));
            setFloatBits(c, 0, r.u32(v0));
            r.s32(a1, 12288);
            c->f[22] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            PES6_CALL(0xBBB9C0, 0x9BD984);
            r.s32(v1, r.u32(s0) << 2);
            r.s32(a1, g.read<uint32_t>(r.u32(gp) + gpMatch));
            r.s32(a0, r.u32(v1) + 1152);
            setFloatBits(c, 0, r.u32(a0));
            r.s32(v1, 0x590000);
            setFloatBits(c, 1, r.u32(v0));
            c->f[20] = FPU_CVT_S_W(int32_t(r.u32(a0)));
            r.s32(a0, 64);
            c->f[0] = g.read<float>(r.u32(a1) + 16);
            c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            c->f[0] = ps2::sub(c->f[23], c->f[0]);
            c->f[0] = ps2::mul(c->f[1], c->f[0]);
            c->f[22] = g.fdiv(c->f[0], c->f[22]);
            c->f[21] = g.read<float>(0x5926D8); // random allowance (the distance noise limit)
            PES6_CALL(0x2AE670, 0x9BD9D0);
            setFloatBits(c, 0, r.u32(v0));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            if (r.compare(c->f[21] < c->f[0]))
            {
                // random draw above the allowance: another draw and a correction of the crossing estimate
                r.s32(v0, 0x590000);
                c->f[21] = g.read<float>(0x5926D8);
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x9BDB40);
                setFloatBits(c, 0, r.u32(v0));
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + gpRandom));
                c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                r.s32(v0, 0x40800000u);
                c->f[4] = ps2::sub(c->f[0], c->f[21]);
                setFloatBits(c, 3, r.u32(v0));
                c->f[2] = g.read<float>(r.u32(v1));
                r.s32(v0, 0x42800000u);
                setFloatBits(c, 1, r.u32(v0));
                setFloatBits(c, 0, 0);
                c->f_acc = ps2::add(c->f[0], c->f[1]);
                c->f[0] = ps2::mul(c->f[3], c->f[2]);
                c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[0], c->f[4]));
                c->f[20] = ps2::add(c->f[20], c->f[0]);
                PES6_BACK(0x9BDB80, 0x9BD9F0);
            }

            // 4. the crossing point on the goal line must be inside the mouth: |ball z + offset| < f20
            r.s32(a1, g.read<uint32_t>(r.u32(gp) + gpMatch));
            c->f[0] = g.read<float>(r.u32(a1) + 24);
            c->f[0] = ps2::add(c->f[0], c->f[22]);
            setFloatBits(c, 0, uint32_t(ps2::truncToInt(c->f[0])));
            c->f[0] = FPU_CVT_S_W(int32_t(std::bit_cast<uint32_t>(c->f[0])));
            r.s32(v0, uint32_t(ps2::truncToInt(c->f[0])));
            setFloatBits(c, 0, r.u32(v0));
            r.s32(v0, negateIfNotPositive(int32_t(r.u32(v0))));
            setFloatBits(c, 0, r.u32(v0));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            if (!r.compare(c->f[0] < c->f[20])) return leave(0);

            // 5. a stored threshold (5926FC) against the allowance: at or below it the ball is accepted at once
            r.s32(v0, 0x590000);
            r.u64(v0, g.read<uint8_t>(0x5926FC));
            setFloatBits(c, 0, r.u32(v0));
            c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            if (r.compare(c->f[21] <= c->f[0])) return leave(1);
            r.s32(v0, 0x590000);
            r.u64(a3, g.read<uint8_t>(0x5926EC)); // first sample of the table
            r.u64(at, r.s(a3) < 255 ? 1 : 0);
            if (!r(at)) return leave(1);

            // 6. scan the table of ball positions (step a0 = 5926E0 samples, 4 bytes each)
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(a3) << 2);
            r.u64(a0, g.read<uint8_t>(0x5926E0));
            r.s32(a2, r.u32(a1) + r.u32(v1));
            r.s32(v0, 0x4652E400u);
            r.s32(v1, r.u32(a0) << 2);
            setFloatBits(c, 0, r.u32(v0));
            for (;;)
            {
                const uint32_t lateral = absInt(g.read<float>(r.u32(a2) + 1148)); // the sample's lateral miss
                r.s32(v0, lateral);
                c->f[1] = FPU_CVT_S_W(int32_t(lateral));
                if (r.compare(c->f[1] <= c->f[0]))
                {
                    // still on the pitch side: next sample
                    r.s32(a3, r.u32(a3) + r.u32(a0));
                    r.u64(v0, r.s(a3) < 255 ? 1 : 0);
                    r.s32(a2, r.u32(a2) + r.u32(v1));
                    if (!r(v0)) return leave(1);
                    PES6_BACK(0x9BDB28, 0x9BDAA4);
                    continue;
                }
                // the first sample beyond: its height must clear the bar, its depth decides
                r.s32(v1, r.u32(a3) << 2);
                r.s32(v0, 0xC44C0000u);
                r.s32(v1, r.u32(v1) + r.u32(a1));
                c->f[1] = g.read<float>(r.u32(v1) + 2044);
                setFloatBits(c, 0, r.u32(v0));
                if (r.compare(c->f[1] < c->f[0])) return leave(0);
                c->f[0] = g.read<float>(r.u32(v1) + 2940);
                setFloatBits(c, 0, uint32_t(ps2::truncToInt(c->f[0])));
                r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                r.s32(v0, negateIfNotPositive(int32_t(r.u32(v0))));
                r.u64(at, r.s(v0) < 1249 ? 1 : 0);
                return leave(r(at) ? 1 : 0);
            }
        }

        // ------------------------------------------------------------------------------------------------------
        // AF8500  Pes6Player_UpdateRunningHeading(a0 = player, a1 = wanted heading, a2 = limit, a3 = speed)
        //
        // Player fields: +0x04 info (+0x30 motion id, +0x02 / +0x2D class bytes), +0x26 body facing, +0x28 travel
        // direction, +0x1C speed, +0x5C agility, +0x63 "ball carrier"-style flag, +0x41 turn state.
        //   1. sharp turn motions (421 / 276) with a small limit and a big heading error: a one-off turn of the
        //      facing by 4096 and the motion 276 restarted (209A00), done.
        //   2. otherwise the facing turns toward the wanted heading at a rate (2048, 4096, 8192) chosen from speed,
        //      then the travel direction turns toward it too, and the speed is capped through A13E50 / AFB7C0 with a
        //      limit that falls with the agility byte.
        // The original has many tails that branch back to shared code; each is a checkpoint.
        Result updateRunningHeading(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;
            enum : uint32_t { motionSharpTurn = 421, motionTurnStart = 276 };
            constexpr uint32_t facing = 0x26, direction = 0x28, speed = 0x1C, agility = 0x5C, flag = 0x63, turnState = 0x41;
            constexpr uint32_t speedFlag = 0x5926EC, noiseLimit = 0x5926D8, sameTeamByte = 0x591E19;
            const auto leave = [&]() { return frame.restoreAndReturn(0xAF8864); };
            // 12 * agility, as the shift/add chain leaves it in `dest`
            const auto scaledAgility = [&](int dest, int source) {
                r.s32(dest, r.u32(source) << 1);
                r.s32(dest, r.u32(dest) + r.u32(source));
                r.s32(dest, r.u32(dest) << 2);
            };
            const auto makeFloatOfSpeedFlag = [&]() {
                // v0 = speed flag byte (never negative), f1 = noise limit, f0 = (float)v0
                r.u64(v0, g.read<uint8_t>(speedFlag));
                c->f[1] = g.read<float>(noiseLimit);
                setFloatBits(c, 0, r.u32(v0));
                c->f[0] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            };

            r.s32(v0, motionSharpTurn);
            r.u64(s3, r(a0));
            r.u64(s2, r(a1));
            const uint32_t player = g.reg(a0);
            r.s32(v1, g.read<uint32_t>(player + 4));
            r.u64(v1, g.read<uint16_t>(r.u32(v1) + 0x30));
            r.u64(s1, r(a3));
            const uint32_t motion = r.u32(v1);

            bool dispatchedTurn = false;
            if (motion == motionSharpTurn || motion == motionTurnStart)
            {
                if (motion != motionSharpTurn) r.s32(v0, motionTurnStart);
                r.u64(v0, r(a2) & 0xFFFF);
                r.u64(at, r.s(v0) < 8193 ? 1 : 0);
                if (r(at))
                {
                    r.u64(a0, g.read<uint16_t>(player + direction));
                    r.u64(a1, r(s2));
                    PES6_CALL(0x9B30B0, 0xAF855C);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 32 ? 1 : 0);
                    dispatchedTurn = !r(v0);
                }
            }
            if (dispatchedTurn)
            {
                // a wide heading error: one 4096 step of the facing, to the side given by the class byte +0x2D
                r.s32(a3, g.read<uint32_t>(player + 4));
                r.u64(a0, 1);
                r.u64(v0, g.read<uint16_t>(player + direction));
                r.s32(v1, uint32_t(-1));
                r.u64(a1, g.read<uint16_t>(player + facing));
                r.u64(a2, 4096);
                r.u64(a3, g.read<uint8_t>(r.u32(a3) + 0x2D));
                if (r(a3)) SET_GPR_VEC(c, a0, GPR_VEC(c, v1)); // movn copies all 128 bits
                r.s32(v1, r.u32(a0) << 14);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_CALL(0x9B3220, 0xAF859C);
                g.write<uint16_t>(player + facing, uint16_t(r.u32(v0)));
                r.u64(a1, 276);
                r.s32(a0, g.read<uint32_t>(player + 4));
                r.s32(v0, g.read<uint32_t>(r.u32(a0) + 4));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 2));
                r.s32(v0, r.u32(v0) << 1);
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x209A00, 0xAF85BC);
                r.u64(v1, 3);
                g.write<uint8_t>(player + turnState, 3);
                return leave();
            }

            // facing rate s0: 2048 when flagged or slow (or a small noise-limit case), 4096 normally
            r.u64(v0, g.read<uint8_t>(player + flag));
            bool slowTurn = !!r(v0);
            if (!slowTurn)
            {
                r.s32(v0, g.read<uint32_t>(player + speed));
                r.u64(at, r.s(v0) < 6401 ? 1 : 0);
                slowTurn = !r(at);
            }
            if (slowTurn)
            {
                r.u64(s0, 2048);
                PES6_BACK(0xAF875C, 0xAF8654); // the original jumps back to the shared turn call
            }
            else
            {
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(player));
                r.u64(v0, g.read<uint8_t>(sameTeamByte));
                if (r(v1) == r(v0))
                    r.u64(s0, 4096);
                else
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 0x590000);
                    makeFloatOfSpeedFlag();
                    r.u64(s0, r.compare(c->f[1] <= c->f[0]) ? 2048 : 4096);
                }
            }
            r.u64(a1, g.read<uint16_t>(player + facing));
            r.u64(a0, r(s2));
            r.u64(a2, r(s0));
            PES6_CALL(0x9B3220, 0xAF865C);
            g.write<uint16_t>(player + facing, uint16_t(r.u32(v0)));
            r.u64(v0, g.read<uint8_t>(player + flag));

            // the travel direction follows (not for the flagged state): faster than the facing when the speed is low
            if (!r(v0))
            {
                r.u64(a0, g.read<uint8_t>(player + agility));
                r.s32(v0, 4352);
                r.s32(a1, g.read<uint32_t>(player + speed));
                scaledAgility(v1, a0);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(a1) < r.s(v0) ? 1 : 0);
                if (r(at))
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 0x590000);
                    makeFloatOfSpeedFlag();
                    if (!r.compare(c->f[1] <= c->f[0])) r.u64(s0, 8192);
                }
            }
            r.u64(a1, g.read<uint16_t>(player + direction));
            r.u64(a2, r(s0));
            r.u64(a0, r(s2));
            PES6_CALL(0x9B32D0, 0xAF876C);
            g.write<uint16_t>(player + direction, uint16_t(r.u32(v0)));

            // by motion: the plain run states cap the speed, 24 / 408 / 18 leave at once
            r.u64(v1, 51);
            r.s32(a0, g.read<uint32_t>(player + 4));
            r.u64(a0, g.read<uint16_t>(r.u32(a0) + 0x30));
            const uint32_t now = r.u32(a0);
            enum class Tail { Cap, Leave, Retest } tail = Tail::Retest;
            if (now == 51)
            {
                PES6_BACK(0xAF8784, 0xAF86EC);
                tail = Tail::Cap;
            }
            else
            {
                r.u64(v1, 199);
                if (now == 199)
                {
                    PES6_BACK(0xAF8790, 0xAF86EC);
                    tail = Tail::Cap;
                }
                else
                {
                    for (const uint32_t m : {24u, 408u, 18u})
                    {
                        r.u64(v1, m);
                        if (now == m) { tail = Tail::Leave; break; }
                    }
                    if (tail == Tail::Retest)
                    {
                        r.u64(v0, g.read<uint8_t>(player + flag));
                        PES6_BACK(0xAF87BC, 0xAF8714);
                    }
                }
            }
            if (tail == Tail::Leave) return leave();

            // speed cap: the flagged state uses the 9B30B0 / 9B3070 heading errors, else A13E50 clamps s1 first
            if (tail == Tail::Cap)
            {
                r.u64(a1, g.read<uint8_t>(player + agility));
                r.s32(v0, 5120);
                r.u64(a0, r(s1));
                scaledAgility(v1, a1);
                r.s32(a1, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xA13E50, 0xAF8704);
                r.u64(s1, r(v0));
                r.u64(v0, g.read<uint8_t>(player + flag));
            }
            if (r(v0))
            {
                // flagged: the cap is 6400 - 12 * agility
                r.u64(a1, g.read<uint8_t>(player + agility));
                r.s32(v1, 6400);
                scaledAgility(v0, a1);
                r.s32(v0, r.u32(v1) - r.u32(v0));
                r.u64(at, r.s(v0) < r.s(s1) ? 1 : 0);
                if (r(at)) r.u64(s1, r(v0));
            }
            else
            {
                r.u64(a0, g.read<uint16_t>(player + facing));
                r.u64(a1, r(s2));
                PES6_CALL(0x9B30B0, 0xAF87C8);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 49 ? 1 : 0);
                if (r(at))
                {
                    // small facing error: 6400 - 12 * agility
                    r.u64(a1, g.read<uint8_t>(player + agility));
                    r.s32(v1, 6400);
                    scaledAgility(v0, a1);
                    r.s32(v0, r.u32(v1) - r.u32(v0));
                    r.u64(at, r.s(v0) < r.s(s1) ? 1 : 0);
                    if (!r(at))
                        PES6_BACK(0xAF87FC, 0xAF8744);
                    else
                    {
                        r.u64(s1, r(v0));
                        PES6_BACK(0xAF8804, 0xAF8744);
                    }
                }
                else
                {
                    // big facing error: 4352 - 12 * agility - (9B3070 error / 8)
                    r.u64(a0, g.read<uint16_t>(player + direction));
                    r.u64(a1, r(s2));
                    PES6_CALL(0x9B3070, 0xAF8810);
                    r.u64(a1, g.read<uint8_t>(player + agility));
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.s32(a0, 4352);
                    r.s32(v0, r.u32(v0) >> 3);
                    scaledAgility(v1, a1);
                    r.s32(v1, r.u32(a0) - r.u32(v1));
                    r.s32(v0, r.u32(v1) - r.u32(v0));
                    r.u64(at, r.s(v0) < r.s(s1) ? 1 : 0);
                    if (!r(at))
                        PES6_BACK(0xAF8840, 0xAF8744);
                    else
                    {
                        r.u64(s1, r(v0));
                        PES6_BACK(0xAF8848, 0xAF8744);
                    }
                }
            }
            // hand the capped speed to AFB7C0(player, speed, agility + 32)
            r.s32(a2, r.u32(a1) + 32);
            r.u64(a0, r(s3));
            r.u64(a1, r(s1));
            PES6_CALL(0xAFB7C0, 0xAF874C);
            return leave();
        }

        // ------------------------------------------------------------------------------------------------------
        // AA1E10  Pes6Player_IsArrivingAtGoalCorner(a0 = player) -> v0 = 1 / 0
        //
        // Is this (not the special) player running to the spot near the corner of the goal line he stands on?
        // The spot is (+/-13441 on the side of his x, +/-951 on the side of his z). It needs: the heading error
        // between the player's own heading (9B34C0 / A09690) and the direction to the spot below 97, the facing
        // error below 41, a non-zero speed, and the position predicted `lookahead` frames ahead within 256 units
        // of the spot (squared distance < 0x10001, summed with mult/maddu). The last word is AA2020 != 0.
        Result isArrivingAtGoalCorner(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 2, 2};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t posX = 0xE0, posZ = 0xE8, velX = 0xF0, velZ = 0xF8, facing = 0x26, direction = 0x28, speed = 0x1C;
            const auto leave = [&](uint64_t value) {
                r.u64(v0, value);
                return frame.restoreAndReturn(0xAA200C);
            };

            r.u64(s0, r(a0));
            const uint32_t player = g.reg(a0);
            c->f[14] = g.read<float>(player + posX);
            setFloatBits(c, 0, 0);
            r.s32(v0, r.compare(c->f[14] < c->f[0]) ? uint32_t(-1) : 1u); // side of x
            setFloatBits(c, 0, r.u32(v0));
            c->f[1] = g.read<float>(player + posZ);
            c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v0)));
            r.s32(v0, 0x46520400u);
            setFloatBits(c, 0, r.u32(v0));
            c->f[21] = ps2::mul(c->f[0], c->f[2]); // +/-13441
            setFloatBits(c, 0, 0);
            r.s32(v0, r.compare(c->f[1] < c->f[0]) ? uint32_t(-1) : 1u); // side of z
            setFloatBits(c, 0, r.u32(v0));
            r.s32(v0, 0x446D0000u);
            r.s32(a0, r.u32(v0) | 0xC000u);
            r.s32(v0, 0x590000);
            c->f[1] = FPU_CVT_S_W(int32_t(std::bit_cast<uint32_t>(c->f[0])));
            r.u64(v1, g.read<uint8_t>(0x591E4C)); // the special player's id
            setFloatBits(c, 0, r.u32(a0));
            r.u64(v0, g.read<uint8_t>(player));
            c->f[20] = ps2::mul(c->f[0], c->f[1]); // +/-951
            if (r(v1) == r(v0)) return leave(0);

            // heading of the player against the direction towards the spot
            setFloatBits(c, 12, 0);
            c->f[13] = c->f[12];
            c->f[15] = c->f[12];
            PES6_CALL(0x9B34C0, 0xAA1EBC);
            r.u64(s1, r(v0) & 0xFFFF);
            r.u64(a0, r(s0));
            PES6_CALL(0xA09690, 0xAA1EC8);
            r.u64(a1, r(s1));
            r.u64(a0, r(v0));
            PES6_CALL(0x9B30B0, 0xAA1ED4);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 97 ? 1 : 0);
            if (!r(at)) return leave(0);
            r.u64(a0, g.read<uint16_t>(player + facing));
            r.u64(a1, g.read<uint16_t>(player + direction));
            PES6_CALL(0x9B30B0, 0xAA1EF4);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(at, r.s(v0) < 41 ? 1 : 0);
            if (!r(at)) return leave(0);
            r.s32(v0, g.read<uint32_t>(player + speed));
            if (!r(v0)) return leave(0);

            // predicted offsets from the spot after `lookahead` frames: x + vx * n - f21, z + vz * n - f20
            r.s32(v0, 0x590000);
            r.u64(a1, g.read<uint8_t>(0x5926E0)); // lookahead frames (a byte: never negative)
            c->f[4] = g.read<float>(player + velX);
            setFloatBits(c, 0, r.u32(a1));
            c->f[2] = FPU_CVT_S_W(int32_t(r.u32(a1)));
            c->f[1] = g.read<float>(player + posX);
            setFloatBits(c, 0, 0);
            c->f_acc = ps2::add(c->f[0], c->f[1]);
            c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[4], c->f[2]));
            c->f[0] = ps2::sub(c->f[0], c->f[21]);
            setFloatBits(c, 0, uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
            c->f[3] = g.read<float>(player + velZ);
            setFloatBits(c, 0, r.u32(a1));
            c->f[2] = FPU_CVT_S_W(int32_t(r.u32(a1)));
            c->f[1] = g.read<float>(player + posZ);
            setFloatBits(c, 0, 0);
            c->f_acc = ps2::add(c->f[0], c->f[1]);
            c->f[0] = ps2::add(c->f_acc, ps2::mul(c->f[3], c->f[2]));
            c->f[0] = ps2::sub(c->f[0], c->f[20]);
            setFloatBits(c, 0, uint32_t(ps2::truncToInt(c->f[0])));
            r.s32(v1, std::bit_cast<uint32_t>(c->f[0]));

            // dx^2 + dz^2 as mult / maddu, left in HI/LO, must be below 0x10001
            const int64_t square = int64_t(int32_t(r.u32(a0))) * int64_t(int32_t(r.u32(a0)));
            c->lo = uint64_t(int64_t(int32_t(square)));
            c->hi = uint64_t(int64_t(int32_t(square >> 32)));
            r.s32(v0, uint32_t(square));
            r.s32(at, 0x10000u);
            r.s32(at, r.u32(at) | 1u);
            const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(r.u32(v1)) * uint64_t(r.u32(v1));
            c->lo = Ps2SignExt32ToU64(uint32_t(sum));
            c->hi = Ps2SignExt32ToU64(uint32_t(sum >> 32));
            r.s32(v0, uint32_t(sum));
            r.u64(at, r(v0) < r(at) ? 1 : 0);
            if (!r(at)) return leave(0);
            r.u64(a0, r(s0));
            PES6_CALL(0xAA2020, 0xAA1FEC);
            r.u64(v0, r(v0) != 0 ? 1 : 0);
            return leave(r(v0));
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addM4Rewrites()
    {
        auto m4 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m4", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m4("Pes6Match_IntegrateGoalNetNodes", 0x9A7910, integrateGoalNetNodes, 1u << v0);
        m4("Pes6Player_TestKeeperPositionRange", 0xC20350, testKeeperPositionRange, 1u << v0);
        m4("Pes6Ai_TestSideAttackOpportunity", 0x993A80, testSideAttackOpportunity, 1u << v0);
        m4("Pes6Player_IsBallHeadingIntoGoal", 0x9BD8A0, isBallHeadingIntoGoal, 1u << v0);
        m4("Pes6Player_UpdateRunningHeading", 0xAF8500, updateRunningHeading);
        m4("Pes6Player_IsArrivingAtGoalCorner", 0xAA1E10, isArrivingAtGoalCorner, 1u << v0);
    }
}
