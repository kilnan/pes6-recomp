// Three small judges of the goalkeeper's reaction (game.ovl), called by the keeper choosers (game_keeper4.cpp,
// docs/GAME_AI.md section 16.14). All three answer with v0 (1 / 0) and write a little into the keeper's record:
//
//   0x9DD310 Pes6Keeper_ReactionGate  (keeper): "has the ball just been played at him?", non-zero = yes, he must react
//            now. Called first by 0x9DDCF0 (Pes6Ai_KeeperReactBallFree); a yes ends that chooser's call at once.
//   0x9DB360 Pes6Keeper_CommitCheck   (keeper, S1, S0, TARGET, ALT): fills ALT from the ball's keeper point and decides
//            whether the keeper commits the whole tick (1) or not (0). S0 is the opposing first man, S1 the own side's
//            ranked man, TARGET / ALT are 24-byte candidate points (x / y / z floats, +0xC cost, +0x10 ticks, +0x14 the
//            squared distance of the point to the middle of his own goal line).
//   0x9D9800 Pes6Keeper_GoOnCheck     (keeper, S0, TARGET, CURRENT, deep): 0 = hand over to the approach helper 0x9DD940,
//            1 = go on with the chooser.
//
// How they are written: as game_keeper4.cpp. Resumable: every call goes through the table at its own original call site
// (PES6_CALL), every taken backward branch of the original is a PES6_BACK (32 cycles, possible stop) with the original
// resume label. The decision is a machine of named steps (an enum); a step is a stretch of the original between two of
// its branch targets. All registers, including the 128-bit halves, HI/LO, f0..f19 and FCR31, are left as the original
// leaves them (the register assignments in the steps only serve that; the football meaning is in the comments).
// Conventions: u16 headings (0x10000 = a full turn), distances in 1/256 m (squared in the same unit squared), hex
// offsets, "frames" go through 0x2AE670 to "ticks".
//
// Unreachable in the original and not written: the unsigned-to-float branch after `bltz` on a zero-extended `lbu`
// byte (0x9DD3D8, 0x9DD578, 0x9DD7F0): a byte is never negative.
//
// Jump table of 0x9DD310 (0xCAA8B0, 13 entries indexed by the ball's last action +0x84): the entry is read from guest RAM
// at run time; the rewrite declines before changing anything if the entry for the current action is not one of the
// ten labels the original knows.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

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
            // mult rd, rs, rt: HI / LO and rd = the low word of the product
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                s32(rd, uint32_t(int32_t(p)));
            }
            // mult $zero, rs, rt: HI / LO only
            void multHiLo(int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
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

        // The stack frame: ra at raOffset, the saved registers (128 bit each) below it.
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

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Step::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Step::Stopped; } while (0)

        // ---- callees ------------------------------------------------------------------------------------------------
        constexpr uint32_t kRescaleRating = 0x288670;        // Pes6Attribute_Rescale(attr & 0x7F, 40)
        constexpr uint32_t kFramesToTicks = 0x2AE670;        // frames -> ticks (not random)
        constexpr uint32_t kMatchStateByte = 0x9E1C90;       // Pes6Table_ByteAtCBBDE0(index)
        constexpr uint32_t kByteMatchesAnyOfEight = 0x997EB0; // Pes6Table_ByteMatchesAnyOfEight(record)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;      // Pes6Heading_DistanceCoarse(a, b)
        constexpr uint32_t kReactionDelay = 0x9B9BA0;        // Pes6Player_GetKeeperReactionDelay(record): 5, 2, 1, 0 or -1 frames
        constexpr uint32_t kInterceptStepOf = 0xAB4370;      // (record): the step at which the record meets the ball (role inferred)
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950;  // Pes6Match_LastTouchIsOpponent(keeper)
        constexpr uint32_t kShouldCommitToBall = 0xA0F130;   // Pes6Ai_ShouldCommitToBall(keeper)
        constexpr uint32_t kInterceptValid = 0xA14EC0;       // Pes6Ball_CachedInterceptValid(opponent, keeper)
        constexpr uint32_t kFindInterceptStep = 0xAA9F90;    // Pes6Ball_FindInterceptStep
        constexpr uint32_t kResetIntercept = 0xA15540;       // Pes6Ball_ResetPlayerIntercept(a, b)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;    // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kAngleTo = 0x9B3480;              // Pes6Player_AngleTo(player, x, z in f12 / f13)
        constexpr uint32_t kOpponentGoalAngleError = 0x9B9AE0; // Pes6Player_GetOpponentGoalAngleError(keeper, S1)
        constexpr uint32_t kOwnGoalDistanceSq = 0xA9B980;    // Pes6Player_GetOwnGoalDistanceSquared(keeper)
        constexpr uint32_t kApproachOwn = 0x9D9C50;          // (keeper, record): the keeper's approach move

        // ---- the keeper record --------------------------------------------------------------------------------------
        constexpr uint32_t kId = 0x00;
        constexpr uint32_t kEntityPtr = 0x04;           // pointer; its u16 +0x30 is a state code
        constexpr uint32_t kByte10 = 0x10;
        constexpr uint32_t kSlot = 0x11;                // squad slot
        constexpr uint32_t kTeam = 0x12;                // squad team
        constexpr uint32_t kSide = 0x13;                // side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;       // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;
        constexpr uint32_t kByte24 = 0x24;
        constexpr uint32_t kHeadingAim = 0x26;          // u16
        constexpr uint32_t kHeadingAim2 = 0x2A;         // u16
        constexpr uint32_t kStateCode30 = 0x30;         // u16
        constexpr uint32_t kHalf3A = 0x3A;              // u16
        constexpr uint32_t kByte3E = 0x3E;              // u8: a duration in ticks
        constexpr uint32_t kReactionTimer = 0x46;       // u8
        constexpr uint32_t kPointCase = 0x4A;           // u8 the case of the "Point" question
        constexpr uint32_t kPointAheadHeading = 0xA8;   // u16
        constexpr uint32_t kCommandWord = 0xB0;         // u32 (bit 0x10000: the keeper acts)
        constexpr uint32_t kReactionCounter = 0xAC;     // s32
        constexpr uint32_t kHeadingWord = 0x10C;        // u16
        constexpr uint32_t kBallDistanceSq = 0x110;     // u32: squared distance to the ball (inferred: 13465^2 = 52.6 m)
        constexpr uint32_t kBallDistance = 0x114;       // u32: distance to the ball in 1/256 m (inferred: 3072 = 12 m)
        constexpr uint32_t kHalf120 = 0x120;            // u16

        // ---- a candidate (TARGET, ALT): 24 bytes ---------------------------------------------------------------------
        constexpr uint32_t kCandX = 0, kCandZ = 8, kCandCost = 12, kCandTicks = 16, kCandGoalDistSq = 20;

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallPlanar10 = 0x10;        // float
        constexpr uint32_t kBallSpeedWord = 0x50;       // s32
        constexpr uint32_t kBallHeading = 0x58;         // u16
        constexpr uint32_t kBallMeetingStep = 0x68;     // u8
        constexpr uint32_t kBallActFlag = 0x70;         // u8
        constexpr uint32_t kBallAction = 0x84;          // u16: the last action (jump table index of 0x9DD310)
        constexpr uint32_t kBallPredictedX = 0x47C;     // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;     // float[tick]
        constexpr uint32_t kKeeperPointX = 0x1454, kKeeperPointZ = 0x145C;

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kControlledIdB = 0x591E19;
        constexpr uint32_t kFirstManBySide = 0x591E4F;  // u8[2 * side]
        constexpr uint32_t kByte591E79 = 0x591E79;
        constexpr uint32_t kSideFlags = 0x591EFD;       // u8[side]
        constexpr uint32_t kStoredWord = 0x591F38;      // s32, 0x7FFF = none
        constexpr uint32_t kLevelByte = 0x591BBC;       // u8
        constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 576 bytes each, index = id % 23 (255 = record 1)
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kTickLimit = 0x5926D8;       // float: the reaction time limit in ticks
        constexpr uint32_t kTickByteDC = 0x5926DC;      // u8 index into the ball forecast
        constexpr uint32_t kTickByteDD = 0x5926DD;      // u8
        constexpr uint32_t kTickByteE4 = 0x5926E4;      // u8
        constexpr uint32_t kReactionLimit = 0x5926EC;   // u8
        constexpr uint32_t kTickByteFC = 0x5926FC;      // u8
        constexpr uint32_t kStateByteFF = 0x5926FF;     // u8
        constexpr uint32_t kMatchFlag = 0xCBBE39;       // u8
        constexpr uint32_t kActionJumpTable = 0xCAA8B0; // u32[13] (0xCB0000 - 22352)

        // thresholds (metres = value / 256)
        constexpr uint32_t kReactMaxDistanceSq = 0x4D2CE837;  // 181306224.0 = 13465^2: 52.6 m squared
        constexpr uint32_t kForecastMaxAbsX = 0x46546400;     // 13593 = 53.1 m
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;        // -13465 = -52.60 m (the middle of his own goal line)
        constexpr uint32_t kDeepLineX = 0xC6106400;           //  -9241 = -36.10 m
        constexpr uint32_t kBoxHalfWidth = 0x45A14000;        //   5160 =  20.16 m
        constexpr uint32_t kFastBallSpeed = 12289;            // ball +0x50 (a speed word) from which it is fast
        constexpr uint32_t kNearBallPlanar = 4096;            // 16 m

        // ====================================================================================================================
        // The shared machinery: memory and FPU glue
        // ====================================================================================================================
        struct Machine
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Machine(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint8_t u8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint16_t u16(uint32_t addr) const { return g.read<uint16_t>(addr); }
            int16_t s16(uint32_t addr) const { return g.read<int16_t>(addr); }
            uint32_t u32(uint32_t addr) const { return g.read<uint32_t>(addr); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
            uint32_t sp() const { return r.u32(spr); }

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
            // lwc1 fS; cvt.w.s fS; mfc1 reg; |reg| (blezl / negu); mtc1 fM; cvt.s.w fD: a float read as a whole number,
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
            // lui v0 / lui v1 / lbu v0 / lwc1 f1 = the limit / mtc1 f0 / cvt.s.w f0: a byte of the tick table as a float
            // in f0 against the limit in f1
            void loadTickByteAndLimit(uint32_t byteAddr)
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                r.u64(v0, u8(byteAddr));
                lwc1(1, kTickLimit);
                mtc1(0, r.u32(v0));
                cvtSW(0, 0);
            }
            // mtc1 src, f1 / lui v0 / lwc1 f0 = the limit / cvt.s.w f1 / c.lt.s f0, f1: the time (ticks in src) is over the
            // limit
            bool ticksOverLimit(int src)
            {
                mtc1(1, r.u32(src));
                r.s32(v0, 0x590000);
                lwc1(0, kTickLimit);
                cvtSW(1, 1);
                return lt(0, 1);
            }
        };

        // ====================================================================================================================
        // 0x9DD310 Pes6Keeper_ReactionGate
        //
        // Answers 1 ("the ball has just been played at him: react now") or 0. s0 = the keeper's record.
        //   A. gates that answer 1 at once: the match-state byte 1 is 5; a special state pair; the ball too far (squared
        //      distance word +0x110 beyond 52.6 m); a tick byte over the limit; a forecast ball x (at the table index) more
        //      than 53.1 m out; or (not class 157, a fast ball, near on the planar axis) the ball's heading within 16 of the
        //      keeper's +0xA8 heading.
        //   B. else the ball's last action (+0x84) picks one of ten stretches by the jump table (13+ = no): each compares
        //      the time the ball needs, or the keeper's distance, with the limit.
        // ====================================================================================================================
        struct ReactionGate : Machine
        {
            enum class Step
            {
                Leave,     // the epilogue at 0x9DD924
                Stopped,   // the scheduler stopped us at a call or a backward branch: the original resumes from there
                Yes,       // v0 = 1
                No,        // v0 = 0 (0x9DD834)
                Dispatch,  // 0x9DD4D0 the jump table
                SlowBallTime,      // 0x9DD508
                ControlledKeeper,  // 0x9DD558
                LastTouchOrFar,    // 0x9DD628
                StoredPoint,       // 0x9DD650
                HeadingGate,       // 0x9DD680
                DistanceLoad,      // 0x9DD68C
                DistanceBands,     // 0x9DD690
                CloseTimes,        // 0x9DD6F8
                CommitTimes,       // 0x9DD73C
                NotControlled,     // 0x9DD770
                OtherKeeperTime,   // 0x9DD78C
                NearBallByte,      // 0x9DD7D4
                OpponentTouched,   // 0x9DD83C
                HeadingBackcheck,  // 0x9DD8A0
                StoredPointDistance, // 0x9DD8C0
            };

            using Machine::Machine;

            uint32_t me() const { return r.u32(s0); }
            uint8_t byteOf(uint32_t off) const { return u8(me() + off); }
            uint16_t halfOf(uint32_t off) const { return u16(me() + off); }
            uint32_t wordOf(uint32_t off) const { return u32(me() + off); }

            Step yes()
            {
                r.s32(v0, 1);
                return Step::Leave;
            }
            Step no()
            {
                r.u64(v0, 0);
                return Step::Leave;
            }

            // lw v1 = ball speed; v0 = v1 / 8192 (rounded toward zero): the whole 8192-steps of the ball's speed
            void speedInWholeSteps()
            {
                r.s32(v0, ball());
                r.s32(v1, u32(r.u32(v0) + kBallSpeedWord));
                r.s32(v0, uint32_t(int32_t(r.u32(v1)) >> 13));
                if (r.s(v1) < 0)
                {
                    r.s32(v0, r.u32(v1) + 8191);
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 13));
                }
            }

            // ---- A. the gates ---------------------------------------------------------------------------------------
            Step run()
            {
                Step s = gates();
                for (;;)
                {
                    switch (s)
                    {
                    case Step::Leave:
                    case Step::Stopped:
                        return s;
                    case Step::Yes: s = yes(); break;
                    case Step::No: s = no(); break;
                    case Step::Dispatch: s = dispatch(); break;
                    case Step::SlowBallTime: s = slowBallTime(); break;
                    case Step::ControlledKeeper: s = controlledKeeper(); break;
                    case Step::LastTouchOrFar: s = lastTouchOrFar(); break;
                    case Step::StoredPoint: s = storedPoint(); break;
                    case Step::HeadingGate: s = headingGate(); break;
                    case Step::DistanceLoad: s = distanceLoad(); break;
                    case Step::DistanceBands: s = distanceBands(); break;
                    case Step::CloseTimes: s = closeTimes(); break;
                    case Step::CommitTimes: s = commitTimes(); break;
                    case Step::NotControlled: s = notControlled(); break;
                    case Step::OtherKeeperTime: s = otherKeeperTime(); break;
                    case Step::NearBallByte: s = nearBallByte(); break;
                    case Step::OpponentTouched: s = opponentTouched(); break;
                    case Step::HeadingBackcheck: s = headingBackcheck(); break;
                    case Step::StoredPointDistance: s = storedPointDistance(); break;
                    }
                }
            }

            // 0x9DD310..0x9DD4D0
            Step gates()
            {
                r.u64(s0, r(a0));
                r.s32(a0, 1);
                PES6_CALL(kMatchStateByte, 0x9DD324);
                // the match-state byte 1 is 5: react
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                    return Step::Yes;
                // the byte 0x5926FF is 4 and the flag 0xCBBE39 is set: react
                r.s32(v0, 0x590000);
                r.s32(v1, 4);
                r.u64(v0, u8(kStateByteFF));
                if (r(v0) == r(v1))
                {
                    r.s32(v0, 0xCC0000);
                    r.u64(v0, u8(kMatchFlag));
                    if (r(v0) != 0)
                        return Step::Yes;
                }
                // the squared distance to the ball (an unsigned word) as a float: beyond 52.6 m: react.
                // (a word with the top bit set is halved with its low bit kept, converted and doubled)
                r.s32(v0, wordOf(kBallDistanceSq));
                if (r.s(v0) < 0)
                {
                    r.s32(v1, r.u32(v0) >> 1);
                    r.u64(v0, r(v0) & 1);
                    r.u64(v1, r(v1) | r(v0));
                    mtc1(0, r.u32(v1));
                    cvtSW(1, 0);
                    c->f[1] = FPU_ADD_S(c->f[1], c->f[1]);
                }
                else
                {
                    mtc1(0, r.u32(v0));
                    cvtSW(1, 0);
                }
                luiOri(v0, kReactMaxDistanceSq);
                mtc1(0, r.u32(v0));
                if (!le(1, 0))
                    return Step::Yes;
                r.u64(a0, r(s0));
                PES6_CALL(kByteMatchesAnyOfEight, 0x9DD3BC);
                // the keeper's id is one of the eight records of 0x592800: react
                if (r(v0) != 0)
                    return Step::Yes;
                // a tick byte (0x5926DD) over the limit: react
                loadTickByteAndLimit(kTickByteDD);
                if (lt(1, 0))
                    return Step::Yes;
                // the forecast ball x at the table index (0x5926DC), as a whole number, beyond 53.1 m: react
                r.s32(v0, 0x590000);
                r.s32(a0, ball());
                r.u64(v0, u8(kTickByteDC));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                loadAbsFloat(r.u32(v0) + kBallPredictedX, v0, 0, 0, 1);
                luiOri(v0, kForecastMaxAbsX);
                mtc1(0, r.u32(v0));
                if (!le(1, 0))
                    return Step::Yes;
                // not a ready keeper (class 157), a fast ball (speed word >= 12289) near on the planar axis (|+0x10| under
                // 4096): the ball's heading within 16 of the keeper's +0xA8 heading: react
                r.u64(v1, byteOf(kClass));
                r.s32(v0, 157);
                if (r(v1) != r(v0))
                {
                    r.s32(v0, u32(r.u32(a0) + kBallSpeedWord));
                    r.u64(at, r.s(v0) < int64_t(kFastBallSpeed));
                    if (r(at) == 0)
                    {
                        lwc1(0, r.u32(a0) + kBallPlanar10);
                        cvtWS(0, 0);
                        r.s32(v0, bitsOf(0));
                        if (r.s(v0) <= 0)
                            r.s32(v0, 0u - r.u32(v0));
                        r.u64(at, r.s(v0) < int64_t(kNearBallPlanar));
                        if (r(at) != 0)
                        {
                            r.u64(a1, halfOf(kPointAheadHeading));
                            r.u64(a0, u16(r.u32(a0) + kBallHeading));
                            PES6_CALL(kHeadingDistance, 0x9DD4B0);
                            r.u64(v0, r(v0) & 0xFFFF);
                            r.u64(at, r.s(v0) < 17);
                            if (r(at) != 0)
                                return Step::Yes;
                        }
                    }
                }
                return Step::Dispatch;
            }

            // The ten labels the jump table (0xCAA8B0) may hold, and the stretch each starts.
            static bool stretchOfLabel(uint32_t label, Step &out)
            {
                switch (label)
                {
                case 0x9DD500: out = Step::Yes; return true;
                case 0x9DD508: out = Step::SlowBallTime; return true;
                case 0x9DD558: out = Step::ControlledKeeper; return true;
                case 0x9DD650: out = Step::StoredPoint; return true;
                case 0x9DD680: out = Step::HeadingGate; return true;
                case 0x9DD770: out = Step::NotControlled; return true;
                case 0x9DD78C: out = Step::OtherKeeperTime; return true;
                case 0x9DD7D4: out = Step::NearBallByte; return true;
                case 0x9DD82C: out = Step::Yes; return true;
                case 0x9DD834: out = Step::No; return true;
                default: return false;
                }
            }

            // 0x9DD4D0: the ball's last action (+0x84) under 13 reads its stretch from the jump table, else no.
            Step dispatch()
            {
                r.s32(a0, ball());
                r.u64(v0, u16(r.u32(a0) + kBallAction));
                r.u64(at, r(v0) < 13);
                if (r(at) == 0)
                    return Step::No;
                r.s32(v1, 0xCB0000);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v1, r.u32(v1) - 22352);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, u32(r.u32(v0)));
                Step s = Step::No; // an unknown label was declined at entry (declineUnknownLabel)
                stretchOfLabel(r.u32(v0), s);
                return s;
            }

            // 0x9DD508: the ball's speed in whole 8192-steps + 18 frames + the keeper's reaction delay, as ticks: over
            // the limit = react, else not.
            Step slowBallTime()
            {
                speedInWholeSteps();
                r.s32(s1, r.u32(v0) + 18);
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD524);
                r.s32(a0, r.u32(s1) + r.u32(v0));
                PES6_CALL(kFramesToTicks, 0x9DD52C);
                return ticksOverLimit(v0) ? Step::Yes : Step::No;
            }

            // 0x9DD558: the keeper is not the controlled player B: on to the touch test. The controlled keeper reacts at
            // once when the tick byte 0x5926FC is at the limit; else he reacts unless he reaches the ball (his intercept
            // step + byte 0x5926E4) before the own side's first man (the record of the side's first man id) does.
            Step controlledKeeper()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, u8(kControlledIdB));
                if (r(v1) != r(v0))
                    return Step::LastTouchOrFar;
                loadTickByteAndLimit(kTickByteFC);
                if (le(1, 0))
                    return Step::Yes;
                r.u64(a0, byteOf(kSide));
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, u8(r.u32(v1)));
                if (r(v1) == r(v0))
                {
                    r.s32(s1, 1);
                }
                else
                {
                    r.s32(v0, 23); // the record index: id % 23 (255 = record 1)
                    const int32_t dividend = int32_t(r.u32(v1));
                    c->lo = uint64_t(int64_t(dividend / 23));
                    c->hi = uint64_t(int64_t(dividend % 23));
                    r.u64(s1, c->hi);
                }
                r.u64(a0, r(s0));
                PES6_CALL(kInterceptStepOf, 0x9DD5E4);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(s1) << 3);
                r.u64(a1, u8(kTickByteE4));
                r.s32(a0, r.u32(a0) + r.u32(s1));
                r.s32(a0, r.u32(a0) << 6);
                r.s32(v1, 0x590000);
                r.s32(s1, r.u32(a1) + r.u32(v0));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(a0, r.u32(v1) + r.u32(a0)); // the first man's record address
                PES6_CALL(kInterceptStepOf, 0x9DD60C);
                r.u64(v0, r.s(s1) < r.s(v0));
                if (r(v0) != 0)
                    return Step::LastTouchOrFar;
                return Step::Yes;
            }

            // 0x9DD628: the opponent touched the ball last, or the keeper's distance to the ball is 5120 (20 m) or less:
            // on to the heading check at 0x9DD83C; farther away: react.
            Step lastTouchOrFar()
            {
                r.u64(a0, r(s0));
                PES6_CALL(kLastTouchIsOpponent, 0x9DD628);
                if (r(v0) != 0)
                    return Step::OpponentTouched;
                r.s32(v0, wordOf(kBallDistance));
                r.u64(at, r(v0) < 5121);
                if (r(at) != 0)
                    return Step::OpponentTouched;
                return Step::Yes;
            }

            // 0x9DD650: the stored word 0x591F38 is not "none" (32767): the keeper that is not the controlled player B
            // checks the ball's heading against his own aim heading first; the controlled one reacts.
            Step storedPoint()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 32767);
                r.s32(v0, u32(kStoredWord));
                if (r(v0) == r(v1))
                    return Step::HeadingGate;
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, u8(kControlledIdB));
                if (r(v1) != r(v0))
                {
                    r.u64(a0, u16(r.u32(a0) + kBallHeading));
                    return Step::HeadingBackcheck;
                }
                return Step::Yes;
            }

            // 0x9DD680: a state code (+0x30) that is set goes to the byte-21 test; else on to the distance bands.
            Step headingGate()
            {
                r.u64(v0, halfOf(kStateCode30));
                if (r(v0) != 0)
                    return Step::StoredPointDistance;
                return Step::DistanceLoad;
            }

            // 0x9DD68C
            Step distanceLoad()
            {
                r.s32(v1, wordOf(kBallDistance));
                return Step::DistanceBands;
            }

            // 0x9DD690: v1 = the keeper's distance to the ball. Under 12 m (3072): no. Over 12 m: the ball's time (speed
            // steps + 20 frames + delay) over the limit reacts; then the close times.
            Step distanceBands()
            {
                r.u64(v0, r(v1) < 3072);
                if (r(v0) != 0)
                    return Step::No;
                r.u64(at, r(v1) < 3073);
                if (r(at) != 0)
                    return Step::CloseTimes;
                speedInWholeSteps();
                r.s32(s1, r.u32(v0) + 20);
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD6C4);
                r.s32(a0, r.u32(s1) + r.u32(v0));
                PES6_CALL(kFramesToTicks, 0x9DD6CC);
                if (ticksOverLimit(v0))
                    return Step::Yes;
                return Step::CloseTimes;
            }

            // 0x9DD6F8: delay + 40 frames over the limit and 0xA0F130 (should commit to the ball) says no: react.
            Step closeTimes()
            {
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD6F8);
                r.s32(a0, r.u32(v0) + 40);
                PES6_CALL(kFramesToTicks, 0x9DD700);
                if (ticksOverLimit(v0))
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(kShouldCommitToBall, 0x9DD724);
                    if (r(v0) == 0)
                        return Step::Yes;
                }
                return Step::CommitTimes;
            }

            // 0x9DD73C: delay + 28 frames over the limit: react, else not.
            Step commitTimes()
            {
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD73C);
                r.s32(a0, r.u32(v0) + 28);
                PES6_CALL(kFramesToTicks, 0x9DD744);
                return ticksOverLimit(v0) ? Step::Yes : Step::No;
            }

            // 0x9DD770: the controlled player B reacts, anybody else does not.
            Step notControlled()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, u8(kControlledIdB));
                return r(v1) != r(v0) ? Step::No : Step::Yes;
            }

            // 0x9DD78C: anybody but the controlled player B: delay + 20 frames over the limit reacts.
            Step otherKeeperTime()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, u8(kControlledIdB));
                if (r(v1) == r(v0))
                    return Step::No;
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD7A0);
                r.s32(a0, r.u32(v0) + 20);
                PES6_CALL(kFramesToTicks, 0x9DD7A8);
                return ticksOverLimit(v0) ? Step::Yes : Step::No;
            }

            // 0x9DD7D4: the keeper 2 m (512) or more from the ball and the tick byte 0x5926FC over the limit: react.
            Step nearBallByte()
            {
                r.s32(v0, wordOf(kBallDistance));
                r.u64(v0, r(v0) < 512);
                if (r(v0) != 0)
                    return Step::No;
                loadTickByteAndLimit(kTickByteFC);
                return lt(1, 0) ? Step::Yes : Step::No;
            }

            // 0x9DD83C: the time between the ball's heading against the keeper's reversed aim and his own reaction time:
            // the ball heading gap (to the aim turned half a turn) in 16ths as frames, minus the delay + 16 frames, over
            // the limit: react (a backward jump to the `yes` at 0x9DD648).
            Step opponentTouched()
            {
                r.s32(v1, ball());
                r.u64(v0, halfOf(kHeadingAim2));
                r.u64(a0, u16(r.u32(v1) + kBallHeading));
                r.s32(v0, r.u32(v0) + 32767);
                r.s32(v0, r.u32(v0) + 1);
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(kHeadingDistance, 0x9DD850);
                r.u64(v0, r(v0) & 0xFFFF);
                r.s32(a0, r.u32(v0) >> 4);
                PES6_CALL(kFramesToTicks, 0x9DD85C);
                r.u64(a0, r(s0));
                r.u64(s0, r(v0)); // s0 now holds the ticks; the keeper is not read again
                PES6_CALL(kReactionDelay, 0x9DD868);
                r.s32(a0, r.u32(v0) + 16);
                PES6_CALL(kFramesToTicks, 0x9DD870);
                r.s32(v1, r.u32(v0) - r.u32(s0));
                if (!ticksOverLimit(v1))
                {
                    PES6_BACK(0x9DD890, 0x9DD834);
                    return Step::No;
                }
                PES6_BACK(0x9DD898, 0x9DD648);
                return Step::Yes;
            }

            // 0x9DD8A0: a0 = the ball's heading; its gap to the keeper's aim +0x2A under 32: react, else on (backward).
            Step headingBackcheck()
            {
                r.u64(a1, halfOf(kHeadingAim2));
                PES6_CALL(kHeadingDistance, 0x9DD8A0);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 32);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DD8B0, 0x9DD680);
                    return Step::HeadingGate;
                }
                PES6_BACK(0x9DD8B8, 0x9DD678);
                return Step::Yes;
            }

            // 0x9DD8C0: byte 0x591E79 other than 21: back to the distance load; else the speed-steps + 18 frames time over
            // the limit goes on to the distance bands, otherwise no.
            Step storedPointDistance()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 21);
                r.u64(v0, u8(kByte591E79));
                if (r(v0) != r(v1))
                {
                    PES6_BACK(0x9DD8CC, 0x9DD68C);
                    return Step::DistanceLoad;
                }
                speedInWholeSteps();
                r.s32(s1, r.u32(v0) + 18);
                r.u64(a0, r(s0));
                PES6_CALL(kReactionDelay, 0x9DD8F0);
                r.s32(a0, r.u32(s1) + r.u32(v0));
                PES6_CALL(kFramesToTicks, 0x9DD8F8);
                if (!ticksOverLimit(v0))
                {
                    PES6_BACK(0x9DD914, 0x9DD834);
                    return Step::No;
                }
                r.s32(v1, wordOf(kBallDistance));
                PES6_BACK(0x9DD91C, 0x9DD690);
                return Step::DistanceBands;
            }
        };

        // The jump-table entry for the current ball action must be a label the original knows (declined before anything
        // is changed otherwise).
        bool declineUnknownLabel(Guest &g)
        {
            const uint32_t ballPtr = g.read<uint32_t>(g.reg(gp) + uint32_t(kBallObjectPtr));
            if (!Guest::isPlainRam(ballPtr + kBallAction, 2))
                return true;
            const uint32_t action = g.read<uint16_t>(ballPtr + kBallAction);
            if (action >= 13)
                return false;
            ReactionGate::Step ignored;
            return !ReactionGate::stretchOfLabel(g.read<uint32_t>(kActionJumpTable + 4 * action), ignored);
        }

        Result reactionGate(Guest &g)
        {
            if (declineUnknownLabel(g))
                return Result::Declined;
            Frame frame{g, 48, 32, 2};
            if (!frame.enter())
                return Result::Declined;
            ReactionGate gate(g);
            if (gate.run() == ReactionGate::Step::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DD930);
        }

        // ====================================================================================================================
        // 0x9DB360 Pes6Keeper_CommitCheck(keeper s4, S1 s3, S0 s2, TARGET s1, ALT s0)
        //
        //   1. refresh the opponent S0's cached intercept (0xA14EC0 valid? else 0xAA9F90, and class 7 resets it).
        //   2. ALT = the ball's keeper point (x, y, z), +0x10 = the ball's meeting step, +0xC = S0's squared distance to it,
        //      +0x14 = its squared distance to the middle of the own goal line. "deep" = ALT in the keeper's own end
        //      (direction * x under -36.1 m, |z| under 20.16 m).
        //   3. a flagged side (0x591EFD[side]) with ALT deep and S1 nearer (+0x114) than S0 and S1's heading within 48:
        //      answer 0.
        //   4. judge: bias = 0 when he is a ready keeper (class 157), else 262144. S0 of class 24 or 16: 0. S0's aim must
        //      be within 32 of the bearing to TARGET, and ALT's cost + bias under TARGET's: else 0.
        //   5. committed: the command word and the point case cleared; the angle error of 0x9B9AE0 decides: a class-157
        //      keeper close to his goal (0xA9B980 under 0x900000, angle under 5) with his reaction timer at zero acts (case
        //      8 or 6 of +0x3A and the duration +0x3E, or ball act flag 3 and case 16); classes 132 / 131, or 17 with the
        //      byte +0x10 zero, publish TARGET as the ball's keeper point; every case answers 1.
        // ====================================================================================================================
        struct CommitCheck : Machine
        {
            enum class Step
            {
                Leave,
                Stopped,
                Yes,        // v0 = 1 (0x9DB678)
                No,         // v0 = 0 (0x9DB700)
                SideFlagged, // 0x9DB684
                Judge,      // 0x9DB51C
                Publish,    // 0x9DB5EC
                ReadyKeeper, // 0x9DB608
                TimerZero,  // 0x9DB63C
                Closer,     // 0x9DB6F4
                Duration,   // 0x9DB668
                Approach,   // 0x9DB6C4
                BallActs,   // 0x9DB6D8
            };

            using Machine::Machine;

            Step yes()
            {
                r.s32(v0, 1);
                return Step::Leave;
            }
            Step no()
            {
                r.u64(v0, 0);
                return Step::Leave;
            }

            Step run()
            {
                Step s = front();
                for (;;)
                {
                    switch (s)
                    {
                    case Step::Leave:
                    case Step::Stopped:
                        return s;
                    case Step::Yes: s = yes(); break;
                    case Step::No: s = no(); break;
                    case Step::SideFlagged: s = sideFlagged(); break;
                    case Step::Judge: s = judge(); break;
                    case Step::Publish: s = publish(); break;
                    case Step::ReadyKeeper: s = readyKeeper(); break;
                    case Step::TimerZero: s = timerZero(); break;
                    case Step::Closer: s = closer(); break;
                    case Step::Duration: s = duration(); break;
                    case Step::Approach: s = approach(); break;
                    case Step::BallActs: s = ballActs(); break;
                    }
                }
            }

            // 0x9DB360..0x9DB514
            Step front()
            {
                r.u64(s4, r(a0));
                r.u64(s3, r(a1));
                r.u64(s2, r(a2));
                r.u64(s1, r(a3));
                r.u64(s0, r(t0));
                // 1. the opponent's cached intercept
                r.u64(a0, r(s2));
                r.u64(a1, r(s4));
                PES6_CALL(kInterceptValid, 0x9DB398);
                if (r(v0) == 0)
                {
                    r.s32(a2, u32(r.u32(s2) + 0x58));
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s4));
                    r.u64(a3, 0);
                    r.s32(t0, 96);
                    r.s32(t1, uint32_t(-384));
                    PES6_CALL(kFindInterceptStep, 0x9DB3BC);
                    r.u64(v1, u8(r.u32(s2) + kClass));
                    r.s32(v0, 7);
                    if (r(v1) == r(v0))
                    {
                        r.u64(a0, r(s2));
                        r.u64(a1, r(s4));
                        PES6_CALL(kResetIntercept, 0x9DB3D8);
                    }
                }
                // 2. ALT = the ball's keeper point, the meeting step, S0's squared distance to it
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + 0x1454);
                swc1(r.u32(s0) + kCandX, 0);
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + 0x1458);
                swc1(r.u32(s0) + 4, 0);
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                swc1(r.u32(s0) + kCandZ, 0);
                r.s32(v0, ball());
                r.u64(v0, u8(r.u32(v0) + kBallMeetingStep));
                g.write<uint32_t>(r.u32(s0) + kCandTicks, r.u32(v0));
                lwc1(1, r.u32(s0) + kCandX);
                lwc1(0, r.u32(s0) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s2));
                PES6_CALL(kDistanceSqToPoint, 0x9DB428);
                g.write<uint32_t>(r.u32(s0) + kCandCost, r.u32(v0));
                // ALT's squared distance to the middle of his own goal line: (direction * -52.6 m - x)^2 + z^2
                mtc1(0, 0);
                r.s32(v1, uint32_t(int32_t(s16(r.u32(s4) + kGoalDirection))));
                luiOri(v0, kOwnGoalLineX);
                lwc1(1, r.u32(s0) + kCandZ);
                mtc1(3, r.u32(v0));
                lwc1(2, r.u32(s0) + kCandX);
                mtc1(4, r.u32(v1));
                cvtSW(4, 4);
                c->f[3] = FPU_MUL_S(c->f[3], c->f[4]);
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
                cvtWS(1, 2);
                cvtWS(0, 0);
                r.s32(v0, bitsOf(1));
                r.s32(v1, bitsOf(0));
                r.mult(v0, v0, v0);
                luiOri(v0, kDeepLineX);
                mtc1(0, r.u32(v0));
                r.maddu(v0, v1, v1);
                g.write<uint32_t>(r.u32(s0) + kCandGoalDistSq, r.u32(v0));
                // "deep": direction * ALT.x under -36.1 m and |ALT.z| under 20.16 m, in a0
                r.s32(v0, uint32_t(int32_t(s16(r.u32(s4) + kGoalDirection))));
                lwc1(1, r.u32(s0) + kCandX);
                mtc1(2, r.u32(v0));
                cvtSW(2, 2);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (!lt(1, 0))
                {
                    r.u64(a0, 0);
                }
                else
                {
                    loadAbsFloat(r.u32(s0) + kCandZ, v0, 0, 0, 1);
                    luiOri(v0, kBoxHalfWidth);
                    mtc1(0, r.u32(v0));
                    if (!lt(1, 0))
                        r.u64(a0, 0);
                    else
                        r.s32(a0, 1);
                }
                // 3. the side flag
                r.u64(v1, u8(r.u32(s4) + kSide));
                r.s32(v0, 0x590000);
                r.s32(v0, r.u32(v0) + 7933);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, u8(r.u32(v0)));
                if (r(v0) != 0)
                    return Step::SideFlagged;
                return Step::Judge;
            }

            // 0x9DB684: a flagged side. ALT not deep, S1 not nearer than S0 (+0x114) or S1's heading gap 49 or more: judge
            // as usual (backward jumps to 0x9DB51C); else 0.
            Step sideFlagged()
            {
                if (r(a0) == 0)
                {
                    PES6_BACK(0x9DB684, 0x9DB51C);
                    return Step::Judge;
                }
                r.s32(v1, u32(r.u32(s3) + kBallDistance));
                r.s32(v0, u32(r.u32(s2) + kBallDistance));
                r.u64(at, r(v1) < r(v0));
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DB698, 0x9DB51C);
                    return Step::Judge;
                }
                r.u64(a1, u16(r.u32(s3) + kHalf120));
                r.u64(a0, u16(r.u32(s3) + kHeadingWord));
                PES6_CALL(kHeadingDistance, 0x9DB6A4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 49);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DB6B4, 0x9DB51C);
                    return Step::Judge;
                }
                return Step::No;
            }

            // 0x9DB51C: bias in s5 (0 for a ready keeper, 262144 otherwise); S0 of class 24 / 16: no; S0's aim within 32
            // of the bearing to TARGET and ALT's cost + bias under TARGET's cost, else no.
            Step judge()
            {
                r.u64(v1, u8(r.u32(s4) + kClass));
                r.s32(v0, 157);
                if (r(v1) != r(v0))
                    r.s32(s5, 0x40000);
                else
                    r.u64(s5, 0);
                r.u64(v1, u8(r.u32(s2) + kClass));
                r.s32(v0, 24);
                if (r(v1) == r(v0))
                    return Step::No;
                r.s32(v0, 16);
                if (r(v1) == r(v0))
                    return Step::No;
                lwc1(12, r.u32(s1) + kCandX);
                lwc1(13, r.u32(s1) + kCandZ);
                r.u64(a0, r(s2));
                PES6_CALL(kAngleTo, 0x9DB554);
                r.u64(a0, u16(r.u32(s2) + kHeadingAim));
                r.u64(a1, r(v0));
                PES6_CALL(kHeadingDistance, 0x9DB560);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at) == 0)
                    return Step::No;
                r.s32(v0, u32(r.u32(s0) + kCandCost));
                r.s32(v1, u32(r.u32(s1) + kCandCost));
                r.s32(v0, r.u32(v0) + r.u32(s5));
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at) == 0)
                    return Step::No;
                // committed
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kOpponentGoalAngleError, 0x9DB594);
                g.write<uint32_t>(r.u32(s4) + kCommandWord, 0);
                r.u64(s0, r(v0) & 0xFFFF);
                g.write<uint8_t>(r.u32(s4) + kPointCase, 0);
                r.s32(v0, 157);
                r.u64(v1, u8(r.u32(s4) + kClass));
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s4));
                    return Step::ReadyKeeper;
                }
                r.s32(v0, 132);
                if (r(v1) == r(v0))
                    return Step::Publish;
                r.s32(v0, 131);
                if (r(v1) == r(v0))
                    return Step::Publish;
                r.s32(v0, 17);
                if (r(v1) == r(v0))
                {
                    r.u64(v0, u8(r.u32(s4) + kByte10));
                    if (r(v0) != 0)
                        return Step::Yes;
                    return Step::Publish;
                }
                return Step::Yes;
            }

            // 0x9DB5EC: TARGET (x, z) becomes the ball's keeper point.
            Step publish()
            {
                lwc1(0, r.u32(s1) + kCandX);
                r.s32(v0, ball());
                swc1(r.u32(v0) + kKeeperPointX, 0);
                lwc1(0, r.u32(s1) + kCandZ);
                r.s32(v0, ball());
                swc1(r.u32(v0) + kKeeperPointZ, 0);
                return Step::Yes;
            }

            // 0x9DB608: a ready keeper. Close to his own goal (0xA9B980 under 0x900000 and the angle error under 5), else
            // the approach move; then with his reaction timer set the ball's act flag is 3 and the case 16 with the act bit.
            Step readyKeeper()
            {
                PES6_CALL(kOwnGoalDistanceSq, 0x9DB608);
                r.s32(at, 0x900000);
                r.u64(at, r.s(v0) < r.s(at));
                if (r(at) == 0)
                    return Step::Approach;
                r.u64(v0, r(s0) & 0xFFFF);
                r.u64(at, r.s(v0) < 5);
                if (r(at) == 0)
                    return Step::Approach;
                r.u64(v0, u8(r.u32(s4) + kReactionTimer));
                if (r(v0) != 0)
                {
                    r.s32(a0, ball());
                    return Step::BallActs;
                }
                return Step::TimerZero;
            }

            // 0x9DB63C: TARGET's cost under 0x90000 (or +0x3A already 6): +0x3A = 6; else +0x3A = 8.
            Step timerZero()
            {
                r.s32(v1, u32(r.u32(s1) + kCandCost));
                r.s32(v0, 0x90000);
                r.u64(v0, r.s(v1) < r.s(v0));
                if (r(v0) != 0)
                    return Step::Closer;
                r.u64(v1, u16(r.u32(s4) + kHalf3A));
                r.s32(v0, 6);
                if (r(v1) == r(v0))
                    return Step::Closer;
                r.s32(v0, 8);
                g.write<uint16_t>(r.u32(s4) + kHalf3A, uint16_t(r.u32(v0)));
                return Step::Duration;
            }

            // 0x9DB6F4: +0x3A = 6 (a backward jump to 0x9DB668).
            Step closer()
            {
                r.s32(v0, 6);
                g.write<uint16_t>(r.u32(s4) + kHalf3A, uint16_t(r.u32(v0)));
                PES6_BACK(0x9DB6FC, 0x9DB668);
                return Step::Duration;
            }

            // 0x9DB668: +0x3E = the ticks of the byte 0x5926E4 (frames).
            Step duration()
            {
                r.s32(v0, 0x590000);
                r.u64(a0, u8(kTickByteE4));
                PES6_CALL(kFramesToTicks, 0x9DB66C);
                g.write<uint8_t>(r.u32(s4) + kByte3E, uint8_t(r.u32(v0)));
                return Step::Yes;
            }

            // 0x9DB6C4: not close to his own goal: the keeper's own approach move (0x9D9C50), then answer 1.
            Step approach()
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kApproachOwn, 0x9DB6C8);
                PES6_BACK(0x9DB6D0, 0x9DB678);
                return Step::Yes;
            }

            // 0x9DB6D8: the ball's act flag = 3, the command word = the act bit, case 16 (a backward jump to 0x9DB63C).
            Step ballActs()
            {
                r.s32(a1, 3);
                r.s32(v1, 0x10000);
                r.s32(v0, 16);
                g.write<uint8_t>(r.u32(a0) + kBallActFlag, uint8_t(r.u32(a1)));
                g.write<uint32_t>(r.u32(s4) + kCommandWord, r.u32(v1));
                g.write<uint8_t>(r.u32(s4) + kPointCase, uint8_t(r.u32(v0)));
                PES6_BACK(0x9DB6EC, 0x9DB63C);
                return Step::TimerZero;
            }
        };

        Result commitCheck(Guest &g)
        {
            Frame frame{g, 112, 96, 6};
            if (!frame.enter())
                return Result::Declined;
            CommitCheck check(g);
            if (check.run() == CommitCheck::Step::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DB720);
        }

        // ====================================================================================================================
        // 0x9D9800 Pes6Keeper_GoOnCheck(keeper s4, S0 s3, TARGET s2, CURRENT s5, deep s6)
        //
        // 0 = the keeper does not go on (the chooser hands over to 0x9DD940), 1 = he goes on. s7 = his rating (0x288670 of
        // the squad byte +0x81), s0 = CURRENT's ticks (+ byte 0x5926FC when the point case is 11), s1 = TARGET's ticks
        // (+ the reaction limit byte 0x5926EC otherwise). Tests, in order:
        //   * +0x24 = 1 with the level byte 0x591BBC under 2 and the keeper not the controlled player B: 0.
        //   * a reaction counter (+0xAC) set in class 157: 1. A reaction timer (+0x46) set: 0.
        //   * TARGET's ticks under the limit, or a slow ball (+0x50 under 8192): the comparison at 0x9D99F0.
        //   * CURRENT in front of his goal line and CURRENT ticks + byte E4 under TARGET's: 0.
        //   * deep (s6) not set: the ball's heading against his own heading decides (0x9D9A94); deep: the comparison of the
        //     ticks (0x9D999C) and at last the state code of his entity (+0x30 of the pointer at +4) equal to 0x276.
        //   * 0x9D99F0 (reached from the second and third tests): rating / 5 + CURRENT's ticks + byte E4 against TARGET's
        //     ticks; a heading error under 48 or TARGET's goal distance squared under 0x640000 also goes on.
        // ====================================================================================================================
        struct GoOnCheck : Machine
        {
            enum class Step
            {
                Leave,
                Stopped,
                Yes,              // v0 = 1
                No,               // v0 = 0
                SideGate,         // 0x9D99C0
                ReadyCounter,     // 0x9D98D0
                TimerAndLine,     // 0x9D98F4
                LineGate,         // 0x9D9974
                MeetingGate,      // 0x9D999C
                ComparePoints,    // 0x9D99F0
                DeepDecision,     // 0x9D9A60
                DeepTime,         // 0x9D9A78
                HeadingAhead,     // 0x9D9A94
                TargetNear,       // 0x9D9AAC
                ForecastDistance, // 0x9D9ACC
            };

            using Machine::Machine;

            Step yes()
            {
                r.s32(v0, 1);
                return Step::Leave;
            }
            Step no()
            {
                r.u64(v0, 0);
                return Step::Leave;
            }

            Step run()
            {
                Step s = front();
                for (;;)
                {
                    switch (s)
                    {
                    case Step::Leave:
                    case Step::Stopped:
                        return s;
                    case Step::Yes: s = yes(); break;
                    case Step::No: s = no(); break;
                    case Step::SideGate: s = sideGate(); break;
                    case Step::ReadyCounter: s = readyCounter(); break;
                    case Step::TimerAndLine: s = timerAndLine(); break;
                    case Step::LineGate: s = lineGate(); break;
                    case Step::MeetingGate: s = meetingGate(); break;
                    case Step::ComparePoints: s = comparePoints(); break;
                    case Step::DeepDecision: s = deepDecision(); break;
                    case Step::DeepTime: s = deepTime(); break;
                    case Step::HeadingAhead: s = headingAhead(); break;
                    case Step::TargetNear: s = targetNear(); break;
                    case Step::ForecastDistance: s = forecastDistance(); break;
                    }
                }
            }

            // 0x9D9800..0x9D98CC
            Step front()
            {
                r.u64(s6, r(t0));
                r.u64(s5, r(a3));
                r.u64(s4, r(a0));
                r.u64(s3, r(a1));
                r.u64(s2, r(a2));
                // the rating of the keeper's squad record
                const uint32_t team = u8(r.u32(s4) + kTeam), slot = u8(r.u32(s4) + kSlot);
                r.s32(a2, kSquadTable);
                r.u64(a3, team);
                r.s32(a1, 40);
                r.s32(v1, kSquadTable + 26880 * team); // footprint: the record's base address
                r.u64(v0, u8(r.u32(v1) + 840 * slot + 0x81));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(kRescaleRating, 0x9D9884);
                r.u64(v1, u8(r.u32(s4) + kPointCase));
                r.u64(s7, r(v0));
                r.s32(v0, 11);
                r.s32(s0, u32(r.u32(s5) + kCandTicks)); // CURRENT's ticks
                r.s32(s1, u32(r.u32(s2) + kCandTicks)); // TARGET's ticks
                if (r(v1) != r(v0))
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, u8(kReactionLimit));
                    r.s32(s1, r.u32(s1) + r.u32(v0));
                }
                else
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, u8(kTickByteFC));
                    r.s32(s0, r.u32(s0) + r.u32(v0));
                }
                r.u64(v1, u8(r.u32(s4) + kByte24));
                r.s32(v0, 1);
                lwc1(2, r.u32(s5) + kCandX); // CURRENT.x
                if (r(v1) == r(v0))
                    return Step::SideGate;
                return Step::ReadyCounter;
            }

            // 0x9D99C0: +0x24 = 1: with the level byte under 2 and the keeper not the controlled player B: 0.
            Step sideGate()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kLevelByte));
                r.u64(at, r.s(v0) < 2);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9D99CC, 0x9D98D0);
                    return Step::ReadyCounter;
                }
                r.s32(v0, 0x590000);
                r.u64(v1, u8(r.u32(s4) + kId));
                r.u64(v0, u8(kControlledIdB));
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x9D99E0, 0x9D98D0);
                    return Step::ReadyCounter;
                }
                return Step::No;
            }

            // 0x9D98D0: a reaction counter (+0xAC) set in class 157: he goes on.
            Step readyCounter()
            {
                r.s32(v0, u32(r.u32(s4) + kReactionCounter));
                if (r(v0) == 0)
                    return Step::TimerAndLine;
                r.u64(v1, u8(r.u32(s4) + kClass));
                r.s32(v0, 157);
                if (r(v1) != r(v0))
                    return Step::TimerAndLine;
                return Step::Yes;
            }

            // 0x9D98F4: a reaction timer set: 0. TARGET's ticks under the limit byte, or a ball slower than 8192: compare
            // the points (0x9D99F0). CURRENT in front of his own goal line (direction * x above -52.6 m) and CURRENT's
            // ticks + byte E4 under TARGET's: 0.
            Step timerAndLine()
            {
                r.u64(v0, u8(r.u32(s4) + kReactionTimer));
                if (r(v0) != 0)
                    return Step::No;
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kReactionLimit));
                r.u64(v0, r.s(s1) < r.s(v0));
                if (r(v0) != 0)
                    return Step::ComparePoints;
                r.s32(a0, ball());
                r.s32(v0, u32(r.u32(a0) + kBallSpeedWord));
                r.u64(v0, r.s(v0) < 8192);
                if (r(v0) != 0)
                    return Step::ComparePoints;
                r.s32(v1, uint32_t(int32_t(s16(r.u32(s4) + kGoalDirection))));
                luiOri(v0, kOwnGoalLineX);
                mtc1(0, r.u32(v0));
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                if (!le(1, 0))
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, u8(kTickByteE4));
                    r.s32(v0, r.u32(s0) + r.u32(v0));
                    r.u64(at, r.s(v0) < r.s(s1));
                    if (r(at) != 0)
                        return Step::No;
                }
                return Step::LineGate;
            }

            // 0x9D9974: s6 (deep) clear: the heading comparison (a1 = the ball's heading). Deep: TARGET's ticks + byte E4
            // under CURRENT's: 1, else the meeting gate.
            Step lineGate()
            {
                if (r(s6) == 0)
                {
                    r.u64(a1, u16(r.u32(a0) + kBallHeading));
                    return Step::HeadingAhead;
                }
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kTickByteE4));
                r.s32(v0, r.u32(s1) + r.u32(v0));
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at) == 0)
                    return Step::MeetingGate;
                return Step::Yes;
            }

            // 0x9D999C: CURRENT's ticks under TARGET's: 0; else the state code of the keeper's entity (+0x30 of the
            // pointer at +4) equal to 630 (0x276).
            Step meetingGate()
            {
                r.u64(at, r.s(s0) < r.s(s1));
                if (r(at) == 0)
                {
                    r.s32(v0, u32(r.u32(s4) + kEntityPtr));
                    r.u64(v0, u16(r.u32(v0) + 0x30));
                    r.u64(v0, r(v0) ^ 0x276);
                    r.u64(v0, r(v0) < 1);
                    return Step::Leave;
                }
                return Step::No;
            }

            // 0x9D99F0: rating / 5 + CURRENT's ticks + byte E4 against TARGET's ticks: TARGET's later: 1; else the heading
            // error of 0x9B9AE0 under 48 or TARGET's goal distance squared under 0x640000: with deep set go on to the
            // ticks of 48 frames, without 0.
            Step comparePoints()
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(kOpponentGoalAngleError, 0x9D99F4);
                r.u64(a1, r(v0) & 0xFFFF);
                luiOri(v0, 0x66666667);
                r.multHiLo(v0, s7);
                r.s32(a0, r.u32(s7) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kTickByteE4));
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(s0) + r.u32(v0));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.u64(at, r.s(s1) < r.s(v0));
                if (r(at) != 0)
                    return Step::Yes;
                r.u64(v0, r(a1) & 0xFFFF);
                r.u64(v0, r.s(v0) < 48);
                if (r(v0) == 0)
                {
                    r.s32(v1, u32(r.u32(s2) + kCandGoalDistSq));
                    r.s32(v0, 0x640000);
                    r.u64(v0, r.s(v1) < r.s(v0));
                    if (r(v0) != 0)
                        return Step::Yes;
                }
                return Step::DeepDecision;
            }

            // 0x9D9A60: deep set: on to the ticks of 48 frames; clear: 0.
            Step deepDecision()
            {
                if (r(s6) != 0)
                {
                    r.s32(a0, 48);
                    return Step::DeepTime;
                }
                return Step::No;
            }

            // 0x9D9A78: TARGET's ticks under the ticks of 48 frames: 1, else 0 (a backward jump to the no at 0x9D9A68).
            Step deepTime()
            {
                PES6_CALL(kFramesToTicks, 0x9D9A78);
                r.u64(at, r.s(s1) < r.s(v0));
                if (r(at) == 0)
                {
                    PES6_BACK(0x9D9A84, 0x9D9A68);
                    return Step::No;
                }
                return Step::Yes;
            }

            // 0x9D9A94: a1 = the ball's heading; the gap to the keeper's own heading under 97: the forecast distance (below);
            // else TARGET's ticks + byte E4 under CURRENT's: 1, otherwise the meeting gate (backward).
            Step headingAhead()
            {
                r.u64(a0, u16(r.u32(s4) + kHeadingWord));
                PES6_CALL(kHeadingDistance, 0x9D9A94);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 97);
                if (r(at) != 0)
                    return Step::ForecastDistance;
                return Step::TargetNear;
            }

            // 0x9D9AAC
            Step targetNear()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, u8(kTickByteE4));
                r.s32(v0, r.u32(s1) + r.u32(v0));
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at) == 0)
                {
                    PES6_BACK(0x9D9ABC, 0x9D999C);
                    return Step::MeetingGate;
                }
                return Step::Yes;
            }

            // 0x9D9ACC: S0's squared distance to the forecast ball point (x / z at the table index byte E4) under 0x64000
            // (unsigned): 0; else the target-near test (backward).
            Step forecastDistance()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, u8(kTickByteE4));
                r.s32(v0, ball());
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s3));
                PES6_CALL(kDistanceSqToPoint, 0x9D9AF8);
                r.s32(at, 0x60000);
                r.u64(at, r(at) | 0x4000);
                r.u64(at, r(v0) < r(at));
                if (r(at) == 0)
                {
                    PES6_BACK(0x9D9B0C, 0x9D9AAC);
                    return Step::TargetNear;
                }
                return Step::No;
            }
        };

        Result goOnCheck(Guest &g)
        {
            Frame frame{g, 144, 128, 8};
            if (!frame.enter())
                return Result::Declined;
            GoOnCheck check(g);
            if (check.run() == GoOnCheck::Step::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9D9B3C);
        }
    }

    void addKeeper7Rewrites()
    {
        struct Entry
        {
            const char *name;
            uint32_t addr;
            RewriteFn run;
        };
        const Entry entries[] = {
            {"Pes6Keeper_ReactionGate", 0x9DD310, reactionGate},
            {"Pes6Keeper_CommitCheck", 0x9DB360, commitCheck},
            {"Pes6Keeper_GoOnCheck", 0x9D9800, goOnCheck},
        };
        for (const Entry &e : entries)
        {
            Rewrite r{.name = e.name, .group = "k7x", .addr = e.addr, .run = e.run,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        }
    }
}
