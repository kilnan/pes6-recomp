// Match overlay, group s12: goal-lane blockers and the small AI helpers around them.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7, gp = 28, spr, s8, ra = 31
        };

        // Player table (MatchPlayer, 23 records of 0x240 bytes): actor id at +0, role at +0x10.
        constexpr uint32_t kPlayers = 0x58E5B0, kPlayerStride = 0x240, kRoleOffset = 0x10;
        // Goal-lane blockers: two bytes per side at 0x591E53 + 2*side (the chasers sit just before them).
        constexpr uint32_t kBlockers = 0x591E53;
        // Candidate list: 11 bytes per side, scanned 22 entries at a time, read through +0x41C.
        constexpr uint32_t kCandidates = 0xCB52A0, kCandidateOffset = 0x41C, kScanLength = 22;
        // Match mode byte: 5 = network match, which runs the extra helper below.
        constexpr uint32_t kMatchMode = 0x591C09, kNetworkHelper = 0x9855F0;
        // Resume points of the original (its call return address and its loop heads).
        constexpr uint32_t kLoopHead = 0x987B58, kCallSite = 0x987BD4, kAfterCall = 0x987BDC, kEpilogueBranch = 0x987BCC;
        constexpr uint32_t kReturnJr = 0x987BE4;

        // 987A90, Pes6Ai_ResetGoalLaneBlockers(side = a0 & 0xFF, arg = a1).
        // Both blocker IDs of the side start as the ID of a fallback player. With arg == 0 the function then scans the
        // side's candidate list and takes the first two candidates whose player has a role; with arg != 0 it takes the
        // first two candidates without that check. Only the blockers and the scratch registers are written; the function
        // never touches the stack beyond its own return address.
        Result resetGoalLaneBlockers(Guest &g)
        {
            auto *c = g.ctx();

            // Frame: the return address is saved 16 bytes below the caller's sp, which is then lowered by 16.
            const uint32_t frame = g.sp() - 16;
            if (!Guest::isPlainRam(frame, 16))
                return Result::Declined;
            SET_GPR_S32(c, spr, int32_t(frame));
            g.write64(frame, g.reg64(ra));

            const uint32_t side = uint32_t(g.reg64(a0) & 0xFF);
            const uint32_t arg = g.reg(a1);
            const bool argNonzero = g.reg64(a1) != 0; // bnez on the full register

            // HI/LO are set by the divisions below, and only by them.
            uint64_t hiVal = c->hi, loVal = c->lo;

            // Fallback slot: 2 - arg + 11*side, except that the sum 255 means slot 1 (no divide). Otherwise the slot is
            // 2 - arg plus the remainder of 11*side divided by 23.
            const uint32_t sideWeight = 11 * side;
            const uint32_t sum = (2u - arg) + sideWeight;
            uint32_t slot = 1;
            if (sum != 255)
            {
                loVal = sideWeight / 23;
                hiVal = sideWeight % 23;
                slot = (2u - arg) + uint32_t(hiVal);
            }

            // Both blockers start as the ID of that fallback player.
            const uint32_t fallbackPlayer = kPlayers + slot * kPlayerStride;
            const uint8_t fallbackId = g.read<uint8_t>(fallbackPlayer);
            const uint32_t pair = kBlockers + 2 * side;
            g.write<uint8_t>(pair, fallbackId);
            g.write<uint8_t>(pair + 1, fallbackId);

            // Scan state, named after the registers the original keeps them in.
            uint32_t found = 0;                             // t0: blockers chosen so far
            uint32_t cursor = 0x591E00 + 2 * side;          // a2: store cursor, 83 bytes below the blocker
            uint32_t index = 0;                             // a3: candidate index
            uint32_t candidate = kCandidates + sideWeight;  // t6: entry of the candidate list
            uint32_t t1Val = 0;                             // t1: last temporary
            uint32_t t3Val = pair + 1;                      // t3: the second blocker's address (then a player slot)
            uint64_t atVal = g.reg64(at);                   // at: 1 while fewer than two blockers are chosen
            uint32_t playersBase = kPlayers;                // v1: the player table base during the scan

            // Writes every register the scan has changed into the guest context, as the original leaves it. Called
            // before anything that can stop the function or run guest code.
            const auto leave = [&] {
                SET_GPR_S32(c, t0, int32_t(found));
                SET_GPR_S32(c, t1, int32_t(t1Val));
                SET_GPR_S32(c, t2, 1);
                SET_GPR_S32(c, t3, int32_t(t3Val));
                SET_GPR_S32(c, t4, 23);
                SET_GPR_S32(c, t5, 255);
                SET_GPR_S32(c, t6, int32_t(candidate));
                SET_GPR_U64(c, t7, side);
                SET_GPR_S32(c, a2, int32_t(cursor));
                SET_GPR_S32(c, a3, int32_t(index));
                SET_GPR_U64(c, at, atVal);
                SET_GPR_S32(c, v1, int32_t(playersBase));
                c->hi = hiVal;
                c->lo = loVal;
            };

            // Scan the candidates. Each one with a role (or any one when arg != 0) becomes the next blocker.
            for (;;)
            {
                // The candidate's player slot: 255 means slot 1, otherwise the candidate modulo 23.
                uint8_t candidateId = g.read<uint8_t>(candidate + kCandidateOffset);
                t1Val = candidateId;
                bool skip = false;
                if (!argNonzero)
                {
                    if (candidateId == 255)
                    {
                        t3Val = 1;
                    }
                    else
                    {
                        loVal = candidateId / 23;
                        hiVal = candidateId % 23;
                        t3Val = uint32_t(hiVal);
                    }
                    // Only players with a role can block.
                    t1Val = g.read<uint8_t>(kPlayers + t3Val * kPlayerStride + kRoleOffset);
                    skip = (t1Val == 0);
                }

                if (!skip)
                {
                    // Take this candidate as the next blocker (the cursor advances whether or not it stops the scan).
                    t1Val = g.read<uint8_t>(candidate + kCandidateOffset);
                    found += 1;
                    atVal = found < 2 ? 1 : 0;
                    g.write<uint8_t>(cursor + 0x53, uint8_t(t1Val));
                    cursor += 1;
                    if (atVal == 0)
                        break; // two blockers chosen
                }

                // Next candidate. The original leaves 1 in t1 while the scan goes on, 0 when it has run out.
                index += 1;
                t1Val = index < kScanLength ? 1 : 0;
                candidate += 1;
                if (t1Val == 0)
                    break;

                // Backward branch to the loop head: a checkpoint of the original.
                leave();
                c->branch_pc = 0x987BB0;
                c->in_delay_slot = false;
                if (g.backEdge(kLoopHead))
                    return Result::Resumed;
            }

            // Exit: a1 = 5, and v1 = the match mode byte. In a network match (mode 5) the helper runs.
            SET_GPR_S32(c, a1, 5);
            const uint32_t mode = g.read<uint8_t>(kMatchMode);
            playersBase = mode;
            leave();
            if (mode == 5)
            {
                c->branch_pc = kCallSite;
                c->in_delay_slot = false;
                if (!g.call(kNetworkHelper, kCallSite))
                    return Result::Resumed;
                // The helper has returned to kAfterCall: the original's backward branch to the restore block.
                c->branch_pc = kAfterCall;
                c->in_delay_slot = false;
                if (g.backEdge(kEpilogueBranch))
                    return Result::Resumed;
            }

            // Restore ra from the frame (delay slot of the branch to the epilogue) and pop the frame.
            SET_GPR_U64(c, ra, g.read<uint64_t>(g.sp()));
            c->branch_pc = kReturnJr;
            c->in_delay_slot = false;
            SET_GPR_S32(c, spr, int32_t(g.sp() + 16));
            g.ret();
            return Result::Done;
        }
    }

    void addS12Rewrites()
    {
        auto game = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s12", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        game("Pes6Ai_ResetGoalLaneBlockers", 0x987A90, resetGoalLaneBlockers);
    }
}
