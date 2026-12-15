// Pes6Player_UpdateRunningMotion, 0xAF8870 (game.ovl): the locomotion chooser of a running player.
//
// Callers (the AI roles, the keeper movement, the carrier) hand it the way they want to run and it decides, every
// tick, which run clip the player plays, how his body turns toward that way and how fast he goes
// (docs/GAME_ANIM_MAP.md):
//   a0 = the player (MatchPlayer), a1 = the heading he should run along (the aim), a2 = the bearing of the point he
//   runs to (the reference of the turn clips), a3 = the speed limit the caller allows, t0 = the distance to that
//   point (1/256 m: 288 = 1.1 m, 384 = 1.5 m).
//
// How it decides, in the order the code walks it:
//   1. A turn clip already under way (0xAFF630) takes over completely: nothing else happens.
//   2. Setup: the travel direction (+0x28) is turned toward the aim by at most 512 (2.8 degrees) = the steered
//      heading s3; the speed limit is capped by agility (6400 - 12 * agility) and lowered by the nearest opponent
//      (0xA9B270) = s1; s5 is the coarse (1/256 turn) angle between the bearing and the steered heading.
//   3. The clip he plays now (motion record +0x30) picks one small "keep going" rule, a method below per clip: the
//      body turns a step toward the clip's target heading (to the side the clip is mirrored), the speed is adjusted
//      and, when the clip has run its course or the aim moved too far, the follow-up clip is requested
//      (0x2084C0 / 0x208610) or the clip is "decided anew" (step 4). A clip that is not in the list is decided anew.
//   4. Decide: the angle s7 between the steered heading and the body picks the new clip.
//        - In a running turn (state +0x3C = 16 / 17) with a small angle at speed, a turn is started toward the aim
//          (0xA0CFA0 -> 0xAB5840) or the transition clip (182, 198, 554 or 692) is chosen and run through
//          0xAF71E0 / 0xAF8500.
//        - Otherwise, when the body already travels along his facing and he is fast, the same turn start is tried;
//          0xA09D00 may finish the tick; then the heading error picks the band:
//            135 degrees or more at walking speed: the reversal turn (clip 3), or at a creep the slow turn clips
//            108 / 107; any other error: the run bands: under 28 degrees and fast the transition (182 / 554 / 692),
//            slow a restart of the run clips 104 / 105 / 106 / 109 / 182; from 28 degrees up the current clip
//            decides between the run clips 103 / 105 / 107 / 108 / 109 / 110 and the hard turn 367 by the error and
//            the speed, the side (the mirror byte +0x2D of the record) following the aim.
// Headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees); speeds are 1/256 unit per tick.
//
// The function is resumable: every call goes through the table with its own original call site (PES6_CALL), every
// backward branch of the original that is taken is a PES6_BACK (32 cycles and a possible stop) with the label the
// original resumes from. Every register the original leaves (including the 128-bit upper halves the 64-bit setters
// keep, HI/LO, f0 / f1 and FCR31) is left as the original leaves it, because the callees save s-registers into their
// frames and the game's later code can see the scratch registers; so the register file is the working state, and the
// idioms the compiler repeated with different registers are methods that take the register numbers. The code was
// checked against the generated original with a standalone differential self-test (random players, mocked callees,
// stops at every checkpoint kind): registers (128 bit), HI/LO, FPU, FCR31, memory, the call sequence with all
// registers at each call, the cycles and the backward branches.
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
            // movn: the whole 128-bit register moves
            void copy128(int dst, int src) { SET_GPR_VEC(c, dst, GPR_VEC(c, src)); }
            // c.lt.s and friends: the FPU condition bit of FCR31
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
            // mult rs, rt (HI:LO = the 64-bit product, each half sign-extended) and the 3-operand form, which also
            // writes the low half to rd
            void mult(int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
            }
            void mult3(int rd, int rs, int rt)
            {
                const int64_t p = int64_t(int32_t(u32(rs))) * int64_t(int32_t(u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(p)));
                c->hi = uint64_t(int64_t(int32_t(p >> 32)));
                SET_GPR_S32(c, rd, int32_t(p));
            }
            void mfhi(int rd) { SET_GPR_U64(c, rd, c->hi); }
            // mtc1 / cvt.s.w on the FPU registers f0 / f1 (the only ones this function touches)
            void mtc1(int f, int gpr)
            {
                const uint32_t bits = u32(gpr);
                std::memcpy(&c->f[f], &bits, sizeof(bits));
            }
            void cvtSW(int f)
            {
                int32_t t;
                std::memcpy(&t, &c->f[f], sizeof(t));
                c->f[f] = FPU_CVT_S_W(t);
            }
        };

        // The 176-byte frame: ra at +144, s0..s8 below it (128 bit each), no float saves; the word at +160 is the
        // function's one local (a flag of the heading-error band).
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

        // Where the walk of the function goes next.
        enum class Flow
        {
            Next,    // nothing decided here: go on
            Leave,   // the function is over (the epilogue at 0xAFAF30)
            Decide,  // the clip is not kept: choose a clip anew (0xAF9A50)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the player (MatchPlayer, docs/GAME_PLAYERS.md) --------------------------------------------------------
        constexpr uint32_t kRecord = 0x04;        // -> the motion record of the clip he plays (below)
        constexpr uint32_t kSlot = 0x11;          // u8 squad slot
        constexpr uint32_t kTeam = 0x12;          // u8 0 home / 1 away
        constexpr uint32_t kSpeed = 0x1C;         // s32 his speed
        constexpr uint32_t kWantedSpeed = 0x20;   // s32 the speed the motion code works toward
        constexpr uint32_t kFacing = 0x26;        // u16 where the body faces
        constexpr uint32_t kMoveDir = 0x28;       // u16 the direction of travel
        constexpr uint32_t kRunHeading = 0x34;    // u16 the heading the clip he plays was started toward
        constexpr uint32_t kTurnHeading = 0x36;   // u16 the heading a turn clip turns toward
        constexpr uint32_t kTurnStep = 0x38;      // u16 how far the body turns per tick in that clip
        constexpr uint32_t kTurnState = 0x3C;     // u16 16 / 17 = in a running turn, 0 = not
        constexpr uint32_t kLockTicks = 0x3F;     // u8 ticks the clip is kept before the next change
        constexpr uint32_t kTurnPending = 0x41;   // u8 a pending turn request (cleared when the follow-up starts)
        constexpr uint32_t kLastDir = 0x42;       // u16 the travel direction the last clip was chosen for
        constexpr uint32_t kHalfWord58 = 0x58;    // s32 handed to the speed adjuster by clip 49
        constexpr uint32_t kAgility = 0x5C;       // u8 agility: lowers the speed limits (12 per point)
        constexpr uint32_t kStamina = 0x5E;       // u8 (read by clip 49's speed rule)
        constexpr uint32_t kOpponentBearing = 0x10C; // u16 bearing of the nearest opponent
        constexpr uint32_t kOpponentDist = 0x114; // u32 its distance

        // ---- the motion record (info, +0x04 of the player) and its clip descriptor ------------------------------------
        constexpr uint32_t kRecDescriptor = 0x04; // -> the descriptor of the clip: +1, +3 frame windows, +0x0A start speed
        constexpr uint32_t kRecStep = 0x28;       // float the clip's frame step per tick
        constexpr uint32_t kRecMirror = 0x2D;     // u8 1 = the clip is played mirrored (turning left)
        constexpr uint32_t kRecMotion = 0x30;     // u16 the clip id
        constexpr uint32_t kRecFrame = 0x38;      // float the clip's current frame

        // ---- globals -------------------------------------------------------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980; // + 26880 * team + 840 * slot: squad record, attribute byte +0x6F
        constexpr uint32_t kTicks4 = 0x5926E0;     // u8 frames-to-ticks table entry for 4 frames
        constexpr uint32_t kTicks8 = 0x5926E4;     // u8 ... for 8 frames
        constexpr int32_t kMotionBankPtr = -32420; // gp-relative: the motion bank (float 0 = the tick's frame step)
        constexpr int32_t kBallPtr = -32252;       // gp-relative: the ball (+0x50 speed, +0x58 direction)
        constexpr uint32_t kBallSpeed = 0x50;
        constexpr uint32_t kBallDirection = 0x58;
        constexpr uint32_t kBallHeight = 0x7FC;    // float the ball's height at the start of its path (negative = up)

        // ---- clips ---------------------------------------------------------------------------------------------------
        constexpr uint32_t kReverseTurn = 3;       // the turn-around clip at walking speed
        constexpr uint32_t kRun103 = 103, kRun104 = 104, kRun105 = 105, kRun106 = 106, kRun107 = 107, kRun108 = 108,
                           kRun109 = 109, kRun110 = 110;
        constexpr uint32_t kTurn182 = 182, kTurn191 = 191, kTurn198 = 198, kTurn199 = 199, kTurn367 = 367;
        constexpr uint32_t kBrake692 = 692, kTurn554 = 554;
        constexpr uint32_t kClip17 = 17;           // the clip clip 49 ends in
        constexpr uint32_t kTurnStateRight = 17, kTurnStateLeft = 16; // +0x3C: in a running turn

        // ---- headings and bands ----------------------------------------------------------------------------------------
        constexpr uint32_t kHalfTurn = 0x8001;        // "((aim - from) & 0xFFFF) < 0x8001" = the aim is on the left side
        constexpr uint32_t kFullTurnBias = 0x10000;
        constexpr uint32_t kBand28 = 5120;            // 28.1 degrees
        constexpr uint32_t kBand45 = 8193;            // <= 45 degrees
        constexpr uint32_t kBand67 = 12289;           // <= 67.5 degrees
        constexpr uint32_t kBand117 = 21249;          // <= 116.7 degrees
        constexpr uint32_t kBand135 = 24576;          // 135 degrees
        constexpr uint32_t kBand157 = 28672;          // 157.5 degrees
        constexpr uint32_t kFullSpeedLimit = 6400;    // 1.0 step unit: the cap of the requested speed

        struct RunningMotion
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            uint32_t p = 0; // s4, the player (never changes)

            explicit RunningMotion(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            // ---- memory --------------------------------------------------------------------------------------------
            uint32_t rd32(uint32_t a) const { return g.read<uint32_t>(a); }
            uint32_t rd16(uint32_t a) const { return g.read<uint16_t>(a); }
            uint32_t rd8(uint32_t a) const { return g.read<uint8_t>(a); }
            float rdF(uint32_t a) const { return g.read<float>(a); }
            void wr32(uint32_t a, uint32_t v) { g.write<uint32_t>(a, v); }
            void wr16(uint32_t a, uint32_t v) { g.write<uint16_t>(a, uint16_t(v)); }
            void wr8(uint32_t a, uint32_t v) { g.write<uint8_t>(a, uint8_t(v)); }
            void wrF(uint32_t a, float v) { g.write<float>(a, v); }

            // lw reg, 4(s4): the motion record
            void loadRecord(int reg) { r.s32(reg, rd32(p + kRecord)); }
            // lui reg, K; mtc1 reg, f0 (K is the bit pattern of a float constant)
            void constF0(int reg, uint32_t bits)
            {
                r.s32(reg, bits);
                r.mtc1(0, reg);
            }
            // f1 = the clip's frame (lwc1 f1, 0x38(rec))
            void loadFrameF1(uint32_t rec) { c->f[1] = rdF(rec + kRecFrame); }

            // the stack pointer of this function's frame (the local flag lives at sp + 160)
            uint32_t sp() const { return r.u32(spr); }

            // ---- idioms the compiler repeated with different registers -------------------------------------------------

            // facing +/-= (the clip is mirrored ? -rate : +rate), as the original builds it: v1 = +-1 (movn copies the
            // whole register), v1 = low 32 bits of rate * v1 (also in HI:LO), then the low 16 bits applied to the
            // facing. rateReg holds the rate (s0, or a1 in clip 108); `subtract` is the original's subu.
            void turnFacingByRate(int rateReg, bool subtract)
            {
                loadRecord(a0);
                r.s32(v1, 1);
                r.s32(v0, uint32_t(-1));
                r.u64(a0, rd8(r.u32(a0) + kRecMirror));
                if (r(a0))
                    r.copy128(v1, v0);
                r.mult3(v1, rateReg, v1);
                r.u64(v0, rd16(p + kFacing));
                r.u64(v1, r(v1) & 0xFFFF);
                r.s32(v0, subtract ? r.u32(v0) - r.u32(v1) : r.u32(v0) + r.u32(v1));
                wr16(p + kFacing, r.u32(v0));
            }

            // The turn the quick clips share (183 / 188 / 193 / 19 / 3 / 105 / 104 / 107): the distance from the facing to
            // the clip's target heading (`targetOffset`, read from the player) is taken (0x9B3070); when the turn step
            // reaches it the facing is set to the target (and that arrival is a checkpoint, the original jumps back
            // to the code after the step), otherwise the facing turns by the step to the side the clip is mirrored
            // (turnFacingByRate: added, or subtracted). Leaves s0 = the step and v0 / at / a0 / a1 as the original.
            Flow turnFacingTowardTarget(uint32_t targetOffset, bool subtract, uint32_t distanceSite, uint32_t backSite,
                                        uint32_t backLabel)
            {
                r.u64(a1, rd16(p + targetOffset));
                r.u64(s0, rd16(p + kTurnStep));
                r.u64(a0, rd16(p + kFacing));
                PES6_CALL(0x9B3070, distanceSite); // Pes6Heading_Distance(facing, target)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(s0) < r.s(v0));
                if (!r(at))
                {
                    r.u64(v0, rd16(p + targetOffset));
                    wr16(p + kFacing, r.u32(v0));
                    PES6_BACK(backSite, backLabel);
                }
                else
                    turnFacingByRate(s0, subtract);
                return Flow::Next;
            }

            // ---------------------------------------------------------------------------------------------------------
            // The run.
            // ---------------------------------------------------------------------------------------------------------

            Flow run()
            {
                r.u64(s6, r(t0));
                r.u64(s4, r(a0));
                r.u64(s3, r(a1));
                r.u64(s2, r(a2));
                r.u64(a2, r(s6));
                r.u64(s0, r(a3));
                p = r.u32(s4);

                // 1. a turn clip that is already under way is continued by 0xAFF630: then there is nothing to decide
                PES6_CALL(0xAFF630, 0xAF88B0); // Pes6Player_ContinueTurnMotion(p, aim, distance, speed limit)
                if (r(v0))
                    return Flow::Leave;

                // 2. setup. s3 = the travel direction turned toward the aim by at most 2.8 degrees
                r.u64(a0, rd16(p + kMoveDir));
                r.u64(a1, r(s3));
                r.s32(a2, 512);
                PES6_CALL(0x9B32D0, 0xAF88C8); // Pes6Heading_TurnToward(travel direction, aim, 512)
                r.u64(s3, r(v0) & 0xFFFF);
                // s0 = min(speed limit, 6400 - 12 * agility)
                r.u64(a0, r(s0));
                r.u64(a1, rd8(p + kAgility));
                r.s32(v0, kFullSpeedLimit);
                r.s32(v1, 12 * r.u32(a1));
                r.s32(a1, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xA13E50, 0xAF88EC); // Pes6_MinS32
                r.u64(s0, r(v0));
                // s1 = that speed limited by the nearest opponent
                r.u64(a0, r(s4));
                r.u64(a1, r(s0));
                PES6_CALL(0xA9B270, 0xAF88FC); // Pes6Player_AdjustSpeedForOpponent(p, speed)
                r.u64(s1, r(v0));
                // s5 / s8 = the coarse angle between the bearing and the steered heading
                r.u64(a0, r(s2));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAF890C); // Pes6Heading_DistanceCoarse(bearing, steered)
                loadRecord(a0);
                r.u64(s5, r(v0) & 0xFFFF);
                r.s32(v1, kTurn182);
                r.u64(v0, rd16(r.u32(a0) + kRecMotion));
                r.u64(s8, r(s5));

                // 3. the clip he plays now
                Flow f = dispatchOnClip(r.u32(v0));
                if (f == Flow::Decide)
                    f = decide();
                return f;
            }

            // The compare chain of the original, in its order: each id loads itself into v1 and compares. The clips
            // 182 (a turn), the ball-control family 39 / 42 / 554 / 692 / 52 / 51, the run clips 108 .. 103, and the
            // locomotion clips 3 / 19 / 193 / 700 / 282 / 188 / 187 / 183, the turn family 197 .. 194 / 45 / 43,
            // 49, 24, 408 / 18, 36 and 763.
            Flow dispatchOnClip(uint32_t motion)
            {
                const auto is = [&](uint32_t id) {
                    r.s32(v1, id);
                    return motion == id;
                };
                if (is(182)) return turn182();
                if (is(39) || is(42) || is(554) || is(692) || is(52) || is(51)) return carrierTurnClips();
                if (is(108)) return run108();
                if (is(107)) return run107();
                if (is(110)) return run110();
                if (is(104)) return run104();
                if (is(367)) return turn367();
                if (is(105)) return run105();
                if (is(103)) return run103();
                if (is(109) || is(106)) return run109or106();
                if (is(3)) return reverse3();
                if (is(19)) return clip19();
                if (is(193)) return clip193();
                if (is(700)) return clip700();
                if (is(282)) return clip282();
                if (is(188)) return clip188();
                if (is(187)) return clip187();
                if (is(183)) return clip183();
                if (is(197) || is(196) || is(195) || is(194) || is(45) || is(43)) return directionalTurns();
                if (is(49)) return clip49();
                if (is(24)) return clip24();
                if (is(408) || is(18)) return clip408or18();
                if (is(36)) return clip36();
                if (is(763)) return clip763();
                r.u64(a1, rd16(p + kFacing)); // b 0xAF9A54, lhu a1 in its delay slot
                return Flow::Decide;
            }

            // ---------------------------------------------------------------------------------------------------------
            // Per clip. `Leave` = the original's `b 0xAFAF30`.
            // ---------------------------------------------------------------------------------------------------------

            // Clip 182, a turn: before the first window of the clip (the frame is below descriptor byte +1) the
            // start-of-turn code runs and the tick is over. Past it the coarse angle s8 is bent (18..22 counts as 23,
            // 80..84 as 79) and the clip is decided anew. (The original converts the window byte with an unsigned
            // branch that can never be taken for a byte: it is not reproduced.)
            Flow turn182()
            {
                r.s32(v0, rd32(r.u32(a0) + kRecDescriptor));
                r.u64(v0, rd8(r.u32(v0) + 1));
                r.mtc1(0, v0);
                c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v0)));
                c->f[0] = rdF(r.u32(a0) + kRecFrame);
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                    return startOfTurn182();
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(at, r.s(v0) < 23);
                if (r(at))
                {
                    r.u64(v0, r.s(v0) < 18);
                    if (!r(v0))
                        r.u64(s8, 23);
                }
                r.u64(v1, r(s8) & 0xFFFF);
                r.u64(v0, r.s(v1) < 80);
                if (!r(v0))
                {
                    r.u64(at, r.s(v1) < 85);
                    if (r(at))
                        r.u64(s8, 79);
                }
                return Flow::Decide;
            }

            // Clips 39 / 42 / 554 / 692 / 52 / 51 (turns and stops with the ball): a coarse angle of 23..26 counts as 22.
            Flow carrierTurnClips()
            {
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(at, r.s(v0) < 23);
                if (r(at))
                    return Flow::Decide;
                r.u64(at, r.s(v0) < 27);
                if (!r(at))
                    return Flow::Decide;
                r.u64(s8, 22);
                return Flow::Decide;
            }

            // Clip 763: commit it (blend length 8) and decide anew.
            Flow clip763()
            {
                r.s32(a1, 8);
                PES6_CALL(0x207390, 0xAF8AD8); // Pes6Anim_CommitMotion(rec, 8)
                return Flow::Decide;
            }

            // Clip 36: the start-up of a run: the action motion moves him (0x937180); inside the first two descriptor
            // windows he stays in it, afterwards the clip is decided anew.
            Flow clip36()
            {
                r.u64(a0, r(s4));
                PES6_CALL(0x937180, 0xAF8AE8); // Pes6Player_ApplyActionMotion
                loadRecord(a0);
                r.s32(v1, rd32(r.u32(a0) + kRecDescriptor));
                c->f[0] = rdF(r.u32(a0) + kRecFrame);
                r.u64(v1, rd8(r.u32(v1) + 3));
                r.s32(v1, r.u32(v1) << 1);
                r.mtc1(1, v1);
                r.cvtSW(1);
                if (!r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                    return Flow::Decide;
                return Flow::Leave;
            }

            // The speed decays: speed * 97 / 100 (clip 408 / 18) or speed * 96 / 100 (clip 24), with the compiler's
            // multiply by 0x51EB851F. `speedReg` holds the speed, the result lands in `res`, `tmp` is the work register.
            void decay(int speedReg, int tmp, int res, bool plusOne)
            {
                r.s32(tmp, r.u32(speedReg) << 1);
                r.s32(tmp, r.u32(tmp) + r.u32(speedReg));
                r.s32(tmp, r.u32(tmp) << 5);
                if (plusOne)
                    r.s32(tmp, r.u32(tmp) + r.u32(speedReg));
                r.s32(res, 0x51EB851F);
                r.mult(res, tmp);
                r.s32(tmp, r.u32(tmp) >> 31);
                r.mfhi(res);
                r.s32(res, uint32_t(int32_t(r.u32(res)) >> 5));
                r.s32(res, r.u32(res) + r.u32(tmp));
                wr32(p + kSpeed, r.u32(res));
            }

            // Clips 408 / 18: the body turns toward the aim by at most 3.5 degrees per tick (0x9B3220) and the
            // travel direction follows it. While he is faster than the limit s1 the speed decays by 3 %, otherwise
            // the limit is applied (0xAFB7C0). Once the clip's frame is 8 and the aim is within 22.5 degrees of the
            // travel direction (or the frame is still below 8) the clip ends with its follow-up when it is over.
            Flow clip408or18()
            {
                r.u64(a1, rd16(p + kFacing));
                r.u64(a0, r(s3));
                r.s32(a2, 640);
                PES6_CALL(0x9B3220, 0xAF8B2C); // Pes6Heading_TurnTowardRate(aim, facing, 640)
                wr16(p + kFacing, r.u32(v0));
                r.u64(v0, rd16(p + kFacing));
                wr16(p + kMoveDir, r.u32(v0));
                r.s32(a0, rd32(p + kSpeed));
                r.u64(at, r.s(s1) < r.s(a0));
                if (r(at))
                    decay(a0, v1, v0, true);
                else
                {
                    agilityCapOf(s1);
                    PES6_CALL(0xA13E50, 0xAF9C14); // Pes6_MinS32(limit, 6400 - 12 * agility)
                    r.u64(s1, r(v0));
                    r.u64(a0, r(s4));
                    r.u64(v0, rd8(p + kAgility));
                    r.u64(a1, r(s1));
                    r.s32(a2, r.u32(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0xAF9C2C); // Pes6Player_AdjustRunSpeed(p, limit, agility + 32)
                    loadRecord(v1);                // the delay slot of the branch back
                    PES6_BACK(0xAF9C34, 0xAF8B88);
                }
                loadRecord(v1);
                constF0(v0, 0x41000000); // 8.0
                loadFrameF1(r.u32(v1));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    // frame >= 8: is the aim already along the travel direction?
                    r.u64(a1, rd16(p + kMoveDir));
                    r.u64(a0, r(s3));
                    PES6_CALL(0x9B30B0, 0xAF8BA4); // Pes6Heading_DistanceCoarse(aim, travel)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 16);
                    if (!r(at))
                        return Flow::Decide;
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8BBC); // Pes6Anim_IsMotionAtStart(rec): the clip is over
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x208610, 0xAF9C3C); // the follow-up clip
                    PES6_BACK(0xAF9C44, 0xAF8BCC);
                }
                return Flow::Leave;
            }

            // a1 = 6400 - 12 * agility (the speed cap the agility byte lowers), a0 = `limitReg`; the caller calls
            // Pes6_MinS32. Leaves v0 = 6400, v1 = 12 * agility.
            void agilityCapOf(int limitReg)
            {
                r.u64(a1, rd8(p + kAgility));
                r.s32(v0, kFullSpeedLimit);
                r.u64(a0, r(limitReg));
                r.s32(v1, 12 * r.u32(a1));
                r.s32(a1, r.u32(v0) - r.u32(v1));
            }

            // Clip 24 (a stop with the ball): turn like 408 / 18; once its frame is past 14 and he is not faster
            // than the limit s1, the clip hands over to the brake clip 692 at the same progress (when the frame is
            // still young, or he is fast, that happens only when the clip is over). Then the speed decays by 3 %
            // when above the limit, otherwise the limit lowered by agility and the squad rating is applied.
            Flow clip24()
            {
                r.u64(a1, rd16(p + kFacing));
                r.u64(a0, r(s3));
                r.s32(a2, 640);
                PES6_CALL(0x9B3220, 0xAF8BDC);
                wr16(p + kFacing, r.u32(v0));
                constF0(v0, 0x41600000); // 14.0
                r.u64(v0, rd16(p + kFacing));
                wr16(p + kMoveDir, r.u32(v0));
                loadRecord(a0);
                c->f[1] = rdF(r.u32(a0) + kRecFrame);
                bool hold = r.compare(FPU_C_OLE_S(c->f[1], c->f[0])); // frame <= 14
                if (!hold)
                {
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(at, r.s(s1) < r.s(v0));
                    hold = r(at) != 0; // faster than the limit
                }
                bool handOver = true;
                if (hold)
                {
                    PES6_CALL(0x207D10, 0xAF9C4C);
                    if (!r(v0))
                    {
                        PES6_BACK(0xAF9C54, 0xAF8C34); // not over: no hand-over
                        handOver = false;
                    }
                    else
                        PES6_BACK(0xAF9C5C, 0xAF8C1C);
                }
                if (handOver)
                {
                    loadRecord(a0);
                    PES6_CALL(0x207920, 0xAF8C1C); // Pes6Anim_GetMotionProgress(rec)
                    loadRecord(a0);
                    r.u64(a2, r(v0) & 0xFFFF);
                    r.s32(a1, kBrake692);
                    PES6_CALL(0x209A00, 0xAF8C2C); // Pes6Anim_RequestMotion(rec, 692, progress)
                }
                r.s32(a1, rd32(p + kSpeed));
                r.u64(at, r.s(s1) < r.s(a1));
                if (r(at))
                {
                    decay(a1, a0, v1, false);
                    return Flow::Leave;
                }
                agilityCapOf(s1);
                PES6_CALL(0xA13E50, 0xAF9C7C);
                r.u64(s0, r(v0));
                if (squadRatingCall(0xAF9CD0) == Flow::Stopped)
                    return Flow::Stopped;
                // speed step = agility + 28 - rating / 10
                r.s32(v1, 0x66666667);
                r.mult(v1, v0);
                r.s32(a2, r.u32(v0) >> 31);
                r.mfhi(v1);
                r.u64(v0, rd8(p + kAgility));
                r.u64(a1, r(s0));
                r.u64(a0, r(s4));
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                r.s32(v1, r.u32(v1) + r.u32(a2));
                r.s32(v0, r.u32(v0) + 28);
                r.s32(a2, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xAFB7C0, 0xAF9D08); // Pes6Player_AdjustRunSpeed(p, limit, step)
                PES6_BACK(0xAF9D10, 0xAF8C74);
                return Flow::Leave;
            }

            // The squad rating of the player (attribute byte +0x6F of his record in the squad table, 840 bytes per
            // slot, 26880 per team) rescaled to 0..50 by 0x288670. Leaves a2 = 105 * team, v1 = the team's row,
            // v0 = the rescaled value, a0 = attribute & 0x7F, a1 = 50.
            Flow squadRatingCall(uint32_t site)
            {
                const uint32_t team = rd8(p + kTeam), slot = rd8(p + kSlot);
                r.s32(a0, kSquadTable);
                r.s32(a1, 50);
                r.s32(a2, 105 * team);
                r.s32(v1, kSquadTable + 26880 * team);
                r.s32(v0, 840 * slot + r.u32(v1));
                r.u64(v0, rd8(r.u32(v0) + 0x6F));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, site); // Pes6Attribute_Rescale(attribute & 0x7F, 50)
                return Flow::Next;
            }

            // Clip 49: turn toward the aim at 1.4 degrees per tick, and run at the speed the squad rating and the
            // stamina allow; at the end of the clip the follow-up clip 17 is started.
            Flow clip49()
            {
                r.u64(a1, rd16(p + kFacing));
                r.u64(a0, r(s3));
                r.s32(a2, 256);
                PES6_CALL(0x9B3220, 0xAF8C84);
                wr16(p + kFacing, r.u32(v0));
                r.u64(v0, rd16(p + kFacing));
                wr16(p + kMoveDir, r.u32(v0));
                if (squadRatingCall(0xAF8CE0) == Flow::Stopped)
                    return Flow::Stopped;
                r.s32(v1, 0x66666667);
                r.mult(v1, v0);
                r.s32(a2, r.u32(v0) >> 31);
                r.mfhi(v1);
                r.u64(v0, rd8(p + kStamina));
                r.s32(a1, rd32(p + kHalfWord58));
                r.u64(a0, r(s4));
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 2));
                r.s32(v1, r.u32(v1) + r.u32(a2));
                r.s32(v0, r.u32(v0) + 48);
                r.s32(a2, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xAFB7C0, 0xAF8D18);
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8D20);
                if (r(v0))
                {
                    loadRecord(a0);
                    r.s32(a1, kClip17);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAF9D20); // Pes6Anim_RequestMotion(rec, 17, 0)
                    PES6_BACK(0xAF9D28, 0xAF8D30);
                }
                return Flow::Leave;
            }

            // Clips 197 / 196 / 195 / 194 / 45 / 43 (directional running turns): the turn state is cleared; a coarse
            // angle of 32 or more between the aim and the travel direction first tries 0xAB5120, then the
            // directional steer 0xAB4A60 decides whether the clip goes on.
            Flow directionalTurns()
            {
                wr16(p + kTurnState, 0);
                r.u64(a1, rd16(p + kMoveDir));
                r.u64(a0, r(s3));
                PES6_CALL(0x9B30B0, 0xAF8D40);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 32);
                if (!r(v0))
                {
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s3));
                    r.u64(a2, r(s2));
                    r.u64(a3, r(s6));
                    r.u64(t0, r(s1));
                    PES6_CALL(0xAB5120, 0xAF8D68);
                    if (r(v0))
                        return Flow::Leave;
                }
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                r.u64(a2, r(s1));
                PES6_CALL(0xAB4A60, 0xAF8D80); // Pes6Player_SteerRunningTurn(p, aim, speed)
                return r(v0) ? Flow::Decide : Flow::Leave;
            }

            // Clip 183 (a backward / side-step turn): the body turns by the turn step toward +0x36 (mirrored side) while
            // the speed is held between its caps; it ends with the follow-up clip 0x2084C0.
            Flow clip183()
            {
                wr16(p + kTurnState, 0);
                if (turnFacingTowardTarget(kTurnHeading, false, 0xAF8DA4, 0xAF9D34, 0xAF8DE4) == Flow::Stopped)
                    return Flow::Stopped;
                // 0xAF8DE4: speed = max(min(s1, 6400 - 12 agility), 4352 - 12 agility)
                r.u64(a1, rd8(p + kAgility));
                r.s32(v0, kFullSpeedLimit);
                r.u64(a0, r(s1));
                r.s32(v1, 12 * r.u32(a1));
                r.s32(a1, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xA13E50, 0xAF8DFC);
                r.u64(a1, rd8(p + kAgility));
                r.u64(a0, r(v0));
                r.s32(v1, 4352);
                r.s32(v0, 12 * r.u32(a1));
                r.s32(a1, r.u32(v1) - r.u32(v0));
                PES6_CALL(0xA1FE80, 0xAF8E1C); // Pes6Math_Max64Signed
                r.u64(s1, r(v0));
                r.u64(a0, r(s4));
                wr32(p + kWantedSpeed, r.u32(s1));
                PES6_CALL(0x930240, 0xAF8E2C); // Pes6Player_ApplyMotionMovement
                r.s32(v1, rd32(p + kRecord));
                r.s32(v0, rd32(r.u32(v1) + kRecDescriptor));
                c->f[0] = rdF(r.u32(v1) + kRecFrame);
                r.u64(v0, rd8(r.u32(v0) + 3));
                r.s32(v0, r.u32(v0) << 1);
                r.mtc1(1, v0);
                r.cvtSW(1);
                if (!r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    r.u64(a1, rd16(p + kMoveDir));
                    r.u64(a0, r(s3));
                    PES6_CALL(0x9B30B0, 0xAF8E64);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 40);
                    if (!r(at))
                        return Flow::Decide;
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8E7C);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9D3C);
                    wr8(p + kTurnPending, 0);
                    PES6_BACK(0xAF9D44, 0xAF8E8C);
                }
                return Flow::Leave;
            }

            // Clip 187 (a backward run): the first 10 frames turn the body by the turn step in the mirror direction;
            // later it turns toward +0x36. Then the action movement runs; the clip ends with the follow-up 0x2084C0
            // (then the travel direction is reset to +0x34).
            Flow clip187()
            {
                constF0(v0, 0x41200000); // 10.0
                wr16(p + kTurnState, 0);
                loadRecord(v0);
                loadFrameF1(r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.u64(a1, rd8(r.u32(v0) + kRecMirror));
                    r.s32(a0, 1);
                    r.s32(v1, uint32_t(-1));
                    r.u64(v0, rd16(p + kTurnStep));
                    if (r(a1))
                        r.copy128(a0, v1);
                    r.mult3(v1, v0, a0);
                    r.u64(v0, rd16(p + kFacing));
                    r.u64(v1, r(v1) & 0xFFFF);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    wr16(p + kFacing, r.u32(v0));
                }
                else
                {
                    r.u64(a1, rd16(p + kFacing));
                    r.u64(a2, rd16(p + kTurnStep));
                    r.u64(a0, rd16(p + kTurnHeading));
                    PES6_CALL(0x9B3220, 0xAF9D54);
                    wr16(p + kFacing, r.u32(v0));
                    PES6_BACK(0xAF9D5C, 0xAF8EDC);
                }
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF8EDC);
                r.s32(v1, rd32(p + kRecord));
                constF0(v0, 0x41200000);
                loadFrameF1(r.u32(v1));
                bool followUp = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0])); // frame >= 10
                if (followUp)
                {
                    r.u64(a0, rd16(p + kMoveDir));
                    r.u64(a1, r(s3));
                    PES6_CALL(0x9B30B0, 0xAF8F04);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 32);
                    if (!r(v0))
                    {
                        loadRecord(a0);
                        PES6_CALL(0x208610, 0xAF8F1C);
                        return Flow::Leave;
                    }
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8F2C);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9D64);
                    r.u64(v1, rd16(p + kRunHeading));
                    wr16(p + kMoveDir, r.u32(v1));
                    wr16(p + kLastDir, r.u32(v1));
                    wr8(p + kTurnPending, 0);
                    PES6_BACK(0xAF9D78, 0xAF8F3C);
                }
                return Flow::Leave;
            }

            // Clip 188: like 187 for the first 20 frames, then the movement alone; the clip ends with 0x2084C0 or the
            // action movement.
            Flow clip188()
            {
                constF0(v0, 0x41A00000); // 20.0
                wr16(p + kTurnState, 0);
                loadRecord(v0);
                loadFrameF1(r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    if (turnFacingTowardTarget(kTurnHeading, false, 0xAF8F6C, 0xAF9D84, 0xAF8FAC) == Flow::Stopped)
                        return Flow::Stopped;
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8FAC);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x208610, 0xAF8FBC);
                }
                else
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(0x930240, 0xAF8FCC);
                }
                return Flow::Leave;
            }

            // Clip 282: the travel direction is remembered; the action movement moves him; past frame 6 the travel
            // direction is turned toward the aim at 5.6 degrees per tick; a finished clip is cleared (id 0).
            Flow clip282()
            {
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF8FE4);
                if (r(v0))
                {
                    loadRecord(a0);
                    r.u64(a1, 0);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAF9D94); // Pes6Anim_RequestMotion(rec, 0, 0): clear the clip
                    PES6_BACK(0xAF9D9C, 0xAF902C);
                    return Flow::Leave;
                }
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF8FF4);
                loadRecord(a0);
                constF0(v1, 0x40C00000); // 6.0
                loadFrameF1(r.u32(a0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Flow::Leave;
                r.u64(a1, rd16(p + kMoveDir));
                r.u64(a0, r(s3));
                r.s32(a2, 1024);
                PES6_CALL(0x9B3220, 0xAF9020);
                wr16(p + kMoveDir, r.u32(v0));
                return Flow::Leave;
            }

            // Clip 700: the movement runs; the follow-up 0x2084C0 starts when the clip is over or the aim is 90 degrees
            // or more from the run heading.
            Flow clip700()
            {
                r.u64(v0, rd16(p + kMoveDir));
                r.u64(a0, r(s4));
                wr16(p + kLastDir, r.u32(v0));
                PES6_CALL(0x930240, 0xAF903C);
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9044);
                bool followUp = r(v0) != 0;
                if (!followUp)
                {
                    r.u64(a0, rd16(p + kRunHeading));
                    r.u64(a1, r(s3));
                    PES6_CALL(0x9B30B0, 0xAF9058);
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v1) < 64);
                    followUp = !r(at);
                }
                if (followUp)
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9DA4);
                    PES6_BACK(0xAF9DAC, 0xAF9070);
                }
                return Flow::Leave;
            }

            // Clip 193 (a turn with the speed pulled to 1.25 x the limit): the body turns toward +0x34 by the turn step
            // in the mirror direction (arriving exactly when it is within a step), the speed is approached (0xAFB490)
            // and clamped; the clip ends with a new clip 287 at 400 and the follow-up.
            Flow clip193()
            {
                wr16(p + kTurnState, 0);
                if (turnFacingTowardTarget(kRunHeading, false, 0xAF9084, 0xAF9DB8, 0xAF90C4) == Flow::Stopped)
                    return Flow::Stopped;
                // a1 = 1.25 * s1 (20 * s1 / 16, rounded toward zero)
                r.s32(v0, r.u32(s1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(s1));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(a1, uint32_t(int32_t(r.u32(v0)) >> 4));
                if (int32_t(r.u32(v0)) < 0)
                {
                    r.s32(v0, r.u32(v0) + 15);
                    r.s32(a1, uint32_t(int32_t(r.u32(v0)) >> 4));
                }
                r.u64(v0, rd8(p + kAgility));
                r.u64(a0, r(s4));
                r.s32(a2, r.u32(v0) + 12);
                PES6_CALL(0xAFB490, 0xAF90E8); // Pes6Player_ApproachMotionSpeed(p, 1.25 * s1, agility + 12)
                r.u64(a1, rd8(p + kAgility));
                r.s32(v0, 5888);
                r.s32(a0, rd32(p + kWantedSpeed));
                r.s32(v1, 12 * r.u32(a1));
                r.s32(a1, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xA13E50, 0xAF9108);
                wr32(p + kWantedSpeed, r.u32(v0));
                r.u64(a0, rd16(p + kTurnHeading));
                r.u64(a1, rd16(p + kMoveDir));
                r.s32(a2, 1024);
                PES6_CALL(0x9B3220, 0xAF911C);
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9130);
                if (r(v0))
                {
                    loadRecord(a0);
                    r.s32(a1, 287);
                    r.s32(a2, 400);
                    PES6_CALL(0x209540, 0xAF9DC8); // Pes6Anim_RequestMotionAtProgress(rec, 287, 400)
                    r.s32(v0, rd32(p + kSpeed));
                    wr32(p + kWantedSpeed, r.u32(v0));
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAF9DDC);
                    PES6_BACK(0xAF9DE4, 0xAF9148);
                    return Flow::Leave;
                }
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF9140);
                return Flow::Leave;
            }

            // Clip 19: like 193 for the facing (toward +0x34), then the travel direction turns toward +0x36 at 1.4
            // degrees per tick; the movement runs and the clip ends with the follow-up and the speed kept.
            Flow clip19()
            {
                wr16(p + kTurnState, 0);
                if (turnFacingTowardTarget(kRunHeading, false, 0xAF915C, 0xAF9DF0, 0xAF919C) == Flow::Stopped)
                    return Flow::Stopped;
                r.u64(a0, rd16(p + kTurnHeading));
                r.u64(a1, rd16(p + kMoveDir));
                r.s32(a2, 256);
                PES6_CALL(0x9B3220, 0xAF91A4);
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF91B8);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9DF8);
                    r.s32(v1, rd32(p + kSpeed));
                    wr32(p + kWantedSpeed, r.u32(v1));
                    PES6_BACK(0xAF9E04, 0xAF91D0);
                    return Flow::Leave;
                }
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF91C8);
                return Flow::Leave;
            }

            // Clip 3 (the reversal turn): the facing turns toward +0x34 against the mirror side; the movement
            // runs; at the end of the clip the follow-up is started with the lock of 8 frames; a run heading within
            // 90 degrees of the aim leaves, otherwise the clip is decided anew.
            Flow reverse3()
            {
                if (turnFacingTowardTarget(kRunHeading, true, 0xAF91E0, 0xAF9E10, 0xAF9220) == Flow::Stopped)
                    return Flow::Stopped;
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF9220);
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9228);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9E18);
                    r.u64(v0, rd8(kTicks8));
                    wr8(p + kLockTicks, r.u32(v0));
                    PES6_BACK(0xAF9E28, 0xAF9238);
                }
                r.u64(a1, rd16(p + kRunHeading));
                r.u64(a0, r(s3));
                PES6_CALL(0x9B30B0, 0xAF923C);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < 64);
                return r(at) ? Flow::Leave : Flow::Decide;
            }

            // ---------------------------------------------------------------------------------------------------------
            // The run clips 103 .. 110 (the clip he plays is kept while it fits; otherwise it is decided anew).
            // ---------------------------------------------------------------------------------------------------------

            // Clips 109 and 106 (a run with a slight turn): once the clip is over the follow-up starts; otherwise a
            // small error (< 67.5 degrees) keeps it, a bigger one decides anew. Between 28 and 67 degrees a
            // 106 turns into 109 (mirror from the aim), and the facing is turned toward the run heading with its
            // turn step (+20 %, capped at 3072) and the speed adjusted.
            Flow run109or106()
            {
                wr16(p + kTurnState, 0);
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9260);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x208610, 0xAF9270);
                    loadRecord(a0);
                    r.s32(v1, 704);
                    r.u64(a1, rd16(r.u32(a0) + kRecMotion));
                    if (r(a1) == r(v1))
                    {
                        PES6_CALL(0x207920, 0xAF9E30);
                        loadRecord(a0);
                        r.u64(a2, r(v0));
                        r.s32(a1, kBrake692);
                        PES6_CALL(0x209540, 0xAF9E40);
                        r.s32(v1, 16);
                        PES6_BACK(0xAF9E48, 0xAF9290);
                    }
                    else
                        r.s32(v1, 16);
                    wr16(p + kTurnState, r.u32(v1));
                    return Flow::Leave;
                }
                r.u64(a0, rd16(p + kFacing));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B3070, 0xAF929C);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kBand67);
                if (!r(at))
                    return Flow::Decide;
                r.u64(v0, r.s(v0) < kBand28);
                wr16(p + kRunHeading, r.u32(s3)); // the delay slot of the branch
                if (!r(v0))
                {
                    loadRecord(a0);
                    r.s32(v0, kRun106);
                    r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                    if (r(v1) == r(v0))
                    {
                        PES6_CALL(0x207920, 0xAF92D4);
                        loadRecord(a0);
                        r.u64(a2, r(v0));
                        r.s32(a1, kRun109);
                        PES6_CALL(0x209540, 0xAF92E4); // Pes6Anim_RequestMotionAtProgress(rec, 109, progress)
                        r.u64(a3, rd16(p + kFacing));
                        r.u64(a2, r(s3) & 0xFFFF);
                        loadRecord(v0);
                        r.s32(a0, kFullTurnBias);
                        r.s32(v1, kHalfTurn);
                        r.s32(a2, r.u32(a3) - r.u32(a2));
                        r.s32(a0, r.u32(a2) + r.u32(a0));
                        r.u64(a0, r(a0) & 0xFFFF);
                        r.u64(v1, r.s(a0) < r.s(v1));
                        wr8(r.u32(v0) + kRecMirror, r.u32(v1));
                        loadRecord(a0);
                        r.s32(a1, 4);
                        PES6_CALL(0x207390, 0xAF9318);
                    }
                }
                r.u64(a1, r(s3));
                r.u64(a0, r(s4));
                PES6_CALL(0xB046A0, 0xAF9324);
                // the turn step grows by 20 % and is capped at 3072
                r.u64(a0, rd16(p + kTurnStep));
                r.s32(v0, 0x66666667);
                r.s32(v1, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, r.u32(v1) << 2);
                r.mult(v0, v1);
                r.s32(v1, r.u32(v1) >> 31);
                r.mfhi(v0);
                r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 2));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                wr16(p + kTurnStep, r.u32(v0));
                r.u64(v0, rd16(p + kTurnStep));
                r.u64(at, r.s(v0) < 3073);
                if (!r(at))
                {
                    r.s32(v0, 3072);
                    wr16(p + kTurnStep, r.u32(v0));
                    PES6_BACK(0xAF9E54, 0xAF9370);
                }
                r.u64(a1, rd16(p + kFacing));
                r.u64(a2, rd16(p + kTurnStep));
                r.u64(a0, rd16(p + kRunHeading));
                PES6_CALL(0x9B32D0, 0xAF9378); // Pes6Heading_TurnToward(run heading, facing, step)
                wr16(p + kFacing, r.u32(v0));
                r.u64(a0, r(s1));
                r.u64(v0, rd16(p + kMoveDir));
                r.s32(a1, 5888);
                wr16(p + kLastDir, r.u32(v0));
                PES6_CALL(0xA13E50, 0xAF9390);
                r.u64(v1, rd8(p + kAgility));
                r.u64(a1, r(v0));
                r.u64(a0, r(s4));
                r.s32(v0, r.u32(v1) >> 1);
                r.s32(a2, r.u32(v0) + 16);
                PES6_CALL(0xAFB7C0, 0xAF93A8);
                r.u64(v1, rd16(p + kRunHeading));
                wr16(p + kMoveDir, r.u32(v1));
                return Flow::Leave;
            }

            // Clip 103 (the straight run): the facing turns toward the run heading by the turn step (0x9B32D0); the speed
            // is capped at 6400. A run heading within 45 degrees of the facing leaves it at the normal speed rules;
            // otherwise the speed decays by one frame step * 1024 and the travel direction is held toward the run
            // heading. At frame 3 or later with the aim 56 degrees (40/256) or more off, a turn 182 starts.
            Flow run103()
            {
                wr16(p + kTurnState, 0);
                r.u64(a1, rd16(p + kFacing));
                r.u64(a2, rd16(p + kTurnStep));
                r.u64(a0, rd16(p + kRunHeading));
                PES6_CALL(0x9B32D0, 0xAF93C8);
                r.u64(at, r.s(s1) < 6401);
                wr16(p + kFacing, r.u32(v0));
                if (!r(at))
                    r.s32(s1, kFullSpeedLimit);
                r.u64(a1, rd16(p + kRunHeading));
                r.u64(a0, rd16(p + kMoveDir));
                PES6_CALL(0x9B30B0, 0xAF93E4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at))
                {
                    r.u64(v0, rd8(p + kAgility));
                    r.u64(a1, r(s1));
                    r.u64(a0, r(s4));
                    r.s32(v0, r.u32(v0) >> 1);
                    r.s32(a2, r.u32(v0) + 16);
                    PES6_CALL(0xAFB7C0, 0xAF9E6C);
                    r.u64(a0, rd16(p + kRunHeading));
                    PES6_BACK(0xAF9E74, 0xAF9458);
                }
                else
                {
                    r.s32(v1, rd32(gp0() + kMotionBankPtr));
                    r.s32(v0, 0x44800000);
                    r.mtc1(1, v0);
                    r.s32(v0, rd32(p + kSpeed));
                    c->f[0] = rdF(r.u32(v1));
                    c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                    toIntF0(v1);
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (r(at))
                    {
                        r.s32(v0, r.u32(v0) - r.u32(v1));
                        wr32(p + kSpeed, r.u32(v0));
                    }
                    else
                        wr32(p + kSpeed, 0);
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(at, r.s(v0) < 513);
                    if (r(at))
                    {
                        r.u64(v0, rd16(p + kRunHeading));
                        wr16(p + kMoveDir, r.u32(v0));
                    }
                    r.u64(a0, rd16(p + kRunHeading));
                }
                // 0xAF9458: the travel direction toward the run heading at 5.6 degrees per tick
                r.u64(a1, rd16(p + kMoveDir));
                r.s32(a2, 1024);
                PES6_CALL(0x9B3220, 0xAF945C);
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(v0);
                c->f[0] = rdF(r.u32(v0) + kRecFrame);
                toIntF0(v0);
                r.u64(v0, r.s(v0) < 3);
                bool keep = r(v0) != 0;
                if (!keep)
                {
                    r.u64(a0, rd16(p + kRunHeading));
                    r.u64(a1, r(s3));
                    PES6_CALL(0x9B30B0, 0xAF9494);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 40);
                    keep = r(v0) != 0;
                }
                if (!keep)
                {
                    loadRecord(a0);
                    r.s32(a1, kTurn182);
                    r.s32(a2, 20);
                    PES6_CALL(0x209A00, 0xAF94B4); // Pes6Anim_RequestMotion(rec, 182, 20)
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAF94C0);
                    return Flow::Leave;
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF94D0);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x2084C0, 0xAF9E7C);
                    PES6_BACK(0xAF9E84, 0xAF94E0);
                }
                return Flow::Leave;
            }

            uint32_t gp0() const { return r.u32(gp); }
            // cvt.w.s f0; mfc1 reg, f0 (zero-extended into the register's low 64 bits)
            void toIntF0(int reg)
            {
                const int32_t t = FPU_CVT_W_S(c->f[0]);
                std::memcpy(&c->f[0], &t, sizeof(t));
                uint32_t bits;
                std::memcpy(&bits, &c->f[0], sizeof(bits));
                SET_GPR_U32(c, reg, bits);
            }

            // Clip 105: the facing turns toward the run heading (against the mirror side) at 45 degrees per tick; the
            // speed is capped by agility (4352 - 12 * agility) and applied: at frame <= 6 with a gentle step of
            // agility / 2 + 16, later with agility + 32. When the clip is over a turn clip 191 starts (the transition
            // 0xAF71E0 then decides how it continues) with a lock of 4 frames.
            Flow run105()
            {
                if (turnFacingTowardTarget(kRunHeading, true, 0xAF94F0, 0xAF9E90, 0xAF9530) == Flow::Stopped)
                    return Flow::Stopped;
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, rd16(p + kMoveDir));
                r.s32(a2, 8192);
                PES6_CALL(0x9B3220, 0xAF9538);
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(a0, r(s1));
                r.u64(v1, rd16(p + kMoveDir));
                r.s32(v0, 4352);
                wr16(p + kLastDir, r.u32(v1));
                r.u64(a1, rd8(p + kAgility));
                r.s32(v1, 12 * r.u32(a1));
                r.s32(a1, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xA13E50, 0xAF9564);
                r.s32(v1, rd32(p + kRecord));
                r.u64(s0, r(v0));
                constF0(v0, 0x40C00000); // 6.0
                loadFrameF1(r.u32(v1));
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    r.u64(v0, rd8(p + kAgility));
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s0));
                    r.s32(v0, r.u32(v0) >> 1);
                    r.s32(a2, r.u32(v0) + 16);
                    PES6_CALL(0xAFB7C0, 0xAF959C);
                    loadRecord(a0);
                }
                else
                {
                    r.u64(v0, rd8(p + kAgility));
                    r.u64(a0, r(s4));
                    r.u64(a1, r(s0));
                    r.s32(a2, r.u32(v0) + 32);
                    PES6_CALL(0xAFB7C0, 0xAF95B8);
                    loadRecord(a0);
                }
                PES6_CALL(0x207D10, 0xAF95C4);
                if (r(v0))
                {
                    loadRecord(a0);
                    r.s32(a1, kTurn191);
                    r.s32(a2, 44);
                    PES6_CALL(0x209A00, 0xAF9EA0); // Pes6Anim_RequestMotion(rec, 191, 44)
                    r.u64(a2, r(s2));
                    r.u64(v0, rd8(kTicks4));
                    r.u64(a3, r(s0));
                    r.u64(a0, r(s4));
                    wr8(p + kLockTicks, r.u32(v0));
                    loadRecord(v0);
                    r.u64(t0, rd8(r.u32(v0) + kRecMirror));
                    r.s32(a1, kTurn182);
                    PES6_CALL(0xAF71E0, 0xAF9EC8); // Pes6Player_SelectRunningTransition(p, 182, bearing, speed, mirror)
                    PES6_BACK(0xAF9ED0, 0xAF95D4);
                }
                return Flow::Leave;
            }

            // Clip 367 (a hard turn): a coarse angle of 17 or more between run heading and aim keeps the heading; else
            // the heading is eased toward the aim (1024 per tick). The facing turns toward the run heading by the step,
            // the speed is capped at 5120 and applied with agility + 32; when the clip is over a new clip 182 (or 199
            // if the speed is low) starts at progress 5625.
            Flow turn367()
            {
                wr16(p + kTurnState, 0);
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAF95E4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 17);
                if (r(at))
                {
                    r.u64(a1, rd16(p + kRunHeading));
                    r.u64(a0, r(s3));
                    r.s32(a2, 1024);
                    PES6_CALL(0x9B32D0, 0xAF9EE0);
                    wr16(p + kRunHeading, r.u32(v0));
                    PES6_BACK(0xAF9EE8, 0xAF95FC);
                }
                r.u64(a1, rd16(p + kFacing));
                r.u64(a2, rd16(p + kTurnStep));
                r.u64(a0, rd16(p + kRunHeading));
                PES6_CALL(0x9B32D0, 0xAF9604);
                r.u64(a0, r(s1));
                wr16(p + kFacing, r.u32(v0));
                r.s32(a1, 5120);
                PES6_CALL(0xA13E50, 0xAF9614);
                r.u64(s0, r(v0));
                r.u64(a0, r(s4));
                r.u64(v0, rd8(p + kAgility));
                r.u64(a1, r(s0));
                r.s32(a2, r.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0xAF962C);
                r.u64(v0, rd16(p + kRunHeading));
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9644);
                if (r(v0))
                {
                    r.u64(v0, rd8(kTicks8));
                    wr8(p + kLockTicks, r.u32(v0));
                    loadRecord(a0);
                    PES6_CALL(0x208610, 0xAF9EFC);
                    r.u64(a0, rd8(p + kAgility));
                    r.s32(v0, 4864);
                    r.s32(v1, 12 * r.u32(a0));
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.u64(at, r.s(s0) < r.s(v0));
                    if (r(at))
                    {
                        // slow enough: the 199 variant of the clip, with a 1.2 x frame step
                        loadRecord(a0);
                        PES6_CALL(0x207920, 0xAF9F28);
                        loadRecord(a0);
                        r.u64(a2, r(v0));
                        r.s32(a1, kTurn199);
                        PES6_CALL(0x209540, 0xAF9F38);
                        r.s32(v1, rd32(gp0() + kMotionBankPtr));
                        r.s32(v0, 0x3F990000);
                        r.u64(a0, r(v0) | 0x999A);
                        r.mtc1(1, a0);
                        loadRecord(v0);
                        c->f[0] = rdF(r.u32(v1));
                        c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                        wrF(r.u32(v0) + kRecStep, c->f[0]);
                    }
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAF9F64);
                    PES6_BACK(0xAF9F6C, 0xAF9654);
                }
                return Flow::Leave;
            }

            // Clip 104: the facing turns toward the run heading (against the mirror side); the speed is applied
            // (agility + 32); the travel direction follows the run heading. When the clip is over (and it has been
            // kept for its lock) a faster-than-4864-12*agility run starts the 199 variant (1.2 x step) else the 182
            // turn at progress 5625; a run heading 40/256 or more from the aim ends the clip.
            Flow run104()
            {
                wr16(p + kTurnState, 0);
                if (turnFacingTowardTarget(kRunHeading, true, 0xAF9668, 0xAF9F78, 0xAF96A8) == Flow::Stopped)
                    return Flow::Stopped;
                r.u64(v0, rd8(p + kAgility));
                r.u64(a0, r(s4));
                r.u64(a1, r(s1));
                r.s32(a2, r.u32(v0) + 32);
                PES6_CALL(0xAFB7C0, 0xAF96B4);
                r.u64(v0, rd16(p + kRunHeading));
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAF96D0);
                loadRecord(a0);
                r.u64(s0, r(v0) & 0xFFFF);
                PES6_CALL(0x207D10, 0xAF96DC);
                if (r(v0))
                {
                    r.s32(v1, 4864);
                    r.u64(v0, rd8(kTicks8));
                    wr8(p + kLockTicks, r.u32(v0));
                    r.u64(a0, rd8(p + kAgility));
                    r.s32(v0, 12 * r.u32(a0));
                    r.s32(v0, r.u32(v1) - r.u32(v0));
                    r.u64(v0, r.s(s1) < r.s(v0));
                    if (!r(v0))
                    {
                        loadRecord(a0);
                        r.s32(a1, kTurn182);
                        r.s32(a2, 5625);
                        PES6_CALL(0x209540, 0xAF9FB8);
                    }
                    else
                    {
                        loadRecord(a0);
                        r.s32(a1, kTurn199);
                        r.s32(a2, 5625);
                        PES6_CALL(0x209540, 0xAF9FD0);
                        r.s32(a0, 0x3F990000);
                        loadRecord(v1);
                        r.u64(a1, r(a0) | 0x999A);
                        r.s32(a0, rd32(gp0() + kMotionBankPtr));
                        r.mtc1(1, a1);
                        c->f[0] = rdF(r.u32(a0));
                        c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                        wrF(r.u32(v1) + kRecStep, c->f[0]);
                        PES6_BACK(0xAF9FF4, 0xAF9FC0);
                    }
                    return Flow::Leave;
                }
                r.u64(v1, r(s0) & 0xFFFF);
                r.u64(at, r.s(v1) < 40);
                if (!r(at))
                {
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAFA000);
                    PES6_BACK(0xAFA008, 0xAF9A50);
                    return Flow::Decide;
                }
                wr16(p + kRunHeading, r.u32(s3)); // the delay slot of the leaving branch
                return Flow::Leave;
            }

            // Clip 110: the facing turns toward the run heading by the turn step (the step itself while the clip is
            // young, < 4 frames); the speed is applied or the movement runs; the clip is kept while the aim is within
            // 56 degrees (40/256), else the brake 692 starts at progress 555; at the end the follow-up is run.
            Flow run110()
            {
                wr16(p + kTurnState, 0);
                r.u64(a1, rd16(p + kRunHeading));
                r.u64(s0, rd16(p + kTurnStep));
                r.u64(a0, rd16(p + kFacing));
                PES6_CALL(0x9B3070, 0xAF9710);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(s0) < r.s(v0));
                if (!r(at))
                {
                    r.u64(v0, rd16(p + kRunHeading));
                    wr16(p + kFacing, r.u32(v0));
                    PES6_BACK(0xAFA014, 0xAF9768);
                }
                else
                {
                    r.s32(v1, rd32(p + kRecord));
                    constF0(v0, 0x40800000); // 4.0
                    loadFrameF1(r.u32(v1));
                    if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.u64(a0, rd16(p + kRunHeading));
                        r.u64(a1, rd16(p + kFacing));
                        r.u64(a2, r(s0));
                        PES6_CALL(0x9B32D0, 0xAFA024);
                        wr16(p + kFacing, r.u32(v0));
                        PES6_BACK(0xAFA02C, 0xAF9768);
                    }
                    else
                    {
                        r.u64(a0, rd8(r.u32(v1) + kRecMirror));
                        r.s32(v0, uint32_t(-1));
                        r.s32(v1, 1);
                        if (r(a0))
                            r.copy128(v1, v0);
                        r.mult3(v1, s0, v1);
                        r.u64(v0, rd16(p + kFacing));
                        r.u64(v1, r(v1) & 0xFFFF);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        wr16(p + kFacing, r.u32(v0));
                    }
                }
                // 0xAF9768: moving slowly (< 2048) the action movement runs, else the speed is applied
                r.s32(v0, rd32(p + kSpeed));
                r.u64(at, r.s(v0) < 2048);
                if (r(at))
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(0x930240, 0xAF9778);
                    r.u64(v0, rd16(p + kRunHeading));
                }
                else
                {
                    r.u64(v0, rd8(p + kAgility));
                    r.u64(a1, r(s1));
                    r.u64(a0, r(s4));
                    r.s32(v0, r.u32(v0) >> 1);
                    r.s32(a2, r.u32(v0) + 16);
                    PES6_CALL(0xAFB7C0, 0xAF9798);
                    r.u64(v0, rd16(p + kRunHeading));
                }
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAF97B4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 40);
                if (!r(at))
                {
                    loadRecord(a0);
                    r.s32(a1, kBrake692);
                    r.s32(a2, 555);
                    PES6_CALL(0x209540, 0xAFA03C);
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAFA048);
                    return Flow::Leave;
                }
                constF0(v0, 0x41200000); // 10.0
                wr16(p + kRunHeading, r.u32(s3));
                loadRecord(v0);
                loadFrameF1(r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.u64(a1, r(s3));
                    r.u64(a0, r(s4));
                    PES6_CALL(0xB046A0, 0xAF97F0);
                }
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF97F8);
                if (r(v0))
                {
                    loadRecord(a0);
                    PES6_CALL(0x208610, 0xAFA058);
                    PES6_BACK(0xAFA060, 0xAF9808);
                }
                return Flow::Leave;
            }

            // Clip 107: the wanted speed is the limit s1; the facing turns toward the run heading; the movement runs; when
            // the clip is over: a run slower than 4864 - 12 * agility ends in the brake 692, a faster one in the 199
            // variant (1.2 x step), both committed; while it is still locked he leaves, else with the aim within
            // 56 degrees he leaves and otherwise the clip is committed with blend 6 and decided anew.
            Flow run107()
            {
                wr16(p + kTurnState, 0);
                wr32(p + kWantedSpeed, r.u32(s1));
                if (turnFacingTowardTarget(kRunHeading, true, 0xAF9820, 0xAFA06C, 0xAF9860) == Flow::Stopped)
                    return Flow::Stopped;
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF9860);
                r.u64(v0, rd16(p + kRunHeading));
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(v0, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v0));
                loadRecord(a0);
                PES6_CALL(0x207D10, 0xAF9878);
                if (r(v0))
                {
                    r.u64(a0, rd8(p + kAgility));
                    r.s32(v0, 4864);
                    r.s32(v1, 12 * r.u32(a0));
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.u64(v0, r.s(s1) < r.s(v0));
                    if (r(v0))
                    {
                        loadRecord(a0);
                        r.s32(a1, kTurn199);
                        r.u64(a2, 0);
                        PES6_CALL(0x209540, 0xAFA07C);
                        r.s32(v1, rd32(gp0() + kMotionBankPtr));
                        r.s32(v0, 0x3F990000);
                        r.u64(a0, r(v0) | 0x999A);
                        r.mtc1(1, a0);
                        loadRecord(v0);
                        c->f[0] = rdF(r.u32(v1));
                        c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                        wrF(r.u32(v0) + kRecStep, c->f[0]);
                        PES6_BACK(0xAFA0A0, 0xAF98BC);
                    }
                    else
                    {
                        loadRecord(a0);
                        r.s32(a1, kBrake692);
                        r.u64(a2, 0);
                        PES6_CALL(0x209540, 0xAF98B4);
                    }
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAF98C0);
                    return Flow::Leave;
                }
                r.u64(v1, rd8(p + kLockTicks));
                if (r(v1))
                    return Flow::Leave;
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAFA0AC);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v1, r.s(v1) < 40);
                if (r(v1))
                    return Flow::Leave;
                loadRecord(a0);
                r.s32(a1, 6);
                PES6_CALL(0x207390, 0xAFA0C8);
                PES6_BACK(0xAFA0D0, 0xAF9A50);
                return Flow::Decide;
            }

            // Clip 108: the facing turns toward the run heading (against the mirror side); the movement runs; a run
            // heading 67.5 degrees (48/256) or more from the aim ends the clip (commit, blend 4, decide anew); a frame
            // below 24 keeps it if the aim is also within the speed band, else the brake 692 starts (blend 8).
            Flow run108()
            {
                wr16(p + kTurnState, 0);
                r.u64(a1, rd16(p + kRunHeading));
                r.u64(a0, rd16(p + kFacing));
                PES6_CALL(0x9B3070, 0xAF98F4);
                r.u64(a1, rd16(p + kTurnStep));
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(at, r.s(a1) < r.s(s0));
                if (!r(at))
                {
                    r.u64(v0, rd16(p + kRunHeading));
                    wr16(p + kFacing, r.u32(v0));
                    PES6_BACK(0xAFA0DC, 0xAF9938);
                }
                else
                    turnFacingByRate(a1, true);
                r.u64(a0, r(s4));
                PES6_CALL(0x930240, 0xAF9938);
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAF9944);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < 48);
                if (!r(at))
                {
                    loadRecord(a0);
                    r.s32(a1, 4);
                    PES6_CALL(0x207390, 0xAFA0E8);
                    PES6_BACK(0xAFA0F0, 0xAF9A50);
                    return Flow::Decide;
                }
                loadRecord(a0);
                constF0(v1, 0x41C00000); // 24.0
                loadFrameF1(r.u32(a0));
                bool brake = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                if (!brake)
                {
                    r.u64(at, r.s(s0) < 4097);
                    if (!r(at))
                        return Flow::Leave;
                    constF0(v1, 0x41A00000); // 20.0
                    brake = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                }
                if (brake)
                {
                    r.s32(a1, kBrake692);
                    r.u64(a2, 0);
                    PES6_CALL(0x209540, 0xAFA0FC);
                    loadRecord(a0);
                    r.s32(a1, 8);
                    PES6_CALL(0x207390, 0xAFA108);
                    PES6_BACK(0xAFA110, 0xAF999C);
                }
                return Flow::Leave;
            }

            // The code that turns clip 182's start into the first part of its turn: the facing turns toward +0x34 by 22.5
            // degrees per tick, the speed is applied, and a frame in [2, 6) gives him a little forward speed (+128).
            Flow startOfTurn182()
            {
                r.u64(a0, rd16(p + kRunHeading));
                r.u64(a1, rd16(p + kFacing));
                r.s32(a2, 4096);
                PES6_CALL(0x9B3220, 0xAFA120);
                wr16(p + kFacing, r.u32(v0));
                r.s32(v1, 4864);
                r.u64(v0, rd16(p + kRunHeading));
                r.u64(a0, r(s4));
                wr16(p + kMoveDir, r.u32(v0));
                r.u64(a2, rd8(p + kAgility));
                r.s32(a1, r.u32(a2) << 1);
                r.s32(v0, r.u32(a2) >> 1);
                r.s32(a1, r.u32(a1) + r.u32(a2));
                r.s32(a2, r.u32(v0) + 16);
                r.s32(v0, r.u32(a1) << 2);
                r.s32(a1, r.u32(v1) - r.u32(v0));
                PES6_CALL(0xAFB7C0, 0xAFA154);
                loadRecord(a0);
                constF0(v1, 0x40000000); // 2.0
                loadFrameF1(r.u32(a0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    constF0(v1, 0x40C00000); // 6.0
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.s32(v1, rd32(p + kSpeed));
                        r.s32(v1, r.u32(v1) + 128);
                        wr32(p + kSpeed, r.u32(v1));
                    }
                }
                r.u64(v1, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v1));
                return Flow::Leave;
            }

            // ---------------------------------------------------------------------------------------------------------
            // 4. Decide: choose a clip anew. s7 = the angle between the steered heading and the body; s0 (later) = the
            // same angle as a u16; s5 / s8 = the coarse angle between the bearing and the steered heading.
            // ---------------------------------------------------------------------------------------------------------
            Flow decide()
            {
                r.u64(a1, rd16(p + kFacing)); // 0xAF9A50
                r.u64(a0, r(s3));
                PES6_CALL(0x9B3070, 0xAF9A54); // Pes6Heading_Distance(steered heading, facing)
                r.u64(a1, rd16(p + kFacing));
                r.u64(s7, r(v0) & 0xFFFF);
                r.u64(a0, r(s2));
                PES6_CALL(0x9B3070, 0xAF9A64); // (its result is not used)
                r.u64(v1, rd16(p + kTurnState));
                r.s32(v0, kTurnStateRight);
                if (r(v1) != r(v0))
                {
                    r.s32(v0, kTurnStateLeft);
                    if (r(v1) != r(v0))
                    {
                        r.u64(a0, rd16(p + kFacing)); // the delay slot of the branch to 0xAFA1B0
                        return afterTurnState();
                    }
                }
                // in a running turn (state 16 / 17): a small angle at speed continues it
                r.u64(v0, r(s7) & 0xFFFF);
                r.u64(at, r.s(v0) < kBand28);
                if (!r(at))
                    return clearTurnState();
                r.s32(v0, rd32(p + kSpeed));
                r.u64(at, r.s(v0) < 2049);
                if (r(at))
                    return clearTurnState();
                r.u64(a1, rd16(p + kMoveDir));
                r.u64(a0, rd16(p + kFacing));
                PES6_CALL(0x9B30B0, 0xAF9AB4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 32);
                if (!r(at))
                    return clearTurnState();
                r.u64(a0, r(s4));
                r.u64(a1, r(s7));
                r.u64(a2, r(s3));
                PES6_CALL(0xA0CFA0, 0xAF9AD4);
                if (r(v0))
                    return startTurnToHeading(0xAFA220);
                return chooseTransitionClip();
            }

            // 0xAFA1A8: not in a continued turn: the turn state is cleared, then the checks of 0xAFA1B0.
            Flow clearTurnState()
            {
                wr16(p + kTurnState, 0);
                r.u64(a0, rd16(p + kFacing));
                return afterTurnState();
            }

            // 0xAFA1B0: the travel direction is lined up with the body and he is fast: a new turn may start.
            Flow afterTurnState()
            {
                r.u64(a1, rd16(p + kMoveDir));
                PES6_CALL(0x9B30B0, 0xAFA1B0);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at))
                {
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(at, r.s(v0) < 3073);
                    if (!r(at))
                    {
                        r.u64(a0, r(s4));
                        r.u64(a1, r(s7));
                        r.u64(a2, r(s3));
                        PES6_CALL(0xA0CFA0, 0xAFA1E0);
                        if (r(v0))
                            return startTurnToHeading(0xAFA200);
                    }
                }
                return byHeadingError();
            }

            // 0xAB5840 (Pes6Actor_StartTurnToHeading(p, aim, bearing, distance, speed)); then the function is done.
            Flow startTurnToHeading(uint32_t site)
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                r.u64(a2, r(s2));
                r.u64(a3, r(s6));
                r.u64(t0, r(s1));
                PES6_CALL(0xAB5840, site);
                return Flow::Leave;
            }

            // 0xAF71E0 (the transition) and 0xAF8500 (the heading): the end of the clip choices that lead to a run.
            // The mirror flag arrives in v0 (it becomes t0), the clip in a1.
            Flow startTransition(uint32_t transitionSite, uint32_t headingSite)
            {
                r.u64(t0, r(v0) & 0xFF);
                r.u64(a2, r(s2));
                r.u64(v0, rd16(p + kMoveDir));
                r.u64(a0, r(s4));
                r.u64(a3, r(s1));
                wr16(p + kLastDir, r.u32(v0));
                PES6_CALL(0xAF71E0, transitionSite); // Pes6Player_SelectRunningTransition(p, clip, bearing, speed, mirror)
                r.u64(v0, r(s7) & 0xFFFF);
                r.u64(a0, r(s4));
                r.s32(v0, r.u32(v0) >> 8);
                r.u64(a1, r(s3));
                r.u64(a2, r(v0) & 0xFFFF);
                r.u64(a3, r(s1));
                PES6_CALL(0xAF8500, headingSite); // Pes6Player_UpdateRunningHeading(p, steered, angle / 256, speed)
                return Flow::Leave;
            }

            // In a continued turn (0xA0CFA0 said no): the clip of the transition follows from the coarse angle s8:
            // under 23 the ball-control clip 554 (when it is the current one) or the brake 692 with the clip's own
            // mirror flag; under 51 the turn 182; otherwise 198 when an opponent is close and the ball is high and
            // his bearing is not near the ball's direction (see wideTurnWanted), else 182.
            Flow chooseTransitionClip()
            {
                r.u64(v0, r(s8) & 0xFFFF);
                r.u64(at, r.s(v0) < 23);
                if (r(at))
                    return ballControlTransition();
                r.u64(at, r.s(v0) < 51);
                if (r(at))
                    r.u64(a1, kTurn182);
                else
                {
                    loadRecord(v1);
                    r.s32(v0, kTurn198);
                    r.u64(v1, rd16(r.u32(v1) + kRecMotion));
                    r.u64(a1, rd16(p + kOpponentBearing)); // the delay slot of the branch
                    if (wideTurnWanted(r(v1) == r(v0)) == Flow::Stopped)
                        return Flow::Stopped;
                    r.u64(a1, r(v0) ? kTurn198 : kTurn182);
                }
                // the mirror flag from the aim against the bearing
                sideV(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF, a0, false);
                return startTransition(0xAF9BD0, 0xAF9BEC);
            }

            // v0 = 1 when the turn should be the wide clip 198: an opponent is close (his distance +0x114 up to 320 for
            // the clip 198 itself, 288 otherwise), the ball is high (height <= -192 / -224) and its direction is at
            // least 24 / 40 coarse units from the opponent's bearing (a1).
            Flow wideTurnWanted(bool currentIs198)
            {
                r.s32(v0, rd32(p + kOpponentDist));
                r.u64(at, r(v0) < (currentIs198 ? 321u : 289u));
                if (!r(at))
                {
                    r.u64(v0, 0);
                    return Flow::Next;
                }
                r.s32(v1, rd32(gp0() + kBallPtr));
                r.s32(v0, currentIs198 ? 0xC3400000u : 0xC3600000u);
                r.mtc1(0, v0);
                c->f[1] = rdF(r.u32(v1) + kBallHeight);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    r.u64(v0, 0);
                    return Flow::Next;
                }
                r.u64(a0, rd16(r.u32(v1) + kBallDirection));
                if (currentIs198)
                {
                    PES6_CALL(0x9B30B0, 0xAFA258);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 24);
                    if (r(v0))
                    {
                        r.u64(v0, 0);
                        PES6_BACK(0xAFA278, 0xAF9B88);
                    }
                    else
                    {
                        r.s32(v0, 1);
                        PES6_BACK(0xAFA270, 0xAF9B88);
                    }
                }
                else
                {
                    PES6_CALL(0x9B30B0, 0xAFA280);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 40);
                    if (r(v0))
                    {
                        PES6_BACK(0xAFA290, 0xAFA278);
                        r.u64(v0, 0);
                        PES6_BACK(0xAFA278, 0xAF9B88);
                    }
                    else
                    {
                        r.s32(v0, 1);
                        PES6_BACK(0xAFA298, 0xAF9B88);
                    }
                }
                return Flow::Next;
            }

            // Under 23: the ball-control clip of the transition (554 when it is the current clip, else 692) with the
            // clip's own mirror flag (loaded in the delay slot of the branch back).
            Flow ballControlTransition()
            {
                loadRecord(a0);
                r.s32(v0, kTurn554);
                r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                if (r(v1) != r(v0))
                    r.u64(a1, kBrake692);
                else
                    r.u64(a1, r(v0) & 0xFFFF);
                r.u64(v0, rd8(r.u32(a0) + kRecMirror));
                PES6_BACK(0xAFA250, 0xAF9BBC);
                return startTransition(0xAF9BD0, 0xAF9BEC);
            }

            // ---------------------------------------------------------------------------------------------------------
            // The heading-error bands (0xAFA2A0).
            // ---------------------------------------------------------------------------------------------------------
            Flow byHeadingError()
            {
                r.u64(a0, r(s4));
                r.u64(a1, r(s2));
                r.u64(a2, r(s3));
                PES6_CALL(0xA09D00, 0xAFA2A8);
                if (r(v0))
                    return Flow::Leave;
                r.u64(s0, r(s7) & 0xFFFF);
                r.u64(v0, r.s(s0) < kBand135);
                if (r(v0))
                    return runBands(); // the aim is less than 135 degrees off the body
                r.s32(v0, rd32(p + kSpeed));
                r.u64(at, r.s(v0) < 1025);
                if (!r(at))
                    return runBands(); // ... or he is not walking
                r.u64(v0, r.s(v0) < 512);
                if (r(v0))
                    return slowAboutFace();
                r.u64(a0, rd16(p + kMoveDir));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAFA2E8);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 65);
                if (!r(at))
                    return slowAboutFace();
                return turnAround(false);
            }

            // The reversal turn at walking speed (clip 3), in its two copies (0xAFA300 and 0xAFA850: the compiler
            // duplicated it with different registers in its end). The clip starts, the turn is committed (blend 6)
            // and the body swings toward the aim: more than 157.5 degrees off it turns away by 25 degrees on the
            // side the bearing is on; otherwise the mirror flag follows the aim.
            Flow turnAround(bool second)
            {
                const uint32_t siteRequest = second ? 0xAFA854 : 0xAFA308, siteCommit = second ? 0xAFA860 : 0xAFA314,
                               siteDistance = second ? 0xAFA86C : 0xAFA320, siteStart = second ? 0xAFA90C : 0xAFA3C0;
                loadRecord(a0);
                r.s32(a1, kReverseTurn);
                r.s32(a2, 4);
                PES6_CALL(0x209A00, siteRequest); // Pes6Anim_RequestMotion(rec, 3, 4)
                loadRecord(a0);
                r.s32(a1, 6);
                PES6_CALL(0x207390, siteCommit);
                r.u64(a0, rd16(p + kFacing));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, siteDistance);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 112);
                if (!r(v0))
                {
                    // mirror from the bearing (s2) against the facing; the body swings 4608 against that side
                    r.u64(t0, rd16(p + kFacing));
                    r.u64(a3, r(s2) & 0xFFFF);
                    loadRecord(v0);
                    r.s32(a2, kFullTurnBias);
                    r.s32(a1, kHalfTurn);
                    r.s32(a0, 1);
                    r.s32(v1, uint32_t(-1));
                    r.s32(a3, r.u32(a3) - r.u32(t0));
                    r.s32(a2, r.u32(a3) + r.u32(a2));
                    r.u64(a2, r(a2) & 0xFFFF);
                    r.u64(a1, r.s(a2) < r.s(a1));
                    wr8(r.u32(v0) + kRecMirror, r.u32(a1));
                    loadRecord(a1);
                    r.u64(v0, rd16(p + kFacing));
                    r.u64(a1, rd8(r.u32(a1) + kRecMirror));
                    if (r(a1))
                        r.copy128(a0, v1);
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, r.u32(v1) << 9);
                    r.u64(v1, r(v1) & 0xFFFF);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    wr16(p + kFacing, r.u32(v0));
                }
                else
                    sideW(r.u32(s3), rd16(p + kFacing), true);
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(0xB046A0, siteStart);
                // the wanted speed is 2048, the facing turns by the turn step against the clip's side
                if (!second)
                {
                    r.s32(v1, 2048);
                    r.s32(a1, 1);
                    wr32(p + kWantedSpeed, r.u32(v1));
                    r.s32(a0, uint32_t(-1));
                    loadRecord(a2);
                    r.u64(v1, rd16(p + kTurnStep));
                    r.u64(a2, rd8(r.u32(a2) + kRecMirror));
                    if (r(a2))
                        r.copy128(a1, a0);
                    r.mult3(a0, v1, a1);
                    r.u64(v1, rd16(p + kFacing));
                    r.u64(a0, r(a0) & 0xFFFF);
                    r.s32(v1, r.u32(v1) - r.u32(a0));
                    wr16(p + kFacing, r.u32(v1));
                }
                else
                {
                    loadRecord(a2);
                    r.s32(a1, 1);
                    r.u64(v1, rd16(p + kTurnStep));
                    r.s32(a0, uint32_t(-1));
                    r.u64(a2, rd8(r.u32(a2) + kRecMirror));
                    if (r(a2))
                        r.copy128(a1, a0);
                    r.mult3(a1, v1, a1);
                    r.u64(a0, rd16(p + kFacing));
                    r.u64(a1, r(a1) & 0xFFFF);
                    r.s32(v1, 2048);
                    r.s32(a0, r.u32(a0) - r.u32(a1));
                    wr16(p + kFacing, r.u32(a0));
                    wr32(p + kWantedSpeed, r.u32(v1));
                }
                wr16(p + kRunHeading, r.u32(s3));
                r.u64(v1, rd16(p + kMoveDir));
                wr16(p + kLastDir, r.u32(v1));
                return Flow::Leave;
            }

            // A heading error of 135 degrees or more at a creeping or walking speed (0xAFA40C): with the aim within
            // 157.5 degrees of the body the mirror flag follows the aim, else the bearing (unless the clip is 341 or
            // 332); then the clip 108 starts (a slow turn) when the point is near (< 288) and the ball is slow, an
            // opponent is close or he is slow, otherwise 107.
            Flow slowAboutFace()
            {
                r.u64(a1, rd16(p + kFacing));
                r.u64(a0, r(s3));
                PES6_CALL(0x9B30B0, 0xAFA410);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 112);
                if (r(v0))
                {
                    sideW(r.u32(s3), rd16(p + kFacing), true);
                    PES6_BACK(0xAFA4D4, 0xAFA46C);
                }
                else
                {
                    loadRecord(a0);
                    r.s32(v0, 341);
                    r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                    bool keep = r(v1) == r(v0);
                    if (!keep)
                    {
                        r.s32(v0, 332);
                        keep = r(v1) == r(v0);
                    }
                    if (!keep)
                        sideV(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF, a0, true);
                }
                // 0xAFA46C: a near point (< 288) with a slow ball, a close opponent or low speed starts the slow turn
                // clip 108, anything else the clip 107
                r.u64(at, r.s(s6) < 288);
                if (!r(at))
                    return startSlowClip(true);
                r.s32(v0, rd32(gp0() + kBallPtr));
                r.s32(v0, rd32(r.u32(v0) + kBallSpeed));
                r.u64(v0, r.s(v0) < 8192);
                bool slowTurn = r(v0) != 0;
                if (!slowTurn)
                {
                    r.s32(v0, rd32(p + kOpponentDist));
                    r.u64(at, r(v0) < 257);
                    slowTurn = r(at) != 0;
                }
                if (!slowTurn)
                {
                    r.u64(at, r.s(s1) < 2048);
                    if (!r(at))
                        return startSlowClip(true);
                }
                loadRecord(a0);
                return startSlowClip(false);
            }

            // The slow turn clip of the creeping about-face: 108 (blend 6) or 107; the facing turns by the turn step
            // against the clip's side, the speed is zeroed. a0 = the record on entry of the 108 way.
            Flow startSlowClip(bool clip107)
            {
                if (!clip107)
                {
                    r.s32(a1, kRun108);
                    r.s32(a2, 4);
                    PES6_CALL(0x209A00, 0xAFA4E4);
                    loadRecord(a1);
                }
                else
                {
                    loadRecord(a0);
                    r.s32(a1, kRun107);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFA54C);
                    loadRecord(a1);
                    PES6_BACK(0xAFA554, 0xAFA4F0);
                }
                r.s32(a0, 1);
                r.u64(v0, rd16(p + kTurnStep));
                r.s32(v1, uint32_t(-1));
                r.u64(a1, rd8(r.u32(a1) + kRecMirror));
                if (r(a1))
                    r.copy128(a0, v1);
                r.mult3(v1, v0, a0);
                r.u64(a1, r(s3));
                r.u64(v0, rd16(p + kFacing));
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(a0, r(s4));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                wr16(p + kFacing, r.u32(v0));
                PES6_CALL(0xA9DF20, 0xAFA51C); // (p, aim): the turn step for the new clip
                wr16(p + kTurnStep, r.u32(v0));
                wr32(p + kSpeed, 0);
                wr16(p + kRunHeading, r.u32(s3));
                loadRecord(a0);
                r.s32(a1, 6);
                PES6_CALL(0x207390, 0xAFA534);
                return Flow::Leave;
            }

            // ---------------------------------------------------------------------------------------------------------
            // The run bands (0xAFA55C): the aim is less than 135 degrees off the body, or he is moving.
            // ---------------------------------------------------------------------------------------------------------
            Flow runBands()
            {
                r.u64(a0, rd16(p + kMoveDir));
                r.u64(a1, r(s3));
                g.write<uint32_t>(sp() + 160, 0); // the local flag (the delay slot of the call)
                PES6_CALL(0x9B30B0, 0xAFA564);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 49);
                if (r(at))
                {
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(v0, r.s(v0) < 1024);
                    if (!r(v0))
                    {
                        r.s32(v0, 1);
                        g.write<uint32_t>(sp() + 160, 1); // already moving along the aim, fast
                    }
                }
                r.u64(at, r.s(s0) < kBand28);
                if (!r(at))
                    return largeError();
                return smallError();
            }

            // Heading error under 28 degrees (0xAFA5A0): by speed, a fast run continues through the transition,
            // a slow one restarts a run clip.
            Flow smallError()
            {
                r.s32(v0, rd32(p + kSpeed));
                r.u64(at, r.s(v0) < 2049);
                if (r(at))
                    return slowSmallError();
                r.u64(v0, r.s(v0) < 4096);
                if (r(v0))
                {
                    r.u64(a0, rd16(p + kMoveDir));
                    r.u64(a1, r(s3));
                    PES6_CALL(0x9B30B0, 0xAFAD00);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 16);
                    if (!r(v0))
                        return slowSmallError();
                    PES6_BACK(0xAFAD10, 0xAFA5BC);
                }
                return fastSmallError();
            }

            // Fast with a small error (0xAFA5BC): the running turn state is set (16); the clip is 554 / 692 under a
            // coarse angle of 23 (own mirror flag), else 182 with the mirror from the aim against the bearing; the
            // transition and the heading update follow.
            Flow fastSmallError()
            {
                r.u64(v0, r(s8) & 0xFFFF);
                r.s32(v1, 16);
                r.u64(at, r.s(v0) < 23);
                wr16(p + kTurnState, r.u32(v1));
                if (r(at))
                {
                    loadRecord(a0);
                    r.s32(v0, kTurn554);
                    r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                    if (r(v1) != r(v0))
                        r.u64(a1, kBrake692);
                    else
                        r.u64(a1, r(v0) & 0xFFFF);
                    r.u64(v0, rd8(r.u32(a0) + kRecMirror));
                }
                else
                    sideU(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF);
                Flow f = startTransition(0xAFA630, 0xAFA64C);
                if (f == Flow::Stopped)
                    return f;
                PES6_BACK(0xAFA654, 0xAF9BF4);
                return Flow::Leave;
            }

            // Heading error 28 degrees or more (0xAFA65C).
            Flow largeError()
            {
                r.u64(a1, rd16(p + kMoveDir));
                r.u64(a0, rd16(p + kFacing));
                PES6_CALL(0x9B30B0, 0xAFA660);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 33);
                if (r(at))
                {
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(at, r.s(v0) < 4352);
                    if (!r(at))
                    {
                        PES6_BACK(0xAFA680, 0xAFA5A0); // already travelling along his facing, fast: the small-error logic
                        return smallError();
                    }
                }
                r.u64(a0, rd16(p + kMoveDir));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAFA68C);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 64);
                if (!r(v0))
                {
                    // the travel direction is more than 90 degrees off the aim: the speed falls by 1024 * frame step
                    r.s32(v1, rd32(gp0() + kMotionBankPtr));
                    r.s32(v0, 0x44800000);
                    r.mtc1(1, v0);
                    r.s32(v0, rd32(p + kSpeed));
                    c->f[0] = rdF(r.u32(v1));
                    c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                    toIntF0(v1);
                    r.u64(at, r.s(v1) < r.s(v0));
                    if (r(at))
                    {
                        r.s32(v0, r.u32(v0) - r.u32(v1));
                        wr32(p + kSpeed, r.u32(v0));
                    }
                    else
                        wr32(p + kSpeed, 0);
                }
                r.s32(v0, rd32(p + kSpeed));
                r.u64(at, r.s(v0) < 1024);
                if (r(at))
                {
                    r.u64(at, r.s(v0) < 1024); // (tested again by the original: always true here)
                    if (!r(at))
                    {
                        PES6_BACK(0xAFA6F8, 0xAFA5A0);
                        return smallError();
                    }
                    r.u64(a1, rd16(p + kMoveDir));
                    r.u64(a0, rd16(p + kFacing));
                    PES6_CALL(0x9B30B0, 0xAFA704);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 17);
                    if (!r(at))
                    {
                        PES6_BACK(0xAFA714, 0xAFA5A0);
                        return smallError();
                    }
                }
                return behindOrSide();
            }

            // 0xAFA71C: the error is 135 degrees or more or he is slow. Under 157.5 degrees the mirror flag follows
            // the aim against the facing; beyond, a clip 1 flips its flag and any other takes the aim against the
            // bearing. Then the current clip decides.
            Flow behindOrSide()
            {
                r.u64(v0, r.s(s0) < kBand157);
                if (r(v0))
                {
                    sideW(r.u32(s3), rd16(p + kFacing), true);
                    PES6_BACK(0xAFAB98, 0xAFA770);
                }
                else
                {
                    loadRecord(a0);
                    r.s32(v0, 1);
                    r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                    if (r(v1) != r(v0))
                        sideV(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF, a0, true);
                    else
                    {
                        r.u64(v0, rd8(r.u32(a0) + kRecMirror));
                        r.u64(v0, r(v0) ^ 1);
                        wr8(r.u32(a0) + kRecMirror, r.u32(v0));
                    }
                }
                return byCurrentClip();
            }

            // 0xAFA770: the clip he plays picks the branch: the quick-turn clips (913, 1, 290, 283, 296, 2), the step
            // clips (287, 978, 421, 276) or any other.
            Flow byCurrentClip()
            {
                loadRecord(a0);
                r.u64(v1, rd16(r.u32(a0) + kRecMotion));
                for (uint32_t id : {913u, 1u, 290u, 283u, 296u, 2u})
                {
                    r.s32(v0, id);
                    if (r(v1) == r(v0))
                        return quickTurnClips();
                }
                for (uint32_t id : {287u, 978u, 421u, 276u})
                {
                    r.s32(v0, id);
                    if (r(v1) == r(v0))
                        return stepClips();
                }
                r.u64(at, r.s(s0) < kBand67); // the delay slot of the branch to 0xAFA95C
                return belowBand135();
            }

            // Clips 913 / 1 / 290 / 283 / 296 / 2 (quick turns): 135 degrees or more is the reversal turn again (the
            // second copy), anything less goes on below.
            Flow quickTurnClips()
            {
                r.u64(v0, r.s(s0) < kBand135);
                if (!r(v0))
                    return turnAround(true);
                r.u64(at, r.s(s0) < kBand67);
                return belowBand135();
            }

            // 0xAFA95C: `at` = the error is under 67.5 degrees.
            Flow belowBand135()
            {
                if (r(at))
                    return narrowAim();
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(at, r.s(v0) < 22);
                if (!r(at))
                    return farSide();
                // a coarse angle under 22: the flag follows facing - aim
                r.u64(at, r.s(s6) < 384);
                sideY(false);
                if (r(at))
                {
                    r.u64(at, r.s(s0) < 28417);
                    if (!r(at))
                    {
                        // nearly behind him: flip the clip's side and restart it as 108
                        loadRecord(v1);
                        r.s32(a1, kRun108);
                        r.u64(v0, rd8(r.u32(v1) + kRecMirror));
                        r.u64(v0, r(v0) ^ 1);
                        wr8(r.u32(v1) + kRecMirror, r.u32(v0));
                        loadRecord(a0);
                        r.s32(a2, 4);
                        PES6_CALL(0x209A00, 0xAFA9C4);
                        return commitAndAlign(); // (the branch to 0xAFAAF0 is a forward one)
                    }
                }
                r.u64(at, r.s(s0) < kBand117);
                if (!r(at))
                    return flipAndRun107();
                loadRecord(a0);
                r.s32(a1, kRun110);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFA9E8);
                return commitAndAlign();
            }

            // 0xAFAC78: flip the clip's side and restart it as 107.
            Flow flipAndRun107()
            {
                loadRecord(v1);
                r.s32(a1, kRun107);
                r.u64(v0, rd8(r.u32(v1) + kRecMirror));
                r.u64(v0, r(v0) ^ 1);
                wr8(r.u32(v1) + kRecMirror, r.u32(v0));
                loadRecord(a0);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFAC90);
                PES6_BACK(0xAFAC98, 0xAFAAEC);
                return commitAndAlign();
            }

            // 0xAFA9F8: the error is 67.5 degrees or more with a coarse angle of 22 or more.
            Flow farSide()
            {
                r.u64(at, r.s(s0) < kBand117);
                sideY(true);
                if (!r(at))
                {
                    loadRecord(a0);
                    r.s32(a1, kRun107);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFACA8);
                    PES6_BACK(0xAFACB0, 0xAFAAEC);
                    return commitAndAlign();
                }
                r.s32(v0, g.read<uint32_t>(sp() + 160));
                if (r(v0))
                    return hardTurn367(0xAFACC0, 0xAFACD0, 0xAFACDC);
                r.u64(a0, rd8(p + kAgility));
                r.s32(v0, 3328);
                r.s32(v1, 12 * r.u32(a0));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(v0) < r.s(s1));
                loadRecord(a0);
                if (r(at))
                {
                    r.s32(a1, kRun104);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAA5C);
                }
                else
                {
                    r.s32(a1, kRun105);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAA74);
                }
                return commitAndAlign();
            }

            // 0xAFAA84: the error is under 67.5 degrees.
            Flow narrowAim()
            {
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(at, r.s(v0) < 22);
                if (r(at))
                {
                    r.u64(v0, rd8(r.u32(a0) + kRecMirror));
                    r.s32(a1, kRun109);
                    r.u64(v0, r(v0) ^ 1);
                    wr8(r.u32(a0) + kRecMirror, r.u32(v0));
                    loadRecord(a0);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAAA8);
                    return commitAndAlign();
                }
                sideV(r.u32(s2) & 0xFFFF, r.u32(s3) & 0xFFFF, a0, true);
                r.s32(a1, kRun103);
                loadRecord(a0);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFAAE4);
                return commitAndAlign();
            }

            // Clips 287 / 978 / 421 / 276 (step clips): the error picks a run clip: under 45 degrees 103 (109 when the
            // coarse angle is under 22), up to 117 degrees a turn 105 / 367, beyond that 107.
            Flow stepClips()
            {
                r.u64(at, r.s(s0) < kBand117);
                if (!r(at))
                {
                    r.s32(a1, kRun107);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFABA4);
                    sideW(r.u32(s3), rd16(p + kFacing), true);
                    PES6_BACK(0xAFABD0, 0xAFA82C);
                    return runClipStarted();
                }
                r.u64(at, r.s(s0) < kBand45);
                if (!r(at))
                    return midAngle();
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(v0, r.s(v0) < 22);
                if (r(v0))
                {
                    r.u64(v0, rd8(r.u32(a0) + kRecMirror));
                    r.s32(a1, kRun109);
                    r.u64(v0, r(v0) ^ 1);
                    wr8(r.u32(a0) + kRecMirror, r.u32(v0));
                    loadRecord(a0);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAC68);
                    PES6_BACK(0xAFAC70, 0xAFA82C);
                    return runClipStarted();
                }
                r.s32(a1, kRun103);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFA824);
                return runClipStarted();
            }

            // 45 .. 117 degrees from a step clip (0xAFABD8): the clip 105 when the speed limit is below 3329, else
            // the hard turn 367.
            Flow midAngle()
            {
                r.u64(at, r.s(s1) < 3329);
                sideY(true);
                if (r(at))
                {
                    loadRecord(a0);
                    r.s32(a1, kRun105);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAC0C);
                    wr16(p + kLastDir, r.u32(s3));
                    PES6_BACK(0xAFAC14, 0xAFA830);
                    return commitFrom830();
                }
                return hardTurn367(0xAFAC24, 0xAFAC34, 0xAFAC40);
            }

            // The hard turn 367: the clip starts, is committed (blend 6), and takes its turn step from the ratio
            // table (0xA9DFF0, 90). The function is done.
            Flow hardTurn367(uint32_t siteRequest, uint32_t siteCommit, uint32_t siteRatio)
            {
                loadRecord(a0);
                r.s32(a1, kTurn367);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, siteRequest);
                wr16(p + kLastDir, r.u32(s3));
                loadRecord(a0);
                r.s32(a1, 6);
                PES6_CALL(0x207390, siteCommit);
                r.u64(a0, r(s4));
                r.s32(a1, 90);
                PES6_CALL(0xA9DFF0, siteRatio);
                wr16(p + kTurnStep, r.u32(v0));
                wr16(p + kRunHeading, r.u32(s3));
                return Flow::Leave;
            }

            // 0xAFA82C: a run clip has just been requested: remember the aim, commit it (blend 4), align.
            Flow runClipStarted()
            {
                wr16(p + kLastDir, r.u32(s3));
                return commitFrom830();
            }
            Flow commitFrom830()
            {
                loadRecord(a0);
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xAFA834);
                return alignToAim();
            }

            // 0xAFAAEC: the same commit, at the other place of the original.
            Flow commitAndAlign()
            {
                loadRecord(a0);
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xAFAAF0);
                return alignToAim();
            }

            // 0xAFAAF8: with the aim within 69 degrees of the travel direction and a speed of 1024 or more the body
            // swings toward the aim (112 degrees per tick) and the clip's frame is set to 6; then the turn step of
            // the new clip is asked for (0xA9DF20) and the run heading remembered.
            Flow alignToAim()
            {
                r.u64(a0, rd16(p + kMoveDir));
                r.u64(a1, r(s3));
                PES6_CALL(0x9B30B0, 0xAFAAFC);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 49);
                if (r(at))
                {
                    r.s32(v0, rd32(p + kSpeed));
                    r.u64(v0, r.s(v0) < 1024);
                    if (!r(v0))
                    {
                        r.u64(a0, rd16(p + kFacing));
                        r.u64(a1, r(s3));
                        r.s32(a2, 20480);
                        PES6_CALL(0x9B3220, 0xAFAB2C);
                        wr16(p + kFacing, r.u32(v0));
                        r.s32(v1, 0x40C00000);
                        loadRecord(v0);
                        wr32(r.u32(v0) + kRecFrame, r.u32(v1)); // 6.0
                    }
                }
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                wr16(p + kRunHeading, r.u32(s3)); // the delay slot of the call
                PES6_CALL(0xA9DF20, 0xAFAB4C);
                wr16(p + kTurnStep, r.u32(v0));
                wr16(p + kLastDir, r.u32(s3));
                r.s32(v1, rd32(p + kSpeed));
                r.u64(v1, r.s(v1) < 1024);
                if (r(v1))
                {
                    r.u64(v1, rd16(p + kRunHeading));
                    wr16(p + kMoveDir, r.u32(v1));
                    PES6_BACK(0xAFACF4, 0xAFAB6C);
                }
                return Flow::Leave;
            }

            // ---------------------------------------------------------------------------------------------------------
            // Small heading error at a slow speed (0xAFAD18).
            // ---------------------------------------------------------------------------------------------------------
            Flow slowSmallError()
            {
                r.u64(v0, r(s5) & 0xFFFF);
                r.u64(at, r.s(v0) < 23);
                if (!r(at))
                    return highAngle();
                r.u64(at, r.s(s0) < 5633);
                if (!r(at))
                    return highAngle();
                r.u64(at, r.s(v0) < 22);
                if (!r(at))
                    return exactly22();
                r.u64(at, r.s(s0) < 5633);
                if (!r(at))
                    return bend109();
                loadRecord(a0);
                r.s32(a1, kRun106);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFAD54);
                return randomPhase();
            }

            // 0xAFAD5C: the clip starts at a random phase (0xBBB7F0 / 0x2096E0), then the settle step.
            Flow randomPhase()
            {
                r.s32(a0, 8);
                PES6_CALL(0xBBB7F0, 0xAFAD5C); // Pes6Random_SignedBelow(8)
                loadRecord(a0);
                r.u64(a1, r(v0));
                PES6_CALL(0x2096E0, 0xAFAD68);
                r.s32(v0, rd32(p + kSpeed));
                return settleBySpeed();
            }

            // 0xAFAD74: with v0 = his speed: a speed over 1024 sets the clip frame to 6; a slower one leaves it unless
            // the aim is 96 coarse units off (then the speed is zeroed). The wanted speed comes from the clip's
            // descriptor and the clip is committed; the body swings toward the aim (22 degrees per tick).
            Flow settleBySpeed()
            {
                r.u64(at, r.s(v0) < 1025);
                if (r(at))
                {
                    r.u64(a1, rd16(p + kMoveDir));
                    r.u64(a0, r(s3));
                    PES6_CALL(0x9B30B0, 0xAFAE5C);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 96);
                    if (r(v0))
                        PES6_BACK(0xAFAE6C, 0xAFAD8C);
                    else
                    {
                        wr32(p + kSpeed, 0);
                        PES6_BACK(0xAFAE74, 0xAFAD8C);
                    }
                }
                else
                {
                    loadRecord(v0);
                    r.s32(v1, 0x40C00000);
                    wr32(r.u32(v0) + kRecFrame, r.u32(v1)); // 6.0
                }
                // 0xAFAD8C
                loadRecord(v0);
                r.s32(v0, rd32(r.u32(v0) + kRecDescriptor));
                r.u64(v0, rd16(r.u32(v0) + 0x0A));
                wr32(p + kWantedSpeed, r.u32(v0));
                loadRecord(a0);
                r.s32(a1, 4);
                PES6_CALL(0x207390, 0xAFADA0);
                wr16(p + kRunHeading, r.u32(s3));
                r.u64(a0, r(s3));
                wr16(p + kLastDir, r.u32(s3));
                r.u64(a1, rd16(p + kFacing));
                r.s32(a2, 4096);
                PES6_CALL(0x9B3220, 0xAFADB8);
                wr16(p + kFacing, r.u32(v0));
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(0xB046A0, 0xAFADC8);
                wr16(p + kMoveDir, r.u32(s3));
                return Flow::Leave;
            }

            // Coarse angle exactly 22 with a small error: clip 182, the flag from the aim against the bearing; then
            // the settle step again from the speed (the delay slot loads it).
            Flow exactly22()
            {
                sideZ(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF);
                r.s32(a1, kTurn182);
                loadRecord(a0);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFAE48);
                r.s32(v0, rd32(p + kSpeed));
                PES6_BACK(0xAFAE50, 0xAFAD74);
                return settleBySpeed();
            }

            // A little further (coarse 22 with an angle of 5633 or more): clip 109 and the random phase again.
            Flow bend109()
            {
                sideZ(r.u32(s3) & 0xFFFF, r.u32(s2) & 0xFFFF);
                r.s32(a1, kRun109);
                loadRecord(a0);
                r.u64(a2, 0);
                PES6_CALL(0x209A00, 0xAFAE08);
                PES6_BACK(0xAFAE10, 0xAFAD5C);
                return randomPhase();
            }

            // A coarse angle of 23 or more (or 5633 / 33 degrees): the rest of the run is restarted through the
            // 104 (fast) or 105 clip, committed (blend 6), the body swings toward the aim (22 degrees per tick) and
            // the turn step is asked for. The side flag follows the aim against the facing.
            Flow highAngle()
            {
                r.u64(a0, r(s4));
                PES6_CALL(0xA10250, 0xAFAE7C);
                r.u64(a3, rd16(p + kFacing));
                r.u64(a2, r(s3) & 0xFFFF);
                loadRecord(v1);
                r.s32(a1, kFullTurnBias);
                r.s32(a0, kHalfTurn);
                r.s32(v0, 3328);
                r.s32(a2, r.u32(a2) - r.u32(a3));
                r.s32(a1, r.u32(a2) + r.u32(a1));
                r.u64(a1, r(a1) & 0xFFFF);
                r.u64(a0, r.s(a1) < r.s(a0));
                wr8(r.u32(v1) + kRecMirror, r.u32(a0));
                r.u64(a0, rd8(p + kAgility));
                r.s32(v1, 12 * r.u32(a0));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(at, r.s(v0) < r.s(s1));
                loadRecord(a0);
                if (r(at))
                {
                    r.s32(a1, kRun104);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAED8);
                }
                else
                {
                    r.s32(a1, kRun105);
                    r.u64(a2, 0);
                    PES6_CALL(0x209A00, 0xAFAEF0);
                }
                loadRecord(a0);
                r.s32(a1, 6);
                PES6_CALL(0x207390, 0xAFAEFC);
                r.u64(a1, rd16(p + kFacing));
                r.u64(a0, r(s3));
                r.s32(a2, 4096);
                PES6_CALL(0x9B3220, 0xAFAF0C);
                wr16(p + kFacing, r.u32(v0));
                r.u64(a0, r(s4));
                r.u64(a1, r(s3));
                PES6_CALL(0xA9DF20, 0xAFAF1C);
                wr16(p + kTurnStep, r.u32(v0));
                wr16(p + kMoveDir, r.u32(s3));
                wr16(p + kRunHeading, r.u32(s3));
                return Flow::Leave;
            }

            // ---------------------------------------------------------------------------------------------------------
            // The side flags (the clip's mirror byte +0x2D = "the aim is on the left"), in the register layouts the
            // compiler used (each leaves its own scratch registers):
            //   V : v1 = (x - y + 0x10000) & 0xFFFF, v0 = (v1 < 0x8001); stored at recReg + 0x2D
            //   U : like V with a0 = x - y (the flag is not stored)
            //   W : a2 = from, a1 = aim - from, a0 = the biased low half, v1 = the flag, v0 = the record
            //   Y : a2 = facing, a1 = +-(aim - facing), v1 = the biased low half, v0 = the flag, a0 = the record
            //   Z : v1 = flag, a0 = the biased low half, v0 = the record
            // ---------------------------------------------------------------------------------------------------------
            void sideV(uint32_t x, uint32_t y, int recReg, bool store)
            {
                r.u64(v1, x);
                r.u64(v0, y);
                r.s32(v1, r.u32(v1) - r.u32(v0));
                r.s32(v0, kFullTurnBias);
                r.s32(v1, r.u32(v1) + r.u32(v0));
                r.s32(v0, kHalfTurn);
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(v0, r.s(v1) < r.s(v0));
                if (store)
                    wr8(r.u32(recReg) + kRecMirror, r.u32(v0));
            }
            void sideU(uint32_t x, uint32_t y)
            {
                r.u64(a0, x);
                r.u64(v0, y);
                r.s32(a0, r.u32(a0) - r.u32(v0));
                r.s32(v1, kFullTurnBias);
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.s32(v0, kHalfTurn);
                r.u64(v1, r(v1) & 0xFFFF);
                r.s32(a1, kTurn182);
                r.u64(v0, r.s(v1) < r.s(v0));
            }
            void sideW(uint32_t aim, uint32_t from, bool store)
            {
                r.u64(a2, from);
                r.u64(a1, aim & 0xFFFF);
                loadRecord(v0);
                r.s32(a0, kFullTurnBias);
                r.s32(v1, kHalfTurn);
                r.s32(a1, r.u32(a1) - r.u32(a2));
                r.s32(a0, r.u32(a1) + r.u32(a0));
                r.u64(a0, r(a0) & 0xFFFF);
                r.u64(v1, r.s(a0) < r.s(v1));
                if (store)
                    wr8(r.u32(v0) + kRecMirror, r.u32(v1));
            }
            // aimMinusFacing: a1 = aim - facing (else facing - aim); the flag is stored in the record of a0
            void sideY(bool aimMinusFacing)
            {
                r.u64(a2, rd16(p + kFacing));
                r.u64(a1, r(s3) & 0xFFFF);
                r.s32(v1, kFullTurnBias);
                r.s32(v0, kHalfTurn);
                r.s32(a1, aimMinusFacing ? r.u32(a1) - r.u32(a2) : r.u32(a2) - r.u32(a1));
                r.s32(v1, r.u32(a1) + r.u32(v1));
                r.u64(v1, r(v1) & 0xFFFF);
                r.u64(v0, r.s(v1) < r.s(v0));
                wr8(r.u32(a0) + kRecMirror, r.u32(v0));
            }
            void sideZ(uint32_t aim, uint32_t ref)
            {
                r.u64(v0, ref);
                r.u64(v1, aim);
                r.s32(v1, r.u32(v1) - r.u32(v0));
                r.s32(v0, kFullTurnBias);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(v1, kHalfTurn);
                loadRecord(v0);
                r.u64(v1, r.s(a0) < r.s(v1));
                wr8(r.u32(v0) + kRecMirror, r.u32(v1));
            }
        };

        Result updateRunningMotion(Guest &g)
        {
            Frame frame{g, 176, 144, 9, 0};
            if (!frame.enter())
                return Result::Declined;
            RunningMotion run(g);
            if (run.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0xAFAF58);
        }
    }

    void addRunMotionRewrites()
    {
        Rewrite r{.name = "Pes6Player_UpdateRunningMotion", .group = "rmx", .addr = 0xAF8870, .run = updateRunningMotion,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
