// Phase 4, the scene dispatcher and the frame's tasks (docs/REWRITE.md §18).
//   0x17A3C0  Pes6Scene_Dispatch: the scene id at 0x510FD0 -> its handler (one call per frame), then the frame counters
//   0x120E80  Pes6Task_RunFrame: the camera's frame update, the task list 0x3FAE50 (each node: +4 next, +8 function,
//             +0xD bit 0 = skipped while drawing), then the end of the frame (0x153CD0, 0x121500, 0x101190, ...)
// Both are rewritten resumable, every call through the table (the scene handlers and the tasks through the function
// table, the tasks with the runtime's indirect-call dispatch, as JALR). Their callees do I/O (file loading, DMA kicks,
// 0x101190 waits on the VIF1 channel), so the differential check cannot run them twice (REWRITE.md §3, point 7): the
// check stops both legs at the first such call (Rewrite::stopAt, §21), the rest is covered by the state hash (§18).
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };
        enum : int
        {
            v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, gp = 28, spr = 29, ra = 31
        };

        // a JAL whose delay slot is a nop: the recompiled code leaves branch_pc alone
#define PES6_SCALL(target, site)                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
        // a JAL with a real delay slot: branch_pc = the call
#define PES6_SCALL_D(target, site)                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)

        // JALR at `site` to the function in v0, as the recompiled code dispatches it (an indirect call)
        bool callIndirect(Guest &g, uint32_t target, uint32_t site)
        {
            g.flush();
            R5900Context *c = g.ctx();
            SET_GPR_U32(c, 31, site + 8u);
            c->pc = target;
            return g.rt()->dispatchGuestBranch(g.rdram(), c, target, site, site + 8u, PS2Runtime::GuestBranchKind::IndirectCall, "JALR");
        }

        // =============================================================================================================
        // 0x17A3C0: the scene handlers by id (GAME_INTERNALS.md §1). Scene 0 (boot) and 1 move to the next scene when
        // their handler says so (id 1 / 2, the scene's frame counter 0x510FD4 and its 16 bytes at 0x510FD8 cleared).
        // After the handler: the scene's frame counter (0x510FD4), and the two counters 0x510FDC, 0x510FE4, + 1.
        constexpr uint32_t kSceneId = 0x00510FD0u, kSceneFrames = 0x00510FD4u, kSceneData = 0x00510FD8u;
        constexpr uint32_t kSceneCounterA = 0x00510FDCu, kSceneCounterB = 0x00510FE4u;
        struct SceneCase
        {
            uint32_t id, callSite, handler;
        };
        // in the order of the original's chain of beq (v1 is left with the last id compared)
        constexpr SceneCase kScenes[] = {
            {15, 0x0017A620u, 0x00308410u}, {101, 0x0017A610u, 0x0017AFE0u}, {100, 0x0017A600u, 0x0017AC60u},
            {14, 0x0017A5F0u, 0x00262BD0u}, {7, 0x0017A5E0u, 0x00210E70u},   {6, 0x0017A5D0u, 0x002D4D00u},
            {12, 0x0017A5C0u, 0x003618F0u}, {13, 0x0017A5B0u, 0x0023A910u},  {9, 0x0017A5A0u, 0x00237E90u},
            {5, 0x0017A590u, 0x002F79A0u},  {8, 0x0017A580u, 0x001F8860u},   {11, 0x0017A570u, 0x002684E0u},
            {10, 0x0017A560u, 0x0020B4D0u}, {4, 0x0017A550u, 0x002404C0u},   {3, 0x0017A540u, 0x0017A780u},
            {2, 0x0017A530u, 0x0017AA60u},  {1, 0x0017A4ECu, 0x002CBE20u},
        };
        Result sceneDispatch(Guest &g)
        {
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            R.s32(spr, sp);
            R.s32(v1, 0x00510000u);
            g.write64(sp + 0, g.reg64(ra));
            R.s32(a0, g.read<uint32_t>(kSceneId));
            // the next scene: id, its frame counter and its 16 bytes cleared (memset 0x1C48E8)
            auto nextScene = [&](uint32_t id, uint32_t site) {
                R.s32(v1, id);
                R.s32(v0, 0x00510000u);
                g.write<uint32_t>(kSceneId, id);
                R.s32(a0, 0x00510000u);
                R.s32(v0, 0x00510000u);
                R.s32(a0, kSceneData);
                g.write<uint32_t>(kSceneFrames, 0);
                R.u64(a1, 0);
                R.s32(a2, 16);
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(0x001C48E8u, site);
            };
            const SceneCase *hit = nullptr;
            for (const SceneCase &k : kScenes)
            {
                R.s32(v1, k.id);
                if (R(a0) == R(v1))
                {
                    hit = &k;
                    break;
                }
            }
            if (hit && hit->id == 1u)
            {
                PES6_SCALL(hit->handler, hit->callSite); // 0x2CBE20: 1 when done
                R.s32(v1, 1);
                if (R(v0) == R(v1) && !nextScene(2, 0x0017A51Cu))
                    return Result::Resumed;
            }
            else if (hit)
                PES6_SCALL(hit->handler, hit->callSite);
            else if (R(a0) == 0u)
            {
                PES6_SCALL(0x001B4850u, 0x0017A4ACu); // boot: not 0 when done
                if (R(v0) != 0u && !nextScene(1, 0x0017A4DCu))
                    return Result::Resumed;
            }
            // the counters
            R.s32(v1, 0x00510000u);
            R.s32(a0, 0x00510000u);
            R.s32(t0, g.read<uint32_t>(kSceneFrames));
            R.s32(a2, 0x00510000u);
            R.s32(a0, g.read<uint32_t>(kSceneCounterB));
            R.s32(a1, 0x00510000u);
            R.s32(v1, 0x00510000u);
            R.s32(t0, R.u32(t0) + 1u);
            R.s32(a3, g.read<uint32_t>(kSceneCounterA));
            R.s32(a0, R.u32(a0) + 1u);
            g.write<uint32_t>(kSceneFrames, R.u32(t0));
            R.s32(v1, 0x00510000u);
            R.s32(a2, R.u32(a3) + 1u);
            g.write<uint32_t>(kSceneCounterA, R.u32(a2));
            g.write<uint32_t>(kSceneCounterB, R.u32(a0));
            R.u64(ra, g.read<uint64_t>(sp + 0));
            R.s32(spr, sp + 16u);
            c->branch_pc = 0x0017A668u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x120E80: one frame of the game's tasks (GAME_INTERNALS.md §2). gp-23532 = "this frame draws".
        //   - 0x1A4150 (the camera's frame update, rewritten in game_camera.cpp: called through the table);
        //   - drawing frame: every task of the list 0x3FAE50 without bit 0 of +0xD; else 0x144B50, every task, 0x144A90;
        //   - 0x153CD0, 0x121500, 0x101190(0, 0) (waits on the VIF1 channel), 0x147020 when not drawing, 0x260CB0 when
        //     gp-22372, 0x1523A0; then the draw flag cleared.
        constexpr uint32_t kTaskList = 0x003FAE50u;
        Result taskRunFrame(Guest &g)
        {
            const uint32_t sp = g.sp() - 32u;
            if (!Guest::isPlainRam(sp, 32u))
                return Result::Declined;
            R5900Context *c = g.ctx();
            Regs R{c};
            const uint32_t drawFlag = R.u32(gp) - 23532u, flagB = R.u32(gp) - 22372u;
            R.s32(spr, sp);
            R.s32(v0, 0x00400000u);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            R.s32(s0, g.read<uint32_t>(kTaskList + 4u)); // the first task
            PES6_SCALL_D(0x001A4150u, 0x00120E90u);
            R.s32(v0, g.read<uint32_t>(drawFlag));
            if (R(v0) != 0u)
            {
                R.u64(v0, g.read<uint8_t>(R.u32(s0) + 13u));
                for (;;)
                {
                    R.u64(v0, R(v0) & 1u);
                    if (R(v0) == 0u)
                    {
                        R.s32(v0, g.read<uint32_t>(R.u32(s0) + 8u));
                        if (!callIndirect(g, R.u32(v0), 0x00120EB8u))
                            return Result::Resumed;
                    }
                    R.s32(s0, g.read<uint32_t>(R.u32(s0) + 4u));
                    R.s32(v0, 0x00400000u);
                    R.s32(v0, kTaskList);
                    if (R(s0) == R(v0))
                        break;
                    R.u64(v0, g.read<uint8_t>(R.u32(s0) + 13u)); // (bnel's delay slot)
                    c->branch_pc = 0x00120ECCu;
                    c->in_delay_slot = false;
                    if (g.backEdge(0x00120EA8u))
                        return Result::Resumed;
                }
            }
            else
            {
                PES6_SCALL(0x00144B50u, 0x00120EDCu);
                for (;;)
                {
                    R.s32(v0, g.read<uint32_t>(R.u32(s0) + 8u));
                    if (!callIndirect(g, R.u32(v0), 0x00120EE8u))
                        return Result::Resumed;
                    R.s32(s0, g.read<uint32_t>(R.u32(s0) + 4u));
                    R.s32(v0, 0x00400000u);
                    R.s32(v0, kTaskList);
                    if (R(s0) == R(v0))
                        break;
                    if (g.backEdge(0x00120EE4u))
                        return Result::Resumed;
                }
                PES6_SCALL(0x00144A90u, 0x00120F04u);
            }
            PES6_SCALL(0x00153CD0u, 0x00120F0Cu);
            PES6_SCALL(0x00121500u, 0x00120F14u);
            R.u64(a0, 0);
            R.u64(a1, 0);
            PES6_SCALL_D(0x00101190u, 0x00120F20u);
            R.s32(v0, g.read<uint32_t>(drawFlag));
            if (R(v0) != 0u)
            {
                R.s32(v0, g.read<uint32_t>(flagB)); // (bnezl's delay slot)
                c->branch_pc = 0x00120F2Cu;
                c->in_delay_slot = false;
            }
            else
            {
                PES6_SCALL(0x00147020u, 0x00120F34u);
                R.s32(v0, g.read<uint32_t>(flagB));
            }
            if (R(v0) != 0u)
                PES6_SCALL(0x00260CB0u, 0x00120F48u);
            PES6_SCALL(0x001523A0u, 0x00120F50u);
            g.write<uint32_t>(drawFlag, 0);
            R.u64(ra, g.read<uint64_t>(sp + 16));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
            R.s32(spr, sp + 32u);
            c->branch_pc = 0x00120F64u; // (its jr ra)
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_SCALL
#undef PES6_SCALL_D
        // the functions of the task list (the stop targets of 0x120E80's check)
        void taskFunctions(const uint8_t *rdram, std::vector<uint32_t> &out)
        {
            uint32_t n = game::guestRead<uint32_t>(rdram, kTaskList + 4u);
            for (int i = 0; i < 256 && n != kTaskList && Guest::isPlainRam(n, 16u); ++i)
            {
                out.push_back(game::guestRead<uint32_t>(rdram, n + 8u));
                n = game::guestRead<uint32_t>(rdram, n + 4u);
            }
        }
    }

    void addSceneRewrites()
    {
        // (bounds: only the gate of a differential check, which these two cannot have; whole RAM if one is ever run)
        Rewrite dispatch{"Pes6Scene_Dispatch", "scene", 0x0017A3C0u, &sceneDispatch, false, 16, 8, 1024, 0, {}};
        dispatch.wholeRam = true;
        // the differential check stops both legs at the handler's call (docs/REWRITE.md §21): the selection is compared
        dispatch.stopAt.push_back(0x001B4850u);
        for (const SceneCase &k : kScenes)
            dispatch.stopAt.push_back(k.handler);
        dispatch.maxCycles = 256;
        add(dispatch);
        Rewrite frame{"Pes6Task_RunFrame", "scene", 0x00120E80u, &taskRunFrame, false, 16, 8, 1024, 0, {}};
        frame.wholeRam = true;
        // ... and at the first task (or 0x144B50 when the frame does not draw): the camera's frame update is compared
        frame.stopAt.push_back(0x00144B50u);
        frame.stopTargets = &taskFunctions;
        frame.maxCycles = 6500;
        add(frame);
    }
}
