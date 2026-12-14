// Session 11: small functions of the match overlay (image "game"): the HUD gates of components 12 and 28, a latch
// flag consumer, the fast-running motion test, the player position-statistics lookup, the position grid counter and
// the match-minute event publisher. Hex offsets. Every register the original leaves is reproduced, including the
// scratch temporaries (REWRITE.md §1); calls go through the function table, backward branches are checkpoints.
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

        // The stack frame of a function that saves ra and some of s0-s7: ra at sp + raOffset, the saved registers
        // below it (16 bytes each, s0 lowest), the floats f20 upward at sp. A stop at a checkpoint leaves it live.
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

            // the epilogue: ra and the saved registers back from the frame, sp released, jr ra at jrPc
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

        // A jal at `site` (its delay slot already executed by the caller). A stop hands the rest to the original.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
        // A backward branch at `site` to `head`: a checkpoint, 32 cycles.
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // 0xC7CF30, Pes6Hud_UpdateComponent12WhenEnabled. Component 12 of the HUD fades only while its enable word
        // (gp-0x4B10) is set; otherwise the function only restores ra and returns.
        Result updateComponent12WhenEnabled(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x4B10)); // lw v1, -0x4B10(gp): the enable word
            if (r(v1) != 0)
                PES6_CALL(0xC7D110, 0xC7CF44); // Pes6Hud_UpdateComponent12Fade
            return frame.restoreAndReturn(0xC7CF50);
        }

        // 0xC6E140, Pes6Hud_UpdateComponent28WhenEnabled. Same gate for HUD component 28 (enable word gp-0x4B60).
        Result updateComponent28WhenEnabled(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(v1, g.read<uint32_t>(r.u32(gp) - 0x4B60)); // lw v1, -0x4B60(gp): the enable word
            if (r(v1) != 0)
                PES6_CALL(0xC6E200, 0xC6E154); // Pes6Hud_UpdateComponent28Layout
            return frame.restoreAndReturn(0xC6E160);
        }

        // 0xB27110, Pes6Match_ConsumeLatchedFlag. Bit 0 of the latch byte 0xCBBEEC is returned and cleared; the other
        // bits stay. The registers keep what the original leaves in them (a0 = the byte without bit 0, a2 = old byte).
        Result consumeLatchedFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t latch = g.read<uint8_t>(0xCBBEEC);
            r.u64(a2, latch);                       // lbu a2, -16660(v0) with v0 = 0xCC0000
            r.s32(v1, 0xCC0000);                    // lui v1, 0xCC
            r.u64(a1, 0);                           // andi a1, zero, 1
            r.u64(a0, latch & 0xFEu);               // and a0, a2, ~1, or a0, a1
            r.u64(v0, latch & 1u);                  // the returned old bit
            g.write<uint8_t>(0xCBBEEC, uint8_t(r.u32(a0))); // sb a0 (delay slot of the return)
            c->branch_pc = 0xB27130;
            g.ret();
            return Result::Done;
        }

        // 0xA0C8D0, Pes6Player_IsFastRunningMotion(player). The player's motion record (+4) names its group (its
        // record +4, byte +0xD, shifted right by one) and its motion ID (+0x30). Group 1 and the IDs 0x198 and 0x18
        // are not fast; the IDs 0xBE, 0x11 and 0x14-0x17 are. Any other motion is fast when the speed (+0x1C) is above
        // 0x1A00 - 12 * (+0x5C), the speed class of the player.
        Result isFastRunningMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t player = r.u32(a0);
            const uint32_t motion = g.read<uint32_t>(player + 4);
            r.s32(a1, motion);
            const uint32_t group = g.read<uint8_t>(g.read<uint32_t>(motion + 4) + 13) >> 1;
            r.u64(v1, group);
            uint32_t result = 0;
            if (group == 1)
            {
                result = 0; // group 1 is never fast
            }
            else
            {
                const uint32_t motionId = g.read<uint16_t>(motion + 0x30);
                r.u64(v1, motionId);
                if (motionId == 0x198 || motionId == 0x18)
                    result = 0;
                else if (motionId == 0xBE || motionId == 0x11 || (motionId >= 0x14 && motionId <= 0x17))
                    result = 1;
                else
                {
                    // the speed class is read before a0 is reused for the scaled value
                    const uint32_t speedClass = g.read<uint8_t>(player + 0x5C);
                    const int32_t speed = g.read<int32_t>(player + 0x1C);
                    const uint32_t threshold = 0x1A00u - 12u * speedClass;
                    r.u64(a1, speedClass);
                    r.u64(a0, 12u * speedClass);
                    r.s32(v1, threshold);
                    result = int32_t(threshold) < speed ? 1u : 0u;
                }
            }
            r.u64(v0, result);
            c->branch_pc = 0xA0C988;
            g.ret();
            return Result::Done;
        }

        // 0xC11D40, Pes6Match_GetPlayerPositionStat(stats, team, squad). Asks Pes6Match_ResolveSquadSlot (0xC17E10)
        // for the squad's slot, then looks the slot up in the team's mapping (stats +0x98 + 18*team + slot). Team
        // above 1, slot above 17 or a mapping above 10 fall back to team 0, slot 0. Result: the record at
        // stats + 0xBC + 0xD80*team + 0x60*slot.
        Result getPlayerPositionStat(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s1, r(a0));    // move s1, a0: the statistics table
            r.u64(s0, r(a1));    // move s0, a1: the team
            r.u64(a1, r(a2));    // move a1, a2: the squad
            r.u64(a0, r(s0));    // delay slot: move a0, s0
            PES6_CALL(0xC17E10, 0xC11D5C);

            const uint32_t stats = r.u32(s1);
            const uint32_t teamIn = r.u32(s0) & 0xFF;
            const uint32_t slotIn = r.u32(v0) & 0xFF; // the callee's result
            const bool teamKnown = teamIn < 2;
            // the mapping byte; read for any team as the original does, used only for a known team
            const uint32_t mapped = g.read<uint8_t>(stats + 0x98 + 18 * teamIn + slotIn);
            const bool valid = teamKnown && mapped < 11 && slotIn < 18;
            if (!valid)
            {
                // The default slot: the original zeroes a2 and s0 and takes its backward branch to the common tail
                // (0xC11DE4 -> 0xC11DA8, a checkpoint). The state there: a0 = slot byte, v1 = team byte, v0 = the last
                // value computed (the address base + 18*team + slot for an unknown team, else the mapping byte), at = 0.
                r.u64(a0, slotIn);
                r.u64(v1, teamIn);
                r.s32(v0, teamKnown ? mapped : stats + 18 * teamIn + slotIn);
                r.u64(at, 0);
                r.u64(a2, 0);   // move a2, zero
                r.u64(s0, 0);   // delay slot: andi s0, zero, 0xff
                PES6_BACK(0xC11DE4, 0xC11DA8);
            }
            const uint32_t team = valid ? teamIn : 0;
            const uint32_t slot = valid ? mapped : 0;

            r.u64(at, valid ? 1 : 0);            // slti result of the last test
            r.u64(a0, 9u * team);                // the 9 * team scaling left in a0
            r.u64(a1, team);
            r.u64(a2, slot);
            r.s32(v1, stats + 0xD80u * team);    // the team's block
            r.s32(v0, stats + 0xD80u * team + 0x60u * slot + 0xBCu);
            return frame.restoreAndReturn(0xC11DF8);
        }

        // 0xC119D0, Pes6Match_CountPositionCell(grid, x, z). x and z (f12, f13) are normalised field coordinates;
        // each is scaled into a bin, x into 0..7 and z into 0..5, and the grid cell 6*x + z gets one more event
        // (a byte counter saturating at the limit word 0xCB3310). A null grid does nothing.
        Result countPositionCell(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            if (r(a0) == 0)
            {
                c->branch_pc = 0xC11AAC;
                g.ret();
                return Result::Done;
            }
            const uint32_t grid = r.u32(a0);

            // x bin: trunc(8 * ((0x46526400 + x) / 0x46D26400))
            c->f[1] = ps2::add(std::bit_cast<float>(0x46526400u), g.fpr(12));
            c->f[1] = g.fdiv(c->f[1], std::bit_cast<float>(0x46D26400u));
            c->f[0] = ps2::mul(std::bit_cast<float>(0x41000000u), c->f[1]); // 8.0
            const int32_t xRaw = ps2::truncToInt(c->f[0]);
            c->f[0] = std::bit_cast<float>(uint32_t(xRaw));
            const int32_t xBin = xRaw <= 0 ? 0 : (xRaw >= 7 ? 7 : xRaw);

            // z bin: trunc(6 * ((0x46086400 + z) / 0x46886400))
            c->f[1] = ps2::add(std::bit_cast<float>(0x46086400u), g.fpr(13));
            c->f[0] = std::bit_cast<float>(0x46886400u);
            c->f[1] = g.fdiv(c->f[1], c->f[0]);
            c->f[0] = ps2::mul(std::bit_cast<float>(0x40C00000u), c->f[1]); // 6.0
            const int32_t zRaw = ps2::truncToInt(c->f[0]);
            c->f[0] = std::bit_cast<float>(uint32_t(zRaw));
            const int32_t zBin = zRaw <= 0 ? 0 : (zRaw >= 5 ? 5 : zRaw);

            r.s32(a3, xBin);
            r.s32(a2, zBin);
            r.s32(a0, grid + 6u * uint32_t(xBin));          // the column's base
            const uint32_t cellAddr = grid + 6u * uint32_t(xBin) + uint32_t(zBin);
            r.s32(a1, cellAddr);

            const uint32_t cell = g.read<uint8_t>(cellAddr);
            r.u64(a0, cell);
            const int32_t limit = g.read<int32_t>(0xCB3310);
            r.s32(v1, uint32_t(limit));
            const bool below = uint64_t(cell) < uint64_t(int64_t(limit)); // sltu: the limit as a 64-bit value
            r.u64(at, below ? 1 : 0);
            if (below)
            {
                r.s32(v1, cell + 1);
                g.write<uint8_t>(cellAddr, uint8_t(cell + 1));
            }
            c->branch_pc = 0xC11AAC;
            g.ret();
            return Result::Done;
        }

        // 0xC189A0, Pes6Match_UpdateMinuteEvents. The event counter at 0xCCAF50 goes up on every call while the clock
        // runs (Pes6Match_Tick 0xC18EE0 is non-zero); the published byte at 0xCCAF54 is the minute (low 7 bits, from
        // Pes6Match_GetMinute 0x9A0270) with bit 7 set while the period flag holds (0x591E0C zero, or 0x591F13 set).
        // When the byte changes, Pes6Match_ScanMinuteEvents (0xC18760) gets it and the function returns.
        Result updateMinuteEvents(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(s0, 0xCCAF50); // the clock record (lui/addiu in the delay slot of the call)
            PES6_CALL(0xC18EE0, 0xC189B4);
            if (r(v0) == 0)      // bnez not taken: nothing to do
                return frame.restoreAndReturn(0xC18A3C);

            // the counter goes up; s1 = the period flag's first half: the clock word is zero
            r.s32(v0, 0x590000);
            r.s32(v1, g.read<uint32_t>(r.u32(s0)));       // lw v1, 0(s0): the counter
            r.s32(v0, g.read<uint32_t>(0x591E0C));        // lw v0, 7692(v0)
            r.s32(v1, r.u32(v1) + 1);                     // addiu v1, v1, 1
            const bool clockZero = r.u32(v0) == 0;
            r.u64(s1, clockZero ? 1 : 0);                 // sltiu s1, s1, 1
            g.write<uint32_t>(r.u32(s0), r.u32(v1));      // sw v1, 0(s0) (delay slot of the branch below)
            if (!clockZero)
            {
                // the second half of the flag: byte 0x591F13 non-zero
                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(0x591F13));     // lbu v0, 7955(v0)
                r.u64(s1, r(v0) != 0 ? 1 : 0);            // sltu s1, zero, v0
            }
            PES6_CALL(0x9A0270, 0xC189F8); // Pes6Match_GetMinute: v0 = the minute

            r.u64(v1, g.read<uint8_t>(r.u32(s0) + 4));    // lbu v1, 4(s0): the published byte
            const uint32_t minute = r.u32(v0) & 0xFF;
            const uint32_t packed = ((uint32_t(r(s1)) << 7) | (minute & 0x7F)) & 0xFF;
            r.u64(a1, minute & 0x7F);                     // andi a1, v0, 0xff; andi a1, a1, 0x7f
            r.u64(a0, packed);
            if (packed == r.u32(v1))                      // beq a0, v1: unchanged
                return frame.restoreAndReturn(0xC18A3C);

            PES6_CALL(0xC18760, 0xC18A20); // Pes6Match_ScanMinuteEvents(packed)
            PES6_BACK(0xC18A28, 0xC189C4); // b 0xC189C4: backward, the exit from there
            return frame.restoreAndReturn(0xC18A3C);
        }

        // A c.xx.s compare: the FCR31 condition bit (0x800000) is the result, as bc1t/bc1f read it.
        bool compareCondition(R5900Context *c, bool condition)
        {
            c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
            return condition;
        }

        // The R5900 div: LO = quotient, HI = remainder, both sign-extended 32-bit values.
        void divideSigned(R5900Context *c, int32_t value, int32_t divisor)
        {
            c->lo = uint64_t(int64_t(value / divisor));
            c->hi = uint64_t(int64_t(value % divisor));
        }

        // 0x992C20, Pes6Match_ClassifyAnchorPlayerSide. Behind a gate (0xBD96F0 returns 0 → result 0), the anchor
        // player is the byte at 0xCBCDE2: 255 means slot 1, else the index modulo 23 (its HI/LO from the division).
        // Its record (0x58E5B0 + 576*index) gives: inactive (+0x12 zero) → 1; mode (+0x13) 0 → 2 when the X position
        // (+0xE0) is below zero, else 3; mode 1 → 2 when X is above zero, else 3; other modes → 3.
        // The result is returned in v0 as s0 & 0xFF, with the checkpoints of the original's backward branches.
        Result classifyAnchorPlayerSide(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s0, 0); // delay slot of the jal: move s0, zero
            PES6_CALL(0xBD96F0, 0x992C2C);
            if (r(v0) == 0)
            {
                r.u64(v0, r.u32(s0) & 0xFF); // andi v0, s0, 0xff: result 0
                return frame.restoreAndReturn(0x992D0C);
            }

            // the anchor byte; 255 takes slot 1 (beql delay slot), otherwise the index is the remainder by 23
            const uint32_t anchor = g.read<uint8_t>(0xCBCDE2);
            r.u64(a0, anchor);
            uint32_t index = 1;
            if (anchor == 255)
            {
                r.u64(a0, 1);
            }
            else
            {
                divideSigned(c, int32_t(anchor), 23); // li v0, 23; div zero, a0, v0
                r.u64(a0, c->hi);                     // mfhi a0
                index = uint32_t(c->hi);
            }

            // the record: 576 * index (sll/addu/sll in v1) added to 0x58E5B0
            const uint32_t record = 0x58E5B0u + 576u * index;
            r.s32(v1, 576u * index);
            r.s32(a0, record);
            const uint32_t active = g.read<uint8_t>(record + 0x12);
            r.u64(v0, active); // lbu v0, 18(a0)
            if (active == 0)
            {
                r.u64(s0, 1); // delay slot of beqzl: li s0, 1
                r.u64(v0, r.u32(s0) & 0xFF);
                return frame.restoreAndReturn(0x992D0C);
            }

            const uint32_t mode = g.read<uint8_t>(record + 0x13);
            r.u64(v1, mode); // lbu v1, 19(a0)
            if (mode == 0)
            {
                c->f[1] = g.read<float>(record + 0xE0); // delay slot of beqzl: lwc1 f1, 224(a0)
                c->f[0] = 0.0f;                          // mtc1 zero, f0
                if (compareCondition(c, c->f[1] <= 0.0f)) // c.le.s f1, f0; bc1t 0x992C8C (backward)
                {
                    PES6_BACK(0x992CD0, 0x992C8C);
                    c->f[1] = g.read<float>(record + 0xE0); // beqzl at 0x992C8C taken: lwc1 again
                    c->f[0] = 0.0f;                          // mtc1 zero, f0
                    if (compareCondition(c, c->f[1] < 0.0f)) // c.lt.s f1, f0
                    {
                        r.u64(s0, 2);                        // bc1f not taken: li s0, 2; b 0x992CBC
                        PES6_BACK(0x992CF4, 0x992CBC);
                    }
                    else
                    {
                        PES6_BACK(0x992CE8, 0x992C94);       // bc1f taken (backward) to 0x992C94
                        r.s32(v0, 1);                        // li v0, 1
                        r.s32(s0, 3);                        // bne v1, v0 taken: li s0, 3; b 0x992CBC
                        PES6_BACK(0x992CFC, 0x992CBC);
                    }
                }
                else
                {
                    r.s32(s0, 3);                            // bc1t not taken: li s0, 3; b 0x992CBC
                    PES6_BACK(0x992CD8, 0x992CBC);
                }
            }
            else if (mode == 1)
            {
                r.s32(v0, 1);                                // li v0, 1; bne v1, v0 not taken
                c->f[1] = g.read<float>(record + 0xE0);      // lwc1 f1, 224(a0)
                c->f[0] = 0.0f;                              // mtc1 zero, f0
                if (compareCondition(c, c->f[1] <= 0.0f))    // c.le.s; bc1t 0x992CFC (forward)
                {
                    r.s32(s0, 3);
                    PES6_BACK(0x992CFC, 0x992CBC);           // b 0x992CBC (backward)
                }
                else
                {
                    r.s32(s0, 2);                            // li s0, 2 falls into 0x992CBC
                }
            }
            else
            {
                r.s32(v0, 1);                                // li v0, 1; bne v1, v0 taken to 0x992CFC
                r.s32(s0, 3);                                // li s0, 3
                PES6_BACK(0x992CFC, 0x992CBC);               // b 0x992CBC (backward)
            }

            // 0x992CBC: b 0x992D04 with the delay slot andi v0, s0, 0xff
            r.u64(v0, r.u32(s0) & 0xFF);
            return frame.restoreAndReturn(0x992D0C);
        }

        // 0x9B5D20, Pes6Match_RefreshAllPlayerRecords. Calls 0x9B5FD0 for each of the 23 player records (0x58E5B0,
        // stride 576, the record index as the second argument), then 0x9B5DB0, then drives the table at 0xCBAFD8 (12
        // bytes per entry, indexed by the u16 at 0xCBAA00): the entry's two pointers lead to a byte at +849 that goes
        // to 0x255E40, and 0x270580 is called with 1.
        Result refreshAllPlayerRecords(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(s1, 0x58E5B0);  // lui s1, 0x59; addiu s1, s1, -6736: record 0
            r.u64(s0, 0);         // move s0, zero: index 0
            for (;;)
            {
                r.u64(a0, r(s1)); // move a0, s1
                r.u64(a1, r(s0)); // move a1, s0 (delay slot)
                PES6_CALL(0x9B5FD0, 0x9B5D40);
                // addiu v0, s0, 1; andi s0, v0, 0xffff; slti v0, s0, 23
                r.s32(v0, r.u32(s0) + 1);
                r.u64(s0, r.u32(v0) & 0xFFFF);
                const bool more = int64_t(r(s0)) < 23;
                r.u64(v0, more ? 1 : 0);
                r.s32(s1, r.u32(s1) + 576); // delay slot of the bnez: next record
                if (!more)
                    break;
                PES6_BACK(0x9B5D54, 0x9B5D3C);
            }
            PES6_CALL(0x9B5DB0, 0x9B5D5C);

            // the table entry for the u16 at 0xCBAA00: 0xCBAFD8 + 12 * index, then its two pointers
            const uint32_t index = g.read<uint16_t>(0xCBAA00);
            r.s32(v1, 0xCBAFD8);
            r.u64(a0, index);
            const uint32_t entry = 0xCBAFD8u + 12u * index;
            r.s32(v0, entry);
            const uint32_t first = g.read<uint32_t>(entry);
            r.s32(v0, first);
            const uint32_t second = g.read<uint32_t>(first + 4);
            r.s32(v0, second);
            r.u64(a0, g.read<uint8_t>(second + 849)); // delay slot of the jal: lbu a0, 849(v0)
            PES6_CALL(0x255E40, 0x9B5D8C);
            r.u64(a0, 1);                              // delay slot: li a0, 1
            PES6_CALL(0x270580, 0x9B5D94);
            return frame.restoreAndReturn(0x9B5DA8);
        }

        // 0xC74A20, Pes6Match_AdvanceCueFlag. Calls 0x9B4670 and returns at once unless it gives 2. Then the flag byte
        // at gp-0x4B4C steps: 2 → 0x9B4660 and the flag is cleared; 1 → 0x2E8C60 and the flag goes up if it answers
        // non-zero; 0 → 0x9B4040, 0x2E8CB0 (cue 22) and the flag goes up; 3 and above → cleared.
        Result advanceCueFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            PES6_CALL(0x9B4670, 0xC74A28);
            const uint32_t code = r.u32(v0) & 0xFF;
            r.u64(a0, code);          // andi a0, v0, 0xff
            r.u64(v1, 2);             // li v1, 2
            if (code != 2)
                return frame.restoreAndReturn(0xC74ABC);

            const uint32_t flagAddr = r.u32(gp) - 19276; // gp-0x4B4C
            const uint32_t flag = g.read<uint8_t>(flagAddr);
            r.u64(a0, flag);          // lbu a0, -0x4B4C(gp)
            if (flag == 2)
            {
                r.u64(a0, 3);         // beql delay slot: li a0, 3
                PES6_CALL(0x9B4660, 0xC74AAC);
                g.write<uint8_t>(flagAddr, 0); // sb zero
                return frame.restoreAndReturn(0xC74ABC);
            }

            r.u64(v1, 1);             // li v1, 1
            if (flag == 1)
            {
                PES6_CALL(0x2E8C60, 0xC74A8C);
                if (r(v0) != 0)
                {
                    const uint32_t next = g.read<uint8_t>(flagAddr) + 1; // lbu v1 after the call; addiu v1, v1, 1
                    r.s32(v1, next);
                    g.write<uint8_t>(flagAddr, uint8_t(next));
                }
                return frame.restoreAndReturn(0xC74ABC);
            }
            if (flag == 0)
            {
                PES6_CALL(0x9B4040, 0xC74A68);
                r.u64(a1, r.u32(v0) & 0xFF); // andi a1, v0, 0xff
                r.u64(a0, 22);               // delay slot of the jal: li a0, 22
                PES6_CALL(0x2E8CB0, 0xC74A74);
                const uint32_t next = g.read<uint8_t>(flagAddr) + 1;
                r.s32(v1, next);
                g.write<uint8_t>(flagAddr, uint8_t(next));
                return frame.restoreAndReturn(0xC74ABC);
            }
            g.write<uint8_t>(flagAddr, 0); // flag 3 and above: sb zero in the delay slot of b 0xC74AB8
            return frame.restoreAndReturn(0xC74ABC);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addS11Rewrites()
    {
        auto game = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s11", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        game("Pes6Hud_UpdateComponent12WhenEnabled", 0xC7CF30, updateComponent12WhenEnabled);
        game("Pes6Hud_UpdateComponent28WhenEnabled", 0xC6E140, updateComponent28WhenEnabled);
        game("Pes6Match_ConsumeLatchedFlag", 0xB27110, consumeLatchedFlag, 1u << v0);
        game("Pes6Player_IsFastRunningMotion", 0xA0C8D0, isFastRunningMotion, 1u << v0);
        game("Pes6Match_GetPlayerPositionStat", 0xC11D40, getPlayerPositionStat, 1u << v0);
        game("Pes6Match_CountPositionCell", 0xC119D0, countPositionCell);
        game("Pes6Match_UpdateMinuteEvents", 0xC189A0, updateMinuteEvents);
        game("Pes6Match_ClassifyAnchorPlayerSide", 0x992C20, classifyAnchorPlayerSide, 1u << v0);
        game("Pes6Match_RefreshAllPlayerRecords", 0x9B5D20, refreshAllPlayerRecords);
        game("Pes6Match_AdvanceCueFlag", 0xC74A20, advanceCueFlag);
    }
}
