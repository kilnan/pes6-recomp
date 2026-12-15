// Two helpers of the goalkeeper's point logic (game.ovl), group "k10x":
//   0x9D8100  Pes6Keeper_CheckPointAgainstFirstMan: the check against the opposing first man that the keeper step's tail
//             (game_keeper.cpp, "pointRecordCheck") runs on the refreshed keeper point; 0 = no, the point and target
//             are put back
//   0xA2A010  Pes6Ai_EstimateApproachOffset: the advance used by the keeper point chooser 0xC567F0 (game_keeper3.cpp,
//             "closeDown") when he closes down the opposing first man
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), the "coarse" heading
// distance 0x9B30B0 is in 1/256 of a turn (value * 360 / 256 degrees); distances are in 1/256 of a metre (value / 256
// m), squared distances in the same unit squared; floats are pitch units (1/256 m) too; hex offsets. Both functions are
// resumable: every call goes through the table with its own original call site (PES6_CALL), every taken backward
// branch of the original is a PES6_BACK (32 cycles and a possible stop) with the original resume label. All registers
// (including the 128-bit halves, kept by the 64-bit setters), HI/LO, the FPU registers, the accumulator and FCR31 are
// left as the original leaves them, because the callees read the arguments and the later code can see the scratch
// registers. Both leave through the one epilogue (ra, s0-s7 [and s8], f20/f21 from the frame).
//
// ---- 0xA2A010 Pes6Ai_EstimateApproachOffset(p = the keeper, q = the opposing first man, step) -> advance ------------
// How far (in 1/256 m, from 64 = 0.25 m up to 4096 = 16 m) the keeper may advance towards q before it would be
// pointless. The advance is searched by walking a probe point out along a heading in steps of `step`:
//   1. the heading s0: the bearing (0x9B34C0) from the ball's current point to the middle of the keeper's own goal line
//      (x = -13465 * his direction, z = 0). When that heading is 120 coarse units (169 degrees) or more away from his
//      own heading word (+0x10C) and q's heading to him (+0x120, against the +0x128 table entry of q's id) is too, there
//      is nothing to estimate: the answer is 64. Otherwise, when his +0x118 heading is within 112 coarse units of his
//      heading word, the heading is first turned towards the ball's heading (0x9B32D0, by at most 4096 units = 22.5 degrees)
//      when that is within 65 coarse units (91 degrees) of it; when his +0x118 heading is further away, q's own +0x2A heading.
//   2. the start: s6 = 0 when somebody is on the ball (0x591E4C), else the distance from q to the point where the ball
//      will be met (+0x1454 / +0x145C), divided by 28, plus 8 (ticks); the pace s7 = q's +0x1C (at least 5120) / 256.
//   3. the probe at distance s1 (starts at 64, grows by `step`) is the base (q's position when somebody is on the
//      ball, else the ball's meeting point) plus (cos, sin)(heading) * s1. The loop ends at once when the probe is more
//      than 56 coarse units (79 degrees) off the keeper's +0x118 heading. Past the tick byte 0x5926E4 a probe that is off the
//      pitch (|x| over 52.6 m or |z| over 33.6 m) or within 16 m of the own goal-line middle is judged by its squared
//      distance to the keeper (0x9B33A0) against 2048 * t^2 + 65536; any other probe by his distance (sqrt, 0x1CD9E0)
//      against pace * t + 96 (t = s6 + elapsed ticks, 0x5926DE per round): when the keeper gets there in time the loop
//      ends. The ticks run until 64 frames (0x2AE670) are used up.
//   4. the answer is s1, at most 4096.
// (The negative-pace branch after `bgez s5` is unreachable: s5 is raised to 5120 first.)
//
// ---- 0x9D8100 Pes6Keeper_CheckPointAgainstFirstMan(p = the keeper, q = the opposing first man, d2) -> 0 / 1 ------------
// d2 is the keeper's squared distance to the refreshed point. 1 = "the keeper takes this point": the call may also have
// changed the keeper's class (+0x16 / +0x18) or plan state (+0x1A) or started the loose-ball control. The decision:
//   1. the keeper who cannot handle the ball (+0x4C = 0) and is the player on the ball: class 65, answer 1.
//   2. the side band test 0x98F0C0 does not hold him, the ball (tick 0x5926EC) is behind -52.6 m and less than 3.67 m
//      across: the ball intervention 0xA26180 may answer 1.
//   3. ball action 2 (the ball flag +0x70) with his +0x1C word under 3072 (12 m): 0. The ball already behind -52.72 m
//      (at tick 0): 0. Somebody on the ball and the team's switch table (0x591E67) empty: 0.
//   4. already holding (+0x1A = 10 or 65), or his point is in the deep box (-36.1 m, |z| under 20.16 m) with him moving
//      to within 1.5 m of it by the tick byte 0x5926EC: hold (class 65 through 0xA01560, else the loose-ball control).
//   5. "interested": the keeper cannot handle the ball, or 0xC1ECD0 says so, or the ball at tick 0x5926E4 is within
//      36.1 m of the goal line; none: 0. Not interested after the forecasts: the ball in 16 ticks inside the box in front
//      of the goal: 0. The paired word 0xAA3540 at 8 m or more, ball action 2, or +0x90 bit 0: 0.
//   6. the keeper within 2 m of the point (d2 under 0x40000): hold. Otherwise both men's arrival estimates (0xAB4370),
//      their squared distances to the ball in 16 ticks (0x9B33A0), the time lead, the opposing man's reach (0xAA33C0)
//      and the headings (0x9B30B0) set a flag; the last-touch rule (0xA09950) is awaited with backward branches.
//   7. flagged and the keeper cannot handle the ball with somebody on it: compare the ball's forecast with a threshold
//      from the squad record (+0x8C: -96 * (148 + (+0x8C >> 2)) / 183), heading and offset tests, the arrival gap, and the
//      opposing man's +0x1C word (1665); the answers: class 13 (a tackle, answer 1), 0xAF6840, or the hold.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    void addKeeper10Rewrites();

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

        // The frame: ra, the saved s registers (128 bit each; s8 as the ninth when there are nine) and the saved float
        // registers (f20 upward, 4 bytes each from sp + 0).
        struct Frame
        {
            Guest &g;
            uint32_t size, raOffset;
            int saved, floats;

            static int regOf(int i) { return i == 8 ? s8 : s0 + i; }

            bool enter() const
            {
                const uint32_t sp = g.sp() - size;
                if ((sp & 15) || !Guest::isPlainRam(sp, size))
                    return false;
                SET_GPR_S32(g.ctx(), spr, int32_t(sp));
                g.write64(sp + raOffset, g.reg64(ra));
                for (int i = saved - 1; i >= 0; --i)
                    g.write128(sp + raOffset - 16 * (saved - i), g.reg128(regOf(i)));
                for (int i = floats - 1; i >= 0; --i)
                    g.write(sp + 4 * i, g.fpr(20 + i));
                return true;
            }

            Result restoreAndReturn(uint32_t jrPc) const
            {
                auto *c = g.ctx();
                const uint32_t sp = g.sp();
                SET_GPR_U64(c, ra, g.read<uint64_t>(sp + raOffset));
                for (int i = floats - 1; i >= 0; --i)
                    c->f[20 + i] = g.read<float>(sp + 4 * i);
                for (int i = saved - 1; i >= 0; --i)
                    SET_GPR_VEC(c, regOf(i), g.read<__m128i>(sp + raOffset - 16 * (saved - i)));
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
            Next,    // go on with the next step
            Leave,   // the call is over: the epilogue
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
            Hold,    // 0x9D8100 only: go to the hold at 0x9D89B8
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees ------------------------------------------------------------------------------------------------
        constexpr uint32_t kFramesToTicks = 0x2AE670;      // frames -> ticks (not random)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;    // Pes6Heading_DistanceCoarse(a, b)
        constexpr uint32_t kTurnToward = 0x9B32D0;         // Pes6Heading_TurnToward(current, target, step)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;  // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kAngleTo = 0x9B3480;            // Pes6Player_AngleTo(player, x = f12, z = f13)
        constexpr uint32_t kPointBearing = 0x9B34C0;       // Pes6Math_PointBearing((f12, f13) -> (f14, f15))
        constexpr uint32_t kSqrt = 0x1CD9E0;               // sqrt(f12) -> f0
        constexpr uint32_t kCosineScaled = 0xBBB990;       // Pes6Math_CosineScaled(angle, radius)
        constexpr uint32_t kScaledSine = 0xBBB9C0;         // Pes6Math_ScaledSine(angle, radius)
        constexpr uint32_t kTestSideSpeedBand = 0x98F0C0;  // Pes6Player_TestSideSpeedBand(player, side)
        constexpr uint32_t kTryBallIntervention = 0xA26180; // Pes6Player_TryBallIntervention(player, heading)
        constexpr uint32_t kCommitHold = 0xA01560;         // (player): starts the held pose after +0x1A = 65, role unnamed
        constexpr uint32_t kIsFirstManStuck = 0xC1ECD0;    // (player): 1 = keep the ball in mind, role unnamed
        constexpr uint32_t kReadPairedWord = 0xAA3540;     // Pes6Match_ReadPairedPlayerWord(player)
        constexpr uint32_t kIndexedRow = 0xAB4370;         // Pes6Match_IndexedRowUpdate(player): the arrival estimate
        constexpr uint32_t kRunForward = 0xAA33C0;         // (player, ticks): the player's reach after the ticks, role unnamed
        constexpr uint32_t kRunnerAvoidHeading = 0xAA3740; // Pes6Ai_RunnerAvoidHeading(player, heading, window)
        constexpr uint32_t kOctantWord = 0x99E430;         // Pes6Math_OctantWordFromBearing(heading)
        constexpr uint32_t kTryControlLooseBall = 0xB17570; // Pes6Player_TryControlLooseBall(player)
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950; // Pes6Match_LastTouchIsOpponent(player)
        constexpr uint32_t kBallResolve = 0xAF6840;        // (player): 1 = it took the ball, role unnamed

        // ---- the keeper record (s4) and the opposing man's record (s3) ----------------------------------------------
        constexpr uint32_t kId = 0x00;                 // u8
        constexpr uint32_t kSlot = 0x11;               // u8 slot in his squad (840 bytes per record)
        constexpr uint32_t kTeam = 0x12;               // u8 squad (26880 bytes per squad)
        constexpr uint32_t kSide = 0x13;               // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;      // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;              // u8
        constexpr uint32_t kClassStep = 0x18;          // u16
        constexpr uint32_t kPlanState = 0x1A;          // u16 (10 / 65 = holding)
        constexpr uint32_t kPace = 0x1C;               // s32
        constexpr uint32_t kAimHeading = 0x26;         // u16
        constexpr uint32_t kHeadingB = 0x28;           // u16
        constexpr uint32_t kHeading = 0x2A;            // u16
        constexpr uint32_t kCanHandle = 0x4C;          // u8
        constexpr uint32_t kActWord = 0x90;            // u32, bit 0
        constexpr uint32_t kPointAheadHeading = 0xA8;  // u16
        constexpr uint32_t kPosX = 0xE0, kPosZ = 0xE8; // floats
        constexpr uint32_t kVelX = 0xF0, kVelZ = 0xF8; // floats per tick
        constexpr uint32_t kHeadingWord = 0x10C;       // u16
        constexpr uint32_t kHeadingWord118 = 0x118;    // u16
        constexpr uint32_t kOpponentHeading = 0x120;   // u16 (on the opposing man: his heading to the keeper)
        constexpr uint32_t kHeadingTable = 0x128;      // u16[id]

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallHeading = 0x58;          // u16
        constexpr uint32_t kBallActFlag = 0x70;          // u8
        constexpr uint32_t kBallPredictedX = 0x47C;      // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;      // float[tick]
        constexpr uint32_t kBallPredictedX224 = 0x7FC;   // float: the forecast x 224 ticks after the first
        constexpr uint32_t kKeeperPointX = 0x1454, kKeeperPointZ = 0x145C;

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kOnBallId = 0x591E4C;         // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kTeamSwitchTable = 0x591E67;  // u8[team]
        constexpr uint32_t kLastResult = 0x591E7C;       // u32 the loose-ball control's last answer
        constexpr uint32_t kTickByteDE = 0x5926DE;       // u8
        constexpr uint32_t kTickByteDF = 0x5926DF;       // u8
        constexpr uint32_t kTickByteE1 = 0x5926E1;       // u8
        constexpr uint32_t kTickByteE4 = 0x5926E4;       // u8 index into the ball forecast
        constexpr uint32_t kTickByteEC = 0x5926EC;       // u8 ticks the two men are run forward

        // float constants as bit patterns (the original builds them with lui + ori)
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;   // -13465.0 = -52.6 m
        constexpr uint32_t kPitchEndX = 0x46526400;      //  13465.0 =  52.6 m
        constexpr uint32_t kPitchSideZ = 0x46086400;     //   8601.0 =  33.6 m
        constexpr uint32_t kBallGoneLineX = 0xC652E400;  // -13497.0 = -52.72 m
        constexpr uint32_t kDeepLineX = 0xC6106400;      //  -9241.0 = -36.1 m
        constexpr uint32_t kDeepLineXPos = 0x46106400;   //   9241.0
        constexpr uint32_t kBoxHalfWidth = 0x45A14000;   //   5160.0 =  20.16 m
        constexpr uint32_t kGoalPostZ = 0x446AC000;      //    939.0 =   3.67 m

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
            void negu(int rd, int rt) { r.s32(rd, 0u - r.u32(rt)); }
            void mfhi(int rd) { r.u64(rd, c->hi); }
            void lbu(int rd, uint32_t addr) { r.u64(rd, u8(addr)); }
            void lhu(int rd, uint32_t addr) { r.u64(rd, u16(addr)); }
            void lh(int rd, uint32_t addr) { r.s32(rd, uint32_t(int32_t(s16(addr)))); }
            void lw(int rd, uint32_t addr) { r.s32(rd, u32(addr)); }
            void sb(uint32_t addr, int rt) { g.write<uint8_t>(addr, uint8_t(r.u32(rt))); }
            void sh(uint32_t addr, int rt) { g.write<uint16_t>(addr, uint16_t(r.u32(rt))); }
            void sw(uint32_t addr, int rt) { g.write<uint32_t>(addr, r.u32(rt)); }
            // `lui reg,hi; ori reg,reg,lo`: a float constant in a register
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            // `lw rd,-32252(gp)`: the ball object
            void loadBall(int rd) { lw(rd, r.u32(gp) + uint32_t(kBallObjectPtr)); }
            // `blezl reg ... negu reg,reg`: reg = -reg when it is not positive (32-bit), else untouched
            void absOwn(int reg)
            {
                if (int32_t(r.u32(reg)) <= 0)
                    negu(reg, reg);
            }
            // `blezl raw ... negu abs,raw` with `move abs,raw` after the delay slot: abs = |raw|
            void absInto(int raw, int abs)
            {
                if (int32_t(r.u32(raw)) <= 0)
                    negu(abs, raw);
                else
                    move(abs, raw);
            }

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
            void addS(int fd, int fs, int ft) { c->f[fd] = FPU_ADD_S(c->f[fs], c->f[ft]); }
            void subS(int fd, int fs, int ft) { c->f[fd] = FPU_SUB_S(c->f[fs], c->f[ft]); }
            void mulS(int fd, int fs, int ft) { c->f[fd] = FPU_MUL_S(c->f[fs], c->f[ft]); }
            void movS(int fd, int fs) { c->f[fd] = FPU_MOV_S(c->f[fs]); }
            void adda(int fs, int ft) { FPU_SET_ACC(c, FPU_ADD_S(c->f[fs], c->f[ft])); }
            void madd(int fd, int fs, int ft) { c->f[fd] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[fs], c->f[ft])); }
            void msub(int fd, int fs, int ft) { c->f[fd] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[fs], c->f[ft])); }
            bool lt(int fa, int fb) { return r.compare(FPU_C_OLT_S(c->f[fa], c->f[fb])); }
            bool le(int fa, int fb) { return r.compare(FPU_C_OLE_S(c->f[fa], c->f[fb])); }

            // `lwc1/lui..; trunc.w.s f0; mfc1 reg; |reg|; mtc1 f0; cvt.s.w fOut,f0`: the float in f0 as a whole number, its
            // magnitude as a float in fOut (f0 ends as the integer bits)
            void magnitudeToFloat(int reg, int fOut)
            {
                cvtWS(0, 0);
                mfc1(reg, 0);
                absOwn(reg);
                mtc1(0, r.u32(reg));
                cvtSW(fOut, 0);
            }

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

            // team * 26880 + slot * 840 + the table base: the squad row of a player, address in tmp (105 = 15 * 7)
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
        };

        // ======================================================================================================
        // 0xA2A010 Pes6Ai_EstimateApproachOffset
        // ======================================================================================================
        struct ApproachOffset : Machine
        {
            explicit ApproachOffset(Guest &guest) : Machine(guest) {}

            uint32_t keeper() const { return r.u32(s4); }
            uint32_t opponent() const { return r.u32(s3); }

            Flow run()
            {
                // the entry: the goal-line constant in f0, 0 in f15, the arguments kept
                luiOri(v0, kOwnGoalLineX);
                mtc1(0, r.u32(v0));
                mtc1(15, 0);
                move(s8, a2);
                move(s4, a0);
                move(s3, a1);
                if (Flow f = headingToGoalLine(); f != Flow::Next)
                    return f;
                if (Flow f = turnTowardsBall(); f != Flow::Next)
                    return f;
                if (Flow f = openingOffset(); f != Flow::Next)
                    return f;
                return probeLoop();
            }

            // 0xA2A060: s0 = the bearing from the ball's current point to the middle of his own goal line (x = -13465 *
            // his direction, z = 0). Too far from his heading word AND from the heading q has to him: the answer is 64.
            Flow headingToGoalLine()
            {
                lh(v1, keeper() + kGoalDirection);
                mtc1(1, r.u32(v1));
                loadBall(a0);
                cvtSW(1, 1);
                lwc1(12, r.u32(a0) + kBallPredictedX);
                lwc1(13, r.u32(a0) + kBallPredictedZ);
                mulS(14, 0, 1);
                PES6_CALL(kPointBearing, 0xA2A078);
                lhu(a1, keeper() + kHeadingWord);
                andi(s0, v0, 0xFFFF);
                move(a0, s0);
                PES6_CALL(kHeadingDistance, 0xA2A088);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 120);
                if (r(v0) == 0)
                {
                    lbu(v0, opponent() + kId);
                    sll(v0, v0, 1);
                    addu(v0, v0, s4);
                    lhu(a1, r.u32(v0) + kHeadingTable);
                    lhu(a0, opponent() + kOpponentHeading);
                    PES6_CALL(kHeadingDistance, 0xA2A0B0);
                    andi(v0, v0, 0xFFFF);
                    slti(v0, v0, 120);
                    if (r(v0) == 0)
                    {
                        li(v0, 64);
                        return Flow::Leave;
                    }
                }
                return Flow::Next;
            }

            // 0xA2A0D0: with his +0x118 heading within 112 coarse units of his heading word the heading s0 is turned
            // towards the ball's heading when that is within 65 coarse units of it; otherwise q's own +0x2A heading.
            Flow turnTowardsBall()
            {
                lhu(a1, keeper() + kHeadingWord);
                lhu(a0, keeper() + kHeadingWord118);
                PES6_CALL(kHeadingDistance, 0xA2A0D4);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 112);
                if (r(v0) == 0)
                {
                    lhu(s0, opponent() + kHeading);
                    return Flow::Next;
                }
                loadBall(v0); // the delay slot of the likely branch
                lhu(a0, r.u32(v0) + kBallHeading);
                move(a1, s0);
                PES6_CALL(kHeadingDistance, 0xA2A3BC);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 65);
                if (r(at) == 0)
                {
                    PES6_BACK(0xA2A3CC, 0xA2A0F0);
                    return Flow::Next;
                }
                loadBall(v0);
                move(a1, s0);
                lhu(a0, r.u32(v0) + kBallHeading);
                li(a2, 4096);
                PES6_CALL(kTurnToward, 0xA2A3E0);
                andi(s0, v0, 0xFFFF);
                PES6_BACK(0xA2A3E8, 0xA2A0F0);
                return Flow::Next;
            }

            // 0xA2A0F0: s1 = 64 (the first probe). Nobody on the ball: s6 = q's distance to the ball's meeting point /
            // 28 + 8 ticks (restarting at 0xA2A104); else s6 = 0.
            Flow openingOffset()
            {
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                li(s1, 64);
                if (r(v0) != 0)
                {
                    r.u64(s6, 0);
                    return Flow::Next;
                }
                loadBall(v0);
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s3);
                PES6_CALL(kDistanceSqToPoint, 0xA2A40C);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0xA2A440);
                cvtWS(0, 0);
                luiOri(v0, 0x92492493); // the division by 28 as multiply-high
                mfc1(a0, 0);
                r.mult(0, v0, a0);
                srl(v1, a0, 31);
                mfhi(v0);
                addu(v0, v0, a0);
                sra(v0, v0, 4);
                addu(v0, v0, v1);
                addiu(s6, v0, 8);
                PES6_BACK(0xA2A478, 0xA2A104);
                return Flow::Next;
            }

            // 0xA2A3A0: the answer is s1, at most 4096.
            Flow finish()
            {
                slti(at, s1, 4097);
                if (r(at) == 0)
                    li(s1, 4096);
                move(v0, s1);
                return Flow::Leave;
            }

            // 0xA2A104..: the pace and the tick loop
            Flow probeLoop()
            {
                lw(s5, keeper() + kPace);
                slti(at, s5, 5120);
                if (r(at) != 0)
                    li(s5, 5120);
                lui(v0, 0x59);
                lbu(s2, r.u32(v0) + (kTickByteDE & 0xFFFF));
                li(a0, 64);
                PES6_CALL(kFramesToTicks, 0xA2A120);
                slt(at, s2, v0);
                if (r(at) == 0)
                    return finish();
                sra(s7, s5, 8); // pace / 256 (s5 is at least 5120: the negative branch cannot happen)
                for (;;)
                {
                    if (Flow f = probePoint(); f != Flow::Next)
                        return f;
                    if (Flow f = probeVerdict(); f != Flow::Next)
                        return f;
                    // not decided: the next, longer probe, one more round of ticks
                    lui(v0, 0x59);
                    li(a0, 64);
                    lbu(v0, r.u32(v0) + (kTickByteDE & 0xFFFF));
                    addu(s1, s1, s8);
                    addu(s2, s2, v0);
                    PES6_CALL(kFramesToTicks, 0xA2A38C);
                    slt(v0, s2, v0);
                    if (r(v0) == 0)
                        return finish();
                    PES6_BACK(0xA2A398, 0xA2A144);
                }
            }

            // 0xA2A144: the probe point (f21, f20) = base + (cos, sin)(s0) * s1: the base is q's position when somebody is
            // on the ball, else the ball's meeting point
            Flow probePoint()
            {
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                if (r(v0) != 0)
                {
                    move(a0, s0);
                    move(a1, s1);
                    PES6_CALL(kCosineScaled, 0xA2A158);
                    mtc1(1, r.u32(v0));
                    move(a0, s0);
                    lwc1(0, opponent() + kPosX);
                    move(a1, s1);
                    cvtSW(1, 1);
                    addS(21, 0, 1);
                    PES6_CALL(kScaledSine, 0xA2A174);
                    mtc1(1, r.u32(v0));
                    lwc1(0, opponent() + kPosZ);
                    cvtSW(1, 1);
                    addS(20, 0, 1);
                }
                else
                {
                    move(a0, s0);
                    move(a1, s1);
                    PES6_CALL(kCosineScaled, 0xA2A190);
                    mtc1(0, r.u32(v0));
                    move(a0, s0);
                    move(a1, s1);
                    loadBall(v0);
                    cvtSW(1, 0);
                    lwc1(0, r.u32(v0) + kKeeperPointX);
                    addS(21, 0, 1);
                    PES6_CALL(kScaledSine, 0xA2A1B0);
                    mtc1(0, r.u32(v0));
                    loadBall(v0);
                    cvtSW(1, 0);
                    lwc1(0, r.u32(v0) + kKeeperPointZ);
                    addS(20, 0, 1);
                }
                return Flow::Next;
            }

            // 0xA2A1CC: judge the probe. Next = keep advancing; Leave = the answer is final (s1).
            Flow probeVerdict()
            {
                move(a0, s4);
                movS(12, 21);
                movS(13, 20);
                PES6_CALL(kAngleTo, 0xA2A1D4);
                lhu(a1, keeper() + kHeadingWord118);
                move(a0, v0);
                PES6_CALL(kHeadingDistance, 0xA2A1E0);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 56);
                if (r(at) == 0)
                    return finish(); // behind or beside him: stop here
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                slt(v0, s2, v0);
                addu(s5, s6, s2);
                bool offPitchOrNearGoal = false;
                if (r(v0) == 0)
                    offPitchOrNearGoal = probeOffPitch();
                if (offPitchOrNearGoal)
                {
                    // 0xA2A2E0: judged by the squared distance
                    cvtWS(0, 20);
                    mfc1(a2, 0);
                    move(a0, s4);
                    PES6_CALL(kDistanceSqToPoint, 0xA2A2E8);
                    sll(v1, s5, 11);
                    r.mult(a0, s5, v1);
                    lui(v1, 1);
                    addu(v1, a0, v1);
                    sltu(at, v0, v1);
                    if (r(at) == 0)
                        return Flow::Next;
                    return finish();
                }
                // 0xA2A314: judged by his distance (sqrt) against what he can run in the time
                cvtWS(0, 21);
                mfc1(a1, 0);
                cvtWS(0, 20);
                mfc1(a2, 0);
                move(a0, s4);
                PES6_CALL(kDistanceSqToPoint, 0xA2A324);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0xA2A358);
                cvtWS(0, 0);
                mfc1(v1, 0);
                r.mult(v0, s7, s5);
                addiu(v0, v0, 96);
                slt(v0, v1, v0);
                if (r(v0) != 0)
                    return finish();
                return Flow::Next;
            }

            // 0xA2A20C: past the tick byte: true when the probe is off the pitch (|x| over 52.6 m or |z| over 33.6 m) or
            // within 16 m of the own goal-line middle (dx^2 + z^2 under 4096^2 + 1)
            bool probeOffPitch()
            {
                cvtWS(0, 21);
                mfc1(a1, 0);
                absInto(a1, v0);
                mtc1(0, r.u32(v0));
                cvtSW(1, 0);
                luiOri(v0, kPitchEndX);
                mtc1(0, r.u32(v0));
                if (!le(1, 0))
                    return true;
                cvtWS(0, 20);
                mfc1(v0, 0);
                absOwn(v0);
                mtc1(0, r.u32(v0));
                cvtSW(1, 0);
                luiOri(v0, kPitchSideZ);
                mtc1(0, r.u32(v0));
                if (!le(1, 0))
                    return true;
                lh(v1, keeper() + kGoalDirection);
                luiOri(v0, kOwnGoalLineX);
                mtc1(0, 0);
                mtc1(1, r.u32(v0));
                adda(0, 21);
                subS(0, 20, 0);
                mtc1(2, r.u32(v1));
                cvtWS(0, 0);
                cvtSW(2, 2);
                msub(1, 1, 2);
                cvtWS(1, 1);
                mfc1(v0, 1);
                mfc1(v1, 0);
                r.mult(v0, v0, v0);
                lui(at, 0x100);
                ori(at, at, 1);
                r.maddu(v0, v1, v1);
                slt(at, v0, at);
                return r(at) != 0;
            }
        };

        // ======================================================================================================
        // 0x9D8100 Pes6Keeper_CheckPointAgainstFirstMan
        // ======================================================================================================
        // The call sites of one copy of the "hold" tail (0xA01560, then the loose-ball control)
        struct HoldSites
        {
            uint32_t hold, avoid, octant, loose;
        };
        constexpr HoldSites kHoldAtDeepPoint{0x9D83F0, 0x9D89F8, 0x9D8A00, 0x9D8A10};
        constexpr HoldSites kHoldAtClosePoint{0x9D8A24, 0x9D8A40, 0x9D8A48, 0x9D8A58};
        constexpr HoldSites kHoldAtLastResort{0x9D89C0, 0x9D8A9C, 0x9D8AA4, 0x9D8AB4};

        struct FirstManCheck : Machine
        {
            explicit FirstManCheck(Guest &guest) : Machine(guest) {}

            uint32_t keeper() const { return r.u32(s4); }
            uint32_t opponent() const { return r.u32(s3); }
            void answer(uint32_t v) { r.u64(v0, v); }

            Flow run()
            {
                move(s4, a0);
                move(s3, a1);
                move(s0, a2); // the keeper's squared distance to the point
                if (Flow f = carrierWithoutControl(); f != Flow::Next)
                    return f;
                if (Flow f = interveneNearOwnGoal(); f != Flow::Next)
                    return f;
                if (Flow f = ballActionGate(); f != Flow::Next)
                    return f;
                if (Flow f = ballBehindGoalLine(); f != Flow::Next)
                    return f;
                if (Flow f = teamMayAct(); f != Flow::Next)
                    return f;
                if (Flow f = holdOrDeepPoint(); f != Flow::Next)
                    return f;
                if (Flow f = interestInTheBall(); f != Flow::Next)
                    return f;
                if (Flow f = ballComingIntoTheBox(); f != Flow::Next)
                    return f;
                if (Flow f = closeToThePoint(); f != Flow::Next)
                    return f;
                if (Flow f = arrivalFlags(); f != Flow::Next)
                    return f;
                if (Flow f = lastTouchRule(); f != Flow::Next)
                    return f;
                if (Flow f = decide(); f != Flow::Hold)
                    return f;
                return holdPosition(kHoldAtLastResort);
            }

            // 0x9D8138: the keeper who cannot handle the ball and is himself the player on it: class 65, answer 1
            Flow carrierWithoutControl()
            {
                lbu(v0, keeper() + kCanHandle);
                if (r(v0) == 0)
                {
                    lui(v0, 0x59);
                    lbu(v1, keeper() + kId);
                    lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                    if (r(v1) == r(v0))
                    {
                        li(v1, 65);
                        li(v0, 1);
                        sb(keeper() + kClass, v1);
                        sh(keeper() + kClassStep, 0);
                        return Flow::Leave;
                    }
                }
                return Flow::Next;
            }

            // 0x9D816C: the side band test 0x98F0C0 (the other side) does not hold; the ball at tick 0x5926EC is behind
            // -52.6 m (times his direction) and less than 3.67 m across: the ball intervention 0xA26180 may answer 1
            Flow interveneNearOwnGoal()
            {
                lbu(v0, keeper() + kSide);
                move(a0, s4);
                xori(v0, v0, 1);
                andi(a1, v0, 0xFF);
                PES6_CALL(kTestSideSpeedBand, 0x9D8178);
                if (r(v0) != 0)
                    return Flow::Next;
                lui(v0, 0x59);
                lh(v1, keeper() + kGoalDirection);
                lbu(a1, r.u32(v0) + (kTickByteEC & 0xFFFF));
                loadBall(a0);
                mtc1(2, r.u32(v1));
                luiOri(v0, kOwnGoalLineX);
                mtc1(0, r.u32(v0));
                cvtSW(2, 2);
                sll(v0, a1, 2);
                addu(v0, v0, a0);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                mulS(1, 2, 1);
                if (!lt(1, 0))
                    return Flow::Next;
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                magnitudeToFloat(v0, 1);
                luiOri(v0, kGoalPostZ);
                mtc1(0, r.u32(v0));
                if (!lt(1, 0))
                    return Flow::Next;
                lhu(a1, keeper() + kHeadingWord);
                move(a0, s4);
                PES6_CALL(kTryBallIntervention, 0x9D820C);
                if (r(v0) == 0)
                    return Flow::Next;
                li(v0, 1);
                return Flow::Leave;
            }

            // 0x9D8224: ball action 2 with his +0x1C word under 3072 (12 m): the answer 0 (else the checks go on, through a
            // backward branch of the original)
            Flow ballActionGate()
            {
                loadBall(v0);
                li(v1, 2);
                lbu(a0, r.u32(v0) + kBallActFlag);
                if (r(a0) == r(v1))
                {
                    lw(v1, keeper() + kPace);
                    slti(at, v1, 3072);
                    if (r(at) != 0)
                    {
                        answer(0);
                        return Flow::Leave;
                    }
                    PES6_BACK(0x9D89E4, 0x9D8238);
                }
                return Flow::Next;
            }

            // 0x9D8238: the ball's current x (tick 0) times his direction behind -52.72 m: 0
            Flow ballBehindGoalLine()
            {
                lh(a1, keeper() + kGoalDirection);
                luiOri(v1, kBallGoneLineX);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                mtc1(0, r.u32(v1));
                mtc1(2, r.u32(a1));
                cvtSW(2, 2);
                mulS(1, 2, 1);
                if (lt(1, 0))
                {
                    answer(0);
                    return Flow::Leave;
                }
                return Flow::Next;
            }

            // 0x9D8268: somebody on the ball and the team's switch table entry empty: 0
            Flow teamMayAct()
            {
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + (kOnBallId & 0xFFFF));
                if (r(v1) != 0)
                {
                    lbu(a0, keeper() + kTeam);
                    lui(v1, 0x59);
                    addiu(v1, v1, int32_t(kTeamSwitchTable & 0xFFFF));
                    addu(v1, v1, a0);
                    lbu(v1, r.u32(v1));
                    if (r(v1) == 0)
                    {
                        answer(0);
                        return Flow::Leave;
                    }
                }
                return Flow::Next;
            }

            // 0x9D829C: already holding (+0x1A = 10 or 65): the hold. Else the point (ball keeper point) is deep (direction * x
            // at or behind -36.1 m, |z| under 20.16 m): on to the interest test; else the keeper's projected position
            // (position + velocity * the tick byte 0x5926EC) within 1.5 m of the point: the hold.
            Flow holdOrDeepPoint()
            {
                lhu(a0, keeper() + kPlanState);
                li(v1, 10);
                if (r(a0) == r(v1))
                    return holdPosition(kHoldAtDeepPoint);
                li(v1, 65);
                if (r(a0) == r(v1))
                    return holdPosition(kHoldAtDeepPoint);
                mtc1(0, r.u32(a1));
                luiOri(v1, kDeepLineX);
                lwc1(5, r.u32(v0) + kKeeperPointX);
                cvtSW(1, 0);
                mulS(1, 1, 5);
                mtc1(0, r.u32(v1));
                if (le(1, 0))
                {
                    lwc1(0, r.u32(v0) + kKeeperPointZ);
                    cvtWS(0, 0);
                    mfc1(v1, 0);
                    absOwn(v1);
                    mtc1(0, r.u32(v1));
                    cvtSW(1, 0);
                    luiOri(v1, kBoxHalfWidth);
                    mtc1(0, r.u32(v1));
                    if (lt(1, 0))
                        return Flow::Next;
                }
                lui(v1, 0x59);
                lbu(a2, r.u32(v1) + (kTickByteEC & 0xFFFF));
                lwc1(3, keeper() + kVelX);
                mtc1(0, r.u32(a2));
                cvtSW(2, 0);
                lwc1(1, keeper() + kPosX);
                mtc1(0, 0);
                adda(0, 1);
                madd(0, 3, 2);
                subS(0, 0, 5);
                cvtWS(0, 0);
                mfc1(a1, 0);
                lwc1(4, keeper() + kVelZ);
                mtc1(0, r.u32(a2));
                cvtSW(3, 0);
                lwc1(2, keeper() + kPosZ);
                mtc1(1, 0);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                adda(1, 2);
                madd(1, 4, 3);
                subS(0, 1, 0);
                cvtWS(0, 0);
                mfc1(v1, 0);
                r.mult(v0, a1, a1);
                lui(at, 2);
                ori(at, at, 0x4001);
                r.maddu(v0, v1, v1);
                slt(at, v0, at);
                if (r(at) != 0)
                    return holdPosition(kHoldAtDeepPoint);
                return Flow::Next;
            }

            // 0x9D8408: s1 = "interested": he cannot handle the ball, or 0xC1ECD0 says so, or the ball at tick 0x5926E4
            // is within 36.1 m of the line; not interested: 0
            Flow interestInTheBall()
            {
                lbu(v0, keeper() + kCanHandle);
                move(s1, 0);
                if (r(v0) == 0)
                {
                    li(s1, 1);
                }
                else
                {
                    move(a0, s4);
                    PES6_CALL(kIsFirstManStuck, 0x9D8414);
                    if (r(v0) != 0)
                    {
                        li(s1, 1);
                    }
                    else
                    {
                        lui(v0, 0x59);
                        loadBall(v1);
                        lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                        sll(v0, v0, 2);
                        addu(v0, v0, v1);
                        lwc1(0, r.u32(v0) + kBallPredictedX);
                        magnitudeToFloat(v0, 1);
                        luiOri(v0, kDeepLineXPos);
                        mtc1(0, r.u32(v0));
                        if (lt(1, 0))
                            li(s1, 1);
                    }
                }
                if (r(s1) == 0)
                {
                    answer(0);
                    return Flow::Leave;
                }
                return Flow::Next;
            }

            // 0x9D8484: the keeper who can handle the ball with the ball coming (16 ticks of his velocity) into the box in
            // front of his goal (-36.1 m, |z| under 20.16 m): 0
            Flow ballComingIntoTheBox()
            {
                lbu(v0, keeper() + kCanHandle);
                move(s1, 0);
                if (r(v0) == 0)
                    return Flow::Next;
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kTickByteEC & 0xFFFF));
                lwc1(21, keeper() + kVelX);
                mtc1(0, r.u32(v0));
                cvtSW(20, 0);
                li(a0, 16);
                PES6_CALL(kFramesToTicks, 0x9D84C8);
                loadBall(a0);
                sll(a1, v0, 2);
                lh(v1, keeper() + kGoalDirection);
                luiOri(v0, kDeepLineX);
                mtc1(0, r.u32(v0));
                mtc1(2, 0);
                addu(v0, a1, a0);
                lwc1(3, r.u32(v0) + kBallPredictedX);
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                adda(2, 3);
                madd(2, 21, 20);
                mulS(1, 1, 2);
                if (!le(1, 0))
                    return Flow::Next;
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kTickByteEC & 0xFFFF));
                lwc1(21, keeper() + kVelZ);
                mtc1(0, r.u32(v0));
                cvtSW(20, 0);
                li(a0, 16);
                PES6_CALL(kFramesToTicks, 0x9D8550);
                sll(v1, v0, 2);
                loadBall(v0);
                mtc1(0, 0);
                addu(v0, v1, v0);
                lwc1(1, r.u32(v0) + kBallPredictedZ);
                adda(0, 1);
                madd(0, 21, 20);
                cvtWS(0, 0);
                mfc1(v0, 0);
                absOwn(v0);
                mtc1(0, r.u32(v0));
                cvtSW(1, 0);
                luiOri(v0, kBoxHalfWidth);
                mtc1(0, r.u32(v0));
                if (le(1, 0))
                {
                    answer(0);
                    return Flow::Leave;
                }
                return Flow::Next;
            }

            // 0x9D85B0: the paired word (0xAA3540) at 8 m squared or more, ball action 2, or +0x90 bit 0: 0. The keeper
            // within 2 m of the point (the squared distance a2 under 0x40000): the hold.
            Flow closeToThePoint()
            {
                move(a0, s4);
                PES6_CALL(kReadPairedWord, 0x9D85B0);
                lui(at, 0x40);
                slt(at, v0, at);
                if (r(at) == 0)
                {
                    answer(0);
                    return Flow::Leave;
                }
                loadBall(v1);
                li(v0, 2);
                lbu(v1, r.u32(v1) + kBallActFlag);
                if (r(v1) == r(v0))
                {
                    answer(0);
                    return Flow::Leave;
                }
                lw(v0, keeper() + kActWord);
                andi(v0, v0, 1);
                if (r(v0) != 0)
                {
                    answer(0);
                    return Flow::Leave;
                }
                lui(v0, 4);
                slt(v0, s0, v0);
                if (r(v0) != 0)
                {
                    li(v0, 65);
                    return holdPosition(kHoldAtClosePoint);
                }
                return Flow::Next;
            }

            // 0x9D85FC: both men's arrival estimates (s5 keeper, s6 opponent), their squared distances to the ball 16 ticks
            // ahead (s7 keeper, v0 opponent). When the keeper is within 3 m of it and the opponent arrives no more than
            // 2 * 0x5926DF ticks later, s1 = 1 (the first flag).
            Flow arrivalFlags()
            {
                li(a0, 16);
                PES6_CALL(kFramesToTicks, 0x9D85FC);
                move(s2, v0);
                move(a0, s4);
                PES6_CALL(kIndexedRow, 0x9D8608);
                move(s5, v0);
                move(a0, s3);
                PES6_CALL(kIndexedRow, 0x9D8614);
                move(s6, v0);
                sll(s0, s2, 2);
                loadBall(v0);
                addu(v0, s0, v0);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s4);
                PES6_CALL(kDistanceSqToPoint, 0x9D8644);
                move(s7, v0);
                loadBall(v0);
                addu(v0, s0, v0);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s3);
                PES6_CALL(kDistanceSqToPoint, 0x9D8670);
                lui(at, 9);
                slt(at, s7, at);
                if (r(at) == 0)
                    return Flow::Next;
                // 0x9D8688
                lui(v0, 0x59);
                subu(v1, s6, s5);
                lbu(v0, r.u32(v0) + (kTickByteDF & 0xFFFF));
                sll(v0, v0, 1);
                slt(at, v0, v1);
                if (r(at) == 0)
                    li(s1, 1);
                // 0x9D86A8: nobody on the ball: the opponent's reach after the ticks (0xAA33C0) and the ball at tick 0x5926E4
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                if (r(v0) == 0)
                {
                    move(a1, s2);
                    move(a0, s4);
                    PES6_CALL(kRunForward, 0x9D86BC);
                    move(s2, v0);
                    loadBall(v1);
                    lui(v0, 0x59);
                    lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                    sll(v0, v0, 2);
                    addu(v0, v0, v1);
                    lwc1(0, r.u32(v0) + kBallPredictedX);
                    magnitudeToFloat(v0, 1);
                    luiOri(v0, kDeepLineXPos);
                    mtc1(0, r.u32(v0));
                    subS(0, 1, 0);
                    cvtWS(0, 0);
                    mfc1(v0, 0);
                    slti(at, v0, 257);
                    if (r(at) != 0)
                    {
                        move(a0, s4);
                        PES6_CALL(kIsFirstManStuck, 0x9D872C);
                        if (r(v0) != 0)
                        {
                            li(s1, 1);
                        }
                        else
                        {
                            lwc1(0, keeper() + kPosZ);
                            magnitudeToFloat(v0, 1);
                            luiOri(v0, kBoxHalfWidth);
                            mtc1(0, r.u32(v0));
                            if (!le(1, 0))
                            {
                                li(s1, 1);
                            }
                            else
                            {
                                lh(v1, keeper() + kGoalDirection);
                                luiOri(v0, kDeepLineX);
                                lwc1(1, keeper() + kPosX);
                                mtc1(0, r.u32(v0));
                                mtc1(2, r.u32(v1));
                                cvtSW(2, 2);
                                mulS(1, 2, 1);
                                if (!le(1, 0))
                                {
                                    li(s1, 1);
                                }
                                else
                                {
                                    lui(at, 4);
                                    slt(at, s2, at);
                                    if (r(at) != 0)
                                        li(s1, 1);
                                }
                            }
                        }
                    }
                }
                // 0x9D87C0: a keeper who cannot handle the ball is flagged; the +0xA8 heading far (41 coarse units or more)
                // from his aim heading clears the flag
                lbu(v0, keeper() + kCanHandle);
                if (r(v0) == 0)
                    li(s1, 1);
                lhu(a1, keeper() + kAimHeading);
                lhu(a0, keeper() + kPointAheadHeading);
                PES6_CALL(kHeadingDistance, 0x9D87D4);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 41);
                if (r(at) == 0)
                    r.u64(s1, 0);
                return Flow::Next;
            }

            // 0x9D87F0: somebody on the ball: the last-touch rule 0xA09950 is awaited (both outcomes loop back to 0x9D8800,
            // the second also clears the flag)
            Flow lastTouchRule()
            {
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                if (r(v0) != 0)
                {
                    move(a0, s4);
                    PES6_CALL(kLastTouchIsOpponent, 0x9D8A68);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0x9D8A70, 0x9D8800);
                    }
                    else
                    {
                        r.u64(s1, 0);
                        PES6_BACK(0x9D8A78, 0x9D8800);
                    }
                }
                return Flow::Next;
            }

            // 0x9D8800: not flagged: 0. A keeper who cannot handle the ball with somebody on it takes the ball's forecast, a
            // squad threshold, headings and the arrival gap into account (Hold = the hold at 0x9D89B8)
            Flow decide()
            {
                if (r(s1) == 0)
                {
                    answer(0);
                    return Flow::Leave;
                }
                lbu(v0, keeper() + kCanHandle);
                if (r(v0) != 0)
                    return Flow::Hold;
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kOnBallId & 0xFFFF));
                if (r(v0) == 0)
                    return Flow::Hold;
                // the threshold: -96 * (148 + reach byte (+0x8C of his squad row) / 4) / 183 as a float
                lbu(a2, keeper() + kTeam);
                lui(a1, 0x59);
                lui(v0, 0xB30F);
                lbu(a0, keeper() + kSlot);
                addiu(a1, a1, int32_t(kSquadTable & 0xFFFF));
                ori(v0, v0, 0x6353);
                squadRow(a2, a0, v1, a1);
                lbu(v1, r.u32(v1) + 0x8C);
                r.u64(v1, r(v1) << (32 + 24));
                r.u64(v1, r(v1) >> (32 + 26));
                addiu(a0, v1, 148);
                sll(v1, a0, 2);
                subu(v1, a0, v1);
                sll(a1, v1, 5);
                r.mult(0, v0, a1);
                srl(a0, a1, 31);
                mfhi(v1);
                loadBall(v0);
                addu(v1, v1, a1);
                sra(v1, v1, 7);
                addu(v1, v1, a0);
                mtc1(1, r.u32(v1));
                addu(v0, s0, v0);
                lwc1(0, r.u32(v0) + kBallPredictedX224);
                cvtSW(1, 1);
                if (le(0, 1))
                    return Flow::Hold;
                lhu(a1, opponent() + kAimHeading);
                lhu(a0, keeper() + kAimHeading);
                PES6_CALL(kHeadingDistance, 0x9D88C8);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 33);
                if (r(at) != 0)
                    return Flow::Hold;
                lhu(a0, keeper() + kHeadingB);
                loadBall(s1);
                li(a1, 256);
                PES6_CALL(kCosineScaled, 0x9D88E8);
                lh(v1, keeper() + kGoalDirection);
                mtc1(0, r.u32(v0));
                addu(a0, s0, s1);
                luiOri(v0, kDeepLineX);
                cvtSW(3, 0);
                lwc1(2, r.u32(a0) + kBallPredictedX);
                mtc1(1, r.u32(v1));
                mtc1(0, r.u32(v0));
                cvtSW(1, 1);
                addS(2, 2, 3);
                mulS(1, 1, 2);
                if (le(1, 0))
                {
                    lwc1(0, r.u32(a0) + kBallPredictedZ);
                    magnitudeToFloat(v0, 1);
                    luiOri(v0, kBoxHalfWidth);
                    mtc1(0, r.u32(v0));
                    if (le(1, 0))
                        return Flow::Hold;
                }
                // 0x9D8970: the arrival gap against 2 * 0x5926E1 ticks
                subu(v1, s5, s6);
                absOwn(v1);
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kTickByteE1 & 0xFFFF));
                sll(v0, v0, 1);
                slt(at, v0, v1);
                if (r(at) != 0)
                    return Flow::Hold;
                lw(v0, opponent() + kPace);
                slti(at, v0, 1665);
                if (r(at) != 0)
                {
                    move(a0, s4);
                    PES6_CALL(kBallResolve, 0x9D8A80);
                    if (r(v0) != 0)
                    {
                        li(v0, 1);
                        return Flow::Leave;
                    }
                    PES6_BACK(0x9D8A88, 0x9D89A4);
                }
                // 0x9D89A4: class 13 (step 0): the keeper tackles, answer 1
                li(v1, 13);
                li(v0, 1);
                sb(keeper() + kClass, v1);
                sh(keeper() + kClassStep, 0);
                return Flow::Leave;
            }

            // The hold (class 65 through 0xA01560); when that does not take, the loose-ball control: 0xAA3740 (the runner's
            // avoid heading from +0x26 within a 16-unit window), its octant word 0x99E430 (stored at 0x591E7C) and
            // 0xB17570, whose answer is ours. Three copies in the original, each with its own call sites.
            Flow holdPosition(const HoldSites &sites)
            {
                li(v0, 65);
                move(a0, s4);
                sh(keeper() + kPlanState, v0);
                PES6_CALL(kCommitHold, sites.hold);
                if (r(v0) != 0)
                {
                    li(v0, 1);
                    return Flow::Leave;
                }
                lhu(a1, keeper() + kAimHeading);
                move(a0, s4);
                lui(a2, 0x10);
                PES6_CALL(kRunnerAvoidHeading, sites.avoid);
                andi(a0, v0, 0xFFFF);
                PES6_CALL(kOctantWord, sites.octant);
                lui(v1, 0x59);
                move(a0, s4);
                sw(r.u32(v1) + (kLastResult & 0xFFFF), v0);
                PES6_CALL(kTryControlLooseBall, sites.loose);
                return Flow::Leave;
            }
        };

        Result approachOffset(Guest &g)
        {
            Frame frame{g, 176, 160, 9, 2};
            if (!frame.enter())
                return Result::Declined;
            ApproachOffset estimate(g);
            if (estimate.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xA2A4B0);
        }

        Result checkPointAgainstFirstMan(Guest &g)
        {
            Frame frame{g, 160, 144, 8, 2};
            if (!frame.enter())
                return Result::Declined;
            FirstManCheck check(g);
            if (check.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9D8AE8);
        }
    }

    void addKeeper10Rewrites()
    {
        Rewrite a{.name = "Pes6Keeper_CheckPointAgainstFirstMan", .group = "k10x", .addr = 0x9D8100, .run = checkPointAgainstFirstMan,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
        a.image = "game";
        a.wholeRam = true;
        add(a);

        Rewrite b{.name = "Pes6Ai_EstimateApproachOffset", .group = "k10x", .addr = 0xA2A010, .run = approachOffset,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
        b.image = "game";
        b.wholeRam = true;
        add(b);
    }
}

#undef PES6_CALL
#undef PES6_BACK
