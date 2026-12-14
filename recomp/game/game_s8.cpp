// Session 8 (group "s8"): small match-overlay functions written by hand.
// Hex addresses are the original's. Every rewrite keeps the registers the original leaves (SET_GPR_* keep the upper
// 64 bits, as the recompiled code does), the stack words it writes in its frame, and the emulated time: the calls
// go through the function table (Guest::call / callIndirect), and every backward branch of the original is a
// checkpoint (Guest::backEdge with the target label), which is where the scheduler may stop the function.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <utility>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

        // The guest registers as the recompiled code reads and writes them. Setters keep the upper 64 bits.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The stack frame of a function that calls others: ra at raOffset, then the saved s-registers (16 bytes each,
        // s0 at the bottom, the lowest saved register at raOffset - 16 * saved) and the saved f20.. floats at the bottom.
        // A scheduler stop leaves the frame live; the restore happens only on return.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A call the original makes with JAL at site (ra = site + 8), and a backward branch to head, which is a
        // checkpoint: when the scheduler says stop, the function returns and the original resumes at head.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)
        // JALR (a call through a register): the same table, dispatched as an indirect call
#define PES6_ICALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!callIndirect(g, (target), (site))) return Result::Resumed; } while (0)

        bool callIndirect(Guest &g, uint32_t target, uint32_t site)
        {
            g.flush();
            auto *c = g.ctx();
            SET_GPR_U32(c, 31, site + 8u);
            c->pc = target;
            return g.rt()->dispatchGuestBranch(g.rdram(), c, target, site, site + 8u, PS2Runtime::GuestBranchKind::IndirectCall, "JALR");
        }

        // 987A40. Pes6Ai_FindNearestPairForSecondPoint (name inferred from the callee's role): a wrapper of
        // Pes6Ai_FindNearestPairToPoint (987210). The point it searches from is the block 0x80 bytes past a1, and the
        // mode is 4 when a2 is set, 1 otherwise. The only frame word is the return address.
        Result findNearestPairForSecondPoint(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const bool fullMode = r(a2) != 0;      // bnez a2 (taken: the call returns to 987A6C)
            r.s32(a1, r.u32(a1) + 0x80);           // the second point
            r.s32(a2, fullMode ? 4 : 1);           // delay slot of the JAL: set before the call
            PES6_CALL(0x987210, fullMode ? 0x987A64u : 0x987A50u);
            return frame.restoreAndReturn(0x987A70);
        }

        // B2ACF0. Pes6Player_DispatchSequenceMotion (name from the two callees): a0 points at a slot whose first word
        // is the player record; the record's +4 word is the motion state, whose u16 at +0x30 is the sequence (motion)
        // ID. IDs below 0x59A are applied by Pes6Player_ApplyStandardSequenceMotion (B31650), the others by
        // Pes6Player_ApplyExtendedSequenceMotion (B2AD40). The function writes nothing itself.
        Result dispatchSequenceMotion(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t player = g.read<uint32_t>(r.u32(a0));      // lw a0, 0(a0)
            r.s32(a0, player);
            const uint32_t motionState = g.read<uint32_t>(player + 4); // lw v0, 4(a0)
            r.s32(v0, motionState);
            const uint16_t sequenceId = g.read<uint16_t>(motionState + 0x30); // lhu v0, 0x30(v0)
            r.u64(v0, sequenceId);
            const bool standard = r.s(v0) < 1434;                      // slti at, v0, 0x59A
            r.u64(at, standard);
            if (standard)
                PES6_CALL(0xB31650, 0xB2AD10);
            else
                PES6_CALL(0xB2AD40, 0xB2AD20);
            return frame.restoreAndReturn(0xB2AD2C);
        }

        // C15050. Pes6Match_PublishTrackedEvent: the raw match event word (global gp-31080) is turned into a tracked
        // event record in this frame (sp+16, 32 bytes) by Pes6Match_BuildTrackedEvent (C13F20). When that returns a
        // nonzero type, the listeners on the tracker at 0xCCAD64 are notified with the type and the record (C13AB0).
        Result publishTrackedEvent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 0, 0, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t rawEvent = g.read<uint32_t>(r.u32(gp) - 31080u); // lw a0, -31080(gp)
            r.s32(a0, rawEvent);
            const uint32_t record = g.sp() + 16;
            r.s32(a1, record);                                              // addiu a1, sp, 16 (delay slot)
            PES6_CALL(0xC13F20, 0xC1505C);
            r.u64(a1, r(v0));                                               // move a1, v0
            if (r(a1) != 0)
            {
                r.s32(a0, 0xCD0000u - 21148u);                              // lui + addiu: the tracker 0xCCAD64
                r.s32(a2, record);
                PES6_CALL(0xC13AB0, 0xC15080);
                // the original's backward branch to 0xC15070 (a forward jump from there to the return)
                PES6_BACK(0xC15088, 0xC15070);
            }
            return frame.restoreAndReturn(0xC15090);
        }

        // 9B3500. Pes6Anim_PublishContactFrameValue (name from the callees): the frame (a2 & 0xFF, halved) is given to
        // Pes6Anim_GetBallContactKey (93CD10) with a16-bit output at sp+46 (zeroed first). The contact record it returns
        // has a signed 16-bit word at +2; that word and the actor (a0) go to 9F42B0, whose integer result is stored as
        // a float in the global 0x591E70.
        Result publishContactFrameValue(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t halfFrame = (r.u32(a2) & 0xFFu) >> 1;            // andi, srl
            r.u64(s0, r(a0));                                              // move s0, a0
            const uint32_t out = g.sp() + 46;
            r.s32(a2, out);                                                // addiu a2, sp, 46
            g.write<uint16_t>(out, 0);                                     // sh zero, 46(sp)
            r.u64(a0, r(a1));                                              // move a0, a1
            r.s32(v0, halfFrame);
            r.u64(a1, halfFrame & 0xFFu);                                  // andi a1, v0, 0xff (delay slot)
            PES6_CALL(0x93CD10, 0x9B3524);
            r.s32(a1, int32_t(g.read<int16_t>(r.u32(v0) + 2)));            // lh a1, 2(v0)
            r.u64(a0, r(s0));                                              // move a0, s0 (delay slot)
            PES6_CALL(0x9F42B0, 0x9B3530);
            c->f[0] = ps2::fromInt(int32_t(r.u32(v0)));                    // mtc1 v0, f0; cvt.s.w
            r.s32(v1, 0x590000u);                                          // lui v1, 0x59
            g.write(0x591E70u, c->f[0]);                                   // swc1 f0, 7792(v1)
            return frame.restoreAndReturn(0x9B3550);
        }

        // 9A78C0. Pes6GoalNet_StepSignedDisplacement (name from the callees, inferred): runs 9A7B90 with the argument
        // pair, then the net integration 9A7910 with the same arguments; the first result is returned, negated when the
        // integration returns 0. The float argument is kept in f20 across the two calls.
        Result stepSignedDisplacement(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 1, 1};
            if (!frame.enter()) return Result::Declined;
            r.u64(s0, r(a0));                                              // move s0, a0
            c->f[20] = c->f[12];                                           // mov.s f20, f12 (delay slot)
            PES6_CALL(0x9A7B90, 0x9A78D4);
            r.u64(a0, r(s0));                                              // move a0, s0
            c->f[12] = c->f[20];                                           // mov.s f12, f20
            r.u64(s0, r(v0));                                              // move s0, v0 (delay slot: first result)
            PES6_CALL(0x9A7910, 0x9A78E4);
            if (r(v0) == 0)                                                // bnez v0 skips the negation
                r.s32(s0, 0u - r.u32(s0));                                 // negu s0, s0
            r.u64(v0, r(s0));                                              // move v0, s0
            return frame.restoreAndReturn(0x9A7908);
        }

        // C12FD0. Pes6Match_FindNthEvent(begin, end, predicate, n): walks the 4-byte event descriptors in [begin, end)
        // and calls predicate(cursor) on each through the register (JALR). Returns the cursor of the n-th descriptor
        // for which the predicate is nonzero, or -1. Its loop has two backward branches: the next descriptor and the
        // counting of a match that is not the n-th yet.
        Result findNthEvent(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            r.u64(s4, r(a1));                                              // end
            r.u64(s3, r(a2));                                              // predicate
            r.u64(s2, r(a3));                                              // n
            r.u64(s0, 0);                                                  // matches so far (delay slot of beqz)
            const uint64_t minusOne = ~uint64_t(0);
            bool found = false;
            // invalid ranges: no predicate, begin or end = -1, or begin not below end (unsigned)
            if (r(s3) != 0)
            {
                r.u64(v0, minusOne);                                       // li v0, -1
                if (r(a0) != r(v0) && r(s4) != r(v0))
                {
                    r.u64(at, r(a0) < r(s4));                              // sltu at, a0, s4
                    r.u64(s1, r(a0));                                      // move s1, a0 (delay slot)
                    if (r(at) != 0)
                    {
                        for (;;)
                        {
                            r.u64(a0, r(s1));                              // cursor: the argument (delay slot of jalr)
                            PES6_ICALL(r.u32(s3), 0xC13020u);
                            if (r(v0) != 0)                                // a match
                            {
                                r.s32(s0, r.u32(s0) + 1);                  // count it
                                r.u64(v0, r(s0) < r(s2));                  // fewer than n so far?
                                if (!r(v0))
                                {
                                    found = true;                          // the n-th: return its cursor
                                    break;
                                }
                                // the original's backward branch to 0xC13030 (advance the cursor)
                                PES6_BACK(0xC1304C, 0xC13030);
                            }
                            r.s32(s1, r.u32(s1) + 4);                      // next descriptor
                            r.u64(v0, r(s1) < r(s4));                      // sltu v0, s1, s4
                            if (!r(v0))
                                break;                                     // past the end: not found
                            PES6_BACK(0xC13038, 0xC13020);                 // loop to the call
                        }
                    }
                }
            }
            if (found)
                r.u64(v0, r(s1));                                          // move v0, s1
            else
                r.u64(v0, minusOne);                                       // li v0, -1
            return frame.restoreAndReturn(0xC13070);
        }

        // C5A000. Pes6Match_RefreshReplayEventIndex: compares the replay entries' IDs (the u16 from BC8B60 for each
        // entry, from BC8BC0's count) with the cached list at 0xCCB9D0 (12-byte records, the ID is the first word).
        // Any mismatch rebuilds the index (C59460).
        Result refreshReplayEventIndex(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            r.s32(s2, 0xCD0000u - 17968u);                                 // lui + addiu: the cache 0xCCB9D0
            PES6_CALL(0xBC8BC0, 0xC5A018);
            r.u64(s0, r(v0) & 0xFFu);                                      // entry count
            r.u64(a0, 0);                                                  // mismatch found so far
            r.u64(v1, int64_t(0) < r.s(s0));                               // slt v1, zero, s0
            r.u64(s1, 0);                                                  // move s1, zero (delay slot of the bnez)
            if (r(v1) != 0)                                                // entries present: compare them
            {
                for (;;)
                {
                    r.u64(a0, r(a0) != 0);                                 // sltu a0, zero, a0: the flag
                    if (!r(a0))                                            // no mismatch yet: compare this entry
                    {
                        r.u64(a0, r(s1) & 0xFFu);                          // andi a0, s1, 0xff (delay slot)
                        PES6_CALL(0xBC8B60, 0xC5A050);
                        r.s32(v1, g.read<uint32_t>(r.u32(s2)));          // lw v1, 0(s2)
                        r.u64(a0, r(v0) & 0xFFFFu);                        // andi a0, v0, 0xffff
                        r.u64(a0, r(v1) ^ r(a0));                          // xor a0, v1, a0
                        r.u64(a0, 0 < r(a0));                              // sltu a0, zero, a0
                    }
                    r.s32(s1, r.u32(s1) + 1);                              // next entry
                    r.u64(v1, r.s(s1) < r.s(s0));                          // slt v1, s1, s0
                    r.s32(s2, r.u32(s2) + 12);                             // addiu s2, s2, 12 (delay slot)
                    if (!r(v1))
                        break;
                    PES6_BACK(0xC5A070, 0xC5A044);                         // loop
                }
                PES6_BACK(0xC5A078, 0xC5A034);                             // b back to the tail
            }
            // tail: a mismatch rebuilds the index
            if (r(a0) != 0)
                PES6_CALL(0xC59460, 0xC5A080);
            return frame.restoreAndReturn(0xC5A090);
        }
    }

    void addS8Rewrites()
    {
        auto add8 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0,
                       std::vector<Region> writes = {}) {
            Rewrite r{.name = name, .group = "s8", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = std::move(writes)};
            r.image = addr < 0x61F800 ? nullptr : "game";
            add(r);
        };
        add8("Pes6Ai_FindNearestPairForSecondPoint", 0x987A40, findNearestPairForSecondPoint, 1u << v0);
        add8("Pes6Player_DispatchSequenceMotion", 0xB2ACF0, dispatchSequenceMotion);
        add8("Pes6Match_PublishTrackedEvent", 0xC15050, publishTrackedEvent);
        add8("Pes6Anim_PublishContactFrameValue", 0x9B3500, publishContactFrameValue, 0,
             {Region{0x591E70u, 4}});
        add8("Pes6GoalNet_StepSignedDisplacement", 0x9A78C0, stepSignedDisplacement, 1u << v0);
        add8("Pes6Match_FindNthEvent", 0xC12FD0, findNthEvent, 1u << v0);
        // excluded 14/12: the match with a human player diverges with it at vb16.050 (REWRITE.md §47)
        // add8("Pes6Match_RefreshReplayEventIndex", 0xC5A000, refreshReplayEventIndex);
    }
}
