// The goalkeeper's reaction chooser for "nobody has the ball", 0x9DDCF0 (game.ovl): Pes6Ai_KeeperReactBallFree.
//
// The keeper step 0x9E02F0 (game_keeper.cpp) calls it, with the keeper's record as the only argument, when the ball is
// live and nobody is on it (0x591E4C = 0) and the "Stance" question did not already say "act". It is the biggest of the
// three "React" choosers (0x9DDCF0 free ball, 0x9DF1F0 the opponent touched it last, 0x9DFC70 otherwise). Its answers
// are not returned: it writes them into the keeper's record (+0x4A the case of the "Point" question, +0xB0 bit 0x10000
// "act", +0x46 the random byte / reaction timer, +0xA0 the command word, +0xAC the reaction counter) and into the ball
// object (+0x1454 / +0x145C the point the keeper should stand on, +0x68 / +0x70 the meeting step and the act flag),
// or it hands the keeper to a helper (0x9DD940 keep approaching the ball, 0x9D8F10 release / pass to a record, 0x9D9C50
// the keeper's own approach) that starts the actual move.
//
// How it decides (TARGET / CURRENT / ALT are the three 24-byte candidate points on the frame: x / y / z floats at
// +0 / +4 / +8, then +0xC the cost of the point, +0x10 the ticks to reach it, +0x14 the squared distance of the point
// to the middle of his own goal line; "direction" is the keeper's +0x14, +1 / -1, the way he attacks along x)
//   0. rating = the keeper's squad attribute +0x81 rescaled by 0x288670; the three candidates are cleared.
//   1. 0x9DD310 (reaction gate) non-zero: the ball has just been played at him. The heading gap between the keeper
//      (+0x10C) and the ball, and the gap to the bearing of the stored point (0x591F30 / 0x591F34, 128 when none),
//      decide: facing away (gap under 32, or both gaps 113 or more), a tick byte over the threshold or a slow ball
//      (+0x50 under 12289) give case 7, otherwise case 0; both clear the command word +0xB0. The call ends.
//   2. a keeper in his own goal net (direction * x below -52.85 m and |z| under 3.17 m): case 0, command word cleared.
//   3. s0 = the opposing first man's record. The "threat" flag is set when the forecast ball x (tick 224) is at or
//      behind -1.25 m or the ball's +0x30 is 29.4 m or more from the centre, or when the forecast is behind -0.5 m and
//      the opposing man is turned 72 or more away from the ball with his +0x114 under 768.
//   4. threatened: 0x9DCC40 plans TARGET; with the ball's meeting step (+0x68) at ticks(224 frames) - 1 or later the
//      keeper publishes TARGET as his point (class 157: case 13 and the act bit, else case 0), otherwise 0x9DBDA0 /
//      0x9DC9B0 / 0x9DC6D0 try to commit a movement and the calm branch runs unless one did.
//   5. calm: 0x9DB730 fills TARGET. With the meeting step reached he publishes his stored integer point (class 157:
//      case 16 + act bit), else TARGET is judged "deep" (s7: direction * x below -36.1 m, widened by 20 * rating / 256
//      m and 8 m when the ball is not in action 4, and |z| under 9.16 m + 2 * rating / 256 m): a deep TARGET with the
//      ball heading into the goal (+0x30) in ball action 4 is published at once (case 16).
//   6. S0 = the earlier opposing man (0x9D8D90) or the first man, S1 = the own side's ranked man; 0x985770 asks for
//      the goal lane blockers, 0x9DB360 may answer the whole tick, the opponent's intercept is refreshed (0xA14EC0 /
//      0xAA9F90 / 0xA15540), CURRENT is read from the ball object's keeper point and costed; the costs are biased by the
//      rating (8 * (rating - 50)^2), +65536 in class 157, +262144 when he is the controlled player B, +1048576 on TARGET
//      when he is not in class 157 and TARGET is not deep. 0x9D9800 then decides whether to go on (no: 0x9DD940).
//   7. a four-bit mask (1 he can handle the ball, 2 TARGET beyond -20.1 m in his own half, 4 |TARGET.z| inside the box,
//      8 reaction counter run out or CURRENT behind -37.1 m) is built. All four: 0x9DABB0 and the ball's squared
//      distances to TARGET and ALT decide between going for the ball (0x9DD940), waiting (case 0), and acting on
//      TARGET (case 16 with the meeting step, or 17), or releasing to S1 (0x9D8F10). Else: a deep TARGET with the
//      opponent touching last is published (case 16) and released; otherwise by the costs the keeper approaches
//      (command word 4352 and 0x9D9C50) or sets the ball act flag and case 18 and releases.
//
// Conventions as game_keeper.cpp: u16 headings (0x10000 = a full turn), distances in 1/256 m (value / 256 m, squared
// in the same unit squared), hex offsets. Resumable: every call goes through the table at its own original call site
// (PES6_CALL), every backward branch of the original, taken, is a PES6_BACK (32 cycles, possible stop) with the
// original resume label. All registers including the 128-bit halves, HI/LO, the FPU registers and FCR31 are left as the
// original leaves them (the lines marked "footprint" only serve that). Unreachable in the original: the unsigned-to-float
// branch after `bltz` on a zero-extended `lbu` byte (four places) and the repeated `beq` of the same registers after
// 0x9DE3C0 / 0x9DE42C.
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
            // div rs, rt with a positive constant divisor: HI = remainder, LO = quotient (as the recompiled code)
            void divide(uint32_t dividend, uint32_t divisor)
            {
                c->lo = uint64_t(int64_t(int32_t(dividend) / int32_t(divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend) % int32_t(divisor)));
            }
            // mult rd, rs, rt (rd = zero: HI/LO only)
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                s32(rd, uint32_t(int32_t(p)));
            }
            // maddu rd, rs, rt: HI/LO += unsigned product, rd = low word of the sum
            void maddu(int rd, int rs, int rt)
            {
                const uint64_t acc = Ps2HiLoToU64(c->hi, c->lo);
                const uint64_t sum = acc + uint64_t(u32(rs)) * uint64_t(u32(rt));
                c->lo = Ps2SignExt32ToU64(uint32_t(sum));
                c->hi = Ps2SignExt32ToU64(uint32_t(sum >> 32));
                s32(rd, uint32_t(int32_t(sum)));
            }
        };

        // The 272-byte frame: ra at +144, s8..s0 (128 bit each) below it, the three candidates and some bytes above.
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(i == 8 ? s8 : s0 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, (i == 8 ? s8 : s0 + i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        enum class Flow
        {
            Next,    // go on with the next step
            Leave,   // the call is over: the epilogue at 0x9DF1B4
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees (roles inferred from their use unless a name is known) -----------------------------------------
        constexpr uint32_t kRescaleRating = 0x288670;        // Pes6Attribute_Rescale(attr & 0x7F, 40)
        constexpr uint32_t kMemset = 0x1C48E8;               // memset(p, 0, 24)
        constexpr uint32_t kFramesToTicks = 0x2AE670;        // frames -> ticks (not random)
        constexpr uint32_t kReactionGate = 0x9DD310;         // does the keeper react to the ball just played at once
        constexpr uint32_t kPlanRunToBall = 0x9DCC40;        // (keeper, TARGET): fills TARGET from the ball forecast
        constexpr uint32_t kFillTargetCalm = 0x9DB730;       // (keeper, TARGET): the calm branch's point
        constexpr uint32_t kCommitMoveTargetA = 0x9DBDA0;    // (keeper, TARGET): 1 = a movement was committed
        constexpr uint32_t kRecordRank = 0x90BA50;           // (keeper, record id, 5)
        constexpr uint32_t kResolveSupportTarget = 0x9DC9B0; // Pes6Player_ResolveSupportTarget(keeper, record, CURRENT)
        constexpr uint32_t kTryCommitMoveTarget = 0x9DC6D0;  // Pes6Player_TryCommitMovementTarget(keeper, record, TARGET, CURRENT)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;      // Pes6Heading_DistanceCoarse(a, b)
        constexpr uint32_t kAngleTo = 0x9B3480;              // Pes6Player_AngleTo(player, x, z)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;    // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kSquaredDistanceXZ = 0x9B3350;    // Pes6Player_SquaredDistanceXZ(ball object, x, z)
        constexpr uint32_t kOpponentKeeperId = 0xAFBA70;     // id below 12 -> 12, else 1 (the other side's keeper)
        constexpr uint32_t kOwnKeeperId = 0xAFBAB0;          // id below 12 -> 1, else 12 (his own keeper)
        constexpr uint32_t kGoalLaneBlockers = 0x985770;     // Pes6Ai_SelectGoalLaneBlockers(record, a1, a2, x, z)
        constexpr uint32_t kEarlierOpponent = 0x9D8D90;      // Pes6Ai_SelectEarlierKeeperOpponent(keeper, record)
        constexpr uint32_t kIsStandardRole = 0xA07FC0;       // Pes6Player_IsStandardRoleCode(record)
        constexpr uint32_t kCommitCheck = 0x9DB360;          // (keeper, S0, S1, TARGET, ALT): 1 = it handled the tick
        constexpr uint32_t kInterceptValid = 0xA14EC0;       // Pes6Ball_CachedInterceptValid(opponent, keeper)
        constexpr uint32_t kFindInterceptStep = 0xAA9F90;    // Pes6Ball_FindInterceptStep
        constexpr uint32_t kResetIntercept = 0xA15540;       // Pes6Ball_ResetPlayerIntercept(a, b)
        constexpr uint32_t kGoOnCheck = 0x9D9800;            // (keeper, S0, TARGET, CURRENT, deep): 0 = hand over to 0x9DD940
        constexpr uint32_t kCanHandleBall = 0x9BF770;        // Pes6Player_CanKeeperHandleBall(keeper, 0)
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950;  // Pes6Match_LastTouchIsOpponent(keeper)
        constexpr uint32_t kBallLeavesPlay = 0x9BBE90;       // (keeper): non-zero ends the branch
        constexpr uint32_t kCompareBallToPoints = 0x9DABB0;  // (keeper, S0, TARGET, CURRENT, savedCost, &flag)
        constexpr uint32_t kGoForBall = 0x9DD940;            // Pes6Player_UpdateBallApproachState(keeper, S0, deep, dir, TARGET, ALT, CURRENT)
        constexpr uint32_t kReleaseToRecord = 0x9D8F10;      // Pes6Ai_ReleaseToRecord(keeper, record, flag)
        constexpr uint32_t kApproachOwn = 0x9D9C50;          // (keeper, record): the keeper's approach move

        // ---- the keeper record (s4) ---------------------------------------------------------------------------------
        constexpr uint32_t kId = 0x00;
        constexpr uint32_t kSlot = 0x11;                // squad slot
        constexpr uint32_t kTeam = 0x12;                // squad team
        constexpr uint32_t kSide = 0x13;                // side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;       // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;
        constexpr uint32_t kHeadingAim = 0x26;          // u16
        constexpr uint32_t kHeadingAim2 = 0x2A;         // u16
        constexpr uint32_t kHeadingIntoGoal = 0x30;     // u16 0x9BD8A0: the ball heads into the goal
        constexpr uint32_t kReactionTimer = 0x46;       // u8
        constexpr uint32_t kPointCase = 0x4A;           // u8 the case of the "Point" question
        constexpr uint32_t kCanHandle = 0x4C;           // u8
        constexpr uint32_t kSpeedWord = 0x58;           // s32
        constexpr uint32_t kByte60 = 0x60;              // u8
        constexpr uint32_t kCommandWord = 0xA0;         // u32 (4352 = 0x1100)
        constexpr uint32_t kPointAheadHeading = 0xA8;   // u16
        constexpr uint32_t kReactionCounter = 0xAC;     // s32
        constexpr uint32_t kActFlags = 0xB0;            // u32 bit 0x10000: the keeper acts
        constexpr uint32_t kHeadingWord = 0x10C;        // u16
        constexpr uint32_t kTicksWord = 0x114;          // u32 (a duration / distance of the record, compared with 512..5120)
        constexpr uint32_t kTableByOpponent = 0x158;    // u32[id]
        constexpr uint32_t kTargetX = 0x1CE;            // s16
        constexpr uint32_t kTargetZ = 0x1D0;            // s16
        constexpr uint32_t kPosX = 0xE0, kPosZ = 0xE8;  // floats

        // ---- a candidate (TARGET, CURRENT, ALT): 24 bytes on the frame ----------------------------------------------
        constexpr uint32_t kCandZ = 8, kCandCost = 12, kCandTicks = 16, kCandGoalDistSq = 20;

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallPosition30 = 0x30;      // float
        constexpr uint32_t kBallSpeedWord = 0x50;       // s32
        constexpr uint32_t kBallHeading = 0x58;         // u16
        constexpr uint32_t kBallMeetingStep = 0x68;     // u8
        constexpr uint32_t kBallActFlag = 0x70;         // u8
        constexpr uint32_t kBallAction = 0x84;          // u16
        constexpr uint32_t kBallCount6E = 0x6E;         // u16
        constexpr uint32_t kBallPredictedX = 0x47C;     // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;     // float[tick]
        constexpr uint32_t kBallPredictedX224 = 0x7FC;  // float: the forecast x at tick 224
        constexpr uint32_t kKeeperPointX = 0x1454, kKeeperPointY = 0x1458, kKeeperPointZ = 0x145C;

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kControlledIdB = 0x591E19;
        constexpr uint32_t kFirstManBySide = 0x591E4F;  // u8[2 * side]
        constexpr uint32_t kSecondManBySide = 0x591E50;
        constexpr uint32_t kRankedManC = 0x591E53;
        constexpr uint32_t kRankedManD = 0x591E54;
        constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 576 bytes each, index = id % 23 (255 = record 1)
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kStoredPointX = 0x591F30;    // s32
        constexpr uint32_t kStoredPointZ = 0x591F34;    // s32
        constexpr uint32_t kBallIntX = 0x591F1C;        // s32
        constexpr uint32_t kBallIntZ = 0x591F20;        // s32
        constexpr uint32_t kLastPointX = 0x592274;      // float: the published point is copied here
        constexpr uint32_t kLastPointZ = 0x592278;
        constexpr uint32_t kTickThreshold = 0x5926D8;   // float
        constexpr uint32_t kReactionReload = 0x5926DC;  // u8
        constexpr uint32_t kTickByteDE = 0x5926DE;      // u8
        constexpr uint32_t kTickByteE6 = 0x5926E6;      // u8 index into the ball forecast
        constexpr uint32_t kTickByteE8 = 0x5926E8;      // u8
        constexpr uint32_t kReactionLimit = 0x5926EC;   // u8
        constexpr uint32_t kTickByteFC = 0x5926FC;      // u8

        // thresholds (metres = value / 256)
        constexpr uint32_t kGoalNetLineX = 0xC6536400;      // -13529 = -52.85 m along the attacking direction
        constexpr uint32_t kGoalNetHalfWidth = 0x444AC000;  //    811 =   3.17 m
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;      // -13465 = -52.60 m (the middle of his own goal line)
        constexpr uint32_t kDeepLineX = 0xC6106400;         //  -9241 = -36.10 m (before the rating widening)
        constexpr uint32_t kDeepHalfWidth = 0x45128000;     //   2344 =   9.16 m
        constexpr uint32_t kHalfwayLineX = 0xC5A0C800;      //  -5145 = -20.10 m
        constexpr uint32_t kBoxHalfWidth = 0x45A14000;      //   5160 =  20.16 m
        constexpr uint32_t kBehindLineX = 0xC6146400;       //  -9497 = -37.10 m
        constexpr uint32_t kSideLimitZ = 0x45728000;        //   3880 =  15.16 m
        constexpr uint32_t kPointAheadLimitX = 0xC6506400;  // -13337 = -52.10 m
        constexpr uint32_t kForecastBehindX = 0xC3000000;   //   -128 =  -0.50 m
        constexpr uint32_t kForecastFarBehindX = 0xC3A00000; //  -320 =  -1.25 m
        constexpr uint32_t kForecastEarlyBehindX = 0xC3400000; // -192 = -0.75 m
        constexpr uint32_t kFarBallPosition = 7520;         //  29.4 m
        constexpr uint32_t kMinPointDistSq = 0x400001;      // (2048)^2 + 1: 8 m squared

        struct KeeperReact
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit KeeperReact(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            // ---- accessors --------------------------------------------------------------------------------------
            uint32_t me() const { return r.u32(s4); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(me() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(me() + off); }
            int16_t shortOf(uint32_t off) const { return g.read<int16_t>(me() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(me() + off); }
            void putByte(uint32_t off, uint32_t v) { g.write<uint8_t>(me() + off, uint8_t(v)); }
            void putWord(uint32_t off, uint32_t v) { g.write<uint32_t>(me() + off, v); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
            uint8_t ballByte(uint32_t off) const { return g.read<uint8_t>(ball() + off); }
            uint16_t ballHalf(uint32_t off) const { return g.read<uint16_t>(ball() + off); }
            uint32_t ballWord(uint32_t off) const { return g.read<uint32_t>(ball() + off); }
            uint8_t global8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint32_t sp() const { return r.u32(spr); }
            uint32_t candWord(int reg, uint32_t off) const { return g.read<uint32_t>(r.u32(reg) + off); }
            void putCandWord(int reg, uint32_t off, uint32_t v) { g.write<uint32_t>(r.u32(reg) + off, v); }

            // ---- FPU glue ---------------------------------------------------------------------------------------
            void mtc1(int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, 4); }
            uint32_t bitsOf(int f) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                return b;
            }
            void cvtSW(int fd, int fs)
            {
                int32_t t;
                std::memcpy(&t, &c->f[fs], 4);
                c->f[fd] = FPU_CVT_S_W(t);
            }
            void cvtWS(int fd, int fs)
            {
                const int32_t t = FPU_CVT_W_S(c->f[fs]);
                std::memcpy(&c->f[fd], &t, 4);
            }
            void lwc1(int f, uint32_t addr) { mtc1(f, g.read<uint32_t>(addr)); }
            void swc1(uint32_t addr, int f) { g.write<uint32_t>(addr, bitsOf(f)); }
            bool lt(int fa, int fb) { return r.compare(FPU_C_OLT_S(c->f[fa], c->f[fb])); }
            bool le(int fa, int fb) { return r.compare(FPU_C_OLE_S(c->f[fa], c->f[fb])); }
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            // lwc1 fS; trunc.w.s fS; mfc1 reg; |reg| (blez / negu); mtc1 fM; cvt.s.w fD: a float read as a whole number,
            // made positive, back as a float in fD
            void loadAbsFloat(uint32_t addr, int reg, int fS, int fM, int fD)
            {
                lwc1(fS, addr);
                cvtWS(fS, fS);
                r.s32(reg, bitsOf(fS));
                if (int32_t(r.u32(reg)) <= 0)
                    r.s32(reg, 0u - r.u32(reg));
                mtc1(fM, r.u32(reg));
                cvtSW(fD, fM);
            }
            // ---- the id tables ----------------------------------------------------------------------------------
            // `lbu side; lui/addiu table; li 255; [xori 1]; sll 1; addu; lbu`: the id byte of the ranked man of a side
            // (the other side when `opposite`) in tbl; ff = 255 and side = (side ^ opposite) * 2 are left behind
            void rankedManId(uint32_t table, bool opposite, int side, int tbl, int ff)
            {
                r.u64(side, byteOf(kSide));
                r.s32(tbl, table);
                r.s32(ff, 255);
                if (opposite)
                    r.u64(side, r(side) ^ 1);
                r.s32(side, r.u32(side) << 1);
                r.s32(tbl, r.u32(tbl) + r.u32(side));
                r.u64(tbl, global8(r.u32(tbl)));
            }
            // `beq val,255 -> li dst,1 / li c23,23; div val,c23; mfhi dst`: the record index of an id (255 = record 1)
            void recordIndex(int dst, int val, int c23)
            {
                if (r(val) == 255)
                {
                    r.s32(dst, 1);
                }
                else
                {
                    r.s32(c23, 23);
                    r.divide(r.u32(val), 23);
                    r.u64(dst, c->hi);
                }
            }
            // `sll t1,idx,3; lui t2; addu t1,t1,idx; addiu t2,t2,-6736; sll t1,t1,6; addu dst,t2,t1`: record address
            void recordAddress(int idx, int t1, int t2, int dst)
            {
                r.s32(t1, r.u32(idx) << 3);
                r.s32(t2, 0x590000);
                r.s32(t1, r.u32(t1) + r.u32(idx));
                r.s32(t2, r.u32(t2) - 6736);
                r.s32(t1, r.u32(t1) << 6);
                r.s32(dst, r.u32(t2) + r.u32(t1));
            }

            // ======================================================================================================
            Flow run()
            {
                if (Flow f = setUp(); f != Flow::Next)
                    return f;
                if (r(v0) != 0)
                    return ballJustPlayed(); // 0x9DE49C
                if (Flow f = goalNetGate(); f != Flow::Next)
                    return f;
                return pickOpponentAndForecast();
            }

            // 0x9DDCF0..0x9DDDB8. The rating of the keeper's squad record, three cleared candidates, the reaction gate.
            Flow setUp()
            {
                r.u64(s4, r(a0));
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a2, kSquadTable);
                r.s32(a1, 40);
                r.u64(a3, team);
                r.s32(v1, kSquadTable + 26880 * team); // footprint: the record's base address
                r.u64(v0, g.read<uint8_t>(r.u32(v1) + 840 * slot + 0x81));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(kRescaleRating, 0x9DDD68);
                r.s32(s3, sp() + 240); // TARGET
                r.u64(s6, r(v0));      // the rating
                r.u64(a0, r(s3));
                r.u64(a1, 0);
                r.s32(a2, 24);
                r.s32(s2, sp() + 208); // CURRENT
                r.s32(s8, sp() + 176); // ALT
                PES6_CALL(kMemset, 0x9DDD88);
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                r.s32(a2, 24);
                PES6_CALL(kMemset, 0x9DDD98);
                r.u64(a0, r(s8));
                r.u64(a1, 0);
                r.s32(a2, 24);
                PES6_CALL(kMemset, 0x9DDDA8);
                r.u64(a0, r(s4));
                PES6_CALL(kReactionGate, 0x9DDDB0);
                return Flow::Next;
            }

            // ---- the ball has just been played at him (0x9DE49C) ------------------------------------------------------
            // s0 = the heading gap between the keeper's own heading word (+0x10C) and the ball's; the bearing of the stored
            // point (0x591F30 / 0x591F34, none when 0x7FFF) against that heading gives the second gap (128 when none).
            // Facing away (first gap under 32, or both gaps 113 or more), a tick byte (0x5926DE) over the threshold or a
            // ball +0x50 under 12289 give case 7; otherwise case 0. Both clear the command word.
            Flow ballJustPlayed()
            {
                r.s32(v0, ball());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeading));
                r.u64(a0, halfOf(kHeadingWord));
                PES6_CALL(kHeadingDistance, 0x9DE4A4);
                r.s32(v1, 0x590000);
                r.s32(a0, g.read<uint32_t>(r.u32(v1) + (kStoredPointX & 0xFFFF)));
                r.s32(v1, 0x7FFF);
                r.u64(s0, r(v0) & 0xFFFF);
                if (r(a0) == r(v1))
                {
                    r.s32(v1, 128);
                }
                else
                {
                    r.s32(v0, 0x590000);
                    lwc1(0, r.u32(v0) + (kStoredPointZ & 0xFFFF));
                    mtc1(1, r.u32(a0));
                    cvtSW(12, 1);
                    r.u64(a0, r(s4));
                    cvtSW(13, 0);
                    PES6_CALL(kAngleTo, 0x9DE4D8);
                    r.u64(a0, halfOf(kHeadingWord));
                    r.u64(a1, r(v0));
                    PES6_CALL(kHeadingDistance, 0x9DE4E4);
                    r.u64(v1, r(v0));
                }
                r.u64(a1, r(v1) & 0xFFFF);
                r.u64(a0, r(s0) & 0xFFFF);
                r.u64(v1, r.s(a0) < 32);
                if (r(v1) != 0)
                    return turnsAway();
                r.u64(v1, r(a1) & 0xFFFF);
                r.u64(at, r.s(v1) < 113);
                if (r(at) == 0)
                {
                    r.u64(at, r.s(a0) < 113);
                    if (r(at) == 0)
                        return turnsAway();
                }
                r.s32(v1, 0x590000);
                r.s32(a0, 0x590000);
                r.u64(v1, global8(r.u32(v1) + (kTickByteDE & 0xFFFF)));
                lwc1(1, r.u32(a0) + (kTickThreshold & 0xFFFF));
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (lt(1, 0))
                    return turnsAway();
                r.s32(v1, ball());
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + kBallSpeedWord));
                r.u64(at, r.s(v1) < 12289);
                if (r(at) != 0)
                    return turnsAway();
                putByte(kPointCase, 0);
                putWord(kActFlags, 0);
                return Flow::Leave;
            }

            // 0x9DE590. Case 7, command word cleared.
            Flow turnsAway()
            {
                r.s32(v1, 7);
                putByte(kPointCase, r.u32(v1));
                PES6_BACK(0x9DE594, 0x9DE588);
                putWord(kActFlags, 0);
                return Flow::Leave;
            }

            // 0x9DDDC0. A keeper standing in his own goal net does nothing: his direction (+1 / -1) times x is beyond
            // -52.85 m and |z| is under 3.17 m: case 0, command word cleared, the call ends.
            Flow goalNetGate()
            {
                r.s32(a0, uint32_t(int32_t(shortOf(kGoalDirection))));
                luiOri(v1, kGoalNetLineX);
                lwc1(1, me() + kPosX);
                mtc1(0, r.u32(v1));
                mtc1(2, r.u32(a0));
                cvtSW(2, 2);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (!lt(1, 0))
                    return Flow::Next;
                loadAbsFloat(me() + kPosZ, v1, 0, 0, 1);
                luiOri(v1, kGoalNetHalfWidth);
                mtc1(0, r.u32(v1));
                if (!lt(1, 0))
                    return Flow::Next;
                putByte(kPointCase, 0);
                putWord(kActFlags, 0);
                return Flow::Leave;
            }

            // 0x9DDE48. s5 = his direction (sign-extended); s0 = the opposing first man's record. When the forecast
            // ball x (tick 224) is behind -0.5 m the opposing man's heading is compared with the ball's first.
            Flow pickOpponentAndForecast()
            {
                r.u64(s5, uint64_t(int64_t(int16_t(r.u32(a0)))));
                rankedManId(kFirstManBySide, true, a0, v1, v0);
                recordIndex(v1, v1, v0);
                r.s32(v0, r.u32(v1) << 3);
                r.s32(a0, 0x590000);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(a0, r.u32(a0) - 6736);
                r.s32(v1, ball());
                r.s32(a1, r.u32(v0) << 6);
                luiOri(v0, kForecastBehindX);
                mtc1(0, r.u32(v0));
                lwc1(1, r.u32(v1) + kBallPredictedX224);
                r.s32(s0, r.u32(a0) + r.u32(a1)); // the opposing first man's record
                if (lt(1, 0))
                    return opponentFacesBall();
                return ballThreatFlag();
            }

            // 0x9DE59C. The opposing first man's heading against the ball's (0x9B30B0, 1/256 turn units): turned 72 or
            // more away (101 degrees) and his +0x114 under 768 sets the threat flag at once; otherwise it is computed.
            Flow opponentFacesBall()
            {
                r.u64(a0, g.read<uint16_t>(r.u32(s0) + kHeadingWord));
                r.u64(a1, g.read<uint16_t>(r.u32(v1) + kBallHeading)); // the delay slot: v1 still holds the ball object
                PES6_CALL(kHeadingDistance, 0x9DE5A0);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 72);
                if (r(v0) != 0)
                {
                    PES6_BACK(0x9DE5B0, 0x9DDEBC);
                    return ballThreatFlag();
                }
                r.s32(v0, g.read<uint32_t>(r.u32(s0) + kTicksWord));
                r.u64(at, r(v0) < 768);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DE5C0, 0x9DDEBC);
                    return ballThreatFlag();
                }
                r.s32(v0, 1);
                PES6_BACK(0x9DE5C8, 0x9DDF14);
                return afterThreatFlag();
            }

            // 0x9DDEBC. v0 = 1 when the forecast ball x is at or behind -1.25 m or the ball's +0x30 is 29.4 m or more
            // away from the centre.
            Flow ballThreatFlag()
            {
                r.s32(v1, ball());
                luiOri(v0, kForecastFarBehindX);
                mtc1(0, r.u32(v0));
                lwc1(1, r.u32(v1) + kBallPredictedX224);
                if (le(1, 0))
                {
                    r.s32(v0, 1);
                }
                else
                {
                    lwc1(0, r.u32(v1) + kBallPosition30);
                    cvtWS(0, 0);
                    r.s32(v0, bitsOf(0));
                    if (int32_t(r.u32(v0)) <= 0)
                        r.s32(v0, 0u - r.u32(v0));
                    r.u64(at, r.s(v0) < int64_t(kFarBallPosition));
                    if (r(at) == 0)
                        r.s32(v0, 1);
                    else
                        r.u64(v0, 0);
                }
                return afterThreatFlag();
            }

            // 0x9DDF14. A set flag: the keeper threatens (run into the ball's point); else the calm branch.
            Flow afterThreatFlag()
            {
                if (r(v0) == 0)
                    return calmBranch();
                return threatBranch();
            }

            // ---- the threatened keeper (0x9DDF1C) ------------------------------------------------------------------
            Flow threatBranch()
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kPlanRunToBall, 0x9DDF20);
                r.s32(v0, ball());
                r.u64(s0, ballByte(kBallMeetingStep));
                r.s32(a0, 224);
                PES6_CALL(kFramesToTicks, 0x9DDF30);
                r.s32(v1, r.u32(v0) - 1);
                r.u64(v1, r.s(s0) < r.s(v1));
                if (r(v1) != 0)
                    return commitMovement(); // the meeting step is not here yet
                // the meeting step has come: case 0 (class 157 "ready": case 13 with the command bit), publish TARGET
                putByte(kPointCase, 0);
                r.s32(v1, 157);
                r.u64(a0, byteOf(kClass));
                if (r(a0) == r(v1))
                {
                    r.s32(a0, 0x10000);
                    r.s32(v1, 13);
                    putWord(kActFlags, r.u32(a0));
                    putByte(kPointCase, r.u32(v1));
                    PES6_BACK(0x9DE5DC, 0x9DDF5C);
                }
                return publishTargetAsPoint();
            }

            // 0x9DDF5C. TARGET becomes the keeper point in the ball object; the call ends.
            Flow publishTargetAsPoint()
            {
                lwc1(0, r.u32(s3));
                r.s32(v1, ball());
                swc1(r.u32(v1) + kKeeperPointX, 0);
                lwc1(0, r.u32(s3) + 8);
                r.s32(v1, ball());
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                return Flow::Leave;
            }

            // 0x9DE5E4. Try to commit a movement target; when that does not end the call the calm branch runs.
            Flow commitMovement()
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kCommitMoveTargetA, 0x9DE5E8);
                if (r(v0) != 0)
                    return Flow::Leave;
                rankedManId(kFirstManBySide, true, a0, v1, v0);
                recordIndex(a0, v1, v0);
                recordAddress(a0, v1, v0, s0);
                r.u64(a0, r(s4)); // footprint: set between the address steps
                r.u64(a1, g.read<uint8_t>(r.u32(s0)));
                r.s32(a2, 5);
                PES6_CALL(kRecordRank, 0x9DE658);
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a2, r(s2));
                PES6_CALL(kResolveSupportTarget, 0x9DE668);
                r.u64(a1, r(s0));
                r.u64(a0, r(s4));
                r.u64(a2, r(s3));
                r.u64(a3, r(s2));
                PES6_CALL(kTryCommitMoveTarget, 0x9DE67C);
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9DE684, 0x9DDF78);
                    return calmBranch();
                }
                return Flow::Leave;
            }

            // ---- the calm keeper (0x9DDF78) ------------------------------------------------------------------------
            Flow calmBranch()
            {
                r.s32(a0, ball());
                r.s32(v0, 13);
                r.u64(v1, g.read<uint16_t>(r.u32(a0) + kBallAction));
                if (r(v1) == r(v0))
                {
                    // ball action 13: when the ball's heading is within 65 of his second aim, restart the reaction timer
                    r.u64(a1, halfOf(kHeadingAim2));
                    r.u64(a0, g.read<uint16_t>(r.u32(a0) + kBallHeading));
                    PES6_CALL(kHeadingDistance, 0x9DDF90);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 65);
                    if (r(at) != 0)
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v0, global8(r.u32(v0) + 0x26DC));
                        putByte(kReactionTimer, r.u32(v0));
                    }
                }
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kFillTargetCalm, 0x9DDFB8);
                r.s32(s0, ball());
                r.u64(s1, g.read<uint8_t>(r.u32(s0) + kBallMeetingStep));
                r.s32(a0, 224);
                PES6_CALL(kFramesToTicks, 0x9DDFC8);
                r.s32(v1, r.u32(v0) - 1);
                r.u64(at, r.s(s1) < r.s(v1));
                if (r(at) == 0)
                    return meetingStepHere();
                return judgeTarget();
            }

            // 0x9DE694. The meeting step has come: case 0; a keeper in class 157 publishes his stored integer point
            // (+0x1CE / +0x1D0) with case 16 and the command bit.
            Flow meetingStepHere()
            {
                putByte(kPointCase, 0);
                r.s32(v1, 157);
                r.u64(a0, byteOf(kClass));
                if (r(a0) != r(v1))
                    return Flow::Leave;
                r.s32(a2, uint32_t(int32_t(shortOf(kTargetX))));
                r.s32(a0, 0x10000);
                r.s32(a1, ball());
                r.s32(v1, 16);
                mtc1(0, r.u32(a2));
                cvtSW(0, 0);
                swc1(r.u32(a1) + kKeeperPointX, 0);
                r.s32(a2, uint32_t(int32_t(shortOf(kTargetZ))));
                r.s32(a1, ball());
                mtc1(0, r.u32(a2));
                cvtSW(0, 0);
                swc1(r.u32(a1) + kKeeperPointZ, 0);
                putWord(kActFlags, r.u32(a0));
                putByte(kPointCase, r.u32(v1));
                PES6_BACK(0x9DE6EC, 0x9DE6A8);
                return Flow::Leave;
            }

            // 0x9DDFE0. s7 = TARGET is "deep": his direction times TARGET.x is below -36.1 m + 20 * rating / 256 m
            // (-9241 less 2048 when the ball is not in action 4, plus 20 * rating) and |TARGET.z| is under 9.16 m +
            // 2 * rating / 256 m. A deep TARGET with the ball heading into the goal in ball action 4 is published at once.
            Flow judgeTarget()
            {
                r.u64(v1, g.read<uint16_t>(r.u32(s0) + kBallAction));
                r.s32(a0, 4);
                if (r(v1) != r(a0))
                    r.s32(a0, 2048);
                else
                    r.u64(a0, 0);
                mtc1(0, r.u32(a0));
                lwc1(3, r.u32(s3));
                cvtSW(0, 0);
                r.s32(a0, kDeepLineX & 0xFFFF0000u);
                r.u64(a1, r(a0) | (kDeepLineX & 0xFFFFu));
                r.s32(a0, r.u32(s6) << 2);
                r.s32(a0, r.u32(a0) + r.u32(s6));
                r.s32(a0, r.u32(a0) << 2);
                mtc1(1, r.u32(a1));
                c->f[1] = FPU_SUB_S(c->f[1], c->f[0]);
                mtc1(0, r.u32(a0));
                cvtSW(0, 0);
                c->f[1] = FPU_ADD_S(c->f[1], c->f[0]);
                mtc1(0, r.u32(s5));
                cvtSW(0, 0);
                c->f[0] = FPU_MUL_S(c->f[0], c->f[3]);
                bool deep = false;
                if (lt(0, 1))
                {
                    loadAbsFloat(r.u32(s3) + kCandZ, a0, 0, 1, 2);
                    r.s32(a0, r.u32(s6) << 1);
                    mtc1(0, r.u32(a0));
                    cvtSW(1, 0);
                    luiOri(a0, kDeepHalfWidth);
                    mtc1(0, r.u32(a0));
                    c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                    deep = lt(2, 0);
                }
                r.u64(s7, deep ? 1 : 0);
                if (r(s7) != 0)
                {
                    r.u64(a0, halfOf(kHeadingIntoGoal));
                    if (r(a0) != 0)
                    {
                        r.s32(a0, 4);
                        if (r(v1) == r(a0))
                        {
                            swc1(r.u32(s0) + kKeeperPointX, 3);
                            r.s32(a0, 0x10000);
                            lwc1(0, r.u32(s3) + kCandZ);
                            r.s32(a1, ball());
                            r.s32(v1, 16);
                            swc1(r.u32(a1) + kKeeperPointZ, 0);
                            putWord(kActFlags, r.u32(a0));
                            putByte(kPointCase, r.u32(v1));
                            return Flow::Leave;
                        }
                    }
                }
                return laneBlockers();
            }

            // 0x9DE104. The goal lane blockers (0x985770) are asked for the two sides, the ranked men are picked and the
            // helpers 0x9DB360 (may end the call) and the opponent's intercept refresh run.
            Flow laneBlockers()
            {
                r.u64(v0, g.read<uint16_t>(r.u32(s0) + kBallCount6E));
                r.u64(at, r.s(v0) < 2);
                if (r(at) == 0)
                {
                    // the ball has been touched twice or more: the lane of the opposing keeper's side at the integer ball point
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(kOpponentKeeperId, 0x9DE114);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 255);
                    if (r(v1) == r(v0))
                    {
                        r.s32(a0, 1);
                    }
                    else
                    {
                        r.u64(a0, byteOf(kId));
                        PES6_CALL(kOpponentKeeperId, 0x9DE12C);
                        r.u64(v1, r(v0) & 0xFF);
                        r.s32(v0, 23);
                        r.divide(r.u32(v1), 23);
                        r.u64(a0, c->hi);
                    }
                    r.s32(v1, 0x590000);
                    r.s32(v0, 0x590000);
                    lwc1(1, r.u32(v1) + 0x1F1C);
                    r.s32(a1, 1);
                    lwc1(0, r.u32(v0) + 0x1F20);
                    r.u64(a2, 0);
                    cvtSW(12, 1);
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(a0, r.u32(v1) + r.u32(a0));
                    r.s32(v1, 0x590000);
                    r.s32(v0, r.u32(a0) << 6);
                    r.s32(v1, r.u32(v1) - 6736);
                    r.s32(a0, r.u32(v1) + r.u32(v0));
                    cvtSW(13, 0);
                    PES6_CALL(kGoalLaneBlockers, 0x9DE184);
                }
                else
                {
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(kOpponentKeeperId, 0x9DE194);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 255);
                    if (r(v1) == r(v0))
                    {
                        r.s32(v1, 1);
                    }
                    else
                    {
                        r.u64(a0, byteOf(kId));
                        PES6_CALL(kOpponentKeeperId, 0x9DE1AC);
                        r.u64(v1, r(v0) & 0xFF);
                        r.s32(v0, 23);
                        r.divide(r.u32(v1), 23);
                        r.u64(v1, c->hi);
                    }
                    // the forecast ball point at the tick index byte 0x5926E6
                    r.s32(v0, 0x590000);
                    r.s32(a3, ball());
                    r.u64(t0, global8(r.u32(v0) + 0x26E6));
                    r.s32(a1, 1);
                    r.s32(v0, r.u32(v1) << 3);
                    r.s32(v1, r.u32(v0) + r.u32(v1));
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) << 6);
                    r.s32(v0, r.u32(v0) - 6736);
                    r.s32(a0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, r.u32(t0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(a3));
                    lwc1(12, r.u32(v0) + kBallPredictedX);
                    lwc1(13, r.u32(v0) + kBallPredictedZ);
                    r.u64(a2, 0);
                    PES6_CALL(kGoalLaneBlockers, 0x9DE208);
                }
                return pickRankedMen();
            }

            // 0x9DE214 (a0 = side). S0 = the earlier opposing man (0x9D8D90 over the opposing third-ranked man); in a
            // ball action 4 / 8 / 2 / 3 with 48 frames of ticks past the threshold S0 becomes the opposing first man.
            // Then the goal lane of the keeper's own keeper at TARGET, S1 = the own side's ranked man (the second
            // ranked when the first is a standard role), and 0x9DB360 may answer for the whole tick.
            Flow pickRankedMen()
            {
                rankedManId(kRankedManC, true, a0, v1, v0);
                recordIndex(a0, v1, v0);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a0, r(s4));
                r.s32(a1, r.u32(v0) + r.u32(v1));
                PES6_CALL(kEarlierOpponent, 0x9DE268);
                r.s32(v1, ball());
                r.u64(s0, r(v0));
                r.s32(v0, 4);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallAction));
                bool aimedAction = false;
                if (r(v1) == r(v0))
                    aimedAction = true;
                else
                {
                    r.s32(v0, 8);
                    if (r(v1) == r(v0))
                        aimedAction = true;
                    else
                    {
                        r.s32(v0, 2);
                        if (r(v1) == r(v0))
                            aimedAction = true;
                        else
                        {
                            r.s32(v0, 3);
                            aimedAction = r(v1) == r(v0);
                        }
                    }
                }
                if (!aimedAction)
                {
                    r.u64(a0, byteOf(kId));
                }
                else
                {
                    r.s32(a0, 48);
                    PES6_CALL(kFramesToTicks, 0x9DE2B4);
                    mtc1(1, r.u32(v0));
                    r.s32(v0, 0x590000);
                    lwc1(0, r.u32(v0) + 0x26D8);
                    cvtSW(1, 1);
                    if (le(0, 1))
                    {
                        rankedManId(kFirstManBySide, true, a0, v1, v0);
                        recordIndex(a0, v1, v0);
                        recordAddress(a0, v1, v0, s0);
                    }
                    r.u64(a0, byteOf(kId));
                }
                PES6_CALL(kOwnKeeperId, 0x9DE334);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(kOwnKeeperId, 0x9DE34C);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(a0, c->hi);
                }
                lwc1(12, r.u32(s3));
                r.s32(v1, r.u32(a0) << 3);
                lwc1(13, r.u32(s3) + kCandZ);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a1, 0);
                r.u64(a2, 0);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(kGoalLaneBlockers, 0x9DE394);
                return pickSecondRecord();
            }

            // 0x9DE39C. S1: the own side's ranked man C (0x591E53 + 2 * side); 255 there = the special case, else when
            // that record is a standard role (0xA07FC0 non-zero) it stays, otherwise the ranked man D replaces it
            // unless 255.
            Flow pickSecondRecord()
            {
                rankedManId(kRankedManC, false, v0, v1, a1);
                if (r(v1) == r(a1))
                    return noRankedMan();
                r.s32(v0, 23);
                r.divide(r.u32(v1), 23);
                r.u64(a0, c->hi);
                recordAddress(a0, v1, v0, s1);
                r.u64(a0, r(s1));
                PES6_CALL(kIsStandardRole, 0x9DE3F8);
                if (r(v0) == 0)
                {
                    rankedManId(kRankedManD, false, a0, v1, v0);
                    if (r(v1) != r(v0))
                    {
                        r.s32(v0, 23);
                        r.divide(r.u32(v1), 23);
                        r.u64(a0, c->hi);
                        recordAddress(a0, v1, v0, s1);
                    }
                }
                return askCommitCheck();
            }

            // 0x9DE6F4. No ranked man C: S1 = the own first man; when that is the keeper himself the second man
            // replaces it (a backward jump to 0x9DE464 either way).
            Flow noRankedMan()
            {
                r.s32(v1, kFirstManBySide);
                r.s32(v1, r.u32(v1) + r.u32(v0));
                r.u64(a0, global8(r.u32(v1)));
                if (r(a0) == r(a1))
                {
                    r.s32(a1, 1);
                }
                else
                {
                    r.s32(v1, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a1, c->hi);
                }
                r.s32(v1, r.u32(a1) << 3);
                r.s32(a0, 0x590000);
                r.s32(a1, r.u32(v1) + r.u32(a1));
                r.s32(a0, r.u32(a0) - 6736);
                r.s32(a1, r.u32(a1) << 6);
                r.u64(v1, byteOf(kId));
                r.s32(s1, r.u32(a0) + r.u32(a1));
                r.u64(a0, g.read<uint8_t>(r.u32(s1)));
                if (r(a0) != r(v1))
                {
                    PES6_BACK(0x9DE744, 0x9DE464);
                    return askCommitCheck();
                }
                r.s32(a0, 0x590000);
                r.s32(v1, 255);
                r.s32(a0, r.u32(a0) + (kSecondManBySide & 0xFFFF));
                r.s32(v0, r.u32(a0) + r.u32(v0));
                r.u64(a0, global8(r.u32(v0)));
                if (r(a0) == r(v1))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.s32(v0, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a0, c->hi);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(v1, r.u32(v1) << 6);
                r.s32(s1, r.u32(v0) + r.u32(v1));
                PES6_BACK(0x9DE794, 0x9DE464);
                return askCommitCheck();
            }

            // 0x9DE464. The rank of S0 (0x90BA50) and the commit check (0x9DB360 over S0 / S1 / TARGET / ALT): when it
            // answers yes the call ends.
            Flow askCommitCheck()
            {
                r.u64(a1, g.read<uint8_t>(r.u32(s0)));
                r.u64(a0, r(s4));
                r.s32(a2, 5);
                PES6_CALL(kRecordRank, 0x9DE46C);
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a2, r(s1));
                r.u64(a3, r(s3));
                r.u64(t0, r(s8));
                PES6_CALL(kCommitCheck, 0x9DE484);
                if (r(v0) != 0)
                    return Flow::Leave;
                return refreshIntercept();
            }

            // 0x9DE79C. The opponent's cached intercept (0xA14EC0) is refreshed when it is not valid (0xAA9F90 finds the
            // step; an opponent in class 7 gets his intercept reset); then CURRENT is copied from the keeper slot of
            // the ball object and costed against the keeper's distance to his own goal line.
            Flow refreshIntercept()
            {
                r.u64(a0, r(s0));
                r.u64(a1, r(s4));
                PES6_CALL(kInterceptValid, 0x9DE7A0);
                if (r(v0) == 0)
                {
                    r.s32(a2, g.read<uint32_t>(r.u32(s0) + kSpeedWord));
                    r.u64(a0, r(s0));
                    r.u64(a1, r(s4));
                    r.u64(a3, 0);
                    r.s32(t0, 256);
                    r.s32(t1, uint32_t(-704));
                    PES6_CALL(kFindInterceptStep, 0x9DE7C4);
                    r.u64(v1, g.read<uint8_t>(r.u32(s0) + kClass));
                    r.s32(v0, 7);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s4));
                        PES6_CALL(kResetIntercept, 0x9DE7E0);
                    }
                }
                return costTheCandidates();
            }

            // 0x9DE7E8. CURRENT = the point stored in the ball object's keeper slot (x, y, z), its cost the squared
            // distance of the opponent S0 to it, its ticks the ball's meeting step, its goal distance the squared
            // distance of the point to the middle of his own goal line (-52.6 m along his direction, z = 0); the
            // published point is copied to 0x592274 / 0x592278. Costs are biased by the rating and by his class.
            Flow costTheCandidates()
            {
                r.s32(v0, ball());
                r.u64(a0, r(s0));
                lwc1(0, r.u32(v0) + kKeeperPointX);
                swc1(r.u32(s2), 0);
                lwc1(0, r.u32(s2));
                lwc1(1, r.u32(v0) + kKeeperPointY);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(0));
                swc1(r.u32(s2) + 4, 1);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                swc1(r.u32(s2) + 8, 0);
                lwc1(0, r.u32(s2) + 8);
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kBallMeetingStep));
                cvtWS(0, 0);
                r.s32(a2, bitsOf(0));
                putCandWord(s2, kCandTicks, r.u32(v0)); // the delay slot of the jal
                PES6_CALL(kDistanceSqToPoint, 0x9DE824);
                putCandWord(s2, kCandCost, r.u32(v0));
                lwc1(2, r.u32(s2));
                r.s32(v1, uint32_t(int32_t(shortOf(kGoalDirection))));
                luiOri(v0, kOwnGoalLineX);
                mtc1(3, r.u32(v0));
                lwc1(1, r.u32(s2) + kCandZ);
                mtc1(0, r.u32(0));
                mtc1(4, r.u32(v1));
                cvtSW(4, 4);
                c->f[3] = FPU_MUL_S(c->f[3], c->f[4]);
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
                // trunc.w.s f1,f2 and f0,f0
                {
                    const int32_t t1v = FPU_CVT_W_S(c->f[2]);
                    std::memcpy(&c->f[1], &t1v, 4);
                    cvtWS(0, 0);
                }
                r.s32(v0, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.mult(v0, v0, v0);
                r.s32(a1, ball());
                r.s32(a0, 0x590000);
                r.s32(v1, 0x590000);
                r.u64(at, r.s(s6) < 50);
                r.s32(v0, g.read<uint32_t>(r.u32(s3) + kCandCost));
                g.write<uint32_t>(sp() + 160, r.u32(v0)); // TARGET's cost before the biases
                r.maddu(v0, a2, a2);
                putCandWord(s2, kCandGoalDistSq, r.u32(v0));
                lwc1(0, r.u32(a1) + kKeeperPointX);
                swc1(r.u32(a0) + (kLastPointX & 0xFFFF), 0);
                lwc1(0, r.u32(a1) + kKeeperPointZ);
                swc1(r.u32(v1) + (kLastPointZ & 0xFFFF), 0);
                if (r(at) == 0)
                {
                    // rating 50 or more: CURRENT's cost grows by 8 * (rating - 50)^2
                    r.s32(v0, r.u32(s6) - 50);
                    r.mult(v1, v0, v0);
                    r.s32(v0, candWord(s2, kCandCost));
                    r.s32(v1, r.u32(v1) << 3);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    putCandWord(s2, kCandCost, r.u32(v0));
                    PES6_BACK(0x9DEC40, 0x9DE8D8);
                }
                else
                {
                    r.u64(v1, byteOf(kClass));
                    r.s32(v0, 157);
                    if (r(v1) != r(v0))
                    {
                        // rating under 50: TARGET's cost grows by 8 * (50 - rating)^2 (not for class 157)
                        r.s32(v0, 50);
                        r.s32(v0, r.u32(v0) - r.u32(s6));
                        r.mult(v0, v0, v0);
                        r.s32(v1, r.u32(v0) << 3);
                        r.s32(v0, g.read<uint32_t>(sp() + 160));
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        putCandWord(s3, kCandCost, r.u32(v0));
                    }
                }
                return classBiases();
            }

            // 0x9DE8D8. Class 157 adds 65536 to CURRENT's cost; being the controlled player B adds 262144 to it; a
            // keeper not in class 157 whose TARGET is not deep adds 1048576 to TARGET's cost. Then 0x9D9800 decides
            // whether to go on.
            Flow classBiases()
            {
                r.u64(v1, byteOf(kClass));
                r.s32(v0, 157);
                if (r(v1) == r(v0))
                {
                    r.s32(v1, candWord(s2, kCandCost));
                    r.s32(v0, 0x10000);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    putCandWord(s2, kCandCost, r.u32(v0));
                    PES6_BACK(0x9DEC54, 0x9DE8E8);
                }
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, global8(r.u32(v0) + (kControlledIdB & 0xFFFF)));
                if (r(v1) == r(v0))
                {
                    r.s32(v1, candWord(s2, kCandCost));
                    r.s32(v0, 0x40000);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    putCandWord(s2, kCandCost, r.u32(v0));
                    PES6_BACK(0x9DEC68, 0x9DE8FC);
                }
                r.u64(v1, byteOf(kClass));
                r.s32(v0, 157);
                if (r(v1) != r(v0) && r(s7) == 0)
                {
                    r.s32(v1, candWord(s3, kCandCost));
                    r.s32(v0, 0x100000);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    putCandWord(s3, kCandCost, r.u32(v0));
                }
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a2, r(s3));
                r.u64(a3, r(s2));
                r.u64(t0, r(s7));
                PES6_CALL(kGoOnCheck, 0x9DE934);
                if (r(v0) == 0)
                    return goForBall(0x9DF1AC);
                return buildMask();
            }

            // 0x9DF194. Hand over to 0x9DD940 (keep approaching the ball); the call ends. Two call sites in the original.
            Flow goForBall(uint32_t site)
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a2, r(s7));
                r.u64(a3, r(s5));
                r.u64(t0, r(s3));
                r.u64(t1, r(s8));
                r.u64(t2, r(s2));
                PES6_CALL(kGoForBall, site);
                return Flow::Leave;
            }

            // 0x9DE944. s6 = a four-bit mask: 1 the keeper can handle the ball (0x9BF770), 2 TARGET lies in his own half
            // beyond -20.1 m along his direction, 4 |TARGET.z| is inside the box (20.16 m), 8 the reaction counter has
            // run out or CURRENT lies behind the line (his direction times CURRENT.x below -37.1 m).
            Flow buildMask()
            {
                r.u64(a0, r(s4));
                r.u64(a1, 0);
                r.u64(s6, 0);
                PES6_CALL(kCanHandleBall, 0x9DE94C);
                if (r(v0) != 0)
                    r.s32(s6, r.u32(s6) + 1);
                mtc1(0, r.u32(s5));
                luiOri(v0, kHalfwayLineX);
                lwc1(1, r.u32(s3));
                cvtSW(2, 0);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                mtc1(0, r.u32(v0));
                if (lt(1, 0))
                    r.s32(s6, r.u32(s6) + 2);
                loadAbsFloat(r.u32(s3) + kCandZ, v0, 0, 0, 1);
                luiOri(v0, kBoxHalfWidth);
                mtc1(0, r.u32(v0));
                if (lt(1, 0))
                    r.s32(s6, r.u32(s6) + 4);
                r.s32(v0, wordOf(kReactionCounter));
                bool eight = r(v0) != 0;
                if (!eight)
                {
                    mtc1(0, r.u32(s5));
                    lwc1(1, r.u32(s2));
                    luiOri(v0, kOwnGoalLineX);
                    cvtSW(2, 0);
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    mtc1(0, r.u32(v0));
                    if (le(1, 0))
                    {
                        eight = true;
                    }
                    else
                    {
                        luiOri(v0, kBehindLineX);
                        mtc1(0, r.u32(v0));
                        eight = lt(1, 0);
                    }
                }
                if (eight)
                    r.s32(s6, r.u32(s6) + 8);
                r.s32(v0, 15);
                if (r(s6) == r(v0))
                    return allFourSet();
                return lastTouchBranch();
            }

            // 0x9DEA44. Not all four bits. The opponent touched the ball last, the ball's +0x50 is 8704 or more, 0x9BBE90
            // says no, +0x30 is zero and CURRENT (direction * x) is at or behind -52.6 m: pointNearBall may then make the
            // keeper wait. Any other outcome goes on to the cost comparison / the deep-target test.
            Flow lastTouchBranch()
            {
                r.u64(a0, r(s4));
                PES6_CALL(kLastTouchIsOpponent, 0x9DEA44);
                r.s32(v1, 1);
                if (r(v0) == r(v1))
                {
                    r.s32(v0, ball());
                    r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBallSpeedWord));
                    r.u64(v0, r.s(v0) < 8704);
                    if (r(v0) == 0)
                    {
                        r.u64(a0, r(s4));
                        PES6_CALL(kBallLeavesPlay, 0x9DEA6C);
                        if (r(v0) == 0)
                        {
                            r.u64(v0, halfOf(kHeadingIntoGoal));
                            if (r(v0) == 0)
                            {
                                mtc1(0, r.u32(s5));
                                luiOri(v0, kOwnGoalLineX);
                                lwc1(1, r.u32(s2));
                                cvtSW(2, 0);
                                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                                mtc1(0, r.u32(v0));
                                if (le(1, 0))
                                {
                                    Flow f = pointNearBall();
                                    if (f != Flow::Next)
                                        return f;
                                }
                            }
                        }
                    }
                }
                return afterLastTouch();
            }

            // 0x9DEAB4. With the point-ahead heading (+0xA8) within 57 of the ball's, or TARGET more than 15.16 m out
            // sideways, the keeper waits (0x9DF040: Leave) when TARGET is 8 m or more from him or the forecast ball x
            // (direction * x at the tick byte 0x5926E6) is behind -52.1 m; Next goes on to 0x9DEB98.
            Flow pointNearBall()
            {
                r.s32(v0, ball());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeading));
                r.u64(a0, halfOf(kPointAheadHeading));
                PES6_CALL(kHeadingDistance, 0x9DEABC);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 57);
                if (r(at) == 0)
                {
                    loadAbsFloat(r.u32(s3) + kCandZ, v0, 0, 0, 1);
                    luiOri(v0, kSideLimitZ);
                    mtc1(0, r.u32(v0));
                    if (le(1, 0))
                        return Flow::Next;
                }
                lwc1(1, r.u32(s3));
                lwc1(0, r.u32(s3) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0x9DEB38);
                r.s32(at, kMinPointDistSq & 0xFFFF0000u);
                r.u64(at, r(at) | (kMinPointDistSq & 0xFFFFu));
                r.u64(at, r(v0) < r(at));
                if (r(at) == 0)
                    return restartReactionTimer();
                r.s32(v1, 0x590000);
                r.s32(a2, ball());
                r.u64(a1, global8(r.u32(v1) + (kTickByteE6 & 0xFFFF)));
                r.s32(a0, kPointAheadLimitX & 0xFFFF0000u);
                mtc1(0, r.u32(s5));
                cvtSW(2, 0);
                r.u64(v1, r(a0) | (kPointAheadLimitX & 0xFFFFu));
                r.s32(a0, r.u32(a1) << 2);
                r.s32(a0, r.u32(a0) + r.u32(a2));
                lwc1(1, r.u32(a0) + kBallPredictedX);
                mtc1(0, r.u32(v1));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (lt(1, 0))
                    return restartReactionTimer();
                return Flow::Next;
            }

            // 0x9DF040. The reaction timer is reloaded from 0x5926EC, case 0; the call ends.
            Flow restartReactionTimer()
            {
                r.s32(v1, 0x590000);
                r.u64(v1, global8(r.u32(v1) + (kReactionLimit & 0xFFFF)));
                putByte(kReactionTimer, r.u32(v1));
                putByte(kPointCase, 0); // the delay slot of the jump out
                return Flow::Leave;
            }

            // 0x9DEB98. With TARGET deep (s7) the last-touch test decides; otherwise the cost comparison.
            Flow afterLastTouch()
            {
                if (r(s7) != 0)
                    return deepTargetTouch();
                return compareCosts();
            }

            // 0x9DF054. TARGET is deep: unless the opponent touched the ball last or the keeper's +0x114 is under 512
            // he must have +0x4C (can handle) set, otherwise the keeper publishes TARGET (case 16) and releases.
            Flow deepTargetTouch()
            {
                r.u64(a0, r(s4));
                PES6_CALL(kLastTouchIsOpponent, 0x9DF054);
                r.s32(v1, 1);
                if (r(v0) != r(v1))
                {
                    r.s32(v0, wordOf(kTicksWord));
                    r.u64(v0, r(v0) < 512);
                    if (r(v0) == 0)
                    {
                        r.u64(v0, byteOf(kCanHandle));
                        if (r(v0) == 0)
                        {
                            PES6_BACK(0x9DF07C, 0x9DEBA0);
                            return compareCosts();
                        }
                    }
                }
                lwc1(0, r.u32(s3));
                r.s32(v1, ball());
                r.s32(v0, 16);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                lwc1(0, r.u32(s3) + kCandZ);
                r.s32(v1, ball());
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                r.s32(a0, candWord(s3, kCandTicks));
                r.s32(v1, ball());
                g.write<uint8_t>(r.u32(v1) + kBallMeetingStep, uint8_t(r.u32(a0)));
                r.s32(v1, ball());
                g.write<uint8_t>(r.u32(v1) + kBallActFlag, 0);
                putByte(kPointCase, r.u32(v0));
                return releaseToSecondRecord();
            }

            // 0x9DF0B8. The act bit is set and the keeper releases to S1 (0x9D8F10, flag 0); the call ends.
            Flow releaseToSecondRecord()
            {
                r.s32(v0, 0x10000);
                r.u64(a1, r(s1));
                putWord(kActFlags, r.u32(v0));
                r.u64(a0, r(s4));
                r.u64(a2, 0);
                PES6_CALL(kReleaseToRecord, 0x9DF0C8);
                return Flow::Leave;
            }

            // 0x9DEBA0. Case 0. ALT's cost under CURRENT's and under TARGET's + 65536, the keeper not the controlled
            // player B and S1 not in class 24 / 16: command word 4352 and the keeper's approach (0x9D9C50), after a
            // timer reload when the opponent did not touch the ball last; otherwise 0x9DF0E8 decides by +0x114.
            Flow compareCosts()
            {
                putByte(kPointCase, 0);
                r.s32(a0, candWord(s8, kCandCost));
                r.s32(v0, candWord(s2, kCandCost));
                r.u64(at, r.s(a0) < r.s(v0));
                if (r(at) != 0)
                {
                    r.s32(v1, candWord(s3, kCandCost));
                    r.s32(v0, 0x10000);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    r.u64(at, r.s(a0) < r.s(v0));
                    if (r(at) != 0)
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v1, byteOf(kId));
                        r.u64(v0, global8(r.u32(v0) + (kControlledIdB & 0xFFFF)));
                        if (r(v1) != r(v0))
                        {
                            r.u64(v1, g.read<uint8_t>(r.u32(s1) + kClass));
                            r.s32(v0, 24);
                            if (r(v1) != r(v0))
                            {
                                r.s32(v0, 16);
                                if (r(v1) != r(v0))
                                    return approachWhenTouched();
                            }
                        }
                    }
                }
                return approachByTicks();
            }

            // 0x9DEC00. The opponent touched the ball last: command word 4352 and the approach; else the timer is
            // reloaded first (0x9DF0D8).
            Flow approachWhenTouched()
            {
                r.u64(a0, r(s4));
                PES6_CALL(kLastTouchIsOpponent, 0x9DEC00);
                if (r(v0) == 0)
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, global8(r.u32(v0) + (kReactionLimit & 0xFFFF)));
                    putByte(kReactionTimer, r.u32(v0));
                    PES6_BACK(0x9DF0E0, 0x9DEC10);
                }
                return commandAndApproach();
            }

            // 0x9DEC10.
            Flow commandAndApproach()
            {
                r.s32(v0, 4352);
                r.u64(a1, r(s0));
                putWord(kCommandWord, r.u32(v0));
                r.u64(a0, r(s4));
                PES6_CALL(kApproachOwn, 0x9DEC1C);
                return Flow::Leave;
            }

            // 0x9DF0E8. With +0x114 above 5120 the approach (after the timer reload when the opponent did not touch
            // the ball last); else the ball act flag is set, the intercept search runs on the keeper himself and the
            // case becomes 18.
            Flow approachByTicks()
            {
                r.s32(v0, wordOf(kTicksWord));
                r.u64(at, r(v0) < 5121);
                if (r(at) == 0)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(kLastTouchIsOpponent, 0x9DF0F8);
                    if (r(v0) == 0)
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v0, global8(r.u32(v0) + (kReactionLimit & 0xFFFF)));
                        putByte(kReactionTimer, r.u32(v0));
                        PES6_BACK(0x9DF124, 0x9DF108);
                    }
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s0));
                    PES6_CALL(kApproachOwn, 0x9DF10C);
                    return Flow::Leave;
                }
                r.s32(v1, ball());
                r.s32(a0, 1);
                r.s32(v0, 0x66666667);
                g.write<uint8_t>(r.u32(v1) + kBallActFlag, uint8_t(r.u32(a0)));
                r.s32(a0, wordOf(kSpeedWord));
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.mult(0, v0, v1);
                r.s32(v1, r.u32(v1) >> 31);
                r.u64(v0, c->hi);
                r.u64(a0, r(s4));
                r.u64(a1, r(s4));
                r.u64(a3, 0);
                r.s32(t0, 64);
                r.s32(t1, uint32_t(-320));
                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 2));
                r.s32(a2, r.u32(v0) + r.u32(v1));
                PES6_CALL(kFindInterceptStep, 0x9DF174);
                r.u64(a0, r(s4));
                r.u64(a1, r(s4));
                PES6_CALL(kResetIntercept, 0x9DF180);
                r.s32(v0, 18);
                putByte(kPointCase, r.u32(v0));
                PES6_BACK(0x9DF18C, 0x9DF0B8);
                return releaseToSecondRecord();
            }

            // ---- all four bits set (0x9DEC70) ----------------------------------------------------------------------
            // 0x9DABB0 compares the keeper against S0 over TARGET / CURRENT (it also writes the byte at sp+271); when it
            // says "nothing to do" the ball's squared distances to TARGET and ALT decide whether he keeps going for
            // the ball (0x9DD940) or acts on TARGET (case 16 / 17).
            Flow allFourSet()
            {
                r.s32(t0, g.read<uint32_t>(sp() + 160));
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a2, r(s3));
                r.u64(a3, r(s2));
                r.s32(t1, sp() + 271);
                g.write<uint8_t>(sp() + 271, 0);
                PES6_CALL(kCompareBallToPoints, 0x9DEC88);
                if (r(v0) != 0)
                    return Flow::Leave;
                lwc1(1, r.u32(s3));
                lwc1(0, r.u32(s3) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.s32(a0, ball());
                PES6_CALL(kSquaredDistanceXZ, 0x9DECB0);
                lwc1(1, r.u32(s8));
                r.s32(a0, ball());
                lwc1(0, r.u32(s8) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(s6, r(v0));
                PES6_CALL(kSquaredDistanceXZ, 0x9DECD4);
                // v0 = the ball's squared distance to ALT, s6 = to TARGET
                r.s32(a1, ball());
                r.s32(v1, g.read<uint32_t>(r.u32(a1) + kBallSpeedWord));
                r.u64(at, r.s(v1) < 2049);
                bool closer = false; // 0x9DED5C is entered after a "no"
                if (r(at) == 0)
                {
                    r.s32(v1, wordOf(kTicksWord));
                    r.u64(at, r(v1) < 769);
                    if (r(at) == 0)
                    {
                        r.u64(at, r.s(v0) < r.s(s6));
                        if (r(at) != 0)
                        {
                            r.s32(a0, candWord(s3, kCandTicks));
                            r.s32(v1, candWord(s8, kCandTicks));
                            r.u64(at, r.s(v1) < r.s(a0));
                            if (r(at) != 0)
                            {
                                r.u64(a0, halfOf(kPointAheadHeading));
                                r.u64(a1, g.read<uint16_t>(r.u32(a1) + kBallHeading));
                                PES6_CALL(kHeadingDistance, 0x9DED24);
                                r.u64(v1, r(v0) & 0xFFFF);
                                r.u64(at, r.s(v1) < 65);
                                if (r(at) != 0)
                                {
                                    putByte(kPointCase, 0);
                                    r.s32(v1, 1);
                                    PES6_BACK(0x9DEE70, 0x9DED9C);
                                    closer = true;
                                }
                                else
                                {
                                    r.s32(v1, 0x590000);
                                    r.s32(a1, candWord(s3, kCandTicks));
                                    r.u64(a0, global8(r.u32(v1) + (kTickByteDE & 0xFFFF)));
                                    r.s32(v1, candWord(s8, kCandTicks));
                                    r.s32(v1, r.u32(v1) + r.u32(a0));
                                    r.u64(at, r.s(v1) < r.s(a1));
                                    if (r(at) != 0)
                                    {
                                        putByte(kPointCase, 0);
                                        r.s32(v1, 1);
                                        PES6_BACK(0x9DEE70, 0x9DED9C);
                                        closer = true;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!closer)
                {
                    // 0x9DED5C: TARGET's goal distance must be at least 8 m squared and ALT must not arrive 1 tick
                    // table byte later than TARGET
                    r.s32(v1, candWord(s3, kCandGoalDistSq));
                    r.s32(at, kMinPointDistSq & 0xFFFF0000u);
                    r.u64(at, r(at) | (kMinPointDistSq & 0xFFFFu));
                    r.u64(at, r.s(v1) < r.s(at));
                    if (r(at) != 0)
                    {
                        r.u64(v1, 0);
                        PES6_BACK(0x9DEE78, 0x9DED9C);
                    }
                    else
                    {
                        r.s32(v1, 0x590000);
                        r.s32(a0, candWord(s3, kCandTicks));
                        r.u64(a1, global8(r.u32(v1) + (kTickByteE6 & 0xFFFF)));
                        r.s32(v1, candWord(s8, kCandTicks));
                        r.s32(a0, r.u32(a0) + r.u32(a1));
                        r.u64(at, r.s(v1) < r.s(a0));
                        if (r(at) == 0)
                        {
                            r.u64(v1, 0);
                            PES6_BACK(0x9DEE78, 0x9DED9C);
                        }
                        else
                        {
                            putByte(kPointCase, 0);
                            r.s32(v1, 1);
                        }
                    }
                }
                return afterBallComparison();
            }

            // 0x9DED9C. v1 = 1: keep going for the ball (0x9DD940, the call ends). Else the reaction counter is
            // restarted when it equals the reload byte, and the ladder 0x9DEDB8 / 0x9DEE20 picks the case.
            Flow afterBallComparison()
            {
                if (r(v1) != 0)
                    return goForBall(0x9DEE98);
                r.s32(v1, 0x590000);
                r.s32(a0, wordOf(kReactionCounter));
                r.u64(v1, global8(r.u32(v1) + (kReactionReload & 0xFFFF)));
                if (r(a0) == r(v1))
                {
                    r.s32(v1, 0x590000);
                    r.u64(v1, global8(r.u32(v1) + (kReactionLimit & 0xFFFF)));
                    putWord(kReactionCounter, r.u32(v1));
                    PES6_BACK(0x9DEEB0, 0x9DEDB8);
                }
                return classLadder();
            }

            // 0x9DEDB8. When the byte 0x5926FC (as ticks) is over the threshold or the class is 157 / 130 the case is
            // chosen at once; else (a class that may still release) 0x9DEEB8 releases or approaches first.
            Flow classLadder()
            {
                r.s32(v1, 0x590000);
                r.s32(a0, 0x590000);
                r.u64(v1, global8(r.u32(v1) + (kTickByteFC & 0xFFFF)));
                lwc1(1, r.u32(a0) + (kTickThreshold & 0xFFFF));
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                bool choose = lt(1, 0);
                if (!choose)
                {
                    r.u64(a0, byteOf(kClass));
                    r.s32(v1, 157);
                    if (r(a0) == r(v1))
                        return releaseOrApproach();
                    r.s32(v1, 130);
                    if (r(a0) == r(v1))
                        return releaseOrApproach();
                }
                return chooseCase();
            }

            // 0x9DEE1C. v1 = the flag byte at sp+271 (0x9DABB0 set it): 0 -> TARGET is published (case 16, ball
            // meeting step = TARGET's ticks); non-zero -> case 17. Then the act bit is set; the call ends.
            Flow chooseCase()
            {
                r.u64(v1, g.read<uint8_t>(sp() + 271));
                return chooseCaseWithFlag();
            }

            Flow chooseCaseWithFlag()
            {
                if (r(v1) != 0)
                {
                    r.s32(v1, 17);
                    putByte(kPointCase, r.u32(v1));
                }
                else
                {
                    lwc1(0, r.u32(s3));
                    r.s32(a0, ball());
                    r.s32(v1, 16);
                    swc1(r.u32(a0) + kKeeperPointX, 0);
                    lwc1(0, r.u32(s3) + kCandZ);
                    r.s32(a0, ball());
                    swc1(r.u32(a0) + kKeeperPointZ, 0);
                    r.s32(a1, candWord(s3, kCandTicks));
                    r.s32(a0, ball());
                    g.write<uint8_t>(r.u32(a0) + kBallMeetingStep, uint8_t(r.u32(a1)));
                    putByte(kPointCase, r.u32(v1));
                }
                r.s32(v1, 0x10000);
                putWord(kActFlags, r.u32(v1));
                return Flow::Leave;
            }

            // 0x9DEEB8. Release to S1 with flag 0 (then the case choice at 0x9DEE20) unless +0x114 is under 1024, the
            // keeper has a standard role code, the byte 0x5926E8 is not over the threshold and either his heading is
            // 120 or more from the ball's or the ball's +0x50 is under 512: then 0x9DEF6C may choose flag 1.
            Flow releaseOrApproach()
            {
                r.s32(v0, wordOf(kTicksWord));
                r.u64(v0, r(v0) < 1024);
                if (r(v0) == 0)
                    return releaseFlag0();
                r.u64(a0, r(s4));
                PES6_CALL(kIsStandardRole, 0x9DEEE0);
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9DEEE8, 0x9DEEC8);
                    return releaseFlag0();
                }
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                r.u64(v0, global8(r.u32(v0) + (kTickByteE8 & 0xFFFF)));
                lwc1(1, r.u32(v1) + (kTickThreshold & 0xFFFF));
                mtc1(0, r.u32(v0));
                cvtSW(0, 0);
                if (lt(1, 0))
                {
                    PES6_BACK(0x9DEF30, 0x9DEEC8);
                    return releaseFlag0();
                }
                r.s32(v0, ball());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeading));
                r.u64(a0, halfOf(kHeadingWord));
                PES6_CALL(kHeadingDistance, 0x9DEF40);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 120);
                if (r(at) != 0)
                {
                    r.s32(v0, ball());
                    r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBallSpeedWord));
                    r.u64(at, r.s(v0) < 512);
                    if (r(at) == 0)
                    {
                        PES6_BACK(0x9DEF64, 0x9DEEC8);
                        return releaseFlag0();
                    }
                }
                return releaseDecision();
            }

            // 0x9DEF6C. Flag 1 needs: the keeper's table entry for S0's id (+0x158 + 4 * id) under 4194305, TARGET's cost
            // at least 0x24000 and under speed / 24 + 640 - 3 * byte +0x60 (speed = +0x58), the heading +0x10C within 16
            // of +0x26 and the forecast ball x at ticks(18 frames) not behind -0.75 m; any miss gives flag 0.
            Flow releaseDecision()
            {
                r.u64(v0, g.read<uint8_t>(r.u32(s0)));
                r.s32(at, kMinPointDistSq & 0xFFFF0000u);
                r.u64(at, r(at) | (kMinPointDistSq & 0xFFFFu));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(s4));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + kTableByOpponent));
                r.u64(at, r(v0) < r(at));
                if (r(at) == 0)
                    return releaseFlag1();
                r.s32(a2, candWord(s3, kCandCost));
                r.s32(v0, 0x20000);
                r.u64(v0, r(v0) | 0x4000);
                r.u64(v0, r.s(a2) < r.s(v0));
                if (r(v0) != 0)
                    return releaseFlag1();
                r.s32(v1, wordOf(kSpeedWord));
                r.s32(v0, 0x2AAA0000);
                r.u64(v0, r(v0) | 0xAAAB);
                r.mult(0, v0, v1);
                r.s32(a1, r.u32(v1) >> 31);
                r.u64(v1, c->hi);
                r.u64(a0, byteOf(kByte60));
                r.s32(v0, 640);
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                r.s32(a1, r.u32(v1) + r.u32(a1));
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(a1) + r.u32(v0));
                r.u64(at, r.s(a2) < r.s(v0));
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DEFE8, 0x9DEEC8);
                    return releaseFlag0();
                }
                r.u64(a1, halfOf(kHeadingAim));
                r.u64(a0, halfOf(kHeadingWord));
                PES6_CALL(kHeadingDistance, 0x9DEFF4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 17);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DF004, 0x9DEEC8);
                    return releaseFlag0();
                }
                r.s32(a0, 18);
                PES6_CALL(kFramesToTicks, 0x9DF00C);
                r.s32(v1, ball());
                r.s32(a0, r.u32(v0) << 2);
                luiOri(v0, kForecastEarlyBehindX);
                mtc1(0, r.u32(v0));
                r.s32(v0, r.u32(a0) + r.u32(v1));
                lwc1(1, r.u32(v0) + kBallPredictedX224);
                if (lt(1, 0))
                {
                    PES6_BACK(0x9DF030, 0x9DEEC8);
                    return releaseFlag0();
                }
                return releaseFlag1();
            }

            // 0x9DF038. Release to S1 with flag 1 (a backward jump to 0x9DEECC).
            Flow releaseFlag1()
            {
                r.s32(a2, 1);
                PES6_BACK(0x9DF038, 0x9DEECC);
                return releaseStep();
            }

            // 0x9DEEC8. Release to S1 with flag 0.
            Flow releaseFlag0()
            {
                r.u64(a2, 0);
                return releaseStep();
            }

            // 0x9DEECC. 0x9D8F10(keeper, S1, flag), then the case choice with the byte at sp+271.
            Flow releaseStep()
            {
                r.u64(a1, r(s1));
                r.u64(a0, r(s4));
                PES6_CALL(kReleaseToRecord, 0x9DEED0);
                r.u64(v1, g.read<uint8_t>(sp() + 271));
                PES6_BACK(0x9DEED8, 0x9DEE20);
                return chooseCaseWithFlag();
            }
        };

        Result keeperReactBallFree(Guest &g)
        {
            Frame frame{g, 272, 144, 9};
            if (!frame.enter())
                return Result::Declined;
            KeeperReact react(g);
            if (react.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DF1DC);
        }
    }

    void addKeeper4Rewrites()
    {
        Rewrite r{.name = "Pes6Ai_KeeperReactBallFree", .group = "k4x", .addr = 0x9DDCF0, .run = keeperReactBallFree,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
