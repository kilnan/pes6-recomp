// Goal-net contacts and goal celebration / goal camera flow (overlay "game"), group "m7".
// Hand-restructured from the generated code. Hex offsets. Temporary registers are kept exactly as the original
// leaves them (including the upper halves) and every backward branch of the original is charged and is a checkpoint.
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
            zero = 0, at, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, t8, t9, gp = 28, spr, s8, ra = 31
        };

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

        // Contiguous saves: f20 upward at sp, s0 upward immediately below the saved ra.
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

        // 9A8760. Collide the ball (position in a2) with the parts of one goal net selected by the bit mask in a1.
        // a0 = goal index, a3 = side sign (+1 / -1, anything else: nothing to do). The four part tests (bits 4, 2, 8,
        // 0x10) each fill the next 52-byte contact record at sp+0x60 and return nonzero when they produced one; the
        // records are then applied to the net nodes by 9A8970. Returns the number of contacts in v0.
        Result collideBallWithGoalNet(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 336, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            const uint32_t renderPos = sp + 0x130;  // out: ball render position (2871C0)
            const uint32_t localX = sp + 0x140;     // local copy of the ball position: x, y (+4), z (+8 = s4)
            const uint32_t localZ = sp + 0x148;
            const uint32_t contacts = sp + 0x60;    // up to 4 contact records of 52 bytes

            // Copy the ball position and ask where the ball is rendered (its sign picks the net side).
            r.s32(s4, localZ);
            r.u64(s3, r(a0));
            r.u64(s2, r(a3));
            r.u64(s0, r(a1));
            r.s32(a0, renderPos);
            const uint32_t ballAddr = r.u32(a2);
            c->f[2] = g.read<float>(ballAddr + 8);
            c->f[1] = g.read<float>(ballAddr + 4);
            r.u64(s1, 0);
            c->f[0] = g.read<float>(ballAddr);
            g.write(localX, c->f[0]);
            g.write(localZ, c->f[2]);
            g.write(localX + 4, c->f[1]);
            PES6_CALL(0x2871C0, 0x9A87A8);

            c->f[1] = g.read<float>(renderPos);
            c->f[0] = 0.0f;
            if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
            {
                // Rendered position behind the origin: mirror x and z of the local copy (y is kept), then go on.
                c->f[1] = g.read<float>(localX);
                r.s32(v0, 0xBF800000u);
                c->f[0] = g.read<float>(localZ);
                c->f[2] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = ps2::mul(c->f[1], c->f[2]);
                c->f[0] = ps2::mul(c->f[0], c->f[2]);
                g.write(localX, c->f[1]);
                g.write(localZ, c->f[0]);
                PES6_BACK(0x9A880C, 0x9A87C8);
            }

            // Only side signs +1 and -1 are valid.
            r.u64(v1, r(s2) << 56);
            r.s32(v0, 1);
            r.u64(v1, uint64_t(r.s(v1) >> 56));
            if (r(v1) != r(v0))
            {
                r.s32(v0, 0xFFFFFFFFu);
                if (r(v1) != r(v0))
                {
                    r.u64(v0, 0);
                    return frame.restoreAndReturn(0x9A8968);
                }
            }

            // The part tests: {mask bit, test function, call site, return label, label of the next test}.
            struct PartTest
            {
                uint32_t mask, target, site, next;
            };
            static const PartTest tests[4] = {
                {0x04, 0x9A9420, 0x9A8864, 0x9A8824},
                {0x02, 0x9A9730, 0x9A889C, 0x9A8830},
                {0x08, 0x9A9050, 0x9A88D4, 0x9A883C},
                {0x10, 0x9A8C80, 0x9A890C, 0x9A8848},
            };
            r.u64(s0, r(s0) & 0xFF);
            for (int i = 0; i < 4; ++i)
            {
                const PartTest &t = tests[i];
                r.u64(v0, r(s0) & t.mask);
                if (!r(v0))
                    continue; // part not selected: straight to the next test (no branch back)
                if (i == 0)
                {
                    r.s32(a0, contacts);
                }
                else
                {
                    // a0 = &contacts[s1], computed through v0 as the original does (52 * s1 = ((3 * s1) * 4 + s1) * 4)
                    r.s32(v0, r.u32(s1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(s1));
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(s1));
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + sp);
                    r.s32(a0, r.u32(v0) + 0x60);
                }
                r.u64(a1, r(s3));
                r.s32(a2, localX);
                r.u64(a3, r(s2));
                PES6_CALL(t.target, t.site);
                // A nonzero result means one more contact. Either way the original branches back to the next test.
                const bool produced = r(v0) != 0;
                if (produced)
                    r.s32(s1, r.u32(s1) + 1);
                PES6_BACK(produced ? t.site + 0x10 : t.site + 8, t.next);
            }

            // Apply every contact record to the net (the last backward branch of the loop goes to 9A8928).
            r.u64(v0, r.s(s1) > 0);
            r.u64(s3, 0);
            if (r(v0))
            {
                r.s32(s0, contacts);
                for (;;)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, localX);
                    r.u64(a2, r(s2));
                    PES6_CALL(0x9A8970, 0x9A8930);
                    r.s32(s3, r.u32(s3) + 1);
                    r.u64(v0, r.s(s3) < r.s(s1));
                    r.s32(s0, r.u32(s0) + 0x34);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x9A8940, 0x9A8928);
                }
                PES6_BACK(0x9A8948, 0x9A8854);
            }
            r.u64(v0, r(s1));
            return frame.restoreAndReturn(0x9A8968);
        }

        // BF4AF0. One tick of the match-flow state machine. 0xCBD750 holds the current flow state (0..18, 19 = none),
        // 0xCBD751 a "state finished" flag, 0xCBD752 the position in the queue of the next states at 0xCBD753
        // (terminated by 19). A table of 19 handlers (0xCB2930) runs the current state; when it raised the flag the
        // pending work is done (BF4510, 9E1D30), the 23 per-slot bytes at 0xCBD768 are pushed into the slot objects at
        // 0x58E5B0 (stride 0x240) through 1A58E0, and the next queued state becomes current (BF4860) or, when the
        // queue is over, the flow is closed (state 19, 9E1CB0).
        constexpr uint32_t kFlowState = 0xCBD750, kFlowDone = 0xCBD751, kFlowQueuePos = 0xCBD752, kFlowQueue = 0xCBD753;
        constexpr uint32_t kFlowHandlerTable = 0xCB2930, kFlowSlotBytes = 0xCBD768, kFlowSlotObjects = 0x58E5B0;
        constexpr uint32_t kFlowWithSlot = 0xCBCB36, kFlowRestartFlag = 0xCBCC6A;

        // Jump-table entries (code addresses) and the function each one calls. 0xBF4BF4 is state 17: no function,
        // it only raises the done flag.
        struct FlowHandler
        {
            uint32_t entry, function;
        };
        constexpr FlowHandler kFlowHandlers[] = {
            {0xBF4B34, 0xB3C450}, {0xBF4B44, 0xBA4910}, {0xBF4B54, 0xB61BD0}, {0xBF4B64, 0xB6A4B0},
            {0xBF4B74, 0xB63E10}, {0xBF4B84, 0xBEBE00}, {0xBF4B94, 0xBDD100}, {0xBF4BA4, 0xBEE220},
            {0xBF4BB4, 0xC20DC0}, {0xBF4BC4, 0xB82520}, {0xBF4BD4, 0xB824B0}, {0xBF4BE4, 0xC35600},
            {0xBF4BF4, 0},
        };
        const FlowHandler *findFlowHandler(uint32_t entry)
        {
            for (const auto &h : kFlowHandlers)
                if (h.entry == entry) return &h;
            return nullptr;
        }

        Result tickMatchFlowState(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t state = g.read<uint8_t>(kFlowState);
            const FlowHandler *handler = nullptr;
            uint32_t entry = 0;
            if (state < 19)
            {
                entry = g.read<uint32_t>(kFlowHandlerTable + 4 * state);
                handler = findFlowHandler(entry);
                if (!handler) return Result::Declined;
            }
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(v1, 0xCC0000);
            r.s32(v1, state);
            r.u64(at, state < 19);
            if (state >= 19)
            {
                // Unknown state: close the flow and leave (no look at the done flag).
                r.s32(a0, 2);
                PES6_CALL(0x9E1CB0, 0xBF4C18);
                return frame.restoreAndReturn(0xBF4D78);
            }

            // Run the handler of the current state.
            r.s32(a0, kFlowHandlerTable);
            r.s32(v1, state << 2);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, entry);
            if (handler->function)
                PES6_CALL(handler->function, handler->entry);
            else
            {
                // State 17 has nothing to run: it just finishes.
                r.s32(a0, 1);
                r.s32(v1, 0xCC0000);
                g.write<uint8_t>(kFlowDone, 1);
            }
            r.s32(v1, 0xCC0000);
            r.s32(v1, g.read<uint8_t>(kFlowDone));
            if (!r(v1))
                return frame.restoreAndReturn(0xBF4D78);

            // The state asked to finish: do the pending work, clear the flag, notify (9E1D30 with a0 = 3).
            PES6_CALL(0xBF4510, 0xBF4C28);
            r.s32(v0, 0xCC0000);
            r.s32(a0, 3);
            g.write<uint8_t>(kFlowDone, 0);
            r.u64(a1, 0);
            PES6_CALL(0x9E1D30, 0xBF4C3C);

            // Advance the queue position, clamped to 19.
            r.s32(v0, 0xCC0000);
            r.s32(v1, 0xCC0000);
            r.s32(a0, g.read<uint8_t>(kFlowQueuePos));
            r.s32(a0, r.u32(a0) + 1);
            g.write<uint8_t>(kFlowQueuePos, uint8_t(r.u32(a0)));
            r.s32(v0, 0xCC0000);
            r.s32(v0, g.read<uint8_t>(kFlowQueuePos));
            r.u64(at, r.s(v0) < 20);
            if (!r(at))
            {
                r.s32(v1, 19);
                r.s32(v0, 0xCC0000);
                g.write<uint8_t>(kFlowQueuePos, uint8_t(r.u32(v1)));
                PES6_BACK(0xBF4D00, 0xBF4C6C);
            }

            // Copy the 23 per-slot bytes into the slot objects (+0x2C) and tell the object (1A58E0).
            r.s32(s2, kFlowSlotObjects);
            r.s32(s0, kFlowState);
            r.u64(s1, 0);
            for (;;)
            {
                r.s32(v1, g.read<uint8_t>(r.u32(s0) + 0x18));
                r.s32(v0, g.read<uint32_t>(r.u32(s2) + 4));
                g.write<uint8_t>(r.u32(v0) + 0x2C, uint8_t(r.u32(v1)));
                r.s32(v0, g.read<uint32_t>(r.u32(s2) + 4));
                r.s32(a0, g.read<uint32_t>(r.u32(v0)));
                r.s32(a1, g.read<uint8_t>(r.u32(s0) + 0x2F));
                PES6_CALL(0x1A58E0, 0xBF4C94);
                r.s32(s1, r.u32(s1) + 1);
                r.s32(s0, r.u32(s0) + 1);
                r.u64(v0, r.s(s1) < 23);
                r.s32(s2, r.u32(s2) + 0x240);
                if (!r(v0)) break;
                PES6_BACK(0xBF4CA8, 0xBF4C80);
            }

            // Next queued state, unless the queue is over (position >= 20 or terminator 19).
            r.s32(v0, 0xCC0000);
            r.s32(a0, g.read<uint8_t>(kFlowQueuePos));
            r.u64(at, r.s(a0) < 20);
            bool queueOver = !r(at);
            if (!queueOver)
            {
                r.s32(v1, 0xCC0000);
                r.s32(v0, 19);
                r.s32(v1, kFlowQueue);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(a0, g.read<uint8_t>(r.u32(v1)));
                queueOver = r(a0) == r(v0);
            }
            if (!queueOver)
            {
                // Make it the current state and start it (BF4860 takes the state in a0).
                r.s32(v1, 0xCC0000);
                r.s32(v0, 0xCC0000);
                g.write<uint8_t>(kFlowState, uint8_t(r.u32(a0)));
                r.s32(a0, g.read<uint8_t>(kFlowState));
                PES6_CALL(0xBF4860, 0xBF4CEC);
                PES6_BACK(0xBF4CF4, 0xBF4C10);
                return frame.restoreAndReturn(0xBF4D78);
            }

            // Queue over: closing the flow. States 2 and 17 are left alone, a state 2 only when the slot flag is
            // set (then, like every other state, the restart flag is raised).
            r.s32(v0, 0xCC0000);
            r.s32(v1, 2);
            r.s32(a0, g.read<uint8_t>(kFlowState));
            bool raiseRestart;
            if (r(a0) == 2)
            {
                r.s32(v0, g.read<uint8_t>(kFlowWithSlot));
                raiseRestart = r(v0) != 0;
            }
            else
            {
                r.s32(v0, 17);
                raiseRestart = r(a0) != r(v0);
            }
            if (raiseRestart)
            {
                r.s32(v1, 1);
                r.s32(v0, 0xCC0000);
                g.write<uint8_t>(kFlowRestartFlag, uint8_t(r.u32(v1)));
            }
            r.s32(v1, 19);
            r.s32(v0, 0xCC0000);
            g.write<uint8_t>(kFlowState, uint8_t(r.u32(v1)));
            r.s32(a0, 2);
            PES6_CALL(0x9E1CB0, 0xBF4D58);
            PES6_BACK(0xBF4D60, 0xBF4C10);
            return frame.restoreAndReturn(0xBF4D78);
        }

        // div: HI = remainder, LO = quotient (the R5900 results for divisor 0 and INT_MIN / -1 included)
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor == 0)
            {
                c->lo = dividend < 0 ? 1ull : ~uint64_t(0);
                c->hi = uint64_t(int64_t(dividend));
            }
            else if (divisor == -1 && dividend == INT32_MIN)
            {
                c->lo = uint64_t(int64_t(INT32_MIN));
                c->hi = 0;
            }
            else
            {
                c->lo = uint64_t(int64_t(dividend / divisor));
                c->hi = uint64_t(int64_t(dividend % divisor));
            }
        }

        // B3C450. One tick of the goal-celebration flow. Its own state is the level-3 state of the match-state
        // table (9E1C90 reads it, 9E1D30 sets it), counted in 0xCBCB14 ticks:
        //   0  start: reset the scene (B3CF80, B267F0, B25C50, B27010, B37C10, 2561A0), clear 0x591E14, go to 1
        //   1  run the reaction (B3CB50 assigns the celebration action, B3C8D0), wait half a second (0x591BE4 is the
        //      tick rate), then go to 2
        //   2  pick a celebrating player slot (random through BF6270, or the one from B37960), wait until that player
        //      is ready / near (C01090, |dist| < 768) or until the timeouts at 0xCBCB14/18, then set a new timer
        //      from 960 / tickRate (152130) and go to 3
        //   3  wait until 1520F0 says the camera/clip is done, go to 4
        //   4  wait for 17F900, tear down the scene, clear the ball owner and reset the ball
        // Every path ends by counting the tick (0xCBCB14 += 1).
        constexpr uint32_t kCelebrationClock = 0xCBCB14, kCelebrationTimeout = 0xCBCB18;
        constexpr uint32_t kCelebrationWait = 0x591E14, kCelebrationActor = 0x591E18, kCelebrationFlag = 0x591E4C;
        constexpr uint32_t kTickRate = 0x591BE4, kSlotObjects = 0x58E5B0;

        Result tickGoalCelebration(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            r.s32(a0, 3);
            PES6_CALL(0x9E1C90, 0xB3C460);
            r.u64(a0, r(v0) & 0xFF);
            const uint32_t state = r.u32(a0);
            // the chain of "li v1, n; beq a0, v1" leaves v1 = the state it matched (1 for 0, 1 and unknown)
            r.s32(v1, state >= 1 && state <= 4 ? state : 1);

            switch (state)
            {
            case 0:
            {
                // Start: reset the scene, then fall into the state-1 work.
                PES6_CALL(0xB3CF80, 0xB3C4AC);
                PES6_CALL(0xB267F0, 0xB3C4B4);
                r.u64(a0, 0);
                PES6_CALL(0xB25C50, 0xB3C4BC);
                r.u64(a0, 0);
                PES6_CALL(0xB27010, 0xB3C4C4);
                PES6_CALL(0xB37C10, 0xB3C4CC);
                r.s32(a0, 1);
                PES6_CALL(0x2561A0, 0xB3C4D4);
                r.s32(v0, 0x590000);
                r.s32(a0, 3);
                g.write<uint32_t>(r.u32(v0) + 7700, 0);
                r.s32(a1, 1);
                PES6_CALL(0x9E1D30, 0xB3C4E8);
            }
                [[fallthrough]];
            case 1:
            {
                PES6_CALL(0xB3CB50, 0xB3C4F0);
                PES6_CALL(0xB3C8D0, 0xB3C4F8);
                r.s32(a0, 11);
                PES6_CALL(0x2562B0, 0xB3C500);
                r.s32(v1, 0x590000);
                r.s32(a0, 0xCC0000);
                r.s32(v1, g.read<uint8_t>(r.u32(v1) + 7140));
                r.s32(a0, g.read<uint32_t>(kCelebrationClock));
                r.s32(v1, r.u32(v1) >> 1);
                r.u64(v1, r(a0) < r(v1));
                if (!r(v1))
                {
                    // Half a second is over: free the wait slot, stop the clip (9B4450) and go to state 2.
                    r.s32(v0, 0x590000);
                    r.u64(a0, 0);
                    g.write<uint32_t>(kCelebrationWait, 0);
                    PES6_CALL(0x9B4450, 0xB3C530);
                    r.s32(a0, 3);
                    r.s32(a1, 2);
                    PES6_CALL(0x9E1D30, 0xB3C53C);
                }
                break;
            }
            case 2:
            {
                PES6_CALL(0xB3CB50, 0xB3C54C);
                PES6_CALL(0xB3C8D0, 0xB3C554);
                PES6_CALL(0xB37960, 0xB3C55C);
                if (r(v0))
                    PES6_CALL(0xB37950, 0xB3C56C);
                PES6_CALL(0xBF6270, 0xB3C574);
                r.s32(v1, 255);
                if (r(v0) == r(v1))
                {
                    r.s32(a0, 1); // 255 from the random pick: slot 1
                }
                else
                {
                    PES6_CALL(0xBF6270, 0xB3C588);
                    r.s32(v1, 23);
                    divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
                    r.u64(a0, c->hi); // slot = random % 23
                }
                // s1 = &slotObjects[slot] (0x240 bytes each), s0 = "ready"
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + 0xFFFFE5B0u); // 0x58E5B0
                r.s32(v1, r.u32(v1) << 6);
                r.u64(s0, 0);
                r.s32(s1, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xBA91C0, 0xB3C5B4);
                if (!r(v0))
                {
                    // Not ready: look at the slot's object and at the timeouts. Every outcome goes back to 5C8.
                    r.s32(a0, 1);
                    PES6_CALL(0xC01090, 0xB3C6C4);
                    bool decided = false; // goes to 5C8 (with s0 = 1, or 0 where the original leaves it)
                    if (!r(v0))
                    {
                        c->f[0] = g.read<float>(r.u32(s1) + 224);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        r.s32(v1, 0x44400000);
                        c->f[0] = std::bit_cast<float>(r.u32(v1)); // 768.0f
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        {
                            r.s32(s0, 1);
                            PES6_BACK(0xB3C6F4, 0xB3C5C8);
                            decided = true;
                        }
                    }
                    if (!decided)
                    {
                        r.s32(a0, 1);
                        PES6_CALL(0xC01090, 0xB3C6FC);
                        bool timeoutHalf = false;
                        if (r(v0))
                        {
                            r.s32(v1, 0xCC0000);
                            r.s32(a0, 0xCC0000);
                            r.s32(v1, g.read<uint32_t>(kCelebrationTimeout));
                            r.s32(a0, g.read<uint32_t>(kCelebrationClock));
                            r.s32(v1, r.u32(v1) >> 1);
                            r.u64(v1, r(a0) < r(v1));
                            timeoutHalf = !r(v1); // clock >= timeout / 2: ready now
                        }
                        if (timeoutHalf)
                        {
                            r.s32(s0, 1);
                            PES6_BACK(0xB3C72C, 0xB3C5C8);
                        }
                        else
                        {
                            r.s32(a0, 1);
                            PES6_CALL(0xC01090, 0xB3C734);
                            if (r(v0))
                            {
                                PES6_BACK(0xB3C73C, 0xB3C5C8);
                            }
                            else
                            {
                                r.s32(a0, 0xCC0000);
                                r.s32(v1, 0xCC0000);
                                r.s32(a0, g.read<uint32_t>(kCelebrationClock));
                                r.s32(v1, g.read<uint32_t>(kCelebrationTimeout));
                                r.u64(v1, r(a0) < r(v1));
                                if (r(v1))
                                {
                                    PES6_BACK(0xB3C758, 0xB3C5C8);
                                }
                                else
                                {
                                    // Timeout reached: the original jumps back to the "ready" branch at 72C,
                                    // which itself branches back to 5C8 with s0 = 1.
                                    PES6_BACK(0xB3C760, 0xB3C72C);
                                    r.s32(s0, 1);
                                    PES6_BACK(0xB3C72C, 0xB3C5C8);
                                }
                            }
                        }
                    }
                }
                else
                {
                    r.u64(s0, 1);
                }
                if (r(s0))
                {
                    // Ready: arm a timer of 960 / tickRate ticks (152130) and go to state 3.
                    r.s32(v0, 0x590000);
                    r.s32(v1, 960);
                    r.s32(v0, g.read<uint8_t>(r.u32(v0) + 7140));
                    r.s32(a0, 1);
                    divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
                    r.u64(v0, c->lo);
                    r.u64(a1, r(v0) & 0xFF);
                    PES6_CALL(0x152130, 0xB3C5E8);
                    r.s32(a0, 3);
                    r.u64(a1, r(a0));
                    PES6_CALL(0x9E1D30, 0xB3C5F4);
                }
                break;
            }
            case 3:
            {
                PES6_CALL(0xB3CB50, 0xB3C604);
                PES6_CALL(0x1520F0, 0xB3C60C);
                if (r(v0))
                {
                    r.s32(a0, 3);
                    r.s32(a1, 4);
                    PES6_CALL(0x9E1D30, 0xB3C620);
                }
                break;
            }
            case 4:
            {
                PES6_CALL(0x17F900, 0xB3C630);
                if (!r(v0)) break;
                PES6_CALL(0xB37910, 0xB3C640);
                PES6_CALL(0xB3C7D0, 0xB3C648);
                PES6_CALL(0xB25220, 0xB3C650);
                PES6_CALL(0xB24EB0, 0xB3C658);
                r.u64(a0, 0);
                PES6_CALL(0xB27010, 0xB3C660);
                PES6_CALL(0xB267F0, 0xB3C668);
                PES6_CALL(0xBCCA00, 0xB3C670);
                if (r(v0))
                {
                    // Over: the ball loses its owner and goes back to the place at y = -28 (0xC1E00000 is -28.0f).
                    const uint32_t ballPtr = r.u32(gp) - 32252;
                    r.s32(a0, g.read<uint32_t>(ballPtr));
                    r.s32(a1, 0xC1E00000u);
                    r.s32(v1, 0x590000);
                    r.s32(v0, 0x590000);
                    g.write<uint32_t>(r.u32(a0) + 20, r.u32(a1));
                    r.s32(a0, g.read<uint32_t>(ballPtr));
                    g.write<uint8_t>(r.u32(a0) + 98, 0);
                    g.write<uint8_t>(kCelebrationFlag, 0);
                    g.write<uint8_t>(kCelebrationActor, 0);
                }
                else
                {
                    // Not over yet: pick the next actor with a random number (AFBA70 / AFBAB0 by C01090), keep it.
                    r.s32(a0, 1);
                    PES6_CALL(0xC01090, 0xB3C768);
                    if (!r(v0))
                    {
                        PES6_CALL(0xBF6270, 0xB3C778);
                        r.u64(a0, r(v0) & 0xFF);
                        PES6_CALL(0xAFBA70, 0xB3C780);
                        r.s32(v1, 0x590000);
                        g.write<uint8_t>(kCelebrationActor, uint8_t(r.u32(v0)));
                        PES6_BACK(0xB3C78C, 0xB3C6A4);
                    }
                    else
                    {
                        PES6_CALL(0xBF6270, 0xB3C794);
                        r.u64(a0, r(v0) & 0xFF);
                        PES6_CALL(0xAFBAB0, 0xB3C79C);
                        r.s32(v1, 0x590000);
                        g.write<uint8_t>(kCelebrationActor, uint8_t(r.u32(v0)));
                        PES6_BACK(0xB3C7AC, 0xB3C6A4);
                    }
                }
                r.s32(a0, 1);
                PES6_CALL(0xBF6240, 0xB3C6A4);
                break;
            }
            default:
                break;
            }

            // Every path counts the tick.
            r.s32(a0, 0xCC0000);
            r.s32(v1, 0xCC0000);
            r.s32(a0, g.read<uint32_t>(kCelebrationClock));
            r.s32(a0, r.u32(a0) + 1);
            g.write<uint32_t>(kCelebrationClock, r.u32(a0));
            return frame.restoreAndReturn(0xB3C7BC);
        }

        // BD3CF0. Run one tick of a scripted actor (goal celebrations and other cut-scene sequences). a0 = the sequence
        // object: +0 the actor (+0x1C x position, +4 -> +0x30 the actor's id), +4 the motion state:
        //   +0 flags (8 = initialised, 0x10 = wait for the entry motion, 0x20/0x40 = leave states), +6 expected id,
        //   +0xD kind, +0xF step, +0x10 sub-step, +0x12 mode.
        // f12 / f13 = the two floats handed to every step function. The step byte selects from the table at 0xCB2400:
        //   0 enter, 1 wait for the entry motion (BD5DB0), 2 arrive (BD40A0), 3 approach (BD4F70),
        //   4 act (BD48A0, BD2C40), 5 hold (BD1A60).
        // Whatever the step did, the mode byte is refreshed from the step, the actor's x is clamped to +-512 around
        // where it started and, if its id changed, the motion is committed (207390).
        enum class Seq
        {
            Initialise,    // BD3F34
            Dispatch,      // BD3D3C
            Enter,         // BD3D70
            WaitFlag,      // BD3D84: flag 0x10?
            WaitMotion,    // BD3F84
            NoWait,        // BD3D98
            NextStep,      // BD3D9C: step + 1, sub-step 0, then the arrive step
            Arrive,        // BD3DB0
            ArriveDone,    // BD3FA0
            Approach,      // BD3DFC
            Act,           // BD3E2C
            ActAfter,      // BD3E3C
            ActLeave,      // BD3FB8
            ActCheck,      // BD3FBC
            Hold,          // BD3E64
            Tail,          // BD3E90
            ModeTail,      // BD3EB8
            Clamp,         // BD3EE4
            Finish,        // BD3F14
        };

        Result runSequenceActor(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // The six step addresses of the table (code, in the overlay): anything else is not this function.
            static const uint32_t expected[6] = {0xBD3D70, 0xBD3D84, 0xBD3DB0, 0xBD3DFC, 0xBD3E2C, 0xBD3E64};
            for (int i = 0; i < 6; ++i)
                if (g.read<uint32_t>(0xCB2400 + 4 * i) != expected[i]) return Result::Declined;
            Frame frame{g, 112, 80, 4, 2};
            if (!frame.enter()) return Result::Declined;
            const uint32_t sp = g.sp();
            const uint32_t pairAddr = sp + 104; // local pair (f21, f20) handed to BD4200 and read back

            r.u64(s2, r(a0));
            const uint32_t obj = r.u32(s2);
            auto motion = [&]() { return g.read<uint32_t>(obj + 4); };
            r.s32(a1, g.read<uint32_t>(obj));
            c->f[21] = c->f[12];
            r.s32(v1, motion());
            r.s32(s1, g.read<uint32_t>(r.u32(a1) + 28));
            r.s32(a0, g.read<uint32_t>(r.u32(a1) + 4));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            r.s32(s0, g.read<uint16_t>(r.u32(a0) + 0x30));
            r.u64(v1, r(v1) & 8);
            c->f[20] = c->f[13];
            Seq at_ = r(v1) ? Seq::Dispatch : Seq::Initialise;

            // "step + 1, sub-step = 0" on the motion state, as the original does through the pointer in v1 / v0
            auto advance = [&](bool viaA1) {
                if (viaA1)
                {
                    r.s32(v0, g.read<uint8_t>(r.u32(a1)));
                    r.s32(v0, r.u32(v0) + 1);
                    g.write<uint8_t>(r.u32(a1), uint8_t(r.u32(v0)));
                }
                else
                {
                    r.s32(v0, g.read<uint8_t>(r.u32(v1) + 15));
                    r.s32(v0, r.u32(v0) + 1);
                    g.write<uint8_t>(r.u32(v1) + 15, uint8_t(r.u32(v0)));
                }
                r.s32(v0, motion());
                g.write<uint8_t>(r.u32(v0) + 0x10, 0);
            };

            for (;;)
            {
                switch (at_)
                {
                case Seq::Initialise:
                    // First tick: clear the 8-byte pair, store (f21, f20), let BD4200 set the sequence up.
                    r.s32(v1, pairAddr);
                    r.s32(v0, 8);
                    for (;;)
                    {
                        g.write<uint8_t>(r.u32(v1), 0);
                        r.s32(v0, r.u32(v0) - 1);
                        r.s32(v1, r.u32(v1) + 1);
                        if (!r(v0)) break;
                        PES6_BACK(0xBD3F54, 0xBD3F40);
                    }
                    r.s32(a1, pairAddr);
                    r.s32(s3, pairAddr + 4);
                    r.u64(a0, r(s2));
                    r.u64(a2, r(a1));
                    g.write(pairAddr, c->f[21]);
                    g.write(r.u32(s3), c->f[20]);
                    PES6_CALL(0xBD4200, 0xBD3F70);
                    c->f[21] = g.read<float>(pairAddr);
                    c->f[20] = g.read<float>(r.u32(s3));
                    PES6_BACK(0xBD3F7C, 0xBD3D3C);
                    at_ = Seq::Dispatch;
                    break;

                case Seq::Dispatch:
                {
                    r.s32(v1, motion());
                    r.s32(a1, r.u32(v1) + 15);
                    r.s32(v1, g.read<uint8_t>(r.u32(v1) + 15));
                    r.u64(at, r(v1) < 6);
                    if (!r(at)) { at_ = Seq::Tail; break; }
                    r.s32(a0, 0xCB0000);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(a0, r.u32(a0) + 9216);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                    switch (r.u32(v1))
                    {
                    case 0xBD3D70: at_ = Seq::Enter; break;
                    case 0xBD3D84: at_ = Seq::WaitFlag; break;
                    case 0xBD3DB0: at_ = Seq::Arrive; break;
                    case 0xBD3DFC: at_ = Seq::Approach; break;
                    case 0xBD3E2C: at_ = Seq::Act; break;
                    default: at_ = Seq::Hold; break; // 0xBD3E64
                    }
                    break;
                }

                case Seq::Enter:
                    advance(true);
                    at_ = Seq::WaitFlag;
                    break;

                case Seq::WaitFlag:
                    r.s32(v0, motion());
                    r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                    r.u64(v0, r(v0) & 0x10);
                    if (r(v0))
                    {
                        r.u64(a0, r(s2));
                        at_ = Seq::WaitMotion;
                    }
                    else
                        at_ = Seq::NoWait;
                    break;

                case Seq::WaitMotion:
                    c->f[12] = c->f[21];
                    c->f[13] = c->f[20];
                    PES6_CALL(0xBD5DB0, 0xBD3F88);
                    if (!r(v0))
                    {
                        PES6_BACK(0xBD3F90, 0xBD3E90);
                        at_ = Seq::Tail;
                        break;
                    }
                    r.s32(v1, motion());
                    PES6_BACK(0xBD3F98, 0xBD3D9C);
                    at_ = Seq::NextStep;
                    break;

                case Seq::NoWait:
                    r.s32(v1, motion());
                    at_ = Seq::NextStep;
                    break;

                case Seq::NextStep:
                    advance(false);
                    at_ = Seq::Arrive;
                    break;

                case Seq::Arrive:
                    r.u64(a0, r(s2));
                    PES6_CALL(0xBD40A0, 0xBD3DB0);
                    if (!r(v0)) { at_ = Seq::Tail; break; }
                    r.s32(a1, motion());
                    r.s32(v1, g.read<uint16_t>(r.u32(a1) + 6));
                    if (r(v1))
                    {
                        r.s32(a0, g.read<uint32_t>(obj));
                        r.u64(v1, r(v1) & 0xFFFF);
                        r.s32(a0, g.read<uint32_t>(r.u32(a0) + 4));
                        r.s32(a0, g.read<uint16_t>(r.u32(a0) + 0x30));
                        if (r(a0) == r(v1))
                        {
                            // The actor reached the expected id: step 5 (hold).
                            r.s32(v1, 5);
                            g.write<uint8_t>(r.u32(a1) + 15, uint8_t(r.u32(v1)));
                            r.s32(v1, motion());
                            g.write<uint8_t>(r.u32(v1) + 0x10, 0);
                            at_ = Seq::Tail;
                            break;
                        }
                    }
                    at_ = Seq::ArriveDone;
                    break;

                case Seq::ArriveDone:
                    r.s32(v0, g.read<uint8_t>(r.u32(a1) + 15));
                    r.s32(v0, r.u32(v0) + 1);
                    g.write<uint8_t>(r.u32(a1) + 15, uint8_t(r.u32(v0)));
                    r.s32(v0, motion());
                    g.write<uint8_t>(r.u32(v0) + 0x10, 0);
                    PES6_BACK(0xBD3FB0, 0xBD3DFC);
                    at_ = Seq::Approach;
                    break;

                case Seq::Approach:
                    r.u64(a0, r(s2));
                    c->f[12] = c->f[21];
                    c->f[13] = c->f[20];
                    PES6_CALL(0xBD4F70, 0xBD3E04);
                    if (!r(v0)) { at_ = Seq::Tail; break; }
                    r.s32(v1, motion());
                    advance(false);
                    at_ = Seq::Act;
                    break;

                case Seq::Act:
                    r.u64(a0, r(s2));
                    c->f[12] = c->f[21];
                    c->f[13] = c->f[20];
                    PES6_CALL(0xBD48A0, 0xBD3E34);
                    at_ = Seq::ActAfter;
                    break;

                case Seq::ActAfter:
                    r.s32(a1, motion());
                    r.s32(a0, g.read<uint32_t>(r.u32(a1)));
                    r.u64(v1, r(a0) & 0x20);
                    if (r(v1)) { at_ = Seq::ActLeave; break; }
                    r.u64(v1, r(a0) & 0x40);
                    if (!r(v1)) { at_ = Seq::Tail; break; }
                    r.s32(a0, g.read<uint8_t>(r.u32(a1) + 0x12));
                    at_ = Seq::ActCheck;
                    break;

                case Seq::ActLeave:
                    r.s32(a0, g.read<uint8_t>(r.u32(a1) + 0x12));
                    at_ = Seq::ActCheck;
                    break;

                case Seq::ActCheck:
                    // Only in mode 4 does the leave step run.
                    r.s32(v1, 4);
                    if (r(a0) != r(v1))
                    {
                        PES6_BACK(0xBD3FC0, 0xBD3E90);
                        at_ = Seq::Tail;
                        break;
                    }
                    c->f[12] = c->f[21];
                    r.u64(a0, r(s2));
                    c->f[13] = c->f[20];
                    PES6_CALL(0xBD2C40, 0xBD3FD0);
                    if (!r(v0))
                    {
                        PES6_BACK(0xBD3FD8, 0xBD3E90);
                        at_ = Seq::Tail;
                        break;
                    }
                    r.s32(a0, motion());
                    r.s32(v1, g.read<uint8_t>(r.u32(a0) + 15));
                    r.s32(v1, r.u32(v1) + 1);
                    g.write<uint8_t>(r.u32(a0) + 15, uint8_t(r.u32(v1)));
                    r.s32(v1, motion());
                    g.write<uint8_t>(r.u32(v1) + 0x10, 0);
                    PES6_BACK(0xBD3FF4, 0xBD3E90);
                    at_ = Seq::Tail;
                    break;

                case Seq::Hold:
                    c->f[12] = c->f[21];
                    r.u64(a0, r(s2));
                    c->f[13] = c->f[20];
                    PES6_CALL(0xBD1A60, 0xBD3E6C);
                    if (!r(v0)) { at_ = Seq::Tail; break; }
                    r.s32(v1, motion());
                    r.s32(a0, 4);
                    g.write<uint8_t>(r.u32(v1) + 15, uint8_t(r.u32(a0)));
                    r.s32(v1, motion());
                    g.write<uint8_t>(r.u32(v1) + 0x10, 0);
                    at_ = Seq::Tail;
                    break;

                case Seq::Tail:
                    // Refresh the mode byte from the step: steps 0..2 -> 1, step 4 keeps it, the others -> 2.
                    r.s32(a1, motion());
                    r.s32(a0, g.read<uint8_t>(r.u32(a1) + 15));
                    r.u64(v1, r.s(a0) < 3);
                    if (r(v1))
                    {
                        r.s32(v1, 1);
                        g.write<uint8_t>(r.u32(a1) + 0x12, uint8_t(r.u32(v1)));
                        PES6_BACK(0xBD3FFC, 0xBD3EB8);
                    }
                    else
                    {
                        r.s32(v1, 4);
                        if (r(a0) != r(v1))
                        {
                            r.s32(v1, 2);
                            g.write<uint8_t>(r.u32(a1) + 0x12, uint8_t(r.u32(v1)));
                        }
                    }
                    at_ = Seq::ModeTail;
                    break;

                case Seq::ModeTail:
                    r.s32(a0, motion());
                    r.s32(v1, 7);
                    r.s32(a1, g.read<uint8_t>(r.u32(a0) + 13));
                    if (r(a1) != r(v1))
                    {
                        r.s32(a0, g.read<uint8_t>(r.u32(a0) + 0x12));
                        r.s32(v1, 2);
                        if (r(a0) != r(v1))
                        {
                            r.u64(a0, r(s2));
                            PES6_CALL(0xBD3BE0, 0xBD3EDC);
                        }
                    }
                    at_ = Seq::Clamp;
                    break;

                case Seq::Clamp:
                {
                    // Keep the actor's x within 512 of where it started this tick.
                    r.s32(v1, g.read<uint32_t>(obj));
                    r.s32(a0, r.u32(s1) - 512);
                    r.s32(a1, g.read<uint32_t>(r.u32(v1) + 28));
                    r.s32(a2, r.u32(v1) + 28);
                    r.u64(v1, r.s(a1) < r.s(a0));
                    if (r(v1))
                        g.write<uint32_t>(r.u32(a2), r.u32(a0));
                    else
                    {
                        r.s32(v1, r.u32(s1) + 512);
                        r.u64(at, r.s(v1) < r.s(a1));
                        if (r(at))
                            g.write<uint32_t>(r.u32(a2), r.u32(v1));
                    }
                    at_ = Seq::Finish;
                    break;
                }

                case Seq::Finish:
                    r.s32(a0, g.read<uint32_t>(obj));
                    r.u64(v1, r(s0) & 0xFFFF);
                    r.s32(a0, g.read<uint32_t>(r.u32(a0) + 4));
                    r.s32(a1, g.read<uint16_t>(r.u32(a0) + 0x30));
                    if (r(a1) != r(v1))
                    {
                        // The actor's id changed during the tick: commit the motion change.
                        r.s32(a1, 16);
                        PES6_CALL(0x207390, 0xBD4004);
                        PES6_BACK(0xBD400C, 0xBD3F2C);
                    }
                    return frame.restoreAndReturn(0xBD402C);
                }
            }
        }

        // B3CB50. Assign the goal reactions to the 23 player slots (objects at 0x58E5B0, stride 0x240; +0 state,
        // +4 motion record, +0x16 action class, +0x18 action argument, +0x26/+0x2A two shorts of a target).
        // Part 1: when conditions around the ball are right (several tests on the ball's position and speed), a
        // random neighbour pick is made over the slots and eligible ones are handed to B36400 (a0 = 2, a1 = 1).
        // Part 2: every slot is looked at: those in state 1 or 12 close to their target (9B30B0 <= 64) and past
        // half a second get class 51 with argument 104 (or 0 and a 9832C0 call), the rest are just updated
        // (ACBF70). Part 3: closing calls (AD0A20, B36000) and, depending on the clock 0xCBCB14, the ball's state.
        constexpr uint32_t kGoalPhase = 0xCBCAD1, kBallRef = 0x5926E6;

        // 255 -> slot 1, otherwise slot = n % 23 (the original divides s0 / 23 and reads HI)
        Result assignCelebrationActions(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            const uint32_t ballPtr = r.u32(gp) - 32252;

            PES6_CALL(0xBF6270, 0xB3CB60);
            r.s32(v1, 255);
            if (r(v0) != r(v1))
                PES6_CALL(0xBF6270, 0xB3CB74);
            r.s32(a0, 2);
            PES6_CALL(0xB363E0, 0xB3CB7C);

            // Part 1 is skipped (-> part 2) when any of the tests fails.
            bool part1 = false;
            if (!r(v0))
            {
                r.s32(v0, 0xCC0000);
                r.s32(v1, 67);
                r.s32(v0, g.read<uint8_t>(kGoalPhase));
                if (r(v0) != r(v1))
                {
                    r.s32(v1, 0xCC0000);
                    r.s32(v0, 0x590000);
                    r.s32(v1, g.read<uint32_t>(kCelebrationClock));
                    r.s32(v0, g.read<uint8_t>(kTickRate));
                    r.u64(at, r(v1) < r(v0));
                    if (r(at))
                    {
                        r.s32(v0, 0x590000);
                        r.s32(a0, g.read<uint32_t>(ballPtr));
                        r.s32(v0, g.read<uint8_t>(kBallRef));
                        r.s32(v0, r.u32(v0) << 2);
                        r.s32(v1, r.u32(v0) + r.u32(a0));
                        c->f[0] = g.read<float>(r.u32(v1) + 2940);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        r.s32(v0, 0x442A0000);
                        r.u64(v0, r(v0) | 0xC000);
                        c->f[0] = std::bit_cast<float>(r.u32(v0));
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        {
                            c->f[1] = g.read<float>(r.u32(a0) + 16);
                            c->f[3] = FPU_ABS_S(c->f[1]);
                            c->f[0] = g.read<float>(r.u32(v1) + 1148);
                            c->f[2] = FPU_ABS_S(c->f[0]);
                            bool go = false;
                            if (r.compare(FPU_C_OLT_S(c->f[3], c->f[2])))
                            {
                                r.s32(v0, g.read<uint32_t>(r.u32(a0) + 80));
                                r.u64(at, r.s(v0) < 16385);
                                go = !r(at);
                            }
                            if (!go)
                            {
                                c->f[2] = FPU_ABS_S(c->f[1]);
                                c->f[1] = FPU_ABS_S(c->f[0]);
                                if (!r.compare(FPU_C_OLT_S(c->f[2], c->f[1])))
                                {
                                    c->f[1] = FPU_ABS_S(c->f[0]);
                                    r.s32(v0, 0x46580000);
                                    r.u64(v0, r(v0) | 0x6400);
                                    c->f[0] = std::bit_cast<float>(r.u32(v0));
                                    go = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                                }
                            }
                            part1 = go;
                        }
                    }
                }
            }

            if (part1)
            {
                // Walk the slots 1..22: eligible ones (a different state than the random pick, close to the
                // ball side) are reported to B36400.
                r.s32(s0, 1);
                for (;;)
                {
                    r.s32(v0, 255);
                    if (r(s0) == r(v0))
                        r.s32(a0, 1);
                    else
                    {
                        r.s32(v0, 23);
                        divide(c, int32_t(r.u32(s0)), int32_t(r.u32(v0)));
                        r.u64(a0, c->hi);
                    }
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v0, r.u32(v0) + 0xFFFFE5B0u);
                    r.s32(v1, r.u32(v1) << 6);
                    r.s32(s2, r.u32(v0) + r.u32(v1));
                    r.s32(s1, g.read<uint8_t>(r.u32(s2)));
                    PES6_CALL(0xBF6270, 0xB3CC88);
                    if (r(s1) != r(v0))
                    {
                        c->f[0] = g.read<float>(r.u32(s2) + 232);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        r.s32(v0, 0x446A0000);
                        r.u64(v0, r(v0) | 0xC000);
                        c->f[0] = std::bit_cast<float>(r.u32(v0));
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        {
                            r.u64(a0, r(s2));
                            PES6_CALL(0xA09EC0, 0xB3CCBC);
                            if (r(v0))
                            {
                                r.s32(a0, 2);
                                r.s32(a1, 1);
                                PES6_CALL(0xB36400, 0xB3CCD0);
                            }
                        }
                    }
                    r.s32(s0, r.u32(s0) + 1);
                    r.u64(v0, r.s(s0) < 23);
                    if (!r(v0)) break;
                    PES6_BACK(0xB3CCE0, 0xB3CC58);
                }
            }

            // Part 2: every slot 1..22 gets looked at.
            r.s32(s1, 1);
            for (;;)
            {
                r.s32(v0, 255);
                if (r(s1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(s1)), int32_t(r.u32(v0)));
                    r.u64(a0, c->hi);
                }
                r.s32(v0, r.u32(a0) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(v1, r.u32(v1) + 0xFFFFE5B0u);
                r.s32(a0, r.u32(a0) << 6);
                r.s32(v0, 1);
                r.s32(s0, r.u32(v1) + r.u32(a0));
                const uint32_t slot = r.u32(s0);
                r.s32(v1, g.read<uint8_t>(slot));

                // Per slot: Near (state 1 or 12: may be handed a celebration), Check (the slot's own reaction),
                // Update (the common ACBF70 at the end).
                enum class SlotStep { Near, Check, Update } step = SlotStep::Check;
                if (r(v1) == r(v0))
                    step = SlotStep::Near;
                else
                {
                    r.s32(v0, 12);
                    if (r(v1) == r(v0)) step = SlotStep::Near;
                }

                if (step == SlotStep::Near)
                {
                    // Close to its target (9B30B0 <= 64) and past half a second: ask B3D220 and BBB8C0.
                    r.u64(a1, g.read<uint16_t>(slot + 42));
                    r.u64(a0, g.read<uint16_t>(slot + 38));
                    PES6_CALL(0x9B30B0, 0xB3CE6C);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 65);
                    if (!r(at))
                    {
                        PES6_BACK(0xB3CE7C, 0xB3CD38);
                    }
                    else
                    {
                        r.s32(v0, 0x590000);
                        r.s32(v1, 0xCC0000);
                        r.s32(v0, g.read<uint8_t>(kTickRate));
                        r.s32(v1, g.read<uint32_t>(kCelebrationClock));
                        r.s32(v0, r.u32(v0) >> 1);
                        r.u64(at, r(v0) < r(v1));
                        if (r(at))
                        {
                            PES6_BACK(0xB3CE9C, 0xB3CD38);
                        }
                        else
                        {
                            r.u64(a0, r(s0));
                            PES6_CALL(0xB3D220, 0xB3CEA4);
                            step = SlotStep::Update;
                            if (!r(v0))
                            {
                                PES6_BACK(0xB3CEAC, 0xB3CD84);
                            }
                            else
                            {
                                r.s32(a0, 10);
                                PES6_CALL(0xBBB8C0, 0xB3CEB4);
                                r.u64(at, r.s(v0) < 5);
                                if (!r(at))
                                {
                                    PES6_BACK(0xB3CEC0, 0xB3CD84);
                                }
                                else
                                {
                                    r.s32(v1, g.read<uint8_t>(slot + 22));
                                    r.s32(v0, 51);
                                    if (r(v1) == r(v0))
                                    {
                                        PES6_BACK(0xB3CED0, 0xB3CD84);
                                    }
                                    else
                                    {
                                        // Celebration class 51, argument 104.
                                        g.write<uint8_t>(slot + 22, uint8_t(r.u32(v0)));
                                        r.s32(v0, 104);
                                        g.write<uint16_t>(slot + 24, uint16_t(r.u32(v0)));
                                        PES6_BACK(0xB3CEE0, 0xB3CD84);
                                    }
                                }
                            }
                        }
                    }
                    // the four early "not yet" exits above continue at the slot's own reaction (BD38)
                    if (step != SlotStep::Update) step = SlotStep::Check;
                }

                if (step == SlotStep::Check)
                {
                    r.s32(v0, g.read<uint32_t>(slot + 4));
                    r.s32(v0, g.read<uint8_t>(r.u32(v0) + 44));
                    bool reacts = r(v0) != 0;
                    if (reacts)
                    {
                        r.s32(v1, g.read<uint8_t>(slot + 22));
                        r.s32(v0, 51);
                        reacts = r(v1) != r(v0); // not already celebrating
                    }
                    if (reacts)
                    {
                        r.u64(a0, r(s0));
                        PES6_CALL(0xBF7550, 0xB3CD58);
                        if (r(v0))
                        {
                            // Pending hand-over: 9832C0 with action 55, then class 51 / argument 0.
                            r.u64(a0, r(s0));
                            r.s32(a1, 55);
                            PES6_CALL(0x9832C0, 0xB3CEE8);
                            r.s32(v0, 51);
                            g.write<uint8_t>(slot + 22, uint8_t(r.u32(v0)));
                            g.write<uint16_t>(slot + 24, 0);
                            PES6_BACK(0xB3CEF8, 0xB3CD84);
                        }
                        else
                        {
                            r.s32(v1, g.read<uint8_t>(slot));
                            r.s32(v0, 1);
                            bool freeSlot = r(v1) == r(v0);
                            if (!freeSlot)
                            {
                                r.s32(v0, 12);
                                freeSlot = r(v1) == r(v0);
                            }
                            if (freeSlot)
                            {
                                r.u64(a0, r(s0));
                                PES6_CALL(0xB3D220, 0xB3CF00);
                                if (r(v0))
                                {
                                    r.s32(v1, 51);
                                    r.s32(v0, 104);
                                    g.write<uint8_t>(slot + 22, uint8_t(r.u32(v1)));
                                    g.write<uint16_t>(slot + 24, uint16_t(r.u32(v0)));
                                    PES6_BACK(0xB3CF1C, 0xB3CD84);
                                }
                                else
                                {
                                    r.u64(a0, r(s0));
                                    PES6_CALL(0xBBE2C0, 0xB3CF24);
                                    if (!r(v0))
                                    {
                                        PES6_BACK(0xB3CF2C, 0xB3CD84);
                                    }
                                    else
                                    {
                                        r.u64(a0, r(s0));
                                        r.s32(a1, 55);
                                        PES6_CALL(0x9832C0, 0xB3CF38);
                                        r.s32(v0, 51);
                                        g.write<uint8_t>(slot + 22, uint8_t(r.u32(v0)));
                                        g.write<uint16_t>(slot + 24, 0);
                                        PES6_BACK(0xB3CF48, 0xB3CD84);
                                    }
                                }
                            }
                        }
                    }
                }

                // Common slot update, then the next slot.
                r.u64(a0, r(s0));
                PES6_CALL(0xACBF70, 0xB3CD84);
                r.s32(s1, r.u32(s1) + 1);
                r.u64(v0, r.s(s1) < 23);
                if (!r(v0)) break;
                PES6_BACK(0xB3CD94, 0xB3CCEC);
            }

            // Part 3: closing calls, then the ball: pick a random slot and, on the special clock values, send it
            // to the ball (256250), then make sure the ball update (286A60) runs when the ball is not in state 3.
            PES6_CALL(0xAD0A20, 0xB3CD9C);
            PES6_CALL(0xB36000, 0xB3CDA4);
            r.s32(a0, 1);
            PES6_CALL(0xC01090, 0xB3CDAC);
            if (!r(v0))
            {
                PES6_CALL(0xBF6270, 0xB3CDBC);
                r.s32(v1, 255);
                if (r(v0) == r(v1))
                    r.s32(a0, 1);
                else
                {
                    PES6_CALL(0xBF6270, 0xB3CDD0);
                    r.s32(v1, 23);
                    divide(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(a1, 0x590000);
                r.s32(a0, r.u32(v1) + r.u32(a0));
                r.s32(a1, r.u32(a1) + 0xFFFFE5B0u);
                r.s32(a2, r.u32(a0) << 6);
                r.s32(v1, 0xCC0000);
                r.s32(a0, g.read<uint32_t>(kCelebrationClock));
                r.s32(v1, 96);
                r.s32(a1, r.u32(a1) + r.u32(a2));
                bool special = r(a0) == r(v1);
                static const uint32_t clocks[3] = {66, 36, 18};
                for (int i = 0; i < 3 && !special; ++i)
                {
                    r.s32(v1, clocks[i]);
                    special = r(a0) == r(v1);
                }
                if (!special)
                    special = r(a0) == 0;
                if (special)
                {
                    r.s32(a0, g.read<uint8_t>(r.u32(a1) + 18));
                    r.s32(a1, 1);
                    PES6_CALL(0x256250, 0xB3CE44);
                    r.s32(a0, g.read<uint32_t>(ballPtr));
                }
                else
                    r.s32(a0, g.read<uint32_t>(ballPtr));
            }
            else
                r.s32(a0, g.read<uint32_t>(ballPtr));
            r.s32(v1, 3);
            r.s32(a0, g.read<uint8_t>(r.u32(a0) + 98));
            if (r(a0) != r(v1))
            {
                PES6_CALL(0x286A60, 0xB3CF50);
                PES6_BACK(0xB3CF58, 0xB3CE60);
            }
            return frame.restoreAndReturn(0xB3CF6C);
        }

        // B374A0 (Pes6Cam_UpdateGoalSequence). The scripted goal camera: its own state is the byte at 0x592740
        // (jump table 0xCABFC0): 0 start (pick the replay actor pair at 0xCBCB28/29, set the timer), 1 wait for the
        // replay, 2 watch the ball / actor (conditions on 0xCBCAD1, 2A8930 distance), 3-4 cut (B37C90, BBB9F0), 5/6
        // idle, 7-8 fade out (BBBD40, BBB9F0). Every tick first rolls a random number (BF6270) for B2A420.
        constexpr uint32_t kCamState = 0x592740, kCamActors = 0xCBCB28, kCamPickRandom = 0xCBCB2C;
        constexpr uint32_t kCamMode = 0xCBCB2E, kCamWatching = 0xCBCB2D, kCamReady = 0xCBCB2F, kCamSub = 0xCBCB2A;
        constexpr uint32_t kCamPhase = 0xCBCB1C;

        Result updateGoalSequence(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            static const uint32_t expected[9] = {0xB374E8, 0xB37620, 0xB3766C, 0xB377D0, 0xB377E4,
                                                 0xB37864, 0xB37864, 0xB3780C, 0xB37838};
            for (int i = 0; i < 9; ++i)
                if (g.read<uint32_t>(0xCABFC0 + 4 * i) != expected[i]) return Result::Declined;
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;
            auto setState = [&](uint32_t value) { g.write<uint8_t>(kCamState, uint8_t(value)); };

            PES6_CALL(0xBF6270, 0xB374A8);
            r.u64(a0, r(v0));
            PES6_CALL(0xB2A420, 0xB374B0);
            r.s32(v1, 0x590000);
            r.s32(v1, g.read<uint8_t>(kCamState));
            r.u64(at, r(v1) < 9);
            if (!r(at)) return frame.restoreAndReturn(0xB378FC);
            r.s32(a0, 0xCB0000);
            r.s32(v1, r.u32(v1) << 2);
            r.s32(a0, r.u32(a0) + 0xFFFFBFC0u);
            r.s32(v1, r.u32(v1) + r.u32(a0));
            r.s32(v1, g.read<uint32_t>(r.u32(v1)));
            const uint32_t entry = r.u32(v1);

            // Which step runs first; the steps of one start sequence fall into each other.
            enum class Cam { Start, Wait, Watch, Cut, CutWait, Idle, FadeStart, FadeWait } step = Cam::Idle;
            switch (entry)
            {
            case 0xB374E8: step = Cam::Start; break;
            case 0xB37620: step = Cam::Wait; break;
            case 0xB3766C: step = Cam::Watch; break;
            case 0xB377D0: step = Cam::Cut; break;
            case 0xB377E4: step = Cam::CutWait; break;
            case 0xB3780C: step = Cam::FadeStart; break;
            case 0xB37838: step = Cam::FadeWait; break;
            default: step = Cam::Idle; break;
            }

            if (step == Cam::Start)
            {
                // Clear the actor pair and (re)start the timers: ticks = timeout (0xCBCB18) / tick rate -> 2BB8F0.
                r.s32(a0, 0xCC0000);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) + 0xFFFFCB28u);
                r.s32(a2, 8);
                PES6_CALL(0x1C48E8, 0xB374F4);
                PES6_CALL(0x2BC2B0, 0xB374FC);
                r.s32(v1, 0xCC0000);
                r.s32(v0, 0x590000);
                r.s32(v1, g.read<uint32_t>(kCelebrationTimeout));
                r.s32(v0, g.read<uint8_t>(kTickRate));
                {
                    // divu: LO = quotient, HI = remainder (divisor 0: LO = -1, HI = dividend)
                    const uint32_t dividend = r.u32(v1), divisor = r.u32(v0);
                    if (divisor)
                    {
                        c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                        c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
                    }
                    else
                    {
                        c->lo = ~uint64_t(0);
                        c->hi = uint64_t(int64_t(int32_t(dividend)));
                    }
                }
                r.u64(v0, c->lo);
                if (r.s(v0) >= 0)
                {
                    c->f[0] = std::bit_cast<float>(r.u32(v0));
                    c->f[12] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                }
                else
                {
                    // unsigned -> float for values >= 2^31: halve (keeping the low bit), convert, double
                    r.s32(v1, r.u32(v0) >> 1);
                    r.u64(v0, r(v0) & 1);
                    r.u64(v1, r(v1) | r(v0));
                    c->f[0] = std::bit_cast<float>(r.u32(v1));
                    c->f[12] = FPU_CVT_S_W(std::bit_cast<int32_t>(c->f[0]));
                    c->f[12] = ps2::add(c->f[12], c->f[12]);
                }
                PES6_CALL(0x2BB8F0, 0xB3754C);
                r.s32(a0, 3);
                PES6_CALL(0xBBB8C0, 0xB37554);
                r.s32(v1, 0xCC0000);
                g.write<uint8_t>(kCamPickRandom, uint8_t(r.u32(v0)));
                PES6_CALL(0xBF6270, 0xB37560);
                r.u64(a1, r(v0) & 0xFF);
                if (r(a1))
                {
                    r.u64(v1, r(a1) & 0xFF);
                    r.u64(at, r.s(v1) < 23);
                    if (r(at))
                    {
                        // slot = pick % 23 (255 -> slot 1); keep the pick when that slot has a motion record
                        r.s32(v0, 255);
                        if (r(v1) == r(v0))
                            r.s32(a0, 1);
                        else
                        {
                            r.s32(v0, 23);
                            divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
                            r.u64(a0, c->hi);
                        }
                        r.s32(v1, r.u32(a0) << 3);
                        r.s32(v0, 0x590000);
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.s32(v0, r.u32(v0) + 0xFFFFE5B0u);
                        r.s32(v1, r.u32(v1) << 6);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(v0, g.read<uint32_t>(r.u32(v0) + 4));
                        r.s32(v0, g.read<uint8_t>(r.u32(v0) + 44));
                        if (r(v0))
                        {
                            r.s32(v0, 0xCC0000);
                            g.write<uint8_t>(kCamActors, uint8_t(r.u32(a1)));
                        }
                    }
                }
                r.s32(v0, 0xCC0000);
                r.s32(a0, g.read<uint8_t>(kCamActors));
                r.s32(a1, 100);
                PES6_CALL(0x2BB870, 0xB375E0);
                r.s32(v0, 0xCC0000);
                r.s32(a0, g.read<uint8_t>(kCamActors + 1));
                r.s32(a1, 90);
                PES6_CALL(0x2BB870, 0xB375F0);
                r.s32(v1, 1);
                r.s32(v0, 0x590000);
                setState(r.u32(v1));
                r.s32(v0, 0xCC0000);
                r.s32(v0, g.read<uint32_t>(kCamPhase));
                if (r(v0) == r(v1))
                {
                    r.s32(v1, 2);
                    r.s32(v0, 0xCC0000);
                    g.write<uint8_t>(kCamMode, uint8_t(r.u32(v1)));
                }
                step = Cam::Wait;
            }

            if (step == Cam::Wait)
            {
                r.s32(v0, 0xCC0000);
                r.s32(v0, int8_t(g.read<uint8_t>(kCamMode)));
                bool skip = r(v0) != 0;
                if (!skip)
                {
                    r.s32(v0, 0xCC0000);
                    r.s32(v1, 1);
                    r.s32(v0, g.read<uint32_t>(kCamPhase));
                    skip = r(v0) != r(v1);
                }
                if (!skip)
                {
                    PES6_CALL(0xBA97D0, 0xB37644);
                    r.s32(v1, 3);
                    r.s32(v0, 0xCC0000);
                    g.write<uint32_t>(kCamPhase, r.u32(v1));
                }
                PES6_CALL(0xB37DF0, 0xB37658);
                r.s32(v1, 2);
                r.s32(v0, 0x590000);
                setState(r.u32(v1));
                step = Cam::Watch;
            }

            if (step == Cam::Watch)
            {
                r.s32(v0, 0xCC0000);
                r.s32(a0, int8_t(g.read<uint8_t>(kCamSub)));
                PES6_CALL(0xB2A420, 0xB37670);
                r.s32(a0, 1);
                PES6_CALL(0xC01090, 0xB37678);
                bool leave = r(v0) != 0; // -> the common tail
                if (!leave)
                {
                    r.s32(v0, 0xCC0000);
                    r.s32(v0, int8_t(g.read<uint8_t>(kCamWatching)));
                    leave = r(v0) != 0;
                }
                if (!leave)
                {
                    PES6_CALL(0x2A9F70, 0xB37698);
                    leave = r(v0) != 0;
                }
                if (!leave)
                {
                    PES6_CALL(0xB364C0, 0xB376A8);
                    r.s32(v1, 2);
                    leave = r(v0) != r(v1);
                }
                if (!leave)
                {
                    // Only in the match phases listed here does the camera start watching.
                    static const uint32_t phases[8] = {76, 68, 47, 27, 18, 17, 16, 15};
                    r.s32(v0, 0xCC0000);
                    r.s32(v1, 76);
                    r.s32(a0, g.read<uint8_t>(kGoalPhase));
                    bool listed = r(a0) == r(v1);
                    for (int i = 1; i < 8 && !listed; ++i)
                    {
                        r.s32(v0, phases[i]);
                        listed = r(a0) == r(v0);
                    }
                    leave = !listed;
                }
                if (!leave)
                {
                    PES6_CALL(0x2A8930, 0xB37734);
                    r.s32(v0, 0x44FA0000);
                    c->f[12] = std::bit_cast<float>(r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[12])))
                    {
                        // Too far (f0 < 2000): shrink the watch window with a 0.33 weight (2AA090), then go on
                        r.s32(v0, 0x3EA80000);
                        r.u64(v0, r(v0) | 0xF5C3);
                        c->f[13] = std::bit_cast<float>(r.u32(v0));
                        PES6_CALL(0x2AA090, 0xB37878);
                        r.s32(v1, 1);
                        PES6_BACK(0xB37880, 0xB37758);
                    }
                    else
                        r.s32(v1, 1);
                    r.s32(v0, 0xCC0000);
                    g.write<uint8_t>(kCamWatching, uint8_t(r.u32(v1)));
                }

                // Common tail: timeouts decide whether the sequence is ready to go on (s0 = 1) and to which state.
                PES6_CALL(0x2BC000, 0xB37760);
                r.s32(v1, 0xCC0000);
                r.s32(a1, g.read<uint32_t>(kCelebrationClock));
                r.s32(v1, 0x590000);
                r.s32(a0, g.read<uint8_t>(kTickRate));
                r.s32(v1, 0xCC0000);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, g.read<uint32_t>(kCelebrationTimeout));
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.u64(v1, r(a1) < r(v1));
                r.u64(s0, 0);
                if (r(v1))
                {
                    // Before the last two ticks-seconds: the replay may be done (BBB9F0), else 2BB6E0 decides.
                    PES6_CALL(0xBBB9F0, 0xB37888);
                    bool ready = false; // reaches 3789C: s0 == 1 -> clear the ready flag
                    if (r(v0))
                    {
                        r.s32(s0, 1);
                        ready = true;
                    }
                    else
                    {
                        PES6_CALL(0x2BB6E0, 0xB378B4);
                        if (!r(v0))
                        {
                            PES6_BACK(0xB378BC, 0xB3789C);
                        }
                        else
                        {
                            r.s32(v1, 0xCC0000);
                            r.s32(v1, int8_t(g.read<uint8_t>(kCamReady)));
                            if (r(v1))
                            {
                                r.s32(s0, 1);
                                PES6_BACK(0xB378D4, 0xB3789C);
                            }
                            else
                            {
                                r.s32(v1, 0xCC0000);
                                r.s32(v1, g.read<uint8_t>(kCamActors + 1));
                                if (r(v1))
                                    r.s32(s0, 1);
                                PES6_BACK(r(v1) ? 0xB378EC : 0xB378E4, 0xB3789C);
                            }
                        }
                        ready = true;
                    }
                    if (ready)
                    {
                        r.s32(v1, 1);
                        if (r(s0) != r(v1))
                        {
                            PES6_BACK(0xB378A0, 0xB37794);
                        }
                        else
                        {
                            r.s32(v1, 0xCC0000);
                            g.write<uint8_t>(kCamReady, 0);
                            PES6_BACK(0xB378AC, 0xB37794);
                        }
                    }
                }
                if (!r(s0)) return frame.restoreAndReturn(0xB378FC);
                r.s32(v1, 0xCC0000);
                r.s32(a0, 2);
                r.s32(v1, int8_t(g.read<uint8_t>(kCamMode)));
                if (r(v1) != r(a0))
                {
                    r.s32(a0, 1);
                    r.s32(v1, 0x590000);
                    setState(r.u32(a0));
                }
                else
                {
                    r.s32(a0, 7);
                    r.s32(v1, 0x590000);
                    setState(r.u32(a0));
                }
                return frame.restoreAndReturn(0xB378FC);
            }

            if (step == Cam::Cut)
            {
                PES6_CALL(0xB37C90, 0xB377D0);
                r.s32(v1, 4);
                r.s32(v0, 0x590000);
                setState(r.u32(v1));
                step = Cam::CutWait;
            }
            if (step == Cam::CutWait)
            {
                PES6_CALL(0x2BC000, 0xB377E4);
                PES6_CALL(0xBBB9F0, 0xB377EC);
                if (r(v0))
                {
                    r.s32(a0, 1);
                    r.s32(v1, 0x590000);
                    setState(r.u32(a0));
                }
                return frame.restoreAndReturn(0xB378FC);
            }

            if (step == Cam::FadeStart)
            {
                PES6_CALL(0xBF6270, 0xB3780C);
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v0, 0x3F4C0000);
                r.u64(v0, r(v0) | 0xCCCD);
                c->f[12] = std::bit_cast<float>(r.u32(v0));
                PES6_CALL(0xBBBD40, 0xB37824);
                r.s32(v1, 8);
                r.s32(v0, 0x590000);
                setState(r.u32(v1));
                step = Cam::FadeWait;
            }
            if (step == Cam::FadeWait)
            {
                PES6_CALL(0x2BC000, 0xB37838);
                PES6_CALL(0xBBB9F0, 0xB37840);
                if (r(v0))
                {
                    r.s32(v1, 0xCC0000);
                    r.s32(a0, 1);
                    g.write<uint8_t>(kCamMode, 0);
                    r.s32(v1, 0x590000);
                    setState(r.u32(a0));
                }
                return frame.restoreAndReturn(0xB378FC);
            }

            // states 5 and 6: nothing to do
            return frame.restoreAndReturn(0xB378FC);
        }

#undef PES6_CALL
#undef PES6_BACK
    }
}

namespace pes6::rewrite
{
    void addM7Rewrites()
    {
        auto m7 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "m7", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        m7("Pes6Match_CollideBallWithGoalNet", 0x9A8760, collideBallWithGoalNet, 1u << v0);
        m7("Pes6MatchFlow_TickStateMachine", 0xBF4AF0, tickMatchFlowState);
        m7("Pes6MatchFlow_TickGoalCelebration", 0xB3C450, tickGoalCelebration);
        m7("Pes6Player_RunSequenceActor", 0xBD3CF0, runSequenceActor);
        m7("Pes6Cam_UpdateGoalSequence", 0xB374A0, updateGoalSequence);
        m7("Pes6MatchFlow_AssignCelebrationActions", 0xB3CB50, assignCelebrationActions);
    }
}
