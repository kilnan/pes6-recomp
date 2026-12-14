// Match-flow and ball tests of the match overlay (game.ovl), group "s6". Hex offsets.
// Each rewrite leaves the registers, the stack bytes and the emulated time the original does. Calls go through the
// function table, so the flow-state getter (0x9E1C90) and the other game functions run their own rewrites when present.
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

        // Scalar view of the guest registers. Every write keeps the upper 64 bits, as the MIPS instructions do.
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

        // A frame that saves ra (and optionally s0 at sp) and restores them on return. The caller has already
        // executed the delay slot of every call it makes; enter() must run before the first call.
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

        // A call of a guest function at the address of its jal (ra = site + 8); a stop returns at once.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // Game globals: the 0x59xxxx page that the original reaches with lui 0x59 and a byte offset.
        constexpr uint32_t kGlobalsPage = 0x590000;
        constexpr uint32_t kRestartKindA = 0x5926FD; // 1 for a penalty restart
        constexpr uint32_t kRestartKindB = 0x5926FF; // 4 for a penalty restart
        constexpr uint32_t kBallSampleIdxA = 0x5926E6; // index of the ball sample read first
        constexpr uint32_t kBallSampleIdxB = 0x5926EE; // index of the ball sample read last

        // The match flow: state of one level (the byte table at 0xCBBDE0, see game_h4.cpp).
        constexpr uint32_t kFlowState = 0x9E1C90;
        // The sequence submode: 0 .. 2 (see docs/GAME_INTERNALS.md).
        constexpr uint32_t kSequenceSubmode = 0xBF6280;
        // Squared planar distance from a player to a point (x, z), as the 0x90000 test in the ball code uses it.
        constexpr uint32_t kSquaredDistanceToPoint = 0x9B33A0;

        // The jr ra of each rewritten function (the address the original returns from).
        constexpr uint32_t kPenaltyJr = 0xBDA1D8;
        constexpr uint32_t kSequenceJr = 0xBD98BC;
        constexpr uint32_t kBallJr = 0xB17560;

        // Returns false (v0 = 0) and leaves through the function's epilogue.
        Result returnFalse(Regs &r, const Frame &frame, uint32_t jrPc)
        {
            r.u64(v0, 0);
            return frame.restoreAndReturn(jrPc);
        }

        // 0xBDA160 Pes6MatchFlow_IsPenaltyRestart. Penalty restart: the match is running (level 0 = 4), the level-1
        // flow state is a restart (14), and the two restart-kind bytes say penalty (1 and 4). Returns 1 or 0 in v0.
        Result isPenaltyRestart(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            // Level 0 must be 4 (match running).
            r.u64(a0, 0);
            PES6_CALL(kFlowState, 0xBDA168);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 4);
            if (r(v1) != r(v0)) return returnFalse(r, frame, kPenaltyJr);

            // Level 1 must be 14 (a restart).
            r.s32(a0, 1);
            PES6_CALL(kFlowState, 0xBDA188);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 14);
            if (r(v1) != r(v0)) return returnFalse(r, frame, kPenaltyJr);

            // Restart kind: 0x5926FD == 1 and 0x5926FF == 4.
            r.s32(v1, kGlobalsPage);
            r.s32(v0, 1);
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + (kRestartKindA - kGlobalsPage)));
            if (r(v1) != r(v0)) return returnFalse(r, frame, kPenaltyJr);

            r.s32(v1, kGlobalsPage);
            r.s32(a0, 4);
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + (kRestartKindB - kGlobalsPage)));
            if (r(v1) != r(a0)) return returnFalse(r, frame, kPenaltyJr);

            // v0 is still 1 here.
            return frame.restoreAndReturn(kPenaltyJr);
        }

        // 0xBD9830 Pes6MatchFlow_TestSequenceMode2Flag. Level 0 = 4 (match running), level 1 = 12 (sequence state),
        // level 3 nonzero, sequence submode 2, and bit 0x20 of the halfword at 0xCBCB34 (sequence status).
        Result testSequenceMode2Flag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            // Level 0: the match is running.
            r.u64(a0, 0);
            PES6_CALL(kFlowState, 0xBD9838);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 4);
            if (r(v1) != r(v0)) return returnFalse(r, frame, kSequenceJr);

            // Level 1: sequence state 12.
            r.s32(a0, 1);
            PES6_CALL(kFlowState, 0xBD9858);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 12);
            if (r(v1) != r(v0)) return returnFalse(r, frame, kSequenceJr);

            // Level 3 must be nonzero.
            r.s32(a0, 3);
            PES6_CALL(kFlowState, 0xBD987C);
            r.u64(v0, r(v0) & 0xFF);
            if (!r(v0)) return returnFalse(r, frame, kSequenceJr);

            // Sequence submode must be 2.
            PES6_CALL(kSequenceSubmode, 0xBD988C);
            r.s32(v1, 2);
            if (r(v0) != r(v1)) return returnFalse(r, frame, kSequenceJr);

            // The sequence status halfword at 0xCBCB34: bit 0x20.
            r.s32(v0, 0xCC0000);
            r.u64(v0, g.read<uint16_t>(r.u32(v0) - 13516));
            r.u64(v0, r(v0) & 0x20);
            if (!r(v0)) return returnFalse(r, frame, kSequenceJr);

            r.s32(v0, 1);
            return frame.restoreAndReturn(kSequenceJr);
        }

        // The ball's future height at the sample index stored at idxAddr: returns the sample's float and leaves its
        // address in v0 (ball + 0x7FC + 4 * index), as the original does.
        float ballHeightSample(Regs &r, Guest &g, uint32_t idxAddr)
        {
            r.s32(v0, kGlobalsPage);
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + (idxAddr - kGlobalsPage)));
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            return g.read<float>(r.u32(v0));
        }

        // Second half of 0xB17430: the player's own value at +0x114 (a value under 897 means a close player: not
        // out of reach), then the ball's distance from the player at the two future samples.
        Result ballFarFromPlayer(Guest &g, Regs &r, const Frame &frame)
        {
            auto *c = g.ctx();
            const uint32_t player = r.u32(s0);

            r.s32(v0, g.read<uint32_t>(player + 0x114));
            r.u64(at, r(v0) < 897);
            if (r(at))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(kBallJr);
            }

            // Sample at index B: the ball's x and z (+0x47C, +0xB7C) truncated to integers, distance from the player.
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - 32252);
            r.s32(v0, kGlobalsPage);
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + (kBallSampleIdxB - kGlobalsPage)));
            r.s32(v1, ball);
            r.s32(v0, r.u32(v0) << 2);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(g.read<float>(r.u32(v0) + 0x47C)));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(g.read<float>(r.u32(v0) + 0xB7C)));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(a0, r(s0));
            PES6_CALL(kSquaredDistanceToPoint, 0xB174E8);
            r.u64(v1, uint32_t(r(v0))); // low word, zero-extended
            r.s32(v0, 0x90000);
            r.u64(v0, r(v1) < r(v0));
            if (r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(kBallJr);
            }

            // Sample at index A, same test.
            r.s32(v0, kGlobalsPage);
            r.u64(v1, g.read<uint8_t>(r.u32(v0) + (kBallSampleIdxA - kGlobalsPage)));
            r.s32(v0, g.read<uint32_t>(r.u32(gp) - 32252));
            r.s32(v1, r.u32(v1) << 2);
            r.s32(v0, r.u32(v1) + r.u32(v0));
            c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(g.read<float>(r.u32(v0) + 0x47C)));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(g.read<float>(r.u32(v0) + 0xB7C)));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            r.u64(a0, r(s0));
            PES6_CALL(kSquaredDistanceToPoint, 0xB17534);
            r.u64(v1, uint32_t(r(v0)));
            r.s32(v0, 0x90000);
            r.u64(v0, r(v1) < r(v0));
            if (r(v0))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(kBallJr);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(kBallJr);
        }

        // 0xB17430 Pes6Player_IsBallOutOfReach (player a0). Rejects a ball that stays high (Y < -768) at the current
        // and both future samples, or, if the player is not close (+0x114 >= 897), a ball that is at least 768 away
        // from him at both future samples. Returns 1 (out of reach) or 0 in v0.
        Result isBallOutOfReach(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            // The height limit -768.0f (its bit pattern is the upper half of the lui below) in f1.
            r.s32(v0, 0xC4400000u);
            c->f[1] = std::bit_cast<float>(r.u32(v0));
            r.u64(s0, r(a0));

            // Current ball height.
            r.s32(a0, g.read<uint32_t>(r.u32(gp) - 32252));
            c->f[0] = g.read<float>(r.u32(a0) + 0x7FC);
            const bool highNow = r.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
            r.s32(v1, r.u32(a0) + 0x7FC); // written in the branch delay slot, before the test
            if (highNow)
            {
                // Sample A and sample B.
                c->f[0] = ballHeightSample(r, g, kBallSampleIdxA);
                const bool highA = r.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                if (highA)
                {
                    c->f[0] = ballHeightSample(r, g, kBallSampleIdxB);
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    {
                        r.s32(v0, 1);
                        return frame.restoreAndReturn(kBallJr);
                    }
                }
            }
            return ballFarFromPlayer(g, r, frame);
        }
    }

    void addS6Rewrites()
    {
        auto reg = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s6", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        reg("Pes6MatchFlow_IsPenaltyRestart", 0xBDA160, isPenaltyRestart, 1u << v0);
        // excluded 14/12: the match diverges with it (REWRITE.md §47)
        // reg("Pes6MatchFlow_TestSequenceMode2Flag", 0xBD9830, testSequenceMode2Flag, 1u << v0);
        // excluded 14/12: the match diverges with it (REWRITE.md §47)
        // reg("Pes6Player_IsBallOutOfReach", 0xB17430, isBallOutOfReach, 1u << v0);
    }
}
