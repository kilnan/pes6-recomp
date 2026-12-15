// The ball carrier's plan 3 tick ("all-out attack"), 0x942A90 (game.ovl).
//
// Plan 3 is chosen by the plan chooser 0x960450 and entered from plan 2 in team phase 4 (all-out attack: plan 2 calls
// 0x961710(p, 3)); the carrier's tick 0x957640 runs it through the +0x1E0 dispatch (docs/GAME_AI.md section 16). It is
// the plan with the most pass / shot button constants and, like the other long plans, a state machine on the player's
// stage word +0x1E4 (0 = just started). Every tick:
//   1. the aim is snapped to a free 45 degree sector (0x967760, s0);
//   2. a fresh plan (stage 0) asks the shoot decision whether to open with the break-out (stage 3, a shot is on) or
//      with the look-around (stage 1); a side that leads by exactly one goal late in the match starts the run to the
//      corner (stage 16); the stage timer is loaded;
//   3. the gate 0x941E90 may end the tick (it can switch the plan back itself);
//   4. the side's carry flag is cleared and s1 = the heading across the pitch to the centre line is measured;
//   5. a jump table (0xCA9800, 17 words, indexed by the stage) leads to the code of the stage.
//
//   stage 1        look-around: the action chooser, a pass dice, the build-up pass ladder, a shot attempt, a cross from
//                  the flank, a pass option, the keeper duel; then a shoot decision (-> stage 3), a pending pass event
//                  for the receiver along his aim, and the carry-heading step;
//   stage 2, 5     re-assessment: from team phase 3 up, dice on the squad ratings move him to stage 9 or 11; else the
//                  turn-back (stage 2 -> 12, stage 5 -> 13);
//   stage 12, 13   turn-back: the heading is the reversed aim; a shot when the stage timer ran out and the 6 m cone
//                  is blocked, an event record, or a pass to a mate behind him;
//   stage 3        break-out: the action chooser, then the heading from the side's direction lists, the decision to run
//                  on (-> stage 4 / 7) or to kick / pass by request;
//   stage 4        release: a pass option, a pending pass event for a far-away receiver, or an event record, and the
//                  steer along his body heading;
//   stage 7        the drive-forward test 0x9636A0 and the event record kind 4; stage 8 does nothing;
//   stage 9        the opposing first man is the problem: break out (3), release (4), walk round him, sidestep (14);
//   stage 11       a pass to a mate behind him (event 16 / kind 4), else back to stage 9;
//   stage 14, 15   sidestep: a heading 90 degrees off the nearest cardinal direction, held for three periods;
//   stage 16       run to the corner flag to waste time, stopping when he is there;
//   stage 0, 6, 10 (and above 16)  the carry-heading step: 0x942340 chooses the run heading, the open-lane test and the
//                  steer 0x96D0A0 follow.
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared, so 0x100000 is (4 m)^2), hex offsets. The function
// is resumable: every call goes through the table with its own original call site (PES6_CALL) and every backward
// branch of the original, taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume label: the
// original jumps back to an earlier label there, the structured code continues with the step that starts at it. The
// jump of the stage table is read from guest RAM as the original does; a table with an entry that is not one of the
// 13 known labels is declined before anything is touched. All registers (including the 128-bit halves, kept by the
// 64-bit setters), HI/LO, the FPU registers and FCR31 are left as the original leaves them, because the callees read
// the arguments and the game's later code can see the scratch registers.
//
// One path of the original is unreachable and not written: the result of 0x942340 is masked to a byte before it is
// compared with 0xFFFF, so the branch "result == 0xFFFF" (which would run 0x940D30, 0x941BE0 and 0x951980) never
// happens.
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
            // c.lt.s and friends: the FPU condition bit of FCR31
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The 144-byte frame: ra at +0x70, s5..s0 below it (128 bit each), f21 at +4, f20 at +0.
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

        // What a step of the decision tells the tick to do next.
        enum class Flow
        {
            Next,    // nothing decided here: go on with the next step
            Leave,   // the tick is over (an action was posted, a plan or stage changed, or nothing more to try)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // divu / div as the recompiled code leaves HI and LO
        void divide(R5900Context *c, int32_t dividend, int32_t divisor)
        {
            if (divisor != 0)
            {
                if (divisor == -1 && dividend == INT32_MIN)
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
            else
            {
                c->lo = dividend < 0 ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 the player's match id
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kActionClass = 0x16;    // u8 what the player is doing (0 = nothing special, 2, 64 ...)
        constexpr uint32_t kSpeed = 0x1C;          // s32 his speed
        constexpr uint32_t kBodyHeading = 0x26;    // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kHeldTicks = 0x5C;      // u8 how long the ball has been at his feet
        constexpr uint32_t kButtonsHeld = 0xB0;    // u32 buttons held
        constexpr uint32_t kButtonsPress = 0xB4;   // u32 buttons pressed this tick
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kRunBearing = 0x118;    // u16 the bearing of his own run target
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kBearingByPlayer = 0x128;   // u16[id]: bearing from this player to player id
        constexpr uint32_t kDistance2ByPlayer = 0x158; // u32[id]: squared distance to player id
        constexpr uint32_t kStage = 0x1E4;         // u32 stage of the plan
        constexpr uint32_t kStagedButtons = 0x1EC; // u32 buttons staged for the next press
        constexpr uint32_t kStageCountdown = 0x1F0; // u32
        constexpr uint32_t kStageTimer = 0x1F4;    // u32 countdown refilled from kStageTimerReload at start

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallOwner = 0x591E4C;        // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kFirstManBySide = 0x591E4F;   // u8 per side (stride 2): the id of the side's first man
        constexpr uint32_t kPlayerRecords = 0x58E5B0;    // + 576 * (id % 23): the match player records
        constexpr uint32_t kStageTimerPeriod = 0x5926E2; // u8 one period of the sidestep timer (a frames-to-ticks entry)
        constexpr uint32_t kStageTimerReload = 0x5926FC; // u8
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot: squad record
        constexpr uint32_t kPhase = 0xCB5382;            // u8 the team's play phase (0..5)
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]: per-side flag
        constexpr uint32_t kSideSavedHeading = 0xCB5386; // u16[side]: the side's saved carry heading
        constexpr uint32_t kSideCarryFlag = 0xCB5394;    // u8[side]: cleared at the start of every tick
        constexpr uint32_t kSideReceiver = 0xCB5368;     // u32[side]: id of the chosen receiver (255 = none)
        constexpr uint32_t kSideRunByte = 0xCB56BA;      // u8[side]: the high byte of the sidestep heading
        constexpr uint32_t kHeadingThreshold = 0xCA9960; // u8[]: thresholds of the list scans
        constexpr uint32_t kStageJumpTable = 0xCA9800;   // u32[17] code addresses of the stages
        constexpr int32_t kBallObjectPtr = -32252;       // gp-relative: pointer to the ball object
        // the side's direction lists scanned by 0x952FE0 (z > 0 first): side 0 / side 1
        constexpr uint32_t kListBreakOutZPosSide0 = 0xCB5423, kListBreakOutZPosSide1 = 0xCB5435;
        constexpr uint32_t kListBreakOutZNegSide0 = 0xCB541A, kListBreakOutZNegSide1 = 0xCB542C;
        constexpr uint32_t kListRunZPos = 0xCB543E, kListRunZNeg = 0xCB5447;

        constexpr uint32_t kNoHeading = 0xFFFF;          // "no heading found"
        // headings (value * 360 / 65536 degrees)
        constexpr uint32_t kDeg22 = 4096, kDeg45 = 8192, kDeg67 = 12288, kDeg90 = 16384, kDeg180 = 0x8000;
        // squared distances, (metres * 256)^2
        constexpr uint32_t kDist2m = 0x40000, kDist3m = 0x90000, kDist4m = 0x100000, kDist5m = 0x190000, kDist6m = 0x240000,
                           kDist7m = 0x310000, kDist16m = 0x1000000;
        // positions (floats as the original builds them with lui / ori: value / 256 m)
        constexpr uint32_t kFOneMetre = 0x43800000;      // 256 = 1 m
        constexpr uint32_t kFFourMetres = 0x44800000;    // 1024 = 4 m
        constexpr uint32_t kFAcross9m = 0x45128000;      // 2344 = 9.2 m
        constexpr uint32_t kFAcross20m = 0x45A14000;     // 5160 = 20.2 m
        constexpr uint32_t kFTouchline30m = 0x45F0C800;  // 7705 = 30.1 m
        constexpr uint32_t kFAlong32m = 0x46006400;      // 8217 = 32.1 m
        constexpr uint32_t kFAlong36m = 0x46106400;      // 9241 = 36.1 m
        constexpr uint32_t kFAlong45m = 0x46346400;      // 11545 = 45.1 m
        constexpr uint32_t kFAlong48m = 0x46426400;      // 12441 = 48.6 m
        constexpr uint32_t kFAlong50m = 0x46466400;      // 12697 = 49.6 m
        constexpr uint32_t kFGoalLine = 0x46506400;      // 13337 = 52.1 m
        constexpr uint32_t kFAimDepth = 0x46066400;      // 8601 = 33.6 m
        constexpr uint32_t kFTwo = 0x40000000;           // 2.0
        // the stages of the plan (+0x1E4)
        constexpr uint32_t kStageLook = 1, kStageBreakOut = 3, kStageRelease = 4, kStageDrive = 7, kStageMarked = 9,
                           kStageMateRequest = 11, kStageTurnBackA = 12, kStageTurnBackB = 13, kStageSidestep = 14,
                           kStageSidestepHold = 15, kStageRunToCorner = 16;

        struct Plan3Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan3Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s2); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint8_t side() const { return byteOf(kSide); }

            // mtc1 / mfc1: the raw bits between a GPR and an FPU register
            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }
            uint32_t fromFpu(int n) const
            {
                uint32_t bits;
                std::memcpy(&bits, &c->f[n], sizeof(bits));
                return bits;
            }

            // lwc1 f0, off(s2); abs.s f1, f0; lui/ori v0, bits; mtc1 v0, f0; c.lt.s (or c.le.s) f1, f0: is the player
            // within |value| < limit on that axis? Leaves v0 = the limit's bits, f0 = the limit, f1 = |value|.
            bool absBelow(uint32_t off, uint32_t limitBits, bool orEqual = false)
            {
                c->f[0] = floatOf(off);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, limitBits);
                toFpu(0, limitBits);
                return r.compare(orEqual ? FPU_C_OLE_S(c->f[1], c->f[0]) : FPU_C_OLT_S(c->f[1], c->f[0]));
            }

            // lwc1 f1, posZ; mtc1 zero, f0; c.lt.s f1, f0; v0 = -1 when he is on the negative side across the pitch, else 1
            bool acrossSide()
            {
                c->f[1] = floatOf(kPosZ);
                toFpu(0, 0);
                const bool negative = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.s32(v0, negative ? uint32_t(-1) : 1u);
                return negative;
            }

            // The squad record of the carrier, 0x592980 + 26880 * team + 840 * slot, built with the original's shifts.
            // Leaves teamReg = 105 * team, baseReg = the table, v1 = the team's rows, v0 = 840 * slot and outReg = the
            // record (v0 itself when outReg is v0).
            uint32_t squadRecord(int teamReg, int baseReg, int outReg)
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(teamReg, team * 105);
                r.s32(baseReg, kSquadTable);
                r.s32(v1, kSquadTable + team * 26880);
                r.s32(v0, slot * 840);
                r.s32(outReg, r.u32(v0) + r.u32(v1));
                return r.u32(outReg);
            }

            // The original's inline "player record of an id": the slot is 1 for id 255, else id % 23 (the division leaves
            // HI / LO), the record is 0x58E5B0 + 576 * slot. Leaves a0 = the record, v1 = 576 * slot, v0 = the table;
            // `v0Holds255` tells that the original compares with v1 (= 255) instead of loading 255 into v0.
            uint32_t recordOfId(int idReg, bool v0Holds255 = false)
            {
                bool isNone;
                if (v0Holds255)
                    isNone = r(idReg) == r(v1);
                else
                {
                    r.s32(v0, 255);
                    isNone = r(idReg) == r(v0);
                }
                if (isNone)
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(idReg)), 23);
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, kPlayerRecords);
                r.s32(v1, r.u32(v1) << 6);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                return r.u32(a0);
            }

            // -------------------------------------------------------------------------------------------------
            // Step 1. A plan that has just started (stage 0): with the shoot decision (0x941FE0) he starts at the
            // break-out stage, otherwise at the look-around; with the lead by one goal late in the match he goes to the
            // corner instead (stage 16). Then the stage timer is loaded. Returns Next to go on with the tick.
            Flow beginStage()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x941FE0, 0x942AD0); // Pes6Ai_CarrierShootDecision
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageBreakOut);
                    PES6_CALL(0x960F50, 0x942AE4); // Pes6Player_BindSlotIndex(p, stage)
                    r.u64(a0, r(s2));              // delay slot of the jump to the next call
                }
                else
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x942AF8);
                    r.u64(a0, r(s2));
                }
                PES6_CALL(0x990AD0, 0x942B04); // Pes6Ai_LeadByOneLateGame
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageRunToCorner);
                    PES6_CALL(0x960F50, 0x942B3C);
                    PES6_BACK(0x942B44, 0x942B14);
                }
                r.u64(v0, g.read<uint8_t>(kStageTimerReload));
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return Flow::Next;
            }

            // -------------------------------------------------------------------------------------------------
            // The carry-heading step: the default of the stage table (stage 0, 6, 10 and anything above 16) and the way
            // out of several stages. 0x942340 chooses the heading to run along (0 = stored in the side's saved heading,
            // 1 = already handled, other = none); without one the heading comes from the fallback ladder; the heading is
            // then eased toward the body's direction when he is running across the pitch, and the open-lane test decides
            // between a kick, a pass-or-kick and the steer.
            Flow carryHeadingStep() // 0x9439DC
            {
                r.u64(v0, kNoHeading);
                return chooseCarryHeading();
            }

            Flow chooseCarryHeading() // 0x9439E0
            {
                r.u64(a0, r(s2));
                r.u64(s1, r(v0) & 0xFFFF); // delay slot: "no heading yet"
                PES6_CALL(0x942340, 0x9439E4); // Pes6Ai_CarrierChooseCarryHeading
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 1);
                if (r(a0) == r(v1))
                    return Flow::Leave; // 0x94C850 already handled the carry
                r.u64(v0, kNoHeading);  // (the original compares the byte with 0xFFFF: never equal)
                if (r(a0) == 0)
                {
                    // heading stored: take the side's saved heading
                    r.u64(v1, side());
                    r.s32(v0, kSideSavedHeading);
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(s1, g.read<uint16_t>(r.u32(v0)));
                }
                r.u64(v1, r(s1) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                    return noHeadingFallback();
                return easeHeadingTowardBody();
            }

            // Running across the pitch (class not 2, within 30.1 m of the centre line across, within 48.6 m along) with
            // the heading between 90 and 126 degrees off his body: the heading is eased to at most 90 degrees away.
            Flow easeHeadingTowardBody() // 0x943A60
            {
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 2);
                if (r(v1) != r(v0) && absBelow(kPosZ, kFTouchline30m) && absBelow(kPosX, kFAlong48m))
                {
                    r.u64(a0, halfOf(kBodyHeading));
                    r.u64(a1, r(s1));
                    PES6_CALL(0x9B3070, 0x943ABC); // Pes6Heading_Distance(body, heading)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 20481);
                    if (!r(at))
                    {
                        r.u64(at, r.s(v0) < 28672);
                        if (r(at))
                        {
                            r.u64(a1, halfOf(kBodyHeading));
                            r.u64(a0, r(s1));
                            r.s32(a2, kDeg90);
                            PES6_CALL(0x9B32D0, 0x943AE8); // Pes6Heading_TurnToward(heading, body, 90 deg)
                            r.u64(s1, r(v0) & 0xFFFF);
                        }
                    }
                }
                return openLaneTest();
            }

            // 0x906200(p, 0) tells whether the way is open; when it is not (or when the open-lane checks fail) the
            // result v0 = 0 leads to the pass-or-kick step, otherwise v0 = 1 sends him to a kind-4 event record first.
            Flow openLaneTest() // 0x943AF4
            {
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x906200, 0x943AF8);
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x9448E8, 0x943BE0);
                    return afterOpenLaneTest();
                }
                // facing across the pitch toward the centre line (within 101 degrees)?
                acrossSide();
                r.u64(a0, halfOf(kBodyHeading));
                r.s32(v1, r.u32(v0) << 14);
                r.s32(v0, kDeg180);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(0x9B3070, 0x943B40); // Pes6Heading_Distance(body, across)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 18433);
                if (r(at))
                {
                    // and the heading within 135 degrees of the across direction, and driving forward is on
                    acrossSide();
                    r.s32(v1, r.u32(v0) << 14);
                    r.u64(a0, r(s1));
                    r.s32(v0, kDeg180);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B3070, 0x943B8C);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 24576);
                    if (!r(v0))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, 1);
                        PES6_CALL(0x963CF0, 0x943BA8); // Pes6Ai_CarrierDriveForwardTest(p, 1)
                        if (r(v0))
                        {
                            r.u64(v0, 1);
                            return afterOpenLaneTest();
                        }
                    }
                }
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x943BC4); // Pes6Heading_Distance(body, target bearing)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kDeg90);
                if (!r(at))
                    return keepWhenSquadAllows();
                return openLaneFalse();
            }

            Flow openLaneFalse() // 0x943BDC
            {
                r.u64(v0, 0);
                return afterOpenLaneTest();
            }

            // The body is not within 90 degrees of the target bearing: a record of the squad (+0x84 bits 3..5 below 7,
            // bit 0 of +0x68, the side of the pitch he is on against the side's flag) decides whether v0 = 1.
            Flow keepWhenSquadAllows() // 0x9448F0
            {
                r.u64(a0, r(s2));
                r.s32(a1, kDist2m);
                PES6_CALL(0x9909D0, 0x9448F4); // Pes6Ai_MinIndexedWordBelow(p, 2 m)
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                {
                    PES6_BACK(0x944900, 0x943BDC);
                    return openLaneFalse();
                }
                // the squad record (team a2, base a1, rows a0)
                {
                    const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                    r.s32(a2, team * 105);
                    r.s32(a1, kSquadTable);
                    r.s32(v1, slot * 840);
                    r.s32(a0, kSquadTable + team * 26880);
                    r.s32(a0, r.u32(v1) + r.u32(a0));
                }
                r.u64(v1, g.read<uint8_t>(r.u32(a0) + 132));
                r.u64(v1, r(v1) << 58);
                r.u64(v1, r(v1) >> 61);
                r.u64(at, r.s(v1) < 7);
                r.u64(v0, 0);
                if (!r(at))
                {
                    r.u64(v0, 1);
                    PES6_BACK(0x944A0C, 0x9449F0);
                }
                else
                {
                    r.u64(v1, g.read<uint8_t>(r.u32(a0) + 104));
                    r.u64(v1, r(v1) & 1);
                    r.u64(v1, r(v1) & 1);
                    if (!r(v1))
                    {
                        r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        toFpu(2, r.u32(v1));
                        c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(2)));
                        c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                        if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0]))) // z * direction > 0
                            r.u64(v0, 1);
                    }
                    else
                    {
                        r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        toFpu(2, r.u32(v1));
                        c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(2)));
                        c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))) // z * direction < 0
                            r.u64(v0, 1);
                    }
                    r.u64(a0, side());
                    r.s32(v1, kSideBlockFlag);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                    if (r(v1))
                        r.u64(v0, r(v0) ^ 1);
                }
                if (r(v0))
                {
                    PES6_BACK(0x9449F0, 0x943BDC);
                    return openLaneFalse();
                }
                r.u64(a0, r(s2));
                r.s32(a1, 7);
                PES6_CALL(0xC04AD0, 0x9449FC); // Pes6Ai_QueueCarrierRequest(p, 7)
                r.u64(v0, 1);
                PES6_BACK(0x944A04, 0x943BE0);
                return afterOpenLaneTest();
            }

            // v0 says what the open-lane test found: 1 = a kind-4 event record is posted and the tick ends; 0 = the
            // heading is checked by the shot-or-cross test (0x95BB00), a kick request goes out when it is more than 157.5
            // degrees behind his body, and the heading steers him.
            Flow afterOpenLaneTest() // 0x943BE0
            {
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 4);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x944A1C); // Pes6Match_FindOrAddEventRecord(p, 4, 255)
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                PES6_CALL(0x95BB00, 0x943BEC); // Pes6Ai_CarrierShotOrCrossCheck(p, heading)
                if (r(v0))
                    return Flow::Leave;
                r.u64(s0, r(s1) & 0xFFFF);
                r.u64(v1, kNoHeading);
                if (r(s0) == r(v1))
                    return Flow::Leave; // no heading at all
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(s1));
                PES6_CALL(0x9B3070, 0x943C10); // Pes6Heading_Distance(body, heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 28673);
                if (!r(at)) // the heading is behind him (over 157.5 degrees): kick toward it
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 1);
                    r.u64(a2, r(s1));
                    PES6_CALL(0xC04F80, 0x943C30); // Pes6Ai_PostKickRequest(p, 1, heading)
                    r.u64(a0, r(s2));
                    r.s32(a1, 4);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x943C40);
                }
                return steerAlongHeading();
            }

            // The carry steer. In his own half of the record kind (0x9630A0), with the side's carry flag clear, within
            // 30.1 m of the centre line, facing the heading exactly and with nobody within 3 m (0x9909D0), the heading
            // is eased toward the bearing the opposing first man has on him (at most 45 degrees); then he steers.
            Flow steerAlongHeading() // 0x943C48
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x9630A0, 0x943C48); // Pes6Player_ByteAt16IsKind3Or25
                if (r(v0))
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideCarryFlag);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0) && absBelow(kPosZ, kFTouchline30m))
                    {
                        r.u64(v0, halfOf(kBodyHeading));
                        if (r(s0) == r(v0))
                        {
                            r.u64(a0, r(s2));
                            r.s32(a1, kDist3m);
                            PES6_CALL(0x9909D0, 0x943CA8); // Pes6Ai_MinIndexedWordBelow(p, 3 m)
                            if (r(v0))
                            {
                                // the opposing side's first man (id -> slot), the bearing from him to this player
                                r.u64(a0, side());
                                r.s32(v1, kFirstManBySide);
                                r.s32(v0, 255);
                                r.u64(a0, r(a0) ^ 1);
                                r.s32(a0, r.u32(a0) << 1);
                                r.s32(v1, r.u32(v1) + r.u32(a0));
                                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                                if (r(v1) == r(v0))
                                    r.s32(v1, 1);
                                else
                                {
                                    r.s32(v0, 23);
                                    divide(c, int32_t(r.u32(v1)), 23);
                                    r.u64(v1, c->hi);
                                }
                                r.s32(v0, r.u32(v1) << 3);
                                r.u64(a1, r(s1));
                                r.s32(v0, r.u32(v0) + r.u32(v1));
                                r.s32(a0, r.u32(v0) << 6);
                                r.s32(v1, kPlayerRecords);
                                r.u64(v0, byteOf(kId));
                                r.s32(v1, r.u32(v1) + r.u32(a0));
                                r.s32(v0, r.u32(v0) << 1);
                                r.s32(v0, r.u32(v0) + r.u32(v1));
                                r.u64(a0, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                                r.s32(a2, kDeg45);
                                PES6_CALL(0x9B32D0, 0x943D24); // Pes6Heading_TurnToward(bearing, heading, 45 deg)
                                r.u64(s1, r(v0) & 0xFFFF);
                            }
                        }
                    }
                }
                r.u64(v1, side());
                r.s32(v0, kSideCarryFlag);
                r.u64(a1, r(s1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                r.u64(a0, r(s2));
                PES6_CALL(0x96D0A0, 0x943D48); // Pes6Player_WriteCodeEntry(p, heading, carry flag): the steer
                return Flow::Leave;
            }

            // No heading came out of 0x942340: pass along his run bearing (power 80, 78.75 degrees); else the heading
            // toward the centre spot turned toward his aim (up to 90 degrees), taken when a 6 m cone is free; else the
            // same turned by 45 degrees (when he is within 48.6 m along), else the best bucket of 0x952760. The chosen
            // heading goes back to the open-lane test.
            Flow noHeadingFallback() // 0x944818
            {
                r.u64(a1, halfOf(kRunBearing));
                r.u64(a0, r(s2));
                r.s32(a2, 80);
                r.s32(a3, 14336);
                PES6_CALL(0x949020, 0x944824); // Pes6Ai_TryPassAlongHeading(p, run bearing, 80, 78.75 deg)
                if (r(v0))
                    return Flow::Leave;
                toFpu(12, 0);
                r.u64(a0, r(s2));
                c->f[13] = FPU_MOV_S(c->f[12]);
                PES6_CALL(0x9B3480, 0x94483C); // Pes6Player_AngleTo(p, 0, 0): the centre spot
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(a2, kDeg90);
                PES6_CALL(0x9B32D0, 0x94484C); // Pes6Heading_TurnToward(centre, aim, 90 deg)
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.s32(a2, 7168);
                r.s32(a3, kDist6m);
                PES6_CALL(0x952420, 0x944864); // Pes6Ai_IsConeClear(p, heading, 39.4 deg, 6 m)
                if (r(v0))
                {
                    r.u64(s1, r(s0) & 0xFFFF);
                    PES6_BACK(0x944874, 0x943AF4);
                    return openLaneTest();
                }
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s0));
                r.s32(a2, kDeg45);
                PES6_CALL(0x9B32D0, 0x944884);
                r.u64(s0, r(v0) & 0xFFFF);
                if (absBelow(kPosX, kFAlong48m))
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s0));
                    r.s32(a2, 7168);
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x9448C0);
                    if (r(v0))
                    {
                        r.u64(s1, r(s0) & 0xFFFF);
                        PES6_BACK(0x9448D0, 0x943AF4);
                        return openLaneTest();
                    }
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x952760, 0x9448D8); // Pes6Ai_ScanBucketsForBestDistance(p)
                r.u64(s1, r(v0) & 0xFFFF);
                PES6_BACK(0x9448E0, 0x943AF4);
                return openLaneTest();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 1, the look-around. The action chooser may shoot or pass at once.
            Flow stageLook() // 0x942B9C
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x95BCD0, 0x942B9C); // Pes6Ai_CarrierChooseAction
                if (r(v0))
                    return Flow::Leave;
                return lookAround();
            }

            // The chooser had nothing: the per-tick pass dice, in the middle of the pitch (|z| < 20.2 m) the build-up
            // pass ladder, then a shot, a cross from the flank, the pass option 3 and the keeper duel; each one that acts
            // ends the tick. With the ball at his feet and the body 22.5 degrees from straight across he goes to stage 4.
            // A shoot decision starts the break-out (stage 3); a shot chance, or no receiver along his aim, leads to the
            // carry-heading step; a receiver gets a pending pass event.
            Flow lookAround() // 0x943D58
            {
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x95C5E0, 0x943D5C); // Pes6Ai_CarrierTryPassToMate(p, 0)
                if (r(v0))
                    return Flow::Leave;
                if (absBelow(kPosZ, kFAcross20m))
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x95EBD0, 0x943D90); // Pes6Ai_CarrierPassAlongHeadings
                    if (r(v0))
                        return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.s32(a1, g.sp() + 140);
                PES6_CALL(0x940D30, 0x943DA4); // Pes6Ai_CarrierShotAttempt(p, &chance)
                if (r(v0))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                PES6_CALL(0x941BE0, 0x943DBC); // Pes6Ai_CrossFromFlank
                if (r(v0))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                r.s32(a1, 3);
                PES6_CALL(0x95B000, 0x943DD0); // Pes6Ai_TryPassOption(p, 3)
                if (r(v0))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                PES6_CALL(0x966280, 0x943DE0); // Pes6Ai_KeeperDuelEvent
                if (r(v0))
                    return Flow::Leave;
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (r(v0)) // somebody has the ball: is the body nearly straight across the pitch?
                {
                    acrossSide();
                    r.u64(a0, halfOf(kBodyHeading));
                    r.s32(v0, r.u32(v0) << 14);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B3070, 0x943E2C); // Pes6Heading_Distance(body, +-90 deg)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kDeg22);
                    if (r(at))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, kStageRelease);
                        PES6_CALL(0x960F50, 0x943E48);
                        return Flow::Leave;
                    }
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x941FE0, 0x943E58); // Pes6Ai_CarrierShootDecision
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageBreakOut);
                    PES6_CALL(0x960F50, 0x943F00);
                    r.u64(v1, g.read<uint8_t>(kStageTimerReload));
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v1));
                    return Flow::Leave;
                }
                r.s32(v0, g.read<uint32_t>(g.sp() + 140)); // the chance the shot attempt stored
                if (r(v0))
                {
                    PES6_BACK(0x943E6C, 0x9439DC);
                    return carryHeadingStep();
                }
                // a receiver along his aim (power 50, 67.5 degrees)
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 50);
                r.s32(a3, kDeg67);
                PES6_CALL(0x949160, 0x943E80); // Pes6Ai_SelectPassTargetInCone(p, aim, 50, 67.5 deg) -> id or 255
                r.u64(s0, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(s0) == r(v0))
                {
                    PES6_BACK(0x943E90, 0x9439DC);
                    return carryHeadingStep();
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.s32(a2, 16);
                r.s32(a3, 2);
                PES6_CALL(0x961C80, 0x943EA4); // Pes6Player_SetPendingEvent(p, receiver, 16, 2)
                recordOfId(s0);
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x943EEC); // Pes6Match_FindOrAddEventRecord(receiver record, 4, 255)
                r.u64(v0, kNoHeading);
                PES6_BACK(0x943EF4, 0x9439E0);
                return chooseCarryHeading();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 2 and 5, the re-assessment. From team phase 3 up: a flag of the squad record (+0x78 bit 7), or a
            // dice of 50 + random(30) below his rescaled dribble rating (+0x72), or 70 + random(30) below his rescaled
            // attack rating (+0x81), hands the ball to stage 9. Then the open-play dice.
            Flow stageReassess() // 0x942BB4
            {
                r.u64(v0, g.read<uint8_t>(kPhase));
                r.u64(v0, r.s(v0) < 3);
                if (!r(v0))
                {
                    const uint32_t record = squadRecord(a1, a0, s0);
                    r.u64(v0, g.read<uint8_t>(record + 120));
                    r.u64(v0, r(v0) << 56);
                    r.u64(v0, r(v0) >> 63); // bit 7 of the flag byte
                    if (r(v0))
                        return switchToMarked();
                    r.s32(a0, 30);
                    PES6_CALL(0xBBB8C0, 0x942C1C); // Pes6Random_Below(30)
                    r.u64(v1, g.read<uint8_t>(r.u32(s0) + 114));
                    r.s32(a1, 40);
                    r.s32(s0, r.u32(v0) + 50);
                    r.u64(a0, r(v1) & 0x7F);
                    PES6_CALL(0x288670, 0x942C30); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                    r.u64(v0, r.s(s0) < r.s(v0));
                    if (r(v0))
                        return switchToMarked();
                    r.s32(a0, 30);
                    PES6_CALL(0xBBB8C0, 0x942C44);
                    r.s32(s0, r.u32(v0) + 70);
                    r.s32(a1, 40);
                    const uint32_t record2 = squadRecord(a2, a0, v0);
                    r.u64(v0, g.read<uint8_t>(record2 + 129));
                    r.u64(a0, r(v0) & 0x7F);
                    PES6_CALL(0x288670, 0x942C98);
                    r.u64(v0, r.s(s0) < r.s(v0));
                    if (r(v0))
                        return switchToMarked();
                }
                return reassessOpenPlay();
            }

            Flow switchToMarked() // 0x943F18: stage 9
            {
                r.u64(a0, r(s2));
                r.s32(a1, kStageMarked);
                PES6_CALL(0x960F50, 0x943F1C);
                return Flow::Leave;
            }

            Flow switchToMateRequest() // 0x943F2C: stage 11
            {
                r.u64(a0, r(s2));
                r.s32(a1, kStageMateRequest);
                PES6_CALL(0x960F50, 0x943F30);
                return Flow::Leave;
            }

            // Phase 2 and up, and not in action class 2: a die of random(8) against bits 3..5 of the squad record
            // byte +0x84 hands over to stage 11; then random(100) against his rescaled attack rating does too.
            Flow reassessOpenPlay() // 0x942CAC
            {
                r.u64(v0, g.read<uint8_t>(kPhase));
                r.u64(v0, r.s(v0) < 2);
                if (!r(v0))
                {
                    r.u64(v1, byteOf(kActionClass));
                    r.s32(v0, 2);
                    if (r(v1) != r(v0))
                    {
                        r.s32(a0, 8);
                        const uint32_t record = squadRecord(a2, a1, v0);
                        r.u64(v0, g.read<uint8_t>(record + 132));
                        r.u64(v0, r(v0) << 58);
                        r.u64(s0, r(v0) >> 61);
                        PES6_CALL(0xBBB8C0, 0x942D1C); // Pes6Random_Below(8)
                        r.u64(v0, r.s(s0) < r.s(v0));
                        if (r(v0))
                            return switchToMateRequest();
                        r.s32(a1, 40);
                        const uint32_t record2 = squadRecord(a2, a0, v0);
                        r.u64(v0, g.read<uint8_t>(record2 + 129));
                        r.u64(a0, r(v0) & 0x7F);
                        PES6_CALL(0x288670, 0x942D78);
                        r.u64(s0, r(v0));
                        r.s32(a0, 100);
                        PES6_CALL(0xBBB8C0, 0x942D84);
                        r.u64(v0, r.s(s0) < r.s(v0));
                        if (r(v0))
                            return switchToMateRequest();
                    }
                }
                return reassessFinish();
            }

            // Stage 2 continues as stage 12, stage 5 as stage 13; both are the turn-back.
            Flow reassessFinish() // 0x942D98
            {
                r.s32(v1, wordOf(kStage));
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageTurnBackA);
                    PES6_CALL(0x960F50, 0x943F44);
                    r.s32(v1, wordOf(kStage));
                    PES6_BACK(0x943F4C, 0x942DC4);
                    return turnBackDispatch();
                }
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageTurnBackB);
                    PES6_CALL(0x960F50, 0x942DB8);
                }
                return stageTurnBack();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 12 and 13, the turn-back. The heading s1 is the reversed aim (stage 12) or the target bearing turned
            // toward it by at most 45 degrees (stage 13); the tick steers along it. When the stage timer has run out a
            // shot is tried if the 6 m cone ahead is blocked (0x940D30); otherwise, unless the action class is 2, a
            // body within 90 degrees of the aim keeps going, a wider one asks for an event (kind 4); within 45 degrees of
            // the aim he looks for a receiver behind him (the reversed body heading, power 80) and posts a pass request.
            Flow stageTurnBack() // 0x942DC0
            {
                r.s32(v1, wordOf(kStage));
                return turnBackDispatch();
            }

            Flow turnBackDispatch() // 0x942DC4
            {
                r.s32(v0, 12);
                if (r(v1) != r(v0))
                {
                    r.u64(v0, halfOf(kAimHeading));
                    r.s32(a2, kDeg45);
                    r.u64(a0, halfOf(kTargetBearing));
                    r.u64(s0, kDeg180);
                    r.s32(v0, r.u32(v0) + 32767);
                    r.s32(v0, r.u32(v0) + 1);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B32D0, 0x943F6C); // Pes6Heading_TurnToward(target bearing, reversed aim, 45 deg)
                    r.u64(s1, r(v0) & 0xFFFF);
                    PES6_BACK(0x943F74, 0x942DE4);
                    return turnBackSteer();
                }
                r.u64(v0, halfOf(kAimHeading));
                r.u64(s0, kDeg180);
                r.s32(v0, r.u32(v0) + 32767);
                r.s32(v0, r.u32(v0) + 1);
                r.u64(s1, r(v0) & 0xFFFF);
                return turnBackSteer();
            }

            Flow turnBackSteer() // 0x942DE4
            {
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x942DEC); // Pes6Player_WriteCodeEntry(p, heading, 0): the steer
                r.s32(v1, wordOf(kStageTimer));
                if (r(v1) == 0) // the timer ran out
                {
                    r.u64(a1, r(s1));
                    r.u64(a0, r(s2));
                    r.s32(a2, kDeg45);
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x943F88); // Pes6Ai_IsConeClear(p, heading, 45 deg, 6 m)
                    if (r(v0))
                    {
                        PES6_BACK(0x943F90, 0x942E00);
                        return turnBackWatchClass();
                    }
                    r.u64(a0, r(s2));
                    r.s32(a1, g.sp() + 140);
                    PES6_CALL(0x940D30, 0x943F9C); // Pes6Ai_CarrierShotAttempt(p, &chance)
                    if (!r(v0))
                    {
                        PES6_BACK(0x943FA4, 0x942E00);
                        return turnBackWatchClass();
                    }
                    return Flow::Leave;
                }
                return turnBackWatchClass();
            }

            Flow turnBackWatchClass() // 0x942E00
            {
                r.u64(a0, byteOf(kActionClass));
                r.s32(v1, 2);
                if (r(a0) != r(v1))
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x943FB8); // Pes6Heading_Distance(body, aim)
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(v1, r.s(v1) < kDeg90);
                    if (r(v1))
                    {
                        PES6_BACK(0x943FC8, 0x942E10);
                        return turnBackReceiver();
                    }
                    r.u64(a0, r(s2));
                    r.s32(a1, 4);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x943FD8); // Pes6Match_FindOrAddEventRecord(p, 4, 255)
                    return Flow::Leave;
                }
                return turnBackReceiver();
            }

            Flow turnBackReceiver() // 0x942E10
            {
                r.u64(a0, byteOf(kActionClass));
                r.s32(v1, 2);
                if (r(a0) == r(v1))
                    return Flow::Leave;
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x943FEC); // Pes6Heading_Distance(body, aim)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < kDeg45);
                if (!r(at))
                    return Flow::Leave;
                r.u64(v0, halfOf(kBodyHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 80);
                r.s32(a3, kDeg45);
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(0x949160, 0x944018); // Pes6Ai_SelectPassTargetInCone(p, body + 180 deg, 80, 45 deg)
                r.u64(a1, r(v0) & 0xFF);
                r.u64(v1, 255);
                bool skip = r(a1) == r(v1);
                if (!skip)
                {
                    r.s32(a0, r.u32(a1) << 2);
                    r.s32(v1, kDist16m);
                    r.s32(a0, r.u32(a0) + r.u32(s2));
                    r.s32(a0, g.read<uint32_t>(r.u32(a0) + kDistance2ByPlayer));
                    r.u64(v1, r(a0) < r(v1));
                    skip = r(v1) != 0;
                }
                if (!skip)
                {
                    // the receiver is farther than 16 m: remember him for the side, then look once more
                    r.u64(v1, side());
                    r.s32(v0, kSideReceiver);
                    r.u64(a0, r(s2));
                    r.s32(a2, 80);
                    r.s32(a3, kDeg45);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    g.write<uint32_t>(r.u32(v0), r.u32(a1));
                    r.u64(v0, halfOf(kBodyHeading));
                    r.s32(v0, r.u32(v0) + r.u32(s0));
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x949160, 0x944078);
                    r.u64(a1, r(v0) & 0xFF);
                }
                return requestPassForReceiver();
            }

            // a1 = the receiver id (255 = none). A receiver within 16 m gets a pending pass event and an event record.
            Flow requestPassForReceiver() // 0x944084
            {
                r.u64(s0, r(a1) & 0xFF);
                r.u64(v1, 255);
                if (r(s0) == r(v1))
                    return Flow::Leave;
                r.s32(v1, r.u32(s0) << 2);
                r.s32(at, kDist16m);
                r.s32(v1, r.u32(v1) + r.u32(s2));
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + kDistance2ByPlayer));
                r.u64(at, r(v1) < r(at));
                if (!r(at))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                r.s32(a2, 16);
                r.s32(a3, 2);
                PES6_CALL(0x961C80, 0x9440B8); // Pes6Player_SetPendingEvent(p, receiver, 16, 2)
                recordOfId(s0);
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x944100);
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 3, the break-out. The action chooser may act at once. Then: s4 = 1 before team phase 4, else 0 (how
            // many extra list scans); the free sector of the across heading (0x952910) is turned toward his body by at
            // most 45 degrees when that sector's octant is not worse than 10 more than the plain one; a 6 m cone check
            // (0x952420) on it leaves the heading in s0 or "none"; the side's direction lists (0x952FE0, up to 3 + s4
            // scans, two lists by side and by the side of the pitch) and the run lists then look for a heading. The
            // test "heading within 56.25 degrees of the body" (s3) decides whether he runs on (stage 4 / 7) or kicks.
            Flow stageBreakOut() // 0x942E28
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x95BCD0, 0x942E28); // Pes6Ai_CarrierChooseAction
                if (r(v0))
                    return Flow::Leave;
                r.u64(v0, g.read<uint8_t>(kPhase));
                r.u64(v0, r.s(v0) < 4);
                r.u64(s4, 1);
                if (!r(v0))
                    r.u64(s4, 0);
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                PES6_CALL(0x952910, 0x942E54); // Pes6Field_CheapestNeighbourColumn(p, across heading)
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x942E64); // Pes6Heading_Distance(body, sector)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 14337);
                if (!r(at))
                {
                    r.u64(a1, halfOf(kBodyHeading));
                    r.u64(a0, r(s0));
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x942E84); // Pes6Heading_TurnToward(sector, body, 45 deg)
                    r.u64(s5, r(v0) & 0xFFFF);
                    r.u64(a0, r(s0));
                    PES6_CALL(0x952A50, 0x942E90); // Pes6Math_OctantByteFromBearing(sector)
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(a0, r(s5));
                    r.s32(s3, r.u32(v0) + 10);
                    PES6_CALL(0x952A50, 0x942EA0); // ... of the turned sector
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < r.s(s3));
                    if (r(at))
                        r.u64(s0, r(s5) & 0xFFFF);
                }
                return breakOutFreeSector();
            }

            // A 6 m cone of 67.5 degrees along the sector must be free (0x952420), else the heading is "none".
            Flow breakOutFreeSector() // 0x944110
            {
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.s32(a2, kDeg67);
                r.s32(a3, kDist4m);
                PES6_CALL(0x952420, 0x94411C); // Pes6Ai_IsConeClear(p, sector, 67.5 deg, 4 m)
                if (r(v0))
                {
                    PES6_BACK(0x944124, 0x942EC8);
                    return breakOutScanLists();
                }
                r.u64(v0, kNoHeading);
                PES6_BACK(0x94412C, 0x942EC4);
                r.u64(s0, r(v0) & 0xFFFF);
                return breakOutScanLists();
            }

            // With no heading yet: scan the side's break-out lists (list by side and by the sign of z), the scan count is
            // 3 + s4, thresholds read from the table at 0xCA9960; the result of the last scan stays in s0.
            Flow breakOutScanLists() // 0x942EC8
            {
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    r.u64(v0, r(s4) & 0xFF);
                    r.s32(s3, r.u32(v0) + 3);
                    r.u64(at, 0 < r.s(s3));
                    r.u64(s4, 0);
                    if (r(at))
                    {
                        for (;;) // 0x942EEC
                        {
                            c->f[1] = floatOf(kPosZ);
                            toFpu(0, 0);
                            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0]))) // z > 0
                            {
                                if (side() == 0)
                                {
                                    r.u64(v1, r(s4) & 0xFF);
                                    r.s32(v0, kHeadingThreshold + r.u32(v1));
                                    r.s32(a0, kListBreakOutZPosSide0);
                                    r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                                    r.s32(a1, 3);
                                    PES6_CALL(0x952FE0, 0x942F2C); // Pes6Util_FirstListEntryAboveThreshold
                                }
                                else
                                {
                                    r.u64(v1, r(s4) & 0xFF);
                                    r.s32(v0, kHeadingThreshold + r.u32(v1));
                                    r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                                    r.s32(a0, kListBreakOutZPosSide1);
                                    r.s32(a1, 3);
                                    PES6_CALL(0x952FE0, 0x942F5C);
                                }
                            }
                            else if (side() == 0)
                            {
                                r.u64(v1, r(s4) & 0xFF);
                                r.s32(v0, kHeadingThreshold + r.u32(v1));
                                r.s32(a0, kListBreakOutZNegSide0);
                                r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                                r.s32(a1, 3);
                                PES6_CALL(0x952FE0, 0x942F98);
                            }
                            else
                            {
                                r.u64(v1, r(s4) & 0xFF);
                                r.s32(v0, kHeadingThreshold + r.u32(v1));
                                r.s32(a0, kListBreakOutZNegSide1);
                                r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                                r.s32(a1, 3);
                                PES6_CALL(0x952FE0, 0x942FC4);
                            }
                            r.u64(s0, r(v0) & 0xFFFF);
                            r.s32(v0, r.u32(s4) + 1);
                            r.u64(s4, r(v0) & 0xFF);
                            r.u64(v0, r.s(s4) < r.s(s3));
                            if (!r(v0))
                                break;
                            PES6_BACK(0x942FDC, 0x942EEC);
                        }
                    }
                }
                return breakOutRunLists();
            }

            // Still no heading (s0 = none): scan the run lists, thresholds 0..2; then (a0 = the body heading, loaded in
            // the delay slot of the jump) the heading test.
            Flow breakOutRunLists() // 0x942FE8
            {
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    r.u64(s3, 0);
                    for (;;) // 0x942FFC
                    {
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0]))) // z > 0
                        {
                            r.u64(v1, r(s3) & 0xFF);
                            r.s32(v0, kHeadingThreshold + r.u32(v1));
                            r.s32(a0, kListRunZPos);
                            r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                            r.s32(a1, 3);
                            PES6_CALL(0x952FE0, 0x943030);
                        }
                        else
                        {
                            r.u64(v1, r(s3) & 0xFF);
                            r.s32(v0, kHeadingThreshold + r.u32(v1));
                            r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                            r.s32(a0, kListRunZNeg);
                            r.s32(a1, 3);
                            PES6_CALL(0x952FE0, 0x94305C);
                        }
                        r.u64(s0, r(v0) & 0xFFFF);
                        r.s32(v0, r.u32(s3) + 1);
                        r.u64(s3, r(v0) & 0xFF);
                        r.u64(v0, r.s(s3) < 3);
                        if (!r(v0))
                            break;
                        PES6_BACK(0x943074, 0x942FFC);
                    }
                }
                r.u64(a0, halfOf(kBodyHeading));
                return breakOutHeadingTest();
            }

            // s3 = 1 when the across heading is within 56.25 degrees of his body (a0 = the body heading).
            Flow breakOutHeadingTest() // 0x944138
            {
                r.u64(a1, r(s1));
                r.u64(s3, 0);
                PES6_CALL(0x9B3070, 0x94413C); // Pes6Heading_Distance(body, across heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 10240);
                if (!r(at))
                {
                    PES6_BACK(0x94414C, 0x943088);
                    return breakOutRun();
                }
                r.u64(s3, 1);
                PES6_BACK(0x944154, 0x943088);
                return breakOutRun();
            }

            // He runs on (s3) only when 0x906200(p, 0) allows it, the best free sector (0x967760) is within 45 degrees
            // of his body and he is the ball owner. The radius s0 is 8 m or 12 m (12 m when his speed exceeds 6400 minus
            // 12 per tick the ball has been held), plus 4 m in phase 0 / 1 and 2 m in phase 2; its square goes to the
            // test 0x9909D0. Not passed: see breakOutCloseRoll. Passed: a free 22.5 degree, 4 m cone along the target
            // bearing (or a request 3 when he is fast) and the release stage.
            Flow breakOutRun() // 0x943088
            {
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x906200, 0x94308C);
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                    r.u64(s3, 0);
                r.u64(a0, r(s2));
                PES6_CALL(0x967760, 0x9430A4); // Pes6Ai_BestSectorHeading
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(v0));
                PES6_CALL(0x9B3070, 0x9430B0);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8193);
                if (!r(at))
                    r.u64(s3, 0);
                r.u64(v1, byteOf(kId));
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (r(v0) != r(v1))
                    r.u64(s3, 0);
                if (!r(s3))
                    return breakOutNoRun();
                r.u64(a0, byteOf(kHeldTicks));
                r.s32(v0, 6400);
                r.s32(a1, wordOf(kSpeed));
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(v0) < r.s(a1));
                r.s32(s0, r(at) ? 3072 : 2048);
                r.u64(v1, g.read<uint8_t>(kPhase));
                r.u64(v0, r.s(v1) < 2);
                if (r(v0))
                {
                    r.s32(s0, r.u32(s0) + 1024);
                    PES6_BACK(0x94415C, 0x943144);
                    return breakOutThreshold();
                }
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                    r.s32(s0, r.u32(s0) + 512);
                return breakOutThreshold();
            }

            // mult rd, a, b as the recompiled code leaves HI / LO and rd
            void multiply(int rd, int32_t a, int32_t b)
            {
                const int64_t result = int64_t(a) * int64_t(b);
                c->lo = uint64_t(int64_t(int32_t(result)));
                c->hi = uint64_t(int64_t(int32_t(result >> 32)));
                r.s32(rd, uint32_t(int32_t(result)));
            }

            Flow breakOutThreshold() // 0x943144
            {
                multiply(a1, int32_t(r.u32(s0)), int32_t(r.u32(s0)));
                r.u64(a0, r(s2));
                PES6_CALL(0x9909D0, 0x943148); // Pes6Ai_MinIndexedWordBelow(p, threshold^2)
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                    return breakOutCloseRoll();
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a2, kDeg22);
                r.s32(a3, kDist4m);
                PES6_CALL(0x952420, 0x943168); // Pes6Ai_IsConeClear(p, target bearing, 22.5 deg, 4 m)
                if (!r(v0))
                {
                    r.s32(v0, wordOf(kSpeed));
                    r.u64(at, r.s(v0) < 4097);
                    if (!r(at))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, 3);
                        PES6_CALL(0xC04AD0, 0x94318C); // Pes6Ai_QueueCarrierRequest(p, 3)
                    }
                }
                return releaseStage();
            }

            Flow releaseStage() // 0x943194
            {
                r.u64(a0, r(s2));
                return releaseStageSet();
            }

            Flow releaseStageSet() // 0x943198
            {
                r.s32(a1, kStageRelease);
                PES6_CALL(0x960F50, 0x943198);
                return Flow::Leave;
            }

            // The radius test failed: a coin toss, then with |z| (truncated to whole units) under 30.1 m the requests 3
            // and 11 go out and the stage becomes 4; otherwise the radius plus 4 m is tried the same way, and with him
            // within 45.1 m along the stage becomes 7 with request 8 (request 5 first when he is moving).
            Flow breakOutCloseRoll() // 0x944164
            {
                r.s32(a0, 2);
                PES6_CALL(0xBBB8C0, 0x944164); // Pes6Random_Below(2)
                if (r(v0))
                {
                    c->f[0] = floatOf(kPosZ);
                    {
                        int32_t truncated = FPU_CVT_W_S(c->f[0]);
                        std::memcpy(&c->f[0], &truncated, sizeof(truncated));
                    }
                    r.s32(v0, fromFpu(0));
                    if (r.s(v0) <= 0)
                        r.s32(v0, 0u - r.u32(v0));
                    toFpu(0, r.u32(v0));
                    c->f[1] = FPU_CVT_S_W(int32_t(fromFpu(0)));
                    r.s32(v0, kFTouchline30m);
                    toFpu(0, kFTouchline30m);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, 3);
                        PES6_CALL(0xC04AD0, 0x9441C4);
                        r.u64(a0, r(s2));
                        r.s32(a1, 11);
                        PES6_CALL(0xC04AD0, 0x9441D0);
                        r.u64(a0, r(s2));
                        PES6_BACK(0x9441D8, 0x943198);
                        return releaseStageSet();
                    }
                }
                r.s32(v0, r.u32(s0) + 1024);
                multiply(a1, int32_t(r.u32(v0)), int32_t(r.u32(v0)));
                r.u64(a0, r(s2));
                PES6_CALL(0x9909D0, 0x9441E8); // Pes6Ai_MinIndexedWordBelow(p, threshold^2)
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                {
                    PES6_BACK(0x9441F4, 0x943194);
                    return releaseStage();
                }
                if (!absBelow(kPosX, kFAlong45m))
                {
                    PES6_BACK(0x944218, 0x943194);
                    return releaseStage();
                }
                r.s32(v0, wordOf(kSpeed));
                bool moving = r(v0) != 0;
                if (!moving)
                {
                    r.u64(v0, byteOf(kActionClass));
                    moving = r(v0) != 0;
                }
                r.u64(a0, r(s2));
                if (moving)
                {
                    r.s32(a1, 5);
                    PES6_CALL(0xC04AD0, 0x94425C); // Pes6Ai_QueueCarrierRequest(p, 5)
                    r.u64(a0, r(s2));
                    PES6_BACK(0x944264, 0x94423C);
                }
                r.s32(a1, kStageDrive);
                PES6_CALL(0x960F50, 0x94423C);
                r.u64(a0, r(s2));
                r.s32(a1, 8);
                PES6_CALL(0xC04AD0, 0x944248); // Pes6Ai_QueueCarrierRequest(p, 8)
                return Flow::Leave;
            }

            // No run: with the body within 22.5 degrees of the across heading and him beyond 36.1 m along and 9.2 m
            // across a kick request goes out along the heading (kind 0); else within 9.2 m across a kick along the
            // target bearing. Then, with a heading, the forward gate and the requests that follow.
            Flow breakOutNoRun() // 0x94426C
            {
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(s1));
                PES6_CALL(0x9B3070, 0x944270); // Pes6Heading_Distance(body, across heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kDeg22);
                bool kicked = false;
                if (r(at) && !absBelow(kPosX, kFAlong36m, true) && !absBelow(kPosZ, kFAcross9m, true))
                {
                    r.u64(a2, r(s1));
                    r.u64(a0, r(s2));
                    r.u64(a1, 0);
                    PES6_CALL(0xC04F80, 0x9442D8); // Pes6Ai_PostKickRequest(p, 0, heading)
                    kicked = true;
                }
                if (!kicked && absBelow(kPosZ, kFAcross9m))
                {
                    r.u64(a2, halfOf(kTargetBearing));
                    r.u64(a0, r(s2));
                    r.u64(a1, 0);
                    PES6_CALL(0xC04F80, 0x944314);
                }
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x944324, 0x9439DC);
                    return carryHeadingStep();
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x9683B0, 0x94432C); // Pes6Ai_CarrierForwardGate
                if (r(v0))
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, r(s0));
                    PES6_CALL(0x9B3070, 0x944340);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 8193);
                    if (r(at))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, 7);
                        PES6_CALL(0xC04AD0, 0x94435C); // Pes6Ai_QueueCarrierRequest(p, 7)
                    }
                }
                r.u64(a1, halfOf(kRunBearing));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x944368);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 24577);
                if (!r(at))
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x944384);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 16385);
                    if (!r(at))
                    {
                        r.u64(a2, halfOf(kRunBearing));
                        r.u64(a0, r(s2));
                        r.s32(a1, 1);
                        PES6_CALL(0xC04F80, 0x9443A4); // Pes6Ai_PostKickRequest(p, 1, run bearing)
                    }
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, halfOf(kAimHeading));
                    PES6_CALL(0x9B3070, 0x9443B0);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 8193);
                    if (!r(at))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, kDist2m);
                        PES6_CALL(0x9909D0, 0x9443CC);
                        if (r(v0))
                        {
                            r.u64(a0, r(s0));
                            PES6_CALL(0x952A50, 0x9443DC); // Pes6Math_OctantByteFromBearing(heading)
                            r.u64(v0, r(v0) & 0xFF);
                            r.u64(v0, r.s(v0) < 80);
                            if (!r(v0))
                            {
                                r.u64(v0, halfOf(kTargetBearing));
                                r.s32(v0, r.u32(v0) + 32767);
                                r.s32(v0, r.u32(v0) + 1);
                                r.u64(a0, r(v0) & 0xFFFF);
                                PES6_CALL(0x952A50, 0x944400); // ... of the reversed target bearing
                                r.u64(v0, r(v0) & 0xFF);
                                if (!(r.s(v0) > 0))
                                {
                                    r.u64(a2, halfOf(kRunBearing));
                                    r.u64(a0, r(s2));
                                    r.s32(a1, 1);
                                    PES6_CALL(0xC04F80, 0x94441C);
                                }
                            }
                        }
                    }
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x94442C); // Pes6Player_WriteCodeEntry(p, heading, 0): the steer
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 4, release. A pass option (0x95B000 option 4) may act. Otherwise the receiver is the one in s3: 255
            // when the 5 m, 22.5 degree cone along the across heading is free, else the best receiver along the reversed
            // across heading (0x949160, power 80, 45 degrees). A receiver within 16 m who stands farther than 32.1 m
            // along the pitch gets a pending pass event and an event record; in every other case a kind-4 event record
            // and the steer along his body heading.
            Flow stageRelease() // 0x9431D0
            {
                r.u64(a0, r(s2));
                r.s32(a1, 4);
                PES6_CALL(0x95B000, 0x9431D4); // Pes6Ai_TryPassOption(p, 4)
                if (r(v0))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                r.s32(a2, kDeg22);
                r.s32(a3, kDist5m);
                r.u64(s3, 255);
                PES6_CALL(0x952420, 0x944464); // Pes6Ai_IsConeClear(p, across heading, 22.5 deg, 5 m)
                if (!r(v0))
                {
                    r.u64(v0, r(s1) & 0xFFFF);
                    r.u64(a0, r(s2));
                    r.s32(v0, r.u32(v0) + 32767);
                    r.s32(a2, 80);
                    r.s32(v0, r.u32(v0) + 1);
                    r.s32(a3, kDeg45);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x949160, 0x9445A0); // Pes6Ai_SelectPassTargetInCone
                    r.u64(s3, r(v0) & 0xFF);
                    PES6_BACK(0x9445A8, 0x944474);
                }
                r.u64(s0, r(s3) & 0xFF);
                r.s32(v1, 255);
                bool ok = false;
                if (r(s0) != r(v1))
                {
                    r.s32(v0, r.u32(s0) << 2);
                    r.s32(at, kDist16m);
                    r.s32(v0, r.u32(v0) + r.u32(s2));
                    r.s32(v0, g.read<uint32_t>(r.u32(v0) + kDistance2ByPlayer));
                    r.u64(at, r(v0) < r(at));
                    if (r(at))
                    {
                        // the receiver's record, and his position along the pitch
                        r.s32(v0, 23);
                        divide(c, int32_t(r.u32(s0)), 23);
                        r.u64(a0, c->hi);
                        r.s32(v1, r.u32(a0) << 3);
                        r.s32(v0, kPlayerRecords + kPosX);
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.s32(v1, r.u32(v1) << 6);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        c->f[0] = g.read<float>(r.u32(v0));
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        r.s32(v0, kFAlong32m);
                        toFpu(0, kFAlong32m);
                        ok = !r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    }
                }
                if (ok)
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s3));
                    r.s32(a2, 16);
                    r.s32(a3, 2);
                    PES6_CALL(0x961C80, 0x944508); // Pes6Player_SetPendingEvent(p, receiver, 16, 2)
                    recordOfId(s0);
                    r.s32(a1, 4);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x944550);
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x944568); // Pes6Match_FindOrAddEventRecord(p, 4, 255)
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s2));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x944578);
                return Flow::Leave;
            }

            // Stage 7: the drive-forward test 0x9636A0, true = a kind-4 event record. Stage 8 does nothing.
            Flow stageDriveForward() // 0x9431A8
            {
                r.u64(a0, r(s2));
                r.u64(s0, 0);
                PES6_CALL(0x9636A0, 0x9431AC);
                if (r(v0))
                    r.u64(s0, 1);
                if (r(s0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 4);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x944444);
                }
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 9. The opposing side's first man (kFirstManBySide of the other side, s4 = his record) is the one that
            // matters. Without a valid id (1..23) the stage becomes 3, the break-out (s3 = 1). Otherwise s1 = a heading
            // across the pitch (the side's half turn plus or minus 90 degrees, the sign by the half he is in) and s3 = 1
            // when that man is farther than 5 m, the sector is within 112.5 degrees of s1 and the 7 m, 45 degree cone along
            // s1 is free. With s3 the stage becomes 3. Else the gate 0x9682D0 posts request 7; a man more than 1 m away
            // along the pitch sends him to stage 4, a man more than 90 degrees off the target bearing to stage 3; a man
            // who moves toward him (his direction within 90 degrees of the bearing to him, speed above 0) makes him pick a
            // heading to pass on the far side (octant check, steer); otherwise the walk-around.
            Flow stageMarked() // 0x9431F4
            {
                r.u64(a1, side());
                r.s32(v0, kFirstManBySide);
                r.u64(v1, r(a1) ^ 1);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v1, g.read<uint8_t>(r.u32(v0)));
                r.u64(s3, 0);
                if (r.s(v1) <= 0)
                {
                    r.u64(s3, 1);
                    PES6_BACK(0x9445B0, 0x943324);
                    return markedDecision();
                }
                r.u64(at, r.s(v1) < 24);
                if (!r(at))
                {
                    r.u64(s3, 1);
                    PES6_BACK(0x9445B0, 0x943324);
                    return markedDecision();
                }
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                }
                r.s32(v0, r.u32(a0) << 3);
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(v1, kPlayerRecords);
                r.s32(v0, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                r.s32(a0, r.u32(a0) << 6);
                c->f[1] = floatOf(kPosZ);
                toFpu(0, 0);
                toFpu(2, r.u32(v0));
                c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(2)));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                const bool inFrontHalf = r.compare(FPU_C_OLT_S(c->f[0], c->f[1])); // 0 < direction * z
                r.s32(s4, r.u32(v1) + r.u32(a0));
                r.s32(a0, inFrontHalf ? kDeg90 : uint32_t(-int32_t(kDeg90)));
                // s1 = (side * 0x8000 +- 0x4000) & 0xFFFF
                r.s32(v1, r.u32(a1) << 15);
                r.u64(v0, r(v1) & 0xFFFF);
                r.s32(v1, r.u32(v0) + r.u32(a0));
                r.u64(v0, r(v1) & 0xFFFF);
                r.u64(s1, r(v0) & 0xFFFF);
                r.s32(at, 0x190000);
                r.u64(v0, g.read<uint8_t>(r.u32(s4) + kId));
                r.u64(at, r(at) | 1);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.u64(v0, g.read<uint32_t>(r.u32(v0) + kDistance2ByPlayer));
                r.u64(at, r(v0) < r(at));
                if (!r(at)) // farther than 5 m
                {
                    r.u64(a0, r(s0));
                    r.u64(a1, r(s1));
                    PES6_CALL(0x9B3070, 0x9432EC); // Pes6Heading_Distance(sector, s1)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 20480);
                    if (r(at))
                    {
                        r.u64(a1, r(s1));
                        r.u64(a0, r(s2));
                        r.s32(a2, kDeg45);
                        r.s32(a3, kDist7m);
                        PES6_CALL(0x952420, 0x943310); // Pes6Ai_IsConeClear(p, s1, 45 deg, 7 m)
                        if (r(v0))
                            r.u64(s3, 1);
                    }
                }
                return markedDecision();
            }

            Flow markedDecision() // 0x943324
            {
                if (r(s3))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageBreakOut);
                    PES6_CALL(0x960F50, 0x9445BC);
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                PES6_CALL(0x9682D0, 0x94332C); // Pes6Ai_CarrierForwardGate-like gate of 0x9682D0
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x9445D0); // Pes6Ai_QueueCarrierRequest(p, 7)
                    c->f[1] = floatOf(kPosX);
                    PES6_BACK(0x9445D8, 0x943340);
                    return markedApproach();
                }
                c->f[1] = floatOf(kPosX);
                return markedApproach();
            }

            // f1 = his own position along the pitch. The first man more than 1 m away along the pitch: stage 4.
            Flow markedApproach() // 0x943340
            {
                c->f[0] = g.read<float>(r.u32(s4) + kPosX);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kFOneMetre);
                toFpu(0, kFOneMetre);
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageRelease);
                    PES6_CALL(0x960F50, 0x9445E4);
                    return Flow::Leave;
                }
                r.u64(v0, g.read<uint8_t>(r.u32(s4) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x9B3070, 0x943374); // Pes6Heading_Distance(target bearing, bearing to him)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 16385);
                if (!r(at))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageBreakOut);
                    PES6_CALL(0x960F50, 0x9445F8);
                    return Flow::Leave;
                }
                r.u64(v0, g.read<uint8_t>(r.u32(s4) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                r.u64(a0, g.read<uint16_t>(r.u32(s4) + 40));
                PES6_CALL(0x9B3070, 0x94339C); // Pes6Heading_Distance(his direction, bearing to him)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 16385);
                if (r(at))
                    return markedWalkAround();
                r.s32(v0, g.read<uint32_t>(r.u32(s4) + kSpeed));
                r.u64(at, 0 < r.s(v0));
                if (!r(at))
                    return markedWalkAround();
                // he moves toward the carrier: pick the side to pass him on
                r.u64(v0, g.read<uint8_t>(r.u32(s4) + kId));
                r.u64(v1, side());
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.s32(a0, r.u32(v1) << 15);
                r.u64(v0, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                r.s32(v0, r.u32(v0) + r.u32(a0));
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v1) < kDeg90);
                if (r(v0))
                    return markedTurnAround();
                r.s32(at, 0xC001);
                r.u64(at, r.s(v1) < r.s(at));
                if (!r(at))
                    return markedTurnAround();
                r.s32(v0, r.u32(a0) + 32767);
                r.s32(v1, r.u32(v0) + 1);
                r.u64(v0, r(v1) & 0xFFFF);
                r.u64(s0, r(v0) & 0xFFFF);
                return markedOctantCheck();
            }

            // 0x944608: the heading is the side's half-turn (0 or 180 degrees), back to the octant check.
            Flow markedTurnAround()
            {
                r.u64(v0, r(a0) & 0xFFFF);
                r.u64(s0, r(v0) & 0xFFFF);
                PES6_BACK(0x94461C, 0x943430);
                return markedOctantCheck();
            }

            // The octant byte of the heading s0: 99 = a blocked sector, back to the carry-heading step; else steer.
            Flow markedOctantCheck() // 0x943430
            {
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x943430); // Pes6Math_OctantByteFromBearing(heading)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 99);
                if (r(v1) == r(v0))
                    return carryHeadingStep();
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x943450); // Pes6Player_WriteCodeEntry(p, heading, 0): the steer
                return Flow::Leave;
            }

            // The first man is no threat: keep the target bearing when he is more than 90 degrees from it; otherwise
            // (a one in ten chance) stage 14 when the 2 m and 5 m checks of 0x9909D0 allow it, else (50%) stage 4 or
            // a press of 0x800 (R1) and the octant check.
            Flow markedWalkAround() // 0x944624
            {
                r.u64(v0, g.read<uint8_t>(r.u32(s4) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBearingByPlayer));
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x9B3070, 0x944634); // Pes6Heading_Distance(target bearing, bearing to him)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 16385);
                if (!r(at))
                {
                    r.u64(s0, halfOf(kTargetBearing));
                    PES6_BACK(0x94464C, 0x943430);
                    return markedOctantCheck();
                }
                r.u64(v0, 0xFFFE);
                r.s32(a0, 10);
                r.u64(s0, r(v0) & 0xFFFF);
                PES6_CALL(0xBBB8C0, 0x94465C); // Pes6Random_Below(10)
                if (!r(v0))
                {
                    r.s32(v0, 0x20000);
                    r.u64(a0, r(s2));
                    r.u64(a1, r(v0) | 0x4000);
                    PES6_CALL(0x9909D0, 0x944674);
                    r.u64(v0, r(v0) & 0xFF);
                    if (!r(v0))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, kDist5m);
                        PES6_CALL(0x9909D0, 0x94468C);
                        r.u64(v1, r(v0) & 0xFF);
                        r.s32(v0, 1);
                        if (r(v1) == r(v0))
                        {
                            r.u64(a0, r(s2));
                            r.s32(a1, kStageSidestep);
                            PES6_CALL(0x960F50, 0x9446A8);
                            return Flow::Leave;
                        }
                    }
                }
                r.s32(a0, 2);
                PES6_CALL(0xBBB8C0, 0x9446B8); // Pes6Random_Below(2)
                if (r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageRelease);
                    PES6_CALL(0x960F50, 0x9446DC);
                    return Flow::Leave;
                }
                r.s32(v0, wordOf(kButtonsPress));
                r.u64(v0, r(v0) | 0x800);
                g.write<uint32_t>(carrier() + kButtonsPress, r.u32(v0));
                PES6_BACK(0x9446D0, 0x943430);
                return markedOctantCheck();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 11. A request 7 when the sector is more than 45 degrees from the target bearing; then a receiver
            // behind him (0x949160 along the reversed aim, power 80, 45 degrees): within 16 m a pending pass event and
            // an event record, no receiver (or farther than 16 m after a second look) leads back to stage 9.
            Flow stageMateRequest() // 0x943670
            {
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s0));
                PES6_CALL(0x9B3070, 0x943674); // Pes6Heading_Distance(sector, target bearing)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8193);
                if (!r(at))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x943690); // Pes6Ai_QueueCarrierRequest(p, 7)
                }
                r.u64(v0, halfOf(kBodyHeading));
                r.s32(v0, r.u32(v0) + 32767);
                r.s32(v1, r.u32(v0) + 1);
                r.u64(v0, r(v1) & 0xFFFF);
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s2));
                r.s32(a2, 80);
                r.s32(a3, kDeg45);
                PES6_CALL(0x949160, 0x9436C4); // Pes6Ai_SelectPassTargetInCone(p, reversed aim, 80, 45 deg)
                r.u64(a1, r(v0) & 0xFF);
                r.s32(v0, 255);
                bool skip = r(a1) == r(v0);
                if (!skip)
                {
                    r.s32(v1, r.u32(a1) << 2);
                    r.s32(v0, kDist16m);
                    r.s32(v1, r.u32(v1) + r.u32(s2));
                    r.s32(v1, g.read<uint32_t>(r.u32(v1) + kDistance2ByPlayer));
                    r.u64(v0, r(v1) < r(v0));
                    skip = r(v0) != 0;
                }
                if (!skip)
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideReceiver);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    g.write<uint32_t>(r.u32(v0), r.u32(a1));
                    r.u64(v0, halfOf(kBodyHeading));
                    r.s32(v0, r.u32(v0) + 32767);
                    r.s32(v1, r.u32(v0) + 1);
                    r.u64(v0, r(v1) & 0xFFFF);
                    r.u64(a1, r(v0) & 0xFFFF);
                    r.u64(a0, r(s2));
                    r.s32(a2, 80);
                    r.s32(a3, kDeg45);
                    PES6_CALL(0x949160, 0x94373C);
                    r.u64(a1, r(v0) & 0xFF);
                }
                r.u64(s0, r(a1) & 0xFF);
                r.s32(v0, 255);
                if (r(s0) == r(v0))
                    return mateRequestFallback();
                r.s32(v0, r.u32(s0) << 2);
                r.s32(at, kDist16m);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + kDistance2ByPlayer));
                r.u64(at, r(v0) < r(at));
                if (!r(at))
                    return mateRequestFallback();
                r.u64(a0, r(s2));
                r.s32(a2, 16);
                r.s32(a3, 2);
                PES6_CALL(0x961C80, 0x94377C); // Pes6Player_SetPendingEvent(p, receiver, 16, 2)
                recordOfId(s0);
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x9437C4);
                return Flow::Leave;
            }

            Flow mateRequestFallback() // 0x94476C
            {
                r.u64(a0, r(s2));
                r.s32(a1, kStageMarked);
                PES6_CALL(0x960F50, 0x944770);
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 14, the sidestep. In action class 64 stage 9; a sector more than 45 degrees from the target bearing
            // a request 7; with the ball object's field +0x50 at 769 or more (3 m) a press of 0x800 and a steer. Else the
            // heading is the nearest cardinal direction of his body turned by 90 degrees on a coin toss, and turned round
            // when it is within 90 degrees of his aim and he is beyond 49.6 m in the attack direction; its high byte is
            // kept in the side's run byte, the stage timer is three periods and the stage becomes 15.
            Flow stageSidestep() // 0x943460
            {
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 64);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageMarked);
                    PES6_CALL(0x960F50, 0x944728);
                    return Flow::Leave;
                }
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s0));
                PES6_CALL(0x9B3070, 0x943474); // Pes6Heading_Distance(sector, target bearing)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8193);
                if (!r(at))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x9446F0);
                    return Flow::Leave;
                }
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + 80));
                r.u64(at, r.s(v0) < 769);
                if (!r(at))
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, 0xFFFE);
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x944708);
                    r.s32(v1, 2048);
                    g.write<uint32_t>(carrier() + kStagedButtons, r.u32(v1));
                    r.s32(v1, wordOf(kStagedButtons));
                    g.write<uint32_t>(carrier() + kButtonsHeld, r.u32(v1));
                    return Flow::Leave;
                }
                r.s32(a0, 2);
                PES6_CALL(0xBBB8C0, 0x9434A0); // Pes6Random_Below(2)
                r.s32(a1, uint32_t(-1));
                r.s32(v1, 1);
                if (r(v0))
                    SET_GPR_VEC(c, a1, GPR_VEC(c, v1)); // movn a1, v1, v0
                r.u64(v0, halfOf(kBodyHeading));
                r.s32(v0, r.u32(v0) + 8191);
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(v1, uint32_t(-16384));
                r.s32(v0, r.u32(a1) << 14);
                r.u64(v1, r(a0) & r(v1)); // the nearest cardinal heading
                r.s32(v1, r.u32(v1) + r.u32(v0));
                r.u64(v0, r(v1) & 0xFFFF);
                r.u64(a0, halfOf(kAimHeading));
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x9434FC); // Pes6Heading_Distance(aim, heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kDeg90);
                if (r(at))
                {
                    r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                    r.s32(v0, kFAlong50m);
                    c->f[1] = floatOf(kPosX);
                    toFpu(0, r.u32(v0));
                    toFpu(2, r.u32(v1));
                    c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(2)));
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1]))) // beyond 49.6 m in the attack direction: turn round
                    {
                        r.u64(v0, r(s0) & 0xFFFF);
                        r.s32(v0, r.u32(v0) + 32767);
                        r.s32(v1, r.u32(v0) + 1);
                        r.u64(v0, r(v1) & 0xFFFF);
                        r.u64(s0, r(v0) & 0xFFFF);
                    }
                }
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(t0, r.u32(v0) >> 8);
                r.u64(a3, side());
                r.u64(v1, g.read<uint8_t>(kStageTimerPeriod));
                r.s32(a2, kSideRunByte);
                r.u64(a0, r(s2));
                r.s32(a1, kStageSidestepHold);
                r.s32(v0, r.u32(a2) + r.u32(a3));
                g.write<uint8_t>(r.u32(v0), uint8_t(r.u32(t0)));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                PES6_CALL(0x960F50, 0x94359C);
                r.u64(a1, r(s0));
                r.u64(a0, r(s2));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x9435AC); // Pes6Player_WriteCodeEntry(p, heading, 0): the steer
                r.s32(a0, wordOf(kButtonsPress));
                r.s32(v1, wordOf(kButtonsHeld));
                r.u64(v1, r(a0) | r(v1));
                g.write<uint32_t>(carrier() + kButtonsPress, r.u32(v1));
                return Flow::Leave;
            }

            // Stage 15, the sidestep held. While the timer runs, nothing is pressed on the ball (0x9909D0 with 0x24000),
            // an opponent stands in the 22.5 degree 5 m cone ahead (0x990590 mode 1) and the ball object is low: every
            // period of the timer the heading in the side's run byte is steered and the held buttons are pressed;
            // between periods the buttons are cleared. Anything else ends it with stage 9.
            Flow stageSidestepHold() // 0x9435C8
            {
                r.s32(v0, wordOf(kStageTimer));
                r.u64(at, 0 < r.s(v0));
                if (!r(at))
                    return endSidestep();
                r.s32(v0, 0x20000);
                r.u64(a0, r(s2));
                r.u64(a1, r(v0) | 0x4000);
                PES6_CALL(0x9909D0, 0x9435E0);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                    return endSidestep();
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s2));
                r.s32(a2, kDeg22);
                r.s32(a3, kDist5m);
                r.s32(t0, 1);
                PES6_CALL(0x990590, 0x943604); // Pes6Ai_CountMatesInCone(p, body, 22.5 deg, 5 m, opponents)
                if (!r(v0))
                    return endSidestep();
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)));
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + 80));
                r.u64(at, r.s(v1) < 769);
                if (!r(at))
                    return endSidestep();
                r.u64(a2, side());
                r.s32(a1, kSideRunByte);
                r.s32(a0, wordOf(kStageTimer));
                r.u64(v1, g.read<uint8_t>(kStageTimerPeriod));
                r.s32(a1, r.u32(a1) + r.u32(a2));
                r.u64(a1, g.read<uint8_t>(r.u32(a1)));
                r.s32(a1, r.u32(a1) << 8);
                r.u64(a1, r(a1) & 0xFFFF);
                divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
                r.u64(v1, c->hi);
                if (r(v1) == 0)
                {
                    r.u64(a0, r(s2));
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x94473C); // Pes6Player_WriteCodeEntry(p, heading, 0): the steer
                    r.s32(a0, wordOf(kButtonsPress));
                    r.s32(v1, wordOf(kButtonsHeld));
                    r.u64(v1, r(a0) | r(v1));
                    g.write<uint32_t>(carrier() + kButtonsPress, r.u32(v1));
                    PES6_BACK(0x944750, 0x943668);
                    return Flow::Leave;
                }
                g.write<uint32_t>(carrier() + kButtonsHeld, 0);
                g.write<uint32_t>(carrier() + kButtonsPress, 0);
                return Flow::Leave;
            }

            Flow endSidestep() // 0x944758
            {
                r.u64(a0, r(s2));
                r.s32(a1, kStageMarked);
                PES6_CALL(0x960F50, 0x94475C);
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 16, the run to the corner (set when the side leads by one goal late in the match: time wasting). The
            // point is on the goal line (52.1 m along in the attack direction), 33.6 m across on his side of the pitch
            // (halfway between it and him once he is within 4 m of the goal-line x). 0x9B3480 gives the heading to it and
            // 0x9B33A0 the squared distance. Three cones must be free (67.5 degrees / 6 m and 90 degrees / 2 m along the
            // heading, 45 degrees / 3 m along the sector), else back to stage 1. s0 = "he is there": the heading is 17
            // degrees or more off the sector and he is beyond 48.6 m along with the heading within 67.5 degrees of his
            // aim, or beyond 30.1 m across with it 22.5 degrees or more off his aim, or the point is within 1.5 m;
            // without a ball owner it is cleared. Not there: steer along the heading. There: stand (steer code 0xFFFE)
            // or, when he is moving, request 5.
            Flow stageRunToCorner() // 0x9437D4
            {
                g.write<uint32_t>(carrier() + kStageCountdown, 0);
                r.s32(v0, kFGoalLine);
                r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                c->f[1] = floatOf(kPosZ);
                toFpu(0, 0);
                toFpu(2, kFGoalLine);
                toFpu(3, r.u32(v1));
                const bool negativeZ = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                c->f[0] = FPU_CVT_S_W(int32_t(fromFpu(3)));
                c->f[21] = FPU_MUL_S(c->f[2], c->f[0]); // goal line x
                r.s32(v0, negativeZ ? uint32_t(-1) : 1u);
                toFpu(0, r.u32(v0));
                c->f[1] = floatOf(kPosX);
                c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(0)));
                r.s32(v0, kFAimDepth);
                toFpu(0, kFAimDepth);
                c->f[20] = FPU_MUL_S(c->f[0], c->f[2]); // across
                c->f[0] = FPU_SUB_S(c->f[1], c->f[21]);
                c->f[2] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kFFourMetres);
                toFpu(0, kFFourMetres);
                if (r.compare(FPU_C_OLT_S(c->f[2], c->f[0])))
                {
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[21]);
                    r.s32(v0, kFTwo);
                    toFpu(0, kFTwo);
                    c->f[21] = g.fdiv(c->f[1], c->f[0]);
                }
                r.u64(a0, r(s2));
                c->f[12] = FPU_MOV_S(c->f[21]);
                c->f[13] = FPU_MOV_S(c->f[20]);
                PES6_CALL(0x9B3480, 0x94386C); // Pes6Player_AngleTo(p, x, z): the heading to the point
                {
                    int32_t truncated = FPU_CVT_W_S(c->f[21]);
                    std::memcpy(&c->f[0], &truncated, sizeof(truncated));
                }
                r.u64(s3, r(v0) & 0xFFFF);
                r.s32(a1, fromFpu(0));
                {
                    int32_t truncated = FPU_CVT_W_S(c->f[20]);
                    std::memcpy(&c->f[0], &truncated, sizeof(truncated));
                }
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s2));
                PES6_CALL(0x9B33A0, 0x943888); // Pes6Player_PlanarDistanceSqToPoint(p, x, z)
                r.u64(s1, r(v0));
                r.u64(a0, r(s2));
                r.u64(a1, r(s3));
                r.s32(a2, kDeg67);
                r.s32(a3, kDist6m);
                PES6_CALL(0x952420, 0x9438A0); // Pes6Ai_IsConeClear(p, heading, 67.5 deg, 6 m)
                if (!r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x944784);
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s3));
                r.s32(a2, kDeg90);
                r.s32(a3, kDist2m);
                PES6_CALL(0x952420, 0x9438BC); // ... 90 degrees, 2 m
                if (!r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x944798);
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.s32(a2, kDeg45);
                r.s32(a3, kDist3m);
                PES6_CALL(0x952420, 0x9438D8); // ... on the sector, 45 degrees, 3 m
                if (!r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x9447AC);
                    return Flow::Leave;
                }
                r.u64(a1, r(s0));
                r.u64(a0, r(s3));
                r.u64(s0, 0);
                PES6_CALL(0x9B3070, 0x9438F0); // Pes6Heading_Distance(heading, sector)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 3072);
                if (!r(v0))
                {
                    if (!absBelow(kPosX, kFAlong48m, true))
                    {
                        r.u64(a1, halfOf(kAimHeading));
                        r.u64(a0, r(s3));
                        PES6_CALL(0x9B3070, 0x9447C0);
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(at, r.s(v0) < 12288);
                        if (!r(at))
                            PES6_BACK(0x9447D0, 0x94392C);
                        else
                        {
                            r.u64(s0, 1);
                            PES6_BACK(0x9447D8, 0x94392C);
                        }
                    }
                    if (!absBelow(kPosZ, kFTouchline30m, true))
                    {
                        r.u64(a1, halfOf(kAimHeading));
                        r.u64(a0, r(s3));
                        PES6_CALL(0x9B3070, 0x943954);
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(v0, r.s(v0) < 4096);
                        if (!r(v0))
                            r.u64(s0, 1);
                    }
                }
                r.s32(at, 0x20000);
                r.u64(at, r(at) | 0x4000);
                r.u64(at, r(s1) < r(at));
                if (r(at))
                    r.u64(s0, 1);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (!r(v0))
                    r.u64(s0, 0);
                if (!r(s0))
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s3));
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x9447E8); // the steer along the heading
                    return Flow::Leave;
                }
                r.s32(v0, wordOf(kSpeed));
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, 0xFFFE);
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x9439CC);
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.s32(a1, 5);
                PES6_CALL(0xC04AD0, 0x9439B4); // Pes6Ai_QueueCarrierRequest(p, 5)
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // The tick.
            Flow run()
            {
                r.u64(s2, r(a0));
                PES6_CALL(0x967760, 0x942AB8); // Pes6Ai_BestSectorHeading
                r.u64(s0, r(v0) & 0xFFFF);     // s0 = the free 45 degree sector his aim snaps to
                r.s32(v0, wordOf(kStage));
                if (r(v0) == 0)
                {
                    const Flow f = beginStage();
                    if (f != Flow::Next)
                        return f;
                }
                // The plan gate 0x941E90 (role not read: it returns 1 when the plan must not run on this tick)
                r.u64(a0, r(s2));
                PES6_CALL(0x941E90, 0x942B20);
                if (r(v0))
                    return Flow::Leave;
                // the side's carry flag is cleared; s1 = the heading across the pitch to the centre line (toward his
                // own x, z = 0)
                r.u64(v1, side());
                r.s32(v0, kSideCarryFlag);
                toFpu(13, 0);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                g.write<uint8_t>(r.u32(v0), 0);
                c->f[12] = floatOf(kPosX);
                r.u64(a0, r(s2));
                PES6_CALL(0x9B3480, 0x942B68); // Pes6Player_AngleTo(p, x, 0)
                r.u64(s1, r(v0) & 0xFFFF);
                // the stage table
                r.s32(v1, wordOf(kStage));
                r.u64(at, r(v1) < 17);
                if (!r(at))
                    return carryHeadingStep();
                r.s32(v1, r.u32(v1) << 2);
                r.s32(a0, kStageJumpTable);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                switch (r.u32(v1))
                {
                case 0x942B9C: return stageLook();            // stage 1
                case 0x942BB4: return stageReassess();        // stage 2, 5
                case 0x942DC0: return stageTurnBack();        // stage 12, 13
                case 0x942E28: return stageBreakOut();        // stage 3
                case 0x9431A8: return stageDriveForward();    // stage 7
                case 0x9431D0: return stageRelease();      // stage 4
                case 0x9431EC: return Flow::Leave;            // stage 8: nothing to do
                case 0x9431F4: return stageMarked();          // stage 9
                case 0x943460: return stageSidestep();        // stage 14
                case 0x9435C8: return stageSidestepHold();    // stage 15
                case 0x943670: return stageMateRequest();     // stage 11
                case 0x9437D4: return stageRunToCorner();     // stage 16
                case 0x9439DC: return carryHeadingStep();     // stage 0, 6, 10
                default: return Flow::Leave;                  // unreachable: the table was checked at entry
                }
            }
        };

        // the code addresses the stage table may hold (the case labels of the original's jump)
        bool stageTableKnown(Guest &g)
        {
            static const uint32_t known[] = {0x942B9C, 0x942BB4, 0x942DC0, 0x942E28, 0x9431A8, 0x9431D0, 0x9431EC,
                                             0x9431F4, 0x943460, 0x9435C8, 0x943670, 0x9437D4, 0x9439DC};
            for (uint32_t i = 0; i < 17; ++i)
            {
                const uint32_t target = g.read<uint32_t>(kStageJumpTable + 4 * i);
                bool ok = false;
                for (uint32_t k : known)
                    ok = ok || k == target;
                if (!ok)
                    return false;
            }
            return true;
        }

        // 0x942A90. The carrier's tick of plan 3.
        Result carrierPlan3Tick(Guest &g)
        {
            if (!stageTableKnown(g))
                return Result::Declined;
            Frame frame{g, 144, 112, 6, 2};
            if (!frame.enter())
                return Result::Declined;
            Plan3Tick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x944A48);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlan3Rewrites()
    {
        auto plan3 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p3x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan3("Pes6Ai_CarrierPlan3Tick", 0x942A90, carrierPlan3Tick, 1u << v0);
    }
}
