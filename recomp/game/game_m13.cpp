// Match overlay, batch m13: support-target resolution, movement-target commit, midpoint side test and the
// "running alignment" test. Hex offsets. Registers the original leaves (temporaries, HI/LO, FPU) are reproduced.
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

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // Frame: ra at raOffset, `saved` registers s0.. right below it (16 bytes each), f20.. at sp.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

#define M13_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define M13_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // HI/LO arithmetic exactly as the R5900 leaves it (dest 0 = the two-operand form).
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, uint64_t(int64_t(GPR_S32(c, lhs)) * GPR_S32(c, rhs)));
        }

        void multiplyAddUnsigned(R5900Context *c, int dest, int lhs, int rhs)
        {
            const uint64_t result = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(GPR_U32(c, lhs)) * uint64_t(GPR_U32(c, rhs));
            c->lo = Ps2SignExt32ToU64(uint32_t(result));
            c->hi = Ps2SignExt32ToU64(uint32_t(result >> 32));
            if (dest) SET_GPR_S32(c, dest, int32_t(result));
        }

        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = uint64_t(int64_t(value));
                return;
            }
            if (divisor == -1 && value == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
                return;
            }
            c->lo = uint64_t(int64_t(value / divisor));
            c->hi = uint64_t(int64_t(value % divisor));
        }

        // FPU register <-> memory / integer helpers (raw bits, as lwc1/swc1/mtc1/mfc1 do).
        float asFloat(uint32_t bits) { return std::bit_cast<float>(bits); }
        uint32_t asBits(float f) { return std::bit_cast<uint32_t>(f); }
        void loadF(Guest &g, int f, uint32_t addr) { g.ctx()->f[f] = asFloat(g.read<uint32_t>(addr)); }
        void storeF(Guest &g, int f, uint32_t addr) { g.write<uint32_t>(addr, asBits(g.ctx()->f[f])); }
        // trunc.w.s dst, src
        void truncF(R5900Context *c, int dst, int src) { c->f[dst] = asFloat(uint32_t(FPU_CVT_W_S(c->f[src]))); }
        // cvt.s.w f, f
        void cvtSW(R5900Context *c, int f) { c->f[f] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[f])); }

        // The match state block the global pointer addresses (gp - 0x7DFC holds a pointer to it).
        constexpr uint32_t kMatchPtrGpOffset = 0u - 0x7DFC;
        constexpr uint32_t kTargetX = 0x1454, kTargetY = 0x1458, kTargetZ = 0x145C; // the shared run target
        constexpr uint32_t kTargetMode = 0x68;                                       // byte next to the match clock
        // team slot table (stride 0x240 per side) in the overlay data
        constexpr uint32_t kTeamSlotTable = 0x58E5B0;
        // opposing-side lookup: byte table indexed by (side ^ 1) * 2
        constexpr uint32_t kOpposingSideTable = 0x591E53;

        // 9DC9B0. Resolve where a player must run to support a set piece: the descriptor at `request` points at a
        // side, the target that side wants is looked up (0xFF = none), the nearer of the two candidate targets
        // (the current shared one and the side's one) is kept as the shared target, and the result record
        // (x, y, z, heading, mode, squared lateral miss) is written for the caller. Returns nothing.
        Result resolveSupportTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 96, 5, 2};
            if (!frame.enter()) return Result::Declined;
            const auto matchPtr = [&] { return g.read<uint32_t>(r.u32(gp) + kMatchPtrGpOffset); };

            r.u64(s3, r(a0)); // player
            r.u64(s2, r(a1)); // request / current side descriptor
            r.u64(s1, r(a2)); // result record
            r.u64(a0, r(s2));
            r.u64(a1, r(s3));
            M13_CALL(0xA14EC0, 0x9DC9E4); // is the descriptor valid for the player?

            if (r(v0) == 0)
            {
                // Not valid: give it a turn (release) before looking for the target.
                r.s32(a2, g.read<uint32_t>(r.u32(s2) + 0x58));
                r.u64(a0, r(s2));
                r.u64(a1, r(s3));
                r.u64(a3, 0);
                r.s32(t0, 768);
                r.s32(t1, -704);
                M13_CALL(0xAA9F90, 0x9DCBE8);
                r.u64(v1, g.read<uint8_t>(r.u32(s2) + 22));
                r.s32(v0, 7);
                if (r(v1) != r(v0))
                {
                    M13_BACK(0x9DCBF8, 0x9DC9F4);
                }
                else
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s3));
                    M13_CALL(0xA15540, 0x9DCC04);
                    r.u64(a0, g.read<uint8_t>(r.u32(s3) + 19));
                    M13_BACK(0x9DCC0C, 0x9DC9F8);
                }
            }

            // Which target does the opposite side have? Same as the descriptor's, or none: keep the shared one.
            r.u64(a0, g.read<uint8_t>(r.u32(s3) + 19));
            r.s32(v1, 0x590000);
            r.s32(a1, matchPtr());
            r.s32(v1, r.u32(v1) + 7763);
            r.u64(v0, g.read<uint8_t>(r.u32(s2)));
            r.u64(a0, r(a0) ^ 1);
            r.s32(a0, r.u32(a0) << 1);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(v1)));
            r.u64(s0, g.read<uint8_t>(r.u32(a1) + kTargetMode));

            if (r(v0) != r(v1))
            {
                r.s32(v0, 255);
                if (r(v1) != r(v0))
                {
                    // A real target: pick the side record (index = target % 23) and compare distances.
                    loadF(g, 20, r.u32(a1) + kTargetZ);
                    loadF(g, 21, r.u32(a1) + kTargetX);
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v0, r.u32(v0) + kTeamSlotTable - 0x590000);
                    r.s32(v1, r.u32(v1) << 6);
                    r.u64(a1, r(s3));
                    r.s32(s2, r.u32(v0) + r.u32(v1)); // the side record
                    r.u64(a0, r(s2));
                    M13_CALL(0xA14EC0, 0x9DCA6C);
                    if (r(v0) == 0)
                    {
                        r.s32(a2, g.read<uint32_t>(r.u32(s2) + 0x58));
                        r.u64(a0, r(s2));
                        r.u64(a1, r(s3));
                        r.u64(a3, 0);
                        r.s32(t0, 768);
                        r.s32(t1, -704);
                        M13_CALL(0xAA9F90, 0x9DCA90);
                        r.u64(v1, g.read<uint8_t>(r.u32(s2) + 22));
                        r.s32(v0, 7);
                        if (r(v1) == r(v0))
                        {
                            r.u64(a0, r(s2));
                            r.u64(a1, r(s3));
                            M13_CALL(0xA15540, 0x9DCAAC);
                        }
                    }
                    // Distance (player to the side's target) against distance (player to the shared target).
                    truncF(c, 0, 21);
                    r.s32(s4, matchPtr());
                    r.s32(a1, asBits(c->f[0]));
                    truncF(c, 0, 20);
                    r.s32(a2, asBits(c->f[0]));
                    r.u64(a0, r(s4));
                    M13_CALL(0x9B3350, 0x9DCAC8);
                    loadF(g, 1, r.u32(s4) + kTargetX);
                    r.u64(s2, r(v0));
                    loadF(g, 0, r.u32(s4) + kTargetZ);
                    truncF(c, 1, 1);
                    truncF(c, 0, 0);
                    r.s32(a1, asBits(c->f[1]));
                    r.s32(a2, asBits(c->f[0]));
                    r.u64(a0, r(s4));
                    M13_CALL(0x9B3350, 0x9DCAEC);
                    r.u64(at, r(s2) < r(v0));
                    if (r(at))
                    {
                        // The side's target is nearer: it becomes the shared target.
                        r.s32(v0, matchPtr());
                        storeF(g, 21, r.u32(v0) + kTargetX);
                        r.s32(v0, matchPtr());
                        storeF(g, 20, r.u32(v0) + kTargetZ);
                        r.s32(v0, matchPtr());
                        r.u64(s0, g.read<uint8_t>(r.u32(v0) + kTargetMode));
                    }
                }
            }

            // Result record: shared target (x, y, z), mode, heading, and the squared miss from the player's line.
            r.s32(v0, matchPtr());
            loadF(g, 0, r.u32(v0) + kTargetX);
            storeF(g, 0, r.u32(s1) + 0);
            r.s32(v0, matchPtr());
            loadF(g, 0, r.u32(v0) + kTargetY);
            storeF(g, 0, r.u32(s1) + 4);
            r.s32(v0, matchPtr());
            loadF(g, 0, r.u32(v0) + kTargetZ);
            storeF(g, 0, r.u32(s1) + 8);
            g.write<uint32_t>(r.u32(s1) + 16, r.u32(s0));
            loadF(g, 1, r.u32(s1) + 0);
            loadF(g, 0, r.u32(s1) + 8);
            truncF(c, 1, 1);
            truncF(c, 0, 0);
            r.s32(a1, asBits(c->f[1]));
            r.s32(a2, asBits(c->f[0]));
            r.u64(a0, r(s3));
            M13_CALL(0x9B33A0, 0x9DCB58); // heading from the player to (x, z)
            g.write<uint32_t>(r.u32(s1) + 12, r.u32(v0));

            // Side-dependent reference line: -13465.0 * facing, against x; the lateral miss against z.
            r.s32(v1, 0xC6520000u);
            r.s32(a0, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(s3) + 20)))));
            r.u64(v1, r(v1) | 0x6400);
            c->f[3] = asFloat(r.u32(v1));
            loadF(g, 2, r.u32(s1) + 0);
            loadF(g, 1, r.u32(s1) + 8);
            c->f[0] = asFloat(0);
            c->f[4] = asFloat(r.u32(a0));
            cvtSW(c, 4);
            c->f[3] = FPU_MUL_S(c->f[3], c->f[4]);
            c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
            c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
            truncF(c, 1, 2);
            truncF(c, 0, 0);
            r.s32(v1, asBits(c->f[1]));
            r.s32(a1, asBits(c->f[0]));
            multiply(c, v1, v1, v1);
            r.s32(a0, 0x590000);
            multiplyAddUnsigned(c, a1, a1, a1);
            r.s32(v1, 0x590000);
            g.write<uint32_t>(r.u32(s1) + 20, r.u32(a1));
            // Publish the shared target for the other modules (0x592274 / 0x592278).
            r.s32(a1, matchPtr());
            loadF(g, 0, r.u32(a1) + kTargetX);
            storeF(g, 0, r.u32(a0) + 8820);
            loadF(g, 0, r.u32(a1) + kTargetZ);
            storeF(g, 0, r.u32(v1) + 8824);
            return frame.restoreAndReturn(0x9DCC34);
        }

        // 9DC6D0. Decide whether a player (obj) takes the movement target `candidate` (s3) over the one he has
        // (`current`, s4): checks the lateral side threshold, the minimum separation, a running-distance estimate
        // and the heading. Returns 1 when the target is accepted (and clears the pending flag at +74), 0 otherwise.
        Result tryCommitMovementTarget(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            const auto matchPtr = [&] { return g.read<uint32_t>(r.u32(gp) + kMatchPtrGpOffset); };
            const auto leave = [&] { return frame.restoreAndReturn(0x9DC99C); };

            // too close to the own goal line (x * facing < -13465.0): refuse
            r.s32(v0, 0xC6520000u);
            r.u64(v0, r(v0) | 0x6400);
            c->f[0] = asFloat(r.u32(v0));
            r.u64(s4, r(a2));
            r.u64(s3, r(a3));
            r.u64(s1, r(a0));
            r.s32(v1, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.u32(a0) + 20)))));
            loadF(g, 1, r.u32(a3));
            c->f[2] = asFloat(r.u32(v1));
            cvtSW(c, 2);
            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
            const bool behindLine = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
            r.u64(s0, r(a1));
            if (behindLine)
            {
                r.u64(v0, 0);
                return leave();
            }

            // separation margin: depends on whether the player is in action state 13
            r.u64(v1, g.read<uint8_t>(r.u32(s1) + 74));
            r.s32(v0, 13);
            r.s32(v0, 0x590000);
            r.u64(s2, g.read<uint8_t>(r.u32(v1) == 13 ? 0x5926FC : 0x5926DC));

            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 12));
            r.s32(v0, g.read<uint32_t>(r.u32(s3) + 12));
            r.u64(v0, r.s(v1) < r.s(v0));
            if (r(v0))
            {
                // the candidate is later in the sequence: adopt the current record's position first
                loadF(g, 0, r.u32(s4));
                r.s32(v0, matchPtr());
                storeF(g, 0, r.u32(v0) + kTargetX);
                loadF(g, 0, r.u32(s4) + 8);
                r.s32(v0, matchPtr());
                storeF(g, 0, r.u32(v0) + kTargetZ);
                M13_BACK(0x9DC8F8, 0x9DC760);
            }

            r.u64(a0, r(s1));
            r.u64(a1, r(s0));
            M13_CALL(0x9B9AE0, 0x9DC764);
            r.u64(a0, r(v0) & 0xFFFF);
            r.s32(v1, g.read<uint32_t>(r.u32(s4) + 16));
            r.s32(v0, g.read<uint32_t>(r.u32(s3) + 16));
            r.s32(v0, r.u32(v0) + r.u32(s2));
            r.u64(at, r.s(v0) < r.s(v1));
            if (!r(at))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.u64(v0, r(a0) & 0xFFFF);
            r.u64(at, r.s(v0) < 48);
            if (!r(at))
            {
                r.u64(v0, 0);
                return leave();
            }

            // Take the candidate as the shared target and clear the pending flag.
            loadF(g, 0, r.u32(s3));
            r.s32(a0, matchPtr());
            r.s32(a2, 0x590000);
            r.s32(v0, 0xB60B0000u);
            r.s32(a2, r.u32(a2) + 10624);
            r.s32(v1, uint32_t(-688));
            r.u64(v0, r(v0) | 0x60B7);
            storeF(g, 0, r.u32(a0) + kTargetX);
            loadF(g, 0, r.u32(s3) + 8);
            r.s32(a0, matchPtr());
            storeF(g, 0, r.u32(a0) + kTargetZ);
            g.write<uint8_t>(r.u32(s1) + 74, 0);

            // Table row of the player's (type, number) pair, byte at +140 / 4 (+148), scaled and divided by a
            // multiply-high reciprocal (0xB60B60B7 ~ 1/181).
            const uint32_t number = g.read<uint8_t>(r.u32(s1) + 18);
            const uint32_t group = g.read<uint8_t>(r.u32(s1) + 17);
            r.u64(a3, number);
            r.u64(a1, group);
            r.s32(a3, number * 105);
            r.s32(a1, group * 105);
            r.s32(a0, (group * 105) * 8);
            r.s32(a1, r.u32(a2) + ((number * 105) << 8));
            r.s32(a0, r.u32(a0) + r.u32(a1));
            r.u64(a0, g.read<uint8_t>(r.u32(a0) + 140));
            r.u64(a0, r(a0) >> 2);
            r.s32(a0, r.u32(a0) + 148);
            multiply(c, a1, a0, v1);
            multiply(c, 0, v0, a1);
            r.s32(a0, r.u32(a1) >> 31);
            r.u64(v1, c->hi);
            r.s32(v0, matchPtr());
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 7));
            r.s32(v1, r.u32(v1) + r.u32(a0));
            c->f[1] = asFloat(r.u32(v1));
            loadF(g, 0, r.u32(v0) + kTargetY);
            cvtSW(c, 1);
            const bool farEnough = r.compare(FPU_C_OLT_S(c->f[0], c->f[1]));

            bool accept = false;  // 9DC8D8: return 1
            bool commit = false;  // 9DC958: let the tracker take the target
            if (farEnough)
            {
                // measure the distance to the candidate; close enough loops back to the checks
                loadF(g, 1, r.u32(s3));
                loadF(g, 0, r.u32(s3) + 8);
                truncF(c, 1, 1);
                truncF(c, 0, 0);
                r.s32(a1, asBits(c->f[1]));
                r.s32(a2, asBits(c->f[0]));
                r.u64(a0, r(s1));
                M13_CALL(0x9B33A0, 0x9DC914);
                r.s32(v1, 9u << 16);
                r.u64(v0, r(v0) < r(v1));
                if (r(v0))
                {
                    M13_BACK(0x9DC924, 0x9DC84C);
                }
                else
                {
                    g.write<uint8_t>(r.u32(s1) + 74, 0);
                    r.s32(v0, 1);
                    return leave();
                }
            }

            // 9DC84C: pick the acceptance radius by action class
            r.s32(v0, 0x590000);
            r.s32(v1, 157);
            r.u64(v0, g.read<uint8_t>(0x5926DE));
            g.write<uint8_t>(r.u32(s1) + 98, uint8_t(r.u32(v0)));
            r.u64(v0, g.read<uint8_t>(r.u32(s1) + 22));
            if (r(v0) != r(v1))
            {
                r.s32(s4, 3072);
                r.u64(s2, 32);
            }
            else
            {
                r.s32(s4, 2048);
                r.u64(s2, 48);
            }
            loadF(g, 1, r.u32(s3));
            loadF(g, 0, r.u32(s3) + 8);
            truncF(c, 1, 1);
            truncF(c, 0, 0);
            r.s32(a1, asBits(c->f[1]));
            r.s32(a2, asBits(c->f[0]));
            r.u64(a0, r(s1));
            M13_CALL(0x9B33A0, 0x9DC890);
            multiply(c, v1, s4, s4);
            r.u64(v0, r(v0) < r(v1));
            if (r(v0))
            {
                // further than the radius: the pending timer decides
                r.u64(a0, r(s1));
                M13_CALL(0xA9B980, 0x9DC938);
                r.s32(v1, 36u << 16);
                r.u64(v0, r.s(v0) < r.s(v1));
                if (r(v0))
                {
                    M13_BACK(0x9DC948, 0x9DC8D8);
                    accept = true;
                }
                else
                {
                    r.u64(v0, g.read<uint16_t>(r.u32(s1) + 48));
                    M13_BACK(0x9DC950, 0x9DC8AC);
                }
            }
            else
            {
                r.u64(v0, g.read<uint16_t>(r.u32(s1) + 48));
            }
            if (!accept)
            {
                // 9DC8AC: a pending timer forces the commit; otherwise compare the heading difference
                if (r(v0) != 0)
                {
                    commit = true;
                }
                else
                {
                    r.s32(v0, matchPtr());
                    r.u64(a0, g.read<uint16_t>(r.u32(v0) + 88));
                    r.u64(a1, g.read<uint16_t>(r.u32(s0) + 42));
                    M13_CALL(0x9B30B0, 0x9DC8BC);
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(v0, r(s2) & 0xFFFF);
                    r.u64(at, r.s(v0) < r.s(v1));
                    if (!r(at))
                        commit = true;
                }
            }
            if (commit)
            {
                r.u64(a1, r(s0));
                r.u64(a0, r(s1));
                M13_CALL(0x9D9C50, 0x9DC95C);
                r.s32(v1, 0x590000);
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(0x5926DC));
                g.write<uint8_t>(r.u32(s1) + 70, uint8_t(r.u32(v1)));
                r.u64(v0, g.read<uint8_t>(0x5926DC));
                g.write<uint8_t>(r.u32(s1) + 98, uint8_t(r.u32(v0)));
                M13_BACK(0x9DC978, 0x9DC8D8);
            }
            r.s32(v0, 1);
            return leave();
        }

        // 98F530 Pes6Ai_IsPlayMidpointInAttackingHalf. The mean of two play coordinates (the pair from 98EAD0,
        // z-ordered, and a reference from the match state or the table builder) lies in the attacking half for
        // the side the player belongs to: side 0 wants it > 0, side 1 wants it < 0, anything else never.
        Result isPlayMidpointInAttackingHalf(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = r.u32(spr);
            const auto leave = [&] { return frame.restoreAndReturn(0x98F614); };

            r.s32(a1, sp + 44);
            r.s32(a2, sp + 40);
            r.u64(s0, r(a0));
            M13_CALL(0x98EAD0, 0x98F544);
            M13_CALL(0xB79380, 0x98F54C);
            if (r(v0) != 0)
            {
                // a reference position must be built first
                r.s32(v0, 0x590000);
                r.s32(a0, sp + 36);
                r.u64(a2, g.read<uint8_t>(0x591E4D));
                r.s32(a1, sp + 32);
                M13_CALL(0xB798F0, 0x98F5C4);
                r.u64(v1, g.read<uint8_t>(r.u32(s0) + 19));
                M13_BACK(0x98F5CC, 0x98F56C);
            }
            else
            {
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + kMatchPtrGpOffset));
                loadF(g, 0, r.u32(v0) + 16);
                storeF(g, 0, sp + 36);
                r.u64(v1, g.read<uint8_t>(r.u32(s0) + 19));
            }

            // the side of the player decides the sign test on (a + b) / 2
            const auto midpoint = [&] {
                r.s32(v0, 0x40000000);
                loadF(g, 2, sp + 36);
                c->f[1] = asFloat(r.u32(v0));
                c->f[0] = asFloat(0);
                c->f[2] = FPU_ADD_S(c->f[3], c->f[2]);
                c->f[1] = FPU_DIV_S(c->f[2], c->f[1]);
            };
            if (r(v1) == 0)
            {
                loadF(g, 3, sp + 44);
                midpoint();
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    M13_BACK(0x98F5F8, 0x98F5B0);
                    r.s32(v0, 1);
                    return leave();
                }
                r.s32(v0, 1);
                M13_BACK(0x98F600, 0x98F578);
                r.u64(v0, 0);
                return leave();
            }
            r.s32(v0, 1);
            if (r(v1) != r(v0))
            {
                r.u64(v0, 0);
                return leave();
            }
            loadF(g, 3, sp + 44);
            midpoint();
            if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.s32(v0, 1);
            return leave();
        }

        // AEFFC0 Pes6Player_TestCloseRunningAlignment. A teammate record (s0: +1 side index, +2 heading,
        // +4 distance) against the player: same team slot table as above (index = side % 23), the slot's
        // timer and spacing must be in range, the player's heading toward the slot target within 52 and the
        // record's within 66, then the heading to the player's own goal point within 16 and the record's
        // not within 41 (xor 1 turns the final "< 41" into "aligned").
        Result testCloseRunningAlignment(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            const auto leave = [&] { return frame.restoreAndReturn(0xAF0118); };

            r.s32(v0, 255);
            r.u64(s1, r(a0));
            r.u64(v1, g.read<uint8_t>(r.u32(a1) + 1));
            r.u64(s0, r(a1));
            if (r(v1) == r(v0))
            {
                r.s32(a0, 1);
            }
            else
            {
                r.s32(v0, 23);
                divide(c, int32_t(r.u32(v1)), 23);
                r.u64(a0, c->hi);
            }
            r.s32(v1, r.u32(a0) << 3);
            r.s32(v0, 0x590000);
            r.s32(a0, r.u32(v1) + r.u32(a0));
            r.s32(v0, r.u32(v0) + kTeamSlotTable - 0x590000);
            r.s32(v1, g.read<uint32_t>(r.u32(s1) + 28));
            r.s32(a0, r.u32(a0) << 6);
            r.s32(a0, r.u32(v0) + r.u32(a0)); // the slot record
            r.u64(v0, r.s(v1) < 2048);
            if (r(v0))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.s32(v0, g.read<uint32_t>(r.u32(a0) + 28));
            r.s32(v0, r.u32(v0) - r.u32(v1));
            r.u64(at, r.s(v0) < 1153);
            if (!r(at))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.u64(v0, g.read<uint32_t>(r.u32(a0) + 272));
            r.s32(at, 4u << 16);
            r.u64(at, r(at) | 1);
            r.u64(at, r(v0) < r(at));
            if (!r(at))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.s32(v0, g.read<uint32_t>(r.u32(s0) + 4));
            r.s32(at, 1u << 16);
            r.u64(at, r(at) | 0x7C41);
            r.u64(at, r(v0) < r(at));
            if (!r(at))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.u64(a1, g.read<uint16_t>(r.u32(a0) + 38));
            r.u64(a0, g.read<uint16_t>(r.u32(s1) + 38));
            M13_CALL(0x9B30B0, 0xAF0070); // angular difference
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 52);
            if (!r(v0))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.u64(a0, g.read<uint16_t>(r.u32(s1) + 38));
            r.u64(a1, g.read<uint16_t>(r.u32(s0) + 2));
            M13_CALL(0x9B30B0, 0xAF0090);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 66);
            if (!r(v0))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint32_t>(r.u32(gp) + kMatchPtrGpOffset));
            r.u64(v0, g.read<uint8_t>(0x5926E4));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            loadF(g, 12, r.u32(v0) + 1148);
            loadF(g, 13, r.u32(v0) + 2940);
            r.u64(a0, r(s1));
            M13_CALL(0x9B3480, 0xAF00CC); // heading from the player to the goal point (f12, f13)
            r.u64(a0, g.read<uint16_t>(r.u32(s1) + 40));
            r.u64(a1, r(v0));
            M13_CALL(0x9B30B0, 0xAF00D8);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 16);
            if (!r(v0))
            {
                r.u64(v0, 0);
                return leave();
            }
            r.u64(a0, g.read<uint16_t>(r.u32(s1) + 38));
            r.u64(a1, g.read<uint16_t>(r.u32(s0) + 2));
            M13_CALL(0x9B30B0, 0xAF00F8);
            r.u64(v0, r(v0) & 0xFFFF);
            r.u64(v0, r.s(v0) < 41);
            r.u64(v0, r(v0) ^ 1);
            return leave();
        }

#undef M13_CALL
#undef M13_BACK
    }

    void addM13Rewrites()
    {
        auto m13 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m13", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m13("Pes6Player_ResolveSupportTarget", 0x9DC9B0, resolveSupportTarget);
        m13("Pes6Player_TryCommitMovementTarget", 0x9DC6D0, tryCommitMovementTarget, 1u << v0);
        m13("Pes6Ai_IsPlayMidpointInAttackingHalf", 0x98F530, isPlayMidpointInAttackingHalf, 1u << v0);
        m13("Pes6Player_TestCloseRunningAlignment", 0xAEFFC0, testCloseRunningAlignment, 1u << v0);
    }
}
