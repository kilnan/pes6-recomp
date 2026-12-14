// Phase 4, the h5 group (docs/REWRITE.md): hand-written rewrites of two overlay helpers.
//   0x9835C0  Pes6Math_LerpPercent  leaf: a blend of two values by a percentage, clamped at 0 and 100
//   0x9B37F0  Pes6Player_StepAlongHeading  moves a player's position along his heading, resumable
// Both follow the contract of docs/REWRITE.md §1: every register the original leaves is reproduced (including
// the 128-bit upper halves through SET_GPR_*, which keep them), the FCR31 condition bit, ACC, the stack bytes of the
// player's frame, and the cycles (8 per call, 32 per taken backward branch).
#include "ps2_math.h"
#include "ps2_runtime_macros.h"
#include "rewrite.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        using namespace ps2;

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, s0 = 16, spr = 29, ra = 31
        };

        // The GPR setters keep the upper 64 bits of the register, as the recompiled code does.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); } // lui / addiu: sign-extended to 64 bits
            void z32(int r, uint32_t v) { SET_GPR_U64(c, r, uint64_t(v)); } // lbu / lhu / mtc1-style: zero-extended
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        inline float fbits(uint32_t b)
        {
            float f;
            std::memcpy(&f, &b, 4);
            return f;
        }
        inline uint32_t bitsOf(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }
        // c.xx.s sets (or clears) the condition bit of FCR31; bc1t / bc1f read it
        inline void setCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
        }

        // =============================================================================================================
        // 0x9835C0 Pes6Math_LerpPercent(a = f12, b = f13, w = f14) -> f0
        //   w <= 0: a;  w >= 100: b;  else (a (100 - w) + b w) / 100, the product a (100 - w) kept in ACC (mula) and
        //   the sum formed by madd (ACC unchanged). f1 = 100.0 on the two paths that reach the compare with 100.
        Result lerpPercent(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const float a = c->f[12], b = c->f[13], w = c->f[14];
            auto finish = [&]() {
                c->branch_pc = 0x983608u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };

            setCondition(c, w <= 0.0f); // c.le.s f14, f0 (f0 = 0)
            if (c->fcr31 & 0x800000u)
            {
                c->f[0] = a; // bc1tl: the delay slot mov.s f0, f12
                return finish();
            }
            R.s32(v0, 0x42C80000u); // lui 100.0
            c->f[1] = fbits(R.u32(v0));
            setCondition(c, w < c->f[1]); // c.lt.s f14, f1
            if (!(c->fcr31 & 0x800000u))
            {
                c->f[0] = b; // bc1fl: the delay slot mov.s f0, f13
                return finish();
            }
            c->f[0] = sub(c->f[1], w);                       // 100 - w
            FPU_SET_ACC(c, mul(a, c->f[0]));                 // mula.s f12, f0
            c->f[0] = add(c->f_acc, mul(b, w));              // madd.s f0, f13, f14
            c->f[0] = g.fdiv(c->f[0], c->f[1]);              // div.s f0, f0, f1
            return finish();
        }

        // =============================================================================================================
        // 0x9B37F0 Pes6Player_StepAlongHeading(player = a0)
        //   The player record p: p+4 -> info record (byte +0x2C = active flag), info+4 -> body record (u16 +0x1A, flag
        //   bit 0 at +0x0D). p+0x1C is a scale (int), p+0x28 the heading (u16, 65536 = a full turn).
        //   The heading gives a displacement of (scale sin(h)) / 0x591BEC along x and -(scale cos(h)) / 0x591BEC
        //   along z (sin and cos are 0x11D138 and 0x11D468: assumed from the libm block, not checked), kept in
        //   p+0xF0 (x) and p+0xF8 (z) and added to the position p+0xE0 (x) and p+0xE8 (z). Without a body record, or
        //   with its flag clear, the two components come from the game's routines 0xBBB990 / 0xBBB9C0 instead (their
        //   meaning is not checked). A zero scale sets both displacements to 0 and leaves the position alone.
        //   Stack: a 32-byte frame, ra at +16, the caller's s0 as a 16-byte save at +0.

        constexpr uint32_t kHeadingPi = 0x40490FDBu;  // pi as float: the heading is w pi / 32768
        constexpr uint32_t kTurnScale = 0x47000000u;  // 32768.0f
        constexpr uint32_t kDisplacementUnit = 0x591BECu; // the game's float divisor, read from RAM

        Result stepAlongHeading(Guest &g)
        {
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t player = g.reg(a0);
            const uint32_t frame = g.sp() - 0x20u;

            // Every address the path can touch is checked before anything is written: a decline leaves no trace.
            if (!Guest::isPlainRam(player, 0x100) || !Guest::isPlainRam(frame, 0x20))
                return Result::Declined;
            const uint32_t info = g.read<uint32_t>(player + 4);
            if (!Guest::isPlainRam(info, 0x30))
                return Result::Declined;
            const uint32_t body = g.read<uint32_t>(info + 4);
            if (!Guest::isPlainRam(body, 0x1C))
                return Result::Declined;

            // the frame: sp -= 32, ra and the caller's s0 saved
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 16, g.reg64(ra));
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_U64(c, s0, GPR_U64(c, a0)); // s0 = the player record
            R.s32(a0, info);

            // restore the caller's ra and s0, pop the frame and return
            auto restoreAndReturn = [&]() {
                SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
                SET_GPR_S32(c, spr, int32_t(frame + 0x20));
                c->branch_pc = 0x9B39D0u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // the accumulation of the two displacements into the position (both paths end here)
            auto accumulate = [&]() {
                c->f[1] = fbits(g.read<uint32_t>(player + 0xF0));
                c->f[0] = fbits(g.read<uint32_t>(player + 0xE0));
                c->f[0] = add(c->f[0], c->f[1]); // x += dx
                g.write(player + 0xE0, bitsOf(c->f[0]));
                c->f[1] = fbits(g.read<uint32_t>(player + 0xF8));
                c->f[0] = fbits(g.read<uint32_t>(player + 0xE8));
                c->f[0] = add(c->f[0], c->f[1]); // z += dz
                g.write(player + 0xE8, bitsOf(c->f[0]));
                return restoreAndReturn();
            };
            // the heading in radians into f12: f1 = pi * w, f12 = f1 / 32768 (for sin / cos)
            auto headingToF12 = [&](float w) {
                R.s32(v1, 0x40490000u);
                R.s32(v0, 0x47000000u);
                R.u64(v1, R(v1) | 0xFDBu);
                c->f[1] = fbits(R.u32(v1));
                c->f[0] = fbits(R.u32(v0));
                c->f[1] = mul(c->f[1], w);
                c->f[12] = g.fdiv(c->f[1], c->f[0]);
            };
            // the displacement of the last call's result (f0) times the scale, divided by the unit
            auto scaledDisplacement = [&](float result, float &out) {
                c->f[2] = fbits(g.read<uint32_t>(player + 0x1C));
                c->f[2] = fromInt(int32_t(bitsOf(c->f[2])));
                c->f[0] = mul(c->f[2], result);
                c->f[1] = fbits(g.read<uint32_t>(kDisplacementUnit));
                out = g.fdiv(c->f[0], c->f[1]);
            };

            R.z32(v1, g.read<uint8_t>(info + 0x2C));
            if (R(v1) == 0) // inactive: nothing to move
                return restoreAndReturn();

            R.s32(a1, g.read<uint32_t>(player + 0x1C));
            if (R(a1) == 0) // no scale: the displacement is zeroed
            {
                g.write(player + 0xF0, 0u);
                g.write(player + 0xF8, 0u);
                c->branch_pc = 0x9B3970u;
                c->in_delay_slot = false;
                if (g.backEdge(0x9B3964u))
                    return Result::Resumed;
                return restoreAndReturn();
            }

            R.s32(v1, body);
            R.z32(v0, g.read<uint16_t>(body + 0x1A));
            bool fromTables = R(v0) == 0; // no body record: the fixed-point tables
            if (!fromTables)
            {
                R.z32(v0, g.read<uint8_t>(body + 0x0D));
                R.u64(v0, R(v0) & 1u);
                fromTables = R(v0) == 0; // body flag clear: the tables too
            }

            if (fromTables)
            {
                // the x displacement from the table at 0xBBB990, the z one from 0xBBB9C0; both are fixed-point,
                // divided by the unit as the float path is
                R.z32(a0, g.read<uint16_t>(player + 0x28));
                c->branch_pc = 0x9B3978u;
                c->in_delay_slot = false;
                if (!g.call(0xBBB990u, 0x9B3978u))
                    return Result::Resumed;
                c->f[1] = fbits(R.u32(v0));
                R.s32(v0, 0x590000u);
                c->f[0] = fbits(g.read<uint32_t>(kDisplacementUnit));
                c->f[1] = fromInt(int32_t(bitsOf(c->f[1])));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write(player + 0xF0, bitsOf(c->f[0]));

                R.s32(a1, g.read<uint32_t>(player + 0x1C));
                R.z32(a0, g.read<uint16_t>(player + 0x28));
                c->branch_pc = 0x9B399Cu;
                c->in_delay_slot = false;
                if (!g.call(0xBBB9C0u, 0x9B399Cu))
                    return Result::Resumed;
                c->f[1] = fbits(R.u32(v0));
                R.s32(v1, 0x590000u);
                c->f[0] = fbits(g.read<uint32_t>(kDisplacementUnit));
                c->f[1] = fromInt(int32_t(bitsOf(c->f[1])));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write(player + 0xF8, bitsOf(c->f[0]));
                c->branch_pc = 0x9B39C0u;
                c->in_delay_slot = false;
                if (g.backEdge(0x9B3944u))
                    return Result::Resumed;
                return accumulate();
            }

            // body record present: x and z from sin / cos of the heading (0x11D138 = sin, 0x11D468 = cos)
            {
                const uint32_t heading = g.read<uint16_t>(player + 0x28);
                R.z32(v0, heading);
                c->f[0] = fbits(heading);
                c->f[2] = fromInt(int32_t(heading));
                headingToF12(c->f[2]);
                c->branch_pc = 0x9B3898u;
                c->in_delay_slot = false;
                if (!g.call(0x11D138u, 0x9B3898u))
                    return Result::Resumed;
                float dx;
                R.s32(v0, 0x590000u);
                scaledDisplacement(c->f[0], dx);
                c->f[0] = dx;
                g.write(player + 0xF0, bitsOf(dx));
            }
            {
                const uint32_t heading = g.read<uint16_t>(player + 0x28);
                R.z32(v0, heading);
                c->f[0] = fbits(heading);
                c->f[2] = fromInt(int32_t(heading));
                headingToF12(c->f[2]);
                c->branch_pc = 0x9B391Cu;
                c->in_delay_slot = false;
                if (!g.call(0x11D468u, 0x9B391Cu))
                    return Result::Resumed;
                float dz;
                R.s32(v1, 0x590000u);
                scaledDisplacement(c->f[0], dz);
                c->f[0] = neg(dz); // neg.s: z moves against cos
                g.write(player + 0xF8, bitsOf(c->f[0]));
            }
            return accumulate();
        }
    }

    void addH5Rewrites()
    {
        Rewrite lerp{"Pes6Math_LerpPercent", "h5", 0x9835C0u, &lerpPercent, false, 8, 1, 0, 0, {}};
        lerp.image = "game";
        add(lerp);

        Rewrite step{"Pes6Player_StepAlongHeading", "h5", 0x9B37F0u, &stepAlongHeading, false, 4000, 64, 4096, 0, {}};
        step.image = "game";
        step.wholeRam = true; // writes through the player record and the callees write the game's tables
        add(step);
    }
}
