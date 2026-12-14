// Match overlay functions, sweep 26 (group "w26"): 0xAEFE50 bone-proximity probe, 0xC24B10 range phase update,
// 0x9AD9F0 ball distance and integration, 0xA0CCA0 threshold band test, 0xC1F8F0 keeper positioning state.
// All are resumable: their guest calls go through the table (Guest::call) and their backward branches are
// checkpoints (Guest::backEdge with the target label), as the original's are. Names are inferred from behaviour.
// Register footprint: SET_GPR_* keep the upper 64 bits, as the R5900 does for 32/64-bit results; only lq
// (the restored s0) writes a full 128-bit value. HI/LO and the FPU accumulator are written where the original
// writes them. Hex offsets as in the disassembly.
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

        // The data segment of the match overlay: 0x590000 + 0x1E90 is the table of the side values (two floats,
        // index side ^ 1), 0xCB0000 + 0x5324 the scale, 0xCB0000 + 0x531C and + 0x5320 the two outputs.
        constexpr uint32_t kTableHi = 0x590000u;
        constexpr uint32_t kTable = 0x591E90u;
        constexpr uint32_t kScale = 0xCB5324u;
        constexpr uint32_t kOutA = 0xCB531Cu;
        constexpr uint32_t kOutB = 0xCB5320u;

        // A float in guest memory (lwc1) and its bit pattern.
        float loadF(const Guest &g, uint32_t addr) { return g.read<float>(addr); }
        uint32_t bitsOf(float f) { return std::bit_cast<uint32_t>(f); }
        float floatOf(uint32_t bits) { return std::bit_cast<float>(bits); }

        // The FCR31 condition bit (bit 23) that c.xx.s sets and bc1t/bc1f read.
        bool setCondition(R5900Context *c, bool cond)
        {
            c->fcr31 = cond ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            return cond;
        }
        bool condition(const R5900Context *c) { return (c->fcr31 & 0x800000u) != 0; }

        // The truncation to an integer that cvt.w.s leaves as bits in an FPU register; mfc1 reads those bits back.
        float truncBits(float f) { return floatOf(uint32_t(ps2::truncToInt(f))); }

        // ---------------------------------------------------------------------------------------------------------
        // 0xAEFE50. Pes6Player_BoneProximityCheck (name from its calls; role inferred).
        // a0 = a unit whose record at +4 has a flag at +0x2D; a1 = a second player.
        // Pes6Player_ComputeBoneWorldPosition (0x27D0B0) writes a bone's world position to the globals at
        // 0x591E6C (x), 0x591E70 (y), 0x591E74 (z). The calls are: bone 4 or 5 of a0 (by the flag), bone 5 of
        // the player, and bone 4 of the player when the first test fails.
        // The test: |dy| < 49 and dx*dx + dz*dz < 1601 (about 40 units) against the position kept in f20-f22
        // before the call. Returns 1 when the bone is still near, else 0.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kBonePosition = 0x27D0B0u; // Pes6Player_ComputeBoneWorldPosition

        // One proximity test (the original's 0xAEFEB4..0xAEFF20 and 0xAEFF30..0xAEFF9C; the same code twice).
        // Returns true when the bone is near. The registers are left as the original leaves them.
        bool boneIsNear(Guest &g)
        {
            R5900Context *c = g.ctx();

            // dy = trunc(y_now - y_kept), |dy|, and dy < 49
            SET_GPR_S32(c, v0, kTableHi);
            c->f[0] = loadF(g, 0x591E70u);
            c->f[0] = ps2::sub(c->f[0], c->f[21]);
            c->f[0] = truncBits(c->f[0]);
            SET_GPR_U32(c, v0, bitsOf(c->f[0]));
            if (GPR_S32(c, v0) <= 0)
                SET_GPR_S32(c, v0, int32_t(SUB32(0u, GPR_U32(c, v0)))); // negu (blezl: only when taken)
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 49);
            if (GPR_U64(c, at) == 0)
                return false;

            // dx = trunc(x_kept - x_now), dz = trunc(z_kept - z_now)
            SET_GPR_S32(c, v1, kTableHi);
            SET_GPR_S32(c, v0, kTableHi);
            c->f[1] = loadF(g, 0x591E6Cu);
            c->f[0] = loadF(g, 0x591E74u);
            c->f[1] = ps2::sub(c->f[22], c->f[1]);
            c->f[0] = ps2::sub(c->f[20], c->f[0]);
            c->f[1] = truncBits(c->f[1]);
            c->f[0] = truncBits(c->f[0]);
            SET_GPR_U32(c, v0, bitsOf(c->f[1])); // dx
            SET_GPR_U32(c, v1, bitsOf(c->f[0])); // dz

            // mult v0, v0, v0 (dx*dx to HI/LO and v0), then maddu v0, v1, v1 (+ dz*dz, the 64-bit sum to HI/LO)
            {
                const int64_t square = int64_t(GPR_S32(c, v0)) * int64_t(GPR_S32(c, v0));
                c->lo = Ps2SignExt32ToU64(uint32_t(square));
                c->hi = Ps2SignExt32ToU64(uint32_t(uint64_t(square) >> 32));
                SET_GPR_S32(c, v0, int32_t(square));
            }
            {
                const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(GPR_U32(c, v1)) * uint64_t(GPR_U32(c, v1));
                c->lo = Ps2SignExt32ToU64(uint32_t(sum));
                c->hi = Ps2SignExt32ToU64(uint32_t(sum >> 32));
                SET_GPR_S32(c, v0, int32_t(sum));
            }
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 1601);
            if (GPR_U64(c, at) == 0)
                return false;
            SET_GPR_S32(c, v0, 1);
            return true;
        }

        Result boneProximityCheck(Guest &g)
        {
            R5900Context *c = g.ctx();
            constexpr uint32_t kFrame = 48;
            const uint32_t frame = g.sp() - kFrame;
            if ((frame & 15) || !Guest::isPlainRam(frame, kFrame))
                return Result::Declined;

            // prologue: ra at +32, s0 (whole 128 bits) at +16, f22/f21/f20 at +8/+4/+0
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 32, g.reg64(ra));
            g.write128((frame + 16) & ~15u, g.reg128(s0));
            g.write(frame + 8, c->f[22]);
            g.write(frame + 4, c->f[21]);
            g.write(frame, c->f[20]);

            // the unit's flag: bone 4 when set, else bone 5 (the delay slot copies a1 into s0 on either path)
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, a0) + 4)));
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(GPR_U32(c, v0) + 45));
            SET_GPR_U64(c, s0, GPR_U64(c, a1));
            if (GPR_U64(c, v0) != 0)
            {
                SET_GPR_S32(c, a1, 4);
                if (!g.call(kBonePosition, 0xAEFE88u))
                    return Result::Resumed;
            }
            else
            {
                SET_GPR_S32(c, a1, 5);
                if (!g.call(kBonePosition, 0xAEFE78u))
                    return Result::Resumed;
            }

            // the second player's bone 5: the globals now hold the first bone; keep them in f22/f21/f20
            SET_GPR_S32(c, v0, kTableHi);
            SET_GPR_S32(c, v1, kTableHi);
            c->f[22] = loadF(g, 0x591E6Cu);
            SET_GPR_U64(c, a0, GPR_U64(c, s0));
            c->f[21] = loadF(g, 0x591E70u);
            SET_GPR_S32(c, v0, kTableHi);
            c->f[20] = loadF(g, 0x591E74u);
            SET_GPR_S32(c, a1, 5);
            if (!g.call(kBonePosition, 0xAEFEACu))
                return Result::Resumed;

            bool near = boneIsNear(g);
            if (!near)
            {
                // bone 4 of the same player, then the test again (0 when still far)
                SET_GPR_U64(c, a0, GPR_U64(c, s0));
                SET_GPR_S32(c, a1, 4);
                if (!g.call(kBonePosition, 0xAEFF28u))
                    return Result::Resumed;
                near = boneIsNear(g);
                if (!near)
                    SET_GPR_U64(c, v0, 0);
            }

            // epilogue: the frame's values back (the callees' frames are below ours, so they are unchanged)
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 32));
            c->f[22] = g.read<float>(frame + 8);
            SET_GPR_VEC(c, s0, g.read<__m128i>((frame + 16) & ~15u));
            c->f[21] = g.read<float>(frame + 4);
            c->f[20] = g.read<float>(frame);
            SET_GPR_S32(c, spr, int32_t(frame + kFrame));
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC24B10. Pes6Player_StepRangePhase (name from its behaviour; role inferred).
        // a0 = unit G: float +0xE0 is compared with the side table times the scale K (0xCB5324), byte +0x13 is
        // the side (0 or 1, the table index is side ^ 1), its pointer at gp-0x7DFC has a float at +0x10, and
        // byte +0x201 is set to 4 at the end.
        // a1 = record R: byte +0x28 is the phase (0 -> 1, or 2 when a second threshold is passed), halfword +0x0E
        // is the value that goes to the output 0xCB5320.
        // Phases 1 and 2 (and any other value) store a value at 0xCB531C (the table entry minus 1024*K, or the
        // larger of the table entry and the pointer's float), then call 0x984160 with both outputs in f12/f13.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kUnitHelper = 0x984160u; // the callee of the last step

        // Phase 0 (0xC24BCC..0xC24C2C): sets the phase to 1, or to 2 when the pointer test passes. Every exit is a
        // backward jump to the phase read, so the caller makes that checkpoint.
        void zeroPhase(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t unit = g.reg(a0), record = g.reg(a1);
            SET_GPR_S32(c, v0, 0xCB0000);
            g.write<uint8_t>(record + 40, uint8_t(GPR_U32(c, v1))); // phase = 1 (v1 set by the caller)
            c->f[2] = loadF(g, kScale);
            SET_GPR_S32(c, v1, kTableHi);
            c->f[0] = loadF(g, unit + 224);
            SET_GPR_S32(c, v1, kTable);
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(unit + 19));
            c->f[1] = ps2::mul(c->f[0], c->f[2]);
            SET_GPR_U64(c, v0, GPR_U64(c, v0) ^ 1u);
            SET_GPR_S32(c, v0, int32_t(SLL32(GPR_U32(c, v0), 2)));
            SET_GPR_S32(c, v0, int32_t(ADD32(GPR_U32(c, v1), GPR_U32(c, v0))));
            c->f[0] = loadF(g, GPR_U32(c, v0));
            c->f[0] = ps2::mul(c->f[0], c->f[2]);
            if (setCondition(c, c->f[1] <= c->f[0]))
                return; // bc1t: back to the phase read

            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu))); // the pointer
            c->f[0] = loadF(g, GPR_U32(c, v0) + 16);
            c->f[0] = ps2::mul(c->f[0], c->f[2]);
            if (!setCondition(c, c->f[1] < c->f[0]))
                return; // bc1f: back to the phase read
            SET_GPR_S32(c, v0, 2);
            g.write<uint8_t>(record + 40, 2); // the delay slot of the backward jump
        }

        // Phase 2 (0xC24B48..0xC24B8C): the output is the table entry, or the pointer's float when it is larger
        // (compared after scaling). Falls into the common call.
        void secondPhase(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t unit = g.reg(a0);
            SET_GPR_S32(c, v0, 0xCB0000);
            SET_GPR_S32(c, a2, kTableHi);
            SET_GPR_ZE32(c, a3, g.read<uint8_t>(unit + 19));
            c->f[0] = loadF(g, kScale);
            SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
            SET_GPR_S32(c, a2, int32_t(ADD32(GPR_U32(c, a2), 0x1E90u)));
            SET_GPR_U64(c, v0, GPR_U64(c, a3) ^ 1u);
            SET_GPR_S32(c, v0, int32_t(SLL32(GPR_U32(c, v0), 2)));
            SET_GPR_S32(c, v0, int32_t(ADD32(GPR_U32(c, a2), GPR_U32(c, v0))));
            c->f[3] = loadF(g, GPR_U32(c, v0));
            c->f[2] = loadF(g, GPR_U32(c, v1) + 16);
            c->f[1] = ps2::mul(c->f[3], c->f[0]);
            c->f[0] = ps2::mul(c->f[2], c->f[0]);
            if (setCondition(c, c->f[1] < c->f[0]))
                c->f[3] = c->f[2]; // mov.s
            SET_GPR_S32(c, v0, 0xCB0000);
            g.write(kOutA, c->f[3]);
        }

        // Phases 1 and other (0xC24C34..0xC24C70): the table entry (side ^ 1) minus 1024 * K, through the
        // accumulator (adda.s / msub.s), stored at 0xCB531C. Ends with the backward jump to the call.
        void firstPhase(Guest &g)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, v1, 0x44800000); // 1024.0f
            c->f[3] = floatOf(GPR_U32(c, v1));
            SET_GPR_S32(c, v0, 0xCB0000);
            c->f[2] = loadF(g, kScale);
            SET_GPR_S32(c, v1, kTableHi);
            SET_GPR_S32(c, v1, int32_t(ADD32(GPR_U32(c, v1), 0x1E90u)));
            c->f[0] = floatOf(0u); // mtc1 zero
            SET_GPR_U64(c, a2, GPR_U64(c, a2) ^ 1u);
            SET_GPR_S32(c, a2, int32_t(SLL32(GPR_U32(c, a2), 2)));
            SET_GPR_S32(c, v1, int32_t(ADD32(GPR_U32(c, v1), GPR_U32(c, a2))));
            SET_GPR_S32(c, v0, 0xCB0000);
            c->f[1] = loadF(g, GPR_U32(c, v1));
            c->f_acc = ps2::add(c->f[0], c->f[1]);                             // adda.s
            c->f[0] = ps2::sub(c->f_acc, ps2::mul(c->f[3], c->f[2]));          // msub.s
            g.write(kOutA, c->f[0]);
        }

        // The common call (0xC24B94..0xC24BC8): the halfword of the record goes to 0xCB5320, the flag byte of the
        // unit is set to 4, then 0x984160 is called with f12 = 0xCB531C and f13 = 0xCB5320. Ends the function.
        Result callAndReturn(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t unit = g.reg(a0), record = g.reg(a1);
            const uint32_t sp = g.sp();
            SET_GPR_S32(c, a3, int32_t(int16_t(g.read<uint16_t>(record + 14))));
            SET_GPR_S32(c, a2, 4);
            SET_GPR_S32(c, v1, 0xCB0000);
            SET_GPR_S32(c, v0, 0xCB0000);
            c->f[0] = floatOf(GPR_U32(c, a3));
            SET_GPR_S32(c, a1, 0xCB0000);
            c->f[0] = float(int32_t(bitsOf(c->f[0])));
            g.write(kOutB, c->f[0]);
            g.write<uint8_t>(unit + 0x201, uint8_t(GPR_U32(c, a2)));
            c->f[13] = loadF(g, kOutB);
            c->f[12] = loadF(g, GPR_U32(c, v1) + 0x531Cu); // delay slot of the call
            if (!g.call(kUnitHelper, 0xC24BBCu))
                return Result::Resumed;

            SET_GPR_S32(c, v0, 3); // the delay slot of the final jump
            SET_GPR_U64(c, ra, g.read<uint64_t>(sp));
            SET_GPR_S32(c, spr, int32_t(sp + 16));
            g.ret();
            return Result::Done;
        }

        Result stepRangePhase(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 16;
            if ((sp & 7) || !Guest::isPlainRam(sp, 16))
                return Result::Declined;
            SET_GPR_S32(c, spr, int32_t(sp));
            g.write64(sp, g.reg64(ra));

            const uint32_t record = g.reg(a1);
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(record + 40));
            if (GPR_U64(c, v0) == 0)
            {
                SET_GPR_S32(c, v1, 1); // the delay slot of the branch-likely
                zeroPhase(g);
                if (g.backEdge(0xC24B24u))
                    return Result::Resumed;
            }

            // the phase read (0xC24B24)
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(record + 40));
            SET_GPR_S32(c, v0, 2);
            if (GPR_U64(c, v1) == GPR_U64(c, v0))
            {
                secondPhase(g);
            }
            else
            {
                SET_GPR_S32(c, v0, 1);
                SET_GPR_ZE32(c, a2, g.read<uint8_t>(g.reg(a0) + 19));
                firstPhase(g);
                if (g.backEdge(0xC24B94u))
                    return Result::Resumed;
            }
            return callAndReturn(g);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0x9AD9F0. Pes6Player_IntegrateAndMeasureBall (name from its behaviour; role inferred).
        // a0 = a unit: a 3-vector of velocity at +0x30 (scaled by the table entry of index a1, 40 bytes per index at
        // 0xCAA41C), added into the position at +0x24. Then the ball position is fetched (0x2871C0) into the frame;
        // the position is negated when the ball's x is below zero (a backward jump, a checkpoint); the horizontal
        // distance to the ball is taken through 0x1CD6B0 (its halfword result goes to unit+0x58) and 0x1CD9E0 (the
        // square root step, through the accumulator), and the integer result is stored at the global's +0x50.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kBallPosition = 0x2871C0u; // Pes6Ball_GetRenderPosition
        constexpr uint32_t kDistanceA = 0x1CD6B0u;    // the first helper (returns a pointer; halfword stored)
        constexpr uint32_t kDistanceB = 0x1CD9E0u;    // the second helper (result in f0)
        constexpr uint32_t kDistanceScale = 0x591BECu; // a float scale for the distance terms

        // The negation of the position when the ball is behind x = 0 (0x9ADB20..0x9ADB40): x and z are multiplied by -1.
        void negatePositionTail(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, v0, 0xBF800000); // -1.0f
            c->f[0] = loadF(g, GPR_U32(c, s0));
            c->f[2] = floatOf(GPR_U32(c, v0));
            c->f[1] = ps2::mul(c->f[1], c->f[2]);
            c->f[0] = ps2::mul(c->f[0], c->f[2]);
            g.write(frame + 48, c->f[1]);
            g.write(GPR_U32(c, s0), c->f[0]);
        }

        // 0x9ADAA4..0x9ADB1C: the distance terms and the two helper calls; ends the function.
        Result distanceTail(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, s0, int32_t(frame + 56));
            SET_GPR_S32(c, v0, 0x590000);
            c->f[1] = loadF(g, GPR_U32(c, s0));      // z
            c->f[0] = loadF(g, frame + 48);          // x
            c->f[2] = loadF(g, kDistanceScale);
            c->f[3] = loadF(g, frame + 52);          // y
            c->f[1] = -c->f[1];                      // neg.s
            c->f[1] = truncBits(c->f[1]);
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
            c->f[0] = truncBits(c->f[0]);
            c->f[2] = ps2::mul(c->f[3], c->f[2]);
            SET_GPR_U32(c, a0, bitsOf(c->f[1]));
            SET_GPR_U32(c, a1, bitsOf(c->f[0]));
            g.write(GPR_U32(c, v0) + 48, c->f[2]); // delay slot of the call
            if (!g.call(kDistanceA, 0x9ADAD8u))
                return Result::Resumed;

            // 0x9ADAE0: the halfword result of the first helper, the scaled terms into the accumulator
            SET_GPR_S32(c, a0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
            SET_GPR_S32(c, v1, 0x590000);
            c->f[0] = loadF(g, GPR_U32(c, s0));
            c->f[1] = loadF(g, frame + 48);
            g.write<uint16_t>(GPR_U32(c, a0) + 88, uint16_t(GPR_U32(c, v0)));
            c->f[2] = loadF(g, kDistanceScale);
            c->f[0] = ps2::mul(c->f[0], c->f[2]);
            c->f[1] = ps2::mul(c->f[1], c->f[2]);
            c->f_acc = ps2::mul(c->f[0], c->f[0]); // mula.s
            c->f[12] = ps2::add(c->f_acc, ps2::mul(c->f[1], c->f[1])); // madd.s, the delay slot
            if (!g.call(kDistanceB, 0x9ADB04u))
                return Result::Resumed;

            // 0x9ADB0C: the second helper's result (f0, as the callee left it) to the global's +0x50
            c->f[0] = truncBits(c->f[0]);
            SET_GPR_S32(c, v1, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
            SET_GPR_U32(c, a0, bitsOf(c->f[0]));
            g.write<uint32_t>(GPR_U32(c, v1) + 80, GPR_U32(c, a0)); // delay slot of the jump to the epilogue

            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 64));
            g.ret();
            return Result::Done;
        }

        Result integrateAndMeasureBall(Guest &g)
        {
            R5900Context *c = g.ctx();
            constexpr uint32_t kFrame = 64;
            const uint32_t frame = g.sp() - kFrame;
            if ((frame & 15) || !Guest::isPlainRam(frame, kFrame))
                return Result::Declined;

            const uint32_t unit = g.reg(a0);
            const uint32_t index = g.reg(a1);
            SET_GPR_S32(c, spr, int32_t(frame));
            SET_GPR_S32(c, v0, int32_t(SLL32(index, 2)));
            SET_GPR_S32(c, v1, int32_t(ADD32(GPR_U32(c, v0), index)));
            g.write64(frame + 16, g.reg64(ra));
            SET_GPR_S32(c, v0, 0xCB0000);
            g.write128(frame & ~15u, g.reg128(s0));
            SET_GPR_S32(c, v0, int32_t(ADD32(GPR_U32(c, v0), 0xFFFFA41Cu))); // 0xCAA41C: the table
            SET_GPR_S32(c, v1, int32_t(SLL32(GPR_U32(c, v1), 3)));           // 40 bytes per index
            SET_GPR_S32(c, v0, int32_t(ADD32(GPR_U32(c, v0), GPR_U32(c, v1))));
            SET_GPR_S32(c, s0, int32_t(frame + 56));
            c->f[1] = loadF(g, GPR_U32(c, v0)); // the table scale

            // velocity *= scale (x, y, z), position += velocity (x, y, z)
            c->f[0] = loadF(g, unit + 0x30);
            c->f[0] = ps2::mul(c->f[0], c->f[1]);
            g.write(unit + 0x30, c->f[0]);
            c->f[0] = loadF(g, unit + 0x34);
            c->f[0] = ps2::mul(c->f[0], c->f[1]);
            g.write(unit + 0x34, c->f[0]);
            c->f[0] = loadF(g, unit + 0x38);
            c->f[0] = ps2::mul(c->f[0], c->f[1]);
            g.write(unit + 0x38, c->f[0]);
            c->f[1] = loadF(g, unit + 0x24);
            c->f[0] = loadF(g, unit + 0x30);
            c->f[0] = ps2::add(c->f[1], c->f[0]);
            g.write(unit + 0x24, c->f[0]);
            c->f[1] = loadF(g, unit + 0x28);
            c->f[0] = loadF(g, unit + 0x34);
            c->f[0] = ps2::add(c->f[1], c->f[0]);
            g.write(unit + 0x28, c->f[0]);
            c->f[1] = loadF(g, unit + 0x2C);
            c->f[0] = loadF(g, unit + 0x38);
            c->f[0] = ps2::add(c->f[1], c->f[0]);
            g.write(unit + 0x2C, c->f[0]);
            g.write(GPR_U32(c, s0), c->f[0]); // the new z into the frame (sp+56)
            c->f[1] = loadF(g, unit + 0x28);
            c->f[0] = loadF(g, unit + 0x24);
            g.write(frame + 52, c->f[1]); // y
            g.write(frame + 48, c->f[0]); // x

            // the ball's position into the frame (sp+32): the callee writes it
            SET_GPR_S32(c, a0, int32_t(frame + 32));
            if (!g.call(kBallPosition, 0x9ADA84u))
                return Result::Resumed;

            // the ball's x (sp+32) against zero: the branch-likely of 0x9ADA9C
            c->f[1] = loadF(g, frame + 32);
            c->f[0] = floatOf(0u);
            if (setCondition(c, c->f[1] < c->f[0]))
            {
                c->f[1] = loadF(g, frame + 48); // delay slot, taken only here
                negatePositionTail(g, frame);
                if (g.backEdge(0x9ADAA4u))
                    return Result::Resumed;
            }
            return distanceTail(g, frame);
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xA0CCA0. Pes6Player_CheckThresholdBand (name from its behaviour; role inferred).
        // a0 = unit U (kept in s0). 0xAA3540 returns a value that is compared with 0x40000: below it the answer is 0.
        // Otherwise the halfword of U+0x10C and the halfword of P+0x58 (P = the pointer at gp-0x7DFC) go to 0x9B30B0;
        // a result below 33 goes to the table path, else 0x9B3480 (f12/f13 from the table at 0x590000 + 0x47C/0xB7C
        // by a byte at 0x5926EC) and 0x9B30B0 again, and a result still below 33 loops (a checkpoint) to the table path.
        // The table path reads a record at 0x592980 + 8*(105*a1*a3 -stuff) via the bytes at U+0x11/U+0x12 and U+0x8C
        // (see the arithmetic), multiplies it into HI by 0xB30F6353, and compares the float at P+0x7FC with the
        // converted sum: 1 when it is below, else 1 when |trunc(P.float at +0x30)| >= 2257, else 0.
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kTypeCheck = 0xAA3540u;  // the value compared with 0x40000
        constexpr uint32_t kCountOf = 0x9B30B0u;    // returns a 16-bit count
        constexpr uint32_t kPairOf = 0x9B3480u;     // takes f12/f13

        // 0xA0CCEC..0xA0CDB0: the table path. Returns the value of v0 it leaves (0 or 1).
        uint64_t thresholdTable(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t unit = GPR_U32(c, s0);
            SET_GPR_ZE32(c, a3, g.read<uint8_t>(unit + 18));
            SET_GPR_S32(c, a2, 0x592980);
            SET_GPR_S32(c, v1, 0xB30F0000);
            SET_GPR_U64(c, v1, GPR_U64(c, v1) | 0x6353u);
            SET_GPR_ZE32(c, a1, g.read<uint8_t>(unit + 17));
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));

            // the record offset: a3 = 105 * a3, a1 = 15 * a1, a0 = 105 * a1, then 8 * a0 + 0x592980 + 256 * a3
            SET_GPR_S32(c, a0, int32_t(SLL32(GPR_U32(c, a3), 4)));
            SET_GPR_S32(c, a3, int32_t(SUB32(GPR_U32(c, a0), GPR_U32(c, a3))));
            SET_GPR_S32(c, a0, int32_t(SLL32(GPR_U32(c, a1), 4)));
            SET_GPR_S32(c, a1, int32_t(SUB32(GPR_U32(c, a0), GPR_U32(c, a1))));
            SET_GPR_S32(c, a0, int32_t(SLL32(GPR_U32(c, a3), 3)));
            SET_GPR_S32(c, a3, int32_t(SUB32(GPR_U32(c, a0), GPR_U32(c, a3))));
            SET_GPR_S32(c, a0, int32_t(SLL32(GPR_U32(c, a1), 3)));
            SET_GPR_S32(c, a0, int32_t(SUB32(GPR_U32(c, a0), GPR_U32(c, a1))));
            SET_GPR_S32(c, a1, int32_t(SLL32(GPR_U32(c, a3), 8)));
            SET_GPR_S32(c, a0, int32_t(SLL32(GPR_U32(c, a0), 3)));
            SET_GPR_S32(c, a1, int32_t(ADD32(GPR_U32(c, a2), GPR_U32(c, a1))));
            SET_GPR_S32(c, a0, int32_t(ADD32(GPR_U32(c, a0), GPR_U32(c, a1))));
            SET_GPR_ZE32(c, a0, g.read<uint8_t>(GPR_U32(c, a0) + 140));
            SET_GPR_U64(c, a0, GPR_U64(c, a0) >> 2); // dsll32 24 / dsrl32 26: the byte's top six bits
            SET_GPR_S32(c, a0, int32_t(ADD32(GPR_U32(c, a0), 148)));
            SET_GPR_S32(c, a0, int32_t(SUB32(0u, GPR_U32(c, a0))));
            SET_GPR_S32(c, a1, int32_t(SLL32(GPR_U32(c, a0), 6)));

            // mult $zero, v1, a1: HI/LO only (no GPR result)
            {
                const int64_t product = int64_t(GPR_S32(c, v1)) * int64_t(GPR_S32(c, a1));
                c->lo = Ps2SignExt32ToU64(uint32_t(product));
                c->hi = Ps2SignExt32ToU64(uint32_t(uint64_t(product) >> 32));
            }
            SET_GPR_S32(c, a0, int32_t(SRL32(GPR_U32(c, a1), 31)));
            SET_GPR_U64(c, v1, c->hi); // mfhi
            c->f[0] = loadF(g, GPR_U32(c, v0) + 2044);
            SET_GPR_S32(c, v1, int32_t(ADD32(GPR_U32(c, v1), GPR_U32(c, a1))));
            SET_GPR_S32(c, v1, int32_t(SRA32(GPR_S32(c, v1), 7)));
            SET_GPR_S32(c, v1, int32_t(ADD32(GPR_U32(c, v1), GPR_U32(c, a0))));
            c->f[1] = floatOf(GPR_U32(c, v1));
            c->f[1] = float(int32_t(bitsOf(c->f[1]))); // cvt.s.w
            if (setCondition(c, c->f[0] < c->f[1]))
                return 1;

            c->f[0] = loadF(g, GPR_U32(c, v0) + 48);
            c->f[0] = truncBits(c->f[0]);
            SET_GPR_U32(c, v0, bitsOf(c->f[0]));
            if (GPR_S32(c, v0) <= 0)
                SET_GPR_S32(c, v0, int32_t(SUB32(0u, GPR_U32(c, v0)))); // negu (blezl)
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 2257);
            return GPR_U64(c, at) == 0 ? 1 : 0;
        }

        Result thresholdBand(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 48;
            if ((sp & 15) || !Guest::isPlainRam(sp, 48))
                return Result::Declined;
            SET_GPR_S32(c, spr, int32_t(sp));
            g.write64(sp + 32, g.reg64(ra));
            g.write128((sp + 16) & ~15u, g.reg128(s1));
            g.write128(sp & ~15u, g.reg128(s0));

            SET_GPR_U64(c, s0, GPR_U64(c, a0)); // the delay slot of the first call
            if (!g.call(kTypeCheck, 0xA0CCB0u))
                return Result::Resumed;

            // 0xA0CCB8: below 0x40000 the answer is 0
            SET_GPR_S32(c, at, 0x40000);
            SET_GPR_U64(c, at, GPR_S64(c, v0) < GPR_S64(c, at));
            bool table = false;
            if (GPR_U64(c, at) == 0)
            {
                SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu))); // delay slot, taken only here
                // 0xA0CCD0: the first count with the two halfwords
                SET_GPR_ZE32(c, a1, g.read<uint16_t>(GPR_U32(c, v0) + 88));
                SET_GPR_ZE32(c, a0, g.read<uint16_t>(GPR_U32(c, s0) + 268)); // delay slot
                if (!g.call(kCountOf, 0xA0CCD4u))
                    return Result::Resumed;

                SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
                SET_GPR_U64(c, at, GPR_S64(c, v0) < 33);
                if (GPR_U64(c, at) != 0)
                {
                    table = true; // 0xA0CCEC
                }
                else
                {
                    // 0xA0CDBC: the pair of 0x9B3480, then the count again
                    SET_GPR_S32(c, v0, 0x590000);
                    SET_GPR_S32(c, s1, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
                    SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x5926ECu));
                    SET_GPR_S32(c, v0, int32_t(SLL32(GPR_U32(c, v0), 2)));
                    SET_GPR_S32(c, v0, int32_t(ADD32(GPR_U32(c, v0), GPR_U32(c, s1))));
                    c->f[12] = loadF(g, GPR_U32(c, v0) + 1148);
                    c->f[13] = loadF(g, GPR_U32(c, v0) + 2940);
                    SET_GPR_U64(c, a0, GPR_U64(c, s0)); // delay slot
                    if (!g.call(kPairOf, 0xA0CDD8u))
                        return Result::Resumed;

                    SET_GPR_ZE32(c, a1, g.read<uint16_t>(GPR_U32(c, s1) + 88));
                    SET_GPR_U64(c, a0, GPR_U64(c, v0)); // delay slot
                    if (!g.call(kCountOf, 0xA0CDE4u))
                        return Result::Resumed;

                    SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
                    SET_GPR_U64(c, at, GPR_S64(c, v0) < 33);
                    if (GPR_U64(c, at) != 0)
                    {
                        if (g.backEdge(0xA0CCECu)) // bnez back to the table path
                            return Result::Resumed;
                        table = true;
                    }
                    else
                    {
                        SET_GPR_U64(c, v0, 0);
                    }
                }
            }
            else
            {
                SET_GPR_U64(c, v0, 0); // the delay slot of the jump to the epilogue
            }

            // the table path ends with its own answer in v0; the other paths have left v0 = 0
            if (table)
                SET_GPR_U64(c, v0, thresholdTable(g));

            SET_GPR_U64(c, ra, g.read<uint64_t>(sp + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>((sp + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp & ~15u));
            SET_GPR_S32(c, spr, int32_t(sp + 48));
            g.ret();
            return Result::Done;
        }

        // ---------------------------------------------------------------------------------------------------------
        // 0xC1F8F0. Pes6Keeper_UpdatePositioningState (name from its calls; role inferred).
        // a0 = the keeper record K (s3), a1 = x (s2), a2 = y (s1). Its state is the halfword at K+0x3A (2, 4 or
        // the value of the tail's dispatch); byte K+0x3E is compared with the byte 0x5926DC; 0xC20350
        // (TestKeeperPositionRange) answers 1 for a keeper in position, which sets K+0x45 to 0x90 and ends.
        // Otherwise two counts from 0x9B30B0 (halfwords K+0xA8 and P+0x58, P = the pointer at gp-0x7DFC) are
        // compared with 49, a third with 22 and the values y < 384 and K+0x114 < 4097 decide the state. The tail
        // computes a clamped threshold from y and the float at 0x591BEC and calls 0xC20600 (DispatchKeeperMovement).
        // ---------------------------------------------------------------------------------------------------------
        constexpr uint32_t kKeeperInPosition = 0xC20350u; // TestKeeperPositionRange
        constexpr uint32_t kCountA = 0x9B30B0u;           // a 16-bit count of the keeper's record (or a second one)
        constexpr uint32_t kKeeperDispatch = 0xC20600u;   // DispatchKeeperMovement
        constexpr uint32_t kSideScale = 0x591BECu;        // the float the threshold is scaled by
        constexpr uint32_t kThirdCall = 0xA09950u;        // a predicate: nonzero repeats the tail's block

        // The return from the function: ra, then the four saved registers.
        Result keeperFinish(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 64));
            SET_GPR_VEC(c, s3, g.read<__m128i>((frame + 48) & ~15u));
            SET_GPR_VEC(c, s2, g.read<__m128i>((frame + 32) & ~15u));
            SET_GPR_VEC(c, s1, g.read<__m128i>((frame + 16) & ~15u));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame & ~15u));
            SET_GPR_S32(c, spr, int32_t(frame + 80));
            g.ret();
            return Result::Done;
        }

        // 0xC1FA28..0xC1FA5C and the tail: the threshold from y (s1) and the float at 0x591BEC, clamped to 0x1100
        // when below 0x20000, then DispatchKeeperMovement(K, x, s0, y).
        Result keeperTail(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            c->f[1] = floatOf(GPR_U32(c, s1)); // mtc1 s1, f1
            SET_GPR_S32(c, v0, 0x590000);
            c->f[0] = loadF(g, kSideScale);
            SET_GPR_S32(c, at, 0x20000);
            c->f[1] = float(int32_t(bitsOf(c->f[1]))); // cvt.s.w
            c->f[0] = ps2::mul(c->f[1], c->f[0]);
            c->f[0] = truncBits(c->f[0]);
            SET_GPR_U32(c, a3, bitsOf(c->f[0]));
            SET_GPR_U64(c, at, GPR_S64(c, a3) < GPR_S64(c, at));
            if (GPR_U64(c, at) != 0)
                SET_GPR_S32(c, a3, 4352); // 0x1100
            SET_GPR_U64(c, a0, GPR_U64(c, s3));
            SET_GPR_U64(c, a1, GPR_U64(c, s2));
            SET_GPR_U64(c, a2, GPR_U64(c, s0));
            SET_GPR_U64(c, t0, GPR_U64(c, s1)); // delay slot
            if (!g.call(kKeeperDispatch, 0xC1FA20u))
                return Result::Resumed;
            return keeperFinish(g, frame);
        }

        // 0xC1FA4C: the state 2, then back to the tail's start through a checkpoint
        Result keeperStateTwo(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, v0, 2);
            g.write<uint16_t>(GPR_U32(c, s3) + 58, uint16_t(GPR_U32(c, v0)));
            if (g.backEdge(0xC1F9E0u))
                return Result::Resumed;
            return keeperTail(g, frame);
        }

        // 0xC1FA30: the state 4, then the checkpoint to the tail
        Result keeperStateFourJump(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, v0, 4);
            g.write<uint16_t>(GPR_U32(c, s3) + 58, uint16_t(GPR_U32(c, v0)));
            if (g.backEdge(0xC1F9E0u))
                return Result::Resumed;
            return keeperTail(g, frame);
        }

        // 0xC1F9D8: the state 4 and the tail (no checkpoint: it falls through)
        Result keeperStateFour(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_S32(c, v0, 4);
            g.write<uint16_t>(GPR_U32(c, s3) + 58, uint16_t(GPR_U32(c, v0)));
            return keeperTail(g, frame);
        }

        // 0xC1FA3C: the predicate; nonzero goes back to the state-4 block through a checkpoint
        Result keeperPredicate(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            if (!g.call(kThirdCall, 0xC1FA3Cu))
                return Result::Resumed;
            if (GPR_U64(c, v0) != 0)
            {
                if (g.backEdge(0xC1F9D8u))
                    return Result::Resumed;
                return keeperStateFour(g, frame);
            }
            return keeperStateTwo(g, frame);
        }

        // 0xC1F990..0xC1F9CC: the third count and the decision on the state
        Result keeperThirdCount(Guest &g, uint32_t frame)
        {
            R5900Context *c = g.ctx();
            SET_GPR_U64(c, a0, GPR_U64(c, s0));
            SET_GPR_U64(c, a1, GPR_U64(c, s2)); // delay slot
            if (!g.call(kCountA, 0xC1F994u))
                return Result::Resumed;

            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 22);
            if (GPR_U64(c, at) == 0)
                return keeperStateFourJump(g, frame);
            SET_GPR_U64(c, v0, GPR_S64(c, s1) < 384 ? 1 : 0); // slti v0, s1, 0x180
            if (GPR_U64(c, v0) != 0)
                return keeperStateFourJump(g, frame);
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, s3) + 276)));
            SET_GPR_U64(c, at, GPR_U64(c, v0) < 4097u);
            if (GPR_U64(c, at) == 0)
                return keeperStateTwo(g, frame);
            SET_GPR_S32(c, v0, 0x590000);
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x591E4Cu));
            if (GPR_U64(c, v0) != 0)
            {
                SET_GPR_U64(c, a0, GPR_U64(c, s3)); // delay slot of the likely branch, taken here
                return keeperPredicate(g, frame);
            }
            return keeperStateFour(g, frame);
        }

        Result keeperPositioning(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t frame = g.sp() - 80;
            if ((frame & 15) || !Guest::isPlainRam(frame, 80))
                return Result::Declined;

            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame + 64, g.reg64(ra));
            g.write128((frame + 48) & ~15u, g.reg128(s3));
            g.write128((frame + 32) & ~15u, g.reg128(s2));
            SET_GPR_U64(c, s3, GPR_U64(c, a0));
            g.write128((frame + 16) & ~15u, g.reg128(s1));
            SET_GPR_U64(c, s2, GPR_U64(c, a1));
            g.write128(frame & ~15u, g.reg128(s0));

            SET_GPR_U64(c, s1, GPR_U64(c, a2)); // delay slot of the bne
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(GPR_U32(c, s3) + 62));
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x5926DCu));
            if (GPR_U64(c, v1) == GPR_U64(c, v0))
            {
                SET_GPR_U64(c, a1, GPR_U64(c, s1));
                SET_GPR_U64(c, a2, 0); // delay slot of the call
                if (!g.call(kKeeperInPosition, 0xC1F928u))
                    return Result::Resumed;
                if (GPR_U64(c, v0) != 0)
                {
                    SET_GPR_S32(c, v1, 0x90);
                    g.write<uint8_t>(GPR_U32(c, s3) + 69, uint8_t(GPR_U32(c, v1)));
                    return keeperFinish(g, frame);
                }
            }

            // 0xC1F944: the first count (K+0xA8) against 49
            SET_GPR_S32(c, v0, int32_t(g.read<uint32_t>(GPR_U32(c, gp) - 0x7DFCu)));
            SET_GPR_ZE32(c, s0, g.read<uint16_t>(GPR_U32(c, s3) + 168));
            SET_GPR_ZE32(c, a1, g.read<uint16_t>(GPR_U32(c, v0) + 88));
            SET_GPR_U64(c, a0, GPR_U64(c, s0)); // delay slot
            if (!g.call(kCountA, 0xC1F950u))
                return Result::Resumed;
            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 49);
            if (GPR_U64(c, at) == 0)
                return keeperThirdCount(g, frame);

            // 0xC1F968: the second count (the same record's +0x58 with s2)
            SET_GPR_U64(c, a0, GPR_U64(c, s0));
            SET_GPR_U64(c, a1, GPR_U64(c, s2)); // delay slot
            if (!g.call(kCountA, 0xC1F96Cu))
                return Result::Resumed;
            SET_GPR_U64(c, v0, GPR_U64(c, v0) & 0xFFFFu);
            SET_GPR_U64(c, at, GPR_S64(c, v0) < 49);
            if (GPR_U64(c, at) == 0)
                return keeperThirdCount(g, frame);
            SET_GPR_S32(c, v0, 2);
            g.write<uint16_t>(GPR_U32(c, s3) + 58, uint16_t(GPR_U32(c, v0))); // delay slot of the jump
            return keeperTail(g, frame);
        }
    }

    void addW26Rewrites()
    {
        auto add26 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w26", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        add26("Pes6Player_BoneProximityCheck", 0xAEFE50, boneProximityCheck, 1u << v0);
        add26("Pes6Player_StepRangePhase", 0xC24B10, stepRangePhase);
        add26("Pes6Player_IntegrateAndMeasureBall", 0x9AD9F0, integrateAndMeasureBall);
        add26("Pes6Player_CheckThresholdBand", 0xA0CCA0, thresholdBand, 1u << v0);
        add26("Pes6Keeper_UpdatePositioningState", 0xC1F8F0, keeperPositioning);
    }
}
