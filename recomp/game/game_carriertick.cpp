// The ball carrier's tick 0x957640 (Pes6Ai_CarrierTick) and the end-of-decision choice 0xC6A440 (match overlay).
//
// 0x957640 runs once per tick for the player on the ball (docs/GAME_AI.md section 16). In order:
//   1. the plan chooser 0x960450 picks the plan code of his side (stored per side at 0xCB537E) and 0x9617B0 counts
//      the player's countdowns down;
//   2. the carrier's "dribble level" byte 0xCB5382 is set (fixed 3, or from his dribbling attribute by 0x962BC0);
//   3. a pending action of kind 4 (+0x1A != 0xFF) is flushed/consumed first;
//   4. a switch on the action class +0x16 (what he is doing with the ball):
//        0, 1, 19, 64  normal possession: the scripted requests, then the plan handlers (step 5);
//        5, 6          a pass or through ball in progress: 0x956470 (the R2 roll);
//        9             a lob or cross in progress: copy the staged buttons when R2 is staged;
//        27, 11        first-time play / volley: 0x956610;
//        25, 3         receiver check: does the ball just played still turn him the wrong way?;
//        65, 10        body within 45 degrees of his aim: stage R2 (unless 0x9909D0 holds); copy the staged word;
//        14, 2         pressure / speed window checks;
//        4             a shot in progress: nothing;
//        other         steer toward the carrier's heading (0x951980) through the steer entry 0x96D0A0;
//   5. normal possession: 0xC05170 runs his queued requests (one answered = the tick is over); with dribble level 0
//      and class 11 he steers; else the button timer 0x965E60, the per-side tick counter 0xCB538A, the flank pick
//      0x950B20 and the receiver pick 0x957D00, then the handler of the plan +0x1E0 (0 -> 0x9699C0, 1 -> 0x94CD70,
//      2 -> 0x954910, 3 -> 0x942A90, 12 -> 0x94A8C0, 14 -> 0x9552B0, other -> 0x961710 back to plan 0), and the staged
//      buttons +0x1EC are copied into +0xB0 when the handler left none.
//
// 0xC6A440 ends a decision of an AI player (it runs when the decision +0x1DD is over): it frees the team task byte
// the decision held, clears the decision memory, and picks the next decision (8 attack shape / 36 defence shape, or
// the restart decisions 1, 2, 3 by the restart kind).
//
// Conventions as in game_plan2.cpp: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees),
// distances are in 1/256 of a metre. Both functions are resumable: every call goes through the table with its own
// original call site (PES6_CALL), every taken backward branch of the original is a PES6_BACK (32 cycles and a
// possible stop). The registers (also their 128-bit halves, kept by the 64-bit setters) are left as the original
// leaves them, because the callees read the arguments and later code sees the scratch registers.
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

        struct Regs
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            int64_t s(int r) const { return int64_t(GPR_U64(c, r)); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
        };

        // sd ra / sq s0.. in a frame (ra at raOffset, the saved registers below it, 128 bit each).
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

            Result restoreAndReturn(uint32_t jrPc) const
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
                return Result::Done;
            }
        };

        // What a step tells the tick to do next.
        enum class Flow
        {
            Next,    // go on with the next step (for the class handlers: the normal-possession ladder)
            Leave,   // the tick is over
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot of the call / branch.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (docs/GAME_PLAYERS.md) -----------------------------------------------------
        constexpr uint32_t kId = 0x00;            // u8 player id (1..22)
        constexpr uint32_t kSide = 0x13;          // u8 side index of the per-side tables
        constexpr uint32_t kTeam = 0x12;          // u8 team (row of the squad table)
        constexpr uint32_t kMode = 0x24;          // u8 mode of the player (2 = fixed dribble level)
        constexpr uint32_t kActionClass = 0x16;   // u8 what he is doing with the ball
        constexpr uint32_t kSubAction = 0x18;     // u16 sub-action of the class
        constexpr uint32_t kPendingKind = 0x1A;   // u16 pending action kind (0xFF = none)
        constexpr uint32_t kBodyHeading = 0x26;   // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;    // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kHeldFlag = 0x62;      // u8 non-zero while the ball is held at his feet
        constexpr uint32_t kButtons = 0xB0;       // u32 the buttons of this tick
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kPlan = 0x1E0;         // u32 the plan code
        constexpr uint32_t kStagedButtons = 0x1EC; // u32 the staged (delayed) button word
        constexpr uint32_t kNoPendingKind = 0xFF;

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallOwner = 0x591E4C;       // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kSidePlanCode = 0xCB537E;    // u8[side] plan code chosen by 0x960450
        constexpr uint32_t kDribbleLevel = 0xCB5382;    // u8 the carrier's dribble level (0..5)
        constexpr uint32_t kSideBackHeading = 0xCB5386; // u16[side] saved heading
        constexpr uint32_t kSideTickCounter = 0xCB538A; // u8[side] ticks since the carry began (low nibble saturates)
        constexpr uint32_t kSideKeepLineFlag = 0xCB539C; // u8[side] set when the line is kept
        constexpr uint32_t kDribbleLevelFixed = 3;
        constexpr uint32_t kFixedLevelSetting = 4;      // 0x29A0A0 answer that fixes the level
        constexpr uint32_t kSteerKeepLine = 0xFFFE;     // steer code: keep the current line
        constexpr uint32_t kStagedR2 = 0x200;           // the staged button word "R2"
        constexpr uint32_t kHeadingCloseToAim = 8192;   // 45 degrees
        constexpr uint32_t kTurnedAround = 24576;       // 135 degrees
        constexpr uint32_t kR2Limit = 0x01000000;       // limit given to 0x9909D0

        struct CarrierTick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit CarrierTick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t p() const { return r.u32(s2); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(p() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(p() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(p() + off); }

            // lui v1,0xCB ; the per-side / global tables of the overlay live at 0xCB5xxx
            void tableBase(int reg) { r.s32(reg, 0xCB0000); }

            // ---------------------------------------------------------------------------------------------------
            // Step 1. Choose the plan of the carrier's side (stored per side) and count his countdowns.
            Flow choosePlan()
            {
                r.u64(s2, r(a0));
                PES6_CALL(0x960450, 0x957654); // Pes6Ai_PickCarrierPlan(p)
                r.u64(a1, byteOf(kSide));
                tableBase(v1);
                r.s32(v1, r.u32(v1) + kSidePlanCode - 0xCB0000);
                r.u64(a0, r(s2));
                r.s32(v1, r.u32(v1) + r.u32(a1));
                g.write<uint8_t>(r.u32(v1), uint8_t(r(v0)));
                PES6_CALL(0x9617B0, 0x957670); // Pes6Player_TickCountdownsAndTally(p)
                return Flow::Next;
            }

            // The dribble level 3 of the fixed-level cases.
            void setFixedDribbleLevel()
            {
                r.s32(a0, kDribbleLevelFixed);
                tableBase(v1);
                g.write<uint8_t>(r.u32(v1) + (kDribbleLevel - 0xCB0000), uint8_t(r(a0)));
            }

            // Step 2. The dribble level byte: fixed 3 for mode 2 players and in the fixed-level setting, else from
            // his dribbling attribute (0x962BC0).
            Flow setDribbleLevel()
            {
                r.u64(a0, byteOf(kMode));
                r.s32(v1, 2);
                if (r(a0) == r(v1))
                {
                    setFixedDribbleLevel();
                    return Flow::Next;
                }
                PES6_CALL(0x29A0A0, 0x9578FC); // a setting query: 4 = fixed level
                r.s32(v1, kFixedLevelSetting);
                if (r(v0) == r(v1))
                {
                    PES6_BACK(0x957908, 0x957688);
                    setFixedDribbleLevel();
                    return Flow::Next;
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x962BC0, 0x957910); // Pes6Player_DribbleLevel(p)
                tableBase(v1);
                g.write<uint8_t>(r.u32(v1) + (kDribbleLevel - 0xCB0000), uint8_t(r(v0)));
                PES6_BACK(0x95791C, 0x957694);
                return Flow::Next;
            }

            // Step 3. A pending action (kind != 0xFF): while the ball is in play flush the staged buttons, then
            // let the kind-4 action be consumed; when it does nothing the tick is over.
            Flow consumePendingAction()
            {
                r.u64(a0, halfOf(kPendingKind));
                r.s32(v1, kNoPendingKind);
                if (r(a0) == r(v1))
                    return Flow::Next;
                PES6_CALL(0xA07B40, 0x957924); // Pes6Match_IsBallInPlay
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x965E50, 0x957934); // Pes6Player_CopyRecordWordTo0B0: staged buttons -> current
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x962990, 0x95793C); // Pes6Player_ConsumeKind4Action
                if (r(v0))
                {
                    PES6_BACK(0x957944, 0x9576A4);
                    return Flow::Next;
                }
                return Flow::Leave;
            }

            // After a handler left a2 = 0 the normal-possession ladder runs; with a2 != 0 the tick is over.
            Flow ladderUnlessA2() { return r(a2) == 0 ? Flow::Next : Flow::Leave; }

            // ---------------------------------------------------------------------------------------------------
            // Classes 65 and 10: when his body is within 45 degrees of his aim and the test 0x9909D0 fails, the R2
            // button is staged (+0x1EC = 0x200). Then the staged word becomes the current buttons (+0xB0).
            Flow headingToAimCheck()
            {
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x95785C); // Pes6Heading_Distance(body, aim)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v1, r.s(v1) < int64_t(kHeadingCloseToAim));
                if (r(v1))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kR2Limit);
                    PES6_CALL(0x9909D0, 0x957A6C); // Pes6Ai_MinIndexedWordBelow(p, limit)
                    r.u64(v1, r(v0) & 0xFF);
                    if (r(v1))
                    {
                        PES6_BACK(0x957A78, 0x957874);
                    }
                    else
                    {
                        r.s32(v1, kStagedR2);
                        g.write<uint32_t>(p() + kStagedButtons, r.u32(v1));
                        PES6_BACK(0x957A84, 0x957874);
                    }
                }
                r.s32(v1, wordOf(kStagedButtons));
                g.write<uint32_t>(p() + kButtons, r.u32(v1));
                return Flow::Leave;
            }

            // Classes 6 and 5: a pass / through ball in progress.
            Flow passInProgress()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x956470, 0x957848); // Pes6Player_PassInProgressR2Roll
                return Flow::Leave;
            }

            // Class 9: a lob or cross in progress: when R2 is staged, copy the staged buttons.
            Flow crossInProgress()
            {
                r.s32(v1, wordOf(kStagedButtons));
                r.u64(v1, r(v1) & kStagedR2);
                if (r(v1))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x965E50, 0x957A58); // staged buttons -> current
                    PES6_BACK(0x957A60, 0x957840);
                }
                return Flow::Leave;
            }

            // Classes 27 and 11: first-time play. 0x956610 answers 1 = acted (done), 2 / 0 = the ladder, else the
            // ladder as well (with a0 = p).
            Flow firstTimePlay()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x956610, 0x9577FC); // Pes6Ai_FirstTimeBallDecision
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 1);
                if (r(a0) == r(v1))
                    return Flow::Leave;
                r.s32(v0, 2);
                if (r(a0) == r(v0))
                    return Flow::Next;
                if (r(a0) == 0)
                    return Flow::Next;
                r.u64(a0, r(s2));
                return Flow::Next;
            }

            // Classes 25 and 3: the receiver check. Not the man on the ball, or the ball is not held at his feet:
            // the ladder. Otherwise, when his body turned 135 degrees or more away from the side's saved heading,
            // he steers "keep the line" and raises the side's flag, and the tick is over.
            Flow receiverCheck()
            {
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, g.read<uint8_t>(kBallOwner));
                if (r(a0) != r(v1))
                {
                    r.u64(a2, 0);
                    PES6_BACK(0x9579F0, 0x9577EC);
                    return ladderUnlessA2();
                }
                r.u64(v1, byteOf(kHeldFlag));
                if (r(v1) == 0)
                {
                    r.u64(a2, 0);
                    return ladderUnlessA2();
                }
                r.u64(v1, byteOf(kSide));
                tableBase(v0);
                r.s32(v0, r.u32(v0) + kSideBackHeading - 0xCB0000);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a1, g.read<uint16_t>(r.u32(v0)));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x957A10); // Pes6Heading_Distance(body, saved heading)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v1, r.s(v1) < int64_t(kTurnedAround));
                if (r(v1))
                {
                    PES6_BACK(0x957A20, 0x9577E8);
                    r.u64(a2, 0);
                    return ladderUnlessA2();
                }
                r.u64(a0, r(s2));
                r.u64(a1, kSteerKeepLine);
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x957A30); // Pes6Player_WriteCodeEntry(p, keep line, 0)
                r.u64(a0, byteOf(kSide));
                tableBase(v1);
                r.s32(v1, r.u32(v1) + kSideKeepLineFlag - 0xCB0000);
                r.s32(a1, 1);
                r.u64(a2, 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                g.write<uint8_t>(r.u32(v1), uint8_t(r(a1)));
                PES6_BACK(0x957A50, 0x9577EC);
                return ladderUnlessA2();
            }

            // Class 14: the speed window 0x9634B0 (reads no argument; a0 still holds the class). Passing it with the
            // sub-action 0x90 (144) or failing it flushes the staged buttons; the ladder runs when the window held
            // and the sub-action is not 144; otherwise the tick is over.
            Flow speedWindowClass()
            {
                PES6_CALL(0x9634B0, 0x957794); // Pes6Match_TestSpeedWindowB
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x965E50, 0x9579D0);
                    r.u64(v1, 1);
                    PES6_BACK(0x9579D8, 0x9577B8);
                }
                else
                {
                    r.u64(a0, halfOf(kSubAction));
                    r.s32(v1, 144);
                    if (r(a0) == r(v1))
                    {
                        r.u64(a0, r(s2));
                        PES6_CALL(0x965E50, 0x9579E0);
                        r.u64(v1, 1);
                        PES6_BACK(0x9579E8, 0x9577B8);
                    }
                    else
                        r.u64(v1, 0);
                }
                return r(v1) == 0 ? Flow::Next : Flow::Leave;
            }

            // Class 2: under pressure. With no kind-4 request queued for him (0xC050E0), and the range test 0x967690
            // passing, he re-steers (to the best sector when he has no staged buttons or fewer than 2 mates in line),
            // flushes the staged buttons, raises the side's flag and the tick is over. Otherwise the ladder.
            Flow pressureClass()
            {
                r.u64(a0, r(s2));
                r.s32(a1, 4);
                PES6_CALL(0xC050E0, 0x957770); // Pes6Table_HasKeyAndWord(p, 4)
                if (r(v0))
                {
                    r.u64(a2, 0);
                    return ladderUnlessA2();
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x967690, 0x957954); // Pes6Player_TestRecordWithinLimit
                if (r(v0) == 0)
                {
                    r.u64(a2, 0);
                    PES6_BACK(0x9579C8, 0x957784);
                    return ladderUnlessA2();
                }
                r.s32(v0, wordOf(kStagedButtons));
                bool resteer = true;
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9916B0, 0x957970); // Pes6Table_CountLeadingKeyMatches(p)
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 2);
                    resteer = r(at) != 0;
                }
                if (resteer)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x967760, 0x957988); // Pes6Ai_BestSectorHeading
                    r.u64(a1, r(v0));
                    r.u64(a0, r(s2));
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x957998); // Pes6Player_WriteCodeEntry(p, heading, 0)
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x965E50, 0x9579A0);
                r.u64(a0, byteOf(kSide));
                tableBase(v1);
                r.s32(v1, r.u32(v1) + kSideKeepLineFlag - 0xCB0000);
                r.s32(a1, 1);
                r.u64(a2, 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                g.write<uint8_t>(r.u32(v1), uint8_t(r(a1)));
                PES6_BACK(0x9579C0, 0x957784);
                return ladderUnlessA2();
            }

            // Any other class: steer toward the carrier's own steer heading (0x951980), write it to the steer entry.
            Flow steerClass()
            {
                PES6_CALL(0x951980, 0x957884); // Pes6Ai_CarrierSteerHeading
                r.u64(a0, r(s2));
                r.u64(a1, r(v0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x957894);
                return Flow::Leave;
            }

            // The switch on the action class, in the order of the original (v1 = the last constant compared).
            Flow switchOnClass()
            {
                r.u64(a0, byteOf(kActionClass));
                auto is = [&](uint32_t k) { r.s32(v1, k); return r(a0) == r(v1); };
                if (is(65) || is(10)) return headingToAimCheck();
                if (is(6) || is(5)) return passInProgress();
                if (is(9)) return crossInProgress();
                if (is(27) || is(11)) return firstTimePlay();
                if (is(25) || is(3)) return receiverCheck();
                if (r(a0) == 0) return Flow::Next;
                if (is(1) || is(19)) return Flow::Next;
                if (is(14)) return speedWindowClass();
                if (is(2)) return pressureClass();
                if (is(64)) return Flow::Next;
                if (is(4)) return Flow::Leave; // a shot in progress: nothing to decide
                r.u64(a0, r(s2));
                return steerClass();
            }

            // ---------------------------------------------------------------------------------------------------
            // Normal possession, part 2: the per-side tick counter, the flank pick, the receiver pick, then the
            // handler of the plan and the staged-button flush.
            Flow planHandlers()
            {
                // the per-side counter 0xCB538A: counts up while non-zero, its low nibble stops at 15
                r.u64(v1, byteOf(kSide));
                tableBase(v0);
                r.s32(v0, r.u32(v0) + kSideTickCounter - 0xCB0000);
                r.s32(a1, r.u32(v0) + r.u32(v1));
                r.u64(a0, g.read<uint8_t>(r.u32(a1)));
                if (r(a0))
                {
                    r.u64(v1, r(a0) & 0xFF);
                    r.s32(v0, 15);
                    r.u64(v1, r(v1) & 0xF);
                    if (r(v1) != r(v0))
                    {
                        r.s32(v0, r.u32(a0) + 1);
                        g.write<uint8_t>(r.u32(a1), uint8_t(r(v0)));
                    }
                }

                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x950B20, 0x957B9C); // Pes6Ai_CarrierPickFlankCarryTable(p, 0)
                r.u64(a0, r(s2));
                PES6_CALL(0x957D00, 0x957BA4); // Pes6Ai_PickPassTargetFromTeamWishes(p)

                // the plan handler: the chain of compares of the original (14, 12, 3, 2, 1, then plan 0 by beqz;
                // each match jumps back to the jal of its handler)
                r.s32(v1, wordOf(kPlan));
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x957BB4, 0x957B60);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9552B0, 0x957B60); // Pes6Ai_CarrierPlan14Tick: holding the ball
                }
                else if (r.s32(v0, 12), r(v1) == r(v0))
                {
                    PES6_BACK(0x957BC0, 0x957B50);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x94A8C0, 0x957B50); // Pes6Ai_CarrierPlan12Tick
                }
                else if (r.s32(v0, 3), r(v1) == r(v0))
                {
                    PES6_BACK(0x957BCC, 0x957B40);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x942A90, 0x957B40); // Pes6Ai_CarrierPlan3Tick: all-out attack
                }
                else if (r.s32(v0, 2), r(v1) == r(v0))
                {
                    PES6_BACK(0x957BD8, 0x957B30);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x954910, 0x957B30); // Pes6Ai_CarrierPlan2Tick: cautious build-up
                }
                else if (r.s32(v0, 1), r(v1) == r(v0))
                {
                    PES6_BACK(0x957BE4, 0x957B20);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x94CD70, 0x957B20); // Pes6Ai_CarrierPlan1Tick: the main attacking plan
                }
                else if (r(v1) == 0)
                {
                    PES6_BACK(0x957BEC, 0x957B10);
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9699C0, 0x957B10); // Pes6Ai_CarrierPlan0Tick: the transition plan
                }
                else
                {
                    // unknown plan code: back to plan 0
                    r.u64(a0, r(s2));
                    PES6_BACK(0x957BF4, 0x957B74);
                    r.u64(a1, 0);
                    PES6_CALL(0x961710, 0x957B74); // Pes6Ai_SetCarrierPlan(p, 0)
                }

                // the handler left no button staged: flush now (0x965E50), and flush again with the saved word
                // when the button timer said one was pending
                r.s32(v1, wordOf(kButtons));
                if (r(v1) == 0)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x965E50, 0x957BFC);
                    PES6_BACK(0x957C04, 0x957B88);
                }
                if (r(s1) != 0)
                {
                    r.u64(a0, r(s2));
                    g.write<uint32_t>(p() + kStagedButtons, r.u32(s0));
                    PES6_CALL(0x965E50, 0x957C10);
                    PES6_BACK(0x957C18, 0x957B90);
                }
                return Flow::Leave;
            }

            // Normal possession, part 1: the queued requests, the dribble-level-0 volley steer, the button timer.
            Flow normalPossession()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0xC05170, 0x9578A8); // Pes6Ai_DispatchCarrierRequests: one answered = the tick is over
                if (r(v0))
                    return Flow::Leave;
                r.u64(v0, g.read<uint8_t>(kDribbleLevel));
                bool steerVolley = false;
                if (!(r.s(v0) > 0))
                {
                    r.u64(v1, byteOf(kActionClass));
                    r.s32(v0, 11);
                    steerVolley = (r(v1) == r(v0));
                }
                if (steerVolley)
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, r(s2));
                    PES6_CALL(0x952840, 0x9578DC); // the steer heading toward the target bearing
                    r.u64(a0, r(s2));
                    r.u64(a1, r(v0) & 0xFFFF);
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x9578EC); // Pes6Player_WriteCodeEntry(p, heading, 0)
                    return Flow::Leave;
                }

                // the button timer 0x965E60: 2 = a wait is running (staged word pending -> s1), 1 = done,
                // 0 = nothing; its answer decides whether the staged word is saved in s0/s1 for the flush
                r.u64(a0, r(s2));
                r.u64(s1, 0);
                PES6_CALL(0x965E60, 0x957A90); // Pes6Ai_CarrierButtonTimer
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 2);
                if (r(a0) == r(v1))
                {
                    r.s32(s0, wordOf(kStagedButtons));
                    if (r(s0) != 0)
                        r.s32(s1, 1);
                }
                else
                {
                    r.s32(v1, 1);
                    if (r(a0) == r(v1))
                        return Flow::Leave;
                }
                r.u64(v1, byteOf(kSide));
                return planHandlers();
            }

            Flow run()
            {
                Flow f = choosePlan();
                if (f != Flow::Next) return f;
                f = setDribbleLevel();
                if (f != Flow::Next) return f;
                f = consumePendingAction();
                if (f != Flow::Next) return f;
                f = switchOnClass();
                if (f != Flow::Next) return f;
                return normalPossession();
            }
        };

        // 0x957640. The carrier's tick.
        Result carrierTick(Guest &g)
        {
            Frame frame{g, 64, 48, 3};
            if (!frame.enter()) return Result::Declined;
            CarrierTick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x957C30);
        }


        // ================================================================================================================
        // 0xC6A440: the end of a decision of an AI player (p = his record, s0).
        constexpr uint32_t kDecision = 0x1DD;          // u8 the AI player's current decision
        constexpr uint32_t kDecisionMemory = 0x1E0;    // u32[7] +0x1E0..+0x1F8: the decision's memory
        constexpr uint32_t kDecisionStamp0 = 0x1CE;    // u16
        constexpr uint32_t kDecisionStamp1 = 0x1D0;    // u16
        constexpr uint32_t kRestartKind = 0x591F24;    // u8 the restart kind: 1, 2 or 3 (0 = open play)
        constexpr uint32_t kTeamHasNoBall = 0x591E67;  // u8[team]: non-zero = the team does not have the ball
        constexpr uint32_t kDecisionAttackShape = 8;   // stay in the attacking shape
        constexpr uint32_t kDecisionDefenceShape = 36; // stay in the defensive shape

        struct DecisionEnd
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit DecisionEnd(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t p() const { return r.u32(s0); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(p() + off); }

            // A task byte at 0xCB0000 + off holds the id of the player that does that task for the team: free it
            // when it is this player.
            void freeTaskByte(uint32_t off)
            {
                r.s32(v0, 0xCB0000);
                r.u64(v1, byteOf(0));
                r.u64(v0, g.read<uint8_t>(0xCB0000 + off));
                if (r(v1) != r(v0))
                    return;
                r.s32(v0, 0xCB0000);
                g.write<uint8_t>(r.u32(v0) + off, 0);
            }

            // The same for a task byte kept per side or per team at base + a0 (a0 = the side, loaded in the delay
            // slot of the taken branch).
            void freeTaskByteOfSide(uint32_t offFromCb0000)
            {
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + offFromCb0000);
                r.u64(v1, byteOf(0));
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.u64(v0, g.read<uint8_t>(r.u32(a0)));
                if (r(v1) == r(v0))
                    g.write<uint8_t>(r.u32(a0), 0);
            }

            // Decision 17: a list of four task bytes at 0xCB52D4; every one holding this player is freed.
            Flow freeTaskList()
            {
                r.s32(a0, 0xCB0000);
                r.u64(a1, 0);
                r.s32(a0, r.u32(a0) + 0x52A0);
                for (;;)
                {
                    r.u64(v1, g.read<uint8_t>(r.u32(a0) + 0x34));
                    r.u64(v0, byteOf(0));
                    if (r(v1) == r(v0))
                        g.write<uint8_t>(r.u32(a0) + 0x34, 0);
                    r.s32(a1, r.u32(a1) + 1);
                    r.u64(v0, r.s(a1) < 4);
                    r.s32(a0, r.u32(a0) + 1);
                    if (!r(v0))
                        return Flow::Next;
                    PES6_BACK(0xC6A728, 0xC6A70C);
                }
            }

            // Decision 29 holds two task bytes (0xCB5304, 0xCB5305): frees the first, then the second when it is his.
            Flow freeTwoTaskBytes()
            {
                r.s32(v0, 0xCB0000);
                r.u64(v1, byteOf(0));
                r.u64(v0, g.read<uint8_t>(0xCB5304));
                if (r(v1) == r(v0))
                {
                    r.s32(v0, 0xCB0000);
                    g.write<uint8_t>(r.u32(v0) + 0x5304, 0);
                    PES6_BACK(0xC6A934, 0xC6A57C);
                }
                freeTaskByte(0x5305);
                return Flow::Next;
            }

            // Step 1. The decision that ends frees the team task byte it held (the chain of the original, in order).
            Flow freeTeamTask()
            {
                r.u64(s0, r(a0));
                r.u64(v1, byteOf(kDecision));
                struct Task { uint32_t decision, off; };
                // off 0 = the special shapes below
                static const Task tasks[] = {
                    {53, 0x52A5}, {16, 0},      {50, 0x52AD}, {52, 0x52AF}, {47, 0x52A7}, {31, 0x52B5}, {17, 0},
                    {15, 0},      {13, 0x52B4}, {51, 0x52AE}, {23, 0x52AC}, {22, 0x52AA}, {28, 0x52AB}, {20, 0x52A4},
                    {19, 0x52BD}, {11, 0x5303}, {10, 0x5302}, {9, 0x5301},  {29, 0},      {45, 0x52BE},
                };
                for (const Task &t : tasks)
                {
                    r.s32(v0, t.decision);
                    if (r(v1) != r(v0))
                        continue;
                    switch (t.decision)
                    {
                    case 16: // one byte per side at 0xCB52B0 + side
                        r.u64(a0, byteOf(0x13));
                        freeTaskByteOfSide(0x52B0);
                        return Flow::Next;
                    case 15: // one byte per side at 0xCB5309 + side
                        r.u64(a0, byteOf(0x13));
                        freeTaskByteOfSide(0x5309);
                        return Flow::Next;
                    case 17: return freeTaskList();
                    case 29: return freeTwoTaskBytes();
                    default: freeTaskByte(t.off); return Flow::Next;
                    }
                }
                return Flow::Next; // not a decision with a team task
            }

            // Step 2. Clear the decision memory.
            Flow clearDecisionMemory()
            {
                g.write<uint32_t>(p() + kDecisionMemory, 0);
                r.u64(a0, r(s0));
                for (uint32_t off = kDecisionMemory + 4; off <= kDecisionMemory + 0x18; off += 4)
                    g.write<uint32_t>(p() + off, 0);
                g.write<uint16_t>(p() + kDecisionStamp0, 0);
                g.write<uint16_t>(p() + kDecisionStamp1, 0);
                PES6_CALL(0x90BA30, 0xC6A81C);
                return Flow::Next;
            }

            // Step 3. Pick the next decision: after a restart the restart decisions (restart kind 1 -> 2, 2 -> 3,
            // 3 -> 1, through 0x9832C0(p, decision)); in open play the attacking shape 8 for the team with the ball,
            // the defensive shape 36 for the other (plus the cover job 0xC230D0 when the decision that ended was 13,
            // 33, 23, 22 or 18).
            Flow chooseNextDecision()
            {
                r.s32(v0, 0x590000);
                r.s32(a1, 2);
                r.u64(v1, g.read<uint8_t>(kRestartKind));
                if (r(v1) == r(a1))
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 3);
                    PES6_CALL(0x9832C0, 0xC6A878); // Pes6Ai_SetDecision(p, 3)
                    return Flow::Leave;
                }
                r.s32(v0, 3);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 1);
                    PES6_CALL(0x9832C0, 0xC6A868); // Pes6Ai_SetDecision(p, 1)
                    return Flow::Leave;
                }
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(0x9832C0, 0xC6A858); // Pes6Ai_SetDecision(p, 2): a1 still holds 2
                    return Flow::Leave;
                }
                r.u64(v1, byteOf(0x12));
                r.s32(v0, 0x590000);
                r.s32(v0, r.u32(v0) + kTeamHasNoBall - 0x590000);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, kDecisionAttackShape);
                    PES6_CALL(0x9832C0, 0xC6A944); // his team has the ball: decision 8
                    return Flow::Leave;
                }
                r.u64(v1, byteOf(kDecision));
                r.s32(v0, 46);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, kDecisionDefenceShape);
                    PES6_CALL(0x9832C0, 0xC6A910);
                    return Flow::Leave;
                }
                static const uint32_t coverDecisions[] = {13, 33, 23, 22, 18};
                for (uint32_t d : coverDecisions)
                {
                    r.s32(v0, d);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a0, r(s0));
                        r.s32(a1, kDecisionDefenceShape);
                        PES6_CALL(0x9832C0, 0xC6A8F8);
                        r.u64(a0, r(s0));
                        PES6_CALL(0xC230D0, 0xC6A900); // the cover job of the ended decision
                        return Flow::Leave;
                    }
                }
                r.u64(a0, r(s0));
                r.s32(a1, kDecisionDefenceShape);
                PES6_CALL(0x9832C0, 0xC6A920); // his team does not have the ball: decision 36
                return Flow::Leave;
            }

            Flow run()
            {
                Flow f = freeTeamTask();
                if (f != Flow::Next) return f;
                f = clearDecisionMemory();
                if (f != Flow::Next) return f;
                return chooseNextDecision();
            }
        };

        // 0xC6A440. The end-of-decision choice.
        Result decisionEnd(Guest &g)
        {
            Frame frame{g, 32, 16, 1};
            if (!frame.enter()) return Result::Declined;
            DecisionEnd step(g);
            if (step.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC6A954);
        }
    }

    void addCarrierTickRewrites()
    {
        auto add1 = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{.name = name, .group = "ctx", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        add1("Pes6Ai_CarrierTick", 0x957640, carrierTick);
        add1("Pes6Ai_EndDecisionChooseNext", 0xC6A440, decisionEnd);
    }
}
