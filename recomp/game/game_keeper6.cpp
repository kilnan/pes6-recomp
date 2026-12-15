// Two keeper moves of the carrier AI, both in game.ovl and both called by the keeper's choosers
// (game_keeper3.cpp / game_keeper4.cpp):
//
//   0x9DBDA0  Pes6Keeper_CommitTargetMove(keeper, TARGET)
//             called by the "ball is free" chooser 0x9DDCF0 once TARGET (a 24-byte candidate point: x, y, z floats, then
//             +0xC the cost, +0x10 the ticks to reach it) is planned. It decides whether the keeper commits to a movement
//             now: 1 = yes (he published a point, a "case" in +0x4A and the act bit, or released to the own side's ranked
//             man), 0 = no (the caller goes on with its calm branch).
//   0x9D9C50  Pes6Keeper_CoverApproach(keeper, opponent)
//             the keeper's own approach / cover move (also reached with command word 4352 from 0x9DDCF0, and from the
//             choosers 0x9DF1F0 / 0x9DFC70). It writes only the keeper's record: the case of the "Point" question
//             (+0x4A) and, for the commits, the act bit +0xB0 = 0x10000.
//
// Conventions as game_keeper*.cpp: u16 headings (0x10000 = a full turn), distances in 1/256 m (value / 256 m, squared
// in the same unit squared), hex offsets, direction = the keeper's +0x14 (+1 / -1, the way he attacks along x). The
// player records are 576 bytes at 0x58E5B0 (index = id % 23, id 255 = record 1). Resumable: every call goes through the
// table at its own original call site (PES6_CALL), every backward branch of the original, taken, is a PES6_BACK (32
// cycles, possible stop) with the original resume label. All registers, including the 128-bit halves (untouched here:
// only the lq of the epilogue writes them), HI/LO, the FPU registers, the accumulator and FCR31 are left as the
// original leaves them (the register lines are the "footprint": the callees read the arguments and the later code can
// see the scratch registers). Left out because unreachable in the original: the unsigned-to-float branch after `bltz` on
// a zero-extended `lbu` byte (0x9DA09C, 0x9DA0F4, 0x9DA188, 0x9DC0A4). The negative-product branch at 0x9D9FF4 (the
// factor is 32 minus a gap that is at most 32, so never negative) is kept as the original has it.
//
// 0x9DBDA0, how he decides (s0 = his rating, s6 = direction, s7 / s5 / s1 below):
//   1. rating = the squad attribute +0x81 rescaled by 0x288670 (40); s7 = "TARGET is deep": direction * TARGET.x below
//      -44.1 m + 20 * rating / 256 m and |TARGET.z| under 9.16 m + 2 * rating / 256 m; s5 = "TARGET is very deep":
//      direction * TARGET.x below -37.1 m and |TARGET.z| under 20.16 m; s1 = sqrt(cost) (the distance to TARGET).
//   2. ball not in action 4, his reaction timer (+0x46) run out to the reload value, he can handle the ball (+0x4C), s5 set
//      and his reaction counter (+0xAC) equal to the reload: with s1 under 512, or direction * TARGET.x under -51.6 m
//      and |TARGET.z| under 15.2 m, he acts on TARGET at once: the point goes into the ball object (+0x1454 / +0x145C,
//      meeting step +0x68), case 13 and the act bit. A far TARGET (s1 256 or more), a late timer, a closer ball owner
//      than him (+0x110) or a long reach (+0x114 1024 or more) ends the call with 1, otherwise class 157 / 130 release
//      to the own ranked man (0x9D8F10, flag 1).
//   3. in ball action 4, a ball heading at him (heading gap 80 or more, +0x30 set, he can handle it, the forecast ball x at
//      most 53.6 m out unless his +0x114 is 6144 or more): with s1 192 or more, or under 192 and his +0x2A less than
//      64 from the ball's last bearing (+0xA8): case 15, the point in the ball object, release to the ranked man (flag
//      s5), result 1; otherwise result 0.
//   4. else the movement test: his time to TARGET (s1 = 0.9 * speed scaled, ticks) against the distance (sqrt of the
//      squared distance to TARGET) divided by his reach (the squad byte +0x8C: 148 + byte / 4 cm, via 0x284380); class
//      157 and the ticks table bias s1; if the ball owner distance, the speed and the time tests all pass, a ball
//      point + release (case 14 + act bit, result 1) else 0.
//
// 0x9D9C50, how it decides (M = the record of the opposing side's first man, 0x591E4F[2 * (side ^ 1)]):
//   1. 0x90BA50 (keeper, opponent id, 5) first (result unused).
//   2. M is on the ball (0x591E4C) and the keeper's +0x1B4 byte of that side is not him: case 0 and out.
//   3. M not on the ball: the heading gap between the ball and M's +0x26 under 33 picks the 0x592274 / 0x592278 spot:
//      the ball forecast at tick 0x5926E4 / 0x5926EB (by M's +0x110 against 8 m squared); else with M's +0x110 under 8 m
//      squared at tick 0x5926E0. Nobody on the ball or the ball in action 1: with his +0x114 above 6144, not the
//      opponent touching last (0xA09950) and his own-goal distance squared under 0x900000: case 6 and the act bit.
//   4. then a ladder of cut-outs (case 0): a per-side flag 0x591EFD with +0x114 of 6144 or more, 0xB27740 zero, and the
//      forecast |z| at 0x5926E4 beyond 20.16 m + 32 * (class 157 ? 8 : 0).
//   5. the spot is led by the opponent's velocity (+0xF0 / +0xF8) times the 0x5926E0 byte, the bearing to the point on his
//      goal line ahead (-13337 * direction) is taken (0x9B34C0, stored in 0x59226E) and, with the ball moving (+0x50
//      1537 or more) and the gap under 33, the spot is pushed by a random fraction; the final gaps (the keeper's heading
//      against the spot bearing, the heading words +0x128 of both) choose case 5 or 2 and the act bit, or case 0.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    void addKeeper6Rewrites();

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
            // div rs, rt as the recompiled code (a zero divisor and INT_MIN / -1 included)
            void divide(uint32_t dividendBits, uint32_t divisorBits)
            {
                const int32_t dividend = int32_t(dividendBits), divisor = int32_t(divisorBits);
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
            // mult rd, rs, rt: the three-operand form (rd = $zero: only HI/LO)
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                s32(rd, uint32_t(int32_t(p)));
            }
        };

        // The frame: ra, the saved s registers (128 bit each) and the saved float registers f20...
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
            Next,    // go on with the next step
            Leave,   // the call is over: the epilogue
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees ------------------------------------------------------------------------------------------------
        constexpr uint32_t kRecordRank = 0x90BA50;           // (keeper, record id, 5): result unused here
        constexpr uint32_t kLastTouchIsOpponent = 0xA09950;  // Pes6Match_LastTouchIsOpponent(keeper)
        constexpr uint32_t kOwnGoalDistanceSq = 0xA9B980;    // Pes6Player_GetOwnGoalDistanceSquared(keeper)
        constexpr uint32_t kTeamGate = 0xB27740;             // (keeper): zero ends the cover move with case 0
        constexpr uint32_t kPointBearing = 0x9B34C0;         // Pes6Math_PointBearing: heading from (f12, f13) to (f14, f15)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;      // Pes6Heading_DistanceCoarse(a, b)
        constexpr uint32_t kRandomBelow = 0xBBB8C0;          // Pes6Random_Below(n)
        constexpr uint32_t kRescaleRating = 0x288670;        // Pes6Attribute_Rescale(attr & 0x7F, n)
        constexpr uint32_t kSqrt = 0x1CD9E0;                 // sqrt (f12 -> f0)
        constexpr uint32_t kReachScale = 0x284380;           // (reach in cm / 180 + 32, 0): the reach as a distance
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;    // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kReleaseToRecord = 0x9D8F10;      // Pes6Ai_ReleaseToRecord(keeper, record, flag)
        constexpr uint32_t kFramesToTicks = 0x2AE670;        // frames -> ticks (not random)

        // ---- the keeper record --------------------------------------------------------------------------------------
        constexpr uint32_t kSquadSlot = 0x11;        // u8 slot of the player in his squad (840 bytes per record)
        constexpr uint32_t kSquadSide = 0x12;        // u8 squad (26880 bytes per squad)
        constexpr uint32_t kSide = 0x13;             // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;    // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;            // u8 the action class
        constexpr uint32_t kHeadingAim = 0x26;       // u16
        constexpr uint32_t kHeadingIntoGoal = 0x30;  // u16: the ball heads into the goal
        constexpr uint32_t kHeadingOwn = 0x2A;       // u16 the player's heading
        constexpr uint32_t kReactionTimer = 0x46;    // u8
        constexpr uint32_t kPointCase = 0x4A;        // u8 the case of the "Point" question
        constexpr uint32_t kCanHandle = 0x4C;        // u8
        constexpr uint32_t kReactionClock = 0x4E;    // u8 compared with the reload value 0x5926DC
        constexpr uint32_t kSpeedWord = 0x58;        // s32
        constexpr uint32_t kReactionCounter = 0xAC;  // s32
        constexpr uint32_t kAimHeading = 0xA8;       // u16
        constexpr uint32_t kActFlags = 0xB0;         // u32 bit 0x10000: the keeper acts
        constexpr uint32_t kPosX = 0xE0;             // float
        constexpr uint32_t kPosZ = 0xE8;             // float
        constexpr uint32_t kVelX = 0xF0;             // float per tick
        constexpr uint32_t kVelZ = 0xF8;             // float per tick
        constexpr uint32_t kBallDistanceSq = 0x110;  // u32 squared distance to the ball
        constexpr uint32_t kBallProximity = 0x114;   // u32 a time / distance to the ball (512..6145 thresholds)
        constexpr uint32_t kHeadingWord = 0x10C;     // u16
        constexpr uint32_t kHeadingWords = 0x128;    // u16[id]
        constexpr uint32_t kTableByOpponent = 0x158; // u32[id]
        constexpr uint32_t kOwnerByOppositeSide = 0x1B4; // u8, 11 bytes per side
        constexpr uint32_t kMarker1FD = 0x1FD;       // u8 (2: the late-ticks branch)
        constexpr uint32_t kSquadSkillByte = 129;    // +0x81, low 7 bits: the skill attribute
        constexpr uint32_t kSquadReachByte = 140;    // +0x8C, bits 7..2: reach height = 148 + (byte >> 2) cm
        constexpr uint32_t kSquadByte83 = 131;       // +0x83, low 7 bits: another attribute

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallSpeedWord = 0x50;    // s32
        constexpr uint32_t kBallHeading = 0x58;      // u16
        constexpr uint32_t kBallMeetingStep = 0x68;  // u8
        constexpr uint32_t kBallActFlag = 0x70;      // u8
        constexpr uint32_t kBallAction = 0x84;       // u16
        constexpr uint32_t kBallPredictedX = 0x47C;  // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;  // float[tick]
        constexpr uint32_t kKeeperPointX = 0x1454;   // float
        constexpr uint32_t kKeeperPointZ = 0x145C;   // float

        // ---- globals ------------------------------------------------------------------------------------------------
        constexpr uint32_t kBallOwnerId = 0x591E4C;     // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kFirstManBySide = 0x591E4F;  // u8[2 * side]
        constexpr uint32_t kSideFlag = 0x591EFD;        // u8[side]
        constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 576 bytes each
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kStoredPointX = 0x592274;    // float: the spot the cover move watches
        constexpr uint32_t kStoredPointZ = 0x592278;    // float
        constexpr uint32_t kStoredBearing = 0x59226E;   // u16: bearing of the spot to the goal-line point
        constexpr uint32_t kPitchScale = 0x591BEC;      // float
        constexpr uint32_t kTickThreshold = 0x5926D8;   // float
        constexpr uint32_t kReactionReload = 0x5926DC;  // u8 reaction reload value
        constexpr uint32_t kTickByteE0 = 0x5926E0;      // u8 ticks
        constexpr uint32_t kTickByteE4 = 0x5926E4;      // u8 ticks
        constexpr uint32_t kTickByteE8 = 0x5926E8;      // u8 ticks
        constexpr uint32_t kTickByteEB = 0x5926EB;      // u8 ticks
        constexpr uint32_t kTickByteEC = 0x5926EC;      // u8 ticks
        constexpr uint32_t kTickByteFC = 0x5926FC;      // u8 ticks

        // float constants as bit patterns (the original builds them with lui + ori)
        constexpr uint32_t kGoalLinePointX = 0xC6506400; // -13337 (-52.1 m)
        constexpr uint32_t kBoxHalfWidthBase = 0x45A14000; //  5160 (20.16 m)
        constexpr uint32_t kDeepLineBase = 0xC6306400;   // -11289 (-44.1 m)
        constexpr uint32_t kDeepHalfWidth = 0x45128000;  //   2344 (9.16 m)
        constexpr uint32_t kVeryDeepLineX = 0xC6146400;  //  -9497 (-37.1 m)
        constexpr uint32_t kVeryDeepHalfWidth = 0x459D4000; // 5000
        constexpr uint32_t kActLineX = 0xC64C6400;       // -13209 (-51.6 m)
        constexpr uint32_t kActHalfWidth = 0x4470C000;   //    963 (3.76 m)
        constexpr uint32_t kForecastLimitX = 0x46566400; // 13721
        constexpr uint32_t kLateLineX = 0xC63C6400;      // -12057 (-47.1 m)
        constexpr uint32_t kLeadScaleHigh = 0x46086400;  //  8985
        constexpr uint32_t kLeadScaleLow = 0xC6086400;   // -8985
        constexpr uint32_t kRetreatTicks = 0x43200000;   //  160

        // ---- the machine glue shared by the two functions ----------------------------------------------------------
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
            uint32_t ballPtrAddr() const { return r.u32(gp) + uint32_t(kBallObjectPtr); }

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
            void lbu(int rd, uint32_t addr) { r.u64(rd, u8(addr)); }
            void lhu(int rd, uint32_t addr) { r.u64(rd, u16(addr)); }
            void lh(int rd, uint32_t addr) { r.s32(rd, uint32_t(int32_t(s16(addr)))); }
            void lw(int rd, uint32_t addr) { r.s32(rd, u32(addr)); }
            void sb(uint32_t addr, int rt) { g.write<uint8_t>(addr, uint8_t(r.u32(rt))); }
            void sh(uint32_t addr, int rt) { g.write<uint16_t>(addr, uint16_t(r.u32(rt))); }
            void sw(uint32_t addr, int rt) { g.write<uint32_t>(addr, r.u32(rt)); }
            void mfhi(int rd) { r.u64(rd, c->hi); }
            void mflo(int rd) { r.u64(rd, c->lo); }
            // `lui reg,hi; ori reg,reg,lo`: a float constant (or a value) in a register
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            // `lw reg,-32252(gp)`: the ball object
            void lwBall(int reg) { lw(reg, ballPtrAddr()); }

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
            void divS(int fd, int fs, int ft) { c->f[fd] = g.fdiv(c->f[fs], c->f[ft]); }
            bool ltS(int fa, int fb) { return r.compare(FPU_C_OLT_S(c->f[fa], c->f[fb])); }
            bool leS(int fa, int fb) { return r.compare(FPU_C_OLE_S(c->f[fa], c->f[fb])); }
            // adda.s fs, ft / madd.s fd, fs, ft
            void addaS(int fs, int ft) { FPU_SET_ACC(c, FPU_ADD_S(c->f[fs], c->f[ft])); }
            void maddS(int fd, int fs, int ft) { c->f[fd] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[fs], c->f[ft])); }

            // `lwc1 f,addr; trunc.w.s f,f; mfc1 reg,f; blezl reg (negu reg); mtc1 fM,reg; cvt.s.w fD,fM`:
            // a float read as a whole number, made non-negative, back as a float in fD
            void absFloat(uint32_t addr, int reg, int fLoad, int fMove, int fDest)
            {
                lwc1(fLoad, addr);
                cvtWS(fLoad, fLoad);
                mfc1(reg, fLoad);
                if (int32_t(r.u32(reg)) <= 0)
                    negu(reg, reg);
                mtc1(fMove, r.u32(reg));
                cvtSW(fDest, fMove);
            }
            // `bltzl v0` + the unsigned-to-float trick: f12 = (float)(uint32)v0 (a negative value is halved keeping its
            // low bit, converted and doubled)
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
            // `div rs,rt; ...; mfhi rd`: the record index of an id byte already in `val` (255 = record 1)
            void recordIndex(int dst, int val, int c23)
            {
                if (r(val) == 255)
                {
                    li(dst, 1);
                }
                else
                {
                    li(c23, 23);
                    r.divide(r.u32(val), 23);
                    mfhi(dst);
                }
            }
        };

        // ================================================================================================================
        // 0x9D9C50: the cover / approach move
        // ================================================================================================================
        struct CoverApproach : Machine
        {
            using Machine::Machine;

            uint32_t keeper() const { return r.u32(s3); }
            uint32_t opp() const { return r.u32(s2); }    // the record handed in (a1)
            uint32_t manRec() const { return r.u32(s0); } // the opposing side's first man's record

            // case +0x4A = 0 and out (0x9D9E34 / 0x9D9214 / ...)
            Flow leaveCase0()
            {
                sb(keeper() + kPointCase, 0);
                return Flow::Leave;
            }
            // case a0 + the act bit and out (0x9DA1E8): a0 already holds the case
            Flow leaveWithCase()
            {
                lui(v1, 1);
                sb(keeper() + kPointCase, a0);
                sw(keeper() + kActFlags, v1);
                return Flow::Leave;
            }
            Flow leaveWithCase(int32_t number)
            {
                li(a0, number);
                return leaveWithCase();
            }

            // The spot the keeper watches (0x592274 / 0x592278) = the ball forecast at the tick byte `tickByte`.
            void storeForecastSpot(uint32_t tickByte)
            {
                lui(v1, 0x59);
                lw(a2, ballPtrAddr());
                lbu(a1, tickByte);
                lui(a0, 0x59);
                sll(a1, a1, 2);
                lui(v1, 0x59);
                addu(a1, a1, a2);
                lwc1(0, r.u32(a1) + kBallPredictedX);
                swc1(kStoredPointX, 0);
                lwc1(0, r.u32(a1) + kBallPredictedZ);
                swc1(kStoredPointZ, 0);
            }
            // M's squared ball distance under 8 m squared + 1 (0x40001), as `lw v1; lui at,4; ori at,at,1; sltu`
            bool manNearBall()
            {
                lw(v1, manRec() + kBallDistanceSq);
                lui(at, 4);
                ori(at, at, 1);
                sltu(at, v1, at);
                return r(at) != 0;
            }

            Flow run()
            {
                // 1. the rank question: 0x90BA50(keeper, id of the record handed in, 5)
                li(a2, 5);
                move(s2, a1);
                lbu(a1, r.u32(a1));
                move(s3, a0);
                PES6_CALL(kRecordRank, 0x9D9C78);
                return findOpposingFirstMan();
            }

            // 0x9D9C80. s0 = the record of the first man of the opposing side (0x591E4F[2 * (side ^ 1)]).
            Flow findOpposingFirstMan()
            {
                lbu(a1, keeper() + kSide);
                lui(a0, 0x59);
                addiu(a0, a0, 7759);
                li(v1, 255);
                xori(a3, a1, 1);
                sll(a1, a3, 1);
                addu(a0, a0, a1);
                lbu(a0, r.u32(a0));
                recordIndex(a1, a0, v1);
                sll(v1, a1, 3);
                lui(a0, 0x59);
                addu(a1, v1, a1);
                addiu(a0, a0, -6736);
                sll(a2, a1, 6);
                lui(v1, 0x59);
                addu(s0, a0, a2);
                lbu(a1, r.u32(v1) + 7756); // the player on the ball
                lbu(a0, manRec());
                if (r(a0) == r(a1))
                {
                    // the opposing first man is on the ball: unless the keeper's byte for that side is him, nothing to do
                    sll(v1, a3, 2);
                    addu(v1, v1, a3);
                    sll(v1, v1, 1);
                    addu(v1, v1, a3);
                    addu(v1, v1, s3);
                    lbu(v1, r.u32(v1) + kOwnerByOppositeSide);
                    if (r(a1) != r(v1))
                        return leaveCase0();
                    return spotNearBall();
                }
                lwBall(v0);
                return ballElsewhere();
            }

            // 0x9D9E3C. The man is not on the ball: the heading gap between the ball's heading and his +0x26.
            Flow ballElsewhere()
            {
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, manRec() + kHeadingAim);
                PES6_CALL(kHeadingDistance, 0x9D9E40);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 33);
                if (r(at) != 0)
                {
                    PES6_BACK(0x9D9E50, 0x9D9D10);
                    return spotNearBall();
                }
                if (!manNearBall())
                {
                    PES6_BACK(0x9D9E68, 0x9D9D84);
                    return ballFreeOrHeld();
                }
                storeForecastSpot(kTickByteE0);
                PES6_BACK(0x9D9E98, 0x9D9D84);
                return ballFreeOrHeld();
            }

            // 0x9D9D10. The man is near the ball (his squared distance under 8 m squared): the forecast at tick E4,
            // else at tick EB.
            Flow spotNearBall()
            {
                if (manNearBall())
                    storeForecastSpot(kTickByteE4);
                else
                    storeForecastSpot(kTickByteEB);
                return ballFreeOrHeld();
            }

            // 0x9D9D84. Nobody on the ball, or the ball in action 1: with his +0x114 above 6144, not the opponent touching
            // last and his own-goal distance squared under 0x900000 he acts at once (case 6).
            Flow ballFreeOrHeld()
            {
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + 7756);
                bool check = r(v1) != 0;
                if (!check)
                {
                    lwBall(a0);
                    li(v1, 1);
                    lhu(a0, r.u32(a0) + kBallAction);
                    check = r(a0) == r(v1);
                }
                if (check)
                {
                    lw(v1, keeper() + kBallProximity);
                    sltiu(at, v1, 6145);
                    if (r(at) == 0)
                    {
                        move(a0, s3);
                        PES6_CALL(kLastTouchIsOpponent, 0x9D9DB8);
                        if (r(v0) == 0)
                        {
                            move(a0, s3);
                            PES6_CALL(kOwnGoalDistanceSq, 0x9D9DC8);
                            lui(at, 0x90);
                            slt(at, v0, at);
                            if (r(at) != 0)
                            {
                                li(a0, 6);
                                return leaveWithCase();
                            }
                        }
                    }
                }
                return cutOuts();
            }

            // 0x9D9DF4. s0 = 8 in class 157 (the margin of the box test); the cut-outs that end with case 0.
            Flow cutOuts()
            {
                lbu(a0, keeper() + kClass);
                li(v1, 157);
                if (r(a0) != r(v1))
                    move(s0, 0);
                else
                    li(s0, 8);
                lbu(a0, keeper() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7933);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                bool gate = r(v1) != 0;
                if (!gate)
                {
                    lw(v1, keeper() + kBallProximity);
                    sltiu(v1, v1, 6144);
                    gate = r(v1) != 0;
                }
                if (!gate)
                    return leaveCase0(); // 0x9D9E34
                move(a0, s3);
                PES6_CALL(kTeamGate, 0x9D9EA0);
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9D9EA8, 0x9D9E34);
                    return leaveCase0();
                }
                // the forecast |z| at tick E4 must be inside 20.16 m + 32 * margin
                lui(v1, 0x59);
                lwBall(a0);
                lbu(v1, r.u32(v1) + 9956);
                sll(v1, v1, 2);
                addu(v1, v1, a0);
                absFloat(r.u32(v1) + kBallPredictedZ, v1, 0, 1, 2);
                sll(v1, s0, 5);
                mtc1(0, r.u32(v1));
                cvtSW(1, 0);
                luiOri(v1, kBoxHalfWidthBase);
                mtc1(0, r.u32(v1));
                addS(0, 0, 1);
                if (!leS(2, 0))
                {
                    PES6_BACK(0x9D9F10, 0x9D9E34);
                    return leaveCase0();
                }
                return bearingToGoalLine();
            }

            // 0x9D9F18. s0 = the record of the opposing first man again; the bearing from the spot to the point on his
            // goal line ahead (-13337 * direction, 0), stored in 0x59226E and kept in s1.
            Flow bearingToGoalLine()
            {
                lbu(a0, keeper() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759);
                li(v0, 255);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                recordIndex(v1, v1, v0);
                sll(v0, v1, 3);
                lui(a0, 0x59);
                addu(v0, v0, v1);
                addiu(a0, a0, -6736);
                sll(a1, v0, 6);
                lh(v1, keeper() + kGoalDirection);
                luiOri(v0, kGoalLinePointX);
                addu(s0, a0, a1);
                mtc1(0, r.u32(v0));
                mtc1(15, 0);
                lui(v0, 0x59);
                lwc1(12, r.u32(v0) + 8820);
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                lui(v0, 0x59);
                lwc1(13, r.u32(v0) + 8824);
                mulS(14, 0, 1);
                PES6_CALL(kPointBearing, 0x9D9F90);
                lui(v1, 0x59);
                andi(s1, v0, 0xFFFF);
                sh(r.u32(v1) + 8814, v0);
                lwBall(v0);
                lhu(a0, r.u32(v0) + kBallHeading);
                move(a1, s1);
                PES6_CALL(kHeadingDistance, 0x9D9FAC);
                andi(v1, v0, 0xFFFF);
                lwBall(v0);
                lw(v0, r.u32(v0) + kBallSpeedWord);
                slti(at, v0, 1537);
                if (r(at) == 0)
                {
                    andi(s4, v1, 0xFFFF);
                    slti(at, s4, 33);
                    if (r(at) != 0)
                        return pushSpot();
                }
                return keeperVersusSpot();
            }

            // 0x9D9FDC. The ball is moving (+0x50 1537 or more) and its heading is within 32 of the bearing: the spot is
            // pushed by a random fraction ((32 - gap) * (160 + random(32)) / 32) of the way to the point on his goal
            // line (in z), then led by the opposing man's velocity times the tick byte E0.
            Flow pushSpot()
            {
                li(a0, 32);
                PES6_CALL(kRandomBelow, 0x9D9FDC);
                addiu(v1, v0, 160);
                li(v0, 32);
                subu(v0, v0, s4);
                r.mult(v0, v0, v1);
                if (int32_t(r.u32(v0)) >= 0)
                {
                    sra(v1, v0, 5);
                }
                else
                {
                    sra(v1, v0, 5);
                    addiu(v0, v0, 31);
                    sra(v1, v0, 5);
                }
                lui(v0, 0x59);
                lwc1(3, r.u32(v0) + 8824);
                mtc1(0, 0);
                if (!leS(3, 0))
                {
                    // z above the line: toward the edge (8985 - z) scaled
                    mtc1(0, r.u32(v1));
                    luiOri(v0, kLeadScaleHigh);
                    mtc1(2, r.u32(v0));
                    lui(v1, 0x59);
                    cvtSW(0, 0);
                    lui(v0, 0x59);
                    subS(1, 2, 3);
                    mulS(0, 1, 0);
                    divS(1, 0, 2);
                    lwc1(0, r.u32(v1) + 8824);
                    addS(0, 0, 1);
                    swc1(r.u32(v0) + 8824, 0);
                }
                else
                {
                    mtc1(0, r.u32(v1));
                    lui(v0, 0xC608);
                    ori(v1, v0, 0x6400);
                    mtc1(1, r.u32(v1));
                    lui(v0, 0x4608);
                    cvtSW(0, 0);
                    ori(v1, v0, 0x6400);
                    lui(v0, 0x59);
                    addS(1, 1, 3);
                    mulS(1, 1, 0);
                    mtc1(0, r.u32(v1));
                    divS(0, 1, 0);
                    addS(0, 3, 0);
                    swc1(r.u32(v0) + 8824, 0);
                }
                // led by the opposing man's velocity * the tick byte E0: x, then z
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + 9952);
                lwc1(3, opp() + kVelX);
                mtc1(0, r.u32(v0));
                cvtSW(2, 0);
                lui(v0, 0x59);
                lui(v1, 0x59);
                lwc1(1, r.u32(v0) + 8820);
                mtc1(0, 0);
                addaS(0, 1);
                lui(v0, 0x59);
                maddS(0, 3, 2);
                lbu(v0, r.u32(v0) + 9952);
                swc1(r.u32(v1) + 8820, 0);
                lwc1(3, opp() + kVelZ);
                mtc1(0, r.u32(v0));
                cvtSW(2, 0);
                lui(v1, 0x59);
                lui(v0, 0x59);
                lwc1(1, r.u32(v1) + 8824);
                mtc1(0, 0);
                addaS(0, 1);
                maddS(0, 3, 2);
                swc1(r.u32(v0) + 8824, 0);
                return keeperVersusSpot();
            }

            // 0x9DA144. The bearing from the keeper to the spot, its gap to the ball's, the cut-outs of the result.
            Flow keeperVersusSpot()
            {
                lui(v1, 0x59);
                lui(v0, 0x59);
                lwc1(13, r.u32(v0) + 8824);
                lwc1(14, keeper() + kPosX);
                lwc1(15, keeper() + kPosZ);
                lwc1(12, r.u32(v1) + 8820);
                PES6_CALL(kPointBearing, 0x9DA158);
                move(a0, s1);
                move(a1, v0);
                PES6_CALL(kHeadingDistance, 0x9DA164);
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + 7756);
                andi(a1, v0, 0xFFFF);
                if (r(v1) == 0)
                    return commitDecision();
                lui(v1, 0x59);
                lui(a0, 0x59);
                lbu(v1, r.u32(v1) + 9964);
                lwc1(1, r.u32(a0) + 9944);
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (ltS(1, 0))
                {
                    lw(v1, keeper() + kBallProximity);
                    sltiu(at, v1, 513);
                    if (r(at) != 0)
                        return commitDecision();
                }
                andi(s4, a1, 0xFFFF);
                slti(v1, s4, 48);
                if (r(v1) != 0)
                {
                    lhu(a0, keeper() + kHeadingWord);
                    move(a1, s1);
                    PES6_CALL(kHeadingDistance, 0x9DA21C);
                    andi(v1, v0, 0xFFFF);
                    srl(v1, v1, 2);
                    addiu(v1, v1, 16);
                    slt(v1, s4, v1);
                    if (r(v1) != 0)
                    {
                        PES6_BACK(0x9DA234, 0x9DA1F8);
                        return commitDecision();
                    }
                    li(a0, 5);
                    PES6_BACK(0x9DA23C, 0x9DA1E8);
                    return leaveWithCase();
                }
                return leaveWithCase(5);
            }

            // 0x9DA1F8. Without the per-side flag (0x591EFD) case 0; else the table entries (+0x158) of both men decide
            // between case 2 (+ act bit) and case 0.
            Flow commitDecision()
            {
                lbu(a0, keeper() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7933);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                if (r(v1) == 0)
                    return leaveCase0(); // 0x9DA214
                lbu(v1, opp());
                lbu(v0, manRec());
                sll(v1, v1, 1);
                sll(v0, v0, 1);
                addu(v1, v1, s3);
                addu(v0, v0, s3);
                lhu(a1, r.u32(v0) + kHeadingWords);
                lhu(a0, r.u32(v1) + kHeadingWords);
                PES6_CALL(kHeadingDistance, 0x9DA25C);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 5);
                bool decide = r(at) != 0;
                if (!decide)
                {
                    lbu(v1, opp());
                    lui(at, 1);
                    ori(at, at, 0x9001);
                    sll(v1, v1, 2);
                    addu(v1, v1, s0);
                    lw(v1, r.u32(v1) + kTableByOpponent);
                    sltu(at, v1, at);
                    if (r(at) == 0)
                        return leaveWithCase(2); // 0x9DA2CC
                }
                lbu(a1, opp());
                lui(a0, 1);
                lbu(v1, manRec());
                sll(a1, a1, 2);
                addu(a1, a1, s3);
                sll(v1, v1, 2);
                lw(a1, r.u32(a1) + kTableByOpponent);
                addu(v1, v1, s3);
                lw(v1, r.u32(v1) + kTableByOpponent);
                addu(a0, a1, a0);
                sltu(at, v1, a0);
                if (r(at) != 0)
                {
                    PES6_BACK(0x9DA2C4, 0x9DA214);
                    return leaveCase0();
                }
                return leaveWithCase(2);
            }
        };

        Result coverApproach(Guest &g)
        {
            Frame frame{g, 96, 80, 5, 0};
            if (!frame.enter())
                return Result::Declined;
            CoverApproach cover(g);
            if (cover.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DA2F4);
        }

        // ================================================================================================================
        // 0x9DBDA0: commit to a movement toward TARGET?
        // ================================================================================================================
        struct CommitTargetMove : Machine
        {
            using Machine::Machine;

            uint32_t keeper() const { return r.u32(s4); }
            uint32_t target() const { return r.u32(s3); }
            uint32_t mate() const { return r.u32(s2); } // the record of the own side's first man (the release target)

            Flow leaveResult(uint32_t value)
            {
                if (value == 0)
                    move(v0, 0);
                else
                    li(v0, int32_t(value));
                return Flow::Leave;
            }

            Flow run()
            {
                // 1. s2 = the own side's first man (record), s3 = TARGET, s6 = direction
                lui(v1, 0x59);
                addiu(v1, v1, 7759);
                li(v0, 255);
                move(s4, a0);
                lh(s6, r.u32(a0) + kGoalDirection);
                lbu(a0, r.u32(a0) + kSide);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                move(s3, a1);
                recordIndex(a0, v1, v0);
                sll(v1, a0, 3);
                lui(v0, 0x59);
                addu(v1, v1, a0);
                addiu(v0, v0, -6736);
                sll(v1, v1, 6);
                lbu(a2, keeper() + kSquadSide);
                addu(s2, v0, v1);
                lui(a0, 0x59);
                lbu(v1, keeper() + kSquadSlot);
                addiu(a0, a0, 10624);
                li(a1, 40);
                sll(v0, a2, 4);
                subu(a3, v0, a2);
                sll(v0, v1, 4);
                sll(a2, a3, 3);
                subu(v1, v0, v1);
                subu(a2, a2, a3);
                sll(v0, v1, 3);
                sll(a2, a2, 8);
                subu(v0, v0, v1);
                addu(a0, a0, a2);
                sll(v0, v0, 3);
                addu(v0, v0, a0);
                lbu(v0, r.u32(v0) + kSquadSkillByte);
                andi(a0, v0, 0x7F);
                PES6_CALL(kRescaleRating, 0x9DBE78);
                return classify();
            }

            // 0x9DBE80. s0 = rating; s7 = TARGET deep (direction * x under -44.1 m + 20 * rating, |z| under 9.16 m +
            // 2 * rating), s5 = TARGET very deep (x under -37.1 m, |z| under 20 m), s1 = sqrt(cost) = the distance.
            Flow classify()
            {
                move(s0, v0);
                sll(v1, s0, 2);
                luiOri(v0, kDeepLineBase);
                addu(v1, v1, s0);
                sll(v1, v1, 2);
                mtc1(1, r.u32(v1));
                mtc1(2, r.u32(s6));
                cvtSW(1, 1);
                mtc1(0, r.u32(v0));
                cvtSW(2, 2);
                addS(0, 0, 1);
                lwc1(1, target());
                mulS(3, 2, 1);
                bool deep = false;
                if (ltS(3, 0))
                {
                    absFloat(target() + 8, v0, 0, 1, 2);
                    sll(v0, s0, 1);
                    mtc1(0, r.u32(v0));
                    cvtSW(1, 0);
                    luiOri(v0, kDeepHalfWidth);
                    mtc1(0, r.u32(v0));
                    addS(0, 0, 1);
                    deep = ltS(2, 0);
                }
                if (deep)
                    li(s7, 1);
                else
                    move(s7, 0);
                luiOri(v0, kVeryDeepLineX);
                mtc1(0, r.u32(v0));
                bool veryDeep = false;
                if (ltS(3, 0))
                {
                    absFloat(target() + 8, v0, 0, 0, 1);
                    luiOri(v0, kVeryDeepHalfWidth);
                    mtc1(0, r.u32(v0));
                    veryDeep = ltS(1, 0);
                }
                if (veryDeep)
                    li(s5, 1);
                else
                    move(s5, 0);
                lwc1(0, target() + 12);
                cvtSW(12, 0);
                PES6_CALL(kSqrt, 0x9DBF90);
                lwBall(v1);
                cvtWS(0, 0);
                li(a0, 4);
                lhu(v0, r.u32(v1) + kBallAction);
                mfc1(s1, 0);
                if (r(v0) == r(a0))
                    return ballInAction4();
                return actNowTest();
            }

            // 0x9DBFB4. Ball not in action 4: with the reaction timer (+0x46) at the reload value, he can handle the ball,
            // s5 set and the reaction counter (+0xAC) at the reload: s1 under 512 acts at once, else the box test.
            Flow actNowTest()
            {
                lui(a0, 0x59);
                lbu(a1, keeper() + kReactionTimer);
                lbu(a2, r.u32(a0) + 9948);
                if (r(a1) != r(a2))
                    return ballInAction4();
                lbu(a0, keeper() + kCanHandle);
                if (r(a0) == 0)
                    return ballInAction4();
                if (r(s5) == 0)
                    return ballInAction4();
                lw(a0, keeper() + kReactionCounter);
                if (r(a0) != r(a2))
                    return ballInAction4();
                slti(a0, s1, 512);
                if (r(a0) == 0)
                {
                    mtc1(0, r.u32(s6));
                    luiOri(a0, kActLineX);
                    lwc1(1, target());
                    cvtSW(2, 0);
                    mulS(1, 2, 1);
                    mtc1(0, r.u32(a0));
                    if (!ltS(1, 0))
                        return ballInAction4();
                    absFloat(target() + 8, a0, 0, 0, 1);
                    luiOri(a0, kActHalfWidth);
                    mtc1(0, r.u32(a0));
                    if (!ltS(1, 0))
                        return ballInAction4();
                }
                return actOnTarget();
            }

            // 0x9DC060. Publish TARGET as his point (ball object +0x1454 / +0x145C, meeting step +0x68 = TARGET's ticks),
            // case 13 and the act bit. With s1 256 or more, a late reaction timer (0x5926FC over the threshold), a ball owner
            // at least as close (+0x110) or a long reach: result 1; else class 157 / 130 release to the own ranked man.
            Flow actOnTarget()
            {
                lwc1(0, target());
                lui(a0, 1);
                li(v0, 13);
                slti(at, s1, 256);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                lwc1(0, target() + 8);
                lwBall(v1);
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                lw(a1, target() + 16);
                lwBall(v1);
                sb(r.u32(v1) + kBallMeetingStep, a1);
                sw(keeper() + kActFlags, a0);
                sb(keeper() + kPointCase, v0);
                if (r(at) == 0)
                    return leaveResult(1);
                lui(v0, 0x59);
                lui(v1, 0x59);
                lbu(v0, r.u32(v0) + 9980);
                lwc1(1, r.u32(v1) + 9944);
                mtc1(0, r.u32(v0));
                cvtSW(0, 0);
                if (ltS(1, 0))
                    return leaveResult(1);
                lw(v1, keeper() + kBallDistanceSq);
                lw(v0, mate() + kBallDistanceSq);
                sltu(at, v1, v0);
                if (r(at) == 0)
                    return leaveResult(1);
                lw(v0, keeper() + kBallProximity);
                sltiu(at, v0, 1024);
                if (r(at) == 0)
                    return leaveResult(1);
                lbu(v1, keeper() + kClass);
                li(v0, 157);
                if (r(v1) != r(v0))
                {
                    li(v0, 130);
                    if (r(v1) != r(v0))
                        return leaveResult(1);
                }
                move(a0, s4);
                move(a1, s2);
                li(a2, 1);
                PES6_CALL(kReleaseToRecord, 0x9DC568);
                return leaveResult(1);
            }

            // 0x9DC128. (v0 = the ball's action.) In action 4, with a ball heading at him (heading gap 80 or more, +0x30
            // set, he can handle it) and the forecast x at the reload tick within 53.6 m unless his +0x114 is 6144 or more:
            // s1 under 192 and the ball's last bearing 64 or more from his +0x2A act at once (case 15 + release,
            // result 1), a larger s1 ends with 0.
            Flow ballInAction4()
            {
                li(a0, 4);
                if (r(v0) != r(a0))
                    return movementTest();
                lhu(a0, keeper() + kHeadingWord);
                lhu(a1, r.u32(v1) + kBallHeading);
                PES6_CALL(kHeadingDistance, 0x9DC138);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 80);
                if (r(v0) != 0)
                    return movementTest();
                lhu(v0, keeper() + kHeadingIntoGoal);
                if (r(v0) == 0)
                    return movementTest();
                lbu(v0, keeper() + kCanHandle);
                if (r(v0) == 0)
                    return movementTest();
                lui(v0, 0x59);
                lwBall(v1);
                lbu(v0, r.u32(v0) + 9948);
                sll(v0, v0, 2);
                addu(v0, v0, v1);
                absFloat(r.u32(v0) + kBallPredictedX, v0, 0, 0, 1);
                luiOri(v0, kForecastLimitX);
                mtc1(0, r.u32(v0));
                if (leS(1, 0))
                {
                    lw(v0, keeper() + kBallProximity);
                    sltiu(at, v0, 6144);
                    if (r(at) == 0)
                        return movementTest();
                }
                slti(at, s1, 192);
                if (r(at) == 0)
                    return actOnTargetFifteen();
                lhu(a0, keeper() + kHeadingOwn);
                lhu(a1, keeper() + kAimHeading);
                PES6_CALL(kHeadingDistance, 0x9DC1DC);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 64);
                if (r(v0) != 0)
                    return actOnTargetFifteen();
                return leaveResult(0);
            }

            // 0x9DC578. TARGET published (case 15, meeting step cleared), the own ranked man released with flag s5.
            Flow actOnTargetFifteen()
            {
                lwc1(0, target());
                lwBall(a3);
                lui(v1, 1);
                li(v0, 15);
                move(a1, s2);
                move(a2, s5);
                move(a0, s4);
                swc1(r.u32(a3) + kKeeperPointX, 0);
                lwc1(0, target() + 8);
                lwBall(a3);
                swc1(r.u32(a3) + kKeeperPointZ, 0);
                lwBall(a3);
                sb(r.u32(a3) + kBallMeetingStep, 0);
                sw(keeper() + kActFlags, v1);
                sb(keeper() + kPointCase, v0);
                PES6_CALL(kReleaseToRecord, 0x9DC5B0);
                return leaveResult(1);
            }

            // 0x9DC1FC. His time to TARGET: reach scaled (0x284380), the distance to the stored point, the biases.
            Flow movementTest()
            {
                lbu(a3, keeper() + kSquadSide);
                lui(a2, 0x59);
                luiOri(v0, 0xB60B60B7);
                lbu(a1, keeper() + kSquadSlot);
                addiu(a2, a2, 10624);
                li(v1, -688);
                sll(a0, a3, 4);
                subu(a3, a0, a3);
                sll(a0, a1, 4);
                subu(a1, a0, a1);
                sll(a0, a3, 3);
                subu(a3, a0, a3);
                sll(a0, a1, 3);
                subu(a0, a0, a1);
                sll(a1, a3, 8);
                sll(a0, a0, 3);
                addu(a1, a2, a1);
                addu(a0, a0, a1);
                lbu(a0, r.u32(a0) + kSquadReachByte);
                r.u64(a0, (r(a0) << 56) >> 58); // the high six bits: byte >> 2
                addiu(a0, a0, 148);
                r.mult(a0, a0, v1);
                r.mult(0, v0, a0);
                srl(v1, a0, 31);
                mfhi(v0);
                move(a1, 0);
                addu(v0, v0, a0);
                sra(v0, v0, 7);
                addu(v0, v0, v1);
                addiu(a0, v0, 32);
                PES6_CALL(kReachScale, 0x9DC27C);
                lwBall(v1);
                move(s5, v0);
                lui(v0, 0x59);
                lw(a0, keeper() + kSpeedWord);
                lwc1(20, r.u32(v0) + 7148);
                lwc1(22, r.u32(v1) + kKeeperPointX);
                lwc1(21, r.u32(v1) + kKeeperPointZ);
                luiOri(v0, 0x51EB851F);
                sll(v1, a0, 4);
                subu(a0, v1, a0);
                sll(v1, a0, 2);
                subu(v1, v1, a0);
                sll(v1, v1, 1);
                r.mult(0, v0, v1);
                srl(v1, v1, 31);
                mfhi(v0);
                move(a0, s4);
                cvtWS(0, 22);
                sra(v0, v0, 5);
                mfc1(a1, 0);
                cvtWS(0, 21);
                mfc1(a2, 0);
                addu(s1, v0, v1);
                PES6_CALL(kDistanceSqToPoint, 0x9DC2E4);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0x9DC318);
                cvtWS(0, 0);
                lui(v0, 0x4320);
                cvtSW(0, 0);
                mtc1(1, r.u32(s1));
                mulS(2, 20, 0);
                cvtSW(1, 1);
                divS(2, 2, 1);
                mtc1(0, r.u32(v0));
                mulS(0, 0, 20);
                divS(1, 0, 1);
                cvtWS(0, 2);
                cvtSW(0, 0);
                addS(0, 0, 1);
                cvtWS(0, 0);
                mfc1(s1, 0);
                if (int32_t(r.u32(s1)) < 0)
                    move(s1, 0);
                lbu(v1, keeper() + kClass);
                li(v0, 157);
                if (r(v1) != r(v0))
                {
                    // other classes: + the byte E8 minus rating / 10 frames in ticks
                    lui(v0, 0x6666);
                    ori(v0, v0, 0x6667);
                    r.mult(0, v0, s0);
                    srl(v1, s0, 31);
                    mfhi(v0);
                    sra(v0, v0, 2);
                    addu(a0, v0, v1);
                    PES6_CALL(kFramesToTicks, 0x9DC5D8);
                    lui(v1, 0x59);
                    lbu(v1, r.u32(v1) + 9960);
                    subu(v0, v1, v0);
                    addu(s1, s1, v0);
                    PES6_BACK(0x9DC5EC, 0x9DC380);
                }
                return afterClassBias();
            }

            // 0x9DC380. The marker byte +0x1FD: 2 takes the E4 tick off s1 (and jumps to 0x9DC440), 0 adds the 0x5926EC
            // byte when direction * the stored point x is at most -47.1 m.
            Flow afterClassBias()
            {
                lbu(v1, keeper() + kMarker1FD);
                li(v0, 2);
                if (r(v1) == r(v0))
                {
                    lui(v0, 0x59);
                    lbu(v0, r.u32(v0) + 9956);
                    subu(s1, s1, v0);
                    PES6_BACK(0x9DC5FC, 0x9DC440);
                    return distanceToTarget();
                }
                if (r(v1) == 0)
                {
                    mtc1(0, r.u32(s6));
                    luiOri(v0, kLateLineX);
                    cvtSW(0, 0);
                    mulS(1, 0, 22);
                    mtc1(0, r.u32(v0));
                    if (leS(1, 0))
                    {
                        lui(v0, 0x59);
                        lbu(v0, r.u32(v0) + 9964);
                        addu(s1, s1, v0);
                    }
                }
                // the second attribute (+0x83): at least 87 (rescaled to 20) with a rating under 80 adds the E4 byte
                lbu(a2, keeper() + kSquadSide);
                lui(a0, 0x59);
                lbu(v1, keeper() + kSquadSlot);
                addiu(a0, a0, 10624);
                li(a1, 20);
                sll(v0, a2, 4);
                subu(a2, v0, a2);
                sll(v0, v1, 4);
                subu(v1, v0, v1);
                sll(v0, a2, 3);
                subu(a2, v0, a2);
                sll(v0, v1, 3);
                subu(v0, v0, v1);
                sll(v1, a2, 8);
                sll(v0, v0, 3);
                addu(v1, a0, v1);
                addu(v0, v0, v1);
                lbu(v0, r.u32(v0) + kSquadByte83);
                andi(a0, v0, 0x7F);
                PES6_CALL(kRescaleRating, 0x9DC414);
                slti(at, v0, 87);
                if (r(at) == 0)
                {
                    slti(at, s0, 80);
                    if (r(at) != 0)
                    {
                        lui(v0, 0x59);
                        lbu(v0, r.u32(v0) + 9956);
                        addu(s1, s1, v0);
                    }
                }
                return distanceToTarget();
            }

            // 0x9DC440. The distance to TARGET: sqrt of the squared distance; under 320 or its ratio to (s5 + 1) under
            // 6657 goes to the ball-point test (0x9DC604), else the commit test with a2 = 0.
            Flow distanceToTarget()
            {
                lwc1(1, target());
                lwc1(0, target() + 8);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s4);
                PES6_CALL(kDistanceSqToPoint, 0x9DC458);
                unsignedV0ToF12();
                PES6_CALL(kSqrt, 0x9DC48C);
                cvtWS(0, 0);
                mfc1(v1, 0);
                slti(v0, v1, 320);
                if (r(v0) != 0)
                    return ballPointTest();
                addiu(v0, s5, 1);
                r.divide(r.u32(v1), r.u32(v0));
                mflo(v0);
                slti(at, v0, 6657);
                if (r(at) != 0)
                    return ballPointTest();
                move(a2, 0);
                return canHandleTest();
            }

            // 0x9DC604. The forecast ball point at the tick byte EC against his stored point: a2 = 1 (or 0 when the ball
            // point is far, the ball is slow and +0x30 is set).
            Flow ballPointTest()
            {
                lui(v0, 0x59);
                lwBall(v1);
                lbu(v0, r.u32(v0) + 9964);
                sll(v0, v0, 2);
                addu(v0, v0, v1);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s4);
                PES6_CALL(kDistanceSqToPoint, 0x9DC630);
                lui(at, 4);
                ori(at, at, 1);
                sltu(at, v0, at);
                bool one = true;
                if (r(at) == 0)
                {
                    lwBall(v0);
                    lw(v0, r.u32(v0) + kBallSpeedWord);
                    slti(v0, v0, 12288);
                    if (r(v0) == 0)
                    {
                        lhu(v0, keeper() + kHeadingIntoGoal);
                        if (r(v0) != 0)
                            one = false;
                    }
                }
                if (!one)
                {
                    PES6_BACK(0x9DC664, 0x9DC4C4);
                    move(a2, 0);
                    return canHandleTest();
                }
                li(a2, 1);
                PES6_BACK(0x9DC66C, 0x9DC4C8);
                return canHandleTest();
            }

            // 0x9DC4C8. He can handle the ball (+0x4C): the s7 / s5 / s1 test (0x9DC674), else (0x9DC4D4) the case 14 test.
            Flow canHandleTest()
            {
                lbu(v0, keeper() + kCanHandle);
                if (r(v0) != 0)
                {
                    if (r(s7) == 0)
                    {
                        PES6_BACK(0x9DC674, 0x9DC4D4);
                        return caseFourteenTest();
                    }
                    slt(at, s5, s1);
                    if (r(at) == 0)
                    {
                        PES6_BACK(0x9DC680, 0x9DC4F0);
                        return commitBallPoint();
                    }
                    lbu(v1, keeper() + kPointCase);
                    PES6_BACK(0x9DC688, 0x9DC4D8);
                    return caseFourteenTail();
                }
                return caseFourteenTest();
            }

            // 0x9DC4D4. The case of the point is 14 and the reaction clock (+0x4E) is running: commit.
            Flow caseFourteenTest()
            {
                lbu(v1, keeper() + kPointCase);
                return caseFourteenTail();
            }
            Flow caseFourteenTail()
            {
                li(v0, 14);
                if (r(v1) != r(v0))
                    return leaveResult(0); // 0x9DC690
                lbu(v0, keeper() + kReactionClock);
                if (r(v0) == 0)
                    return leaveResult(0);
                return commitBallPoint();
            }

            // 0x9DC4F0. The reaction clock takes the ball-point; the ball's act flag is set, the point published,
            // released to the own ranked man (flag a2, 0 when his +0x114 is 1024 or more), case 14 + act bit, result 1.
            Flow commitBallPoint()
            {
                lui(v0, 0x59);
                lbu(v1, keeper() + kReactionClock);
                lbu(v0, r.u32(v0) + 9948);
                if (r(v1) == r(v0))
                    sb(keeper() + kReactionClock, s5);
                lwBall(v0);
                li(v1, 1);
                sb(r.u32(v0) + kBallActFlag, v1);
                lwBall(v0);
                swc1(r.u32(v0) + kKeeperPointX, 22);
                lwBall(v0);
                swc1(r.u32(v0) + kKeeperPointZ, 21);
                lwBall(v0);
                sb(r.u32(v0) + kBallMeetingStep, s5);
                lw(v0, keeper() + kBallProximity);
                sltiu(v0, v0, 1024);
                if (r(v0) == 0)
                    move(a2, 0);
                move(a1, s2);
                move(a0, s4);
                PES6_CALL(kReleaseToRecord, 0x9DC540);
                lui(v0, 1);
                li(v1, 14);
                sw(keeper() + kActFlags, v0);
                li(v0, 1);
                sb(keeper() + kPointCase, v1);
                return Flow::Leave;
            }
        };

        Result commitTargetMove(Guest &g)
        {
            Frame frame{g, 160, 144, 8, 3};
            if (!frame.enter())
                return Result::Declined;
            CommitTargetMove commit(g);
            if (commit.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DC6C4);
        }
    }

    void addKeeper6Rewrites()
    {
        Rewrite commit{.name = "Pes6Keeper_CommitTargetMove", .group = "k6x", .addr = 0x9DBDA0, .run = commitTargetMove,
                       .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                       .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        commit.image = "game";
        commit.wholeRam = true;
        add(commit);

        Rewrite cover{.name = "Pes6Keeper_CoverApproach", .group = "k6x", .addr = 0x9D9C50, .run = coverApproach,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        cover.image = "game";
        cover.wholeRam = true;
        add(cover);
    }
}

#undef PES6_CALL
#undef PES6_BACK
