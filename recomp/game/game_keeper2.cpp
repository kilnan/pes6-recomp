// The goalkeeper's choosers, second part (game.ovl): the functions that the keeper step 0x9E02F0 (game_keeper.cpp)
// and the carrier AI ask. docs/AI_API.md section 9 (the keeper, his fields and verbs) and section 13 (the keeper
// actions, 0x9DFF20 split); docs/GAME_AI.md section 16 (the cover job after a decision).
//
//   0xC230D0  Pes6Ai_QueueCoverJob         put a "cover" job for a player into the 22 order slots at 0xCB595C
//   0x9D8C10  Pes6Keeper_HasCaughtBall     has the keeper reached his point (or is he allowed to stop looking)
//   0x9DFC70  Pes6Keeper_ReactChooser      "React": what the keeper does when the ball is not his to take
//   0x9DFF20  Pes6Keeper_ActionChooser     "Action": hands, dive, claim or save, in the order the situation asks
//   0x9BF770  Pes6Player_CanKeeperHandleBall  may the keeper play the ball with his hands
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared), hex offsets. The functions are resumable: every
// call goes through the table with its own original call site (PES6_CALL) and every backward branch of the original,
// taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume label. All registers (including the
// 128-bit halves, kept by the 64-bit setters), HI/LO, the FPU registers and FCR31 are left as the original leaves
// them, because the callees read the arguments and the later code can see the scratch registers; constants that the
// original loads into a register and never uses again are still loaded.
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
            // div rs, rt (signed, a positive constant divisor): HI = remainder, LO = quotient (as the recompiled code)
            void divide(uint32_t dividend, uint32_t divisor)
            {
                c->lo = uint64_t(int64_t(int32_t(dividend) / int32_t(divisor)));
                c->hi = uint64_t(int64_t(int32_t(dividend) % int32_t(divisor)));
            }
        };

        // The frame of a function: ra at raOffset, `saved` registers below it (128 bit each, s0 up), `floats`
        // single floats f20.. at the bottom.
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
            Leave,   // the function is over
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------------------
        constexpr uint32_t kId = 0x00;               // u8 player id
        constexpr uint32_t kMotion = 0x04;           // ptr animation actor (+0x30 u16: its motion id)
        constexpr uint32_t kSide = 0x13;             // u8 side index of the per-side tables
        constexpr uint32_t kClass = 0x16;            // u8 the action class
        constexpr uint32_t kSubState = 0x18;         // u16 sub-state of the class (0 = just entered)
        constexpr uint32_t kRequest = 0x1A;          // u16 pending request (255 = none, 65 = clearance)
        constexpr uint32_t kSpeed = 0x1C;            // s32 speed
        constexpr uint32_t kHeading = 0x26;          // u16
        constexpr uint32_t kHeadingIntoGoal = 0x30;  // u16 (0x9BD8A0 answer, as the original's +0x30 of the actor)
        constexpr uint32_t kReactionTimer = 0x46;    // u8 countdown
        constexpr uint32_t kPointCase = 0x4A;        // u8
        constexpr uint32_t kCanHandle = 0x4C;        // u8 0x9BF770: may the keeper handle the ball
        constexpr uint32_t kThreatMask = 0x4D;       // u8
        constexpr uint32_t kMotionId = 0xA4;         // u16 the motion the action chooser selected
        constexpr uint32_t kPointAhead = 0xA8;       // u16 copy of kAimHeadingWord
        constexpr uint32_t kActFlags = 0xB0;         // u32 bit 0x10000: the keeper acts (the "Stance" answer)
        constexpr uint32_t kPosX = 0xE0;             // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;             // float, across the pitch
        constexpr uint32_t kBallDistance = 0x114;    // u32 distance to the ball (1/256 m), below 3072 = 12 m
        constexpr uint32_t kTargetX = 0x1CE;         // s16 the point he heads for, integer
        constexpr uint32_t kTargetZ = 0x1D0;         // s16

        // ---- the ball object (the pointer at gp - 32252) ------------------------------------------------------------
        constexpr int32_t kBallObjectPtr = -32252;   // gp-relative
        constexpr uint32_t kKeeperPointX = 0x1454;   // float: the point the keeper should stand on ("Point" answer)
        constexpr uint32_t kKeeperPointZ = 0x145C;   // float

        // ---- globals ----------------------------------------------------------------------------------------------
        constexpr uint32_t kBallCarrierId = 0x591E4C; // u8 id of the player on the ball (0 = nobody)
        constexpr uint32_t kPlayClock = 0x591BE4;     // u8 time unit of the jobs (counted in ticks)
        constexpr uint32_t kFrameCounter = 0x591DC4;  // u32 frame counter
        constexpr uint32_t kPlayPhase = 0x591F24;     // u8 (5 = the ball is in play)
        constexpr uint32_t kTickThreshold = 0x5926D8; // float: a tick count above it means "not yet"
        constexpr uint32_t kTickByteF4 = 0x5926F4;    // u8 ticks

        // ---- the 22 order slots (0xCB52A0 + 0x6BC, 64 bytes each) ---------------------------------------------------
        constexpr uint32_t kJobBase = 0xCB52A0;       // the team-job block
        constexpr uint32_t kSlotBase = 0x6BC;         // first slot, relative to kJobBase
        constexpr uint32_t kSlotCount = 22;
        constexpr uint32_t kSlotSize = 64;
        constexpr uint32_t kSlotKind = 0x00;          // u32 0 = free
        constexpr uint32_t kSlotCountdown = 0x08;     // u32 ticks the order lives
        constexpr uint32_t kSlotX = 0x0C;             // s16 where (x)
        constexpr uint32_t kSlotZ = 0x0E;             // s16 where (z)
        constexpr uint32_t kSlotTarget = 0x10;        // u8 id of the player the order is about
        constexpr uint32_t kJobKindCover = 12;        // the slot kind the cover job writes
        constexpr uint32_t kFarBallCounter = 31;      // +0x10 of the player: from here on the countdown is 3 units

        struct Leaf
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Leaf(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint8_t byteAt(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint32_t wordAt(uint32_t addr) const { return g.read<uint32_t>(addr); }
            uint32_t ball() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallObjectPtr)); }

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
        };

        // ============================================================================================================
        // 0xC230D0  Pes6Ai_QueueCoverJob(p): the job "cover this man" for player p, kind 12 of the order slots.
        //
        // The cover job runs after some decisions end (decisions 13, 33, 23, 22, 18: docs/GAME_AI.md section 16). It is
        // put into the first free one of the 22 order slots, unless a slot already holds a cover job for the same
        // player (then nothing is added and the answer is 0). The slot says where the man stands (his x and z as
        // integers) and how long the job lives: two time units, or three when his +0x10 counter is 31 or more.
        // Returns 1 when the job was queued, 0 when one is already there or when all 22 slots are taken.
        // ============================================================================================================
        struct CoverJob : Leaf
        {
            using Leaf::Leaf;

            Flow run()
            {
                r.u64(a1, byteAt(r.u32(a0) + kId)); // the man the job is about
                r.s32(a2, 0xCB0000);
                r.u64(a3, 0);
                r.s32(a2, r.u32(a2) + (kJobBase & 0xFFFF));
                r.s32(v1, kJobKindCover);

                // Step 1: is there already a cover job for him? (loop head 0xC230E4)
                bool alreadyQueued = false;
                for (;;)
                {
                    r.u64(v0, byteAt(r.u32(a2) + kSlotBase + kSlotTarget));
                    if (r(v0) == r(a1))
                    {
                        r.s32(v0, wordAt(r.u32(a2) + kSlotBase + kSlotKind));
                        if (r(v0) == r(v1))
                        {
                            r.s32(v0, 1);
                            alreadyQueued = true;
                            break;
                        }
                    }
                    r.s32(a3, r.u32(a3) + 1);
                    r.u64(v0, r.s(a3) < int64_t(kSlotCount) ? 1 : 0);
                    r.s32(a2, r.u32(a2) + kSlotSize); // the delay slot of the loop branch
                    if (r(v0) == 0)
                        break; // all slots seen: v0 = 0 (move v0,zero at 0xC23114)
                    PES6_BACK(0xC2310C, 0xC230E4);
                }
                if (alreadyQueued)
                {
                    r.u64(v0, 0); // bnezl: the delay slot runs only when taken
                    return Flow::Leave;
                }
                r.u64(v0, 0);

                // Step 2: the first free slot (kind 0), loop head 0xC2312C.
                r.s32(v1, 0xCB0000);
                r.u64(a2, 0);
                r.s32(v1, r.u32(v1) + (kJobBase & 0xFFFF));
                bool found = false;
                for (;;)
                {
                    r.s32(v0, wordAt(r.u32(v1) + kSlotBase + kSlotKind));
                    if (r(v0) == 0)
                    {
                        r.s32(v0, 0xCB0000);
                        r.s32(v1, r.u32(a2) << 6);
                        r.s32(v0, r.u32(v0) + (kJobBase & 0xFFFF));
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.s32(a2, r.u32(v0) + kSlotBase); // the delay slot: a2 = the free slot
                        found = true;
                        break;
                    }
                    r.s32(a2, r.u32(a2) + 1); // bnezl: the delay slot runs when the slot is busy
                    r.u64(v0, r.s(a2) < int64_t(kSlotCount) ? 1 : 0);
                    r.s32(v1, r.u32(v1) + kSlotSize); // the delay slot of the loop branch
                    if (r(v0) == 0)
                        break;
                    PES6_BACK(0xC23154, 0xC2312C);
                }
                if (!found)
                    r.u64(a2, 0); // 0xC2315C: no free slot
                if (r(a2) == 0)
                {
                    r.u64(v0, 0);
                    return Flow::Leave;
                }

                // Step 3: fill the slot.
                const uint32_t slot = r.u32(a2);
                g.write<uint8_t>(slot + kSlotTarget, uint8_t(r(a1)));
                r.s32(v0, kJobKindCover);
                g.write<uint32_t>(slot + kSlotKind, r.u32(v0));
                r.u64(v0, byteAt(r.u32(a0) + 0x10));
                r.u64(v0, r.s(v0) < int64_t(kFarBallCounter) ? 1 : 0);
                if (r(v0) != 0)
                {
                    // short: two units of the play clock
                    r.s32(v0, 0x590000);
                    r.u64(v0, byteAt(kPlayClock));
                    r.s32(v0, r.u32(v0) << 1);
                    g.write<uint32_t>(slot + kSlotCountdown, r.u32(v0));
                }
                else
                {
                    // long: three units
                    r.s32(v0, 0x590000);
                    r.u64(v1, byteAt(kPlayClock));
                    r.s32(v0, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    g.write<uint32_t>(slot + kSlotCountdown, r.u32(v0)); // the delay slot of the jump
                }
                lwc1(0, r.u32(a0) + kPosX);
                r.s32(v0, 1);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                g.write<uint16_t>(slot + kSlotX, uint16_t(r.u32(v1)));
                lwc1(0, r.u32(a0) + kPosZ);
                cvtWS(0, 0);
                r.s32(v1, bitsOf(0));
                g.write<uint16_t>(slot + kSlotZ, uint16_t(r.u32(v1)));
                return Flow::Leave;
            }
        };

        Result queueCoverJob(Guest &g)
        {
            CoverJob job(g);
            if (job.run() == Flow::Stopped)
                return Result::Resumed;
            auto *c = g.ctx();
            c->branch_pc = 0xC231D8;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ============================================================================================================
        // 0x9D8C10  Pes6Keeper_HasCaughtBall(k)
        //
        // Answers 1 when the keeper has done with the ball, 0 when he has not. The motion check comes first: a keeper
        // whose animation actor plays the motion 419 or 1000 (their meaning is not named in the docs) is not "done". Then the
        // restart state: the gate is open when the play phase is neither 0 nor 5, or when the keeper's act flag
        // (+0xB0 bit 0x10000) is clear; otherwise 0.
        // With the gate open: a ball farther than 3072 (12 m) from him (+0x114) answers 1 at once. Otherwise, when
        // his +0x4E byte is zero, the squared distance to his point (the ball object's +0x1454 / +0x145C, 0x9B33A0)
        // is compared with 0x9000 (0.75 m): within it, 1. Failing that, with nobody on the ball (0x591E4C = 0) the
        // tick byte 0x5926F4 against the threshold 0x5926D8 can answer 1 as well. Whenever the walk to the point is
        // not over (a frame counter 0x591DC4 that is not a multiple of 8, or somebody on the ball), or his +0x4E byte
        // is set, the keeper's own integer target (+0x1CE / +0x1D0) is written as the point on the ball object (so
        // the point follows him) and the answer is 0.
        // ============================================================================================================
        struct HasCaughtBall : Leaf
        {
            using Leaf::Leaf;

            static constexpr uint32_t kMotionHolding = 419;      // 0x1A3
            static constexpr uint32_t kMotionHolding2 = 1000;
            static constexpr uint32_t kBallFarLimit = 3073;      // +0x114 below 3073 (12 m): the ball is near
            static constexpr uint32_t kArrivedDistanceSq = 0x9000; // (0.75 m)^2 in 1/256 m units squared

            // 0x9D8C9C: the keeper's integer target becomes the point on the ball object.
            void followTarget()
            {
                r.s32(v1, uint32_t(int32_t(g.read<int16_t>(r.u32(s0) + kTargetX))));
                r.s32(v0, ball());
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + kKeeperPointX, 0);
                r.s32(v1, uint32_t(int32_t(g.read<int16_t>(r.u32(s0) + kTargetZ))));
                r.s32(v0, ball());
                mtc1(0, r.u32(v1));
                cvtSW(0, 0);
                swc1(r.u32(v0) + kKeeperPointZ, 0);
            }

            Flow run()
            {
                r.s32(v0, kMotionHolding);
                r.s32(v1, wordAt(r.u32(a0) + kMotion));
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + 0x30));
                r.u64(s0, r(a0)); // the delay slot
                if (r(v1) == r(v0))
                    return no();
                r.s32(v0, kMotionHolding2);
                if (r(v1) == r(v0))
                    return no();

                // the restart state
                r.s32(v0, 0x590000);
                r.u64(v1, byteAt(kPlayPhase));
                r.u64(a0, 0);
                bool restartLike = r(v1) == 0; // phase 0 or 5: the gate depends on the act flag
                if (!restartLike)
                {
                    r.s32(v0, 5);
                    restartLike = r(v1) == r(v0);
                }
                if (restartLike)
                {
                    r.s32(v1, wordAt(r.u32(s0) + kActFlags));
                    r.s32(v0, 0x10000);
                    r.u64(v0, r(v1) & r(v0));
                    if (r(v0) == 0)
                        r.s32(a0, 1);
                }
                else
                {
                    r.s32(a0, 1);
                }
                if (r(a0) == 0)
                    return no();

                r.s32(v0, wordAt(r.u32(s0) + kBallDistance));
                r.u64(at, r(v0) < kBallFarLimit ? 1 : 0);
                if (r(at) == 0)
                    return yesDelaySlot();

                r.u64(v0, byteAt(r.u32(s0) + 0x4E));
                if (r(v0) == 0)
                {
                    r.s32(v0, ball()); // the delay slot of beqzl
                    return measureThePoint();
                }
                return followThenNo();
            }

            Flow measureThePoint()
            {
                lwc1(1, r.u32(v0) + kKeeperPointX);
                lwc1(0, r.u32(v0) + kKeeperPointZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s0)); // the delay slot of the jal
                PES6_CALL(0x9B33A0, 0x9D8CEC); // Pes6Player_PlanarDistanceSqToPoint(k, x, z)
                return afterDistance();
            }

            // 0x9D8CF4: back from the distance call (also the resume label of the original).
            Flow afterDistance()
            {
                r.s32(v1, kArrivedDistanceSq);
                r.u64(v0, r.s(v0) < r.s(v1) ? 1 : 0);
                if (r(v0) != 0)
                    return yes();
                r.s32(v0, 0x590000);
                r.u64(v0, byteAt(kBallCarrierId));
                if (r(v0) == 0)
                {
                    // nobody on the ball: the tick byte against the threshold
                    r.s32(v0, 0x590000);
                    r.s32(v1, 0x590000);
                    r.u64(v0, byteAt(kTickByteF4));
                    lwc1(1, r.u32(v1) + 0x26D8); // delay slot (kTickThreshold)
                    mtc1(0, r.u32(v0));
                    cvtSW(0, 0);
                    if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return yes();
                }
                // the walk to the point is not over: an odd frame follows the target
                r.s32(v0, 0x590000);
                r.s32(v0, wordAt(kFrameCounter));
                r.u64(v0, r(v0) & 7);
                if (r(v0) != 0)
                {
                    PES6_BACK(0x9D8D68, 0x9D8C9C);
                    return followThenNo();
                }
                return yes();
            }

            Flow followThenNo()
            {
                followTarget();
                return no();
            }
            Flow no()
            {
                r.u64(v0, 0);
                return Flow::Leave;
            }
            Flow yes()
            {
                r.s32(v0, 1);
                return Flow::Leave;
            }
            Flow yesDelaySlot()
            {
                r.s32(v0, 1); // the delay slot of the branch-likely, run when taken
                return Flow::Leave;
            }
        };

        Result hasCaughtBall(Guest &g)
        {
            Frame frame{g, 32, 16, 1, 0};
            if (!frame.enter())
                return Result::Declined;
            HasCaughtBall k(g);
            if (k.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9D8D7C);
        }


        // ============================================================================================================
        // 0x9DFC70  Pes6Keeper_ReactChooser(k): "React", what the keeper does with a ball that is coming at him.
        //
        // k is the keeper's record. The man on the ball (0x591E4C, none = the record of slot 1) is `carrier`.
        //   1. A shot is coming: the keeper's own ball distance +0x114 is between 769 and 4095, the paired player's
        //      word (0xAA3540) is below 0x1000001 and, when the ball heads into the goal (+0x30, 0x9BD8A0), its
        //      predicted x at tick 0x2AE670(18) + 0x2AE670(10) is within the goal line (52.6 m). When the carrier's
        //      ball distance is 512 or more: React type A (0x9DDCF0) when the keeper may handle the ball (+0x4C),
        //      else type B (0x9D9C50). The call ends the chooser.
        //   2. Otherwise the cached interception (0xA14EC0) for the carrier: when it is not valid it is recomputed
        //      (0xAABA00, backward branch to the check). s0 = the ball's meeting step (+0x68), plus 8 when the
        //      carrier's distance is 385 or more and his speed (+0x1C) is under 2048 (8 more steps to get there).
        //      The keeper's own interception is refreshed (0xAAC070). Then:
        //        - the keeper can handle the ball (+0x4C) and the ball's meeting step is earlier than s0: React A.
        //        - the keeper is close (+0x114 below 768), cannot handle it, is in class 130 or 157 and the carrier's
        //          heading is 80 or more (1/256 turns) off the keeper's point heading (+0xA8), and the meeting step plus
        //          the 0x5926E4 ticks is earlier than s0: the keeper asks for a clearance (+0x1A = 65 through
        //          0xA01560); when that is refused the request is 255. When it is granted the one-second timer is armed
        //          (0xAB3390) and a carrier who is not chase-restricted (0xA1B990) is put into class 24, sub-state 0.
        //        - else the keeper's pointer byte +0x4A is cleared.
        // ============================================================================================================
        struct ReactChooser : Leaf
        {
            using Leaf::Leaf;

            static constexpr uint32_t kKeeperBallNear = 769;      // +0x114 from here: a ball worth reacting to
            static constexpr uint32_t kKeeperBallFar = 4096;      // ... up to here (16 m)
            static constexpr uint32_t kPairedWordLimit = 0x1000001;
            static constexpr uint32_t kGoalLineBits = 0x46526400; // 13465.0 = 52.6 m: the goal line
            static constexpr uint32_t kCarrierMinDistance = 512;
            static constexpr uint32_t kCarrierFarDistance = 385;
            static constexpr uint32_t kSlowSpeed = 2048;
            static constexpr uint32_t kKeeperClose = 768;
            static constexpr uint32_t kHeadingOffLimit = 80;
            static constexpr uint32_t kRequestClearance = 65;
            static constexpr uint32_t kClassKeeperPositioning = 130;
            static constexpr uint32_t kClassKeeperReady = 157;
            static constexpr uint32_t kClassTimed = 24;
            static constexpr uint32_t kBallMeetingStep = 0x68;     // u8 of the ball object
            static constexpr uint32_t kBallPredictedX = 0x47C;     // float[tick]: where the ball will be along the pitch
            static constexpr uint32_t kTickByteE4 = 0x5926E4;      // u8 ticks
            static constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 23 records of 576 bytes, indexed id % 23

            uint32_t keeper() const { return r.u32(s2); }
            uint32_t carrier() const { return r.u32(s1); }
            uint32_t keeperWord(uint32_t off) const { return wordAt(keeper() + off); }
            uint8_t keeperByte(uint32_t off) const { return byteAt(keeper() + off); }

            Flow run()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, 255);
                r.u64(s2, r(a0));
                r.u64(a0, byteAt(kBallCarrierId));
                if (r(a0) == r(v1))
                {
                    r.s32(a0, 1); // nobody on the ball: slot 1 (beql: the delay slot runs when taken)
                }
                else
                {
                    r.s32(v0, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a0, c->hi); // the id modulo 23
                }
                r.s32(v0, r.u32(a0) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(v0, keeperWord(kBallDistance));
                r.s32(a0, r.u32(a0) << 6);
                r.u64(at, r(v0) < kKeeperBallFar ? 1 : 0);
                r.s32(s1, r.u32(v1) + r.u32(a0)); // the carrier's record, in the delay slot
                if (r(at) == 0)
                    return interception();
                r.u64(at, r(v0) < kKeeperBallNear ? 1 : 0);
                if (r(at) != 0)
                    return interception();

                // 1. a shot coming
                r.u64(a0, r(s2));
                PES6_CALL(0xAA3540, 0x9DFCD8); // Pes6Match_ReadPairedPlayerWord(k)
                r.s32(at, 0x1000000);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(v0) < r.s(at) ? 1 : 0);
                if (r(at) == 0)
                    return interception();
                r.u64(v0, g.read<uint16_t>(keeper() + kHeadingIntoGoal));
                if (r(v0) != 0)
                {
                    r.s32(a0, 18);
                    PES6_CALL(0x2AE670, 0x9DFD00); // frames to ticks
                    r.u64(s0, r(v0));
                    r.s32(a0, 10);
                    PES6_CALL(0x2AE670, 0x9DFD0C); // frames to ticks
                    r.s32(v1, r.u32(s0) + r.u32(v0));
                    r.s32(v0, ball());
                    r.s32(v1, r.u32(v1) << 2);
                    r.s32(v0, r.u32(v1) + r.u32(v0));
                    lwc1(0, r.u32(v0) + kBallPredictedX);
                    cvtWS(0, 0);
                    r.s32(v0, bitsOf(0));
                    if (r.s(v0) <= 0)
                        r.s32(v0, 0u - r.u32(v0)); // the absolute value (the delay slot of the branch-likely)
                    mtc1(0, r.u32(v0));
                    cvtSW(1, 0);
                    r.s32(v0, 0x46520000);
                    r.u64(v0, r(v0) | (kGoalLineBits & 0xFFFF));
                    mtc1(0, r.u32(v0));
                    if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        return interception();
                }
                r.s32(v0, wordAt(carrier() + kBallDistance));
                r.u64(v0, r(v0) < kCarrierMinDistance ? 1 : 0);
                if (r(v0) != 0)
                    return interception();
                r.u64(v0, keeperByte(kCanHandle));
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s2)); // the delay slot of the jal
                    PES6_CALL(0x9DDCF0, 0x9DFD80); // Pes6Keeper_ReactA(k)
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s2));
                PES6_CALL(0x9D9C50, 0x9DFD90); // Pes6Keeper_ReactB(k, k)
                return Flow::Leave;
            }

            // 0x9DFDA0: the cached interception of the carrier.
            Flow interception()
            {
                r.u64(a0, r(s1));
                r.u64(a1, r(s2));
                PES6_CALL(0xA14EC0, 0x9DFDA4); // Pes6Ball_CachedInterceptValid(carrier, k)
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1)); // bnezl's delay slot: taken
                    r.s32(a1, 0xFFFFFE80u); // -384
                    r.u64(a2, 0);
                    PES6_CALL(0xAABA00, 0x9DFE44); // Pes6Ball_PredictPlayerIntercept(carrier, -384, 0)
                    r.s32(v1, ball());             // the delay slot of the branch back
                    PES6_BACK(0x9DFE4C, 0x9DFDB8);
                }
                else
                {
                    r.s32(v1, ball());
                }
                return meetingStep();
            }

            // 0x9DFDB8: s0 = the ball's meeting step, 8 more when the carrier is far but slow.
            Flow meetingStep()
            {
                r.s32(v0, wordAt(carrier() + kBallDistance));
                r.u64(at, r(v0) < kCarrierFarDistance ? 1 : 0);
                r.u64(s0, byteAt(r.u32(v1) + kBallMeetingStep)); // the delay slot
                if (r(at) == 0)
                {
                    r.s32(v0, wordAt(carrier() + kSpeed));
                    r.u64(at, r.s(v0) < int64_t(kSlowSpeed) ? 1 : 0);
                    if (r(at) != 0)
                        r.s32(s0, r.u32(s0) + 8);
                }
                r.u64(a0, r(s2)); // the delay slot of the jal
                PES6_CALL(0xAAC070, 0x9DFE54); // Pes6Ball_GetCachedPlayerIntercept(k)
                r.u64(v1, keeperByte(kCanHandle));
                if (r(v1) == 0)
                {
                    PES6_BACK(0x9DFE60, 0x9DFE00);
                    return clearanceRequest();
                }
                r.s32(a0, ball()); // the delay slot of the branch back
                PES6_BACK(0x9DFE68, 0x9DFDE0);
                return handleEarlier();
            }

            // 0x9DFDE0: the keeper can handle the ball: when the ball's meeting step is earlier than s0, React A.
            Flow handleEarlier()
            {
                r.u64(a0, byteAt(r.u32(a0) + kBallMeetingStep));
                r.u64(at, r.s(a0) < r.s(s0) ? 1 : 0);
                if (r(at) != 0)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x9DDCF0, 0x9DFDF0); // Pes6Keeper_ReactA(k)
                    return Flow::Leave;
                }
                return clearanceRequest();
            }

            // 0x9DFE00: a close keeper in class 130 / 157 who cannot handle the ball asks for the clearance.
            Flow clearanceRequest()
            {
                r.s32(a0, keeperWord(kBallDistance));
                r.u64(at, r(a0) < kKeeperClose ? 1 : 0);
                if (r(at) == 0)
                    return refuse();
                r.u64(v1, r(v1) & 0xFF);
                if (r(v1) != 0)
                    return refuse();
                r.u64(a0, keeperByte(kClass));
                r.s32(v1, kClassKeeperPositioning);
                if (r(a0) != r(v1))
                {
                    r.s32(v1, kClassKeeperReady);
                    if (r(a0) != r(v1))
                        return refuse();
                }
                r.u64(a0, g.read<uint16_t>(keeper() + kPointAhead));
                r.u64(a1, g.read<uint16_t>(carrier() + kHeading)); // the delay slot of the jal
                PES6_CALL(0x9B30B0, 0x9DFE74); // Pes6Heading_DistanceCoarse(k's point heading, carrier heading)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(v1, r(v1) < kHeadingOffLimit ? 1 : 0);
                if (r(v1) != 0)
                    return refuse();
                r.s32(a0, ball());
                r.s32(v1, 0x590000);
                r.u64(v1, byteAt(kTickByteE4));
                r.u64(a0, byteAt(r.u32(a0) + kBallMeetingStep));
                r.s32(v1, r.u32(a0) + r.u32(v1));
                r.u64(at, r.s(v1) < r.s(s0) ? 1 : 0);
                if (r(at) == 0)
                    return refuse();
                r.s32(v0, kRequestClearance);
                r.u64(a0, r(s2));
                g.write<uint16_t>(keeper() + kRequest, uint16_t(r.u32(v0))); // the delay slot of the jal
                PES6_CALL(0xA01560, 0x9DFEB4); // asks for the clearance
                if (r(v0) == 0)
                {
                    r.s32(v1, 255);
                    g.write<uint16_t>(keeper() + kRequest, uint16_t(r.u32(v1)));
                    return refuse();
                }
                PES6_CALL(0xAB3390, 0x9DFED4); // Pes6Match_ArmOneSecondTimer
                r.u64(a0, r(s1)); // the delay slot of the next jal
                PES6_CALL(0xA1B990, 0x9DFEDC); // Pes6Player_IsChaseRestricted(carrier)
                r.u64(v1, r(v0) & 0xFF);
                if (r(v1) == 0)
                {
                    r.s32(v1, kClassTimed); // the delay slot of the branch-likely: taken
                    g.write<uint8_t>(carrier() + kClass, uint8_t(r.u32(v1)));
                    g.write<uint16_t>(carrier() + kSubState, 0); // the delay slot of the branch back
                    PES6_BACK(0x9DFEFC, 0x9DFEF0);
                }
                return Flow::Leave;
            }

            // 0x9DFECC: nothing to ask for: the keeper's pointer byte is cleared (the delay slot of the jump).
            Flow refuse()
            {
                g.write<uint8_t>(keeper() + kPointCase, 0);
                return Flow::Leave;
            }
        };

        Result reactChooser(Guest &g)
        {
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter())
                return Result::Declined;
            ReactChooser k(g);
            if (k.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9DFF14);
        }


        // ============================================================================================================
        // 0x9DFF20  Pes6Keeper_ActionChooser(k): "Action", does the keeper start an action, and which.
        //
        // Returns 1 when a keeper action was chosen (the class and the motion were set by the selector that said
        // yes), 0 when the chain must stop with no action (the "Hands" selector answering 255), and otherwise s0:
        // 1 when this call has just made the keeper "ready" (class 130 -> 157), else 0. Four selectors, in this order,
        // each answering yes / no; the first yes ends the chain with 1 (docs/AI_API.md section 13):
        //     0xC51660 Hands   (1 = yes, 255 = stop the chain with 0, anything else = no)
        //     0xC3C0D0 Dive
        //     0xC443E0 Claim
        //     0xC4E110 Save
        //   1. Class 130 (the keeper at his point), the ball in play (0xA07B40), nobody's pad on him (0x997EB0) and his
        //      act flag exactly 0x10000 (the "Stance" answer): he is "ready", class 157, sub-state 0, s0 = 1.
        //   2. A ball 3072 (12 m) or more away from him (+0x114): nothing more, the answer is s0.
        //   3. A keeper who may not handle the ball (+0x4C = 0): only Hands is asked.
        //   4. The pad of controller A is on him (0x591E18 = his id): the ball is attached to him (0x284E60 puts it at
        //      his feet with his heading and the ball's own speed turned into a drop of its +0x30 component over 188,
        //      the ball carrier (0x591E4C) becomes him (0x994560), the ball trajectory is predicted again
        //      (0x284EA0) and the ball's +0x65 gets twice the byte 0x5926E2); then the chain goes on from the carrier test.
        //   5. Nobody on the ball, or the keeper himself: Hands, Dive, Claim, Save.
        //   6. An opponent on the ball: Hands; Dive only when the ball's heading (+0x58) is 104 (1/256 turns, about 146
        //      degrees) or more off his own (+0x10C); Claim; then, when 0xA09950 says the ball is a shot, the ball's
        //      predicted x (tick byte 0x5926EC, times his goal direction +0x14) must be past -52.6 m (the own goal
        //      line) before Save is asked at all; with 0xA09950 saying no, Save is asked at once.
        // ============================================================================================================
        struct ActionChooser : Leaf
        {
            using Leaf::Leaf;

            static constexpr uint32_t kHandsYes = 1;
            static constexpr uint32_t kHandsStop = 255;
            static constexpr uint32_t kBallNearLimit = 3072;           // +0x114 below: the ball is near
            static constexpr uint32_t kActFlagStance = 0x10000;
            static constexpr uint32_t kDiveHeadingLimit = 104;         // 146 degrees
            static constexpr uint32_t kAttachSpeedPad = 512;
            static constexpr uint32_t kClassKeeperPositioning = 130;
            static constexpr uint32_t kClassKeeperReady = 157;
            static constexpr uint32_t kControlledIdA = 0x591E18;       // u8 id the players' controller A is on
            static constexpr uint32_t kTickByteEC = 0x5926EC;          // u8 index into the ball prediction (x) array
            static constexpr uint32_t kTickByteE2 = 0x5926E2;          // u8
            static constexpr uint32_t kTickByteF4v = 0x5926F4;         // u8
            static constexpr uint32_t kBallVertical = 0x30;            // float
            static constexpr uint32_t kBallHeadingField = 0x58;        // u16
            static constexpr uint32_t kBallAttachTicks = 0x65;         // u8
            static constexpr uint32_t kBallPredictedX = 0x47C;         // float[tick]
            static constexpr uint32_t kKeeperAimHeading = 0x10C;       // u16
            static constexpr uint32_t kGoalDirection = 0x14;           // s16 +1 / -1
            static constexpr uint32_t kSpeedDivisor = 0x433C0000;      // 188.0
            static constexpr uint32_t kOwnGoalLineBits = 0xC6526400;   // -13465.0 = -52.6 m

            uint32_t keeper() const { return r.u32(s1); }

            Flow answer(uint32_t v)
            {
                r.s32(v0, v);
                return Flow::Leave;
            }
            Flow answerS0()
            {
                r.u64(v0, r(s0));
                return Flow::Leave;
            }

            Flow run()
            {
                r.s32(v0, kClassKeeperPositioning);
                r.u64(s1, r(a0));
                r.u64(v1, g.read<uint8_t>(keeper() + 0x16));
                r.u64(s0, 0);
                if (r(v1) == r(v0))
                {
                    Flow f = becomeReady();
                    if (f != Flow::Next)
                        return f;
                }
                return decide();
            }

            // 0x9E0018: the keeper at his point turns "ready" (class 157). Every exit of this step goes back to 0x9DFF44.
            Flow becomeReady()
            {
                PES6_CALL(0xA07B40, 0x9E0018); // Pes6Match_IsBallInPlay
                if (r(v0) == 0)
                {
                    PES6_BACK(0x9E0020, 0x9DFF44);
                    return Flow::Next;
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x997EB0, 0x9E0028); // Pes6Table_ByteMatchesAnyOfEight: a pad is on him
                if (r(v0) != 0)
                {
                    PES6_BACK(0x9E0030, 0x9DFF44);
                    return Flow::Next;
                }
                r.s32(v1, g.read<uint32_t>(keeper() + kActFlags));
                r.s32(v0, kActFlagStance);
                if (r(v1) != r(v0))
                {
                    PES6_BACK(0x9E0040, 0x9DFF44);
                    return Flow::Next;
                }
                r.s32(v0, kClassKeeperReady);
                r.s32(s0, 1);
                g.write<uint8_t>(keeper() + 0x16, uint8_t(r.u32(v0)));
                g.write<uint16_t>(keeper() + kSubState, 0);
                PES6_BACK(0x9E0054, 0x9DFF44);
                return Flow::Next;
            }

            // 0x9DFF44
            Flow decide()
            {
                r.s32(v0, g.read<uint32_t>(keeper() + kBallDistance));
                r.u64(at, r(v0) < kBallNearLimit ? 1 : 0);
                if (r(at) == 0)
                    return answerS0();
                r.u64(v0, g.read<uint8_t>(keeper() + kCanHandle));
                if (r(v0) == 0)
                    return handsOnly();
                r.s32(v0, 0x590000);
                r.u64(v1, g.read<uint8_t>(keeper() + kId));
                r.u64(v0, byteAt(kControlledIdA));
                if (r(v1) == r(v0))
                {
                    Flow f = attachBall();
                    if (f != Flow::Next)
                        return f;
                }
                return afterAttach();
            }

            // 0x9E005C: the keeper whose pad is on him gets the ball attached.
            Flow attachBall()
            {
                r.s32(v1, ball());
                r.s32(v0, kSpeedDivisor);
                mtc1(0, r.u32(v0));
                r.u64(a0, r(s1));
                r.u64(a1, g.read<uint16_t>(keeper() + kHeading));
                r.s32(v0, g.read<uint32_t>(keeper() + kSpeed)); // his speed
                lwc1(1, r.u32(v1) + kBallVertical);
                r.s32(a2, r.u32(v0) + kAttachSpeedPad);
                c->f[1] = FPU_NEG_S(c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                cvtWS(0, 0);
                r.s32(a3, bitsOf(0));
                PES6_CALL(0x284E60, 0x9E0090); // attach the ball to the keeper (x, heading, speed + 512, drop)
                r.u64(v1, g.read<uint8_t>(keeper() + kId));
                r.s32(v0, 0x590000);
                g.write<uint8_t>(kBallCarrierId, uint8_t(r.u32(v1)));
                PES6_CALL(0x994560, 0x9E00A0); // the keeper is the man on the ball
                r.s32(v0, 0x590000);
                r.u64(a0, byteAt(kTickByteF4v));
                PES6_CALL(0x284EA0, 0x9E00AC); // Pes6Ball_PredictTrajectory(ticks)
                r.s32(v0, 0x590000);
                r.s32(v1, ball());
                r.u64(v0, byteAt(kTickByteE2));
                r.s32(v0, r.u32(v0) << 1);
                g.write<uint8_t>(r.u32(v1) + kBallAttachTicks, uint8_t(r.u32(v0)));
                PES6_BACK(0x9E00C4, 0x9DFF74);
                return Flow::Next;
            }

            // 0x9DFF74: who is on the ball.
            Flow afterAttach()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, byteAt(kBallCarrierId));
                if (r(v0) == 0)
                    return freeBallChain();
                r.u64(v1, g.read<uint8_t>(keeper() + kId));
                r.u64(v0, r(v0) & 0xFF);
                if (r(v1) == r(v0))
                    return freeBallChain();
                return opponentOnBall();
            }

            // 0x9E01B4: a keeper who may not handle the ball: only Hands.
            Flow handsOnly()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0xC51660, 0x9E01B4); // Hands
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, kHandsYes);
                if (r(v1) == r(v0))
                    return Flow::Leave;
                r.s32(v0, kHandsStop);
                if (r(v1) == r(v0))
                    return answer(0);
                return answerS0();
            }

            // 0x9E0134: nobody (or the keeper) on the ball: Hands, Dive, Claim, Save.
            Flow freeBallChain()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0xC51660, 0x9E0134); // Hands
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, kHandsYes);
                if (r(v1) == r(v0))
                    return Flow::Leave;
                r.s32(v0, kHandsStop);
                if (r(v1) == r(v0))
                    return answer(0);
                r.u64(a0, r(s1));
                PES6_CALL(0xC3C0D0, 0x9E016C); // Dive
                if (r(v0) != 0)
                    return answer(1);
                r.u64(a0, r(s1));
                PES6_CALL(0xC443E0, 0x9E0184); // Claim
                if (r(v0) != 0)
                    return answer(1);
                r.u64(a0, r(s1));
                PES6_CALL(0xC4E110, 0x9E019C); // Save
                if (r(v0) == 0)
                    return answerS0();
                return answer(1);
            }

            // 0x9DFF94: an opponent on the ball.
            Flow opponentOnBall()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0xC51660, 0x9DFF94); // Hands
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, kHandsYes);
                if (r(v1) == r(v0))
                    return Flow::Leave;
                r.s32(v0, kHandsStop);
                if (r(v1) == r(v0))
                    return answer(0);
                r.s32(v0, ball()); // the delay slot of the jump
                r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallHeadingField));
                r.u64(a0, g.read<uint16_t>(keeper() + kKeeperAimHeading)); // the delay slot of the jal
                PES6_CALL(0x9B30B0, 0x9DFFD0); // Pes6Heading_DistanceCoarse(his aim, the ball's heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r(v0) < kDiveHeadingLimit ? 1 : 0);
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0xC3C0D0, 0x9DFFE8); // Dive (only for a ball far off his heading)
                    if (r(v0) != 0)
                        return answer(1);
                }
                r.u64(a0, r(s1));
                PES6_CALL(0xC443E0, 0x9E0000); // Claim
                if (r(v0) != 0)
                    return answer(1);
                r.u64(a0, r(s1));
                PES6_CALL(0xA09950, 0x9E00CC); // is the ball a shot at his goal
                if (r(v0) != 0)
                {
                    // its predicted x (times his goal direction) must be past the own goal line
                    r.s32(v0, 0x590000);
                    r.s32(v1, uint32_t(int32_t(g.read<int16_t>(keeper() + kGoalDirection))));
                    r.u64(a0, byteAt(kTickByteEC));
                    r.s32(a1, ball());
                    mtc1(2, r.u32(v1));
                    r.s32(v0, kOwnGoalLineBits);
                    r.u64(v0, r(v0) | (kOwnGoalLineBits & 0xFFFF));
                    mtc1(0, r.u32(v0));
                    cvtSW(2, 2);
                    r.s32(v0, r.u32(a0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(a1));
                    lwc1(1, r.u32(v0) + kBallPredictedX);
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        return answerS0();
                }
                r.u64(a0, r(s1));
                PES6_CALL(0xC4E110, 0x9E011C); // Save
                if (r(v0) == 0)
                    return answerS0();
                return answer(1);
            }
        };

        Result actionChooser(Guest &g)
        {
            Frame frame{g, 48, 32, 2, 0};
            if (!frame.enter())
                return Result::Declined;
            ActionChooser k(g);
            if (k.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9E01F8);
        }


        // ============================================================================================================
        // 0x9BF770  Pes6Player_CanKeeperHandleBall(k, checkPosition)
        //
        // May the keeper k play the ball with his hands now? Returns 1 (yes) or 0 (no); the game stores the answer in
        // k +0x4C. Written again from the original (the earlier game_m2.cpp attempt diverged).
        //
        // The ball object keeps its last touches: the ids of the players who touched it at +0x96 (index 0 = the
        // latest), the kind of each touch at +0x8C (16 = a kick; 1 and 2 are read as a team mate's pass), and the
        // ball's current action at +0x84. The meaning of the numbers is inferred from the code ([I]), not from names.
        //
        //   1. Nobody on the second pad (0x591E19 = 255): no.
        //   2. The match flow. 0x591C09 = 7, or the flow state 0x9E1C90(1) = 5, is a dead-ball state: the ball action
        //      must be 9 and 64 frames (0x2AE670) must make at least the threshold 0x5926D8 in ticks: yes then, else
        //      no. Otherwise, in flow state 1 a restart taker (0xCBCDE2 = the keeper's id, with the counter 0xCBCDE8
        //      running) says no, in flow state 10 the pad bytes 0x5926FE = 4, 0x5926FD = 1 with the same taker say no,
        //      and in any other state the play phase 3 or 1 (0x591F24) says no.
        //   3. With checkPosition set the keeper must be where a keeper takes the ball: 0x98F150 true, the ball's
        //      predicted x (tick byte 0x5926E4) times his goal direction at most -9241 (-36.1 m, his own area) and the
        //      predicted |z| at most 5160 (20.2 m).
        //   4. The touch history. He must have touched the ball (else no), and the touch must not be a kick (kind 16);
        //      a touch of kind 1 or 2 by his own team says no; the ball action 16 says no; the action 11 with the
        //      two words +0xA4 = 0 and +0xA6 = 11 says yes at once.
        //   5. With the keeper on the ball (0x591E4C) or the action 13 and no touch kind recorded for the two latest
        //      touches, the teams of the last two touchers (0xAFBAB0) are compared: equal says no. A touch before the
        //      latest of kind 16 says no, of kind 15, 8 or 11 says yes.
        //   6. When the keeper is not the second pad's player: the ball action 11, 14, 15, 8 or 10 says yes; the
        //      action 5 says yes when the keeper is nearer (0x9B33A0) to the predicted ball point than the second
        //      pad's player and the predicted value +0xFC of that tick is 4353 or more.
        //   7. Last, by the man on the ball (0x591E4C): with nobody (or the keeper) on it, the latest toucher other
        //      than the keeper is looked up; a toucher on the other team says yes, one on the keeper's team says yes
        //      only when the touch before is a header or a deflection (15, 8, 11) and no otherwise. With another man on
        //      the ball, 0xA09950 true says yes, the keeper himself on the ball tries again, anyone else says no.
        // ============================================================================================================
        struct CanKeeperHandleBall : Leaf
        {
            using Leaf::Leaf;

            static constexpr uint32_t kControlledIdB = 0x591E19;   // u8 the id the second pad's player has (255 = none)
            static constexpr uint32_t kFlowByte = 0x591C09;        // u8 (7 = a dead-ball state)
            static constexpr uint32_t kRestartTaker = 0xCBCDE2;    // u8 id of the player who takes the restart
            static constexpr uint32_t kRestartCounter = 0xCBCDE8;  // u16
            static constexpr uint32_t kPadSlotByteFD = 0x5926FD;   // u8
            static constexpr uint32_t kPadSlotByteFE = 0x5926FE;   // u8
            static constexpr uint32_t kTickByteE4 = 0x5926E4;      // u8 index into the ball prediction arrays
            static constexpr uint32_t kBallPredictedX = 0x47C;     // float[tick]
            static constexpr uint32_t kBallPredictedZ = 0xB7C;     // float[tick]
            static constexpr uint32_t kBallPredictedValue = 0xFC;  // s32[tick]
            static constexpr uint32_t kBallAction = 0x84;          // u16
            static constexpr uint32_t kBallActionWordA = 0xA4;     // u16
            static constexpr uint32_t kBallActionWordB = 0xA6;     // u16
            static constexpr uint32_t kTouchKind = 0x8C;           // u8[10]
            static constexpr uint32_t kToucherId = 0x96;           // u8[10] (+0x97 = the touch before the latest)
            static constexpr uint32_t kPlayerRecords = 0x58E5B0;   // 23 records of 576 bytes, indexed id % 23
            static constexpr uint32_t kTouchSlots = 10;
            static constexpr uint32_t kKickKind = 16;
            static constexpr uint32_t kBackPassKind1 = 1;
            static constexpr uint32_t kBackPassKind2 = 2;
            static constexpr uint32_t kActionRestart = 9;
            static constexpr uint32_t kActionCross = 11;
            static constexpr uint32_t kActionLongPass = 13;
            static constexpr uint32_t kActionKick = 16;
            static constexpr uint32_t kFlowDeadBall = 7;
            static constexpr uint32_t kTickByteReplay = 64;        // frames converted to ticks for the restart test
            static constexpr uint32_t kPenaltyAreaXBits = 0xC6106400; // -9241.0 (-36.1 m), x times the goal direction
            static constexpr uint32_t kPenaltyAreaZBits = 0x45A14000; //  5160.0 (20.2 m), |z|
            static constexpr uint32_t kPredictedValueLimit = 4353;

            uint32_t keeper() const { return r.u32(s0); }
            Flow answer(uint32_t v)
            {
                r.s32(v0, v);
                return Flow::Leave;
            }

            Flow run()
            {
                r.s32(v0, 0x590000);
                r.u64(s1, r(a1));
                r.u64(v1, byteAt(kControlledIdB));
                r.s32(v0, 255);
                r.u64(s0, r(a0));
                if (r(v1) == r(v0))
                    return answer(0);
                Flow f = matchFlow();
                if (f != Flow::Next)
                    return f;
                if (r(s1) != 0)
                {
                    f = penaltyAreaCheck();
                    if (f != Flow::Next)
                        return f;
                }
                return touchHistory();
            }

            // ---- step 2: the match flow ----------------------------------------------------------------------------
            Flow matchFlow()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, kFlowDeadBall);
                r.u64(v0, byteAt(kFlowByte));
                if (r(v0) != r(v1))
                {
                    r.s32(a0, 1);
                    PES6_CALL(0x9E1C90, 0x9BF7E4); // the match flow state (1 = running, 5 = dead ball, 10 = ...)
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 5);
                    if (r(v1) == r(v0))
                    {
                        PES6_BACK(0x9BF7F4, 0x9BF7B4);
                        r.u64(v0, 1);
                    }
                    else
                    {
                        r.u64(v0, 0);
                        PES6_BACK(0x9BF7FC, 0x9BF7B8);
                    }
                }
                else
                {
                    r.u64(v0, 1);
                }
                if (r(v0) != 0)
                    return restartBall();
                return flowStates();
            }

            // 0x9BF7C0: a dead ball: only a keeper's restart (ball action 9) after enough ticks is handled.
            Flow restartBall()
            {
                r.s32(v1, ball());
                r.s32(v0, kActionRestart);
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + kBallAction));
                if (r(v1) != r(v0))
                    return answer(0); // another ball action: not for the keeper's hands
                r.s32(a0, kTickByteReplay);
                PES6_CALL(0x2AE670, 0x9BF804); // frames to ticks
                mtc1(1, r.u32(v0));
                r.s32(v0, 0x590000);
                lwc1(0, r.u32(v0) + 0x26D8); // the threshold, 0x5926D8
                cvtSW(1, 1);
                if (!r.compare(FPU_C_OLE_S(c->f[0], c->f[1])))
                {
                    PES6_BACK(0x9BF820, 0x9BF7D4);
                    return answer(0);
                }
                return answer(1);
            }

            // 0x9BF830: the other flow states.
            Flow flowStates()
            {
                r.s32(a0, 1);
                PES6_CALL(0x9E1C90, 0x9BF830); // the match flow state
                r.u64(v1, r(v0) & 0xFF);
                r.s32(a0, 1);
                if (r(v1) == r(a0))
                {
                    // state 1: a restart taker with a counter running
                    r.s32(v0, 0xCC0000);
                    r.u64(v0, g.read<uint16_t>(kRestartCounter));
                    r.u64(at, 0 < r.s(v0) ? 1 : 0);
                    if (r(at) != 0)
                    {
                        r.s32(v0, 0xCC0000);
                        r.u64(v1, byteAt(keeper()));
                        r.u64(v0, byteAt(kRestartTaker));
                        if (r(v1) == r(v0))
                            return answer(0);
                    }
                    return Flow::Next;
                }
                r.s32(v0, 10);
                if (r(v1) == r(v0))
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, 4);
                    r.u64(v0, byteAt(kPadSlotByteFE));
                    if (r(v0) == r(v1))
                    {
                        r.s32(v0, 0x590000);
                        r.u64(v0, byteAt(kPadSlotByteFD));
                        if (r(v0) == r(a0))
                        {
                            r.s32(v0, 0xCC0000);
                            r.u64(v1, byteAt(keeper()));
                            r.u64(v0, byteAt(kRestartTaker));
                            if (r(v1) == r(v0))
                                return answer(0);
                        }
                    }
                    return Flow::Next;
                }
                // any other state: the play phase 3 or 1 forbids it
                r.s32(v0, 0x590000);
                r.s32(v1, 3);
                r.u64(v0, byteAt(kPlayPhase));
                if (r(v0) == r(v1))
                    return answer(0);
                if (r(v0) == r(a0))
                    return answer(0);
                return Flow::Next;
            }

            // ---- step 3: with checkPosition, the ball must be where a keeper takes it -------------------------------
            Flow penaltyAreaCheck()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0x98F150, 0x9BF900); // is the keeper in his own area
                if (r(v0) == 0)
                    return answer(0);
                r.s32(v0, 0x590000);
                r.s32(v1, uint32_t(int32_t(g.read<int16_t>(keeper() + 0x14))));
                r.u64(a1, byteAt(kTickByteE4));
                r.s32(a0, ball());
                mtc1(2, r.u32(v1));
                r.s32(v0, 0xC6100000);
                r.u64(v0, r(v0) | (kPenaltyAreaXBits & 0xFFFF));
                mtc1(0, r.u32(v0));
                cvtSW(2, 2);
                r.s32(v0, r.u32(a1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(a0));
                lwc1(1, r.u32(v0) + kBallPredictedX);
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return answer(0);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(0, 0);
                r.s32(v0, bitsOf(0));
                if (r.s(v0) <= 0)
                    r.s32(v0, 0u - r.u32(v0)); // |z|
                mtc1(0, r.u32(v0));
                cvtSW(1, 0);
                r.s32(v0, 0x45A10000);
                r.u64(v0, r(v0) | (kPenaltyAreaZBits & 0xFFFF));
                mtc1(0, r.u32(v0));
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Flow::Next;
                return answer(0);
            }

            // ---- step 4: the keeper's own latest touch ---------------------------------------------------------------
            Flow touchHistory()
            {
                r.s32(s1, ball());
                r.u64(a2, 0);
                r.u64(v0, byteAt(keeper()));
                r.s32(a0, kKickKind);
                r.u64(a1, r(s1));
                for (;;)
                {
                    r.u64(v1, byteAt(r.u32(a1) + kToucherId));
                    if (r(v1) != r(v0))
                        break;
                    r.u64(v1, byteAt(r.u32(a1) + kTouchKind));
                    if (r(v1) == r(a0))
                        return answer(0); // the keeper's own kick
                    r.s32(a2, r.u32(a2) + 1);
                    r.u64(v1, r.s(a2) < int64_t(kTouchSlots) ? 1 : 0);
                    r.s32(a1, r.u32(a1) + 1); // the delay slot
                    if (r(v1) == 0)
                        break;
                    PES6_BACK(0x9BF9D8, 0x9BF9B8);
                }
                r.s32(v1, kTouchSlots);
                if (r(a2) == r(v1))
                    return answer(0); // the keeper has not touched it
                r.s32(a0, r.u32(a2) + r.u32(s1));
                r.s32(v1, 255);
                r.u64(a0, byteAt(r.u32(a0) + kToucherId));
                if (r(a0) == r(v1))
                {
                    r.s32(a1, 1);
                }
                else
                {
                    r.s32(v1, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a1, c->hi);
                }
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v1, 0x590000);
                r.s32(a1, r.u32(a0) + r.u32(a1));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(a1, r.u32(a1) << 6);
                r.u64(a0, byteAt(keeper() + 0x13));
                r.s32(v1, r.u32(v1) + r.u32(a1));
                r.u64(v1, byteAt(r.u32(v1) + 0x13));
                if (r(a0) == r(v1))
                {
                    // the toucher is on the keeper's team: a pass of kind 1 / 2 may not be taken
                    r.s32(a0, r.u32(a2) + r.u32(s1));
                    r.s32(v1, 2);
                    r.u64(a0, byteAt(r.u32(a0) + kTouchKind));
                    if (r(a0) == r(v1))
                        return answer(0);
                    r.s32(v1, 1);
                    if (r(a0) == r(v1))
                        return answer(0);
                    r.u64(a1, g.read<uint16_t>(r.u32(s1) + kBallAction));
                }
                else
                {
                    r.u64(a1, g.read<uint16_t>(r.u32(s1) + kBallAction));
                }
                return ballActions();
            }

            // 0x9BFA74: the ball's action.
            Flow ballActions()
            {
                r.s32(v1, kActionKick);
                if (r(a1) == r(v1))
                    return answer(0);
                r.s32(a0, kActionCross);
                if (r(a1) == r(a0))
                {
                    r.u64(v1, g.read<uint16_t>(r.u32(s1) + kBallActionWordA));
                    if (r(v1) == 0)
                    {
                        r.u64(v1, g.read<uint16_t>(r.u32(s1) + kBallActionWordB));
                        if (r(v1) == r(a0))
                            return answer(1);
                    }
                }
                // the keeper (v0 = his id) is on the ball, or the ball action is 13 (a long pass)
                r.s32(v1, 0x590000);
                r.u64(v1, byteAt(kBallCarrierId));
                bool keeperOnBallOrLongPass = r(v0) == r(v1);
                if (!keeperOnBallOrLongPass)
                {
                    r.s32(v0, kActionLongPass);
                    keeperOnBallOrLongPass = r(a1) == r(v0);
                }
                if (keeperOnBallOrLongPass)
                    return teamOfLastTouchers();
                return controlledPlayer();
            }

            // 0x9BFAC8: a ball with no touch kind recorded: compare the teams of the last two touchers.
            Flow teamOfLastTouchers()
            {
                r.u64(v0, byteAt(r.u32(s1) + kTouchKind));
                if (r(v0) != 0)
                    return nextTouchKind();
                r.u64(v0, byteAt(r.u32(s1) + kTouchKind + 1));
                if (r(v0) != 0)
                    return nextTouchKind();
                r.s32(v0, ball());
                r.u64(a0, byteAt(r.u32(v0) + kToucherId)); // the delay slot
                PES6_CALL(0xAFBAB0, 0x9BFAE4); // the team of a player id
                r.u64(a0, byteAt(r.u32(s1) + kToucherId + 1));
                r.u64(s1, r(v0) & 0xFF); // the delay slot of the second jal
                PES6_CALL(0xAFBAB0, 0x9BFAF0); // the team of the touch before
                r.u64(v0, r(v0) & 0xFF);
                if (r(s1) != r(v0))
                    return nextTouchKind();
                return answer(0);
            }

            // 0x9BFDA4: the kind of the second touch decides: 16 no; 15 / 8 / 11 yes; else the ball-action cases.
            Flow nextTouchKind()
            {
                r.s32(s1, ball());
                r.s32(v0, 16);
                r.u64(v1, byteAt(r.u32(s1) + kTouchKind + 1));
                if (r(v1) == r(v0))
                    return answer(0);
                r.s32(v0, 15);
                if (r(v1) == r(v0))
                    return answer(1);
                r.s32(v0, 8);
                if (r(v1) == r(v0))
                    return answer(1);
                r.s32(v0, 11);
                if (r(v1) == r(v0))
                    return answer(1);
                PES6_BACK(0x9BFDDC, 0x9BFB0C);
                return controlledPlayer();
            }

            // 0x9BFB0C: the player of the second pad.
            Flow controlledPlayer()
            {
                r.s32(v0, 0x590000);
                r.u64(v1, byteAt(keeper()));
                r.u64(a0, byteAt(kControlledIdB));
                if (r(v1) != r(a0))
                {
                    r.u64(v1, g.read<uint16_t>(r.u32(s1) + kBallAction));
                    r.s32(v0, 5);
                    if (r(v1) == r(v0))
                        return keeperNearer();
                    static constexpr uint32_t yesActions[] = {11, 14, 15, 8, 10};
                    for (uint32_t action : yesActions)
                    {
                        r.s32(v0, action);
                        if (r(v1) == r(v0))
                            return answer(1);
                    }
                }
                return freeBall();
            }

            // 0x9BFB7C: ball action 5: is the keeper nearer to the predicted ball than the second pad's player?
            Flow keeperNearer()
            {
                r.s32(v0, 255);
                if (r(a0) == r(v0))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.s32(v0, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a0, c->hi);
                }
                r.s32(v0, r.u32(a0) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(s2, ball());
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) - 6736);
                r.u64(v0, byteAt(kTickByteE4));
                r.s32(a0, r.u32(a0) << 6);
                r.s32(s1, r.u32(v1) + r.u32(a0)); // the second pad's player
                r.s32(s3, r.u32(v0) << 2);
                r.s32(v0, r.u32(s3) + r.u32(s2));
                lwc1(1, r.u32(v0) + kBallPredictedX);
                lwc1(0, r.u32(v0) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(a0, r(s0)); // the delay slot
                PES6_CALL(0x9B33A0, 0x9BFBE4); // Pes6Player_PlanarDistanceSqToPoint(keeper, x, z)
                r.s32(v1, r.u32(s3) + r.u32(s2));
                r.u64(a0, r(s1));
                lwc1(1, r.u32(v1) + kBallPredictedX);
                lwc1(0, r.u32(v1) + kBallPredictedZ);
                cvtWS(1, 1);
                cvtWS(0, 0);
                r.s32(a1, bitsOf(1));
                r.s32(a2, bitsOf(0));
                r.u64(s1, r(v0)); // the delay slot: the keeper's distance
                PES6_CALL(0x9B33A0, 0x9BFC0C); // ... and the second pad's player
                r.u64(at, r(s1) < r(v0) ? 1 : 0);
                if (r(at) != 0)
                {
                    r.s32(v0, 0x590000);
                    r.s32(v1, ball());
                    r.u64(v0, byteAt(kTickByteE4));
                    r.s32(v0, r.u32(v0) << 2);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, wordAt(r.u32(v0) + kBallPredictedValue));
                    r.u64(at, r.s(v0) < int64_t(kPredictedValueLimit) ? 1 : 0);
                    if (r(at) == 0)
                        return answer(1);
                }
                return freeBall();
            }

            // 0x9BFC4C: the last toucher's team against the keeper's; a man on the ball is asked about 0xA09950.
            Flow freeBall()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, byteAt(kBallCarrierId));
                if (r(v0) != 0)
                    return manOnBall();
                return lastToucher();
            }

            // 0x9BFDF4
            Flow manOnBall()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0xA09950, 0x9BFDF4); // is the ball a shot at his goal
                if (r(v0) != 0)
                    return answer(1);
                r.s32(v0, 0x590000);
                r.u64(v1, byteAt(keeper()));
                r.u64(v0, byteAt(kBallCarrierId));
                if (r(v0) == r(v1))
                {
                    PES6_BACK(0x9BFE10, 0x9BFC5C);
                    return lastToucher();
                }
                return answer(0);
            }

            // 0x9BFC5C: nobody on the ball (or the keeper): who touched it last, which team.
            Flow lastToucher()
            {
                r.s32(v0, ball());
                r.u64(a0, 0);
                r.u64(t0, byteAt(keeper()));
                r.u64(a1, r(v0));
                for (;;)
                {
                    r.u64(v1, byteAt(r.u32(a1) + kToucherId));
                    if (r(v1) != r(t0))
                        break;
                    r.s32(a0, r.u32(a0) + 1);
                    r.u64(v1, r.s(a0) < 9 ? 1 : 0);
                    r.s32(a1, r.u32(a1) + 1); // the delay slot
                    if (r(v1) == 0)
                        break;
                    PES6_BACK(0x9BFC80, 0x9BFC6C);
                }
                r.s32(a3, r.u32(v0) + kToucherId);
                r.s32(a0, r.u32(a3) + r.u32(a0));
                r.s32(v1, 255);
                r.u64(a0, byteAt(r.u32(a0)));
                if (r(a0) == r(v1))
                {
                    r.s32(a1, 1);
                }
                else
                {
                    r.s32(v1, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a1, c->hi);
                }
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(a0, r.u32(a0) << 6);
                r.u64(a2, byteAt(keeper() + 0x13));
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, byteAt(r.u32(v1) + 0x13));
                if (r(a2) != r(v1))
                    return answer(1); // the toucher was on the other team
                r.u64(a0, byteAt(r.u32(a3)));
                if (r(a0) == r(t0))
                {
                    // the keeper's own touch is the latest: the toucher before him counts
                    r.u64(a0, byteAt(r.u32(v0) + kToucherId + 1));
                    r.s32(v1, 255);
                    if (r(a0) != r(v1))
                    {
                        r.s32(v1, 23);
                        r.divide(r.u32(a0), 23);
                        r.u64(a1, c->hi);
                        r.s32(a0, r.u32(a1) << 3);
                        r.s32(v1, 0x590000);
                        r.s32(a0, r.u32(a0) + r.u32(a1));
                        r.s32(v1, r.u32(v1) - 6736);
                        r.s32(a0, r.u32(a0) << 6);
                        r.s32(s0, r.u32(v1) + r.u32(a0)); // the delay slot of the jump back
                        PES6_BACK(0x9BFE74, 0x9BFD28);
                    }
                    else
                    {
                        PES6_BACK(0x9BFE38, 0x9BFD28);
                    }
                    return touchBefore();
                }
                r.s32(v1, 255);
                if (r(a0) == r(v1))
                {
                    r.s32(a1, 1);
                }
                else
                {
                    r.s32(v1, 23);
                    r.divide(r.u32(a0), 23);
                    r.u64(a1, c->hi);
                }
                r.s32(a0, r.u32(a1) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(a0) + r.u32(a1));
                r.s32(v1, r.u32(v1) - 6736);
                r.s32(a0, r.u32(a0) << 6);
                r.s32(s0, r.u32(v1) + r.u32(a0));
                return touchBefore();
            }

            // 0x9BFD28: s0 = the toucher's record: his team against the keeper's (a2); then the touch before him.
            Flow touchBefore()
            {
                r.u64(v1, byteAt(r.u32(s0) + 0x13));
                if (r(a2) != r(v1))
                    return answer(1);
                r.u64(a0, byteAt(r.u32(v0) + kToucherId + 1));
                r.s32(v1, 255);
                if (r(a0) == r(v1))
                    return answer(0);
                r.u64(v1, byteAt(r.u32(v0) + kTouchKind + 1));
                static constexpr uint32_t yesKinds[] = {15, 8, 11};
                for (uint32_t kind : yesKinds)
                {
                    r.s32(v0, kind);
                    if (r(v1) == r(v0))
                        return answer(1);
                }
                return answer(0);
            }
        };

        Result canKeeperHandleBall(Guest &g)
        {
            Frame frame{g, 80, 64, 4, 0};
            if (!frame.enter())
                return Result::Declined;
            CanKeeperHandleBall k(g);
            if (k.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9BFE9C);
        }

        // @@NEXT@@
    }

    void addKeeper2Rewrites()
    {
        auto k2 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns, bool leaf) {
            Rewrite r{.name = name, .group = "k2x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = leaf ? 0u : 4096u, .returns = returns, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        k2("Pes6Ai_QueueCoverJob", 0xC230D0, queueCoverJob, 1u << v0, true);
        k2("Pes6Keeper_HasCaughtBall", 0x9D8C10, hasCaughtBall, 1u << v0, false);
        k2("Pes6Keeper_ReactChooser", 0x9DFC70, reactChooser, 1u << v0, false);
        k2("Pes6Keeper_ActionChooser", 0x9DFF20, actionChooser, 1u << v0, false);
        k2("Pes6Player_CanKeeperHandleBall", 0x9BF770, canKeeperHandleBall, 1u << v0, false);
    }
}
