// The ball carrier's plan chooser (match overlay).
//
// 0x960450 Pes6Ai_PickCarrierPlan(player) is called once per tick by the carrier's tick (0x957640, "desc e05").
// It returns the plan code (1..15) of the carrier's side; the caller stores it at 0xCB537E[side] and the plan
// handlers (+0x1E0 dispatch: 1 -> 0x94CD70, 2 -> 0x954910, 3 -> 0x942A90, 12 -> 0x94A8C0, 14 -> 0x9552B0, ...) act on it.
//
// How it decides (the decision is the point of this file; the register footprint lines are marked "footprint"):
//   1. the carrier's two squad ratings (rescaled by 0x288670): attack (+0x81) and dribble (+0x72);
//   2. a scripted side (a per-side flag) raises the side's "urgent" flag;
//   3. a per-side HOLD TIMER keeps the current plan: while it runs the function only counts it down and returns
//      the current plan code; when it is out the timer is re-armed (128 frames) and the plan is re-rolled;
//   4. urgency: plan 3 / 13 raise the urgent flag by a dice against the opposing first man's rating, any other
//      plan clears it; a trailing team late in the match with the play deep in the opposing half may raise it too;
//   5. the plan itself: a young possession mostly keeps the plan (a jump table tells which codes), otherwise a
//      percentage built from the tactic bytes, the attack zone and the play phase picks one of the plans 1..6;
//      an old possession prefers the long plan 7, then a chain of dice (13, 8, 9/14, 12, 11, 15, 10), else 2.
//
// Metres = value / 256. Every guest call goes through the function table at its own original call site, every
// backward branch of the original is a checkpoint (PES6_BACK), so the emulated time is the original's.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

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
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // sd ra / sq s0..s3 in an 80-byte frame (ra at +64, s3 at +48 ... s0 at +0). Restored only on return;
        // a scheduler stop leaves the frame live.
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved;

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

            void restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
            }
        };

        // Where the chooser is: still going, stopped at a scheduler checkpoint (the original resumes), or finished.
        enum class Flow { Next, Stopped, Finished };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- guest addresses ---------------------------------------------------------------------------------
        // callees (names from docs/function_names.tsv and the e05 descriptions)
        constexpr uint32_t kRescaleRating = 0x288670;      // rating above 40 rescaled (a0 = byte & 0x7F)
        constexpr uint32_t kFramesToTicks = 0x2AE670;      // frames -> ticks (not random)
        constexpr uint32_t kBlendTacticBytes = 0x290B80;   // blend of two tactic bytes
        constexpr uint32_t kRecordOfOtherSide = 0x98EC40;  // Pes6Match_SelectRecordTableByFlags
        constexpr uint32_t kPlayInAttackingHalf = 0x98F530; // Pes6Ai_IsPlayMidpointInAttackingHalf
        constexpr uint32_t kPlayDeepInOpponentHalf = 0x98F4A0; // Pes6Player_TestPitchZoneA: play reference beyond +-11.75 m
        constexpr uint32_t kPlayInOwnHalf = 0x98F7E0;      // Pes6Ai_IsPlayInOwnHalf
        constexpr uint32_t kPlayBeyondMidAttackLine = 0x98F410; // Pes6Ai_IsPlayBeyondMidAttackLine
        constexpr uint32_t kTeamPhaseOf = 0x98ED30;        // Pes6Match_GetTeamPhase
        constexpr uint32_t kPlanChancePercent = 0x95FDA0;  // Pes6Ai_PlanChancePercent(player, plan) -> 0..100
        constexpr uint32_t kTeamGoalTotal = 0x991380;      // Pes6Match_AddTableDeltaWhenTagged (team goals incl. tags)
        constexpr uint32_t kMatchMinute = 0x9A0270;        // Pes6Match_GetMinute
        constexpr uint32_t kRandomBelow = 0xBBB8C0;        // Pes6Random_Below(n)

        // data
        constexpr uint32_t kSquadTable = 0x592980;         // + 26880 * team + 840 * slot
        constexpr uint32_t kSquadTeamStride = 26880;
        constexpr uint32_t kSquadSlotStride = 840;
        constexpr uint32_t kRatingAttack = 0x81;           // squad byte: attack rating (inferred)
        constexpr uint32_t kRatingDribble = 0x72;          // squad byte: dribble rating
        constexpr uint32_t kRatingPressing = 0x6B;         // squad byte of the opposing first man
        constexpr uint32_t kPlayerRecords = 0x58E5B0;      // 576 bytes each
        constexpr uint32_t kFirstManOfSide = 0x591E4F;     // byte per side at +2*side: the side's first man (255 = none)
        constexpr uint32_t kFrameCounter = 0x591DC4;       // match frame counter
        constexpr uint32_t kFramesPerTick = 0x5926E0;      // frames -> ticks table, entry for 1 frame
        constexpr uint32_t kMatchPeriod = 0x591DCD;        // 0 first half, 1 second half, 2.. extra time
        constexpr uint32_t kGoalLineX = 0x591E90;          // float per side
        constexpr uint32_t kMidAttackX = 0x591E88;         // float per side
        constexpr uint32_t kTacticBytes = 0x5A0000;        // + offset + 360 * team (offsets below)
        constexpr uint32_t kTeamBlockPtr = 0xCB3300;       // word: team table, +8 + 756 * team = goals (halfword)
        constexpr uint32_t kPossessionAge = 0xCB5300;      // ticks since the possession began
        constexpr uint32_t kBreakawayState = 0xCB5308;
        constexpr uint32_t kFirstManFacesAway = 0xCB5372;  // per side
        constexpr uint32_t kPlanHoldTimer = 0xCB537C;      // per side, ticks
        constexpr uint32_t kPlanCode = 0xCB537E;           // per side: the plan code this function returns
        constexpr uint32_t kPlayPhase = 0xCB5382;
        constexpr uint32_t kTeamTacticFlag = 0xCB5383;     // per team
        constexpr uint32_t kUrgentFlag = 0xCB5390;         // per side ("urgent / all-out attack" flag, meaning inferred)
        constexpr uint32_t kCarrierHasSpace = 0xCB5397;
        constexpr uint32_t kPlanJumpTable = 0xCA9BB0;      // 7 words, indexed by the current plan code

        // tactic byte offsets (rows of 360 bytes per team)
        constexpr uint32_t kTacticBlendA = 8551, kTacticLong = 8552, kTacticMain = 8553, kTacticWing = 8554,
                           kTacticLongBall = 8555, kTacticBlendB = 8582;

        // jump table cases of the original: 0x9609A8 keeps the plan code, 0x960A98 re-rolls it
        constexpr uint32_t kCaseKeepPlan = 0x9609A8, kCaseReroll = 0x960A98;

        constexpr uint32_t kJrRa = 0x960F44;

        // player record fields
        constexpr uint32_t kPlayerKind = 0x00, kPlayerRole = 0x10, kPlayerSlot = 0x11, kPlayerTeam = 0x12,
                           kPlayerSide = 0x13, kPlayerGoalDir = 0x14, kPlayerX = 0xE0, kPlayerZ = 0xE8, kPlayerPlan = 0x1E0;

        // divu / div as the recompiled code leaves HI and LO
        void divideUnsigned(R5900Context *c, uint32_t value, uint32_t divisor)
        {
            if (divisor != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(value / divisor)));
                c->hi = uint64_t(int64_t(int32_t(value % divisor)));
            }
            else
            {
                c->lo = ~uint64_t(0);
                c->hi = uint64_t(int64_t(int32_t(value)));
            }
        }

        struct PlanPicker
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            Frame &frame;
            uint32_t player = 0; // the carrier's record (s0)

            uint32_t u8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            void put8(uint32_t addr, uint32_t value) { g.write<uint8_t>(addr, uint8_t(value)); }
            uint32_t side() const { return u8(player + kPlayerSide); }

            Flow leave()
            {
                frame.restoreAndReturn(kJrRa);
                return Flow::Finished;
            }
            // b 0x960F30 with li v0,code
            Flow leaveWith(uint32_t code)
            {
                r.s32(v0, code);
                return leave();
            }

            // ---- footprint helpers (no calls) --------------------------------------------------------------------

            // squad row of a team: team * 26880 + 0x592980, rating byte at + 840 * slot + offset. The original builds
            // the row address with shifts; it leaves v0 = byte, v1 = row, a0 = byte & 0x7F (the rescale argument),
            // a2 = what the caller says (the first read keeps the table base there, the others leave 105 * team).
            void squadRating(uint32_t team, uint32_t slot, uint32_t offset, uint32_t a2Left)
            {
                const uint32_t row = kSquadTable + kSquadTeamStride * team;
                const uint32_t rating = u8(row + kSquadSlotStride * slot + offset);
                r.s32(v1, row);
                r.u64(v0, rating);
                r.s32(a0, rating & 0x7F);
                r.s32(a2, a2Left);
            }

            // tactic byte of the carrier's team at the given offset; leaves a1 = 15 * team, a0 = 360 * team, v1 = byte
            uint32_t tacticByte(uint32_t offset)
            {
                const uint32_t team = u8(player + kPlayerTeam);
                r.u64(a1, team);
                r.s32(v1, kTacticBytes);
                r.s32(v1, r.u32(v1) + offset);
                r.s32(a1, 15 * team);
                r.s32(a0, 360 * team);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                const uint32_t value = u8(r.u32(v1));
                r.u64(v1, value);
                return value;
            }

            // sb 1 into the urgent flag of the side held in v1 (the caller has put the side there)
            void raiseUrgentFlag()
            {
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kUrgentFlag & 0xFFFF));
                r.s32(a0, 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                put8(r.u32(v0), 1);
            }

            // ---- 1. the carrier's two ratings ------------------------------------------------------------------

            Flow readRatings()
            {
                // a0 = player; s0 keeps it
                r.u64(s0, r(a0));
                player = r.u32(s0);
                const uint32_t team = u8(player + kPlayerTeam);
                const uint32_t slot = u8(player + kPlayerSlot);

                // attack rating
                r.s32(a2, kSquadTable);
                r.s32(a1, 40);
                r.u64(a3, team);
                squadRating(team, slot, kRatingAttack, kSquadTable);
                PES6_CALL(kRescaleRating, 0x9604B4);
                r.u64(s3, r(v0)); // s3 = attack rating

                // dribble rating
                r.s32(a1, 40);
                squadRating(team, slot, kRatingDribble, 105 * team);
                PES6_CALL(kRescaleRating, 0x960508);
                r.u64(s2, r(v0)); // s2 = dribble rating
                return Flow::Next;
            }

            // ---- 2. a scripted side, or plan 13, raises the urgent flag -----------------------------------------

            Flow syncUrgentFlag()
            {
                r.u64(s1, side());
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080));
                r.s32(v0, r.u32(v0) + r.u32(s1));
                const uint32_t scripted = u8(r.u32(v0)); // gp-31080[side]: the side is under a scripted request
                r.u64(v0, scripted);
                bool raise;
                if (scripted != 0)
                {
                    r.s32(a0, 1);
                    PES6_CALL(kRecordOfOtherSide, 0x9605DC);
                    const uint32_t other = r.u32(v0);
                    r.u64(v0, u8(other + kPlayerSide));
                    if (r(s1) != r(v0))
                    {
                        // the record's side differs from ours: raise it
                        PES6_BACK(0x9605E8, 0x96053C);
                        raise = true;
                    }
                    else
                    {
                        r.s32(v1, g.read<uint32_t>(player + kPlayerPlan));
                        PES6_BACK(0x9605F0, 0x960530);
                        r.s32(v0, 13);
                        raise = r.u32(v1) == 13;
                    }
                }
                else
                {
                    r.s32(v1, g.read<uint32_t>(player + kPlayerPlan));
                    r.s32(v0, 13);
                    raise = r.u32(v1) == 13; // the carrier is already running plan 13
                }
                if (raise)
                {
                    r.u64(v1, r(s1) & 0xFF);
                    raiseUrgentFlag();
                }
                return Flow::Next;
            }

            // ---- 3. the hold timer: keep the plan while it runs --------------------------------------------------

            // count the timer down (byte at a1) and leave with the current plan code
            Flow keepPlan(uint32_t site)
            {
                r.u64(v0, u8(r.u32(a1)));
                r.s32(v0, r.u32(v0) - 1);
                put8(r.u32(a1), r.u32(v0));
                PES6_BACK(site, 0x9605C4);
                return Flow::Next;
            }

            Flow holdTimer()
            {
                r.u64(a0, side());
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kPlanHoldTimer & 0xFFFF));
                r.s32(a1, r.u32(v0) + r.u32(a0)); // a1 = &holdTimer[side]
                const uint32_t timer = u8(r.u32(a1));
                r.u64(v0, timer);
                if (timer == 0)
                {
                    // the timer is out: re-arm it with 128 frames worth of ticks, and decide again
                    r.s32(a0, 128);
                    PES6_CALL(kFramesToTicks, 0x960614);
                    r.u64(a1, side());
                    r.s32(a0, 0xCB0000);
                    r.s32(a0, r.u32(a0) + (kPlanHoldTimer & 0xFFFF));
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) - 31080));
                    r.s32(a0, r.u32(a0) + r.u32(a1));
                    put8(r.u32(a0), r.u32(v0));
                    return Flow::Next;
                }

                // still holding: the timer ticks down once per game tick (every frames-per-tick frames), or at
                // every call while the possession is in the carrier's space / a breakaway / a scripted side
                r.s32(v1, 0x590000);
                r.s32(v0, 0x590000);
                const uint32_t counter = g.read<uint32_t>(kFrameCounter);
                r.s32(v1, counter);
                const uint32_t perTick = u8(kFramesPerTick);
                r.u64(v0, perTick);
                divideUnsigned(c, counter, perTick);
                r.u64(v0, c->hi); // mfhi: counter % framesPerTick
                bool countDown = false;
                Flow f;
                if (r(v0) == 0)
                {
                    r.u64(v0, timer);
                    if ((f = keepPlan(0x9605FC)) != Flow::Next) return f;
                }
                else
                {
                    r.s32(v0, 0xCB0000);
                    r.u64(v0, u8(kCarrierHasSpace));
                    countDown = r(v0) != 0;
                    if (!countDown)
                    {
                        r.s32(v0, 0xCB0000);
                        r.u64(v0, u8(kBreakawayState));
                        countDown = r(v0) != 0;
                    }
                    if (!countDown)
                    {
                        r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080));
                        r.s32(v0, r.u32(v0) + r.u32(a0));
                        r.u64(v0, u8(r.u32(v0)));
                        countDown = r(v0) != 0;
                    }
                    if (countDown && (f = keepPlan(0x96060C)) != Flow::Next) return f;
                }
                // return the plan code of the side
                r.u64(v1, side());
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kPlanCode & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, u8(r.u32(v0)));
                return leave();
            }

            // ---- 4a. urgency by plan: 3 and 13 roll against the opposing first man, others clear the flag ---------

            // The side's first man of the OTHER team (the opponent nearest the ball): his rating +0x6B against the
            // carrier's dribble and attack makes the odds 1 in (base - 3 * attack + 10 * (dribble - rating)).
            // Leaves with draw = random(odds) in v0.
            Flow rollAgainstPressingMan(uint32_t baseOdds, uint32_t siteRating, uint32_t siteRandom)
            {
                const uint32_t mySide = side();
                // v1 = byte of the first-man table for the other side (255 = nobody)
                r.u64(a0, mySide ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, 0x590000);
                r.s32(v1, r.u32(v1) + 7759);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, 255);
                const uint32_t firstMan = u8(r.u32(v1));
                r.u64(v1, firstMan);
                if (firstMan == 255)
                {
                    r.s32(a0, 1); // nobody: use record 1
                }
                else
                {
                    r.s32(v0, 23);
                    // div: HI = firstMan % 23, LO = firstMan / 23
                    c->lo = uint64_t(int64_t(int32_t(firstMan / 23)));
                    c->hi = uint64_t(int64_t(int32_t(firstMan % 23)));
                    r.u64(a0, c->hi);
                }
                // record = 0x58E5B0 + 576 * index
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.s32(a0, 0x590000);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(a0, r.u32(a0) + 10624);
                const uint32_t record = r.u32(v0);
                const uint32_t team = u8(record + kPlayerTeam);
                const uint32_t slot = u8(record + kPlayerSlot);
                r.u64(a2, team);
                r.s32(a1, 20);
                squadRating(team, slot, kRatingPressing, 105 * team);
                PES6_CALL(kRescaleRating, siteRating);

                // odds
                r.s32(a1, r.u32(s2) - r.u32(v0));
                r.s32(v1, baseOdds);
                r.s32(v0, r.u32(s3) << 1);
                r.s32(a0, r.u32(a1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(s3));
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(v0, r.u32(v1) - r.u32(v0));
                r.s32(v1, r.u32(a0) << 1);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(kRandomBelow, siteRandom);
                return Flow::Next;
            }

            // enterPush: whether the "trailing team pushes" test (4b) follows
            Flow urgencyByPlan(bool &enterPush)
            {
                enterPush = false;
                r.u64(a0, side());
                r.s32(v0, r.u32(v1) + r.u32(a0)); // v1 = the scripted-flag table loaded by holdTimer
                const uint32_t scripted = u8(r.u32(v0));
                r.u64(v0, scripted);
                if (scripted != 0) return Flow::Next; // a scripted side: no change, go straight to the plan

                // the first man of each side faces away from his run: the flag is cleared and nothing else changes
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kFirstManFacesAway & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(a0));
                const uint32_t facesAway = u8(r.u32(v0));
                r.u64(v0, facesAway);
                if (facesAway != 0)
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + (kUrgentFlag & 0xFFFF));
                    r.s32(v0, r.u32(v0) + r.u32(a0));
                    put8(r.u32(v0), 0);
                    PES6_BACK(0x960A90, 0x960950); // b 0x960950: straight to the plan
                    return Flow::Next;
                }

                r.s32(v1, 0xCB0000);
                r.s32(v0, 3);
                r.s32(v1, r.u32(v1) + (kPlanCode & 0xFFFF));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                const uint32_t plan = u8(r.u32(v1));
                r.u64(v1, plan);
                enterPush = true;
                Flow f;
                if (plan == 3)
                {
                    // plan 3: 1 in (300 - 3 * attack + 10 * (dribble - rating)) raises the flag, or phase 5
                    r.u64(v0, r(a0) ^ 1);
                    if ((f = rollAgainstPressingMan(300, 0x960824, 0x96084C)) != Flow::Next) return f;
                    if (r(v0) != 0)
                    {
                        r.u64(a0, u8(player + kPlayerKind));
                        PES6_CALL(kTeamPhaseOf, 0x960A64);
                        r.u64(v1, r(v0) & 0xFF);
                        r.s32(v0, 5);
                        if (r(v1) != r(v0))
                        {
                            PES6_BACK(0x960A74, 0x960884);
                            return Flow::Next;
                        }
                        r.u64(v1, side());
                        PES6_BACK(0x960A7C, 0x960860);
                    }
                    else
                    {
                        r.u64(v1, side());
                    }
                    raiseUrgentFlag();
                    return Flow::Next;
                }
                r.s32(v0, 13);
                if (plan == 13)
                {
                    // plan 13: only when the play is in the attacking half; needs an outfielder (role >= 10)
                    r.u64(a0, r(s0));
                    PES6_CALL(kPlayInAttackingHalf, 0x960690);
                    if (r(v0) == 0) return Flow::Next;
                    r.u64(a0, side());
                    if ((f = rollAgainstPressingMan(400, 0x960734, 0x96075C)) != Flow::Next) return f;
                    if (r(v0) != 0) return Flow::Next;
                    r.u64(v0, u8(player + kPlayerRole) < 10);
                    if (r(v0) != 0) return Flow::Next;
                    r.u64(v1, side());
                    raiseUrgentFlag();
                    return Flow::Next;
                }
                // any other plan: clear the flag
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kUrgentFlag & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(a0));
                put8(r.u32(v0), 0);
                return Flow::Next;
            }

            // ---- 4b. a trailing team, late, with the play deep in the opposing half ---------------------------------

            Flow trailingTeamPushes()
            {
                r.u64(a0, r(s0));
                PES6_CALL(kPlayDeepInOpponentHalf, 0x960884);
                if (r(v0) == 0) return Flow::Next;

                // goals of my team against the other team: signed halfwords at team block + 8 + 756 * team
                r.s32(v0, 0xCB0000);
                const uint32_t team = u8(player + kPlayerTeam);
                r.u64(a0, team);
                r.s32(a1, g.read<uint32_t>(kTeamBlockPtr));
                r.s32(v1, r.u32(a0) << 6);
                r.u64(v0, r(a0) ^ 1);
                r.s32(a1, r.u32(a1) + 8);
                r.s32(a0, r.u32(v1) - r.u32(a0));
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, r.u32(a0) << 2);
                r.s32(a0, r.u32(v0) - r.u32(a0));
                r.s32(v0, r.u32(v1) << 6);
                r.s32(v1, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(a0) << 2);
                r.s32(a0, r.u32(a1) + r.u32(v0)); // goals[team]
                r.s32(v0, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v1, int32_t(int16_t(g.read<uint16_t>(r.u32(a0)))));
                r.s32(v0, r.u32(a1) + r.u32(v0)); // goals[other team]
                r.s32(v0, int32_t(int16_t(g.read<uint16_t>(r.u32(v0)))));
                r.u64(at, r.s(v1) < r.s(v0));
                if (!r(at)) return Flow::Next; // not trailing

                // second half or later, dribble rating >= 50
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kMatchPeriod));
                if (r(v0) == 0) return Flow::Next;
                r.u64(at, r.s(s2) < 50);
                if (r(at)) return Flow::Next;

                // 1 in (300 - 3 * attack): the urgent flag, for an outfielder (role >= 10)
                r.s32(v0, r.u32(s3) << 1);
                r.s32(v1, 300);
                r.s32(v0, r.u32(v0) + r.u32(s3));
                r.s32(a0, r.u32(v1) - r.u32(v0));
                PES6_CALL(kRandomBelow, 0x960918);
                if (r(v0) != 0) return Flow::Next;
                r.u64(v0, u8(player + kPlayerRole));
                r.u64(v0, r.s(v0) < 10);
                if (r(v0) != 0) return Flow::Next;
                r.u64(v1, side());
                raiseUrgentFlag();
                return Flow::Next;
            }

            // ---- 5a. the plan from the zone and the tactic bytes: plans 1..6 -------------------------------------------

            // base chance (percent) the attack zone bonus: up to 32 points within 8 m of the goal line (x test).
            // Leaves s1 = bonus; f0..f2 and the compare flag as the original.
            void goalLineBonus()
            {
                r.u64(v1, side());
                r.s32(v0, 0x590000);
                r.s32(v0, r.u32(v0) + 7824);
                r.u64(s1, 0);
                c->f[0] = g.read<float>(player + kPlayerX);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                c->f[1] = g.read<float>(r.u32(v0));
                c->f[1] = ps2::sub(c->f[0], c->f[1]);            // distance to the goal line in x
                c->f[2] = FPU_ABS_S(c->f[1]);
                r.s32(v0, 0x45000000);                       // 2048.0 = 8 m
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[2], c->f[0])))
                {
                    c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[1]));
                    r.s32(v1, std::bit_cast<uint32_t>(c->f[0]));
                    if (int32_t(r.u32(v1)) <= 0) r.s32(v1, 0u - r.u32(v1));
                    r.s32(v0, 2048);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.s32(s1, uint32_t(int32_t(r.u32(v0)) >> 6)); // (2048 - |dx|) / 64
                    if (int32_t(r.u32(v0)) < 0)
                    {
                        r.s32(v0, r.u32(v0) + 63);
                        r.s32(s1, uint32_t(int32_t(r.u32(v0)) >> 6));
                    }
                }
            }

            // Two dice against the zone bonus: the main tactic byte picks plan mainPlan; else the long tactic byte
            // (halved) picks longPlan, otherwise fallbackPlan.
            Flow rollZonePlan(uint32_t mainPlan, uint32_t longPlan, uint32_t fallbackPlan, uint32_t siteMain,
                              uint32_t siteLong)
            {
                goalLineBonus();
                r.s32(a0, 100);
                PES6_CALL(kRandomBelow, siteMain);
                tacticByte(kTacticMain);
                r.s32(v1, r.u32(s1) + r.u32(v1));
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at) != 0) return leaveWith(mainPlan);

                r.s32(a0, 100);
                PES6_CALL(kRandomBelow, siteLong);
                const uint32_t longByte = tacticByte(kTacticLong);
                r.s32(v1, longByte >> 1);
                r.s32(v1, r.u32(s1) + r.u32(v1));
                r.u64(at, r.s(v0) < r.s(v1));
                return leaveWith(r(at) ? longPlan : fallbackPlan);
            }

            // 0x960A98: a roll against the chance built from the tactic bytes, the zone and the play phase
            Flow rerollPlan()
            {
                r.u64(a0, r(s0));
                PES6_CALL(kPlayInOwnHalf, 0x960A98);
                r.u64(s1, r(v0) == 0 ? 10 : 0); // +10 percent when the play is not in his own half

                // blend of two tactic bytes
                const uint32_t team = u8(player + kPlayerTeam);
                r.u64(a1, team);
                r.s32(v1, kTacticBytes);
                r.s32(v0, kTacticBytes);
                r.s32(v1, r.u32(v1) + kTacticBlendA);
                r.s32(v0, r.u32(v0) + kTacticBlendB);
                r.s32(a1, 15 * team);
                r.s32(a0, 360 * team);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(a1, u8(r.u32(v0)));
                r.u64(a0, u8(r.u32(v1)));
                PES6_CALL(kBlendTacticBytes, 0x960AE0);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 0xCB0000);
                const uint32_t phase = u8(kPlayPhase);
                r.u64(v0, phase);
                r.u64(v0, r.s(v0) < 5);
                r.s32(s1, r.u32(s1) + r.u32(v1));
                if (r(v0) == 0) r.s32(s1, r.u32(s1) + 30); // late phase of play: +30
                r.u64(v1, u8(player + kPlayerTeam));
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kTeamTacticFlag & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, u8(r.u32(v0)));
                if (r(v0) != 0) r.s32(s1, r.u32(s1) + 30); // the team's tactic flag: +30
                r.u64(at, r.s(s1) < 101);
                if (!r(at)) r.s32(s1, 100);                 // clamp

                r.s32(a0, 100);
                PES6_CALL(kRandomBelow, 0x960B34);
                r.u64(at, r.s(v0) < r.s(s1));
                if (r(at) != 0)
                    return rollZonePlan(2, 1, 3, 0x960BB4, 0x960CAC);   // within the chance: plans 2 / 1 / 3
                return rollZonePlan(5, 4, 6, 0x960C64, 0x960CFC);       // outside the chance: plans 5 / 4 / 6
            }

            // ---- 5b. the chain of dice 13, 8, 9/14, 12, 11, 15, 10, else 2 ------------------------------------------

            // dice for one plan: random(100) < percent(plan); percent in the s-register `holder`
            // (13, 12, 11, 15 keep it in s1; plan 10 in s0); the draw is compared in at (plan 13 compares into v0)
            Flow rollPlanChance(uint32_t plan, int holder, uint32_t siteChance, uint32_t siteRandom, bool &hit)
            {
                r.u64(a0, r(s0));
                r.s32(a1, plan);
                PES6_CALL(kPlanChancePercent, siteChance);
                r.u64(holder, r(v0) & 0xFF);
                r.s32(a0, 100);
                PES6_CALL(kRandomBelow, siteRandom);
                if (plan == 13)
                {
                    r.u64(v0, r.s(v0) < r.s(holder));
                    hit = r(v0) != 0;
                }
                else
                {
                    r.u64(at, r.s(v0) < r.s(holder));
                    hit = r(at) != 0;
                }
                return Flow::Next;
            }

            // 0x960DA8: below the second half?
            bool periodBeforeSecondHalfEnds()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kMatchPeriod));
                r.u64(v0, r.s(v0) < 2);
                return r(v0) != 0;
            }

            Flow chainOfPlans()
            {
                Flow f;
                bool hit;
                // plan 13
                if ((f = rollPlanChance(13, s1, 0x960D50, 0x960D5C, hit)) != Flow::Next) return f;
                if (hit) return leaveWith(13);

                // wide of the middle (|z| > 20.16 m): plan 8 by the wing tactic byte
                c->f[0] = g.read<float>(player + kPlayerZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45a10000);
                r.u64(v0, r(v0) | 0x4000);                 // 5160.0
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    r.s32(a0, 100);
                    PES6_CALL(kRandomBelow, 0x960E58);
                    tacticByte(kTacticWing);
                    r.u64(at, r.s(v0) < r.s(v1));
                    if (r(at) != 0) return leaveWith(8);
                    PES6_BACK(0x960E8C, 0x960D94);
                }

                // 9 / 14: only from the second half on, level or ahead
                bool compareScores;
                r.s32(v0, 0x590000);
                r.s32(v1, 1);
                r.u64(v0, u8(kMatchPeriod));
                if (r(v0) == r(v1))
                {
                    PES6_CALL(kMatchMinute, 0x960E9C);
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 31);
                    if (!r(at))
                    {
                        PES6_BACK(0x960EAC, 0x960DBC);
                        compareScores = true;
                    }
                    else
                    {
                        PES6_BACK(0x960EB4, 0x960DA8);
                        compareScores = !periodBeforeSecondHalfEnds();
                    }
                }
                else
                {
                    compareScores = !periodBeforeSecondHalfEnds();
                }
                if (compareScores)
                {
                    // my goals against the other team's: ahead -> plan 9 or 14 by his position against the mid line
                    r.u64(a0, u8(player + kPlayerTeam));
                    PES6_CALL(kTeamGoalTotal, 0x960DBC);
                    r.u64(s1, r(v0));
                    r.u64(v0, u8(player + kPlayerTeam));
                    r.u64(v0, r(v0) ^ 1);
                    r.u64(a0, r(v0) & 0xFF);
                    PES6_CALL(kTeamGoalTotal, 0x960DD0);
                    r.u64(at, r.s(v0) < r.s(s1));
                    if (r(at) != 0)
                    {
                        r.s32(a0, int32_t(int16_t(g.read<uint16_t>(player + kPlayerGoalDir))));
                        r.s32(v0, 0x590000);
                        r.u64(v1, side());
                        r.s32(v0, r.u32(v0) + 7816);
                        c->f[0] = g.read<float>(player + kPlayerX);
                        c->f[1] = std::bit_cast<float>(r.u32(a0));
                        r.s32(v1, r.u32(v1) << 2);
                        c->f[2] = FPU_CVT_S_W(std::bit_cast<uint32_t>(c->f[1]));
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        c->f[1] = g.read<float>(r.u32(v0)); // x of the mid-attack line of this side
                        c->f[0] = ps2::mul(c->f[0], c->f[2]);   // x * goalDir
                        c->f[1] = ps2::mul(c->f[1], c->f[2]);   // line * goalDir
                        return leaveWith(r.compare(FPU_C_OLE_S(c->f[0], c->f[1])) ? 9 : 14);
                    }
                }

                // 12, 11, 15, 10
                if ((f = rollPlanChance(12, s1, 0x960E30, 0x960E3C, hit)) != Flow::Next) return f;
                if (hit) return leaveWith(12);
                if ((f = rollPlanChance(11, s1, 0x960EBC, 0x960EC8, hit)) != Flow::Next) return f;
                if (hit) return leaveWith(11);
                if ((f = rollPlanChance(15, s1, 0x960EE4, 0x960EF0, hit)) != Flow::Next) return f;
                if (hit) return leaveWith(15);
                if ((f = rollPlanChance(10, s0, 0x960F0C, 0x960F18, hit)) != Flow::Next) return f;
                if (hit) return leaveWith(10);
                PES6_BACK(0x960F24, 0x960A5C);
                return leaveWith(2); // nothing taken: plan 2
            }

            // ---- 5. the plan, by the age of the possession ---------------------------------------------------------

            Flow chooseByPossession()
            {
                r.s32(v0, 0xCB0000);
                r.u64(s1, u8(kPossessionAge));
                r.s32(a0, 60);
                PES6_CALL(kFramesToTicks, 0x960958);
                const bool young = r.s(s1) < r.s(v0); // possession younger than 60 frames
                r.u64(at, young);
                if (young)
                {
                    // young possession: the jump table of the plan code keeps the plan or re-rolls it
                    r.u64(v1, side());
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + (kPlanCode & 0xFFFF));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    const uint32_t code = u8(r.u32(v0));
                    r.u64(v0, code);
                    r.u64(at, code < 7);
                    if (r(at) == 0) return rerollPlan();
                    r.s32(a0, 0xCB0000);
                    r.s32(v1, code << 2);
                    r.s32(a0, r.u32(a0) + uint32_t(-25680));
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                    if (r.u32(v1) == kCaseKeepPlan) return leave(); // keep the plan: v0 = the code
                    return rerollPlan();                              // kCaseReroll (the entry check admits no other)
                }

                // old possession (60 frames or more): long ball, or the chain of dice
                r.u64(a0, r(s0));
                PES6_CALL(kPlayInAttackingHalf, 0x9609B0);
                if (r(v0) == 0) return leaveWith(2);
                r.s32(v0, 0xCB0000);
                r.u64(s1, u8(kPossessionAge));
                r.s32(a0, 192);
                PES6_CALL(kFramesToTicks, 0x9609C8);
                r.u64(at, r.s(s1) < r.s(v0));
                if (!r(at)) return leaveWith(2); // possession older than 192 frames: plan 2

                r.s32(a0, 192);
                PES6_CALL(kFramesToTicks, 0x9609DC);
                // the plan will be held for 192 frames
                r.u64(a1, side());
                r.s32(v1, 0xCB0000);
                r.s32(v1, r.u32(v1) + (kPlanHoldTimer & 0xFFFF));
                r.u64(a0, r(s0));
                r.s32(v1, r.u32(v1) + r.u32(a1));
                put8(r.u32(v1), r.u32(v0));
                PES6_CALL(kPlayBeyondMidAttackLine, 0x9609F8);
                bool longBallRoll = r(v0) == 0;
                if (longBallRoll)
                {
                    r.s32(v0, 0xCB0000);
                    r.u64(v0, u8(kBreakawayState));
                    longBallRoll = r(v0) == 0;
                }
                if (longBallRoll)
                {
                    // not beyond the mid-attack line, no breakaway: plan 7 by random(150) < long-ball tactic byte
                    r.s32(a0, 150);
                    PES6_CALL(kRandomBelow, 0x960A18);
                    tacticByte(kTacticLongBall);
                    r.u64(at, r.s(v0) < r.s(v1));
                    if (r(at) != 0) return leaveWith(7);
                }
                // the chain of dice for the other plans (0x960D4C)
                r.u64(a0, r(s0));
                return chainOfPlans();
            }

            Flow run()
            {
                Flow f;
                if ((f = readRatings()) != Flow::Next) return f;
                if ((f = syncUrgentFlag()) != Flow::Next) return f;
                if ((f = holdTimer()) != Flow::Next) return f;
                bool enterPush;
                if ((f = urgencyByPlan(enterPush)) != Flow::Next) return f;
                if (enterPush && (f = trailingTeamPushes()) != Flow::Next) return f;
                return chooseByPossession();
            }
        };

        // 0x960450 Pes6Ai_PickCarrierPlan(a0 = the carrier's record) -> v0 = plan code
        Result pickCarrierPlan(Guest &g)
        {
            auto *c = g.ctx();
            // the plan jump table (7 words): only the two known cases are handled
            for (uint32_t i = 0; i < 7; ++i)
            {
                const uint32_t target = g.read<uint32_t>(kPlanJumpTable + 4 * i);
                if (target != kCaseKeepPlan && target != kCaseReroll) return Result::Declined;
            }
            Frame frame{g, 80, 64, 4};
            if (!frame.enter()) return Result::Declined;
            PlanPicker pick{g, c, Regs{c}, frame};
            return pick.run() == Flow::Stopped ? Result::Resumed : Result::Done;
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlanPickRewrites()
    {
        auto pcx = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "pcx", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        pcx("Pes6Ai_PickCarrierPlan", 0x960450, pickCarrierPlan, 1u << v0);
    }
}
