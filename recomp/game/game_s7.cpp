// Session 7 (group "s7"): small match-overlay functions written by hand.
// Hex addresses are the original's. Every rewrite reproduces the registers the original leaves (including the
// upper halves, which SET_GPR_* keep), the HI/LO of its multiplications, the stack frame it writes, and the
// checkpoints (backward branches) where the original can stop.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // Register access with the MIPS semantics the game's code relies on: writes replace the low 64 bits and keep
        // the upper 64 bits (SET_GPR_*), which the game later stores with sq/lq.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The multiplier's result: LO and HI get the sign-extended 32-bit halves, the destination the low word.
        void product(R5900Context *c, int dest, uint64_t value)
        {
            c->lo = uint64_t(int64_t(int32_t(value)));
            c->hi = uint64_t(int64_t(int32_t(value >> 32)));
            if (dest) SET_GPR_S32(c, dest, int32_t(value));
        }

        void multiply(R5900Context *c, int dest, int lhs, int rhs)
        {
            product(c, dest, uint64_t(int64_t(GPR_S32(c, lhs)) * int64_t(GPR_S32(c, rhs))));
        }

        // A call of a game function through the table, as JAL at `site` (ra = site + 8). The callee's stop returns
        // Resumed at once; the original continues in the callee and comes back to site + 8.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
        // A backward branch of the original (the delay slot has already run): a real checkpoint at `head`.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // 9B45F0. Returns the replay control byte at 0xCBAA0C (two bytes below the playback state 0xCBAA0E),
        // zero-extended into v0. Called by the match tick with the other controller and AI passes.
        Result readReplayControlByte(Guest &g)
        {
            auto *c = g.ctx();
            // lui v0,0xCC then lbu v0,-0x55F4(v0): the address is 0xCBAA0C
            SET_GPR_S32(c, v0, int32_t(0xCC0000u));
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(0xCBAA0Cu));
            c->branch_pc = 0x9B45F4u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // B25A50. Takes the pending flag of byte 0xCBBE90: returns its bit 0 and writes the byte back with that bit
        // cleared (the incoming bit is the constant 0 of a1, so nothing is ever set). The other bits stay.
        Result takePendingFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kFlagByte = 0xCBBE90u;
            r.s32(v1, 0xCC0000u);                         // lui v1: base of the global block
            r.u64(a1, 0);                                 // andi a1,zero,1: the incoming bit
            SET_GPR_ZE32(c, a2, g.read<uint8_t>(kFlagByte)); // lbu a2: the byte as it is
            const uint64_t before = r(a2);
            r.u64(a0, (before & ~uint64_t(1)) | r(a1));   // keep bits 1..7, set the incoming bit
            g.write<uint8_t>(kFlagByte, uint8_t(r.u32(a0)));  // sb a0 (in the delay slot of the return)
            r.u64(v0, before & 1);                        // the flag that was pending
            c->branch_pc = 0xB25A70u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // C7BAA0. Runs the fade of component 17 (0xC7BC70) only when its record exists (the word at gp-0x4B1C is
        // set when the component is loaded). Otherwise it just returns.
        Result tickComponent17IfLoaded(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 16;
            if ((frame & 15) || !Guest::isPlainRam(frame, 16)) return Result::Declined;
            r.s32(spr, frame);
            g.write64(frame, g.reg64(ra));                // sd ra,0(sp)
            const int32_t record = g.read<int32_t>(uint32_t(g.reg(gp) - 0x4B1Cu));
            r.s32(v1, uint32_t(record));                  // lw v1,-0x4B1C(gp)
            if (record != 0)
                PES6_CALL(0xC7BC70u, 0xC7BAB4u);          // fade component 17, returns to 0xC7BABC
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame));  // ld ra,0(sp) (both paths)
            c->branch_pc = 0xC7BAC0u;
            c->in_delay_slot = false;
            r.s32(spr, frame + 16);                       // addiu sp,sp,16 in the delay slot of jr
            g.ret();
            return Result::Done;
        }

        // C936B0. Refreshes the four indicator elements of both teams (0xC93860 for team 0, then team 1). The side
        // flag at 0x591DCC swaps the teams' indicators: the second argument is team ^ side.
        Result refreshTeamIndicators(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 32;
            if ((frame & 15) || !Guest::isPlainRam(frame, 32)) return Result::Declined;
            r.s32(spr, frame);
            g.write64(frame + 16, g.reg64(ra));           // sd ra,16(sp)
            g.write128(frame, g.reg128(s0));              // sq s0,0(sp)
            r.u64(s0, 0);                                 // team counter: 0, then 1
            for (;;)
            {
                const uint64_t team = r(s0);
                const uint64_t side = g.read<uint8_t>(0x591DCCu);
                const uint64_t indicatorState = team ^ side;
                r.u64(a0, team & 0xFF);                   // first argument: the team
                r.u64(v0, indicatorState);                // second argument source: team ^ side
                r.u64(a1, indicatorState & 0xFF);
                PES6_CALL(0xC93860u, 0xC936D0u);          // refresh this team's four elements
                r.s32(s0, r.u32(s0) + 1);                    // addiu s0,s0,1 (the live s0)
                r.u64(v1, int64_t(r.s(s0)) < 2 ? 1 : 0); // slti v1,s0,2
                if (r(v1) == 0)
                    break;
                PES6_BACK(0xC936E0u, 0xC936C0u);          // loop back to the next team
            }
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            c->branch_pc = 0xC936F0u;
            c->in_delay_slot = false;
            r.s32(spr, frame + 32);
            g.ret();
            return Result::Done;
        }

        // 9B6B90. The referee's stoppage check: returns 1 when play is whistled dead this tick, 0 otherwise.
        // Checks in order: time expired (0xBC54E0), foul (0xB985A0, Pes6Foul_Tick), offside (0xBC2630),
        // out of play or goal (0x9B2870, returns a count, positive = stop). The first that stops the game decides.
        Result arbitrate(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 32;
            if ((frame & 15) || !Guest::isPlainRam(frame, 32)) return Result::Declined;
            r.s32(spr, frame);
            g.write64(frame + 16, g.reg64(ra));           // sd ra,16(sp)
            g.write128(frame, g.reg128(s0));              // sq s0,0(sp)
            r.s32(s0, 1);                                 // "whistled" value, set in the delay slot of the first call
            bool whistled = false;
            PES6_CALL(0xBC54E0u, 0x9B6B9Cu);              // time expired?
            whistled = r(v0) != 0;
            if (!whistled)
            {
                PES6_CALL(0xB985A0u, 0x9B6BB4u);          // foul?
                whistled = r(v0) != 0;
            }
            if (!whistled)
            {
                PES6_CALL(0xBC2630u, 0x9B6BC4u);          // offside?
                whistled = r(v0) != 0;
            }
            if (!whistled)
            {
                PES6_CALL(0x9B2870u, 0x9B6BD4u);          // out of play or goal (a count, positive = stop)
                whistled = r.s(v0) > 0;
            }
            if (!whistled)
                r.u64(s0, 0);                             // move s0,zero: no stoppage
            r.u64(v0, r(s0));                             // the result is s0
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            c->branch_pc = 0x9B6BF8u;
            c->in_delay_slot = false;
            r.s32(spr, frame + 32);
            g.ret();
            return Result::Done;
        }

        // 9A3110. Pes6Replay_RewindPadCursor. The input-history cursor (controller record at gp-0x4C60, cursor at
        // +0x30) steps back one entry while the history is on (byte 0x591DD6) and the controller is not guarded
        // (+0x78 == 0). When the cursor goes negative it wraps by the buffer size (+0xC entries x +0x10 bytes).
        // In a network match (game mode byte 0x591C09 == 5) three predicates of the match decide whether it moves.
        Result rewindPadCursor(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 48;
            if ((frame & 15) || !Guest::isPlainRam(frame, 48)) return Result::Declined;
            r.s32(spr, frame);
            g.write64(frame + 32, g.reg64(ra));           // sd ra,32(sp)
            g.write128(frame + 16, g.reg128(s1));         // sq s1,16(sp)
            g.write128(frame, g.reg128(s0));              // sq s0,0(sp)

            r.u64(s1, 0);                                 // "may move the cursor" flag, off by default
            const uint8_t historyOn = g.read<uint8_t>(0x591DD6u);
            SET_GPR_ZE32(c, v1, historyOn);               // lbu v1
            if (historyOn != 0)
            {
                const uint8_t gameMode = g.read<uint8_t>(0x591C09u);
                SET_GPR_ZE32(c, a0, gameMode);            // lbu a0
                r.s32(v1, 5);                             // li v1,5
                r.s32(s0, 1);                             // li s0,1 (the flag of the network path, kept until its end)
                if (gameMode != 5)
                {
                    r.s32(s1, 1);                         // ordinary match: the cursor moves
                }
                else
                {
                    // network match: the cursor moves when one of the three predicates is true. B29B90 is asked only
                    // when B29E20 said no, B29C80 only while the answer is still no.
                    r.u64(v1, 1);                         // (mode ^ 5) == 0
                    PES6_CALL(0xB29E20u, 0x9A31ACu);
                    r.u64(v1, r(v0) != 0);
                    if (r(v1) != 0)
                    {
                        PES6_CALL(0xB29B90u, 0x9A31C0u);
                        r.u64(v1, r(v0) != 0);
                    }
                    if (r(v1) == 0)
                    {
                        PES6_CALL(0xB29C80u, 0x9A31D4u);
                        r.u64(v1, r(v0) != 0);
                    }
                    if (r(v1) != 0)
                    {
                        // the original leaves s0 = 1 and s1 = 0 at its checkpoint, then sets s1 = 1 after it
                        PES6_BACK(0x9A31E0u, 0x9A3144u);
                        r.s32(s1, 1);
                    }
                    else
                    {
                        r.u64(s0, 0);                     // move s0,zero before the branch back
                        PES6_BACK(0x9A31E8u, 0x9A3144u);  // s1 stays 0: no cursor move
                    }
                }
            }

            if (r(s1) != 0)
            {
                // the controller record and its guard
                const uint32_t ctrl = uint32_t(g.read<int32_t>(uint32_t(g.reg(gp) - 0x4C60u)));
                r.s32(a0, ctrl);                          // lw a0,-0x4C60(gp)
                const int32_t guard = g.read<int32_t>(ctrl + 0x78);
                r.s32(v1, uint32_t(guard));               // lw v1,0x78(a0)
                if (guard == 0)
                {
                    // step the cursor back one entry; the new value is in a1 (the delay slot sets a2 = record + 8)
                    const int32_t stepped = int32_t(g.read<uint32_t>(ctrl + 0x30) - 1u);
                    r.s32(v1, uint32_t(stepped));
                    g.write<uint32_t>(ctrl + 0x30, uint32_t(stepped));   // sw v1,0x30(a0)
                    const int32_t cursor = int32_t(g.read<uint32_t>(ctrl + 0x30));
                    r.s32(a1, uint32_t(cursor));          // lw a1,0x30(a0)
                    r.s32(a2, ctrl + 8);                  // addiu a2,a0,8
                    if (cursor < 0)
                    {
                        // wrap: add the buffer size, entries (+0xC) times the entry size (+0x10)
                        r.s32(a0, uint32_t(g.read<int32_t>(ctrl + 0x0C)));   // lw a0,4(a2)
                        r.s32(v1, uint32_t(g.read<int32_t>(ctrl + 0x10)));   // lw v1,8(a2)
                        multiply(c, v1, a0, v1);          // mult v1,a0,v1 (LO/HI as the multiplier leaves them)
                        r.s32(v1, uint32_t(cursor) + r.u32(v1));             // addu v1,a1,v1
                        g.write<uint32_t>(ctrl + 0x30, r.u32(v1));           // sw v1,0x28(a2)
                    }
                }
            }

            // restore: ra, s1, s0 and sp (the same on every path)
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            c->branch_pc = 0x9A31FCu;
            c->in_delay_slot = false;
            r.s32(spr, frame + 48);
            g.ret();
            return Result::Done;
        }
        // The blocks of Pes6Player_DispatchKeeperMovement, by the address of their first instruction (the targets of
        // the mode table at 0xCB3700).
        enum KeeperBlock : int
        {
            kNoBlock = -1,
            kBlockCoverMode0,  // 0xC20690: AA7B70 with the four arguments
            kBlockAAE520,      // 0xC206B0: AAE520(s4, s1, 1, 0)
            kBlockAFAF60,      // 0xC206CC: AFAF60 with the four arguments
            kBlockAF8870,      // 0xC206EC: AF8870 with the four arguments (also the default for modes >= 9)
            kBlockAA74B0,      // 0xC2070C: AA74B0 with the four arguments
            kBlockRange,       // 0xC2072C: the two players' distances to the keeper, then AA4A30 or AA7B70
            kBlockClass157,    // 0xC2077C: AA3980 for class 157, AA5D60 for the others
            kBlockCoverB7,     // 0xC207E4: AA7B70 with the four arguments
        };

        KeeperBlock blockAt(uint32_t addr)
        {
            switch (addr)
            {
            case 0xC20690u: return kBlockCoverMode0;
            case 0xC206B0u: return kBlockAAE520;
            case 0xC206CCu: return kBlockAFAF60;
            case 0xC206ECu: return kBlockAF8870;
            case 0xC2070Cu: return kBlockAA74B0;
            case 0xC2072Cu: return kBlockRange;
            case 0xC2077Cu: return kBlockClass157;
            case 0xC207E4u: return kBlockCoverB7;
            default: return kNoBlock;
            }
        }

        // A call from the routine's body: the return address is site + 8, as JAL does.
        bool callFrom(Guest &g, uint32_t target, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.call(target, site);
        }

        // The four keeper arguments: a0..a3 = keeper, s3, s2, s1 and t0 = s0 (the routine's inputs)
        void keeperArgs(Regs &r)
        {
            r.u64(a0, r(s4));
            r.u64(a1, r(s3));
            r.u64(a2, r(s2));
            r.u64(a3, r(s1));
            r.u64(t0, r(s0));
        }

        // C20600. Pes6Player_DispatchKeeperMovement: the goalkeeper's movement mode (halfword +0x3A, nine modes)
        // picks one locomotion routine. Two adjustments come first: a class-1 keeper in mode 0 becomes mode 2 when the
        // byte 0x591BBC is below 2, and a class-163 keeper in mode 4 becomes mode 2. Modes 0..8 read their routine from
        // the table at 0xCB3700; mode 9 and above take the default routine.
        Result dispatchKeeperMovement(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            constexpr uint32_t kModeTable = 0xCB3700u;
            const uint32_t frame = g.sp() - 96;
            if ((frame & 15) || !Guest::isPlainRam(frame, 96) || !Guest::isPlainRam(kModeTable, 36))
                return Result::Declined;
            for (uint32_t m = 0; m < 9; ++m)
                if (blockAt(g.read<uint32_t>(kModeTable + 4 * m)) == kNoBlock)
                    return Result::Declined;             // a table target this rewrite does not know: nothing done yet

            // prologue: save ra and the callee-saved registers, take the inputs
            r.s32(v0, 1);                                // li v0,1 (compared with the class-1 test)
            r.s32(spr, frame);
            g.write64(frame + 80, g.reg64(ra));
            g.write128(frame + 64, g.reg128(s4));
            g.write128(frame + 48, g.reg128(s3));
            g.write128(frame + 32, g.reg128(s2));
            g.write128(frame + 16, g.reg128(s1));
            g.write128(frame, g.reg128(s0));
            r.u64(s4, r(a0));                            // the keeper record
            r.u64(s3, r(a1));
            r.u64(s2, r(a2));
            r.u64(s1, r(a3));
            r.u64(s0, r(t0));
            const uint32_t keeper = r.u32(s4);

            // 1. class-1 keeper in mode 0 with the byte 0x591BBC below 2: mode 2
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(keeper + 0x24));
            if (r(v1) == r(v0))
            {
                SET_GPR_S32(c, v0, 0x590000u);                             // lui v0,0x59
                SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x591BBCu));           // lbu v0,7100(v0)
                r.u64(at, r(v0) < 2);                                      // sltiu at,v0,2
                if (r(at) != 0)
                {
                    SET_GPR_ZE32(c, v0, g.read<uint16_t>(keeper + 0x3A));  // lhu v0,58(s4)
                    if (r(v0) == 0)
                    {
                        r.s32(v0, 2);                                      // li v0,2
                        g.write<uint16_t>(keeper + 0x3A, 2);               // sh v0,58(s4)
                    }
                }
            }

            // 2. class-163 keeper in mode 4: mode 2
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(keeper + 0x16));           // lbu v1,22(s4): the class
            r.s32(v0, 163);                                                // li v0,163
            if (r(v1) == 163)
            {
                SET_GPR_ZE32(c, v1, g.read<uint16_t>(keeper + 0x3A));      // lhu v1,58(s4)
                r.s32(v0, 4);                                              // li v0,4
                if (r(v1) == 4)
                {
                    r.s32(v0, 2);                                          // li v0,2
                    g.write<uint16_t>(keeper + 0x3A, 2);                   // sh v0,58(s4)
                }
            }

            // 3. the routine: the mode's table entry, or the default for modes 9 and above
            const uint32_t mode = g.read<uint16_t>(keeper + 0x3A);
            SET_GPR_ZE32(c, v0, mode);                                     // lhu v0,58(s4)
            r.u64(at, mode < 9);                                           // sltiu at,v0,9
            uint32_t target = 0xC206ECu;                                   // the default routine (AF8870)
            if (mode < 9)
            {
                r.s32(v1, kModeTable);                                     // lui v1,0xcb; addiu v1,v1,14080
                target = g.read<uint32_t>(kModeTable + 4 * mode);
                r.s32(v0, target);                                         // the entry, loaded into v0
            }
            switch (blockAt(target))
            {
            case kBlockCoverMode0:
                keeperArgs(r);
                if (!callFrom(g, 0xAA7B70u, 0xC206A0u)) return Result::Resumed;
                break;
            case kBlockAAE520:
                r.u64(a0, r(s4));
                r.u64(a1, r(s1));
                r.s32(a2, 1);
                r.u64(a3, 0);
                if (!callFrom(g, 0xAAE520u, 0xC206BCu)) return Result::Resumed;
                break;
            case kBlockAFAF60:
                keeperArgs(r);
                if (!callFrom(g, 0xAFAF60u, 0xC206DCu)) return Result::Resumed;
                break;
            case kBlockAF8870:
                keeperArgs(r);
                if (!callFrom(g, 0xAF8870u, 0xC206FCu)) return Result::Resumed;
                break;
            case kBlockAA74B0:
                keeperArgs(r);
                if (!callFrom(g, 0xAA74B0u, 0xC2071Cu)) return Result::Resumed;
                break;
            case kBlockRange:
            {
                // the two players' ranges (9B30B0 of the player index, with the range at +0x26) must both be below 17
                SET_GPR_ZE32(c, a1, g.read<uint16_t>(r.u32(s4) + 0x26));  // lhu a1,38(s4)
                r.u64(a0, r(s2));
                if (!callFrom(g, 0x9B30B0u, 0xC20730u)) return Result::Resumed;
                r.u64(v0, r(v0) & 0xFFFF);                             // andi v0,v0,0xffff
                r.u64(at, r(v0) < 17);                                 // sltiu at,v0,17
                bool inRange = r(at) != 0;
                if (inRange)
                {
                    SET_GPR_ZE32(c, a1, g.read<uint16_t>(r.u32(s4) + 0x26));
                    r.u64(a0, r(s3));
                    if (!callFrom(g, 0x9B30B0u, 0xC20750u)) return Result::Resumed;
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r(v0) < 17);
                    inRange = r(at) != 0;
                }
                if (inRange)
                {
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s3));
                    r.s32(a2, 701);
                    if (!callFrom(g, 0xAA4A30u, 0xC2076Cu)) return Result::Resumed;
                }
                else
                {
                    keeperArgs(r);
                    if (!callFrom(g, 0xAA7B70u, 0xC207F4u)) return Result::Resumed;
                }
                break;
            }
            case kBlockClass157:
            {
                SET_GPR_ZE32(c, v1, g.read<uint8_t>(r.u32(s4) + 0x16));   // lbu v1,22(s4)
                r.s32(v0, 157);                                        // li v0,157
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                r.u64(a2, r(s2));
                if (r(v1) != 157)
                {
                    if (!callFrom(g, 0xAA5D60u, 0xC207A8u)) return Result::Resumed;
                }
                else
                {
                    if (!callFrom(g, 0xAA3980u, 0xC20794u)) return Result::Resumed;
                }
                break;
            }
            case kBlockCoverB7:
                keeperArgs(r);
                if (!callFrom(g, 0xAA7B70u, 0xC207F4u)) return Result::Resumed;
                break;
            case kNoBlock:
                break;                                              // not reached: the table was checked above
            }

            // epilogue: ra and the callee-saved registers, sp back to the entry value
            SET_GPR_U64(c, ra, g.read<uint64_t>(frame + 80));
            SET_GPR_VEC(c, s4, g.read<__m128i>(frame + 64));
            SET_GPR_VEC(c, s3, g.read<__m128i>(frame + 48));
            SET_GPR_VEC(c, s2, g.read<__m128i>(frame + 32));
            SET_GPR_VEC(c, s1, g.read<__m128i>(frame + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(frame));
            c->branch_pc = 0xC20818u;
            c->in_delay_slot = false;
            r.s32(spr, frame + 96);
            g.ret();
            return Result::Done;
        }
        // BEA2E0. Pes6MatchFlow_TickRestartPlay: one tick of the restart phase (level-2 state 16). A replay frame
        // (0x2DCA30) is handled first; then the restart stage (0x9E1C90: 0 = nothing, 1 = the player takes control,
        // otherwise the stage waits) decides the controller and the player's first touch; then the tick runs the match
        // update chain (0x999150 cursors, 0xAD0A20 players, 0x286A60 ball) and 0xBEA440. The tick counter at 0xCBCC6C
        // counts the elapsed ticks of the restart, except in the mode where the goal fade plays (0xBF0580).
        Result tickRestartPlay(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t frame = g.sp() - 16;
            if ((frame & 15) || !Guest::isPlainRam(frame, 16)) return Result::Declined;
            r.s32(spr, frame);
            g.write64(frame, g.reg64(ra));                    // sd ra,0(sp)

            auto epilogue = [&]() {
                SET_GPR_U64(c, ra, g.read<uint64_t>(frame));  // ld ra,0(sp)
                c->branch_pc = 0xBEA434u;
                c->in_delay_slot = false;
                r.s32(spr, frame + 16);
                g.ret();
                return Result::Done;
            };

            // 1. replay frame: the replay goes on with 0x84D0E0; its "continue" loops back to the body (checkpoint)
            PES6_CALL(0x2DCA30u, 0xBEA2E8u);
            if (r(v0) != 0)
            {
                PES6_CALL(0x84D0E0u, 0xBEA408u);
                if (r(v0) == 0)
                    return epilogue();
                PES6_BACK(0xBEA410u, 0xBEA2F8u);
            }

            // 2. the flag byte 0x591DD1 gates one call (9A0B90), then the keeper-side check 0xBF9E60 (278440 follows it)
            SET_GPR_S32(c, v0, 0x590000u);                    // lui v0,0x59
            SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x591DD1u));  // lbu v0,7633(v0)
            if (r(v0) != 0)
                PES6_CALL(0x9A0B90u, 0xBEA308u);
            PES6_CALL(0xBF9E60u, 0xBEA310u);
            if (r(v0) != 0)
                PES6_CALL(0x278440u, 0xBEA320u);

            // 3. the restart stage of 0x9E1C90 (argument 3)
            r.s32(a0, 3);                                     // li a0,3
            PES6_CALL(0x9E1C90u, 0xBEA328u);
            r.u64(v1, r(v0) & 0xFF);                          // andi v1,v0,0xff: the stage
            r.s32(v0, 1);                                     // li v0,1
            if (r(v1) == r(v0))
            {
                // stage 1: the byte 0x591DD1 decides whether 0xC32330 runs; then 0x9E1CB0 (argument 3)
                SET_GPR_S32(c, v0, 0x590000u);                // lui v0,0x59
                SET_GPR_ZE32(c, v0, g.read<uint8_t>(0x591DD1u));
                if (r(v0) == 0)
                {
                    PES6_CALL(0xC32330u, 0xBEA38Cu);
                    r.s32(a0, 3);                             // li a0,3
                    PES6_CALL(0x9E1CB0u, 0xBEA394u);
                }
            }
            else
            {
                if (r(v1) == 0)
                {
                    // stage 0: 0x152130 (argument 0, flag 16); when it answers, the byte 0x591DB4 is set to 1
                    r.s32(a0, 0);                             // move a0,zero (taken branch-likely)
                    r.s32(a1, 16);                            // li a1,16
                    PES6_CALL(0x152130u, 0xBEA350u);
                    if (r(v0) != 0)
                    {
                        r.s32(v1, 1);                         // li v1,1
                        SET_GPR_S32(c, v0, 0x590000u);        // lui v0,0x59
                        g.write<uint8_t>(0x591DB4u, uint8_t(r.u32(v1)));  // sb v1,7604(v0)
                        r.s32(a0, 3);                         // li a0,3
                        PES6_CALL(0x9E1CB0u, 0xBEA36Cu);
                    }
                }
                // (any other stage: nothing here; the tick goes on)
            }

            // 4. the tick: 0x2DCA30 again; if it answers, 0x8481D0 may end the restart here
            PES6_CALL(0x2DCA30u, 0xBEA39Cu);
            bool endHere = false;
            if (r(v0) != 0)
            {
                PES6_CALL(0x8481D0u, 0xBEA3ACu);
                endHere = r(v0) != 0;
            }
            if (endHere)
                return epilogue();

            // 5. the match update chain and the restart's own routine 0xBEA440
            PES6_CALL(0x999150u, 0xBEA3BCu);
            PES6_CALL(0xAD0A20u, 0xBEA3C4u);
            PES6_CALL(0x286A60u, 0xBEA3CCu);
            PES6_CALL(0xBEA440u, 0xBEA3D4u);

            // 6. the byte 0x5926FF equal to 4 runs the goal fade 0xBF0580 first, then the counter
            SET_GPR_S32(c, v1, 0x590000u);                    // lui v1,0x59
            r.s32(a0, 4);                                     // li a0,4
            SET_GPR_ZE32(c, v1, g.read<uint8_t>(0x5926FFu));  // lbu v1,9983(v1)
            if (r(v1) == r(a0))
            {
                PES6_CALL(0xBF0580u, 0xBEA420u);
                PES6_BACK(0xBEA428u, 0xBEA3F0u);
            }

            // 7. the elapsed-tick counter at 0xCBCC6C
            r.s32(a0, 0xCC0000u);                             // lui a0,0xcc
            r.s32(v1, 0xCC0000u);                             // lui v1,0xcc
            const int32_t ticks = g.read<int32_t>(0xCBCC6Cu); // lw a0,-13204(a0)
            r.s32(a0, uint32_t(ticks) + 1);                   // addiu a0,a0,1
            g.write<uint32_t>(0xCBCC6Cu, uint32_t(ticks) + 1);  // sw a0,-13204(v1)
            return epilogue();
        }
    }

    void addS7Rewrites()
    {
        auto add7 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s7", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        add7("Pes6Replay_GetControlByte", 0x9B45F0, readReplayControlByte, 1u << v0);
        add7("Pes6Hud_TickComponent17IfLoaded", 0xC7BAA0, tickComponent17IfLoaded);
        add7("Pes6Hud_TakePendingFlag", 0xB25A50, takePendingFlag, 1u << v0);
        add7("Pes6Hud_RefreshTeamIndicators", 0xC936B0, refreshTeamIndicators);
        // excluded 14/12: the match diverges with it (REWRITE.md §47)
        // add7("Pes6Referee_Arbitrate", 0x9B6B90, arbitrate, 1u << v0);
        add7("Pes6Replay_RewindPadCursor", 0x9A3110, rewindPadCursor);
        // excluded 14/12: the match diverges with it (REWRITE.md §47)
        // add7("Pes6Player_DispatchKeeperMovement", 0xC20600, dispatchKeeperMovement, 1u << v0);
        add7("Pes6MatchFlow_TickRestartPlay", 0xBEA2E0, tickRestartPlay);
    }
}
