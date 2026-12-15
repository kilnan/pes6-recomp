// The goalkeeper's state machine, 0x9E02F0 (game.ovl): Pes6Ai_KeeperTick.
//
// 0x9E02F0 is the per-tick "class step" of a match player record (docs/AI_API.md section 9, docs/GAME_AI.md section
// 12). The record's class byte (+0x16) says what the player is doing; the keeper lives in the classes 128..173, and
// the function is also the step of the players who are on the ball or receiving it (2, 11, 14, 19, 25, 27, 65). It is
// called twice per tick (the two keeper places) and does not decide by itself: it asks the game's choosers
//     0xC567F0  "Point"   where the keeper should stand (written to the ball object +0x1454 / +0x145C),
//     0x9BFEB0  "Stance"  whether the keeper acts (+0xB0 bit 0x10000),
//     0x9DDCF0 / 0x9DF1F0 / 0x9DFC70  "React"  the counters of the reaction,
//     0x9DFF20  "Action"  whether to start a keeper action (dive, claim, save, release) and which,
// and executes the answers: the class transitions (128 -> 130, 157 -> 24 / 130 / 0, ...), the start of the motion
// (0x209A00 + 0x207390), the copies of the point into +0x88 / +0x8C / +0x1CE / +0x1D0.
//
// Shape of one call
//   1. the class ladder: the class byte goes through a chain of "li a0,K; beq v1,a0" tests (a0 keeps the last constant
//      tried), which picks one of the entry steps below, or ends the call at once (many classes do nothing here);
//   2. the entry steps decide whether the player stays in his class or switches to class 130 (the keeper at his own
//      spot: the point is the player's own position), 128, 65 (clearance) or 24; some of them end the call;
//   3. the common tail (0x9E0A4C): the reaction counter +0xAC and the point-ahead field +0xA8 are refreshed, the
//      opposing first man's threat (0x9C4E20), whether the keeper may handle the ball (0x9BF770) and whether the ball
//      heads into the goal (0x9BD8A0) are stored; then
//        - the ball is live (in play, play phase 5, or the restart flag 0x591F11 set): the stance / point / reaction
//          choosers run and the class decides what is executed (hold the point, start an action, ...),
//        - the ball is dead: a keeper in 157 goes back to 130, in 130 asks for his point (0xC567F0) and takes it as
//          his target (class 163);
//   4. the keeper in class 157 ("ready") that has not caught the ball can switch to 130 or to the timed class 24, and
//      the tail of the call refreshes the keeper's point on the ball object: kept when it has hardly moved from the
//      stored target, clamped to +-52.1 m along the pitch (and to +-2.67 m across it when the keeper's own x is
//      behind -52.6 m), and finally checked against the opposing first man's record (0x9D8100); when that answers
//      no, the point and the target are put back as they were.
//
// Conventions: headings are u16 with 0x10000 = a full turn, distances are in 1/256 of a metre (value / 256 m; squared
// distances in the same unit squared), hex offsets. The function is resumable: every call goes through the table with
// its own original call site (PES6_CALL), every backward branch of the original, taken, is a PES6_BACK (32 cycles and
// a possible stop) with the original resume label; the structured code continues with the step that starts there. All
// registers (including the 128-bit halves, kept by the 64-bit setters), HI/LO, the FPU registers and FCR31 are left
// as the original leaves them, because the callees read the arguments and the later code can see the scratch
// registers. Constants that the original loads into a register and never uses again are still loaded (the register
// is visible afterwards).
//
// Unreachable code of the original that is not written: `bltz` on a byte (a zero-extended `lbu` is never negative:
// the unsigned-to-float branch of the four `lbu` + `cvt.s.w` pairs), and the fall-through of `bne a0,a1` at 0x9E0C6C
// (a0 != a1 was established at 0x9E0C20).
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
            // div rs, rt with a positive constant divisor: HI = remainder, LO = quotient (as the recompiled code)
            void divide(uint32_t dividend, uint32_t divisor)
            {
                c->lo = uint64_t(int64_t(int32_t(dividend) / int32_t(divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend) % int32_t(divisor)));
            }
            // mult rd, rs, rt: the three-operand form, HI/LO and rd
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

        // The 64-byte frame: ra at +0x30, s1 and s0 below it (128 bit each), f23..f20 at +0x0C..+0x00.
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

        // What a step tells the tick to do next.
        enum class Flow
        {
            Next,    // nothing decided here: go on with the next step
            Leave,   // the call is over: the epilogue at 0x9E1BA0
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the player record (MatchPlayer) -----------------------------------------------------------------
        constexpr uint32_t kId = 0x00;               // u8 player id (the keeper of a side is 1 / 12)
        constexpr uint32_t kMotion = 0x04;           // ptr animation actor (+4: its clip, +0x38 the frame, +0x2D byte)
        constexpr uint32_t kSide = 0x13;             // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;    // s16 +1 / -1: the way he attacks along x
        constexpr uint32_t kClass = 0x16;            // u8 the action class (see the groups below)
        constexpr uint32_t kSubState = 0x18;         // u16 sub-state of the class (0 = just entered)
        constexpr uint32_t kRequest = 0x1A;          // u16 pending request (255 = none, 65 = clearance)
        constexpr uint32_t kBallDistance = 0x1C;     // s32 distance to the ball (1/256 m)
        constexpr uint32_t kControlled = 0x24;       // u8 a human pad is controlling him
        constexpr uint32_t kHeading = 0x26;          // u16
        constexpr uint32_t kReactionTimer = 0x46;    // u8 countdown (frames converted to ticks, 0x2AE670)
        constexpr uint32_t kPointCase = 0x4A;        // u8 the case of the "Point" question (0xCB4750 table)
        constexpr uint32_t kCanHandle = 0x4C;        // u8 0x9BF770: may the keeper handle the ball
        constexpr uint32_t kThreatMask = 0x4D;       // u8 0x9C4E20: the opposing first man's threat
        constexpr uint32_t kHeadingIntoGoal = 0x30;  // u16 0x9BD8A0: the ball heads into the goal
        constexpr uint32_t kWindupTick = 0x3E;       // u8
        constexpr uint32_t kMotionFlag = 0x45;       // u8 cleared when he steps into a new class
        constexpr uint32_t kMotionArg = 0x50;        // u8 copied to the actor +0x2D after the motion start
        constexpr uint32_t kPointAhead = 0xA8;       // s32 copy of kAimHeadingWord
        constexpr uint32_t kMotionId = 0xA4;         // u16 the motion the action chooser selected
        constexpr uint32_t kReactionCounter = 0xAC;  // s32 counts down to 0 (reloaded from 0x5926DC)
        constexpr uint32_t kActFlags = 0xB0;         // u32 bit 0x10000: the keeper acts (the "Stance" answer)
        constexpr uint32_t kPosX = 0xE0;             // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;             // float, across the pitch
        constexpr uint32_t kPointCopyX = 0x88;       // float copy of the point
        constexpr uint32_t kPointCopyZ = 0x8C;       // float
        constexpr uint32_t kAimHeadingWord = 0x10C;  // u16
        constexpr uint32_t kTargetX = 0x1CE;         // s16 the point he heads for, integer
        constexpr uint32_t kTargetZ = 0x1D0;         // s16
        constexpr uint32_t kHeldFlag = 0x1DD;        // u8 1 = the ball is held

        // ---- the ball object (the pointer at gp - 32252) ----------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;   // gp-relative
        constexpr uint32_t kBallSpeed = 0x10;        // float
        constexpr uint32_t kBallPackedValue = 0x50;  // s32
        constexpr uint32_t kBallHeading = 0x58;      // u16
        constexpr uint32_t kBallActFlag = 0x70;      // u8 set to 1 / 0 by the keeper classes
        constexpr uint32_t kBallAction = 0x84;       // u16 (11 = in the air / a ball action)
        constexpr uint32_t kBallPredictedX = 0x47C;  // float[tick byte]: where the ball will be, along the pitch
        constexpr uint32_t kBallPredictedZ = 0xB7C;  // float[tick byte]: across the pitch
        constexpr uint32_t kKeeperPointX = 0x1454;   // float: the point the keeper should stand on ("Point" answer)
        constexpr uint32_t kKeeperPointZ = 0x145C;   // float

        // ---- globals ----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallCarrierId = 0x591E4C;     // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kControlledIdA = 0x591E18;     // u8 id the players' controller A is on
        constexpr uint32_t kControlledIdB = 0x591E19;     // u8 id the players' controller B is on
        constexpr uint32_t kFirstManBySide = 0x591E4F;    // u8[2 * side]: the side's first man to the ball (id)
        constexpr uint32_t kRestartFlag = 0x591F11;       // u8
        constexpr uint32_t kPlayPhase = 0x591F24;         // u8 (5 = the ball is in play)
        constexpr uint32_t kPhaseByte = 0x591C09;         // u8
        constexpr uint32_t kPlayerRecords = 0x58E5B0;     // 23 records of 576 bytes (0x240), indexed id % 23
        constexpr uint32_t kPadSlotTable = 0x592800;      // 8 records of 40 bytes (+3 / +4 bytes read here)
        // 0x5926DC..0x5926FF is a frames-to-ticks table (bytes); 0x5926D8 is the float the ticks are compared with
        constexpr uint32_t kTickThreshold = 0x5926D8;     // float: a tick count above it means "not yet"
        constexpr uint32_t kReactionReload = 0x5926DC;    // u8 reload value of the reaction counter / timers
        constexpr uint32_t kTickByteE0 = 0x5926E0;        // u8 ticks (class 65: nobody on the ball)
        constexpr uint32_t kTickByteE4 = 0x5926E4;        // u8 ticks (point-ahead refresh, class 69)
        constexpr uint32_t kTickByteE6 = 0x5926E6;        // u8 index into the ball prediction arrays
        constexpr uint32_t kReactionLimit = 0x5926EC;     // u8 the reaction counter's limit
        constexpr uint32_t kTickByteF0 = 0x5926F0;        // u8 index into the ball prediction (x) array

        // ---- class numbers (the ones the ladders test) ------------------------------------------------------------
        constexpr uint8_t kClassNone = 0;
        constexpr uint8_t kClassClearance = 65;          // the keeper clears (docs/GAME_PLAYERS.md)
        constexpr uint8_t kClassKeeperStart = 128;       // 128 -> 130 at his own spot
        constexpr uint8_t kClassKeeperPositioning = 130; // the keeper stands on the point 0xC567F0 gives him
        constexpr uint8_t kClassKeeperReady = 157;       // "ready" (stance answer), 157 -> 24 / 130
        constexpr uint8_t kClassKeeperAfterPoint = 163;
        constexpr uint8_t kClassKeeperTimed = 24;        // the timed class that class 157 enters (a dive timer runs)

        // float constants, as bit patterns (the original builds them with lui + ori)
        constexpr uint32_t kHalfLengthLimit = 0x46506400;      //  13337.0 = 52.1 m: the point's x limit
        constexpr uint32_t kHalfLengthLimitNeg = 0xC6506400;   // -13337.0
        constexpr uint32_t kGoalLineLimitNeg = 0xC6526400;     // -13465.0 = -52.6 m
        constexpr uint32_t kGoalWidth = 0x442AC000;            //    683.0 = 2.67 m: the point's z limit
        constexpr uint32_t kGoalWidthNeg = 0xC42AC000;         //   -683.0
        constexpr uint32_t kLaneLimit = 0x446AC000;            //    939.0 = 3.67 m
        constexpr uint32_t kPointMoveLimitSq = 0x14401;        // (1.125 m)^2 + 1: the point has not moved

        // What the first ladder (the class byte against its list) leads to.
        enum class Entry
        {
            RequestNone,      // 0x9E0A44: no request, then the common tail
            Class69,          // 0x9E09D8
            ContactRelease,   // 0x9E09B0: 0x9983C0(p, 4) for the man on the ball
            Class7,           // 0x9E08A8
            BallPlayer,       // 0x9E07E8: classes 4..11, 64
            BallPlayerNear,   // 0x9E07B4: classes 2 and 14
            Receiving,        // 0x9E06C4: classes 0, 1, 3, 19, 25, 27
            Class65,          // 0x9E0664
            Idle,             // the end of the call (nothing to do in this class)
            Class12,          // 0x9E0640
        };
        struct LadderStep
        {
            uint8_t cls;
            Entry entry;
        };
        constexpr LadderStep kClassLadder[] = {
            {150, Entry::RequestNone}, {137, Entry::RequestNone}, {158, Entry::RequestNone}, {131, Entry::RequestNone},
            {17, Entry::RequestNone}, {147, Entry::RequestNone}, {143, Entry::RequestNone}, {138, Entry::RequestNone},
            {130, Entry::RequestNone}, {163, Entry::RequestNone}, {157, Entry::RequestNone},
            {69, Entry::Class69},
            {145, Entry::ContactRelease}, {135, Entry::ContactRelease}, {132, Entry::ContactRelease},
            {129, Entry::ContactRelease}, {151, Entry::ContactRelease}, {149, Entry::ContactRelease},
            {146, Entry::ContactRelease}, {148, Entry::ContactRelease},
            {7, Entry::Class7},
            {64, Entry::BallPlayer}, {11, Entry::BallPlayer}, {6, Entry::BallPlayer}, {9, Entry::BallPlayer},
            {5, Entry::BallPlayer}, {8, Entry::BallPlayer}, {4, Entry::BallPlayer}, {10, Entry::BallPlayer},
            {2, Entry::BallPlayerNear}, {14, Entry::BallPlayerNear},
            {27, Entry::Receiving}, {25, Entry::Receiving}, {19, Entry::Receiving}, {3, Entry::Receiving},
            {1, Entry::Receiving},
            {0, Entry::Receiving}, // `beqz v1`: no constant is loaded, a0 keeps the 1 of the test before
            {65, Entry::Class65},
            {66, Entry::Idle}, {42, Entry::Idle}, {41, Entry::Idle}, {40, Entry::Idle}, {39, Entry::Idle},
            {38, Entry::Idle}, {37, Entry::Idle}, {36, Entry::Idle}, {45, Entry::Idle}, {49, Entry::Idle},
            {47, Entry::Idle}, {48, Entry::Idle}, {34, Entry::Idle}, {33, Entry::Idle}, {32, Entry::Idle},
            {31, Entry::Idle}, {30, Entry::Idle}, {68, Entry::Idle}, {253, Entry::Idle}, {153, Entry::Idle},
            {54, Entry::Idle}, {46, Entry::Idle}, {255, Entry::Idle}, {51, Entry::Idle}, {16, Entry::Idle},
            {20, Entry::Idle}, {13, Entry::Idle}, {24, Entry::Idle},
            {12, Entry::Class12},
        };
        // The four exits of a pad-slot flag block: the sites of its backward `b` jumps and where they go.
        struct PadFlagExits
        {
            uint32_t call;         // the 0x997E10 call site
            uint32_t noSlot;       // slot 255: flag 0
            uint32_t smallByte;    // record byte +3 below 2: flag 1
            uint32_t secondZero;   // record byte +4 zero: flag 0
            uint32_t secondSet;    // record byte +4 set: flag 1
            uint32_t resume;       // the label they all jump back to
        };

        struct KeeperTick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit KeeperTick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            // ---- accessors -------------------------------------------------------------------------------------
            uint32_t self() const { return r.u32(s1); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(self() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(self() + off); }
            int16_t shortOf(uint32_t off) const { return g.read<int16_t>(self() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(self() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(self() + off); }
            void putByte(uint32_t off, uint32_t v) { g.write<uint8_t>(self() + off, uint8_t(v)); }
            void putHalf(uint32_t off, uint32_t v) { g.write<uint16_t>(self() + off, uint16_t(v)); }
            void putWord(uint32_t off, uint32_t v) { g.write<uint32_t>(self() + off, v); }
            void putFloat(uint32_t off, float v) { g.write<float>(self() + off, v); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }
            uint8_t global8(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint32_t ballId() const { return global8(kBallCarrierId); }

            // ---- FPU glue (the macros of the recompiled code) -----------------------------------------------------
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
            // `lui reg,hi; ori reg,reg,lo`: a float constant in a register
            void luiOri(int reg, uint32_t bits)
            {
                r.s32(reg, bits & 0xFFFF0000u);
                r.u64(reg, r(reg) | (bits & 0xFFFFu));
            }
            // The byte table of the player records: index = byte % 23 (255 = none: record 1), the 0x240-byte record
            // address is built by the callers in their own registers, as the original does.
            void recordIndex(int dst, int work)
            {
                if (r(work) == 255)
                {
                    r.s32(dst, 1);
                }
                else
                {
                    r.s32(v0, 23);
                    r.divide(r.u32(work), 23);
                    r.u64(dst, c->hi);
                }
            }

            // ---- the class step: entry -------------------------------------------------------------------------
            Flow run()
            {
                r.u64(s1, r(a0));
                r.u64(v1, byteOf(kClass));
                Entry entry = Entry::Idle;
                bool matched = false;
                for (const LadderStep &step : kClassLadder)
                {
                    bool hit;
                    if (step.cls == 0)
                    {
                        hit = r(v1) == 0;
                    }
                    else
                    {
                        r.s32(a0, step.cls);
                        hit = r(v1) == r(a0);
                    }
                    if (hit)
                    {
                        entry = step.entry;
                        matched = true;
                        break;
                    }
                }
                if (!matched)
                    return Flow::Leave; // an unknown class: the ladder ended with a0 = 12
                switch (entry)
                {
                case Entry::RequestNone:
                    r.s32(v0, 255);
                    putHalf(kRequest, 255);
                    return commonTail();
                case Entry::Class69:
                    return class69();
                case Entry::ContactRelease:
                    return contactRelease();
                case Entry::Class7:
                    return class7();
                case Entry::BallPlayer:
                    return ballPlayer();
                case Entry::BallPlayerNear:
                    return ballPlayerNear();
                case Entry::Receiving:
                    return receiving();
                case Entry::Class65:
                    return class65();
                case Entry::Class12:
                    return class12();
                case Entry::Idle:
                    break;
                }
                return Flow::Leave;
            }

            // ---- small shared actions ------------------------------------------------------------------------
            // The player steps into class 130 at his own spot: the integer target is his position, the motion flag
            // is cleared, the class is 130 and the sub-state 0 (0x9E0974, 0x9E10A0, 0x9E11F4, 0x9E0E58).
            void stepToPositioningAtOwnSpot()
            {
                lwc1(0, self() + kPosX);
                r.s32(v0, kClassKeeperPositioning);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                putHalf(kTargetX, r.u32(v1));
                lwc1(0, self() + kPosZ);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                putHalf(kTargetZ, r.u32(v1));
                putByte(kMotionFlag, 0);
                putByte(kClass, r.u32(v0));
                putHalf(kSubState, 0);
            }

            // The player's class becomes 128 (the keeper's start), sub-state 0, then the common tail.
            Flow stepToKeeperStartThenTail()
            {
                r.s32(v0, kClassKeeperStart);
                putByte(kClass, r.u32(v0));
                putHalf(kSubState, 0);
                return commonTail();
            }

            // The record of the side's own first man to the ball (kFirstManBySide[2 * side], id % 23, 255 = record 1),
            // address kPlayerRecords + 576 * index: 0x9D8F10(self, record, 1) at `site` (the original has two copies of
            // this block). The call ends the tick.
            Flow callFirstManRecord(uint32_t site)
            {
                r.u64(a0, side());
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, global8(r.u32(v1)));
                recordIndex(v1, v1);
                r.s32(v0, r.u32(v1) << 3);
                r.u64(a0, r(s1));
                r.s32(v1, r.u32(v0) + r.u32(v1));
                r.s32(a2, 1);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) << 6);
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(a1, r.u32(v0) + r.u32(v1)); // the delay slot of the jal
                PES6_CALL(0x9D8F10, site);        // Pes6Ai_ReleaseToRecord(p, record, 1)
                return Flow::Leave;
            }
            uint8_t side() const { return byteOf(kSide); }

            // The flag of a pad slot (0x997E10 = Pes6Pad_FindSelectingSlot: the slot that selected him, 255 = none):
            // 1 when the slot's record byte +3 is below 2 or its byte +4 is set. The result lands in `res`, the
            // slot in `slot`, the offset 40 * slot in `off`; the original jumps back to `resume` with it.
            Flow padSlotFlag(const PadFlagExits &x, int res, int slot, int off)
            {
                r.u64(a0, r(s1)); // the delay slot of the jal
                PES6_CALL(0x997E10, x.call); // Pes6Pad_FindSelectingSlot(p)
                r.u64(slot, r(v0) & 0xFF);
                r.s32(res, 255);
                if (r(slot) == r(res))
                {
                    r.u64(res, 0);
                    PES6_BACK(x.noSlot, x.resume);
                    return Flow::Next;
                }
                r.s32(off, r.u32(slot) << 2);
                r.s32(res, 0x590000);
                r.s32(off, r.u32(off) + r.u32(slot));
                r.s32(res, r.u32(res) + 10243);
                r.s32(off, r.u32(off) << 3);
                r.s32(res, r.u32(res) + r.u32(off));
                r.u64(res, global8(r.u32(res)));
                r.u64(at, r(res) < 2 ? 1 : 0);
                if (r(at))
                {
                    r.s32(res, 1);
                    PES6_BACK(x.smallByte, x.resume);
                    return Flow::Next;
                }
                r.s32(res, 0x590000);
                r.s32(res, r.u32(res) + 10244);
                r.s32(res, r.u32(res) + r.u32(off));
                r.u64(res, global8(r.u32(res)));
                if (r(res) != 0)
                {
                    r.s32(res, 1);
                    PES6_BACK(x.secondSet, x.resume);
                    return Flow::Next;
                }
                r.u64(res, 0);
                PES6_BACK(x.secondZero, x.resume);
                return Flow::Next;
            }

            // ---- class 69 (0x9E09D8): a timer ran out, so the keeper restarts at 128 ----------------------------------
            Flow class69()
            {
                r.s32(v1, 0x590000);
                r.s32(a0, 0x590000);
                r.u64(v1, global8(kTickByteE4));
                lwc1(1, kTickThreshold);
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Flow::Leave; // the timer has not run yet
                r.s32(v1, ball());
                r.s32(v0, 11);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallAction));
                if (r(v1) != r(v0))
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0xA09950, 0x9E13D4); // Pes6Match_LastTouchIsOpponent(p)
                    r.s32(v1, 1);
                    if (r(v0) != r(v1))
                        return Flow::Leave;
                    PES6_BACK(0x9E13E0, 0x9E0A34);
                }
                return stepToKeeperStartThenTail();
            }

            // ---- classes 129..151 (0x9E09B0): the man on the ball tells the keeper to release ----------------------
            Flow contactRelease()
            {
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, ballId());
                if (r(a0) != r(v1))
                    return Flow::Leave;
                r.u64(a0, r(s1));
                r.s32(a1, 4);
                PES6_CALL(0x9983C0, 0x9E09C8); // Pes6Player_SwitchByEvent(p, 4)
                return Flow::Leave;
            }

            // ---- class 12 (0x9E0640): sub-states 80 and 81 go on to the tail ---------------------------------------
            Flow class12()
            {
                r.u64(a0, halfOf(kSubState));
                r.s32(v1, 80);
                if (r(a0) == r(v1))
                    return commonTail();
                r.s32(v1, 81);
                if (r(a0) == r(v1))
                    return commonTail();
                return Flow::Leave;
            }

            // ---- "may handle the ball" test shared by classes 7 and the receiving classes ----------------------------
            // 0x9E0974: held ball ends in a hand-over to class 130 (see stepToPositioningAtOwnSpot)
            Flow class7AfterGate()
            {
                // 0x9E095C: v1 = 0 means the ball is not for him
                if (r(v1) == 0)
                    return Flow::Leave;
                r.u64(v1, byteOf(kHeldFlag));
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0xA09950, 0x9E13BC); // Pes6Match_LastTouchIsOpponent(p)
                    if (r(v0) == 0)
                        return Flow::Leave;
                    PES6_BACK(0x9E13C4, 0x9E0974);
                }
                stepToPositioningAtOwnSpot();
                return commonTail();
            }

            // ---- class 7 (0x9E08A8): the ball is in play and he is the man on it -------------------------------------
            Flow class7()
            {
                PES6_CALL(0xA07B40, 0x9E08A8); // Pes6Match_IsBallInPlay
                if (r(v0) == 0)
                    return Flow::Leave;
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, ballId());
                if (r(a0) == r(v1))
                {
                    r.u64(v1, 0);
                    PES6_BACK(0x9E13B4, 0x9E095C);
                    return class7AfterGate();
                }
                r.s32(v1, 0x590000);
                r.u64(v1, global8(kControlledIdB));
                if (r(a0) == r(v1))
                {
                    r.s32(a0, ball());
                    r.s32(v1, 11);
                    r.u64(a0, g.read<uint16_t>(r.u32(a0) + kBallAction));
                    if (r(a0) == r(v1))
                    {
                        r.u64(a0, r(s1));
                        PES6_CALL(0x997EB0, 0x9E08F0); // Pes6Table_ByteMatchesAnyOfEight(p): a pad selected him
                        if (r(v0) != 0)
                        {
                            r.u64(a0, r(s1));
                            r.s32(a1, 1);
                            PES6_CALL(0x9BF770, 0x9E0904); // Pes6Player_CanKeeperHandleBall(p, 1)
                            r.u64(v1, r(v0) & 0xFF);
                            if (r(v1) == 0)
                            {
                                r.u64(v1, 0);
                                return class7AfterGate();
                            }
                        }
                    }
                }
                // 0x9E0920: classes 27, 25, 19 do not take the ball (v1 = 0), the others do (v1 = 1)
                r.u64(a0, byteOf(kClass));
                r.s32(v1, 27);
                bool noTake = r(a0) == r(v1);
                if (!noTake) { r.s32(v1, 25); noTake = r(a0) == r(v1); }
                if (!noTake) { r.s32(v1, 19); noTake = r(a0) == r(v1); }
                r.u64(v1, noTake ? 0 : 1);
                return class7AfterGate();
            }

            // ---- classes 0, 1, 3, 19, 25, 27 (0x9E06C4): receiving ---------------------------------------------------
            Flow receiving()
            {
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0x9BF770, 0x9E06C8); // Pes6Player_CanKeeperHandleBall(p, 1)
                if (r(v0) != 0)
                    return enterPositioningAt11F4();
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, ballId());
                if (r(v1) == r(v0))
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x9E11EC, 0x9E077C);
                    return receivingAfterGate();
                }
                r.s32(v0, 0x590000);
                r.u64(v0, global8(kControlledIdB));
                bool decided = false; // the chain below ended with v0 = 0

                if (r(v1) == r(v0))
                {
                    r.s32(v1, ball());
                    r.s32(v0, 11);
                    r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallAction));
                    if (r(v1) == r(v0))
                    {
                        r.u64(a0, r(s1));
                        PES6_CALL(0x997EB0, 0x9E0710); // a pad selected him
                        if (r(v0) != 0)
                        {
                            r.u64(a0, r(s1));
                            r.s32(a1, 1);
                            PES6_CALL(0x9BF770, 0x9E0724); // may handle
                            r.u64(v0, r(v0) & 0xFF);
                            if (r(v0) == 0)
                            {
                                r.u64(v0, 0);
                                decided = true;
                            }
                        }
                    }
                }
                if (!decided)
                {
                    r.u64(v1, byteOf(kClass));
                    r.s32(v0, 27);
                    bool noTake = r(v1) == r(v0);
                    if (!noTake) { r.s32(v0, 25); noTake = r(v1) == r(v0); }
                    if (!noTake) { r.s32(v0, 19); noTake = r(v1) == r(v0); }
                    r.u64(v0, noTake ? 0 : 1);
                }
                return receivingAfterGate();
            }

            // 0x9E077C: v0 != 0 steps into class 130; else the keeper asks 0xA26180 (ball intervention) when he is the
            // man on the ball, and otherwise looks at the ball in the goal lane
            Flow receivingAfterGate()
            {
                if (r(v0) != 0)
                    return enterPositioningAt11F4();
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, ballId());
                if (r(v1) != r(v0))
                    return ballLaneNear1230();
                r.u64(a1, halfOf(kHeading));
                r.u64(a0, r(s1));
                PES6_CALL(0xA26180, 0x9E079C); // Pes6Player_TryBallIntervention(p, heading)
                if (r(v0) == 0)
                    return ballLaneNear1230();
                return Flow::Leave;
            }

            // 0x9E11F4: the keeper steps into class 130 at his own spot, back to the common tail
            Flow enterPositioningAt11F4()
            {
                stepToPositioningAtOwnSpot();
                PES6_BACK(0x9E1228, 0x9E0A4C);
                return commonTail();
            }

            // ---- classes 2 and 14 (0x9E07B4) -------------------------------------------------------------------
            // A ball within 2 m (squared distance < 0x40001, 0xAA32C0) that nobody selected (0x997EB0) gets request 65.
            Flow ballPlayerNear()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0xAA32C0, 0x9E07B4); // Pes6Player_BallDistanceSq(p)
                r.s32(at, 0x40000);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(v0) < r.s(at) ? 1 : 0);
                if (r(at))
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x997EB0, 0x9E07D0); // a pad selected him
                    if (r(v0) == 0)
                    {
                        r.s32(v1, 65);
                        putHalf(kRequest, r.u32(v1));
                    }
                }
                return ballPlayer();
            }

            // ---- classes 4..11 and 64 (0x9E07E8): the man on the ball in a contact -------------------------------------
            Flow ballPlayer()
            {
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, ballId());
                if (r(a0) == r(v1))
                {
                    r.u64(a1, byteOf(kClass));
                    r.s32(a0, 11);
                    if (r(a1) == r(a0))
                        return ballLaneNear1304();
                    r.s32(a0, 2);
                    if (r(a1) == r(a0))
                        return ballLaneNear1304();
                }
                return class10();
            }

            // 0x9E0818: class 10 with sub-state < 2 and nobody on the ball hands the ball to the side's first man
            Flow class10()
            {
                r.u64(a1, byteOf(kClass));
                r.s32(a0, 10);
                if (r(a1) != r(a0))
                    return Flow::Leave;
                r.u64(a0, halfOf(kSubState));
                r.u64(at, r.s(a0) < 2 ? 1 : 0);
                if (!r(at))
                    return Flow::Leave;
                if (r(v1) != 0)
                    return Flow::Leave;
                return callFirstManRecord(0x9E0898);
            }

            // The ball predicted for the tick byte 0x5926E6 is within 3.67 m across the pitch and the keeper's
            // direction times the predicted x is below -52.6 m: the ball is behind his goal line, so request 65 (clear).
            // The two copies of the original use different registers; `val`, `base`, `off` name them.
            // Returns Flow::Next when the clearance is entered (class 65), otherwise it takes the backward branch
            // `site1` / `site2` to `resume` and returns Flow::Stopped or Flow::Next with `*failed` set.
            Flow ballInGoalLane(int val, int base, int off, uint32_t site1, uint32_t site2, uint32_t resume, bool &failed)
            {
                failed = false;
                r.s32(val, 0x590000);
                r.s32(base, ball());
                r.u64(val, global8(kTickByteE6));
                r.s32(off, r.u32(val) << 2);
                r.s32(val, r.u32(off) + r.u32(base));
                lwc1(0, r.u32(val) + kBallPredictedZ);
                cvtWS(0, 0);
                r.s32(val, bitsOf(0));
                if (r.s(val) <= 0)
                    r.s32(val, 0 - r.u32(val));
                mtc1(0, r.u32(val));
                cvtSW(1, 0);
                luiOri(val, kLaneLimit);
                mtc1(0, r.u32(val));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    PES6_BACK(site1, resume);
                    failed = true;
                    return Flow::Next;
                }
                r.s32(val, r.u32(off) + r.u32(base));
                lwc1(0, r.u32(val) + kBallPredictedX);
                r.s32(base, shortOf(kGoalDirection));
                cvtWS(0, 0);
                r.s32(val, bitsOf(0));
                r.mult(base, base, val);
                mtc1(1, r.u32(base));
                luiOri(val, kGoalLineLimitNeg);
                cvtSW(1, 1);
                mtc1(0, r.u32(val));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    PES6_BACK(site2, resume);
                    failed = true;
                    return Flow::Next;
                }
                r.s32(v1, 65);
                putByte(kClass, r.u32(v1));
                putHalf(kSubState, 0);
                return Flow::Leave;
            }

            // 0x9E1304: v1 is the ball man's id; (a0, a1, a2) = (val, base, offset)
            Flow ballLaneNear1304()
            {
                bool failed = false;
                const Flow f = ballInGoalLane(a0, a1, a2, 0x9E135C, 0x9E139C, 0x9E0818, failed);
                if (f == Flow::Stopped || !failed)
                    return f;
                return class10();
            }

            // 0x9E1230: with the ball in play and the keeper the man on it, the same lane test (registers v1, a0, a1);
            // a failure goes back to 0x9E07B4
            Flow ballLaneNear1230()
            {
                PES6_CALL(0xA07B40, 0x9E1230); // Pes6Match_IsBallInPlay
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9E1238, 0x9E07B4);
                    return ballPlayerNear();
                }
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, ballId());
                if (r(a0) != r(v1))
                {
                    PES6_BACK(0x9E124C, 0x9E07B4);
                    return ballPlayerNear();
                }
                bool failed = false;
                const Flow f = ballInGoalLane(v1, a0, a1, 0x9E12AC, 0x9E12EC, 0x9E07B4, failed);
                if (f == Flow::Stopped || !failed)
                    return f;
                return ballPlayerNear();
            }

            // ---- class 65 (0x9E0664): the clearance --------------------------------------------------------------
            Flow class65()
            {
                r.u64(v1, halfOf(kSubState));
                r.u64(at, r.s(v1) < 2 ? 1 : 0);
                r.u64(s0, 0);
                if (r(at))
                    return clearanceStart();
                return clearanceAction();
            }

            // 0x9E0674: the clearance runs while the actor's clip is of type 3 or 4 and the actor's frame (+0x38) has not
            // reached the clip's length (half +8, doubled); otherwise (or when the clip is of another type) the keeper
            // hands the ball over to the side's first man (0x9D8F10). a1 = the actor, a0 = its clip.
            Flow clearanceAction()
            {
                r.s32(a1, wordOf(kMotion));
                r.s32(a0, g.read<uint32_t>(r.u32(a1) + 4));
                r.u64(v1, g.read<uint8_t>(r.u32(a0) + 13));
                r.u64(v1, r(v1) << (32 + 24));
                r.u64(v1, r(v1) >> (32 + 25));
                r.s32(v1, r.u32(v1) - 3);
                r.u64(at, r(v1) < 2 ? 1 : 0);
                if (!r(at))
                    return callFirstManRecord(0x9E11DC);
                r.u64(v1, g.read<uint16_t>(r.u32(a0) + 8));
                lwc1(0, r.u32(a1) + 56);
                r.s32(v1, r.u32(v1) << 1);
                mtc1(1, r.u32(v1));
                cvtSW(1, 1);
                if (r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                    return callFirstManRecord(0x9E11DC);
                return Flow::Leave;
            }

            // 0x9E1058: the clearance has just begun (sub-state < 2). s0 = 1 when the ball is travelling within about 91
            // degrees (65 / 256 of a turn) of the keeper's aim, and then the keeper steps back to class 130 at his own
            // spot; otherwise the clearance action goes on (0x9E0674).
            Flow clearanceStart()
            {
                r.s32(v1, 0x590000);
                r.u64(a0, ballId());
                if (r(a0) == 0)
                    return clearanceNobodyOnBall();
                r.u64(v1, byteOf(kId));
                if (r(v1) != r(a0))
                {
                    r.s32(v0, ball());
                    r.u64(a0, g.read<uint16_t>(r.u32(v0) + kBallHeading));
                    r.u64(a1, halfOf(0x2A));
                    PES6_CALL(0x9B30B0, 0x9E107C); // Pes6Heading_DistanceCoarse(ball heading, his aim)
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v1) < 65 ? 1 : 0);
                    if (r(at))
                        r.s32(s0, 1);
                }
                return clearanceDecision();
            }

            // 0x9E10DC: nobody on the ball. When the 0x5926E0 timer has run and he is not the controlled id B, the ball's
            // heading is compared with the bearing from him to the ball's predicted position (same 91 degree window).
            Flow clearanceNobodyOnBall()
            {
                r.s32(v1, 0x590000);
                r.s32(a0, 0x590000);
                r.u64(v1, global8(kTickByteE0));
                lwc1(1, kTickThreshold);
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    PES6_BACK(0x9E111C, 0x9E1098);
                    return clearanceDecision();
                }
                r.s32(v1, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(v1, global8(kControlledIdB));
                if (r(a0) == r(v1))
                {
                    PES6_BACK(0x9E1130, 0x9E1098);
                    return clearanceDecision();
                }
                r.s32(v0, 0x590000);
                r.s32(v1, ball());
                r.u64(v0, global8(kReactionReload));
                r.s32(v0, r.u32(v0) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                lwc1(12, r.u32(v0) + kBallPredictedX);
                lwc1(13, r.u32(v0) + kBallPredictedZ);
                r.u64(a0, r(s1));
                PES6_CALL(0x9B3480, 0x9E1154); // Pes6Player_AngleTo(p, x, z): the bearing of the predicted ball
                r.s32(v1, ball());
                r.u64(a0, g.read<uint16_t>(r.u32(v1) + kBallHeading));
                r.u64(a1, r(v0));
                PES6_CALL(0x9B30B0, 0x9E1164); // Pes6Heading_DistanceCoarse(ball heading, bearing)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < 65 ? 1 : 0);
                if (!r(at))
                {
                    PES6_BACK(0x9E1174, 0x9E1098);
                    return clearanceDecision();
                }
                r.s32(s0, 1); // the delay slot of the branch
                PES6_BACK(0x9E117C, 0x9E1098);
                return clearanceDecision();
            }

            // 0x9E1098: s0 = 0 -> the clearance runs (the action at 0x9E0674); s0 = 1 -> back to 130 at his own spot
            Flow clearanceDecision()
            {
                if (r(s0) == 0)
                {
                    PES6_BACK(0x9E1098, 0x9E0674);
                    return clearanceAction();
                }
                stepToPositioningAtOwnSpot();
                PES6_BACK(0x9E10D4, 0x9E0A4C);
                return commonTail();
            }

            // ---- the common tail (0x9E0A4C) -----------------------------------------------------------------------
            // 1. the reaction counter is reloaded when it reached its limit and counts down to zero
            // 2. the point-ahead field takes the aim heading unless the ball is live and the timer has not run
            // 3. the opposing first man's threat, the keeper's handle test, the ball-into-goal test
            Flow commonTail()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, wordOf(kReactionCounter));
                r.u64(v0, global8(kReactionLimit));
                r.u64(at, r.s(v1) < r.s(v0) ? 1 : 0);
                if (!r(at))
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, global8(kReactionReload));
                    putWord(kReactionCounter, r.u32(v0));
                    PES6_BACK(0x9E13F8, 0x9E0A64);
                }
                r.s32(v0, wordOf(kReactionCounter));
                if (r(v0) != 0)
                {
                    r.s32(v0, r.u32(v0) - 1);
                    putWord(kReactionCounter, r.u32(v0));
                    PES6_BACK(0x9E1404, 0x9E0A70);
                }
                r.s32(v0, 0x590000);
                r.s32(v1, 1);
                r.u64(v0, global8(kPlayPhase));
                if (r(v0) == r(v1))
                {
                    r.u64(v0, halfOf(kAimHeadingWord));
                    putWord(kPointAhead, r.u32(v0));
                    PES6_BACK(0x9E1410, 0x9E0ADC);
                }
                else
                {
                    r.s32(v0, 0x590000);
                    r.u64(v0, ballId());
                    bool copy = r(v0) != 0;
                    if (!copy)
                    {
                        r.s32(v0, 0x590000);
                        r.s32(v1, 0x590000);
                        r.u64(v0, global8(kTickByteE4));
                        lwc1(1, kTickThreshold);
                        mtc1(0, r.u32(v0));
                        cvtSW(0, 0);
                        copy = !r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    }
                    if (copy)
                    {
                        r.u64(v0, halfOf(kAimHeadingWord));
                        putWord(kPointAhead, r.u32(v0));
                        PES6_BACK(0x9E141C, 0x9E0ADC);
                    }
                }
                return classifyAndBranch();
            }

            // 0x9E0ADC: the threat of the opposing first man, whether he may handle the ball, whether the ball
            // heads into goal; then the live or the dead ball branch
            Flow classifyAndBranch()
            {
                r.u64(a0, side());
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.u64(a0, r(a0) ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, global8(r.u32(v1)));
                recordIndex(a0, v1);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) - 6736);
                r.s32(v1, r.u32(v1) << 6);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0x9C4E20, 0x9E0B30); // Pes6Ai_ClassifyKeeperThreat(opposing first man's record)
                putByte(kThreatMask, r.u32(v0));
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0x9BF770, 0x9E0B40); // Pes6Player_CanKeeperHandleBall(p, 1)
                putByte(kCanHandle, r.u32(v0));
                r.u64(a0, r(s1));
                PES6_CALL(0x9BD8A0, 0x9E0B4C); // Pes6Player_IsBallHeadingIntoGoal(p)
                putHalf(kHeadingIntoGoal, r.u32(v0)); // the delay slot of the next jal
                PES6_CALL(0xA07B40, 0x9E0B54);        // Pes6Match_IsBallInPlay
                if (r(v0) != 0)
                    return liveBall();
                r.s32(v0, 0x590000);
                r.s32(v1, 5);
                r.u64(v0, global8(kPlayPhase));
                if (r(v0) == r(v1))
                    return liveBall();
                r.s32(v0, 0x590000);
                r.u64(v0, global8(kRestartFlag));
                if (r(v0) != 0)
                    return liveBall();
                return deadBall();
            }

            // ---- the dead ball (0x9E0B88) ---------------------------------------------------------------------------
            Flow deadBall()
            {
                r.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0x9E0B88); // Pes6Table_ByteAtCBBDE0(1)
                r.u64(a0, r(v0) & 0xFF);
                r.s32(v1, 10);
                if (r(a0) != r(v1))
                {
                    // 0x9E1434: a restart of kind 14 in the phase byte 5 and play phase 1 puts his target on the point
                    r.s32(a0, 1);
                    PES6_CALL(0x9E1C90, 0x9E1434);
                    r.u64(a0, r(v0) & 0xFF);
                    r.s32(v1, 14);
                    if (r(a0) != r(v1))
                        return Flow::Leave;
                    r.s32(v1, 0x590000);
                    r.s32(a0, 5);
                    r.u64(v1, global8(kPhaseByte));
                    if (r(v1) != r(a0))
                        return Flow::Leave;
                    r.s32(v1, 0x590000);
                    r.s32(a0, 1);
                    r.u64(v1, global8(kPlayPhase));
                    if (r(v1) != r(a0))
                        return Flow::Leave;
                    r.s32(a0, shortOf(kTargetX));
                    r.s32(v1, ball());
                    mtc1(0, r.u32(a0));
                    cvtSW(0, 0);
                    swc1(r.u32(v1) + kKeeperPointX, 0);
                    r.s32(a0, shortOf(kTargetZ));
                    r.s32(v1, ball());
                    mtc1(0, r.u32(a0));
                    cvtSW(0, 0);
                    swc1(r.u32(v1) + kKeeperPointZ, 0); // the delay slot of the branch
                    PES6_BACK(0x9E14A0, 0x9E0C0C);      // 0x9E0C0C is a `b` to the epilogue
                    return Flow::Leave;
                }
                r.u64(a0, byteOf(kClass));
                r.s32(v1, kClassKeeperReady);
                if (r(a0) == r(v1))
                {
                    r.s32(v1, kClassKeeperPositioning);
                    putByte(kClass, r.u32(v1));
                    putHalf(kSubState, 0);
                    PES6_BACK(0x9E142C, 0x9E0BB0);
                }
                r.u64(a0, byteOf(kClass));
                r.s32(v1, kClassKeeperPositioning);
                if (r(a0) != r(v1))
                    return Flow::Leave;
                r.u64(a0, r(s1));
                putByte(kPointCase, 0);
                PES6_CALL(0xC567F0, 0x9E0BC4); // "Point": where the keeper stands
                r.s32(a0, ball());
                r.s32(v1, kClassKeeperAfterPoint);
                lwc1(0, r.u32(a0) + kKeeperPointX);
                cvtWS(0, 0);
                r.s32(a0, bitsOf(0));
                putHalf(kTargetX, r.u32(a0));
                r.s32(a0, ball());
                lwc1(0, r.u32(a0) + kKeeperPointZ);
                cvtWS(0, 0);
                r.s32(a0, bitsOf(0));
                putHalf(kTargetZ, r.u32(a0));
                putByte(kMotionFlag, 0);
                putByte(kClass, r.u32(v1));
                putHalf(kSubState, 0);
                return Flow::Leave;
            }

            // ---- the live ball (0x9E0C14) -------------------------------------------------------------------------
            // The keeper's point-case (+0x4A) is chosen from who is on the ball and the stance answer, the "Point"
            // chooser runs, and the class decides what is executed.
            Flow liveBall()
            {
                r.s32(v0, 0x590000);
                r.u64(a0, byteOf(kId));
                r.u64(a1, ballId());
                if (r(a0) == r(a1))
                {
                    // he is the man on the ball: acting, point case 9
                    r.s32(v1, 0x10000);
                    r.s32(v0, 9);
                    putWord(kActFlags, r.u32(v1));
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E1684, 0x9E0CB0);
                    return pointStep();
                }
                r.s32(v0, shortOf(kGoalDirection));
                mtc1(0, 0);
                r.s32(v1, ball());
                mtc1(2, r.u32(v0));
                lwc1(1, r.u32(v1) + kBallSpeed);
                cvtSW(2, 2);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return holdBall(); // the ball is not coming his way
                r.s32(v0, 0x590000);
                r.u64(v0, global8(kRestartFlag));
                if (r(v0) != 0)
                    return holdBall();
                r.u64(v0, byteOf(kControlled));
                if (r(v0) != 0)
                {
                    r.s32(v0, 8);
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E1524, 0x9E0CB0);
                    return pointStep();
                }
                // (a0 != a1 was established above)
                static const PadFlagExits exits = {0x9E14A8, 0x9E1518, 0x9E14E8, 0x9E1508, 0x9E1510, 0x9E0C78};
                Flow f = padSlotFlag(exits, v0, a0, v1);
                if (f != Flow::Next)
                    return f;
                return stanceOrPoint();
            }

            // 0x9E0C78: v0 = the pad-slot flag. No flag: case 8; else the Stance chooser (0x9BFEB0) sets case 4 (the
            // keeper acts) or 20.
            Flow stanceOrPoint()
            {
                if (r(v0) == 0)
                {
                    r.s32(v0, 8);
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E1524, 0x9E0CB0);
                    return pointStep();
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x9BFEB0, 0x9E0C80); // "Stance"
                r.s32(v1, wordOf(kActFlags));
                r.s32(v0, 0x10000);
                r.u64(v0, r(v1) & r(v0));
                if (r(v0) == 0)
                {
                    r.s32(v0, 20);
                    putByte(kPointCase, r.u32(v0));
                }
                else
                {
                    r.s32(v0, 4);
                    putByte(kPointCase, r.u32(v0));
                }
                return pointStep();
            }

            // 0x9E152C: the ball is not coming his way (or the restart flag is set): the ball object's flag is cleared,
            // the Stance chooser runs and the reaction chooser follows
            Flow holdBall()
            {
                g.write<uint8_t>(r.u32(v1) + kBallActFlag, 0);
                r.u64(a0, r(s1));
                PES6_CALL(0x9BFEB0, 0x9E1530); // "Stance"
                r.u64(v0, byteOf(kControlled));
                if (r(v0) != 0)
                    return reactChoosers();
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, ballId());
                if (r(v1) == r(v0))
                {
                    r.u64(v0, 0);
                    return stanceFlagReady();
                }
                static const PadFlagExits exits = {0x9E15F4, 0x9E1664, 0x9E1634, 0x9E1654, 0x9E165C, 0x9E155C};
                Flow f = padSlotFlag(exits, v0, a0, v1);
                if (f != Flow::Next)
                    return f;
                return stanceFlagReady();
            }

            // 0x9E155C: v0 = flag. 0 -> the reaction choosers; else case 4 (acting) or 20 from the Stance answer
            Flow stanceFlagReady()
            {
                if (r(v0) == 0)
                    return reactChoosers();
                r.s32(v1, wordOf(kActFlags));
                r.s32(v0, 0x10000);
                r.u64(v0, r(v1) & r(v0));
                if (r(v0) == 0)
                {
                    r.s32(v0, 20);
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E1588, 0x9E0CB0);
                }
                else
                {
                    r.s32(v0, 4);
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E157C, 0x9E0CB0);
                }
                return pointStep();
            }

            // 0x9E1590: the reaction chooser: acting -> case 4; else by who has the ball: nobody -> 0x9DDCF0, the
            // opponent touched it last -> 0x9DF1F0, otherwise 0x9DFC70
            Flow reactChoosers()
            {
                r.s32(v1, wordOf(kActFlags));
                r.s32(v0, 0x10000);
                r.u64(v0, r(v1) & r(v0));
                if (r(v0) != 0)
                {
                    r.s32(v0, 4);
                    putByte(kPointCase, r.u32(v0));
                    PES6_BACK(0x9E1670, 0x9E0CB0);
                    return pointStep();
                }
                r.s32(v0, 0x590000);
                r.u64(v0, ballId());
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x9DDCF0, 0x9E15E4); // "React" (nobody has the ball)
                    PES6_BACK(0x9E15EC, 0x9E0CB0);
                    return pointStep();
                }
                r.u64(a0, r(s1));
                PES6_CALL(0xA09950, 0x9E15B4); // Pes6Match_LastTouchIsOpponent(p)
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x9DF1F0, 0x9E15D4); // "React" (the opponent touched it last)
                    PES6_BACK(0x9E15DC, 0x9E0CB0);
                    return pointStep();
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x9DFC70, 0x9E15C4); // "React"
                PES6_BACK(0x9E15CC, 0x9E0CB0);
                return pointStep();
            }

            // ---- the point step (0x9E0CB0): ask the Point chooser, then execute by class ------------------------------
            Flow pointStep()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0xC567F0, 0x9E0CB0); // "Point": the keeper's point, by case +0x4A
                r.u64(a0, byteOf(kClass));
                static const struct { uint8_t cls; int kind; } kLadder[] = {
                    {128, 0}, {163, 1}, {130, 2},
                    {147, 3}, {137, 3}, {17, 3}, {132, 3}, {131, 3},
                    {162, 1}, {152, 1}, {150, 1}, {143, 1}, {138, 1}, {145, 1},
                    {144, 4}, {135, 4}, {173, 4}, {140, 4}, {136, 4},
                };
                int kind = -1;
                for (const auto &step : kLadder)
                {
                    r.s32(v1, step.cls);
                    if (r(a0) == r(v1))
                    {
                        kind = step.kind;
                        break;
                    }
                }
                switch (kind)
                {
                case 0: // class 128: the start, becomes 130 at his own spot, then the action step
                    stepToPositioningAtOwnSpot();
                    r.u64(a0, r(s1));
                    return actionStepOnPoint();
                case 1:
                    return Flow::Leave;
                case 2:
                    return positioningClass();
                case 3:
                    return holdPoint();
                case 4: // 144, 135, 173, 140, 136: the ball object's flag is set
                    r.s32(v1, ball());
                    r.s32(a0, 1);
                    g.write<uint8_t>(r.u32(v1) + kBallActFlag, 1);
                    return Flow::Leave;
                default:
                    r.u64(a0, r(s1));
                    return actionStepOnPoint();
                }
            }

            // 0x9E0DB8 (classes 147, 137, 17, 132, 131): when the keeper acts the target point is the ball object's
            // point; otherwise the Point chooser runs again with case 0 first. The point is copied to +0x88 / +0x8C
            // and into the integer target.
            Flow holdPoint()
            {
                r.s32(a0, wordOf(kActFlags));
                r.s32(v1, 0x10000);
                r.u64(v1, r(a0) & r(v1));
                if (r(v1) == 0)
                {
                    r.u64(a0, r(s1));
                    putByte(kPointCase, 0);
                    PES6_CALL(0xC567F0, 0x9E1690); // "Point" again, case 0
                    r.s32(v1, ball());
                    PES6_BACK(0x9E1698, 0x9E0DD0);
                }
                else
                {
                    r.s32(v1, ball());
                }
                lwc1(0, r.u32(v1) + kKeeperPointX);
                putFloat(kPointCopyX, c->f[0]);
                r.s32(v1, ball());
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                putFloat(kPointCopyZ, c->f[0]);
                r.s32(v1, ball());
                lwc1(0, r.u32(v1) + kKeeperPointX);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                putHalf(kTargetX, r.u32(v1));
                r.s32(v1, ball());
                lwc1(0, r.u32(v1) + kKeeperPointZ);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                putHalf(kTargetZ, r.u32(v1));
                return Flow::Leave;
            }

            // ---- class 130 on the live ball (0x9E0E14) ---------------------------------------------------------------
            Flow positioningClass()
            {
                r.u64(v0, byteOf(kControlled));
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x997EB0, 0x9E16A0); // a pad selected him
                    if (r(v0) != 0)
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v1, byteOf(kId));
                        r.u64(v0, ballId());
                        if (r(v1) != r(v0))
                        {
                            static const PadFlagExits exits = {0x9E16EC, 0x9E175C, 0x9E172C, 0x9E174C, 0x9E1754, 0x9E16D0};
                            Flow f = padSlotFlag(exits, v0, a0, v1);
                            if (f != Flow::Next)
                                return f;
                            if (r(v0) == 0)
                            {
                                r.u64(a0, r(s1));
                                r.s32(a1, 2);
                                PES6_CALL(0x9983C0, 0x9E16DC); // Pes6Player_SwitchByEvent(p, 2)
                                r.u64(v0, byteOf(kCanHandle));
                                PES6_BACK(0x9E16E4, 0x9E0E24);
                                return positioningAfterHandle();
                            }
                            PES6_BACK(0x9E16D0, 0x9E0E20);
                        }
                        else
                        {
                            PES6_BACK(0x9E16BC, 0x9E0E20);
                        }
                    }
                    else
                    {
                        PES6_BACK(0x9E16A8, 0x9E0E20);
                    }
                }
                r.u64(v0, byteOf(kCanHandle));
                return positioningAfterHandle();
            }

            // 0x9E0E24: v0 = +0x4C (may handle). Not handling and the ball man is the controlled id A -> class 0
            Flow positioningAfterHandle()
            {
                if (r(v0) != 0)
                    return actionStepOnPointB();
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, global8(kControlledIdA));
                if (r(v1) == r(v0))
                {
                    putByte(kClass, 0);
                    putHalf(kSubState, 0);
                    return actionStepOnPointB();
                }
                r.s32(v0, 0x590000);
                r.u64(v0, ballId());
                if (r(v1) != r(v0))
                    return actionStepOnPointB();
                putByte(kClass, 0);
                putHalf(kSubState, 0);
                return actionStepOnPointB();
            }

            // ---- the Action chooser (0x9DFF20) and what is executed from its answer ------------------------------------
            // The motion start: 0x209A00(actor, motion, 0), 0x207390(actor, 8) and the actor's byte +0x2D = +0x50.
            // Two copies in the original, with their own call sites.
            Flow startMotion(uint32_t site1, uint32_t site2)
            {
                r.s32(a0, wordOf(kMotion));
                r.u64(a2, 0);
                PES6_CALL(0x209A00, site1); // Pes6Anim_StartMotion(actor, motion, 0)
                r.s32(a0, wordOf(kMotion));
                r.s32(a1, 8);
                PES6_CALL(0x207390, site2); // Pes6Anim_CommitMotion(actor, 8)
                r.u64(a0, byteOf(kMotionArg));
                r.s32(v1, wordOf(kMotion));
                g.write<uint8_t>(r.u32(v1) + 45, uint8_t(r.u32(a0)));
                return Flow::Next;
            }

            // 0x9E0E94: after the point step in classes other than 130 and the clearing ones.
            Flow actionStepOnPoint()
            {
                PES6_CALL(0x9DFF20, 0x9E0E94); // "Action": does the keeper start an action?
                if (r(v0) != 0)
                {
                    r.u64(a0, byteOf(kClass));
                    bool motion = false;
                    r.s32(v1, 137);
                    if (r(a0) == r(v1))
                    {
                        r.u64(a0, halfOf(kSubState));
                        r.s32(v1, 8);
                        motion = r(a0) == r(v1);
                        if (!motion) { r.s32(v1, 48); motion = r(a0) == r(v1); }
                        if (!motion) { r.s32(v1, 32); motion = r(a0) == r(v1); }
                        if (motion)
                            r.u64(a1, halfOf(kMotionId));
                        else
                            return afterActionReady();
                    }
                    else
                    {
                        r.s32(v1, 150);
                        if (r(a0) == r(v1))
                        {
                            r.u64(a0, halfOf(kSubState));
                            if (r(a0) == 0)
                                return afterActionReady();
                            r.s32(v1, 240);
                            if (r(a0) == r(v1))
                                return afterActionReady();
                            r.s32(v1, 208);
                            motion = r(a0) == r(v1);
                            if (!motion) { r.s32(v1, 192); motion = r(a0) == r(v1); }
                            if (motion)
                                r.u64(a1, halfOf(kMotionId));
                            else
                            {
                                r.u64(a0, byteOf(kClass));
                                return afterActionReadyAtTest();
                            }
                        }
                        else
                        {
                            r.s32(v1, kClassKeeperReady);
                            if (r(a0) == r(v1))
                                return afterActionReady();
                            r.s32(v1, kClassKeeperPositioning);
                            if (r(a0) == r(v1))
                                return afterActionReady();
                            r.u64(a1, halfOf(kMotionId));
                            motion = true;
                        }
                    }
                    if (motion)
                    {
                        Flow f = startMotion(0x9E0F50, 0x9E0F5C);
                        if (f != Flow::Next)
                            return f;
                    }
                }
                return afterActionReady();
            }

            // The variant after the class 130 step (0x9E176C): the same, but the classes 157 and 130 end the call and
            // the ends go through 0x9E1050 (a backward `b`).
            Flow actionStepOnPointB()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x9DFF20, 0x9E176C); // "Action"
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x9D7ED0, 0x9E184C); // Pes6Player_TryKeeperClearance(p)
                    return Flow::Leave;
                }
                r.u64(a0, byteOf(kClass));
                bool motion = false;
                r.s32(v1, 137);
                if (r(a0) == r(v1))
                {
                    r.u64(a0, halfOf(kSubState));
                    r.s32(v1, 8);
                    motion = r(a0) == r(v1);
                    if (!motion) { r.s32(v1, 48); motion = r(a0) == r(v1); }
                    if (!motion) { r.s32(v1, 32); motion = r(a0) == r(v1); }
                    if (!motion)
                    {
                        PES6_BACK(0x9E1818, 0x9E1050);
                        return Flow::Leave;
                    }
                    r.u64(a1, halfOf(kMotionId));
                }
                else
                {
                    r.s32(v1, 150);
                    if (r(a0) == r(v1))
                    {
                        r.u64(a0, halfOf(kSubState));
                        if (r(a0) == 0)
                            return Flow::Leave;
                        r.s32(v1, 240);
                        if (r(a0) == r(v1))
                            return Flow::Leave;
                        r.s32(v1, 208);
                        motion = r(a0) == r(v1);
                        if (!motion) { r.s32(v1, 192); motion = r(a0) == r(v1); }
                        if (!motion)
                        {
                            PES6_BACK(0x9E17E8, 0x9E1050);
                            return Flow::Leave;
                        }
                        r.u64(a1, halfOf(kMotionId));
                    }
                    else
                    {
                        r.s32(v1, kClassKeeperReady);
                        if (r(a0) == r(v1))
                            return Flow::Leave;
                        r.s32(v1, kClassKeeperPositioning);
                        if (r(a0) == r(v1))
                            return Flow::Leave;
                        r.u64(a1, halfOf(kMotionId));
                    }
                }
                Flow f = startMotion(0x9E1828, 0x9E1834);
                if (f != Flow::Next)
                    return f;
                PES6_BACK(0x9E1844, 0x9E1050);
                return Flow::Leave;
            }

            // class 150 whose sub-state is none of the listed: the test at 0x9E0F74 with a0 = the class
            Flow afterActionReadyAtTest()
            {
                return readyStageFrom0F74();
            }

            // 0x9E0F70: a0 = the class, then the "ready" stage
            Flow afterActionReady()
            {
                r.u64(a0, byteOf(kClass));
                return readyStageFrom0F74();
            }

            // ---- class 157 ("ready"), 0x9E0F74 ----------------------------------------------------------------------
            // Class 157 only. 0x9D8C10 true: the keeper has caught the ball: class 130 timers 0x5926DC and class 130.
            // Otherwise, when nobody controls him, he returns to 130; when the keeper is a CPU keeper with the
            // reaction timer running and the ball far enough, the timed class 24 starts; else the target point is
            // refreshed.
            Flow readyStageFrom0F74()
            {
                r.s32(v1, kClassKeeperReady);
                if (r(a0) != r(v1))
                    return Flow::Leave;
                r.u64(a0, r(s1));
                PES6_CALL(0x9D8C10, 0x9E0F80); // Pes6Keeper_HasCaughtBall(p)
                if (r(v0) != 0)
                {
                    r.s32(a0, 0x590000);
                    r.s32(v1, 0x590000);
                    r.u64(a1, global8(kReactionReload));
                    putByte(kWindupTick, r.u32(a1));
                    r.s32(a0, kClassKeeperPositioning);
                    r.u64(v1, global8(kReactionReload));
                    putByte(kReactionTimer, r.u32(v1));
                    putByte(kClass, r.u32(a0));
                    putHalf(kSubState, 0);
                    return Flow::Leave;
                }
                r.u64(v1, byteOf(kControlled));
                if (r(v1) == 0)
                {
                    r.s32(v1, 0x590000);
                    r.u64(a0, byteOf(kId));
                    r.u64(v1, ballId());
                    if (r(a0) != r(v1))
                    {
                        static const PadFlagExits exits = {0x9E188C, 0x9E18FC, 0x9E18CC, 0x9E18EC, 0x9E18F4, 0x9E0FB4};
                        Flow f = padSlotFlag(exits, v1, a1, a0);
                        if (f != Flow::Next)
                            return f;
                    }
                    else
                    {
                        r.u64(v1, 0);
                    }
                    if (r(v1) != 0)
                    {
                        r.s32(v1, kClassKeeperPositioning);
                        putByte(kClass, r.u32(v1));
                        putHalf(kSubState, 0);
                        return Flow::Leave;
                    }
                }
                return readyTimedDive();
            }

            // 0x9E0FCC: the reaction timer is on (+0x46), the ball is 25 m or more away (+0x1C >= 6401), the ball is not
            // heading into the goal (+0x30 == 0) and goal direction * predicted x < -52.6 m: start the timed class 24
            Flow readyTimedDive()
            {
                r.u64(v0, byteOf(kReactionTimer));
                bool dive = r(v0) != 0;
                if (dive)
                {
                    r.s32(v0, wordOf(kBallDistance));
                    r.u64(at, r.s(v0) < 6401 ? 1 : 0);
                    dive = !r(at);
                }
                if (dive)
                {
                    r.u64(v0, halfOf(kHeadingIntoGoal));
                    dive = r(v0) == 0;
                }
                if (dive)
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, shortOf(kGoalDirection));
                    r.u64(a0, global8(kTickByteF0));
                    r.s32(a1, ball());
                    mtc1(2, r.u32(v1));
                    luiOri(v0, kGoalLineLimitNeg);
                    mtc1(0, r.u32(v0));
                    cvtSW(2, 2);
                    r.s32(v0, r.u32(a0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(a1));
                    lwc1(1, r.u32(v0) + kBallPredictedX);
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    dive = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                }
                if (dive)
                {
                    r.s32(a0, 128);
                    PES6_CALL(0x2AE670, 0x9E1034); // frames to ticks (128 frames)
                    putByte(kReactionTimer, r.u32(v0));
                    r.s32(v1, kClassKeeperTimed);
                    putByte(kClass, r.u32(v1));
                    putHalf(kSubState, 0);
                    return Flow::Leave;
                }
                return refreshTargetPoint();
            }

            // ---- the target point (0x9E1904) ----------------------------------------------------------------------------
            // The ball object's packed value / 8192 + 22, the keeper's reaction delay (0x9B9BA0) and the ticks
            // (0x2AE670) give a time; when it is past the threshold, and the stored target is within about 1.1 m of
            // the ball object's point, the point is kept (the stored target is written back to it).
            Flow refreshTargetPoint()
            {
                r.s32(v0, ball());
                r.s32(v1, g.read<uint32_t>(r.u32(v0) + kBallPackedValue));
                r.s32(v0, int32_t(r.u32(v1)) >> 13);
                if (!(r.s(v1) >= 0))
                {
                    r.s32(v0, r.u32(v1) + 8191);
                    r.s32(v0, int32_t(r.u32(v0)) >> 13);
                }
                r.s32(s0, r.u32(v0) + 22);
                r.u64(a0, r(s1));
                PES6_CALL(0x9B9BA0, 0x9E1920); // Pes6Player_GetKeeperReactionDelay(p)
                r.s32(a0, r.u32(s0) + r.u32(v0));
                PES6_CALL(0x2AE670, 0x9E1928); // frames to ticks
                mtc1(1, r.u32(v0));
                r.s32(v0, 0x590000);
                lwc1(0, kTickThreshold);
                cvtSW(1, 1);
                if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                {
                    r.s32(v1, shortOf(kTargetX));
                    r.s32(a1, ball());
                    r.s32(v0, shortOf(kTargetZ));
                    mtc1(1, r.u32(v1));
                    lwc1(2, r.u32(a1) + kKeeperPointX);
                    r.s32(a0, r.u32(a1) + kKeeperPointX);
                    cvtSW(3, 1);
                    mtc1(0, r.u32(v0));
                    lwc1(1, r.u32(a1) + kKeeperPointZ);
                    cvtSW(0, 0);
                    c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                    c->f[2] = FPU_SUB_S(c->f[2], c->f[3]);
                    cvtWS(1, 2);
                    cvtWS(0, 0);
                    r.s32(v0, bitsOf(1));
                    r.s32(v1, bitsOf(0));
                    r.mult(v0, v0, v0);
                    r.s32(at, 0x10000);
                    r.u64(at, r(at) | 0x4401);
                    r.maddu(v0, v1, v1);
                    r.u64(at, r.s(v0) < r.s(at) ? 1 : 0);
                    if (r(at))
                    {
                        // the point has hardly moved from the stored target: keep the stored one
                        swc1(r.u32(a0), 3);
                        r.s32(v1, shortOf(kTargetZ));
                        r.s32(v0, ball());
                        mtc1(0, r.u32(v1));
                        cvtSW(0, 0);
                        swc1(r.u32(v0) + kKeeperPointZ, 0);
                    }
                }
                // 0x9E1B74
                r.s32(v0, 0x590000);
                r.u64(v1, byteOf(kId));
                r.u64(v0, global8(kControlledIdB));
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x9E1B80, 0x9E1A7C);
                    return pointRecordCheck();
                }
                r.s32(a0, ball());
                PES6_BACK(0x9E1B88, 0x9E19CC);
                return clampPoint();
            }

            // 0x9E19CC: the keeper's point stays within 52.1 m along the pitch (x), then within 2.67 m of the goal centre
            // when the goal-side check says the ball is behind
            Flow clampPoint()
            {
                r.s32(a0, ball());
                luiOri(v0, kHalfLengthLimit);
                mtc1(0, r.u32(v0));
                lwc1(1, r.u32(a0) + kKeeperPointX);
                const bool below = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                r.s32(v1, r.u32(a0) + kKeeperPointX); // the delay slot
                if (!below)
                {
                    swc1(r.u32(v1), 0);
                    PES6_BACK(0x9E1B90, 0x9E1A08);
                }
                else
                {
                    luiOri(v0, kHalfLengthLimitNeg);
                    mtc1(0, r.u32(v0));
                    if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        swc1(r.u32(v1), 0);
                }
                // 0x9E1A08
                r.s32(v1, shortOf(kGoalDirection));
                luiOri(v0, kGoalLineLimitNeg);
                lwc1(1, self() + kPosX);
                mtc1(0, r.u32(v0));
                mtc1(2, r.u32(v1));
                cvtSW(2, 2);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.s32(v1, ball());
                    luiOri(v0, kGoalWidth);
                    mtc1(0, r.u32(v0));
                    lwc1(1, r.u32(v1) + kKeeperPointZ);
                    const bool within = r.compare(FPU_C_OLE_S(c->f[1], c->f[0]));
                    r.s32(v0, r.u32(v1) + kKeeperPointZ); // the delay slot
                    if (!within)
                    {
                        swc1(r.u32(v0), 0);
                        PES6_BACK(0x9E1B98, 0x9E1A58);
                    }
                    // 0x9E1A58
                    r.s32(v1, ball());
                    luiOri(v0, kGoalWidthNeg);
                    mtc1(0, r.u32(v0));
                    lwc1(1, r.u32(v1) + kKeeperPointZ);
                    const bool below2 = r.compare(FPU_C_OLT_S(c->f[1], c->f[0]));
                    r.s32(v0, r.u32(v1) + kKeeperPointZ);
                    if (below2)
                        swc1(r.u32(v0), 0);
                }
                return pointRecordCheck();
            }

            // 0x9E1A7C: the opposing first man's record, the squared distance to the point (0x9B33A0) and the record's
            // check 0x9D8100; when it answers no, the point and the target are restored as they were
            Flow pointRecordCheck()
            {
                r.u64(a0, side());
                r.s32(v1, kFirstManBySide);
                r.s32(v0, 255);
                r.u64(a0, r(a0) ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, global8(r.u32(v1)));
                recordIndex(s0, v1);
                r.s32(v0, ball());
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s1));
                PES6_CALL(0x9B33A0, 0x9E1AD8); // Pes6Player_PlanarDistanceSqToPoint(p, x, z)
                r.s32(t1, shortOf(kTargetX));
                r.s32(v1, r.u32(s0) << 3);
                r.s32(t0, shortOf(kTargetZ));
                r.s32(v1, r.u32(v1) + r.u32(s0));
                r.s32(a3, ball());
                r.s32(a1, r.u32(v1) << 6);
                r.s32(v1, 0x590000);
                r.u64(a0, r(s1));
                r.s32(v1, r.u32(v1) - 6736);
                r.u64(a2, r(v0));
                r.s32(a1, r.u32(v1) + r.u32(a1));
                mtc1(1, r.u32(t1));
                mtc1(0, r.u32(t0));
                cvtSW(23, 1);
                lwc1(21, r.u32(a3) + kKeeperPointX);
                lwc1(20, r.u32(a3) + kKeeperPointZ);
                cvtSW(22, 0); // the delay slot of the jal
                PES6_CALL(0x9D8100, 0x9E1B24); // the record's check of the point
                if (r(v0) != 0)
                {
                    r.s32(v1, 255);
                    putHalf(kRequest, r.u32(v1));
                    return Flow::Leave;
                }
                r.s32(v1, 255);
                cvtWS(0, 23);
                putHalf(kRequest, r.u32(v1));
                r.s32(v1, ball());
                r.s32(a0, bitsOf(0));
                swc1(r.u32(v1) + kKeeperPointX, 21);
                cvtWS(0, 22);
                r.s32(a1, ball());
                swc1(r.u32(a1) + kKeeperPointZ, 20);
                r.s32(v1, bitsOf(0));
                putHalf(kTargetX, r.u32(a0));
                putHalf(kTargetZ, r.u32(v1));
                PES6_BACK(0x9E1B6C, 0x9E1050);
                return Flow::Leave;
            }
        };

        // 0x9E02F0. The goalkeeper's tick.
        Result keeperTick(Guest &g)
        {
            Frame frame{g, 64, 48, 2, 4};
            if (!frame.enter())
                return Result::Declined;
            KeeperTick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9E1BBC);
        }
    }

    void addKeeperRewrites()
    {
        Rewrite r{.name = "Pes6Ai_KeeperTick", .group = "kpx", .addr = 0x9E02F0, .run = keeperTick,
                  .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                  .stackBytes = 4096, .returns = (1u << v0) | (1u << v1), .writes = {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
