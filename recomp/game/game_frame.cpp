// Scene 8 runs the match update before the frame tasks (FRAME_MAP §§2-3, 6b).
// Later 0x27AB50 visits 23 actors at 0x58E5B0 (stride 0x240) -> 0x27ADB0 updates
// each actor -> 0x1314F0 advances its clip -> 0x130370 selects the key interval ->
// 0x130BC0/0x1304E0 decode keys -> 0x1316F0 blends rotations and translations ->
// 0x132500/0x1326D0 build the bone matrices. See game_anim.cpp and game_anim2.cpp.
//
// 591DC4 tick, 591DC8 tick modulo four (words). 591BCE speed and 5922F6 veto
// the second tick unless speed == 1 and veto == 0. 5922F8 holds state 12's handler.
// Sound context 58C6D0: +02 pending gate, +0C frame callback, +18 gate function,
// +1C/+20 active/free sentinel pointers. Node: +00 callback, +04 pending callback,
// +08 remove, +09 pending, +0C delay, +10/+14 prev/next, +18 callback data.
// Callbacks receive the node itself. Addresses and offsets are hexadecimal.
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, s0 = 16, s1, spr = 29, ra = 31
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // Contiguous saves: s0 upward immediately below the saved ra.
        // Restore explicitly only on return. A scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size = 16, raOffset = 0;
            int saved = 0;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
                return true;
            }

            Result leafReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A nop delay slot leaves branch_pc alone. Record only the nonempty slots.
        void delay(Guest &g, uint32_t site)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
        }

#define PES6_CALL(target, site) do { if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(head) do { if (g.backEdge(head)) return Result::Resumed; } while (0)

        // As in game_scene.cpp, use the same table as Guest::call but preserve JALR.
        bool callIndirect(Guest &g, uint32_t target, uint32_t site)
        {
            g.flush();
            auto *c = g.ctx();
            SET_GPR_U32(c, 31, site + 8u);
            c->pc = target;
            return g.rt()->dispatchGuestBranch(g.rdram(), c, target, site, site + 8u, PS2Runtime::GuestBranchKind::IndirectCall, "JALR");
        }

        Result sceneFrame(Guest &g)
        {
            Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            Regs R{g.ctx()};

            PES6_CALL(0x99DCB0, 0x271E48); // Build the eight virtual pads
            PES6_CALL(0x9A3520, 0x271E50); // Pes6Replay_ShouldSuspendMatchUpdate
            if (!R(v0))
            {
                PES6_CALL(0x271DB0, 0x271E88); // Pes6Match_Update
                PES6_BACK(0x271E78);
            }
            else
            {
                PES6_CALL(0x9A2D10, 0x271E60); // Suspended frame, nonzero skips pad history
                if (R(v0))
                    return frame.leafReturn(0x271E9C);
                PES6_CALL(0xB25BD0, 0x271E70); // Set CBBE8D bit 2
            }
            PES6_CALL(0x9A2F50, 0x271E78); // Pes6Replay_UpdatePadHistoryController
            return frame.leafReturn(0x271E9C);
        }

        Result matchUpdate(Guest &g)
        {
            Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            Regs R{g.ctx()};
            constexpr uint32_t speed = 0x591BCE, skipExtraTick = 0x5922F6;

            R.s32(v0, g.read<int8_t>(0x591DB5));
            if (R(v0))
            {
                PES6_CALL(0xB25BD0, 0x271E20); // Set CBBE8D bit 2, still service sound
                PES6_BACK(0x271E08);
            }
            else
            {
                R.s32(v0, 0x590000);
                delay(g, 0x271DCC);
                g.write<uint8_t>(0x591DD9, 0);
                PES6_CALL(0x271BA0, 0x271DCC); // Pes6Match_Tick

                R.s32(v1, 1);
                R.u64(v0, g.read<uint8_t>(speed));
                if (R(v0) == 1)
                {
                    R.u64(v0, g.read<uint8_t>(skipExtraTick));
                    if (!R(v0))
                        PES6_CALL(0x271BA0, 0x271DF8); // Pes6Match_Tick at fast speed
                }
                R.s32(v0, 0x590000);
                g.write<uint8_t>(skipExtraTick, 0);
            }
            PES6_CALL(0x255EF0, 0x271E08); // Pes6Sound_RunFrameCallback
            PES6_CALL(0x24ED10, 0x271E10); // Pes6Sound_PollCallback
            return frame.leafReturn(0x271E30);
        }

        Result tickRunning(Guest &g)
        {
            Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            Regs R{g.ctx()};

            PES6_CALL(0xC35550, 0x271088); // Test whether to skip attention updates
            if (!R(v0))
                PES6_CALL(0x270630, 0x271098); // Pes6Player_UpdateAttentionTargets

            R.s32(v0, 0x590000);
            R.u64(v1, g.read<uint32_t>(0x591DC4) & 3);
            delay(g, 0x2710B0);
            g.write(0x591DC8, R.u32(v1));
            PES6_CALL(0x2DCA30, 0x2710B0); // Replay active?
            if (R(v0))
            {
                PES6_CALL(0x855940, 0x2710C0); // Advance replay
            }
            else
            {
                delay(g, 0x2710B8);
                R.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0x2710D0); // Read match state at level 1
                const uint32_t state = R.u32(v0) & 0xFF;
                R.u64(v1, state);
                R.s32(v0, state); // matched comparison constant, or 1 on a miss
                switch (state)
                {
                case 1:  PES6_CALL(0x9E1DC0, 0x271144); break; // Open play, players and referee
                case 8:  PES6_CALL(0xB28750, 0x271154); break; // State 8
                case 5:  PES6_CALL(0x9E6140, 0x271164); break; // State 5
                case 14: PES6_CALL(0xBE9C30, 0x271174); break; // Pes6MatchFlow_UpdateLevel2 (restarts)
                case 10: PES6_CALL(0xBFFA50, 0x271184); break; // Pes6MatchFlow_UpdateWhistle
                case 11: PES6_CALL(0xBFE430, 0x271194); break; // State 11
                case 13: PES6_CALL(0xBF9E80, 0x2711A4); break; // State 13
                case 12:
                    R.s32(v0, g.read<uint32_t>(0x5922F8));
                    if (!callIndirect(g, R.u32(v0), 0x2711BC))
                        return Result::Resumed;
                    break;
                default:
                    R.s32(v0, 1);
                }
            }

            PES6_CALL(0x9960C0, 0x2711C4); // Pes6Match_UpdatePlayEventFlags
            PES6_CALL(0x9B13D0, 0x2711CC); // Match processing gated by 592372
            PES6_CALL(0x2BD8C0, 0x2711D4); // Pes6Match_UpdateEventTrackers
            PES6_CALL(0x9A7240, 0x2711DC); // Pes6Match_UpdateGoalNet
            PES6_CALL(0x99F490, 0x2711E4); // Pes6Match_UpdateFootstepEffects
            PES6_CALL(0xB269E0, 0x2711EC); // Set CBBE73 bit 0
            PES6_CALL(0xB25BD0, 0x2711F4); // Set CBBE8D bit 2
            PES6_CALL(0x27D440, 0x2711FC); // Copy byte 591E19 to 5924B1

            PES6_CALL(0x9B4440, 0x271204); // Read recording flag 5A3032
            if (R(v0))
            {
                R.s32(v1, 10);
                R.u64(v0, g.read<uint8_t>(0x591C09));
                if (R(v0) != 10)
                {
                    delay(g, 0x271228);
                    R.u64(a0, 0);
                    PES6_CALL(0xBC5EE0, 0x271228); // Dispatch pre-record work with mode 0
                    PES6_CALL(0x9B4D70, 0x271230); // Pes6Replay_RecordFrame
                }
            }
            PES6_CALL(0x9B4440, 0x271238); // Recheck recording flag
            if (R(v0))
            {
                PES6_CALL(0x9B43B0, 0x271248); // Last tick (5A3034 == 1)?
                if (R(v0))
                {
                    delay(g, 0x271258);
                    R.u64(a0, 0);
                    PES6_CALL(0x9B4450, 0x271258); // Clear recording flag
                }
            }
            PES6_CALL(0x9B43D0, 0x271260); // Read countdown 5A3034
            R.u64(a0, R(v0) & 0xFF);
            R.u64(at, R(a0) > 0);
            if (R(at))
            {
                R.s32(v0, R.u32(a0) - 1);
                R.u64(a0, R(v0) & 0xFF);
                PES6_CALL(0x9B4410, 0x271288); // Store countdown
            }
            return frame.leafReturn(0x271294);
        }

        Result runFrameCallback(Guest &g)
        {
            Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            Regs R{g.ctx()};
            constexpr uint32_t sound = 0x58C6D0;
            R.s32(v1, g.read<uint32_t>(sound + 0x0C));
            delay(g, 0x255F04);
            R.s32(a0, sound);
            if (R(v1))
            {
                R.s32(v0, g.read<uint32_t>(sound + 0x0C));
                if (!callIndirect(g, R.u32(v0), 0x255F10)) // Usually Pes6Sound_RunCallbackTasks
                    return Result::Resumed;
            }
            return frame.leafReturn(0x255F1C);
        }

        Result runCallbackTasks(Guest &g)
        {
            Frame frame{g, 48, 32, 2};
            if (!frame.enter())
                return Result::Declined;
            Regs R{g.ctx()};
            constexpr uint32_t activeHead = 0x1C, freeHead = 0x20;
            constexpr uint32_t callback = 0, pendingCallback = 4, removeFlag = 8, pending = 9;
            constexpr uint32_t ticksLeft = 0x0C, prev = 0x10, next = 0x14;

            delay(g, 0x305F6C); // sq s0 in Frame::enter
            PES6_CALL(0x256140, 0x305F6C); // Get sound context
            R.u64(v1, g.read<uint8_t>(R.u32(v0) + 2));
            delay(g, 0x305F78);
            R.u64(s0, R(v0));
            if (R(v1))
            {
                R.s32(v0, g.read<uint32_t>(R.u32(s0) + 0x18));
                if (!callIndirect(g, R.u32(v0), 0x305F84)) // Wait for scheduler gate
                    return Result::Resumed;
                if (!R(v0))
                    return frame.leafReturn(0x30607C);
                g.write<uint8_t>(R.u32(s0) + 2, 0);
            }

            // Pass one. A pending callback takes the entire turn even on success.
            R.s32(v1, g.read<uint32_t>(R.u32(s0) + activeHead));
            R.s32(s1, g.read<uint32_t>(R.u32(v1) + next));
            if (R(s1) != R(v1))
            {
                R.s32(v1, g.read<uint32_t>(R.u32(s1) + ticksLeft));
                for (;;)
                {
                    const uint32_t node = R.u32(s1);
                    if (R(v1))
                    {
                        R.s32(v1, R.u32(v1) - 1);
                        delay(g, 0x305FB8);
                        g.write(node + ticksLeft, R.u32(v1));
                    }
                    else
                    {
                        R.u64(v1, g.read<uint8_t>(node + pending));
                        if (R(v1))
                        {
                            R.s32(v0, g.read<uint32_t>(node + pendingCallback));
                            delay(g, 0x305FD0);
                            R.u64(a0, R(s1));
                            if (!callIndirect(g, R.u32(v0), 0x305FD0)) // Pending callback(node)
                                return Result::Resumed;
                            if (R(v0))
                            {
                                g.write<uint8_t>(R.u32(s1) + pending, 0);
                                delay(g, 0x305FE4);
                                g.write<uint32_t>(R.u32(s1) + pendingCallback, 0);
                            }
                        }
                        else
                        {
                            R.s32(v1, g.read<uint32_t>(node + callback));
                            if (R(v1))
                            {
                                delay(g, 0x305FFC);
                                R.u64(a0, R(s1));
                                if (!callIndirect(g, R.u32(v1), 0x305FFC)) // Regular callback(node)
                                    return Result::Resumed;
                            }
                        }
                    }

                    // Callbacks can edit the list. BNEL preloads only on the taken edge.
                    R.s32(s1, g.read<uint32_t>(R.u32(s1) + next));
                    R.s32(v1, g.read<uint32_t>(R.u32(s0) + activeHead));
                    if (R(s1) == R(v1))
                        break;
                    delay(g, 0x306010);
                    R.s32(v1, g.read<uint32_t>(R.u32(s1) + ticksLeft));
                    PES6_BACK(0x305FAC);
                }
            }

            // Pass two. Keep the active successor in a2 while reusing +14 for the free list.
            R.s32(a1, g.read<uint32_t>(R.u32(v1) + next));
            while (R(a1) != R(v1))
            {
                const uint32_t node = R.u32(a1);
                R.u64(v1, g.read<uint8_t>(node + removeFlag));
                delay(g, 0x306028);
                R.s32(a2, g.read<uint32_t>(node + next));
                if (R(v1))
                {
                    R.s32(v1, g.read<uint32_t>(node + prev));
                    g.write(R.u32(v1) + next, R.u32(a2));
                    R.s32(a0, g.read<uint32_t>(node + prev));
                    R.s32(v1, g.read<uint32_t>(node + next));
                    g.write(R.u32(v1) + prev, R.u32(a0));

                    R.s32(v1, g.read<uint32_t>(R.u32(s0) + freeHead));
                    R.s32(v1, g.read<uint32_t>(R.u32(v1) + next));
                    g.write(node + next, R.u32(v1));
                    R.s32(v1, g.read<uint32_t>(R.u32(s0) + freeHead));
                    g.write(R.u32(v1) + next, node);
                    g.write<uint32_t>(node + prev, 0);
                    g.write<uint8_t>(node + removeFlag, 0);
                }
                R.s32(v1, g.read<uint32_t>(R.u32(s0) + activeHead));
                delay(g, 0x306064);
                R.u64(a1, R(a2));
                if (R(a1) != R(v1))
                    PES6_BACK(0x306024);
            }
            return frame.leafReturn(0x30607C);
        }

        Result pollTimedTasks(Guest &g)
        {
            Frame frame{g};
            if (!frame.enter())
                return Result::Declined;
            PES6_CALL(0x338D00, 0x342578); // Pes6Sound_RunTimedTasks
            PES6_CALL(0x332E70, 0x342580); // Pes6Sound_DrainCommandQueue (32 entries)
            Regs R{g.ctx()};
            R.s32(v0, 1);
            return frame.leafReturn(0x342590);
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addFrameRewrites()
    {
        // Resident, resumable calls. Use windowed verification and include all
        // indirect writes. Stack allowances include guest callees.
        auto frame = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{name, "frame", addr, fn, false, 400000, 50000, 8192, returns, {}};
            r.wholeRam = true;
            add(r);
        };
        frame("Pes6Match_SceneFrame", 0x271E40, sceneFrame);
        frame("Pes6Match_Update", 0x271DB0, matchUpdate);
        frame("Pes6Match_TickRunning", 0x271080, tickRunning);
        frame("Pes6Sound_RunFrameCallback", 0x255EF0, runFrameCallback);
        frame("Pes6Sound_RunCallbackTasks", 0x305F60, runCallbackTasks);
        frame("Pes6Sound_PollTimedTasks", 0x342570, pollTimedTasks, 1u << v0);
    }
}
