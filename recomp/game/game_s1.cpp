// Match overlay, group s1: the goal-net springs, a player's team phase, the radar's player link, and whether the ball is
// in play. Hex offsets. Each rewrite leaves the registers the original leaves (upper 64-bit halves kept by SET_GPR_*),
// the frame bytes it writes below sp, and the emulated time it charges.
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

        // s32 = addiu/addu/sll (32-bit result, sign-extended), u64 = daddu/or/andi/lbu (64-bit result)
        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // The original's prologue addiu sp,-size, then sd ra at the new sp. ra is reloaded only on return, so a scheduler
        // stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size;

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp, g.reg64(ra));
                return true;
            }

            // ld ra,0(sp) and addiu sp,sp,+size in the delay slot of the jr at jrPc
            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // A jal at site (its delay slot has run): the callee runs through the table; a stop returns to the scheduler.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)

        // div: LO = quotient, HI = remainder, both sign-extended 32-bit values
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            c->lo = int64_t(int32_t(int64_t(value) / divisor));
            c->hi = int64_t(int64_t(value) % divisor);
        }

        // The match players: 23 records of 0x240 bytes at 0x58E5B0. A player id maps to slot id % 23 (0xFF to slot 1);
        // the slot's record is at slot * 9 * 64 past the table.
        constexpr uint32_t kSlotCount = 23;
        constexpr uint32_t kTeamPhaseOffset = 0x20D; // MatchPlayer::teamPhase
        constexpr uint32_t kMemset = 0x001C48E8u;    // the SDK memset, inlined
        constexpr uint32_t kHudPage = 0x00CD0000u;   // upper half of the HUD's link block (0xCCBE00)
        constexpr uint32_t kLink = 0x00CCBE00u;      // slot, record, node, node's first word

        uint32_t recordOfSlot(uint32_t slot) { return game::kMatchPlayers + ((slot * 9) << 6); }

        // memset(dst, 0, 16) on an aligned address, as the SDK routine leaves it: two 8-byte zero stores, its two turns
        // of the loop charged as backward branches; a3 = dst + 16, a2 = -1, t0/t1 low halves zero, t2 = 1, v1 = a
        // 128-bit zero pattern (pcpyh). Its v0 (= dst) is overwritten by the caller in every use here.
        void memsetZero16(Guest &g, uint32_t dst)
        {
            auto *c = g.ctx();
            g.inlinedCall(kMemset);
            g.backEdges(2);
            g.write64(dst, 0);
            g.write64(dst + 8, 0);
            Regs r{c};
            r.u64(t0, 0);
            r.u64(t1, 0);
            r.u64(t2, 1);
            SET_GPR_VEC(c, v1, _mm_setzero_si128());
            r.s32(a3, dst + 16);
            r.s32(a2, 0xFFFFFFFFu);
        }

        // 0x9A8670, Pes6Match_ApplyGoalNetSpring. A stretched link between two net nodes: a2 is the link (rest length at
        // +4, squared contact limit at +8), f12 its stiffness; each node points to its position (x, y, z at +0/+4/+8) and
        // has a velocity at +16/+20/+24. Within the limit (or with no length) it does nothing and returns 0. Otherwise
        // the two velocities change by equal and opposite amounts along the separation and it returns 1.
        Result applyGoalNetSpring(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint32_t nodeA = g.reg(a0), nodeB = g.reg(a1), link = g.reg(a2);
            if (!Guest::isPlainRam(nodeA, 28) || !Guest::isPlainRam(nodeB, 28) || !Guest::isPlainRam(link, 12))
                return Result::Declined;
            const uint32_t posA = g.read<uint32_t>(nodeA), posB = g.read<uint32_t>(nodeB);
            if (!Guest::isPlainRam(posA, 12) || !Guest::isPlainRam(posB, 12))
                return Result::Declined;

            // loads: the position pointers, the contact limit, and 8.0 as the threshold
            r.s32(a3, posA);
            r.s32(v1, posB);
            r.s32(v0, 0x41000000u);
            c->f[1] = g.read<float>(link + 8);
            c->f[0] = 8.0f;
            c->f[4] = g.read<float>(posA + 4);
            c->f[5] = g.read<float>(posB + 4);
            c->f[6] = g.read<float>(posA + 0);
            c->f[7] = g.read<float>(posB + 0);
            c->f[3] = g.read<float>(posB + 8);
            c->f[2] = g.read<float>(posA + 8);

            // separation b - a: dy in f5, dx in f6, dz in f4
            c->f[5] = ps2::sub(c->f[5], c->f[4]);
            c->f[4] = ps2::sub(c->f[3], c->f[2]);
            c->f[6] = ps2::sub(c->f[7], c->f[6]);

            // squared length: dx^2 + dy^2 accumulates in ACC (adda.s), then + dz^2 (madd.s)
            c->f[3] = ps2::mul(c->f[5], c->f[5]);
            c->f[2] = ps2::mul(c->f[6], c->f[6]);
            c->f_acc = ps2::add(c->f[2], c->f[3]);
            c->f[2] = ps2::add(c->f_acc, ps2::mul(c->f[4], c->f[4]));

            // the excess over the limit; c.lt.s against 8.0 sets the FCR31 condition bit
            c->f[1] = ps2::sub(c->f[2], c->f[1]);
            const bool withinLimit = c->f[1] < c->f[0];
            c->fcr31 = withinLimit ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            if (withinLimit)
            {
                r.u64(v0, 0);
                c->branch_pc = 0x9A8754;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // length = sqrt(squared length); a zero length gives no direction (c.eq.s with 0.0 sets the bit)
            c->f[0] = 0.0f;
            c->f[2] = ps2_fsqrt(c->f[2]);
            c->fcr31 = (c->f[0] == c->f[2]) ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u);
            if (c->f[0] == c->f[2])
            {
                r.u64(v0, 0);
                c->branch_pc = 0x9A8754;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // force = stiffness * (length - rest) / length, applied along the separation
            c->f[1] = g.read<float>(link + 4);
            r.s32(v0, 1);
            c->f[0] = g.read<float>(nodeA + 16);
            c->f[1] = ps2::sub(c->f[2], c->f[1]);
            c->f[1] = ps2::mul(c->f[12], c->f[1]);
            c->f[1] = g.fdiv(c->f[1], c->f[2]);

            // node A gains along dx, dy, dz; node B loses the same amounts (its velocity read before each write)
            c->f[3] = ps2::mul(c->f[6], c->f[1]);
            c->f[0] = ps2::add(c->f[0], c->f[3]);
            g.write<float>(nodeA + 16, c->f[0]);
            c->f[0] = g.read<float>(nodeA + 20);
            c->f[2] = ps2::mul(c->f[5], c->f[1]);
            c->f[0] = ps2::add(c->f[0], c->f[2]);
            g.write<float>(nodeA + 20, c->f[0]);
            c->f[0] = g.read<float>(nodeA + 24);
            c->f[1] = ps2::mul(c->f[4], c->f[1]);
            c->f[0] = ps2::add(c->f[0], c->f[1]);
            g.write<float>(nodeA + 24, c->f[0]);
            c->f[0] = g.read<float>(nodeB + 16);
            c->f[0] = ps2::sub(c->f[0], c->f[3]);
            g.write<float>(nodeB + 16, c->f[0]);
            c->f[0] = g.read<float>(nodeB + 20);
            c->f[0] = ps2::sub(c->f[0], c->f[2]);
            g.write<float>(nodeB + 20, c->f[0]);
            c->f[0] = g.read<float>(nodeB + 24);
            c->f[0] = ps2::sub(c->f[0], c->f[1]);
            g.write<float>(nodeB + 24, c->f[0]);

            c->branch_pc = 0x9A8754;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // 0x98ED30, Pes6Match_GetTeamPhase(id): the teamPhase byte (0..5) of the player's record. Slot 0xFF has no fixed
        // record: 0x98EC40(1) returns it.
        Result teamPhaseOf(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16};
            if (!frame.enter()) return Result::Declined;
            const uint64_t id = g.reg64(a0) & 0xFF;
            r.u64(v1, id);
            r.s32(v0, 255);
            if (id == 255)
            {
                r.s32(a0, 1);
                PES6_CALL(0x98EC40, 0x98ED44);
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kTeamPhaseOffset));
            }
            else
            {
                // slot = id % 23; the record's offset is (slot * 9) << 6, the phase byte at +0x20D
                r.s32(v0, 23);
                divide(c, int32_t(id), int32_t(kSlotCount));
                r.u64(a0, c->hi);
                const uint32_t record = recordOfSlot(r.u32(a0));
                r.s32(v1, record - game::kMatchPlayers);
                r.s32(v0, record);
                r.u64(v0, g.read<uint8_t>(record + kTeamPhaseOffset));
            }
            return frame.restoreAndReturn(0x98ED88);
        }

        // 0xC77020, Pes6Hud_SelectRadarPlayer(slot): links the radar's player to his match record. The block at 0xCCBE00
        // gets the slot, the record, the record's node pointer and the node's first word. A slot of 23 or more (0xFF
        // included) clears the link and points it at the first record. Returns 1 for a valid slot, 0 otherwise.
        Result selectRadarPlayer(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            const uint64_t slotArg = g.reg64(a0);
            if (slotArg < kSlotCount)
            {
                // read everything first: a decline must leave the state as it was
                const uint32_t slot = uint32_t(slotArg);
                const uint32_t record = recordOfSlot(slot);
                if (!Guest::isPlainRam(record + 4, 4)) return Result::Declined;
                const uint32_t node = g.read<uint32_t>(record + 4);
                if (node && !Guest::isPlainRam(node, 4)) return Result::Declined;
                Frame frame{g, 16};
                if (!frame.enter()) return Result::Declined;

                r.u64(at, 1);
                g.write<uint32_t>(kLink + 0, slot);
                divide(c, int32_t(slot), int32_t(kSlotCount)); // slot / 23 = 0, slot % 23 = slot
                r.u64(a0, c->hi);
                g.write<uint32_t>(kLink + 4, record);
                r.s32(v1, node);
                g.write<uint32_t>(kLink + 8, node);
                if (node)
                    r.s32(a0, g.read<uint32_t>(node)); // the node's first word
                else
                    r.u64(a0, 0);
                g.write<uint32_t>(kLink + 12, r.u32(a0));
                r.s32(v1, kHudPage);
                r.s32(v0, 1);
                return frame.restoreAndReturn(0xC770E8);
            }

            // out of range: the link block is cleared, and the match record is the first one
            Frame frame{g, 16};
            if (!frame.enter()) return Result::Declined;
            r.u64(at, 0);
            r.s32(a0, kLink);
            r.u64(a1, 0);
            r.s32(a2, 16);
            memsetZero16(g, kLink);
            r.s32(v1, 0xFFFFFFFFu);
            g.write<uint32_t>(kLink + 0, 0xFFFFFFFFu);
            r.s32(a0, game::kMatchPlayers);
            r.s32(v1, kHudPage);
            r.u64(v0, 0);
            g.write<uint32_t>(kLink + 4, game::kMatchPlayers);
            return frame.restoreAndReturn(0xC770E8);
        }

        // 0xA07B40, Pes6Match_IsBallInPlay. The match must be running (state 1) with no pause latch (0xCBCC62 = 0) and
        // the play phase at 5. Then the ball holder's slot record goes to 0xBC2B50(record, 2, 0), which answers whether
        // the holder is on the pitch. Any other state asks 0x9E1C90 for a phase byte and answers "not 5".
        Result isBallInPlay(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 16};
            if (!frame.enter()) return Result::Declined;

            r.s32(a0, 1);
            r.u64(v0, g.read<uint8_t>(0x005926FDu)); // match state
            if (r(v0) != r(a0))
            {
                PES6_CALL(0x9E1C90, 0xA07BDC);
                r.u64(v0, (r(v0) & 0xFF) ^ 5);
                r.u64(v0, r(v0) != 0);
                return frame.restoreAndReturn(0xA07BF4);
            }

            r.u64(v0, g.read<uint8_t>(0x00CBCC62u)); // pause latch
            if (r(v0) != 0)
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA07BF4);
            }
            r.s32(v1, 5);
            r.u64(v0, g.read<uint8_t>(0x005926FEu)); // play phase
            if (r(v0) != r(v1))
            {
                r.u64(v0, 0);
                return frame.restoreAndReturn(0xA07BF4);
            }

            // the ball holder's id (255 = none, which is slot 1): slot = id % 23
            r.s32(v0, 0x00CC0000u);
            r.s32(v1, 255);
            r.u64(a1, g.read<uint8_t>(0x00CBD269u));
            if (r(a1) != r(v1))
            {
                r.s32(v0, 23);
                divide(c, int32_t(r.u32(a1)), int32_t(kSlotCount));
                r.u64(a0, c->hi);
            }
            const uint32_t record = recordOfSlot(r.u32(a0));
            r.s32(v0, game::kMatchPlayers);
            r.s32(v1, record - game::kMatchPlayers);
            r.s32(a1, 2);
            r.u64(a2, 0);
            r.s32(a0, record);
            PES6_CALL(0xBC2B50, 0xA07BBC);
            r.u64(v0, r(v0) != 0);
            return frame.restoreAndReturn(0xA07BF4);
        }
    }

    void addS1Rewrites()
    {
        auto overlay = [](const char *name, uint32_t addr, RewriteFn fn, bool atomic, uint32_t maxCycles,
                          uint32_t checkpoints, uint32_t stack) {
            Rewrite r{.name = name, .group = "s1", .addr = addr, .run = fn,
                      .atomic = atomic, .maxCycles = maxCycles, .maxCheckpoints = checkpoints,
                      .stackBytes = stack, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        overlay("Pes6Match_ApplyGoalNetSpring", 0x009A8670u, applyGoalNetSpring, false, 64, 2, 0);
        overlay("Pes6Match_GetTeamPhase", 0x0098ED30u, teamPhaseOf, false, 64, 4, 4096);
        overlay("Pes6Hud_SelectRadarPlayer", 0x00C77020u, selectRadarPlayer, true, 80, 4, 16);
        overlay("Pes6Match_IsBallInPlay", 0x00A07B40u, isBallInPlay, false, 64, 4, 4096);
    }
}
