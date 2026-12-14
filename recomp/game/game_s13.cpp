// Match overlay, group s13: the one-shot latches of the sound and replay controls, the restart-taker check, the
// squad record test of a player, the pause/replay sound callback, and the capped speed store.
// Hex offsets. Every helper call goes through the guest table (Guest::call), and every backward branch is a checkpoint
// (Guest::backEdge), so the emulated clock and the dispatch history are the original's.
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

        // Register access with the same width rules as the recompiled code: 32-bit results are sign-extended into the
        // low 64 bits, byte loads zero-extended, and every write touches only the low 64 bits of the 128-bit register.
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The frame of a function that calls others: ra at sp + raOffset, nothing else saved (saved = 0).
        // A scheduler stop leaves the frame live; restoreAndReturn is the only way out after a call.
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

            // ld ra, then pop the frame; jrPc is the address of the original's jr ra (the branch pc)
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

        // A jal at callSite into the guest function at target (its delay slot has already been executed by the
        // caller of this helper). false = the callee or the scheduler stopped: the caller returns Resumed.
        bool callGuest(Guest &g, uint32_t target, uint32_t callSite)
        {
            g.ctx()->branch_pc = callSite;
            g.ctx()->in_delay_slot = false;
            return g.call(target, callSite);
        }

        // A backward branch taken from site to head: charged, and a checkpoint. true = the scheduler stops here; the
        // original then resumes at head with the state it has at that branch (nothing after the branch done yet).
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            g.ctx()->branch_pc = site;
            g.ctx()->in_delay_slot = false;
            return g.backEdge(head);
        }

        // ---- match data and guest functions used here -------------------------------------------------------------
        constexpr uint32_t kSoundModeByte = 0x591DB5;   // signed: 1 = the match is paused
        constexpr uint32_t kSoundGateByte = 0x591DB7;   // nonzero: the replay controller holds the sound
        constexpr uint32_t kSquadRecords = 0x592980;    // Pes6MatchSquads, [team][slot], 0x348 bytes a slot, 0x6900 a team
        constexpr uint32_t kSquadTeamStride = 0x6900, kSquadSlotStride = 0x348;
        constexpr uint32_t kSquadRecordFlags = 0x68;    // the record part the test reads
        constexpr uint32_t kLatchBase = 0xCC0000;       // lui 0xCC: the base of the two latch bytes
        constexpr uint32_t kLatchA = 0xCBBE70, kLatchB = 0xCBBE9C;
        constexpr uint32_t kMinS32 = 0xA13E50;          // Pes6_MinS32
        constexpr uint32_t kMatchFlowGetState = 0x9E1C90;
        constexpr uint32_t kRestartCheck = 0xBF6280;    // reports 15 when the restart taker is set
        constexpr uint32_t kRestartConfirm = 0xC224F0;  // nonzero when the restart may go on
        constexpr uint32_t kSequenceRequest = 0x255F70; // asks the sound system for a command sequence
        constexpr uint32_t kSeqPauseEnter = 0xC952A0, kSeqPauseLeave = 0xC95250;
        constexpr uint32_t kReplayStateA = 0x9B45F0, kReplayStateB = 0x9B4650;
        constexpr uint32_t kSquadRecordTest = 0x292F30; // tests one flag of a squad record, returns nonzero when set

        // Clears the request bit (bit 0) of a latch byte and returns it, as the callers read it: the byte keeps its
        // other bits. The register effects are the recompiled ones: a2 = the byte, a0 = byte with bit 0 cleared, a1 = 0,
        // v1 = the latch base, v0 = the old bit 0.
        Result takeLatchRequest(Guest &g, uint32_t latchAddr, uint32_t jrPc)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint64_t latch = g.read<uint8_t>(latchAddr);
            r.u64(a2, latch);
            r.s32(v1, kLatchBase);
            r.u64(a1, 0);
            r.u64(a0, (latch & ~uint64_t(1)) | r(a1));
            g.write<uint8_t>(latchAddr, uint8_t(r(a0)));
            r.u64(v0, latch & 1);
            // leaf, no stack: the return
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xB26B90: latch A (a one-shot request in bit 0 of the byte at 0xCBBE70): read, cleared, returned.
        Result consumeLatchA(Guest &g)
        {
            return takeLatchRequest(g, kLatchA, 0xB26BB0);
        }

        // 0xB25980: latch B (the byte at 0xCBBE9C), the same shape.
        Result consumeLatchB(Guest &g)
        {
            return takeLatchRequest(g, kLatchB, 0xB259A0);
        }

        // 0xAFB600: stores the smaller of two limits (Pes6_MinS32 of the second and third arguments) into the player
        // record field +0x20, after the first argument (the record) is kept in s0.
        Result storeMinLimit(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 0x20, 0x10, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            // the record pointer survives the call in s0; the call gets (a1, a2) as (a0, a1)
            r.u64(s0, r(a0));
            r.u64(a0, r(a1));
            r.u64(a1, r(a2));
            if (!callGuest(g, kMinS32, 0xAFB614))
                return Result::Resumed;
            // sw v0, 0x20(s0): the smaller limit goes into the record
            const uint32_t record = r.u32(s0);
            g.write<uint32_t>(record + 0x20, r.u32(v0));
            return frame.restoreAndReturn(0xAFB628);
        }

        // 0xBD9A40: is the restart (match flow state 12) ready to be taken? 1 when the restart check reports 15 and the
        // confirmation is nonzero; 0 otherwise. The two loops back are the checkpoints of the original's branches.
        Result restartReady(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            // MatchFlow_GetState(1): the state of the match flow at level 1
            r.s32(a0, 1);
            if (!callGuest(g, kMatchFlowGetState, 0xBD9A48))
                return Result::Resumed;
            const uint64_t flowState = r(v0) & 0xFF;
            r.u64(v1, flowState);
            r.s32(v0, 12);
            if (r(v1) != r(v0))
            {
                // not the restart state
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9A94);
            }
            // the restart state: the taker's check must report 15
            if (!callGuest(g, kRestartCheck, 0xBD9A68))
                return Result::Resumed;
            r.s32(v1, 15);
            if (r(v0) != r(v1))
            {
                // taken back to the not-ready exit: the checkpoint sees the check's result still in v0
                if (loopBack(g, 0xBD9A74, 0xBD9A60))
                    return Result::Resumed;
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9A94);
            }
            // the confirmation
            if (!callGuest(g, kRestartConfirm, 0xBD9A7C))
                return Result::Resumed;
            if (r(v0) == 0)
            {
                if (loopBack(g, 0xBD9A84, 0xBD9A60))
                    return Result::Resumed;
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xBD9A94);
            }
            r.s32(v0, 1);
            return frame.restoreAndReturn(0xBD9A94);
        }

        // 0x99D850: does the squad record of a match player carry the flag? The player record gives
        // the team (+0x12) and the slot (+0x11); the squad record is kSquadRecords + team * 0x6900 + slot * 0x348 and the
        // flag test is kSquadRecordTest(record + 0x68). Returns 1 when the flag is set.
        Result squadRecordFlag(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            const uint32_t player = r.u32(a0);
            const uint32_t team = g.read<uint8_t>(player + 0x12);
            const uint32_t slot = g.read<uint8_t>(player + 0x11);
            r.u64(a3, team);
            r.s32(a2, kSquadRecords);
            const uint32_t teamBase = kSquadRecords + team * kSquadTeamStride;
            r.s32(v1, teamBase);
            const uint32_t record = teamBase + slot * kSquadSlotStride;
            r.s32(v0, record);
            r.s32(a0, record + kSquadRecordFlags);
            if (!callGuest(g, kSquadRecordTest, 0x99D898))
                return Result::Resumed;
            r.u64(v0, r(v0) != 0 ? 1 : 0);
            return frame.restoreAndReturn(0x99D8B4);
        }

        // 0xC951C0 Pes6Sound_HandlePauseReplayCallback: picks the sound sequence for the pause and replay state. Mode 1
        // (paused) with the gate clear requests the pause sequence and returns 1. Otherwise the replay state A decides:
        // zero returns 0; else replay state B, and when its low byte is 4 the leave sequence is requested and 1 returned.
        Result handlePauseReplaySound(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16, 0, 0, 0};
            if (!frame.enter())
                return Result::Declined;
            // the mode byte, sign-extended, is left in v1
            r.s32(v1, uint32_t(int32_t(g.read<int8_t>(kSoundModeByte))));
            r.s32(v0, 1);
            if (r(v1) == r(v0))
            {
                // paused: the gate byte decides
                r.u64(v0, g.read<uint8_t>(kSoundGateByte));
                if (r(v0) == 0)
                {
                    r.s32(a0, kSeqPauseEnter);
                    if (!callGuest(g, kSequenceRequest, 0xC951F0))
                        return Result::Resumed;
                    r.s32(v0, 1);
                    return frame.restoreAndReturn(0xC95244);
                }
            }
            // the replay state A (v0 = the gate byte when it came from the paused branch, else 1)
            if (!callGuest(g, kReplayStateA, 0xC95200))
                return Result::Resumed;
            if (r(v0) == 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xC95244);
            }
            // the replay state B: its low byte decides
            if (!callGuest(g, kReplayStateB, 0xC95210))
                return Result::Resumed;
            r.u64(v1, r(v0) & 0xFF);
            r.s32(v0, 4);
            if (r(v1) == r(v0))
            {
                r.s32(a0, kSeqPauseLeave);
                if (!callGuest(g, kSequenceRequest, 0xC9522C))
                    return Result::Resumed;
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xC95244);
            }
            r.u64(v0, 0);
            return frame.restoreAndReturn(0xC95244);
        }
    }

    void addS13Rewrites()
    {
        // leaf functions with no call and no backward branch: atomic, their whole cost is the 8 cycles of the call
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s13", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = 8, .maxCheckpoints = 0,
                      .stackBytes = 0, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // functions with calls: resumable at every call and backward branch
        auto resumable = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s13", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        leaf("Pes6Match_ConsumeLatchA", 0xB26B90, consumeLatchA, 1u << v0);
        leaf("Pes6Match_ConsumeLatchB", 0xB25980, consumeLatchB, 1u << v0);
        resumable("Pes6Player_StoreMinLimit", 0xAFB600, storeMinLimit);
        resumable("Pes6MatchFlow_IsRestartReady", 0xBD9A40, restartReady, 1u << v0);
        resumable("Pes6Squad_PlayerRecordFlag", 0x99D850, squadRecordFlag, 1u << v0);
        resumable("Pes6Sound_HandlePauseReplayCallback", 0xC951C0, handlePauseReplaySound, 1u << v0);
    }
}
