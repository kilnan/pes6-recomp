// The ball carrier's plan 14 tick, 0x9552B0 (game.ovl): Pes6Ai_CarrierPlan14Tick.
//
// Plan 14 is one of the two "special" plans of the plan chooser (0x960450, docs/GAME_AI.md 16.4): from the second half
// on (minute 31+) a team that is level or ahead lets its ball man play it. It is a small state machine on the sub-stage
// word +0x1E4 (a fresh plan starts at stage 0, 0x961710 clears it): every tick first asks for the best free 45 degree
// sector heading (0x967760, kept in s1), then works one stage:
//
//   stage 0   "look for the next ball": a wide man may cross to the far-side runner (0x958200 / 0x95E500); otherwise
//             the lead a mate must have (by team phase) and the heading of the side's sector lists are prepared; with
//             the ball on him he plays a mate in his lane (0x9550C0), or searches his ten team-mates for one who is
//             ahead of him, within a tolerance of his aim and unmarked, and goes to stage 3 with him; with nobody it
//             falls back to plan 0
//   stage 2   scans the team-mates ahead of him and within 67.5 degrees of his aim for a receiver (0x961660 action 14)
//   stage 3   "play it to that mate" (+0x1E8 = his id): while the ball is not on him he keeps asking for the pass
//             event, with the ball on him and the mate in line, lane free and unmarked he queues the pass requests
//   stage 16  a far-side runner (0x958200) becomes the target and the tick goes straight on in stage 17
//   stage 17  checks the pass lane toward the runner (0x9584B0) and either asks for the pass event, or looks for a
//             free lane (0x949160) and a heading to run (0x96D0A0)
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared), hex offsets. The function is resumable: every
// call goes through the table with its own original call site (PES6_CALL) and every backward branch of the original,
// taken, is a PES6_BACK (32 cycles and a possible stop). Every register is left as the original leaves it (the
// 128-bit halves are kept by the 64-bit setters), because the callees read the arguments and the game's later code
// can see the scratch registers: the lines that look like plain arithmetic on registers are that footprint.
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

        // The 192-byte frame: ra at +160, s8..s0 below it (128 bit each), f20 at +0.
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
            Leave,   // the tick is over (an action was queued, a plan or stage changed, or nothing more to try)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 player id (1..22)
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kVelX = 0xF0;           // float, per tick
        constexpr uint32_t kVelZ = 0xF8;           // float, per tick
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kBearingToId = 0x128;   // u16[id]: bearing from this player to player id
        constexpr uint32_t kDistance2ToId = 0x158; // u32[id]: squared distance to player id
        constexpr uint32_t kStage = 0x1E4;         // u32 sub-stage of the plan (0 = just started)
        constexpr uint32_t kTargetMate = 0x1E8;    // u32 id of the team-mate he is playing to (255 = none)
        constexpr uint32_t kStageTimer = 0x1F4;    // u32 countdown
        constexpr uint32_t kCommandCount = 0x219;  // u8 commands issued since the last reset (cleared by 0x961AB0)

        // ---- the stages --------------------------------------------------------------------------------------------
        constexpr uint32_t kStageStart = 0, kStagePickReceiver = 2, kStagePlayToMate = 3, kStageFarRunnerFound = 16,
                           kStageFarRunnerPass = 17;

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;      // + 26880 * team + 840 * slot: squad record
        constexpr uint32_t kSquadTeamStride = 26880, kSquadSlotStride = 840;
        constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 576 bytes each, index = player id (mod 23)
        constexpr uint32_t kBallOwner = 0x591E4C;       // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kDesignatedMen = 0x591E19;   // u8 x2: the two men the pass-refusal flag lets through
        constexpr uint32_t kMidAttackX = 0x591E88;      // float[side]
        constexpr uint32_t kStageTimerReload = 0x5926EC; // u8
        constexpr uint32_t kPassWindowTicks = 0x5926F0;  // u8 timer loaded when the pass is released
        constexpr uint32_t kTacticWing = 0x5A216A;       // u8 per team (+360 * team): wing-play tactic byte
        constexpr uint32_t kPlayPhase = 0xCB5382;        // u8 (0 dead ball, 2+ live)
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]
        constexpr uint32_t kSideTargetWord = 0xCB5368;   // u32[side]: the mate the pass command is for
        constexpr uint32_t kPassRefusedFlag = 0xCB53BD;  // u8[side]: set (to the reload value) when a pass was just asked for
        constexpr uint32_t kPassCounter = 0xCB5399;      // u8: passes asked for
        constexpr uint32_t kHeadingListSide0 = 0xCB5408; // u8 list of sectors of side 0 (side 1: +9 bytes)
        constexpr uint32_t kHeadingThreshold = 0xCA9960; // u8[3] thresholds of the three list scans
        constexpr int32_t kBallPtr = -32252;             // gp-relative: pointer to the ball (Pes6Ball)
        constexpr uint32_t kBallLastToucherHalf = 0x5C;  // u16 in the ball: the heading of his last kick

        constexpr uint32_t kNoHeading = 0xFFFF;          // "no heading found"
        constexpr uint32_t kNoMate = 255;
        constexpr uint32_t kSector45 = 8192;             // 45 degrees

        // distances (squared, 1/256 m): the names say the metres
        constexpr uint32_t kDist2_12m = 0x900000;        // 12 m
        constexpr uint32_t kDist2_8m = 0x400000;         // 8 m

        // ---- the callees (docs/function_names.tsv) ----------------------------------------------------------------
        constexpr uint32_t kBestSectorHeading = 0x967760;    // Pes6Ai_BestSectorHeading(p) -> heading on the 45 degree grid
        constexpr uint32_t kRescaleRating = 0x288670;        // Pes6Attribute_Rescale
        constexpr uint32_t kRandomBelow = 0xBBB8C0;          // Pes6Random_Below(n)
        constexpr uint32_t kFarSideRunner = 0x958200;        // Pes6Ai_PickFarSideRunner(p) -> id or 0
        constexpr uint32_t kCrossToRunner = 0x95E500;        // the cross / switch of play to that runner (p, id)
        constexpr uint32_t kHeadingDistance = 0x9B3070;      // Pes6Heading_Distance(a, b): the shorter way, 0..0x8000
        constexpr uint32_t kTeamPhaseOf = 0x98ED30;          // Pes6Match_GetTeamPhase(id)
        constexpr uint32_t kFirstListEntryAbove = 0x952FE0;  // Pes6Util_FirstListEntryAboveThreshold
        constexpr uint32_t kAdjustKickAim = 0x9511D0;        // Pes6Ai_AdjustKickAimHeading(p, heading)
        constexpr uint32_t kWriteCodeEntry = 0x96D0A0;       // Pes6Player_WriteCodeEntry(p, heading, 0): the run order
        constexpr uint32_t kSetCarrierPlan = 0x961710;       // Pes6Ai_SetCarrierPlan(p, plan)
        constexpr uint32_t kBindSlotIndex = 0x960F50;        // Pes6Player_BindSlotIndex(p, stage): writes +0x1E4
        constexpr uint32_t kFramesToTicks = 0x2AE670;        // frames -> ticks (not random)
        constexpr uint32_t kPickReceiverInLane = 0x9550C0;   // Pes6Ai_PickPassReceiverInLane(p) -> id or 0
        constexpr uint32_t kTestPitchZoneC = 0x98F750;       // Pes6Player_TestPitchZoneC(p)
        constexpr uint32_t kIsConeClear = 0x952420;          // Pes6Ai_IsConeClear(p, heading, half angle, dist2): 1 = clear
        constexpr uint32_t kFirstIdOfSide = 0xAFBAB0;        // Pes6Util_ByteBelowTwelveGivesOne(id): 1 or 12
        constexpr uint32_t kIsOnPitch = 0xBDB8B0;            // Pes6Player_IsOnPitch(record)
        constexpr uint32_t kIsPlayInOwnHalf = 0x98F7E0;      // Pes6Ai_IsPlayInOwnHalf(p)
        constexpr uint32_t kTacticRowSlot = 0x962900;        // Pes6Tactic_RowSlotLookup(record, 6)
        constexpr uint32_t kMinIndexedWordBelow = 0x9909D0;  // Pes6Ai_MinIndexedWordBelow(p, dist2): 1 = an opponent is that close
        constexpr uint32_t kStartCarrierAction = 0x961660;   // (p, action 14, 3): the carry-start / action setter
        constexpr uint32_t kQueueEvent = 0xC04830;           // Pes6Match_FindOrAddEventRecord(p, kind, mate)
        constexpr uint32_t kQueueRequest = 0xC04AD0;         // Pes6Ai_QueueCarrierRequest(p, kind)
        constexpr uint32_t kIsMateHandy = 0x967430;          // (p, mate record): 1 = the mate is handled elsewhere (see 3d)
        constexpr uint32_t kPointBearing = 0x9B34C0;         // Pes6Math_PointBearing(f12,f13 -> f14,f15)
        constexpr uint32_t kPickSectorCandidate = 0x950A00;  // Pes6Player_PickSectorCandidate(heading, 3, threshold)
        constexpr uint32_t kTryPassToMate = 0x948F20;        // (p, heading, 50, 90 deg, 0, 2, mate): id of the pass receiver or 255
        constexpr uint32_t kSetPendingEvent = 0x961C80;      // Pes6Player_SetPendingEvent(p, id, 1, 0)
        constexpr uint32_t kHeadingTurnToward = 0x9B32D0;    // Pes6Heading_TurnToward(current, target, step)
        constexpr uint32_t kSetPlanCommand = 0x961AB0;       // Pes6Player_SetPlanCommand(p, 255, 254, 8192, reset = 1)
        constexpr uint32_t kTryPassAlongHeading = 0x949020;  // Pes6Ai_TryPassAlongHeading(p, heading, power, cone)
        constexpr uint32_t kPassLaneOrRunSpace = 0x9584B0;   // Pes6Ai_CarrierPassLaneOrRunSpaceCheck(p, bearing, dist2)
        constexpr uint32_t kFindLaneMate = 0x949160;         // the lane test: id of a mate in the lane (cone given) or 255
        constexpr uint32_t kOctantByte = 0x952A50;           // Pes6Math_OctantByteFromBearing(bearing)
        constexpr uint32_t kPickFreeHeading = 0x9513C0;      // Pes6Ai_PickFreeHeading(p, wanted, &blocked)
        constexpr uint32_t kCarrierPressure = 0x964B40;      // Pes6Ai_CarrierPressure(p): 0 other, 1 free, 2 pressed

        // div / mult as the recompiled code leaves HI and LO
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
                c->lo = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        void multiply(R5900Context *c, int32_t a, int32_t b)
        {
            const int64_t result = int64_t(a) * int64_t(b);
            c->lo = uint64_t(int64_t(int32_t(result)));
            c->hi = uint64_t(int64_t(int32_t(result >> 32)));
        }

        struct Plan14Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan14Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            // ---- the carrier (s0) and plain memory reads ------------------------------------------------------------
            uint32_t carrier() const { return r.u32(s0); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint32_t rd8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint32_t rd16(uint32_t addr) const { return g.read<uint16_t>(addr); }
            uint32_t rd32(uint32_t addr) const { return g.read<uint32_t>(addr); }

            // ---- FPU register moves the original does with mtc1 / cvt.s.w / lwc1 ---------------------------------------
            void mtc1(int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, sizeof(bits)); }
            void cvtSW(int fd, int fs) // cvt.s.w fd, fs: the word in fs becomes a float
            {
                int32_t word;
                std::memcpy(&word, &c->f[fs], sizeof(word));
                c->f[fd] = FPU_CVT_S_W(word);
            }
            void lwc1(int f, uint32_t addr) { c->f[f] = g.read<float>(addr); }

            // ---- shared pieces -------------------------------------------------------------------------------------

            // The record base is v0 + v1 after this: 0x58E5B0 + 576 * a0 (shifts as the original).
            void recordAddressFromIndex()
            {
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
            }

            // The scan of his ten team-mates starts at the last mate of his side: the first id of his side (0xAFBAB0:
            // 1 or 12) + 10, i.e. id 11 or 22, and walks down 576 bytes per mate. Asked twice by the original (the
            // second call only when the first answer + 10 is not 255). Leaves v0 + v1 = the record, a0 = its id.
            // `site1` and `site2` are the call sites of this instance.
            Flow lastMateRecord(uint32_t site1, uint32_t site2)
            {
                PES6_CALL(kFirstIdOfSide, site1);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                r.s32(v1, r.u32(v1) + 10);
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(kFirstIdOfSide, site2);
                    r.u64(v0, r(v0) & 0xFF);
                    r.s32(a0, r.u32(v0) + 10);
                }
                recordAddressFromIndex();
                return Flow::Next;
            }

            // The squad rating byte of the carrier at +offset: v0 = byte, v1 = the team's row, a2 = 105 * team, a0 = the
            // byte & 0x7F (the argument of the rescale). Leaves a1 to the caller.
            void squadAttribute(uint32_t team, uint32_t slot, uint32_t offset)
            {
                const uint32_t row = kSquadTable + kSquadTeamStride * team;
                r.s32(a2, 105 * team);
                r.s32(v1, row);
                r.u64(v0, rd8(row + kSquadSlotStride * slot + offset));
                r.u64(a0, r(v0) & 0x7F);
            }

            // s1 (a squared distance, unsigned 32 bit) as a float in f1: the compiler's unsigned conversion
            // (bltzl / srl / andi / or / mtc1 / cvt.s.w, add.s to undo the halving).
            void squaredDistanceToFloat()
            {
                if (int32_t(r.u32(s1)) < 0)
                {
                    r.s32(v1, r.u32(s1) >> 1); // the likely branch's delay slot
                    r.u64(v0, r(s1) & 1);
                    r.u64(v1, r(v1) | r(v0));
                    mtc1(0, r.u32(v1));
                    cvtSW(1, 0);
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[1]);
                }
                else
                {
                    mtc1(0, r.u32(s1));
                    cvtSW(1, 0);
                }
            }

            // ==========================================================================================================
            // The tick.
            // ==========================================================================================================
            Flow run()
            {
                r.u64(s0, r(a0));
                // The aim snapped to the 45 degree grid (s1 = the heading of the best free sector, 0xFFFF = none).
                PES6_CALL(kBestSectorHeading, 0x9552e0); // f20 = the float of the stage-frame save is already done
                r.s32(a1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                r.s32(v1, kStageFarRunnerPass);
                r.s32(a0, wordOf(kStage));
                r.u64(s1, r(v0) & 0xFFFF);
                mtc1(0, r.u32(a1));
                cvtSW(20, 0); // f20 = the direction he attacks along x (+1 / -1) as a float: the "goal sign"
                if (r(a0) == r(v1))
                    return stage17();
                r.s32(v1, kStageFarRunnerFound);
                if (r(a0) == r(v1))
                {
                    r.u64(a0, r(s0));
                    return stage16();
                }
                r.s32(v1, kStagePlayToMate);
                if (r(a0) == r(v1))
                    return stage3();
                r.s32(v1, kStagePickReceiver);
                if (r(a0) == r(v1))
                {
                    r.u64(a0, byteOf(kId));
                    return stage2();
                }
                if (r(a0) == 0)
                {
                    r.u64(a2, byteOf(kTeam));
                    return stage0();
                }
                return Flow::Leave; // another stage: this plan has nothing to do
            }

            // ==========================================================================================================
            // Stage 0.
            // ==========================================================================================================
            Flow stage0()
            {
                Flow f = crossToFarSideRunner();
                if (f != Flow::Next) return f;
                f = readSectorListsByPhase();
                if (f != Flow::Next) return f;
                r.s32(v0, 0x590000);
                r.u64(v0, rd8(kBallOwner));
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    return ballOnHim();
                }
                return runAlongListHeading();
            }

            // 0x955338. How eager he is to switch the play: a number of dice faces built from his wing attribute
            // (+0x74 rescaled) - the more eager, the fewer faces. A wide man (more than 22.7 m from the centre line)
            // whose best sector is turned more than 11 degrees off his aim crosses to the far-side runner (0x95E500)
            // when random(faces) comes up 0.
            Flow crossToFarSideRunner()
            {
                const uint32_t team = r.u32(a2), slot = byteOf(kSlot);
                r.s32(a1, 30);
                r.u64(s2, 10);
                squadAttribute(team, slot, 0x74);
                PES6_CALL(kRescaleRating, 0x955380);
                // faces = 10 + (99 - rescaled) / 5 (the compiler's multiply by 0x66666667)
                r.s32(a0, 99);
                r.s32(v1, 0x66660000);
                r.s32(a0, r.u32(a0) - r.u32(v0));
                r.u64(v0, r(v1) | 0x6667);
                multiply(c, int32_t(r.u32(v0)), int32_t(r.u32(a0)));
                r.s32(v1, r.u32(a0) >> 31);
                r.u64(v0, c->hi);
                r.s32(a0, 150);
                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, r(v0) & 0xFFFF);
                r.s32(v0, r.u32(s2) + r.u32(v0));
                r.u64(s3, r(v0) & 0xFFFF);
                PES6_CALL(kRandomBelow, 0x9553bc); // random(150)
                // his team's wing-play tactic byte: a roll below it halves the faces (twice as eager)
                const uint32_t team2 = byteOf(kTeam);
                r.u64(a1, team2);
                r.s32(a1, 15 * team2);
                r.s32(a0, 360 * team2);
                r.u64(v1, rd8(kTacticWing + 360 * team2));
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at))
                {
                    r.s32(v0, r.u32(s3) >> 1);
                    r.u64(s3, r(v0) & 0xFFFF);
                }
                // while the play is not yet live (phase < 2) a hundred more faces: practically never
                r.s32(v0, 0xCB0000);
                r.u64(v0, rd8(kPlayPhase));
                r.u64(at, r.s(v0) < 2);
                if (r(at))
                {
                    r.s32(v0, r.u32(s3) + 100);
                    r.u64(s3, r(v0) & 0xFFFF);
                }
                r.u64(a0, r(s0));
                PES6_CALL(kFarSideRunner, 0x95541c); // the id of the best mate on the far flank, 0 = none
                r.u64(s2, r(v0) & 0xFF);
                if (r(s2) == 0)
                    return Flow::Next;
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s1));
                PES6_CALL(kHeadingDistance, 0x955434); // the best sector against his aim
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 2049); // within 11.25 degrees: no reason to switch
                if (r(at))
                    return Flow::Next;
                r.u64(a0, r(s3) & 0xFFFF);
                PES6_CALL(kRandomBelow, 0x95544c);
                if (r(v0) != 0)
                    return Flow::Next;
                lwc1(0, carrier() + kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45B5DAAB); // 5819.67 = 22.7 m
                mtc1(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Flow::Next; // not wide enough
                r.u64(a1, r(s2) & 0xFF);
                r.u64(a0, r(s0));
                PES6_CALL(kCrossToRunner, 0x955484); // Pes6Ai_CrossToFarSideRunner(p, runner)
                return Flow::Leave;
            }

            // 0x955494. The lead a team-mate must have over him (in metres, kept in s3) follows the team phase
            // (phase 0/1: 8 m, 2: 6 m, 3: 4 m, else 0), then the three sector lists of his side are scanned for the
            // first sector above each of the three thresholds (0x952FE0): s4 = the heading found, 0xFFFF = none.
            Flow readSectorListsByPhase()
            {
                r.u64(a0, byteOf(kId));
                PES6_CALL(kTeamPhaseOf, 0x955494);
                r.u64(v1, r(v0) & 0xFF);
                uint32_t lead = 0;
                if (r(v1) == 0)
                {
                    lead = 8;
                }
                else
                {
                    r.s32(v0, 1);
                    if (r(v1) == r(v0))
                    {
                        lead = 8;
                    }
                    else
                    {
                        r.s32(v0, 2);
                        if (r(v1) == r(v0))
                        {
                            lead = 6;
                        }
                        else
                        {
                            r.s32(v0, 3);
                            lead = (r(v1) == r(v0)) ? 4 : 0;
                        }
                    }
                }
                r.u64(s3, lead);
                r.u64(v0, kNoHeading);
                r.u64(s2, 0);
                r.u64(s4, r(v0) & 0xFFFF);
                for (;;)
                {
                    r.u64(v1, r(s4) & 0xFFFF);
                    r.u64(v0, kNoHeading);
                    if (r(v1) == r(v0)) // no heading yet: scan the next list
                    {
                        const bool firstSide = byteOf(kSide) == 0;
                        r.u64(v1, r(s2) & 0xFFFF);
                        r.s32(v0, 0xCB0000);
                        r.s32(v0, r.u32(v0) + uint32_t(-26272) + r.u32(v1));
                        r.s32(a0, firstSide ? kHeadingListSide0 : kHeadingListSide0 + 9);
                        r.u64(a2, rd8(r.u32(v0)));
                        r.s32(a1, 3);
                        PES6_CALL(kFirstListEntryAbove, firstSide ? 0x95551c : 0x95554c);
                        r.u64(s4, r(v0) & 0xFFFF);
                    }
                    r.s32(v0, r.u32(s2) + 1);
                    r.u64(s2, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(s2) < 3);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x955564, 0x9554e4);
                }
                return Flow::Next;
            }

            // 0x955e44 / 0x95557c. No ball on him, or no mate found: carry on toward the heading of the sector lists
            // (adjusted for a wide man, 0x9511D0) with the run order 0x96D0A0, or with no heading at all give the
            // plan up (plan 0).
            Flow runAlongListHeading()
            {
                r.u64(v1, r(s4) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0));
                    r.u64(a1, 0);
                    PES6_CALL(kSetCarrierPlan, 0x955e44);
                    return Flow::Leave;
                }
                r.u64(a1, r(s4));
                r.u64(a0, r(s0));
                PES6_CALL(kAdjustKickAim, 0x955590);
                r.u64(a0, r(s0));
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a2, 0);
                PES6_CALL(kWriteCodeEntry, 0x9555a0);
                return Flow::Leave;
            }

            // 0x955a18. The ball is on somebody (the usual case).
            Flow ballOnHim()
            {
                // a team-mate in his lane (0x9550C0): play to him at once, stage 3
                PES6_CALL(kPickReceiverInLane, 0x955a18);
                r.u64(s2, r(v0) & 0xFF);
                if (r(s2) != 0)
                {
                    r.u64(a0, r(s0));
                    return playToMate(0x955d3c, 0x955d44);
                }
                // How far off his aim the best sector may be before he does not search for a mate (s2, a heading
                // tolerance): 56 degrees with a clear way, wider (67.5 / 90 degrees) the more crowded it is; the cone
                // tests are 9 / 7 m and 6 / 4 m long, depending on whether the play is in the attacking third (zone C)
                r.u64(a0, r(s0));
                r.u64(s2, 10240);
                PES6_CALL(kTestPitchZoneC, 0x955a30);
                if (r(v0) != 0)
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, r(s0));
                    r.s32(a2, kSector45);
                    r.s32(a3, 0x510000); // 9 m
                    PES6_CALL(kIsConeClear, 0x955a4c);
                    if (r(v0) != 0)
                    {
                        r.u64(a1, halfOf(kTargetBearing));
                        r.u64(a0, r(s0));
                        r.s32(a2, 12288);
                        r.s32(a3, 0x240000); // 6 m
                        PES6_CALL(kIsConeClear, 0x955d64);
                        if (r(v0) != 0)
                        {
                            PES6_BACK(0x955d6c, 0x955a80);
                        }
                        else
                        {
                            r.u64(s2, 12288);
                            PES6_BACK(0x955d74, 0x955a80);
                        }
                    }
                    else
                    {
                        r.u64(s2, 16384);
                    }
                }
                else
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, r(s0));
                    r.s32(a2, kSector45);
                    r.s32(a3, 0x310000); // 7 m
                    PES6_CALL(kIsConeClear, 0x955a6c);
                    if (r(v0) != 0)
                    {
                        r.u64(a1, halfOf(kTargetBearing));
                        r.u64(a0, r(s0));
                        r.s32(a2, 12288);
                        r.s32(a3, 0x100000); // 4 m
                        PES6_CALL(kIsConeClear, 0x955d84);
                        if (r(v0) != 0)
                        {
                            PES6_BACK(0x955d8c, 0x955a80);
                        }
                        else
                        {
                            r.u64(s2, 12288);
                            PES6_BACK(0x955d94, 0x955a80);
                        }
                    }
                    else
                    {
                        r.u64(s2, 16384);
                    }
                }
                // The best sector must be within that tolerance of his aim for the search to be worth it; else he
                // carries on along the list heading.
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s1));
                PES6_CALL(kHeadingDistance, 0x955a84);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r(s2) & 0xFFFF);
                r.u64(at, r.s(v1) < r.s(v0));
                if (!r(at))
                {
                    PES6_BACK(0x955a98, 0x95557c);
                    return runAlongListHeading();
                }
                return searchMateToPassTo();
            }

            // Stage 3 is entered with the mate (s2 or s3) in +0x1E8 and a timer of 100 frames: 0x960F50(p, 3).
            // `siteBind` is the call site of this instance's 0x960F50, `siteTicks` of its frames-to-ticks.
            // Entered with a0 = the carrier, the mate's id in s2.
            Flow playToMate(uint32_t siteBind, uint32_t siteTicks)
            {
                r.s32(a1, kStagePlayToMate);
                PES6_CALL(kBindSlotIndex, siteBind);
                r.s32(a0, 100);
                PES6_CALL(kFramesToTicks, siteTicks);
                r.u64(v1, r(s2) & 0xFFFF);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                g.write<uint32_t>(carrier() + kTargetMate, r.u32(v1));
                return Flow::Leave;
            }

            // 0x955aa0. The search for a mate to play to: up to two passes (s8 = 0 strict, 1 relaxed) over his ten
            // team-mates; in each the best candidate (s3 = his id) is the first mate who is ahead of him by the lead
            // (s6 = lead * 256) and far enough (the distance limits differ by pass and by half), whose bearing is
            // close to his aim, and who has no opponent within 7 m (0x9909D0). Nobody: plan 0.
            Flow searchMateToPassTo()
            {
                r.u64(v0, r(s3) & 0xFFFF);
                r.u64(s8, 0);
                r.s32(s6, r.u32(v0) << 8);
                for (;;)
                {
                    r.u64(a0, byteOf(kId));
                    r.u64(s3, 0);
                    Flow f = lastMateRecord(0x955ab0, 0x955acc);
                    if (f == Flow::Stopped) return f;
                    r.u64(s4, 0);
                    r.u64(s7, r(s8) & 0xFFFF);
                    r.s32(s5, r.u32(v0) + r.u32(v1));
                    for (;;)
                    {
                        const Cand k = mateCandidate();
                        if (k == Cand::Stopped) return Flow::Stopped;
                        if (k == Cand::Picked) break;
                        // next team-mate
                        r.s32(v0, r.u32(s4) + 1);
                        r.u64(s4, r(v0) & 0xFFFF);
                        r.u64(v0, r.s(s4) < 10);
                        r.s32(s5, r.u32(s5) - 576);
                        if (!r(v0))
                            break;
                        PES6_BACK(0x955cfc, 0x955afc);
                    }
                    r.u64(v0, r(s3) & 0xFFFF);
                    if (r(v0) != 0)
                        return playToChosenMate();
                    r.s32(v0, r.u32(s8) + 1);
                    r.u64(s8, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(s8) < 2);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x955d20, 0x955aac);
                }
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                PES6_CALL(kSetCarrierPlan, 0x955d2c); // nobody to play to: plan 0
                return Flow::Leave;
            }

            enum class Cand { Skip, Picked, Stopped };

            // One of the ten team-mates (record s5) in the search above.
            Cand mateCandidate()
            {
                r.u64(a0, r(s5));
                if (!callPlain(kIsOnPitch, 0x955afc)) return Cand::Stopped;
                return mateCandidateAfterOnPitchCheck();
            }

            Cand mateCandidateAfterOnPitchCheck()
            {
                if (r(v0) == 0 || r(s0) == r(s5))
                    return Cand::Skip; // off the pitch, or himself
                // ahead of him: goal sign * mate x must beat goal sign * his x + lead * 256
                mtc1(1, r.u32(s6));
                r.u64(v0, rd8(r.u32(s5) + kId));
                mtc1(0, 0);
                cvtSW(1, 1);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(s0) + r.u32(v0));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                lwc1(0, r.u32(s5) + kPosX);
                lwc1(2, carrier() + kPosX);
                c->f[0] = FPU_MUL_S(c->f[20], c->f[0]);
                c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[20], c->f[2]));
                const bool notAhead = r.compare(FPU_C_OLT_S(c->f[0], c->f[1]));
                r.s32(s1, rd32(r.u32(v0) + kDistance2ToId)); // delay slot: the squared distance to this mate
                if (notAhead)
                    return Cand::Skip;
                // far enough from him: in the first pass beyond 26 m in his own half (12 m elsewhere), in the second
                // pass beyond 13 m in his own half (8 m elsewhere)
                if (r(s7) == 0)
                {
                    r.u64(a0, r(s0));
                    if (!callPlain(kIsPlayInOwnHalf, 0x955b58)) return Cand::Stopped;
                    if (r(v0) != 0)
                    {
                        squaredDistanceToFloat();
                        r.s32(v0, 0x4C2CE837); // 4.5e7 = (26.2 m)^2
                        mtc1(0, r.u32(v0));
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                            return Cand::Skip;
                    }
                    else
                    {
                        r.s32(at, kDist2_12m);
                        r.u64(at, r(s1) < r(at));
                        if (r(at))
                            return Cand::Skip;
                    }
                }
                else
                {
                    r.u64(a0, r(s0));
                    if (!callPlain(kIsPlayInOwnHalf, 0x955bd0)) return Cand::Stopped;
                    if (r(v0) != 0)
                    {
                        squaredDistanceToFloat();
                        r.s32(v0, 0x4B2CE837); // 1.125e7 = (13.1 m)^2
                        mtc1(0, r.u32(v0));
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                            return Cand::Skip;
                    }
                    else
                    {
                        r.s32(v0, kDist2_8m);
                        r.u64(v0, r(s1) < r(v0));
                        if (r(v0) != 0)
                            return Cand::Skip;
                    }
                }
                return mateAimedAt();
            }

            // 0x955c40. The mate passed the distance tests: his bearing against the aim (s2 = the difference, halved
            // when a roll of random(60) is below the mate's tactic-row byte (0x962900), i.e. the favoured receivers
            // count as nearer to the aim). The difference then picks how the candidate is taken:
            //   < 33.75 degrees: he is the pick when nobody was picked yet
            //   33.75 .. 56.25:  the pick when nobody was, else replaces the earlier pick one time in three
            //   56.25 .. 78.75:  the same, one time in five
            //   wider:           never
            // and a picked mate must have no opponent within 7 m (0x9909D0) to end the search; otherwise the search
            // goes on with the next mate and may still replace the pick.
            Cand mateAimedAt()
            {
                r.u64(v0, rd8(r.u32(s5) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(a1, rd16(r.u32(v0) + kBearingToId));
                r.u64(a0, halfOf(kAimHeading));
                if (!callPlain(kHeadingDistance, 0x955c50)) return Cand::Stopped;
                r.u64(s2, r(v0) & 0xFFFF);
                r.s32(a0, 60);
                if (!callPlain(kRandomBelow, 0x955c5c)) return Cand::Stopped;
                r.u64(s1, r(v0));
                r.u64(a0, r(s5));
                r.s32(a1, 6);
                if (!callPlain(kTacticRowSlot, 0x955c6c)) return Cand::Stopped;
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s1) < r.s(v0));
                if (r(at))
                {
                    r.u64(v0, r(s2) & 0xFFFF);
                    r.s32(v0, r.u32(v0) >> 1);
                    r.u64(s2, r(v0) & 0xFFFF);
                }
                r.u64(v1, r(s2) & 0xFFFF);
                r.u64(v0, r.s(v1) < 6144);
                if (r(v0))
                {
                    r.u64(v0, r(s3) & 0xFFFF);
                    if (r(v0) != 0)
                    {
                        if (!backPlain(0x955d9c, 0x955cd0)) return Cand::Stopped;
                    }
                    else
                    {
                        r.u64(s3, rd8(r.u32(s5) + kId));
                        if (!backPlain(0x955da4, 0x955cd0)) return Cand::Stopped;
                    }
                    return mateNotMarked();
                }
                r.u64(v0, r.s(v1) < 10240);
                if (r(v0))
                {
                    r.u64(v0, r(s3) & 0xFFFF);
                    if (r(v0) != 0)
                    {
                        r.s32(a0, 3);
                        if (!callPlain(kRandomBelow, 0x955dc8)) return Cand::Stopped;
                        if (r(v0) != 0)
                        {
                            if (!backPlain(0x955dd0, 0x955cd0)) return Cand::Stopped;
                            return mateNotMarked();
                        }
                        if (!backPlain(0x955dd8, 0x955dc0)) return Cand::Stopped;
                    }
                    r.u64(s3, rd8(r.u32(s5) + kId)); // the delay slot of the b at 0x955dc0
                    if (!backPlain(0x955dc0, 0x955cd0)) return Cand::Stopped;
                    return mateNotMarked();
                }
                r.u64(at, r.s(v1) < 14336);
                if (!r(at))
                    return mateNotMarked();
                r.u64(v0, r(s3) & 0xFFFF);
                if (r(v0) != 0)
                {
                    r.s32(a0, 5);
                    if (!callPlain(kRandomBelow, 0x955de0)) return Cand::Stopped;
                    if (r(v0) != 0)
                    {
                        if (!backPlain(0x955de8, 0x955cd0)) return Cand::Stopped;
                        return mateNotMarked();
                    }
                    if (!backPlain(0x955df0, 0x955cc8)) return Cand::Stopped;
                }
                r.u64(s3, rd8(r.u32(s5) + kId));
                return mateNotMarked();
            }

            // A taken backward branch of the original at `site` toward `head`: false = stop here.
            bool backPlain(uint32_t site, uint32_t head)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return !g.backEdge(head);
            }

            // A call with its own site (the caller has set the arguments and the delay slot).
            bool callPlain(uint32_t target, uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }

            // 0x955cd0. The pick (or the mate under test) must have no opponent within 7 m, else the search goes on
            // with the next team-mate; with nobody near him the mate is the pick and the search ends.
            Cand mateNotMarked()
            {
                r.u64(a0, r(s5));
                r.s32(a1, 0x310000); // 7 m
                if (!callPlain(kMinIndexedWordBelow, 0x955cd4)) return Cand::Stopped;
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) != 0)
                    return Cand::Skip;
                r.u64(s3, rd8(r.u32(s5) + kId));
                return Cand::Picked;
            }

            // 0x955df8. A mate is picked (s3): stage 3, a timer of 100 frames, the run order toward his bearing.
            Flow playToChosenMate()
            {
                r.u64(a0, r(s0));
                r.s32(a1, kStagePlayToMate);
                PES6_CALL(kBindSlotIndex, 0x955dfc);
                r.s32(a0, 100);
                PES6_CALL(kFramesToTicks, 0x955e04);
                r.u64(v1, r(s3) & 0xFFFF);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                r.s32(v0, r.u32(v1) << 1);
                g.write<uint32_t>(carrier() + kTargetMate, r.u32(v1));
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(a1, rd16(r.u32(v0) + kBearingToId));
                r.u64(a0, r(s0));
                PES6_CALL(kAdjustKickAim, 0x955e24);
                r.u64(a0, r(s0));
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a2, 0);
                PES6_CALL(kWriteCodeEntry, 0x955e34);
                return Flow::Leave;
            }

            // ==========================================================================================================
            // Stage 2: look for a receiver for the action-14 ball.
            // ==========================================================================================================
            Flow stage2()
            {
                r.u64(s2, 0);
                Flow f = lastMateRecord(0x9555b0, 0x9555cc);
                if (f != Flow::Next) return f;
                r.u64(s3, 0);
                r.s32(s1, r.u32(v0) + r.u32(v1));
                // first pass: the first mate who is ahead, 12 m away, within 33.6 m across and 67.5 degrees of the aim
                for (;;)
                {
                    const Cand k = stage2Candidate(false);
                    if (k == Cand::Stopped) return Flow::Stopped;
                    r.s32(v0, r.u32(s3) + 1);
                    r.u64(s3, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(s3) < 10);
                    r.s32(s1, r.u32(s1) - 576);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x955e84, 0x9555f8);
                }
                r.u64(v0, r(s2) & 0xFFFF);
                if (r(v0) == 0)
                {
                    // second pass with dice: it re-scans the same mates under the same tests (so it finds the same
                    // nobody), the dice only replace a pick already made
                    r.u64(a0, byteOf(kId));
                    f = lastMateRecord(0x955e98, 0x955eb4);
                    if (f != Flow::Next) return f;
                    r.u64(s3, 0);
                    r.s32(s1, r.u32(v0) + r.u32(v1));
                    for (;;)
                    {
                        const Cand k = stage2Candidate(true);
                        if (k == Cand::Stopped) return Flow::Stopped;
                        r.s32(v0, r.u32(s3) + 1);
                        r.u64(s3, r(v0) & 0xFFFF);
                        r.u64(v0, r.s(s3) < 10);
                        r.s32(s1, r.u32(s1) - 576);
                        if (!r(v0))
                            break;
                        PES6_BACK(0x955ffc, 0x955ee0);
                    }
                    PES6_BACK(0x956004, 0x955f80);
                    r.u64(v0, r(s2) & 0xFFFF);
                    if (r(v0) == 0)
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, 0);
                        PES6_CALL(kSetCarrierPlan, 0x955f90); // nobody to play to: plan 0
                        PES6_BACK(0x955f98, 0x955a10);
                        return Flow::Leave;
                    }
                }
                // a receiver (s2): action 14 with the argument 3, a timer of 100 frames, the target
                r.u64(a0, r(s0));
                r.s32(a1, 14);
                r.s32(a2, 3);
                PES6_CALL(kStartCarrierAction, 0x956010);
                r.s32(a0, 100);
                PES6_CALL(kFramesToTicks, 0x956018);
                r.u64(v1, r(s2) & 0xFFFF);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                g.write<uint32_t>(carrier() + kTargetMate, r.u32(v1));
                PES6_BACK(0x956028, 0x955a10);
                return Flow::Leave;
            }

            // One mate (record s1) of the receiver scans of stage 2. `dice` = the second pass, which lets a later mate
            // replace the pick: one in three for a bearing 33.75 .. 56.25 degrees off the aim, one in five for
            // 56.25 .. 67.5; in the first pass the first mate is the pick.
            Cand stage2Candidate(bool dice)
            {
                const uint32_t siteOnPitch = dice ? 0x955ee0 : 0x9555f8;
                r.u64(a0, r(s1));
                if (!callPlain(kIsOnPitch, siteOnPitch)) return Cand::Stopped;
                if (r(v0) == 0 || r(s0) == r(s1))
                    return Cand::Skip;
                // ahead of him on the goal axis
                r.u64(a0, rd8(r.u32(s1) + kId));
                lwc1(1, r.u32(s1) + kPosX);
                lwc1(0, carrier() + kPosX);
                r.s32(v0, r.u32(a0) << 2);
                r.s32(v0, r.u32(s0) + r.u32(v0));
                c->f[1] = FPU_MUL_S(c->f[20], c->f[1]);
                c->f[0] = FPU_MUL_S(c->f[20], c->f[0]);
                const bool behind = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.s32(v1, rd32(r.u32(v0) + kDistance2ToId)); // delay slot
                if (behind)
                    return Cand::Skip;
                r.s32(v0, kDist2_12m);
                r.u64(v0, r(v1) < r(v0));
                if (r(v0) != 0)
                    return Cand::Skip; // nearer than 12 m
                // not more than 33.6 m across the pitch (|dz| <= 8601)
                lwc1(1, carrier() + kPosZ);
                lwc1(0, r.u32(s1) + kPosZ);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x46086400);
                mtc1(0, r.u32(v0));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Cand::Skip;
                r.s32(v0, r.u32(a0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(a1, rd16(r.u32(v0) + kBearingToId));
                r.u64(a0, halfOf(kAimHeading));
                if (!callPlain(kHeadingDistance, dice ? 0x955f3c : 0x955680)) return Cand::Stopped;
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v1) < 6144);
                if (r(v0))
                {
                    r.u64(v0, r(s2) & 0xFFFF);
                    if (r(v0) == 0)
                        r.u64(s2, rd8(r.u32(s1) + kId)); // the first mate within 33.75 degrees
                    return Cand::Skip;
                }
                r.u64(v0, r.s(v1) < 10240);
                if (r(v0))
                {
                    r.u64(v0, r(s2) & 0xFFFF);
                    if (!dice)
                    {
                        if (r(v0) == 0)
                            r.u64(s2, rd8(r.u32(s1) + kId));
                        return Cand::Skip;
                    }
                    if (r(v0) != 0)
                    {
                        r.s32(a0, 3);
                        if (!callPlain(kRandomBelow, 0x955fc8)) return Cand::Stopped;
                        if (r(v0) != 0)
                            return Cand::Skip;
                        if (!backPlain(0x955fd8, 0x955fc0)) return Cand::Stopped;
                    }
                    r.u64(s2, rd8(r.u32(s1) + kId));
                    return Cand::Skip;
                }
                r.u64(at, r.s(v1) < 12288);
                if (!r(at))
                    return Cand::Skip;
                r.u64(v0, r(s2) & 0xFFFF);
                if (!dice)
                {
                    if (r(v0) == 0)
                        r.u64(s2, rd8(r.u32(s1) + kId));
                    return Cand::Skip;
                }
                if (r(v0) != 0)
                {
                    r.s32(a0, 5);
                    if (!callPlain(kRandomBelow, 0x955fe0)) return Cand::Stopped;
                    if (r(v0) != 0)
                        return Cand::Skip;
                    if (!backPlain(0x955fe8, 0x955f78)) return Cand::Stopped;
                }
                r.u64(s2, rd8(r.u32(s1) + kId));
                return Cand::Skip;
            }

            // ==========================================================================================================
            // Stage 3: play it to the chosen mate (+0x1E8).
            // ==========================================================================================================
            Flow stage3()
            {
                r.s32(v1, wordOf(kTargetMate));
                r.s32(v0, 255);
                recordOfIdBeql(r.u32(v1));
                recordAddressFromIndex();
                r.u64(a0, r(s1));
                r.s32(s3, r.u32(v0) + r.u32(v1)); // s3 = the mate's record
                r.u64(v0, rd8(r.u32(s3) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(s4, rd16(r.u32(v0) + kBearingToId)); // the bearing to him
                r.u64(a1, r(s4));
                PES6_CALL(kHeadingDistance, 0x955710);
                r.u64(s2, r(v0) & 0xFFFF); // the best sector against that bearing
                r.s32(v0, 0x590000);
                r.u64(v1, rd8(kBallOwner));
                r.u64(v0, byteOf(kId));
                if (r(v1) == r(v0))
                {
                    r.u64(a1, halfOf(kTargetBearing)); // the likely branch's delay slot
                    return stage3BallOnHim();
                }
                return stage3BallNotOnHim();
            }

            // beql v1, 255 -> a0 = 1 in the delay slot, else div by 23 (the id modulo)
            void recordOfIdBeql(uint32_t id)
            {
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(id), 23);
                    r.u64(a0, c->hi);
                }
            }

            // 0x956030. The ball is on him. The mate must be within 45 degrees of his target bearing, the cone toward
            // it clear for 14 m, nobody within 8 m of him, and the best sector within 45 degrees of the target
            // bearing; then the pass is released: timer from 0x5926F0, request kinds 5 (and 8 when somebody is near),
            // the pass event, stage 4, plan 0. Any failed test goes to the ball-not-on-him branch below.
            Flow stage3BallOnHim()
            {
                r.u64(a0, r(s4));
                PES6_CALL(kHeadingDistance, 0x956030);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8192);
                if (!r(at))
                {
                    PES6_BACK(0x956040, 0x955730);
                    return stage3BallNotOnHim();
                }
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s0));
                r.s32(a2, 12288);
                r.s32(a3, 0xC40000); // 14 m
                PES6_CALL(kIsConeClear, 0x956054);
                if (r(v0) == 0)
                {
                    PES6_BACK(0x95605c, 0x955730);
                    return stage3BallNotOnHim();
                }
                r.u64(a0, r(s0));
                r.s32(a1, kDist2_8m);
                PES6_CALL(kMinIndexedWordBelow, 0x956068);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) != 0)
                {
                    PES6_BACK(0x956074, 0x955730);
                    return stage3BallNotOnHim();
                }
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s1));
                PES6_CALL(kHeadingDistance, 0x956080);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 8192);
                if (!r(at))
                {
                    PES6_BACK(0x956090, 0x955730);
                    return stage3BallNotOnHim();
                }
                r.s32(v0, 0x590000);
                r.u64(a0, r(s0));
                r.u64(v0, rd8(kPassWindowTicks));
                r.s32(a1, 5);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                PES6_CALL(kQueueRequest, 0x9560a8); // request kind 5
                r.u64(a0, r(s0));
                r.s32(a1, kDist2_8m);
                PES6_CALL(kMinIndexedWordBelow, 0x9560b4);
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 8);
                    PES6_CALL(kQueueRequest, 0x9560c8); // request kind 8: an opponent is near him
                }
                r.u64(a2, byteOf(kTargetMate));
                r.u64(a0, r(s0));
                r.s32(a1, 3);
                PES6_CALL(kQueueEvent, 0x9560d8); // the pass event (kind 3) for the mate
                r.u64(a0, r(s0));
                r.s32(a1, 4);
                PES6_CALL(kBindSlotIndex, 0x9560e4); // stage 4: the pass is on its way
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                PES6_CALL(kSetCarrierPlan, 0x9560f0); // plan 0
                return Flow::Leave;
            }

            // 0x955730. The ball is not (or not yet) on him: while the best sector is within 67.5 degrees of the
            // bearing to the mate, or the way is clear (10 m, 45 degrees) and the sector not wider than 90 degrees, he
            // just keeps asking for the pass event; otherwise (0x967430) either clears the plan command or steers
            // toward the point where the mate will be.
            Flow stage3BallNotOnHim()
            {
                r.u64(s2, r(s2) & 0xFFFF);
                r.u64(v0, r.s(s2) < 12288);
                if (r(v0))
                {
                    r.u64(a2, byteOf(kTargetMate)); // the likely branch's delay slot
                    r.u64(a0, r(s0));
                    r.s32(a1, 3);
                    PES6_CALL(kQueueEvent, 0x956104);
                    return Flow::Leave;
                }
                r.u64(a1, r(s4));
                r.u64(a0, r(s0));
                r.s32(a2, kSector45);
                r.s32(a3, 0x640000); // 10 m
                PES6_CALL(kIsConeClear, 0x95574c);
                bool askEvent = false;
                if (r(v0) == 0)
                {
                    r.u64(at, r.s(s2) < 16384);
                    askEvent = r(at) != 0;
                }
                if (askEvent)
                {
                    r.u64(a2, byteOf(kTargetMate));
                    r.u64(a0, r(s0));
                    r.s32(a1, 3);
                    PES6_CALL(kQueueEvent, 0x955770);
                    return Flow::Leave;
                }
                return stage3Approach();
            }

            // 0x956114
            Flow stage3Approach()
            {
                r.u64(a0, r(s0));
                r.u64(a1, r(s3));
                PES6_CALL(kIsMateHandy, 0x956118);
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    r.s32(a1, 255);
                    r.s32(a2, 254);
                    r.s32(a3, kSector45);
                    r.s32(t0, 1);
                    PES6_CALL(kSetPlanCommand, 0x95634c);
                    return Flow::Leave;
                }
                // Where will the mate be: the sum of the two distances (in metres) plus two ticks, each of them
                // moved on by its speed that many ticks: the bearing from his own future point to the mate's.
                lwc1(7, r.u32(s3) + kPosX);
                lwc1(3, carrier() + kPosX);
                c->f[0] = FPU_SUB_S(c->f[3], c->f[7]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                lwc1(6, r.u32(s3) + kPosZ);
                lwc1(5, carrier() + kPosZ);
                c->f[0] = FPU_SUB_S(c->f[5], c->f[6]);
                c->f[0] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x43800000); // 256.0
                c->f[1] = FPU_ADD_S(c->f[1], c->f[0]);
                mtc1(0, r.u32(v0));
                mtc1(2, 0);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                {
                    const int32_t ticks = FPU_CVT_W_S(c->f[0]);
                    std::memcpy(&c->f[0], &ticks, sizeof(ticks));
                }
                {
                    uint32_t bits;
                    std::memcpy(&bits, &c->f[0], sizeof(bits));
                    r.s32(v0, bits);
                }
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[3]));
                r.s32(v0, r.u32(v0) + 2);
                mtc1(1, r.u32(v0));
                lwc1(4, carrier() + kVelX);
                cvtSW(3, 1);
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[3]));
                lwc1(0, carrier() + kVelZ);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[5]));
                lwc1(1, r.u32(s3) + kVelX);
                c->f[13] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[0], c->f[3]));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[7]));
                c->f[14] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[3]));
                lwc1(0, r.u32(s3) + kVelZ);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[2], c->f[6]));
                c->f[15] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[0], c->f[3])); // the delay slot of the call
                PES6_CALL(kPointBearing, 0x95619c);
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s0));
                PES6_CALL(kAdjustKickAim, 0x9561a8);
                // Beyond the mid-attack line (goal sign * x not below goal sign * mid line) the sector threshold is 75,
                // before it 50: the sector candidate (0x950A00) nearest that heading is the way out
                r.s32(a1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                r.u64(a0, r(v0) & 0xFFFF);
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0x590000);
                r.s32(v0, r.u32(v0) + (kMidAttackX & 0xFFFF));
                lwc1(0, carrier() + kPosX);
                mtc1(1, r.u32(a1));
                r.s32(v1, r.u32(v1) << 2);
                cvtSW(2, 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                lwc1(1, r.u32(v0));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[2]);
                c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    r.s32(a2, 50); // fallthrough: before the mid line
                else
                    r.s32(a2, 75); // the likely branch's delay slot
                r.s32(a1, 3);
                PES6_CALL(kPickSectorCandidate, 0x9561f4);
                r.u64(s2, r(v0) & 0xFFFF);
                // fewer than two commands so far and no timer running: try the pass to a mate in his own lane
                r.u64(v0, byteOf(kCommandCount));
                r.u64(at, r.s(v0) < 2);
                if (r(at))
                {
                    r.s32(v0, wordOf(kStageTimer));
                    if (r(v0) == 0)
                    {
                        Flow f = tryPassInLane();
                        if (f != Flow::Next) return f;
                    }
                }
                return steerToSector();
            }

            // 0x95621c. The pass to the mate (7 arguments: heading s1, power 50, cone 90 degrees, the mate's id also
            // written to the side's target word) may name a receiver; when the cone from that receiver to the mate is
            // clear for 10 m the pending event is set and the pass event queued; else plan 0.
            Flow tryPassInLane()
            {
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0xCB0000);
                r.u64(t2, rd8(r.u32(s3) + kId));
                r.s32(v0, r.u32(v0) + (kSideTargetWord & 0xFFFF));
                r.u64(a1, r(s1));
                r.u64(a0, r(s0));
                r.s32(a2, 50);
                r.s32(a3, 16384);
                r.u64(t0, 0);
                r.s32(t1, 2);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                g.write<uint32_t>(r.u32(v0), r.u32(t2)); // the delay slot: the side's target word = the mate
                PES6_CALL(kTryPassToMate, 0x95624c);
                r.u64(s1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(s1) != r(v0))
                {
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(s1)), 23);
                    r.u64(a0, c->hi);
                    r.s32(v0, r.u32(a0) << 3);
                    r.s32(v1, 0x590000);
                    r.s32(a0, r.u32(v0) + r.u32(a0));
                    r.s32(v1, r.u32(v1) + uint32_t(-6736));
                    r.u64(v0, rd8(r.u32(s3) + kId));
                    r.s32(a0, r.u32(a0) << 6);
                    r.s32(a0, r.u32(v1) + r.u32(a0));
                    r.s32(a2, kSector45);
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(a0));
                    r.u64(a1, rd16(r.u32(v0) + kBearingToId));
                    r.s32(a3, 0x640000); // 10 m
                    PES6_CALL(kIsConeClear, 0x9562a4);
                    if (r(v0) != 0)
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s1) & 0xFF);
                        r.s32(a2, 1);
                        r.u64(a3, 0);
                        PES6_CALL(kSetPendingEvent, 0x9562c0);
                        r.s32(v0, 255);
                        r.s32(v0, 23);
                        divide(c, int32_t(r.u32(s1)), 23);
                        r.u64(v1, c->hi);
                        r.u64(a2, rd8(r.u32(s3) + kId));
                        r.s32(v0, r.u32(v1) << 3);
                        r.s32(v1, r.u32(v0) + r.u32(v1));
                        r.s32(a1, 3);
                        r.s32(v0, 0x590000);
                        r.s32(v1, r.u32(v1) << 6);
                        r.s32(v0, r.u32(v0) + uint32_t(-6736));
                        r.s32(a0, r.u32(v0) + r.u32(v1));
                        PES6_CALL(kQueueEvent, 0x9562fc); // the pass event for the mate, from the receiver's record
                        return Flow::Leave;
                    }
                }
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                PES6_CALL(kSetCarrierPlan, 0x956310); // no receiver in the lane: plan 0
                return Flow::Next;
            }

            // 0x956318. Steer toward the sector candidate (s2), or with none give the plan up.
            Flow steerToSector()
            {
                r.u64(v1, r(s2) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    r.u64(a1, 0);
                    PES6_CALL(kSetCarrierPlan, 0x95635c);
                    return Flow::Leave;
                }
                r.u64(a0, r(s0));
                r.u64(a1, r(s2));
                r.u64(a2, 0);
                PES6_CALL(kWriteCodeEntry, 0x956330);
                PES6_BACK(0x956338, 0x955a10);
                return Flow::Leave;
            }

            // ==========================================================================================================
            // Stages 16 and 17: the switch of play to the far-side runner.
            // ==========================================================================================================
            Flow stage16()
            {
                PES6_CALL(kFarSideRunner, 0x955780);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) == 0)
                {
                    r.u64(a1, r(s1)); // the likely branch's delay slot: no runner, pass along the sector instead
                    return noRunnerPassAlong();
                }
                r.u64(v1, r(v0) & 0xFFFF);
                r.s32(v0, 255);
                recordOfIdBeql(r.u32(v1));
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a0, r(s0));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(a1, kStageFarRunnerPass);
                r.u64(v0, rd8(r.u32(v0) + kId));
                g.write<uint32_t>(carrier() + kTargetMate, r.u32(v0)); // the runner's id (delay slot)
                PES6_CALL(kBindSlotIndex, 0x9557d4);
                return stage17();
            }

            // 0x95636c. No far-side runner: a pass along the best sector (power 80, 45 degrees), else along the heading
            // of the ball's last kick (power 50, 90 degrees), else back to plan 1.
            Flow noRunnerPassAlong()
            {
                r.u64(a0, r(s0));
                r.s32(a2, 80);
                r.s32(a3, kSector45);
                PES6_CALL(kTryPassAlongHeading, 0x956374);
                if (r(v0) != 0)
                    return Flow::Leave;
                r.s32(v0, rd32(r.u32(gp) + uint32_t(kBallPtr)));
                r.u64(a0, r(s0));
                r.s32(a2, 50);
                r.u64(a1, rd16(r.u32(v0) + kBallLastToucherHalf));
                r.s32(a3, 16384);
                PES6_CALL(kTryPassAlongHeading, 0x956394);
                if (r(v0) != 0)
                    return Flow::Leave;
                r.u64(a0, r(s0));
                r.s32(a1, 1);
                PES6_CALL(kSetCarrierPlan, 0x9563a8); // back to plan 1
                return Flow::Leave;
            }

            // 0x9557dc. The runner (+0x1E8) is the target: when the pass lane / run space check (0x9584B0) fails and
            // the sector is within 56 degrees of him the pass event is asked for at once (and the "pass asked"
            // flag armed); otherwise a free lane toward a mate and a heading to run.
            Flow stage17()
            {
                r.s32(v1, wordOf(kTargetMate));
                r.s32(v0, 255);
                recordOfIdBeql(r.u32(v1));
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a0, r(s0));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, rd8(r.u32(v0) + kId));
                r.s32(v1, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v1, r.u32(v1) + r.u32(s0));
                r.s32(v0, r.u32(v0) + r.u32(s0));
                r.u64(s2, rd16(r.u32(v1) + kBearingToId)); // the bearing to the runner
                r.s32(a2, rd32(r.u32(v0) + kDistance2ToId));
                r.u64(a1, r(s2));
                PES6_CALL(kPassLaneOrRunSpace, 0x955830);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, r(s2));
                    PES6_CALL(kHeadingDistance, 0x955848);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 10240);
                    if (r(at))
                    {
                        r.u64(a2, byteOf(kTargetMate));
                        r.u64(a0, r(s0));
                        r.s32(a1, 3);
                        PES6_CALL(kQueueEvent, 0x955868);
                        r.s32(v1, 0x590000);
                        r.u64(a0, byteOf(kSide));
                        r.u64(a1, rd8(kStageTimerReload));
                        r.s32(v1, 0xCB0000);
                        r.s32(v1, r.u32(v1) + (kPassRefusedFlag & 0xFFFF));
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        g.write<uint8_t>(r.u32(v1), uint8_t(r.u32(a1)));
                        return Flow::Leave;
                    }
                }
                return runnerLaneOrRun();
            }

            // 0x955890. A heading toward the runner whose octant cost is below 50: just run that way. Otherwise a free
            // heading near it (0x9513C0, `blocked` byte on the stack at sp+191), then (live play) the lane tests with
            // the pass power 80, and the pass event for the mate found in the lane.
            Flow runnerLaneOrRun()
            {
                r.u64(a0, r(s2));
                PES6_CALL(kOctantByte, 0x955890);
                r.u64(v0, r(v0) & 0xFF);
                r.u64(v0, r.s(v0) < 50);
                if (r(v0))
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    r.u64(a1, r(s2));
                    r.u64(a2, 0);
                    PES6_CALL(kWriteCodeEntry, 0x9563bc);
                    return Flow::Leave;
                }
                r.u64(a1, r(s2));
                r.u64(a0, r(s0));
                r.s32(a2, g.sp() + 191);
                PES6_CALL(kPickFreeHeading, 0x9558b0);
                r.u64(s2, r(v0) & 0xFFFF);
                r.s32(v0, 0xCB0000);
                r.u64(v0, rd8(kPlayPhase));
                r.u64(v0, r.s(v0) < 3);
                if (r(v0))
                    return runWithHeading();
                r.u64(v0, rd8(g.sp() + 191));
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    PES6_CALL(kCarrierPressure, 0x9563cc);
                    if (r(v0) == 0)
                    {
                        PES6_BACK(0x9563d4, 0x9559cc);
                        return runWithHeading();
                    }
                    r.u64(v1, byteOf(kSide));
                    PES6_BACK(0x9563dc, 0x9558e0);
                }
                else
                {
                    r.u64(v1, byteOf(kSide));
                }
                return laneByFlag();
            }

            // 0x9558e0. The lane search toward the best sector: the cone is 45 degrees (side flag clear) or 67.5 /
            // 90 degrees (flag set, then the second look with the wider cone)
            Flow laneByFlag()
            {
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kSideBlockFlag & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, rd8(r.u32(v0)));
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0)); // the likely branch's delay slot
                    r.u64(a1, r(s1));
                    r.s32(a2, 80);
                    r.s32(a3, 12288);
                    PES6_CALL(kFindLaneMate, 0x955950);
                    r.u64(a1, r(v0) & 0xFF);
                    r.s32(v0, 255);
                    if (r(a1) == r(v0))
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s1));
                        r.s32(a2, 80);
                        r.s32(a3, 16384);
                        PES6_CALL(kFindLaneMate, 0x955974);
                        r.u64(a1, r(v0) & 0xFF);
                    }
                }
                else
                {
                    r.u64(a0, r(s0));
                    r.u64(a1, r(s1));
                    r.s32(a2, 80);
                    r.s32(a3, kSector45);
                    PES6_CALL(kFindLaneMate, 0x955904);
                    r.u64(a1, r(v0) & 0xFF);
                    r.s32(v0, 255);
                    if (r(a1) == r(v0))
                    {
                        r.u64(a0, r(s0)); // the likely branch's delay slot
                        r.u64(a1, r(s1));
                        r.s32(a2, 80);
                        r.s32(a3, 12288);
                        PES6_CALL(kFindLaneMate, 0x9563ec);
                        r.u64(a1, r(v0) & 0xFF);
                        PES6_BACK(0x9563f4, 0x95591c);
                    }
                    r.u64(v1, r(a1) & 0xFFFF);
                    r.s32(v0, 255);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a1, halfOf(kAimHeading));
                        r.u64(a0, r(s0));
                        r.s32(a2, 80);
                        r.s32(a3, 12288);
                        PES6_CALL(kFindLaneMate, 0x955938);
                        r.u64(a1, r(v0) & 0xFF);
                    }
                }
                return passEventForLaneMate();
            }

            // 0x955980. A mate (a1) was found in the lane: with the "pass asked" flag clear, or the mate is one of the
            // two designated men, the pass is asked for (event kind 0, the pass counter counted); with no mate the run
            // goes on.
            Flow passEventForLaneMate()
            {
                r.u64(a0, r(a1) & 0xFFFF);
                r.s32(v0, 255);
                if (r(a0) == r(v0))
                    return runWithHeading();
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + (kPassRefusedFlag & 0xFFFF));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, rd8(r.u32(v0)));
                bool ask = false;
                if (r(v0) == 0)
                {
                    ask = true;
                }
                else
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, rd8(kDesignatedMen));
                    if (r(a0) == r(v0))
                    {
                        return runWithHeading();
                    }
                    r.s32(v0, 0x590000);
                    r.u64(v0, rd8(kDesignatedMen + 1));
                    ask = r(a0) != r(v0);
                }
                if (!ask)
                    return runWithHeading();
                r.u64(a2, r(a1) & 0xFF);
                r.u64(a0, r(s0));
                r.u64(a1, 0);
                PES6_CALL(kQueueEvent, 0x956404); // the pass event (kind 0) for the mate in the lane
                r.s32(a0, 0xCB0000);
                r.s32(v1, 0xCB0000);
                r.u64(a0, rd8(kPassCounter));
                r.s32(a0, r.u32(a0) + 1);
                g.write<uint8_t>(kPassCounter, uint8_t(r.u32(a0)));
                return Flow::Leave;
            }

            // 0x9559cc. The run order toward the heading found (s2): in the later play (phase 4+) with a blocked
            // sector the heading is first turned toward the best sector by at most 56 degrees.
            Flow runWithHeading()
            {
                r.s32(v0, 0xCB0000);
                r.u64(v0, rd8(kPlayPhase));
                r.u64(v0, r.s(v0) < 4);
                if (!r(v0))
                {
                    r.u64(v0, rd8(g.sp() + 191));
                    if (r(v0) != 0)
                    {
                        r.u64(a0, r(s2));
                        r.u64(a1, r(s1));
                        r.s32(a2, 10240);
                        PES6_CALL(kHeadingTurnToward, 0x9559f4);
                        r.u64(s2, r(v0) & 0xFFFF);
                    }
                }
                r.u64(a0, r(s0));
                r.u64(a1, r(s2));
                r.u64(a2, 0);
                PES6_CALL(kWriteCodeEntry, 0x955a08);
                return Flow::Leave;
            }
        };

        // 0x9552B0. The carrier's tick of plan 14.
        Result carrierPlan14Tick(Guest &g)
        {
            Frame frame{g, 192, 160, 9, 1};
            if (!frame.enter()) return Result::Declined;
            Plan14Tick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x95644c);
        }
    }

    void addPlan14Rewrites()
    {
        auto plan14 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p14x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan14("Pes6Ai_CarrierPlan14Tick", 0x9552B0, carrierPlan14Tick, 1u << v0);
    }
}
