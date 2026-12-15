// Two more goalkeeper helpers of the keeper chooser 0x9DDCF0 (game.ovl, game_keeper4.cpp), group "k8x":
//   0x9DABB0  Pes6Ai_KeeperCommitToBall (role inferred): "may the keeper go for the ball now?" The chooser calls it when
//             all four mask bits are set; 1 = he has committed (case 19, act word), 0 = he has not
//   0x9D8F10  Pes6Ai_ReleaseToRecord: the release of the ball to a team-mate (the side's first / second man): orders
//             the receiving player into class 24 ("receive the keeper's ball")
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), except the answers of
// 0x9B30B0 (Pes6Heading_DistanceCoarse), which are in 1/256 of a turn (value * 360 / 256 degrees, 0..128). Distances are
// in 1/256 of a metre (value / 256 m), squared distances in the same unit squared; hex offsets. Both functions are
// resumable: every call goes through the table at its own original call site (PES6_CALL), every taken backward branch
// of the original (an unconditional `b` to an earlier address as well) is a PES6_BACK (32 cycles and a possible stop)
// with the original resume label. All registers (including the 128-bit halves, kept by the 64-bit setters), HI/LO, the
// FPU registers and FCR31 are left as the original leaves them, because the callees read the arguments and the later
// code sees the scratch registers. Unreachable in the original: the unsigned-to-float branch after `bltz` on a
// zero-extended `lbu` byte (two places in 0x9D8F10), left out.
//
// ---- 0x9DABB0 (keeper K, S0, TARGET, CURRENT, savedCost, &flag) -------------------------------------------------------
// S0 = the opposing first man's record; TARGET / CURRENT = two 24-byte candidate points of the chooser (x / y / z floats,
// +0xC the cost = squared distance of the keeper to the point, +0x10 the ticks to reach it, +0x14 the squared distance
// of the point to the middle of his own goal line); savedCost = the chooser's own cost (compared with 25.6 m squared and
// 9 m squared); flag = a byte of the chooser's frame that is set when the interception ran.
//   1. s6 = the keeper's own time to CURRENT: sqrt(CURRENT cost) * the float 0x591BEC / 6656.
//   2. timing (s5). When the ball heads into goal (+0x30) and a point is within 10 m of the goal line middle, or TARGET is
//      within 0.625 m of the keeper while the ball's heading is 159 degrees or more off his aim, or the ball leaves play
//      (0x9BBE90), only the reaction test below runs. Otherwise the timing is right when |CURRENT ticks - s6| is under the
//      tolerance byte 0x5926E4, or s6 is under CURRENT ticks + that byte. The reaction test: CURRENT ticks above the
//      reaction limit byte 0x5926EC while his flag word +0x90 has bit 0. No timing: the answer is 0.
//   3. the ball is coming at him (its heading within 157 degrees of his aim point's, 5888 - 12 * (+0x5C) under his command
//      word +0xA0, and its heading 135 degrees or more off his own): when the ball forecast value (+0xFC, by the TARGET
//      ticks) is high (3073 or more, or 2048..3072 while his timer +0x46 runs) and CURRENT's is above 5120 with CURRENT in
//      front of his goal line (direction * x below -52.6 m), or the forecast is low and CURRENT is inside the box and its
//      forecast above 5120: he commits at once: ball act flag +0x70 = 3, timers +0x46 / +0xAC / +0x3E, act word +0xB0 =
//      0x10000, case +0x4A = 19, motion store +0x3A = 2 or 6 (8 for the high case, which also moves the ball point by
//      640 * cos / sin of the bearing to CURRENT); the answer is 1.
//   4. otherwise his reach height (squad record +0x8C >> 2: -584 * (148 + that) / 183 + 64) is stored as the float
//      0x591E70 (-256 when he cannot handle the ball: 0x9BF770); how soon S0 reaches TARGET (0x9B33A0 + sqrt) tells whether
//      he can race the keeper to it; the ball act flag becomes 2 and the interception 0xAA9F90 runs with the reach height
//      (95 % of his speed word, or 6400 with a3 = 8 / 9 when TARGET is deep in his half or S0 cannot make it), the flag
//      byte is set and +0x90 bit 0 raised; when the ball's keeper point is in front of -52.6 m he turns to it (0x9B3480,
//      ball act flag 3, case 19, act word 0x10000, motion store 6 / 8 by the saved cost): the answer is 1, else 0.
//
// ---- 0x9D8F10 (keeper K, record S1, flag) -----------------------------------------------------------------------------
// Only a keeper that is not busy (+0x10 = 0) in one of the classes 145, 65, 10, 136, 135, 137, 157, 130, or with motion
// 630 / 631 / 632, releases. Nobody on the ball (0x591E4C = 0) and the tick byte 0x5926FC beyond the threshold float
// 0x5926D8 clear the flag. R = his side's second man (0x591E50): when R is not in class 24 and nearer to K than S1 (the
// distance table +0x158), or S1 itself is in class 24, S1 is replaced by R. O = the opposing first man (0x591E4F); s4 =
// the smaller of the two heading gaps (aim +0xA8, aim +0x28) to the ball's heading. Without the flag he tests for a
// release at once (K +0x114 under 512, S1 nearer than O, K +0x110 below O's, the ball speed under 6144 / 3584 with s4 of
// 96 or more, the paired player's word 0xAA3540 of 0x100000 or more) and sets the flag. Then the receiver gates: S1 is not
// K, not 0xA0DF40 / 0xA1B4A0, not the id byte 0x591E18, and, with the flag clear, K +0x114 under 768, S1 within 25.6 m
// squared, not the ball owner, and close in distance and heading; S1's class (2 / 24), the info byte (+0x0D >> 1 in
// 11, 2, 1, 0), the heading gaps and the ball forecast (0x5926E4) decide. The order: S1 +0x16 = 24, +0x18 = 7, +0x46 and
// +0x62 = the play clock 0x591BE4. The routine ends with a second chance for the opposing side's first man: when K is
// close to the ball (+0x114 under 257, else after a heading test), and the receiver's class and info byte allow it, he gets
// the same order.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <cstring>

namespace pes6::rewrite
{
    void addKeeper8Rewrites();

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
            // mult rd, rs, rt: the three-operand form (rd = $zero: only HI/LO)
            void mult(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                s32(rd, uint32_t(int32_t(p)));
            }
        };

        // The frame: ra at raOffset, the saved s registers (128 bit each) below it.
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

        // What a step tells the function to do next.
        enum class Flow
        {
            Next,    // nothing decided here: go on
            Leave,   // the call is over: the epilogue
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- callees ---------------------------------------------------------------------------------------------------
        constexpr uint32_t kSqrt = 0x1CD9E0;               // sqrtf(f12) -> f0
        constexpr uint32_t kFramesToTicks = 0x2AE670;      // frames -> ticks (not random)
        constexpr uint32_t kHeadingDistance = 0x9B30B0;    // Pes6Heading_DistanceCoarse(a, b): 1/256 turn
        constexpr uint32_t kAngleTo = 0x9B3480;            // Pes6Player_AngleTo(player, x, z)
        constexpr uint32_t kDistanceSqToPoint = 0x9B33A0;  // Pes6Player_PlanarDistanceSqToPoint(player, x, z)
        constexpr uint32_t kBallLeavesPlay = 0x9BBE90;     // (keeper): non-zero ends the timing test
        constexpr uint32_t kCanHandleBall = 0x9BF770;      // Pes6Player_CanKeeperHandleBall(keeper, 0)
        constexpr uint32_t kFindInterceptStep = 0xAA9F90;  // Pes6Ball_FindInterceptStep(...)
        constexpr uint32_t kCosineScaled = 0xBBB990;       // Pes6Math_CosineScaled(angle, scale)
        constexpr uint32_t kScaledSine = 0xBBB9C0;         // Pes6Math_ScaledSine(angle, scale)
        constexpr uint32_t kPairedPlayerWord = 0xAA3540;   // Pes6Match_ReadPairedPlayerWord(player)
        constexpr uint32_t kProbeRoleRecord = 0xA0DF40;    // Pes6Player_ProbeRoleRecord(player)
        constexpr uint32_t kIsActionRestricted = 0xA1B4A0; // Pes6Player_IsActionRestricted(player)
        constexpr uint32_t kIsKeeperRestricted = 0xA0E070; // (player): non-zero keeps the release from happening

        // ---- the keeper / player record (MatchPlayer, 576 bytes) -------------------------------------------------------
        constexpr uint32_t kId = 0x00;
        constexpr uint32_t kInfo = 0x04;               // pointer to the player's info record (+0x30 u16 motion id, +0x04 -> +0x0D)
        constexpr uint32_t kBusy = 0x10;               // u8
        constexpr uint32_t kSquadSlot = 0x11;          // u8
        constexpr uint32_t kSquadSide = 0x12;          // u8 squad (26880 bytes per squad)
        constexpr uint32_t kSide = 0x13;               // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;      // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;              // u8 the action class
        constexpr uint32_t kClassArg = 0x18;           // u16 (7 with the order "receive")
        constexpr uint32_t kHeadingAim = 0x26;         // u16
        constexpr uint32_t kHeadingAim2 = 0x28;        // u16
        constexpr uint32_t kHeading = 0x2A;            // u16 the player's heading
        constexpr uint32_t kHeadingIntoGoal = 0x30;    // u16 non-zero: the ball heads into the goal
        constexpr uint32_t kMotionStore = 0x3A;        // u16 2 / 6 / 8
        constexpr uint32_t kMotionTick = 0x3E;         // u8
        constexpr uint32_t kReactionTimer = 0x46;      // u8
        constexpr uint32_t kPointCase = 0x4A;          // u8 the case of the "Point" question (19 = go for the ball)
        constexpr uint32_t kCanHandle = 0x4C;          // u8
        constexpr uint32_t kSpeedWord = 0x58;          // s32
        constexpr uint32_t kByte5C = 0x5C;             // u8
        constexpr uint32_t kReceiveClock = 0x62;       // u8 (the play clock, set with the order "receive")
        constexpr uint32_t kFlags90 = 0x90;            // u32 bit 0
        constexpr uint32_t kCommandWord = 0xA0;        // u32
        constexpr uint32_t kAimHeading = 0xA8;         // u16 the heading of the point ahead
        constexpr uint32_t kReactionCounter = 0xAC;    // s32
        constexpr uint32_t kActFlags = 0xB0;           // u32 bit 0x10000: the keeper acts
        constexpr uint32_t kBallDistance = 0x110;      // u32
        constexpr uint32_t kHeadingWord = 0x10C;       // u16
        constexpr uint32_t kTicksWord = 0x114;         // u32 a time/distance to the ball
        constexpr uint32_t kDistanceTable = 0x158;     // u32[id]: squared distance of the player to the id
        constexpr uint32_t kHeadingTable = 0x128;      // u16[id] (read as +0x128 + 2 * id)

        // ---- a candidate (TARGET, CURRENT): 24 bytes on the caller's frame ------------------------------------------------
        constexpr uint32_t kCandX = 0, kCandZ = 8, kCandCost = 12, kCandTicks = 16, kCandGoalDistSq = 20;

        // ---- the ball object (the pointer at gp - 32252) ----------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;
        constexpr uint32_t kBallSpeedWord = 0x50;      // s32
        constexpr uint32_t kBallHeading = 0x58;        // u16
        constexpr uint32_t kBallActFlag = 0x70;        // u8
        constexpr uint32_t kBallReachA = 0xFC;         // s32[step]
        constexpr uint32_t kBallPredictedX = 0x47C;    // float[tick]
        constexpr uint32_t kBallPredictedZ = 0xB7C;    // float[tick]
        constexpr uint32_t kKeeperPointX = 0x1454;     // float
        constexpr uint32_t kKeeperPointZ = 0x145C;     // float

        // ---- globals -----------------------------------------------------------------------------------------------------
        constexpr uint32_t kPlayerRecords = 0x58E5B0;  // 23 records of 576 bytes (0x240), indexed id % 23 (255 = record 1)
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kFirstManBySide = 0x591E4F; // u8[2 * side]
        constexpr uint32_t kSecondManBySide = 0x591E50;
        constexpr uint32_t kBallOwnerId = 0x591E4C;    // u8 the player on the ball (0 = nobody)
        constexpr uint32_t kControlledIdA = 0x591E18;  // u8
        constexpr uint32_t kApproachHeight = 0x591E70; // float: the keeper's own reach height
        constexpr uint32_t kTicksPerUnit = 0x591BEC;   // float
        constexpr uint32_t kPlayClock = 0x591BE4;      // u8
        constexpr uint32_t kTickThreshold = 0x5926D8;  // float
        constexpr uint32_t kTimerByteE0 = 0x5926E0;    // u8 reaction timer reload
        constexpr uint32_t kTickByteE4 = 0x5926E4;     // u8 ticks (frames-to-ticks entry, index into the forecast too)
        constexpr uint32_t kTickByteEC = 0x5926EC;     // u8 the reaction limit
        constexpr uint32_t kTickByteEE = 0x5926EE;     // u8 tolerance
        constexpr uint32_t kTickByteFC = 0x5926FC;     // u8

        // thresholds
        constexpr uint32_t kOwnGoalLineX = 0xC6526400;   // -13465.0 (-52.6 m): the middle of his own goal line
        constexpr uint32_t kDeepZoneX = 0xC6186400;      //  -9753.0 (-38.1 m)
        constexpr uint32_t kTicksDivisor = 0x45D00000;   //   6656.0 (26 m)
        constexpr uint32_t kBallNearCost = 25600;        // a point 0.625 m away
        constexpr uint32_t kFarGoalDistSq = 0x640001;    // (2560)^2 + 1: 10 m squared
        constexpr uint32_t kReleaseCostLimit = 0x190001; // 25.6 m squared + 1
        constexpr uint32_t kCloseCostLimit = 0x90001;    // 9 m squared + 1
        constexpr uint32_t kRaceCostLimit = 0x190000;    // 25.6 m squared
        constexpr uint32_t kCostLimit9m = 0x90000;       // 9 m squared

        // ---- the machine glue shared by the two functions ----------------------------------------------------------------
        struct Machine
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            explicit Machine(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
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
            void sltiu(int rd, int rs, int32_t imm) { r.u64(rd, r(rs) < uint64_t(int64_t(imm)) ? 1 : 0); }
            void negu(int rd, int rt) { r.s32(rd, 0u - r.u32(rt)); }
            void lbu(int rd, uint32_t addr) { r.u64(rd, u8(addr)); }
            void lhu(int rd, uint32_t addr) { r.u64(rd, u16(addr)); }
            void lh(int rd, uint32_t addr) { r.s32(rd, uint32_t(int32_t(s16(addr)))); }
            void lw(int rd, uint32_t addr) { r.s32(rd, u32(addr)); }
            void sb(uint32_t addr, int rt) { g.write<uint8_t>(addr, uint8_t(r.u32(rt))); }
            void sh(uint32_t addr, int rt) { g.write<uint16_t>(addr, uint16_t(r.u32(rt))); }
            void sw(uint32_t addr, int rt) { g.write<uint32_t>(addr, r.u32(rt)); }
            // `lui reg,hi; ori reg,reg,lo`: a float constant (or a value) in a register
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            void mfhi(int rd) { r.u64(rd, c->hi); }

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
            void subS(int fd, int fs, int ft) { c->f[fd] = FPU_SUB_S(c->f[fs], c->f[ft]); }
            void mulS(int fd, int fs, int ft) { c->f[fd] = FPU_MUL_S(c->f[fs], c->f[ft]); }
            void divS(int fd, int fs, int ft)
            {
                if (c->f[ft] == 0.0f)
                    c->fcr31 |= 0x100000; // DZ flag
                c->f[fd] = FPU_DIV_S(c->f[fs], c->f[ft]);
            }
            bool lt(int fa, int fb) { return r.compare(FPU_C_OLT_S(c->f[fa], c->f[fb])); }
            bool le(int fa, int fb) { return r.compare(FPU_C_OLE_S(c->f[fa], c->f[fb])); }

            // `lbu side; lui; addiu; li 255; [xori 1]; sll 1; addu; lbu`: the id byte of a side's ranked man (table base
            // already in `tbl`) is left in `val`; the caller continues with the record index of that id
            // `beq val,255 -> li dst,1 / li k,23; div val,k; mfhi dst`: the record index of an id (255 = record 1)
            void recordIndex(int dst, int val, int k)
            {
                if (r(val) == r(k))
                {
                    li(dst, 1);
                }
                else
                {
                    li(k, 23);
                    r.divide(r.u32(val), 23);
                    mfhi(dst);
                }
            }
        };

        // ====================================================================================================================
        // 0x9DABB0: Pes6Ai_KeeperCommitToBall
        // ====================================================================================================================
        struct KeeperCommitToBall : Machine
        {
            using Machine::Machine;

            uint32_t self() const { return r.u32(s4); }

            Flow run()
            {
                // the arguments into the s registers: K s4, S0 s7, TARGET s3, CURRENT s2, savedCost s1, flag byte s8
                move(s8, t1);
                move(s7, a1);
                move(s4, a0);
                move(s3, a2);
                move(s2, a3);
                move(s1, t0);
                if (Flow f = timeToCurrent(); f != Flow::Next)
                    return f;
                if (Flow f = timingGate(); f != Flow::Next)
                    return f;
                // 0x9DAD14: no timing, no commitment
                if (r(s5) == 0)
                {
                    r.u64(v0, 0);
                    return Flow::Leave;
                }
                return ballComesAtHim();
            }

            // 0x9DABF4. s0 = his goal direction; s6 = his time to CURRENT: sqrt(cost) scaled by 0x591BEC / 6656.
            Flow timeToCurrent()
            {
                lwc1(0, r.u32(a3) + kCandCost);
                lh(s0, r.u32(a0) + kGoalDirection);
                cvtSW(12, 0);
                PES6_CALL(kSqrt, 0x9DABFC);
                cvtWS(0, 0);
                lui(v0, 0x59);
                lui(a0, 0x45D0);
                r.u64(s5, 0);
                lhu(v1, self() + kHeadingIntoGoal);
                cvtSW(2, 0);
                lwc1(1, r.u32(v0) + (kTicksPerUnit & 0xFFFF));
                mtc1(0, r.u32(a0));
                mulS(1, 1, 2);
                divS(0, 1, 0);
                cvtWS(0, 0);
                mfc1(s6, 0);
                return Flow::Next;
            }

            // 0x9DAC3C. s5 = 1 when the timing is right (see the header, step 2).
            Flow timingGate()
            {
                bool toReaction = false; // goto 0x9DACE8
                if (r(v1) != 0)
                {
                    // ball heading into goal: both points 10 m or more in front of his goal line -> reaction test
                    lw(v0, r.u32(s2) + kCandGoalDistSq);
                    lui(at, 0x64);
                    ori(at, at, 1);
                    slt(at, v0, at);
                    if (r(at) != 0)
                    {
                        toReaction = true;
                    }
                    else
                    {
                        lw(v0, r.u32(s3) + kCandGoalDistSq);
                        lui(at, 0x64);
                        ori(at, at, 1);
                        slt(at, v0, at);
                        if (r(at) != 0)
                            toReaction = true;
                    }
                }
                if (!toReaction)
                {
                    // 0x9DAC74: TARGET close to him (cost under 25600): the ball must not come at him from behind
                    lw(v0, r.u32(s3) + kCandCost);
                    slti(at, v0, int32_t(kBallNearCost));
                    if (r(at) != 0)
                    {
                        lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                        lhu(a1, r.u32(v0) + kBallHeading);
                        lhu(a0, self() + kAimHeading);
                        PES6_CALL(kHeadingDistance, 0x9DAC8C);
                        andi(v0, v0, 0xFFFF);
                        slti(at, v0, 113);
                        if (r(at) == 0)
                            toReaction = true;
                    }
                }
                if (!toReaction)
                {
                    // 0x9DACA4: the ball leaves play: no timing test
                    move(a0, s4);
                    PES6_CALL(kBallLeavesPlay, 0x9DACA4);
                    if (r(v0) != 0)
                    {
                        toReaction = true;
                    }
                    else
                    {
                        // his time against CURRENT's ticks, within the tolerance byte 0x5926E4
                        lw(a1, r.u32(s2) + kCandTicks);
                        subu(a0, a1, s6);
                        if (int32_t(r.u32(a0)) <= 0)
                            negu(a0, a0);
                        lui(v0, 0x59);
                        lbu(v1, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                        slt(v0, a0, v1);
                        if (r(v0) != 0)
                            return timingRight(0x9DB128);
                        addu(v0, a1, v1);
                        slt(at, s6, v0);
                        if (r(at) == 0)
                            return timingRight(0x9DB128);
                    }
                }
                // 0x9DACE8: CURRENT later than the reaction limit while his flag word bit 0 is set
                lui(v0, 0x59);
                lw(v1, r.u32(s2) + kCandTicks);
                lbu(v0, r.u32(v0) + (kTickByteEC & 0xFFFF));
                slt(at, v0, v1);
                if (r(at) != 0)
                {
                    lw(v0, self() + kFlags90);
                    andi(v0, v0, 1);
                    if (r(v0) != 0)
                        li(s5, 1);
                }
                return Flow::Next;
            }

            // 0x9DB128: `b 0x9DAD14` with `li s5,1` in the delay slot (a backward branch)
            Flow timingRight(uint32_t site)
            {
                li(s5, 1);
                PES6_BACK(site, 0x9DAD14);
                return Flow::Next;
            }

            // 0x9DAD1C. The ball comes at him and CURRENT is far enough ahead of the goal line: commit at once.
            Flow ballComesAtHim()
            {
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a0, r.u32(v0) + kBallHeading);
                lhu(a1, self() + kAimHeading);
                PES6_CALL(kHeadingDistance, 0x9DAD24);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 112);
                if (r(at) == 0)
                    return tryReachHeight();
                lbu(a0, self() + kByte5C);
                li(v0, 5888);
                lw(a1, self() + kCommandWord);
                sll(v1, a0, 1);
                addu(v1, v1, a0);
                sll(v1, v1, 2);
                subu(v0, v0, v1);
                slt(at, v0, a1);
                if (r(at) == 0)
                    return tryReachHeight();
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a0, r.u32(v0) + kBallHeading);
                lhu(a1, self() + kHeading);
                PES6_CALL(kHeadingDistance, 0x9DAD6C);
                andi(v0, v0, 0xFFFF);
                slti(v0, v0, 96);
                if (r(v0) != 0)
                    return tryReachHeight();
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lw(a0, r.u32(s3) + kCandTicks);
                addiu(v0, v1, kBallReachA);
                sll(a0, a0, 2);
                addu(a0, v0, a0);
                lw(a0, r.u32(a0));
                slti(at, a0, 3073);
                bool highForecast = false; // the ball's forecast value at the TARGET tick is 3073 or more
                if (r(at) == 0)
                {
                    highForecast = true;
                }
                else
                {
                    slti(a0, a0, 2048);
                    if (r(a0) == 0)
                    {
                        lbu(a0, self() + kReactionTimer);
                        if (r(a0) != 0)
                            highForecast = true;
                    }
                }
                if (highForecast)
                {
                    // 0x9DB130: CURRENT's own forecast value must be above 5120 and CURRENT in front of -52.6 m
                    lw(a0, r.u32(s2) + kCandTicks);
                    sll(a0, a0, 2);
                    addu(a0, v0, a0);
                    lw(a0, r.u32(a0));
                    slti(at, a0, 5121);
                    if (r(at) != 0)
                    {
                        PES6_BACK(0x9DB144, 0x9DADC0);
                    }
                    else
                    {
                        mtc1(0, r.u32(s0));
                        cvtSW(2, 0);
                        lui(a0, 0xC652);
                        lwc1(1, r.u32(s2) + kCandX);
                        ori(a0, a0, 0x6400);
                        mulS(1, 2, 1);
                        mtc1(0, r.u32(a0));
                        if (lt(1, 0))
                            return commitTowardCurrent();
                        PES6_BACK(0x9DB170, 0x9DADC0);
                    }
                }
                return commitStraight();
            }

            // 0x9DADC0. CURRENT inside the box (direction * x <= -52.6 m) with a forecast above 5120: commit.
            Flow commitStraight()
            {
                mtc1(0, r.u32(s0));
                lui(a0, 0xC652);
                lwc1(1, r.u32(s2) + kCandX);
                ori(a0, a0, 0x6400);
                cvtSW(2, 0);
                mulS(1, 2, 1);
                mtc1(0, r.u32(a0));
                if (!le(1, 0))
                    return tryReachHeight();
                lw(a0, r.u32(s2) + kCandTicks);
                sll(a0, a0, 2);
                addu(v0, v0, a0);
                lw(v0, r.u32(v0));
                slti(at, v0, 5121);
                if (r(at) != 0)
                    return tryReachHeight();
                // 0x9DAE08: the ball act flag 3, the timers, the act word, case 19
                li(a0, 3);
                lui(v0, 0x59);
                sb(r.u32(v1) + kBallActFlag, a0);
                lbu(a0, r.u32(v0) + (kTimerByteE0 & 0xFFFF));
                lui(v1, 0x59);
                sb(self() + kReactionTimer, a0);
                lui(v0, 0x59);
                lbu(v1, r.u32(v1) + (kTickByteEC & 0xFFFF));
                sw(self() + kReactionCounter, v1);
                lbu(a0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                PES6_CALL(kFramesToTicks, 0x9DAE2C);
                sb(self() + kMotionTick, v0);
                lui(v0, 1);
                sw(self() + kActFlags, v0);
                li(v0, 19);
                sb(self() + kPointCase, v0);
                lui(v0, 0x19);
                slt(v0, s1, v0);
                if (r(v0) != 0)
                    return motionStoreSix();
                lhu(v1, self() + kMotionStore);
                li(v0, 6);
                if (r(v1) == r(v0))
                    return motionStoreSix();
                li(v0, 2);
                sh(self() + kMotionStore, v0);
                li(v0, 1); // 0x9DAE70: the answer 1
                return Flow::Leave;
            }

            // 0x9DB24C: motion store 6, the answer 1 (the `b 0x9DAE70` is a backward branch)
            Flow motionStoreSix()
            {
                li(v0, 6);
                sh(self() + kMotionStore, v0);
                PES6_BACK(0x9DB250, 0x9DAE70);
                li(v0, 1);
                return Flow::Leave;
            }

            // 0x9DB178. The same commitment toward CURRENT's point (x / z of CURRENT), with the keeper's ball point
            // pulled back by 640 * sin / cos of the bearing.
            Flow commitTowardCurrent()
            {
                li(a0, 3);
                lui(v0, 0x59);
                sb(r.u32(v1) + kBallActFlag, a0);
                lbu(a0, r.u32(v0) + (kTickByteEC & 0xFFFF));
                lui(v1, 0x59);
                sb(self() + kReactionTimer, a0);
                lui(v0, 0x59);
                lbu(v1, r.u32(v1) + (kTickByteEC & 0xFFFF));
                sw(self() + kReactionCounter, v1);
                lbu(a0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                PES6_CALL(kFramesToTicks, 0x9DB19C);
                sb(self() + kMotionTick, v0);
                lui(v0, 1);
                sw(self() + kActFlags, v0);
                li(v0, 19);
                sb(self() + kPointCase, v0);
                lwc1(12, r.u32(s2) + kCandX);
                lwc1(13, r.u32(s2) + kCandZ);
                move(a0, s4);
                PES6_CALL(kAngleTo, 0x9DB1C0);
                andi(s0, v0, 0xFFFF);
                li(a1, 640);
                move(a0, s0);
                PES6_CALL(kCosineScaled, 0x9DB1D0);
                mtc1(0, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                move(a0, s0);
                li(a1, 640);
                cvtSW(1, 0);
                lwc1(0, r.u32(v1) + kKeeperPointX);
                subS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                PES6_CALL(kScaledSine, 0x9DB1F4);
                mtc1(0, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(1, 0);
                lui(v0, 9);
                slt(v0, s1, v0);
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                subS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                bool lowCost = r(v0) != 0; // savedCost under 9 m squared
                if (!lowCost)
                {
                    lhu(v1, self() + kMotionStore);
                    li(v0, 6);
                    lowCost = r(v1) == r(v0);
                }
                if (lowCost)
                {
                    // 0x9DB240
                    li(v0, 6);
                    sh(self() + kMotionStore, v0);
                    PES6_BACK(0x9DB244, 0x9DB238);
                }
                else
                {
                    li(v0, 8);
                    sh(self() + kMotionStore, v0);
                }
                li(v0, 1); // 0x9DB238
                return Flow::Leave;
            }

            // 0x9DAE78. Not a sure commitment: his reach height and the race to TARGET.
            Flow tryReachHeight()
            {
                lbu(v0, self() + kCanHandle);
                if (r(v0) == 0)
                {
                    // 0x9DB258 (the branch-likely delay slot `move a0,s4` ran): may he handle the ball?
                    move(a0, s4);
                    r.u64(a1, 0);
                    PES6_CALL(kCanHandleBall, 0x9DB258);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0x9DB260, 0x9DAE84);
                        reachHeightFromSquad();
                    }
                    else
                    {
                        // cannot handle: the reach height is -256 (0xC3800000)
                        lui(v1, 0xC380);
                        lui(v0, 0x59);
                        sw(r.u32(v0) + (kApproachHeight & 0xFFFF), v1);
                        PES6_BACK(0x9DB270, 0x9DAF18);
                    }
                }
                else
                {
                    reachHeightFromSquad();
                }
                return opponentReachesTarget();
            }

            // 0x9DAE84. reach height = -584 * (148 + (squad +0x8C >> 2)) / 183 + 64, stored as the float 0x591E70.
            void reachHeightFromSquad()
            {
                lbu(a3, self() + kSquadSide);
                lui(a2, 0x59);
                lui(v0, 0xB30F);
                lbu(a1, self() + kSquadSlot);
                addiu(a2, a2, 10624); // 0x592980
                li(v1, -584);
                ori(v0, v0, 0x6353);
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
                lbu(a0, r.u32(a0) + 140);
                r.u64(a0, r(a0) << 56); // dsll32 24
                r.u64(a0, r(a0) >> 58); // dsrl32 26: the byte >> 2
                addiu(a0, a0, 148);
                r.mult(a1, a0, v1);
                r.mult(0, v0, a1);
                srl(a0, a1, 31);
                mfhi(v1);
                lui(v0, 0x59);
                addu(v1, v1, a1);
                sra(v1, v1, 7);
                addu(v1, v1, a0);
                addiu(v1, v1, 64);
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + (kApproachHeight & 0xFFFF), 0);
            }

            // 0x9DAF18. How soon the opposing first man S0 reaches TARGET: s2 = his squared distance, a1 = 1 unless he
            // is nearer than... (cost under his squared distance and the ticks differ by the tolerance 0x5926EE or more).
            Flow opponentReachesTarget()
            {
                lwc1(1, r.u32(s3) + kCandX);
                lwc1(0, r.u32(s3) + kCandZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s7);
                PES6_CALL(kDistanceSqToPoint, 0x9DAF30);
                move(s2, v0);
                mtc1(0, r.u32(s2));
                cvtSW(12, 0);
                PES6_CALL(kSqrt, 0x9DAF40);
                cvtWS(0, 0);
                lui(v0, 0x59);
                lw(v1, r.u32(s3) + kCandCost);
                lui(a0, 0x45D0);
                cvtSW(2, 0);
                slt(at, v1, s2);
                lwc1(1, r.u32(v0) + (kTicksPerUnit & 0xFFFF));
                mtc1(0, r.u32(a0));
                mulS(1, 1, 2);
                divS(0, 1, 0);
                cvtWS(0, 0);
                mfc1(a0, 0);
                r.u64(a1, 1); // daddiu a1,zero,1 (the delay slot)
                if (r(at) != 0)
                {
                    lw(v0, r.u32(s3) + kCandTicks);
                    subu(v1, a0, v0);
                    if (int32_t(r.u32(v1)) <= 0)
                        negu(v1, v1);
                    lui(v0, 0x59);
                    lbu(v0, r.u32(v0) + (kTickByteEE & 0xFFFF));
                    slt(v0, v1, v0);
                    if (r(v0) == 0)
                        r.u64(a1, 0);
                }
                // 0x9DAFAC: TARGET deep in his half (direction * x <= -9753 / -38.1 m) or the opponent cannot make it
                mtc1(2, r.u32(s0));
                lui(v0, 0xC618);
                ori(v0, v0, 0x6400);
                lwc1(1, r.u32(s3) + kCandX);
                cvtSW(2, 2);
                mulS(1, 2, 1);
                mtc1(0, r.u32(v0));
                if (le(1, 0) || r(a1) == 0)
                    return ballActTwo();
                // 0x9DAFE0: the interception step for 95 % of his speed word
                lw(a0, self() + kSpeedWord);
                lui(v0, 0x51EB);
                ori(v0, v0, 0x851F);
                r.u64(a3, 0);
                sll(v1, a0, 1);
                addu(v1, v1, a0);
                sll(v1, v1, 5);
                subu(v1, v1, a0);
                r.mult(0, v0, v1);
                srl(v1, v1, 31);
                mfhi(v0);
                sra(v0, v0, 5);
                addu(a2, v0, v1);
                return interceptAndTurn();
            }

            // 0x9DB278. The ball act flag 2; with +0x114 under 2048 the paired player's word decides how the
            // interception is asked (a2 = 6400, a3 = 8 or 9).
            Flow ballActTwo()
            {
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                li(v1, 2);
                sb(r.u32(v0) + kBallActFlag, v1);
                lw(v0, self() + kTicksWord);
                sltiu(v0, v0, 2048);
                if (r(v0) != 0)
                {
                    move(a0, s4);
                    PES6_CALL(kPairedPlayerWord, 0x9DB2A0);
                    lui(at, 0x90);
                    ori(at, at, 1);
                    slt(at, v0, at);
                    if (r(at) != 0)
                    {
                        PES6_BACK(0x9DB2B4, 0x9DB294);
                    }
                    else
                    {
                        lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                        lhu(a1, r.u32(v0) + kBallHeading);
                        lhu(a0, self() + kAimHeading);
                        PES6_CALL(kHeadingDistance, 0x9DB2C4);
                        andi(v0, v0, 0xFFFF);
                        slti(v0, v0, 96);
                        if (r(v0) != 0)
                        {
                            PES6_BACK(0x9DB2D4, 0x9DB294);
                        }
                        else
                        {
                            li(a3, 9);
                            PES6_BACK(0x9DB2DC, 0x9DB298);
                            li(a2, 6400);
                            PES6_BACK(0x9DB298, 0x9DB018);
                            return interceptAndTurn();
                        }
                    }
                }
                // 0x9DB294
                li(a3, 8);
                li(a2, 6400);
                PES6_BACK(0x9DB298, 0x9DB018);
                return interceptAndTurn();
            }

            // 0x9DB018. The ball interception with the reach height; then the flag byte, +0x90 bit 0 and, when the
            // ball's keeper point is in front of -52.6 m, the turn toward it (class 19 / "act").
            Flow interceptAndTurn()
            {
                lui(v0, 0x59);
                move(a0, s4);
                lwc1(0, r.u32(v0) + (kApproachHeight & 0xFFFF));
                move(a1, s4);
                cvtWS(0, 0);
                mfc1(t1, 0);
                li(t0, 64);
                PES6_CALL(kFindInterceptStep, 0x9DB030);
                mtc1(0, r.u32(s0));
                li(v0, 1);
                sb(r.u32(s8), v0);
                cvtSW(2, 0);
                lui(v0, 0xC652);
                ori(v0, v0, 0x6400);
                lw(v1, self() + kFlags90);
                mtc1(0, r.u32(v0));
                ori(v0, v1, 1);
                sw(self() + kFlags90, v0);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(1, r.u32(v1) + kKeeperPointX);
                mulS(1, 2, 1);
                if (!lt(1, 0))
                {
                    r.u64(v0, 0); // 0x9DB120
                    return Flow::Leave;
                }
                li(v0, 3);
                sb(r.u32(v1) + kBallActFlag, v0);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(12, r.u32(v0) + kKeeperPointX);
                lwc1(13, r.u32(v0) + kKeeperPointZ);
                move(a0, s4);
                PES6_CALL(kAngleTo, 0x9DB08C);
                lhu(v1, self() + kMotionStore);
                andi(s0, v0, 0xFFFF);
                li(v0, 6);
                if (r(v1) == r(v0))
                    return settleMotion();
                li(v0, 8);
                if (r(v1) == r(v0))
                    return settleMotion();
                lhu(a1, self() + kHeadingAim);
                lhu(a0, self() + kHeadingWord);
                PES6_CALL(kHeadingDistance, 0x9DB0B8);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 17);
                if (r(at) == 0)
                    return commitFinal();
                lhu(a0, self() + kHeadingAim2);
                move(a1, s0);
                PES6_CALL(kHeadingDistance, 0x9DB0D4);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 17);
                if (r(at) == 0)
                    return commitFinal();
                lhu(a0, self() + kHeadingAim);
                move(a1, s0);
                PES6_CALL(kHeadingDistance, 0x9DB0F0);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 17);
                if (r(at) != 0)
                    return settleMotion();
                return commitFinal();
            }

            // 0x9DB108: the act word 0x10000, case 19, the answer 1
            Flow commitFinal()
            {
                lui(v0, 1);
                li(v1, 19);
                sw(self() + kActFlags, v0);
                li(v0, 1);
                sb(self() + kPointCase, v1);
                return Flow::Leave;
            }

            // 0x9DB2E4. The motion store 8 (6 when the saved cost is small or it already is 6), the motion tick, then
            // the final commitment.
            Flow settleMotion()
            {
                lui(v0, 9);
                slt(v0, s1, v0);
                bool six = r(v0) != 0;
                if (!six)
                {
                    lhu(v1, self() + kMotionStore);
                    li(v0, 6);
                    six = r(v1) == r(v0);
                }
                if (six)
                {
                    // 0x9DB320
                    li(v0, 6);
                    sh(self() + kMotionStore, v0);
                    PES6_BACK(0x9DB324, 0x9DB30C);
                }
                else
                {
                    li(v0, 8);
                    sh(self() + kMotionStore, v0);
                }
                // 0x9DB30C
                lui(v0, 0x59);
                lbu(a0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                PES6_CALL(kFramesToTicks, 0x9DB310);
                sb(self() + kMotionTick, v0);
                PES6_BACK(0x9DB318, 0x9DB108);
                return commitFinal();
            }
        };

        Result keeperCommitToBall(Guest &g)
        {
            Frame frame{g, 160, 144, 9};
            if (!frame.enter())
                return Result::Declined;
            KeeperCommitToBall commit(g);
            if (commit.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DB354);
        }

        // ====================================================================================================================
        // 0x9D8F10: Pes6Ai_ReleaseToRecord
        // ====================================================================================================================
        struct ReleaseToRecord : Machine
        {
            using Machine::Machine;

            // K = s2 (the keeper), S1 = s1 (the receiving record), s0 = the flag, s3 = O (the opposing first man's
            // record), s4 = the smaller of the two heading gaps
            uint32_t self() const { return r.u32(s2); }

            Flow run()
            {
                move(s2, a0);
                move(s1, a1);
                lbu(v1, r.u32(a0) + kBusy);
                move(s0, a2);
                if (r(v1) != 0)
                    return Flow::Leave;
                if (!mayRelease())
                    return Flow::Leave;
                // nobody on the ball: the flag is cleared when the tick byte is beyond the threshold
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + (kBallOwnerId & 0xFFFF));
                if (r(v0) == 0)
                {
                    lui(v0, 0x59);
                    lui(v1, 0x59);
                    lbu(v0, r.u32(v0) + (kTickByteFC & 0xFFFF));
                    lwc1(1, r.u32(v1) + (kTickThreshold & 0xFFFF));
                    mtc1(0, r.u32(v0));
                    cvtSW(0, 0);
                    if (lt(1, 0))
                        r.u64(s0, 0);
                }
                return secondManAndOpponent();
            }

            // 0x9D8F40: ready class or one of the three motions; the registers as the original leaves them
            bool mayRelease()
            {
                static constexpr int kClasses[] = {145, 65, 10, 136, 135, 137, 157, 130};
                lbu(a0, self() + kClass);
                for (int cls : kClasses)
                {
                    li(v1, cls);
                    if (r(a0) == r(v1))
                        return true;
                }
                lw(a0, self() + kInfo);
                li(v1, 631);
                lhu(a0, r.u32(a0) + 0x30);
                if (r(a0) == r(v1))
                    return true;
                li(v1, 632);
                if (r(a0) == r(v1))
                    return true;
                li(v1, 630);
                if (r(a0) == r(v1))
                    return true;
                return false;
            }

            // 0x9D9034. R = his own side's second man; replaces S1 when nearer; O = the opposing first man.
            Flow secondManAndOpponent()
            {
                lbu(v0, self() + kSide);
                lui(a0, 0x59);
                addiu(a0, a0, int32_t(kSecondManBySide & 0xFFFF)); // 7760
                li(v1, 255);
                sll(a1, v0, 1);
                addu(a0, a0, a1);
                lbu(a0, r.u32(a0));
                recordIndex(a1, a0, v1);
                recordAddress(a1, v1, a0);
                li(v1, 24);
                addu(a1, a0, a1);
                lbu(a0, r.u32(a1) + kClass);
                bool keepS1 = false; // goto 0x9D9498
                if (r(a0) == r(v1))
                {
                    keepS1 = true;
                }
                else
                {
                    lbu(a0, r.u32(s1) + kId);
                    lbu(v1, r.u32(a1) + kId);
                    sll(a0, a0, 2);
                    sll(v1, v1, 2);
                    addu(a0, a0, s2);
                    addu(v1, v1, s2);
                    lw(a0, r.u32(a0) + kDistanceTable);
                    lw(v1, r.u32(v1) + kDistanceTable);
                    sltu(at, v1, a0);
                    if (r(at) == 0)
                        keepS1 = true;
                }
                if (keepS1)
                {
                    // 0x9D9498: class 24 keeps R as the receiver, class 2 keeps S1, anything else goes on with S1
                    lbu(a0, r.u32(s1) + kClass);
                    li(v1, 24);
                    if (r(a0) == r(v1))
                    {
                        move(s1, a1);
                        PES6_BACK(0x9D94BC, 0x9D90C8);
                        return opponentFirstMan(true);
                    }
                    li(v1, 2);
                    if (r(a0) == r(v1))
                    {
                        PES6_BACK(0x9D94AC, 0x9D90C8);
                        return opponentFirstMan(true);
                    }
                    andi(v0, v0, 0xFF); // the delay slot of the `b 0x9D90CC`
                    PES6_BACK(0x9D94B4, 0x9D90CC);
                    return opponentFirstMan(false);
                }
                move(s1, a1);
                return opponentFirstMan(true);
            }

            // `sll t1,idx,3; lui t2,0x59; addu t1,t1,idx; addiu t2,t2,-6736; sll t1,t1,6; addu dst,t2,t1`
            // (the record address in a1 as the original builds it: idx in a1, v1 and a0 as scratch)
            void recordAddress(int idx, int t1, int t2)
            {
                sll(t1, idx, 3);
                lui(t2, 0x59);
                addu(idx, t1, idx);
                addiu(t2, t2, -6736);
                sll(idx, idx, 6);
            }

            // 0x9D90C8 / 0x9D90CC. O = the opposing side's first man; the heading gaps; s4 = the smaller.
            Flow opponentFirstMan(bool maskSide)
            {
                if (maskSide)
                    andi(v0, v0, 0xFF);
                lui(v1, 0x59);
                xori(a0, v0, 1);
                addiu(v1, v1, int32_t(kFirstManBySide & 0xFFFF));
                sll(a0, a0, 1);
                li(v0, 255);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                recordIndex(a0, v1, v0);
                sll(v0, a0, 3);
                lui(v1, 0x59);
                addu(v0, v0, a0);
                addiu(v1, v1, -6736);
                sll(a1, v0, 6);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                addu(s3, v1, a1);
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, self() + kAimHeading);
                PES6_CALL(kHeadingDistance, 0x9D9128);
                andi(s4, v0, 0xFFFF);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, self() + kHeadingAim2);
                PES6_CALL(kHeadingDistance, 0x9D913C);
                andi(a0, v0, 0xFFFF);
                andi(v1, s4, 0xFFFF);
                slt(at, a0, v1);
                if (r(at) != 0)
                    move(s4, a0);
                // 0x9D94C4
                if (r(s0) != 0)
                {
                    PES6_BACK(0x9D94C4, 0x9D9248);
                    return afterFlagTests();
                }
                lw(v1, self() + kTicksWord);
                PES6_BACK(0x9D94CC, 0x9D9164);
                return flagTests();
            }

            // 0x9D9164. Without the flag: should he release at once? (+0x114 under 512, the receiver nearer than O,
            // his own +0x110 below O's, the ball's speed under 6144 / 3584 and the tick byte against the threshold)
            Flow flagTests()
            {
                sltiu(at, v1, 512);
                if (r(at) == 0)
                    return afterFlagTests();
                lbu(a0, r.u32(s1) + kId);
                lbu(v1, r.u32(s3) + kId);
                sll(a0, a0, 2);
                sll(v1, v1, 2);
                addu(a0, a0, s2);
                addu(v1, v1, s2);
                lw(a0, r.u32(a0) + kDistanceTable);
                lw(v1, r.u32(v1) + kDistanceTable);
                sltu(at, a0, v1);
                if (r(at) == 0)
                    return afterFlagTests();
                lw(v1, r.u32(s3) + kBallDistance);
                lw(a0, self() + kBallDistance);
                sltu(at, a0, v1);
                if (r(at) == 0)
                    return afterFlagTests();
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lw(a0, r.u32(v1) + kBallSpeedWord);
                slti(at, a0, 6144);
                if (r(at) != 0)
                {
                    andi(v1, s4, 0xFFFF);
                    slti(v1, v1, 96);
                    if (r(v1) == 0)
                        li(s0, 1);
                }
                slti(at, a0, 3584);
                if (r(at) == 0)
                    return afterFlagTests();
                lui(v1, 0x59);
                lui(a0, 0x59);
                lbu(v1, r.u32(v1) + (kTickByteFC & 0xFFFF));
                lwc1(1, r.u32(a0) + (kTickThreshold & 0xFFFF));
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (lt(1, 0))
                    return afterFlagTests();
                move(a0, s2);
                PES6_CALL(kPairedPlayerWord, 0x9D922C);
                lui(v1, 0x10);
                slt(v1, v0, v1);
                if (r(v1) == 0)
                    li(s0, 1);
                return afterFlagTests();
            }

            // 0x9D9248. The checks on the receiver S1.
            Flow afterFlagTests()
            {
                if (r(s2) == r(s1))
                    return tail();
                move(a0, s2);
                PES6_CALL(kProbeRoleRecord, 0x9D9250);
                if (r(v0) != 0)
                    return tail();
                move(a0, s1);
                PES6_CALL(kIsActionRestricted, 0x9D9260);
                andi(v1, v0, 0xFF);
                if (r(v1) != 0)
                    return tail();
                lui(v1, 0x59);
                lbu(a1, r.u32(s1) + kId);
                lbu(v1, r.u32(v1) + (kControlledIdA & 0xFFFF));
                if (r(a1) == r(v1))
                    return tail();
                if (r(s0) == 0)
                {
                    lw(a0, self() + kTicksWord);
                    sltiu(at, a0, 768);
                    if (r(at) == 0)
                        return tail();
                    sll(v1, a1, 2);
                    lui(at, 0x19);
                    addu(v1, v1, s2);
                    ori(at, at, 1);
                    lw(v1, r.u32(v1) + kDistanceTable);
                    sltu(at, v1, at);
                    if (r(at) == 0)
                        return tail();
                    lui(v1, 0x59);
                    lbu(v1, r.u32(v1) + (kBallOwnerId & 0xFFFF));
                    if (r(a1) == r(v1))
                        return tail();
                    sltiu(v1, a0, 256);
                    if (r(v1) == 0)
                    {
                        andi(v1, s4, 0xFFFF);
                        slti(v1, v1, 96);
                        if (r(v1) != 0)
                            return tail();
                    }
                    lw(a0, self() + kBallDistance);
                    lw(v1, r.u32(s1) + kBallDistance);
                    sltu(v1, a0, v1);
                    if (r(v1) == 0)
                    {
                        andi(v1, s4, 0xFFFF);
                        slti(v1, v1, 96);
                        if (r(v1) != 0)
                            return tail();
                        lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                        lw(v1, r.u32(v1) + kBallSpeedWord);
                        slti(at, v1, 6145);
                        if (r(at) != 0)
                            return tail();
                        lhu(a1, r.u32(s1) + kHeadingAim);
                        lhu(a0, self() + kHeadingAim);
                        PES6_CALL(kHeadingDistance, 0x9D9328);
                        andi(v1, v0, 0xFFFF);
                        slti(v1, v1, 96);
                        if (r(v1) != 0)
                            return tail();
                        lbu(v1, r.u32(s1) + kId);
                        lw(a0, self() + kBallDistance);
                        sll(v1, v1, 2);
                        addu(v1, v1, s2);
                        lw(v1, r.u32(v1) + kDistanceTable);
                        sltu(at, a0, v1);
                        if (r(at) == 0)
                            return tail();
                    }
                }
                return receiverClass();
            }

            // 0x9D9360. By the receiver's class: 2 = after a keeper's own class 135 or a ball distance beyond 256, 24 =
            // nothing; then the info record's byte decides whether the release may go through.
            Flow receiverClass()
            {
                lbu(a0, r.u32(s1) + kClass);
                li(v1, 2);
                if (r(a0) == r(v1))
                {
                    lbu(a0, self() + kClass);
                    li(v1, 135);
                    if (r(a0) != r(v1))
                    {
                        lw(v1, r.u32(s1) + kTicksWord);
                        sltiu(at, v1, 257);
                        if (r(at) != 0)
                            return tail();
                    }
                    lw(a0, r.u32(s1) + kInfo);
                }
                else
                {
                    li(v1, 24);
                    if (r(a0) == r(v1))
                        return tail();
                    lw(a0, r.u32(s1) + kInfo);
                }
                return infoByteTest();
            }

            // 0x9D93A8: the info record's pointed byte (+0x0D >> 1) in {11, 2, 1, 0}
            Flow infoByteTest()
            {
                li(v1, 11);
                lw(a0, r.u32(a0) + kInfo);
                lbu(a0, r.u32(a0) + 13);
                r.u64(a0, r(a0) << 56);
                r.u64(a0, r(a0) >> 57);
                bool ok = false;
                if (r(a0) == r(v1))
                    ok = true;
                if (!ok)
                {
                    li(v1, 2);
                    ok = r(a0) == r(v1);
                }
                if (!ok)
                {
                    li(v1, 1);
                    ok = r(a0) == r(v1);
                }
                if (!ok)
                    ok = r(a0) == 0;
                if (!ok)
                {
                    lbu(a0, self() + kClass);
                    return tailFrom9598();
                }
                // 0x9D93EC: the headings of the two records against each other and the ball
                lhu(a1, r.u32(s1) + kHeadingWord);
                lhu(a0, self() + kHeadingWord);
                PES6_CALL(kHeadingDistance, 0x9D93F0);
                andi(v0, v0, 0xFFFF);
                slti(at, v0, 49);
                bool skipBall = r(at) == 0;
                if (!skipBall)
                {
                    lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    lhu(a1, r.u32(v0) + kBallHeading);
                    lhu(a0, self() + kHeadingWord);
                    PES6_CALL(kHeadingDistance, 0x9D9410);
                    andi(v1, v0, 0xFFFF);
                    slti(at, v1, 49);
                    skipBall = r(at) == 0;
                }
                if (!skipBall)
                {
                    lw(a0, self() + kTicksWord);
                    lw(v1, r.u32(s1) + kTicksWord);
                    sltu(at, v1, a0);
                    if (r(at) != 0)
                        return tail();
                }
                // 0x9D943C
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, r.u32(s1) + kHeadingAim2);
                PES6_CALL(kHeadingDistance, 0x9D9444);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 96);
                if (r(at) == 0)
                    return forecastTests();
                return classTest137();
            }

            // 0x9D945C. A keeper in class 137 is handled by the heading-table test, anything else orders the receiver.
            Flow classTest137()
            {
                lbu(a0, self() + kClass);
                return classTest137From9460();
            }

            Flow classTest137From9460()
            {
                li(v1, 137);
                if (r(a0) == r(v1))
                    return headingTableTest();
                return orderReceive();
            }

            // 0x9D946C. The order: S1 receives the keeper's ball (class 24, argument 7, the play clock).
            Flow orderReceive()
            {
                lui(a0, 0x59);
                lui(v1, 0x59);
                lbu(a2, r.u32(a0) + (kPlayClock & 0xFFFF));
                li(a1, 24);
                sb(r.u32(s1) + kReceiveClock, a2);
                li(a0, 7);
                lbu(v1, r.u32(v1) + (kPlayClock & 0xFFFF));
                sb(r.u32(s1) + kReactionTimer, v1);
                sb(r.u32(s1) + kClass, a1);
                sh(r.u32(s1) + kClassArg, a0);
                return tail();
            }

            // 0x9D94D4. The ball forecast at the tick byte 0x5926E4: the keeper's and the receiver's
            // squared distances to that point (the keeper's under 0x24000 = 1.5 m squared, the receiver's under 0x24001) decide.
            Flow forecastTests()
            {
                lui(v0, 0x59);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                sll(v0, v0, 2);
                addu(v0, v0, v1);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s2);
                PES6_CALL(kDistanceSqToPoint, 0x9D9500);
                lui(v1, 2);
                ori(v1, v1, 0x4000);
                sltu(v1, v0, v1);
                if (r(v1) != 0)
                {
                    PES6_BACK(0x9D9514, 0x9D945C);
                    return classTest137();
                }
                lui(v0, 0x59);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                sll(v0, v0, 2);
                addu(v0, v0, v1);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s1);
                PES6_CALL(kDistanceSqToPoint, 0x9D9548);
                lui(at, 2);
                ori(at, at, 0x4001);
                sltu(at, v0, at);
                if (r(at) != 0)
                    return tail();
                lbu(a0, self() + kClass);
                PES6_BACK(0x9D9564, 0x9D9460);
                return classTest137From9460();
            }

            // 0x9D956C. Class 137: the receiver's heading-table entry for the keeper (+0x128 + 2 * id) against the
            // receiver's aim lane (+0x28) must be within 24 (1/256 turn: 33.75 degrees).
            Flow headingTableTest()
            {
                lbu(v0, self() + kId);
                sll(v0, v0, 1);
                addu(v0, v0, s1);
                lhu(a1, r.u32(v0) + kHeadingTable + 0x00); // +0x128 (296)
                lhu(a0, r.u32(s1) + kHeadingAim2);
                PES6_CALL(kHeadingDistance, 0x9D957C);
                andi(v1, v0, 0xFFFF);
                slti(v1, v1, 24);
                if (r(v1) != 0)
                {
                    PES6_BACK(0x9D958C, 0x9D946C);
                    return orderReceive();
                }
                return tail();
            }

            // 0x9D9594. The second chance (and the epilogue): see tailFrom9598.
            Flow tail()
            {
                lbu(a0, self() + kClass);
                return tailFrom9598();
            }

            // 0x9D9598
            Flow tailFrom9598()
            {
                li(v1, 10);
                if (r(a0) == r(v1))
                    return finish();
                lw(v1, self() + kTicksWord);
                sltiu(at, v1, 257);
                li(s0, 1);
                if (r(at) == 0)
                    return farFromBall();
                return secondChance();
            }

            // 0x9D95B4. The other side's first man O2 becomes the receiver when the keeper is the nearer to the ball
            // point and the receiver is not too far (+0x114 under 384, cost under 0x90001).
            Flow secondChance()
            {
                lbu(a1, self() + kSide);
                lui(a0, 0x59);
                addiu(a0, a0, int32_t(kFirstManBySide & 0xFFFF));
                li(v1, 255);
                xori(a1, a1, 1);
                sll(a1, a1, 1);
                addu(a0, a0, a1);
                lbu(a0, r.u32(a0));
                recordIndex(a1, a0, v1);
                sll(v1, a1, 3);
                lui(a0, 0x59);
                addu(a1, v1, a1);
                addiu(a0, a0, -6736);
                lw(v1, self() + kTicksWord);
                sll(a1, a1, 6);
                sltiu(at, v1, 384);
                addu(s1, a0, a1);
                if (r(at) == 0)
                    return finish();
                lbu(v1, r.u32(s1) + kId);
                lui(at, 9);
                ori(at, at, 1);
                sll(v1, v1, 2);
                addu(v1, v1, s2);
                lw(v1, r.u32(v1) + kDistanceTable);
                sltu(at, v1, at);
                if (r(at) == 0)
                    return finish();
                if (r(s0) == 0)
                    return finish();
                move(a0, s2);
                PES6_CALL(kIsKeeperRestricted, 0x9D9644);
                if (r(v0) != 0)
                    return finish();
                lw(a0, self() + kBallDistance);
                lw(v1, r.u32(s1) + kBallDistance);
                sltu(at, a0, v1);
                if (r(at) == 0)
                    return finish();
                lui(v0, 0x59);
                lw(s0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lbu(v0, r.u32(v0) + (kTickByteE4 & 0xFFFF));
                sll(s3, v0, 2);
                addu(v0, s3, s0);
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s2);
                PES6_CALL(kDistanceSqToPoint, 0x9D9694);
                addu(v1, s3, s0);
                move(a0, s1);
                lwc1(1, r.u32(v1) + kBallPredictedX);
                lwc1(0, r.u32(v1) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(s0, v0);
                PES6_CALL(kDistanceSqToPoint, 0x9D96BC);
                sltu(at, s0, v0);
                if (r(at) == 0)
                    return finish();
                lbu(a0, r.u32(s1) + kClass);
                bool classOk = false;
                static constexpr int kReceiveClasses[] = {25, 19, 2, 24};
                for (int cls : kReceiveClasses)
                {
                    li(v1, cls);
                    if (r(a0) == r(v1))
                    {
                        classOk = true;
                        break;
                    }
                }
                if (classOk)
                {
                    lui(v1, 0x59);
                    lbu(a0, self() + kId);
                    lbu(v1, r.u32(v1) + (kControlledIdA & 0xFFFF));
                    if (r(a0) != r(v1))
                        return finish();
                }
                lw(a0, r.u32(s1) + kInfo);
                li(v1, 2);
                lw(a0, r.u32(a0) + kInfo);
                lbu(a0, r.u32(a0) + 13);
                r.u64(a0, r(a0) << 56);
                r.u64(a0, r(a0) >> 57);
                bool order = false;
                if (r(a0) == r(v1))
                    order = true;
                if (!order)
                {
                    li(v1, 1);
                    order = r(a0) == r(v1);
                }
                if (!order)
                    order = r(a0) == 0;
                if (!order)
                {
                    li(v1, 11);
                    order = r(a0) == r(v1);
                }
                if (order)
                {
                    lui(v1, 0x59);
                    li(a0, 24);
                    lbu(a1, r.u32(v1) + (kPlayClock & 0xFFFF));
                    sb(r.u32(s1) + kReceiveClock, a1);
                    li(v1, 7);
                    sb(r.u32(s1) + kReactionTimer, a1);
                    sb(r.u32(s1) + kClass, a0);
                    sh(r.u32(s1) + kClassArg, v1);
                }
                return finish();
            }

            // 0x9D9790. A keeper close to the ball (+0x114 of 257 or more): aim lane and ball heading must both be
            // narrow (80 / 64 in 1/256 turn) for the second chance to go on with the flag cleared.
            Flow farFromBall()
            {
                lhu(a0, self() + kHeadingAim);
                lhu(a1, r.u32(s1) + kHeadingAim);
                PES6_CALL(kHeadingDistance, 0x9D9794);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 80);
                if (r(at) != 0)
                {
                    r.u64(s0, 0);
                    PES6_BACK(0x9D97AC, 0x9D95B4);
                    return secondChance();
                }
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, self() + kAimHeading);
                PES6_CALL(kHeadingDistance, 0x9D97BC);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 64);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9D97CC, 0x9D95B4);
                    return secondChance();
                }
                r.u64(s0, 0);
                PES6_BACK(0x9D97D4, 0x9D95B4);
                return secondChance();
            }

            Flow finish() { return Flow::Leave; }
        };

        Result releaseToRecord(Guest &g)
        {
            Frame frame{g, 96, 80, 5};
            if (!frame.enter())
                return Result::Declined;
            ReleaseToRecord release(g);
            if (release.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9D97F4);
        }
    }

    void addKeeper8Rewrites()
    {
        auto keeper = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{.name = name, .group = "k8x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        keeper("Pes6Ai_KeeperCommitToBall", 0x9DABB0, keeperCommitToBall);
        keeper("Pes6Ai_ReleaseToRecord", 0x9D8F10, releaseToRecord);
    }
}
