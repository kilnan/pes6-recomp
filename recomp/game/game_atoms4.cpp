// The ball carrier's shot attempt, 0x940D30 Pes6Ai_CarrierShotAttempt (game.ovl).
//
// Called from the carrier's plan handlers (plan 3: 0x942A90, among others) as attempt(p, &score). It decides whether
// the carrier should shoot now and, when it says yes, posts the action itself and returns 1 (a non-zero result ends the
// plan's tick). The 0..100 "shot score" is written through the pointer in a1 (0 on every early exit, so the caller can
// read it either way). Headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256
// of a metre (value / 256 m, squared distances in the same unit squared), x runs along the pitch, z across it.
//
// How it decides, in order:
//   1. s5 = the bearing from the carrier toward the point (his x, 0) (0x9B3480); the score cell is cleared.
//   2. Gates that answer "no shot" (return 0): the ball must be in one of the states 8/5/2/1/0; in team phase 1 he must
//      be farther than 32.1 m from the centre line along x, in phase 0 farther than 36.1 m; 0x9634B0 must allow it; a
//      ball in state 6 must be wider than 26.1 m across; with the side's "scripted" flag (gp-31080[side]) he must be
//      beyond 47.1 m along x; he must be at least 9.2 m off the centre line across; the aim must be at least 33.75 degrees
//      away from his target bearing (+0x120).
//   3. The shot lane 0x906200(p, 1) is read into s0. With the side's first-man flag (0xCB5372[side]) set, the side timer
//      (0xCB5360[side]) must have passed 128 frames (0x2AE670 converts frames to ticks) or he gives up.
//   4. A gate by the action class (+0x16): class 14 wants the ball's heading within 90 degrees of his body; class 25 / 3 /
//      19 / 1 beyond 44.1 / 49.1 m along x with the aim near his body turn the attempt into a forced one (s1 = 1: the
//      score is 100 and the kind-4 request goes out at once); class 2 is refused by 0x967690; class 11 compares his
//      distance to the pass arrival point (0x591F1C/20) and the ball's approach.
//   5. Inside 46.1 m along x, in plans 13 / 6 / 3 or not, the opponents' pressure (0x9909D0), a clear cone toward the
//      ball's heading, and the mates around him (0x990590) can still refuse.
//   6. He must be the man on the ball (0x591E4C), or the ball's two headings must differ by 45 degrees or more.
//   7. The score s1 is built from: the tactic byte of his team and two squad attributes (+0x84 / +0x85 bits 3..5, +0x68
//      bit 0 against the side of the pitch he is on) when the lane is open; +10 per lane when the 7 m cone toward the
//      centre line is blocked; +20 when he runs back from the last 36 m; the attack rating when the ball comes at his
//      body; two dice on the tactic row slots (+10 each); +10 when the side's saved heading is within 90 degrees;
//      4 x the key-6 man's slot when he stands in the opponents' box; +10 when the aim is near the body outside 47.1 m;
//      +100 when the first-man flag and the lane are set and the side timer passed 256 frames. Clamped to 0..100 and
//      stored.
//   8. The bearing to the penalty spot (10649 * direction, 0) = 41.6 m gives the heading limit: 98.4 degrees inside
//      36.1 m, else 90 degrees, 123.75 degrees when the 6.25 m cones at 22.5 and 67.5 degrees are clear and a dice
//      roll of score / 2 percent hits. The carrier's body must be within the limit of the bearing s5 or he gives up.
//   9. Four cones toward the spot that shrink as the score grows (width 2048 / 3072 / 6144 / 10240 minus a share of
//      score * 256, range 8 / 4 / 2.5 / 1.5 m) must all be clear.
//  10. A last dice roll on two squad attributes (+0x81, +0x76) against the score; then, unless the first-man flag
//      blocks it, the shot is queued: with the flag set or the 4 m cone toward the spot clear or the 8 m cone behind
//      the aim blocked, the event request kind 4 (0xC04830); otherwise the carry-start 0x961660(p, 3, 2). Returns 1.
//
// The function is resumable: every call goes through the table with its own original call site (PES6_CALL) and every
// taken backward branch of the original is a PES6_BACK (32 cycles and a possible stop) with the original resume label;
// the structured code continues with the step that starts at that label. All registers (including the 128-bit halves,
// kept by the 64-bit setters), HI/LO, the FPU registers, the FPU accumulator and FCR31 are left as the original leaves
// them. No jump table, no indirect call.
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

        // The 112-byte frame: ra at +0x60, s5..s0 below it (128 bit each).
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
            Next,    // nothing decided here: go on with the next step
            Leave,   // the function is over (v0 holds the result)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // div as the recompiled code leaves HI and LO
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

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) --------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 the player's match id
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kActionClass = 0x16;    // u8 what the player is doing
        constexpr uint32_t kBodyHeading = 0x26;    // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kVelX = 0xF0;           // float, his velocity along the pitch
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for

        // ---- the ball record (gp-32252) ---------------------------------------------------------------------------
        constexpr int32_t kBallRecordPtr = -32252; // gp-relative: pointer to the ball record
        constexpr uint32_t kBallX = 0x10;          // float, along the pitch
        constexpr uint32_t kBallZ = 0x18;          // float, across the pitch
        constexpr uint32_t kBallHeadingA = 0x58;   // u16 a heading of the ball's travel
        constexpr uint32_t kBallHeadingB = 0x5C;   // u16 the other heading of the ball's travel
        constexpr uint32_t kBallState = 0x84;      // u16 the ball's action state

        // ---- squad record (0x592980 + 26880 * team + 840 * slot) ---------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kSquadShotSkill = 0x84;   // bits 3..5: 0..7
        constexpr uint32_t kSquadShotSkill2 = 0x85;  // bits 3..5: 0..7
        constexpr uint32_t kSquadFlagByte = 0x68;    // bit 0
        constexpr uint32_t kSquadAttack = 0x81;      // attack rating (low 7 bits)
        constexpr uint32_t kSquadFinishing = 0x76;   // second rating (low 7 bits)

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallOwner = 0x591E4C;        // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kArrivalX = 0x591F1C;         // s32 where a pass in flight arrives (x)
        constexpr uint32_t kArrivalZ = 0x591F20;         // s32 ... (z)
        constexpr uint32_t kPlayerRecords = 0x58E5B0;    // + 576 * (id % 23): the match player records
        constexpr uint32_t kTacticRowBytes = 0x5A2168;   // + 360 * team: a byte of the team's tactic row
        constexpr uint32_t kSideTimer = 0xCB5360;        // u32[side]: the side's time-since-event counter
        constexpr uint32_t kSideFirstManFlag = 0xCB5372; // u8[side]: first man faces away from his run
        constexpr uint32_t kSidePlanCode = 0xCB537E;     // u8[side]: the plan code
        constexpr uint32_t kPhase = 0xCB5382;            // u8 the team's play phase
        constexpr uint32_t kSideSavedHeading = 0xCB5386; // u16[side]: the side's saved carry heading
        constexpr uint32_t kSideUrgentFlag = 0xCB5390;   // u8[side]: urgent / all-out flag
        constexpr int32_t kScriptedFlagPtr = -31080;     // gp-relative: pointer to u8[side] flags

        // limits as the original builds them with lui / ori (float bits; metres = value / 256)
        constexpr uint32_t kFAlong32m = 0x46006400;      // 8217 = 32.1 m
        constexpr uint32_t kFAlong36m = 0x46106400;      // 9241 = 36.1 m
        constexpr uint32_t kFAlong44m = 0x46306400;      // 11289 = 44.1 m
        constexpr uint32_t kFAlong46m = 0x46386400;      // 11801 = 46.1 m
        constexpr uint32_t kFAlong47m = 0x463C6400;      // 12057 = 47.1 m
        constexpr uint32_t kFAlong49m = 0x46446400;      // 12569 = 49.1 m
        constexpr uint32_t kFAcross26m = 0x45D0C800;     // 6681 = 26.1 m
        constexpr uint32_t kFAcross9m = 0x45128000;      // 2344 = 9.2 m
        constexpr uint32_t kFSpotAlong = 0x46266400;     // 10649 = 41.6 m: the penalty spot along x
        constexpr uint32_t kFLookAhead = 0x42000000;     // 32.0: ticks of look-ahead of the running test

        // headings (value * 360 / 65536 degrees)
        constexpr uint32_t kDeg33 = 6144, kDeg45 = 8192, kDeg90 = 16384, kDeg135 = 24576, kDeg180 = 0x8000;
        // frames
        constexpr uint32_t kFrames128 = 128, kFrames256 = 256;

        struct ShotTick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit ShotTick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s3); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }

            void toFpu(int n, uint32_t bits) { std::memcpy(&c->f[n], &bits, sizeof(bits)); }

            Flow noShot()
            {
                r.u64(v0, 0);
                return Flow::Leave;
            }

            // lwc1 f0, addr; abs.s f1, f0; lui/ori v0, bits; mtc1 v0, f0; c.lt.s (or c.le.s) f1, f0: is |value| below
            // the limit? Leaves v0 = the limit's bits, f0 = the limit, f1 = |value|.
            bool absBelow(uint32_t addr, uint32_t limitBits, bool orEqual = false)
            {
                c->f[0] = g.read<float>(addr);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, limitBits);
                toFpu(0, limitBits);
                return r.compare(orEqual ? FPU_C_OLE_S(c->f[1], c->f[0]) : FPU_C_OLT_S(c->f[1], c->f[0]));
            }

            // lui/ori v0, bits; mtc1 v0, f0; abs.s f1, f0; lwc1 f0, posX; abs.s f0, f0; c.lt.s f1, f0: is he farther
            // along x than the limit? Leaves v0 = bits, f1 = limit, f0 = |x|.
            bool beyondAlong(uint32_t limitBits)
            {
                r.s32(v0, limitBits);
                toFpu(0, limitBits);
                c->f[1] = FPU_ABS_S(c->f[0]);
                c->f[0] = floatOf(kPosX);
                c->f[0] = FPU_ABS_S(c->f[0]);
                return r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
            }

            // mult rd, rs, rt: HI:LO = signed 32 bit product; rd (when not zero) gets the low half
            void mult(int rd, int rs, int rt)
            {
                const int64_t res = int64_t(int32_t(r.u32(rs))) * int64_t(int32_t(r.u32(rt)));
                c->lo = uint64_t(int64_t(int32_t(res)));
                c->hi = uint64_t(int64_t(int32_t(res >> 32)));
                if (rd)
                    r.s32(rd, uint32_t(res));
            }

            uint32_t ballRecord() const { return g.read<uint32_t>(r.u32(gp) - 32252u); }

            // ---------------------------------------------------------------------------------------------------
            // Step 1. s5 = the bearing from the carrier toward (x, 0); the score cell is cleared.
            Flow openingBearing()
            {
                r.u64(s3, r(a0));
                r.u64(s2, r(a1));
                toFpu(13, 0);
                c->f[12] = g.read<float>(r.u32(a0) + kPosX);
                r.u64(s1, 0);
                PES6_CALL(0x9B3480, 0x940D60); // Pes6Player_AngleTo
                g.write<uint32_t>(r.u32(s2), 0);
                r.u64(s5, r(v0) & 0xFFFF);
                return Flow::Next;
            }

            // Step 2. The ball must be in one of its states 8, 5, 2, 1 or 0; in team phase 1 / 0 he must be farther than
            // 32.1 / 36.1 m along x from the centre line.
            Flow ballStateAndPhaseGate()
            {
                r.s32(v1, ballRecord());
                r.s32(v0, 8);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallState));
                const uint64_t state = r(v1);
                if (state != 8 && state != 5 && state != 2 && state != 1 && state != 0)
                    return noShot();
                r.s32(v0, 0xCB0000);
                r.s32(v1, 1);
                r.u64(v0, g.read<uint8_t>(kPhase));
                if (r(v0) == r(v1))
                {
                    if (absBelow(carrier() + kPosX, kFAlong32m))
                        return noShot();
                }
                else if (r(v0) == 0)
                {
                    if (absBelow(carrier() + kPosX, kFAlong36m))
                        return noShot();
                }
                return Flow::Next;
            }

            // Step 3. Position and aim gates: 0x9634B0; a ball in state 6 wider than 26.1 m across; the scripted side
            // beyond 47.1 m along x; at least 9.2 m off the centre line across; the aim at least 33.75 degrees away
            // from his target bearing.
            Flow positionGates()
            {
                PES6_CALL(0x9634B0, 0x940E2C);
                if (r(v0) == 0)
                    return noShot();
                r.s32(a0, ballRecord());
                r.s32(v0, 6);
                r.u64(v1, g.read<uint16_t>(r.u32(a0) + kBallState));
                if (r(v1) == r(v0))
                {
                    if (absBelow(r.u32(a0) + kBallZ, kFAcross26m))
                        return noShot();
                }
                r.u64(v1, byteOf(kSide));
                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080u));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0) != 0)
                {
                    if (absBelow(carrier() + kPosX, kFAlong47m))
                        return noShot();
                }
                if (absBelow(carrier() + kPosZ, kFAcross9m))
                    return noShot();
                r.u64(a0, halfOf(kTargetBearing));
                r.u64(a1, halfOf(kAimHeading));
                PES6_CALL(0x9B3070, 0x940F00); // Pes6Heading_Distance(target bearing, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg33) ? 1 : 0);
                if (r(at))
                    return noShot();
                return Flow::Next;
            }

            // Step 4. s0 = the shot lane 0x906200(p, 1) (a byte). With the side's first-man flag the side timer must have
            // passed 128 frames, else no shot.
            Flow shotLaneAndTimer()
            {
                r.u64(a0, r(s3));
                r.s32(a1, 1);
                PES6_CALL(0x906200, 0x940F20); // Pes6Ai_IsShotLaneOpen-like (p, 1)
                r.u64(v1, byteOf(kSide));
                r.u64(s0, r(v0) & 0xFF);
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + 21362);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0) == 0)
                    return Flow::Next;
                r.u64(v0, r(s0) & 0xFF); // delay slot of the likely branch
                r.u64(at, r.s(v0) < 2 ? 1 : 0);
                if (r(at) == 0)
                {
                    PES6_BACK(0x941820, 0x940F48);
                    return Flow::Next;
                }
                r.s32(v0, 0xCB0000);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + 21344);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s4, g.read<uint32_t>(r.u32(v0)));
                r.s32(a0, kFrames128);
                PES6_CALL(0x2AE670, 0x94183C); // Pes6Frames_ToTicks(128)
                r.u64(at, r(s4) < r(v0) ? 1 : 0);
                if (r(at) == 0)
                {
                    PES6_BACK(0x941848, 0x940F48);
                    return Flow::Next;
                }
                return noShot();
            }

            // The heading difference gate shared in shape by the forced-shot classes: his aim against his body must be
            // within (phase * 512 + 256) of each other; then s1 = 1. The call sites differ per class (see callers).
            // Leaves v1 = the difference, v0 = the limit, at = the comparison.
            void forcedByAimLimit()
            {
                r.u64(v1, r(v0) & 0xFFFF);
                r.s32(v0, 0xCB0000);
                r.u64(v0, g.read<uint8_t>(kPhase));
                r.s32(v0, r.u32(v0) << 9);
                r.s32(v0, r.u32(v0) + 256);
                r.u64(at, r.s(v1) < r.s(v0) ? 1 : 0);
                if (r(at) != 0)
                    r.s32(s1, 1);
            }

            // Step 5. The gate by the action class (+0x16); may end the function or set s1 = 1 (a forced attempt).
            // s1 = 1 is also the result of the step: it is tested by the caller.
            Flow classGate()
            {
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    // class 14: the ball must travel within 90 degrees of his body
                    r.s32(v0, ballRecord());
                    r.u64(a0, g.read<uint16_t>(r.u32(v0) + kBallHeadingB));
                    r.u64(a1, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x94113C);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < int64_t(kDeg90) + 1 ? 1 : 0);
                    if (r(at) == 0)
                        return noShot();
                    return Flow::Next;
                }
                r.s32(v0, 25);
                bool wide = r(v1) == r(v0);
                if (!wide)
                {
                    r.s32(v0, 3);
                    wide = r(v1) == r(v0);
                }
                if (wide)
                {
                    // class 25 / 3: beyond 44.1 m along x with the aim near the body -> forced shot
                    if (beyondAlong(kFAlong44m))
                    {
                        r.u64(a1, halfOf(kAimHeading));
                        r.u64(a0, halfOf(kBodyHeading));
                        PES6_CALL(0x9B3070, 0x94110C);
                        forcedByAimLimit();
                    }
                    return Flow::Next;
                }
                r.s32(v0, 19);
                bool forwardClass = r(v1) == r(v0);
                if (!forwardClass)
                {
                    r.s32(v0, 1);
                    forwardClass = r(v1) == r(v0);
                }
                if (!forwardClass)
                {
                    r.s32(v0, 2);
                    if (r(v1) == r(v0))
                    {
                        // class 2
                        r.u64(a0, r(s3));
                        PES6_CALL(0x967690, 0x941068); // Pes6Player_TestRecordWithinLimit
                        if (r(v0) != 0)
                            return noShot();
                        forwardClass = true;
                    }
                }
                if (forwardClass)
                {
                    // class 19 / 1 (and a passed class 2): beyond 49.1 m along x with the aim near the body -> forced shot
                    if (beyondAlong(kFAlong49m))
                    {
                        r.u64(a1, halfOf(kAimHeading));
                        r.u64(a0, halfOf(kBodyHeading));
                        PES6_CALL(0x9B3070, 0x9410AC);
                        forcedByAimLimit();
                    }
                    return Flow::Next;
                }
                r.s32(v0, 11);
                if (r(v1) != r(v0))
                    return Flow::Next;
                // class 11: how far he is from the arrival point of the pass in flight, and how the ball comes at him
                r.s32(v0, 0x590000);
                r.s32(a1, g.read<uint32_t>(kArrivalX));
                r.s32(v0, 0x590000);
                r.s32(a2, g.read<uint32_t>(kArrivalZ));
                r.u64(a0, r(s3));
                PES6_CALL(0x9B33A0, 0x940FB8); // Pes6Player_PlanarDistanceSqToPoint
                r.u64(s4, r(v0));
                r.s32(v0, ballRecord());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingA));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x940FCC);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg135) + 1 ? 1 : 0);
                if (r(at) != 0)
                    r.s32(at, 0x100000); // within 135 degrees: he may be 4 m from the point
                else
                    r.s32(at, 0x10000); // else only 1 m
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(s4) < r.s(at) ? 1 : 0);
                if (r(at) == 0)
                    return noShot();
                r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                c->f[0] = floatOf(kPosX);
                r.s32(v0, ballRecord());
                toFpu(2, r.u32(v1));
                c->f[1] = g.read<float>(r.u32(v0) + kBallX);
                c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[0] = FPU_MUL_S(c->f[0], c->f[2]);
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Flow::Next;
                // the ball is behind him (toward his own goal): if it comes along his body within 45 degrees, no shot
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingA));
                PES6_CALL(0x9B3070, 0x941048);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg45) ? 1 : 0);
                if (r(at) != 0)
                    return noShot();
                return Flow::Next;
            }

            // A forced attempt (s1 = 1): the score is 100 and the kind-4 event request goes out at once.
            Flow forcedShot()
            {
                r.s32(v0, 100);
                r.u64(a0, r(s3));
                g.write<uint32_t>(r.u32(s2), r.u32(v0));
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x941864); // Pes6Match_FindOrAddEventRecord(p, 4, 255)
                r.s32(v0, 1);
                return Flow::Leave;
            }

            // Step 6. Inside 46.1 m along x: in the plans 13 / 6 / 3 the opponents' pressure (0x9909D0) and a clear cone
            // toward the ball's heading, and in every case the pressure again and the mates around him can refuse.
            Flow crowdGate()
            {
                if (!absBelow(carrier() + kPosX, kFAlong46m))
                    return Flow::Next;
                r.u64(a0, byteOf(kSide));
                r.s32(v1, 0xCB0000);
                r.s32(v1, r.u32(v1) + 21374);
                r.s32(v0, 13);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                bool planInList = r(v1) == r(v0);
                if (!planInList)
                {
                    r.s32(v0, 6);
                    planInList = r(v1) == r(v0);
                }
                if (!planInList)
                {
                    r.s32(v0, 3);
                    planInList = r(v1) == r(v0);
                }
                if (!planInList)
                    r.u64(v1, byteOf(kSide));
                else
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + 21362);
                    r.s32(v0, r.u32(v0) + r.u32(a0));
                    r.u64(v1, g.read<uint8_t>(r.u32(v0)));
                    r.s32(v0, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, r.u32(v0) << 8);
                    r.s32(v0, r.u32(v0) + 640);
                    mult(a1, v0, v0); // (3 * flag + 2.5 m)^2
                    r.u64(a0, r(s3));
                    PES6_CALL(0x9909D0, 0x9411EC); // Pes6Ai_MinIndexedWordBelow(p, limit)
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0) == 0)
                    {
                        r.s32(v0, ballRecord());
                        r.u64(a0, r(s3));
                        r.s32(a2, 12288);
                        r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingB));
                        r.s32(a3, 0x400000);
                        PES6_CALL(0x952420, 0x941210); // Pes6Ai_IsConeClear(p, ball heading, 67.5 deg, 16 m)
                        if (r(v0) != 0)
                            return noShot();
                    }
                    r.u64(v1, byteOf(kSide));
                }
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + 21362);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v1, g.read<uint8_t>(r.u32(v0)));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, r.u32(v0) << 8);
                r.s32(v0, r.u32(v0) + 640);
                mult(a1, v0, v0);
                r.u64(a0, r(s3));
                PES6_CALL(0x9909D0, 0x941250);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) != 0)
                    return Flow::Next;
                r.s32(v0, ballRecord());
                r.u64(a0, r(s3));
                r.s32(a2, kDeg45);
                r.s32(a3, 0x190000);
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingB));
                r.s32(t0, 2);
                PES6_CALL(0x990590, 0x941278); // Pes6Ai_CountMatesInCone(p, ball heading, 45 deg, 6.25 m, own team)
                if (r(v0) != 0)
                    return noShot();
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(v0, 0x60000);
                r.u64(a0, r(s3));
                r.s32(a2, kDeg45);
                r.u64(a3, r(v0) | 0x4000);
                r.s32(t0, 2);
                PES6_CALL(0x990590, 0x941884); // ... along his body, 2.5 m
                if (r(v0) == 0)
                {
                    PES6_BACK(0x94188C, 0x941290);
                    return Flow::Next;
                }
                PES6_BACK(0x941894, 0x941288);
                return noShot();
            }

            // Step 7. He must be the man on the ball; else the ball's two headings must differ by at least 45 degrees.
            Flow ownerGate()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                if (r(v0) == r(v1))
                    return Flow::Next;
                r.s32(v0, ballRecord());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingA));
                r.u64(a0, g.read<uint16_t>(r.u32(v0) + kBallHeadingB));
                PES6_CALL(0x9B3070, 0x9418A4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg45) ? 1 : 0);
                if (r(at) != 0)
                    return noShot();
                PES6_BACK(0x9418B0, 0x9412A4);
                return Flow::Next;
            }

            // The squad-record offsets as the original builds them: a2 = team, v1 = slot, then v0 = the rating byte at
            // +offset and a0 = its low 7 bits, ready for 0x288670(a0, a1 = 40).
            void squadRatingArg(uint32_t offset)
            {
                r.u64(a2, byteOf(kTeam));
                r.s32(a0, 0x590000);
                r.u64(v1, byteOf(kSlot));
                r.s32(a0, r.u32(a0) + 10624);
                r.s32(a1, 40);
                r.s32(v0, r.u32(a2) << 4);
                r.s32(a2, r.u32(v0) - r.u32(a2));
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v1, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(a2) << 3);
                r.s32(a2, r.u32(v0) - r.u32(a2));
                r.s32(v0, r.u32(v1) << 3);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v1, r.u32(a2) << 8);
                r.s32(v0, r.u32(v0) << 3);
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + offset));
                r.u64(a0, r(v0) & 0x7F);
            }

            // Step 8a. With the shot lane open (s0): the team's tactic byte / 10, plus a term from the squad record's
            // skill (bits 3..5 of +0x84 / +0x85) depending on whether the pitch side he is on matches the +0x68 flag and
            // the side's first-man flag. Leaves s1.
            void laneBonus()
            {
                r.u64(a1, byteOf(kTeam));
                r.s32(v1, 0x5A0000);
                r.s32(v0, 0x66660000);
                r.s32(v1, r.u32(v1) + 8552);
                r.u64(v0, r(v0) | 0x6667);
                r.s32(a0, r.u32(a1) << 4);
                r.s32(t1, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(t1) << 2);
                r.s32(a0, r.u32(a0) - r.u32(t1));
                r.s32(a0, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                mult(0, v0, v1);
                r.s32(t0, r.u32(v1) >> 31);
                r.u64(a2, c->hi);
                r.s32(v0, r.u32(t1) << 3);
                r.u64(a3, byteOf(kSlot));
                r.s32(a1, 0x590000);
                r.s32(v0, r.u32(v0) - r.u32(t1));
                r.s32(a1, r.u32(a1) + 10624);
                r.s32(a2, uint32_t(int32_t(r.u32(a2)) >> 2));
                r.u64(a0, 0);
                r.s32(t0, r.u32(a2) + r.u32(t0));
                r.s32(a2, r.u32(v0) << 8);
                r.s32(a1, r.u32(a1) + r.u32(a2));
                r.s32(v0, r.u32(s1) + r.u32(t0)); // tactic byte / 10
                r.s32(a2, r.u32(a3) << 4);
                r.s32(a3, r.u32(a2) - r.u32(a3));
                r.s32(a2, r.u32(a3) << 3);
                r.s32(a2, r.u32(a2) - r.u32(a3));
                r.s32(a2, r.u32(a2) << 3);
                r.s32(t0, r.u32(a2) + r.u32(a1)); // the squad record
                r.u64(a1, g.read<uint8_t>(r.u32(t0) + kSquadShotSkill));
                r.u64(a1, r(a1) << 58);
                r.u64(a3, r(a1) >> 61);
                r.u64(at, r.s(a3) < 7 ? 1 : 0);
                r.u64(v1, 0);
                if (r(at) == 0)
                    r.s32(v1, 1);
                else
                {
                    r.u64(a1, g.read<uint8_t>(r.u32(t0) + kSquadFlagByte));
                    r.u64(a1, r(a1) & 1);
                    r.u64(a1, r(a1) & 1);
                    const bool flagSet = r(a1) != 0;
                    r.s32(a1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                    c->f[1] = floatOf(kPosZ);
                    toFpu(0, 0);
                    c->f[2] = FPU_CVT_S_W(int32_t(r.u32(a1)));
                    c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
                    // flag set: v1 = 1 when he is on the negative side across the pitch (z * dir < 0); flag clear:
                    // v1 = 1 unless z * dir <= 0 (so 1 on the positive side or when unordered)
                    if (flagSet)
                    {
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                            r.s32(v1, 1);
                    }
                    else
                    {
                        if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                            r.s32(v1, 1);
                    }
                    r.u64(a2, byteOf(kSide));
                    r.s32(a1, 0xCB0000);
                    r.s32(a1, r.u32(a1) + 21362);
                    r.s32(a1, r.u32(a1) + r.u32(a2));
                    r.u64(a1, g.read<uint8_t>(r.u32(a1)));
                    if (r(a1) != 0)
                        r.u64(v1, r(v1) ^ 1);
                }
                if (r(v1) != 0)
                    r.s32(a0, 1);
                if (r(a0) == 0)
                {
                    r.u64(a0, g.read<uint8_t>(r.u32(t0) + kSquadShotSkill2));
                    r.s32(v1, 7);
                    r.u64(a0, r(a0) << 58);
                    r.u64(a0, r(a0) >> 61);
                    r.s32(a0, r.u32(v1) - r.u32(a0));
                    r.s32(v1, r.u32(a0) << 2);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(s1, r.u32(v0) - r.u32(v1));
                }
                else
                {
                    r.u64(at, r.s(a3) < 7 ? 1 : 0);
                    r.s32(s1, r.u32(v0) + 20);
                    if (r(at) != 0)
                    {
                        r.s32(v0, 7);
                        r.s32(v1, r.u32(v0) - r.u32(a3));
                        r.s32(v0, r.u32(v1) << 2);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(v0, r.u32(v0) << 1);
                        r.s32(s1, r.u32(s1) + r.u32(v0));
                    }
                }
            }

            // Step 8b. The score. Returns Stopped when the scheduler stopped at a call or a backward branch.
            Flow buildScore()
            {
                r.u64(s1, 0);
                if (r(s0) != 0)
                    laneBonus();

                // +10 per lane when the 7 m cone across toward the centre line is blocked
                if (r(s0) != 0)
                {
                    c->f[1] = floatOf(kPosZ);
                    toFpu(0, 0);
                    const bool negative = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    r.s32(v0, negative ? uint32_t(-1) : 1u);
                    r.s32(v1, r.u32(v0) << 14);
                    r.u64(a0, r(s3));
                    r.s32(v0, kDeg180);
                    r.s32(a2, kDeg90);
                    r.s32(v0, r.u32(v0) - r.u32(v1));
                    r.s32(a3, 0x310000);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x952420, 0x941474); // Pes6Ai_IsConeClear(p, across heading, 90 deg, 7 m)
                    if (r(v0) == 0)
                    {
                        r.u64(v1, r(s0) & 0xFF);
                        r.s32(v0, r.u32(v1) << 2);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(v0, r.u32(v0) << 1);
                        r.s32(s1, r.u32(s1) + r.u32(v0));
                    }
                }

                // +20 per lane beyond 36.1 m along x when his position 32 ticks ahead falls back inside it
                c->f[4] = floatOf(kPosX);
                c->f[0] = FPU_ABS_S(c->f[4]);
                r.s32(v0, kFAlong36m);
                toFpu(3, kFAlong36m);
                if (r.compare(FPU_C_OLT_S(c->f[3], c->f[0])))
                {
                    c->f[2] = floatOf(kVelX);
                    r.s32(v0, kFLookAhead);
                    toFpu(0, 0);
                    toFpu(1, kFLookAhead);
                    c->f_acc = FPU_ADD_S(c->f[0], c->f[4]);
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[2]));
                    c->f[0] = FPU_ABS_S(c->f[0]);
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[3])))
                    {
                        r.u64(v1, r(s0) & 0xFF);
                        r.s32(v0, r.u32(v1) << 2);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(v0, r.u32(v0) << 2);
                        r.s32(s1, r.u32(s1) + r.u32(v0));
                    }
                }

                // the attack rating when the ball's heading is within 45 degrees of his body
                r.s32(v0, ballRecord());
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingB));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x941504);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg45) ? 1 : 0);
                if (r(at) != 0)
                {
                    squadRatingArg(kSquadAttack);
                    PES6_CALL(0x288670, 0x941564); // rating rescale(rating & 0x7F, 40)
                    r.s32(v1, 0x66660000);
                    r.u64(v1, r(v1) | 0x6667);
                    mult(0, v1, v0);
                    r.s32(v1, r.u32(v0) >> 31);
                    r.u64(v0, c->hi);
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 2));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(s1, r.u32(s1) + r.u32(v0)); // + rescaled attack / 10
                }

                // two dice on the tactic row slots, +10 each
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x941590); // Pes6Random_Below(100)
                r.u64(s4, r(v0));
                r.u64(a0, r(s3));
                r.s32(a1, 1);
                PES6_CALL(0x962900, 0x9415A0); // Pes6Tactic_RowSlotLookup(p, 1)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s4) < r.s(v0) ? 1 : 0);
                if (r(at) == 0)
                {
                    r.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0x9418C0);
                    r.u64(s4, r(v0));
                    r.u64(a0, r(s3));
                    r.s32(a1, 13);
                    PES6_CALL(0x962900, 0x9418D0); // slot 13
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(s4) < r.s(v0) ? 1 : 0);
                    if (r(at) == 0)
                        PES6_BACK(0x9418E0, 0x9415BC);
                    else
                    {
                        r.s32(s1, r.u32(s1) + 10);
                        PES6_BACK(0x9418E8, 0x9415BC);
                    }
                }
                else
                    r.s32(s1, r.u32(s1) + 10);

                // +10 when the side's saved heading is within 90 degrees of his body
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + 21382);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a1, g.read<uint16_t>(r.u32(v0)));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x9415D4);
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kDeg90) + 1 ? 1 : 0);
                if (r(at) == 0)
                    r.s32(s1, r.u32(s1) + 10);

                // + 4 x the slot of the key-6 man when he stands in the opponents' box
                r.u64(a0, byteOf(kTeam));
                r.s32(a1, 6);
                PES6_CALL(0x9627B0, 0x9415F4); // Pes6Squad_FindOnPitchByKey(team, 6)
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0) != 0)
                {
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 255);
                    if (r(v1) == r(v0))
                        r.s32(a0, 1);
                    else
                    {
                        r.s32(v0, 23);
                        divide(c, int32_t(r.u32(v1)), 23);
                        r.u64(a0, c->hi);
                    }
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v0, r.u32(v0) + uint32_t(-6736));
                    r.s32(v1, r.u32(v1) << 6);
                    r.s32(s4, r.u32(v0) + r.u32(v1)); // the player record 0x58E5B0 + 576 * (id % 23)
                    r.u64(v0, g.read<uint8_t>(r.u32(s4)));
                    if (r(v0) != 0)
                    {
                        r.u64(a0, r(s4));
                        PES6_CALL(0x98F290, 0x941648); // in the opponents' box
                        if (r(v0) != 0)
                        {
                            r.u64(a0, r(s4));
                            r.s32(a1, 6);
                            PES6_CALL(0x962900, 0x94165C);
                            r.u64(v0, r(v0) & 0xFF);
                            r.s32(v0, r.u32(v0) << 2);
                            r.s32(s1, r.u32(s1) + r.u32(v0));
                        }
                    }
                }

                // +10 when beyond 47.1 m along x with the aim within 33.75 degrees of the body
                if (!absBelow(carrier() + kPosX, kFAlong47m, true))
                {
                    r.u64(a0, halfOf(kAimHeading));
                    r.u64(a1, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x9418F0);
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < int64_t(kDeg33) ? 1 : 0);
                    if (r(at) == 0)
                        PES6_BACK(0x941900, 0x941694);
                    else
                    {
                        r.s32(s1, r.u32(s1) + 10);
                        PES6_BACK(0x941908, 0x941694);
                    }
                }

                // +100 with the first-man flag and the lane when the side timer passed 256 frames
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + 21362);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0) != 0 && r(s0) != 0)
                {
                    r.s32(v0, 0xCB0000);
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v0) + 21344);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(s4, g.read<uint32_t>(r.u32(v0)));
                    r.s32(a0, kFrames256);
                    PES6_CALL(0x2AE670, 0x9416CC);
                    r.u64(at, r(v0) < r(s4) ? 1 : 0);
                    if (r(at) != 0)
                        r.s32(s1, r.u32(s1) + 100);
                }

                // clamp to 0..100 and store
                r.u64(at, r.s(s1) < 101 ? 1 : 0);
                if (r(at) == 0)
                    r.s32(s1, 100);
                if (int32_t(r.u32(s1)) < 0)
                    r.u64(s1, 0);
                g.write<uint32_t>(r.u32(s2), r.u32(s1));
                return Flow::Next;
            }

            // Step 9. The bearing to the penalty spot (s2) and the heading limit s4 (98.4 degrees inside 36.1 m, else
            // 90, up to 123.75 with clear cones and a dice roll of score / 2 percent); the carrier's body must be
            // within the limit of s5.
            Flow headingLimit()
            {
                r.s32(v0, 0x46260000);
                r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                r.u64(v0, r(v0) | 0x6400);
                toFpu(0, r.u32(v0));
                c->f[12] = floatOf(kPosX);
                c->f[13] = floatOf(kPosZ);
                toFpu(15, 0);
                c->f[1] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                c->f[14] = FPU_MUL_S(c->f[0], c->f[1]);
                PES6_CALL(0x9B34C0, 0x94172C); // Pes6Math_PointBearing((x, z) -> (41.6 m * direction, 0))
                c->f[0] = floatOf(kPosX);
                r.u64(s2, r(v0) & 0xFFFF);
                if (absBelow(carrier() + kPosX, kFAlong36m, true))
                    r.u64(s4, 17920);
                else
                {
                    r.u64(v1, byteOf(kSide));
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + 21392);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    r.u64(s4, kDeg90);
                    if (r(v0) == 0 && r(s0) != 0)
                    {
                        r.u64(a0, r(s3));
                        r.u64(a1, r(s2));
                        r.s32(a2, 4096);
                        r.s32(a3, 0x190000);
                        PES6_CALL(0x952420, 0x941788); // cone toward the spot, 22.5 deg, 6.25 m
                        if (r(v0) != 0)
                        {
                            r.u64(a0, r(s3));
                            r.u64(a1, r(s2));
                            r.s32(a2, 12288);
                            r.s32(a3, 0x190000);
                            PES6_CALL(0x952420, 0x9417A4); // ... 67.5 deg
                            if (r(v0) == 0)
                                r.u64(s4, 22528);
                            else
                            {
                                r.u64(v1, byteOf(kSide));
                                r.s32(v0, g.read<uint32_t>(r.u32(gp) - 31080u));
                                r.s32(v0, r.u32(v0) + r.u32(v1));
                                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                                if (r(v0) == 0)
                                {
                                    r.s32(v0, uint32_t(int32_t(r.u32(s1)) >> 1));
                                    if (int32_t(r.u32(s1)) < 0)
                                    {
                                        r.s32(v0, r.u32(s1) + 1);
                                        r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 1));
                                    }
                                    r.u64(a0, r(v0) << 48);
                                    r.u64(a0, uint64_t(int64_t(r(a0)) >> 48));
                                    PES6_CALL(0xBBB780, 0x9417E0); // Pes6Random_RollPercentBelow(score / 2)
                                    if (r(v0) != 0)
                                        r.u64(s4, 22528);
                                }
                            }
                        }
                    }
                }
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(s5));
                PES6_CALL(0x9B3070, 0x9417F8);
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v0, r(s4) & 0xFFFF);
                r.u64(at, r.s(v0) < r.s(v1) ? 1 : 0);
                if (r(at) != 0)
                    return noShot();
                r.s32(v0, 0x51EB0000); // delay slot of the likely branch
                return Flow::Next;
            }

            // Step 10. Four cones toward the penalty spot that shrink with the score; each blocked one is a no shot (the
            // original jumps back to its "return 0" at 0x941814).
            Flow spotCones()
            {
                r.s32(s4, r.u32(s1) << 8);
                r.u64(v0, r(v0) | 0x851F);
                mult(0, v0, s4);
                r.s32(a2, r.u32(s4) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, 2048);
                r.u64(a0, r(s3));
                r.u64(a1, r(s2));
                r.s32(a3, 0x400000);
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 3));
                r.s32(v1, r.u32(v1) + r.u32(a2));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x941944); // width 2048 - score * 256 / 100, 8 m
                if (r(v0) == 0)
                {
                    PES6_BACK(0x94194C, 0x941814);
                    return noShot();
                }
                r.s32(v0, 0x66660000);
                r.u64(v0, r(v0) | 0x6667);
                mult(0, v0, s4);
                r.s32(a2, r.u32(s4) >> 31);
                r.u64(v1, c->hi);
                r.s32(v0, 3072);
                r.u64(a0, r(s3));
                r.u64(a1, r(s2));
                r.s32(a3, 0x100000);
                r.s32(v1, uint32_t(int32_t(r.u32(v1)) >> 3));
                r.s32(v1, r.u32(v1) + r.u32(a2));
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x941988); // width 3072 - score * 256 / 20, 4 m
                if (r(v0) == 0)
                {
                    PES6_BACK(0x941990, 0x941814);
                    return noShot();
                }
                r.s32(v0, 0x88880000);
                r.u64(v0, r(v0) | 0x8889);
                mult(0, v0, s4);
                r.s32(t0, r.u32(s4) >> 31);
                r.u64(a2, c->hi);
                r.s32(v0, 0x60000);
                r.u64(a3, r(v0) | 0x4000);
                r.s32(v1, 6144);
                r.u64(a0, r(s3));
                r.u64(a1, r(s2));
                r.s32(a2, r.u32(a2) + r.u32(s4));
                r.s32(v0, uint32_t(int32_t(r.u32(a2)) >> 3));
                r.s32(v0, r.u32(v0) + r.u32(t0));
                r.s32(v0, r.u32(v1) - r.u32(v0));
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x9419D4); // width 6144 - score * 256 / 15, 2.5 m
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9419DC, 0x941814);
                    return noShot();
                }
                r.s32(v0, 0x66660000);
                r.u64(v0, r(v0) | 0x6667);
                mult(0, v0, s4);
                r.s32(t0, r.u32(s4) >> 31);
                r.u64(a2, c->hi);
                r.s32(v0, 0x20000);
                r.u64(a3, r(v0) | 0x4000);
                r.s32(v1, 10240);
                r.u64(a0, r(s3));
                r.u64(a1, r(s2));
                r.s32(a2, uint32_t(int32_t(r.u32(a2)) >> 2));
                r.s32(v0, r.u32(a2) + r.u32(t0));
                r.s32(v0, r.u32(v1) - r.u32(v0));
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x941A1C); // width 10240 - score * 256 / 10, 1.5 m
                if (r(v0) == 0)
                {
                    PES6_BACK(0x941A24, 0x941814);
                    return noShot();
                }
                return Flow::Next;
            }

            // Step 11. The last dice on two squad attributes against the score, then the shot is queued.
            Flow finalDiceAndRequest()
            {
                squadRatingArg(kSquadAttack);
                PES6_CALL(0x288670, 0x941A74);
                r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 2));
                if (int32_t(r.u32(v0)) < 0)
                {
                    r.s32(v0, r.u32(v0) + 3);
                    r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 2));
                }
                r.s32(v0, 50);
                r.u64(a2, byteOf(kTeam));
                r.s32(s4, r.u32(v0) - r.u32(v1));
                r.s32(a0, 0x590000);
                r.u64(v1, byteOf(kSlot));
                r.s32(a0, r.u32(a0) + 10624);
                r.s32(a1, 40);
                r.s32(v0, r.u32(a2) << 4);
                r.s32(a3, r.u32(v0) - r.u32(a2));
                r.s32(v0, r.u32(v1) << 4);
                r.s32(a2, r.u32(a3) << 3);
                r.s32(v1, r.u32(v0) - r.u32(v1));
                r.s32(a2, r.u32(a2) - r.u32(a3));
                r.s32(v0, r.u32(v1) << 3);
                r.s32(a2, r.u32(a2) << 8);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(a0, r.u32(a0) + r.u32(a2));
                r.s32(v0, r.u32(v0) << 3);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kSquadFinishing));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x941ADC);
                r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 2));
                if (int32_t(r.u32(v0)) < 0)
                {
                    r.s32(v0, r.u32(v0) + 3);
                    r.s32(v1, uint32_t(int32_t(r.u32(v0)) >> 2));
                }
                r.s32(a0, r.u32(s4) - r.u32(v1));
                PES6_CALL(0xBBB8C0, 0x941AF4); // Pes6Random_Below(50 - attack / 4 - finishing / 4)
                r.u64(at, r.s(s1) < r.s(v0) ? 1 : 0);
                if (r(at) != 0)
                {
                    r.u64(v1, byteOf(kSide));
                    r.s32(v0, 0xCB0000);
                    r.s32(v0, r.u32(v0) + 21362);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0x941B1C, 0x941814);
                        return noShot();
                    }
                }
                if (r(s0) == 0)
                {
                    PES6_BACK(0x941B24, 0x941814);
                    return noShot();
                }
                r.u64(v1, byteOf(kSide));
                r.s32(v0, 0xCB0000);
                r.s32(v0, r.u32(v0) + 21362);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                bool eventRequest = r(v0) != 0;
                if (!eventRequest)
                {
                    r.u64(a1, r(s2));
                    r.u64(a0, r(s3));
                    r.s32(a2, kDeg45);
                    r.s32(a3, 0x100000);
                    PES6_CALL(0x952420, 0x941B54); // cone toward the spot, 45 deg, 4 m
                    eventRequest = r(v0) != 0;
                }
                if (!eventRequest)
                {
                    r.u64(v0, halfOf(kAimHeading));
                    r.u64(a0, r(s3));
                    r.s32(a2, kDeg45);
                    r.s32(a3, 0x400000);
                    r.s32(v0, r.u32(v0) + 32767);
                    r.s32(v0, r.u32(v0) + 1);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x952420, 0x941B7C); // cone behind the aim, 45 deg, 8 m
                    eventRequest = r(v0) == 0;
                    if (!eventRequest)
                    {
                        r.u64(a0, r(s3));
                        r.s32(a1, 3);
                        r.s32(a2, 2);
                        PES6_CALL(0x961660, 0x941B94); // Pes6Ai_StartCarry(p, 3, 2)
                        r.s32(v0, 1);
                        return Flow::Leave;
                    }
                }
                r.u64(a0, r(s3));
                r.s32(a1, 4);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x941BAC); // Pes6Match_FindOrAddEventRecord(p, 4, 255)
                PES6_BACK(0x941BB4, 0x941B9C);
                r.s32(v0, 1);
                return Flow::Leave;
            }

            Flow run()
            {
                Flow f;
                if ((f = openingBearing()) != Flow::Next)
                    return f;
                if ((f = ballStateAndPhaseGate()) != Flow::Next)
                    return f;
                if ((f = positionGates()) != Flow::Next)
                    return f;
                if ((f = shotLaneAndTimer()) != Flow::Next)
                    return f;
                if ((f = classGate()) != Flow::Next)
                    return f;
                if (r(s1) != 0)
                    return forcedShot(); // bnezl s1: the delay slot loads the score 100 (done there)
                if ((f = crowdGate()) != Flow::Next)
                    return f;
                if ((f = ownerGate()) != Flow::Next)
                    return f;
                if ((f = buildScore()) != Flow::Next)
                    return f;
                if ((f = headingLimit()) != Flow::Next)
                    return f;
                if ((f = spotCones()) != Flow::Next)
                    return f;
                return finalDiceAndRequest();
            }
        };

        // 0x940D30. Pes6Ai_CarrierShotAttempt(p, int *score).
        Result carrierShotAttempt(Guest &g)
        {
            Frame frame{g, 112, 96, 6};
            if (!frame.enter())
                return Result::Declined;
            ShotTick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x941BD8);
        }

#undef PES6_CALL
#undef PES6_BACK
    }

    void addAtoms4Rewrites()
    {
        auto atom = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "at4x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        atom("Pes6Ai_CarrierShotAttempt", 0x940D30, carrierShotAttempt, 1u << v0);
    }
}
