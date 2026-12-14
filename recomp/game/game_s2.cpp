// Match overlay, group "s2": small game functions rewritten by hand (docs/REWRITE.md §2, §4).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstddef>
#include <initializer_list>

namespace pes6::rewrite
{
    namespace
    {
        enum : int
        {
            at = 1, v0, v1, a0, a1, a2, a3, t0, t1, t2, t3, t4, t5, t6, t7, s0 = 16, s1, s2, s3, s4, s5, s6, s7,
            t8 = 24, t9, gp = 28, spr, s8, ra = 31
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

        // The frame of a function that calls or may stop: s0 at sp+0 (the 128-bit save, as the prologue's sq), ra at
        // sp+raOffset. Restored explicitly on return; a scheduler stop leaves it live.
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

            Result leafReturn(uint32_t jrPc) const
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

        // Return from a frameless function: the jr ra of the original (its delay slot has no effect here).
        Result leafReturnNoFrame(Guest &g, uint32_t jrPc)
        {
            auto *c = g.ctx();
            c->branch_pc = jrPc;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // A guest call through the table (PES6_CALL) and a backward branch that is a checkpoint (PES6_BACK). Both are
        // used after the delay slot has run, as the original does.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Result::Resumed; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Result::Resumed; } while (0)

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ball_ResetPlayerIntercept (0xA15540).
        // Each player has an intercept record in the match's table at 0x591F44: 36 bytes, 11 per side (396 bytes per side),
        // the slot being the player's id minus the first id of his side (0xAFBAB0: 1 for the home side, 12 for the away
        // side). Resetting a record clears its cached flag and fills it with the ball's predicted point (ball +0x1454,
        // +0x1458, +0x145C), twice, the ball's trajectory index (ball +0x68, a byte) twice as halfwords, and the tick.
        // A player with id 0 (nobody) is left alone.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kInterceptTable = 0x591F44u;  // 36-byte records, 396 bytes per side
        constexpr uint32_t kInterceptSide = 396u, kInterceptStride = 36u;
        constexpr uint32_t kMatchTickAddr = 0x591DC4u;   // the match tick (vblank counter of the match)
        constexpr uint32_t kBallPointAt = 0x1454u;       // ball: the predicted point, three floats
        constexpr uint32_t kBallTrajectoryAt = 0x68u;    // ball: the trajectory index (a byte)

        Result resetPlayerIntercept(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter()) return Result::Declined;

            // the player record is kept in s0 for the whole function
            r.u64(s0, r(a0));
            const uint32_t player = r.u32(s0);
            const uint32_t nobody = g.read<uint8_t>(player + offsetof(game::MatchPlayer, id));
            r.s32(a0, nobody);
            if (!nobody)
                return frame.leafReturn(0xA15768u);

            // the first id of the player's side, as 0xAFBAB0 returns it
            PES6_CALL(0xAFBAB0u, 0xA1555Cu);
            const uint32_t firstId = r.u32(v0) & 0xFFu;

            // the record: side and slot come from the player, not from the callee
            const uint32_t id = g.read<uint8_t>(player + offsetof(game::MatchPlayer, id));
            const uint32_t side = g.read<uint8_t>(player + offsetof(game::MatchPlayer, team));
            const uint32_t slot = id - firstId;
            const uint32_t record = kInterceptTable + kInterceptSide * side + kInterceptStride * slot;

            // the ball (the pointer at gp-32252) and the match tick
            const uint32_t ball = g.read<uint32_t>(r.u32(gp) - 32252u);
            r.s32(v1, ball);
            const uint32_t tick = g.read<uint32_t>(kMatchTickAddr);

            // the predicted point, read once and stored twice (the record's current and its stored copy)
            float point[3];
            for (uint32_t i = 0; i < 3; ++i)
                point[i] = g.read<float>(ball + kBallPointAt + 4 * i);
            g.write<uint8_t>(record + 0, 0); // cached flag cleared: no meeting point is cached for this record
            for (uint32_t i = 0; i < 3; ++i)
            {
                g.write<float>(record + 4 + 4 * i, point[i]);
                g.write<float>(record + 16 + 4 * i, point[i]);
            }
            const uint8_t trajectory = g.read<uint8_t>(ball + kBallTrajectoryAt);
            g.write<uint16_t>(record + 28, trajectory);
            g.write<uint16_t>(record + 30, trajectory);
            g.write<uint32_t>(record + 32, tick);

            // Registers as the original leaves them: the address arithmetic left its values in the scratch registers.
            // The side's scale (side * 33) is what the team offset was built from.
            const uint32_t sideScale = 33 * side;
            r.s32(a0, kInterceptStride * slot);     // 36 * slot
            r.s32(a1, kInterceptTable + 0x1Eu);     // the table base + 30
            r.s32(a2, sideScale);
            r.s32(a3, trajectory);
            r.s32(t0, sideScale);
            r.s32(t1, trajectory);
            r.s32(t2, tick);
            r.s32(t3, sideScale);
            r.s32(t4, sideScale);
            r.s32(t5, sideScale);
            r.s32(t6, sideScale);
            r.s32(t7, sideScale);
            r.s32(t8, sideScale);
            r.s32(v1, record + 30);
            f[0] = point[2];
            return frame.leafReturn(0xA15768u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Match_DampGoalNetNodes (0x9A84B0).
        // The goal net is a spring mesh: 235 nodes of 32 bytes from net+0x70, and four tail nodes (3 floats each) from
        // net+0x1DE0, 32 bytes apart. A node holds a pointer to its rest position (three floats) at +0, its position at
        // +4/+8/+12 and its velocity at +16/+20/+24. Each tick the velocity of every node is damped; then, axis by axis,
        // it is pulled a fixed step towards its rest position (the step depends on which side of the rest the node is).
        // The tail nodes are only damped. The set (a1) selects a 40-byte entry of damping factors.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kNetDampSets = 0xCAA42Cu;   // per set (40 bytes): [0] node damping, [4] tail damping
        constexpr uint32_t kNetPullSteps = 0xCAA4F0u;  // two floats: the pull step when the node is above / below its rest
        constexpr uint32_t kNetNodesAt = 0x70u, kNetNodeCount = 235u, kNetNodeStride = 32u;
        constexpr uint32_t kNetTailAt = 0x1DE0u, kNetTailCount = 4u;

        Result dampGoalNetNodes(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            const uint32_t net = r.u32(a0);
            const uint32_t set = r.u32(a1);
            const uint32_t setAt = kNetDampSets + 40u * set;
            const float nodeDamp = g.read<float>(setAt);
            f[3] = nodeDamp;
            f[2] = 0.0f;

            // the node loop; its last pull sign is left in the registers below
            uint32_t lastSign = 0;
            for (uint32_t i = 0; i < kNetNodeCount; ++i)
            {
                const uint32_t node = net + kNetNodesAt + kNetNodeStride * i;

                // damp the velocity
                for (uint32_t k = 0; k < 3; ++k)
                {
                    const float vel = g.read<float>(node + 16 + 4 * k);
                    g.write<float>(node + 16 + 4 * k, ps2::mul(vel, nodeDamp));
                }

                // pull towards the rest position, axis by axis; the compare sets FCR31's condition bit
                const uint32_t rest = g.read<uint32_t>(node + 0);
                for (uint32_t k = 0; k < 3; ++k)
                {
                    const float offset = ps2::sub(g.read<float>(rest + 4 * k), g.read<float>(node + 4 + 4 * k));
                    const uint32_t sign = r.compare(offset < 0.0f) ? 1u : 0u;
                    const float step = g.read<float>(kNetPullSteps + 4 * sign);
                    const float vel = g.read<float>(node + 16 + 4 * k);
                    g.write<float>(node + 16 + 4 * k, ps2::sub(vel, step));
                    lastSign = sign;
                }
            }
            // the loop's last backward branch is not taken; the others are 32 cycles each
            g.backEdges(kNetNodeCount - 1);

            // the tail nodes: damped with the set's tail factor
            const float tailDamp = g.read<float>(setAt + 4);
            f[1] = tailDamp;
            for (uint32_t j = 0; j < kNetTailCount; ++j)
                for (uint32_t k = 0; k < 3; ++k)
                {
                    const uint32_t addr = net + kNetTailAt + kNetNodeStride * j + 4 * k;
                    f[0] = ps2::mul(g.read<float>(addr), tailDamp);
                    g.write<float>(addr, f[0]);
                }

            // registers as the original leaves them
            r.s32(a1, 0);                                 // the loop's exit compare (235 < 235)
            r.s32(a2, kNetPullSteps + 4 * lastSign);      // the last pull step's address
            r.s32(a3, kNetPullSteps);
            r.s32(t0, 1);
            r.s32(t1, 40u * set);
            r.s32(t2, kNetNodeCount);
            r.s32(v1, setAt + 4);                         // the tail factor's address
            return leafReturnNoFrame(g, 0x9A865Cu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_FindNearestOutfieldPlayer (0x98FFA0).
        // The nearest eligible outfield player to the asking player, on his side or (first argument 1) on the other one.
        // The keeper of the chosen side (0xAFBAB0 / 0xAFBA70: 1 or 12) plus one is the first outfield id; the candidates
        // are the ten match records from the one whose index is that id (mod 23; 255 counts as 1) on. A candidate is
        // left out when it is inactive (info +0x2C) or is the asking player; with a non-zero third argument also when it
        // is one of the four ball chasers (two per side, 0x591E4F); with mode 2 (third argument, low byte) also when it
        // is behind the asking player's goal line: self.x * goalDir > 1024 + goalDir * (x + velX) of the candidate.
        // The nearest is the candidate with the smallest distance in the asking player's table (+0x158 + 4 * id).
        // Returns that candidate's id, or the first outfield id when none qualifies.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kDistanceTable = 0x158u; // the asking player's distances, one u32 per id
        constexpr uint32_t kInfoActiveAt = 0x2Cu;   // info record: non-zero = on the pitch this tick
        constexpr uint32_t kCandidates = 10u;

        Result nearestOutfieldPlayer(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 2, 1};
            if (!frame.enter()) return Result::Declined;

            // the asking player (s1), the third argument as a whole (s0: non-zero = leave the ball chasers out)
            r.u64(s1, r(a0));
            r.u64(s0, r(a2));
            const uint32_t self = r.u32(s1);
            const bool opponents = (r.u32(a1) & 0xFFu) == 1;
            const uint32_t mode = r.u32(s0) & 0xFFu;
            const bool chasersOut = r(s0) != 0;

            // goalDirection (+1 / -1) as a float in f20, kept through the call (restored on return)
            f[20] = ps2::fromInt(g.read<int16_t>(self + offsetof(game::MatchPlayer, goalDirection)));

            // the keeper id of the chosen side (+1 gives the first outfield id)
            r.s32(a0, g.read<uint8_t>(self + offsetof(game::MatchPlayer, id)));
            PES6_CALL(opponents ? 0xAFBA70u : 0xAFBAB0u, opponents ? 0x98FFD4u : 0x98FFECu);
            const uint32_t firstOutfield = ((r.u32(v0) & 0xFFu) + 1u) & 0xFFu;

            // its record: index = id % 23, a 255 counts as 1 (the division leaves LO and HI)
            uint32_t index = 1;
            if (firstOutfield != 255)
            {
                index = firstOutfield % 23u;
                c->lo = firstOutfield / 23u;
                c->hi = index;
            }
            const uint32_t reference = game::kMatchPlayers + game::kMatchPlayerSize * index;

            // loop state: the registers the loop writes, kept in locals and committed at each checkpoint
            uint64_t best = 0x7FFFFFFFu;     // a0: the smallest distance so far
            uint64_t bestId = firstOutfield; // v0: the nearest so far (the first outfield id by default)
            uint64_t t0Val = r(t0), t2Val = r(t2), t4Val = r(t4), atVal = r(at);
            float f0 = 0.0f;
            float f1 = std::bit_cast<float>(0x44800000u); // 1024.0
            float f2 = f[2];
            c->f_acc = ps2::add(f0, f1);                  // adda.s: ACC = 0 + 1024

            auto commit = [&](uint32_t next) {
                r.u64(v0, bestId);
                r.u64(a0, best);
                r.u64(a1, next);
                r.s32(a2, reference + game::kMatchPlayerSize * next);
                r.u64(a3, next < kCandidates ? 1u : 0u); // slti a3, a1, 10
                r.u64(t0, t0Val);
                r.u64(t2, t2Val);
                r.u64(t4, t4Val);
                r.u64(at, atVal);
                r.u64(v1, mode);
                r.s32(t1, 2);
                r.s32(t3, 0x591E00u);
                f[0] = f0;
                f[1] = f1;
                f[2] = f2;
            };

            for (uint32_t k = 0; k < kCandidates; ++k)
            {
                const uint32_t cand = reference + game::kMatchPlayerSize * k;
                const uint32_t info = g.read<uint32_t>(cand + offsetof(game::MatchPlayer, info));
                bool eligible = g.read<uint8_t>(info + kInfoActiveAt) != 0 && cand != self;

                if (eligible && chasersOut)
                {
                    // the ball chasers: the two of the asking player's side, then the two of the other side
                    const uint32_t side = g.read<uint8_t>(self + offsetof(game::MatchPlayer, side));
                    t4Val = side;
                    const uint8_t id = g.read<uint8_t>(cand + offsetof(game::MatchPlayer, id));
                    t2Val = id;
                    bool chaser = false;
                    for (uint32_t s : {side, side ^ 1u})
                    {
                        t0Val = game::kSidePairs - 79u + 2u * s; // 0x591E00 + 2 * side (the table's byte offsets 79/80)
                        if (id == g.read<uint8_t>(t0Val + 79) || id == g.read<uint8_t>(t0Val + 80))
                        {
                            chaser = true;
                            break;
                        }
                    }
                    if (chaser)
                        eligible = false;
                    else if (mode == 2)
                    {
                        // mode 2: the candidate's x + velX against the asking player's x, both scaled by the goal direction
                        f0 = ps2::mul(g.read<float>(self + offsetof(game::MatchPlayer, posX)), f[20]);
                        f2 = g.read<float>(cand + offsetof(game::MatchPlayer, posX));
                        f1 = g.read<float>(cand + offsetof(game::MatchPlayer, velX));
                        f1 = ps2::add(f2, f1);
                        f1 = ps2::add(c->f_acc, ps2::mul(f[20], f1)); // madd.s
                        eligible = r.compare(f0 <= f1);
                    }
                }

                if (eligible)
                {
                    // the candidate's distance from the asking player, from his table indexed by the candidate's id
                    t0Val = g.read<uint8_t>(cand + offsetof(game::MatchPlayer, id));
                    const int64_t distance = int64_t(int32_t(g.read<uint32_t>(self + kDistanceTable + 4 * uint32_t(t0Val))));
                    atVal = uint64_t(distance) < best ? 1u : 0u; // sltu
                    if (atVal)
                    {
                        bestId = t0Val;
                        best = uint64_t(distance);
                    }
                }

                // the loop's backward branch: a checkpoint for each of the next ten turns
                if (k + 1 < kCandidates)
                {
                    commit(k + 1);
                    PES6_BACK(0x990128u, 0x990060u);
                }
            }
            commit(kCandidates);
            return frame.leafReturn(0x990140u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Replay_AdvancePadPlayback (0x9A3210).
        // Once per tick, while a replay plays back (flag 0x591DD6), the recorded pad snapshot at the replay's cursor is
        // copied into the live virtual-pad buffer (0x99DC30) when the replay holds pad data (+0x38), the cursor moves on
        // and wraps at the ring's length (+0x0C * +0x10), and the replay's tick counter goes up. In the mode-5 state
        // (0x591C09) the replay runs only when one of three checks of the game state (0xB29E20, 0xB29B90, 0xB29C80)
        // says so. The snapshot's address is base (+0x2C) + 192 * cursor (+0x30).
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kReplayFlag = 0x00591DD6u;     // u8: a replay is playing back
        constexpr uint32_t kGameMode = 0x00591C09u;       // u8: the game mode (5 = the special one, checked below)
        constexpr uint32_t kReplaySnapshotBytes = 192u;   // one recorded pad snapshot
        constexpr uint32_t kReplayRingA = 0x0Cu, kReplayRingB = 0x10u, kReplayTick = 0x14u, kReplayPadData = 0x38u,
                           kReplayBase = 0x2Cu, kReplayCursor = 0x30u, kReplayClear = 0x78u;

        // a 0/1 result of a register compare, as sltu v3, zero, v0 leaves it
        uint64_t nonZero(uint64_t v) { return v != 0 ? 1u : 0u; }

        Result advancePadPlayback(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter()) return Result::Declined;

            // the replay flag decides; the mode byte is read only when it is set
            const uint8_t playingFlag = g.read<uint8_t>(kReplayFlag);
            r.s32(v1, playingFlag);
            r.u64(s1, 0);
            bool playing = false;
            if (playingFlag != 0)
            {
                const uint8_t mode = g.read<uint8_t>(kGameMode);
                r.s32(a0, mode);
                r.s32(s0, 1);
                playing = true;
                if (mode == 5)
                {
                    // mode 5: one of three game-state checks must say yes (each call only if the earlier ones did not)
                    playing = false;
                    r.s32(v1, 1);
                    PES6_CALL(0xB29E20u, 0x9A3290u);
                    r.u64(v1, nonZero(r(v0)));
                    if (!r(v1))
                    {
                        PES6_CALL(0xB29B90u, 0x9A32A4u);
                        r.u64(v1, nonZero(r(v0)));
                    }
                    if (!r(v1))
                    {
                        PES6_CALL(0xB29C80u, 0x9A32B8u);
                        r.u64(v1, nonZero(r(v0)));
                    }
                    playing = r(v1) != 0;
                    if (!playing)
                        r.u64(s0, 0);
                }
            }

            if (playing)
            {
                // the replay object and its cursor (the object's +0x08 block)
                const uint32_t replay = g.read<uint32_t>(r.u32(gp) - 19552u);
                r.s32(s1, replay);
                const uint32_t cursor = replay + 8;
                r.s32(s0, cursor);
                const uint32_t padData = g.read<uint32_t>(replay + kReplayPadData);
                r.s32(v1, padData);

                if (padData != 0)
                {
                    // the snapshot at the cursor goes into the live pad buffer
                    const uint32_t index = g.read<uint32_t>(cursor + kReplayCursor);
                    const uint32_t base = g.read<uint32_t>(cursor + kReplayBase);
                    r.s32(a0, index);
                    r.s32(v0, base);
                    const uint32_t snapshot = base + kReplaySnapshotBytes * index;
                    r.s32(v1, kReplaySnapshotBytes * index);
                    r.s32(a0, snapshot);
                    PES6_CALL(0x99DC30u, 0x9A32E8u);

                    // the cursor moves on; the ring is ringA * ringB long, and wraps back to 0 at its end
                    const uint32_t next = g.read<uint32_t>(cursor + kReplayCursor) + 1;
                    g.write<uint32_t>(cursor + kReplayCursor, next);
                    r.s32(v1, next);
                    const uint32_t ringA = g.read<uint32_t>(cursor + 4);
                    r.s32(a0, ringA);
                    const uint32_t ringB = g.read<uint32_t>(cursor + 8);
                    r.s32(v1, ringB);
                    // mult a1, a0, v1: LO and HI of the 32 x 32 product, rd = LO
                    const int64_t product = int64_t(int32_t(ringA)) * int64_t(int32_t(ringB));
                    c->lo = uint64_t(int64_t(int32_t(product)));
                    c->hi = uint64_t(int64_t(int32_t(product >> 32)));
                    r.u64(a1, c->lo);
                    const uint32_t current = g.read<uint32_t>(cursor + kReplayCursor);
                    r.s32(a0, current);
                    r.u64(v1, r(a0) < r(a1) ? 1u : 0u); // sltu
                    if (!r(v1))
                    {
                        r.s32(v1, current - uint32_t(r.u32(a1)));      // subu: the cursor passed the end
                        g.write<uint32_t>(cursor + kReplayCursor, r.u32(v1));
                    }
                }

                // the tick counter goes up; the replay's pending slot (+0x78) is cleared
                const uint32_t tick = g.read<uint32_t>(cursor + kReplayTick) + 1;
                g.write<uint32_t>(cursor + kReplayTick, tick);
                r.s32(v1, tick);
                g.write<uint32_t>(replay + kReplayClear, 0);
            }
            else
            {
                r.s32(v1, 0);
            }
            return frame.leafReturn(0x9A3330u);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ai_ComputeKeeperAdvanceDistance (0xC565C0), returns the distance (1/256 unit, 1024 to 4608) the keeper may
        // advance off his line. Inputs: the heading error between two stored angles (0x9B30B0), the first chasers of both
        // sides (their records are refreshed by 0xA14EC0), the goal line of the keeper's side (-13465.6 * goal direction),
        // the squared distance from the keeper to it (0x9B33A0) and the ball's range (+0x114) times 3/10, at most 4608.
        // advance = (64 - heading error) * reach / 64 (truncated), capped at 1536 for a keeper of ability below 60 (the
        // squad byte +0x83 of his record, through 0x288670) and floored at 1024. The root of the goal distance (0x1CD9E0)
        // is computed by the game but not used here.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadRatings = 0x00592980u;  // [2][32] records of 0x348 bytes; the keeper's ability at +0x83
        constexpr uint32_t kSquadTeamStride = 26880u, kSquadSlotStride = 840u;
        constexpr uint32_t kGoalLineFloat = 0xC6526400u; // float -13465.6 (the pitch's half length)
        constexpr uint32_t kBallRangeAt = 0x114u;        // the ball's range, as the player record sees it

        Result computeKeeperAdvanceDistance(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            auto &f = c->f;
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;

            r.u64(s1, r(a0));
            const uint32_t keeper = r.u32(s1);

            // the heading error between the angles at +0x2A and +0xA8 (1/256 of a turn, 0x9B30B0)
            r.s32(a1, g.read<uint16_t>(keeper + 0x2A));
            r.s32(a0, g.read<uint16_t>(keeper + 0xA8));
            PES6_CALL(0x9B30B0u, 0xC565DCu);
            const uint32_t headingError = r.u32(v0) & 0xFFFFu;
            r.u64(s0, headingError);

            // the record index of the first chaser of each side (the pairs at 0x591E4F; 255 = none, counted as 1)
            const uint32_t side = g.read<uint8_t>(keeper + offsetof(game::MatchPlayer, side));
            r.s32(a1, side);
            r.s32(a0, 2 * side);
            r.s32(v0, 255);
            const uint8_t ownFirst = g.read<uint8_t>(game::kSidePairs + 2 * side);
            r.s32(v1, ownFirst);
            uint32_t ownIndex = 1;
            if (ownFirst != 255)
            {
                r.s32(v0, 23);
                c->lo = ownFirst / 23u;
                c->hi = ownFirst % 23u;
                ownIndex = ownFirst % 23u;
            }
            r.s32(a0, ownIndex);
            const uint32_t ownRecord = game::kMatchPlayers + game::kMatchPlayerSize * ownIndex;

            const uint8_t otherFirst = g.read<uint8_t>(game::kSidePairs + 2 * (side ^ 1u));
            r.s32(v1, otherFirst);
            r.s32(v0, 255);
            uint32_t otherIndex = 1;
            if (otherFirst != 255)
            {
                r.s32(v0, 23);
                c->lo = otherFirst / 23u;
                c->hi = otherFirst % 23u;
                otherIndex = otherFirst % 23u;
            }
            r.s32(s2, otherIndex);

            // refresh both first chasers (0xA14EC0 on the own side's record, then on the other side's)
            r.s32(a0, ownRecord);
            r.u64(a1, keeper);
            PES6_CALL(0xA14EC0u, 0xC5666Cu);
            r.s32(a0, game::kMatchPlayers + game::kMatchPlayerSize * otherIndex);
            r.u64(a1, keeper);
            PES6_CALL(0xA14EC0u, 0xC5668Cu);

            // the goal line of the keeper's side: trunc(-13465.6 * goal direction), in pitch units
            const int32_t goalDirection = g.read<int16_t>(keeper + offsetof(game::MatchPlayer, goalDirection));
            r.s32(v1, goalDirection);
            r.u64(v0, 0xFFFFFFFFC6526400ull);
            r.u64(a0, keeper);
            f[0] = std::bit_cast<float>(kGoalLineFloat);
            f[1] = ps2::fromInt(goalDirection);
            f[0] = ps2::mul(f[0], f[1]);
            const int32_t goalLine = ps2::truncToInt(f[0]);
            f[0] = std::bit_cast<float>(uint32_t(goalLine));
            r.s32(a1, goalLine);

            // the squared distance from the keeper to the goal line, at z = 0 (0x9B33A0)
            r.u64(a2, 0);
            PES6_CALL(0x9B33A0u, 0xC566C0u);

            // its root (0x1CD9E0) on the float of the value, halved and doubled when the top bit is set (unsigned)
            if (int64_t(r(v0)) < 0)
            {
                r.s32(v1, uint32_t(r.u32(v0)) >> 1);
                r.u64(v0, r(v0) & 1u);
                r.u64(v1, r(v1) | r(v0));
                f[0] = std::bit_cast<float>(uint32_t(r(v1)));
                const float halved = ps2::fromInt(int32_t(uint32_t(r(v1))));
                f[12] = ps2::add(halved, halved);
            }
            else
            {
                f[0] = std::bit_cast<float>(uint32_t(r(v0)));
                f[12] = ps2::fromInt(int32_t(uint32_t(r(v0))));
            }
            PES6_CALL(0x1CD9E0u, 0xC566F4u);

            // the ball's range * 3 / 10 through the high word of a multu by 0xCCCCCCCD, at most 4608
            const uint32_t range = g.read<uint32_t>(keeper + kBallRangeAt);
            r.s32(a0, range);
            const uint32_t threeRange = 3u * range;
            r.s32(v1, threeRange);
            r.u64(v0, 0xFFFFFFFFCCCCCCCDull);
            const uint64_t product = uint64_t(0xCCCCCCCDu) * uint64_t(threeRange);
            c->hi = uint64_t(int64_t(int32_t(uint32_t(product >> 32))));
            c->lo = uint64_t(int64_t(int32_t(uint32_t(product))));
            r.s32(v0, uint32_t(product >> 32));
            const uint32_t tenth = uint32_t(product >> 32) >> 3;
            const uint32_t reach = tenth < 4609u ? tenth : 4608u;
            r.s32(a0, reach);
            r.u64(at, tenth < 4609u ? 1u : 0u);

            // advance = (64 - heading error) * reach / 64, truncated towards zero (mult: the low word to v0)
            r.u64(v0, headingError & 0xFFFFu);
            r.s32(v1, 64);
            r.s32(v0, 64u - headingError);
            const int64_t scaled = int64_t(int32_t(reach)) * int64_t(int32_t(64u - headingError));
            c->hi = uint64_t(int64_t(int32_t(uint32_t(scaled >> 32))));
            c->lo = uint64_t(int64_t(int32_t(uint32_t(scaled))));
            const int32_t low = int32_t(uint32_t(scaled));
            const int32_t biased = low < 0 ? low + 63 : low; // a negative product rounds towards zero
            r.s32(v0, biased);
            int32_t advance = biased >> 6;
            r.s32(s0, advance);

            // the keeper's ability (+0x83 of his squad record, low 7 bits) through 0x288670
            const uint32_t team = g.read<uint8_t>(keeper + offsetof(game::MatchPlayer, team));
            const uint32_t slot = g.read<uint8_t>(keeper + offsetof(game::MatchPlayer, slot));
            r.s32(a1, 20);
            r.s32(a2, 105u * team);
            r.s32(v1, kSquadRatings + kSquadTeamStride * team);
            const uint32_t ratingAt = kSquadRatings + kSquadTeamStride * team + kSquadSlotStride * slot;
            const uint8_t ability = g.read<uint8_t>(ratingAt + 131);
            r.s32(v0, ability);
            r.s32(a0, ability & 0x7Fu);
            PES6_CALL(0x288670u, 0xC56794u);

            // a keeper below ability 60 is held to 1536; the advance never goes below 1024
            const int32_t returned = int32_t(uint32_t(r.u32(v0)));
            r.u64(at, returned < 60 ? 1u : 0u);
            if (returned < 60)
            {
                r.u64(at, advance < 1537 ? 1u : 0u);
                if (advance >= 1537)
                    advance = 1536;
            }
            r.u64(at, advance < 1024 ? 1u : 0u);
            if (advance < 1024)
                advance = 1024;

            r.s32(s0, advance);
            r.s32(v0, advance);
            return frame.leafReturn(0xC567DCu);
        }

        // ---------------------------------------------------------------------------------------------------------------
        // Pes6Ball_UpdateNearestChasers (0x983660).
        // Keeps, per side, the two players nearest the ball (0x591F16 + 2 * side: the nearest, then the next). It starts
        // from the record of the given id (255 counts as 1) and looks at ten records on: the first record's side pair is
        // reset to "none" (255), then each player on the pitch (0xBDB8B0), who is not one of the ball chasers of his side
        // (pairs at 0x591E4F) and is closer than 0x40000 to the ball (+0x110), is sorted into the pair by that distance.
        // ---------------------------------------------------------------------------------------------------------------
        constexpr uint32_t kNearestPairs = 0x00591F16u;  // u8[2][2]: per side, the two players nearest the ball
        constexpr uint32_t kBallDistanceAt = 0x110u;     // record: the distance to the ball
        constexpr uint32_t kCloseToBall = 0x40000u;
        constexpr uint32_t kChaserPairsBase = 0x00591E00u; // the ball chasers' pairs are at this + 2 * side + 79/80

        Result updateNearestChasers(Guest &g)
        {
            auto *c = g.ctx();
            Regs r{c};
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter()) return Result::Declined;

            // the first record: the id's index (255 counts as 1), then its address
            const uint32_t arg = r.u32(a0) & 0xFFu;
            r.u64(v1, arg);
            r.s32(v0, 255);
            uint32_t index = 1;
            if (arg != 255)
            {
                r.s32(v0, 23);
                c->lo = arg / 23u;
                c->hi = arg % 23u;
                index = arg % 23u;
            }
            r.s32(a0, index);
            r.s32(v1, 8u * index);
            r.s32(v1, 9u * index);
            r.s32(v1, 576u * index);
            r.s32(v0, game::kMatchPlayers);
            uint32_t rec = game::kMatchPlayers + game::kMatchPlayerSize * index;
            r.s32(s3, rec);

            // the pair of the first record's side is reset to "none" (both slots 255)
            const uint32_t side0 = g.read<uint8_t>(rec + offsetof(game::MatchPlayer, side));
            r.s32(a2, side0);
            r.s32(a0, kNearestPairs);
            r.s32(v1, kNearestPairs + 1);
            r.s32(v0, kChaserPairsBase);
            r.s32(a1, 255);
            r.s32(s2, 0);
            const uint32_t pairAt = kNearestPairs + 2 * side0;
            r.s32(a2, 2 * side0);
            r.s32(a0, pairAt);
            r.s32(v0, kChaserPairsBase + 2 * side0);
            r.s32(v1, pairAt + 1);
            g.write<uint8_t>(pairAt, 255);
            g.write<uint8_t>(pairAt + 1, 255);
            const uint32_t slot0 = pairAt, slot1 = pairAt + 1;
            r.s32(s1, slot0);
            r.s32(s0, slot1);

            for (uint32_t k = 0; k < 10; ++k)
            {
                // the record's player: on the pitch (0xBDB8B0), or nothing to do
                r.s32(s3, rec);
                r.s32(a0, rec);
                PES6_CALL(0xBDB8B0u, 0x9836F8u);
                if (r(v0) != 0)
                {
                    const uint32_t candSide = g.read<uint8_t>(rec + offsetof(game::MatchPlayer, side));
                    r.s32(a1, candSide);
                    r.s32(v1, kChaserPairsBase);
                    const uint32_t candId = g.read<uint8_t>(rec + offsetof(game::MatchPlayer, id));
                    r.s32(a0, candId);
                    r.s32(a1, 2 * candSide);
                    r.s32(a1, kChaserPairsBase + 2 * candSide);

                    // a ball chaser of his side is left out
                    const uint8_t chaserA = g.read<uint8_t>(r.u32(a1) + 79);
                    r.s32(v1, chaserA);
                    bool chaser = candId == chaserA;
                    if (!chaser)
                    {
                        const uint8_t chaserB = g.read<uint8_t>(r.u32(a1) + 80);
                        r.s32(v1, chaserB);
                        chaser = candId == chaserB;
                    }

                    if (!chaser)
                    {
                        const uint32_t dist = g.read<uint32_t>(rec + kBallDistanceAt);
                        r.s32(v1, dist);
                        r.u64(at, dist < kCloseToBall ? 1u : 0u);
                        if (r(at))
                        {
                            // the nearest slot: empty, or its holder is farther than this player
                            const uint8_t holder0 = g.read<uint8_t>(slot0);
                            r.s32(t0, holder0);
                            r.s32(a1, 255);
                            if (holder0 == 255)
                            {
                                g.write<uint8_t>(slot0, candId);
                            }
                            else
                            {
                                r.s32(a1, 23);
                                c->lo = holder0 / 23u;
                                c->hi = holder0 % 23u;
                                const uint32_t idx0 = holder0 % 23u;
                                r.s32(a3, idx0);
                                r.s32(a2, 8u * idx0);
                                r.s32(a2, 9u * idx0);
                                r.s32(a2, 576u * idx0);
                                r.s32(a1, game::kMatchPlayers + 576u * idx0);
                                const uint32_t holder0Dist = g.read<uint32_t>(game::kMatchPlayers + 576u * idx0 + kBallDistanceAt);
                                r.s32(a1, holder0Dist);
                                r.u64(a1, dist < holder0Dist ? 1u : 0u); // sltu a1, v1, a1
                                if (r(a1))
                                {
                                    // closer than the nearest: the old nearest moves to the second slot
                                    r.s32(v1, candId);
                                    g.write<uint8_t>(slot1, holder0);
                                    g.write<uint8_t>(slot0, candId);
                                }
                                else
                                {
                                    // the second slot: empty, or its holder is farther than this player
                                    const uint8_t holder1 = g.read<uint8_t>(slot1);
                                    r.s32(a2, holder1);
                                    r.s32(a1, 255);
                                    if (holder1 == 255)
                                    {
                                        g.write<uint8_t>(slot1, candId);
                                    }
                                    else
                                    {
                                        r.s32(a1, 23);
                                        c->lo = holder1 / 23u;
                                        c->hi = holder1 % 23u;
                                        const uint32_t idx1 = holder1 % 23u;
                                        r.s32(a3, idx1);
                                        r.s32(a2, 8u * idx1);
                                        r.s32(a2, 9u * idx1);
                                        r.s32(a2, 576u * idx1);
                                        r.s32(a1, game::kMatchPlayers + 576u * idx1);
                                        const uint32_t holder1Dist = g.read<uint32_t>(game::kMatchPlayers + 576u * idx1 + kBallDistanceAt);
                                        r.s32(a1, holder1Dist);
                                        r.u64(at, dist < holder1Dist ? 1u : 0u);
                                        if (r(at))
                                            g.write<uint8_t>(slot1, candId);
                                    }
                                }
                            }
                        }
                    }
                }

                // the loop's tail: the counter, the test, and the next record (the delay slot runs either way)
                r.s32(s2, k + 1);
                r.u64(v1, (k + 1) < 10 ? 1u : 0u);
                rec += game::kMatchPlayerSize;
                r.s32(s3, rec);
                if (k + 1 < 10)
                    PES6_BACK(0x9837F0u, 0x9836F8u);
            }
            return frame.leafReturn(0x98381Cu);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addS2Rewrites()
    {
        auto resumable = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s2", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        // leaf functions with no guest call: atomic, their whole cost is the backward branches
        auto leaf = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t maxCycles, uint32_t maxCheckpoints, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "s2", .addr = addr, .run = fn,
                      .atomic = true, .maxCycles = maxCycles, .maxCheckpoints = maxCheckpoints,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        resumable("Pes6Ball_ResetPlayerIntercept", 0xA15540, resetPlayerIntercept);
        resumable("Pes6Ai_FindNearestOutfieldPlayer", 0x98FFA0, nearestOutfieldPlayer, 1u << v0);
        resumable("Pes6Replay_AdvancePadPlayback", 0x9A3210, advancePadPlayback);
        resumable("Pes6Ai_ComputeKeeperAdvanceDistance", 0xC565C0, computeKeeperAdvanceDistance, 1u << v0);
        // excluded 14/12: the whole match diverges with it (REWRITE.md §47)
        // resumable("Pes6Ball_UpdateNearestChasers", 0x983660, updateNearestChasers);
        leaf("Pes6Match_DampGoalNetNodes", 0x9A84B0, dampGoalNetNodes, 7488, 234);
    }
}
