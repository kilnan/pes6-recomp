// How a player without the ball decides to intervene, 0xA26180 (game.ovl): Pes6Player_TryBallIntervention(player, hint).
//
// The AI of a field player who is not on the ball calls it (with a heading hint in a1) to find out whether he should go
// for the ball now. It returns 1 when it started an action and 0 when he should do nothing: a tackle (action class 13,
// sub-state 7 / 12 / 16), a clearance or a block (class 10, sub-state 7 / 16), a slide marked with 0xA5BA90, or an
// intervention posted at a target point through the common tail 0xA25190 (the point goes into the ball object, +0x1454 /
// +0x145C). Every path ends in a return, so the call has no side effect other than those actions; it reads a lot of the
// match state: the ball forecast (x / y / z for each tick), the side's two selected men (0x591E4F), the opposing selected
// man and the player's own "bearing to / squared distance to every player" caches (+0x128 / +0x158).
//
// How it decides (the numbered steps are the methods below; headings are u16 with 0x10000 = a full turn, "gap" is the
// coarse heading distance 0x9B30B0 in 1/256 turn, distances 1/256 m, squared in the same unit squared):
//   0-2  gates: the ball must be in play (or last touched by an opponent); the opposing selected man must not already be
//        in line with the ball (four heading gaps); not out of reach (0xB17430); the cheap intervention 0xA28610 may take
//        it at once; a ball more than 2.4 m up is not for him.
//   3-5  s0 = how far the ball will be from his own goal line in 16 frames. With nobody on the ball a man kept by the CPU
//        tries the slide tackle 0xAEA150, and a ball rolling at his goal mouth is cleared (class 10). A CPU-kept man
//        holds back while the ball action code is low.
//   5b-8 s2 = the opposing selected man. Near his own goal a pad man (reach by attribute +0x8C) or a CPU-kept man may
//        ask the sliding selector 0xAE93B0. A far man who is not one of the side's two selected men does nothing; s1 =
//        his partner, the other selected man; a partner already tackling next to him leaves it to the partner.
//   9-11 the ball 17 frames ahead (s3 bearing, s8 distance): rolling into his own goal mouth he may slide in (class 13)
//        unless the goalkeeper is in line; a partner nearer than the opposing man and in line with the ball leaves it to
//        the partner.
//   12-17 s3 = the heading the opposing man will play the ball in (by his action class); contested or loose ball (s5);
//        distance gates (2.4 m / 3.1 m); the opposing man must be in an action class that plays the ball; the ball 5 and
//        10 frames ahead against his kick line; who is nearest.
//   18-19 the opposing man in line: block it (class 10 sub-state 7); else the point on his kick line 8 frames ahead
//        (f21 / f20) and the distance to it.
//   20   a loose ball is posted at that point at once. Otherwise, with the ball in line with the kick (gap under 50 / 96
//        and fast enough) the partner may be sent instead (0xA25190), or the committed challenge starts (24-28); not in
//        line: the point, a heading for the tackle (21-22: dice, the ball 8 frames ahead, sideways or 0.7 of his time to
//        the ball along the kick heading) and the tackle itself (23, 0xA278A0: class 13, sub-state 7 / 12).
//   24-28 the committed challenge: his own goalkeeper covering the ball means 0; a run plan (0xA9E080), the contact point
//        of motion 733 (0x9B36C0) and its distance to the target, checks of the heading and of how far the opposing man
//        is; a slide mode 2 / 4 (0xA5BA90) or the block test (animation of the partner's motion, 727 / 733 / 729, mirror
//        flag from the far goal) and the finish (28): body heading turned toward the aim, speed limited, class 13.
//
// Conventions: hex offsets; the function is resumable: every call goes through the table with its own original call site
// (PES6_CALL) and every backward branch of the original, taken, is a PES6_BACK with the original resume label (the
// ladder of the original jumps back a lot: to the normal ladder 0xA263A4, to the partner check 0xA269DC, ...). All
// registers (including the 128-bit halves, kept by the 64-bit setters), HI / LO / HI1 / LO1, the FPU registers and FCR31
// are left as the original leaves them, because the callees read the arguments and the game's later code can see the
// scratch registers; the lines marked "footprint" only serve that. The stack slots (sp+176 .. sp+364: sums kept across
// calls) are written as the original writes them, with the 128-bit stores of the original.
//
// Not written, because it cannot run in the original: the unsigned-to-float conversions after `bltz` of a value that is
// never negative (a zero-extended byte at 0xA27164, the ballTime kept under 0x190001 at 0xA27604, the truncated square
// root at 0xA2838C).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        using game::kMatchPlayers;
        using game::kMatchPlayerSize;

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
            // div rs, rt (both small and positive here): LO = quotient, HI = remainder
            void divide(uint32_t dividend, uint32_t divisor)
            {
                c->lo = uint64_t(int64_t(int32_t(dividend) / int32_t(divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend) % int32_t(divisor)));
            }
            // divu rs, rt
            void divideUnsigned(uint32_t dividend, uint32_t divisor)
            {
                if (divisor == 0)
                {
                    c->lo = ~0ull;
                    c->hi = uint64_t(int64_t(int32_t(dividend)));
                    return;
                }
                c->lo = uint64_t(int64_t(int32_t(dividend / divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend % divisor)));
            }
            // mult rd, rs, rt (rd = 0: HI / LO only), signed 32 bit
            void mult(int rd, uint32_t a, uint32_t b)
            {
                const int64_t p = int64_t(int32_t(a)) * int64_t(int32_t(b));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                if (rd)
                    s32(rd, uint32_t(int32_t(p)));
            }
        };

        // The 368-byte frame: ra at +160, s8..s0 (128 bit each) below it, f21 / f20 at +4 / +0.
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

        // What a step of the decision tells the call to do next.
        enum class Flow
        {
            Next,    // nothing decided here: go on with the next step
            Leave,   // the call is over (v0 = 0 / 1 is set): the epilogue
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)
        // go on only while the step says Next
#define PES6_TRY(step) do { const Flow flow_ = (step); if (flow_ != Flow::Next) return flow_; } while (0)

        // ---- callees (names from docs/function_names.tsv where there is one, else the role they play here) ---------
        constexpr uint32_t kHeadingGapCoarse = 0x9B30B0;    // Pes6Heading_DistanceCoarse(a, b): 1/256 of a turn, 0..128
        constexpr uint32_t kHeadingGap = 0x9B3070;          // Pes6Heading_Distance(a, b): the shorter way, 0..0x8000
        constexpr uint32_t kHeadingTurnToward = 0x9B32D0;   // Pes6Heading_TurnToward(from, to, at most step)
        constexpr uint32_t kAngleTo = 0x9B3480;             // Pes6Player_AngleTo(player, x, z) (floats f12 / f13)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;   // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kSampleContactPoint = 0x9B36C0;  // Pes6Motion_SampleContactPoint(player, motion, time, point, mirror)
        constexpr uint32_t kFramesToTicks = 0x2AE670;       // frames -> ticks (a table at 0x5926DC; not random)
        constexpr uint32_t kRescaleRating = 0x288670;       // Pes6Attribute_Rescale(attr & 0x7F, scale)
        constexpr uint32_t kRandomBelow = 0xBBB8C0;         // Pes6Random_Below(n)
        constexpr uint32_t kRollPercent = 0xBBB780;         // Pes6Random_RollPercentBelow(percent)
        constexpr uint32_t kScaledSine = 0xBBB9C0;          // Pes6Math_ScaledSine(angle, scale)
        constexpr uint32_t kScaledCosine = 0xBBB990;        // Pes6Math_CosineScaled(angle, scale)
        constexpr uint32_t kSqrtOfFloat = 0x1CD9E0;         // sqrt of f12 (result in f0 and v0)
        constexpr uint32_t kMinS32 = 0xA13E50;              // Pes6_MinS32(a, b)
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950; // Pes6Match_LastTouchIsOpponent(player)
        constexpr uint32_t kIsBallOutOfReach = 0xB17430;    // Pes6Player_IsBallOutOfReach(player)
        constexpr uint32_t kQuickIntervention = 0xA28610;   // the first, cheap intervention try (role from its use)
        constexpr uint32_t kTrySlideTackle = 0xAEA150;      // Pes6Player_TrySlideTackle(player)
        constexpr uint32_t kControlStatus = 0x997D60;       // Pes6Player_GetControlStatus(player): 0 / 1 / 2
        constexpr uint32_t kPickActionCode = 0xAB38D0;      // Pes6Player_PickActionCode(player)
        constexpr uint32_t kOwnGoalDistanceSq = 0xA9B980;   // Pes6Player_GetOwnGoalDistanceSquared(player)
        constexpr uint32_t kPairedPlayerWord = 0xAA3540;    // Pes6Match_ReadPairedPlayerWord(player)
        constexpr uint32_t kBallAtFeet = 0xA1C2A0;          // (player, ticks, 0x40000): non-zero = the ball cannot be reached (role from use)
        constexpr uint32_t kSlidingSelector = 0xAE93B0;     // the class 68 selector (docs/GAME_PLAYERS.md): (player, 1, 1)
        constexpr uint32_t kOwnKeeperId = 0xAFBAB0;         // Pes6Util_ByteBelowTwelveGivesOne: id below 12 -> 1, else 12
        constexpr uint32_t kFarGoalBearing = 0xA9C660;      // Pes6Player_GetFarGoalBearing(player)
        constexpr uint32_t kNearestEligiblePair = 0x987BF0; // Pes6Ai_SelectNearestEligiblePair(side, player, 0)
        constexpr uint32_t kIsKeeperOrCloser = 0x9C4460;    // (player, 1): non-zero = see the caller (role from use)
        constexpr uint32_t kSwitchMotion = 0x209A00;        // Pes6Anim_SwitchMotion(info, motion, mode)
        constexpr uint32_t kCommitMotion = 0x207390;        // Pes6Anim_CommitMotion(info, 8)
        constexpr uint32_t kReachPlan = 0xA9E080;           // (player, heading, aimHeading, speed, 48 / 64, 0): the run plan of a slide
        constexpr uint32_t kPostIntervention = 0xA25190;    // (player, opponent, ...): the common tail that posts the action
        constexpr uint32_t kMarkSliding = 0xA5BA90;         // (player, 2 / 4): sets the sliding mode of the player
        constexpr uint32_t kHeadingOrBlockTest = 0xA20DC0;  // (player, a1, a2, a3, 1): a yes / no on the heading

        // ---- player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------------------------
        constexpr uint32_t kId = 0x00;
        constexpr uint32_t kInfo = 0x04;               // u32 pointer to the info / motion record
        constexpr uint32_t kRole = 0x10;               // u8 formation role (0 = goalkeeper)
        constexpr uint32_t kSlot = 0x11;               // u8 squad slot
        constexpr uint32_t kTeam = 0x12;               // u8 squad team
        constexpr uint32_t kSide = 0x13;               // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;      // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;              // u8 the action class (10 = clearance, 13 = tackle, ...)
        constexpr uint32_t kSubState = 0x18;           // u16 the action's sub-state
        constexpr uint32_t kSpeed = 0x1C;              // s32 speed in 1/256 unit per tick
        constexpr uint32_t kControlState = 0x24;       // u8 0 = on a pad, 1 = kept by the CPU, 2 = handed back
        constexpr uint32_t kHeading = 0x26;            // u16 where the body faces
        constexpr uint32_t kMoveDir = 0x28;            // u16 the direction of travel
        constexpr uint32_t kHeading2C = 0x2C;          // u16
        constexpr uint32_t kHeadingIntoGoal = 0x30;    // u16
        constexpr uint32_t kHeading38 = 0x38;          // u16 (the body turn / 16)
        constexpr uint32_t kTargetId = 0x48;           // u8 the opponent he goes for
        constexpr uint32_t kByte4A = 0x4A;
        constexpr uint32_t kByte4D = 0x4D;
        constexpr uint32_t kByte4E = 0x4E;
        constexpr uint32_t kHeldTicks = 0x5C;          // u8
        constexpr uint32_t kByte60 = 0x60;             // u8
        constexpr uint32_t kByte66 = 0x66;             // u8
        constexpr uint32_t kWord90 = 0x90;             // u32 (also read as a u16: the opponent's kick heading, class 9)
        constexpr uint32_t kWord94 = 0x94;             // u32 (also a u16 heading, a signed int when he is in sub-state 2 / 3)
        constexpr uint32_t kWord98 = 0x98;
        constexpr uint32_t kWord9C = 0x9C;
        constexpr uint32_t kWordA8 = 0xA8;
        constexpr uint32_t kApproachHeading = 0x10C;   // u16 heading of his approach to the ball
        constexpr uint32_t kBallTime = 0x110;          // u32 (a time / distance of his approach, 512 .. 2048 ..)
        constexpr uint32_t kBallRange = 0x114;         // u32
        constexpr uint32_t kHeading118 = 0x118;        // u16
        constexpr uint32_t kBearingTo = 0x128;         // u16[id]: the bearing from him to player id
        constexpr uint32_t kDistanceSqTo = 0x158;      // u32[id]: the squared distance from him to player id
        constexpr uint32_t kHeading228 = 0x228;        // u16 the predicted kick heading in class 8 / 6 / 5

        // ---- the ball object (*(gp - 32252)) ---------------------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallSpeed = 0x50;          // s32
        constexpr uint32_t kBallHeading = 0x58;        // u16
        constexpr uint32_t kBallState = 0x84;          // u16 (11 = in play)
        constexpr uint32_t kBallForecastX = 0x47C;     // float[tick]: where the ball will be, along the pitch
        constexpr uint32_t kBallForecastY = 0x7FC;     // float[tick]: its height (more negative = higher)
        constexpr uint32_t kBallForecastZ = 0xB7C;     // float[tick]: across the pitch
        constexpr uint32_t kBallInPlay = 11;

        // ---- globals -------------------------------------------------------------------------------------------------
        constexpr uint32_t kHolder = 0x591E4C;         // u8 the player on the ball (0 = nobody)
        constexpr uint32_t kSelectedPair = 0x591E4F;   // u8[2 * side + 0 / 1]: the side's two selected men
        constexpr uint32_t kLastToucher = 0x591E19;    // u8 id of the last toucher (255 = nobody)
        constexpr uint32_t kBallActionCode = 0x591BBC; // u8
        constexpr uint32_t kKickPointX = 0x591E6C;     // float
        constexpr uint32_t kKickPointZ = 0x591E74;     // float
        constexpr uint32_t kPlayClock = 0x5926D8;     // float: a tick count the dice compare with
        constexpr uint32_t kTicks2 = 0x5926DE, kTicks4 = 0x5926E0, kTicks8 = 0x5926E4, kTicks16 = 0x5926EC, kTicks30 = 0x5926FA;
        constexpr uint32_t kSquadTable = 0x592980;     // + 26880 * team + 840 * slot
        constexpr uint32_t kTicksPerSecondF = 0x591BEC; // float

        // Mostly the same value as the gates of the original name them: metres = value / 256, degrees = value * 360 / 65536.
        constexpr uint32_t kGapInLine = 33;            // coarse gap (1/256 turn): 46 degrees
        constexpr uint32_t kGapBearingMatch = 17;      // 24 degrees
        constexpr uint32_t kGapSame = 33;

        struct Intervene
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            uint32_t gap = 0; // the last heading gap

            explicit Intervene(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            // ---- readers -----------------------------------------------------------------------------------------
            uint32_t me() const { return r.u32(s4); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
            uint8_t u8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint16_t u16(uint32_t addr) const { return g.read<uint16_t>(addr); }
            uint32_t u32(uint32_t addr) const { return g.read<uint32_t>(addr); }
            float f32(uint32_t addr) const { return g.read<float>(addr); }
            uint32_t side() const { return u8(me() + kSide); }
            uint32_t holder() const { return u8(kHolder); }
            // s2 and s1 hold two other players' records for most of the call: the opposing selected man (the last
            // toucher when the ball is loose) and his own partner, the side's other selected man
            uint32_t opponent() const { return r.u32(s2); }
            uint32_t partner() const { return r.u32(s1); }

            // lbu / lhu / lh / lw / lwu into a register
            void ldB(int reg, uint32_t addr) { r.u64(reg, u8(addr)); }
            void ldH(int reg, uint32_t addr) { r.u64(reg, u16(addr)); }
            void ldSH(int reg, uint32_t addr) { r.s32(reg, uint32_t(int32_t(int16_t(u16(addr))))); }
            void ldW(int reg, uint32_t addr) { r.s32(reg, u32(addr)); }
            void ldWU(int reg, uint32_t addr) { r.u64(reg, u32(addr)); }

            // mtc1 / mfc1: the raw bits between a GPR and an FPU register
            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }
            uint32_t fromFpu(int n) const
            {
                uint32_t bits;
                std::memcpy(&bits, &c->f[n], sizeof(bits));
                return bits;
            }
            // cvt.s.w fd, fs: the integer in fs as a float
            void cvtSW(int fd, int fs) { c->f[fd] = FPU_CVT_S_W(int32_t(fromFpu(fs))); }
            // trunc.w.s fd, fs (PS2: truncation toward zero, saturating)
            void truncWS(int fd, int fs) { toFpu(fd, uint32_t(FPU_CVT_W_S(c->f[fs]))); }

            // The record of the player with this id: 255 is "nobody" and has no record of its own (record 1), else
            // id % 23; the division leaves quotient / remainder in LO / HI (not for 255).
            uint32_t recordOfId(uint32_t id)
            {
                if (id == 255)
                    return kMatchPlayers + kMatchPlayerSize;
                r.divide(id, 23);
                return kMatchPlayers + (id % 23) * kMatchPlayerSize;
            }

            // jal 0x9B30B0 (a, b): the coarse heading gap; leaves v0 = gap & 0xFFFF (the andi after the call)
            Flow headingGap(uint32_t site, uint64_t a, uint64_t b)
            {
                r.u64(a0, a);
                r.u64(a1, b);
                PES6_CALL(kHeadingGapCoarse, site);
                gap = uint32_t(r(v0) & 0xFFFF);
                r.u64(v0, gap);
                return Flow::Next;
            }
            // slti at, v0, limit
            bool gapBelow(uint32_t limit)
            {
                r.u64(at, gap < limit);
                return r(at) != 0;
            }
            // slti v0, v0, limit
            bool gapBelowV0(uint32_t limit)
            {
                r.u64(v0, gap < limit);
                return r(v0) != 0;
            }

            Flow leaveWith(uint32_t value)
            {
                r.u64(v0, value);
                return Flow::Leave;
            }

            // ================================================================================================
            // Step 0 (0xA26180..). The ball must be in play (state 11); a ball that is not is only his business when the
            // last touch was an opponent's (0xA09950 = 1).
            Flow ballIsLive()
            {
                r.s32(v0, kBallInPlay);
                r.u64(s7, r(a1)); // s7 = the heading hint the caller passes
                r.u64(v1, u16(ball() + kBallState));
                r.u64(s4, r(a0)); // s4 = this player
                if (r(v1) != r(v0))
                {
                    PES6_CALL(kLastTouchIsOpponent, 0xA262B8);
                    r.s32(v1, 1);
                    if (r(v0) != r(v1))
                        return leaveWith(0);
                    PES6_BACK(0xA262C4, 0xA261CC);
                }
                return Flow::Next;
            }

            // Step 1 (0xA261CC). The opposing side's selected man is already in line with the ball: the ball's heading, his
            // approach heading, his bearing to that man and the two men's travel directions all agree within 46 / 24 / 46
            // degrees, and the approach and the +0x118 heading agree too. Then there is nothing to do (0).
            Flow opposingManInLine()
            {
                const uint32_t b = ball();
                const uint32_t opp = recordOfId(u8(kSelectedPair + 2 * (side() ^ 1)));
                r.s32(v0, b);
                r.s32(v1, kMatchPlayers); // footprint of the record lookup
                r.s32(s0, opp);
                const uint32_t self = me();
                PES6_TRY(headingGap(0xA26220, u16(b + kBallHeading), u16(self + kApproachHeading)));
                if (!gapBelow(kGapInLine))
                    return Flow::Next;
                PES6_TRY(headingGap(0xA26248, u16(self + kApproachHeading), u16(self + kBearingTo + 2 * u8(opp + kId))));
                if (!gapBelow(kGapBearingMatch))
                    return Flow::Next;
                PES6_TRY(headingGap(0xA26264, u16(self + kMoveDir), u16(opp + kMoveDir)));
                if (!gapBelow(kGapSame))
                    return Flow::Next;
                PES6_TRY(headingGap(0xA26280, u16(self + kApproachHeading), u16(self + kHeading118)));
                if (!gapBelow(kGapSame))
                    return Flow::Next;
                return leaveWith(0);
            }

            // Step 2 (0xA262A0). A ball out of reach (0xB17430) is not his; the cheap intervention (0xA28610) may take it
            // at once (1); a ball more than 2.4 m above the ground (y <= -624) is not for his feet or head.
            Flow ballWithinReach()
            {
                r.u64(a0, r(s4));
                PES6_CALL(kIsBallOutOfReach, 0xA262A0);
                if (r(v0) != 0)
                    return leaveWith(0);
                r.u64(a0, r(s4));
                PES6_CALL(kQuickIntervention, 0xA262D4);
                if (r(v0) != 0)
                    return leaveWith(1);
                ldW(a1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v0, 0xC41C0000u); // -624.0
                toFpu(0, r.u32(v0));
                c->f[1] = f32(r.u32(a1) + kBallForecastY);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return leaveWith(0);
                return Flow::Next;
            }

            // Step 3 (0xA26300). s0 = how far from his own goal line (along the pitch) the ball will be in 16 frames,
            // |x + 13465 * direction| in 1/256 m, as an integer (x is truncated after the sum).
            void ballDistanceFromOwnGoalLine()
            {
                const uint32_t b = r.u32(a1);
                ldSH(a0, me() + kGoalDirection);
                r.s32(v0, 0xC6520000u);
                r.u64(v1, r(v0) | 0x6400); // -13465.0f
                ldB(v0, kTicks16);
                toFpu(0, 0);
                toFpu(2, r.u32(v1));
                toFpu(1, r.u32(a0));
                cvtSW(3, 1); // f3 = the direction as a float
                r.s32(v0, (r.u32(v0) << 2) + b);
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                c->f_acc = FPU_ADD_S(c->f[0], c->f[1]); // adda.s
                c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3])); // msub.s: x + 13465 * direction
                truncWS(0, 0);
                r.s32(s0, fromFpu(0));
                if (r.s(s0) <= 0)
                    r.s32(s0, 0u - r.u32(s0));
            }

            // Step 4 (0xA2634C). Nobody on the ball (0x591E4C = 0). A man kept by the CPU first tries the slide tackle
            // 0xAEA150 (1 = he slides). Then the goal-mouth clearance below is tried when he is kept by the CPU, or the ball
            // will be less than 1 m (s0 < 256) from his goal line, or he is not in control (0x997D60 = 0), or he is in class
            // 15; any other man goes on with the normal ladder (Next).
            Flow nobodyOnTheBall()
            {
                const uint32_t self = me();
                r.u64(v0, holder());
                if (r(v0) != 0)
                    return Flow::Next;
                ldB(v0, self + kControlState);
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(kTrySlideTackle, 0xA2661C);
                    if (r(v0) != 0)
                        return leaveWith(1);
                    PES6_BACK(0xA26624, 0xA2636C);
                }
                bool goalMouth = false;
                ldB(v0, self + kControlState);
                if (r(v0) != 0)
                    goalMouth = true;
                else
                {
                    r.u64(v0, r.s(s0) < 256);
                    if (r(v0) != 0)
                        goalMouth = true;
                    else
                    {
                        r.u64(a0, r(s4));
                        PES6_CALL(kControlStatus, 0xA26384);
                        if (r(v0) == 0)
                            goalMouth = true;
                        else
                        {
                            ldB(v1, self + kClass);
                            r.s32(v0, 15);
                            goalMouth = r(v1) == r(v0);
                        }
                    }
                }
                if (!goalMouth)
                    return Flow::Next;
                return clearBallRollingAtGoal();
            }

            // jump back to the normal ladder (the branch is backward in the original)
            Flow carryOn(uint32_t site)
            {
                PES6_BACK(site, 0xA263A4);
                return Flow::Next;
            }

            // 0xA26634. The goal-mouth clearance: only when he is not already kicking / shooting / clearing (action code
            // 65, 40, 10 from 0xAB38D0), the ball will be under 2 m (s0 < 513) from his goal line, it is not more than
            // 2.4 m up (y <= -624 at forecast index 16), it is between the posts in 16 frames (|z| < 940 = 3.7 m) and it will be
            // within 4 m of him (dist^2 < 0x40001): he clears it, class 10 sub-state 16, and the call returns 1. Every
            // "no" goes on with the normal ladder (Next).
            Flow clearBallRollingAtGoal()
            {
                const uint32_t self = me();
                r.u64(a0, r(s4));
                PES6_CALL(kPickActionCode, 0xA26634);
                r.s32(v1, 65);
                if (r(v0) == r(v1))
                    return carryOn(0xA26640);
                r.s32(v1, 40);
                if (r(v0) == r(v1))
                    return carryOn(0xA2664C);
                r.s32(v1, 10);
                if (r(v0) == r(v1))
                    return carryOn(0xA26658);
                r.u64(at, r.s(s0) < 513);
                if (!r(at))
                    return carryOn(0xA26664);
                ldW(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                const uint32_t b = r.u32(a0);
                r.s32(v0, 0xC41C0000u);
                toFpu(0, r.u32(v0));
                c->f[1] = f32(b + 0x83C); // the height 16 steps ahead (the forecast array index 16, not the 16-frame tick)
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return carryOn(0xA26680);
                ldB(v0, kTicks16);
                r.s32(v1, r.u32(v0) << 2);
                r.s32(v0, r.u32(v1) + b);
                c->f[2] = f32(r.u32(v0) + kBallForecastZ);
                truncWS(0, 2);
                r.s32(v0, fromFpu(0));
                if (r.s(v0) <= 0)
                    r.s32(v0, 0u - r.u32(v0));
                toFpu(0, r.u32(v0));
                cvtSW(1, 0);
                r.s32(v0, 0x446A0000u);
                r.u64(v0, r(v0) | 0xC000); // 940.0 = 3.67 m
                toFpu(0, r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return carryOn(0xA266D0);
                r.s32(v0, r.u32(v1) + b);
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                truncWS(0, 2);
                truncWS(1, 1);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0xA266F0);
                r.s32(at, 0x40000);
                r.u64(at, r(at) | 1);
                r.u64(at, r(v0) < r(at));
                if (!r(at))
                    return carryOn(0xA26704);
                r.s32(v0, 10);
                r.s32(v1, 16);
                g.write<uint8_t>(self + kClass, uint8_t(r(v0)));
                r.s32(v0, 1);
                g.write<uint16_t>(self + kSubState, uint16_t(r(v1)));
                return Flow::Leave;
            }


            // Step 5 (0xA263A4). A man kept by the CPU (control state 1) does nothing while the ball action code
            // 0x591BBC is below 4 (return 0).
            Flow cpuKeptHoldsBack()
            {
                ldB(a1, me() + kControlState);
                r.s32(v0, 1);
                if (r(a1) == r(v0))
                {
                    ldB(v0, kBallActionCode);
                    r.u64(at, r.s(v0) < 4);
                    if (r(at))
                        return leaveWith(0);
                }
                return Flow::Next;
            }

            // Step 5b (0xA263D0). s2 = the opposing side's selected man again (the lookup of step 1).
            void selectOpposingMan()
            {
                const uint32_t id = u8(kSelectedPair + 2 * (side() ^ 1));
                const uint32_t record = recordOfId(id);
                const uint32_t slot = (record - kMatchPlayers) / kMatchPlayerSize;
                r.s32(a0, slot); // footprint of the lookup: a0 = slot, v1 = 576 * slot, v0 = the table base
                r.s32(v1, slot * kMatchPlayerSize);
                r.s32(v0, kMatchPlayers);
                r.s32(s2, record);
            }

            // Step 6 (0xA26420), a man on a pad (control state 0). Reach in height: the ball 16 frames ahead must be lower
            // than (attribute +0x8C / 4 + 148) * 64 / 183 units (the original's multiply by 0xB30F6353 is that division)
            // else it is out of his reach and the ladder goes on at step 7. Then three tests that all close in on his own
            // goal (within 8 m; the ball within 1 m of the goal line and between the posts, or his paired player's word
            // under 0x400000; the ball not controllable: 0xA1C2A0) hand the ball to the sliding selector 0xAE93B0.
            // Returns Next for "go on with step 7", Leave when he decided.
            Flow padManNearOwnGoal()
            {
                const uint32_t self = me();
                const uint32_t team = u8(self + kTeam), slot = u8(self + kSlot);
                const uint32_t squad = kSquadTable + 26880 * team + 840 * slot;
                const uint32_t attribute = u8(squad + 0x8C) >> 2;
                const uint32_t scaled = uint32_t(-int32_t(attribute + 148)) << 6;
                r.s32(a2, scaled);
                r.mult(0, 0xB30F6353u, scaled);
                r.s32(a1, scaled >> 31);
                r.u64(a0, c->hi);
                ldB(v0, kTicks16);
                ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(a0, r.u32(a0) + scaled);
                r.s32(a0, uint32_t(int32_t(r.u32(a0)) >> 7));
                r.s32(a0, r.u32(a0) + r.u32(a1));
                toFpu(0, r.u32(a0));
                r.s32(v0, r.u32(v0) << 2);
                cvtSW(1, 0);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                c->f[0] = f32(r.u32(v0) + kBallForecastY);
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    return Flow::Next; // the ball is higher than he can reach

                r.u64(a0, r(s4));
                PES6_CALL(kOwnGoalDistanceSq, 0xA264C8);
                r.u64(v0, uint64_t(int64_t(int32_t(r(v0)))));
                r.s32(at, 0x400000);
                r.u64(at, r(v0) < r(at));
                if (!r(at))
                    return Flow::Next; // not within 8 m of his own goal
                bool pairedWord = true;
                r.u64(at, r.s(s0) < 256);
                if (r(at))
                {
                    // close to the goal line: between the posts on the 8-frame forecast skips the paired test
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks8);
                    r.s32(v0, (r.u32(v0) << 2) + r.u32(v1));
                    c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                    truncWS(0, 0);
                    r.s32(v0, fromFpu(0));
                    if (r.s(v0) <= 0)
                        r.s32(v0, 0u - r.u32(v0));
                    toFpu(0, r.u32(v0));
                    cvtSW(1, 0);
                    r.s32(v0, 0x446A0000u);
                    r.u64(v0, r(v0) | 0xC000);
                    toFpu(0, r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        pairedWord = false;
                }
                if (pairedWord)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(kPairedPlayerWord, 0xA26548);
                    r.u64(v0, uint64_t(int64_t(int32_t(r(v0)))));
                    r.s32(at, 0x400000);
                    r.u64(at, r(v0) < r(at));
                    if (!r(at))
                        return Flow::Next;
                }
                r.s32(a0, 16);
                PES6_CALL(kFramesToTicks, 0xA26568);
                r.u64(a0, r(s4));
                r.u64(a1, r(v0));
                r.s32(a2, 0x40000);
                PES6_CALL(kBallAtFeet, 0xA26578);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) != 0)
                    return Flow::Next;
                r.s32(a1, 1);
                r.u64(a0, r(s4));
                r.u64(a2, r(a1));
                PES6_CALL(kSlidingSelector, 0xA26594);
                if (r(v0) != 0)
                    return leaveWith(1);
                ldB(v0, kHolder);
                if (r(v0) != 0)
                    return leaveWith(0);
                return Flow::Next;
            }

            // Step 6b (0xA26724), a man kept by the CPU: when he is within 18 m of his own goal (dist^2 < 0x1440000) and
            // the opposing man's body faces away from his own (gap of 73 or more), the sliding selector 0xAE93B0 may
            // take it (1); else with somebody on the ball he does nothing (0). Next = go on with step 7.
            Flow cpuKeptNearOwnGoal()
            {
                const uint32_t self = me();
                r.u64(a0, r(s4));
                PES6_CALL(kOwnGoalDistanceSq, 0xA26724);
                r.u64(v0, uint64_t(int64_t(int32_t(r(v0)))));
                r.s32(at, 0x1440000);
                r.u64(at, r(v0) < r(at));
                if (!r(at))
                    return backToSelectedMen(0xA2673C);
                PES6_TRY(headingGap(0xA26748, u16(self + kHeading), u16(opponent() + kHeading)));
                if (gapBelow(73))
                    return backToSelectedMen(0xA26758);
                r.s32(a1, 1);
                r.u64(a0, r(s4));
                r.u64(a2, r(a1));
                PES6_CALL(kSlidingSelector, 0xA26768);
                if (r(v0) != 0)
                    return leaveWith(1);
                ldB(v0, kHolder);
                if (r(v0) == 0)
                    return backToSelectedMen(0xA26780);
                return leaveWith(0);
            }

            // jump back to step 7 (the branch is backward in the original)
            Flow backToSelectedMen(uint32_t site)
            {
                PES6_BACK(site, 0xA265BC);
                return Flow::Next;
            }

            // Step 7 (0xA265BC). A man who is not the goalkeeper (role 0) and is more than 2048 units from the ball (+0x114)
            // does nothing (0) unless he is one of his side's two selected men.
            Flow onlyTheSelectedMenGo()
            {
                const uint32_t self = me();
                ldB(v0, self + kRole);
                if (r(v0) == 0)
                    return Flow::Next;
                ldW(v0, self + kBallRange);
                r.u64(at, r(v0) < 2049);
                if (r(at))
                    return Flow::Next;
                ldB(a0, self + kSide);
                r.s32(v0, kSelectedPair);
                ldB(v1, self + kId);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                ldB(v0, r.u32(v0));
                if (r(v1) == r(v0))
                    return Flow::Next;
                r.s32(v0, kSelectedPair + 1);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                ldB(v0, r.u32(v0));
                if (r(v1) == r(v0))
                    return Flow::Next;
                return leaveWith(0);
            }

            // Step 8 (0xA26790). 0x987BF0 refreshes the side's nearest eligible pair. s1 = his partner, the other one of
            // the side's two selected men. A partner already in a tackle (class 13) next to him (+0x38 of his motion >= 3.0
            // and less than 1 m away) leaves it to the partner (0).
            Flow partnerAlreadyTackling()
            {
                const uint32_t self = me();
                ldB(a0, self + kSide);
                r.u64(a1, r(s4));
                r.u64(a2, 0);
                PES6_CALL(kNearestEligiblePair, 0xA26798);
                ldB(a0, self + kSide);
                r.s32(v1, kSelectedPair);
                ldB(v0, self + kId);
                r.s32(a2, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a2));
                ldB(v1, r.u32(v1));
                const bool iAmFirst = r(v0) == r(v1);
                const uint32_t partnerId = iAmFirst ? u8(kSelectedPair + 1 + 2 * side()) : uint32_t(r(v1));
                const uint32_t partnerRecord = recordOfId(partnerId);
                const uint32_t slot = (partnerRecord - kMatchPlayers) / kMatchPlayerSize;
                r.s32(a2, slot); // footprint of the lookup: a2 = slot, a1 = 576 * slot, a0 = the table base
                r.s32(a1, slot * kMatchPlayerSize);
                r.s32(a0, kMatchPlayers);
                r.s32(s1, partnerRecord);
                if (iAmFirst)
                    PES6_BACK(0xA26890, 0xA267F4);
                ldB(a1, partnerRecord + kClass);
                r.s32(a0, 13);
                ldH(s6, self + kApproachHeading);
                if (r(a1) == r(a0) && !iAmFirst)
                {
                    ldW(v1, partnerRecord + kInfo);
                    r.s32(v0, 0x40400000u);
                    toFpu(0, r.u32(v0));
                    c->f[1] = f32(r.u32(v1) + 0x38);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        return leaveWith(0);
                    ldB(v0, partnerRecord + kId);
                    r.s32(at, 0x10000);
                    r.u64(at, r(at) | 1);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + self);
                    ldWU(v0, r.u32(v0) + kDistanceSqTo);
                    r.u64(at, r(v0) < r(at));
                    if (r(at))
                        return leaveWith(0);
                }
                return Flow::Next;
            }

            // Step 9 (0xA26898). Sample the ball 17 frames ahead (the tick count is kept at sp+364): s3 = the bearing from
            // him to that point, s8 = its squared distance from him (1/256 m squared), s0 = 4 * ticks.
            Flow sampleBallAhead17()
            {
                r.s32(a0, 17);
                PES6_CALL(kFramesToTicks, 0xA26898);
                ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(s0, r.u32(v0) << 2);
                g.write<uint32_t>(r.u32(spr) + 364, r.u32(v0));
                r.s32(v0, r.u32(s0) + r.u32(v1));
                c->f[12] = f32(r.u32(v0) + kBallForecastX);
                c->f[13] = f32(r.u32(v0) + kBallForecastZ);
                r.u64(a0, r(s4));
                PES6_CALL(kAngleTo, 0xA268B8);
                r.u64(s3, r(v0) & 0xFFFF);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v0, r.u32(s0) + r.u32(v0));
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                truncWS(1, 1);
                truncWS(0, 0);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0xA268E4);
                r.u64(s8, r(v0));
                return Flow::Next;
            }

            // Step 10 (0xA268F0). The ball will end up in his own goal mouth: it was played over 16 ticks ago (clock
            // 0x5926D8 above 16.0), is not more than 1.5 m up (y >= -384) 17 frames ahead, will be behind his own goal
            // line (x * direction <= -13401, 52.3 m) and between the posts (|z| < 907, 3.5 m). Then, unless his partner is
            // already tackling (class 13) within 4 m of him (his 0x158 entry under 0x100001: 0), the goal-line slide below
            // may start (1). Everything else goes on with step 11.
            Flow ballRollingIntoOwnGoal()
            {
                const uint32_t self = me();
                c->f[1] = f32(kPlayClock);
                r.s32(v0, 0x41800000u);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Flow::Next;
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v1, 0xC3C00000u);
                toFpu(0, r.u32(v1));
                r.s32(a1, r.u32(s0) + r.u32(v0));
                c->f[1] = f32(r.u32(a1) + kBallForecastY);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Flow::Next;
                ldSH(a0, self + kGoalDirection);
                r.s32(v1, 0xC6510000u);
                r.u64(v1, r(v1) | 0x6400);
                c->f[1] = f32(r.u32(a1) + kBallForecastX);
                toFpu(0, r.u32(v1));
                toFpu(2, r.u32(a0));
                cvtSW(2, 2);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Flow::Next;
                c->f[0] = f32(r.u32(a1) + kBallForecastZ);
                truncWS(0, 0);
                r.s32(v1, fromFpu(0));
                if (r.s(v1) <= 0)
                    r.s32(v1, 0u - r.u32(v1));
                toFpu(0, r.u32(v1));
                cvtSW(1, 0);
                r.s32(v1, 0x44620000u);
                r.u64(v1, r(v1) | 0xC000);
                toFpu(0, r.u32(v1));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Flow::Next;
                ldB(a0, partner() + kClass);
                r.s32(v1, 13);
                if (r(a0) == r(v1))
                {
                    ldB(v1, partner() + kId);
                    r.s32(at, 0x100000);
                    r.u64(at, r(at) | 1);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v1, r.u32(v1) + self);
                    ldWU(v1, r.u32(v1) + kDistanceSqTo);
                    r.u64(at, r(v1) < r(at));
                    if (r(at))
                        return leaveWith(0);
                }
                return slideAtOwnGoalLine();
            }

            // jump back to step 11 (the branch is backward in the original)
            Flow backToPartnerCheck(uint32_t site)
            {
                PES6_BACK(site, 0xA269DC);
                return Flow::Next;
            }

            // 0xA26BE8. The goal-line slide: s7 = 1152 - 4 * (the gap between the heading hint and the ball's heading) is
            // the reach in units; s5 = his own goalkeeper's record. If the keeper is not lined up with the ball (his
            // bearing within 24 of the ball's, else), has a heading into goal (+0x30) and the ball will be between
            // 1.1 m and s7 from him (1/256 m, squared: 0x14401 <= dist^2 < s7^2) and within 81 of his body heading,
            // he slides in: class 13, sub-state 0 (1). Any "no" goes on with step 11.
            Flow slideAtOwnGoalLine()
            {
                const uint32_t self = me();
                PES6_TRY(headingGap(0xA26BEC, r(s7), u16(r.u32(v0) + kBallHeading)));
                ldB(a0, self + kId);
                r.u64(v1, gap);
                r.s32(v0, 1152);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(s7, r.u32(v0) - r.u32(v1));
                PES6_CALL(kOwnKeeperId, 0xA26C04);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(a0, 1);
                else
                {
                    ldB(a0, self + kId);
                    PES6_CALL(kOwnKeeperId, 0xA26C1C);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(a0, c->hi);
                }
                const uint32_t slot = r.u32(a0);
                r.s32(v1, slot * kMatchPlayerSize);
                r.s32(v0, kMatchPlayers);
                const uint32_t keeper = kMatchPlayers + slot * kMatchPlayerSize;
                r.s32(s5, keeper);
                if (self != keeper)
                {
                    ldB(v0, keeper + kId);
                    PES6_TRY(headingGap(0xA26C64, u16(self + kBearingTo + 2 * r.u32(v0)), r(s3)));
                    if (gapBelowV0(24))
                        return backToPartnerCheck(0xA26C74);
                }
                ldH(v0, keeper + kHeadingIntoGoal);
                if (r(v0) == 0)
                    return backToPartnerCheck(0xA26C80);
                // s7 squared as a 64 bit product (the original builds it from 32 bit multiplies: HI / LO / HI1 / LO1 end up 0)
                r.u64(v0, r(s7) & 0xFFFFFFFFull);
                r.u64(a2, uint64_t(int64_t(int32_t(r.u32(v0)))));
                const uint64_t square = uint64_t(r.u32(a2)) * uint64_t(r.u32(a2));
                c->lo = uint64_t(int64_t(int32_t(square)));
                c->hi = uint64_t(int64_t(int32_t(square >> 32)));
                r.s32(a0, uint32_t(square));
                r.u64(v1, c->hi);
                r.u64(v0, uint64_t(int64_t(r.s(v0)) >> 32));
                SET_GPR_VEC(c, a1, PS2_PEXTLW(GPR_VEC(c, v1), GPR_VEC(c, a0)));
                c->lo1 = c->hi1 = 0;
                r.s32(a0, 0);
                c->lo = c->hi = 0;
                r.s32(v1, 0);
                r.u64(v1, r(a0) + r(v1));
                r.u64(v0, r(s8) & 0xFFFFFFFFull);
                r.u64(v1, r(v1) + r(a1));
                r.u64(at, r(v0) < r(v1));
                if (!r(at))
                    return backToPartnerCheck(0xA26CC8);
                r.s32(at, 0x10000);
                r.u64(at, r(at) | 0x4401);
                r.u64(at, r(v0) < r(at));
                if (r(at))
                    return backToPartnerCheck(0xA26CDC);
                PES6_TRY(headingGap(0xA26CE8, u16(self + kHeading), r(s3)));
                if (!gapBelow(81))
                    return backToPartnerCheck(0xA26CF8);
                r.s32(v1, 13);
                r.s32(v0, 1);
                g.write<uint8_t>(self + kClass, uint8_t(r(v1)));
                g.write<uint16_t>(self + kSubState, 0);
                return Flow::Leave;
            }

            // Step 11 (0xA269DC). His partner is nearer to him than the opposing man (his 0x158 distance entries) and
            // already in line with the ball (the gap between the bearing s3 and his bearing to the partner under 33):
            // leave it to him (0).
            Flow partnerCloserAndInLine()
            {
                const uint32_t self = me();
                ldB(a0, partner() + kId);
                ldB(v1, opponent() + kId);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v1, r.u32(v1) + self);
                ldW(v0, self + 4 * r.u32(a0) + kDistanceSqTo);
                ldW(v1, r.u32(v1) + kDistanceSqTo);
                r.u64(at, r(v0) < r(v1));
                if (!r(at))
                    return Flow::Next;
                r.s32(v0, r.u32(a0) << 1);
                r.s32(v0, r.u32(v0) + self);
                ldH(a1, r.u32(v0) + kBearingTo);
                PES6_TRY(headingGap(0xA26D1C, r(s3), r(a1)));
                if (gapBelow(kGapSame))
                    return leaveWith(0);
                PES6_BACK(0xA26D2C, 0xA26A08);
                return Flow::Next;
            }

            // Step 12 (0xA26A08). s3 = the heading the opposing man will play the ball in, by his action class: 65 / 10
            // the word +0x94, 8 / 6 / 5 the half-word +0x228, 9 the half-word +0x90, 4 (a shot or a long ball) the ball's
            // own heading when the ball is in state 4 and he touched it last, else the bearing of the far goal: from
            // 0xA9C660 in sub-state 0 / 1, else the angle from him to the point (13465 * his direction, the integer +0x94);
            // any other class the bearing of the far goal.
            Flow opponentKickHeading()
            {
                const uint32_t opp = opponent();
                ldB(a0, opp + kClass);
                const uint32_t cls = r.u32(a0);
                if (cls == 65 || cls == 10)
                {
                    r.s32(v0, cls);
                    ldH(s3, opp + kWord94);
                    return Flow::Next;
                }
                r.s32(v0, 8);
                if (cls == 8)
                {
                    ldH(s3, opp + kHeading228);
                    return Flow::Next;
                }
                r.s32(v0, 9);
                if (cls == 9)
                {
                    ldH(s3, opp + kWord90);
                    return Flow::Next;
                }
                r.s32(v0, 6);
                if (cls == 6)
                {
                    ldH(s3, opp + kHeading228);
                    return Flow::Next;
                }
                r.s32(v0, 5);
                if (cls == 5)
                {
                    ldH(s3, opp + kHeading228);
                    return Flow::Next;
                }
                r.s32(v1, 4);
                if (cls != 4)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(kFarGoalBearing, 0xA26AF0);
                    r.u64(s3, r(v0) & 0xFFFF);
                    return Flow::Next;
                }
                ldW(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                ldH(v0, r.u32(a0) + kBallState);
                if (r(v0) == r(v1))
                {
                    ldB(v1, opp + kId);
                    ldB(v0, kLastToucher);
                    if (r(v1) == r(v0))
                    {
                        ldH(s3, r.u32(a0) + kBallHeading);
                        return Flow::Next;
                    }
                }
                ldH(v1, opp + kSubState);
                r.s32(v0, 1);
                if (r(v1) == r(v0) || r(v1) == 0)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(kFarGoalBearing, 0xA26AB0);
                    r.u64(s3, r(v0) & 0xFFFF);
                    return Flow::Next;
                }
                // the sub-state is something else: aim at the far goal line, 13465 * direction along the pitch and the
                // integer in +0x94 across it
                ldSH(v1, opp + kGoalDirection);
                c->f[0] = f32(opp + kWord94);
                r.s32(v0, 0x46520000u);
                r.u64(a0, r(s2));
                r.u64(v0, r(v0) | 0x6400);
                toFpu(1, r.u32(v0));
                toFpu(2, r.u32(v1));
                cvtSW(13, 0);
                cvtSW(2, 2);
                c->f[12] = FPU_MUL_S(c->f[1], c->f[2]);
                PES6_CALL(kAngleTo, 0xA26AE0);
                r.u64(s3, r(v0) & 0xFFFF);
                return Flow::Next;
            }

            // Step 13 (0xA26B0C). s5 = 0 first. When the opposing man is already "playing" the ball (0x9C4460(opponent, 1) is
            // non-zero) or somebody is on it, the ball is contested: his own goal must be within 32 m (dist^2 < 0x4000001),
            // else 0. Otherwise the ball is loose (s5 = 1): s2 becomes the last toucher's record, s3 the ball's heading, the
            // ball 10 frames ahead is sampled (s8 = its dist^2, sp+364 = the ticks) and must be at most 1.25 m up (y >=
            // -320) and fast (speed >= 12288), else 0; its heading must also be 97 or more away from his approach
            // heading, else 0.
            Flow contestedOrLooseBall()
            {
                const uint32_t self = me();
                r.u64(a0, r(s2));
                r.s32(a1, 1);
                r.u64(s5, 0);
                PES6_CALL(kIsKeeperOrCloser, 0xA26B14);
                bool contested = r(v0) != 0;
                if (!contested)
                {
                    ldB(v0, kHolder);
                    contested = r(v0) != 0;
                }
                if (contested)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(kOwnGoalDistanceSq, 0xA26FAC);
                    r.s32(at, 0x4000000u);
                    r.u64(at, r(at) | 1);
                    r.u64(at, r.s(v0) < r.s(at));
                    if (!r(at))
                        return leaveWith(0);
                    PES6_BACK(0xA26FC0, 0xA26D78);
                    return Flow::Next;
                }
                // the ball is loose
                r.s32(v0, 0x590000);
                r.s32(v1, 255);
                ldB(a0, kLastToucher);
                const uint32_t id = r.u32(a0);
                const uint32_t record = recordOfId(id);
                const uint32_t slot = (record - kMatchPlayers) / kMatchPlayerSize;
                const uint32_t b = ball();
                r.s32(v0, b);
                r.s32(v1, kMatchPlayers);
                r.s32(a1, slot * kMatchPlayerSize);
                r.s32(a0, 10);
                ldH(s3, b + kBallHeading);
                r.s32(s2, record);
                PES6_CALL(kFramesToTicks, 0xA26B74);
                ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(s0, r.u32(v0) << 2);
                g.write<uint32_t>(r.u32(spr) + 364, r.u32(v0));
                r.s32(v0, r.u32(s0) + r.u32(v1));
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                truncWS(1, 1);
                truncWS(0, 0);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0xA26BA4);
                ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.u64(s8, r(v0));
                r.s32(v0, 0xC3A00000u);
                toFpu(0, r.u32(v0));
                r.s32(v0, r.u32(s0) + r.u32(v1));
                c->f[1] = f32(r.u32(v0) + kBallForecastY);
                const bool tooHigh = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.s32(s5, 1);
                if (tooHigh)
                    return leaveWith(0);
                ldW(v0, r.u32(v1) + kBallSpeed);
                r.u64(at, r.s(v0) < 12288);
                if (r(at))
                    return leaveWith(0);
                ldH(a1, r.u32(v1) + kBallHeading);
                // 0xA26D44: the ball must not come at him head on (heading gap to his approach of 97 or more)
                PES6_TRY(headingGap(0xA26D44, u16(self + kApproachHeading), r(a1)));
                if (gapBelow(97))
                    return leaveWith(0);
                ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v0, 4);
                ldH(v1, r.u32(v1) + kBallState);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(kOwnGoalDistanceSq, 0xA26D70);
                }
                return Flow::Next;
            }

            // Step 14 (0xA26D78). s7 = the squared distance (u32) to the ball sampled in step 9 / 13. Far (2.4 m or more,
            // 0x5A400) with the ball played within 40 frames and nobody on it: 0. In the loose-ball mode the ball's
            // heading must point at him (gap to the bearing of the sampled point under 64), else 0. Beyond 3.1 m
            // (0x9C400) the opposing man's kick heading s3 must point at him too (gap to his bearing to him under 24).
            Flow distanceGates()
            {
                const uint32_t self = me();
                r.u64(s7, r(s8) & 0xFFFFFFFFull);
                r.s32(at, 0x50000);
                r.u64(at, r(at) | 0xA400);
                r.u64(at, r(s7) < r(at));
                if (!r(at))
                {
                    r.s32(a0, 40);
                    PES6_CALL(kFramesToTicks, 0xA26FD0);
                    toFpu(1, r.u32(v0));
                    r.s32(v0, 0x590000);
                    c->f[0] = f32(kPlayClock);
                    cvtSW(1, 1);
                    if (!r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                        PES6_BACK(0xA26FEC, 0xA26D94);
                    else
                    {
                        ldB(v0, kHolder);
                        if (r(v0) == 0)
                            return leaveWith(0);
                        PES6_BACK(0xA26FFC, 0xA26D94);
                    }
                }
                if (r(s5) != 0)
                {
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    r.s32(v0, r.u32(s0) + r.u32(v0));
                    c->f[12] = f32(r.u32(v0) + kBallForecastX);
                    c->f[13] = f32(r.u32(v0) + kBallForecastZ);
                    r.u64(a0, r(s4));
                    PES6_CALL(kAngleTo, 0xA27018);
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    PES6_TRY(headingGap(0xA27028, u16(r.u32(v1) + kBallHeading), r(v0)));
                    if (!gapBelowV0(64))
                        return leaveWith(0);
                    PES6_BACK(0xA27038, 0xA26D9C);
                }
                r.s32(at, 0x90000);
                r.u64(at, r(at) | 0xC400);
                r.u64(at, r(s7) < r(at));
                if (!r(at))
                {
                    ldB(v0, self + kId);
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(s2));
                    ldH(a1, r.u32(v0) + kBearingTo);
                    PES6_TRY(headingGap(0xA27054, r(s3), r(a1)));
                    if (!gapBelowV0(24))
                        return leaveWith(0);
                    PES6_BACK(0xA27064, 0xA26DB0);
                }
                return Flow::Next;
            }

            // Step 15 (0xA26DB0). The opposing man must be in an action class that plays the ball. sp+336 = 1 ("near"); a
            // man in class 8 / 6 / 5 (the passing classes) needs nobody on the ball, his own goal under 16 m away (dist^2
            // < 0x1000001) and a speed under 17 units / tick (4353), and clears sp+336. Of the other classes 68 / 33 / 41 /
            // 66 / 9 / 32 / 30 / 4 / 10 / 8 / 6 / 5 qualify at once, class 64 in sub-state 2 / 3, anything else only by
            // the ball's speed (>= 22529, or >= 16385 with the ball played within 48 frames).
            Flow opponentPlaysTheBall()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                ldB(v1, opponent() + kClass);
                r.s32(v0, 1);
                g.write<uint32_t>(sp + 336, 1);
                r.s32(v0, 8);
                bool passing = r(v1) == r(v0);
                if (!passing)
                {
                    r.s32(v0, 6);
                    passing = r(v1) == r(v0);
                }
                if (!passing)
                {
                    r.s32(v0, 5);
                    passing = r(v1) == r(v0);
                }
                if (passing)
                {
                    ldB(v0, kHolder);
                    if (r(v0) != 0)
                        return leaveWith(0);
                    r.u64(a0, r(s4));
                    PES6_CALL(kOwnGoalDistanceSq, 0xA27074);
                    r.s32(at, 0x1000000);
                    r.u64(at, r(at) | 1);
                    r.u64(at, r.s(v0) < r.s(at));
                    if (!r(at))
                        return leaveWith(0);
                    ldW(v0, self + kSpeed);
                    r.u64(at, r.s(v0) < 4353);
                    if (!r(at))
                        return leaveWith(0);
                    g.write<uint32_t>(sp + 336, 0);
                    PES6_BACK(0xA270A0, 0xA26E00);
                    ldB(v1, opponent() + kClass);
                }
                static const uint8_t kPlayingClasses[] = {68, 33, 41, 66, 9, 32, 30, 4, 10, 8, 6, 5};
                for (const uint8_t cls : kPlayingClasses)
                {
                    r.s32(v0, cls);
                    if (r(v1) == r(v0))
                        return Flow::Next;
                }
                r.s32(v0, 64);
                if (r(v1) == r(v0))
                {
                    ldH(v1, opponent() + kSubState);
                    r.s32(v0, 2);
                    if (r(v1) == r(v0))
                        return Flow::Next;
                    r.s32(v0, 3);
                    if (r(v1) == r(v0))
                        return Flow::Next;
                    return leaveWith(0);
                }
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                ldW(v0, r.u32(v0) + kBallSpeed);
                r.u64(at, r.s(v0) < 22529);
                if (!r(at))
                    return Flow::Next;
                r.u64(at, r.s(v0) < 16385);
                if (r(at))
                    return leaveWith(0);
                r.s32(a0, 48);
                PES6_CALL(kFramesToTicks, 0xA270A8);
                toFpu(1, r.u32(v0));
                r.s32(v0, 0x590000);
                c->f[0] = f32(kPlayClock);
                cvtSW(1, 1);
                if (r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                {
                    PES6_BACK(0xA270C4, 0xA26EE8);
                    return Flow::Next;
                }
                PES6_BACK(0xA270CC, 0xA26EC0);
                return leaveWith(0);
            }

            // Step 16 (0xA26EE8). Where the ball will be 5 frames ahead against the opposing man's kick heading s3: the
            // bearing gap is kept at sp+288 (a 128 bit store of v0). s0 = the ticks of 10 frames. An opposing man in class 9
            // whose bearing to him is 64 or more off his kick heading and 48 or more off the bearing to the ball 10 frames
            // ahead is not aiming at him at all: 0. Then s0 = the bearing from him to the ball 10 frames ahead.
            Flow ballAgainstKickLine()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                r.s32(a0, 5);
                PES6_CALL(kFramesToTicks, 0xA26EE8);
                r.s32(v1, r.u32(v0) << 2);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                c->f[12] = f32(r.u32(v0) + kBallForecastX);
                c->f[13] = f32(r.u32(v0) + kBallForecastZ);
                r.u64(a0, r(s4));
                PES6_CALL(kAngleTo, 0xA26F04);
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_TRY(headingGap(0xA26F10, r(a0), r(s3)));
                r.s32(a0, 10);
                g.write128(sp + 288, g.reg128(v0));
                PES6_CALL(kFramesToTicks, 0xA26F20);
                ldB(v1, opponent() + kClass);
                r.u64(s0, r(v0));
                r.s32(v0, 9);
                if (r(v1) == r(v0))
                {
                    const uint32_t opp = opponent();
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    r.s32(v1, r.u32(s0) << 2);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    c->f[12] = f32(r.u32(v0) + kBallForecastX);
                    c->f[13] = f32(r.u32(v0) + kBallForecastZ);
                    r.u64(a0, r(s2));
                    PES6_CALL(kAngleTo, 0xA26F50);
                    r.u64(s7, r(v0) & 0xFFFF);
                    r.u64(a1, r(s3));
                    ldB(v0, self + kId);
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + opp);
                    ldH(s8, r.u32(v0) + kBearingTo);
                    PES6_TRY(headingGap(0xA26F70, r(s8), r(a1)));
                    if (!gapBelowV0(64))
                    {
                        PES6_TRY(headingGap(0xA26F8C, r(s8), r(s7)));
                        if (!gapBelowV0(48))
                            return leaveWith(0);
                    }
                }
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v1, r.u32(s0) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                c->f[12] = f32(r.u32(v0) + kBallForecastX);
                c->f[13] = f32(r.u32(v0) + kBallForecastZ);
                r.u64(a0, r(s4));
                PES6_CALL(kAngleTo, 0xA270E8);
                r.u64(s0, r(v0) & 0xFFFF);
                return Flow::Next;
            }

            // Step 17 (0xA270F4). Who is at the ball. With the opposing man on the ball (or sp+336 set and his +0x114 under
            // 512) his bearing from him must be within 56 of s0 and 0x9C4460 must agree (else 0). With the ball loose
            // (s5 = 1): his body heading must be within 64 of his approach heading, the ball must not have been played in the
            // last 2 frames but within 30 (clock between ticks(2) and ticks(30)) and must be fast (>= 12288), else 0.
            // Either way the ball must be within 0x190001 of him (step 17b).
            Flow whoIsNearTheBall()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                ldB(v0, kHolder);
                bool opponentOnIt = r(v0) != 0;
                if (!opponentOnIt)
                {
                    ldW(v0, sp + 336);
                    if (r(v0) != 0)
                    {
                        ldW(v0, opponent() + kBallRange);
                        r.u64(v0, r(v0) < 512);
                        opponentOnIt = r(v0) != 0;
                    }
                }
                if (opponentOnIt)
                {
                    ldB(v0, opponent() + kId);
                    r.s32(v0, r.u32(v0) << 1);
                    r.s32(v0, r.u32(v0) + self);
                    ldH(a0, r.u32(v0) + kBearingTo);
                    PES6_TRY(headingGap(0xA27204, r(a0), r(s0)));
                    if (!gapBelowV0(56))
                        return leaveWith(0);
                    r.u64(a0, r(s2));
                    r.s32(a1, 1);
                    PES6_CALL(kIsKeeperOrCloser, 0xA27224);
                    if (r(v0) == 0)
                        return leaveWith(0);
                    PES6_BACK(0xA2722C, 0xA271C8);
                    return ballCloseEnough();
                }
                if (r(s5) != 0)
                {
                    PES6_TRY(headingGap(0xA2712C, u16(self + kHeading), u16(self + kApproachHeading)));
                    if (!gapBelow(64))
                        return leaveWith(0);
                    r.s32(v1, 0x590000);
                    ldB(v0, kTicks2);
                    c->f[1] = f32(kPlayClock);
                    toFpu(0, r.u32(v0));
                    cvtSW(0, 0);
                    if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return leaveWith(0);
                    ldB(v0, kTicks30);
                    toFpu(0, r.u32(v0));
                    cvtSW(0, 0);
                    if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        return leaveWith(0);
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldW(v0, r.u32(v0) + kBallSpeed);
                    r.u64(at, r.s(v0) < 12288);
                    if (r(at))
                        return leaveWith(0);
                }
                return ballCloseEnough();
            }

            // Step 17b (0xA271C8). His own ballTime (+0x110, a squared distance) must be under 0x190001 (5 m); it is
            // kept at sp+272 (sign-extended) and sp+256 (zero-extended), 128 bit stores of v0.
            Flow ballCloseEnough()
            {
                const uint32_t sp = r.u32(spr);
                ldW(v0, me() + kBallTime);
                r.s32(at, 0x190000);
                r.u64(at, r(at) | 1);
                g.write128(sp + 272, g.reg128(v0));
                r.u64(v0, r(v0) & 0xFFFFFFFFull);
                r.u64(at, r(v0) < r(at));
                g.write128(sp + 256, g.reg128(v0));
                if (!r(at))
                    return leaveWith(0);
                return Flow::Next;
            }

            // Step 18 (0xA2723C). The opposing man is in line with the ball (his bearing from him within 33 of s0) and
            // 0xA20DC0 agrees: he blocks the line, class 10, sub-state 7, remembering his heading (+0x90 / +0x94) and
            // speed (+0x98), and the call returns 1.
            Flow blockTheLine()
            {
                const uint32_t self = me();
                ldB(v0, opponent() + kId);
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + self);
                ldH(a1, r.u32(v0) + kBearingTo);
                PES6_TRY(headingGap(0xA2724C, r(s0), r(a1)));
                if (!gapBelow(33))
                    return Flow::Next;
                ldB(t1, opponent() + kId);
                r.u64(a1, r(s0) & 0xFFFF);
                r.s32(v1, 0x10000);
                r.u64(v0, 0x8001);
                r.u64(a0, r(s4));
                r.u64(a2, r(s0));
                r.u64(a3, r(s0));
                r.s32(t0, 1);
                r.s32(t1, r.u32(t1) << 1);
                r.s32(t1, r.u32(t1) + self);
                ldH(t1, r.u32(t1) + kBearingTo);
                r.s32(a1, r.u32(a1) - r.u32(t1));
                r.s32(v1, r.u32(a1) + r.u32(v1));
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(a1, r.s(v1) < r.s(v0));
                PES6_CALL(kHeadingOrBlockTest, 0xA2729C);
                if (r(v0) == 0)
                    return Flow::Next;
                r.s32(v0, 10);
                r.s32(v1, 7);
                g.write<uint8_t>(self + kClass, uint8_t(r(v0)));
                g.write<uint16_t>(self + kSubState, uint16_t(r(v1)));
                r.s32(v0, 1);
                ldH(v1, self + kHeading);
                g.write<uint32_t>(self + kWord94, r.u32(v1));
                ldH(v1, self + kHeading);
                g.write<uint32_t>(self + kWord90, r.u32(v1));
                g.write<uint8_t>(self + kByte4A, 0);
                g.write<uint8_t>(self + kByte4E, 0);
                ldW(v1, self + kSpeed);
                g.write<uint32_t>(self + kWord98, r.u32(v1));
                g.write<uint32_t>(self + kWord9C, 0);
                return Flow::Leave;
            }

            // Step 19 (0xA272E8). The point the ball will pass: where it is 8 frames ahead, moved by 320 units (1.25 m)
            // along the opposing man's kick heading s3: f21 = x + cos * 320 / 4096, f20 = z + sin * 320 / 4096. s0 = his
            // bearing to that point, s7 = the gap between s3 and the opposing man's bearing to him, sp+240 = the squared
            // distance to the point.
            Flow pointOnTheKickLine()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                r.s32(a0, 8);
                PES6_CALL(kFramesToTicks, 0xA272E8);
                r.s32(s0, r.u32(v0) << 2);
                r.u64(a0, r(s3));
                r.s32(a1, 320);
                PES6_CALL(kScaledCosine, 0xA272F8);
                toFpu(0, r.u32(v0));
                r.u64(a0, r(s3));
                r.s32(a1, 320);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(1, 0);
                r.s32(v0, r.u32(s0) + r.u32(v0));
                c->f[0] = f32(r.u32(v0) + kBallForecastX);
                c->f[21] = FPU_ADD_S(c->f[0], c->f[1]);
                PES6_CALL(kScaledSine, 0xA2731C);
                toFpu(0, r.u32(v0));
                r.u64(a0, r(s4));
                c->f[12] = c->f[21];
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(1, 0);
                r.s32(v0, r.u32(s0) + r.u32(v0));
                c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                c->f[20] = FPU_ADD_S(c->f[0], c->f[1]);
                c->f[13] = c->f[20];
                PES6_CALL(kAngleTo, 0xA27344);
                r.u64(s0, r(v0) & 0xFFFF);
                ldB(v0, opponent() + kId);
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + self);
                ldH(a1, r.u32(v0) + kBearingTo);
                PES6_TRY(headingGap(0xA27360, r(s3), r(a1)));
                truncWS(0, 21);
                r.u64(s7, gap);
                r.s32(a1, fromFpu(0));
                truncWS(0, 20);
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0xA2737C);
                g.write128(sp + 240, g.reg128(v0));
                return Flow::Next;
            }

            // The common tail 0xA25190(me, who, heading, kick heading, s7, t1, s5) that posts an intervention at the target
            // point: the point (f21, f20) goes into the ball object (+0x1454 / +0x145C) first (the original stores f20 in
            // the delay slot of the call). The call returns 1 to its caller.
            Flow postAtPoint(uint32_t site, int who, bool setT1)
            {
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.u64(a0, r(s4));
                r.u64(a1, r(who));
                r.u64(a2, r(s6));
                r.u64(a3, r(s3));
                r.u64(t0, r(s7));
                if (setT1)
                    r.u64(t1, r(s0));
                r.u64(t2, r(s5));
                g.write<float>(r.u32(v0) + 0x1454, c->f[21]);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                g.write<float>(r.u32(v0) + 0x145C, c->f[20]);
                PES6_CALL(kPostIntervention, site);
                return Flow::Next;
            }

            // Step 20 (0xA2738C), the ball not loose. The ball is "aligned" with the opposing man's kick line when the gap at
            // sp+288 is under 50 (his ballTime under 0x24000) or under 96, he is moving (speed >= 513) and the opposing man is
            // not in class 9. Not aligned: Next with aligned = false (step 21). Aligned and he is not the side's first selected
            // man, his partner not just tackling and in motion 733 / 729 / 727 with a smaller ballTime than his own: he hands
            // over to the partner (0xA25190 with the partner's record, 1). Any other aligned case: Next with aligned = true,
            // the committed challenge of steps 24 to 28.
            Flow nearBallAlignedWithKick(bool &aligned)
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                aligned = false;
                r.s32(at, 0x20000);
                r.u64(at, r(at) | 0x4000);
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 256));
                r.u64(at, r(v0) < r(at));
                if (r(at))
                {
                    SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 288));
                    r.u64(s8, r(v0) & 0xFFFF);
                    r.u64(at, r.s(s8) < 50);
                    if (!r(at))
                        return Flow::Next;
                }
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 288));
                r.u64(s8, r(v0) & 0xFFFF);
                r.u64(at, r.s(s8) < 96);
                if (!r(at))
                    return Flow::Next;
                ldW(v0, self + kSpeed);
                r.u64(at, r.s(v0) < 513);
                if (r(at))
                    return Flow::Next;
                ldB(v1, opponent() + kClass);
                r.s32(v0, 9);
                if (r(v1) == r(v0))
                    return Flow::Next;
                ldB(v1, self + kSide);
                r.s32(v0, kSelectedPair);
                ldB(a0, self + kId);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                ldB(v0, r.u32(v0));
                if (r(a0) == r(v0))
                    {
                    aligned = true;
                    return Flow::Next;
                }
                const uint32_t partnerRecord = partner();
                ldB(v1, partnerRecord + kClass);
                r.s32(v0, 13);
                if (r(v1) == r(v0))
                {
                    r.u64(at, r.s(s8) < 49);
                    if (r(at))
                        return leaveWith(0);
                    PES6_BACK(0xA27CAC, 0xA27420);
                }
                ldW(v1, partnerRecord + kInfo);
                r.s32(v0, 733);
                ldH(v1, r.u32(v1) + 0x30);
                if (r(v1) != r(v0))
                {
                    r.s32(v0, 729);
                    if (r(v1) != r(v0))
                    {
                        r.s32(v0, 727);
                        if (r(v1) != r(v0))
                            {
                    aligned = true;
                    return Flow::Next;
                }
                    }
                }
                ldW(v1, partnerRecord + kBallTime);
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 272));
                r.u64(at, r(v1) < r(v0));
                if (!r(at))
                    {
                    aligned = true;
                    return Flow::Next;
                }
                r.u64(a0, r(s4));
                r.u64(a1, r(s1));
                r.u64(a2, r(s6));
                r.u64(a3, r(s3));
                r.u64(t0, r(s7));
                r.u64(t1, r(s0));
                r.u64(t2, r(s5));
                PES6_CALL(kPostIntervention, 0xA27480);
                return leaveWith(1);
            }

            // 0xA2771C. Aim: random(3) = 0 with the opposing man in class 9 aims straight at the ball 16 frames ahead
            // (f21 / f20 = its x / z); any other roll scatters the aim around it, by 240 units (0.94 m) along the ball's own
            // heading (x + cos * 240 / 4096, z + sin * 240 / 4096). Then t1 = his bearing to the aim point, and the aim
            // is posted for the partner (the common tail with s1) when the ball is far and not too close in time (dist^2 at
            // sp+240 under 0x79001, or ballTime under 0x40001, or the kick gap s8 of 81 or more); else 0.
            Flow aimAtBall()
            {
                const uint32_t sp = r.u32(spr);
                r.s32(a0, 3);
                PES6_CALL(kRandomBelow, 0xA2771C);
                bool scatter = r(v0) != 0;
                if (!scatter)
                {
                    ldB(v1, opponent() + kClass);
                    r.s32(v0, 9);
                    scatter = r(v1) != r(v0);
                }
                if (!scatter)
                {
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks16);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[21] = f32(r.u32(v0) + kBallForecastX);
                    c->f[20] = f32(r.u32(v0) + kBallForecastZ);
                }
                else
                {
                    ldW(s0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldH(a0, r.u32(s0) + kBallHeading);
                    r.s32(a1, 240);
                    PES6_CALL(kScaledCosine, 0xA27C1C);
                    toFpu(0, r.u32(v0));
                    ldH(a0, r.u32(s0) + kBallHeading);
                    r.s32(a1, 240);
                    ldB(v0, kTicks16);
                    cvtSW(1, 0);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(s0));
                    c->f[0] = f32(r.u32(v0) + kBallForecastX);
                    c->f[21] = FPU_ADD_S(c->f[0], c->f[1]);
                    PES6_CALL(kScaledSine, 0xA27C48);
                    toFpu(0, r.u32(v0));
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks16);
                    cvtSW(1, 0);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                    c->f[20] = FPU_ADD_S(c->f[0], c->f[1]);
                    PES6_BACK(0xA27C70, 0xA27758);
                }
                r.u64(a0, r(s4));
                c->f[12] = c->f[21];
                c->f[13] = c->f[20];
                PES6_CALL(kAngleTo, 0xA27760);
                r.u64(t1, r(v0) & 0xFFFF);
                r.s32(at, 0x70000);
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 240));
                r.u64(at, r(at) | 0x9001);
                r.u64(v0, r(v0) & 0xFFFFFFFFull);
                r.u64(at, r(v0) < r(at));
                bool post = r(at) != 0;
                if (!post)
                {
                    SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 256));
                    r.s32(at, 0x40000);
                    r.u64(at, r(at) | 1);
                    r.u64(at, r(v0) < r(at));
                    post = r(at) != 0;
                }
                if (!post)
                {
                    r.u64(at, r.s(s8) < 81);
                    post = !r(at);
                }
                if (!post)
                    return leaveWith(0);
                PES6_TRY(postAtPoint(0xA27C9C, s1, false));
                PES6_BACK(0xA27CA4, 0xA27BA4);
                return leaveWith(1);
            }

            // Step 21 (0xA27490), the ball not aligned with the kick line. With the opposing man in class 9 a random(4) may
            // send him straight to the aim of 0xA2771C; so may a kick gap s8 of 105 or more with the point sampled in step 19
            // less than 2 m from him (sp+240 < 512). Otherwise that point must be within 0x100000 of him, or the opposing man
            // within 0x40000 of him (his 0x158 entry), else 0. Returns Next to go on with step 22.
            Flow ballOffTheKickLine()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                ldB(v1, opponent() + kClass);
                r.s32(v0, 9);
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 4);
                    PES6_CALL(kRandomBelow, 0xA277F0);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0xA277F8, 0xA2771C);
                        return aimAtBall();
                    }
                    r.u64(at, r.s(s8) < 105);
                    PES6_BACK(0xA27800, 0xA274A4);
                }
                else
                    r.u64(at, r.s(s8) < 105);
                if (!r(at))
                {
                    SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 240));
                    r.u64(v0, r(v0) < 512);
                    if (r(v0) != 0)
                        return aimAtBall();
                }
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 240));
                r.u64(v1, r(v0) & 0xFFFFFFFFull);
                r.s32(v0, 0x100000);
                r.u64(v0, r(v1) < r(v0));
                if (r(v0) == 0)
                {
                    ldB(v1, opponent() + kId);
                    r.s32(v0, 0x40000);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v1, r.u32(v1) + self);
                    ldW(v1, r.u32(v1) + kDistanceSqTo);
                    r.u64(v0, r(v1) < r(v0));
                    if (r(v0) == 0)
                        return leaveWith(0);
                }
                return Flow::Next;
            }

            // Step 22 (0xA27500). s2 = the heading of the tackle. A kick gap s7 of 112 or more posts the aim point at once
            // (the common tail with the opposing man, 1). The opposing man's body within 49 of the ball bearing s0 does the
            // same. Otherwise: with the kick gap s8 of 112 or more the tackle goes sideways (the kick heading turned 90
            // degrees to the side his own approach lies, s2 = s3 +- 0x4000); under that it goes for a point on the kick
            // line: the ball 8 frames ahead (an opposing man in motion 99 / 98 / 101 rolls for it with his +0x60 byte),
            // else moved 0.7 * the distance he would need (7 * sqrt(ballTime) / 10) along s3; s2 = his bearing to it.
            Flow chooseTackleHeading()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                r.u64(v0, r(s7) & 0xFFFF);
                r.u64(at, r.s(v0) < 112);
                if (!r(at))
                {
                    r.u64(a0, r(s4));
                    c->f[12] = c->f[21];
                    c->f[13] = c->f[20];
                    PES6_CALL(kAngleTo, 0xA2780C);
                    r.u64(t1, r(v0) & 0xFFFF);
                    PES6_TRY(postAtPoint(0xA2783C, s2, false));
                    return leaveWith(1);
                }
                PES6_TRY(headingGap(0xA27514, r(s0), u16(opponent() + kHeading)));
                if (gapBelow(49))
                {
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    PES6_TRY(postAtPoint(0xA27870, s2, true));
                    return leaveWith(1);
                }
                r.u64(v0, r.s(s8) < 112);
                if (!r(v0))
                {
                    // sideways: s2 = s3 turned by +-90 degrees
                    ldH(t0, self + kApproachHeading);
                    ldB(v0, kTicks4);
                    r.u64(t1, r(s3) & 0xFFFF);
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    r.s32(a3, 0x10000);
                    r.u64(a2, 0x8001);
                    r.s32(a1, 1);
                    r.s32(a0, uint32_t(-1));
                    r.s32(t0, r.u32(t1) - r.u32(t0));
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(a3, r.u32(t0) + r.u32(a3));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(a3, r(a3) & 0xFFFF);
                    c->f[21] = f32(r.u32(v0) + kBallForecastX);
                    r.u64(a2, r.s(a3) < r.s(a2));
                    c->f[20] = f32(r.u32(v0) + kBallForecastZ);
                    if (r(a2) != 0)
                        SET_GPR_VEC(c, a1, GPR_VEC(c, a0));
                    r.s32(v1, r.u32(a1) << 14);
                    r.s32(v1, r.u32(t1) + r.u32(v1));
                    r.u64(s2, r(v1) & 0xFFFF);
                    return Flow::Next;
                }
                // a point on the kick line (f21 / f20), s2 = his bearing to it
                ldW(v1, opponent() + kInfo);
                r.s32(v0, 99);
                ldH(v1, r.u32(v1) + 0x30);
                bool rolled = false;
                if (r(v1) == r(v0))
                    rolled = true;
                else
                {
                    r.s32(v0, 98);
                    if (r(v1) == r(v0))
                        rolled = true;
                    else
                    {
                        r.s32(v0, 101);
                        rolled = r(v1) == r(v0);
                    }
                }
                bool aimAtBallNow = false;
                if (rolled)
                {
                    ldB(v0, self + kByte60);
                    r.s32(v0, r.u32(v0) - 20);
                    r.u64(a0, uint64_t(int64_t(int16_t(r.u32(v0)))));
                    PES6_CALL(kRollPercent, 0xA275CC);
                    aimAtBallNow = r(v0) != 0;
                }
                if (aimAtBallNow)
                {
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks8);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[20] = f32(r.u32(v0) + kBallForecastZ);
                    c->f[21] = f32(r.u32(v0) + kBallForecastX);
                }
                else
                {
                    // his ballTime (step 17b kept it under 0x190001: never negative) as a float, then its square root
                    SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 272));
                    toFpu(0, r.u32(v0));
                    cvtSW(12, 0);
                    PES6_CALL(kSqrtOfFloat, 0xA2762C);
                    truncWS(0, 0);
                    r.s32(v0, 0x66660000u);
                    r.u64(v0, r(v0) | 0x6667);
                    r.s32(a0, fromFpu(0));
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v1, r.u32(v1) - r.u32(a0));
                    r.mult(0, r.u32(v0), r.u32(v1));
                    r.s32(v1, r.u32(v1) >> 31);
                    r.u64(v0, c->hi);
                    r.u64(a0, r(s3));
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 2));
                    r.s32(s0, r.u32(v0) + r.u32(v1));
                    r.u64(a1, r(s0));
                    PES6_CALL(kScaledCosine, 0xA2766C);
                    toFpu(0, r.u32(v0));
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    r.u64(a0, r(s3));
                    r.u64(a1, r(s0));
                    ldB(v0, kTicks8);
                    cvtSW(1, 0);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[0] = f32(r.u32(v0) + kBallForecastX);
                    c->f[21] = FPU_ADD_S(c->f[0], c->f[1]);
                    PES6_CALL(kScaledSine, 0xA2769C);
                    toFpu(0, r.u32(v0));
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks8);
                    cvtSW(1, 0);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                    c->f[20] = FPU_ADD_S(c->f[0], c->f[1]);
                }
                r.u64(a0, r(s4));
                c->f[12] = c->f[21];
                c->f[13] = c->f[20];
                PES6_CALL(kAngleTo, 0xA276D0);
                r.u64(s2, r(v0) & 0xFFFF);
                return Flow::Next;
            }

            // Step 23 (0xA276DC). The chosen heading s2 must be within 64 of his body heading (else 0); a fast man
            // (speed >= 4353) also needs his travel direction within 64 of it. Then sp+336 must be set ("near"), else 0, and the
            // tackle starts.
            Flow tackleGates()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                PES6_TRY(headingGap(0xA276E0, u16(self + kHeading), r(s2)));
                if (!gapBelow(64))
                    return leaveWith(0);
                ldW(v0, self + kSpeed);
                r.u64(at, r.s(v0) < 4353);
                if (!r(at))
                {
                    ldH(a0, self + kMoveDir);
                    PES6_TRY(headingGap(0xA27880, r(a0), r(s2)));
                    if (!gapBelowV0(64))
                        return leaveWith(0);
                    PES6_BACK(0xA27890, 0xA27708);
                }
                ldW(v0, sp + 336);
                if (r(v0) == 0)
                    return leaveWith(0);
                ldB(t1, self + kTeam);
                return startTackleToTheBall();
            }

            // 0xA278A0. The tackle towards the ball. 0x9B36C0 samples the contact point of motion 727 (a 16 half-frame step,
            // mirrored by the squad record's bit +0x68) into 0x591E6C / 0x591E74; the contact point must be within 2.6 m of the
            // target point (f21 / f20) (distance < 673), the second man within 2 m (513), else 0. Then the player's
            // animation info is mirrored and its motion changed against his partner's (727 <-> 733), his body heading, travel
            // direction and +0x2C turn toward s2, his speed is limited and the action is set: class 13, sub-state 7 in
            // motion 727, 12 otherwise (1).
            Flow startTackleToTheBall()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                const uint32_t team = u8(self + kTeam), slot = u8(self + kSlot);
                const uint32_t squad = kSquadTable + 26880 * team + 840 * slot;
                const uint32_t mirror = u8(squad + 0x68) & 1;
                r.s32(t1, 105 * team);
                r.s32(v1, kSquadTable + 26880 * team);
                r.u64(v0, mirror);
                r.u64(t0, mirror);
                r.u64(a0, r(s4));
                r.s32(a1, 727);
                r.s32(a2, 16);
                r.u64(a3, r(s2));
                PES6_CALL(kSampleContactPoint, 0xA278F4);
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                c->f[0] = FPU_SUB_S(f32(kKickPointZ), c->f[20]);
                c->f[1] = FPU_SUB_S(f32(kKickPointX), c->f[21]);
                c->f_acc = FPU_MUL_S(c->f[0], c->f[0]);
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
                PES6_CALL(kSqrtOfFloat, 0xA27918);
                truncWS(0, 0);
                r.s32(s0, fromFpu(0));
                r.u64(at, r(s0) < 673);
                if (!r(at))
                    return leaveWith(0);
                ldB(v1, self + kSide);
                r.s32(v0, kSelectedPair);
                ldB(a0, self + kId);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                ldB(v0, r.u32(v0));
                if (r(a0) != r(v0))
                {
                    r.u64(at, r(s0) < 513);
                    if (!r(at))
                        return leaveWith(0);
                }
                // the animation info: the mirror bit
                r.s32(a3, 105 * team);
                r.s32(a2, kSquadTable);
                r.s32(a0, kSquadTable + 26880 * team);
                ldW(v0, self + kInfo);
                r.s32(a1, 727);
                r.u64(v1, mirror);
                g.write<uint8_t>(r.u32(v0) + 0x2D, uint8_t(r(v1)));
                ldW(v0, partner() + kInfo);
                ldH(v1, r.u32(v0) + 0x30);
                if (r(v1) == r(a1))
                {
                    ldW(a0, self + kInfo);
                    r.s32(a1, 733);
                    r.u64(a2, 0);
                    PES6_CALL(kSwitchMotion, 0xA27A00);
                }
                else
                {
                    r.s32(v0, 733);
                    if (r(v1) == r(v0))
                    {
                        ldW(a0, self + kInfo);
                        r.u64(a2, 0);
                        PES6_CALL(kSwitchMotion, 0xA279EC);
                    }
                    else
                    {
                        r.s32(a0, 2);
                        PES6_CALL(kRandomBelow, 0xA27A10);
                        ldW(a0, self + kInfo);
                        if (r(v0) != 0)
                        {
                            r.s32(a1, 727);
                            r.u64(a2, 0);
                            PES6_CALL(kSwitchMotion, 0xA27A28);
                        }
                        else
                        {
                            r.s32(a1, 733);
                            r.u64(a2, 0);
                            PES6_CALL(kSwitchMotion, 0xA27A3C);
                        }
                    }
                }
                ldB(a0, self + kHeldTicks);
                r.s32(v0, 4352);
                ldW(a1, self + kSpeed);
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(v0, r.s(a1) < r.s(v0));
                if (r(v0) == 0)
                {
                    ldH(a0, self + kMoveDir);
                    PES6_TRY(headingGap(0xA27A70, r(a0), r(s2)));
                    if (gapBelow(33))
                    {
                        ldH(a1, self + kMoveDir);
                        PES6_TRY(headingGap(0xA27A8C, u16(self + kHeading), r(a1)));
                        if (gapBelow(17))
                            ldH(s2, self + kMoveDir);
                    }
                }
                ldH(a1, self + kHeading);
                r.u64(a0, r(s2));
                r.s32(a2, 4096);
                PES6_CALL(kHeadingTurnToward, 0xA27AB0);
                g.write<uint16_t>(self + kHeading, uint16_t(r(v0)));
                ldW(v0, self + kSpeed);
                r.u64(v0, r.s(v0) < 7424);
                r.s32(a2, r(v0) != 0 ? 4096u : 2048u);
                ldH(a1, self + kMoveDir);
                r.u64(a0, r(s2));
                PES6_CALL(kHeadingTurnToward, 0xA27AD4);
                g.write<uint16_t>(self + kMoveDir, uint16_t(r(v0)));
                r.u64(a0, r(s2));
                ldH(a1, self + kHeading);
                r.u64(s1, r(v0) & 0xFFFF);
                r.s32(a2, 12288);
                PES6_CALL(kHeadingTurnToward, 0xA27AEC);
                g.write<uint16_t>(self + kHeading2C, uint16_t(r(v0)));
                ldH(a1, self + kHeading2C);
                ldH(a0, self + kHeading);
                PES6_CALL(kHeadingGap, 0xA27AFC);
                r.u64(v1, r(v0) & 0xFFFF);
                r.s32(v1, r.u32(v1) >> 4);
                r.s32(v0, 3);
                g.write<uint16_t>(self + kHeading38, uint16_t(r(v1)));
                g.write<uint8_t>(self + kByte66, uint8_t(r(v0)));
                ldW(v0, self + kSpeed);
                ldW(a1, self + 0x58);
                r.s32(a0, r.u32(v0) + 1536);
                PES6_CALL(kMinS32, 0xA27B20);
                ldH(a2, self + kMoveDir);
                r.u64(a1, r(s1));
                r.u64(a0, r(s4));
                r.u64(a3, r(v0));
                r.s32(t0, 48);
                r.u64(t1, 0);
                PES6_CALL(kReachPlan, 0xA27B3C);
                ldW(v1, sp + 364);
                r.s32(a0, r.u32(s0) << 8);
                r.divideUnsigned(r.u32(a0), r.u32(v1));
                r.u64(a0, c->lo);
                r.u64(a1, r(v0));
                PES6_CALL(kMinS32, 0xA27B54);
                ldW(a1, self + 0x58);
                r.u64(a0, r(v0));
                PES6_CALL(kMinS32, 0xA27B60);
                ldW(a0, self + kSpeed);
                r.s32(v1, r.u32(v0) + 2048);
                r.u64(at, r(v1) < r(a0));
                if (r(at))
                    r.s32(v0, r.u32(a0) - 2048);
                g.write<uint32_t>(self + kSpeed, r.u32(v0));
                r.s32(a1, kSelectedPair);
                ldB(a2, self + kSide);
                r.s32(a0, 1);
                r.s32(v0, 0x590000);
                r.s32(v1, 727);
                r.s32(a2, r.u32(a2) ^ 1);
                r.s32(a2, r.u32(a2) << 1);
                r.s32(a1, r.u32(a1) + r.u32(a2));
                ldB(a1, r.u32(a1));
                g.write<uint8_t>(self + kTargetId, uint8_t(r(a1)));
                g.write<uint32_t>(self + kWord94, r.u32(a0));
                g.write<uint32_t>(self + kWord9C, r.u32(a0));
                ldB(v0, kHolder);
                g.write<uint32_t>(self + kWordA8, r.u32(v0));
                g.write<uint8_t>(self + kByte4D, 0);
                ldW(v0, self + kInfo);
                ldH(a0, r.u32(v0) + 0x30);
                // the action: class 13 (tackle), sub-state 7 in motion 727, 12 in any other
                if (r(a0) == r(v1))
                {
                    r.s32(v1, 13);
                    PES6_BACK(0xA27BF8, 0xA27B98);
                    r.s32(v0, 7);
                }
                else
                {
                    r.s32(v0, 733);
                    if (r(a0) == r(v0))
                    {
                        PES6_BACK(0xA27C04, 0xA27B84);
                        r.s32(v1, 13);
                    }
                    else
                    {
                        r.s32(v1, 13);
                        PES6_BACK(0xA27C0C, 0xA27B88);
                    }
                    r.s32(v0, 12);
                }
                g.write<uint8_t>(self + kClass, uint8_t(r(v1)));
                g.write<uint16_t>(self + kSubState, uint16_t(r(v0)));
                r.s32(v0, 1);
                return Flow::Leave;
            }

            // Step 24 (0xA27CBC). The committed challenge. First the own goalkeeper's chance: s8 = his own goalkeeper's
            // record (0xAFBAB0 twice, as the original asks); if the keeper will be within 0x24000 (2.4 m) of the ball 16
            // frames ahead and the ball is not behind his goal line (direction * x16 > -13401), the keeper has it: 0.
            // Then sp+336 must be set, else 0.
            Flow committedChallenge()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                PES6_CALL(kOwnKeeperId, 0xA27CBC);
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                    r.s32(v1, 1);
                else
                {
                    ldB(a0, self + kId);
                    PES6_CALL(kOwnKeeperId, 0xA27CD4);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(v1, c->hi);
                }
                const uint32_t slot = r.u32(v1);
                r.s32(v0, slot << 3);
                r.s32(a0, kMatchPlayers);
                r.s32(v1, r.u32(v0) + r.u32(v1));
                r.s32(a1, r.u32(v1) << 6);
                ldB(v1, kTicks16);
                r.s32(s8, kMatchPlayers + slot * kMatchPlayerSize);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                truncWS(1, 1);
                truncWS(0, 0);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s8));
                PES6_CALL(kDistanceSqToPoint, 0xA27D30);
                r.u64(v0, uint64_t(int64_t(int32_t(r(v0)))));
                r.s32(at, 0x20000);
                r.u64(at, r(at) | 0x4000);
                r.u64(at, r(v0) < r(at));
                if (r(at))
                {
                    const uint32_t keeper = r.u32(s8);
                    ldSH(v1, keeper + kGoalDirection);
                    r.s32(v0, 0x590000);
                    ldB(a0, kTicks16);
                    ldW(a1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    toFpu(1, r.u32(v1));
                    r.s32(v0, 0xC6510000u);
                    cvtSW(2, 1);
                    r.u64(v0, r(v0) | 0x6400);
                    toFpu(0, r.u32(v0));
                    r.s32(v0, r.u32(a0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(a1));
                    c->f[1] = f32(r.u32(v0) + kBallForecastX);
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return leaveWith(0);
                }
                ldW(v0, sp + 336);
                if (r(v0) == 0)
                    return leaveWith(0);
                return Flow::Next;
            }

            // Step 25 (0xA27DA8). The run plan of the challenge: as in step 22 an opposing man in motion 99 / 98 / 101 may
            // roll (his +0x60 byte - 20 as a percent) for the aim at the ball 4 frames ahead (s0 = his bearing to it); the
            // plan 0xA9E080 (player, s0, moveDir, min(speed + 1536, +0x58), 64, 0) is asked and its result kept at sp+316.
            // Then the contact point of motion 733 is sampled and the distance of it to the target (f21 / f20) measured:
            // s8 = that distance. The body heading must be within 64 of the aim s0 (else 0), and the opposing man must not
            // be clearly farther from the ball 4 frames ahead than he is (his dist^2 + 0x4000 under the opponent's, else 0).
            Flow planTheRun()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                ldW(v1, opponent() + kInfo);
                r.s32(v0, 99);
                ldH(v1, r.u32(v1) + 0x30);
                bool rolled = r(v1) == r(v0);
                if (!rolled)
                {
                    r.s32(v0, 98);
                    rolled = r(v1) == r(v0);
                }
                if (!rolled)
                {
                    r.s32(v0, 101);
                    rolled = r(v1) == r(v0);
                }
                if (rolled)
                {
                    ldB(v0, self + kByte60);
                    r.s32(v0, r.u32(v0) - 20);
                    r.u64(a0, uint64_t(int64_t(int16_t(r.u32(v0)))));
                    PES6_CALL(kRollPercent, 0xA27DE8);
                    if (r(v0) != 0)
                    {
                        ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                        ldB(v0, kTicks4);
                        r.u64(a0, r(s4));
                        r.s32(v0, r.u32(v0) << 2);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        c->f[21] = f32(r.u32(v0) + kBallForecastX);
                        c->f[20] = f32(r.u32(v0) + kBallForecastZ);
                        c->f[12] = c->f[21];
                        c->f[13] = c->f[20];
                        PES6_CALL(kAngleTo, 0xA27E1C);
                        r.u64(s0, r(v0) & 0xFFFF);
                    }
                }
                ldW(v0, self + kSpeed);
                ldW(a1, self + 0x58);
                r.s32(a0, r.u32(v0) + 1536);
                PES6_CALL(kMinS32, 0xA27E30);
                ldH(a2, self + kMoveDir);
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                r.u64(a3, r(v0));
                r.s32(t0, 64);
                r.u64(t1, 0);
                PES6_CALL(kReachPlan, 0xA27E4C);
                const uint32_t team = u8(self + kTeam), slot = u8(self + kSlot);
                const uint32_t mirror = u8(kSquadTable + 26880 * team + 840 * slot + 0x68) & 1;
                g.write<uint32_t>(sp + 316, r.u32(v0));
                r.s32(t1, 105 * team);
                r.s32(v1, kSquadTable + 26880 * team);
                r.u64(a0, r(s4));
                r.s32(a1, 733);
                r.s32(a2, 16);
                r.u64(a3, r(s0));
                r.u64(v0, mirror);
                r.u64(t0, mirror);
                PES6_CALL(kSampleContactPoint, 0xA27EB0);
                r.s32(v0, 0x590000);
                r.s32(v1, 0x590000);
                c->f[0] = FPU_SUB_S(f32(kKickPointZ), c->f[20]);
                c->f[1] = FPU_SUB_S(f32(kKickPointX), c->f[21]);
                c->f_acc = FPU_MUL_S(c->f[0], c->f[0]);
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1]));
                PES6_CALL(kSqrtOfFloat, 0xA27ED4);
                truncWS(0, 0);
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(s8, fromFpu(0));
                g.write<uint16_t>(sp + 320, uint16_t(r(v0)));
                PES6_TRY(headingGap(0xA27EF0, u16(self + kHeading), r(s0)));
                if (!gapBelowV0(64))
                    return leaveWith(0);
                ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                r.s32(v1, 0x590000);
                g.write128(sp + 208, g.reg128(v0));
                ldB(v0, kTicks4);
                r.s32(v0, r.u32(v0) << 2);
                g.write128(sp + 224, g.reg128(v0));
                SET_GPR_VEC(c, v1, _mm_adds_epu8(GPR_VEC(c, v0), GPR_VEC(c, 0)));
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 208));
                r.s32(v0, r.u32(v1) + r.u32(v0));
                c->f[1] = f32(r.u32(v0) + kBallForecastX);
                c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                truncWS(1, 1);
                truncWS(0, 0);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s4));
                PES6_CALL(kDistanceSqToPoint, 0xA27F48);
                SET_GPR_VEC(c, a0, g.read<__m128i>(sp + 224));
                r.u64(v0, r(v0) & 0xFFFFFFFFull);
                SET_GPR_VEC(c, v1, g.read<__m128i>(sp + 208));
                r.u64(v0, r(v0) + 16384);
                g.write128(sp + 192, g.reg128(v0));
                r.s32(v1, r.u32(a0) + r.u32(v1));
                c->f[1] = f32(r.u32(v1) + kBallForecastX);
                c->f[0] = f32(r.u32(v1) + kBallForecastZ);
                truncWS(1, 1);
                truncWS(0, 0);
                r.s32(a1, fromFpu(1));
                r.s32(a2, fromFpu(0));
                r.u64(a0, r(s2));
                PES6_CALL(kDistanceSqToPoint, 0xA27F84);
                r.u64(v1, r(v0) & 0xFFFFFFFFull);
                SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 192));
                r.u64(at, r(v0) < r(v1));
                if (r(at))
                    return leaveWith(0);
                ldH(a0, self + kMoveDir);
                return Flow::Next;
            }

            // 0xA284B0 and its twins: post the aim at the target point with the opposing man (s2), return 1.
            Flow postWithOpponent()
            {
                PES6_TRY(postAtPoint(0xA284D8, s2, true));
                return leaveWith(1);
            }

            // Step 26 (0xA27FAC). The challenge proper. If his travel direction is 80 or more off the aim s0, the speed must
            // be low: speed < 4096 - 16 * (the gap) else 0. Then, unless the opposing man is close (his 0x158 entry under
            // 0x40000, or the ball 4 frames ahead within 0x40000 of him), he marks himself as sliding (0xA5BA90 mode 2) in
            // line with the ball: the aim within 17 of the kick heading s3 (after a random(2)), or the aim near the ball's
            // heading (49 / 33) and a random(6) = 0; or, with his approach s6 lined up on the opposing man's bearing and
            // heading (33 each) but not with the ball's (80), mode 4 (remembering s0 at 0x59226E). Everything else goes to the
            // block test of step 27.
            Flow closeInOnTheBall()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                PES6_TRY(headingGap(0xA27FAC, r(a0), r(s0)));
                if (!gapBelow(80))
                {
                    ldW(v0, self + kSpeed);
                    ldH(a0, self + kMoveDir);
                    r.u64(a1, r(s0));
                    g.write128(sp + 176, g.reg128(v0));
                    PES6_TRY(headingGap(0xA28458, r(a0), r(a1)));
                    r.u64(v1, gap);
                    r.s32(v0, 4096);
                    r.s32(v1, r.u32(v1) << 4);
                    r.s32(v1, r.u32(v0) - r.u32(v1));
                    SET_GPR_VEC(c, v0, g.read<__m128i>(sp + 176));
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (r(at))
                        return leaveWith(0);
                    PES6_BACK(0xA28478, 0xA27FC4);
                }
                ldB(v1, opponent() + kId);
                r.s32(v0, 0x40000);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v1, r.u32(v1) + self);
                ldW(v1, r.u32(v1) + kDistanceSqTo);
                r.u64(v0, r(v1) < r(v0));
                bool toBlockTest = r(v0) != 0;
                if (!toBlockTest)
                {
                    ldW(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    ldB(v0, kTicks4);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    c->f[1] = f32(r.u32(v0) + kBallForecastX);
                    c->f[0] = f32(r.u32(v0) + kBallForecastZ);
                    truncWS(1, 1);
                    truncWS(0, 0);
                    r.s32(a1, fromFpu(1));
                    r.s32(a2, fromFpu(0));
                    r.u64(a0, r(s4));
                    PES6_CALL(kDistanceSqToPoint, 0xA28010);
                    r.s32(v1, 0x40000);
                    r.u64(v0, r(v0) < r(v1));
                    toBlockTest = r(v0) != 0;
                }
                if (toBlockTest)
                    return blockTest();
                PES6_TRY(headingGap(0xA2802C, r(s0), r(s3)));
                if (gapBelow(17))
                {
                    r.s32(a0, 2);
                    PES6_CALL(kRandomBelow, 0xA28488);
                    if (r(v0) != 0)
                        return leaveWith(0);
                    r.u64(a0, r(s4));
                    r.s32(a1, 2);
                    PES6_CALL(kMarkSliding, 0xA284A0);
                    return leaveWith(1);
                }
                r.u64(at, r(s8) < 513);
                bool toRandom;
                if (!r(at))
                {
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    PES6_TRY(headingGap(0xA28058, r(s0), u16(r.u32(v0) + kBallHeading)));
                    toRandom = gapBelow(49);
                    if (!toRandom)
                    {
                        ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                        PES6_TRY(headingGap(0xA28078, r(s0), u16(r.u32(v0) + kBallHeading)));
                        toRandom = gapBelow(33);
                    }
                }
                else
                {
                    ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    PES6_TRY(headingGap(0xA28078, r(s0), u16(r.u32(v0) + kBallHeading)));
                    toRandom = gapBelow(33);
                }
                if (toRandom)
                {
                    r.s32(a0, 6);
                    PES6_CALL(kRandomBelow, 0xA28090);
                    if (r(v0) == 0)
                    {
                        r.u64(a0, r(s4));
                        r.s32(a1, 2);
                        PES6_CALL(kMarkSliding, 0xA280A4);
                        return leaveWith(1);
                    }
                }
                ldB(v0, opponent() + kId);
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + self);
                ldH(a1, r.u32(v0) + kBearingTo);
                PES6_TRY(headingGap(0xA280C4, r(s6), r(a1)));
                if (gapBelow(33))
                {
                    ldH(a1, opponent() + kHeading);
                    PES6_TRY(headingGap(0xA280E0, r(s6), r(a1)));
                    if (gapBelow(33))
                    {
                        ldW(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                        PES6_TRY(headingGap(0xA28100, r(s6), u16(r.u32(v0) + kBallHeading)));
                        if (!gapBelowV0(80))
                        {
                            r.s32(v0, 0x590000);
                            r.u64(a0, r(s4));
                            g.write<uint16_t>(0x59226E, uint16_t(r(s0)));
                            r.s32(a1, 4);
                            PES6_CALL(kMarkSliding, 0xA28124);
                            return leaveWith(1);
                        }
                    }
                }
                return blockTest();
            }

            // The partner-side mirror test of the block: his +0x2D animation flag = (the far-goal bearing 0xA9C660 minus the
            // aim s0, plus a full turn, as a u16) is below 0x8001.
            Flow mirrorAgainstFarGoal(uint32_t site)
            {
                const uint32_t self = me();
                r.u64(a0, r(s4));
                PES6_CALL(kFarGoalBearing, site);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r(s0) & 0xFFFF);
                r.s32(v1, r.u32(v1) - r.u32(v0));
                r.s32(v0, 0x10000);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.u64(a0, r(v0) & 0xFFFF);
                r.u64(v1, 0x8001);
                ldW(v0, self + kInfo);
                r.u64(v1, r.s(a0) < r.s(v1));
                g.write<uint8_t>(r.u32(v0) + 0x2D, uint8_t(r(v1)));
                return Flow::Next;
            }

            // Step 27 (0xA28134). The block test. The opposing man's body within 41 of the aim, or a kick gap s7 of 112 or
            // more, posts the aim at once (1). Otherwise his animation is set up by his partner's motion: the partner in
            // 727 -> he switches to 733; the partner in 733 -> he switches to 727 (mode 6) and the mirror flag follows the far
            // goal; any other partner: the first selected man with a contact within 0x19001 and random(3) != 0 does the
            // same, else motion 729; the second man only switches to 733. Then the finish of step 28.
            Flow blockTest()
            {
                const uint32_t self = me();
                PES6_TRY(headingGap(0xA28138, r(s0), u16(opponent() + kHeading)));
                if (gapBelow(41))
                    return postWithOpponent();
                r.u64(v0, r(s7) & 0xFFFF);
                r.u64(at, r.s(v0) < 112);
                if (!r(at))
                    return postWithOpponent();
                ldW(v0, partner() + kInfo);
                r.s32(a1, 727);
                ldH(v0, r.u32(v0) + 0x30);
                if (r(v0) == r(a1))
                {
                    ldW(a0, self + kInfo);
                    r.s32(a1, 733);
                    r.u64(a2, 0);
                    PES6_CALL(kSwitchMotion, 0xA281C8);
                    return finishChallenge();
                }
                r.s32(a2, 733);
                if (r(v0) == r(a2))
                {
                    ldW(a0, self + kInfo);
                    r.s32(a2, 6);
                    PES6_CALL(kSwitchMotion, 0xA28188);
                    PES6_TRY(mirrorAgainstFarGoal(0xA28190));
                    return finishChallenge();
                }
                ldB(v1, self + kSide);
                r.s32(v0, kSelectedPair);
                ldB(a0, self + kId);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                ldB(v0, r.u32(v0));
                if (r(a0) != r(v0))
                {
                    // the second man: only the animation switches (mirror flag from the squad record)
                    ldW(a0, self + kInfo);
                    r.u64(a1, r(a2));
                    r.u64(a2, 0);
                    PES6_CALL(kSwitchMotion, 0xA284EC);
                    const uint32_t team = u8(self + kTeam), slot = u8(self + kSlot);
                    const uint32_t mirror = u8(kSquadTable + 26880 * team + 840 * slot + 0x68) & 1;
                    r.s32(a2, 105 * team);
                    r.s32(a1, kSquadTable);
                    r.s32(a0, kSquadTable + 26880 * team);
                    ldW(v0, self + kInfo);
                    r.u64(v1, mirror);
                    g.write<uint8_t>(r.u32(v0) + 0x2D, uint8_t(r(v1)));
                    PES6_BACK(0xA28544, 0xA28280);
                    return finishChallenge();
                }
                r.u64(v0, r(s8) & 0xFFFFFFFFull);
                r.s32(at, 0x10000);
                r.u64(at, r(at) | 0x9001);
                r.u64(at, r(v0) < r(at));
                bool switchTo727 = false;
                if (r(at))
                {
                    r.s32(a0, 3);
                    PES6_CALL(kRandomBelow, 0xA28214);
                    switchTo727 = r(v0) != 0;
                }
                ldW(a0, self + kInfo);
                if (switchTo727)
                {
                    r.s32(a1, 727);
                    r.s32(a2, 6);
                    PES6_CALL(kSwitchMotion, 0xA2822C);
                }
                else
                {
                    r.s32(a1, 729);
                    r.u64(a2, 0);
                    PES6_CALL(kSwitchMotion, 0xA28244);
                }
                PES6_TRY(mirrorAgainstFarGoal(0xA28250));
                return finishChallenge();
            }

            // Step 28 (0xA28280). The finish of the challenge. The animation is committed (0xA207390, mode 8). The body
            // heading turns toward the aim s0 by 2048 + 12 * (the squad byte +0x6B rescaled to 20); the travel direction and
            // the +0x2C direction follow (4096 each when his speed is above 6400 - 12 * held ticks, else only +0x2C by 8192).
            // The speed becomes the run plan's (sp+316) limited by the time to the contact point: s8 * 256 / ticks17 / the
            // game's ticks constant (0x591BEC), kept within 1024 below the present speed; the travel direction is
            // taken from sp+320. The action is set: class 13, sub-state 7 / 16 / 12 in motion 727 / 729 / 733 (12 else) and
            // the call returns 1.
            Flow finishChallenge()
            {
                const uint32_t self = me();
                const uint32_t sp = r.u32(spr);
                ldW(a0, self + kInfo);
                r.s32(a1, 8);
                PES6_CALL(kCommitMotion, 0xA28284);
                const uint32_t team = u8(self + kTeam), slot = u8(self + kSlot);
                const uint32_t attribute = u8(kSquadTable + 26880 * team + 840 * slot + 0x6B);
                r.s32(a2, 105 * team);
                r.s32(a0, kSquadTable);
                r.s32(a1, 20);
                r.s32(v1, kSquadTable + 26880 * team);
                r.u64(v0, attribute);
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(kRescaleRating, 0xA282D4);
                ldH(a1, self + kHeading);
                r.s32(v1, r.u32(v0) << 1);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.u64(a0, r(s0));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + 2048);
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(kHeadingTurnToward, 0xA282F4);
                g.write<uint16_t>(self + kHeading, uint16_t(r(v0)));
                ldB(a0, self + kHeldTicks);
                r.s32(v0, 6400);
                ldW(a1, self + kSpeed);
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(v0) < r.s(a1));
                if (r(at))
                {
                    ldH(a1, self + kMoveDir);
                    r.u64(a0, r(s0));
                    r.s32(a2, 4096);
                    PES6_CALL(kHeadingTurnToward, 0xA28330);
                    ldH(a1, self + kHeading);
                    r.u64(a0, r(s0));
                    g.write<uint16_t>(sp + 320, uint16_t(r(v0)));
                    r.s32(a2, 4096);
                    PES6_CALL(kHeadingTurnToward, 0xA28344);
                    g.write<uint16_t>(self + kHeading2C, uint16_t(r(v0)));
                }
                else
                {
                    ldH(a1, self + kHeading);
                    r.u64(a0, r(s0));
                    r.s32(a2, 8192);
                    PES6_CALL(kHeadingTurnToward, 0xA28358);
                    g.write<uint16_t>(self + kHeading2C, uint16_t(r(v0)));
                }
                ldH(a1, self + kHeading2C);
                ldH(a0, self + kHeading);
                PES6_CALL(kHeadingGap, 0xA28368);
                r.u64(v0, r(v0) & 0xFFFF);
                r.s32(v0, r.u32(v0) >> 4);
                g.write<uint16_t>(self + kHeading38, uint16_t(r(v0)));
                // s8, the truncated square root of the distance to the contact point, is never negative
                toFpu(0, r.u32(s8));
                cvtSW(2, 0);
                ldW(v0, sp + 364);
                toFpu(0, r.u32(v0));
                c->f[1] = f32(kTicksPerSecondF);
                cvtSW(0, 0);
                r.s32(v0, 0x4F000000u);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[1] = g.fdiv(c->f[1], c->f[0]);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                {
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                    r.s32(v0, 0x80000000u);
                    truncWS(0, 0);
                    r.s32(v1, fromFpu(0));
                    r.u64(v1, r(v1) | r(v0));
                    ldW(v0, sp + 316);
                }
                else
                {
                    truncWS(0, 1);
                    r.s32(v1, fromFpu(0));
                    ldW(v0, sp + 316);
                }
                r.u64(at, r(v0) < r(v1));
                if (r(at))
                    r.u64(v1, r(v0));
                ldW(v0, self + kSpeed);
                r.s32(v0, r.u32(v0) - 1024);
                r.u64(at, r(v1) < r(v0));
                if (r(at))
                    r.u64(v1, r(v0));
                ldH(v0, sp + 320);
                r.s32(a3, kSelectedPair);
                r.s32(a2, 1);
                r.s32(a1, 3);
                r.s32(a0, 13);
                g.write<uint16_t>(self + kMoveDir, uint16_t(r(v0)));
                g.write<uint32_t>(self + kSpeed, r.u32(v1));
                r.s32(v0, 0x590000);
                ldB(t0, self + kSide);
                r.s32(v1, 727);
                r.s32(t0, r.u32(t0) ^ 1);
                r.s32(t0, r.u32(t0) << 1);
                r.s32(a3, r.u32(a3) + r.u32(t0));
                ldB(a3, r.u32(a3));
                g.write<uint8_t>(self + kTargetId, uint8_t(r(a3)));
                g.write<uint32_t>(self + kWord94, r.u32(a2));
                g.write<uint32_t>(self + kWord9C, r.u32(a2));
                g.write<uint8_t>(self + kByte66, uint8_t(r(a1)));
                ldB(v0, kHolder);
                g.write<uint32_t>(self + kWordA8, r.u32(v0));
                g.write<uint8_t>(self + kByte4D, 0);
                g.write<uint8_t>(self + kClass, uint8_t(r(a0)));
                ldW(v0, self + kInfo);
                ldH(a0, r.u32(v0) + 0x30);
                uint32_t second; // the branch of the shared exit 0xA27BA4 (backward in the original)
                if (r(a0) == r(v1))
                {
                    r.s32(v0, 7);
                    PES6_BACK(0xA285B0, 0xA28448);
                    second = 0xA28448;
                }
                else
                {
                    r.s32(v0, 729);
                    if (r(a0) == r(v0))
                    {
                        r.s32(v0, 16);
                        PES6_BACK(0xA285BC, 0xA28440);
                        second = 0xA28440;
                    }
                    else
                    {
                        r.s32(v0, 733);
                        if (r(a0) == r(v0))
                        {
                            PES6_BACK(0xA285C8, 0xA28434);
                            r.s32(v0, 12);
                        }
                        else
                        {
                            r.s32(v0, 12);
                            PES6_BACK(0xA285D0, 0xA28438);
                        }
                        second = 0xA28438;
                    }
                }
                g.write<uint16_t>(self + kSubState, uint16_t(r(v0)));
                PES6_BACK(second, 0xA27BA4);
                return leaveWith(1);
            }

            // ================================================================================================
            // The call: the ladder of the steps above. Every step that decides ends the call with Leave (v0 = 0 / 1).
            Flow run()
            {
                PES6_TRY(ballIsLive());
                PES6_TRY(opposingManInLine());
                PES6_TRY(ballWithinReach());
                ballDistanceFromOwnGoalLine();
                PES6_TRY(nobodyOnTheBall());
                PES6_TRY(cpuKeptHoldsBack());
                selectOpposingMan();
                if (r(a1) != 0)
                    PES6_TRY(cpuKeptNearOwnGoal());
                else
                    PES6_TRY(padManNearOwnGoal());
                PES6_TRY(onlyTheSelectedMenGo());
                PES6_TRY(partnerAlreadyTackling());
                PES6_TRY(sampleBallAhead17());
                PES6_TRY(ballRollingIntoOwnGoal());
                PES6_TRY(partnerCloserAndInLine());
                PES6_TRY(opponentKickHeading());
                PES6_TRY(contestedOrLooseBall());
                PES6_TRY(distanceGates());
                PES6_TRY(opponentPlaysTheBall());
                PES6_TRY(ballAgainstKickLine());
                PES6_TRY(whoIsNearTheBall());
                PES6_TRY(blockTheLine());
                PES6_TRY(pointOnTheKickLine());
                if (r(s5) != 0)
                {
                    PES6_TRY(postAtPoint(0xA277E0, s2, true));
                    return leaveWith(1);
                }
                bool aligned;
                PES6_TRY(nearBallAlignedWithKick(aligned));
                if (aligned)
                {
                    PES6_TRY(committedChallenge());
                    PES6_TRY(planTheRun());
                    return closeInOnTheBall();
                }
                PES6_TRY(ballOffTheKickLine());
                PES6_TRY(chooseTackleHeading());
                return tackleGates();
            }
        };

        // 0xA26180. How a player without the ball decides to go for it.
        Result tryBallIntervention(Guest &g)
        {
            Frame frame{g, 368, 160, 9, 2};
            if (!frame.enter())
                return Result::Declined;
            Intervene call(g);
            if (call.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xA28608);
        }
    }

    void addInterveneRewrites()
    {
        Rewrite r{.name = "Pes6Player_TryBallIntervention", .group = "ivx", .addr = 0xA26180, .run = tryBallIntervention,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
