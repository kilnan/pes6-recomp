// Match-overlay helpers, group "w06": small lookups, flags, record tallies, HUD panel visibility and short call
// chains (docs/REWRITE.md §4). Hex offsets. Scalar results are written as the original writes them (addu/addiu/lw
// sign-extend to 64 bits, lbu/lhu zero-extend, the upper 64 bits of a register are left alone). The temporaries the
// original leaves behind (at, v1, a0-a3, f0-f3, HI/LO) are reproduced on every path. Inferred roles are marked.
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
        };

        // The stack frame of a function that makes calls: the saved registers at sp (s0 upward, then ra at raOffset),
        // written before anything else as the original does. A scheduler stop leaves the frame live.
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

        // A call of a guest function through the table (JAL at `site`; the delay slot has already run).
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
        // A backward branch taken at `site` to `head`: a real checkpoint (32 cycles, then the scheduler may stop).
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // Leaf return: pc = ra, branch_pc set to the jr as the original has it.
        Result leafReturn(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // gp-relative address (the delay-free `lw/sw off(gp)` of the original)
        uint32_t gpAddr(Guest &g, int32_t off) { return g.reg(gp) + uint32_t(off); }

        // HI/LO after `mult rs, rt` (signed 32 x 32 -> 64): both halves sign-extended, as the products of the game code
        void setHiLoFromSigned(R5900Context *c, int64_t product)
        {
            c->lo = uint64_t(int64_t(int32_t(product)));
            c->hi = uint64_t(int64_t(int32_t(product >> 32)));
        }

        // HI/LO after `maddu rd, rs, rt` (unsigned 32 x 32 added to HI:LO); rd receives the low word
        uint32_t maddUnsigned(R5900Context *c, uint32_t x, uint32_t y)
        {
            const uint64_t acc = Ps2HiLoToU64(c->hi, c->lo);
            const uint64_t res = acc + uint64_t(x) * uint64_t(y);
            c->lo = Ps2SignExt32ToU64(uint32_t(res));
            c->hi = Ps2SignExt32ToU64(uint32_t(res >> 32));
            return uint32_t(res);
        }

        // 0x9617B0 (inferred: a player record's two countdowns, and a tally indexed by a byte of the record).
        // Countdown +500 and +496 are decremented while positive; the tally counter at 0xCB5360 + 4 * byte(+19) is
        // incremented. The final v1 is the last value loaded or stored.
        Result tickCountdownsAndTally(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t rec = r.u32(a0);

            int32_t countdown = int32_t(g.read<uint32_t>(rec + 500)); // lw v1,500(a0)
            r.s32(v1, uint32_t(countdown));
            if (countdown > 0)
            {
                r.s32(v1, uint32_t(countdown - 1));
                g.write<uint32_t>(rec + 500, r.u32(v1));
            }

            r.u64(a1, g.read<uint8_t>(rec + 19)); // lbu a1,19(a0)
            r.s32(v1, 0xCB5360);                  // lui/addiu: the tally table
            r.s32(a1, r.u32(a1) << 2);            // sll a1,a1,2
            r.s32(a1, r.u32(v1) + r.u32(a1));     // addu a1,v1,a1: the counter's address
            r.s32(v1, g.read<uint32_t>(r.u32(a1)) + 1);
            g.write<uint32_t>(r.u32(a1), r.u32(v1));

            const int32_t countdown2 = int32_t(g.read<uint32_t>(rec + 496)); // lw v1,496(a0)
            r.s32(v1, uint32_t(countdown2));
            if (countdown2 > 0)
            {
                r.s32(v1, uint32_t(countdown2 - 1));
                g.write<uint32_t>(rec + 496, r.u32(v1));
            }
            return leafReturn(g, 0x9617F8);
        }

        // 0x997E10 (inferred: scans the eight 40-byte slot records at 0x592800 for the one whose selected id (+16)
        // equals the byte of the record given in a0 and whose slot byte (+0) is below 8; returns that slot, or 255).
        Result findSelectingSlot(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, g.read<uint8_t>(r.u32(a0)));  // lbu v1,0(a0): the id looked for
            r.s32(a1, 0);                           // move a1,zero: the slot index
            r.s32(a0, 0x592800);                    // lui/addiu: the first slot record
            for (;;)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(a0) + 16)); // lbu v0,16(a0)
                if (r(v1) == r(v0))
                {
                    r.u64(v0, g.read<uint8_t>(r.u32(a0)));  // lbu v0,0(a0): the slot byte
                    r.s32(at, int32_t(r.u32(v0)) < 8 ? 1 : 0); // slti at,v0,8
                    if (r(at) != 0)
                    {
                        r.s32(v0, r.u32(a1) & 0xFF); // found: the index (delay slot of the b)
                        return leafReturn(g, 0x997E58);
                    }
                }
                // not this record: next one (the addiu of the delay slot runs on both branches)
                r.s32(a1, r.u32(a1) + 1);
                r.s32(v0, int32_t(r.u32(a1)) < 8 ? 1 : 0); // slti v0,a1,8
                r.s32(a0, r.u32(a0) + 40);
                if (r(v0) != 0)
                {
                    PES6_BACK(0x997E4C, 0x997E20);
                    continue;
                }
                break;
            }
            r.s32(v0, 255);
            return leafReturn(g, 0x997E58);
        }

        // 0x997E60 (Pes6Player_IsPadSelected): as above, returns 1 when a slot record selects the id, else 0. The
        // `at` register holds the last slot-byte test, as the original leaves it.
        Result isPadSelected(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, g.read<uint8_t>(r.u32(a0)));
            r.s32(a1, 0);
            r.s32(a0, 0x592800);
            for (;;)
            {
                r.u64(v0, g.read<uint8_t>(r.u32(a0) + 16));
                if (r(v1) == r(v0))
                {
                    r.u64(v0, g.read<uint8_t>(r.u32(a0)));
                    r.s32(at, int32_t(r.u32(v0)) < 8 ? 1 : 0);
                    if (r(at) != 0)
                    {
                        r.s32(v0, 1); // found (delay slot of the b)
                        return leafReturn(g, 0x997EA8);
                    }
                }
                r.s32(a1, r.u32(a1) + 1);
                r.s32(v0, int32_t(r.u32(a1)) < 8 ? 1 : 0);
                r.s32(a0, r.u32(a0) + 40);
                if (r(v0) != 0)
                {
                    PES6_BACK(0x997E9C, 0x997E70);
                    continue;
                }
                break;
            }
            r.s32(v0, 0);
            return leafReturn(g, 0x997EA8);
        }

        // 0x9B3350 (inferred: squared distance in the XZ plane between a record's position (floats at +16 and +24)
        // and an integer point (a1, a2), truncated to whole units). v0 = dx, v1 = dz as the trunc results, then
        // HI/LO = dx*dx (mult), v0 = dx*dx + dz*dz low word (maddu); f0-f3 keep their intermediate values.
        Result squaredDistanceXZ(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t rec = r.u32(a0);

            c->f[1] = std::bit_cast<float>(int32_t(r.u32(a1)));        // mtc1 a1,f1
            c->f[0] = std::bit_cast<float>(int32_t(r.u32(a2)));        // mtc1 a2,f0
            c->f[2] = ps2::fromInt(int32_t(r.u32(a1)));                // cvt.s.w f2,f1
            c->f[3] = g.read<float>(rec + 16);                         // lwc1 f3,16(a0)
            c->f[0] = ps2::fromInt(int32_t(r.u32(a2)));                // cvt.s.w f0,f0
            c->f[1] = g.read<float>(rec + 24);                         // lwc1 f1,24(a0)
            c->f[2] = ps2::sub(c->f[3], c->f[2]);                      // sub.s f2,f3,f2: x - a1
            c->f[0] = ps2::sub(c->f[1], c->f[0]);                      // sub.s f0,f1,f0: z - a2
            c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[2]));  // trunc.w.s f1,f2
            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));  // trunc.w.s f0,f0
            r.s32(v0, uint32_t(std::bit_cast<int32_t>(c->f[1])));      // mfc1 v0,f1: dx
            r.s32(v1, uint32_t(std::bit_cast<int32_t>(c->f[0])));      // mfc1 v1,f0: dz

            // mult v0,v0,v0 ; (delay) maddu v0,v1,v1
            const int64_t squareX = int64_t(int32_t(r.u32(v0))) * int64_t(int32_t(r.u32(v0)));
            setHiLoFromSigned(c, squareX);
            r.s32(v0, maddUnsigned(c, r.u32(v1), r.u32(v1)));
            return leafReturn(g, 0x9B338C);
        }

        // 0x9B3440 (inferred: the heading from a record's position (floats +16, +24) to the point (f12, f13), as an
        // angle from atan2 of the truncated offsets, masked to 16 bits). Calls 0x1CD6B0 (atan2) with a0 = -dz, a1 = dx.
        Result angleFromRecordToPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            const uint32_t rec = r.u32(a0);
            c->f[1] = g.read<float>(rec + 24);                         // lwc1 f1,24(a0)
            c->f[0] = g.read<float>(rec + 16);                         // lwc1 f0,16(a0)
            c->f[1] = ps2::sub(c->f[13], c->f[1]);                     // sub.s f1,f13,f1
            c->f[0] = ps2::sub(c->f[12], c->f[0]);                     // sub.s f0,f12,f0
            c->f[1] = std::bit_cast<float>(ps2::truncToInt(c->f[1]));  // trunc.w.s f1,f1
            c->f[0] = std::bit_cast<float>(ps2::truncToInt(c->f[0]));  // trunc.w.s f0,f0
            r.s32(v0, uint32_t(std::bit_cast<int32_t>(c->f[1])));      // mfc1 v0,f1: dz
            r.s32(a1, uint32_t(std::bit_cast<int32_t>(c->f[0])));      // mfc1 a1,f0: dx
            r.s32(a0, 0u - r.u32(v0));                                 // negu a0,v0 (delay slot of the jal)
            PES6_CALL(0x1CD6B0, 0x9B3468);
            r.s32(v0, r.u32(v0) & 0xFFFF);                             // andi v0,v0,0xffff
            return frame.restoreAndReturn(0x9B3478);
        }

        // 0x96CFF0 (inferred: a short chain of conditional updates on a player/object: 0x997EB0 decides, and when it
        // says yes, 0x99EAE0 then 0x96CAB0 run on the same object; a backward `b` at 0x96D024 is a checkpoint).
        Result chainedUpdate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(s0, r.u32(a0));                                 // move s0,a0 (delay slot of the first jal)
            PES6_CALL(0x997EB0, 0x96CFFC);
            if (r(v0) != 0)                                       // bnezl v0: the delay slot runs only when taken
            {
                r.s32(a0, r.u32(s0));                             // move a0,s0
                PES6_CALL(0x99EAE0, 0x96D014);
                r.s32(a0, r.u32(s0));                             // move a0,s0 (delay slot of the second jal)
                PES6_CALL(0x96CAB0, 0x96D01C);
                PES6_BACK(0x96D024, 0x96D00C);                    // b 0x96d00c: backward
            }
            return frame.restoreAndReturn(0x96D030);
        }

        // 0xC17E10 and 0xC17DC0 (inferred names: a byte table of 32 entries per team, indexed by team (a0 & 0xff, must
        // be < 2) and slot (a1 & 0xff, must be < 32); 255 when out of range). The C17DC0 variant reads at +128.
        Result lookupTeamSlotByte(Guest &g, uint32_t tableExtra, uint32_t jrPc)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, r.u32(a0) & 0xFF);            // andi v0,a0,0xff: team
            r.s32(a0, 0xCCAE40);                    // lui/addiu: the table base
            r.s32(at, int32_t(r.u32(v0)) < 2 ? 1 : 0);
            if (r(at) == 0)
            {
                r.s32(v0, 255);
                return leafReturn(g, jrPc);
            }
            r.s32(v1, r.u32(a1) & 0xFF);            // andi v1,a1,0xff: slot
            r.s32(at, int32_t(r.u32(v1)) < 32 ? 1 : 0);
            if (r(at) == 0)
            {
                r.s32(v0, 255);
                return leafReturn(g, jrPc);
            }
            r.s32(v0, r.u32(v0) << 5);              // sll v0,v0,5
            r.s32(v0, r.u32(a0) + r.u32(v0));       // table + 32 * team
            r.s32(v0, r.u32(v1) + r.u32(v0));       // + slot
            r.u64(v0, g.read<uint8_t>(r.u32(v0) + tableExtra));
            return leafReturn(g, jrPc);
        }

        // 0xC35550 (inferred: calls 0xBF6280 and expects 16, then polls 0x9E1C90 until it returns 9; 1 when it does, else
        // 0). The bne back to 0xC3556C is a backward branch (checkpoint); the beql only runs its delay slot when taken.
        Result checkStateNineAfterCode16(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            PES6_CALL(0xBF6280, 0xC35558);
            r.s32(v1, 16);                                        // li v1,16
            if (r(v0) == r(v1))                                   // beql
            {
                r.s32(a0, 3);                                     // li a0,3 (only when taken)
                PES6_CALL(0x9E1C90, 0xC35574);
                r.s32(v1, r.u32(v0) & 0xFF);                      // andi v1,v0,0xff
                r.s32(v0, 9);                                     // li v0,9
                if (r(v1) != r(v0))                               // bne back to 0xC3556C
                {
                    PES6_BACK(0xC35584, 0xC3556C);
                    r.s32(v0, 0);                                 // b 0xc35590 (move v0,zero)
                }
                else
                {
                    r.s32(v0, 1);                                 // li v0,1
                }
            }
            else
            {
                r.s32(v0, 0);                                     // b 0xc35590 (move v0,zero)
            }
            return frame.restoreAndReturn(0xC35594);
        }

        // 0xBD95C0 (inferred: calls 0x9E1C90 with a0 = 1, expects 12 in its low byte, then asks 0xBF6280; 1 when that
        // answer is zero, else 0). The bnez back to 0xBD95E0 is a backward branch (checkpoint).
        Result checkStateTwelveThenBlocker(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(a0, 1);                                         // li a0,1 (delay slot of the jal)
            PES6_CALL(0x9E1C90, 0xBD95C8);
            r.s32(v1, r.u32(v0) & 0xFF);                          // andi v1,v0,0xff
            r.s32(v0, 12);                                        // li v0,12
            if (r(v1) == r(v0))
            {
                PES6_CALL(0xBF6280, 0xBD95E8);
                if (r(v0) != 0)                                   // bnez back to 0xBD95E0: a checkpoint
                {
                    PES6_BACK(0xBD95F0, 0xBD95E0);
                    r.s32(v0, 0);                                 // b 0xbd95fc (move v0,zero)
                }
                else
                {
                    r.s32(v0, 1);                                 // li v0,1
                }
            }
            else
            {
                r.s32(v0, 0);                                     // b 0xbd95fc (move v0,zero)
            }
            return frame.restoreAndReturn(0xBD9600);
        }

        // 0x93FDF0 (inferred: match start-up; calls seven setup routines in order, then sets the flag byte at gp-19572 to 1).
        Result initMatchModules(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(a0, 0);                                         // move a0,zero (delay slot of the first jal)
            PES6_CALL(0x17E120, 0x93FDF8);
            PES6_CALL(0x26EDE0, 0x93FE00);
            PES6_CALL(0x1ABA10, 0x93FE08);
            PES6_CALL(0x1A6570, 0x93FE10);
            PES6_CALL(0x1A96D0, 0x93FE18);
            PES6_CALL(0x1A70C0, 0x93FE20);
            PES6_CALL(0x1B0FD0, 0x93FE28);
            r.s32(v1, 1);                                         // li v1,1
            g.write<uint8_t>(gpAddr(g, -19572), uint8_t(r.u32(v1))); // sb v1,-19572(gp)
            return frame.restoreAndReturn(0x93FE3C);
        }

        // 0xC89600 (inferred name: Pes6Hud_GetElementAlpha). Calls 0x1EE4F0 with a0 = the element's pointer from the
        // table at 0xCCCE4C (indexed by a0 * 4) and a1 = the address of a byte in the frame (cleared first); returns
        // that byte.
        Result elementAlpha(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v0, 0xCCCE4C);                                  // lui/addiu: table base
            r.s32(v1, r.u32(a0) << 2);                            // sll v1,a0,2
            r.s32(v0, r.u32(v0) + r.u32(v1));                     // addu v0,v0,v1
            r.s32(a0, g.read<uint32_t>(r.u32(v0)));               // lw a0,0(v0)
            r.s32(a1, r.u32(spr) + 31);                           // addiu a1,sp,31
            g.write<uint8_t>(r.u32(spr) + 31, 0);                 // sb zero,31(sp) (delay slot of the jal)
            PES6_CALL(0x1EE4F0, 0xC89620);
            r.u64(v0, g.read<uint8_t>(g.sp() + 31));              // lbu v0,31(sp)
            return frame.restoreAndReturn(0xC89634);
        }

        // 0xC72100 Pes6Hud_IsPlayerPanelVisible (tsv name). Stores the panel index at gp-19280; the panel's display bit
        // (bit 0 of the byte at 0xCCBD30 + 80 * index + 41) when its instance (table 0xCCBD28) is present, else 0.
        Result isPlayerPanelVisible(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, 0xCCBD28);                                  // lui/addiu: instance table
            r.s32(a1, r.u32(a0) << 2);                            // sll a1,a0,2
            g.write<uint32_t>(gpAddr(g, -19280), r.u32(a0));      // sw a0,-19280(gp)
            r.s32(v1, r.u32(v1) + r.u32(a1));                     // addu v1,v1,a1
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));               // lw v1,0(v1)
            r.s32(v0, 0);                                         // move v0,zero (delay slot of the beqz)
            if (r(v1) != 0)
            {
                r.s32(v1, r.u32(a1) + r.u32(a0));                 // addu v1,a1,a0: 5 * index
                r.s32(v0, 0xCCBD30);                              // lui/addiu: panel table
                r.s32(v1, r.u32(v1) << 4);                        // sll v1,v1,4: 80 * index
                r.s32(v0, r.u32(v0) + r.u32(v1));                 // addu v0,v0,v1
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + 41));       // lbu v0,41(v0)
                r.s32(v0, r.u32(v0) & 1);                         // andi v0,v0,0x1
            }
            return leafReturn(g, 0xC7213C);
        }

        // 0xC76E80 (inferred: copies the current position triple from the record at gp-32252 (floats +16 x, +20 y,
        // +24 z; zeros when there is none) to the three optional output pointers a0, a1, a2).
        Result readCurrentTriple(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, g.read<uint32_t>(gpAddr(g, -32252)));       // lw v1,-32252(gp)
            c->f[2] = 0.0f;                                       // mtc1 zero,f2
            c->f[1] = c->f[2];                                    // mov.s f1,f2
            c->f[0] = c->f[2];                                    // mov.s f0,f2 (delay slot of the beqz: always runs)
            if (r.u32(v1) != 0)
            {
                const uint32_t rec = r.u32(v1);
                c->f[2] = g.read<float>(rec + 16);
                c->f[1] = g.read<float>(rec + 20);
                c->f[0] = g.read<float>(rec + 24);
            }
            if (r(a0) != 0) g.write<float>(r.u32(a0), c->f[2]);
            if (r(a1) != 0) g.write<float>(r.u32(a1), c->f[1]);
            if (r(a2) != 0) g.write<float>(r.u32(a2), c->f[0]);
            return leafReturn(g, 0xC76EC8);
        }

        // 0xC76FA0 (inferred: copies three floats (+224, +228, +232) of the record pointed to by the global at
        // 0xCCBE04 to the optional pointers a0, a1, a2; each block reloads the pointer as the original does).
        Result copyTripleFromRecord(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            if (r(a0) != 0)
            {
                r.s32(v1, g.read<uint32_t>(0xCCBE04));            // lui/lw
                c->f[0] = g.read<float>(r.u32(v1) + 224);         // lwc1 f0,224(v1)
                g.write<float>(r.u32(a0), c->f[0]);               // swc1 f0,0(a0)
            }
            if (r(a1) != 0)
            {
                r.s32(v1, g.read<uint32_t>(0xCCBE04));
                c->f[0] = g.read<float>(r.u32(v1) + 228);
                g.write<float>(r.u32(a1), c->f[0]);
            }
            if (r(a2) != 0)
            {
                r.s32(v1, g.read<uint32_t>(0xCCBE04));
                c->f[0] = g.read<float>(r.u32(v1) + 232);
                g.write<float>(r.u32(a2), c->f[0]);
            }
            return leafReturn(g, 0xC76FE8);
        }

        // 0xA07FC0 (inferred: 1 when the record's role byte (+22) is none of 69, 17, 20, 16, 24; else 0).
        Result isStandardRoleCode(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.u64(v1, g.read<uint8_t>(r.u32(a0) + 22));           // lbu v1,22(a0)
            const uint64_t code = r(v1);
            const bool special = code == 69 || code == 17 || code == 20 || code == 16 || code == 24;
            r.s32(v0, special ? 0 : 1);
            return leafReturn(g, 0xA0800C);
        }

        // 0xA07C00 (inferred: 1 when the record's sub-type (halfword at +48 of the pointer at +4) is 423, 1000, 302, 25,
        // 0 or 447; else 0).
        Result isSpecialPlayerClass(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v1, g.read<uint32_t>(r.u32(a0) + 4));           // lw v1,4(a0)
            r.u64(v1, g.read<uint16_t>(r.u32(v1) + 48));          // lhu v1,48(v1)
            const uint64_t type = r(v1);
            const bool special = type == 423 || type == 1000 || type == 302 || type == 25 || type == 0 || type == 447;
            r.s32(v0, special ? 1 : 0);
            return leafReturn(g, 0xA07C58);
        }

        // 0xA0BAC0 (inferred: 1 when the record's sub-record (pointer at +4 of a0's pointer) has bits 1..7 of its byte
        // +13 equal to 1, or its halfword +48 is 193 or 200; else 0). v1 keeps the value that decided.
        Result isRestrictedRecordState(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t outer = g.read<uint32_t>(r.u32(a0) + 4);
            r.s32(a0, outer);                                     // lw a0,4(a0)
            r.s32(v0, 1);                                         // li v0,1
            const uint32_t sub = g.read<uint32_t>(r.u32(a0) + 4);
            r.s32(v1, sub);                                       // lw v1,4(a0)
            r.u64(v1, g.read<uint8_t>(r.u32(v1) + 13));           // lbu v1,13(v1)
            r.u64(v1, (r(v1) << 56) >> 57);                       // dsll32 24 ; dsrl32 25: bits 1..7 of the byte
            if (r(v1) == r(v0))
                return leafReturn(g, 0xA0BB0C);                   // v0 = 1
            r.u64(v1, g.read<uint16_t>(r.u32(a0) + 48));          // lhu v1,48(a0)
            r.s32(v0, 193);
            if (r(v1) == r(v0))
            {
                r.s32(v0, 1);
                return leafReturn(g, 0xA0BB0C);
            }
            r.s32(v0, 200);
            if (r(v1) == r(v0))
            {
                r.s32(v0, 1);
                return leafReturn(g, 0xA0BB0C);
            }
            r.s32(v0, 0);
            return leafReturn(g, 0xA0BB0C);
        }

        // 0x952A90 (inferred: a 16-bit value (a0) is rounded into one of eight buckets (+4096, then the 0xE000 bits, then
        // >> 13 with the sign of the original); returns 1 when the byte a1 & 0xff is at least the bucket's byte of the
        // table at 0xCB5374).
        Result bucketThreshold(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            r.s32(v0, r.u32(a0) & 0xFFFF);                        // andi v0,a0,0xffff
            r.s32(v0, r.u32(v0) + 4096);                          // addiu v0,v0,4096
            r.s32(v0, r.u32(v0) & 0xE000);                        // andi v0,v0,0xe000
            r.s32(a0, uint32_t(int32_t(r.u32(v0)) >> 13));        // sra a0,v0,13 (delay slot: runs on both paths)
            if (int32_t(r.u32(v0)) < 0)                           // bgez not taken: never for 0..0xE000, kept as is
            {
                r.s32(v0, r.u32(v0) + 8191);
                r.s32(a0, uint32_t(int32_t(r.u32(v0)) >> 13));
            }
            r.s32(v1, 0xCB5374);                                  // lui/addiu: the threshold table
            r.s32(v0, r.u32(a1) & 0xFF);                          // andi v0,a1,0xff
            r.s32(v1, r.u32(v1) + r.u32(a0));                     // addu v1,v1,a0
            r.u64(v1, g.read<uint8_t>(r.u32(v1)));                // lbu v1,0(v1)
            r.u64(v0, int32_t(r.u32(v0)) < int32_t(r.u32(v1)) ? 1 : 0); // slt v0,v0,v1
            r.s32(v0, r.u32(v0) ^ 1);                             // xori v0,v0,1
            return leafReturn(g, 0x952AC4);
        }

        // 0x9B3350 is above; 0xC8ADB0 and 0xC8AD70 call through a pointer (jalr) and are not rewritten here.

        Rewrite make(const char *name, uint32_t addr, RewriteFn fn, uint32_t returns)
        {
            Rewrite r{.name = name, .group = "w06", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            return r;
        }
    }

    void addW06Rewrites()
    {
        const uint32_t v0Result = 1u << v0;
        add(make("Pes6Match_InitModules", 0x93FDF0, initMatchModules, 0));
        add(make("Pes6Match_BucketThreshold", 0x952A90, bucketThreshold, v0Result));
        add(make("Pes6Player_IsStandardRoleCode", 0xA07FC0, isStandardRoleCode, v0Result));
        add(make("Pes6Player_IsSpecialPlayerClass", 0xA07C00, isSpecialPlayerClass, v0Result));
        add(make("Pes6Player_IsRestrictedRecordState", 0xA0BAC0, isRestrictedRecordState, v0Result));
        add(make("Pes6Match_CheckStateTwelveThenBlocker", 0xBD95C0, checkStateTwelveThenBlocker, v0Result));
        add(make("Pes6Match_PositionTableByte", 0xC17E10,
                 [](Guest &g) { return lookupTeamSlotByte(g, 0, 0xC17E4C); }, v0Result));
        add(make("Pes6Match_PositionTableByteAt128", 0xC17DC0,
                 [](Guest &g) { return lookupTeamSlotByte(g, 128, 0xC17DFC); }, v0Result));
        add(make("Pes6Match_CheckStateNineAfterCode16", 0xC35550, checkStateNineAfterCode16, v0Result));
        add(make("Pes6Match_ReadCurrentTriple", 0xC76E80, readCurrentTriple, 0));
        add(make("Pes6Match_CopyTripleFromRecord", 0xC76FA0, copyTripleFromRecord, 0));
        add(make("Pes6Hud_IsPlayerPanelVisible", 0xC72100, isPlayerPanelVisible, v0Result));
        add(make("Pes6Hud_GetElementAlpha", 0xC89600, elementAlpha, v0Result));
        add(make("Pes6Heading_AngleFromRecordToPoint", 0x9B3440, angleFromRecordToPoint, v0Result));
        add(make("Pes6Player_SquaredDistanceXZ", 0x9B3350, squaredDistanceXZ, v0Result));
        add(make("Pes6Player_TickCountdownsAndTally", 0x9617B0, tickCountdownsAndTally, 0));
        add(make("Pes6Pad_FindSelectingSlot", 0x997E10, findSelectingSlot, v0Result));
        add(make("Pes6Player_IsPadSelected", 0x997E60, isPadSelected, v0Result));
        add(make("Pes6Player_ChainedUpdate", 0x96CFF0, chainedUpdate, 0));
    }
}
