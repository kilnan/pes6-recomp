// The two point handlers the goalkeeper's point chooser 0xC567F0 (game_keeper3.cpp, Pes6Keeper_ChoosePoint) hands over
// to (game.ovl): 0xC549E0 Pes6Keeper_PointFromBallPlan (the "ball pointer" case) and 0xC55C50
// Pes6Keeper_PointCoverMarkedPlayer (the "marked player's pointer" case).
//
// Both write the point the keeper should stand on into the ball object (+0x1454 x / +0x145C z, "the keeper point");
// 0xC549E0 also writes his speed command (+0xA0) and the ball's plan clock (+0x78) and calls the intercept helpers.
// The chooser then runs its meeting gate on the point.
//
// Conventions as game_keeper*.cpp: distances in 1/256 m (value / 256 m, squared in the same unit squared), u16 headings
// (0x10000 = a full turn) but the gaps of 0x9B30B0 Pes6Heading_DistanceCoarse are in 1/256 turn (81 = 114 degrees,
// 96 = 135, 112 = 157, 17 = 24, 33 = 46, 45 = 63, 56 = 79), hex offsets. Resumable: every call goes through the table at
// its own original call site (PES6_CALL), every backward branch of the original, taken, is a PES6_BACK (32 cycles,
// possible stop) with the original resume label. All registers including the 128-bit halves, HI/LO, the FPU registers
// and FCR31 are left as the original leaves them (the register lines are the footprint); the stack bytes too.
//
// ---- 0xC549E0 (a0 = the keeper): the point from the ball plan --------------------------------------------------------
//   1. Ball free (0x591E4C = 0), his proximity word (+0x114) over 16 m, the patience threshold (0x5926D8) not above the
//      tick byte 0x5926FC and a ball faster than 8192 (+0x50): he just stays where he is (point = his own position).
//   2. 0xA14EC0 refreshes the cached intercept of the keeper; "valid" keeps the plan: straight to step 6.
//   3. Which plan (it decides the mode s3, the search kind s2, the speed factor s1 and the reach height stored at
//      0x591E70, as 0xAA9F90 wants them):
//      - ball in action 4 (+0x84), a heading into the goal (+0x30 set) and his proximity word under 24 m: mode 256,
//        search kind 2, speed factor 0.9 * his speed word (+0x58), reach height from his squad row's reach byte (+0x8C,
//        148 + (byte >> 2) cm) times -544 (scaled);
//      - otherwise search kind 0, reach height as above times -584, and by who has the ball: nobody, or his own side
//        touched last (0xA09950 not 1): mode 128, factor 0.95 * speed; an opposing touch with a holder: factor = speed -
//        24 * the gap between his aim heading (+0xA8) and the ball's heading, mode 128 when his +0x110 word is under the
//        holder's (or the holder's is 0x34901 or more and his is under 0x190000), else 16.
//      Plan step (label 0xC54BAC): the ball forecast at the tick of 18 frames (x at +0x47C, z at +0xB7C) is costed
//      against the keeper (0x9B33A0: under 4 m it only gates a heading-gap call whose result is unused), 0xAA9F90 searches the meeting step with the mode, the ball's
//      plan clock (+0x78) is lowered by the byte 0x5926E0 (at least 1), and his speed command (+0xA0) = 0x591BEC * his
//      distance to the keeper point / that clock.
//   4. Nobody on the ball: take the opposing first man's record (0x591E4F, id % 23, 255 = record 1). Unless he is
//      within 5 m of the keeper point (0x190000 squared), or his heading is within 81 of the bearing from him to the point
//      (he runs toward it), or that bearing is within 81 of the bearing from him to the keeper, the keeper point becomes his
//      predicted position (position + velocity * tick byte 0x5926E2) pushed 1.5 m along his heading (0xBBB990 / 0xBBB9C0,
//      radius 384), then 1.5 m more along the bearing from the keeper to that point.
//   5. Hold or restore: when the patience threshold is above the tick byte and (a holder, or nobody and his heading is
//      within 113 of the ball's) 0xA4E850 is asked; with a holder and a heading gap of 96 or more to the ball the point is
//      put back to the one it was before (f20 / f21) when the keeper is within 2 m (0x40001 squared) of the new point.
//   6. 0xA15540 resets his intercept record, the reaction timer (+0x46) is reloaded from 0x5926DC, and when the patience
//      threshold is not below the tick byte, his proximity is under 512 and under the first man's of his own side, the
//      ball is released to that first man (0x9D8F10, flag 1).
//
// ---- 0xC55C50 (a0 = the keeper, a1 = the marked player's record, a2 = a heading the caller left): the cover point ------
//   The point lies on the line from an anchor on his own goal line (-13593 * direction = -53.1 m, z = f22) toward the
//   stored last point (0x592274 / 0x592278), pushed out by a distance s2:
//   1. s3 = the bearing from the anchor to the stored point. The marked man's aim heading (+0x26) is compared with his
//      bearings to the posts at z = +9.16 m and z = -9.16 m: aiming at one post (gap under 45, the other 56 or more) shades
//      the anchor 0.625 m (160) toward it (f22 = +-160). Otherwise, when the keeper's +0x11C word is under 0x900001
//      (12 m squared), the gap of the keeper's heading to the marked man's +0x120 heading is under 97 and the two men run forward
//      by the tick byte 0x5926EC are 5 m or more apart, s3 is turned from the keeper's reversed heading by at most 512. In all cases s3 is then turned
//      toward the keeper's own heading by at most 15872 (87 degrees).
//   2. s2 = 9 * rating + 3072 (rating = squad +0x81 & 0x7F rescaled to 40), scaled by (128 - 1.2 * the gap of s3 to his
//      heading) / 128, at most 3072 (12 m), at most the ball forecast's distance s6 to the middle of his goal line (tick
//      byte 0x5926E1, minus 384 from 512 on), scaled by (gap of a2 to his heading + 384) / 4 / 128; s5 = his own distance to
//      the anchor. Close to the ball (+0x114 under 2048), with the ball deep in his end (forecast x * direction under -36.1 m,
//      |z| under 9.16 m), the marked man further than 4352 - 12 * byte(+0x5C) and the headings apart: x1.5. Byte +0x1FD: 2 x1.2,
//      0 x0.8. At least 0.9 * s5. The side's flag (0x591EFD) set and the ball heading away: the stored point's distance
//      s1 - 288 when s2 is below it (289..4607). At most s5 + 640 and 3840. The other side's pair (0x987A80 / 0x987BF0): x0.8
//      unless its first man is its ranked man both before and after the refresh. A human pad against CPU level under 2: x0.5.
//      At least 939 (3.67 m), at most s6.
//   3. keeper point = (anchor.x + cosine(s3) * s2, f22 + sine(s3) * s2), x clamped to +-13401 (52.35 m).
//
// Unreachable in the original and left out: the unsigned-to-float branches after `bltz` on a zero-extended `lbu` byte
// (0x5926FC four times, 0x5926E2 twice).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    void addKeeper9Rewrites();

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
            // div rs, rt with a positive constant divisor: HI = remainder, LO = quotient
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

        // The frame: ra, the saved s registers (128 bit each) and the saved float registers (f20 upward).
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
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(s0 + i));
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
                    SET_GPR_VEC(c, s0 + i, g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                SET_GPR_S32(c, spr, int32_t(sp + size));
                c->branch_pc = jrPc;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }
        };

        // What a step tells the function to do next.
        enum class Flow
        {
            Leave,   // the call is over: the epilogue
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees ------------------------------------------------------------------------------------------------
        constexpr uint32_t kRescaleRating = 0x288670;      // Pes6Attribute_Rescale(attr & 0x7F, 40)
        constexpr uint32_t kFramesToTicks = 0x2AE670;      // frames -> ticks (not random)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;    // Pes6Heading_DistanceCoarse(a, b)
        constexpr uint32_t kTurnToward = 0x9B32D0;         // Pes6Heading_TurnToward(current, target, step)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;  // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kHeadingBetween = 0x9B33F0;     // Pes6Actor_HeadingByTruncatedOffsets(a, b)
        constexpr uint32_t kAngleTo = 0x9B3480;            // Pes6Player_AngleTo(player, x = f12, z = f13)
        constexpr uint32_t kPointBearing = 0x9B34C0;       // Pes6Math_PointBearing((f12, f13) -> (f14, f15))
        constexpr uint32_t kSqrt = 0x1CD9E0;               // sqrt(f12) -> f0
        constexpr uint32_t kCosineScaled = 0xBBB990;       // Pes6Math_CosineScaled(angle, radius)
        constexpr uint32_t kScaledSine = 0xBBB9C0;         // Pes6Math_ScaledSine(angle, radius)
        constexpr uint32_t kInterceptValid = 0xA14EC0;     // Pes6Ball_CachedInterceptValid(player, player): 1 = the plan stands
        constexpr uint32_t kFindInterceptStep = 0xAA9F90;  // Pes6Ball_FindInterceptStep
        constexpr uint32_t kResetIntercept = 0xA15540;     // Pes6Ball_ResetPlayerIntercept(a, b)
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950; // Pes6Match_LastTouchIsOpponent(keeper)
        constexpr uint32_t kAskBallPlayed = 0xA4E850;      // (keeper, 0), role unnamed
        constexpr uint32_t kReleaseToRecord = 0x9D8F10;    // Pes6Ai_ReleaseToRecord(keeper, record, flag)
        constexpr uint32_t kSelectEligiblePair = 0x987BF0; // Pes6Ai_SelectNearestEligiblePair(side, player, flag)
        constexpr uint32_t kSelectSideNearPoint = 0x987A80; // (side, 0, x = f12, z = f13), role unnamed

        // ---- the keeper record (s0) ---------------------------------------------------------------------------------
        constexpr uint32_t kSquadSlot = 0x11;        // u8 slot in his squad (840 bytes per record)
        constexpr uint32_t kSquadTeam = 0x12;        // u8 squad (26880 bytes per squad)
        constexpr uint32_t kSide = 0x13;             // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;    // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kRunFlag = 0x1C;          // s32 a word (the keeper's against 2048, the marked man's against a limit)
        constexpr uint32_t kControlled = 0x24;       // u8 1 = a human pad is controlling him
        constexpr uint32_t kAimHeading = 0x26;       // u16
        constexpr uint32_t kHeadingB = 0x28;         // u16
        constexpr uint32_t kHeading = 0x2A;          // u16 his heading
        constexpr uint32_t kHeadingIntoGoal = 0x30;  // u16 the ball heads into the goal
        constexpr uint32_t kReactionTimer = 0x46;    // u8
        constexpr uint32_t kSpeedWord = 0x58;        // s32
        constexpr uint32_t kByte5C = 0x5C;           // u8
        constexpr uint32_t kCommandWord = 0xA0;      // u32 the speed command toward the point
        constexpr uint32_t kPointAheadHeading = 0xA8; // u16
        constexpr uint32_t kPosX = 0xE0, kPosZ = 0xE8; // floats
        constexpr uint32_t kVelX = 0xF0, kVelZ = 0xF8; // floats per tick
        constexpr uint32_t kHeadingWord = 0x10C;     // u16
        constexpr uint32_t kHolderWord = 0x110;      // u32
        constexpr uint32_t kBallProximity = 0x114;   // u32 his distance word to the ball
        constexpr uint32_t kWord11C = 0x11C;         // u32 against 0x900001 (12 m squared)
        constexpr uint32_t kGap120 = 0x120;          // u16
        constexpr uint32_t kByte1FD = 0x1FD;         // u8 2 = wide, 0 = tight

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallSpeedWord = 0x50;    // s32
        constexpr uint32_t kBallHeading = 0x58;      // u16
        constexpr uint32_t kBallClock = 0x78;        // s32 ticks of the plan, at least 1
        constexpr uint32_t kBallAction = 0x84;       // u16
        constexpr uint32_t kBallPredictedX = 0x47C;  // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;  // float[tick]
        constexpr uint32_t kKeeperPointX = 0x1454, kKeeperPointZ = 0x145C;

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kPlayerRecords = 0x58E5B0; // 576 bytes each, index = id % 23 (255 = record 1)
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kOnBallId = 0x591E4C;      // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kFirstManBySide = 0x591E4F; // u8[2 * side]
        constexpr uint32_t kRankedManBySide = 0x591E53; // u8[2 * side]
        constexpr uint32_t kApproachHeight = 0x591E70; // float: the reach height of the plan
        constexpr uint32_t kSideFlag = 0x591EFD;      // u8[side]
        constexpr uint32_t kCpuLevel = 0x591BBC;      // u8
        constexpr uint32_t kCommandScale = 0x591BEC;  // float
        constexpr uint32_t kLastPointX = 0x592274, kLastPointZ = 0x592278; // floats: the published point
        constexpr uint32_t kTickThreshold = 0x5926D8; // float
        constexpr uint32_t kReactionReload = 0x5926DC; // u8
        constexpr uint32_t kTickByteE0 = 0x5926E0;    // u8
        constexpr uint32_t kTickByteE1 = 0x5926E1;    // u8 index into the ball forecast (goal distance)
        constexpr uint32_t kTickByteE2 = 0x5926E2;    // u8 ticks the opponent is run forward
        constexpr uint32_t kTickByteE4 = 0x5926E4;    // u8 index into the ball forecast (deep guard)
        constexpr uint32_t kTickByteEC = 0x5926EC;    // u8 ticks the two men are run forward
        constexpr uint32_t kTickByteFC = 0x5926FC;    // u8

        // float constants as bit patterns (the original builds them with lui + ori)
        constexpr uint32_t kGoalLinePointX = 0xC6546400; // -13593.0 = -53.1 m, times the direction
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;   // -13465.0 = -52.6 m
        constexpr uint32_t kPostZ = 0x45128000;           //   2344.0 =   9.16 m
        constexpr uint32_t kDeepLineX = 0xC6106400;       //  -9241.0 = -36.1 m
        constexpr uint32_t kClampXPos = 0x46516400;       //  13401.0 =  52.35 m
        constexpr uint32_t kClampXNeg = 0xC6516400;       // -13401.0
        constexpr uint32_t kMinPushF = 0x446AC000;        //    939.0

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
            uint32_t keeper() const { return r.u32(s0); }

            // integer instructions (32-bit forms keep the sign extension; the loads as the recompiled code)
            void move(int rd, int rs) { r.u64(rd, r(rs)); }
            void li(int rd, int32_t v) { r.s32(rd, uint32_t(v)); }
            void lui(int rd, uint32_t hi16) { r.s32(rd, hi16 << 16); }
            void addu(int rd, int rs, int rt) { r.s32(rd, r.u32(rs) + r.u32(rt)); }
            void subu(int rd, int rs, int rt) { r.s32(rd, r.u32(rs) - r.u32(rt)); }
            void addiu(int rd, int rs, int32_t imm) { r.s32(rd, r.u32(rs) + uint32_t(imm)); }
            void sll(int rd, int rt, int n) { r.s32(rd, r.u32(rt) << n); }
            void srl(int rd, int rt, int n) { r.s32(rd, r.u32(rt) >> n); }
            void sra(int rd, int rt, int n) { r.s32(rd, uint32_t(int32_t(r.u32(rt)) >> n)); }
            void andi(int rd, int rs, uint32_t imm) { r.u64(rd, r(rs) & imm); }
            void ori(int rd, int rs, uint32_t imm) { r.u64(rd, r(rs) | imm); }
            void xori(int rd, int rs, uint32_t imm) { r.u64(rd, r(rs) ^ imm); }
            void slt(int rd, int rs, int rt) { r.u64(rd, r.s(rs) < r.s(rt) ? 1 : 0); }
            void sltu(int rd, int rs, int rt) { r.u64(rd, r(rs) < r(rt) ? 1 : 0); }
            void slti(int rd, int rs, int32_t imm) { r.u64(rd, r.s(rs) < int64_t(imm) ? 1 : 0); }
            void sltiu(int rd, int rs, int32_t imm) { r.u64(rd, r(rs) < uint64_t(int64_t(imm)) ? 1 : 0); }
            void negu(int rd, int rt) { r.s32(rd, 0u - r.u32(rt)); }
            void mfhi(int rd) { r.u64(rd, c->hi); }
            void lbu(int rd, uint32_t addr) { r.u64(rd, u8(addr)); }
            void lhu(int rd, uint32_t addr) { r.u64(rd, u16(addr)); }
            void lh(int rd, uint32_t addr) { r.s32(rd, uint32_t(int32_t(s16(addr)))); }
            void lw(int rd, uint32_t addr) { r.s32(rd, u32(addr)); }
            void sb(uint32_t addr, int rt) { g.write<uint8_t>(addr, uint8_t(r.u32(rt))); }
            void sw(uint32_t addr, int rt) { g.write<uint32_t>(addr, r.u32(rt)); }
            // `lui reg,hi; ori reg,reg,lo`: a float constant in a register
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            // `lw rd,-32252(gp)`: the ball object
            void loadBall(int rd) { lw(rd, r.u32(gp) + uint32_t(kBallObjectPtr)); }

            // FPU glue (the macros of the recompiled code)
            void mtc1(int f, uint32_t bits) { std::memcpy(&c->f[f], &bits, 4); }
            uint32_t bitsOf(int f) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                return b;
            }
            void mfc1(int rt, int f) { r.s32(rt, bitsOf(f)); }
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
            void lwc1(int f, uint32_t addr) { mtc1(f, u32(addr)); }
            void swc1(uint32_t addr, int f) { g.write<uint32_t>(addr, bitsOf(f)); }
            void addS(int fd, int fs, int ft) { c->f[fd] = FPU_ADD_S(c->f[fs], c->f[ft]); }
            void subS(int fd, int fs, int ft) { c->f[fd] = FPU_SUB_S(c->f[fs], c->f[ft]); }
            void mulS(int fd, int fs, int ft) { c->f[fd] = FPU_MUL_S(c->f[fs], c->f[ft]); }
            void movS(int fd, int fs) { c->f[fd] = FPU_MOV_S(c->f[fs]); }
            void adda(int fs, int ft) { FPU_SET_ACC(c, FPU_ADD_S(c->f[fs], c->f[ft])); }
            void mula(int fs, int ft) { FPU_SET_ACC(c, FPU_MUL_S(c->f[fs], c->f[ft])); }
            void madd(int fd, int fs, int ft) { c->f[fd] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[fs], c->f[ft])); }
            void msub(int fd, int fs, int ft) { c->f[fd] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[fs], c->f[ft])); }
            bool lt(int fa, int fb) { return r.compare(FPU_C_OLT_S(c->f[fa], c->f[fb])); }
            bool le(int fa, int fb) { return r.compare(FPU_C_OLE_S(c->f[fa], c->f[fb])); }

            // `bltz v0` + the unsigned-to-float trick: f12 = (float)(uint32)v0 (a negative value is halved keeping
            // its low bit, converted and doubled)
            void unsignedV0ToF12()
            {
                if (int32_t(r.u32(v0)) < 0)
                {
                    srl(v1, v0, 1);
                    andi(v0, v0, 1);
                    r.u64(v1, r(v1) | r(v0));
                    mtc1(0, r.u32(v1));
                    cvtSW(12, 0);
                    addS(12, 12, 12);
                }
                else
                {
                    mtc1(0, r.u32(v0));
                    cvtSW(12, 0);
                }
            }

            // a side's player id (in idReg, with 255 in ffReg = "nobody") as a record index in dst: 255 = record 1,
            // else id % 23 (the quotient and remainder stay in LO / HI; the divisor goes through divisorReg)
            void idToRecordIndex(int idReg, int ffReg, int divisorReg, int dst)
            {
                if (r(idReg) == r(ffReg))
                {
                    li(dst, 1);
                }
                else
                {
                    li(divisorReg, 23);
                    r.divide(r.u32(idReg), 23);
                    r.u64(dst, c->hi);
                }
            }

            // team * 26880 + slot * 840 + the table base: the squad row of a player, address in tmp (the squad table is
            // 0x592980, 105 = 15 * 7)
            void squadRow(int team, int slot, int tmp, int base)
            {
                sll(tmp, team, 4);
                subu(team, tmp, team);
                sll(tmp, slot, 4);
                subu(slot, tmp, slot);
                sll(tmp, team, 3);
                subu(team, tmp, team);
                sll(tmp, slot, 3);
                subu(tmp, tmp, slot);
                sll(slot, team, 8);
                sll(tmp, tmp, 3);
                addu(slot, base, slot);
                addu(tmp, tmp, slot);
            }

            // `dsll32 reg,reg,24; dsrl32 reg,reg,26; addiu dst,reg,148`: the squad's reach byte (+0x8C) >> 2 as 148 + n
            void reachCentimetres(int reg, int dst)
            {
                r.u64(reg, r(reg) << (32 + 24));
                r.u64(reg, r(reg) >> (32 + 26));
                addiu(dst, reg, 148);
            }

            // v1 = a number, v0 = 0x66666667: HI = the high word of the product, the quotient by 10 into dst
            // (`mult; srl v1,v1,31; mfhi v0; sra v0,v0,2; addu dst,v0,v1`)
            void divideV1By10(int dst)
            {
                r.mult(0, v0, v1);
                srl(v1, v1, 31);
                mfhi(v0);
                sra(v0, v0, 2);
                addu(dst, v0, v1);
            }
        };

        // ================================================================================================================
        // 0xC549E0: the point from the ball plan
        // ================================================================================================================
        struct BallPlanPoint : Machine
        {
            using Machine::Machine;

            Flow run()
            {
                r.u64(s2, 0); // the search kind: 0 until the "ball in action 4" branch sets 2
                // 1. ball free + he is far + patience + a fast ball: he stays where he is
                lbu(v1, kOnBallId);
                move(s0, a0);
                if (r(v1) == 0)
                {
                    lw(v1, keeper() + kBallProximity);
                    sltiu(at, v1, 4097);
                    if (r(at) == 0)
                    {
                        lui(v1, 0x59);
                        lui(a0, 0x59);
                        lbu(v1, kTickByteFC);
                        lwc1(1, kTickThreshold);
                        mtc1(0, r.u32(v1)); // `bltz v1` never taken: a zero-extended byte
                        cvtSW(0, 0);
                        if (le(1, 0))
                        {
                            loadBall(a0);
                            lw(v1, r.u32(a0) + kBallSpeedWord);
                            slti(at, v1, 8193);
                            if (r(at) == 0)
                            {
                                lwc1(0, keeper() + kPosX);
                                swc1(r.u32(a0) + kKeeperPointX, 0);
                                lwc1(0, keeper() + kPosZ);
                                loadBall(v1);
                                swc1(r.u32(v1) + kKeeperPointZ, 0);
                                return Flow::Leave;
                            }
                        }
                    }
                }
                return refreshIntercept();
            }

            // 0xC54A9C: 2. the cached intercept of the keeper; "valid" keeps the plan
            Flow refreshIntercept()
            {
                move(a0, s0);
                move(a1, s0);
                PES6_CALL(kInterceptValid, 0xC54AA0);
                if (r(v0) != 0)
                    return finish();
                // 3. which plan: the ball in action 4, heading into the goal, his proximity under 24 m
                loadBall(v1);
                li(v0, 4);
                lhu(v1, r.u32(v1) + kBallAction);
                if (r(v1) != r(v0))
                    return slowPlan();
                lhu(v0, keeper() + kHeadingIntoGoal);
                if (r(v0) == 0)
                    return slowPlan();
                lw(v0, keeper() + kBallProximity);
                sltiu(at, v0, 6144);
                if (r(at) == 0)
                    return slowPlan();
                return actionFourPlan();
            }

            // 0xC54AE0: ball in action 4: the high reach (-544), search kind 2, mode 256, speed factor 0.9
            Flow actionFourPlan()
            {
                lbu(a2, keeper() + kSquadTeam);
                lui(a1, 0x59);
                lui(v0, 0xB30F);
                lbu(a0, keeper() + kSquadSlot);
                addiu(a1, a1, 10624); // the squad table
                ori(v0, v0, 0x6353);
                squadRow(a2, a0, v1, a1);
                lbu(v1, r.u32(v1) + 140);
                reachCentimetres(v1, a0);
                negu(v1, a0);
                sll(v1, v1, 4);
                subu(v1, v1, a0);
                sll(a2, v1, 5); // -544 * (148 + n)
                r.mult(0, v0, a2);
                srl(a1, a2, 31);
                mfhi(a0);
                lui(v1, 0x6666);
                lui(v0, 0x59);
                ori(v1, v1, 0x6667);
                li(s2, 2);
                li(s3, 256);
                addu(a0, a0, a2);
                sra(a0, a0, 7);
                addu(a0, a0, a1);
                mtc1(0, r.u32(a0));
                cvtSW(0, 0);
                swc1(r.u32(v0) + 7792, 0); // 0x591E70: the reach height
                lw(a0, keeper() + kSpeedWord);
                sll(v0, a0, 3);
                addu(v0, v0, a0); // 9 * speed
                r.mult(0, v1, v0);
                srl(v1, v0, 31);
                mfhi(v0);
                sra(v0, v0, 2);
                addu(s1, v0, v1); // 0.9 * speed
                return planStep();
            }

            // 0xC55124: any other situation: reach height from -584, speed factor 0.95, then mode 128 / 16
            Flow slowPlan()
            {
                lbu(a3, keeper() + kSquadTeam);
                lui(a2, 0x59);
                lui(v0, 0xB30F);
                lbu(a1, keeper() + kSquadSlot);
                addiu(a2, a2, 10624);
                li(v1, -584);
                ori(v0, v0, 0x6353);
                squadRow(a3, a1, a0, a2);
                lbu(a0, r.u32(a0) + 140);
                reachCentimetres(a0, a0);
                r.mult(a2, a0, v1);
                r.mult(0, v0, a2);
                srl(a1, a2, 31);
                mfhi(a0);
                lui(v0, 0x59);
                lbu(v0, kOnBallId);
                lui(v1, 0x59);
                addu(a0, a0, a2);
                sra(a0, a0, 7);
                addu(a0, a0, a1);
                mtc1(0, r.u32(a0));
                cvtSW(0, 0);
                swc1(r.u32(v1) + 7792, 0);
                if (r(v0) != 0)
                    return holderPlan();
                return freeBallPlan();
            }

            // 0xC551C0: nobody on the ball: mode 128, speed factor 0.95 * his speed
            Flow freeBallPlan()
            {
                lw(a0, keeper() + kSpeedWord);
                lui(v0, 0x51EB);
                ori(v0, v0, 0x851F);
                sll(v1, a0, 1);
                addu(v1, v1, a0);
                sll(v1, v1, 5);
                subu(v1, v1, a0); // 95 * speed
                r.mult(0, v0, v1);
                srl(v1, v1, 31);
                mfhi(v0);
                li(s3, 128);
                sra(v0, v0, 5);
                addu(s1, v0, v1);
                PES6_BACK(0xC551F4, 0xC54BAC);
                return planStep();
            }

            // 0xC551FC: somebody is on the ball: an opponent's touch (or none) -> 0xC551C0; otherwise the holder's own
            // proximity decides the mode
            Flow holderPlan()
            {
                move(a0, s0);
                PES6_CALL(kLastTouchIsOpponent, 0xC551FC);
                li(a1, 1);
                if (r(v0) != r(a1))
                {
                    PES6_BACK(0xC55208, 0xC551C0);
                    return freeBallPlan();
                }
                lui(v0, 0x59);
                li(v1, 255);
                lbu(a0, kOnBallId);
                idToRecordIndex(a0, v1, v0, a1);
                sll(v0, a1, 3);
                lui(v1, 0x59);
                addu(v0, v0, a1);
                addiu(v1, v1, -6736);
                sll(a1, v0, 6);
                loadBall(v0);
                addu(s1, v1, a1); // the holder's record
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, keeper() + kPointAheadHeading);
                PES6_CALL(kHeadingDistance, 0xC55250);
                andi(a1, v0, 0xFFFF);
                lw(a0, r.u32(s1) + kHolderWord);
                lw(v0, keeper() + kSpeedWord);
                sll(v1, a1, 1);
                lui(at, 3);
                addu(v1, v1, a1);
                ori(at, at, 0x4901);
                sll(v1, v1, 3);
                sltu(at, a0, at);
                subu(s1, v0, v1); // the speed factor: his speed - 24 * the heading gap
                if (r(at) == 0)
                {
                    // the holder's word is 0x34901 or more
                    lw(v1, keeper() + kHolderWord);
                    lui(v0, 0x19);
                    sltu(v0, v1, v0);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0xC552B0, 0xC5529C);
                        return modeWide();
                    }
                    lw(v0, keeper() + kHolderWord);
                    PES6_BACK(0xC552B8, 0xC55288);
                    return compareHolder();
                }
                lw(v0, keeper() + kHolderWord);
                return compareHolder();
            }

            // 0xC55288: his word under the holder's: mode 128, else 16
            Flow compareHolder()
            {
                sltu(v0, v0, a0);
                if (r(v0) != 0)
                    return modeWide();
                li(s3, 16);
                PES6_BACK(0xC55294, 0xC54BAC);
                return planStep();
            }

            // 0xC5529C
            Flow modeWide()
            {
                li(s3, 128);
                PES6_BACK(0xC5529C, 0xC54BAC);
                return planStep();
            }

            // 0xC54BAC: the plan step. The ball's forecast at the tick of 18 frames is the meeting point's candidate;
            // 0xAA9F90 searches the meeting step; the command word is his distance to the stored point over the clock
            Flow planStep()
            {
                li(a0, 18);
                PES6_CALL(kFramesToTicks, 0xC54BAC);
                sll(v1, v0, 2);
                loadBall(v0);
                addu(v0, v1, v0);
                lwc1(0, r.u32(v0) + kBallPredictedX);
                cvtWS(0, 0);
                mfc1(s4, 0);
                li(a0, 18);
                PES6_CALL(kFramesToTicks, 0xC54BCC);
                sll(v1, v0, 2);
                move(a1, s4);
                loadBall(v0);
                addu(v0, v1, v0);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(0, 0);
                mfc1(a2, 0);
                move(a0, s0);
                PES6_CALL(kDistanceSqToPoint, 0xC54BF0);
                lui(at, 0x10);
                slt(at, v0, at);
                if (r(at) != 0)
                {
                    // the forecast point is under 16 m: the result of the heading gap is not used
                    loadBall(v0);
                    lhu(a1, r.u32(v0) + kBallHeading);
                    lhu(a0, keeper() + kPointAheadHeading);
                    PES6_CALL(kHeadingDistance, 0xC54C10);
                }
                lui(v0, 0x59);
                move(a2, s1);
                lwc1(0, r.u32(v0) + 7792); // 0x591E70
                move(a3, s2);
                move(t0, s3);
                move(a0, s0);
                cvtWS(0, 0);
                mfc1(t1, 0);
                move(a1, s0);
                PES6_CALL(kFindInterceptStep, 0xC54C38);
                // the ball's clock: reduced by the byte 0x5926E0, at least 1
                lui(v0, 0x59);
                loadBall(a0);
                lbu(a1, kTickByteE0);
                lw(v0, r.u32(a0) + kBallClock);
                slt(at, a1, v0);
                addiu(v1, a0, 120);
                if (r(at) == 0)
                {
                    li(v0, 1);
                    sw(r.u32(v1), v0);
                }
                else
                {
                    lw(v0, r.u32(v1));
                    subu(v0, v0, a1);
                    sw(r.u32(v1), v0);
                }
                // his distance to the keeper point -> the command word
                loadBall(v0);
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s0);
                PES6_CALL(kDistanceSqToPoint, 0xC54C90);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0xC54CC8);
                cvtWS(0, 0);
                lui(v1, 0x59);
                loadBall(a0);
                lui(v0, 0x59);
                cvtSW(2, 0);
                lwc1(0, r.u32(a0) + kBallClock);
                lwc1(1, r.u32(v1) + 7148); // 0x591BEC
                cvtSW(0, 0);
                mulS(1, 1, 2);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                cvtWS(0, 0);
                mfc1(v1, 0);
                sw(keeper() + kCommandWord, v1);
                lbu(v0, r.u32(v0) + 7756);
                if (r(v0) != 0)
                    return afterOpponent();
                return opponentPoint();
            }

            // 0xC54D14: 4. nobody on the ball: the opposing first man's predicted position becomes the point
            Flow opponentPoint()
            {
                lbu(a0, keeper() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759); // 0x591E4F
                li(v0, 255);
                xori(a0, a0, 1);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                idToRecordIndex(v1, v0, v0, a0);
                sll(v0, a0, 3);
                lui(v1, 0x59);
                addu(a0, v0, a0);
                addiu(v1, v1, -6736); // 0x58E5B0
                loadBall(v0);
                sll(a0, a0, 6);
                addu(s2, v1, a0); // the opposing first man's record
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s2);
                PES6_CALL(kDistanceSqToPoint, 0xC54D88);
                move(s1, v0);
                loadBall(v0);
                lwc1(12, r.u32(v0) + kKeeperPointX);
                lwc1(13, r.u32(v0) + kKeeperPointZ);
                move(a0, s2);
                PES6_CALL(kAngleTo, 0xC54DA0);
                lhu(s4, r.u32(s2) + kHeadingWord);
                lui(at, 0x19);
                ori(at, at, 1);
                slt(at, s1, at);
                andi(s3, v0, 0xFFFF);
                if (r(at) != 0) // the keeper point is within 5 m of him: unchanged
                    return afterOpponent();
                move(a0, s4);
                move(a1, s3);
                PES6_CALL(kHeadingDistance, 0xC54DC4);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 81);
                if (r(at) != 0)
                    return afterOpponent();
                move(a0, s2);
                move(a1, s0);
                PES6_CALL(kHeadingBetween, 0xC54DE0);
                move(a0, s3);
                move(a1, v0);
                PES6_CALL(kHeadingDistance, 0xC54DEC);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 81);
                if (r(at) != 0)
                    return afterOpponent();
                // the opponent's position + velocity * the tick byte, pushed 1.5 m along his heading (x then z)
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + 9954); // 0x5926E2 (`bltz` never taken)
                lwc1(3, r.u32(s2) + kVelX);
                mtc1(0, r.u32(v0));
                cvtSW(2, 0);
                lwc1(1, r.u32(s2) + kPosX);
                move(a0, s4);
                mtc1(0, 0);
                li(a1, 384);
                adda(0, 1);
                c->f[20] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2])); // madd.s in the delay slot
                PES6_CALL(kCosineScaled, 0xC54E50);
                mtc1(0, r.u32(v0));
                loadBall(v1);
                cvtSW(0, 0);
                lui(v0, 0x59);
                addS(0, 20, 0);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                lbu(v0, r.u32(v0) + 9954);
                lwc1(3, r.u32(s2) + kVelZ);
                mtc1(0, r.u32(v0));
                cvtSW(2, 0);
                lwc1(1, r.u32(s2) + kPosZ);
                move(a0, s4);
                mtc1(0, 0);
                li(a1, 384);
                adda(0, 1);
                c->f[20] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                PES6_CALL(kScaledSine, 0xC54EB8);
                mtc1(0, r.u32(v0));
                cvtSW(0, 0);
                loadBall(v0);
                addS(0, 20, 0);
                swc1(r.u32(v0) + kKeeperPointZ, 0);
                // then 1.5 m along the bearing from the keeper
                loadBall(v0);
                lwc1(12, r.u32(v0) + kKeeperPointX);
                lwc1(13, r.u32(v0) + kKeeperPointZ);
                move(a0, s0);
                PES6_CALL(kAngleTo, 0xC54EE4);
                andi(s1, v0, 0xFFFF);
                li(a1, 384);
                move(a0, s1);
                PES6_CALL(kCosineScaled, 0xC54EF4);
                mtc1(0, r.u32(v0));
                loadBall(v1);
                move(a0, s1);
                li(a1, 384);
                cvtSW(1, 0);
                lwc1(0, r.u32(v1) + kKeeperPointX);
                addS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                PES6_CALL(kScaledSine, 0xC54F18);
                mtc1(0, r.u32(v0));
                loadBall(v0);
                cvtSW(1, 0);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                addS(0, 0, 1);
                swc1(r.u32(v0) + kKeeperPointZ, 0);
                return afterOpponent();
            }

            // 0xC54F38: 5. hold or restore the point
            Flow afterOpponent()
            {
                lui(v0, 0x59);
                loadBall(a0);
                lwc1(1, r.u32(v0) + 9944); // 0x5926D8
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + 9980); // 0x5926FC
                lwc1(20, r.u32(a0) + kKeeperPointZ);
                lwc1(21, r.u32(a0) + kKeeperPointX);
                mtc1(0, r.u32(v0)); // `bltz v0` never taken
                cvtSW(0, 0);
                if (!le(1, 0))
                {
                    // patience above the tick byte
                    lui(v0, 0x59);
                    lbu(v0, kOnBallId);
                    bool ask = true;
                    if (r(v0) == 0)
                    {
                        lhu(a1, r.u32(a0) + kBallHeading);
                        lhu(a0, keeper() + kHeadingWord);
                        PES6_CALL(kHeadingDistance, 0xC54FA0);
                        andi(v0, v0, 0xFFFF);
                        slti(at, v0, 113);
                        ask = r(at) != 0;
                    }
                    if (ask)
                    {
                        move(a0, s0);
                        r.u64(a1, 0);
                        PES6_CALL(kAskBallPlayed, 0xC54FBC);
                    }
                }
                lui(v0, 0x59);
                lbu(v0, kOnBallId);
                if (r(v0) != 0)
                {
                    loadBall(v0);
                    lhu(a1, r.u32(v0) + kBallHeading);
                    lhu(a0, keeper() + kHeadingWord);
                    PES6_CALL(kHeadingDistance, 0xC54FDC);
                    andi(v0, v0, 0xFFFF);
                    slti(v0, v0, 96);
                    if (r(v0) == 0)
                    {
                        loadBall(v0);
                        lwc1(1, r.u32(v0) + kKeeperPointX);
                        lwc1(0, r.u32(v0) + kKeeperPointZ);
                        cvtWS(1, 1);
                        cvtWS(0, 0);
                        mfc1(a1, 1);
                        mfc1(a2, 0);
                        move(a0, s0);
                        PES6_CALL(kDistanceSqToPoint, 0xC55010);
                        lui(at, 4);
                        ori(at, at, 1);
                        sltu(at, v0, at);
                        if (r(at) != 0)
                        {
                            // the point moved by less than 2 m: put the old point back
                            loadBall(v0);
                            swc1(r.u32(v0) + kKeeperPointX, 21);
                            loadBall(v0);
                            swc1(r.u32(v0) + kKeeperPointZ, 20);
                        }
                    }
                }
                move(a0, s0);
                move(a1, s0);
                PES6_CALL(kResetIntercept, 0xC55040);
                return finish();
            }

            // 0xC55048: 6. reload the reaction timer; maybe release to the first man of his own side
            Flow finish()
            {
                lui(v1, 0x59);
                lui(a0, 0x59);
                lbu(a1, r.u32(v1) + 9948); // 0x5926DC
                addiu(a0, a0, 7759);
                sb(keeper() + kReactionTimer, a1);
                li(v1, 255);
                lbu(a1, keeper() + kSide);
                sll(a1, a1, 1);
                addu(a0, a0, a1);
                lbu(a0, r.u32(a0));
                idToRecordIndex(a0, v1, v1, a0);
                sll(v1, a0, 3);
                lui(a1, 0x59);
                addu(v1, v1, a0);
                addiu(a1, a1, -6736);
                sll(a2, v1, 6);
                lui(a0, 0x59);
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + 9980);
                lwc1(1, r.u32(a0) + 9944);
                addu(a1, a1, a2); // the first man's record
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (lt(1, 0))
                    return Flow::Leave;
                lw(a0, keeper() + kBallProximity);
                sltiu(at, a0, 512);
                if (r(at) == 0)
                    return Flow::Leave;
                lw(v1, r.u32(a1) + kBallProximity);
                sltu(at, a0, v1);
                if (r(at) == 0)
                    return Flow::Leave;
                move(a0, s0);
                li(a2, 1);
                PES6_CALL(kReleaseToRecord, 0xC55114);
                return Flow::Leave;
            }
        };

        // ================================================================================================================
        // 0xC55C50: the point near the marked player
        // ================================================================================================================
        struct MarkedPlayerPoint : Machine
        {
            using Machine::Machine;

            uint32_t marked() const { return r.u32(s1); }

            Flow run()
            {
                // the goal-line point (-53.1 m * direction, 0) and the stored last point
                lui(v0, 0xC654);
                ori(v0, v0, 0x6400);
                mtc1(0, r.u32(v0));
                lui(v1, 0x59);
                lui(v0, 0x59);
                mtc1(13, 0);
                move(s4, a2);
                move(s1, a1);
                move(s0, a0);
                lh(a0, r.u32(a0) + kGoalDirection);
                lwc1(21, r.u32(v1) + 8820);
                lwc1(20, r.u32(v0) + 8824);
                mtc1(1, r.u32(a0));
                movS(14, 21);
                cvtSW(1, 1);
                mulS(23, 0, 1);
                movS(15, 20);
                movS(12, 23);
                PES6_CALL(kPointBearing, 0xC55CC8);
                // 1. the bearings of the marked man to the goal-line point's two posts
                andi(s3, v0, 0xFFFF);
                move(a0, s1);
                luiOri(v0, kPostZ);
                mtc1(13, r.u32(v0));
                mtc1(22, 0);
                movS(12, 23);
                PES6_CALL(kAngleTo, 0xC55CE8);
                lhu(a0, marked() + kAimHeading);
                move(a1, v0);
                PES6_CALL(kHeadingDistance, 0xC55CF4);
                andi(s2, v0, 0xFFFF);
                move(a0, s1);
                luiOri(v0, 0xC5128000);
                mtc1(13, r.u32(v0));
                movS(12, 23);
                PES6_CALL(kAngleTo, 0xC55D10);
                lhu(a0, marked() + kAimHeading);
                move(a1, v0);
                PES6_CALL(kHeadingDistance, 0xC55D1C);
                andi(a0, v0, 0xFFFF);
                andi(v1, s2, 0xFFFF);
                slti(v0, v1, 56);
                if (r(v0) == 0)
                {
                    andi(v0, a0, 0xFFFF);
                    slti(at, v0, 45);
                    if (r(at) != 0)
                    {
                        // aiming at one post: the push in z is -160
                        lui(v0, 0xC320);
                        mtc1(22, r.u32(v0));
                        lhu(a1, keeper() + kHeading);
                        return turnTowardKeeperHeading();
                    }
                }
                andi(v0, a0, 0xFFFF);
                slti(v0, v0, 56);
                if (r(v0) == 0)
                {
                    slti(at, v1, 45);
                    if (r(at) != 0)
                    {
                        // aiming at the other post: +160
                        lui(v0, 0x4320);
                        mtc1(22, r.u32(v0));
                        return headingOfKeeper();
                    }
                }
                lw(v0, keeper() + kWord11C);
                lui(at, 0x90);
                ori(at, at, 1);
                sltu(at, v0, at);
                if (r(at) != 0)
                {
                    lhu(a0, keeper() + kHeading);
                    // the marked man's +0x120 gap
                    lhu(a1, marked() + kGap120);
                    PES6_CALL(kHeadingDistance, 0xC56360);
                    andi(v0, v0, 0xFFFF);
                    slti(at, v0, 97);
                    if (r(at) == 0)
                    {
                        r.u64(v0, 0);
                        PES6_BACK(0xC56370, 0xC55DA0);
                        return turnDecision();
                    }
                    // the two men run forward by the tick byte 0x5926EC: are they 5 m or more apart?
                    lui(v0, 0x59);
                    lbu(v0, r.u32(v0) + 9964);
                    lwc1(2, keeper() + kPosX);
                    mtc1(4, 0);
                    lwc1(6, keeper() + kVelX);
                    lwc1(0, marked() + kPosX);
                    lwc1(1, marked() + kVelX);
                    lwc1(3, keeper() + kVelZ);
                    mtc1(5, r.u32(v0));
                    adda(4, 2);
                    cvtSW(5, 5);
                    madd(2, 6, 5);
                    adda(4, 0);
                    madd(0, 1, 5);
                    subS(0, 2, 0);
                    cvtWS(0, 0);
                    mfc1(v0, 0);
                    lwc1(2, keeper() + kPosZ);
                    lwc1(0, marked() + kPosZ);
                    lwc1(1, marked() + kVelZ);
                    adda(4, 2);
                    madd(2, 3, 5);
                    adda(4, 0);
                    madd(0, 1, 5);
                    subS(0, 2, 0);
                    cvtWS(0, 0);
                    mfc1(v1, 0);
                    r.mult(v0, v0, v0);
                    lui(at, 0x19);
                    r.maddu(v0, v1, v1);
                    slt(at, v0, at);
                    if (r(at) == 0)
                    {
                        li(v0, 1);
                        PES6_BACK(0xC563FC, 0xC55DA0);
                        return turnDecision();
                    }
                    r.u64(v0, 0);
                    PES6_BACK(0xC56404, 0xC55DA0);
                    return turnDecision();
                }
                r.u64(v0, 0);
                return turnDecision();
            }

            // 0xC55DA0: v0 = 1: the marked man's heading is turned toward the bearing by at most 512 first
            Flow turnDecision()
            {
                if (r(v0) != 0)
                {
                    lhu(v0, keeper() + kHeading);
                    move(a1, s3);
                    li(a2, 512);
                    addiu(v0, v0, 32767);
                    addiu(v0, v0, 1);
                    andi(a0, v0, 0xFFFF);
                    PES6_CALL(kTurnToward, 0xC55DBC);
                    andi(s3, v0, 0xFFFF);
                }
                return headingOfKeeper();
            }

            // 0xC55DC8
            Flow headingOfKeeper()
            {
                lhu(a1, keeper() + kHeading);
                return turnTowardKeeperHeading();
            }

            // 0xC55DCC: s3 = the bearing turned toward the keeper's heading by at most 15872
            Flow turnTowardKeeperHeading()
            {
                move(a0, s3);
                li(a2, 15872);
                PES6_CALL(kTurnToward, 0xC55DD0);
                // 2. the push distance s2 from the rating
                lbu(a2, keeper() + kSquadTeam);
                andi(s3, v0, 0xFFFF);
                lui(a0, 0x59);
                lbu(v1, keeper() + kSquadSlot);
                addiu(a0, a0, 10624);
                li(a1, 40);
                squadRow(a2, v1, v0, a0);
                lbu(v0, r.u32(v0) + 129);
                andi(a0, v0, 0x7F);
                PES6_CALL(kRescaleRating, 0xC55E24);
                lhu(a1, keeper() + kHeading);
                sll(v1, v0, 3);
                addu(v0, v1, v0);
                move(a0, s3);
                addiu(s2, v0, 3072); // 9 * rating + 3072 (delay slot of the call)
                PES6_CALL(kHeadingDistance, 0xC55E3C);
                andi(a0, v0, 0xFFFF);
                sll(v1, a0, 1);
                lui(v0, 0x6666);
                addu(v1, v1, a0);
                ori(v0, v0, 0x6667);
                sll(v1, v1, 2); // 12 * the gap
                r.mult(0, v0, v1);
                srl(a0, v1, 31);
                mfhi(v1);
                li(v0, 128);
                sra(v1, v1, 2);
                addu(v1, v1, a0);
                subu(v0, v0, v1); // 128 - 1.2 * the gap
                r.mult(v0, s2, v0);
                sra(s2, v0, 7);
                if (int32_t(r.u32(v0)) < 0)
                {
                    addiu(v0, v0, 127);
                    sra(s2, v0, 7);
                }
                slti(at, s2, 3073);
                if (r(at) == 0)
                    li(s2, 3072);
                // the ball forecast's distance to the goal line
                lui(v0, 0x59);
                lh(v1, keeper() + kGoalDirection);
                lbu(a1, r.u32(v0) + 9953); // 0x5926E1
                mtc1(1, 0);
                loadBall(a0);
                mtc1(3, r.u32(v1));
                luiOri(v0, kOwnGoalLineX);
                mtc1(2, r.u32(v0));
                cvtSW(3, 3);
                sll(v0, a1, 2);
                addu(v0, v0, a0);
                lwc1(0, r.u32(v0) + kBallPredictedX);
                adda(1, 0);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                msub(2, 2, 3);
                subS(0, 0, 1);
                mula(0, 0);
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[2])); // madd.s in the delay slot
                PES6_CALL(kSqrt, 0xC55EEC);
                cvtWS(0, 0);
                mfc1(v1, 0);
                slti(v0, v1, 512);
                move(s6, v1);
                if (r(v0) == 0)
                    addiu(v1, v1, -384);
                slt(at, v1, s2);
                if (r(at) != 0)
                    move(s2, v1);
                lhu(a1, keeper() + kHeading);
                move(a0, s4);
                PES6_CALL(kHeadingDistance, 0xC55F24);
                andi(v0, v0, 0xFFFF);
                addiu(v1, v0, 384);
                sra(v0, v1, 2);
                if (int32_t(r.u32(v1)) < 0)
                {
                    addiu(v0, v1, 3);
                    sra(v0, v0, 2);
                }
                andi(v0, v0, 0xFFFF);
                r.mult(v0, s2, v0);
                sra(s2, v0, 7);
                if (int32_t(r.u32(v0)) < 0)
                {
                    addiu(v0, v0, 127);
                    sra(s2, v0, 7);
                }
                // his own distance s5 to the goal-line point
                cvtWS(0, 23);
                move(a0, s0);
                mfc1(a1, 0);
                r.u64(a2, 0);
                PES6_CALL(kDistanceSqToPoint, 0xC55F68);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0xC55F9C);
                cvtWS(0, 0);
                lw(v0, keeper() + kBallProximity);
                mfc1(s5, 0);
                sltiu(at, v0, 2048);
                if (r(at) != 0)
                    return deepGuard();
                return widthByRole();
            }

            // 0xC55FBC: the guard for a ball deep in his own end near the posts: when every test passes s2 becomes
            // 1.5 * s2; any failed test goes straight on to 0xC560F0
            Flow deepGuard()
            {
                lui(v1, 0x59);
                lh(a0, keeper() + kGoalDirection);
                lbu(a1, r.u32(v1) + 9956); // 0x5926E4
                loadBall(v0);
                mtc1(2, r.u32(a0));
                luiOri(v1, kDeepLineX);
                mtc1(0, r.u32(v1));
                cvtSW(2, 2);
                sll(v1, a1, 2);
                addu(v1, v1, v0);
                lwc1(1, r.u32(v1) + kBallPredictedX);
                mulS(1, 2, 1);
                if (!lt(1, 0))
                    return widthByRole();
                lwc1(0, r.u32(v1) + kBallPredictedZ);
                cvtWS(0, 0);
                mfc1(v1, 0);
                if (int32_t(r.u32(v1)) <= 0)
                    negu(v1, v1);
                mtc1(0, r.u32(v1));
                cvtSW(1, 0);
                luiOri(v1, kPostZ);
                mtc1(0, r.u32(v1));
                if (!lt(1, 0))
                    return widthByRole();
                lbu(a1, keeper() + kByte5C);
                li(v1, 4352);
                lw(a2, marked() + kRunFlag);
                sll(a0, a1, 1);
                addu(a0, a0, a1);
                sll(a0, a0, 2);
                subu(v1, v1, a0);
                slt(at, v1, a2);
                if (r(at) == 0)
                    return widthByRole();
                lhu(a1, keeper() + kPointAheadHeading);
                lhu(a0, r.u32(v0) + kBallHeading);
                PES6_CALL(kHeadingDistance, 0xC56068);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 112);
                if (r(v0) != 0)
                    return widthByRole();
                lw(v0, keeper() + kRunFlag);
                slti(v0, v0, 2048);
                if (r(v0) == 0)
                {
                    lhu(a1, keeper() + kHeadingB);
                    lhu(a0, keeper() + kPointAheadHeading);
                    PES6_CALL(kHeadingDistance, 0xC56094);
                    andi(v0, v0, 0xFFFF);
                    slti(at, v0, 17);
                    if (r(at) == 0)
                        return widthByRole();
                }
                lhu(a0, keeper() + kPointAheadHeading);
                move(a1, s4);
                PES6_CALL(kHeadingDistance, 0xC560B0);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 120);
                if (r(v0) != 0)
                    return widthByRole();
                sll(v1, s2, 4);
                lui(v0, 0x6666);
                subu(v1, v1, s2); // 15 * s2
                ori(v0, v0, 0x6667);
                divideV1By10(s2);
                return widthByRole();
            }

            // 0xC560F0: x1.2 / x0.8 by the byte +0x1FD, at least 0.9 of s5, then the checks against the opposing men
            Flow widthByRole()
            {
                lbu(v1, keeper() + kByte1FD);
                li(v0, 2);
                if (r(v1) == r(v0))
                {
                    sll(v1, s2, 1);
                    lui(v0, 0x6666);
                    addu(v1, v1, s2);
                    ori(v0, v0, 0x6667);
                    sll(v1, v1, 2); // 12 * s2
                    divideV1By10(s2);
                    PES6_BACK(0xC56430, 0xC5612C);
                }
                else if (r(v1) == 0)
                {
                    lui(v0, 0x6666);
                    sll(v1, s2, 3);
                    ori(v0, v0, 0x6667);
                    divideV1By10(s2); // 8 * s2 / 10
                }
                return atLeastNearGoal();
            }

            // 0xC5612C: s2 at least 0.9 * s5; the distance from the goal-line point to the stored last point (s1)
            Flow atLeastNearGoal()
            {
                sll(v1, s5, 4);
                lui(v0, 0x51EB);
                subu(a0, v1, s5);
                ori(v0, v0, 0x851F);
                sll(v1, a0, 2);
                subu(v1, v1, a0);
                sll(v1, v1, 1); // 90 * s5
                r.mult(0, v0, v1);
                srl(v1, v1, 31);
                mfhi(v0);
                sra(v0, v0, 5);
                addu(v0, v0, v1);
                slt(at, s2, v0);
                if (r(at) != 0)
                    move(s2, v0);
                mtc1(0, 0);
                subS(1, 23, 21);
                subS(0, 0, 20);
                mula(0, 0);
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
                PES6_CALL(kSqrt, 0xC56180);
                lbu(v1, keeper() + kSide);
                lui(v0, 0x59);
                addiu(v0, v0, 7933); // 0x591EFD
                cvtWS(0, 0);
                addu(v0, v0, v1);
                lbu(v0, r.u32(v0));
                mfc1(s1, 0);
                if (r(v0) != 0)
                {
                    loadBall(v0);
                    return flaggedLimit();
                }
                return boundPush();
            }

            // 0xC56438: the side's flag is set: limit s2 to the stored point's distance s1 - 288 when the headings agree
            Flow flaggedLimit()
            {
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, keeper() + kHeading);
                PES6_CALL(kHeadingDistance, 0xC5643C);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 65);
                if (r(at) != 0)
                {
                    PES6_BACK(0xC5644C, 0xC561AC);
                    return boundPush();
                }
                lhu(v0, keeper() + kHeading);
                move(a1, s4);
                addiu(v0, v0, 32767);
                addiu(v0, v0, 1);
                andi(a0, v0, 0xFFFF);
                PES6_CALL(kHeadingDistance, 0xC56464);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 33);
                if (r(at) == 0)
                {
                    PES6_BACK(0xC56474, 0xC561AC);
                    return boundPush();
                }
                slt(at, s2, s1);
                if (r(at) == 0)
                {
                    PES6_BACK(0xC56480, 0xC561AC);
                    return boundPush();
                }
                slti(at, s1, 289);
                if (r(at) != 0)
                {
                    PES6_BACK(0xC5648C, 0xC561AC);
                    return boundPush();
                }
                slti(at, s1, 4608);
                if (r(at) == 0)
                {
                    PES6_BACK(0xC56498, 0xC561AC);
                    return boundPush();
                }
                addiu(s2, s1, -288);
                PES6_BACK(0xC564A0, 0xC561AC);
                return boundPush();
            }

            // 0xC561AC: s2 at most s5 + 640 (2.5 m) and at most 3840, then who is nearest of the other side
            Flow boundPush()
            {
                addiu(v0, s5, 640);
                slt(at, v0, s2);
                if (r(at) != 0)
                    move(s2, v0);
                slti(at, s2, 3841);
                if (r(at) != 0)
                {
                    PES6_BACK(0xC564AC, 0xC561C4);
                }
                else
                {
                    li(s2, 3840);
                    PES6_BACK(0xC564B4, 0xC561C4);
                }
                return opposingSelection();
            }

            // 0xC561C4: the other side's pair near the goal-line point (0x987A80), refreshed when the first man differs
            // from the ranked man (0x987BF0)
            Flow opposingSelection()
            {
                lh(a0, keeper() + kGoalDirection);
                lui(v0, 0xC652);
                ori(v1, v0, 0x6400);
                r.u64(a1, 0);
                lbu(v0, keeper() + kSide);
                mtc1(0, r.u32(v1));
                mtc1(13, 0);
                mtc1(1, r.u32(a0));
                cvtSW(1, 1);
                xori(v0, v0, 1);
                andi(a0, v0, 0xFF);
                mulS(12, 0, 1);
                PES6_CALL(kSelectSideNearPoint, 0xC561F4);
                lbu(a0, keeper() + kSide);
                lui(v1, 0x59);
                lui(v0, 0x59);
                addiu(v1, v1, 7759);
                addiu(v0, v0, 7763);
                xori(a1, a0, 1);
                sll(a0, a1, 1);
                addu(v1, v1, a0);
                addu(v0, v0, a0);
                lbu(v1, r.u32(v1));
                lbu(v0, r.u32(v0));
                if (r(v1) == r(v0))
                {
                    andi(a0, a1, 0xFF);
                    r.u64(a2, 0);
                    move(a1, s0);
                    PES6_CALL(kSelectEligiblePair, 0xC564C0);
                    lbu(a0, keeper() + kSide);
                    lui(v1, 0x59);
                    lui(v0, 0x59);
                    addiu(v1, v1, 7759);
                    addiu(v0, v0, 7763);
                    xori(a0, a0, 1);
                    sll(a0, a0, 1);
                    addu(v1, v1, a0);
                    addu(v0, v0, a0);
                    lbu(v1, r.u32(v1));
                    lbu(v0, r.u32(v0));
                    if (r(v1) == r(v0))
                    {
                        PES6_BACK(0xC564F4, 0xC56254);
                        return controlledScale();
                    }
                    lui(v0, 0x6666);
                    sll(v1, s2, 3);
                    ori(v0, v0, 0x6667);
                    divideV1By10(s2);
                    PES6_BACK(0xC5651C, 0xC56254);
                    return controlledScale();
                }
                lui(v0, 0x6666);
                sll(v1, s2, 3);
                ori(v0, v0, 0x6667);
                divideV1By10(s2); // 0.8 * s2: the nearest of the other side are not the eligible pair
                return controlledScale();
            }

            // 0xC56254: a human pad against a weak CPU level: s2 halved; then the point
            Flow controlledScale()
            {
                lbu(v1, keeper() + kControlled);
                li(v0, 1);
                if (r(v1) == r(v0))
                {
                    lui(v0, 0x59);
                    lbu(v0, r.u32(v0) + 7100); // 0x591BBC
                    slti(at, v0, 2);
                    if (r(at) != 0)
                    {
                        sll(v1, s2, 2);
                        lui(v0, 0x6666);
                        addu(v1, v1, s2);
                        ori(v0, v0, 0x6667);
                        divideV1By10(s2); // 0.5 * s2
                    }
                }
                mtc1(0, r.u32(s2));
                luiOri(v0, kMinPushF);
                cvtSW(1, 0);
                mtc1(0, r.u32(v0));
                if (lt(1, 0))
                    li(s2, 939);
                slt(at, s6, s2);
                if (r(at) != 0)
                    move(s2, s6);
                // 3. the point = goal-line point + (cos, sin)(s3) * s2
                move(a0, s3);
                move(a1, s2);
                PES6_CALL(kCosineScaled, 0xC562DC);
                mtc1(0, r.u32(v0));
                move(a0, s3);
                move(a1, s2);
                cvtSW(0, 0);
                loadBall(v0);
                addS(0, 23, 0);
                swc1(r.u32(v0) + kKeeperPointX, 0);
                PES6_CALL(kScaledSine, 0xC562FC);
                mtc1(0, r.u32(v0));
                lui(v1, 0x4651);
                loadBall(a0);
                ori(v1, v1, 0x6400);
                cvtSW(0, 0);
                addS(0, 22, 0);
                swc1(r.u32(a0) + kKeeperPointZ, 0);
                // x clamped to +-13401
                loadBall(a0);
                mtc1(0, r.u32(v1));
                lwc1(1, r.u32(a0) + kKeeperPointX);
                const bool tooFarPositive = !le(1, 0);
                addiu(v1, a0, 5204);
                if (tooFarPositive)
                {
                    swc1(r.u32(v1), 0);
                    PES6_BACK(0xC56524, 0xC56338);
                }
                loadBall(a0);
                luiOri(v1, kClampXNeg);
                mtc1(0, r.u32(v1));
                lwc1(1, r.u32(a0) + kKeeperPointX);
                const bool tooFarNegative = lt(1, 0);
                addiu(v1, a0, 5204);
                if (tooFarNegative)
                {
                    swc1(r.u32(v1), 0);
                    PES6_BACK(0xC5652C, 0xC56358);
                }
                return Flow::Leave;
            }

            // 0xC561AC is reached by backward branches from the flag checks and by the fall-through
        };

        Result ballPlanPoint(Guest &g)
        {
            Frame frame{g, 112, 96, 5, 2};
            if (!frame.enter())
                return Result::Declined;
            BallPlanPoint point(g);
            if (point.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC552E0);
        }

        Result markedPlayerPoint(Guest &g)
        {
            Frame frame{g, 144, 128, 7, 4};
            if (!frame.enter())
                return Result::Declined;
            MarkedPlayerPoint point(g);
            if (point.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC56560);
        }
    }

    void addKeeper9Rewrites()
    {
        Rewrite a{.name = "Pes6Keeper_PointFromBallPlan", .group = "k9x", .addr = 0xC549E0, .run = ballPlanPoint,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        a.image = "game";
        a.wholeRam = true;
        // excluded: never called in the two reference matches, so not verified (15/12)
        // add(a);
        (void)a;

        Rewrite b{.name = "Pes6Keeper_PointNearMarkedPlayer", .group = "k9x", .addr = 0xC55C50, .run = markedPlayerPoint,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        b.image = "game";
        b.wholeRam = true;
        add(b);
    }
}

#undef PES6_CALL
#undef PES6_BACK
