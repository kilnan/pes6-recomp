// The goalkeeper's two "where do I go" planners of 0x9DDCF0 (Pes6Ai_KeeperReactBallFree, game_keeper4.cpp), game.ovl:
//   0x9DCC40 Pes6Keeper_PlanTargetThreatened  the threatened branch (a shot or a dangerous ball is coming)
//   0x9DB730 Pes6Keeper_PlanTargetCalm        the calm branch
// Both take (keeper record, TARGET) and fill the 24-byte candidate point TARGET (x / y / z floats at +0 / +4 / +8,
// +0xC the cost, +0x10 the meeting step, +0x14 the squared distance to the middle of his own goal line) with the point
// where the ball will meet the keeper, found by the game's intercept search. They also write two things into the keeper
// record and one global that the search reads:
//   0x591E70 (float)  the reach height of the keeper: a negative number, -(factor * skill) / 183 where skill is
//                     148 + (squad record +0x8C >> 2); the factor says how far the search may look below his head;
//   +0xA0             the speed he must run at to be there in time (a distance over the remaining meeting steps,
//                     lifted to his own speed +0x58 when it is more than 4 m/s of effort);
//   ball +0x78        the remaining meeting-step budget (cut by the table byte 0x5926E0, never below 1).
//
// How the threatened one decides (A, 0x9DCC40; "direction" is the keeper's +0x14, +1 / -1, the way he attacks along x,
// the "deep line" is direction * x at -36.1 m):
//   1. the keeper is not deep in his half: the reach factor is 584 for a slow ball and 544 for a ball faster than
//      6400 - 12 * (his byte +0x5C); search mode 2, step 256.
//   2. the keeper is deep: when the ball is in action 4 with his +0x30 set and his +0x114 under 6144 it is case 1
//      again (a backward jump); else, if his +0x1C is under 6272 - 12 * (+0x5C), the ball (+0x50) is faster than
//      10240 and not 4 m or closer (0xAA33C0, 4 m squared = 0x100001), and the ball forecast 18 + 30 frames ahead (as ticks) or
//      the keeper himself is inside 46.6 m of the centre, the reach factor is 358, else 584; search mode 3, step 128.
//   3. speed 0.9 * +0x58; a ball running along his heading (gap under 33 of 256) faster than that and nearer to the
//      middle of his goal line than he is (minus 160^2) fixes the reach height at -1.5 m.
//   4. unless the cached intercept is still valid (0xA14EC0), the search is redone (0xAA9F90), the intercept record
//      reset (0xA15540), the ball's step budget cut and the wanted speed recomputed.
//   5. TARGET = the ball's keeper point.
// The calm one (B, 0x9DB730) is the same with other gates: the close-range test (his +0x1C under 6272, ball +0x50
// under 16384), a second reach factor decided by the ball's +0x30 (584, or 584 and 48 less when it is at or below 0),
// speed 0.95 * +0x58 (4352 = 17 m/s for the classes 131 / 132 / 137), the search step 256 (64 when his +0x4C is 0, 32
// for those classes) and the search redone when his +0x114 is under 384 or the cache is invalid or he is slow (+0xA0
// under 4096 and +0x114 under 1024).
//
// Conventions as game_keeper4.cpp: u16 headings, distances in 1/256 m (value / 256 m), hex offsets. Resumable: every call
// goes through the table at its own original call site (PES6_CALL), every backward branch of the original, taken, is a
// PES6_BACK (32 cycles, possible stop) with the original resume label. All registers including the 128-bit halves,
// HI/LO, the FPU registers and FCR31 are left as the original leaves them (the lines marked "footprint" only serve that).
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

        // The frame: ra at raOffset, s0.. (128 bit each) below it.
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

        enum class Flow
        {
            Next,    // go on with the next step
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees ----------------------------------------------------------------------------------------------
        constexpr uint32_t kFramesToTicks = 0x2AE670;        // frames -> ticks (not random)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;      // Pes6Heading_DistanceCoarse(a, b), 1/256 turn
        constexpr uint32_t kSquaredDistanceXZ = 0x9B3350;    // Pes6Player_SquaredDistanceXZ(ball object, x, z)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;    // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kOwnGoalDistanceSq = 0xA9B980;    // Pes6Player_GetOwnGoalDistanceSquared(player): his +0x11C
        constexpr uint32_t kBallDistanceAtTick = 0xAA33C0;   // (keeper, ticks): squared distance of his extrapolated
                                                             // position (+0xE0 / +0xE8 plus the +0xF0 / +0xF8 velocity) to the ball forecast
        constexpr uint32_t kCachedInterceptValid = 0xA14EC0; // Pes6Ball_CachedInterceptValid(player, player)
        constexpr uint32_t kFindInterceptStep = 0xAA9F90;    // Pes6Ball_FindInterceptStep(player, player, speed, mode, step, reach height)
        constexpr uint32_t kResetIntercept = 0xA15540;       // Pes6Ball_ResetPlayerIntercept(player, player)
        constexpr uint32_t kMax64Signed = 0xA1FE80;          // Pes6Math_Max64Signed(a, b)
        constexpr uint32_t kSqrt = 0x1CD9E0;                 // sqrtf(f12) -> f0

        // ---- the keeper record --------------------------------------------------------------------------------------
        constexpr uint32_t kSlot = 0x11;                // squad slot
        constexpr uint32_t kTeam = 0x12;                // squad team
        constexpr uint32_t kGoalDirection = 0x14;       // s16 +1 / -1
        constexpr uint32_t kClass = 0x16;               // action class
        constexpr uint32_t kRangeWord = 0x1C;           // s32, compared with 6272 (less 12 * byte +0x5C in the threatened one)
        constexpr uint32_t kHeadingIntoGoal = 0x30;     // u16: the ball heads into the goal
        constexpr uint32_t kCanHandle = 0x4C;           // u8
        constexpr uint32_t kSpeedWord = 0x58;           // s32: his speed
        constexpr uint32_t kByte5C = 0x5C;              // u8: each point lowers the range thresholds by 12
        constexpr uint32_t kWantedSpeed = 0xA0;         // s32: the speed he must run at (1/256 m per second)
        constexpr uint32_t kPointAheadHeading = 0xA8;   // u16
        constexpr uint32_t kTicksWord = 0x114;          // u32
        constexpr uint32_t kPosX = 0xE0;                // float
        constexpr uint32_t kSquadSkillByte = 0x8C;      // in the squad record: skill = (byte >> 2) + 148

        // ---- a candidate (TARGET) -------------------------------------------------------------------------------
        constexpr uint32_t kCandY = 4, kCandZ = 8, kCandCost = 12, kCandSteps = 16, kCandGoalDistSq = 20;

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallPosition30 = 0x30;      // float
        constexpr uint32_t kBallSpeedWord = 0x50;       // s32
        constexpr uint32_t kBallHeading = 0x58;         // u16
        constexpr uint32_t kBallMeetingStep = 0x68;     // u8
        constexpr uint32_t kBallStepBudget = 0x78;      // s32: the remaining meeting steps
        constexpr uint32_t kBallAction = 0x84;          // u16
        constexpr uint32_t kBallPredictedX = 0x47C;     // float[tick]
        constexpr uint32_t kKeeperPointX = 0x1454, kKeeperPointY = 0x1458, kKeeperPointZ = 0x145C;

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kReachHeight = 0x591E70;     // float: the reach height written here and read by 0xAA9F90
        constexpr uint32_t kTickRate = 0x591BEC;        // float
        constexpr uint32_t kStepDecayByte = 0x5926E0;   // u8 of the frames-to-ticks table
        constexpr uint32_t kSquadTable = 0x592980;      // 26880 bytes per team, 840 per slot

        // thresholds
        constexpr uint32_t kDeepLineX = 0xC6106400;         //  -9241 = -36.10 m
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;      // -13465 = -52.60 m (the middle of his own goal line)
        constexpr uint32_t kPitchEdgeAbs = 0x463A6400;      //  11929 =  46.60 m
        constexpr uint32_t kLowReachHeight = 0xC3C00000;    //   -384 =  -1.50 m
        constexpr int32_t kMinOwnGoalGap = 25600;           // 160^2
        constexpr uint32_t kMinKeeperDistSq = 0x100001;     // (1024)^2 + 1: 4 m squared
        constexpr uint32_t kMagicDivide183 = 0xB30F6353;    // the compiler's reciprocal of 183 (a signed divide)

        struct Planner
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            int k; // the register that holds the keeper record: s4 (threatened) or s1 (calm)

            explicit Planner(Guest &guest, int keeperReg) : g(guest), c(guest.ctx()), r{guest.ctx()}, k(keeperReg) {}

            // ---- accessors --------------------------------------------------------------------------------------
            uint32_t me() const { return r.u32(k); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(me() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(me() + off); }
            int16_t shortOf(uint32_t off) const { return g.read<int16_t>(me() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(me() + off); }
            void putWord(uint32_t off, uint32_t v) { g.write<uint32_t>(me() + off, v); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
            uint32_t ballWord(uint32_t off) const { return g.read<uint32_t>(ball() + off); }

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
            // lwc1 fS; cvt.w.s fS; mfc1 reg; |reg| (blezl / negu); mtc1 fS; cvt.s.w fD: a float read as a whole number,
            // made positive, back as a float in fD
            void loadAbsFloat(uint32_t addr, int reg, int fS, int fD)
            {
                lwc1(fS, addr);
                cvtWS(fS, fS);
                r.s32(reg, bitsOf(fS));
                if (int32_t(r.u32(reg)) <= 0)
                    r.s32(reg, 0u - r.u32(reg));
                mtc1(fS, r.u32(reg));
                cvtSW(fD, fS);
            }

            // ---- the reach height (0x591E70) ----------------------------------------------------------------------
            // reach = factor * skill / 183 with skill = (squad record +0x8C >> 2) + 148, as the compiler's reciprocal
            // multiplication does it (HI = the high word of the product, + the dividend, >> 7, + the sign bit), then
            // stored as a float. The two forms only differ in the registers they use (footprint).
            // Form 1: team in a3, factor in v1 (trim is added to the quotient afterwards).
            void reachHeightFromFactor(int32_t factor, int32_t trim)
            {
                r.u64(a3, byteOf(kTeam));
                r.s32(a2, 0x590000);
                r.u64(a1, byteOf(kSlot));
                r.s32(a2, r.u32(a2) + 10624);
                r.s32(v1, uint32_t(factor));
                luiOri(v0, kMagicDivide183);
                r.s32(a0, r.u32(a3) << 4);
                r.s32(a3, r.u32(a0) - r.u32(a3));
                r.s32(a0, r.u32(a1) << 4);
                r.s32(a1, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(a3) << 3);
                r.s32(a3, r.u32(a0) - r.u32(a3));
                r.s32(a0, r.u32(a1) << 3);
                r.s32(a0, r.u32(a0) - r.u32(a1));
                r.s32(a1, r.u32(a3) << 8);
                r.s32(a0, r.u32(a0) << 3);
                r.s32(a1, r.u32(a2) + r.u32(a1));
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.u64(a0, g.read<uint8_t>(r.u32(a0) + kSquadSkillByte));
                r.u64(a0, r(a0) << (32 + 24));
                r.u64(a0, r(a0) >> (32 + 26));
                r.s32(a0, r.u32(a0) + 148);
                r.mult(a1, a0, v1);        // a1 = skill * factor
                r.mult(0, v0, a1);         // HI = the high word of the reciprocal product
                r.s32(a0, r.u32(a1) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a1));
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 7));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                if (trim != 0)
                    r.s32(v1, r.u32(v1) + uint32_t(trim));
                storeReachHeight();
            }

            // Form 2: factor -544 built from shifts (-(17 * skill) << 5); team in a2.
            void reachHeightFastBall()
            {
                r.u64(a2, byteOf(kTeam));
                r.s32(a1, 0x590000);
                r.u64(a0, byteOf(kSlot));
                r.s32(a1, r.u32(a1) + 10624);
                luiOri(v0, kMagicDivide183);
                r.s32(v1, r.u32(a2) << 4);
                r.s32(a2, r.u32(v1) - r.u32(a2));
                r.s32(v1, r.u32(a0) << 4);
                r.s32(a0, r.u32(v1) - r.u32(a0));
                r.s32(v1, r.u32(a2) << 3);
                r.s32(a2, r.u32(v1) - r.u32(a2));
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.s32(a0, r.u32(a2) << 8);
                r.s32(v1, r.u32(v1) << 3);
                r.s32(a0, r.u32(a1) + r.u32(a0));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1) + kSquadSkillByte));
                r.u64(v1, r(v1) << (32 + 24));
                r.u64(v1, r(v1) >> (32 + 26));
                r.s32(a0, r.u32(v1) + 148);               // skill
                r.s32(v1, 0u - r.u32(a0));
                r.s32(v1, r.u32(v1) << 4);
                r.s32(v1, r.u32(v1) - r.u32(a0));         // -17 * skill
                r.s32(a1, r.u32(v1) << 5);                // -544 * skill
                r.mult(0, v0, a1);
                r.s32(a0, r.u32(a1) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a1));
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 7));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                storeReachHeight();
            }

            // mtc1 v1,f0; cvt.s.w f0,f0; swc1 f0,7792(v0) (v0 = 0x590000)
            void storeReachHeight()
            {
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + 7792, 0);
            }

            // ---- the ball forecast and the keeper both inside the pitch ----------------------------------------------
            // After the forecast address is in v0: |forecast x| under 46.6 m, else |his x| under 46.6 m; true = inside
            bool insidePitchEdge()
            {
                loadAbsFloat(r.u32(v0) + kBallPredictedX, v0, 0, 1);
                luiOri(v0, kPitchEdgeAbs);
                mtc1(0, r.u32(v0));
                if (lt(1, 0))
                    return true;
                loadAbsFloat(me() + kPosX, v0, 0, 1);
                luiOri(v0, kPitchEdgeAbs);
                mtc1(0, r.u32(v0));
                return lt(1, 0);
            }

            // ---- the step budget and the wanted speed -----------------------------------------------------------------
            // 0x9DCEF0 / 0x9DBB5C: ball +0x78 -= table byte 0x5926E0 when that leaves it above the byte, else 1
            void cutStepBudget()
            {
                r.s32(v0, 0x590000);
                r.s32(a0, ball());
                r.u64(a1, g.read<uint8_t>(r.u32(v0) + 9952));
                r.s32(v0, g.read<uint32_t>(r.u32(a0) + kBallStepBudget));
                r.u64(at, r.s(a1) < r.s(v0));
                r.s32(v1, r.u32(a0) + kBallStepBudget);
                if (r(at) != 0)
                {
                    r.s32(v0, g.read<uint32_t>(r.u32(v1)));
                    r.s32(v0, r.u32(v0) - r.u32(a1));
                    g.write<uint32_t>(r.u32(v1), r.u32(v0));
                }
                else
                {
                    r.s32(v0, 1);
                    g.write<uint32_t>(r.u32(v1), r.u32(v0));
                }
            }

            // the arguments of 0x9B33A0(keeper, ball point x, ball point z)
            void ballPointArguments()
            {
                r.s32(v0, ball());
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(k));
            }

            // the result of 0x9B33A0 (squared distance, in v0) as the argument of the square root: an unsigned word
            // as a float (a negative one halved with its low bit kept, then doubled)
            void squaredDistanceToFloat()
            {
                if (int32_t(r.u32(v0)) < 0)
                {
                    r.s32(v1, r.u32(v0) >> 1);
                    r.u64(v0, r(v0) & 1);
                    r.u64(v1, r(v1) | r(v0));
                    mtc1(0, r.u32(v1));
                    cvtSW(12, 0);
                    c->f[12] = ps2::add(c->f[12], c->f[12]);
                }
                else
                {
                    mtc1(0, r.u32(v0));
                    cvtSW(12, 0);
                }
            }

            // after the square root (f0): the wanted speed = sqrt(distance) * 0x591BEC / budget, into +0xA0. Returns the
            // value of `at` (distance under 1025: keep it, else the caller lifts it to his speed with 0xA1FE80)
            bool storeWantedSpeed()
            {
                cvtWS(2, 0);
                r.s32(v1, ball());
                r.s32(v0, 0x590000);
                lwc1(0, r.u32(v1) + kBallStepBudget);
                lwc1(1, r.u32(v0) + 7148);
                r.s32(v1, bitsOf(2));
                cvtSW(0, 0);
                r.u64(at, r.s(v1) < 1025);
                cvtSW(2, 2);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                cvtWS(0, 0);
                r.s32(v0, bitsOf(0));
                putWord(kWantedSpeed, r.u32(v0));
                return r(at) != 0;
            }

            // ---- TARGET: the ball's keeper point, before the call of 0x9B33A0 ---------------------------------------
            void copyBallPoint(int out)
            {
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + kKeeperPointX);
                swc1(r.u32(out), 0);
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + kKeeperPointY);
                swc1(r.u32(out) + kCandY, 0);
                r.s32(v0, ball());
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                swc1(r.u32(out) + kCandZ, 0);
                r.s32(v0, ball());
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kBallMeetingStep));
                g.write<uint32_t>(r.u32(out) + kCandSteps, r.u32(v0));
                lwc1(1, r.u32(out));
                lwc1(0, r.u32(out) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(k));
            }

            // the squared distance of TARGET to the middle of his own goal line: (direction * -52.6 m - x)^2 + z^2
            void storeGoalDistanceSq(int out)
            {
                g.write<uint32_t>(r.u32(out) + kCandCost, r.u32(v0));
                luiOri(v1, kOwnGoalLineX); // lui v1 (0x9DD01C); the ori follows the lh
                r.s32(a0, uint32_t(int32_t(shortOf(kGoalDirection))));
                mtc1(3, r.u32(v1));
                lwc1(2, r.u32(out));
                lwc1(1, r.u32(out) + kCandZ);
                mtc1(0, 0);
                mtc1(4, r.u32(a0));
                cvtSW(4, 4);
                c->f[3] = ps2::mul(c->f[3], c->f[4]);
                c->f[0] = ps2::sub(c->f[0], c->f[1]);
                c->f[2] = ps2::sub(c->f[3], c->f[2]);
                cvtWS(1, 2);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(1));
                r.s32(a0, bitsOf(0));
                r.mult(v1, v1, v1);
                r.maddu(v1, a0, a0);
                g.write<uint32_t>(r.u32(out) + kCandGoalDistSq, r.u32(v1));
            }
        };

        // ======================================================================================================
        // 0x9DCC40: the threatened branch. s4 keeper, s3 TARGET, s5 search mode, s2 search step, s1 the keeper's speed * 0.9
        struct ThreatenedPlanner : Planner
        {
            explicit ThreatenedPlanner(Guest &guest) : Planner(guest, s4) {}

            enum class Deep { Mild, Far };

            Flow run()
            {
                luiOri(v0, kDeepLineX);
                r.u64(s4, r(a0));
                mtc1(0, r.u32(v0));
                r.s32(v1, uint32_t(int32_t(shortOf(kGoalDirection))));
                lwc1(1, me() + kPosX);
                mtc1(2, r.u32(v1));
                cvtSW(2, 2);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                r.u64(s3, r(a1));
                // is he deep in his own half (direction * x at or behind -36.1 m)?
                if (!le(1, 0))
                {
                    chooseMildReach();
                }
                else
                {
                    // 0x9DD070: a ball in action 4 heading into the goal with his +0x114 under 6144 treats him as not deep
                    // (a backward jump to 0x9DCC94)
                    r.s32(v1, ball());
                    r.s32(v0, 4);
                    r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallAction));
                    if (r(v1) == r(v0))
                    {
                        r.u64(v0, halfOf(kHeadingIntoGoal));
                        if (r(v0) != 0)
                        {
                            r.s32(v0, wordOf(kTicksWord));
                            r.u64(v0, r(v0) < 6144);
                            if (r(v0) != 0)
                            {
                                PES6_BACK(0x9DD098, 0x9DCC94);
                                chooseMildReach();
                                return refreshAndPublish();
                            }
                        }
                    }
                    if (Flow f = chooseDeepReach(); f != Flow::Next)
                        return f;
                    PES6_BACK(0x9DD2E0, 0x9DCDF0);
                }
                return refreshAndPublish();
            }

            // 0x9DCC94..0x9DCDEC: not deep. A slow ball: factor 584; a ball at or above 6400 - 12 * byte +0x5C: 544.
            void chooseMildReach()
            {
                r.s32(v1, ball());
                r.s32(v0, 6400);
                r.u64(a0, byteOf(kByte5C));
                r.s32(a1, g.read<uint32_t>(r.u32(v1) + kBallSpeedWord));
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(a1) < r.s(v0));
                if (r(at) != 0)
                {
                    reachHeightFromFactor(-584, 0);
                }
                else
                {
                    reachHeightFastBall();
                }
                r.s32(s5, 2);   // search mode
                r.s32(s2, 256); // search step
            }

            // 0x9DD0A0..0x9DD2E0: deep in his half. A close-range ball at speed over 10240 (and the forecast or he himself
            // inside the pitch) gets the factor 358, else 584; mode 3, step 128.
            Flow chooseDeepReach()
            {
                r.s32(a0, 18);
                PES6_CALL(kFramesToTicks, 0x9DD0A0);
                r.u64(s0, r(v0));
                r.s32(a0, 20);
                PES6_CALL(kFramesToTicks, 0x9DD0AC);
                r.s32(a1, r.u32(s0) + r.u32(v0));
                r.u64(a0, r(s4));
                PES6_CALL(kBallDistanceAtTick, 0x9DD0B8);
                r.u64(a1, byteOf(kByte5C));
                r.s32(v1, 6272);
                r.s32(a2, wordOf(kRangeWord));
                r.s32(a0, r.u32(a1) << 1);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(a0, r.u32(a0) << 2);
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.u64(at, r.s(a2) < r.s(v1));
                bool close = false;
                if (r(at) != 0)
                {
                    luiOri(at, kMinKeeperDistSq);
                    r.u64(at, r.s(v0) < r.s(at)); // the squared distance under 4 m squared + 1: not close
                    if (r(at) == 0)
                    {
                        r.s32(v0, ball());
                        r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBallSpeedWord));
                        r.u64(at, r.s(v0) < 10241);
                        if (r(at) == 0)
                        {
                            r.s32(a0, 18);
                            PES6_CALL(kFramesToTicks, 0x9DD110);
                            r.u64(s0, r(v0));
                            r.s32(a0, 30);
                            PES6_CALL(kFramesToTicks, 0x9DD11C);
                            r.s32(v1, r.u32(s0) + r.u32(v0));
                            r.s32(v0, ball());
                            r.s32(v1, r.u32(v1) << 2);
                            r.s32(v0, r.u32(v1) + r.u32(v0));
                            close = insidePitchEdge();
                        }
                    }
                }
                if (close)
                    reachHeightFromFactor(-358, 0);
                else
                    reachHeightFromFactor(-584, 0);
                r.s32(s2, 128);
                r.s32(s5, 3);
                return Flow::Next;
            }

            // 0x9DCDF0.. the search, the step budget, the wanted speed and TARGET
            Flow refreshAndPublish()
            {
                // the keeper's speed * 0.9 (a reciprocal multiplication by 10)
                r.s32(a0, wordOf(kSpeedWord));
                luiOri(v0, 0x66666667);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.mult(0, v0, v1);
                r.s32(a1, r.u32(v1) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, ball());
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                r.s32(s1, r.u32(v1) + r.u32(a1));
                // is the ball running along his heading (gap under 33 of 256) and faster than he is?
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeading));
                r.u64(a0, halfOf(kPointAheadHeading));
                PES6_CALL(kHeadingDistance, 0x9DCE24);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at) != 0)
                {
                    r.s32(s0, ball());
                    r.s32(v0, g.read<uint32_t>(r.u32(s0) + kBallSpeedWord));
                    r.u64(at, r.s(s1) < r.s(v0));
                    if (r(at) != 0)
                    {
                        r.u64(a0, r(s4));
                        PES6_CALL(kOwnGoalDistanceSq, 0x9DCE50);
                        r.s32(v1, uint32_t(int32_t(shortOf(kGoalDirection))));
                        r.u64(a0, r(s0));
                        r.s32(s0, r.u32(v0) + uint32_t(-kMinOwnGoalGap));
                        luiOri(v0, kOwnGoalLineX);
                        mtc1(0, r.u32(v0));
                        mtc1(1, r.u32(v1));
                        cvtSW(1, 1);
                        c->f[0] = ps2::mul(c->f[0], c->f[1]);
                        cvtWS(0, 0);
                        r.s32(a1, bitsOf(0));
                        r.u64(a2, 0);
                        PES6_CALL(kSquaredDistanceXZ, 0x9DCE88);
                        // the ball nearer to the middle of his goal line than he is: reach height -1.5 m
                        r.u64(at, r(v0) < r(s0));
                        if (r(at) != 0)
                        {
                            r.s32(v1, kLowReachHeight);
                            r.s32(v0, 0x590000);
                            g.write<uint32_t>(r.u32(v0) + 7792, r.u32(v1));
                        }
                    }
                }
                // a cached intercept still valid: keep it. Else the search is redone.
                r.u64(a0, r(s4));
                r.u64(a1, r(s4));
                PES6_CALL(kCachedInterceptValid, 0x9DCEAC);
                if (r(v0) == 0)
                {
                    r.s32(v0, 0x590000);
                    r.u64(a2, r(s1));
                    lwc1(0, r.u32(v0) + 7792);
                    r.u64(a3, r(s5));
                    r.u64(t0, r(s2));
                    r.u64(a0, r(s4));
                    cvtWS(0, 0);
                    r.s32(t1, bitsOf(0));
                    r.u64(a1, r(s4));
                    PES6_CALL(kFindInterceptStep, 0x9DCEDC);
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s4));
                    PES6_CALL(kResetIntercept, 0x9DCEE8);
                    cutStepBudget();
                    ballPointArguments();
                    PES6_CALL(kDistanceSqToPoint, 0x9DCF40);
                    squaredDistanceToFloat();
                    PES6_CALL(kSqrt, 0x9DCF74);
                    const bool keepIt = storeWantedSpeed();
                    if (!keepIt)
                    {
                        r.s32(a1, wordOf(kSpeedWord));
                        r.s32(a0, wordOf(kWantedSpeed));
                        PES6_CALL(kMax64Signed, 0x9DCFBC);
                        putWord(kWantedSpeed, r.u32(v0));
                    }
                }
                // TARGET
                copyBallPoint(s3);
                PES6_CALL(kDistanceSqToPoint, 0x9DD010);
                storeGoalDistanceSq(s3);
                return Flow::Next;
            }
        };

        // ======================================================================================================
        // 0x9DB730: the calm branch. s1 keeper, s0 TARGET, s2 the keeper's speed, s3 search step, s4 search mode
        struct CalmPlanner : Planner
        {
            explicit CalmPlanner(Guest &guest) : Planner(guest, s1) {}

            Flow run()
            {
                r.u64(s1, r(a0));
                r.u64(s0, r(a1));
                r.s32(a0, 18);
                PES6_CALL(kFramesToTicks, 0x9DB754);
                r.u64(s2, r(v0));
                r.s32(a0, 20);
                PES6_CALL(kFramesToTicks, 0x9DB760);
                r.s32(a1, r.u32(s2) + r.u32(v0));
                r.u64(a0, r(s1));
                PES6_CALL(kBallDistanceAtTick, 0x9DB76C);
                r.s32(a0, uint32_t(int32_t(shortOf(kGoalDirection))));
                luiOri(v1, kDeepLineX);
                lwc1(1, me() + kPosX);
                mtc1(0, r.u32(v1));
                mtc1(2, r.u32(a0));
                cvtSW(2, 2);
                c->f[1] = ps2::mul(c->f[2], c->f[1]);
                // not deep (direction * x ahead of -36.1 m): the fast-ball reach, mode 2
                if (!le(1, 0))
                    return notDeep();
                r.s32(s2, ball());
                r.s32(v1, 4);
                r.u64(a0, g.read<uint16_t>(r.u32(s2) + kBallAction));
                if (r(a0) == r(v1))
                {
                    // action 4 with his +0x30 set: also as if not deep
                    r.u64(v1, halfOf(kHeadingIntoGoal));
                    if (r(v1) != 0)
                        return notDeep();
                }
                // 0x9DB7C4: close range, the ball not fast (+0x50 under 16384), forecast or he inside the pitch: factor 358
                bool close = false;
                r.s32(v1, wordOf(kRangeWord));
                r.u64(at, r.s(v1) < 6272);
                if (r(at) != 0)
                {
                    luiOri(at, kMinKeeperDistSq);
                    r.u64(at, r.s(v0) < r.s(at));
                    if (r(at) == 0)
                    {
                        r.s32(v0, g.read<uint32_t>(r.u32(s2) + kBallSpeedWord));
                        r.u64(at, r.s(v0) < 16384);
                        if (r(at) != 0)
                        {
                            r.s32(a0, 18);
                            PES6_CALL(kFramesToTicks, 0x9DB7F8);
                            r.u64(s3, r(v0));
                            r.s32(a0, 30);
                            PES6_CALL(kFramesToTicks, 0x9DB804);
                            r.s32(v0, r.u32(s3) + r.u32(v0));
                            r.s32(v0, r.u32(v0) << 2);
                            r.s32(v0, r.u32(v0) + r.u32(s2));
                            close = insidePitchEdge();
                        }
                    }
                }
                if (close)
                {
                    reachHeightFromFactor(-358, 0);
                }
                else
                {
                    // 0x9DB92C: the ball's +0x30 at or below 0: factor 584 less 48 / 183; else 584
                    lwc1(1, r.u32(s2) + kBallPosition30);
                    mtc1(0, 0);
                    if (le(1, 0))
                        reachHeightFromFactor(-584, -48);
                    else
                        reachHeightFromFactor(-584, 0);
                }
                r.s32(s4, 3);
                return chooseSpeedAndSearch();
            }

            // 0x9DBCDC: the fast-ball form of the reach height, mode 2, then a backward jump to 0x9DBA6C
            Flow notDeep()
            {
                reachHeightFastBall();
                r.s32(s4, 2);
                PES6_BACK(0x9DBD74, 0x9DBA6C);
                return chooseSpeedAndSearch();
            }

            // 0x9DBA6C..: the speed, the step and the search
            Flow chooseSpeedAndSearch()
            {
                r.u64(a1, byteOf(kCanHandle));
                r.s32(s3, 256);
                r.u64(v1, byteOf(kClass));
                r.s32(a0, 64);
                r.s32(v0, 131);
                // movz s3, a0, a1: the whole register; step 64 when his +0x4C is 0
                if (r(a1) == 0)
                    SET_GPR_VEC(c, s3, GPR_VEC(c, a0));
                bool fixedSpeed = r(v1) == r(v0);
                if (!fixedSpeed)
                {
                    r.s32(v0, 132);
                    fixedSpeed = r(v1) == r(v0);
                }
                if (!fixedSpeed)
                {
                    r.s32(v0, 137);
                    fixedSpeed = r(v1) == r(v0);
                }
                if (fixedSpeed)
                {
                    // classes 131 / 132 / 137: 17 m/s, step 32
                    r.s32(s2, 4352);
                    r.s32(s3, 32);
                }
                else
                {
                    // 0.95 * his speed (a reciprocal multiplication by 100)
                    r.s32(a0, wordOf(kSpeedWord));
                    luiOri(v0, 0x51EB851F);
                    r.s32(v1, r.u32(a0) << 1);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, r.u32(v1) << 5);
                    r.s32(v1, r.u32(v1) - r.u32(a0));
                    r.mult(0, v0, v1);
                    r.s32(v1, r.u32(v1) >> 31);
                    r.u64(v0, c->hi);
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 5));
                    r.s32(s2, r.u32(v0) + r.u32(v1));
                }
                // search again when his +0x114 is under 384, or the cache is invalid, or he is slow and about to arrive
                bool search = true;
                r.s32(v0, wordOf(kTicksWord));
                r.u64(v0, r(v0) < 384);
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, r(s1));
                    PES6_CALL(kCachedInterceptValid, 0x9DBAF8);
                    if (r(v0) != 0)
                    {
                        r.s32(v0, wordOf(kWantedSpeed));
                        r.u64(at, r.s(v0) < 4096);
                        if (r(at) == 0)
                        {
                            search = false;
                        }
                        else
                        {
                            r.s32(v0, wordOf(kTicksWord));
                            r.u64(at, r(v0) < 1024);
                            if (r(at) == 0)
                                search = false;
                        }
                    }
                }
                if (search)
                {
                    r.s32(v0, 0x590000);
                    r.u64(a2, r(s2));
                    lwc1(0, r.u32(v0) + 7792);
                    r.u64(a3, r(s4));
                    r.u64(t0, r(s3));
                    r.u64(a0, r(s1));
                    cvtWS(0, 0);
                    r.s32(t1, bitsOf(0));
                    r.u64(a1, r(s1));
                    PES6_CALL(kFindInterceptStep, 0x9DBB48);
                    r.u64(a0, r(s1));
                    r.u64(a1, r(s1));
                    PES6_CALL(kResetIntercept, 0x9DBB54);
                    cutStepBudget();
                    ballPointArguments();
                    PES6_CALL(kDistanceSqToPoint, 0x9DBBAC);
                    squaredDistanceToFloat();
                    PES6_CALL(kSqrt, 0x9DBBE0);
                    const bool keepIt = storeWantedSpeed();
                    if (!keepIt)
                    {
                        r.s32(a1, wordOf(kSpeedWord));
                        r.s32(a0, wordOf(kWantedSpeed));
                        PES6_CALL(kMax64Signed, 0x9DBC28);
                        putWord(kWantedSpeed, r.u32(v0));
                    }
                }
                // TARGET
                copyBallPoint(s0);
                PES6_CALL(kDistanceSqToPoint, 0x9DBC7C);
                storeGoalDistanceSq(s0);
                return Flow::Next;
            }
        };

        Result planTargetThreatened(Guest &g)
        {
            Frame frame{g, 112, 96, 6};
            if (!frame.enter())
                return Result::Declined;
            ThreatenedPlanner planner(g);
            if (planner.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DD304);
        }

        Result planTargetCalm(Guest &g)
        {
            Frame frame{g, 96, 80, 5};
            if (!frame.enter())
                return Result::Declined;
            CalmPlanner planner(g);
            if (planner.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DBD94);
        }
    }

    void addKeeper5Rewrites()
    {
        Rewrite a{.name = "Pes6Keeper_PlanTargetThreatened", .group = "k5x", .addr = 0x9DCC40, .run = planTargetThreatened,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        a.image = "game";
        a.wholeRam = true;
        add(a);
        Rewrite b{.name = "Pes6Keeper_PlanTargetCalm", .group = "k5x", .addr = 0x9DB730, .run = planTargetCalm,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        b.image = "game";
        b.wholeRam = true;
        add(b);
    }
}
