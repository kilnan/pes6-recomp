// Match-flow and AI functions of the match overlay (batch m9). Hand-restructured; the register, stack and cycle
// footprint of the original is reproduced (docs/REWRITE.md §1): calls cost 8 cycles, every backward branch of the
// original (conditional or not) costs 32 and is a checkpoint (PES6_BACK with the loop head).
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

        // The general registers as the original leaves them: a 32-bit result is sign-extended into the low 64 bits,
        // the upper 64 bits are only changed by whole-register moves (movn/movz, lq).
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

        // Prologue/epilogue of the usual frame: ra at raOffset, s0.. as 128-bit just below it, f20.. from sp.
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

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Well-known resident helpers
        constexpr uint32_t kMatchFlowGetState = 0x9E1C90; // (level) -> state byte
        constexpr uint32_t kMatchFlowSetState = 0x9E1CB0; // (level, state)

        // ------------------------------------------------------------------------------------------------------
        // BFE890. Level-3 step of the whistle sequence. Returns 1 when the interruption is to be held/ended
        // (s0), 0 otherwise. State 0 arms a wait of at most two seconds of ticks in 0x591E14, state 1 counts it
        // down, state 2 notices network/cause 3 situations, state 3 goes straight to the end check.
        Result updateWhistleSubstate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kTicksPerSec = 0x591BE4, kWaitMax = 0x5922EA, kWaitLeft = 0x591E14;
            constexpr uint32_t kGameMode = 0x591C09, kCause = 0x5926FE, kCauseExtra = 0x592700;
            constexpr uint32_t kNetFlag = 0xCBD884, kNetKick = 0xCBD880, kNetWait = 0x5E3828, kNetWaitSet = 0x5E382C;

            r.u64(s0, 0);
            PES6_CALL(0x9B4440, 0xBFE8A0);
            if (r(v0))
            {
                // Test two float fields of the object at gp-0x7DFC (+0x10, +0x18) against thresholds, by their
                // absolute truncated value; either one exceeding its limit calls 9B43E0.
                r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                auto exceeds = [&](uint32_t offset, uint32_t limitBits) {
                    c->f[0] = g.read<float>(r.u32(v1) + offset);
                    int32_t t = FPU_CVT_W_S(c->f[0]);
                    if (t <= 0) t = int32_t(0u - uint32_t(t));
                    c->f[1] = FPU_CVT_S_W(t);
                    r.s32(v0, limitBits);
                    c->f[0] = std::bit_cast<float>(limitBits);
                    return r.compare(FPU_C_OLE_S(c->f[0], c->f[1]));
                };
                if (exceeds(0x10, 0x46666400) || exceeds(0x18, 0x461C6400))
                    PES6_CALL(0x9B43E0, 0xBFE94C);
            }

            r.s32(a0, 3);
            PES6_CALL(kMatchFlowGetState, 0xBFE954);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(a2, 3);
            // state 3: end check; 2: kickoff-style wait; 1: countdown; 0: arm the wait; other: end check
            if (r(v1) == 3) goto raiseFlag;
            r.s32(v0, 2);
            if (r(v1) == 2) goto causeCheck;
            r.s32(v0, 1);
            if (r(v1) == 1) goto countdown;
            if (r(v1) != 0)
            {
                r.s32(a0, 3);
                goto pollEnd;
            }

            {
                // state 0: wait = min(previous wait, 2 * ticks per second), remaining = min(remaining, that)
                r.u64(v1, g.read<uint8_t>(kTicksPerSec));
                r.u64(a0, g.read<uint16_t>(kWaitMax));
                r.s32(a1, r.u32(v1) << 1);
                if (!(r.s(a0) < r.s(a1))) r.u64(a0, r(a1));
                g.write<uint16_t>(kWaitMax, uint16_t(r.u32(a0)));
                r.s32(v1, g.read<uint32_t>(kWaitLeft));
                r.u64(v0, r(v1) < r(a1));
                if (r(v0)) SET_GPR_VEC(c, a1, GPR_VEC(c, v1));
                r.s32(v0, 0x590000);
                r.s32(a0, 3);
                g.write<uint32_t>(kWaitLeft, r.u32(a1));
                PES6_CALL(kMatchFlowSetState, 0xBFE9D8);
            }

        countdown:
            r.s32(v0, g.read<uint32_t>(kWaitLeft));
            if (r(v0))
            {
                r.s32(v1, r.u32(v0) - 1);
                r.s32(v0, 0x590000);
                g.write<uint32_t>(kWaitLeft, r.u32(v1));
                PES6_BACK(0xBFEB78, 0xBFE9F0);
            }
            r.s32(v0, g.read<uint32_t>(kWaitLeft));
            if (r(v0)) goto pollEnd0;
            r.s32(v0, g.read<uint32_t>(kNetFlag));
            if (!r(v0))
            {
                // first time through: clear the three sequence flags and raise the net flag
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                g.write<uint8_t>(0x591DB4, 0);
                g.write<uint8_t>(0x591DD0, 0);
                g.write<uint8_t>(0x591F12, 0);
                r.s32(v1, 1);
                r.s32(v0, 0xCC0000);
                g.write<uint32_t>(kNetFlag, r.u32(v1));
                PES6_BACK(0xBFEBA0, 0xBFEA10);
            }
            PES6_CALL(0x9B43E0, 0xBFEA10);
            r.s32(a0, 3);
            PES6_CALL(kMatchFlowSetState, 0xBFEA18);
            goto pollEnd0;

        causeCheck:
            // state 2: in network play (mode 5) go on; else, on cause 3 with a restart kind of 3..6, tell 0xBC5EE0
            r.s32(a1, 5);
            r.u64(v0, g.read<uint8_t>(kGameMode));
            if (r(v0) != r(a1))
            {
                r.u64(v0, g.read<uint8_t>(kCause));
                if (r(v0) != r(a2))
                {
                    r.s32(a0, 3);
                    goto storeState;
                }
                r.s32(v0, 0x590000);
                r.s32(v1, 6);
                r.u64(a0, g.read<uint8_t>(kCauseExtra));
                bool notify = r(a0) == r(v1) || r(a0) == r(a1);
                if (!notify)
                {
                    r.s32(v0, 4);
                    notify = r(a0) == r(v0) || r(a0) == r(a2);
                }
                if (notify)
                {
                    r.s32(a0, 1);
                    PES6_CALL(0xBC5EE0, 0xBFEA8C);
                }
            }
            r.s32(a0, 3);
        storeState:
            PES6_CALL(kMatchFlowSetState, 0xBFEA98);
        raiseFlag:
            r.s32(s0, 1);
        pollEnd0:
            r.s32(a0, 3);
        pollEnd:
            PES6_CALL(kMatchFlowGetState, 0xBFEAA8);
            r.u64(a0, r(v0) & 0xFF);
            PES6_CALL(0xBFB670, 0xBFEAB0);
            r.s32(v1, 46);
            if (r(v0) == r(v1))
            {
                r.s32(a0, 3);
                PES6_CALL(kMatchFlowGetState, 0xBFEBA8);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 1);
                if (r(v1) != r(v0))
                {
                    PES6_BACK(0xBFEBC0, 0xBFEAC8);
                }
                else
                {
                    PES6_CALL(0xBFAD70, 0xBFEBC8);
                    if (r(v0))
                        r.s32(s0, 1);
                    PES6_BACK(r(v0) ? 0xBFEBD8 : 0xBFEBD0, 0xBFEAC8);
                }
            }
            else
            {
                r.s32(s0, 1);
            }

            // end check: only when the flag is raised and the game is in network mode
            if (r(s0))
            {
                r.s32(v1, 5);
                r.u64(v0, g.read<uint8_t>(kGameMode));
                if (r(v0) == r(v1))
                {
                    PES6_CALL(0xB29E20, 0xBFEAE4);
                    if (r(v0))
                    {
                        r.s32(v0, g.read<uint32_t>(kNetWait));
                        if (r(v0))
                        {
                            r.s32(v1, 1);
                            r.s32(v0, 0x5E0000);
                            g.write<uint32_t>(kNetWaitSet, r.u32(v1));
                            PES6_BACK(0xBFEBE8, 0xBFEB04);
                        }
                        bool raiseKick = false;
                        PES6_CALL(0xB29B10, 0xBFEB04);
                        if (r(v0))
                        {
                            r.s32(v1, 1);
                            raiseKick = true;
                        }
                        else
                        {
                            PES6_CALL(0xB29B50, 0xBFEBF0);
                            if (!r(v0))
                            {
                                PES6_BACK(0xBFEBF8, 0xBFEB20);
                            }
                            else
                            {
                                r.s32(v1, 1);
                                PES6_BACK(0xBFEC00, 0xBFEB18);
                                raiseKick = true;
                            }
                        }
                        if (raiseKick)
                        {
                            r.s32(v0, 0xCC0000);
                            g.write<uint32_t>(kNetKick, r.u32(v1));
                        }
                    }
                }
            }

            // finish: the cause byte is read before asking the level-3 state; in state 1 with cause 4 call BFE750
            r.s32(v0, 0x590000);
            r.u64(s1, g.read<uint8_t>(kCause));
            r.s32(a0, 3);
            PES6_CALL(kMatchFlowGetState, 0xBFEB28);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 1);
            if (r(v1) != r(v0))
            {
                r.u64(v0, r(s0));
            }
            else
            {
                r.s32(v0, 4);
                if (r(s1) == r(v0)) PES6_CALL(0xBFE750, 0xBFEB5C);
                r.u64(v0, r(s0));
            }
            return frame.restoreAndReturn(0xBFEC14);
        }

        // The HI/LO pair after a 32x32 multiply: each half sign-extended from 32 bits.
        inline uint64_t sext32(uint32_t v) { return uint64_t(int64_t(int32_t(v))); }
        inline void setHiLo(R5900Context *c, uint64_t product) { c->lo = sext32(uint32_t(product)); c->hi = sext32(uint32_t(product >> 32)); }
        inline void setHiLo1(R5900Context *c, uint64_t product) { c->lo1 = sext32(uint32_t(product)); c->hi1 = sext32(uint32_t(product >> 32)); }

        // ------------------------------------------------------------------------------------------------------
        // C5E780. Scans the 11 match players that start at the slot of the actor (a0: byte 0 = player id, 0xFF
        // -> slot 1, else id % 23; table 0x58E5B0, stride 0x240) and decides whether the pass/run is blocked.
        // Per slot: a young (< 0x2A68640) or "time-scaled age < 2560" test, then, when the heading is within
        // 0x2000 of the target (0x9B3070) and the slot's value (+0x1C) exceeds half of (6400 - 12 * +0x5C), or
        // when the slot is not recent (+0x124 < 0x900000), or when a squared-distance product exceeds +0x110, the
        // result is "blocked" (s7 = 1) and the scan stops. Returns 1 when: no blocker flag at 0x591EFD + side,
        // actor type (+0x10) < 10 and s7 != 0.
        // The 64-bit squared distances and the product by (s0 / 8448) are built from 32-bit multiplies exactly as
        // the compiler emitted them; their HI/LO, HI1/LO1 and pextlw leftovers are part of the contract.
        Result scanSlotsForBlocker(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 144, 128, 8, 0};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kBallOwner = 0x591E4C, kSideFlags = 0x591EFD, kSlotTable = 0x58E5B0, kSlotStride = 576;

            // actor argument and the slot where the scan starts
            r.u64(s6, r(a0));
            r.u64(a0, g.read<uint8_t>(r.u32(a0)));
            r.u64(s7, 0);
            PES6_CALL(0xAFBA70, 0xC5E7B0);
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 255);
            if (r(v1) == r(v0))
            {
                r.s32(a1, 1);
            }
            else
            {
                r.u64(a0, g.read<uint8_t>(r.u32(s6)));
                PES6_CALL(0xAFBA70, 0xC5E7C8);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 23);
                c->lo = sext32(r.u32(v1) / 23);
                c->hi = sext32(r.u32(v1) % 23);
                r.u64(a1, c->hi);
            }
            r.s32(v1, r.u32(a1) << 3);
            r.s32(v0, 0x590000);
            r.s32(v1, r.u32(v1) + r.u32(a1));
            r.s32(v0, r.u32(v0) - 0x1A50); // = kSlotTable
            r.s32(v1, r.u32(v1) << 6);     // = slot * 576
            r.u64(s3, 0);
            r.s32(s4, r.u32(v0) + r.u32(v1));

            for (;;)
            {
                // cheap pre-test: a3 = 1 when the slot's timer (+0x124) is below 0x2A68640, else a3 = (aged value < 2560)
                r.u64(v1, g.read<uint32_t>(r.u32(s4) + 292));
                r.s32(v0, 0x2A68640);
                r.u64(a3, r(v1) < r(v0));
                if (!r(a3))
                {
                    r.u64(a2, g.read<uint8_t>(r.u32(s4) + 19));
                    r.s32(v0, 0x45200000);
                    c->f[0] = std::bit_cast<float>(r.u32(v0)); // 2560.0
                    r.s32(v1, int32_t(int16_t(g.read<uint16_t>(r.u32(s4) + 20))));
                    r.s32(a1, 0x591E00);
                    c->f[2] = g.read<float>(r.u32(s4) + 224);
                    r.u64(v0, r(a2) ^ 1);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(a1) + r.u32(v0));
                    c->f[3] = g.read<float>(r.u32(v0) + 144);
                    c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                    c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
                    c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                    r.s32(a3, r.compare(FPU_C_OLT_S(c->f[1], c->f[0])) ? 1 : 0);
                }
                r.u64(v0, r(a3) != 0 ? 1 : 0);
                if (r(v0))
                {
                    // heading test: 9B3070(+0x28 of the slot, +0x120) < 0x2000
                    r.u64(a0, g.read<uint16_t>(r.u32(s4) + 40));
                    r.u64(a1, g.read<uint16_t>(r.u32(s4) + 288));
                    PES6_CALL(0x9B3070, 0xC5EA50);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 8192 ? 1 : 0);
                    PES6_BACK(0xC5EA5C, 0xC5E878);
                }
                r.u64(s2, r(v0) != 0 ? 1 : 0);
                if (r(s2))
                {
                    // half of (6400 - 12 * (+0x5C)), rounded toward zero, against the slot's +0x1C
                    r.u64(a1, g.read<uint8_t>(r.u32(s4) + 92));
                    r.s32(v0, 6400);
                    r.s32(v1, r.u32(a1) << 1);
                    r.s32(v1, r.u32(v1) + r.u32(a1));
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.s32(v1, int32_t(r.u32(v0)) >> 1);
                    if (int32_t(r.u32(v0)) < 0)
                    {
                        r.s32(v0, r.u32(v0) + 1);
                        r.s32(v1, int32_t(r.u32(v0)) >> 1);
                    }
                    r.s32(v0, g.read<uint32_t>(r.u32(s4) + 28));
                    r.u64(s2, r.s(v1) < r.s(v0) ? 1 : 0);
                }

                // Offsets of the slot from the target, scaled to whole units: dx in v0, dz in v1, then
                // dx^2 + dz^2 kept as 32-bit (s0) and, from the two 11F248 conversions, as 64-bit values.
                r.s32(v1, int32_t(int16_t(g.read<uint16_t>(r.u32(s4) + 20))));
                r.s32(a1, g.read<uint32_t>(r.u32(gp) - 0x7DFC));
                r.s32(v0, 0x46526400);
                r.u64(a3, g.read<uint32_t>(r.u32(s4) + 292));
                r.s32(a2, 0x900000);
                c->f[3] = std::bit_cast<float>(r.u32(v0));
                c->f[0] = 0.0f;
                c->f[4] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                c->f[1] = g.read<float>(r.u32(a1) + 24);
                r.u64(s1, r(a3) < r(a2) ? 1 : 0);
                c->f[2] = g.read<float>(r.u32(a1) + 16);
                c->f[3] = FPU_MUL_S(c->f[3], c->f[4]);
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
                c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[2]));
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(v0, std::bit_cast<uint32_t>(c->f[1]));
                r.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                const int64_t dxSquared = int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(v0)); // mult
                setHiLo(c, uint64_t(dxSquared));
                r.s32(v0, uint32_t(dxSquared));
                c->f[12] = g.read<float>(r.u32(s4) + 240);
                {
                    // delay slot: maddu s0 = (HI:LO) + v1 * v1
                    const uint64_t sum = Ps2HiLoToU64(c->hi, c->lo) + uint64_t(r.u32(v1)) * r.u32(v1);
                    setHiLo(c, sum);
                    r.s32(s0, uint32_t(sum));
                }
                PES6_CALL(0x11F248, 0xC5E910);

                // 64-bit square of the first conversion result (lo*lo unsigned, 2*hi*lo in the upper word)
                {
                    const uint64_t x = r(v0);
                    const uint32_t xl = uint32_t(x);
                    const int32_t xh = int32_t(x >> 32);
                    r.u64(a2, sext32(xl));
                    const uint64_t lowProduct = uint64_t(xl) * xl; // multu
                    setHiLo(c, lowProduct);
                    r.s32(a1, uint32_t(lowProduct));
                    r.u64(v1, c->hi);
                    r.u64(v0, sext32(uint32_t(xh)));
                    SET_GPR_VEC(c, a1, PS2_PEXTLW(GPR_VEC(c, v1), GPR_VEC(c, a1)));
                    const uint64_t cross = uint64_t(int64_t(xh) * int32_t(xl)); // mult1, then mult: the same product
                    setHiLo1(c, cross);
                    r.s32(v1, uint32_t(cross));
                    setHiLo(c, cross);
                    r.s32(v0, uint32_t(cross));
                    c->f[12] = g.read<float>(r.u32(s4) + 248);
                    r.u64(v0, r(v1) + r(v0));
                    r.u64(v0, r(v0) << 32);
                    r.u64(s5, r(v0) + r(a1));
                }
                PES6_CALL(0x11F248, 0xC5E944);

                // the same for the second conversion (dest registers differ), then total = dx^2 + dz^2 as 64-bit,
                // times (s0 / 8448) (division by the multiplicative inverse 0x3E0F83E1, shift 11)
                {
                    const uint64_t x = r(v0);
                    const uint32_t xl = uint32_t(x);
                    const int32_t xh = int32_t(x >> 32);
                    r.u64(a3, sext32(xl));
                    const uint64_t lowProduct = uint64_t(xl) * xl;
                    setHiLo(c, lowProduct);
                    r.s32(a1, uint32_t(lowProduct));
                    r.u64(v1, c->hi);
                    r.u64(v0, sext32(uint32_t(xh)));
                    SET_GPR_VEC(c, a2, PS2_PEXTLW(GPR_VEC(c, v1), GPR_VEC(c, a1)));
                    const uint64_t cross = uint64_t(int64_t(xh) * int32_t(xl));
                    setHiLo1(c, cross);
                    r.s32(a1, uint32_t(cross));
                    setHiLo(c, cross);
                    r.s32(v1, uint32_t(cross));
                    r.s32(v0, 0x3E0F83E1);
                    r.u64(v1, r(a1) + r(v1));
                    r.u64(v1, r(v1) << 32);
                    r.u64(a2, r(v1) + r(a2));
                    // s0 / 8448 through the high word of v0 * s0
                    setHiLo(c, uint64_t(int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(s0))));
                    r.s32(a1, r.u32(s0) >> 31);
                    r.u64(v1, c->hi);
                    r.u64(v0, r(s5) + r(a2)); // total squared distance
                    r.u64(a2, sext32(uint32_t(r(v0))));
                    r.s32(v1, int32_t(r.u32(v1)) >> 11);
                    r.s32(v1, r.u32(v1) + r.u32(a1));
                    r.u64(t1, sext32(r.u32(v1)));
                    // total * quotient, 64-bit
                    const uint64_t lowProduct2 = uint64_t(r.u32(t1)) * r.u32(a2); // multu1
                    setHiLo1(c, lowProduct2);
                    r.s32(a1, uint32_t(lowProduct2));
                    r.u64(v1, c->hi);
                    r.u64(v0, uint64_t(r.s(v0) >> 32));
                    SET_GPR_VEC(c, t0, PS2_PEXTLW(GPR_VEC(c, v1), GPR_VEC(c, a1)));
                    const uint64_t cross2 = uint64_t(int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(t1))); // mult
                    setHiLo(c, cross2);
                    r.s32(a3, uint32_t(cross2));
                    r.u64(v0, uint64_t(r.s(t1) >> 32));
                    const uint64_t cross3 = uint64_t(int64_t(int32_t(r.u32(a2))) * int32_t(r.u32(v0))); // mult1
                    setHiLo1(c, cross3);
                    r.s32(a2, uint32_t(cross3));
                    r.u64(a1, g.read<uint32_t>(r.u32(s4) + 272));
                    r.s32(v0, 0x590000);
                    r.u64(a2, r(a3) + r(a2));
                    r.u64(a2, r(a2) << 32);
                    r.u64(v1, g.read<uint8_t>(r.u32(s4)));
                    r.u64(a2, r(a2) + r(t0));
                    r.u64(v0, g.read<uint8_t>(kBallOwner));
                    r.u64(a1, r(a1) < r(a2) ? 1 : 0); // limit (+0x110) below the weighted distance
                }

                if (r(v1) != r(v0))
                {
                    // the slot belongs to someone else than the ball owner: any hit stops the scan
                    if (r(s2) || r(s1) || r(a1))
                    {
                        r.s32(s7, 1);
                        PES6_BACK(0xC5EA80, 0xC5EA00);
                        break;
                    }
                    PES6_BACK(0xC5EA78, 0xC5E9F0);
                }
                r.s32(s3, r.u32(s3) + 1);
                r.u64(v0, r.s(s3) < 11 ? 1 : 0);
                r.s32(s4, r.u32(s4) + kSlotStride);
                if (!r(v0)) break;
                PES6_BACK(0xC5E9F8, 0xC5E7FC);
            }

            // verdict: nothing flagged for the actor's side, actor type below 10, and a blocker was found
            r.u64(v1, g.read<uint8_t>(r.u32(s6) + 19));
            r.s32(v0, 0x590000);
            r.s32(v0, r.u32(v0) + 7933);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.u64(v0, g.read<uint8_t>(r.u32(v0)));
            bool verdict = false;
            if (!r(v0))
            {
                r.u64(v0, g.read<uint8_t>(r.u32(s6) + 16));
                r.u64(at, r.s(v0) < 10 ? 1 : 0);
                if (!r(at))
                {
                    r.s32(v0, 1);
                }
                else
                {
                    r.u64(v0, r(s7) != 0 ? 1 : 0);
                    r.u64(v0, r(v0) ^ 1);
                }
                verdict = !r(v0);
            }
            if (verdict) r.s32(v0, 1);
            else r.u64(v0, 0);
            return frame.restoreAndReturn(0xC5EAA8);
        }

        // ------------------------------------------------------------------------------------------------------
        // AA3980. Turn-in-place clip update of an actor (a0): the node linked at +4 plays turn clip 277, 279 or
        // 281 (its clip id at link+0x30). a1 = target heading, a2 = current heading. Too close to the point where
        // the speed limit applies (4352 - 12 * +0x5C below +0x1C) hands over to 0xAA8B90. Otherwise the two
        // heading distances (9B30B0) select the clip class by the clamped distance (<33 = 279, >=97 = 277, else
        // 281), the clip is restarted (209540/209A00) when it is not the right one, and the heading/blend fields
        // (+0x26, +0x28, link+0x2D) are set before the final 97C490(actor, a1, a2, 512).
        Result updateTurnClip(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            const auto link = [&] { return g.read<uint32_t>(r.u32(s4) + 4); };
            // link speed = 1.4 * *(float *)*(gp-32420) stored at link+0x28
            const auto dampLinkSpeed = [&] {
                r.s32(v1, g.read<uint32_t>(r.u32(gp) - 32420));
                c->f[1] = std::bit_cast<float>(0x3FB33333u);
                r.s32(v0, link());
                c->f[0] = g.read<float>(r.u32(v1));
                c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                g.write<float>(r.u32(v0) + 40, c->f[0]);
            };

            r.s32(v0, 4352);
            r.u64(s4, r(a0));
            r.u64(s3, r(a1));
            r.u64(t0, g.read<uint8_t>(r.u32(a0) + 92));
            r.s32(v1, g.read<uint32_t>(r.u32(a0) + 28));
            r.s32(a3, r.u32(t0) << 1);
            r.s32(a3, r.u32(a3) + r.u32(t0));
            r.s32(a3, r.u32(a3) << 2);
            r.s32(v0, r.u32(v0) - r.u32(a3));
            r.u64(at, r.s(v0) < r.s(v1) ? 1 : 0);
            r.u64(s2, r(a2));
            if (r(at))
            {
                r.s32(v0, 3840);
                r.s32(t0, 256);
                r.s32(a3, r.u32(v0) - r.u32(a3));
                PES6_CALL(0xAA8B90, 0xAA3BA0);
                return frame.restoreAndReturn(0xAA3CDC);
            }

            // heading distances: s1 = |target - current|-style distance, s0 = distance from the actor's own angle
            r.u64(a0, r(s3));
            r.u64(a1, r(s2));
            PES6_CALL(0x9B30B0, 0xAA39D0);
            r.u64(a1, g.read<uint16_t>(r.u32(s4) + 40));
            r.u64(s1, r(v0) & 0xFFFF);
            r.u64(a0, r(s2));
            PES6_CALL(0x9B30B0, 0xAA39E0);
            r.s32(a0, link());
            r.u64(s0, r(v0) & 0xFFFF);
            r.s32(v0, 277);
            r.u64(a2, g.read<uint16_t>(r.u32(a0) + 48));
            r.u64(a3, 0);

            // The clamp of s1 depends on the clip playing now; a3 = 1 once a clip of the family was seen.
            if (r(a2) == r(v0)) // clip 277: distances from 92 up are pulled to 97
            {
                r.u64(v0, r(s1) & 0xFFFF);
                r.u64(v0, r.s(v0) < 92 ? 1 : 0);
                if (!r(v0)) r.u64(s1, 97);
                r.s32(a3, 1);
            }
            else
            {
                r.s32(v0, 281);
                if (r(a2) == r(v0)) // clip 281: [28,33) -> 33, [96,101) -> 95
                {
                    r.u64(v1, r(s1) & 0xFFFF);
                    r.u64(at, r.s(v1) < 33 ? 1 : 0);
                    r.s32(a3, 1);
                    bool pulledTo33 = false;
                    if (r(at))
                    {
                        r.u64(v0, r.s(v1) < 28 ? 1 : 0);
                        if (!r(v0))
                        {
                            r.u64(s1, 33);
                            pulledTo33 = true;
                        }
                    }
                    if (!pulledTo33)
                    {
                        r.u64(v0, r.s(v1) < 96 ? 1 : 0);
                        if (!r(v0))
                        {
                            r.u64(at, r.s(v1) < 101 ? 1 : 0);
                            if (r(at)) r.u64(s1, 95);
                        }
                    }
                }
                else
                {
                    r.s32(v0, 279);
                    if (r(a2) == r(v0)) // clip 279: below 37 pulled to 31
                    {
                        r.u64(v0, r(s1) & 0xFFFF);
                        r.u64(at, r.s(v0) < 37 ? 1 : 0);
                        if (r(at)) r.u64(s1, 31);
                        r.s32(a3, 1);
                    }
                }
            }

            // clip class from the clamped distance
            r.u64(v0, r(s1) & 0xFFFF);
            r.u64(at, r.s(v0) < 97 ? 1 : 0);
            if (!r(at))
            {
                // far: wants clip 277
                r.s32(a1, 277);
                if (r(a2) == r(a1))
                {
                    PES6_BACK(0xAA3BB0, 0xAA3B7C);
                    goto finalCall;
                }
                if (r(a3))
                {
                    PES6_CALL(0x207920, 0xAA3BC0);
                    r.s32(a0, link());
                    r.u64(a2, r(v0));
                    r.s32(a1, 277);
                    PES6_CALL(0x209540, 0xAA3BD0);
                    r.u64(a1, g.read<uint16_t>(r.u32(s4) + 38));
                }
                else
                {
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAA3BE0);
                    r.u64(a1, g.read<uint16_t>(r.u32(s4) + 38));
                }
                r.u64(v0, r(s3) & 0xFFFF);
                r.s32(v0, r.u32(v0) + 32767);
                r.s32(a2, 4096);
                r.s32(v0, r.u32(v0) + 1);
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_CALL(0x9B3220, 0xAA3BFC);
                g.write<uint16_t>(r.u32(s4) + 38, uint16_t(r.u32(v0)));
                dampLinkSpeed();
                r.s32(a0, link());
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xAA3C2C);
                PES6_BACK(0xAA3C34, 0xAA3B7C);
                goto finalCall;
            }
            r.u64(at, r.s(v0) < 33 ? 1 : 0);
            if (r(at))
            {
                // near: wants clip 279
                r.s32(a1, 279);
                if (r(a2) != r(a1))
                {
                    if (r(a3))
                    {
                        PES6_CALL(0x207920, 0xAA3B48);
                        r.s32(a0, link());
                        r.u64(a2, r(v0));
                        r.s32(a1, 279);
                        PES6_CALL(0x209540, 0xAA3B58);
                        r.s32(a0, link());
                    }
                    else
                    {
                        r.u64(a2, 0);
                        PES6_CALL(0x209A00, 0xAA3B68);
                        r.s32(a0, link());
                    }
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAA3B78);
                }
                goto finalCall;
            }
            r.s32(a1, 281);
            if (r(a2) == r(a1))
            {
                // already playing 281: blend towards the turn direction, restart as 277 when the side flipped
                r.u64(a2, g.read<uint8_t>(r.u32(a0) + 45));
                r.u64(a3, r(s2) & 0xFFFF);
                r.u64(v0, r(s3) & 0xFFFF);
                r.s32(v1, 0x10000);
                r.s32(a1, r.u32(v0) - r.u32(a3));
                r.s32(v1, r.u32(a1) + r.u32(v1));
                r.s32(v0, 0x8001);
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(v0, r.s(v1) < r.s(v0) ? 1 : 0);
                if (r(a2) != r(v0))
                {
                    r.s32(v0, r.u32(a3) + 32767);
                    r.s32(v0, r.u32(v0) + 1);
                    r.u64(s3, r(v0) & 0xFFFF);
                    PES6_CALL(0x207920, 0xAA3AEC);
                    r.s32(a0, link());
                    r.u64(a2, r(v0));
                    r.s32(a1, 277);
                    PES6_CALL(0x209540, 0xAA3AFC);
                    dampLinkSpeed();
                    r.s32(a0, link());
                    r.s32(a1, 8);
                    PES6_CALL(0x207390, 0xAA3B28);
                }
                goto finalCall;
            }
            {
                // another clip is playing: start 281 and aim at the target heading
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAA3C3C);
                r.u64(a0, g.read<uint16_t>(r.u32(s4) + 40));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAA3C48);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 48 ? 1 : 0);
                if (!r(at))
                {
                    g.write<uint16_t>(r.u32(s4) + 40, uint16_t(r.u32(s3)));
                    g.write<uint32_t>(r.u32(s4) + 28, 0);
                    PES6_BACK(0xAA3CBC, 0xAA3C60);
                }
                r.u64(v0, r(s2) & 0xFFFF);
                r.u64(a3, r(s3) & 0xFFFF);
                r.s32(v1, r.u32(a3) - r.u32(v0));
                r.s32(a0, link());
                r.s32(v0, 0x10000);
                r.s32(v1, r.u32(v1) + r.u32(v0));
                r.s32(v0, 0x8001);
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(a2, r.s(v1) < r.s(v0) ? 1 : 0);
                r.s32(v1, 1);
                r.s32(v0, uint32_t(-1));
                g.write<uint8_t>(r.u32(a0) + 45, uint8_t(r.u32(a2)));
                r.s32(a0, link());
                r.u64(a0, g.read<uint8_t>(r.u32(a0) + 45));
                if (r(a0)) SET_GPR_VEC(c, v1, GPR_VEC(c, v0));
                r.s32(v0, r.u32(v1) << 14);
                r.s32(v0, r.u32(a3) + r.u32(v0));
                g.write<uint16_t>(r.u32(s4) + 38, uint16_t(r.u32(v0)));
                r.s32(a0, link());
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xAA3CAC);
                PES6_BACK(0xAA3CB4, 0xAA3B7C);
            }

        finalCall:
            r.u64(a0, r(s4));
            r.u64(a1, r(s3));
            r.u64(a2, r(s0));
            r.s32(a3, 512);
            PES6_CALL(0x97C490, 0xAA3B88);
            return frame.restoreAndReturn(0xAA3CDC);
        }

        // ------------------------------------------------------------------------------------------------------
        // A08ED0. Mid-point of a player's body anchor for a motion class (a1: the class/bone group, a0: the
        // player, a2: out vec3). The class is mapped to a pair (a1 = anchor, s0 = second anchor, 255 = none).
        // Each anchor's position is produced by 0x27CF60 (classes 12/16/21, from a local vec3 template) or
        // 0x27D0B0 into the globals 0x591E6C..0x591E74, looked up through the byte table at 0xCA A5C0 + 2*class.
        // Result = (anchor + second anchor) / 2, with the second anchor cached per player in 0x5924BC..0x5924C9.
        Result bodyAnchorMidpoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 112, 64, 3, 3};
            if (!frame.enter()) return Result::Declined;
            constexpr uint32_t kTemplates = 0xC9A500, kAnchorX = 0x591E6C, kAnchorY = 0x591E70, kAnchorZ = 0x591E74;
            constexpr uint32_t kCachePlayer = 0x5924C8, kCacheClass = 0x5924C9, kCacheVec = 0x5924BC, kClassTable = 0xCB0000 - 23104;
            const uint32_t sp = g.sp();
            const uint32_t localA = sp + 96, localB = sp + 80;

            r.u64(s2, r(a0));
            r.u64(s1, r(a2));
            // two local vec3 templates (24 bytes of constants), copied to the stack
            c->f[5] = g.read<float>(kTemplates);
            c->f[4] = g.read<float>(kTemplates + 4);
            g.write<float>(localA, c->f[5]);
            c->f[3] = g.read<float>(kTemplates + 8);
            g.write<float>(localA + 4, c->f[4]);
            c->f[2] = g.read<float>(kTemplates + 16);
            g.write<float>(localA + 8, c->f[3]);
            c->f[1] = g.read<float>(kTemplates + 20);
            g.write<float>(localB, c->f[2]);
            c->f[0] = g.read<float>(kTemplates + 24);
            g.write<float>(localB + 4, c->f[1]);
            g.write<float>(localB + 8, c->f[0]);

            // class pair
            const uint32_t cls = r.u32(a1);
            struct Pair { uint32_t first, second; };
            Pair pair{cls, 255};
            switch (cls)
            {
            case 22: pair = {21, 19}; break;
            case 20: pair = {18, 19}; break;
            case 17: pair = {16, 14}; break;
            case 15: pair = {13, 14}; break;
            case 10: pair = {9, 7}; break;
            case 8: pair = {6, 7}; break;
            case 5: pair = {4, 2}; break;
            case 3: pair = {1, 2}; break;
            default: break;
            }
            r.s32(a1, pair.first);
            r.s32(s0, pair.second);
            {
                // v0 keeps the last constant tested by the chain; it is overwritten by the first lookup below
                const uint32_t last = cls == 22 ? 22 : cls == 20 ? 20 : cls == 17 ? 17 : cls == 15 ? 15 : cls == 10 ? 10 : cls == 8 ? 8 : cls == 5 ? 5 : 3;
                r.s32(v0, last);
            }

            // Anchor lookup of class `idxReg`: classes 21/16 use the template B, 12 the template A, the rest 27D0B0.
            // Returns false when the scheduler stopped (the original resumes after the call).
            const auto lookup = [&](int idxReg, uint32_t siteB, uint32_t siteA, uint32_t siteOther) -> bool {
                const uint32_t idx = r.u32(idxReg);
                uint32_t target, site;
                if (idx == 21 || idx == 16 || idx == 12)
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v1, idx << 1);
                    r.s32(v0, r.u32(v0) - 23104);
                    r.u64(a0, r(s2));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(a1, g.read<uint8_t>(r.u32(v0)));
                    r.s32(a2, idx == 12 ? localA : localB);
                    target = 0x27CF60;
                    site = idx == 12 ? siteA : siteB;
                }
                else
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v1, idx << 1);
                    r.s32(v0, r.u32(v0) - 23104);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(a1, g.read<uint8_t>(r.u32(v0)));
                    r.u64(a0, r(s2));
                    target = 0x27D0B0;
                    site = siteOther;
                }
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            };

            if (!lookup(a1, 0xA09050, 0xA09028, 0xA09070)) return Result::Resumed;
            (void)kClassTable;

            // first anchor into f20..f22 (caller-saved by the frame); the globals hold what the lookup produced
            r.s32(v1, 0x590000);
            r.s32(a0, 0x590000);
            c->f[20] = g.read<float>(kAnchorX);
            c->f[21] = g.read<float>(kAnchorY);
            r.s32(v1, 0x590000);
            r.s32(a0, 255);
            c->f[22] = g.read<float>(kAnchorZ);
            if (r(s0) != r(a0))
            {
                r.s32(v1, 0x590000);
                r.u64(a0, g.read<uint8_t>(r.u32(s2)));
                r.u64(v1, g.read<uint8_t>(kCachePlayer));
                if (r(v1) == r(a0) && (r.u64(v1, g.read<uint8_t>(kCacheClass)), r(v1) == r(s0)))
                {
                    // same player and class as last time: reuse the cached second anchor
                    r.s32(v1, 0x590000);
                    r.s32(a0, 0x590000);
                    c->f[2] = g.read<float>(kCacheVec);
                    r.s32(a2, 0x590000);
                    c->f[0] = g.read<float>(kCacheVec + 8);
                    r.s32(a1, 0x590000);
                    r.s32(v1, 0x590000);
                    c->f[1] = g.read<float>(kCacheVec + 4);
                    g.write<float>(kAnchorX, c->f[2]);
                    r.s32(v1, 0x590000);
                    g.write<float>(kAnchorY, c->f[1]);
                    g.write<float>(kAnchorZ, c->f[0]);
                }
                else
                {
                    if (!lookup(s0, 0xA0915C, 0xA09134, 0xA0917C)) return Result::Resumed;
                    // remember it for the next call
                    r.s32(v1, 0x590000);
                    r.u64(t0, g.read<uint8_t>(r.u32(s2)));
                    c->f[2] = g.read<float>(kAnchorX);
                    r.s32(a3, 0x590000);
                    r.s32(a2, 0x590000);
                    r.s32(a1, 0x590000);
                    r.s32(a0, 0x590000);
                    g.write<uint8_t>(kCachePlayer, uint8_t(r.u32(t0)));
                    r.s32(v1, 0x590000);
                    g.write<uint8_t>(kCacheClass, uint8_t(r.u32(s0)));
                    c->f[1] = g.read<float>(kAnchorY);
                    g.write<float>(kCacheVec, c->f[2]);
                    r.s32(v1, 0x590000);
                    c->f[0] = g.read<float>(kAnchorZ);
                    g.write<float>(kCacheVec + 4, c->f[1]);
                    r.s32(v1, 0x590000);
                    g.write<float>(kCacheVec + 8, c->f[0]);
                }
                // midpoint of the two anchors
                r.s32(v1, 0x590000);
                r.s32(a0, 0x590000);
                c->f[3] = g.read<float>(kAnchorX);
                r.s32(a1, 0x40000000);
                c->f[1] = g.read<float>(kAnchorY);
                c->f[2] = std::bit_cast<float>(r.u32(a1)); // 2.0
                r.s32(v1, 0x590000);
                c->f[0] = g.read<float>(kAnchorZ);
                c->f[3] = FPU_ADD_S(c->f[20], c->f[3]);
                c->f[1] = FPU_ADD_S(c->f[21], c->f[1]);
                c->f[0] = FPU_ADD_S(c->f[22], c->f[0]);
                if (c->f[2] == 0.0f) c->fcr31 |= 0x100000;
                c->f[20] = FPU_DIV_S(c->f[3], c->f[2]);
                if (c->f[2] == 0.0f) c->fcr31 |= 0x100000;
                c->f[21] = FPU_DIV_S(c->f[1], c->f[2]);
                if (c->f[2] == 0.0f) c->fcr31 |= 0x100000;
                c->f[22] = FPU_DIV_S(c->f[0], c->f[2]);
            }
            g.write<float>(r.u32(s1), c->f[20]);
            g.write<float>(r.u32(s1) + 4, c->f[21]);
            g.write<float>(r.u32(s1) + 8, c->f[22]);
            return frame.restoreAndReturn(0xA09228);
        }

        // ------------------------------------------------------------------------------------------------------
        // BBADF0. Brings a restart-taker (a0: context, +0 = the player node, +4 = the action link whose byte +0x4C
        // is the action id) back inside the pitch. When two checks (B35890, called with flag and with its
        // opposite) disagree, the player's position (+0x6C, +0x70) is pushed to the anchor (+0xE0, +0xE8) plus a
        // 1280-long polar step at the heading from his table angle (+0x128 + id*2, minus/plus 16384) until it is
        // within the pitch bounds (|x| < 13465.0, |z| < 8729.0-ish), looking each time at the distance (9B33A0).
        // Close enough (< 0x40001): the action id becomes 47 and the facing (+0x18) is chosen by jump table
        // 0xCB15D0; far: BA87B0/BD8300 gate the same choice through table 0xCB14E0.
        Result clampToPitchEdge(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            const auto node = [&] { return g.read<uint32_t>(r.u32(s2)); };
            const auto link = [&] { return g.read<uint32_t>(r.u32(s2) + 4); };
            // facing set by a jump-table entry: the target block stores a halfword at node+0x18
            const auto facingFor = [&](uint32_t target, uint32_t b0, uint32_t b1, uint32_t b2, uint32_t b3) -> int {
                if (target == b0) return 110;
                if (target == b1) return 112;
                if (target == b2) return 115;
                if (target == b3) return 119;
                return 0; // the "do nothing" target
            };

            r.s32(v0, g.read<uint32_t>(r.u32(a0)));
            c->f[12] = g.read<float>(r.u32(v0) + 108);
            c->f[13] = g.read<float>(r.u32(v0) + 112);
            r.u64(s2, r(a0));
            PES6_CALL(0xBD3CF0, 0xBBAE10);
            r.s32(v1, node());
            r.u64(a0, r(s2));
            r.s32(a2, 512);
            r.u64(v0, g.read<uint8_t>(r.u32(v1) + 19));
            r.u64(a1, g.read<uint16_t>(r.u32(v1) + 38));
            r.u64(a3, r(v0) ^ 1);
            PES6_CALL(0xB35890, 0xBBAE2C);
            r.u64(s0, r(v0) & 0xFF);
            r.u64(a0, r(s2));
            r.s32(v0, node());
            r.u64(a3, g.read<uint8_t>(r.u32(v0) + 19));
            r.u64(a1, g.read<uint16_t>(r.u32(v0) + 38));
            r.s32(a2, 512);
            PES6_CALL(0xB35890, 0xBBAE48);
            r.u64(a0, r(v0) & 0xFF);

            if (r(s0) || r(a0))
            {
                // the two checks disagree: step the position along the table angle until it is inside the pitch
                if (!r(s0))
                {
                    PES6_CALL(0xB2A420, 0xBBAF30);
                }
                else
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(0xB2A420, 0xBBAF20);
                }
                r.u64(s0, r(v0));
                r.s32(a0, g.read<uint32_t>(r.u32(s0)));
                r.s32(v1, node());
                r.u64(v0, g.read<uint8_t>(r.u32(a0)));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint16_t>(r.u32(v0) + 296));
                r.s32(v0, r.u32(v0) + 16384);
                r.u64(s1, r(v0) & 0xFFFF);
                r.u64(a1, g.read<uint16_t>(r.u32(a0) + 38));
                r.u64(a0, r(s1) & 0xFFFF);
                PES6_CALL(0x9B30B0, 0xBBAF70);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 49 ? 1 : 0);
                if (r(at))
                {
                    // near the node's own heading: use the angle the other way round (-16384)
                    r.s32(v0, g.read<uint32_t>(r.u32(s0)));
                    r.s32(v1, node());
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint16_t>(r.u32(v0) + 296));
                    r.s32(s1, r.u32(v0) - 16384);
                    if (int32_t(r.u32(s1)) < 0)
                    {
                        r.s32(v0, 0x10000);
                        r.s32(s1, r.u32(s1) + r.u32(v0));
                    }
                }

                // first step: position = anchor + (1280 * sin/cos(angle))
                r.s32(s0, node());
                r.u64(a0, r(s1) & 0xFFFF);
                r.s32(a1, 1280);
                PES6_CALL(0xBBB990, 0xBBAFBC);
                c->f[1] = std::bit_cast<float>(r.u32(v0));
                r.u64(a0, r(s1) & 0xFFFF);
                c->f[0] = g.read<float>(r.u32(s0) + 224);
                c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(r.u32(s0) + 108, c->f[0]);
                r.s32(s0, node());
                r.s32(a1, 1280);
                PES6_CALL(0xBBB9C0, 0xBBAFE0);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = g.read<float>(r.u32(s0) + 232);
                c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                r.s32(v0, 0x46526400);
                c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                g.write<float>(r.u32(s0) + 112, c->f[1]);
                r.s32(s0, node());
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = g.read<float>(r.u32(s0) + 108);

                // inside the pitch rectangle? (x < +limit, x > -limit, z < +limit, z > -limit)
                bool inside = false;
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.s32(v0, 0xC6526400);
                    c->f[0] = std::bit_cast<float>(r.u32(v0));
                    if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    {
                        c->f[1] = g.read<float>(r.u32(s0) + 112);
                        r.s32(v0, 0x46086400);
                        c->f[0] = std::bit_cast<float>(r.u32(v0));
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        {
                            r.s32(v0, 0xC6086400);
                            c->f[0] = std::bit_cast<float>(r.u32(v0));
                            inside = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                        }
                    }
                }
                if (inside)
                {
                    PES6_BACK(0xBBB06C, 0xBBAE60);
                }
                else
                {
                    // outside: redo the step with the node's own heading minus 16384
                    r.u64(v0, g.read<uint16_t>(r.u32(s0) + 38));
                    r.s32(s1, r.u32(v0) - 16384);
                    if (int32_t(r.u32(s1)) < 0)
                    {
                        r.s32(v0, 0x10000);
                        r.s32(s1, r.u32(s1) + r.u32(v0));
                        PES6_BACK(0xBBB0D0, 0xBBB084);
                    }
                    r.u64(a0, r(s1) & 0xFFFF);
                    r.s32(a1, 1280);
                    PES6_CALL(0xBBB990, 0xBBB088);
                    c->f[1] = std::bit_cast<float>(r.u32(v0));
                    r.u64(a0, r(s1) & 0xFFFF);
                    c->f[0] = g.read<float>(r.u32(s0) + 224);
                    c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                    c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                    g.write<float>(r.u32(s0) + 108, c->f[0]);
                    r.s32(s0, node());
                    r.s32(a1, 1280);
                    PES6_CALL(0xBBB9C0, 0xBBB0AC);
                    c->f[1] = std::bit_cast<float>(r.u32(v0));
                    c->f[0] = g.read<float>(r.u32(s0) + 232);
                    c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                    c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                    g.write<float>(r.u32(s0) + 112, c->f[0]);
                    PES6_BACK(0xBBB0C4, 0xBBAE60);
                }
            }

            // distance of the player node from the spot
            r.s32(a0, node());
            c->f[1] = g.read<float>(r.u32(a0) + 108);
            c->f[0] = g.read<float>(r.u32(a0) + 112);
            c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
            c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
            r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
            r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            PES6_CALL(0x9B33A0, 0xBBAE7C);
            r.s32(at, 0x40001);
            r.u64(at, r.s(v0) < r.s(at) ? 1 : 0);
            if (r(at))
            {
                // close: action id 47 and the facing from jump table 0xCB15D0
                r.s32(v1, link());
                r.s32(a0, 47);
                g.write<uint8_t>(r.u32(v1) + 76, 47);
                r.s32(v1, link());
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + 76));
                r.u64(at, r(v1) < 60 ? 1 : 0);
                if (r(at))
                {
                    r.s32(a0, 0xCB0000);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(a0, r.u32(a0) + 5584);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                    const int facing = facingFor(r.u32(v1), 0xBBAED4, 0xBBAEE4, 0xBBAEF4, 0xBBAF04);
                    if (facing)
                    {
                        r.s32(v1, node());
                        r.s32(a0, facing);
                        g.write<uint16_t>(r.u32(v1) + 24, uint16_t(facing));
                    }
                }
                return frame.restoreAndReturn(0xBBB198);
            }

            // far: only when BA87B0(action id) says so and BD8300 is not positive
            r.s32(v0, link());
            r.u64(a1, g.read<uint8_t>(r.u32(v0) + 76));
            r.u64(a0, r(s2));
            PES6_CALL(0xBA87B0, 0xBBB0E0);
            if (!r(v0)) return frame.restoreAndReturn(0xBBB198);
            r.s32(v0, link());
            r.u64(a0, g.read<uint8_t>(r.u32(v0) + 76));
            PES6_CALL(0xBD8300, 0xBBB0FC);
            if (int32_t(r.u32(v0)) > 0) return frame.restoreAndReturn(0xBBB198);
            r.s32(a0, node());
            r.u64(v1, g.read<uint16_t>(r.u32(a0) + 38));
            g.write<uint16_t>(r.u32(a0) + 44, uint16_t(r.u32(v1)));
            r.s32(v1, link());
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 76));
            r.u64(at, r(v1) < 60 ? 1 : 0);
            if (r(at))
            {
                r.s32(a0, 0xCB0000);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(a0, r.u32(a0) + 5344);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                const int facing = facingFor(r.u32(v1), 0xBBB148, 0xBBB158, 0xBBB168, 0xBBB178);
                if (facing)
                {
                    r.s32(v1, node());
                    r.s32(a0, facing);
                    g.write<uint16_t>(r.u32(v1) + 24, uint16_t(facing));
                    PES6_BACK(0xBBB150, 0xBBB0F0); // each facing block ends with a backward `b` to the common exit
                }
            }
            return frame.restoreAndReturn(0xBBB198);
        }

        // ------------------------------------------------------------------------------------------------------
        // A731E0. Searches the launch power of a kick (pass/shot): s1 grows from the starting power (a stack
        // argument copy in s2) by 256 (plus 4096 on a miss) while a simulated ball (state in the ball-sim object
        // at gp-32252: position +0x1454/+0x145C, speed +0x1450, time +0x1444, ...) is stepped by 0x285080 until
        // it lands; the candidate is accepted when the landing distance (9B33A0) is within the wanted range
        // (sqrt of the distance in 0x1CD9E0, scaled and compared with 16 and with the pitch / margin tests).
        // The loop ends with the clamp of s1 to the maximum power s4, the final ball-sim position stored at
        // 0x591F1C/0x591F20 and the step count in G+0x6E; v0 = the chosen power.
        // Stack arguments (caller): +176 = wanted distance, +184 = signed offset, +192 = long-kick flag,
        // +200 = relax flag. a0 = the kicker (bytes +17/+18 select the 840/26880-byte table record).
        Result searchKickPower(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 176, 144, 9, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            const auto ballSim = [&] { return g.read<uint32_t>(r.u32(gp) - 32252); };
            // 4 truncated floats as the ints the distance routines take
            const auto truncPair = [&](uint32_t base) {
                c->f[1] = g.read<float>(base + 5204);
                c->f[0] = g.read<float>(base + 5212);
                c->f[1] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(a1, std::bit_cast<uint32_t>(c->f[1]));
                r.s32(a2, std::bit_cast<uint32_t>(c->f[0]));
            };
            // |trunc(x)| as float in f1 (v0 keeps the int), then the comparison constant in v0/f0
            const auto absTruncated = [&](uint32_t address, uint32_t limitBits) {
                c->f[0] = g.read<float>(address);
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(v0, std::bit_cast<uint32_t>(c->f[0]));
                if (int32_t(r.u32(v0)) <= 0) r.s32(v0, 0u - r.u32(v0));
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                r.s32(v0, limitBits);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
            };

            r.u64(s4, r(t0));
            r.u64(s3, r(t1));
            r.u64(s2, r(t3));
            r.s32(v0, g.read<uint32_t>(sp + 176));
            r.u64(s0, r(a3));
            g.write<uint16_t>(sp + 170, uint16_t(r.u32(a2)));
            g.write<uint32_t>(sp + 164, r.u32(t2));
            g.write<uint32_t>(sp + 172, r.u32(a1));
            {
                const int64_t squared = int64_t(int32_t(r.u32(v0))) * int32_t(r.u32(v0)); // limit^2 for the distance tests
                setHiLo(c, uint64_t(squared));
                r.s32(s5, uint32_t(squared));
            }

            // kicker table byte -> a0 = value & 0x7F, scaled: s6 = value / 10 (the lookup 0x288670 takes (a0, 50))
            r.u64(a3, g.read<uint8_t>(r.u32(a0) + 18));
            r.u64(v1, g.read<uint8_t>(r.u32(a0) + 17));
            r.s32(a2, 0x592980);
            r.s32(a1, 50);
            r.s32(v1, 0x592980 + r.u32(a3) * 26880);
            r.s32(v0, g.read<uint8_t>(0x592980 + r.u32(a3) * 26880 + g.read<uint8_t>(r.u32(a0) + 17) * 840 + 117));
            r.u64(a0, r(v0) & 0x7F);
            PES6_CALL(0x288670, 0xA73278);
            r.s32(v1, 0x66666667);
            setHiLo(c, uint64_t(int64_t(int32_t(r.u32(v1))) * int32_t(r.u32(v0))));
            r.s32(a0, r.u32(v0) >> 31);
            r.u64(v0, c->hi);
            r.s32(v1, g.read<uint32_t>(sp + 192));
            r.u64(s8, uint64_t(int64_t(int16_t(r.u32(s0)))));
            r.u64(s1, r(s2));
            r.u64(s0, 0);
            r.s32(v0, int32_t(r.u32(v0)) >> 3);
            r.s32(s6, r.u32(v0) + r.u32(a0));
            r.s32(v0, r.u32(v1) << 1);
            r.s32(v0, r.u32(v0) + r.u32(v1));
            r.s32(v0, r.u32(v0) << 4);
            r.s32(v0, r.u32(v1) - r.u32(v0));
            r.s32(s7, r.u32(v0) << 2);

            // Final answer: clamp s1 to s4, store the sim's end position and the step count, return s1 in v0.
            const auto finish = [&]() -> Result {
                r.u64(at, r.s(s4) < r.s(s1) ? 1 : 0);
                if (r(at)) r.u64(s1, r(s4));
                r.s32(a2, ballSim());
                r.s32(a0, 0x590000);
                r.s32(v1, 0x590000);
                r.u64(v0, r(s1));
                c->f[0] = g.read<float>(r.u32(a2) + 5204);
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(a1, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(r.u32(a0) + 7964, r.u32(a1));
                c->f[0] = g.read<float>(r.u32(a2) + 5212);
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                r.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                g.write<uint32_t>(r.u32(v1) + 7968, r.u32(a0));
                g.write<uint16_t>(r.u32(a2) + 110, uint16_t(r.u32(s0)));
                return frame.restoreAndReturn(0xA7362C);
            };

            for (;;)
            {
                // candidate loop: stop when the power already exceeds the cap
                if (r(s1) != r(s2))
                {
                    r.u64(at, r.s(s4) < r.s(s1) ? 1 : 0);
                    if (r(at)) return finish();
                }

                // load the simulation with the kick
                r.s32(v0, ballSim());
                c->f[0] = FPU_CVT_S_W(int32_t(r.u32(s7)));
                r.s32(v1, g.read<uint32_t>(sp + 192));
                c->f[1] = g.read<float>(r.u32(v0) + 1148);
                g.write<float>(r.u32(v0) + 5204, c->f[1]);
                r.s32(v0, ballSim());
                c->f[1] = g.read<float>(r.u32(v0) + 2044);
                g.write<float>(r.u32(v0) + 5208, c->f[1]);
                r.s32(v0, ballSim());
                c->f[1] = g.read<float>(r.u32(v0) + 2940);
                g.write<float>(r.u32(v0) + 5212, c->f[1]);
                r.s32(a0, ballSim());
                r.u64(v0, g.read<uint16_t>(sp + 170));
                g.write<uint16_t>(r.u32(a0) + 5200, uint16_t(r.u32(v0)));
                r.s32(v0, ballSim());
                g.write<uint16_t>(r.u32(v0) + 5196, 0);
                r.s32(v0, ballSim());
                g.write<uint32_t>(r.u32(v0) + 5188, r.u32(s1));
                r.s32(v0, ballSim());
                g.write<float>(r.u32(v0) + 5192, c->f[0]);
                r.s32(v0, ballSim());
                r.s32(v1, r(v1) ? 1 : 2);
                g.write<uint8_t>(r.u32(v0) + 5199, uint8_t(r.u32(v1)));
                r.s32(v0, ballSim());
                r.u64(s0, 0);
                g.write<uint32_t>(r.u32(v0) + 5184, r.u32(s8));

                bool exitSearch = false;
                uint32_t backSite = 0; // the backward branch whose target is the exit (0xA732DC) or the growth (0xA73474)
                for (;;)
                {
                    // step the simulation until it lands: one 285080 per frame while far from the ground
                    r.s32(a0, ballSim());
                    truncPair(r.u32(a0));
                    PES6_CALL(0x9B3350, 0xA733C8);
                    r.u64(at, r(v0) < r(s5) ? 1 : 0);
                    if (r(at))
                    {
                        r.s32(v1, ballSim());
                        r.s32(v0, g.read<uint32_t>(r.u32(v1) + 5188));
                        r.u64(at, r.s(v0) < 2049 ? 1 : 0);
                        if (!r(at))
                        {
                            absTruncated(r.u32(v1) + 5204, 0x4651E400);
                            if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                            {
                                r.s32(a0, 1);
                                PES6_CALL(0x285080, 0xA7347C);
                                r.s32(s0, r.u32(s0) + 1);
                                PES6_BACK(0xA73484, 0xA733AC);
                                continue;
                            }
                        }
                    }

                    r.s32(a0, ballSim());
                    r.s32(v0, g.read<uint32_t>(r.u32(a0) + 5188));
                    r.u64(at, r.s(v0) < r.s(s3) ? 1 : 0);
                    if (!r(at))
                    {
                        exitSearch = true;
                        backSite = 0xA7343C;
                        break;
                    }
                    truncPair(r.u32(a0));
                    PES6_CALL(0x9B3350, 0xA7345C);
                    r.u64(at, r(v0) < r(s5) ? 1 : 0);
                    if (r(at))
                    {
                        r.s32(s1, r.u32(s1) + 4096);
                        break; // grow
                    }

                    // landed: distance from the wanted target (9B33A0), converted through sqrt
                    r.s32(v0, ballSim());
                    truncPair(r.u32(v0));
                    r.s32(a0, g.read<uint32_t>(sp + 172));
                    PES6_CALL(0x9B33A0, 0xA734A4);
                    if (int32_t(r.u32(v0)) < 0)
                    {
                        r.s32(v1, r.u32(v0) >> 1);
                        r.u64(v0, r(v0) & 1);
                        r.u64(v1, r(v1) | r(v0));
                        c->f[0] = std::bit_cast<float>(r.u32(v1));
                        c->f[12] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                        c->f[12] = FPU_ADD_S(c->f[12], c->f[12]);
                    }
                    else
                    {
                        c->f[0] = std::bit_cast<float>(r.u32(v0));
                        c->f[12] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                    }
                    PES6_CALL(0x1CD9E0, 0xA734D8);
                    r.s32(v0, 0x590000);
                    r.s32(v1, int32_t(int16_t(g.read<uint16_t>(sp + 184))));
                    c->f[2] = g.read<float>(r.u32(v0) + 7148);
                    c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                    r.s32(v0, g.read<uint32_t>(sp + 164));
                    c->f[3] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                    c->f[1] = std::bit_cast<float>(r.u32(v0));
                    c->f[0] = std::bit_cast<float>(r.u32(v1));
                    c->f[1] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[1]));
                    c->f[2] = FPU_MUL_S(c->f[3], c->f[2]);
                    if (c->f[1] == 0.0f) c->fcr31 |= 0x100000;
                    c->f[1] = FPU_DIV_S(c->f[2], c->f[1]);
                    c->f[0] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                    c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                    c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                    r.s32(a0, std::bit_cast<uint32_t>(c->f[0]));
                    r.u64(v0, r.s(a0) < 16 ? 1 : 0);
                    if (r(v0))
                    {
                        backSite = 0xA73528;
                        break; // too close: grow after the extra edge
                    }

                    // is the landing spot well inside the pitch (|x| < 0x46502400, |z| < 0x46066400)?
                    r.s32(v1, ballSim());
                    absTruncated(r.u32(v1) + 5204, 0x46502400);
                    bool nearMargin = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    if (!nearMargin)
                    {
                        absTruncated(r.u32(v1) + 5212, 0x46066400);
                        nearMargin = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                        if (!nearMargin) goto accepted;
                    }
                    // near the edge: accept when distance + a per-pitch margin (0x5926EC) does not reach s0
                    r.s32(v0, 0x590000);
                    r.u64(v0, g.read<uint8_t>(0x5926EC));
                    r.s32(v0, r.u32(a0) + r.u32(v0));
                    r.u64(at, r.s(v0) < r.s(s0) ? 1 : 0);
                    if (!r(at))
                    {
                        exitSearch = true;
                        backSite = 0xA735C4;
                        break;
                    }
                accepted:
                    r.s32(v0, r.u32(s0) + r.u32(s6));
                    r.u64(at, r.s(a0) < r.s(v0) ? 1 : 0);
                    if (r(at))
                    {
                        backSite = 0xA735D4;
                        break;
                    }
                    r.s32(v0, g.read<uint32_t>(sp + 200));
                    if (!r(v0))
                    {
                        exitSearch = true;
                        backSite = 0xA735E0;
                        break;
                    }
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + 5188));
                    r.s32(v0, r.u32(s3) - 4096);
                    r.u64(at, r.s(v0) < r.s(v1) ? 1 : 0);
                    if (r(at))
                    {
                        exitSearch = true;
                        backSite = 0xA735F4;
                        break;
                    }
                    backSite = 0xA735FC;
                    break;
                }

                if (exitSearch)
                {
                    if (backSite) PES6_BACK(backSite, 0xA732DC);
                    return finish();
                }
                // grow the power by 256 and search again
                if (backSite) PES6_BACK(backSite, 0xA73474);
                r.s32(s1, r.u32(s1) + 256);
                PES6_BACK(0xA73474, 0xA732C8);
            }
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addM9Rewrites()
    {
        auto m9 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m9", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m9("Pes6MatchFlow_UpdateWhistleSubstate", 0xBFE890, updateWhistleSubstate, 1u << v0);
        m9("Pes6Match_ScanSlotsForBlocker", 0xC5E780, scanSlotsForBlocker, 1u << v0);
        m9("Pes6Actor_UpdateTurnClip", 0xAA3980, updateTurnClip, 1u << v0);
        m9("Pes6Anim_BodyAnchorMidpoint", 0xA08ED0, bodyAnchorMidpoint);
        m9("Pes6Restart_ClampTakerToPitchEdge", 0xBBADF0, clampToPitchEdge);
        m9("Pes6Kick_SearchLaunchPower", 0xA731E0, searchKickPower, 1u << v0);
    }
}
