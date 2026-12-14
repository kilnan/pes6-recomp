// Match overlay, group w27. Hand-written rewrites; see docs/REWRITE.md. Register numbers follow the MIPS ABI.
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

        // c.xx.s: writes the condition flag of FCR31 (bit 23) and returns it.
        bool setCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            return condition;
        }

        // A JAL of the original at `site` (its delay slot already executed). False: the callee or the scheduler stopped.
        bool callAt(Guest &g, uint32_t target, uint32_t site)
        {
            auto *c = g.ctx();
            c->branch_pc = site;
            c->in_delay_slot = false;
            return g.call(target, site);
        }

        // Epilogue of the frame: move v0,s0; ld ra,16(sp); lq s0,0(sp); jr ra with addiu sp,sp,32 in its delay slot.
        Result leaveFrame(Guest &g, uint32_t frame)
        {
            auto *c = g.ctx();
            SET_GPR_U64(c, v0, GPR_U64(c, s0));
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            SET_GPR_S32(c, spr, int32_t(frame + 32));
            c->branch_pc = 0xBBBB8Cu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xBBB9F0. Phase gate of the match state machine. Role inferred: the function reads a mode byte at
        // 0x5E24B0 and returns 0 or 1 in v0. Modes 1, 3, 4 and 5 compare two float clocks at 0x5E24B8 and
        // 0x5E24BC; mode 2 first calls 0xBBD840, then, when the clocks say so, 0xBBCFF0 with a0 = byte 0x5E24B1,
        // a1 = byte 0x5E24B3, a2 = 1. Modes 2 and 3 also test a float at 0x5E220C against 896.0. Any other mode
        // returns 1. All branches are forward: the only checkpoints are the two calls.
        Result phaseGate(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t frame = g.sp() - 32;
            if ((frame & 15) || !Guest::isPlainRam(frame, 32)) return Result::Declined;

            // addiu sp,sp,-32; sd ra,16(sp); sq s0,0(sp); move s0,zero
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 16, g.reg64(ra));
            g.write128(frame, g.reg128(s0));
            SET_GPR_U64(c, s0, 0);

            // lui v0,0x5e; lbu a1,9392(v0): the mode byte; li v1,5 (the first test of the chain)
            SET_GPR_S32(c, v0, 0x5E0000);
            SET_GPR_ZE32(c, a1, g.read<uint8_t>(0x5E24B0));
            SET_GPR_S32(c, v1, 5);
            const uint64_t mode = GPR_U64(c, a1);

            if (mode == 5)
            {
                // f1 = clock 0x5E24B8, f0 = clock 0x5E24BC; the result is f1 <= f0
                SET_GPR_S32(c, v1, 0x5E0000);
                SET_GPR_S32(c, v0, 0x5E0000);
                c->f[1] = g.read<float>(0x5E24B8);
                c->f[0] = g.read<float>(0x5E24BC);
                SET_GPR_S32(c, s0, setCondition(c, FPU_C_OLE_S(c->f[1], c->f[0])) ? 1 : 0);
                return leaveFrame(g, frame);
            }

            if (mode == 4)
            {
                // f1 = clock 0x5E24BC, f0 = clock 0x5E24B8; the result is not (f1 < f0)
                SET_GPR_S32(c, v1, 0x5E0000);
                SET_GPR_S32(c, v0, 0x5E0000);
                c->f[1] = g.read<float>(0x5E24BC);
                c->f[0] = g.read<float>(0x5E24B8);
                const bool less = setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0]));
                SET_GPR_S32(c, s0, less ? 0 : 1);
                return leaveFrame(g, frame);
            }

            if (mode == 3)
            {
                // clocks as in mode 4. If the first is not less, the result is 1; otherwise it is whether the float
                // at 0x5E220C is below 896.0 (the flag of that second compare is the one left in FCR31).
                SET_GPR_S32(c, v1, 0x5E0000);
                SET_GPR_S32(c, v0, 0x5E0000);
                c->f[1] = g.read<float>(0x5E24BC);
                c->f[0] = g.read<float>(0x5E24B8);
                if (!setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    SET_GPR_S32(c, s0, 1);
                    return leaveFrame(g, frame);
                }
                SET_GPR_S32(c, v0, 0x5E0000);
                SET_GPR_S32(c, v1, int32_t(0x44600000u)); // lui v1,0x4460: 896.0
                c->f[1] = g.read<float>(0x5E220C);
                c->f[0] = std::bit_cast<float>(0x44600000u);
                SET_GPR_S32(c, s0, setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0])) ? 1 : 0);
                return leaveFrame(g, frame);
            }

            if (mode == 2)
            {
                // li v0,2 (the last test of the chain), then the first call, with the delay slot done
                SET_GPR_S32(c, v0, 2);
                if (!callAt(g, 0xBBD840u, 0xBBBA6Cu)) return Result::Resumed;

                // clocks as in mode 4, read after the call
                SET_GPR_S32(c, v1, 0x5E0000);
                SET_GPR_S32(c, v0, 0x5E0000);
                c->f[1] = g.read<float>(0x5E24BC);
                c->f[0] = g.read<float>(0x5E24B8);
                if (!setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    SET_GPR_S32(c, s0, 1);
                    return leaveFrame(g, frame);
                }

                // second call: a1 = byte 0x5E24B3, a0 = byte 0x5E24B1, a2 = 1 (in the delay slot)
                SET_GPR_ZE32(c, a1, g.read<uint8_t>(0x5E24B3));
                SET_GPR_ZE32(c, a0, g.read<uint8_t>(0x5E24B1));
                SET_GPR_S32(c, a2, 1);
                if (!callAt(g, 0xBBCFF0u, 0xBBBAA0u)) return Result::Resumed;
                if (GPR_U64(c, v0) == 0)
                {
                    SET_GPR_S32(c, s0, 1);
                    return leaveFrame(g, frame);
                }

                // float at 0x5E220C against 896.0; this compare's flag is the one left in FCR31 (no compare after the
                // call when it returned zero, so the callee's flag is kept there)
                SET_GPR_S32(c, v0, 0x5E0000);
                SET_GPR_S32(c, v1, int32_t(0x44600000u));
                c->f[1] = g.read<float>(0x5E220C);
                c->f[0] = std::bit_cast<float>(0x44600000u);
                SET_GPR_S32(c, s0, setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0])) ? 1 : 0);
                return leaveFrame(g, frame);
            }

            if (mode == 1)
            {
                // li a0,1; the result is not (f1 < f0) with f1 = clock 0x5E24BC, f0 = clock 0x5E24B8
                SET_GPR_S32(c, a0, 1);
                SET_GPR_S32(c, v1, 0x5E0000);
                SET_GPR_S32(c, v0, 0x5E0000);
                c->f[1] = g.read<float>(0x5E24BC);
                c->f[0] = g.read<float>(0x5E24B8);
                const bool less = setCondition(c, FPU_C_OLT_S(c->f[1], c->f[0]));
                SET_GPR_S32(c, s0, less ? 0 : 1);
                return leaveFrame(g, frame);
            }

            // other modes: li a0,1 and the delay slot of the exit branch (move s0,a0) give 1
            SET_GPR_S32(c, a0, 1);
            SET_GPR_S32(c, s0, 1);
            return leaveFrame(g, frame);
        }

        // mult / mult rd: LO and HI take the signed 64-bit product (sign-extended from 32 bits each); rd, if any, gets LO.
        void multiply(R5900Context *c, int dest, int64_t product)
        {
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(product));
        }

        // div rs,rt: LO = quotient, HI = remainder; a zero divisor gives LO = 1 (dividend negative) or -1, HI = dividend.
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = int64_t(value);
                return;
            }
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(value) % divisor;
        }

        // slt / slti into `at`: a 64-bit 0 or 1
        bool setAt(R5900Context *c, bool value)
        {
            SET_GPR_U64(c, at, value ? 1u : 0u);
            return value;
        }

        // A backward branch of the original at `site` to `head` (delay slot already executed). True = stop now.
        bool backAt(Guest &g, uint32_t site, uint32_t head)
        {
            auto *c = g.ctx();
            c->branch_pc = site;
            c->in_delay_slot = false;
            return g.backEdge(head);
        }

        // Epilogue of the 64-byte frame of 0xAFB630: ld ra,48(sp); lq s2,32(sp); lq s1,16(sp); lq s0,0(sp); jr ra
        // with addiu sp,sp,64 in its delay slot.
        Result leaveBudgetFrame(Guest &g, uint32_t frame)
        {
            auto *c = g.ctx();
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>(frame + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            SET_GPR_S32(c, spr, int32_t(frame + 64));
            c->branch_pc = 0xAFB7B4u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // The shared step of the budget: lbu a1,92(obj); li v1,6400; a0 = 12 * a1; v1 = 6400 - a0;
        // div v1 by divisor; a0 = LO, capped at 512 (slti / li). Returns the step.
        int64_t budgetStep(Guest &g, uint32_t obj, int32_t divisor)
        {
            auto *c = g.ctx();
            SET_GPR_ZE32(c, a1, g.read<uint8_t>(obj + 92));
            SET_GPR_S32(c, v1, 6400);
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, a1) << 1));
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, a0) + GPR_U32(c, a1)));
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, a0) << 2));
            SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) - GPR_U32(c, a0)));
            divide(c, int32_t(GPR_U32(c, v1)), divisor);
            SET_GPR_U64(c, a0, c->lo);
            if (!setAt(c, int64_t(GPR_U64(c, a0)) < 513)) SET_GPR_S32(c, a0, 512);
            return int64_t(GPR_U64(c, a0));
        }

        // 0xAFB630. Advances a time budget held in the object at a0 (role inferred: a countdown or elapsed clock of
        // a match phase). Field +28 is the budget, a1 the amount to reach, byte +92 scales a step of 6400 - 12 * byte,
        // capped at 512. The step's divisor is derived from the global at 0x591DF0 (times a2 with a magic multiply).
        // Path A (a1 below the budget) calls 0x288580 once and recomputes the divisor from its result; path B does not.
        Result advanceTimeBudget(Guest &g)
        {
            auto *c = g.ctx();
            const uint32_t obj = GPR_U32(c, a0);
            const uint32_t frame = g.sp() - 64;
            if ((frame & 15) || !Guest::isPlainRam(frame, 64) || !Guest::isPlainRam(obj + 28, 4) ||
                !Guest::isPlainRam(obj + 92, 1))
                return Result::Declined;

            // addiu sp,-64; sd ra,48(sp); sq s2,32(sp); sq s1,16(sp); sq s0,0(sp): the caller's values
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 48, g.reg64(ra));
            g.write128(frame + 32, g.reg128(s2));
            g.write128(frame + 16, g.reg128(s1));
            g.write128(frame, g.reg128(s0));
            SET_GPR_U64(c, s2, GPR_U64(c, a0));    // move s2,a0
            SET_GPR_U64(c, s1, GPR_U64(c, a1));    // move s1,a1

            // magic multiply: a3 = low 32 bits of a2 * k, k = byte 0x591DF0
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(0x591DF0));
            multiply(c, a3, int64_t(GPR_S32(c, a2)) * int64_t(GPR_S32(c, v1)));
            const int32_t x = GPR_S32(c, a3);
            // mult v1,a3 with v1 = 0x88888889: HI = high part of x / 60-like quotient; a1 = HI
            SET_GPR_S32(c, v1, int32_t(0x88888889u));
            multiply(c, 0, int64_t(int32_t(0x88888889u)) * int64_t(x));
            SET_GPR_U64(c, a1, c->hi);
            SET_GPR_S32(c, a2, int32_t(uint32_t(x) >> 31));          // srl a2,a3,31
            SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));           // the budget W
            SET_GPR_S32(c, a0, int32_t(GPR_U32(c, a1) + uint32_t(x))); // addu a0,a1,a3
            const bool below = setAt(c, GPR_S64(c, s1) < GPR_S64(c, v1)); // slt at,s1,v1: amount < budget
            SET_GPR_S32(c, a0, GPR_S32(c, a0) >> 5);                  // sra a0,a0,5
            SET_GPR_S32(c, a2, int32_t(uint32_t(GPR_S32(c, a0)) + GPR_U32(c, a2))); // addu a2,a0,a2 (delay slot)

            if (below)
            {
                // path A: v0 = 3 * a2 (plus 1 when negative), s0 = v0 / 2 rounded toward zero
                int32_t v0val = int32_t(uint32_t(GPR_S32(c, a2)) * 3u);
                SET_GPR_S32(c, v0, v0val);
                SET_GPR_S32(c, s0, v0val >> 1); // sra delay slot of bgez
                if (v0val < 0)
                {
                    v0val = int32_t(uint32_t(v0val) + 1u);
                    SET_GPR_S32(c, v0, v0val);
                    SET_GPR_S32(c, s0, v0val >> 1);
                }
                if (!callAt(g, 0x288580u, 0xAFB6F8u)) return Result::Resumed;
                if (GPR_U64(c, v0) != 0)
                {
                    // s0 = (11 * s0) / 10 by the magic multiply 0x66666667 (the scratch a0/v1 values are overwritten below)
                    const int32_t w = int32_t(uint32_t(GPR_S32(c, s0)) * 11u);
                    SET_GPR_S32(c, v1, int32_t(0x66666667u));
                    multiply(c, 0, int64_t(int32_t(0x66666667u)) * int64_t(w));
                    const uint32_t signBit = uint32_t(w) >> 31;
                    SET_GPR_S32(c, a0, int32_t(signBit));
                    SET_GPR_S32(c, v1, int32_t(c->hi) >> 2);
                    SET_GPR_S32(c, s0, int32_t(uint32_t(GPR_S32(c, v1)) + signBit));
                }
                // divide the step by s0
                const int64_t step = budgetStep(g, obj, GPR_S32(c, s0));
                SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));
                const bool stillBelow = setAt(c, step < GPR_S64(c, v1));
                if (!stillBelow)
                {
                    // afb79c: the budget is spent: sw zero in the delay slot of the backward branch
                    g.write<uint32_t>(obj + 28, 0);
                    if (backAt(g, 0xAFB79Cu, 0xAFB6D8u)) return Result::Resumed;
                    return leaveBudgetFrame(g, frame);
                }
                SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));
                SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) - GPR_U32(c, a0)));
                g.write<uint32_t>(obj + 28, GPR_U32(c, v1));
                SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));
                if (!setAt(c, GPR_S64(c, v1) < GPR_S64(c, s1))) return leaveBudgetFrame(g, frame);
                // afb794: sw s1 in the delay slot of the backward branch to 0xAFB6D8
                g.write<uint32_t>(obj + 28, GPR_U32(c, s1));
                if (backAt(g, 0xAFB794u, 0xAFB6D8u)) return Result::Resumed;
                return leaveBudgetFrame(g, frame);
            }

            // path B: the divisor is a2; budget += step, and the amount is stored when it is below the new budget
            budgetStep(g, obj, GPR_S32(c, a2));
            SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));
            SET_GPR_S32(c, v1, int32_t(GPR_U32(c, v1) + GPR_U32(c, a0)));
            g.write<uint32_t>(obj + 28, GPR_U32(c, v1));
            SET_GPR_S32(c, v1, g.read<int32_t>(obj + 28));
            if (setAt(c, GPR_S64(c, s1) < GPR_S64(c, v1))) g.write<uint32_t>(obj + 28, GPR_U32(c, s1));
            return leaveBudgetFrame(g, frame);
        }
    }

    void addW27Rewrites()
    {
        // throughPointers: the function stores into a structure it reaches through a pointer argument (whole-RAM check)
        auto w27 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, bool throughPointers) {
            Rewrite r{.name = name, .group = "w27", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = throughPointers;
            add(r);
        };
        w27("Pes6Match_EvaluatePhaseGate", 0xBBB9F0, phaseGate, 1u << v0, false);
        w27("Pes6Match_AdvanceTimeBudget", 0xAFB630, advanceTimeBudget, 0, true);
    }
}
