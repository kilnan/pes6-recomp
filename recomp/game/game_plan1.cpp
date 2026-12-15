// The ball carrier's plan 1 tick, 0x94CD70 (game.ovl): the largest of the carrier plans, 3254 instructions.
//
// Plan 1 is the normal attacking plan: the plan chooser 0x960450 gives it most of the time, plan 0 and plan 2 hand
// carriers over to it, and the carrier's tick 0x957640 runs it every tick of the player on the ball through the +0x1E0
// dispatch (docs/GAME_AI.md section 16). Like the other long plans it is a state machine on the player's stage word
// +0x1E4 (a jump table at 0xCA9920, 12 words). One tick does, in this order:
//   1. his position group (0x292D80, s4); f20 = +1 / -1, the way he attacks along x; s0 = "may he act on a staged
//      button" (no special motion code 50, not right on top of the ball);
//   2. a fast ball (speed above 16 units per tick) with a staged button press: 0x9630D0 decides, the press is released
//      (0x965E50, the side's flag cell 0xCB539C set) and the tick is over;
//   3. the aim is snapped to a free 45 degree sector (0x967760, s1);
//   4. a fresh plan (stage 0): the run chance 0x950560 sends him into stage 3 (64 frames, and a kick request kind 2 when
//      he is wide and the way ahead is free) or into stage 1; the stage timer is loaded;
//   5. the per-tick pass dice 0x963340 against random(100) may post an event record 8;
//   6. the stage table:
//        stage 1  look-around: the safe pass option 0, then (0x94E980) pass options 1 and 3, the action chooser, two dice
//                 for the pass, and the helpers in a row (wing cut-in shot, safe pass request, timed action 10,
//                 build-up passes, forward pass to a lane mate, move request, aimed kick, hold or sprint -> stage 4,
//                 keeper duel -> stage 7, run chance -> stage 3, flank run -> stage 2, phase 4 / 5 turn into plan 3);
//        stage 2  flank run: with the timer out, the aimed kick helper 0x949020 across the pitch or the kick at the run
//                 bearing, else the common step;
//        stage 3  carry along the aim: aimed-kick request kind 4, action chooser (phase 5), pass dice, run chance,
//                 move request, keeper duel -> stage 7, and the turn-back test (stage 8, 96 frames);
//        stage 4  hold or sprint burst 0x967AC0, a request kind 5; stages 6, 7, 8, 10, 11: short ladders of the same
//                 gates (keeper duel, push-on test 0x963CF0 -> plan 3, action chooser, pass dice, steer 0x96D0A0);
//        stage 0, 5, 9 and everything above 11, and the end of most stages: the common step 0x94D724.
//   7. the common step clears the side's carry flag and chooses the heading by stage: the carry helper 0x94C850, the
//      side's direction lists (0x952FE0) scanned up to three times for a free direction, the heading checked against body
//      and aim (octant cost bytes 0x952A50, free sector 0x9513C0), the request picker 0x94B410, the shot or cross check
//      0x95BB00, the release test 0x964E20 / 0x964DA0, and at the end the steer 0x96D0A0 along the chosen heading.
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared, so 0x100000 is (4 m)^2), hex offsets. The function
// is resumable: every call goes through the table with its own original call site (PES6_CALL) and every backward
// branch of the original, taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume label: the
// original jumps back to an earlier label there, the structured code continues with the step that starts at it. The
// jump of the stage table is read from guest RAM as the original does; a table with an entry that is not one of the
// 10 known labels is declined before anything is touched. All registers (including the 128-bit halves, kept by the
// 64-bit setters), HI/LO, the FPU registers and FCR31 are left as the original leaves them, because the callees read
// the arguments and the game's later code can see the scratch registers.
//
// One path of the original is unreachable and not written: in the stage-3 request ladder (0x94E3A8) the octant byte,
// which is at most 255, is compared with 1875, so the branch to 0x94FB1C (pass dice, aimed kick with power 35) never
// runs. A few other instructions are dead too (the id 255 cases of the record lookups right after a test for 255, the
// negative-sum case of 0x94ED28); those are kept as the original has them.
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

        // The 128-byte frame: ra at +0x60, s4..s0 below it (128 bit each), f20 at +0.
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
            Leave,   // the tick is over (an action was posted, a plan or stage changed, or nothing more to try)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // divu / div as the recompiled code leaves HI and LO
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
                c->lo = dividend < 0 ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                c->hi = uint64_t(int64_t(dividend));
            }
        }

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 the player's match id
        constexpr uint32_t kSubRecord = 0x04;      // u32 pointer to the player's sub-record (u16 +0x30 = motion code)
        constexpr uint32_t kPositionCode = 0x10;   // u8 position code (0x292D80 turns it into a position group)
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kActionClass = 0x16;    // u8 what the player is doing (14 = ...)
        constexpr uint32_t kSpeed = 0x1C;          // s32 his speed
        constexpr uint32_t kBodyHeading = 0x26;    // u16 where the body faces
        constexpr uint32_t kMoveHeading = 0x28;    // u16 the direction he moves in
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kHeldTicks = 0x5C;      // u8 how long the ball has been at his feet
        constexpr uint32_t kButtonsHeld = 0xB0;    // u32 buttons held
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kVelZ = 0xF8;           // float, velocity across the pitch
        constexpr uint32_t kBallProximity = 0x110; // u32 (compared with 25600 = (0.6 m)^2 scale: right on the ball)
        constexpr uint32_t kRunBearing = 0x118;    // u16 the bearing of his own run target
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kTargetDistance2 = 0x124; // u32 its squared distance
        constexpr uint32_t kDistance2ByPlayer = 0x158; // u32[id]: squared distance to player id
        constexpr uint32_t kStage = 0x1E4;         // u32 stage of the plan (0 = just started)
        constexpr uint32_t kStagedButtons = 0x1EC; // u32 buttons staged for the next press
        constexpr uint32_t kStageCountdown = 0x1F0; // u32
        constexpr uint32_t kStageTimer = 0x1F4;    // u32 countdown refilled from a frames-to-ticks table byte

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallOwner = 0x591E4C;        // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kFirstManBySide = 0x591E4F;   // u8 per side (stride 2): the id of the side's first man
        constexpr uint32_t kOwnHalfLimitX = 0x591E88;    // float[side]: the side's reference x (his own half)
        constexpr uint32_t kPlayerRecords = 0x58E5B0;    // + 576 * (id % 23): the match player records
        constexpr uint32_t kTimerShort = 0x5926EC;       // u8 frames-to-ticks entry (48 frames)
        constexpr uint32_t kTimerLong = 0x5926F4;        // u8 frames-to-ticks entry (96 frames)
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot: squad record
        constexpr uint32_t kPhase = 0xCB5382;            // u8 the team's play phase (0..5)
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]: per-side flag
        constexpr uint32_t kSidePlanCode = 0xCB537E;     // u8[side]: the plan the chooser picked (13 = ...)
        constexpr uint32_t kSideSavedHeading = 0xCB5386; // u16[side]: the side's saved carry heading
        constexpr uint32_t kSideUrgentFlag = 0xCB5390;   // u8[side]
        constexpr uint32_t kSideFlag5392 = 0xCB5392;     // u8[side]
        constexpr uint32_t kSideCarryFlag = 0xCB5394;    // u8[side]: cleared at the start of the common step
        constexpr uint32_t kBallFlyingFlag = 0xCB539C;   // u8[side]: a staged press was released for a flying ball
        constexpr uint32_t kGlobalFlag5397 = 0xCB5397;   // u8
        constexpr uint32_t kGlobalFlag5308 = 0xCB5308;   // u8
        constexpr uint32_t kHeadingThreshold = 0xCA9960; // u8[]: thresholds of the list scans
        constexpr uint32_t kStageJumpTable = 0xCA9920;   // u32[12] code addresses of the stages
        constexpr int32_t kBallObjectPtr = -32252;       // gp-relative: pointer to the ball object
        constexpr int32_t kForwardFlagTablePtr = -31080; // gp-relative: pointer to u8[side] "push forward" flags
        // the side's direction lists scanned by 0x952FE0
        constexpr uint32_t kListBreakOutZPosSide0 = 0xCB5423, kListBreakOutZPosSide1 = 0xCB5435;
        constexpr uint32_t kListBreakOutZNegSide0 = 0xCB541A, kListBreakOutZNegSide1 = 0xCB542C;
        constexpr uint32_t kListRunZPos = 0xCB543E, kListRunZNeg = 0xCB5447;

        constexpr uint32_t kNoHeading = 0xFFFF;          // "no heading found"
        // headings (value * 360 / 65536 degrees): thresholds of "the difference is below / up to ..." tests
        constexpr uint32_t kDeg45 = 8192, kDeg67 = 12288, kDeg90 = 16384, kDeg180 = 0x8000;
        constexpr uint32_t kUnder22 = 4096, kUpTo34 = 6145, kUnder45 = 8192, kUpTo45 = 8193, kUnder56 = 10240, kUpTo56 = 10241,
                           kUnder67 = 12288, kUpTo67 = 12289, kUnder79 = 14336, kUnder90 = 16384, kUpTo90 = 16385, kUpTo101 = 18433,
                           kUnder112 = 20480, kUpTo112 = 20481, kUnder135 = 24576, kUnder157 = 28672;
        // speeds (1/256 unit per tick)
        constexpr uint32_t kSlowSpeed = 4096, kFastSpeed = 4097; // 16 units per tick
        // squared distances, (metres * 256)^2
        constexpr uint32_t kDist2m = 0x40000, kDist3m = 0x90000, kDist4m = 0x100000, kDist4_4m = 0x144001, kDist5m = 0x190000,
                           kDist6m = 0x240000, kDist7m = 0x310000, kDist8m = 0x400000, kDist10m = 0x640000, kDist18m = 0x1440000,
                           kDist24m = 0x2400000;
        // positions (floats as the original builds them with lui / ori: value / 256 m); across = along the z axis (the
        // width of the pitch), along = the x axis (its length)
        constexpr uint32_t kFSixteen = 0x41800000;       // 16.0: ticks of look-ahead
        constexpr uint32_t kFAcross9m = 0x45128000;      // 2344 = 9.2 m
        constexpr uint32_t kFAcross13m = 0x45528000;     // 3368 = 13.2 m
        constexpr uint32_t kFAcross16m = 0x45814000;     // 4136 = 16.2 m
        constexpr uint32_t kFAcross16_5m = 0x4583EAAB;   // 4221 = 16.5 m
        constexpr uint32_t kFAcross17m_b = 0x45886400;   // 4364 = 17.0 m
        constexpr uint32_t kFNegAcross17m = 0xC5886400;  // -17.0 m
        constexpr uint32_t kFAcross17m = 0x45894000;     // 4392 = 17.2 m
        constexpr uint32_t kFAcross18m = 0x45914000;     // 4648 = 18.2 m
        constexpr uint32_t kFAcross20m = 0x45A14000;     // 5160 = 20.2 m
        constexpr uint32_t kFAcross28m = 0x45E0C800;     // 7193 = 28.1 m
        constexpr uint32_t kFNegAcross28m = 0xC5E0C800;  // -28.1 m
        constexpr uint32_t kFAlong32m = 0x46006400;      // 8217 = 32.1 m
        constexpr uint32_t kFAlong36m = 0x46106400;      // 9241 = 36.1 m
        constexpr uint32_t kFNegAlong36m = 0xC6106400;   // -36.1 m
        constexpr uint32_t kFAlong41m = 0x46266400;      // 10649 = 41.6 m
        constexpr uint32_t kFAlong42m = 0x46286400;      // 10777 = 42.1 m
        constexpr uint32_t kFAlong44m = 0x46306400;      // 11289 = 44.1 m
        constexpr uint32_t kFAlong46m = 0x463A6400;      // 11929 = 46.6 m
        constexpr uint32_t kFNegAlong46m = 0xC63A6400;   // -46.6 m
        // the stages of the plan (+0x1E4)
        constexpr uint32_t kStageLook = 1;

        struct Plan1Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan1Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s2); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint8_t side() const { return byteOf(kSide); }

            // lbu / lhu / lh / lw of a field of the carrier into a register
            void ldB(int reg, uint32_t off) { r.u64(reg, byteOf(off)); }
            void ldH(int reg, uint32_t off) { r.u64(reg, halfOf(off)); }
            void ldSH(int reg, uint32_t off) { r.s32(reg, uint32_t(int32_t(int16_t(halfOf(off))))); }
            void ldW(int reg, uint32_t off) { r.s32(reg, wordOf(off)); }
            void ldHAt(int reg, uint32_t addr) { r.u64(reg, g.read<uint16_t>(addr)); }
            void ldWAt(int reg, uint32_t addr) { r.s32(reg, g.read<uint32_t>(addr)); }
            // mult: HI / LO of the signed 32 bit product; rd (when not 0) gets the low word
            void multiply(int rd, uint32_t a, uint32_t b)
            {
                const int64_t result = int64_t(int32_t(a)) * int64_t(int32_t(b));
                c->lo = uint64_t(int64_t(int32_t(result)));
                c->hi = uint64_t(int64_t(int32_t(result >> 32)));
                if (rd)
                    r.s32(rd, uint32_t(result));
            }
            // lbu of a global byte
            void gB(int reg, uint32_t addr) { r.u64(reg, g.read<uint8_t>(addr)); }
            void a0p() { r.u64(a0, r(s2)); }

            // mtc1 / mfc1: the raw bits between a GPR and an FPU register
            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }
            uint32_t fromFpu(int n) const
            {
                uint32_t bits;
                std::memcpy(&bits, &c->f[n], sizeof(bits));
                return bits;
            }

            // lwc1 f0, off(s2); abs.s f1, f0; lui/ori v0, bits; mtc1 v0, f0; c.lt.s (or c.le.s) f1, f0: is the player
            // within |value| < limit on that axis? Leaves v0 = the limit's bits, f0 = the limit, f1 = |value|.
            bool absBelow(uint32_t off, uint32_t limitBits, bool orEqual = false, int limitReg = v0)
            {
                c->f[0] = floatOf(off);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(limitReg, limitBits);
                toFpu(0, limitBits);
                return r.compare(orEqual ? FPU_C_OLE_S(c->f[1], c->f[0]) : FPU_C_OLT_S(c->f[1], c->f[0]));
            }

            // lwc1 f1, posZ; mtc1 zero, f0; c.lt.s f1, f0 (or c.le.s): is he on the negative side across the pitch?
            // (v0 = -1 / +1 follows in the code that needs it: acrossSign)
            bool zNegative(bool orEqual = false)
            {
                c->f[1] = floatOf(kPosZ);
                toFpu(0, 0);
                return r.compare(orEqual ? FPU_C_OLE_S(c->f[1], c->f[0]) : FPU_C_OLT_S(c->f[1], c->f[0]));
            }
            // v0 = -1 when he is on the negative side across the pitch, else 1 (lwc1 / mtc1 zero / c.lt.s)
            bool acrossSign()
            {
                const bool negative = zNegative();
                r.s32(v0, negative ? uint32_t(-1) : 1u);
                return negative;
            }

            // The squad record's attribute byte of the carrier: 0x592980 + 26880 * team + 840 * slot + off, built with
            // the original's shifts (a2 = 105 * team, v1 = the team's rows, a1 = the rescale argument, v0 = the
            // attribute byte, a0 = attribute & 0x7F as the delay slot of the 0x288670 call leaves it). recordReg != 0
            // also receives the record's address (where the original adds into it).
            void squadAttribute(uint32_t off, uint32_t scale, int recordReg = 0)
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a2, team * 105);
                r.s32(a0, kSquadTable);
                r.s32(a1, scale);
                r.s32(v1, kSquadTable + team * 26880);
                r.s32(v0, slot * 840);
                const uint32_t record = kSquadTable + team * 26880 + slot * 840;
                if (recordReg)
                    r.s32(recordReg, record);
                r.u64(v0, g.read<uint8_t>(record + off));
                r.u64(a0, r(v0) & 0x7F);
            }

            // The slot of a player id in the record table: id 255 has no fixed record (slot 1), else id % 23 (the
            // division leaves HI / LO). tmp = the register the original compares with (255, then 23).
            void slotOfId(int idReg, int tmp, int slotReg)
            {
                r.s32(tmp, 255);
                if (r(idReg) == r(tmp))
                    r.s32(slotReg, 1);
                else
                {
                    r.s32(tmp, 23);
                    divide(c, int32_t(r.u32(idReg)), 23);
                    r.u64(slotReg, c->hi);
                }
            }

            // -------------------------------------------------------------------------------------------------
            // The tick, steps 1 to 6 (0x94CD98 ..): see the header. The frame is already written.
            Flow run()
            {
                r.u64(s2, r(a0));
                ldB(a0, kPositionCode);
                r.u64(s0, 1); // s0 = "may act on a staged button"
                PES6_CALL(0x292D80, 0x94CD98); // Pes6Player_GetPositionGroup
                ldSH(a0, kGoalDirection);
                r.u64(s4, r(v0) & 0xFF);       // s4 = his position group
                ldW(v1, kSubRecord);
                r.s32(v0, 50);
                toFpu(0, r.u32(a0));
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + 0x30)); // the motion code of the sub-record
                c->f[20] = FPU_CVT_S_W(int32_t(fromFpu(0)));   // f20 = +1.0 / -1.0: the way he attacks along x
                if (r(v1) == r(v0))
                    r.u64(s0, 0); // motion 50: no staged press now
                ldW(v0, kBallProximity);
                r.u64(at, r(v0) < 25600);
                if (r(at))
                    r.u64(s0, 0); // right on the ball
                // a fast ball (speed above 16 units per tick) with a staged press: 0x9630D0 decides, the press is
                // released (0x965E50) and the side's flag cell 0xCB539C is set
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)));
                r.s32(v0, g.read<uint32_t>(r.u32(v0) + 0x50));
                r.u64(at, r.s(v0) < kFastSpeed);
                if (!r(at))
                {
                    ldW(v0, kStagedButtons);
                    if (r(v0) != 0 && r(s0) != 0)
                    {
                        a0p();
                        PES6_CALL(0x9630D0, 0x94CE08); // Pes6Ai_StagedPressDecision
                        r.u64(at, 0 < r.s(v0));
                        if (r(at))
                        {
                            a0p();
                            PES6_CALL(0x965E50, 0x94CE1C); // Pes6Player_CopyRecordWordTo0B0
                            ldB(a0, kSide);
                            r.s32(v1, kBallFlyingFlag + r.u32(a0));
                            r.s32(a1, 1);
                            g.write<uint8_t>(r.u32(v1), 1);
                            return Flow::Leave;
                        }
                    }
                }
                // the aim snapped to a free 45 degree sector
                a0p();
                PES6_CALL(0x967760, 0x94CE40); // Pes6Ai_BestSectorHeading
                r.u64(s1, r(v0) & 0xFFFF);
                ldW(v0, kStage);
                if (r(v0) == 0)
                {
                    const Flow f = freshPlan();
                    if (f != Flow::Next)
                        return f;
                }
                return afterFresh();
            }

            // A plan that has just started (stage 0, 0x94CE58): the run chance 0x950560(p, 0) decides. With it he starts
            // the carry at stage 3 with a 64-frame timer, and when he is wide and the way ahead is free a request kind 2
            // goes out and the action chooser may play; without it he settles into stage 1 with the short timer.
            Flow freshPlan()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x950560, 0x94CE5C); // Pes6Ai_CarrierRunChance(p, 0)
                if (!r(v0))
                {
                    a0p();
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x94CF48); // Pes6Player_BindSlotIndex(p, 1)
                    gB(v0, kTimerShort);
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Next;
                }
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x960F50, 0x94CE70); // stage 3: the kick-along-the-aim stage
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x94CE78); // frames to ticks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                a0p();
                PES6_CALL(0x98F4A0, 0x94CE84); // Pes6Player_TestPitchZoneA
                if (!r(v0))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x94E960, 0x94CF10);
                    return wideAndFree(r(v0));
                }
                // wide of the centre line (|z| <= 20.2 m), the side's push flag clear, the global flag clear and the
                // 45 degree cone along the target bearing free: v0 = 1
                if (!absBelow(kPosZ, kFAcross20m, true))
                {
                    r.u64(v0, 0);
                    return wideAndFree(r(v0));
                }
                ldB(v1, kSide);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                {
                    r.u64(v0, 0);
                    return wideAndFree(r(v0));
                }
                gB(v0, kGlobalFlag5397);
                if (r(v0))
                {
                    r.u64(v0, 0);
                    return wideAndFree(r(v0));
                }
                ldH(a1, kTargetBearing);
                a0p();
                r.s32(a2, kDeg45);
                r.s32(a3, kDist6m);
                PES6_CALL(0x952420, 0x94CEF4); // Pes6Ai_IsConeClear(p, target bearing, 45 deg, 6 m)
                if (r(v0))
                    r.u64(v0, 0);
                else
                    r.u64(v0, 1);
                return wideAndFree(r(v0));
            }

            // 0x94CF10, v0 = "wide of the centre, free ahead": then a request kind 2 (kick to the target bearing) goes
            // out; and from phase 4 on (all-out attack) the action chooser may play at once.
            Flow wideAndFree(uint64_t flag)
            {
                if (flag)
                {
                    ldH(a2, kTargetBearing);
                    a0p();
                    r.s32(a1, 2);
                    PES6_CALL(0xC04F80, 0x94E970); // Pes6Ai_PostKickRequest(p, 2, target bearing)
                    PES6_BACK(0x94E978, 0x94CF18);
                }
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 4);
                if (!r(v0))
                {
                    a0p();
                    PES6_CALL(0x95BCD0, 0x94CF2C); // Pes6Ai_CarrierChooseAction
                    if (r(v0))
                        return Flow::Leave;
                }
                return Flow::Next;
            }

            // 0x94CF5C: the per-tick pass dice 0x963340 (a chance in percent) against random(100): when it hits and
            // neither the side's push flag nor the global flag stops it, the event record 8 (find-or-add) is posted.
            // Then the stage table.
            Flow afterFresh()
            {
                a0p();
                PES6_CALL(0x963340, 0x94CF5C); // Pes6Ai_CarrierPassChance
                r.u64(s0, r(v0));
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x94CF68); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at))
                {
                    ldB(v1, kSide);
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0))
                    {
                        gB(v0, kGlobalFlag5397);
                        if (!r(v0))
                        {
                            a0p();
                            r.s32(a1, 8);
                            r.s32(a2, 255);
                            PES6_CALL(0xC04830, 0x94CFAC); // Pes6Match_FindOrAddEventRecord(p, 8, 255)
                        }
                    }
                }
                // the stage table
                ldW(v0, kStage);
                r.u64(at, r(v0) < 12);
                if (!r(at))
                    return commonStep();
                r.s32(v1, kStageJumpTable);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                switch (r.u32(v0))
                {
                case 0x94CFE0: return stageOne();
                case 0x94CFFC: return stageTwo();
                case 0x94D0BC: return stageEight();
                case 0x94D288: return stageThree();
                case 0x94D530: return stageFour();
                case 0x94D574: return stageSix();
                case 0x94D640: return stageSeven();
                case 0x94D6B0: return stageTen();
                case 0x94D6F8: return stageEleven();
                case 0x94D724: return commonStep();
                default: return Flow::Leave; // unreachable: the table was checked at entry
                }
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 1, the look-around (0x94CFE0): a safe pass option 0x95B000(p, 0) ends the tick; otherwise the
            // ladder of 0x94E980.
            Flow stageOne()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x95B000, 0x94CFE4); // Pes6Ai_TryPassOption(p, 0)
                if (!r(v0))
                    return stageOneLadder();
                return Flow::Leave;
            }

            // Stage 2 (0x94CFFC): while his timer runs the common step is all there is. With the timer out it is
            // reloaded and he looks for the aimed kick toward the side's saved heading.
            Flow stageTwo()
            {
                ldW(v0, kStageTimer);
                if (r(v0))
                    return commonStep();
                gB(v0, kTimerShort);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94D014); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    // all-out attack: the saved heading must be free (cone 67.5 degrees, 6 m), then he may run on
                    ldB(v1, kSide);
                    r.s32(v0, kSideSavedHeading);
                    a0p();
                    r.s32(a2, kDeg67);
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    ldHAt(a1, r.u32(v0));
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x94EF84); // Pes6Ai_IsConeClear(p, saved heading, 67.5 deg, 6 m)
                    if (!r(v0))
                    {
                        a0p();
                        r.s32(a1, 3);
                        PES6_CALL(0x961710, 0x94EFD0); // plan 3
                        return Flow::Leave;
                    }
                    if (!absBelow(kPosX, kFAlong44m, true))
                    {
                        a0p();
                        r.s32(a1, 3);
                        PES6_CALL(0x961710, 0x94EFBC); // plan 3
                        return Flow::Leave;
                    }
                    PES6_BACK(0x94EFB0, 0x94D02C);
                }
                return stageTwoAim();
            }

            // 0x94D02C: the aimed kick helper 0x949020(p, heading, power, 45 deg): the power is 80 for a carrier in his
            // own half (x times the way he attacks not beyond the side's reference x), else 50; the heading is
            // 0x8000 -+ 90 degrees, i.e. straight across the pitch toward the centre line.
            Flow stageTwoAim()
            {
                ldB(v1, kSide);
                c->f[0] = floatOf(kPosX);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, kOwnHalfLimitX + r.u32(v1));
                c->f[1] = g.read<float>(r.u32(v0));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[20]);
                c->f[1] = FPU_MUL_S(c->f[1], c->f[20]);
                r.s32(s0, r.compare(FPU_C_OLE_S(c->f[0], c->f[1])) ? 80u : 50u);
                acrossSign();
                r.s32(v1, r.u32(v0) << 14);
                a0p();
                r.s32(v0, kDeg180);
                r.u64(a2, r(s0));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(a3, kDeg45);
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(0x949020, 0x94D0A4); // Pes6Ai_CarrierAimedKickHelper
                if (!r(v0))
                    return stageTwoKick();
                return Flow::Leave;
            }

            // 0x94EFE0: when the aimed kick was not played: the flank test 0x94C210(p, 1); without it a carrier near
            // the centre line, or with the global flag 0xCB5308 set, goes back to stage 1 (timer 48 frames); so does
            // a wide carrier whose side flag is set and who has a mate near (0x9909D0); then the kick at the run
            // bearing when the power was 80, else the common step.
            Flow stageTwoKick()
            {
                a0p();
                r.s32(a1, 1);
                PES6_CALL(0x94C210, 0x94EFE4); // Pes6Ai_CarrierKeepRunningOnFlank(p, 1)
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                {
                    bool backToLook = absBelow(kPosZ, kFAcross16m);
                    if (!backToLook)
                    {
                        gB(v0, kGlobalFlag5308);
                        backToLook = r(v0) != 0;
                    }
                    if (backToLook)
                    {
                        a0p();
                        r.s32(a1, kStageLook);
                        PES6_CALL(0x960F50, 0x94F07C); // game
                        r.s32(a0, 48);
                        PES6_CALL(0x2AE670, 0x94F084); // Pes6Time_FramesToTicks
                        g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                        return Flow::Leave;
                    }
                    ldB(v1, kSide);
                    r.s32(v0, kSideBlockFlag + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        a0p();
                        r.s32(a1, kDist4m);
                        PES6_CALL(0x9909D0, 0x94F04C); // Pes6Ai_MinIndexedWordBelow(p, 4 m)
                        if (r(v0))
                        {
                            a0p();
                            r.s32(a1, kStageLook);
                            PES6_CALL(0x960F50, 0x94F060); // game
                            r.s32(a0, 48);
                            PES6_CALL(0x2AE670, 0x94F068); // Pes6Time_FramesToTicks
                            g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                            return Flow::Leave;
                        }
                    }
                }
                r.s32(v0, 80);
                if (r(s0) != r(v0))
                {
                    PES6_BACK(0x94F098, 0x94D724);
                    return commonStep();
                }
                ldH(a1, kRunBearing);
                r.u64(a2, r(s0));
                a0p();
                r.s32(a3, kDeg45);
                PES6_CALL(0x949020, 0x94F0AC); // Pes6Ai_CarrierAimedKickHelper
                if (!r(v0))
                {
                    PES6_BACK(0x94F0B4, 0x94D724);
                    return commonStep();
                }
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 8 (0x94D0BC): a push-on test. In phase 4 (all-out attack), or phase 5 with the side flag set, a
            // carrier far from the pitch centre (|z| >= 9.2 m, |x| >= 41.6 m) asks 0x963CF0(p, 0) whether to push on:
            // then plan 3. Otherwise a mate is looked for (0x948F20 twice, in a cone of 112 degrees).
            Flow stageEight()
            {
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94D0BC); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                    return stageEightPush();
                r.s32(v0, 5);
                if (r(v1) != r(v0))
                {
                    ldB(v1, kSide);
                    return stageEightPick();
                }
                ldB(v1, kSide);
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                    return stageEightPickReload();
                if (absBelow(kPosZ, kFAcross9m))
                    return stageEightPickReload();
                if (absBelow(kPosX, kFAlong41m))
                    return stageEightPickReload();
                return stageEightPush();
            }

            // 0x94D174: reload the side and take the pick of 0x94D178
            Flow stageEightPickReload()
            {
                ldB(v1, kSide);
                return stageEightPick();
            }

            // 0x94D14C: the push-on test: yes -> plan 3, no -> the pick of 0x94D178
            Flow stageEightPush()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x963CF0, 0x94D150); // Pes6Ai_CarrierDriveForwardTest(p, 0)
                if (!r(v0))
                    return stageEightPickReload();
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x961710, 0x94D164); // plan 3
                return Flow::Leave;
            }

            // 0x94D178 (v1 = side): with the side's push flag or without its block flag the kick stage takes over; else
            // a mate in a 112 degree cone (0x948F20, minimum score 50, then 20) gets an event record 10, and when
            // his target distance is under 24 m a request kind 0 (0xC04E00) goes out as well.
            Flow stageEightPick()
            {
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return stageThree();
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                    return stageThree();
                ldH(a1, kTargetBearing);
                r.s32(t0, 1);
                a0p();
                r.s32(a2, 50);
                r.s32(a3, 20480);
                r.u64(t1, r(t0));
                PES6_CALL(0x948F20, 0x94D1B8); // Pes6Ai_CarrierFindPassMate
                r.u64(a2, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(a2) == r(v0))
                {
                    ldH(a1, kTargetBearing);
                    r.s32(t0, 1);
                    a0p();
                    r.s32(a2, 20);
                    r.s32(a3, 20480);
                    r.u64(t1, r(t0));
                    PES6_CALL(0x948F20, 0x94F0D8); // Pes6Ai_CarrierFindPassMate
                    r.u64(a2, r(v0) & 0xFF);
                    PES6_BACK(0x94F0E0, 0x94D1D0);
                }
                r.u64(s0, r(a2) & 0xFF); // s0 = the mate's id (255 = none)
                r.s32(v0, 255);
                if (r(s0) == r(v0))
                    return stageThree();
                a0p();
                r.s32(a1, 10);
                PES6_CALL(0xC04830, 0x94D1E4); // Pes6Match_FindOrAddEventRecord(p, 10, mate)
                slotOfId(s0, v1, a1);
                r.s32(a0, ((r.u32(a1) << 3) + r.u32(a1)) << 6);
                r.s32(v1, kPlayerRecords + r.u32(a0));
                r.s32(at, kDist24m);
                r.s32(v1, g.read<uint32_t>(r.u32(v1) + 292)); // the mate's record +0x124 (his target distance)
                r.u64(at, r(v1) < r(at));
                if (!r(at))
                    return Flow::Leave;
                slotOfId(s0, v0, a0);
                r.s32(v1, ((r.u32(a0) << 3) + r.u32(a0)) << 6);
                r.s32(v0, kPlayerRecords);
                r.u64(a1, 0);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xC04E00, 0x94D278); // Pes6Ai_PostCarrierRequestKind3
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 3, "kick along the aim" (0x94D288): the aimed-kick gate 0x950050 posts a request kind 4 along
            // the aim; with the phase at 5 the action chooser may play first, then the pass dice, the run chance,
            // the forward gate and the ladder that follows.
            Flow stageThree()
            {
                a0p();
                PES6_CALL(0x950050, 0x94D288); // Pes6Ai_CanPlayAimedKick
                if (r(v0))
                {
                    ldH(a2, kAimHeading);
                    a0p();
                    r.s32(a1, 4);
                    PES6_CALL(0xC04F80, 0x94D2A0); // Pes6Ai_PostKickRequest(p, 4, aim)
                }
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94F0EC); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) != r(v0))
                {
                    PES6_BACK(0x94F0FC, 0x94D2C0);
                    return stageThreePass();
                }
                PES6_BACK(0x94F104, 0x94D2B0);
                a0p();
                PES6_CALL(0x95BCD0, 0x94D2B0); // Pes6Ai_CarrierChooseAction
                if (r(v0))
                    return Flow::Leave;
                return stageThreePass();
            }

            // 0x94D2C0: the pass dice; with his timer out the run chance 0x950560(p, 1): none -> stage 1; a run toward
            // the target bearing wider than 67.5 degrees off the aim and wide of the centre line goes to stage 6.
            Flow stageThreePass()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x95C5E0, 0x94D2C4); // Pes6Ai_CarrierTryPassToMate(p, 0)
                if (r(v0))
                    return Flow::Leave;
                ldW(v0, kStageTimer);
                if (!r(v0))
                {
                    a0p();
                    r.s32(a1, 1);
                    PES6_CALL(0x950560, 0x94D2E4); // Pes6Ai_CarrierRunChance(p, 1)
                    r.u64(v0, r(v0) & 0xFF);
                    if (!r(v0))
                    {
                        a0p();
                        r.s32(a1, 1);
                        PES6_CALL(0x960F50, 0x94F110); // game
                        return Flow::Leave;
                    }
                    ldH(a1, kTargetBearing);
                    ldH(a0, kAimHeading);
                    PES6_CALL(0x9B3070, 0x94D2FC); // Pes6Heading_Distance(aim, target bearing)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUpTo67);
                    if (!r(at) && !absBelow(kPosZ, kFAcross20m, true))
                    {
                        a0p();
                        r.s32(a1, 6);
                        PES6_CALL(0x960F50, 0x94D33C); // game
                        r.s32(a0, 48);
                        PES6_CALL(0x2AE670, 0x94D344); // Pes6Time_FramesToTicks
                        g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                        return Flow::Leave;
                    }
                }
                a0p();
                PES6_CALL(0x968750, 0x94D354); // Pes6Ai_CarrierPostMoveRequest
                if (r(v0))
                    return Flow::Leave;
                ldW(v1, kStage);
                r.s32(v0, 8);
                if (r(v1) != r(v0))
                {
                    // not stage 8: the keeper duel; a duel sends him to stage 7
                    a0p();
                    PES6_CALL(0x966280, 0x94F120); // Pes6Ai_KeeperDuelEvent
                    if (!r(v0))
                        PES6_BACK(0x94F128, 0x94D374);
                    else
                    {
                        a0p();
                        r.s32(a1, 7);
                        PES6_CALL(0x960F50, 0x94F134); // game
                        gB(v1, kTimerShort);
                        g.write<uint32_t>(carrier() + kStageTimer, r.u32(v1));
                        return Flow::Leave;
                    }
                }
                return stageThreeAfterDuel();
            }

            // 0x94D374: with the target within 18 m, or the team-mate slot he looks at within 8 m, the action chooser
            // plays; then the turn-back test.
            Flow stageThreeAfterDuel()
            {
                ldW(v1, kTargetDistance2);
                r.s32(v0, kDist18m);
                r.u64(v0, r(v1) < r(v0));
                if (!r(v0))
                {
                    ldB(a0, kId);
                    PES6_CALL(0xAFBA70, 0x94D388); // Pes6Util_ByteBelowTwelveGivesTwelve
                    r.u64(v0, r(v0) & 0xFF);
                    r.s32(at, kDist8m);
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(s2));
                    ldWAt(v0, r.u32(v0) + kDistance2ByPlayer);
                    r.u64(at, r(v0) < r(at));
                    if (!r(at))
                        return stageThreeTurnBack();
                }
                a0p();
                PES6_CALL(0x95BCD0, 0x94D3B0); // Pes6Ai_CarrierChooseAction
                if (r(v0))
                    return Flow::Leave;
                return stageThreeTurnBack();
            }

            // 0x94D3C0: a carrier in the middle across the pitch (|z| < 17.2 m) who is not yet 32 m from the goal line
            // along x, with his body (>= 67.5 degrees) turned away from the target and clear cones behind and aside,
            // turns back: stage 8 with a 96-frame timer. Anything else is the common step.
            Flow stageThreeTurnBack()
            {
                ldB(v1, kSide);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return commonStep();
                gB(v0, kGlobalFlag5397);
                if (r(v0))
                    return commonStep();
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return commonStep();
                if (!absBelow(kPosZ, kFAcross17m))
                    return commonStep();
                ldSH(v1, kGoalDirection);
                r.s32(v0, kFAlong32m);
                c->f[1] = floatOf(kPosX);
                toFpu(0, r.u32(v0));
                toFpu(2, r.u32(v1));
                c->f[2] = FPU_CVT_S_W(int32_t(fromFpu(2)));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return commonStep();
                ldH(a1, kTargetBearing);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94D458); // Pes6Heading_Distance(body, target bearing)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo67);
                if (r(at))
                    return commonStep();
                ldH(v0, kAimHeading);
                a0p();
                r.s32(a2, kDeg67);
                r.s32(a3, kDist6m);
                r.s32(v0, r.u32(v0) + 0x8000);
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x94D488); // Pes6Ai_IsConeClear(p, behind the aim, 67.5 deg, 6 m)
                if (!r(v0))
                    return commonStep();
                ldH(v0, kAimHeading);
                r.s32(a2, kDeg67);
                ldH(a1, kTargetBearing);
                r.s32(v0, r.u32(v0) + 0x8000);
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_CALL(0x9B32D0, 0x94D4AC); // Pes6Heading_TurnToward(behind the aim, target, 67.5 deg)
                a0p();
                r.u64(a1, r(v0));
                r.s32(a2, kDeg45);
                r.s32(a3, kDist7m);
                PES6_CALL(0x952420, 0x94D4C0); // Pes6Ai_IsConeClear
                if (!r(v0))
                    return commonStep();
                c->f[1] = floatOf(kPosZ);
                c->f[2] = FPU_ABS_S(c->f[1]);
                r.s32(v0, kFAcross9m);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[2], c->f[0])))
                    return commonStep();
                c->f[1] = FPU_ABS_S(c->f[1]);
                r.s32(v0, kFAcross13m);
                toFpu(0, r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return commonStep();
                a0p();
                r.s32(a1, 8);
                PES6_CALL(0x960F50, 0x94D518); // game
                r.s32(a0, 96);
                PES6_CALL(0x2AE670, 0x94D520); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 4 (0x94D530): hold or sprint burst 0x967AC0; when it did not act, a moving carrier with the ball
            // owner set posts a request of kind 5.
            Flow stageFour()
            {
                a0p();
                PES6_CALL(0x967AC0, 0x94D530); // Pes6Ai_CarrierHoldOrSprintBurst
                r.u64(v1, r(v0) & 0xFF);
                if (!r(v1))
                {
                    a0p();
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x94F150); // game
                    r.s32(a0, 48);
                    PES6_CALL(0x2AE670, 0x94F158); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                ldW(v1, kSpeed);
                if (!r(v1))
                    return Flow::Leave;
                gB(v1, kBallOwner);
                if (!r(v1))
                    return Flow::Leave;
                a0p();
                r.s32(a1, 5);
                PES6_CALL(0xC04AD0, 0x94D564); // Pes6Ai_QueueCarrierRequest(p, 5)
                return Flow::Leave;
            }

            // Stage 6 (0x94D574): the action chooser while a mate slot is near; the push-on test; a near-the-line
            // carrier goes back to stage 1 (48 frames); a carrier of phase 4 or less sets stage 1 as well.
            Flow stageSix()
            {
                ldB(a0, kId);
                PES6_CALL(0xAFBA70, 0x94D574); // Pes6Util_ByteBelowTwelveGivesTwelve
                r.u64(v0, r(v0) & 0xFF);
                r.s32(at, kDist8m);
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(s2));
                ldWAt(v0, r.u32(v0) + kDistance2ByPlayer);
                r.u64(at, r(v0) < r(at));
                if (r(at))
                {
                    a0p();
                    PES6_CALL(0x95BCD0, 0x94D59C); // game
                    if (r(v0))
                        return Flow::Leave;
                }
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x963CF0, 0x94D5B0); // Pes6Ai_CarrierDriveForwardTest(p, 0)
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 3);
                    PES6_CALL(0x961710, 0x94F16C); // Pes6Ai_SetCarrierPlan
                    return Flow::Leave;
                }
                if (absBelow(kPosZ, kFAcross9m))
                    return backToLookStage();
                ldB(a0, kId);
                PES6_CALL(0xAFBA70, 0x94D5E4); // game
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, kDist7m);
                r.s32(v1, r.u32(v1) + r.u32(s2));
                ldWAt(v1, r.u32(v1) + kDistance2ByPlayer);
                r.u64(v0, r(v1) < r(v0));
                if (r(v0))
                    return backToLookStage();
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94D60C); // Pes6Match_GetTeamPhase
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 4);
                if (!r(at))
                    return commonStep();
                a0p();
                r.s32(a1, kStageLook);
                PES6_CALL(0x960F50, 0x94D628); // game
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0x94D630); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return Flow::Leave;
            }

            // 0x94F17C: back to stage 1 with a 48-frame timer, the end of several stage 6 paths
            Flow backToLookStage()
            {
                a0p();
                r.s32(a1, kStageLook);
                PES6_CALL(0x960F50, 0x94F180); // game
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0x94F188); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 7 (0x94D640): the forward-request test 0x9682D0 posts a request kind 7; the keeper duel decides
            // the stage-7 ladder; otherwise (phase 5: the action chooser) the pass dice, then the tail.
            Flow stageSeven()
            {
                a0p();
                PES6_CALL(0x9682D0, 0x94D640); // Pes6Ai_CarrierForwardRequestTest
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x94D654); // Pes6Ai_QueueCarrierRequest(p, 7)
                }
                a0p();
                PES6_CALL(0x966280, 0x94D65C); // Pes6Ai_KeeperDuelEvent
                if (r(v0))
                    return stageSevenDuel();
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94D66C); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                {
                    a0p();
                    PES6_CALL(0x95BCD0, 0x94D684); // game
                    if (r(v0))
                        return Flow::Leave;
                }
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x95C5E0, 0x94D698); // game
                if (!r(v0))
                    return stageSevenTail();
                return Flow::Leave;
            }

            // 0x94F198: a keeper duel is on: the timer is reloaded and the action chooser plays; in phase 4 a carrier
            // beyond 36.1 m with a clear 45 degree cone rolls a die on his squad attribute (+0x76 rescaled and divided
            // by 5, plus 20 or 50 from the tactic rows 0x962900(p, 1) / (p, 13)) for the shoot-through check.
            Flow stageSevenDuel()
            {
                gB(v0, kTimerShort);
                a0p();
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                PES6_CALL(0x95BCD0, 0x94F1A4); // game
                if (r(v0))
                    return Flow::Leave;
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94F1B4); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0) && !absBelow(kPosX, kFAlong36m, true))
                {
                    ldH(a1, kTargetBearing);
                    a0p();
                    r.s32(a2, kDeg45);
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x94F1FC); // Pes6Ai_IsConeClear
                    if (r(v0))
                        return stageSevenDice();
                }
                return stageSevenPass();
            }

            // 0x94F20C: the dice of the keeper-duel ladder (see above)
            Flow stageSevenDice()
            {
                squadAttribute(118, 40);
                PES6_CALL(0x288670, 0x94F254); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                // s1 = the rescaled attribute divided by 5 (signed multiply by 0x66666667)
                r.s32(v1, 0x66666667);
                multiply(0, r.u32(v1), r.u32(v0));
                r.s32(v1, r.u32(v0) >> 31);
                r.u64(v0, c->hi);
                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 2));
                r.s32(a0, 100);
                r.s32(s1, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xBBB8C0, 0x94F27C); // Pes6Random_Below(100)
                r.u64(s0, r(v0));
                a0p();
                r.s32(a1, 1);
                PES6_CALL(0x962900, 0x94F28C); // Pes6Tactic_RowSlotLookup(p, 1)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s0) < r.s(v0));
                if (r(at))
                    r.s32(s1, r.u32(s1) + 20);
                else
                {
                    r.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0x94F2E4); // game
                    r.u64(s0, r(v0));
                    a0p();
                    r.s32(a1, 13);
                    PES6_CALL(0x962900, 0x94F2F4); // game
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(s0) < r.s(v0));
                    if (!r(at))
                        PES6_BACK(0x94F304, 0x94F2A8);
                    else
                    {
                        r.s32(s1, r.u32(s1) + 50);
                        PES6_BACK(0x94F30C, 0x94F2A8);
                    }
                }
                // 0x94F2A8: a roll of (s1 as a signed 16 bit percentage)
                r.u64(a0, uint64_t(int64_t(r(s1) << 48) >> 48));
                PES6_CALL(0xBBB780, 0x94F2AC); // Pes6Random_RollPercentBelow
                if (r(v0))
                {
                    a0p();
                    r.u64(a1, 0);
                    PES6_CALL(0x906200, 0x94F2C0); // open-lane test
                    if (r(v0))
                    {
                        a0p();
                        r.s32(a1, 6);
                        PES6_CALL(0x960F50, 0x94F2D4); // stage 6
                        return Flow::Leave;
                    }
                }
                return stageSevenPass();
            }

            // 0x94F314: the pass dice once more, then the tick is over
            Flow stageSevenPass()
            {
                a0p();
                r.s32(a1, 1);
                PES6_CALL(0x95C5E0, 0x94F318); // game
                return Flow::Leave;
            }

            // 0x94F330: stage 7 without a duel (the pass dice found nothing): in phase 4 and up, not pushing forward,
            // wide of the centre line (|z| > 9.2 m) and with clear cones the carrier turns back (stage 8, 96 frames);
            // else the timer is set to 48 frames and the run chance decides what comes next.
            Flow stageSevenTail()
            {
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94F330); // Pes6Match_GetTeamPhase
                r.u64(v0, r(v0) & 0xFF);
                r.u64(v0, r.s(v0) < 4);
                bool turnBack = !r(v0);
                if (turnBack)
                {
                    ldB(v1, kSide);
                    r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    turnBack = !r(v0);
                }
                if (turnBack)
                {
                    gB(v0, kGlobalFlag5397);
                    turnBack = !r(v0);
                }
                if (turnBack)
                    turnBack = !absBelow(kPosZ, kFAcross9m, true);
                if (turnBack)
                {
                    ldH(a1, kTargetBearing);
                    a0p();
                    r.s32(a2, kDeg67);
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x94F3A0); // Pes6Ai_IsConeClear
                    turnBack = !r(v0);
                }
                if (turnBack)
                {
                    ldH(v0, kAimHeading);
                    a0p();
                    r.s32(a2, kDeg67);
                    r.s32(a3, kDist6m);
                    r.s32(v0, r.u32(v0) + 0x8000);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x952420, 0x94F3C8); // Pes6Ai_IsConeClear
                    turnBack = r(v0) != 0;
                }
                if (turnBack)
                {
                    ldH(v0, kAimHeading);
                    r.s32(a2, kDeg90);
                    ldH(a1, kTargetBearing);
                    r.s32(v0, r.u32(v0) + 0x8000);
                    r.u64(a0, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B32D0, 0x94F3EC); // Pes6Heading_TurnToward
                    a0p();
                    r.u64(a1, r(v0));
                    r.s32(a2, kDeg45);
                    r.s32(a3, kDist7m);
                    PES6_CALL(0x952420, 0x94F400); // Pes6Ai_IsConeClear
                    turnBack = r(v0) != 0;
                }
                if (turnBack)
                {
                    a0p();
                    r.s32(a1, 8);
                    PES6_CALL(0x960F50, 0x94F414); // game
                    r.s32(a0, 96);
                    PES6_CALL(0x2AE670, 0x94F41C); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                return stageSevenWait();
            }

            // 0x94F42C: the timer is set to 48 frames. In phase 4 a target outside the 90 degree / 4 m or 112 degree /
            // 5 m cones sends him to stage 6; else the run chance: with it stage 3 (64 frames), without it stage 1.
            Flow stageSevenWait()
            {
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0x94F42C); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94F438); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    ldH(a1, kTargetBearing);
                    a0p();
                    r.s32(a2, kDeg90);
                    r.s32(a3, kDist7m);
                    PES6_CALL(0x952420, 0x94F45C); // Pes6Ai_IsConeClear
                    bool toSix = !r(v0);
                    if (!toSix)
                    {
                        ldH(a1, kTargetBearing);
                        a0p();
                        r.s32(a2, 20480);
                        r.s32(a3, kDist5m);
                        PES6_CALL(0x952420, 0x94F478); // Pes6Ai_IsConeClear
                        toSix = !r(v0);
                    }
                    if (toSix)
                    {
                        a0p();
                        r.s32(a1, 6);
                        PES6_CALL(0x960F50, 0x94F4DC); // game
                        PES6_BACK(0x94F4E4, 0x94F328);
                        return Flow::Leave;
                    }
                }
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x950560, 0x94F48C); // Pes6Ai_CarrierRunChance(p, 0)
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 3);
                    PES6_CALL(0x960F50, 0x94F4F0); // game
                    r.s32(a0, 64);
                    PES6_CALL(0x2AE670, 0x94F4F8); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    PES6_BACK(0x94F500, 0x94F4A8);
                }
                else
                {
                    a0p();
                    r.s32(a1, kStageLook);
                    PES6_CALL(0x960F50, 0x94F4A0); // game
                }
                // 0x94F4A8: in phase 5 the action chooser may still play; either way the tick is over
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94F4A8); // Pes6Match_GetTeamPhase
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 5);
                if (r(a0) != r(v1))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95BCD0, 0x94F4C0); // game
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 10 (0x94D6B0): back to stage 0 for a special-action carrier who is slow (speed < 4096) with a mate
            // near (0x9909D0); else the fallback of 0x94F508.
            Flow stageTen()
            {
                a0p();
                PES6_CALL(0x9F4F00, 0x94D6B0); // Pes6Player_IsSpecialActionCode
                if (!r(v0))
                    return stageTenFallback();
                ldW(v0, kSpeed);
                r.u64(at, r.s(v0) < kSlowSpeed);
                if (!r(at))
                    return stageTenFallback();
                a0p();
                r.s32(a1, kDist6m);
                PES6_CALL(0x9909D0, 0x94D6D4); // Pes6Ai_MinIndexedWordBelow(p, 6 m)
                if (!r(v0))
                    return stageTenFallback();
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x960F50, 0x94D6E8); // game
                return Flow::Leave;
            }

            // 0x94F508: a mate within 2 m (0x9909D0) with the pass dice; then a pressure test with the phase-scaled distance
            // (256 * phase + 1024)^2: pressed -> stage 0; else the heading toward the touchlines decides whether the
            // run goes on or the carrier is steered to the pitch edge.
            Flow stageTenFallback()
            {
                a0p();
                r.s32(a1, kDist2m);
                PES6_CALL(0x9909D0, 0x94F50C); // game
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 1);
                    PES6_CALL(0x95C5E0, 0x94F520); // game
                    if (r(v0))
                        return Flow::Leave;
                }
                gB(v0, kPhase);
                r.s32(v0, r.u32(v0) << 8);
                r.s32(v0, r.u32(v0) + 1024);
                multiply(a1, r.u32(v0), r.u32(v0));
                a0p();
                PES6_CALL(0x9909D0, 0x94F544); // game
                if (r(v0))
                {
                    a0p();
                    r.u64(a1, 0);
                    PES6_CALL(0x960F50, 0x94F5F4); // game
                    return Flow::Leave;
                }
                c->f[1] = floatOf(kPosX);
                r.s32(v0, kFAlong46m);
                toFpu(0, r.u32(v0));
                r.u64(s0, 1);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    ldH(a0, kBodyHeading);
                    r.u64(a1, 0);
                    PES6_CALL(0x9B3070, 0x94F608); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder67);
                    if (!r(at))
                        PES6_BACK(0x94F618, 0x94F574);
                    else
                    {
                        r.u64(s0, 0);
                        PES6_BACK(0x94F620, 0x94F574);
                    }
                }
                // 0x94F574
                c->f[1] = floatOf(kPosX);
                r.s32(v0, kFNegAlong46m);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    ldH(a0, kBodyHeading);
                    r.s32(a1, 0x8000);
                    PES6_CALL(0x9B3070, 0x94F62C); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder67);
                    if (!r(at))
                        PES6_BACK(0x94F63C, 0x94F594);
                    else
                    {
                        r.u64(s0, 0);
                        PES6_BACK(0x94F644, 0x94F594);
                    }
                }
                // 0x94F594
                c->f[1] = floatOf(kPosZ);
                r.s32(v0, kFAcross28m);
                toFpu(0, r.u32(v0));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    ldH(a0, kBodyHeading);
                    r.s32(a1, 0xC000);
                    PES6_CALL(0x9B3070, 0x94F650); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder67);
                    if (!r(at))
                        PES6_BACK(0x94F660, 0x94F5B4);
                    else
                    {
                        r.u64(s0, 0);
                        PES6_BACK(0x94F668, 0x94F5B4);
                    }
                }
                // 0x94F5B4
                c->f[1] = floatOf(kPosZ);
                r.s32(v0, kFNegAcross28m);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    ldH(a0, kBodyHeading);
                    r.s32(a1, kDeg90);
                    PES6_CALL(0x9B3070, 0x94F674); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder67);
                    if (!r(at))
                        PES6_BACK(0x94F684, 0x94F5D4);
                    else
                    {
                        r.u64(s0, 0);
                        PES6_BACK(0x94F68C, 0x94F5D4);
                    }
                }
                // 0x94F5D4: s0 = 1 means he faces along the touchline: steer to his body heading
                if (r(s0))
                {
                    ldH(a1, kBodyHeading);
                    a0p();
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x94F69C); // Pes6Player_WriteCodeEntry (steer)
                    stagePressAndCopy(v1);
                    return Flow::Leave;
                }
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x960F50, 0x94F5E0); // game
                PES6_BACK(0x94F5E8, 0x94D724);
                return commonStep();
            }

            // v = word +0x1EC with bit 0x200 set, stored back and copied to +0xB0 (the staged buttons are pressed)
            void stagePressAndCopy(int reg)
            {
                r.s32(reg, wordOf(kStagedButtons));
                r.u64(reg, r(reg) | 0x200);
                g.write<uint32_t>(carrier() + kStagedButtons, r.u32(reg));
                r.s32(reg, wordOf(kStagedButtons));
                g.write<uint32_t>(carrier() + kButtonsHeld, r.u32(reg));
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 11 (0x94D6F8): the push-on test 0x963CF0(p, 0) starts plan 3; else the action chooser, then 0x94F6D0.
            Flow stageEleven()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x963CF0, 0x94D6FC); // game
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 3);
                    PES6_CALL(0x961710, 0x94F6C0); // Pes6Ai_SetCarrierPlan
                    return Flow::Leave;
                }
                a0p();
                PES6_CALL(0x95BCD0, 0x94D70C); // game
                if (!r(v0))
                    return stageElevenPass();
                return Flow::Leave;
            }

            // 0x94F6D0: the pass dice and the build-up ladder; then, when his speed beats 6144 - 12 * held ticks, the
            // special-action test decides between stage 0 and the steer along the cheapest neighbour column.
            Flow stageElevenPass()
            {
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x95C5E0, 0x94F6D4); // game
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95EBD0, 0x94F6E4); // Pes6Ai_CarrierPassAlongHeadings
                if (r(v0))
                    return Flow::Leave;
                ldB(a0, kHeldTicks);
                r.s32(v0, 6144);
                ldW(a1, kSpeed);
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(v0) < r.s(a1));
                if (r(at))
                {
                    ldB(v1, kSide);
                    r.s32(v0, kSideBlockFlag + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        a0p();
                        r.u64(a1, 0);
                        PES6_CALL(0x960F50, 0x94F760); // game
                        return Flow::Leave;
                    }
                    a0p();
                    PES6_CALL(0x9F4F00, 0x94F738); // game
                    if (!r(v0))
                    {
                        a0p();
                        r.u64(a1, 0);
                        PES6_CALL(0x960F50, 0x94F74C); // game
                        return Flow::Leave;
                    }
                }
                ldH(a1, kTargetBearing);
                a0p();
                PES6_CALL(0x952910, 0x94F774); // Pes6Field_CheapestNeighbourColumn(p, target bearing)
                r.u64(a1, r(v0) & 0xFFFF);
                a0p();
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x94F784); // Pes6Player_WriteCodeEntry (steer)
                stagePressAndCopy(v0);
                PES6_BACK(0x94F79C, 0x94D724);
                return commonStep();
            }

            // -------------------------------------------------------------------------------------------------
            // The look-around ladder of stage 1 (0x94E980), entered when the safe pass option 0 found nothing: pass
            // options 1 and 3, the action chooser, then a die for the pass (his passing attribute / 2, +30 with the
            // flag +0x86, +30 from phase 3; else a second die against the tactic row 14), the pass dice itself and
            // the helpers one after the other. Every helper that acts ends the tick.
            Flow stageOneLadder()
            {
                a0p();
                r.s32(a1, 1);
                PES6_CALL(0x95B000, 0x94E984); // Pes6Ai_TryPassOption(p, 1)
                if (r(v0))
                    return Flow::Leave;
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x95B000, 0x94E998); // Pes6Ai_TryPassOption(p, 3)
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95BCD0, 0x94E9A8); // Pes6Ai_CarrierChooseAction
                if (r(v0))
                    return Flow::Leave;
                gB(v0, kBallOwner);
                r.u64(s0, 0); // s0 = "pass now" for the dice 0x95C5E0
                if (!r(v0))
                {
                    r.s32(v1, g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)));
                    gB(v0, kTimerShort);
                    ldHAt(v1, r.u32(v1) + 0x6E);
                    r.u64(v0, r.s(v1) < r.s(v0));
                    if (!r(v0))
                    {
                        squadAttribute(116, 30, s3);
                        PES6_CALL(0x288670, 0x94EA2C); // Pes6Attribute_Rescale(passing & 0x7F, 30)
                        r.s32(a1, uint32_t(int32_t(r.u32(v0)) >> 1));
                        if (int32_t(r.u32(v0)) < 0) // bgez looks at the low 32 bits
                        {
                            r.s32(v0, r.u32(v0) + 1);
                            r.s32(a1, uint32_t(int32_t(r.u32(v0)) >> 1));
                        }
                        r.u64(v1, g.read<uint8_t>(r.u32(s3) + 134));
                        gB(v0, kPhase);
                        r.u64(a0, r(v1) & 1);
                        r.s32(v1, r.u32(a0) << 4);
                        r.u64(v0, r.s(v0) < 3);
                        r.s32(v1, r.u32(v1) - r.u32(a0));
                        r.s32(v1, r.u32(v1) << 1);
                        r.s32(s3, r.u32(a1) + r.u32(v1));
                        if (!r(v0))
                            r.s32(s3, r.u32(s3) + 30);
                        r.s32(a0, 100);
                        PES6_CALL(0xBBB8C0, 0x94EA70); // Pes6Random_Below(100)
                        r.u64(at, r.s(v0) < r.s(s3));
                        if (r(at))
                            r.u64(s0, 1);
                        else
                        {
                            r.s32(a0, 100);
                            PES6_CALL(0xBBB8C0, 0x94EAA4); // game
                            r.u64(s3, r(v0));
                            a0p();
                            r.s32(a1, 14);
                            PES6_CALL(0x962900, 0x94EAB4); // Pes6Tactic_RowSlotLookup(p, 14)
                            r.u64(v0, r(v0) & 0xFF);
                            r.u64(at, r.s(s3) < r.s(v0));
                            if (!r(at))
                                PES6_BACK(0x94EAC4, 0x94EA88);
                            else
                            {
                                r.u64(s0, 1);
                                PES6_BACK(0x94EACC, 0x94EA88);
                            }
                        }
                    }
                }
                r.u64(a1, r(s0) & 0xFF);
                a0p();
                PES6_CALL(0x95C5E0, 0x94EA8C); // Pes6Ai_CarrierTryPassToMate(p, dice)
                if (r(v0))
                    return Flow::Leave;
                return stageOneHelpers();
            }

            // 0x94EAD4: the helpers of the look-around, in this order; each one that acts ends the tick.
            Flow stageOneHelpers()
            {
                a0p();
                PES6_CALL(0x95E130, 0x94EAD4); // Pes6Ai_WingCutInShot
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95E510, 0x94EAE4); // Pes6Ai_CarrierPostSafePassRequest
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x94C000, 0x94EAF4); // Pes6Ai_TryCarrierAction10
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95EBD0, 0x94EB04); // Pes6Ai_CarrierPassAlongHeadings
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x95B900, 0x94EB14); // Pes6Ai_TryForwardPassToLaneMate
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x968750, 0x94EB24); // Pes6Ai_CarrierPostMoveRequest
                if (r(v0))
                    return Flow::Leave;
                a0p();
                PES6_CALL(0x950050, 0x94EB34); // Pes6Ai_CanPlayAimedKick
                if (r(v0))
                {
                    ldH(a2, kAimHeading);
                    a0p();
                    r.s32(a1, 4);
                    PES6_CALL(0xC04F80, 0x94EB4C); // Pes6Ai_PostKickRequest(p, 4, aim)
                }
                a0p();
                PES6_CALL(0x967AC0, 0x94EB54); // Pes6Ai_CarrierHoldOrSprintBurst
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 4);
                    PES6_CALL(0x960F50, 0x94EE18); // stage 4 (hold or sprint)
                    r.s32(a0, 48);
                    PES6_CALL(0x2AE670, 0x94EE20); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                a0p();
                PES6_CALL(0x966280, 0x94EB64); // Pes6Ai_KeeperDuelEvent
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 7);
                    PES6_CALL(0x960F50, 0x94EE34); // stage 7 (duel)
                    gB(v1, kTimerShort);
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v1));
                    return Flow::Leave;
                }
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x950560, 0x94EB78); // Pes6Ai_CarrierRunChance(p, 0)
                if (r(v0))
                    return stageOneRunStart();
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0x94C210, 0x94EB8C); // Pes6Ai_CarrierKeepRunningOnFlank(p, 0)
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 2);
                    PES6_CALL(0x960F50, 0x94EF24); // stage 2
                    r.s32(a0, 48);
                    PES6_CALL(0x2AE670, 0x94EF2C); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                a0p();
                PES6_CALL(0x98F370, 0x94EB9C); // Pes6Ai_IsPlayBeyondPenaltyLine
                if (!r(v0))
                    return stageOneGroupSwitch();
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94EBAC); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) == r(v0))
                    return stageOnePhaseFive();
                r.s32(v0, 4);
                if (r(v1) != r(v0))
                {
                    r.u64(v1, r(s4) & 0xFF);
                    return stageOneGroupSwitchAt();
                }
                // phase 4: facing across the pitch toward the centre line within 45 degrees starts plan 3
                acrossSign();
                ldH(a0, kBodyHeading);
                r.s32(v1, r.u32(v0) << 14);
                r.s32(v0, kDeg180);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(a1, r(v0) & 0xFFFF);
                PES6_CALL(0x9B3070, 0x94EC0C); // Pes6Heading_Distance(body, across)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder45);
                if (r(v0))
                {
                    a0p();
                    return stageOnePlanThree();
                }
                if (absBelow(kPosX, kFAlong36m, true))
                    return stageOneGroupSwitch();
                a0p();
                return stageOnePlanThree();
            }

            // 0x94EF40: plan 3 (all-out attack) takes over
            Flow stageOnePlanThree()
            {
                r.s32(a1, 3);
                PES6_CALL(0x961710, 0x94EF40); // Pes6Ai_SetCarrierPlan
                return Flow::Leave;
            }

            // 0x94EC50: phase 5: with the side's push flag clear, a carrier within 16.5 m across the pitch, or with
            // the side's block flag clear and a free cone along the ball's heading, goes on to the group switch;
            // otherwise plan 3.
            Flow stageOnePhaseFive()
            {
                ldB(v1, kSide);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return stageOneGroupSwitch();
                if (absBelow(kPosZ, kFAcross16_5m, true))
                    return stageOneGroupSwitch();
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return stageOnePlanThreeB();
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)));
                a0p();
                r.s32(a2, kDeg45);
                ldHAt(a1, r.u32(v0) + 92);
                r.s32(a3, kDist4m);
                PES6_CALL(0x952420, 0x94ECB4); // Pes6Ai_IsConeClear(p, ball goal angle, 45 deg, 4 m)
                if (!r(v0))
                    return stageOnePlanThreeB();
                return stageOneGroupSwitch();
            }

            // 0x94EF50: plan 3 once more (a second call site of the original)
            Flow stageOnePlanThreeB()
            {
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x961710, 0x94EF54); // Pes6Ai_SetCarrierPlan
                return Flow::Leave;
            }

            // 0x94EE4C: with the run chance: stage 3 with a 64-frame timer, then the zone test 0x98F4A0 and, wide and
            // free ahead, a request kind 2.
            Flow stageOneRunStart()
            {
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x960F50, 0x94EE50); // game
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x94EE58); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                a0p();
                PES6_CALL(0x98F4A0, 0x94EE64); // Pes6Player_TestPitchZoneA
                if (!r(v0))
                {
                    r.u64(v1, 0);
                    PES6_BACK(0x94EF00, 0x94EEF0);
                    return Flow::Leave;
                }
                if (!absBelow(kPosZ, kFAcross20m, true, v1))
                {
                    r.u64(v1, 0);
                    return Flow::Leave;
                }
                ldB(a0, kSide);
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                bool wide = !r(v1);
                if (wide)
                {
                    gB(v1, kGlobalFlag5397);
                    wide = !r(v1);
                }
                if (wide)
                {
                    ldH(a1, kTargetBearing);
                    a0p();
                    r.s32(a2, kDeg45);
                    r.s32(a3, kDist6m);
                    PES6_CALL(0x952420, 0x94EED4); // Pes6Ai_IsConeClear
                    wide = !r(v0);
                    r.u64(v1, wide ? 1 : 0);
                }
                else
                    r.u64(v1, 0);
                if (r(v1))
                {
                    ldH(a2, kTargetBearing);
                    a0p();
                    r.s32(a1, 2);
                    PES6_CALL(0xC04F80, 0x94EF10); // Pes6Ai_PostKickRequest
                    PES6_BACK(0x94EF18, 0x94EEF8);
                }
                return Flow::Leave;
            }

            // 0x94ECC4: the position group (s4) decides: groups 12, 9, 6, 3, 1 and 2 take the heading step, the others
            // the common step with a1 = side.
            Flow stageOneGroupSwitch()
            {
                r.u64(v1, r(s4) & 0xFF);
                return stageOneGroupSwitchAt();
            }

            // 0x94ECC8: the position group in v1 against the listed groups
            Flow stageOneGroupSwitchAt()
            {
                static const uint32_t groups[6] = {12, 9, 6, 3, 1, 2};
                bool listed = false;
                for (uint32_t gcode : groups)
                {
                    r.s32(v0, gcode);
                    if (r(v1) == r(v0))
                    {
                        listed = true;
                        break;
                    }
                }
                if (!listed)
                {
                    ldB(a1, kSide);
                    PES6_BACK(0x94ED10, 0x94D728);
                    return commonStepAfterSide();
                }
                // 0x94ED18: his movement heading turned by 180 degrees for side 1, against the aim
                ldB(v0, kSide);
                ldH(v1, kMoveHeading);
                r.s32(v0, r.u32(v0) << 15);
                r.s32(v1, r.u32(v1) + r.u32(v0));
                r.u64(v0, r(v1) & 0xFFFF);
                if (int32_t(r.u32(v1)) < 0 && r(v0) != 0) // never: heading + side * 0x8000 is not negative; kept as the original has it
                    r.s32(v0, r.u32(v0));
                ldH(a1, kAimHeading);
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(a0, r(s0));
                PES6_CALL(0x9B3070, 0x94ED44); // Pes6Heading_Distance
                c->f[1] = floatOf(kPosX);
                toFpu(0, 0);
                c->f[1] = FPU_MUL_S(c->f[1], c->f[20]);
                if (!r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    PES6_BACK(0x94ED60, 0x94D724);
                    return commonStep();
                }
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(at, r.s(v1) < kUpTo45);
                bool enter = false;
                if (r(at))
                    enter = false;
                else
                {
                    r.u64(at, r.s(v1) < kUpTo112);
                    if (r(at))
                    {
                        c->f[1] = floatOf(kPosZ);
                        r.s32(v0, kFNegAcross17m);
                        toFpu(0, r.u32(v0));
                        c->f[1] = FPU_MUL_S(c->f[1], c->f[20]);
                        enter = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    }
                }
                if (!enter)
                {
                    r.u64(at, 0xB001);
                    r.u64(at, r.s(v1) < r.s(at));
                    if (r(at))
                    {
                        PES6_BACK(0x94EDB0, 0x94D724);
                        return commonStep();
                    }
                    r.u64(at, 0xE001);
                    r.u64(at, r.s(v1) < r.s(at));
                    if (!r(at))
                    {
                        PES6_BACK(0x94EDC0, 0x94D724);
                        return commonStep();
                    }
                    c->f[1] = floatOf(kPosZ);
                    r.s32(v0, kFAcross17m_b);
                    toFpu(0, r.u32(v0));
                    c->f[1] = FPU_MUL_S(c->f[1], c->f[20]);
                    if (!r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    {
                        PES6_BACK(0x94EDE4, 0x94D724);
                        return commonStep();
                    }
                }
                ldH(a0, kTargetBearing);
                r.s32(a1, 8);
                r.s32(a2, 75);
                PES6_CALL(0x950A00, 0x94EDF4); // Pes6Player_PickSectorCandidate(bearing, 8, 75)
                a0p();
                r.s32(a1, 2);
                r.u64(a2, r(v0));
                PES6_CALL(0xC04F80, 0x94EE04); // Pes6Ai_PostKickRequest(p, 2, sector heading)
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // The common step (0x94D724): the side's carry flag is cleared, s0 = "no heading" and the heading choice
            // goes by stage: 10 and 11 the carry helper's heading, 8 and 9 their own list scans, 3 and 2 the long
            // ladders below, 6 the direction chooser 0x950240, every other stage the carry helper then the picker.
            Flow commonStep() // 0x94D724
            {
                ldB(a1, kSide);
                return commonStepAfterSide();
            }

            // 0x94D728: the common step with a1 = side already loaded (also entered by a jump back from 0x94ED10)
            Flow commonStepAfterSide()
            {
                r.s32(a0, kSideCarryFlag);
                r.u64(v1, kNoHeading);
                r.u64(s0, r(v1) & 0xFFFF); // s0 = "no heading yet"
                r.s32(v0, 11);
                r.s32(v1, r.u32(a0) + r.u32(a1));
                g.write<uint8_t>(r.u32(v1), 0);
                ldW(v1, kStage);
                if (r(v1) == r(v0))
                    return headingFromCarryHelper();
                r.s32(v0, 10);
                if (r(v1) == r(v0))
                    return headingFromCarryHelper();
                r.s32(v0, 8);
                if (r(v1) == r(v0))
                    return stageEightHeading();
                r.s32(v0, 9);
                if (r(v1) == r(v0))
                    return stageNineHeading();
                r.s32(v0, 3);
                if (r(v1) == r(v0))
                    return stageThreeHeading();
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                    return stageTwoHeading();
                r.s32(v0, 6);
                if (r(v1) == r(v0))
                {
                    a0p();
                    PES6_CALL(0x950240, 0x94D7A0); // Pes6Ai_CarrierChooseDirection
                    return Flow::Leave;
                }
                a0p();
                return defaultHeading();
            }

            // 0x94E864: any other stage: the carry helper 0x94C850 decides where to run: 1 = done, none -> the picker,
            // 0 = the side's saved heading pulled toward goal (0x9511D0) and a request kind 6 when he runs backward
            // with a sprint ahead, anything else -> the picker with no heading.
            Flow defaultHeading()
            {
                PES6_CALL(0x94C850, 0x94E864); // Pes6Ai_CarrierRunHeadingPlanHelper
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(v1, 1);
                if (r(a0) == r(v1))
                    return Flow::Leave;
                r.u64(v0, kNoHeading);
                if (r(a0) == r(v0))
                    return requestPicker();
                if (r(a0))
                {
                    a0p();
                    return requestPicker();
                }
                ldB(v1, kSide);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, kSideSavedHeading + r.u32(v1));
                ldHAt(a1, r.u32(v0));
                a0p();
                PES6_CALL(0x9511D0, 0x94E8B0); // Pes6Ai_AdjustKickAimHeading(p, saved heading)
                c->f[1] = floatOf(kPosX);
                r.u64(s0, r(v0) & 0xFFFF);
                r.s32(v0, kFNegAlong36m);
                toFpu(0, r.u32(v0));
                c->f[1] = FPU_MUL_S(c->f[20], c->f[1]);
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return requestPicker();
                a0p();
                r.u64(a1, r(s0));
                r.s32(a2, kDeg45);
                r.s32(a3, kDist8m);
                PES6_CALL(0x952420, 0x94E8EC); // Pes6Ai_IsConeClear
                if (r(v0))
                    return requestPicker();
                a0p();
                r.s32(a1, 6);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x94E904); // Pes6Match_FindOrAddEventRecord(p, 6, 255)
                return Flow::Leave;
            }

            // 0x94E914: stages 10 and 11: the carry helper; with no heading the stage goes back to 0, else the side's
            // saved heading is the heading.
            Flow headingFromCarryHelper()
            {
                a0p();
                PES6_CALL(0x94C850, 0x94E914); // game
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    a0p();
                    r.u64(a1, 0);
                    PES6_CALL(0x960F50, 0x94FC04); // game
                    return Flow::Leave;
                }
                ldB(v1, kSide);
                r.s32(v0, kSideSavedHeading);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                ldHAt(s0, r.u32(v0));
                return requestPicker();
            }

            // 0x94E944: the forward / cross request picker 0x94B410(p, heading s0): when it did not act, the shot or
            // cross check and the carry decision of 0x94FC14 follow.
            Flow requestPicker()
            {
                a0p();
                r.u64(a1, r(s0));
                PES6_CALL(0x94B410, 0x94E948); // Pes6Ai_CarrierForwardRequestPicker(p, heading)
                if (r(v0))
                    return Flow::Leave;
                return shotOrCrossCheck();
            }

            // The heading-list scan 0x952FE0(list, count, threshold): the argument registers as the original leaves
            // them before the call. The threshold is the byte of 0xCA9960 at index s3 (or s3 / 2) + thresholdOffset.
            void scanArgs(uint32_t list, uint32_t count, bool halve, uint32_t thresholdOffset)
            {
                r.u64(v1, r(s3) & 0xFF);
                if (halve)
                    r.s32(v1, r.u32(v1) >> 1);
                r.s32(v0, kHeadingThreshold + r.u32(v1));
                r.s32(a0, list);
                r.u64(a2, g.read<uint8_t>(r.u32(v0) + thresholdOffset));
                r.s32(a1, count);
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 2's heading (0x94D7B0): the side's plan code 13 sets the urgent flag; far along x (beyond 40.4 m) the
            // heading is the cheapest neighbour column toward the centre; three scans of the side's direction lists
            // (a heading with a threshold from the table) look for a free direction; the heading is checked against the
            // body and aim, the carry options, the forward gate and the picker.
            Flow stageTwoHeading()
            {
                ldB(a0, kSide);
                r.s32(v1, kSidePlanCode + r.u32(a0));
                r.s32(v0, 13);
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(v1) == r(v0))
                {
                    r.s32(v0, kSideUrgentFlag + r.u32(a0));
                    r.s32(v1, 1);
                    g.write<uint8_t>(r.u32(v0), 1);
                    PES6_BACK(0x94F7B4, 0x94D7D0);
                }
                c->f[12] = floatOf(kPosX);
                r.u64(v0, kNoHeading);
                r.u64(s0, r(v0) & 0xFFFF);
                c->f[1] = FPU_ABS_S(c->f[12]);
                r.s32(v0, kFAlong42m);
                toFpu(0, r.u32(v0));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    toFpu(13, 0);
                    a0p();
                    PES6_CALL(0x9B3480, 0x94F7C0); // Pes6Player_AngleTo(p, x, 0)
                    a0p();
                    r.u64(a1, r(v0));
                    PES6_CALL(0x952910, 0x94F7CC); // Pes6Field_CheapestNeighbourColumn
                    r.u64(s0, r(v0) & 0xFFFF);
                    PES6_BACK(0x94F7D4, 0x94D7FC);
                }
                return stageTwoScan();
            }

            // 0x94D7FC: with no heading yet, up to three passes over the side's direction lists (5 entries each)
            Flow stageTwoScan()
            {
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    r.u64(s3, 0);
                    for (;;)
                    {
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        const bool zNonPositive = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                        ldB(v0, kSide);
                        if (!zNonPositive)
                        {
                            if (!r(v0))
                            {
                                scanArgs(kListBreakOutZPosSide0, 5, true, 1);
                                PES6_CALL(0x952FE0, 0x94D854); // Pes6Util_FirstListEntryAboveThreshold
                            }
                            else
                            {
                                scanArgs(kListBreakOutZPosSide1, 5, true, 1);
                                PES6_CALL(0x952FE0, 0x94D888); // game
                            }
                        }
                        else if (!r(v0))
                        {
                            scanArgs(kListBreakOutZNegSide0, 5, true, 1);
                            PES6_CALL(0x952FE0, 0x94D8C4); // game
                        }
                        else
                        {
                            scanArgs(kListBreakOutZNegSide1, 5, true, 1);
                            PES6_CALL(0x952FE0, 0x94D8F8); // game
                        }
                        r.u64(s0, r(v0) & 0xFFFF);
                        r.u64(v1, r(s0) & 0xFFFF);
                        r.u64(v0, kNoHeading);
                        if (r(v1) != r(v0))
                            break;
                        r.s32(v0, r.u32(s3) + 1);
                        r.u64(s3, r(v0) & 0xFF);
                        r.u64(v0, r.s(s3) < 3);
                        if (!r(v0))
                            break;
                        PES6_BACK(0x94D924, 0x94D810);
                    }
                    // a heading was found (or the three passes failed): within 22.5 degrees of the body and 112 degrees
                    // from the aim it is turned to at most 90 degrees from the body and taken when its sector is cheap
                    ldH(a1, kAimHeading);
                    ldH(a0, kBodyHeading);
                    PES6_CALL(0x9B3070, 0x94D934); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder22);
                    if (r(at))
                    {
                        ldH(a0, kBodyHeading);
                        r.u64(a1, r(s0));
                        PES6_CALL(0x9B3070, 0x94D950); // Pes6Heading_Distance
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(v0, r.s(v0) < kUnder112);
                        if (!r(v0))
                        {
                            ldH(a1, kBodyHeading);
                            r.u64(a0, r(s0));
                            r.s32(a2, kDeg90);
                            PES6_CALL(0x9B32D0, 0x94D970); // Pes6Heading_TurnToward
                            r.u64(s3, r(v0) & 0xFFFF);
                            r.u64(a0, r(s3));
                            PES6_CALL(0x952A50, 0x94D97C); // Pes6Math_OctantByteFromBearing
                            r.u64(v0, r(v0) & 0xFF);
                            r.u64(at, r.s(v0) < 91);
                            if (r(at))
                                r.u64(s0, r(s3) & 0xFFFF);
                        }
                    }
                }
                return stageTwoRefine();
            }

            // 0x94D998: from phase 4 on, with a heading that is 79 degrees or more away from the sector s1, the list
            // scans for the nearer side (30 threshold) look for a better heading; the sector tests of the ball-free
            // case may replace it with the sector next to s1; then the forward gate.
            Flow stageTwoRefine()
            {
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 4);
                if (!r(v0))
                {
                    r.u64(v1, r(s0) & 0xFFFF);
                    r.u64(v0, kNoHeading);
                    if (r(v1) != r(v0))
                    {
                        r.u64(a0, r(s1));
                        r.u64(a1, r(s0));
                        PES6_CALL(0x9B3070, 0x94D9C0); // Pes6Heading_Distance
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(v0, r.s(v0) < kUnder79);
                        if (!r(v0))
                        {
                            c->f[1] = floatOf(kPosZ);
                            toFpu(0, 0);
                            if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                            {
                                r.s32(a0, kListRunZPos);
                                r.s32(a1, 5);
                                r.s32(a2, 30);
                                PES6_CALL(0x952FE0, 0x94D9FC); // game
                                r.u64(v1, r(v0) & 0xFFFF);
                            }
                            else
                            {
                                r.s32(a0, kListRunZNeg);
                                r.s32(a1, 5);
                                r.s32(a2, 30);
                                PES6_CALL(0x952FE0, 0x94DA18); // game
                                r.u64(v1, r(v0) & 0xFFFF);
                            }
                            r.u64(v0, kNoHeading);
                            if (r(v1) != r(v0))
                                r.u64(s0, r(v1));
                            gB(v0, kBallOwner);
                            if (!r(v0))
                            {
                                const Flow f = stageTwoSectorCheck();
                                if (f != Flow::Next)
                                    return f;
                            }
                        }
                    }
                }
                return stageTwoForwardGate();
            }

            // 0x94DA44: with nobody on the ball: the heading must have a cheap octant byte (< 51) and so must the
            // sectors 45 degrees either side, else the sector s1 or its neighbours replace it (cost < 50).
            Flow stageTwoSectorCheck()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x94DA44); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 51);
                bool replace = !r(at);
                if (!replace)
                {
                    r.u64(s3, r(s0) & 0xFFFF);
                    r.s32(v0, r.u32(s3) - 8192);
                    r.u64(a0, r(v0) & 0xFFFF);
                    PES6_CALL(0x952A50, 0x94DA64); // game
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 51);
                    replace = !r(at);
                }
                if (!replace)
                {
                    r.s32(v0, r.u32(s3) + 8192);
                    r.u64(a0, r(v0) & 0xFFFF);
                    PES6_CALL(0x952A50, 0x94DA80); // game
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 51);
                    replace = !r(at);
                }
                if (!replace)
                    return Flow::Next;
                // 0x94F7DC
                r.u64(a0, r(s1));
                PES6_CALL(0x952A50, 0x94F7DC); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 50);
                if (r(at))
                {
                    r.u64(s0, r(s1) & 0xFFFF);
                    PES6_BACK(0x94F7F4, 0x94DA98);
                    return Flow::Next;
                }
                r.u64(s4, r(s1) & 0xFFFF);
                r.s32(s3, r.u32(s4) - 8192);
                r.u64(a0, r(s3) & 0xFFFF);
                PES6_CALL(0x952A50, 0x94F804); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 50);
                if (r(at))
                {
                    r.u64(s0, r(s3) & 0xFFFF);
                    PES6_BACK(0x94F81C, 0x94DA98);
                    return Flow::Next;
                }
                r.s32(s3, r.u32(s4) + 8192);
                r.u64(a0, r(s3) & 0xFFFF);
                PES6_CALL(0x952A50, 0x94F828); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 50);
                if (!r(at))
                {
                    PES6_BACK(0x94F838, 0x94DA98);
                    return Flow::Next;
                }
                r.u64(s0, r(s3) & 0xFFFF);
                PES6_BACK(0x94F840, 0x94DA98);
                return Flow::Next;
            }

            // 0x94DA98: the forward gate 0x9683B0; when it is open (and the heading is within 45 degrees of the target
            // and at most 90 degrees from the aim) a request kind 7 goes out. Then the diagonal-run override
            // and the picker.
            Flow stageTwoForwardGate()
            {
                a0p();
                PES6_CALL(0x9683B0, 0x94DA98); // Pes6Ai_CarrierForwardGate
                if (r(v0))
                {
                    ldH(a1, kTargetBearing);
                    r.u64(a0, r(s0));
                    PES6_CALL(0x9B3070, 0x94F84C); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder45);
                    if (!r(at))
                        PES6_BACK(0x94F85C, 0x94DAA8);
                    else
                    {
                        ldH(a1, kTargetBearing);
                        ldH(a0, kBodyHeading);
                        PES6_CALL(0x9B3070, 0x94F868); // Pes6Heading_Distance
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(at, r.s(v0) < kUpTo90);
                        if (r(at))
                            PES6_BACK(0x94F878, 0x94DAA8);
                        else
                        {
                            a0p();
                            r.s32(a1, 7);
                            PES6_CALL(0xC04AD0, 0x94F884); // game
                            PES6_BACK(0x94F88C, 0x94DAA8);
                        }
                    }
                }
                return stageTwoDiagonal();
            }

            // 0x94DAA8: from phase 4 on, a class-14 carrier within 45 degrees of his aim, with a clear cone, keeps his
            // body heading; a heading more than 90 degrees from the body is replaced by the cheapest free one
            // (0x9513C0); then the picker.
            Flow stageTwoDiagonal()
            {
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 4);
                bool keepBody = false;
                if (!r(v0))
                {
                    ldB(v1, kActionClass);
                    r.s32(v0, 14);
                    if (r(v1) == r(v0))
                    {
                        ldH(a1, kAimHeading);
                        ldH(a0, kBodyHeading);
                        PES6_CALL(0x9B3070, 0x94DAD0); // Pes6Heading_Distance
                        r.u64(v0, r(v0) & 0xFFFF);
                        r.u64(at, r.s(v0) < kUpTo45);
                        if (r(at))
                        {
                            ldH(a1, kAimHeading);
                            a0p();
                            r.s32(a2, kDeg67);
                            r.s32(a3, kDist7m);
                            PES6_CALL(0x952420, 0x94DAF4); // Pes6Ai_IsConeClear
                            keepBody = r(v0) != 0;
                        }
                    }
                }
                if (keepBody)
                    ldH(s0, kBodyHeading);
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) != r(v0))
                {
                    ldH(a0, kBodyHeading);
                    r.u64(a1, r(s0));
                    PES6_CALL(0x9B3070, 0x94DB1C); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUpTo90);
                    if (!r(at))
                    {
                        r.u64(a1, r(s0));
                        a0p();
                        r.s32(a2, r.u32(spr) + 127);
                        PES6_CALL(0x9513C0, 0x94DB3C); // Pes6Ai_PickFreeHeading(p, heading, &blocked)
                        r.u64(s0, r(v0) & 0xFFFF);
                    }
                }
                a0p();
                r.u64(a1, r(s0));
                PES6_CALL(0x94B410, 0x94DB4C); // Pes6Ai_CarrierForwardRequestPicker(p, heading)
                if (r(v0))
                    return Flow::Leave;
                return stageTwoFinish();
            }

            // 0x94DB5C: a heading less than 67.5 degrees from "back across the pitch" is checked by 0x949020 (power 50)
            // and may end the tick; then the heading is completed (the saved bearing turned toward the aim, the
            // cheapest column) and judged: octant byte > 80 sets stage 1.
            Flow stageTwoFinish()
            {
                const bool negative = acrossSign();
                (void)negative;
                r.s32(v0, uint32_t(0) - r.u32(v0));
                r.u64(a1, r(s0));
                r.s32(v0, r.u32(v0) << 14);
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_CALL(0x9B3070, 0x94DB8C); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder67);
                if (r(v0))
                {
                    ldH(a0, kRunBearing);
                    ldH(a1, kTargetBearing);
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x94F89C); // Pes6Heading_TurnToward
                    a0p();
                    r.u64(a1, r(v0));
                    r.s32(a2, 50);
                    r.s32(a3, kDeg45);
                    PES6_CALL(0x949020, 0x94F8B0); // Pes6Ai_CarrierAimedKickHelper
                    if (r(v0))
                        return Flow::Leave;
                    PES6_BACK(0x94F8B8, 0x94DBA4);
                }
                r.u64(s3, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(s3) == r(v0))
                {
                    ldB(a0, kId);
                    PES6_CALL(0x98ED30, 0x94F8C8); // Pes6Match_GetTeamPhase
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 4);
                    if (r(v1) != r(v0))
                        PES6_BACK(0x94F8D8, 0x94DBB4);
                    else
                    {
                        a0p();
                        r.s32(a1, 3);
                        PES6_CALL(0x961710, 0x94F8E4); // Pes6Ai_SetCarrierPlan
                        return Flow::Leave;
                    }
                }
                r.u64(v0, kNoHeading);
                if (r(s3) == r(v0))
                {
                    ldH(a0, kRunBearing);
                    ldH(a1, kAimHeading);
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x94DBC8); // Pes6Heading_TurnToward
                    a0p();
                    r.u64(a1, r(v0));
                    PES6_CALL(0x952910, 0x94DBD4); // game
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x94DBE0); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 81);
                if (r(at))
                    return requestPicker();
                a0p();
                r.s32(a1, kStageLook);
                PES6_CALL(0x960F50, 0x94DBFC); // game
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0x94DC04); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return requestPicker();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 3's heading (0x94DC14): the side's urgent flag is raised, the carry helper 0x94C850(p, 1) chooses;
            // with "none" the body is compared with the target and the aim (within 45 / 67.5 degrees: a request kind 3
            // or 7 for a fast carrier), the forward gate may post a request kind 7, the ball owner, the timer, the
            // picker and the sector of the aim decide whether to kick toward a mate (0xC04F80) or along the heading.
            Flow stageThreeHeading()
            {
                ldB(v1, kSide);
                r.s32(v0, kSideUrgentFlag + r.u32(v1));
                r.s32(a1, 1);
                a0p();
                g.write<uint8_t>(r.u32(v0), 1);
                PES6_CALL(0x94C850, 0x94DC2C); // Pes6Ai_CarrierRunHeadingPlanHelper(p, 1)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) != r(v0))
                    return stageThreeWithHeading();
                ldH(a1, kTargetBearing);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94DC48); // Pes6Heading_Distance(body, target bearing)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo45);
                if (!r(at))
                    return stageThreeForward();
                ldH(a1, kAimHeading);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94DC64); // Pes6Heading_Distance(body, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo67);
                if (!r(at))
                    return stageThreeForward();
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94DC7C); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    // phase 4: facing the aim within 45 degrees, a request kind 3 and kind 11 (the second may refuse)
                    ldH(a1, kAimHeading);
                    ldH(a0, kBodyHeading);
                    PES6_CALL(0x9B3070, 0x94F8F8); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder45);
                    if (!r(at))
                        PES6_BACK(0x94F908, 0x94DC94);
                    else
                    {
                        a0p();
                        r.s32(a1, 3);
                        PES6_CALL(0xC04AD0, 0x94F914); // game
                        a0p();
                        r.s32(a1, 11);
                        PES6_CALL(0xC04AD0, 0x94F920); // game
                        if (r(v0))
                            return Flow::Leave;
                        PES6_BACK(0x94F928, 0x94DC94);
                    }
                }
                // 0x94DC94: a fast carrier (speed >= 4097) with no mate close (0x9909D0, 0xC400 mask) asks for kind 3
                ldW(v0, kSpeed);
                r.u64(at, r.s(v0) < kFastSpeed);
                if (!r(at))
                {
                    a0p();
                    r.u64(a1, 0xC400);
                    PES6_CALL(0x9909D0, 0x94DCA8); // game
                    r.u64(v0, r(v0) & 0xFF);
                    if (!r(v0))
                    {
                        a0p();
                        r.s32(a1, 3);
                        PES6_CALL(0xC04AD0, 0x94DCC0); // game
                    }
                }
                return stageThreeAfterRequests();
            }

            // 0x94DCD0: the body is turned away from the target: when the forward gate is open and the side's block flag
            // set, with no mate within 3 m (0x9909D0) and a free 67.5 degree cone (6 m) along the target, a request
            // kind 7 goes out.
            Flow stageThreeForward()
            {
                a0p();
                PES6_CALL(0x9683B0, 0x94DCD0); // Pes6Ai_CarrierForwardGate
                if (r(v0))
                {
                    ldB(v1, kSide);
                    r.s32(v0, kSideBlockFlag + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        a0p();
                        r.s32(a1, kDist3m);
                        PES6_CALL(0x9909D0, 0x94DD00); // game
                        r.u64(v0, r(v0) & 0xFF);
                        if (!r(v0))
                        {
                            ldH(a1, kTargetBearing);
                            a0p();
                            r.s32(a2, kDeg67);
                            r.s32(a3, kDist5m);
                            PES6_CALL(0x952420, 0x94DD20); // Pes6Ai_IsConeClear
                            if (r(v0))
                            {
                                a0p();
                                r.s32(a1, 7);
                                PES6_CALL(0xC04AD0, 0x94DD34); // game
                            }
                        }
                    }
                }
                return stageThreeAfterRequests();
            }

            // 0x94DD3C: nobody on the ball (ball owner 0): the staged buttons are released and the tick is over;
            // otherwise the forward gate may post request kind 7 once more, then, with his timer out, the picker with
            // no heading and stage 0 (global flag 0xCB5308 clear), else the picker on the sector of the aim.
            Flow stageThreeAfterRequests()
            {
                gB(v0, kBallOwner);
                if (!r(v0))
                {
                    a0p();
                    PES6_CALL(0x965E50, 0x94F970); // game
                    return Flow::Leave;
                }
                a0p();
                PES6_CALL(0x9683B0, 0x94DD4C); // game
                if (r(v0))
                {
                    ldB(v1, kSide);
                    r.s32(v0, kSideBlockFlag + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        a0p();
                        r.s32(a1, 7);
                        PES6_CALL(0xC04AD0, 0x94DD7C); // game
                    }
                }
                ldW(v0, kStageTimer);
                if (!r(v0))
                {
                    gB(v0, kGlobalFlag5308);
                    if (!r(v0))
                    {
                        a0p();
                        r.u64(a1, kNoHeading);
                        PES6_CALL(0x94B410, 0x94F94C); // game
                        if (r(v0))
                            return Flow::Leave;
                        a0p();
                        r.u64(a1, 0);
                        PES6_CALL(0x960F50, 0x94F960); // game
                        return Flow::Leave;
                    }
                    PES6_BACK(0x94F940, 0x94DD90);
                }
                ldB(v1, kSide);
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                {
                    a0p();
                    r.u64(a1, kNoHeading);
                    PES6_CALL(0x94B410, 0x94DDB0); // game
                    if (r(v0))
                        return Flow::Leave;
                }
                ldH(a0, kBodyHeading);
                PES6_CALL(0x952A50, 0x94DDC0); // game
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 99);
                if (r(v1) == r(v0))
                {
                    ldH(s1, kTargetBearing);
                    a0p();
                    r.u64(a1, r(s1));
                    PES6_CALL(0x952910, 0x94DDF8); // game
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                else
                {
                    ldH(s1, kAimHeading);
                    a0p();
                    r.u64(a1, r(s1));
                    PES6_CALL(0x952910, 0x94DDE0); // game
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                r.u64(a0, r(s0));
                r.u64(a1, r(s1));
                PES6_CALL(0x9B3070, 0x94DE08); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder45);
                if (!r(v0))
                {
                    r.u64(a1, r(s1));
                    a0p();
                    PES6_CALL(0x962E20, 0x94DE24); // Pes6Ai_FastOpponentThreat(p, heading)
                    r.u64(v1, r(v0) & 0xFF);
                    r.u64(at, 0 < r.s(v1));
                    r.u64(v0, 0);
                    if (r(at))
                    {
                        r.u64(at, r.s(v1) < 23);
                        if (r(at))
                            r.s32(v0, 1);
                    }
                    if (r(v0))
                    {
                        slotOfId(v1, v0, a0);
                        r.s32(v1, ((r.u32(a0) << 3) + r.u32(a0)) << 6);
                        r.s32(v0, kPlayerRecords);
                        a0p();
                        r.s32(a1, r.u32(v0) + r.u32(v1));
                        PES6_CALL(0x962CE0, 0x94DE90); // Pes6Ai_HeadingToRecord
                        r.u64(a2, r(v0) & 0xFFFF);
                        a0p();
                        r.s32(a1, 1);
                        PES6_CALL(0xC04F80, 0x94DEA0); // Pes6Ai_PostKickRequest
                        a0p();
                        PES6_CALL(0x965E50, 0x94DEA8); // game
                        return Flow::Leave;
                    }
                }
                // 0x94DEB8: no threat: the heading, at most 101 degrees from the body, is kicked toward (kind 0)
                ldH(a0, kBodyHeading);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94DEBC); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo101);
                if (!r(at))
                {
                    ldH(a1, kBodyHeading);
                    r.u64(a0, r(s0));
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x94DEDC); // Pes6Heading_TurnToward
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                r.u64(a2, r(s0));
                a0p();
                r.u64(a1, 0);
                PES6_CALL(0xC04F80, 0x94DEF0); // Pes6Ai_PostKickRequest
                a0p();
                PES6_CALL(0x965E50, 0x94DEF8); // game
                return Flow::Leave;
            }

            // 0x94DF08: the carry helper found a heading: it is pulled toward goal (0x9511D0) and the picker 0x94B410
            // may act on it (phase 5, or a heading more than 90 degrees off the aim). Then a die on his squad
            // attribute decides whether the first man of the other side is worth a duel check (0x94E004).
            Flow stageThreeWithHeading()
            {
                ldB(v1, kSide);
                r.s32(v0, kSideSavedHeading);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                ldHAt(a1, r.u32(v0));
                a0p();
                PES6_CALL(0x9511D0, 0x94DF20); // Pes6Ai_AdjustKickAimHeading(p, saved heading)
                ldB(a0, kId);
                r.u64(s0, r(v0) & 0xFFFF);
                PES6_CALL(0x98ED30, 0x94DF2C); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                bool pick = r(v1) == r(v0);
                if (!pick)
                {
                    ldH(a0, kAimHeading);
                    r.u64(a1, r(s0));
                    PES6_CALL(0x9B3070, 0x94DF48); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < kUnder90);
                    pick = !r(v0);
                }
                if (pick)
                {
                    a0p();
                    r.u64(a1, r(s0));
                    PES6_CALL(0x94B410, 0x94DF64); // game
                    if (r(v0))
                        return Flow::Leave;
                }
                a0p();
                r.s32(a1, kDist2m);
                PES6_CALL(0x9909D0, 0x94DF78); // game
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                    return stageThreeDecide();
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 2);
                if (r(v0))
                    return stageThreeDecide();
                squadAttribute(114, 40);
                PES6_CALL(0x288670, 0x94DFE8); // Pes6Attribute_Rescale
                r.u64(a0, uint64_t(int64_t(r(v0) << 48) >> 48));
                PES6_CALL(0xBBB780, 0x94DFF4); // Pes6Random_RollPercentBelow
                if (!r(v0))
                    return stageThreeDecide();
                // the first man of the other side
                ldB(a0, kSide);
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.u64(a0, r(a0) ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                slotOfId(v1, v0, a0);
                r.s32(v1, ((r.u32(a0) << 3) + r.u32(a0)) << 6);
                r.s32(v0, kPlayerRecords);
                r.s32(s3, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(s3) + 36));
                if (!r(v0))
                {
                    ldB(a0, kId);
                    PES6_CALL(0x98ED30, 0x94F980); // Pes6Match_GetTeamPhase
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(v0, r.s(v0) < 3);
                    if (r(v0))
                    {
                        PES6_BACK(0x94F990, 0x94E068);
                        return stageThreePredicted();
                    }
                    ldH(a1, kTargetBearing);
                    ldH(a0, kBodyHeading);
                    PES6_CALL(0x9B3070, 0x94F99C); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < kUnder45);
                    if (r(v0))
                    {
                        PES6_BACK(0x94F9AC, 0x94E068);
                        return stageThreePredicted();
                    }
                    ldH(a1, kAimHeading);
                    r.u64(a0, r(s0));
                    PES6_CALL(0x9B3070, 0x94F9B8); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < kUnder90);
                    if (r(v0))
                    {
                        PES6_BACK(0x94F9C8, 0x94E068);
                        return stageThreePredicted();
                    }
                    ldH(a0, kRunBearing);
                    ldH(a1, kTargetBearing);
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x94F9D8); // Pes6Heading_TurnToward
                    r.u64(s0, r(v0) & 0xFFFF);
                    a0p();
                    r.u64(a1, r(s0));
                    r.s32(a2, kDeg45);
                    r.s32(a3, kDist2m);
                    PES6_CALL(0x952420, 0x94F9F0); // Pes6Ai_IsConeClear
                    if (r(v0))
                    {
                        PES6_BACK(0x94F9F8, 0x94E068);
                        return stageThreePredicted();
                    }
                    ldH(a0, kRunBearing);
                    ldH(a1, kTargetBearing);
                    r.s32(a2, kDeg67);
                    PES6_CALL(0x9B32D0, 0x94FA08); // Pes6Heading_TurnToward
                    r.u64(s0, r(v0) & 0xFFFF);
                    PES6_BACK(0x94FA10, 0x94E068);
                }
                return stageThreePredicted();
            }

            // 0x94E068: where the carrier will be across the pitch in 16 ticks (z + 16 * velocity); inside 18.2 m the
            // decision of 0x94E15C follows at once. Beyond it, when the other side's first man (s3) is in front (within
            // 22.5 degrees of the body) and between 3 and 4.4 m away, and the heading is more than 56 degrees off the
            // target... the heading is replaced by his bearing to the point (x, 0) when that is cheap (octant byte < 76).
            Flow stageThreePredicted()
            {
                c->f[1] = floatOf(kPosZ);
                r.s32(v0, kFSixteen);
                c->f[3] = floatOf(kVelZ);
                toFpu(0, 0);
                toFpu(2, r.u32(v0));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kFAcross18m);
                toFpu(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return stageThreeDecide();
                ldHAt(a1, r.u32(s3) + 38);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94E0A8); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUnder22);
                if (!r(at))
                    return stageThreeDecide();
                ldH(a1, kTargetBearing);
                r.u64(a0, r(s0));
                PES6_CALL(0x9B3070, 0x94E0C4); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo56);
                if (r(at))
                    return stageThreeDecide();
                r.u64(v1, g.read<uint8_t>(r.u32(s3)));
                r.s32(v0, kDist3m);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v1, r.u32(v1) + r.u32(s2));
                ldWAt(v1, r.u32(v1) + kDistance2ByPlayer);
                r.u64(v0, r(v1) < r(v0));
                if (r(v0))
                    return stageThreeDecide();
                r.s32(at, kDist4_4m);
                r.u64(at, r(v1) < r(at));
                if (!r(at))
                    return stageThreeDecide();
                c->f[12] = floatOf(kPosX);
                toFpu(13, 0);
                a0p();
                PES6_CALL(0x9B3480, 0x94E118); // Pes6Player_AngleTo(p, x, 0)
                r.u64(s3, r(v0) & 0xFFFF);
                r.u64(a0, r(s1));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B3070, 0x94E128); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder135);
                if (r(v0))
                    return stageThreeDecide();
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x94E140); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 76);
                if (!r(at))
                    return stageThreeDecide();
                r.u64(s0, r(s3) & 0xFFFF);
                return stageThreeDecide();
            }

            // 0x94E15C: the side's block flag with no heading (0xFFFF) makes v0 = 1; else with the ball owner set the
            // phase-5 test of 0x94FA18 gives v0 (0 / 1), otherwise v0 = 0. Then 0x94E1A4.
            Flow stageThreeDecide()
            {
                ldB(v1, kSide);
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                {
                    r.u64(v1, r(s0) & 0xFFFF);
                    r.u64(v0, kNoHeading);
                    if (r(v1) == r(v0))
                    {
                        r.u64(v0, 1);
                        return stageThreeJoin();
                    }
                }
                gB(v0, kBallOwner);
                if (r(v0))
                    return stageThreeOwnerBranch();
                r.u64(v0, 0);
                return stageThreeJoin();
            }

            // 0x94FA18: with the ball owner set: in phase 5, a carrier at least 9.2 m wide whose target is 67.5 degrees
            // or more from the heading, with the body within 45 degrees of the aim and the heading 90 degrees or more
            // from the aim, gets v0 = 1, anything else v0 = 0 (each outcome is a jump back to 0x94E1A4).
            Flow stageThreeOwnerBranch()
            {
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94FA18); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) != r(v0))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x94FA5C, 0x94E1A4);
                    return stageThreeJoin();
                }
                if (absBelow(kPosZ, kFAcross9m))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x94FA54, 0x94E1A4);
                    return stageThreeJoin();
                }
                ldH(a0, kTargetBearing);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94FA68); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUnder67);
                if (r(at))
                    return stageThreeOwnerNo();
                ldH(a1, kAimHeading);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94FA8C); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo45);
                if (!r(at))
                {
                    PES6_BACK(0x94FA9C, 0x94FA80);
                    return stageThreeOwnerNo();
                }
                ldH(a1, kAimHeading);
                r.u64(a0, r(s0));
                PES6_CALL(0x9B3070, 0x94FAA8); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder90);
                if (r(v0))
                {
                    PES6_BACK(0x94FAB8, 0x94FA80);
                    return stageThreeOwnerNo();
                }
                r.u64(v0, 1);
                PES6_BACK(0x94FAC0, 0x94E1A4);
                return stageThreeJoin();
            }

            // 0x94FA80: v0 = 0 and back to 0x94E1A4 (the "no" outcome, shared by three tests above)
            Flow stageThreeOwnerNo()
            {
                r.u64(v0, 0);
                PES6_BACK(0x94FA80, 0x94E1A4);
                return stageThreeJoin();
            }

            // 0x94E1A4: v0 set by the decision above. v0 != 0 sends him to stage 8 (96-frame timer). Otherwise, with the
            // stage timer out, the first man of the other side is looked at: when he is free to act (0xA1B990 = 0), the
            // carrier is in the middle of the pitch (|z| < 20.2 m), phase 2 or more, the push flag is set, his body is
            // within 45 degrees of the aim and the heading is turned from the aim, the opponents in a cone along the aim
            // are counted (0x990590): exactly one sends him to stage 9 (the take-on stage); with none or several the
            // heading must be within 90 degrees of the target for stage 9 too. Every other way goes on at 0x94E32C.
            Flow stageThreeJoin()
            {
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 8);
                    PES6_CALL(0x960F50, 0x94FACC); // stage 8
                    r.s32(a0, 96);
                    PES6_CALL(0x2AE670, 0x94FAD4); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                ldW(v0, kStageTimer);
                if (r(v0))
                    return stageThreeMateRequest();
                ldB(a0, kSide);
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.u64(a0, r(a0) ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                slotOfId(v1, v0, a0);
                r.s32(v1, ((r.u32(a0) << 3) + r.u32(a0)) << 6);
                r.s32(v0, kPlayerRecords);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xA1B990, 0x94E20C); // Pes6Player_IsChaseRestricted(first man of the other side)
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                    return stageThreeSideCheck();
                if (!absBelow(kPosZ, kFAcross20m))
                    return stageThreeSideCheck();
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94E244); // Pes6Match_GetTeamPhase
                r.u64(v0, r(v0) & 0xFF);
                r.u64(v0, r.s(v0) < 2);
                if (r(v0))
                    return stageThreeSideCheck();
                ldB(v1, kSide);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                    return stageThreeSideCheck();
                ldH(a1, kAimHeading);
                ldH(a0, kBodyHeading);
                PES6_CALL(0x9B3070, 0x94E278); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUnder45);
                if (!r(at))
                    return stageThreeSideCheck();
                ldH(a0, kAimHeading);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94E294); // Pes6Heading_Distance
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v1) < kUnder45);
                if (r(v0))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x94FAE4, 0x94E2C4);
                }
                else
                {
                    r.u64(at, r.s(v1) < kUnder90);
                    r.u64(v0, r(at) ? 4096 : 6144);
                }
                // 0x94E2C4: opponents in a cone around the aim (width 4096 or 6144 + 10240 as the angle, 10 m)
                ldH(a1, kAimHeading);
                r.u64(v0, r(v0) & 0xFFFF);
                r.s32(v0, r.u32(v0) + 10240);
                a0p();
                r.u64(a2, r(v0) & 0xFFFF);
                r.s32(a3, kDist10m);
                r.s32(t0, 1);
                PES6_CALL(0x990590, 0x94E2DC); // Pes6Ai_CountMatesInCone(p, aim, width, kDist10m, opponents)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                {
                    a0p();
                    r.s32(a1, 9);
                    PES6_CALL(0x960F50, 0x94FAF0); // stage 9
                    gB(v1, kTimerLong);
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v1));
                    return Flow::Leave;
                }
                ldH(a0, kTargetBearing);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94E2F8); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < kUnder90);
                if (r(v0))
                    return stageThreeSideCheck();
                a0p();
                r.s32(a1, 9);
                PES6_CALL(0x960F50, 0x94E314); // stage 9
                gB(v1, kTimerLong);
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v1));
                return Flow::Leave;
            }

            // 0x94E32C: with the push flag clear and the side's block flag set the stage goes back to 1 (48 frames);
            // else the stage-3 request ladder of 0x94E378.
            Flow stageThreeSideCheck()
            {
                ldB(v1, kSide);
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                {
                    r.s32(v0, kSideBlockFlag + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        a0p();
                        r.s32(a1, 1);
                        PES6_CALL(0x960F50, 0x94E360); // game
                        r.s32(a0, 48);
                        PES6_CALL(0x2AE670, 0x94E368); // Pes6Time_FramesToTicks
                        g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                        return Flow::Leave;
                    }
                }
                return stageThreeMateRequest();
            }

            // 0x94E378: the request test 0x9682D0 posts kind 7; with a heading, the pressed-carrier release 0x9638E0 may
            // raise the side's flag 0xCB5392; then the final ladder: phase 2 or more, ball owner set, octant byte of
            // the heading 0 and the body within 45 degrees of it: an event record 7 and, in phase 5, the heading is
            // replaced by the target bearing turned toward it when that sector is cheap (cost < 60). Then the picker.
            Flow stageThreeMateRequest()
            {
                a0p();
                PES6_CALL(0x9682D0, 0x94E378); // Pes6Ai_CarrierForwardRequestTest
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x94FB0C); // game
                    r.u64(v1, r(s0) & 0xFFFF);
                    PES6_BACK(0x94FB14, 0x94E38C);
                }
                else
                    r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                    return requestPicker();
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x94E398); // game
                r.u64(v0, r(v0) & 0xFF);
                // The original compares the octant byte (at most 255) with 1875: always below, so the branch to 0x94FB1C
                // (a pass dice, then the aimed kick 0x949020 with power 35) never runs and is not written.
                r.u64(at, 1);
                a0p();
                r.u64(a1, r(s0));
                PES6_CALL(0x9638E0, 0x94E3B4); // Pes6Ai_PressedCarrierRelease(p, heading)
                if (r(v0))
                {
                    ldB(v1, kSide);
                    r.s32(v0, kSideFlag5392 + r.u32(v1));
                    r.s32(a0, 1);
                    g.write<uint8_t>(r.u32(v0), 1);
                    PES6_BACK(0x94FB68, 0x94E3C4);
                }
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 2);
                if (r(v0))
                    return requestPicker();
                gB(v0, kBallOwner);
                if (!r(v0))
                    return requestPicker();
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x94E3E8); // game
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                    return requestPicker();
                ldH(a0, kBodyHeading);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94E400); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo45);
                if (!r(at))
                    return requestPicker();
                a0p();
                r.s32(a1, 7);
                r.u64(a2, r(s0));
                PES6_CALL(0xC04990, 0x94E420); // Pes6Match_AllocEventRecord(p, 7, heading)
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94E428); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 5);
                if (r(v1) != r(v0))
                    return requestPicker();
                ldH(a0, kTargetBearing);
                r.u64(a1, r(s0));
                r.s32(a2, kDeg45);
                PES6_CALL(0x9B32D0, 0x94E448); // Pes6Heading_TurnToward
                r.u64(a0, r(v0));
                PES6_CALL(0x952A50, 0x94E450); // game
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 60);
                if (!r(at))
                    return requestPicker();
                ldH(a0, kTargetBearing);
                r.u64(a1, r(s0));
                r.s32(a2, kDeg45);
                PES6_CALL(0x9B32D0, 0x94E470); // Pes6Heading_TurnToward
                r.u64(s0, r(v0) & 0xFFFF);
                return requestPicker();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 9's heading (0x94E480): a carrier faster than 16 units per tick scans the side's direction lists three
            // times (3 entries, thresholds 0..2; the last scan's result stays); a heading less than 22.5 degrees from his
            // body takes stage 3 (64 frames); no heading asks the carry helper.
            Flow stageNineHeading()
            {
                ldW(v0, kSpeed);
                r.u64(at, r.s(v0) < kFastSpeed);
                if (!r(at))
                {
                    r.u64(s3, 0);
                    for (;;)
                    {
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        const bool zNonPositive = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                        ldB(v0, kSide);
                        if (!zNonPositive)
                        {
                            if (!r(v0))
                            {
                                scanArgs(kListBreakOutZPosSide0, 3, false, 0);
                                PES6_CALL(0x952FE0, 0x94E4D4); // game
                            }
                            else
                            {
                                scanArgs(kListBreakOutZPosSide1, 3, false, 0);
                                PES6_CALL(0x952FE0, 0x94E504); // game
                            }
                        }
                        else if (!r(v0))
                        {
                            scanArgs(kListBreakOutZNegSide0, 3, false, 0);
                            PES6_CALL(0x952FE0, 0x94E540); // game
                        }
                        else
                        {
                            scanArgs(kListBreakOutZNegSide1, 3, false, 0);
                            PES6_CALL(0x952FE0, 0x94E56C); // game
                        }
                        r.u64(s0, r(v0) & 0xFFFF);
                        r.s32(v0, r.u32(s3) + 1);
                        r.u64(s3, r(v0) & 0xFF);
                        r.u64(v0, r.s(s3) < 3);
                        if (!r(v0))
                            break;
                        PES6_BACK(0x94E584, 0x94E494);
                    }
                }
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    a0p();
                    PES6_CALL(0x94C850, 0x94FB70); // game
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(v0, kNoHeading);
                    if (r(v1) == r(v0))
                    {
                        a0p();
                        r.u64(a1, 0);
                        PES6_CALL(0x960F50, 0x94FBB4); // game
                        return Flow::Leave;
                    }
                    ldB(v1, kSide);
                    r.s32(v0, kSideSavedHeading);
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    ldHAt(a1, r.u32(v0));
                    a0p();
                    PES6_CALL(0x9511D0, 0x94FBA0); // game
                    r.u64(s0, r(v0) & 0xFFFF);
                    PES6_BACK(0x94FBA8, 0x94E5A0);
                }
                ldH(a0, kBodyHeading);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94E5A4); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUnder22);
                if (!r(at))
                    return requestPicker();
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0x960F50, 0x94E5C0); // stage 3
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x94E5C8); // Pes6Time_FramesToTicks
                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                return requestPicker();
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 8's heading (0x94E5D8): in phase 4, when the other side's first man is a special-action record 13 and
            // the cone toward the aim is clear, back to stage 6 (48 frames). Otherwise the direction lists of the OTHER
            // side are scanned (up to two passes), a missing heading is the aim reversed, and in phase 4 a heading less
            // than 90 degrees from the way back with the aim reversed close to it turns stage 6 on; else the steer.
            Flow stageEightHeading()
            {
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94E5D8); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    a0p();
                    PES6_CALL(0x9630A0, 0x94E5F0); // Pes6Player_ByteAt16IsKind3Or25
                    if (r(v0))
                    {
                        ldB(a0, kSide);
                        r.s32(v1, kFirstManBySide);
                        r.s32(v0, 255);
                        r.u64(a0, r(a0) ^ 1);
                        r.s32(a0, r.u32(a0) << 1);
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                        slotOfId(v1, v0, a0);
                        r.s32(v0, r.u32(a0) << 3);
                        r.s32(a0, r.u32(v0) + r.u32(a0));
                        r.s32(v1, kPlayerRecords);
                        r.s32(a0, r.u32(a0) << 6);
                        r.s32(v0, 13);
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.u64(v1, g.read<uint8_t>(r.u32(v1) + 22));
                        if (r(v1) == r(v0))
                        {
                            ldH(a1, kAimHeading);
                            a0p();
                            r.s32(a2, kDeg67);
                            r.s32(a3, kDist6m);
                            PES6_CALL(0x952420, 0x94E674); // Pes6Ai_IsConeClear
                            if (r(v0))
                            {
                                a0p();
                                r.s32(a1, 6);
                                PES6_CALL(0x960F50, 0x94E688); // stage 6
                                r.s32(a0, 48);
                                PES6_CALL(0x2AE670, 0x94E690); // Pes6Time_FramesToTicks
                                g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                                return Flow::Leave;
                            }
                        }
                    }
                }
                r.u64(s3, 0);
                for (;;)
                {
                    bool scan = true;
                    r.u64(v0, r(s3) & 0xFF);
                    if (!r(v0))
                    {
                        // the first pass is skipped in phase 4
                        ldB(a0, kId);
                        PES6_CALL(0x98ED30, 0x94FBC4); // Pes6Match_GetTeamPhase
                        r.u64(v1, r(v0) & 0xFF);
                        r.s32(v0, 4);
                        if (r(v1) == r(v0))
                        {
                            PES6_BACK(0x94FBD4, 0x94E7A0);
                            scan = false;
                        }
                        else
                            PES6_BACK(0x94FBDC, 0x94E6B0);
                    }
                    if (scan)
                    {
                        c->f[1] = floatOf(kPosZ);
                        toFpu(0, 0);
                        const bool zNonPositive = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                        ldB(v0, kSide);
                        if (!zNonPositive)
                        {
                            if (!r(v0))
                            {
                                scanArgs(kListBreakOutZPosSide1, 3, false, 0);
                                PES6_CALL(0x952FE0, 0x94E6F0); // game
                            }
                            else
                            {
                                scanArgs(kListBreakOutZPosSide0, 3, false, 0);
                                PES6_CALL(0x952FE0, 0x94E71C); // game
                            }
                        }
                        else if (!r(v0))
                        {
                            scanArgs(kListBreakOutZNegSide1, 3, false, 0);
                            PES6_CALL(0x952FE0, 0x94E758); // game
                        }
                        else
                        {
                            scanArgs(kListBreakOutZNegSide0, 3, false, 0);
                            PES6_CALL(0x952FE0, 0x94E784); // game
                        }
                        r.u64(s0, r(v0) & 0xFFFF);
                        r.u64(v1, r(s0) & 0xFFFF);
                        r.u64(v0, kNoHeading);
                        if (r(v1) != r(v0))
                            break;
                    }
                    r.s32(v0, r.u32(s3) + 1);
                    r.u64(s3, r(v0) & 0xFF);
                    r.u64(v0, r.s(s3) < 2);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x94E7AC, 0x94E6A4);
                }
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(v1) == r(v0))
                {
                    ldH(v0, kAimHeading);
                    r.s32(v0, r.u32(v0) + 0x8000);
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                ldB(a0, kId);
                PES6_CALL(0x98ED30, 0x94E7D8); // Pes6Match_GetTeamPhase
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                bool steer = r(v1) != r(v0);
                if (!steer)
                {
                    c->f[12] = floatOf(kPosX);
                    toFpu(13, 0);
                    a0p();
                    PES6_CALL(0x9B3480, 0x94E7F8); // Pes6Player_AngleTo
                    r.u64(a0, r(s1));
                    r.u64(a1, r(v0));
                    PES6_CALL(0x9B3070, 0x94E804); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder56);
                    steer = !r(at);
                }
                if (!steer)
                {
                    ldH(v0, kAimHeading);
                    r.u64(a0, r(s0));
                    r.s32(v0, r.u32(v0) + 0x8000);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B3070, 0x94E82C); // Pes6Heading_Distance
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kUnder22);
                    steer = !r(at);
                }
                if (!steer)
                {
                    a0p();
                    r.s32(a1, 6);
                    PES6_CALL(0x960F50, 0x94E848); // game
                    r.s32(a0, 48);
                    PES6_CALL(0x2AE670, 0x94E850); // Pes6Time_FramesToTicks
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    return Flow::Leave;
                }
                a0p();
                r.u64(a1, r(s0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x94FBF0); // Pes6Player_WriteCodeEntry (steer)
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // 0x94FC14: the picker did not act on the heading s0: the shot or cross check 0x95BB00(p, heading) may
            // start a kick request (done). Otherwise, with a heading and the ball owner set, "get rid of it" tests
            // (0x964DA0 below phase 3, 0x964E20 from phase 3) can post an event record 6; then the tail.
            Flow shotOrCrossCheck()
            {
                a0p();
                r.u64(a1, r(s0));
                PES6_CALL(0x95BB00, 0x94FC18); // Pes6Ai_CarrierShotOrCrossCheck(p, heading)
                if (r(v0))
                    return Flow::Leave;
                r.u64(s4, r(s0) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(s4) == r(v0))
                    return carryDecision();
                gB(v0, kBallOwner);
                if (!r(v0))
                    return carryDecision();
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 3);
                if (r(v0))
                {
                    a0p();
                    r.u64(a1, r(s0));
                    PES6_CALL(0x964DA0, 0x94FCA0); // Pes6Player_FarFromTargetOutsideZone
                    if (r(v0))
                    {
                        PES6_BACK(0x94FCA8, 0x94FC84);
                        return postGetRidEvent();
                    }
                    PES6_BACK(0x94FCB0, 0x94FC5C);
                }
                gB(v0, kPhase);
                r.u64(v0, r.s(v0) < 3);
                if (r(v0))
                    return carryDecision();
                a0p();
                r.u64(a1, r(s0));
                PES6_CALL(0x964E20, 0x94FC74); // Pes6Ai_CarrierMustReleaseNow
                if (!r(v0))
                    return carryDecision();
                return postGetRidEvent();
            }

            // 0x94FC84: event record 6 (get rid of the ball), the tick is over
            Flow postGetRidEvent()
            {
                a0p();
                r.s32(a1, 6);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x94FC8C); // Pes6Match_FindOrAddEventRecord(p, 6, 255)
                return Flow::Leave;
            }

            // 0x94FCB8: the carry decision. Opponents in the 45 degree cone along the target (up to its distance): fewer
            // than 3 rolls a die (his +0x81 rescaled) for a take-on kick request (kind 3) when he is in the middle across
            // the pitch and the 33.75 degree cone along his aim, 6 m, is blocked. Then the tail.
            Flow carryDecision()
            {
                ldH(a1, kTargetBearing);
                a0p();
                ldW(a3, kTargetDistance2);
                r.s32(a2, kDeg45);
                r.s32(t0, 1);
                PES6_CALL(0x990590, 0x94FCC8); // Pes6Ai_CountMatesInCone(p, target bearing, 45 deg, dist2, opponents)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 3);
                if (!r(at))
                    return carryTailStart();
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x94FF14); // Pes6Random_Below(100)
                r.u64(s3, r(v0));
                squadAttribute(129, 40);
                PES6_CALL(0x288670, 0x94FF68); // Pes6Attribute_Rescale
                r.u64(at, r.s(v0) < r.s(s3));
                if (!r(at))
                {
                    PES6_BACK(0x94FF74, 0x94FCE0);
                    return carryTailStart();
                }
                if (!absBelow(kPosZ, kFAcross20m))
                {
                    PES6_BACK(0x94FF98, 0x94FCE0);
                    return carryTailStart();
                }
                ldH(a1, kAimHeading);
                a0p();
                r.s32(a2, 6144);
                r.s32(a3, kDist5m);
                PES6_CALL(0x952420, 0x94FFAC); // Pes6Ai_IsConeClear
                if (r(v0))
                {
                    PES6_BACK(0x94FFB4, 0x94FCE0);
                    return carryTailStart();
                }
                ldH(a2, kTargetBearing);
                a0p();
                r.s32(a1, 3);
                PES6_CALL(0xC04F80, 0x94FFC4); // Pes6Ai_PostKickRequest(p, 3, target bearing)
                r.u64(v0, kNoHeading);
                PES6_BACK(0x94FFCC, 0x94FCE4);
                return carryNoHeadingEvent();
            }

            // 0x94FCE0: v0 = "no heading" marker for the comparisons with s4 that follow
            Flow carryTailStart()
            {
                r.u64(v0, kNoHeading);
                return carryNoHeadingEvent();
            }

            // 0x94FCE4: with no heading (s4 = 0xFFFF) the request test 0xC0A040 may post an event record 5 (254)
            Flow carryNoHeadingEvent()
            {
                if (r(s4) == r(v0))
                {
                    a0p();
                    PES6_CALL(0xC0A040, 0x94FFD4); // Pes6Ai_CarrierRequestPending
                    if (!r(v0))
                    {
                        PES6_BACK(0x94FFDC, 0x94FCEC);
                        return carryNoHeadingBuckets();
                    }
                    a0p();
                    r.s32(a1, 5);
                    r.s32(a2, 254);
                    PES6_CALL(0xC04830, 0x94FFEC); // game
                    r.u64(v0, kNoHeading);
                    PES6_BACK(0x94FFF4, 0x94FCF0);
                    return carryScanOrAim();
                }
                return carryNoHeadingBuckets();
            }

            // 0x94FCEC: the same marker again, then 0x94FCF0
            Flow carryNoHeadingBuckets()
            {
                r.u64(v0, kNoHeading);
                return carryScanOrAim();
            }

            // 0x94FCF0: still no heading: the bucket scan 0x952760 gives one (then 0x94FE08)
            Flow carryScanOrAim()
            {
                if (r(s4) == r(v0))
                {
                    a0p();
                    PES6_CALL(0x952760, 0x950014); // Pes6Ai_ScanBucketsForBestDistance
                    r.u64(s0, r(v0) & 0xFFFF);
                    PES6_BACK(0x95001C, 0x94FE08);
                    return carryTurn();
                }
                return carryForwardAim();
            }

            // 0x94FCF8: a carrier beyond 36.1 m along x in phase 2+ with a position code, whose heading has a free
            // octant (byte 0) and is within 45 degrees of the body, may turn: the heading becomes the target bearing
            // turned toward it (<= 45 degrees); when its sector costs 50 or more, event record 7 and the side's carry
            // flag cleared. Then the release test.
            Flow carryForwardAim()
            {
                gB(v1, kBallOwner);
                uint64_t take = 0;
                if (r(v1))
                {
                    if (absBelow(kPosX, kFAlong36m, true))
                    {
                        gB(v0, kPhase);
                        r.u64(v0, r.s(v0) < 2);
                        bool ok = !r(v0);
                        if (ok)
                        {
                            ldB(v0, kPositionCode);
                            ok = r(v0) != 0;
                        }
                        if (ok)
                        {
                            r.u64(a0, r(s0));
                            PES6_CALL(0x952A50, 0x94FD5C); // game
                            r.u64(v0, r(v0) & 0xFF);
                            ok = !(int32_t(r.u32(v0)) > 0); // bgtz looks at the low 32 bits
                        }
                        if (ok)
                        {
                            ldH(a0, kBodyHeading);
                            r.u64(a1, r(s0));
                            PES6_CALL(0x9B3070, 0x94FD74); // Pes6Heading_Distance
                            r.u64(v0, r(v0) & 0xFFFF);
                            r.u64(at, r.s(v0) < kUpTo45);
                            ok = r(at) != 0;
                        }
                        take = ok ? 1 : 0;
                        r.u64(v0, take);
                    }
                    else
                        r.u64(v0, 0);
                }
                else
                    r.u64(v0, 0);
                if (r(v0))
                {
                    ldH(a0, kTargetBearing);
                    r.u64(a1, r(s0));
                    r.s32(a2, kDeg45);
                    PES6_CALL(0x9B32D0, 0x94FDA8); // Pes6Heading_TurnToward
                    r.u64(s3, r(v0) & 0xFFFF);
                    r.u64(a0, r(s3));
                    PES6_CALL(0x952A50, 0x94FDB4); // game
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 50);
                    if (!r(at))
                    {
                        a0p();
                        r.s32(a1, 7);
                        r.u64(a2, r(s0));
                        PES6_CALL(0xC04990, 0x950004); // Pes6Match_AllocEventRecord(p, 7, heading)
                        a0p();
                        PES6_BACK(0x95000C, 0x94FDE8);
                        return carryRelease();
                    }
                    ldB(v1, kSide);
                    r.s32(v0, kSideCarryFlag + r.u32(v1));
                    r.u64(s0, r(s3) & 0xFFFF);
                    g.write<uint8_t>(r.u32(v0), 0);
                }
                a0p();
                return carryRelease();
            }

            // 0x94FDE8: the release test 0x964E20(p, heading): an event record 6 (get rid of it); then 0x94FE08
            Flow carryRelease()
            {
                r.u64(a1, r(s0));
                PES6_CALL(0x964E20, 0x94FDE8); // Pes6Ai_CarrierMustReleaseNow
                if (r(v0))
                {
                    a0p();
                    r.s32(a1, 6);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x94FE00); // game
                }
                return carryTurn();
            }

            // 0x94FE08: a heading 112..157 degrees from the sector s1 is turned to at most 90 degrees from s1 and kept
            // when its octant byte does not cost more than the old one's; then the touch counter, the request lookup
            // and the steer.
            Flow carryTurn()
            {
                r.u64(a0, r(s1));
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94FE0C); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo112);
                if (!r(at))
                {
                    r.u64(at, r.s(v0) < kUnder157);
                    if (r(at))
                    {
                        r.u64(a0, r(s0));
                        r.u64(a1, r(s1));
                        r.s32(a2, kDeg90);
                        PES6_CALL(0x9B32D0, 0x94FE38); // Pes6Heading_TurnToward
                        r.u64(s3, r(v0) & 0xFFFF);
                        r.u64(a0, r(s0));
                        PES6_CALL(0x952A50, 0x94FE44); // game
                        r.u64(s4, r(v0) & 0xFF);
                        r.u64(a0, r(s3));
                        PES6_CALL(0x952A50, 0x94FE50); // game
                        r.u64(v0, r(v0) & 0xFF);
                        r.u64(v0, r.s(s4) < r.s(v0));
                        if (!r(v0))
                            r.u64(s0, r(s3) & 0xFFFF);
                    }
                }
                // 0x94FE6C: a heading more than 33.75 degrees from the body pushes the stage countdown forward to at
                // least 4 frames
                ldH(a0, kBodyHeading);
                r.u64(a1, r(s0));
                PES6_CALL(0x9B3070, 0x94FE70); // Pes6Heading_Distance
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kUpTo34);
                if (!r(at))
                {
                    ldW(s3, kStageCountdown);
                    r.s32(a0, 4);
                    PES6_CALL(0x2AE670, 0x94FE8C); // Pes6Time_FramesToTicks
                    r.u64(at, r.s(v0) < r.s(s3));
                    if (!r(at))
                    {
                        r.s32(a0, 4);
                        PES6_CALL(0x2AE670, 0x94FEA0); // Pes6Time_FramesToTicks
                        g.write<uint32_t>(carrier() + kStageCountdown, r.u32(v0));
                    }
                }
                a0p();
                PES6_CALL(0xC05130, 0x94FEAC); // Pes6Table_HasKeyByte
                if (r(v0))
                {
                    r.u64(a1, r(s1));
                    r.u64(a0, r(s0));
                    r.s32(a2, kDeg90);
                    PES6_CALL(0x9B32D0, 0x94FEC4); // Pes6Heading_TurnToward
                    r.u64(s1, r(v0) & 0xFFFF);
                    r.u64(a0, r(s1));
                    PES6_CALL(0x952A50, 0x94FED0); // game
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 99);
                    if (r(at))
                        r.u64(s0, r(s1) & 0xFFFF);
                }
                ldB(v1, kSide);
                r.s32(v0, kSideCarryFlag + r.u32(v1));
                r.u64(a1, r(s0));
                r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                a0p();
                PES6_CALL(0x96D0A0, 0x94FF04); // Pes6Player_WriteCodeEntry(p, heading, carry flag): the steer
                return Flow::Leave;
            }
        };

        // the code addresses the stage table may hold (the case labels of the original's jump)
        bool stageTableKnown(Guest &g)
        {
            static const uint32_t known[] = {0x94CFE0, 0x94CFFC, 0x94D0BC, 0x94D288, 0x94D530,
                                             0x94D574, 0x94D640, 0x94D6B0, 0x94D6F8, 0x94D724};
            for (uint32_t i = 0; i < 12; ++i)
            {
                const uint32_t target = g.read<uint32_t>(kStageJumpTable + 4 * i);
                bool ok = false;
                for (uint32_t k : known)
                    ok = ok || k == target;
                if (!ok)
                    return false;
            }
            return true;
        }

        // 0x94CD70. The carrier's tick of plan 1.
        Result carrierPlan1Tick(Guest &g)
        {
            if (!stageTableKnown(g))
                return Result::Declined;
            Frame frame{g, 128, 96, 5, 1};
            if (!frame.enter())
                return Result::Declined;
            Plan1Tick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x950040);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addPlan1Rewrites()
    {
        auto plan1 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p1x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan1("Pes6Ai_CarrierPlan1Tick", 0x94CD70, carrierPlan1Tick, 1u << v0);
    }
}
