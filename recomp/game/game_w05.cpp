// Match overlay, small lookups and HUD element setters (wave 5). Every rewrite keeps the register footprint of the
// original: the same final value and the same upper 64 bits in each scratch register, the same stack bytes, the same
// HI/LO and the same emulated cycles (8 per call, 32 per taken backward branch, which is a checkpoint).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        // R5900 register numbers used by these routines
        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, s0 = 16, gp = 28, spr = 29, ra = 31
        };

        // Register access with the write flavour the R5900 instruction has: s32 (addiu, addu, lw, sll...) keeps the
        // upper half, u64 (andi, daddu, slti, ori...) writes 64 bits, ze32 (lbu, lhu) zero-extends.
        struct Regs
        {
            R5900Context *c;
            uint64_t u(int r) const { return GPR_U64(c, r); }
            uint32_t w(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
        };

        // A routine that saves ra (and s0 when s0Saved): the frame is written where the original writes it, below the
        // caller's sp, and restored on return. raOffset is the offset of the saved ra inside the frame.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            bool s0Saved;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                if (s0Saved)
                    g.write128(sp, g.reg128(s0));
                return true;
            }

            // the epilogue: ra (and s0) reloaded, sp popped, jr ra
            Result ret(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                if (s0Saved)
                    SET_GPR_VEC(c, s0, g.read<__m128i>(sp));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // jr ra of a routine with no frame: the delay slot has already run
        Result leaveLeaf(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // jal at callSite to a guest function through the table (ra = callSite + 8). false = stopped by the scheduler.
        bool callGuest(Guest &g, uint32_t target, uint32_t callSite)
        {
            auto *c = g.ctx();
            c->branch_pc = callSite;
            c->in_delay_slot = false;
            return g.call(target, callSite);
        }

        // a taken backward branch at branchPc to head: true = the scheduler stops here, resume at head
        bool loopBack(Guest &g, uint32_t branchPc, uint32_t head)
        {
            auto *c = g.ctx();
            c->branch_pc = branchPc;
            c->in_delay_slot = false;
            return g.backEdge(head);
        }

        // 0xBBB990 (Pes6Math_CosineScaled, role inferred). A 512-entry halfword table at 0xCB16C0 holds a sine-like
        // curve over a 16-bit angle (one entry per 128 units). The angle is shifted a quarter turn back, looked up,
        // multiplied by the second argument and shifted right by 12 (12-bit fixed point).
        Result cosineScaled(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // quarter turn back: (angle - 0x4000) & 0xFFFF, then the table index (>> 7)
            r.u64(v0, r.u(a0) & 0xFFFF);
            r.s32(v1, r.w(v0) - 0x4000u);
            r.u64(v1, r.u(v1) & 0xFFFF);
            r.s32(v0, 0xCB0000u);
            r.s32(v1, uint32_t(int32_t(r.w(v1)) >> 7));
            r.s32(v0, r.w(v0) + 0x16C0u);
            r.s32(v1, r.w(v1) << 1);
            r.s32(v0, r.w(v0) + r.w(v1));
            r.s32(v0, uint32_t(int32_t(int16_t(g.read<uint16_t>(r.w(v0))))));

            // mult v0,a1,v0: LO and HI get the full product, v0 the low word
            const int64_t product = int64_t(int32_t(r.w(a1))) * int64_t(int32_t(r.w(v0)));
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
            r.s32(v0, uint32_t(product));

            // delay slot of jr ra: v0 = product >> 12
            r.s32(v0, uint32_t(int32_t(r.w(v0)) >> 12));
            return leaveLeaf(g, 0xBBB9B8);
        }

        // 0xC76850 (Pes6Match_SlotByteStride40, role inferred). For an index 0..7 returns the byte at 0x592805 +
        // 40 * index (records of 40 bytes); any other index (negative or 8 and up) returns 0.
        Result slotByteStride40(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v0, 0); // delay slot of bltz: the result starts at zero
            if (int32_t(r.w(a0)) < 0)
                return leaveLeaf(g, 0xC76880);
            r.u64(at, int64_t(r.u(a0)) < 8);
            if (r.u(at) == 0)
                return leaveLeaf(g, 0xC76880);
            // 40 * index = ((index << 2) + index) << 3
            r.s32(v1, r.w(a0) << 2);
            r.s32(v0, 0x590000u);
            r.s32(v1, r.w(v1) + r.w(a0));
            r.s32(v0, r.w(v0) + 0x2805u);
            r.s32(v1, r.w(v1) << 3);
            r.s32(v0, r.w(v0) + r.w(v1));
            r.ze32(v0, g.read<uint8_t>(r.w(v0)));
            return leaveLeaf(g, 0xC76880);
        }

        // 0x952A50 (Pes6Math_OctantByteFromBearing, role inferred). The angle plus 1/16 turn, reduced to its octant
        // (bits 13..15 of a 16-bit angle) and used as an index into an 8-byte table at 0xCB5374.
        Result octantByte(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v0, r.u(a0) & 0xFFFF);
            r.s32(v0, r.w(v0) + 0x1000u);
            r.u64(v1, r.u(v0) & 0xE000);
            // delay slot of bgez v1, which is always taken: v0 = octant. The original's fallthrough (sign test
            // false) cannot happen with this mask, so it is not reproduced.
            r.s32(v0, uint32_t(int32_t(r.w(v1)) >> 13));
            r.u64(v1, r.u(v0) & 0xFFFF);
            r.s32(v0, 0xCB0000u);
            r.s32(v0, r.w(v0) + 0x5374u);
            r.s32(v0, r.w(v0) + r.w(v1));
            r.ze32(v0, g.read<uint8_t>(r.w(v0)));
            return leaveLeaf(g, 0x952A7C);
        }

        // 0x983260 (Pes6Object_SetStateByteAt477, role inferred). Stores a1 at +477 of the object in a0. When the value
        // changes it clears +478, sets a2 = 1 and calls 0x9143D0(object, 0) (a state-change notification).
        Result setStateByte(Guest &g)
        {
            Frame frame{g, 16, 0, false};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, r.u(a1) & 0xFF);
            const uint32_t object = r.w(a0);
            r.ze32(a2, g.read<uint8_t>(object + 477));
            if (r.u(a2) != r.u(v1))
            {
                g.write<uint8_t>(object + 477, uint8_t(r.w(a1)));
                r.s32(a2, 1);
                g.write<uint8_t>(object + 478, 0);
                r.u64(a1, 0);
                if (!callGuest(g, 0x9143D0, 0x983284))
                    return Result::Resumed;
            }
            return frame.ret(0x983290);
        }

        // 0xA00960 (Pes6Actor_BlendField38, role inferred). Field +38 (16 bits) of the object becomes the result of
        // 0x9B32D0(field +44, field +38, a1); the caller's a1 is passed as the third argument.
        Result updateField38(Guest &g)
        {
            Frame frame{g, 32, 16, true};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.u64(a2, r.u(a1));
            r.u64(s0, r.u(a0));
            r.ze32(a1, g.read<uint16_t>(r.w(s0) + 38));
            r.ze32(a0, g.read<uint16_t>(r.w(a0) + 44));
            if (!callGuest(g, 0x9B32D0, 0xA00978))
                return Result::Resumed;
            g.write<uint16_t>(r.w(s0) + 38, uint16_t(r.w(v0)));
            return frame.ret(0xA0098C);
        }

        // 0xA009A0 (Pes6Actor_BlendField38Step, role inferred). As updateField38, with the third argument fixed at
        // 4096 (one unit of 12-bit fixed point).
        Result updateField38Step(Guest &g)
        {
            Frame frame{g, 32, 16, true};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.u64(s0, r.u(a0));
            r.ze32(a0, g.read<uint16_t>(r.w(a0) + 44));
            r.ze32(a1, g.read<uint16_t>(r.w(s0) + 38));
            r.s32(a2, 4096);
            if (!callGuest(g, 0x9B32D0, 0xA009B8))
                return Result::Resumed;
            g.write<uint16_t>(r.w(s0) + 38, uint16_t(r.w(v0)));
            return frame.ret(0xA009CC);
        }

        // 0xBC8BC0 (Pes6Replay_CountHighlightSlots). Counts the consecutive non-null entries of the six-slot replay
        // list at 0xCBD390 (4-byte pointers), stopping at the first null entry or after six. Returns the count.
        Result countHighlightSlots(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t list = 0xCBD390;
            constexpr uint32_t head = 0xBC8BCC;
            r.s32(v1, list);
            r.u64(a0, 0);
            for (;;)
            {
                r.s32(v0, g.read<uint32_t>(r.w(v1)));
                if (r.w(v0) == 0)
                    break; // empty slot: the count is done
                r.s32(a0, r.w(a0) + 1);
                r.u64(v0, int64_t(r.u(a0)) < 6);
                r.s32(v1, r.w(v1) + 4); // delay slot of bnez
                if (r.u(v0) == 0)
                    break; // six slots counted
                if (loopBack(g, 0xBC8BE4, head))
                    return Result::Resumed;
            }
            r.u64(v0, r.u(a0) & 0xFF);
            return leaveLeaf(g, 0xBC8BF0);
        }

        // 0xC6FF60 (Pes6Hud_DispatchComponent25, named in docs). The component-25 instance selected by the index at
        // gp-19288 is looked up in a pointer table at gp-19284; when it is set, its label updater 0xC6FFA0 runs.
        Result dispatchComponent25(Guest &g)
        {
            Frame frame{g, 16, 0, false};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, r.w(gp) - 19284u);
            r.s32(a0, g.read<uint32_t>(r.w(gp) - 19288u));
            r.s32(a0, r.w(a0) << 2);
            r.s32(v1, r.w(v1) + r.w(a0));
            r.s32(v1, g.read<uint32_t>(r.w(v1)));
            if (r.u(v1) == 0)
                return frame.ret(0xC6FF90); // beqzl: the delay slot (ld ra) runs when taken
            if (!callGuest(g, 0xC6FFA0, 0xC6FF84))
                return Result::Resumed;
            return frame.ret(0xC6FF90);
        }

        // 0xC82290 (Pes6Match_LatchFlagOnModeCode, role inferred). Reads the 32-bit mode word at 0x510FD0. For the codes
        // 8, 14 and 15 it sets the flag word at gp-19188 to 1. Otherwise the flag is left alone.
        Result latchFlagOnMode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, 0x510000u);
            r.s32(a0, g.read<uint32_t>(0x510000u + 4048));
            bool latch = false;
            r.s32(v1, 15);
            if (r.u(a0) == r.u(v1))
            {
                r.s32(v1, 1); // beql taken: its delay slot runs
                latch = true;
            }
            else
            {
                r.s32(v1, 14);
                if (r.u(a0) == r.u(v1))
                {
                    r.s32(v1, 1);
                    latch = true;
                }
                else
                {
                    r.s32(v1, 8);
                    if (r.u(a0) == r.u(v1))
                    {
                        r.s32(v1, 1);
                        latch = true;
                    }
                }
            }
            if (latch)
                g.write<uint32_t>(r.w(gp) - 19188u, r.w(v1));
            return leaveLeaf(g, 0xC822CC);
        }

        // HUD element setters (0xC89490, 0xC894D0, 0xC89510, 0xC89550). The element id in a0 selects a pointer from the
        // table at 0xCCCE4C (ids below 127); the callee gets that pointer as its first argument and the caller's other
        // arguments unchanged. The callee is the GS packing routine named in the comment of each wrapper.
        Result setElementThrough(Guest &g, uint32_t callee, uint32_t callSite, uint32_t jrPc)
        {
            Frame frame{g, 16, 0, false};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.u64(at, r.u(a0) < 127);
            if (r.u(at) != 0)
            {
                // table + 4 * id
                r.s32(v0, 0xCD0000u);
                r.s32(v1, r.w(a0) << 2);
                r.s32(v0, r.w(v0) - 12724u); // 0xCCCE4C
                r.s32(v0, r.w(v0) + r.w(v1));
                r.s32(a0, g.read<uint32_t>(r.w(v0)));
                if (!callGuest(g, callee, callSite))
                    return Result::Resumed;
            }
            return frame.ret(jrPc);
        }

        // 0xC89490 (Pes6Hud_SetElementColor, named in docs): the element's colour routine 0x1EEE60.
        Result setElementColor(Guest &g) { return setElementThrough(g, 0x1EEE60, 0xC894B0, 0xC894BC); }

        // 0xC894D0 (Pes6Hud_SetElementUVRect, role inferred): the texture-rectangle routine 0x1EE630.
        Result setElementUVRect(Guest &g) { return setElementThrough(g, 0x1EE630, 0xC894F0, 0xC894FC); }

        // 0xC89510 (Pes6Hud_SetElementUVQuad, named in docs): four explicit UV pairs, routine 0x1EE790.
        Result setElementUVQuad(Guest &g) { return setElementThrough(g, 0x1EE790, 0xC89530, 0xC8953C); }

        // 0xC89550 (Pes6Hud_SetElementUVs, named in docs): four normalized UV pairs, routine 0x1EE890.
        Result setElementUVs(Guest &g) { return setElementThrough(g, 0x1EE890, 0xC89570, 0xC8957C); }

        // 0x997EB0 (Pes6Table_ByteMatchesAnyOfEight, role inferred). Compares the byte at the object's +0 with the
        // byte at +16 of eight 40-byte records starting at 0x592800. Returns 1 at the first match, else 0.
        Result matchesAnyOfEight(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.ze32(v1, g.read<uint8_t>(r.w(a0)));
            r.u64(a1, 0);
            r.s32(a0, 0x590000u);
            r.s32(a0, r.w(a0) + 10240u); // 0x592800
            for (;;)
            {
                r.ze32(v0, g.read<uint8_t>(r.w(a0) + 16));
                if (r.u(v1) == r.u(v0))
                {
                    r.s32(v0, 1); // match: li v0,1 in the delay slot of b
                    return leaveLeaf(g, 0x997EE4);
                }
                r.s32(a1, r.w(a1) + 1); // bnel taken: its delay slot runs
                r.u64(v0, int64_t(r.u(a1)) < 8);
                r.s32(a0, r.w(a0) + 40); // delay slot of bnez, always runs
                if (r.u(v0) == 0)
                    break;
                if (loopBack(g, 0x997ED8, 0x997EC0))
                    return Result::Resumed;
            }
            r.u64(v0, 0);
            return leaveLeaf(g, 0x997EE4);
        }

        // 0x99E430 (Pes6Math_OctantWordFromBearing, role inferred). Zero for the angle 0xFFFF (no value); otherwise the
        // word at 0xCAA2E0 + 4 * octant, the octant taken as in octantByte.
        Result octantWord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, r.u(a0) & 0xFFFF);
            r.u64(v0, r.u(0) | 0xFFFF); // ori v0,zero,0xffff
            if (r.u(v1) == r.u(v0))
            {
                r.u64(v0, 0); // beql taken: delay slot move v0,zero
                return leaveLeaf(g, 0x99E464);
            }
            r.s32(v1, r.w(v1) + 0x1000u);
            r.s32(v0, 0xCB0000u);
            r.u64(v1, r.u(v1) & 0xE000);
            r.s32(v0, r.w(v0) - 23840u); // 0xCAA2E0
            r.u64(v1, r.u(v1) & 0xFFFF);
            r.s32(v1, uint32_t(int32_t(r.w(v1)) >> 13));
            r.s32(v1, r.w(v1) << 2);
            r.s32(v0, r.w(v0) + r.w(v1));
            r.s32(v0, g.read<uint32_t>(r.w(v0)));
            return leaveLeaf(g, 0x99E464);
        }

        // 0xA6D390 (Pes6Player_CheckFlag400ThenQuery, role inferred). When bit 0x400 of the word at +0xB0 is set,
        // calls 0xA427F0(object, 1) and returns whether that call returned nonzero. Otherwise returns 0.
        Result checkFlag400ThenQuery(Guest &g)
        {
            Frame frame{g, 16, 0, false};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, g.read<uint32_t>(r.w(a0) + 176));
            r.u64(v0, r.u(v0) & 0x400);
            if (r.u(v0) != 0)
            {
                r.s32(a1, 1); // bnezl taken: its delay slot runs
                if (!callGuest(g, 0xA427F0, 0xA6D3B0))
                    return Result::Resumed;
                if (r.u(v0) == 0)
                    r.u64(v0, 0);
                else
                    r.s32(v0, 1);
            }
            else
            {
                r.u64(v0, 0);
            }
            return frame.ret(0xA6D3C8);
        }

        // 0xAA00C0 (Pes6Player_PartnerBallChaser, role inferred). The ball-chaser pairs of each side sit at 0x591E4F
        // (two bytes per side, index taken from +19 of the object). Returns the other chaser of the pair when the
        // object is the first one, otherwise the first.
        Result partnerBallChaser(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.ze32(a1, g.read<uint8_t>(r.w(a0) + 19));
            r.s32(v0, 0x590000u);
            r.s32(v0, r.w(v0) + 7759u); // 0x591E4F
            r.ze32(v1, g.read<uint8_t>(r.w(a0)));
            r.s32(a0, r.w(a1) << 1);
            r.s32(v0, r.w(v0) + r.w(a0));
            r.ze32(v0, g.read<uint8_t>(r.w(v0)));
            if (r.u(v1) == r.u(v0))
            {
                r.s32(v0, 0x590000u);
                r.s32(v0, r.w(v0) + 7760u); // 0x591E50
                r.s32(v0, r.w(v0) + r.w(a0));
                r.ze32(v0, g.read<uint8_t>(r.w(v0)));
            }
            return leaveLeaf(g, 0xAA00FC);
        }

        // 0xB37960 (Pes6Match_IsState18AndSubstate2, role inferred). True when the routine at 0x2727B0 returns 0x12 and
        // the byte at 0x592740 is 2. Returns 0 or 1.
        Result isState18AndSubstate2(Guest &g)
        {
            Frame frame{g, 16, 0, false};
            if (!frame.enter())
                return Result::Declined;
            auto *c = g.ctx();
            Regs r{c};
            if (!callGuest(g, 0x2727B0, 0xB37968))
                return Result::Resumed;
            r.u64(v0, r.u(v0) & 0xFF);
            r.u64(v0, r.u(v0) ^ 0x12);
            r.u64(v0, r.u(v0) < 1);
            if (r.u(v0) != 0)
            {
                r.s32(v0, 0x590000u);
                r.ze32(v0, g.read<uint8_t>(r.w(v0) + 10048)); // 0x592740
                r.u64(v0, r.u(v0) ^ 2);
                r.u64(v0, r.u(v0) < 1);
            }
            return frame.ret(0xB37998);
        }

        // 0xB79380 (Pes6Match_IsRestartType1236, named in docs). True when the restart type at 0x591F24 is 1, 2, 3 or 6.
        Result isRestartType1236(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, 0x590000u);
            r.ze32(v1, g.read<uint8_t>(r.w(v0) + 7972));
            bool match = false;
            constexpr int kinds[] = {3, 6, 1, 2};
            for (int kind : kinds)
            {
                r.s32(v0, uint32_t(kind));
                if (r.u(v1) == r.u(v0))
                {
                    match = true;
                    break;
                }
            }
            if (match)
                r.s32(v0, 1);
            else
                r.u64(v0, 0);
            return leaveLeaf(g, 0xB793C4);
        }

        // Scans the byte list at table (count entries, 1-byte stride) for the byte at +2 of the object in a0. Returns 1
        // at the first entry equal to it, else 0. The loop's backward branch is a checkpoint.
        Result scanByteList(Guest &g, uint32_t table, int32_t count, uint32_t head, uint32_t branchPc, uint32_t jrPc)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.ze32(v1, g.read<uint8_t>(r.w(a0) + 2));
            r.u64(a1, 0);
            r.s32(a0, table);
            for (;;)
            {
                r.ze32(v0, g.read<uint8_t>(r.w(a0)));
                if (r.u(v0) == r.u(v1))
                {
                    r.s32(v0, 1);
                    return leaveLeaf(g, jrPc);
                }
                r.s32(a1, r.w(a1) + 1); // bnel taken: its delay slot runs
                r.u64(v0, int64_t(r.u(a1)) < count);
                r.s32(a0, r.w(a0) + 1); // delay slot of bnez, always runs
                if (r.u(v0) == 0)
                    break;
                if (loopBack(g, branchPc, head))
                    return Result::Resumed;
            }
            r.u64(v0, 0);
            return leaveLeaf(g, jrPc);
        }

        // 0xC12A40 (Pes6Match_IsInNineEntryList, role inferred): nine bytes at 0xCB3470.
        Result isInNineEntryList(Guest &g) { return scanByteList(g, 0xCB3470, 9, 0xC12A50, 0xC12A68, 0xC12A74); }

        // 0xC12C40 (Pes6Match_IsInTwoEntryList, role inferred): two bytes at 0xCB3410.
        Result isInTwoEntryList(Guest &g) { return scanByteList(g, 0xCB3410, 2, 0xC12C50, 0xC12C68, 0xC12C74); }
    }

    void addW05Rewrites()
    {
        auto logic = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "w05", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        logic("Pes6Math_CosineScaled", 0xBBB990, cosineScaled, 1u << v0);
        logic("Pes6Match_SlotByteStride40", 0xC76850, slotByteStride40, 1u << v0);
        logic("Pes6Math_OctantByteFromBearing", 0x952A50, octantByte, 1u << v0);
        logic("Pes6Object_SetStateByteAt477", 0x983260, setStateByte);
        logic("Pes6Actor_BlendField38", 0xA00960, updateField38);
        logic("Pes6Actor_BlendField38Step", 0xA009A0, updateField38Step);
        logic("Pes6Replay_CountHighlightSlots", 0xBC8BC0, countHighlightSlots, 1u << v0);
        logic("Pes6Hud_DispatchComponent25", 0xC6FF60, dispatchComponent25);
        logic("Pes6Match_LatchFlagOnModeCode", 0xC82290, latchFlagOnMode);
        logic("Pes6Hud_SetElementColor", 0xC89490, setElementColor);
        logic("Pes6Hud_SetElementUVRect", 0xC894D0, setElementUVRect);
        logic("Pes6Hud_SetElementUVQuad", 0xC89510, setElementUVQuad);
        logic("Pes6Hud_SetElementUVs", 0xC89550, setElementUVs);
        logic("Pes6Table_ByteMatchesAnyOfEight", 0x997EB0, matchesAnyOfEight, 1u << v0);
        logic("Pes6Math_OctantWordFromBearing", 0x99E430, octantWord, 1u << v0);
        logic("Pes6Player_CheckFlag400ThenQuery", 0xA6D390, checkFlag400ThenQuery, 1u << v0);
        logic("Pes6Player_PartnerBallChaser", 0xAA00C0, partnerBallChaser, 1u << v0);
        logic("Pes6Match_IsState18AndSubstate2", 0xB37960, isState18AndSubstate2, 1u << v0);
        logic("Pes6Match_IsRestartType1236", 0xB79380, isRestartType1236, 1u << v0);
        logic("Pes6Match_IsInNineEntryList", 0xC12A40, isInNineEntryList, 1u << v0);
        logic("Pes6Match_IsInTwoEntryList", 0xC12C40, isInTwoEntryList, 1u << v0);
    }
}
