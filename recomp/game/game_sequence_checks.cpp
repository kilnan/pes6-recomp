// Match sequence predicates, including the checkpoints on the shared false paths.
#include "ps2_runtime_macros.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        constexpr int v0 = 2, v1 = 3, a0 = 4, sp = 29, ra = 31;
        constexpr uint32_t kFlowState = 0x9E1C90, kSequenceKind = 0xBF6280;

        struct SequenceCheck
        {
            Guest &g;
            R5900Context *c;
            uint32_t frame;

            bool enter() const
            {
                if ((frame & 15) || !Guest::isPlainRam(frame, 16)) return false;
                SET_GPR_S32(c, sp, int32_t(frame));
                g.write64(frame, g.reg64(ra));
                return true;
            }

            bool call(uint32_t target, uint32_t site) const
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }

            bool backward(uint32_t site, uint32_t resumePc) const
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.backEdge(resumePc);
            }

            bool restartFlow() const
            {
                const auto flow = uint8_t(g.reg(v0));
                SET_GPR_U64(c, v1, flow);
                SET_GPR_S32(c, v0, 12);
                return flow == 12;
            }

            Result finish(bool result, uint32_t jrPc) const
            {
                SET_GPR_U64(c, v0, result);
                SET_GPR_U64(c, ra, g.read<uint64_t>(frame));
                SET_GPR_S32(c, sp, int32_t(frame + 16));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            Result fail(uint32_t branch, uint32_t falsePc, uint32_t jrPc) const
            {
                if (backward(branch, falsePc)) return Result::Resumed;
                return finish(false, jrPc);
            }
        };

        // The two probes differ by the expected sequence kind and third state.
        // Each has the same layout for its three dispatches and rejection block.
        template<uint32_t entry, int kind, int phase>
        // Check flow 12, the sequence kind and the third state.
        Result probeSequence(Guest &g)
        {
            SequenceCheck check{g, g.ctx(), g.sp() - 16};
            if (!check.enter()) return Result::Declined;
            auto *c = check.c;
            constexpr auto falsePc = entry + 0x20, jrPc = entry + 0x5C;
            SET_GPR_S32(c, a0, 1);
            if (!check.call(kFlowState, entry + 0x08)) return Result::Resumed;
            if (!check.restartFlow()) return check.finish(false, jrPc);

            if (!check.call(kSequenceKind, entry + 0x28)) return Result::Resumed;
            SET_GPR_S32(c, v1, kind);
            if (g.reg64(v0) != kind) return check.fail(entry + 0x34, falsePc, jrPc);

            SET_GPR_S32(c, a0, 3);
            if (!check.call(kFlowState, entry + 0x3C)) return Result::Resumed;
            const auto state = uint8_t(g.reg(v0));
            SET_GPR_U64(c, v1, state);
            SET_GPR_S32(c, v0, phase);
            if (state != phase) return check.fail(entry + 0x4C, falsePc, jrPc);
            return check.finish(true, jrPc);
        }

        // Check the restart substate, sequence kind and readiness bit.
        Result setPieceReady(Guest &g)
        {
            SequenceCheck check{g, g.ctx(), g.sp() - 16};
            if (!check.enter()) return Result::Declined;
            auto *c = check.c;
            constexpr auto falsePc = 0xBD9710, jrPc = 0xBD975C;
            SET_GPR_S32(c, a0, 1);
            if (!check.call(kFlowState, 0xBD96F8)) return Result::Resumed;
            if (!check.restartFlow()) return check.finish(false, jrPc);

            SET_GPR_S32(c, a0, 3);
            if (!check.call(kFlowState, 0xBD9718)) return Result::Resumed;
            const auto substate = uint8_t(g.reg(v0));
            SET_GPR_U64(c, v0, substate);
            if (!substate) return check.fail(0xBD9724, falsePc, jrPc);

            if (!check.call(kSequenceKind, 0xBD972C)) return Result::Resumed;
            SET_GPR_S32(c, v1, 2);
            if (g.reg64(v0) != 2) return check.fail(0xBD9738, falsePc, jrPc);
            const auto ready = g.read<uint16_t>(0xCBCB34) & 0x10;
            SET_GPR_U64(c, v0, ready);
            if (!ready) return check.fail(0xBD974C, falsePc, jrPc);
            return check.finish(true, jrPc);
        }

        // Sequence kind 2 with byte 8 in the companion status field.
        Result sequenceFlag(Guest &g)
        {
            SequenceCheck check{g, g.ctx(), g.sp() - 16};
            if (!check.enter()) return Result::Declined;
            auto *c = check.c;
            constexpr auto falsePc = 0xBD97F0, jrPc = 0xBD9828;
            SET_GPR_S32(c, a0, 1);
            if (!check.call(kFlowState, 0xBD97D8)) return Result::Resumed;
            if (!check.restartFlow()) return check.finish(false, jrPc);

            if (!check.call(kSequenceKind, 0xBD97F8)) return Result::Resumed;
            SET_GPR_S32(c, v1, 2);
            if (g.reg64(v0) != 2) return check.fail(0xBD9804, falsePc, jrPc);
            const auto flag = g.read<uint8_t>(0xCBCB36);
            SET_GPR_U64(c, v0, flag);
            SET_GPR_S32(c, v1, 8);
            if (flag != 8) return check.fail(0xBD9818, falsePc, jrPc);
            return check.finish(true, jrPc);
        }
    }

    void addSequenceCheckRewrites()
    {
        const auto addProbe = [](const char *name, uint32_t address, RewriteFn fn) {
            Rewrite rewrite{name, "sequencechecks", address, fn, false, 400000, 50000, 4096, 1u << v0, {}};
            rewrite.image = "game";
            rewrite.wholeRam = true;
            add(rewrite);
        };
        addProbe("Pes6Match_ProbeSequenceTenFour", 0xBD9610, probeSequence<0xBD9610, 10, 4>);
        addProbe("Pes6MatchFlow_IsSetPieceReady", 0xBD96F0, setPieceReady);
        addProbe("Pes6Match_CheckSequenceFlag", 0xBD97D0, sequenceFlag);
        // addProbe("Pes6Match_ProbeSequenceTwoThree", 0xBD99D0, probeSequence<0xBD99D0, 2, 3>); // excluded
        // 0xBD99D0 had 724 human calls and zero CPU calls through vb62000 (REWRITE.md §50).
    }
}
