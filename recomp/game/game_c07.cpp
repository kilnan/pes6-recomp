// Match carrier-request queue (role inferred). The decision layer keeps ten 64-byte slots at 0xCB52A0; a slot's
// request record starts at +0x43C and is read by Pes6Ai_DispatchCarrierRequests (0xC05170). Hex offsets.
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
            v0 = 2, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, t8 = 24
        };

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The queue: slot i is the 64-byte block at kSlotTable + 0x40 i; its request record is at +0x43C in that block.
        constexpr uint32_t kSlotTable = 0xCB52A0u;
        constexpr uint32_t kRecordOffset = 0x43Cu;
        constexpr uint32_t kSlotCount = 10;
        constexpr uint32_t kSlotBytes = 0x40u;
        constexpr uint32_t kTableEnd = kSlotTable + kSlotCount * kSlotBytes; // 0xCB5520
        constexpr uint32_t kRequestKind = 3;          // the kind word of the requests queued here
        constexpr uint32_t kOctantBytes = 0xCB5374u;  // 8-byte table (also read by Pes6Math_OctantByteFromBearing)
        constexpr uint32_t kTicksPerSecond = 0x591BE4u;
        constexpr uint32_t kGlobalsHi = 0xCB0000u;    // the upper half of the globals' addresses

        // A taken backward branch of the original: 32 cycles and a checkpoint. True = the scheduler stopped here, and
        // the original resumes at the loop head with the state the caller has just written.
        bool loopBack(Guest &g, uint32_t site, uint32_t head)
        {
            auto *c = g.ctx();
            c->branch_pc = site;
            c->in_delay_slot = false;
            return g.backEdge(head);
        }

        // jr ra at 0xC04F6C.
        Result returnToCaller(Guest &g)
        {
            auto *c = g.ctx();
            c->branch_pc = 0xC04F6Cu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0xC04E00. Pes6Ai_QueueCarrierRequest (role inferred from the record layout and from 0xC05170, which answers
        // these records). a0 = the player's record: byte +0 is the player id, floats +0xE0 and +0xE8 are a target point
        // (stored as 16-bit integers), halfword +0x120 is copied too. a1 = the request's subject, kept as a word at +0x24.
        //   1. When a queued request of this player has the same subject, nothing is queued: v0 = 0.
        //   2. Otherwise the first free slot (kind word 0) takes the request: v0 = 1. With no free slot, v0 = 0.
        Result queueCarrierRequest(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            // a word of the record, as the sign-extended 64-bit value the comparisons of the original see
            const auto asWord = [](uint32_t w) { return uint64_t(int64_t(int32_t(w))); };

            const uint32_t player = g.read<uint8_t>(r.u32(a0));
            r.ze32(a2, player);
            const uint64_t subject = r(a1);
            r.s32(v1, kRequestKind);
            r.u64(t0, 0);
            r.s32(a3, kSlotTable);

            // 1. Is the same request already queued? The slot index is t0, the slot's address a3.
            uint32_t slot = 0;
            uint32_t entry = kSlotTable;
            bool queued = false;
            for (;;)
            {
                const uint32_t rec = entry + kRecordOffset;
                if (g.read<uint8_t>(rec + 8) == player && asWord(g.read<uint32_t>(rec)) == kRequestKind &&
                    asWord(g.read<uint32_t>(rec + 0x24)) == subject)
                {
                    queued = true;
                    break;
                }
                // Not this slot: step to the next one (the loop's delay slot), and loop while slots remain.
                ++slot;
                entry += kSlotBytes;
                r.u64(t0, slot);
                r.s32(a3, entry);
                r.u64(v0, slot < kSlotCount);
                if (slot == kSlotCount)
                    break;
                if (loopBack(g, 0xC04E48, 0xC04E14))
                    return Result::Resumed;
            }
            if (queued)
            {
                r.u64(v0, 0);
                return returnToCaller(g);
            }

            // 2. Nothing queued for it: the first free slot takes the record. a2 counts the live slots passed.
            r.u64(a2, 0);
            uint32_t live = 0;
            uint32_t freeEntry = kSlotTable; // v1 while scanning
            r.s32(v1, kSlotTable);
            for (;;)
            {
                if (g.read<uint32_t>(freeEntry + kRecordOffset) == 0)
                    break; // the free slot
                // A live slot: count it, step to the next one (the loop's delay slot).
                ++live;
                freeEntry += kSlotBytes;
                r.u64(a2, live);
                r.s32(v1, freeEntry);
                r.u64(v0, live < kSlotCount);
                if (live == kSlotCount)
                {
                    // No free slot: v1 and v0 end at 0.
                    r.u64(v1, 0);
                    r.u64(v0, 0);
                    return returnToCaller(g);
                }
                if (loopBack(g, 0xC04E90, 0xC04E68))
                    return Result::Resumed;
            }

            // The record: kind, target point, player, a sequence byte, a countdown of five seconds, the subject, and
            // eight bytes of the global table at 0xCB5374. Written in the original's order.
            const uint32_t rec = freeEntry + kRecordOffset;
            r.s32(v0, freeEntry);
            r.s32(v1, rec);
            const uint32_t ticks = g.read<uint8_t>(kTicksPerSecond);
            r.ze32(t8, ticks);
            g.write<uint32_t>(rec + 12, ticks * 5); // countdown: five seconds of ticks
            const uint8_t sequence = g.read<uint8_t>(rec + 9);
            g.write<uint8_t>(rec + 9, uint8_t(sequence + 1));
            const uint16_t lane = g.read<uint16_t>(r.u32(a0) + 0x120);
            g.write<uint16_t>(rec + 0x30, lane);
            const uint8_t playerRead = g.read<uint8_t>(r.u32(a0));
            g.write<uint8_t>(rec + 8, playerRead);
            g.write<uint32_t>(rec, kRequestKind);
            const int32_t targetX = ps2::truncToInt(g.read<float>(r.u32(a0) + 0xE0));
            g.write<uint16_t>(rec + 4, uint16_t(targetX));
            const int32_t targetY = ps2::truncToInt(g.read<float>(r.u32(a0) + 0xE8));
            g.write<uint16_t>(rec + 6, uint16_t(targetY));
            g.write<uint32_t>(rec + 0x24, uint32_t(subject));
            for (uint32_t k = 0; k < 8; ++k)
                g.write<uint8_t>(rec + 0x28 + k, g.read<uint8_t>(kOctantBytes + k));

            // What the original leaves in the scratch registers: the table's upper address half in the loop registers,
            // the last table byte in a0, the converted values in t6 and f0.
            r.s32(v0, 1);
            r.s32(v1, rec);
            r.s32(a2, kGlobalsHi);
            r.s32(a3, kGlobalsHi);
            r.s32(t0, kGlobalsHi);
            r.s32(t1, kGlobalsHi);
            r.s32(t2, kGlobalsHi);
            r.s32(t3, kGlobalsHi);
            r.s32(t4, kGlobalsHi);
            r.s32(t5, kGlobalsHi);
            r.s32(t6, uint32_t(targetX));
            r.ze32(t7, playerRead);
            r.ze32(a0, g.read<uint8_t>(kOctantBytes + 7));
            c->f[0] = std::bit_cast<float>(targetY);
            return returnToCaller(g);
        }
    }

    void addC07Rewrites()
    {
        Rewrite r{.name = "Pes6Ai_QueueCarrierRequest", .group = "cr07", .addr = 0xC04E00, .run = queueCarrierRequest,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
