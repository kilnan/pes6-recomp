// The goalkeeper's two "choosers" called by the keeper step 0x9E02F0 (recomp/game/game_keeper.cpp), group "k3x":
//   0x9DF1F0  "React" (the opponent touched the ball last): what the keeper does when the ball is loose after an
//             opponent's touch
//   0xC567F0  "Point": where the keeper should stand, by the case byte +0x4A (a jump table of 26 cases)
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees); distances are in 1/256 of a
// metre (value / 256 m), squared distances in the same unit squared; hex offsets; floats are pitch units (1/256 m)
// too. Both are resumable: every call goes through the table with its own original call site (PES6_CALL), every taken
// backward branch of the original (also an unconditional `b` to an earlier address, or a conditional one) is a
// PES6_BACK (32 cycles and a possible stop) with the original resume label. All registers (including the 128-bit
// halves, kept by the 64-bit setters), HI/LO, the FPU registers, the accumulator and FCR31 are left as the original
// leaves them, because the callees read the arguments and the later code can see the scratch registers.
//
// ---- 0x9DF1F0: "React" (the opponent touched it last) -------------------------------------------------------------
// The record `p` is the keeper (class 157 "ready", 130, ...). The decision, in steps:
//   1. the keeper's skill: squad row [side +0x12][slot +0x11] of the table 0x592980, attribute +0x81 rescaled to 0..40
//      (0x288670); three 24-byte scratch blocks on the stack are cleared (memset); the point case +0x4A is cleared;
//   2. how far the ball is from the middle of his own goal line (x = -13465 * direction, z = 0): beyond
//      8192 - skill/5 (32 m minus a little) the ball is far: a ready keeper (157) that the side-speed band test
//      0x98F0C0 does not hold goes to the first opponent man's spot (stored at 0x592274/78) and the cover routine
//      0x9D9C50 runs; any other class does nothing;
//   3. otherwise (the ball is near his goal) three ball meeting points are built, each in a 24-byte block (x, y, z of
//      the ball's predicted meeting point, the squared distance of the player to it, the step, the squared distance of
//      the point to the goal-line middle): the opposing first man's (0xA14EC0 / 0xAA9F90 / 0xA15540 by his own
//      cached prediction), the own side's first man's, and the keeper's (with his reach height from squad +0x8C:
//      -584 * (148 + (+0x8C >> 2)) / 183, passed as the approach height of 0xAA9F90);
//   4. the keeper "may act" (s5) when his own meeting point lies in the box in front of his goal: direction * x below
//      -9753 + 20 * skill (38 m) and |z| below 2344 - 2 * skill (9 m);
//   5. the race: the ball's squared distance to the keeper's meeting point (s2) against its squared distance to the
//      opposing first man's point (s8), the latter increased, when the ball's heading is within 512 (of 1/128 turn
//      units) of the keeper's, by the square of 512 minus that difference; when s2 is not below s8 the keeper goes to
//      the "act" test; otherwise the keeper's and the opposing first man's own distances to their points decide: the
//      keeper nearer, or the reaction limits (frames-to-ticks bytes 0x5926EC / 0x5926F4 against the threshold
//      0x5926D8) or the first men's +0x114 send it to the "act" test or to the "stand firm" test;
//   6. the "act" test: the zone flag, a playable ball (0xB27740), the ball's predicted x (index 0x5926F0) in front of
//      the line 0x591E90, the CPU level (0x591BBC) for a human-controlled keeper, +0x114 of at least 640 and the point
//      beyond -9497: then +0xB0 = 0x10000 (the keeper acts) and the point case +0x4A = 12; every other outcome calls
//      the cover routine;
//   7. the "stand firm" test: sqrt(ball to the own first man's point) + 1.5 m against sqrt(ball to the keeper's
//      point): when the own man is not clearly nearer, the same act (and +0x4E takes half the play clock when it
//      equals the reload 0x5926DC); the meeting step beyond 64 frames (step 3) calls 0x9DDCF0 "React" (nobody has it).
//
// ---- 0xC567F0: "Point" --------------------------------------------------------------------------------------------
// Reads the case +0x4A (26 cases of the table 0xCB4750; 11 distinct handlers) and writes the point into the ball
// object (+0x1454 x, +0x145C z) and into the keeper's +0x6C / +0x70. The handlers: a step of at most 1.5 m toward the
// stored target (+0x1CE/+0x1D0); a point kept near the ball's meeting point and pushed 0.6 m along its heading when
// the opponents threaten; the line point shaded toward the attacker (0x9B34C0, sine of the bearing * 2048); closing
// down the opposing first man by the advance distance (0xA2A010, at most 3/4 of his distance to the goal line);
// delegated pointers (0xC55C50, 0xC549E0, 0xAAC070); the human pad (position + velocity * ticks, or 1024 along
// the 8-way stick direction, clamped inside the pitch); and the plain advance (0xC565C0 + 0xC552F0).
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>
#include <cstring>

namespace pes6::rewrite
{
    void addKeeper3Rewrites();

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
            // div rs, rt: HI = remainder, LO = quotient (positive constant divisor, as the recompiled code)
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

        // The frame of the two functions: ra, the saved s registers (128 bit each) and the saved float registers.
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

        // ---- the player record (MatchPlayer) -----------------------------------------------------------------
        constexpr uint32_t kSquadSlot = 0x11;        // u8 slot of the player in his squad (840 bytes per record)
        constexpr uint32_t kSquadSide = 0x12;        // u8 squad (26880 bytes per squad)
        constexpr uint32_t kSide = 0x13;             // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;    // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;            // u8 the action class
        constexpr uint32_t kControlled = 0x24;       // u8 1 = a human pad is controlling him
        constexpr uint32_t kHeading = 0x2A;          // u16 the player's heading
        constexpr uint32_t kPointCase = 0x4A;        // u8 the case of the "Point" question (0xCB4750 table)
        constexpr uint32_t kReactionClock = 0x4E;    // u8 compared with the reload value 0x5926DC
        constexpr uint32_t kPointCopyX = 0x6C;       // float copy of the point
        constexpr uint32_t kPointCopyZ = 0x70;       // float
        constexpr uint32_t kMotionStore = 0x3A;      // u16
        constexpr uint32_t kMotionTick = 0x3E;       // u8
        constexpr uint32_t kPointArg = 0x4F;         // u8
        constexpr uint32_t kAimHeading = 0xA8;       // u16 the heading of the point ahead (read by 0x9B30B0)
        constexpr uint32_t kActFlags = 0xB0;         // u32 bit 0x10000: the keeper acts
        constexpr uint32_t kBallProximity = 0x114;   // u32 a time/distance to the ball (289+ = not close)
        constexpr uint32_t kPosX = 0xE0;             // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;             // float, across the pitch
        constexpr uint32_t kVelX = 0xF0;             // float per tick
        constexpr uint32_t kVelZ = 0xF8;             // float per tick
        constexpr uint32_t kTargetX = 0x1CE;         // s16 the point he heads for, integer
        constexpr uint32_t kTargetZ = 0x1D0;         // s16
        constexpr uint32_t kMarkedId = 0x1D5;        // u8 id of the opponent he closes down (255 = none)

        // the squad table 0x592980: 26880 * squad + 840 * slot
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kSquadSkillByte = 129;    // +0x81, low 7 bits: the skill attribute (rescaled to 0..40)
        constexpr uint32_t kSquadReachByte = 140;    // +0x8C, bits 7..2: reach height = 148 + (byte >> 2) cm

        // ---- the ball object (the pointer at gp - 32252) ----------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;   // gp-relative
        constexpr uint32_t kBallPackedValue = 0x50;  // s32
        constexpr uint32_t kBallHeading = 0x58;      // u16
        constexpr uint32_t kBallMeetingStep = 0x68;  // u8 the step (tick) of the meeting point, 255 = none
        constexpr uint32_t kBallPredictedX = 0x47C;  // float[tick byte]: where the ball will be, along the pitch
        constexpr uint32_t kBallReachA = 0xFC;       // s32[step]
        constexpr uint32_t kBallReachB = 0x10BC;     // s32[step]
        constexpr uint32_t kKeeperPointX = 0x1454;   // float: the point the keeper should stand on ("Point" answer)
        constexpr uint32_t kKeeperPointZ = 0x145C;   // float

        // ---- globals ----------------------------------------------------------------------------------------------
        constexpr uint32_t kFirstManBySide = 0x591E4F;    // u8[2 * side]: the side's first man to the ball (id)
        constexpr uint32_t kPlayerRecords = 0x58E5B0;     // 23 records of 576 bytes (0x240), indexed id % 23
        constexpr uint32_t kStoredPointX = 0x592274;      // float: the opponent spot stored for the cover routine
        constexpr uint32_t kStoredPointZ = 0x592278;      // float
        constexpr uint32_t kApproachHeight = 0x591E70;    // float: the keeper's own reach height (see the header)
        constexpr uint32_t kSideLineX = 0x591E90;         // float[side]
        constexpr uint32_t kCpuLevel = 0x591BBC;          // u8 a CPU level (below 2: the cover routine)
        constexpr uint32_t kPlayClock = 0x591BE4;         // u8 counted in 4-tick units
        constexpr uint32_t kTickThreshold = 0x5926D8;     // float: a tick count above it means "not yet"
        constexpr uint32_t kReactionReload = 0x5926DC;    // u8 reload value of the reaction clock
        constexpr uint32_t kTickByteDE = 0x5926DE;        // u8 ticks
        constexpr uint32_t kReactionLimit = 0x5926EC;     // u8 frames-to-ticks entry
        constexpr uint32_t kTickByteF0 = 0x5926F0;        // u8 index into the ball prediction (x) array
        constexpr uint32_t kTickByteF4 = 0x5926F4;        // u8 frames-to-ticks entry

        // float constants, as bit patterns (the original builds them with lui + ori)
        constexpr uint32_t kGoalLineNeg = 0xC6526400;     // -13465.0 (-52.6 m): the middle of the goal line, behind it
        constexpr uint32_t kGoalLinePos = 0x46526400;     //  13465.0
        constexpr uint32_t kZoneXBase = 0xC6186400;       //  -9753.0 (-38.1 m): the zone in front of the keeper's goal
        constexpr uint32_t kZoneZBase = 0x45128000;       //   2344.0
        constexpr uint32_t kStandLimit = 0xC6146400;      //  -9497.0
        constexpr uint32_t kGoalLineLimit = 0xC6506400;   // -13337.0 (-52.1 m)

        // ---- the machine glue shared by the two functions ----------------------------------------------------------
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

            // the id byte of a side's first man to the ball (in v1, with v0 = 255) as a record index: 255 = record 1,
            // else id % 23 (the quotient and remainder stay in LO/HI); the address of the record is built by the
            // callers in their own registers
            void firstManIndex(int dst)
            {
                if (r(v1) == r(v0))
                {
                    li(dst, 1);
                }
                else
                {
                    li(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(dst, c->hi);
                }
            }

            // `bltz v0` + the unsigned-to-float trick: f12 = (float)(uint32)v0 (the branch on a negative sign bit
            // halves the value keeping its low bit, converts and doubles)
            void unsignedV0ToF12()
            {
                if (r.s(v0) < 0)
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
        };

        // ================================================================================================================
        // 0x9DF1F0: "React" (the opponent touched the ball last)
        // ================================================================================================================
        struct OpponentTouchReact : Machine
        {
            using Machine::Machine;

            uint32_t self() const { return r.u32(s4); }
            // `move a0,s4; move a1,s1; jal 0x9D9C50`: the cover routine (p, the opposing first man's record)
            Flow cover(uint32_t site)
            {
                move(a0, s4);
                move(a1, s1);
                PES6_CALL(0x9D9C50, site);
                return Flow::Leave;
            }

            Flow run()
            {
                // 1. the squad row and the keeper's skill (squad +0x81 & 0x7F rescaled to 0..40)
                lui(a2, 0x59);
                addiu(a2, a2, 10624); // 0x592980
                li(a1, 40);
                move(s4, a0);
                lbu(a3, self() + kSquadSide);
                lh(s7, self() + kGoalDirection);
                lbu(v1, self() + kSquadSlot);
                sll(v0, a3, 4);
                subu(a0, v0, a3);
                sll(v0, v1, 4);
                subu(v1, v0, v1);
                sll(v0, a0, 3);
                subu(a0, v0, a0);
                sll(v0, v1, 3);
                subu(v0, v0, v1);
                sll(v1, a0, 8);
                sll(v0, v0, 3);
                addu(v1, a2, v1);
                addu(v0, v0, v1);
                lbu(v0, r.u32(v0) + kSquadSkillByte);
                andi(a0, v0, 0x7F);
                PES6_CALL(0x288670, 0x9DF26C); // Pes6Attribute_Rescale(attr & 0x7F, 40)

                // the three scratch blocks: opposing first man's meeting (s0), keeper's own (s3), own first man (s6)
                addiu(s3, spr, 224);
                move(s5, v0); // the keeper's skill 0..40
                move(a0, s3);
                r.u64(a1, 0);
                li(a2, 24);
                addiu(s0, spr, 192);
                addiu(s6, spr, 160);
                PES6_CALL(0x1C48E8, 0x9DF28C); // memset(block A, 0, 24)
                move(a0, s0);
                r.u64(a1, 0);
                li(a2, 24);
                PES6_CALL(0x1C48E8, 0x9DF29C); // memset(block B, 0, 24)
                move(a0, s6);
                r.u64(a1, 0);
                li(a2, 24);
                PES6_CALL(0x1C48E8, 0x9DF2AC); // memset(block C, 0, 24)
                sb(self() + kPointCase, 0);

                // 2. the ball's distance to the middle of his own goal line
                luiOri(v0, kGoalLineNeg);
                lh(v1, self() + kGoalDirection);
                mtc1(0, r.u32(v0));
                lw(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                mulS(0, 0, 1);
                cvtWS(0, 0);
                mfc1(a1, 0);
                r.u64(a2, 0);
                PES6_CALL(0x9B3350, 0x9DF2E4); // Pes6Player_SquaredDistanceXZ(ball, goal x, 0)
                unsignedV0ToF12();
                PES6_CALL(0x1CD9E0, 0x9DF31C); // sqrt
                cvtWS(0, 0);
                lui(v1, 0x6666);
                ori(v1, v1, 0x6667);
                mfc1(a2, 0); // the ball's distance to his goal-line middle
                r.mult(0, v1, s5);
                srl(a1, s5, 31);
                r.u64(a0, c->hi);
                li(v1, 8192);
                sra(a0, a0, 1);
                addu(a0, a0, a1); // skill / 5
                subu(v1, v1, a0);
                slt(at, v1, a2);
                if (r(at) == 0)
                    return ballNearGoal();
                return ballFarFromGoal();
            }

            // 0x9DF360: the ball is far from the goal: only a ready keeper (class 157) that the side-speed band test
            // does not hold goes to the opposing first man's spot
            Flow ballFarFromGoal()
            {
                lbu(a0, self() + kClass);
                li(v1, 157);
                if (r(a0) != r(v1))
                    return Flow::Leave;
                lbu(v0, self() + kSide);
                move(a0, s4);
                xori(v0, v0, 1);
                andi(a1, v0, 0xFF);
                PES6_CALL(0x98F0C0, 0x9DF37C); // Pes6Player_TestSideSpeedBand(p, other side)
                if (r(v0) != 0)
                    return Flow::Leave;
                lbu(a0, self() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759); // 0x591E4F
                li(v0, 255);
                xori(a0, a0, 1);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                firstManIndex(v1);
                sll(v0, v1, 3);
                move(a0, s4);
                addu(v1, v0, v1);
                lui(v0, 0x59);
                sll(a1, v1, 6);
                addiu(v0, v0, -6736); // 0x58E5B0
                lui(v1, 0x59);
                addu(a1, v0, a1); // the opposing first man's record
                lwc1(1, r.u32(a1) + kPosX);
                lui(v0, 0x59);
                lwc1(0, r.u32(a1) + kPosZ);
                swc1(r.u32(v1) + 8820, 1); // 0x592274: his spot, for the cover routine
                swc1(r.u32(v0) + 8824, 0); // 0x592278
                PES6_CALL(0x9D9C50, 0x9DF3FC);
                return Flow::Leave;
            }

            // The opposing first man's record into s1: side ^ 1's entry of 0x591E4F, id % 23 (255 = record 1)
            // 0x9DF40C; the same for the own side's first man (s2) is written at its place below.
            // The meeting point of the man in `rec` into the block `buf`: the call 0xA14EC0 says whether his cached
            // prediction is valid; when not, 0xAA9F90 searches the meeting step (`searchLimit` = t0) and a player in
            // class 7 has his prediction reset (0xA15540).
            struct MeetingSites
            {
                uint32_t valid, search, reset;
            };
            Flow meetingOfFirstMan(int rec, uint32_t searchLimit, const MeetingSites &x)
            {
                PES6_CALL(0xA14EC0, x.valid); // Pes6Ball_CachedInterceptValid(record, p)
                if (r(v0) == 0)
                {
                    lw(a2, r.u32(rec) + 0x58);
                    move(a0, rec);
                    move(a1, s4);
                    r.u64(a3, 0);
                    li(t0, int32_t(searchLimit));
                    li(t1, -384);
                    PES6_CALL(0xAA9F90, x.search); // Pes6Ball_FindInterceptStep(record, p, +0x58, 0, limit, -384)
                    lbu(v1, r.u32(rec) + kClass);
                    li(v0, 7);
                    if (r(v1) == r(v0))
                    {
                        move(a0, rec);
                        move(a1, s4);
                        PES6_CALL(0xA15540, x.reset); // Pes6Ball_ResetPlayerIntercept(record, p)
                    }
                }
                return Flow::Next;
            }

            // The ball object's meeting point copied into the block `buf` (x, y, z, then [12] = the squared distance
            // of `rec` to it and [16] = the meeting step), then [20] = the squared distance of the point to the
            // goal-line middle (computed here in the original's integer arithmetic) and the call of 0x9B3350 with
            // the ball itself. The result of the last call is left in v0 for the caller.
            struct SnapshotSites
            {
                uint32_t distanceToRecord, distanceBall;
            };
            Flow snapshotMeetingPoint(int rec, int buf, const SnapshotSites &x)
            {
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                move(a0, rec);
                lwc1(0, r.u32(v0) + kKeeperPointX);
                swc1(r.u32(buf), 0);
                lwc1(0, r.u32(buf));
                lwc1(1, r.u32(v0) + 0x1458);
                cvtWS(0, 0);
                mfc1(a1, 0);
                swc1(r.u32(buf) + 4, 1);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                swc1(r.u32(buf) + 8, 0);
                lwc1(0, r.u32(buf) + 8);
                lbu(v0, r.u32(v0) + kBallMeetingStep);
                cvtWS(0, 0);
                mfc1(a2, 0);
                sw(r.u32(buf) + 16, v0);
                PES6_CALL(0x9B33A0, x.distanceToRecord); // Pes6Player_PlanarDistanceSqToPoint(rec, x, z)
                sw(r.u32(buf) + 12, v0);
                lwc1(3, r.u32(buf));
                lh(v1, self() + kGoalDirection);
                luiOri(v0, kGoalLineNeg);
                mtc1(2, r.u32(v0));
                lwc1(1, r.u32(buf) + 8);
                mtc1(0, 0);
                mtc1(4, r.u32(v1));
                cvtSW(4, 4);
                mulS(2, 2, 4);
                subS(2, 2, 3);
                subS(0, 0, 1);
                cvtWS(2, 2);
                cvtWS(0, 0);
                mfc1(v0, 2);
                mfc1(v1, 0);
                r.mult(v0, v0, v0);
                lw(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtWS(0, 3);
                r.maddu(v0, v1, v1);
                mfc1(a1, 0);
                cvtWS(0, 1);
                mfc1(a2, 0);
                sw(r.u32(buf) + 20, v0); // the delay slot of the call
                PES6_CALL(0x9B3350, x.distanceBall); // Pes6Player_SquaredDistanceXZ(ball, x, z)
                return Flow::Next;
            }

            // 0x9DF40C: the ball is near his goal
            Flow ballNearGoal()
            {
                // the opposing first man's record (s1)
                lbu(a0, self() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759);
                li(v0, 255);
                xori(a0, a0, 1);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                firstManIndex(a0);
                sll(v1, a0, 3);
                lui(v0, 0x59);
                addu(v1, v1, a0);
                addiu(v0, v0, -6736);
                sll(v1, v1, 6);
                move(a1, s4);
                addu(s1, v0, v1);
                move(a0, s1);
                if (meetingOfFirstMan(s1, 512, {0x9DF468, 0x9DF48C, 0x9DF4A8}) == Flow::Stopped)
                    return Flow::Stopped;
                // block s0: his meeting point; then his race to it
                if (snapshotMeetingPoint(s1, s0, {0x9DF4EC, 0x9DF558}) == Flow::Stopped)
                    return Flow::Stopped;
                lwc1(1, r.u32(s0));
                move(s8, v0); // the ball's squared distance to the point
                lwc1(0, r.u32(s0) + 8);
                lui(v1, 0x59);
                lw(s2, r.u32(s0) + 16); // the meeting step of the point
                lui(v0, 0x59);
                li(a0, 64);
                swc1(r.u32(v1) + 8820, 1); // 0x592274: the point for the cover routine
                swc1(r.u32(v0) + 8824, 0); // 0x592278
                PES6_CALL(0x2AE670, 0x9DF580); // frames to ticks (64)
                slt(at, v0, s2);
                if (r(at) != 0)
                {
                    // the meeting step is beyond 64 frames: nobody has the ball (0x9DDCF0 "React")
                    move(a0, s4);
                    PES6_CALL(0x9DDCF0, 0x9DFB00);
                    return Flow::Leave;
                }

                // the own side's first man (s2) and his block (s6)
                lbu(a0, self() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759);
                li(v0, 255);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                firstManIndex(a0);
                sll(v1, a0, 3);
                lui(v0, 0x59);
                addu(v1, v1, a0);
                addiu(v0, v0, -6736);
                sll(v1, v1, 6);
                move(a1, s4);
                addu(s2, v0, v1);
                move(a0, s2);
                if (meetingOfFirstMan(s2, 256, {0x9DF5EC, 0x9DF610, 0x9DF62C}) == Flow::Stopped)
                    return Flow::Stopped;
                if (snapshotMeetingPoint(s2, s6, {0x9DF670, 0x9DF6DC}) == Flow::Stopped)
                    return Flow::Stopped;
                return keeperOwnMeeting();
            }

            // 0x9DF6E4: the keeper's own meeting point (block s3) with his reach height
            Flow keeperOwnMeeting()
            {
                lbu(a3, self() + kSquadSide);
                lui(a2, 0x59);
                move(s6, v0); // the ball's squared distance to the own first man's point
                lbu(a1, self() + kSquadSlot);
                luiOri(v0, 0xB30F6353);
                addiu(a2, a2, 10624);
                li(v1, -584);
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
                r.u64(a0, r(a0) << (32 + 24));
                r.u64(a0, r(a0) >> (32 + 26)); // the byte's bits 7..2
                addiu(a0, a0, 148);            // the reach height in cm
                r.mult(a3, a0, v1);            // * -584
                r.mult(0, v0, a3);             // the division by 183 (magic multiply)
                srl(a2, a3, 31);
                r.u64(v1, c->hi);
                lui(v0, 0x59);
                move(a0, s4);
                move(a1, s4);
                addu(v1, v1, a3);
                sra(v1, v1, 7);
                addu(v1, v1, a2);
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + 7792, 0); // 0x591E70: the approach height
                PES6_CALL(0xA14EC0, 0x9DF77C); // Pes6Ball_CachedInterceptValid(p, p)
                if (r(v0) == 0)
                {
                    lui(v0, 0x59);
                    lw(a2, self() + 0x58);
                    lwc1(0, r.u32(v0) + 7792);
                    move(a0, s4);
                    move(a1, s4);
                    r.u64(a3, 0);
                    cvtWS(0, 0);
                    mfc1(t1, 0);
                    li(t0, 256);
                    PES6_CALL(0xAA9F90, 0x9DF7AC); // Pes6Ball_FindInterceptStep(p, p, +0x58, 0, 256, height)
                    move(a0, s4);
                    move(a1, s4);
                    PES6_CALL(0xA15540, 0x9DF7B8); // Pes6Ball_ResetPlayerIntercept(p, p)
                }
                if (snapshotMeetingPoint(s4, s3, {0x9DF7FC, 0x9DF868}) == Flow::Stopped)
                    return Flow::Stopped;
                move(s2, v0); // the ball's squared distance to the keeper's point
                return mayActAndRace();
            }

            // 0x9DF874: s5 = the keeper may act (his meeting point lies in the zone in front of his goal), then the
            // race of the ball and the heading bonus
            Flow mayActAndRace()
            {
                sll(v0, s5, 2);
                addu(v1, v0, s5);
                sll(v1, v1, 2); // 20 * skill
                luiOri(v0, kZoneXBase);
                mtc1(1, r.u32(v1));
                mtc1(2, r.u32(s7));
                cvtSW(1, 1);
                mtc1(0, r.u32(v0));
                cvtSW(2, 2);
                addS(0, 0, 1); // -9753 + 20 * skill
                lwc1(1, r.u32(s3));
                mulS(1, 2, 1); // direction * x of the point
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.u64(s5, 0);
                }
                else
                {
                    lwc1(0, r.u32(s3) + 8);
                    cvtWS(0, 0);
                    mfc1(v0, 0);
                    if (r.s(v0) <= 0)
                        negu(v0, v0);
                    mtc1(1, r.u32(v0));
                    cvtSW(2, 1);
                    sll(v0, s5, 1);
                    mtc1(0, r.u32(v0));
                    cvtSW(1, 0);
                    luiOri(v0, kZoneZBase);
                    mtc1(0, r.u32(v0));
                    subS(0, 0, 1); // 2344 - 2 * skill
                    r.u64(s5, r.compare(FPU_C_OLT_S(c->f[2], c->f[0])) ? 1 : 0);
                }

                // the heading of the ball against the keeper's: a ball that does not come at him counts the square of
                // how far it is off 512 (1/128 turn units) as extra distance for the keeper's side of the race
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a1, r.u32(v0) + kBallHeading);
                lhu(a0, self() + kAimHeading);
                PES6_CALL(0x9B30B0, 0x9DF928); // Pes6Heading_DistanceCoarse(+0xA8, ball heading)
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a0, r.u32(v0) + kBallHeading);
                lhu(a1, self() + kHeading);
                PES6_CALL(0x9B3070, 0x9DF938); // Pes6Heading_Distance(ball heading, his heading)
                andi(v1, v0, 0xFFFF);
                li(v0, 0x8000);
                subu(v0, v0, v1);
                andi(v0, v0, 0xFFFF);
                srl(v0, v0, 5);
                andi(v1, v0, 0xFFFF);
                slti(at, v1, 513);
                if (r(at) != 0)
                {
                    li(v0, 512);
                    subu(v0, v0, v1);
                    andi(v0, v0, 0xFFFF);
                    r.mult(v0, v0, v0);
                    addu(s8, s8, v0);
                }
                // the race: the ball's distance to the keeper's point against its distance to the opposing man's (plus the bonus)
                slt(at, s2, s8);
                if (r(at) == 0)
                {
                    PES6_BACK(0x9DFB14, 0x9DFA3C);
                    return mayAct();
                }
                lw(v0, r.u32(s0) + 12);
                PES6_BACK(0x9DFB1C, 0x9DF980);
                return compareFirstMen();
            }

            // 0x9DF980: the keeper (block s3) against the opposing first man (block s0): who is nearer to the point
            Flow compareFirstMen()
            {
                lw(v0, r.u32(s0) + 12);
                lw(v1, r.u32(s3) + 12);
                slt(at, v1, v0);
                if (r(at) == 0)
                    return mayAct(); // the opponent is not farther than the keeper: the keeper may act
                lui(v0, 0x59);
                lui(v1, 0x59);
                lbu(v0, r.u32(v0) + 9964); // 0x5926EC
                lwc1(1, r.u32(v1) + 9944); // 0x5926D8
                mtc1(0, r.u32(v0));        // (a byte is never negative: no unsigned trick)
                cvtSW(0, 0);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return mayAct();
                lui(v0, 0x59);
                lbu(v0, r.u32(v0) + 9972); // 0x5926F4
                mtc1(0, r.u32(v0));
                cvtSW(0, 0);
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return standFirm();
                lw(v1, r.u32(s1) + kBallProximity);
                lw(v0, self() + kBallProximity);
                sltu(at, v1, v0);
                if (r(at) != 0)
                    return standFirm();
                sltiu(at, v1, 289);
                if (r(at) == 0)
                    return standFirm();
                return mayAct();
            }

            // 0x9DFA3C: the keeper may act: needs the zone flag s5, a playable ball (0xB27740), a ball point he can
            // reach in front of the line, then the act (+0xB0 = 0x10000, case 12)
            Flow mayAct()
            {
                if (r(s5) == 0)
                    return cover(0x9DFC2C);
                move(a0, s4);
                PES6_CALL(0xB27740, 0x9DFA44); // Pes6Match_RefreshTeamSlotLines(p)
                if (r(v0) == 0)
                    return cover(0x9DFC2C);
                lui(v1, 0x59);
                lbu(a2, self() + kSide);
                mtc1(0, r.u32(s7));
                lbu(v1, r.u32(v1) + 9968); // 0x5926F0
                lw(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lui(a1, 0x59);
                cvtSW(2, 0);
                addiu(a1, a1, 7824); // 0x591E90
                sll(a2, a2, 2);
                sll(v1, v1, 2);
                addu(a1, a1, a2);
                addu(v1, v1, a0);
                lwc1(1, r.u32(a1));
                lwc1(0, r.u32(v1) + kBallPredictedX);
                mulS(1, 2, 1);
                mulS(0, 2, 0);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return cover(0x9DFC2C);
                lbu(a0, self() + kControlled);
                li(v1, 1);
                if (r(a0) == r(v1))
                {
                    // a human controls him: only with a low CPU level
                    lui(v1, 0x59);
                    lbu(v1, r.u32(v1) + 7100); // 0x591BBC
                    slti(at, v1, 2);
                    if (r(at) == 0)
                    {
                        PES6_BACK(0x9DFBF8, 0x9DFAB0);
                        return mayActAway();
                    }
                    return cover(0x9DFC04);
                }
                return mayActAway();
            }

            // 0x9DFAB0: the keeper is far enough from the ball (+0x114 >= 640) and the point is deep enough in front
            // of his goal: he acts
            Flow mayActAway()
            {
                lw(v1, self() + kBallProximity);
                sltiu(v1, v1, 640);
                if (r(v1) != 0)
                    return cover(0x9DFC18);
                mtc1(1, r.u32(s7));
                luiOri(v1, kStandLimit);
                lwc1(0, r.u32(s3));
                cvtSW(1, 1);
                mulS(1, 1, 0);
                mtc1(0, r.u32(v1));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return cover(0x9DFC18);
                actNow();
                return Flow::Leave;
            }

            // +0xB0 = 0x10000 (the keeper acts), the point case 12
            void actNow()
            {
                lui(a0, 1);
                li(v1, 12);
                sw(self() + kActFlags, a0);
                sb(self() + kPointCase, v1);
            }

            // 0x9DFB24: the ball is nearer than the keeper's own reach: sqrt(ball to the own first man's point) + 1.5 m
            // against sqrt(ball to the keeper's point)
            Flow standFirm()
            {
                mtc1(0, r.u32(s6));
                cvtSW(12, 0);
                PES6_CALL(0x1CD9E0, 0x9DFB28); // sqrt
                cvtWS(0, 0);
                mtc1(1, r.u32(s2));
                mfc1(v0, 0);
                cvtSW(12, 1);
                addiu(s0, v0, 384);
                PES6_CALL(0x1CD9E0, 0x9DFB44); // sqrt
                cvtWS(0, 0);
                mfc1(v1, 0);
                slt(v1, s0, v1);
                if (r(v1) != 0)
                    return cover(0x9DFBA0);
                lbu(a0, self() + kControlled);
                li(v1, 1);
                if (r(a0) == r(v1))
                {
                    lui(v1, 0x59);
                    lbu(v1, r.u32(v1) + 7100); // 0x591BBC
                    slti(at, v1, 2);
                    if (r(at) == 0)
                    {
                        PES6_BACK(0x9DFBBC, 0x9DFB74);
                        return reactionClock();
                    }
                    return cover(0x9DFBC8);
                }
                return reactionClock();
            }

            // 0x9DFB74: when the reaction clock +0x4E equals the reload it is replaced by the play clock / 2; then act
            Flow reactionClock()
            {
                lui(v1, 0x59);
                lbu(a0, self() + kReactionClock);
                lbu(v1, r.u32(v1) + 9948); // 0x5926DC
                if (r(a0) == r(v1))
                {
                    lui(v1, 0x59);
                    lbu(v1, r.u32(v1) + 7140); // 0x591BE4
                    srl(v1, v1, 1);
                    sb(self() + kReactionClock, v1);
                    PES6_BACK(0x9DFBE4, 0x9DFB88);
                }
                actNow();
                return Flow::Leave;
            }
        };

        Result reactOpponentTouched(Guest &g)
        {
            Frame frame{g, 256, 144, 9, 0};
            if (!frame.enter())
                return Result::Declined;
            OpponentTouchReact react(g);
            if (react.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DFC5C);
        }

        // ================================================================================================================
        // 0xC567F0: "Point" (where the keeper stands, by the case +0x4A)
        // ================================================================================================================
        constexpr uint32_t kCaseTable = 0xCB4750;     // 26 handler addresses
        constexpr uint32_t kCaseCount = 26;
        constexpr uint32_t kCaseStepToTarget = 0xC5685C;  // step (at most 1.5 m) toward the stored target
        constexpr uint32_t kCaseKeepMeeting = 0xC56984;   // keep the ball's meeting point, pushed along its heading
        constexpr uint32_t kCaseLineShade = 0xC56AD4;     // on the goal line, shaded toward the stored spot
        constexpr uint32_t kCaseCloseDown = 0xC56BA8;     // close down the opposing first man
        constexpr uint32_t kCaseMarkedPointer = 0xC56D34; // 0xC55C50 for the marked player
        constexpr uint32_t kCaseBallPointer = 0xC56D78;   // 0xC549E0 first, then as the meeting case
        constexpr uint32_t kCasePad = 0xC56ED0;           // the human pad
        constexpr uint32_t kCaseAdvance = 0xC57020;       // the plain advance, +0xB0 cleared first
        constexpr uint32_t kCaseCachedMeeting = 0xC57064; // 0xAAC070
        constexpr uint32_t kCaseDefault = 0xC57074;       // cases 26 and up (and the table entry of the plain advance)
        constexpr uint32_t kCaseAdvanceByCase = 0xC570A8; // the advance chooser with the case byte

        struct KeeperPoint : Machine
        {
            using Machine::Machine;

            uint32_t self() const { return r.u32(s2); }

            // 0xC570C0: the point is final: copied from the ball object to the keeper's +0x6C / +0x70
            Flow publish()
            {
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, r.u32(v1) + kKeeperPointX);
                swc1(self() + kPointCopyX, 0);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                swc1(self() + kPointCopyZ, 0);
                return Flow::Leave;
            }

            Flow run()
            {
                lui(v0, 0x59);
                move(s2, a0);
                lh(a1, self() + kGoalDirection);
                lhu(a2, r.u32(v0) + 8814); // 0x59226E
                mtc1(1, r.u32(a1));
                lui(v0, 0xC653);
                cvtSW(1, 1);
                r.u64(v1, r(v0) | 0x6400);
                lbu(v0, self() + kPointCase);
                mtc1(0, r.u32(v1));
                sltiu(at, v0, int32_t(kCaseCount));
                mulS(20, 0, 1); // f20 = -13529 * direction: the goal line behind his own goal (x)
                if (r(at) == 0)
                    return advanceDefault();
                lui(v1, 0xCB);
                sll(v0, v0, 2);
                addiu(v1, v1, 18256); // 0xCB4750
                addu(v0, v0, v1);
                lw(v0, r.u32(v0));
                switch (r.u32(v0)) // jr v0 (the entry was checked against these labels at the entry of the rewrite)
                {
                case kCaseStepToTarget:
                    return stepToTarget();
                case kCaseKeepMeeting:
                    return keepMeeting();
                case kCaseLineShade:
                    return lineShade();
                case kCaseCloseDown:
                    return closeDown();
                case kCaseMarkedPointer:
                    return markedPointer();
                case kCaseBallPointer:
                    return ballPointer();
                case kCasePad:
                    return padPoint();
                case kCaseAdvance:
                    return advance();
                case kCaseCachedMeeting:
                    return cachedMeeting();
                case kCaseDefault:
                    return advanceDefault();
                case kCaseAdvanceByCase:
                    return advanceByCase();
                default:
                    return Flow::Leave;
                }
            }

            // 0xC5685C: the stored target (+0x1CE/+0x1D0) becomes the point; the keeper walks toward it at most 1.5 m
            // per call (the point is his own position plus 384 along the bearing to the target)
            Flow stepToTarget()
            {
                lh(v1, self() + kTargetX);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + kKeeperPointX, 0);
                lh(v1, self() + kTargetZ);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + kKeeperPointZ, 0);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                PES6_CALL(0x9B33A0, 0xC568A8); // Pes6Player_PlanarDistanceSqToPoint(p, x, z)
                unsignedV0ToF12();
                PES6_CALL(0x1CD9E0, 0xC568DC); // sqrt: his distance to the target
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtWS(0, 0);
                lwc1(12, r.u32(v0) + kKeeperPointX);
                lwc1(13, r.u32(v0) + kKeeperPointZ);
                mfc1(s0, 0);
                move(a0, s2);
                PES6_CALL(0x9B3480, 0xC568F8); // Pes6Player_AngleTo(p, x, z)
                slti(at, s0, 385);
                andi(s1, v0, 0xFFFF); // the bearing to the target (the delay slot of the branch)
                if (r(at) != 0)
                    return publish(); // already within 1.5 m
                move(a0, s1);
                li(a1, 384);
                PES6_CALL(0xBBB990, 0xC56910); // Pes6Math_CosineScaled(bearing, 384)
                mtc1(1, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, self() + kPosX);
                move(a0, s1);
                cvtSW(1, 1);
                li(a1, 384);
                addS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                PES6_CALL(0xBBB9C0, 0xC56934); // Pes6Math_ScaledSine(bearing, 384)
                mtc1(1, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, self() + kPosZ);
                cvtSW(1, 1);
                addS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, r.u32(v1) + kKeeperPointX);
                cvtWS(0, 0);
                mfc1(v1, 0);
                sh(self() + kTargetX, v1);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                cvtWS(0, 0);
                mfc1(v1, 0);
                sh(self() + kTargetZ, v1);
                return publish();
            }

            // The sites of the "push the point 0.6 m along the ball's heading" block (two copies in the original)
            struct PushSites
            {
                uint32_t cosine, sine, back;
            };
            void pushAlongBall(const PushSites &x, Flow &flow)
            {
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a0, r.u32(v0) + kBallHeading);
                li(a1, 160);
                flow = Flow::Stopped;
                if (!callOrStop(0xBBB990, x.cosine))
                    return;
                mtc1(0, r.u32(v0));
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(1, 0);
                lwc1(0, r.u32(v0) + kKeeperPointX);
                addS(0, 0, 1);
                swc1(r.u32(v0) + kKeeperPointX, 0);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lhu(a0, r.u32(v0) + kBallHeading);
                li(a1, 160);
                if (!callOrStop(0xBBB9C0, x.sine))
                    return;
                mtc1(0, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(1, 0);
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                addS(0, 0, 1);
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                c->branch_pc = x.back;
                c->in_delay_slot = false;
                if (g.backEdge(0xC570C0))
                    return;
                flow = Flow::Next;
            }
            bool callOrStop(uint32_t target, uint32_t site)
            {
                c->branch_pc = site;
                c->in_delay_slot = false;
                return g.call(target, site);
            }

            // The sites of the gate that decides whether the meeting point is kept (the same code twice)
            struct GateSites
            {
                uint32_t playable, nearby, heading;
                PushSites push;
            };
            // 0xC569DC / 0xC56DD8: the ball's own distance from the keeper (s0) against its predicted reach; a playable
            // ball (0x9D9B50) coming into the keeper's half, with opponents around the point (0x990750 within 2 m),
            // and the keeper far enough (320) or the ball heading away from his +0xA8 (112 or more): the point is
            // pushed 0.6 m along the ball's heading
            Flow meetingGate(const GateSites &x)
            {
                lw(a2, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtWS(0, 0);
                lbu(v1, r.u32(a2) + kBallMeetingStep);
                mfc1(s0, 0);
                sll(a1, v1, 2);
                addu(v1, a1, a2);
                lw(a0, r.u32(v1) + kBallReachB);
                if (r.s(a0) <= 0)
                    negu(a0, a0);
                addu(v1, a1, a2);
                lw(v1, r.u32(v1) + kBallReachA);
                slt(at, v1, a0);
                if (r(at) == 0)
                    return publish();
                move(a0, s2);
                PES6_CALL(0x9D9B50, x.playable);
                if (r(v0) == 0)
                    return publish();
                lw(a1, r.u32(gp) + uint32_t(kBallObjectPtr));
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + 9964); // 0x5926EC
                lbu(a0, r.u32(a1) + kBallMeetingStep);
                slt(v1, a0, v1);
                if (r(v1) != 0)
                    return publish();
                lh(a0, self() + kGoalDirection);
                luiOri(v1, kGoalLineLimit);
                lwc1(12, r.u32(a1) + kKeeperPointX);
                mtc1(0, r.u32(v1));
                mtc1(1, r.u32(a0));
                cvtSW(1, 1);
                mulS(1, 1, 12);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return publish();
                lw(v1, r.u32(a1) + kBallPackedValue);
                slti(at, v1, 6145);
                if (r(at) != 0)
                    return publish();
                lbu(v0, self() + kSide);
                lwc1(13, r.u32(a1) + kKeeperPointZ);
                xori(v0, v0, 1);
                li(a1, 512);
                andi(a0, v0, 0xFF);
                PES6_CALL(0x990750, x.nearby); // Pes6Player_CountNearbyRecords(other side, 512, x, z)
                if (r(v0) == 0)
                    return publish();
                slti(v0, s0, 320);
                if (r(v0) == 0)
                {
                    lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                    lhu(a1, r.u32(v0) + kBallHeading);
                    lhu(a0, self() + kAimHeading);
                    PES6_CALL(0x9B30B0, x.heading); // Pes6Heading_DistanceCoarse(+0xA8, ball heading)
                    andi(v1, v0, 0xFFFF);
                    slti(v1, v1, 112);
                    if (r(v1) != 0)
                        return publish();
                }
                Flow flow;
                pushAlongBall(x.push, flow);
                if (flow == Flow::Stopped)
                    return Flow::Stopped;
                return publish();
            }

            // 0xC56984: the ball's meeting point, kept
            Flow keepMeeting()
            {
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                PES6_CALL(0x9B33A0, 0xC569A0); // Pes6Player_PlanarDistanceSqToPoint(p, x, z)
                unsignedV0ToF12();
                PES6_CALL(0x1CD9E0, 0xC569D4); // sqrt: his distance to the point
                return meetingGate({0xC56A14, 0xC56A90, 0xC56AB4, {0xC570E4, 0xC5710C, 0xC57128}});
            }

            // 0xC56D78: the ball pointer first (0xC549E0 refreshes the point), then the same gate
            Flow ballPointer()
            {
                PES6_CALL(0xC549E0, 0xC56D78);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                mfc1(a1, 1);
                mfc1(a2, 0);
                move(a0, s2);
                PES6_CALL(0x9B33A0, 0xC56D9C);
                unsignedV0ToF12();
                PES6_CALL(0x1CD9E0, 0xC56DD0);
                return meetingGate({0xC56E10, 0xC56E8C, 0xC56EB0, {0xC57138, 0xC57160, 0xC5717C}});
            }

            // 0xC56AD4: the line point: on the goal line (x = f20), z shaded by the sine of the bearing from the line's
            // middle to the stored opponent spot (2048 = 8 m), pushed out by |z| / 12 along his direction
            Flow lineShade()
            {
                lui(v1, 0x59);
                lui(v0, 0x59);
                lwc1(14, r.u32(v1) + 8820); // 0x592274
                lwc1(15, r.u32(v0) + 8824); // 0x592278
                mtc1(13, 0);
                c->f[12] = c->f[20];
                PES6_CALL(0x9B34C0, 0xC56AE8); // Pes6Math_PointBearing((x line, 0), stored spot)
                andi(s0, v0, 0xFFFF);
                li(a1, 2048);
                move(a0, s0);
                PES6_CALL(0xBBB990, 0xC56AF8); // Pes6Math_CosineScaled(bearing, 2048)
                mtc1(0, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                move(a0, s0);
                li(a1, 2048);
                cvtSW(0, 0);
                addS(0, 20, 0);
                swc1(r.u32(v1) + kKeeperPointX, 0);
                PES6_CALL(0xBBB9C0, 0xC56B18); // Pes6Math_ScaledSine(bearing, 2048)
                mtc1(0, r.u32(v0));
                lui(v1, 0x2AAA);
                lw(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                ori(v1, v1, 0xAAAB);
                cvtSW(0, 0);
                swc1(r.u32(a0) + kKeeperPointZ, 0);
                lw(a3, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(0, r.u32(a3) + kKeeperPointZ);
                cvtWS(0, 0);
                mfc1(a0, 0);
                r.mult(0, v1, a0);
                srl(a0, a0, 31);
                r.u64(v1, c->hi);
                sra(v1, v1, 1);
                addu(a0, v1, a0); // z / 12
                if (r.s(a0) <= 0)
                    negu(a0, a0);
                lh(v1, self() + kGoalDirection);
                r.mult(a2, v1, a0);
                li(a1, 4);
                lwc1(0, r.u32(a3) + kKeeperPointX);
                mtc1(1, r.u32(a2));
                lui(v1, 0x59);
                lui(a0, 1);
                cvtSW(1, 1);
                addS(0, 0, 1);
                swc1(r.u32(a3) + kKeeperPointX, 0);
                sh(self() + kMotionStore, a1);
                lbu(v1, r.u32(v1) + 9950); // 0x5926DE
                sb(self() + kMotionTick, v1);
                sw(self() + kActFlags, a0); // 0x10000: the keeper acts
                return publish();
            }

            // 0xC56BA8: close down the opposing first man: from his spot, the advance (0xA2A010, at most 3/4 of his
            // distance to the goal line) along the bearing to the goal line he attacks
            Flow closeDown()
            {
                lbu(a0, self() + kSide);
                lui(v1, 0x59);
                addiu(v1, v1, 7759);
                li(v0, 255);
                xori(a0, a0, 1);
                sll(a0, a0, 1);
                addu(v1, v1, a0);
                lbu(v1, r.u32(v1));
                firstManIndex(v1);
                sll(v0, v1, 3);
                lui(a0, 0x59);
                addu(v0, v0, v1);
                addiu(a0, a0, -6736);
                lbu(v1, self() + kMarkedId);
                sll(a1, v0, 6);
                li(v0, 255);
                addu(s1, a0, a1); // the opposing first man's record
                if (r(v1) == r(v0))
                {
                    li(a0, 1);
                }
                else
                {
                    li(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(a0, c->hi);
                }
                sll(v0, a0, 3);
                lui(v1, 0x59);
                addu(a0, v0, a0);
                addiu(v1, v1, -6736);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                lwc1(21, r.u32(s1) + kPosX);
                lwc1(20, r.u32(s1) + kPosZ);
                sll(a1, a0, 6);
                move(a0, s2);
                addu(a1, v1, a1); // the marked player's record
                li(a2, 80);
                swc1(r.u32(v0) + kKeeperPointX, 21); // the point starts on the opposing man
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                swc1(r.u32(v0) + kKeeperPointZ, 20);
                PES6_CALL(0xA2A010, 0xC56C4C); // Pes6Ai_EstimateApproachOffset(p, record, 80)
                lh(v1, self() + kGoalDirection);
                mtc1(0, 0);
                addiu(s0, v0, 384);
                lui(v0, 0xC652);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[21]));
                ori(v0, v0, 0x6400);
                subS(0, 20, 0);
                mtc1(2, r.u32(v1));
                mtc1(1, r.u32(v0));
                cvtSW(2, 2);
                c->f[1] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[2])); // msub.s: his x from the goal line
                FPU_SET_ACC(c, FPU_MUL_S(c->f[0], c->f[0]));
                c->f[12] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[1])); // madd.s: squared distance, in float
                PES6_CALL(0x1CD9E0, 0xC56C84); // sqrt: his distance to the goal-line middle
                cvtWS(0, 0);
                mfc1(v1, 0);
                sll(v0, v1, 1);
                addu(v1, v0, v1);
                sra(v0, v1, 2);
                if (r.s(v1) < 0)
                {
                    addiu(v0, v1, 3);
                    sra(v0, v0, 2);
                }
                slt(at, v0, s0);
                if (r(at) != 0)
                    move(s0, v0); // the advance is at most 3/4 of his distance
                lh(v1, r.u32(s1) + kGoalDirection);
                luiOri(v0, kGoalLinePos);
                move(a0, s1);
                mtc1(0, r.u32(v0));
                mtc1(13, 0);
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                mulS(12, 0, 1);
                PES6_CALL(0x9B3480, 0xC56CE4); // Pes6Player_AngleTo(opponent, goal line he attacks)
                andi(s1, v0, 0xFFFF);
                move(a1, s0);
                move(a0, s1);
                PES6_CALL(0xBBB990, 0xC56CF4);
                mtc1(0, r.u32(v0));
                move(a0, s1);
                move(a1, s0);
                cvtSW(0, 0);
                lw(v0, r.u32(gp) + uint32_t(kBallObjectPtr));
                addS(0, 21, 0);
                swc1(r.u32(v0) + kKeeperPointX, 0);
                PES6_CALL(0xBBB9C0, 0xC56D14);
                mtc1(0, r.u32(v0));
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                cvtSW(0, 0);
                addS(0, 20, 0);
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                return publish();
            }

            // 0xC56D34: the marked player's pointer 0xC55C50(p, record of +0x1D5)
            Flow markedPointer()
            {
                lbu(v1, self() + kMarkedId);
                li(v0, 255);
                if (r(v1) == r(v0))
                {
                    li(a0, 1);
                }
                else
                {
                    li(v0, 23);
                    r.divide(r.u32(v1), 23);
                    r.u64(a0, c->hi);
                }
                sll(v1, a0, 3);
                lui(v0, 0x59);
                addu(v1, v1, a0);
                addiu(v0, v0, -6736);
                sll(v1, v1, 6);
                move(a0, s2);
                addu(a1, v0, v1);
                PES6_CALL(0xC55C50, 0xC56D68);
                return publish();
            }

            // 0xC56ED0 (case 20): the human pad. Without a stick direction (0x591E7C == 0) the point is his position
            // plus his velocity times the tick byte 0x5926DE; with one, 1024 along the 8-way heading; then clamped
            // inside the pitch
            Flow padPoint()
            {
                PES6_CALL(0x99E470, 0xC56ED0); // Pes6Player_PadCommands(p)
                lui(v1, 0x59);
                lw(v1, r.u32(v1) + 7804); // 0x591E7C
                if (r(v1) != 0)
                {
                    move(a0, s2);
                    PES6_CALL(0x99DFF0, 0xC57184); // Pes6Player_GetEightWayHeading
                    andi(s0, v0, 0xFFFF);
                    li(a1, 1024);
                    move(a0, s0);
                    PES6_CALL(0xBBB990, 0xC57194);
                    mtc1(1, r.u32(v0));
                    lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    lwc1(0, self() + kPosX);
                    move(a0, s0);
                    cvtSW(1, 1);
                    li(a1, 1024);
                    addS(0, 0, 1);
                    swc1(r.u32(v1) + kKeeperPointX, 0);
                    PES6_CALL(0xBBB9C0, 0xC571B8);
                    mtc1(1, r.u32(v0));
                    lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                    lwc1(0, self() + kPosZ);
                    cvtSW(1, 1);
                    addS(0, 0, 1);
                    swc1(r.u32(v1) + kKeeperPointZ, 0);
                    PES6_BACK(0xC571D4, 0xC56F8C);
                    return clampToPitch();
                }
                lui(v1, 0x59);
                lbu(v1, r.u32(v1) + 9950); // 0x5926DE (a byte is never negative: no unsigned trick)
                lwc1(3, self() + kVelX);
                mtc1(0, r.u32(v1));
                cvtSW(2, 0);
                lwc1(1, self() + kPosX);
                lw(a0, r.u32(gp) + uint32_t(kBallObjectPtr));
                mtc1(0, 0);
                lui(v1, 0x59);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                swc1(r.u32(a0) + kKeeperPointX, 0);
                lbu(v1, r.u32(v1) + 9950);
                lwc1(3, self() + kVelZ);
                mtc1(0, r.u32(v1));
                cvtSW(2, 0);
                lwc1(1, self() + kPosZ);
                lw(v1, r.u32(gp) + uint32_t(kBallObjectPtr));
                mtc1(0, 0);
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                swc1(r.u32(v1) + kKeeperPointZ, 0);
                return clampToPitch();
            }

            // 0xC56F8C: x kept inside +-13465 (outside: +-13433), z inside +-8729 (outside: +-8697)
            Flow clampToPitch()
            {
                lw(a1, r.u32(gp) + uint32_t(kBallObjectPtr));
                luiOri(v1, 0x46526400);
                mtc1(0, r.u32(v1));
                lwc1(1, r.u32(a1) + kKeeperPointX);
                const bool xInside = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                addiu(a0, a1, int32_t(kKeeperPointX));
                if (!xInside)
                {
                    luiOri(v1, 0x4651E400);
                    sw(r.u32(a0), v1);
                    PES6_BACK(0xC571E4, 0xC56FD4);
                }
                else
                {
                    luiOri(v1, 0xC6526400);
                    mtc1(0, r.u32(v1));
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        luiOri(v1, 0xC651E400);
                        sw(r.u32(a0), v1);
                    }
                }
                lw(a1, r.u32(gp) + uint32_t(kBallObjectPtr));
                luiOri(v1, 0x46086400);
                mtc1(0, r.u32(v1));
                lwc1(1, r.u32(a1) + kKeeperPointZ);
                const bool zInside = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                addiu(a0, a1, int32_t(kKeeperPointZ));
                if (!zInside)
                {
                    luiOri(v1, 0x4607E400);
                    sw(r.u32(a0), v1);
                    PES6_BACK(0xC571F4, 0xC570C0);
                    return publish();
                }
                luiOri(v1, 0xC6086400);
                mtc1(0, r.u32(v1));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    luiOri(v1, 0xC607E400);
                    sw(r.u32(a0), v1);
                }
                return publish();
            }

            // 0xC57020: the plain advance: +0xB0 cleared, the advance distance (0xC565C0), the case argument
            // (0x9DA300 fills +0x4F) and the adjuster 0xC552F0(p, advance, +0x4F)
            Flow advance()
            {
                sw(self() + kActFlags, 0);
                PES6_CALL(0xC565C0, 0xC57020); // Pes6Ai_ComputeKeeperAdvanceDistance(p)
                move(s0, v0);
                move(a0, s2);
                addiu(a1, s2, int32_t(kPointArg));
                PES6_CALL(0x9DA300, 0xC57030);
                lbu(a2, self() + kPointArg);
                move(a1, s0);
                move(a0, s2);
                PES6_CALL(0xC552F0, 0xC57040); // Pes6Ai_AdjustKeeperPoint(p, advance, +0x4F)
                return publish();
            }

            // 0xC57064
            Flow cachedMeeting()
            {
                PES6_CALL(0xAAC070, 0xC57064); // Pes6Ball_GetCachedPlayerIntercept
                return publish();
            }

            // 0xC57074: any case byte of 26 and up: the same advance with its own call sites
            Flow advanceDefault()
            {
                move(a0, s2);
                sw(self() + kActFlags, 0);
                PES6_CALL(0xC565C0, 0xC57078);
                move(s0, v0);
                move(a0, s2);
                addiu(a1, s2, int32_t(kPointArg));
                PES6_CALL(0x9DA300, 0xC57088);
                lbu(a2, self() + kPointArg);
                move(a1, s0);
                move(a0, s2);
                PES6_CALL(0xC552F0, 0xC57098);
                return publish();
            }

            // 0xC570A8: the advance chooser with +0xB0 left as it is and the case byte as the argument
            Flow advanceByCase()
            {
                PES6_CALL(0xC565C0, 0xC570A8);
                lbu(a2, self() + kPointCase);
                move(a0, s2);
                move(a1, v0);
                PES6_CALL(0xC552F0, 0xC570B8);
                return publish();
            }
        };

        bool isKnownCaseLabel(uint32_t target)
        {
            switch (target)
            {
            case kCaseStepToTarget:
            case kCaseKeepMeeting:
            case kCaseLineShade:
            case kCaseCloseDown:
            case kCaseMarkedPointer:
            case kCaseBallPointer:
            case kCasePad:
            case kCaseAdvance:
            case kCaseCachedMeeting:
            case kCaseDefault:
            case kCaseAdvanceByCase:
                return true;
            default:
                return false;
            }
        }

        Result keeperPoint(Guest &g)
        {
            // the jump table is read as the original does; a target that is not one of its known labels is left to
            // the original before anything changes
            const uint32_t player = g.reg(a0);
            const uint8_t caseByte = g.read<uint8_t>(player + kPointCase);
            if (caseByte < kCaseCount && !isKnownCaseLabel(g.read<uint32_t>(kCaseTable + 4u * caseByte)))
                return Result::Declined;
            Frame frame{g, 80, 64, 3, 2};
            if (!frame.enter())
                return Result::Declined;
            KeeperPoint point(g);
            if (point.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xC57214);
        }
    }

    void addKeeper3Rewrites()
    {
        Rewrite r{.name = "Pes6Keeper_ReactOpponentTouched", .group = "k3x", .addr = 0x9DF1F0, .run = reactOpponentTouched,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);

        Rewrite point{.name = "Pes6Keeper_ChoosePoint", .group = "k3x", .addr = 0xC567F0, .run = keeperPoint,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        point.image = "game";
        point.wholeRam = true;
        add(point);
    }
}

#undef PES6_CALL
#undef PES6_BACK
