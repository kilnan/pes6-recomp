// The ball carrier's plan 12 tick, 0x94A8C0 (game.ovl): Pes6Ai_CarrierPlan12Tick.
//
// Plan 12 is one of the plans picked by 0x960450 (docs/GAME_AI.md section 16). The tick is a small state machine in the
// carrier's +0x1E4 ("stage"): 0 = just started, 1 = the opening run, 2 = turn toward the recorded man, 3 = release
// (the shot / pass / cross helper every tick), 4 = the held advance. Each tick runs one stage, ends with at most one
// action (a pass through 0x949020, the shot / pass / cross helper 0x965B10, a steer 0x96D0A0, a change of stage through
// 0x960F50) and leaves; stage 0 first binds stage 1 and arms the hold timer in +0x1F4, then goes round again.
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared). The function is resumable: every call goes
// through the table with its own original call site (PES6_CALL) and every backward branch of the original, taken, is a
// PES6_BACK (32 cycles and a possible stop). All registers (including the 128-bit halves, kept by the 64-bit setters)
// and HI/LO are left as the original leaves them, because the callees read the arguments and the game's later code can
// see the scratch registers. The "steps" below are the blocks of the original, named by what they test; a step returns
// the step the original runs next.
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include <bit>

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

        // The 64-byte frame: ra at +0x30, s2, s1, s0 below it (128 bit each), no float saves.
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

        // Where the original goes next.
        enum class Step
        {
            Leave,   // the tick is over (epilogue 0x94B3F0)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
            // dispatch
            Dispatch,   // 0x94A8E0: read the stage and branch to it
            StartPlan,  // 0x94AF00: stage 0
            // stage 1, the opening run
            RunOpening,      // 0x94A91C
            RunBindRelease,  // 0x94AF18
            RunBlockedHold,  // 0x94AF28
            RunWingLane,     // 0x94AF44
            RunNearSpot,     // 0x94AFAC
            RunTimerGate,    // 0x94AFC0
            RunOwnedBall,    // 0x94AFFC
            RunPressure,     // 0x94B068
            // the run-heading tail (stage 1's fall-through and the default for any other stage value)
            RunHeading,      // 0x94AC40
            SideBackHeading, // 0x94AC78
            AimVersusBody,   // 0x94ADB8
            RoleCheck,       // 0x94ADD4
            SteerBack,       // 0x94AE80
            AfterSteer,      // 0x94AEB4
            CentreSpot,      // 0x94B36C
            WideAim,         // 0x94B274
            // stages 2, 3, 4
            Stage2,          // 0x94A994
            Stage3,          // 0x94AA58
            Stage4,          // 0x94AA68
            Stage4KickAway,  // 0x94B0F4
            Stage4Timer,     // 0x94AA8C
            Stage4Cone,      // 0x94AA98
            Stage4Soon,      // 0x94AB70
            Stage4Free,      // 0x94ABC0
            Stage4Aim,       // 0x94AC0C
            Stage4Reaim,     // 0x94B1AC
            Stage4Beside,    // 0x94B1E0
            Stage4Fan,       // 0x94B240
            Stage4Hold,      // 0x94B134
        };

#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Step::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Step::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kKind = 0x00;          // u8 index into the player table
        constexpr uint32_t kSlot = 0x11;          // u8 squad slot
        constexpr uint32_t kTeam = 0x12;          // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;          // u8 side index of the per-side tables
        constexpr uint32_t kRole = 0x16;          // u8 role (14 is tested)
        constexpr uint32_t kBodyHeading = 0x26;   // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;    // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kPosX = 0xE0;          // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;          // float, across the pitch
        constexpr uint32_t kFreeHeading = 0x118;  // u16 heading stored by the sector search
        constexpr uint32_t kTargetBearing = 0x120; // u16
        constexpr uint32_t kHeadingByKind = 0x128; // u16[kind]
        constexpr uint32_t kStage = 0x1E4;        // u32 stage of the plan
        constexpr uint32_t kHoldTimer = 0x1F4;    // u32 hold timer in ticks

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kPlayerTable = 0x58E5B0;      // + 576 * index: the player records
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot: squad record, attribute +0x72
        constexpr uint32_t kBallOwnerId = 0x591E4C;      // u8, 0 = nobody has the ball
        constexpr uint32_t kSpotX = 0x591E90;            // float[side]: the side's reference x
        constexpr uint32_t kHoldTicksAfterRelease = 0x5926FC; // u8 frames-to-ticks table entry
        constexpr uint32_t kPlayPhase = 0xCB5382;        // u8
        constexpr uint32_t kSideTimer = 0xCB5360;        // u32[side]
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]
        constexpr uint32_t kSideBackHeading = 0xCB5386;  // u16[side]: heading chosen by 0x94C850
        constexpr uint32_t kSideSteerFlag = 0xCB5394;    // u8[side]: cleared by 0x94C850, passed to the steer as a2
        constexpr int32_t kMatchStatePtr = -32252;       // gp-relative: pointer to the global match struct (float +0x7FC)
        constexpr uint32_t kMatchStateFloat = 0x7FC;     // < -1 m ends the wing-lane tries

        // plain comparisons of the original, named by what they mean
        constexpr uint32_t kHeadingStage = 8192;         // 45 degrees (also: cone of a pass try)
        constexpr uint32_t kTurnedAway = 16384;          // 90 degrees
        constexpr uint32_t kAheadWindow = 12289;         // < 67.5 degrees
        constexpr uint32_t kNearBack = 6144;             // 33.75 degrees

        struct Plan12Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan12Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s1); }
            uint8_t byteAt(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint16_t halfAt(uint32_t addr) const { return g.read<uint16_t>(addr); }
            uint8_t byteOf(uint32_t off) const { return byteAt(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return halfAt(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint32_t side() const { return byteOf(kSide); }

            // Registers the original leaves for "v1 = side; v0 = table + side; v0 = byte".
            uint32_t sideByte(uint32_t table)
            {
                r.u64(v1, side());
                r.s32(v0, table + r.u32(v1));
                r.u64(v0, byteAt(r.u32(v0)));
                return r.u32(v0);
            }

            // "v1 = side * 2; v0 = table + v1" then the u16 into a destination register.
            void sideHalf(uint32_t table, int dest)
            {
                r.u64(v1, side());
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, table + r.u32(v1));
                r.u64(dest, halfAt(r.u32(v0)));
            }

            // 0x960F50(p, stage): store the stage; a0 = the carrier.
            Step bindStage(uint32_t site, uint32_t stage)
            {
                r.u64(a0, r(s1));
                r.s32(a1, stage);
                PES6_CALL(0x960F50, site); // Pes6Player_BindSlotIndex(p, stage)
                return Step::Leave;
            }

            // The squad attribute +0x72 (rescaled by 0x288670 to 0..99) of this player, first use: leaves the registers
            // of the original in a2, a1, v1, v0 and a0 (the argument of the call).
            void loadSquadAttributeFirst()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a2, 105u * team);
                r.s32(a1, 40);
                r.s32(v1, kSquadTable + 26880u * team);
                r.u64(v0, byteAt(kSquadTable + 26880u * team + 840u * slot + 0x72));
                r.u64(a0, r(v0) & 0x7F);
            }

            // The same, second use (the one that also keeps 2048 + 6 * (99 - first) in s0). v0 = the first result.
            void loadSquadAttributeSecond()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a1, 99u - r.u32(v0)); // overwritten below, kept as the original
                r.s32(s0, 6u * (99u - r.u32(v0)) + 2048u);
                r.s32(a3, 15u * team);
                r.s32(v1, 15u * slot);
                r.s32(a2, 26880u * team);
                r.s32(a1, 40);
                r.u64(v0, byteAt(kSquadTable + 26880u * team + 840u * slot + 0x72));
                r.u64(a0, r(v0) & 0x7F);
            }

            // ----------------------------------------------------------------------------------------------------
            // Entry: stage 0 binds stage 1 and arms the hold timer (48 frames in ticks); then the stage is dispatched.
            Step enter()
            {
                r.s32(v0, g.read<uint32_t>(r.u32(a0) + kStage));
                r.u64(s1, r(a0));
                return r(v0) == 0 ? Step::StartPlan : Step::Dispatch;
            }

            Step startPlan()
            {
                r.s32(a1, 1);
                PES6_CALL(0x960F50, 0x94AF00); // Pes6Player_BindSlotIndex(p, 1)
                r.s32(a0, 48);
                PES6_CALL(0x2AE670, 0x94AF08); // frames to ticks (48 frames)
                g.write<uint32_t>(carrier() + kHoldTimer, r.u32(v0));
                PES6_BACK(0x94AF10, 0x94A8E0);
                return Step::Dispatch;
            }

            Step dispatch()
            {
                r.s32(v1, wordOf(kStage));
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                    return Step::Stage4;
                r.s32(a1, 3);
                if (r(v1) == r(a1))
                    return Step::Stage3;
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                    return Step::Stage2;
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                    return Step::RunOpening;
                r.u64(a0, r(s1)); // any other value: the run-heading tail
                return Step::RunHeading;
            }

            // ----------------------------------------------------------------------------------------------------
            // Stage 3: the shot / pass / cross helper every tick.
            Step stage3()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94AA58); // Pes6Ai_CarrierShotPassCross
                return Step::Leave;
            }

            // Stage 2: turn toward the recorded man. The player table's record is picked through the opponent id
            // (0xAFBAB0 maps it to 1 / 12; 255 = nobody gives record 1, else id mod 23). With his heading within
            // 90 degrees of the carrier's body the carrier asks 0x961C80 for the event; else he turns the body
            // toward it by 90 degrees (0x9B32D0) and steers there (0x96D0A0).
            Step stage2()
            {
                r.u64(a0, byteOf(kKind));
                PES6_CALL(0xAFBAB0, 0x94A994); // Pes6Util_ByteBelowTwelveGivesOne
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 1); // nobody: record 1
                }
                else
                {
                    r.u64(a0, byteOf(kKind));
                    PES6_CALL(0xAFBAB0, 0x94A9AC);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 23);
                    // div: LO = id / 23, HI = id % 23 (id is 0..254)
                    c->lo = uint64_t(int64_t(int32_t(r.u32(v1)) / 23));
                    c->hi = uint64_t(int64_t(int32_t(r.u32(v1)) % 23));
                    r.u64(a0, c->hi); // mfhi
                }
                // record = 0x58E5B0 + 576 * index
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(s0, r.u32(v0) + r.u32(v1));
                r.u64(v0, byteAt(r.u32(s0)));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s1));
                r.u64(s2, halfAt(r.u32(v0) + kHeadingByKind));
                r.u64(a0, r(s2));
                PES6_CALL(0x9B3070, 0x94A9FC); // Pes6Heading_Distance(heading, body)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kTurnedAway));
                if (r(at))
                {
                    r.u64(a1, byteAt(r.u32(s0)));
                    r.s32(a2, 1);
                    r.u64(a0, r(s1));
                    r.u64(a3, r(a2));
                    PES6_CALL(0x961C80, 0x94AA20); // Pes6Player_SetPendingEvent(p, kind, 1, 1)
                    return Step::Leave;
                }
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 16384);
                PES6_CALL(0x9B32D0, 0x94AA38); // Pes6Heading_TurnToward(heading, body, 90 deg)
                r.u64(a0, r(s1));
                r.u64(a1, r(v0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x94AA48); // steer toward that heading
                return Step::Leave;
            }

            // ----------------------------------------------------------------------------------------------------
            // Stage 1, the opening run. Nobody has kicked off (play phase 0): stage 3 straight away. While the hold
            // timer runs, or the side's flag is clear, go on to the lane tests; otherwise, within 20.1 m of the
            // centre line across the pitch, an opponent record test (0x9909D0) sends him to the blocked hold (stage 4
            // and a 64 tick timer).
            Step runOpening()
            {
                r.s32(v0, 0xCB0000);
                r.u64(v0, byteAt(kPlayPhase));
                if (!r(v0))
                    return Step::RunBindRelease;
                r.s32(v0, wordOf(kHoldTimer));
                if (r(v0))
                    return Step::RunWingLane;
                if (!sideByte(kSideBlockFlag))
                    return Step::RunWingLane;
                c->f[0] = floatOf(kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45A14000); // 20.16 m
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Step::RunBlockedHold;
                r.u64(a0, r(s1));
                r.s32(a1, 0x40000);
                PES6_CALL(0x9909D0, 0x94A97C); // Pes6Ai_MinIndexedWordBelow(p, 0x40000)
                if (!r(v0))
                    return Step::RunWingLane;
                return Step::RunBlockedHold;
            }

            Step runBindRelease()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x960F50, 0x94AF18); // Pes6Player_BindSlotIndex(p, a1 = 3 still from the dispatch)
                return Step::Leave;
            }

            Step runBlockedHold()
            {
                r.u64(a0, r(s1));
                r.s32(a1, 4);
                PES6_CALL(0x960F50, 0x94AF2C); // stage 4
                r.s32(a0, 64);
                PES6_CALL(0x2AE670, 0x94AF34); // frames to ticks (64 frames)
                g.write<uint32_t>(carrier() + kHoldTimer, r.u32(v0));
                return Step::Leave;
            }

            // The lane tests: when the record test (0x9909D0 with 0x400000) passes and the match state's float is above
            // -1 m, pass along the body heading with power 80 and a 45, then a 90 degree cone (0x949020).
            Step runWingLane()
            {
                r.u64(a0, r(s1));
                r.s32(a1, 0x400000);
                PES6_CALL(0x9909D0, 0x94AF48);
                if (!r(v0))
                    return Step::RunPressure;
                r.s32(v1, g.read<uint32_t>(r.u32(gp) + uint32_t(kMatchStatePtr)));
                r.s32(v0, 0xC3800000u); // -256.0 = -1 m
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[1] = g.read<float>(r.u32(v1) + kMatchStateFloat);
                if (r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                    return Step::RunPressure;
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, kHeadingStage);
                PES6_CALL(0x949020, 0x94AF80); // Pes6Ai_TryPassAlongHeading(p, body, 80, 45 deg)
                if (r(v0))
                    return Step::Leave;
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, kTurnedAway);
                PES6_CALL(0x949020, 0x94AF9C); // the same with a 90 degree cone
                if (r(v0))
                    return Step::Leave;
                return Step::RunNearSpot;
            }

            Step runNearSpot()
            {
                r.u64(a0, r(s1));
                r.s32(a1, 0x240000);
                PES6_CALL(0x9909D0, 0x94AFB0);
                if (r(v0))
                    return Step::RunOwnedBall;
                return Step::RunTimerGate;
            }

            // The hold timer must have run out, and the aim within 90 degrees of the body: stage 3.
            Step runTimerGate()
            {
                r.s32(v0, wordOf(kHoldTimer));
                if (r(v0))
                    return Step::RunPressure;
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x94AFD0); // Pes6Heading_Distance(body, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kTurnedAway + 1));
                if (!r(at))
                    return Step::RunPressure;
                r.u64(a0, r(s1));
                r.s32(a1, 3);
                PES6_CALL(0x960F50, 0x94AFEC); // stage 3
                return Step::Leave;
            }

            // Somebody has the ball: pass along the body heading with a half-turn cone, then (when the side's flag is
            // set) along it again with power 50 and a 90 degree cone. Each way out that finds no pass goes back to the
            // timer gate.
            Step runOwnedBall()
            {
                r.s32(v0, 0x590000);
                r.u64(v0, byteAt(kBallOwnerId));
                if (!r(v0))
                {
                    PES6_BACK(0x94B004, 0x94AFC0);
                    return Step::RunTimerGate;
                }
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 0x8000);
                PES6_CALL(0x949020, 0x94B018); // along the body, power 80, 180 degrees
                if (r(v0))
                    return Step::Leave;
                if (!sideByte(kSideBlockFlag))
                {
                    PES6_BACK(0x94B03C, 0x94AFC0);
                    return Step::RunTimerGate;
                }
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 50);
                r.s32(a3, kTurnedAway);
                PES6_CALL(0x949020, 0x94B050); // along the body, power 50, 90 degrees
                if (!r(v0))
                {
                    PES6_BACK(0x94B058, 0x94AFC0);
                    return Step::RunTimerGate;
                }
                return Step::Leave;
            }

            // The reference-player tests (0x94A450 with 0 and with 1 gate the stages 2): either one passing sends the
            // plan to stage 2; otherwise 0x949D10 (should he kick it away) leads to the shot / pass / cross helper.
            Step runPressure()
            {
                r.u64(a0, r(s1));
                r.u64(a1, 0);
                PES6_CALL(0x94A450, 0x94B06C); // Pes6Ai_ReferencePlayerTest(p, 0)
                if (r(v0))
                    return bindStage(0x94B0BC, 2);
                r.u64(a0, r(s1));
                PES6_CALL(0x949D10, 0x94B07C); // Pes6Ai_CarrierShouldKickAway
                if (!r(v0))
                {
                    PES6_BACK(0x94B084, 0x94AC40);
                    return Step::RunHeading;
                }
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0x94A450, 0x94B090); // Pes6Ai_ReferencePlayerTest(p, 1)
                if (r(v0))
                    return bindStage(0x94B0D0, 2);
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94B0A0); // Pes6Ai_CarrierShotPassCross
                if (!r(v0))
                {
                    PES6_BACK(0x94B0A8, 0x94AC40);
                    return Step::RunHeading;
                }
                return Step::Leave;
            }

            // ----------------------------------------------------------------------------------------------------
            // The run-heading tail. 0x94C850 decides where he runs and stores the heading in 0xCB5386[side]; it
            // returns 1 or 0xFFFF for "hand over" (0x965B10), 0 for "check the stored heading", else nothing more.
            Step runHeading()
            {
                r.u64(a0, r(s1)); // 0x94AC40
                PES6_CALL(0x94C850, 0x94AC44); // Pes6Ai_CarrierRunHeadingPlanHelper
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(v1, 1);
                if (r(a0) == r(v1))
                    return handOver(0x94AEE8);
                r.u64(v1, 0xFFFF);
                if (r(a0) == r(v1))
                    return handOver(0x94AEE8);
                if (r(a0) == 0)
                    return Step::SideBackHeading;
                return Step::Leave;
            }

            Step handOver(uint32_t site)
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, site); // Pes6Ai_CarrierShotPassCross
                return Step::Leave;
            }

            // The stored heading of the side within 33.75 degrees of his body: skip the cone test. Otherwise, when
            // the cone along the stored heading is clear (threshold distance 8 m + 6/256 m per missing attribute
            // point, squared), he may hand over right away: the more skilled (0x72, rescaled) the dribbler, the
            // closer the opponent has to be.
            Step sideBackHeading()
            {
                sideHalf(kSideBackHeading, a1);
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x94AC90); // Pes6Heading_Distance(body, stored heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < int64_t(kNearBack));
                if (r(v0))
                    return Step::AimVersusBody;
                loadSquadAttributeFirst();
                PES6_CALL(0x288670, 0x94ACF0); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                loadSquadAttributeSecond();
                PES6_CALL(0x288670, 0x94AD58);
                r.s32(v1, 99);
                r.s32(v1, r.u32(v1) - r.u32(v0));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + 2048);
                {
                    // mult a3, s0, v0: a3 = LO = low word of the product (squared threshold), HI = the high word
                    const int64_t product = int64_t(int32_t(r.u32(s0))) * int64_t(int32_t(r.u32(v0)));
                    c->lo = uint64_t(int64_t(int32_t(product)));
                    c->hi = uint64_t(int64_t(int32_t(product >> 32)));
                    r.s32(a3, uint32_t(product));
                }
                r.u64(v1, side());
                r.u64(a0, r(s1));
                r.s32(v0, kSideBackHeading);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a1, halfAt(r.u32(v0)));
                r.s32(a2, kHeadingStage);
                PES6_CALL(0x952420, 0x94AD98); // Pes6Ai_IsConeClear(p, stored heading, 45 deg, threshold^2)
                if (r(v0))
                    return Step::AimVersusBody;
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94ADA8); // Pes6Ai_CarrierShotPassCross
                if (r(v0))
                    return Step::Leave;
                return Step::AimVersusBody;
            }

            // The aim within 67.5 degrees of the body: the wide-aim checks; else the role check.
            Step aimVersusBody()
            {
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x94ADBC); // Pes6Heading_Distance(body, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kAheadWindow));
                if (r(at))
                    return Step::WideAim;
                return Step::RoleCheck;
            }

            // Role 14 with a low (< 20) dribble attribute and a stored heading whose octant byte is not 0 steers back
            // toward 0xFFFE (a2 = 0); else steers along the stored heading with the side's flag 0xCB5394. After the
            // steer: the stored heading within 33.75 degrees of the body ends the tick, else a spot test.
            Step roleCheck()
            {
                r.u64(v1, byteOf(kRole));
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    loadSquadAttributeFirst();
                    PES6_CALL(0x288670, 0x94AE2C);
                    r.u64(at, r.s(v0) < 20);
                    if (r(at))
                    {
                        r.u64(v1, side());
                        r.s32(v0, kSideBackHeading);
                        r.s32(v1, r.u32(v1) << 1);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.u64(a0, halfAt(r.u32(v0)));
                        PES6_CALL(0x952A50, 0x94AE54); // Pes6Math_OctantByteFromBearing(stored heading)
                        r.u64(v0, r(v0) & 0xFF);
                        if (r.s(v0) > 0)
                        {
                            r.u64(a0, r(s1));
                            r.u64(a1, 0xFFFE);
                            r.u64(a2, 0);
                            PES6_CALL(0x96D0A0, 0x94AE70); // steer
                            r.u64(v1, side());
                            return Step::AfterSteer;
                        }
                    }
                }
                return Step::SteerBack;
            }

            Step steerBack()
            {
                r.u64(a1, side());
                r.s32(v0, kSideSteerFlag);
                r.s32(v1, kSideBackHeading);
                r.s32(v0, r.u32(v0) + r.u32(a1));
                r.s32(a1, r.u32(a1) << 1);
                r.u64(a2, byteAt(r.u32(v0)));
                r.s32(v1, r.u32(v1) + r.u32(a1));
                r.u64(a1, halfAt(r.u32(v1)));
                r.u64(a0, r(s1));
                PES6_CALL(0x96D0A0, 0x94AEA8); // steer toward the stored heading
                r.u64(v1, side());
                return Step::AfterSteer;
            }

            Step afterSteer()
            {
                r.s32(v0, kSideBackHeading);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a1, halfAt(r.u32(v0)));
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x94AEC8); // Pes6Heading_Distance(body, stored heading)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < int64_t(kNearBack + 1));
                if (!r(at))
                    return Step::CentreSpot;
                return Step::Leave;
            }

            // Within 8 m of the side's reference x and 20.1 m across: the cone 8192 / 0x240000 (a clear one ends the
            // tick) and then the shot / pass / cross helper.
            Step centreSpot()
            {
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 8192);
                r.s32(a3, 0x240000);
                PES6_CALL(0x952420, 0x94B378); // Pes6Ai_IsConeClear(p, body, 45 deg, 0x240000)
                if (r(v0))
                    return Step::Leave;
                r.u64(a0, side());
                r.s32(v1, kSpotX);
                c->f[0] = floatOf(kPosX);
                r.s32(a0, r.u32(a0) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                c->f[1] = g.read<float>(r.u32(v1));
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v1, 0x45000000); // 8 m
                c->f[0] = std::bit_cast<float>(r.u32(v1));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Step::Leave;
                c->f[0] = floatOf(kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v1, 0x45A14000); // 20.16 m
                c->f[0] = std::bit_cast<float>(r.u32(v1));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Step::Leave;
                return handOver(0x94B3E8);
            }

            // The aim is within 67.5 degrees of the body: if the stored heading is also within 45 / 67.5 degrees of the
            // body he can't swing; the fan of pass tries (power 50, cone 56 degrees), the octants of the stored
            // heading and +-45 degrees all below 50 lets him pass at once; otherwise the hand-over helper.
            Step wideAim()
            {
                sideHalf(kSideBackHeading, a1);
                r.u64(a0, halfOf(kBodyHeading));
                PES6_CALL(0x9B3070, 0x94B28C); // Pes6Heading_Distance(body, stored heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(v0, r.s(v0) < 12288);
                if (r(v0))
                {
                    PES6_BACK(0x94B29C, 0x94ADD4);
                    return Step::RoleCheck;
                }
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 50);
                r.s32(a3, 10240);
                PES6_CALL(0x949020, 0x94B2B0); // Pes6Ai_TryPassAlongHeading(p, aim, 50, 56.25 deg)
                if (r(v0))
                    return Step::Leave;
                // octant byte of the stored heading, then of +45 and -45 degrees: all three < 50 skips the hand-over
                r.u64(v1, side());
                r.s32(v0, kSideBackHeading);
                r.s32(v1, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(a0, halfAt(r.u32(v0)));
                PES6_CALL(0x952A50, 0x94B2D4);
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 50);
                if (r(at))
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideBackHeading);
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, halfAt(r.u32(v0)));
                    r.s32(v0, r.u32(v0) + 8192);
                    r.u64(a0, r(v0) & 0xFFFF);
                    PES6_CALL(0x952A50, 0x94B308);
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(v0) < 50);
                    if (r(at))
                    {
                        r.u64(v1, side());
                        r.s32(v0, kSideBackHeading);
                        r.s32(v1, r.u32(v1) << 1);
                        r.s32(v0, r.u32(v0) + r.u32(v1));
                        r.u64(v0, halfAt(r.u32(v0)));
                        r.s32(v0, r.u32(v0) + uint32_t(-8192));
                        r.u64(a0, r(v0) & 0xFFFF);
                        PES6_CALL(0x952A50, 0x94B33C);
                        r.u64(v0, r(v0) & 0xFF);
                        r.u64(v0, r.s(v0) < 50);
                        if (r(v0))
                        {
                            PES6_BACK(0x94B34C, 0x94ADD4);
                            return Step::RoleCheck;
                        }
                    }
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94B354); // Pes6Ai_CarrierShotPassCross
                if (!r(v0))
                {
                    PES6_BACK(0x94B35C, 0x94ADD4);
                    return Step::RoleCheck;
                }
                return Step::Leave;
            }

            // ----------------------------------------------------------------------------------------------------
            // Stage 4, the held advance. The reference-player test 0x94A450 (0) sends him to stage 2; 0x949D10
            // ("should he kick it away") to the second test; with the hold timer still running the tick is over soon.
            Step stage4()
            {
                r.u64(a0, r(s1));
                r.u64(a1, 0);
                PES6_CALL(0x94A450, 0x94AA6C); // Pes6Ai_ReferencePlayerTest(p, 0)
                if (r(v0))
                    return bindStage(0x94B0E4, 2);
                r.u64(a0, r(s1));
                PES6_CALL(0x949D10, 0x94AA7C); // Pes6Ai_CarrierShouldKickAway
                if (r(v0))
                    return Step::Stage4KickAway;
                return Step::Stage4Timer;
            }

            Step stage4KickAway()
            {
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0x94A450, 0x94B0F8); // Pes6Ai_ReferencePlayerTest(p, 1)
                if (r(v0))
                    return bindStage(0x94B124, 2);
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94B108); // Pes6Ai_CarrierShotPassCross
                if (!r(v0))
                {
                    PES6_BACK(0x94B110, 0x94AA8C);
                    return Step::Stage4Timer;
                }
                return Step::Leave;
            }

            Step stage4Timer()
            {
                r.s32(v0, wordOf(kHoldTimer));
                if (!r(v0))
                    return Step::Stage4Hold;
                return Step::Stage4Cone;
            }

            // The timer has run out: it is re-armed from the frames-to-ticks entry 0x5926FC, and a free cone ahead
            // (0x9909D0 with 0x400000 as the test) decides. The reference test (1) sends him to stage 2, the helper
            // to the end of the tick; stage 1 comes back to the run when nothing applies.
            Step stage4Hold()
            {
                r.s32(v0, 0x590000);
                r.u64(a0, r(s1));
                r.u64(v0, byteAt(kHoldTicksAfterRelease));
                r.s32(a1, 0x400000);
                g.write<uint32_t>(carrier() + kHoldTimer, r.u32(v0));
                PES6_CALL(0x9909D0, 0x94B144);
                r.u64(v0, r(v0) & 0xFF);
                if (!r(v0))
                    return bindStage(0x94B188, 1);
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0x94A450, 0x94B15C); // Pes6Ai_ReferencePlayerTest(p, 1)
                if (r(v0))
                    return bindStage(0x94B19C, 2);
                r.u64(a0, r(s1));
                PES6_CALL(0x965B10, 0x94B16C); // Pes6Ai_CarrierShotPassCross
                if (!r(v0))
                {
                    PES6_BACK(0x94B174, 0x94AA98);
                    return Step::Stage4Cone;
                }
                return Step::Leave;
            }

            // With the timer running: the cone along the free heading (+0x118) is tested twice, 45 degrees at 16 m
            // (0x1000000) and 90 degrees at 4 m (0x400000); both clear, and no opponent record below 0x100000, and
            // within 32.1 m along the pitch the hand-over timing is decided by the side's timer (0xCB5360): before
            // 128 frames of it pass along the stored heading (power 80, 45 degrees), before 256 frames along the
            // body (power 80, 90 degrees); else the beside-cone tests.
            Step stage4Cone()
            {
                r.u64(s0, halfOf(kFreeHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 8192);
                r.s32(a3, 0x1000000);
                r.u64(a1, r(s0));
                PES6_CALL(0x952420, 0x94AAA8); // Pes6Ai_IsConeClear(p, heading, 45 deg, 16 m^2)
                if (!r(v0))
                    return Step::Stage4Free;
                r.u64(a0, r(s1));
                r.u64(a1, r(s0));
                r.s32(a2, 16384);
                r.s32(a3, 0x400000);
                PES6_CALL(0x952420, 0x94AAC4); // 90 degrees, 4 m^2
                if (!r(v0))
                    return Step::Stage4Free;
                r.u64(a0, r(s1));
                r.s32(a1, 0x100000);
                PES6_CALL(0x9909D0, 0x94AAD8);
                r.u64(v0, r(v0) & 0xFF);
                if (r(v0))
                    return Step::Stage4Free;
                c->f[0] = floatOf(kPosX);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x46006400); // 32.1 m
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return Step::Stage4Free;
                r.u64(v1, side());
                r.s32(v0, kSideTimer);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s2, g.read<uint32_t>(r.u32(v0)));
                r.s32(a0, 128);
                PES6_CALL(0x2AE670, 0x94AB28); // frames to ticks (128 frames)
                r.u64(at, r(v0) < r(s2));
                if (!r(at))
                    return Step::Stage4Soon;
                r.u64(a0, halfOf(kTargetBearing));
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(a2, 8192);
                PES6_CALL(0x9B32D0, 0x94AB44); // Pes6Heading_TurnToward(bearing, body, 45 deg)
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 8192);
                PES6_CALL(0x949020, 0x94AB58); // Pes6Ai_TryPassAlongHeading(p, heading, 80, 45 deg)
                if (!r(v0))
                    return Step::Stage4Reaim;
                return Step::Leave;
            }

            // The same with 256 frames: pass along the body (power 80, 90 degrees); else the beside-cone tests.
            Step stage4Soon()
            {
                r.u64(v1, side());
                r.s32(v0, kSideTimer);
                r.s32(v1, r.u32(v1) << 2);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s2, g.read<uint32_t>(r.u32(v0)));
                r.s32(a0, 256);
                PES6_CALL(0x2AE670, 0x94AB88); // frames to ticks (256 frames)
                r.u64(at, r(v0) < r(s2));
                if (!r(at))
                    return Step::Stage4Beside;
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 16384);
                PES6_CALL(0x949020, 0x94ABA8); // along the body, power 80, 90 degrees
                if (!r(v0))
                    return Step::Stage4Beside;
                return Step::Leave;
            }

            // Not clear: the opponent is on the way, so he plays the hand-over helper when the way is open to a team-mate
            // (0x949D10, 0x98F750, the side's flag clear), then the pass fan along the aim and the body.
            Step stage4Free()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x949D10, 0x94ABC0); // Pes6Ai_CarrierShouldKickAway
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    PES6_CALL(0x98F750, 0x94ABD0);
                    if (r(v0))
                    {
                        if (!sideByte(kSideBlockFlag))
                        {
                            r.u64(a0, r(s1));
                            PES6_CALL(0x965B10, 0x94ABFC); // Pes6Ai_CarrierShotPassCross
                            if (r(v0))
                                return Step::Leave;
                        }
                    }
                }
                return Step::Stage4Aim;
            }

            Step stage4Aim()
            {
                r.u64(a0, halfOf(kAimHeading));
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(a2, 16384);
                PES6_CALL(0x9B32D0, 0x94AC14); // Pes6Heading_TurnToward(aim, body, 90 deg)
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 8192);
                PES6_CALL(0x949020, 0x94AC28); // Pes6Ai_TryPassAlongHeading(p, heading, 80, 45 deg)
                if (!r(v0))
                    return Step::Stage4Fan;
                return Step::Leave;
            }

            Step stage4Reaim()
            {
                r.u64(a0, halfOf(kTargetBearing));
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(a2, 16384);
                PES6_CALL(0x9B32D0, 0x94B1B4); // Pes6Heading_TurnToward(bearing, body, 90 deg)
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 8192);
                PES6_CALL(0x949020, 0x94B1C8); // Pes6Ai_TryPassAlongHeading(p, heading, 80, 45 deg)
                if (!r(v0))
                {
                    PES6_BACK(0x94B1D0, 0x94AB70);
                    return Step::Stage4Soon;
                }
                return Step::Leave;
            }

            // The free heading s0 against the opponent: with the 90 degree / 4 m cone not clear it is turned toward the
            // body first; then the carrier steers toward the (turned) heading. Always ends the tick.
            Step stage4Beside()
            {
                r.u64(a0, r(s1));
                r.u64(a1, r(s0));
                r.s32(a2, 16384);
                r.s32(a3, 0x400000);
                PES6_CALL(0x952420, 0x94B1EC); // Pes6Ai_IsConeClear(p, heading, 90 deg, 4 m^2)
                if (r(v0))
                {
                    r.u64(a1, halfOf(kBodyHeading));
                }
                else
                {
                    r.u64(a1, halfOf(kBodyHeading));
                    r.u64(a0, r(s0));
                    r.s32(a2, 16384);
                    PES6_CALL(0x9B32D0, 0x94B20C); // Pes6Heading_TurnToward(heading, body, 90 deg)
                    r.u64(s0, r(v0));
                    r.u64(a1, halfOf(kBodyHeading));
                }
                r.u64(a0, r(s0) & 0xFFFF);
                r.s32(a2, 16384);
                PES6_CALL(0x9B32D0, 0x94B220); // Pes6Heading_TurnToward(heading, body, 90 deg)
                r.u64(a0, r(s1));
                r.u64(a1, r(v0));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x94B230); // steer toward it
                return Step::Leave;
            }

            Step stage4Fan()
            {
                r.u64(a0, halfOf(kAimHeading));
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(a2, 8192);
                PES6_CALL(0x9B32D0, 0x94B248); // Pes6Heading_TurnToward(aim, body, 45 deg)
                r.u64(a1, r(v0) & 0xFFFF);
                r.u64(a0, r(s1));
                r.s32(a2, 80);
                r.s32(a3, 12288);
                PES6_CALL(0x949020, 0x94B25C); // Pes6Ai_TryPassAlongHeading(p, heading, 80, 67.5 deg)
                if (!r(v0))
                {
                    PES6_BACK(0x94B264, 0x94AC40);
                    return Step::RunHeading;
                }
                return Step::Leave;
            }

            Step run()
            {
                Step step = enter();
                for (;;)
                {
                    switch (step)
                    {
                    case Step::Leave: return Step::Leave;
                    case Step::Stopped: return Step::Stopped;
                    case Step::Dispatch: step = dispatch(); break;
                    case Step::StartPlan: step = startPlan(); break;
                    case Step::RunOpening: step = runOpening(); break;
                    case Step::RunBindRelease: step = runBindRelease(); break;
                    case Step::RunBlockedHold: step = runBlockedHold(); break;
                    case Step::RunWingLane: step = runWingLane(); break;
                    case Step::RunNearSpot: step = runNearSpot(); break;
                    case Step::RunTimerGate: step = runTimerGate(); break;
                    case Step::RunOwnedBall: step = runOwnedBall(); break;
                    case Step::RunPressure: step = runPressure(); break;
                    case Step::RunHeading: step = runHeading(); break;
                    case Step::SideBackHeading: step = sideBackHeading(); break;
                    case Step::AimVersusBody: step = aimVersusBody(); break;
                    case Step::RoleCheck: step = roleCheck(); break;
                    case Step::SteerBack: step = steerBack(); break;
                    case Step::AfterSteer: step = afterSteer(); break;
                    case Step::CentreSpot: step = centreSpot(); break;
                    case Step::WideAim: step = wideAim(); break;
                    case Step::Stage2: step = stage2(); break;
                    case Step::Stage3: step = stage3(); break;
                    case Step::Stage4: step = stage4(); break;
                    case Step::Stage4KickAway: step = stage4KickAway(); break;
                    case Step::Stage4Timer: step = stage4Timer(); break;
                    case Step::Stage4Cone: step = stage4Cone(); break;
                    case Step::Stage4Soon: step = stage4Soon(); break;
                    case Step::Stage4Free: step = stage4Free(); break;
                    case Step::Stage4Aim: step = stage4Aim(); break;
                    case Step::Stage4Reaim: step = stage4Reaim(); break;
                    case Step::Stage4Beside: step = stage4Beside(); break;
                    case Step::Stage4Fan: step = stage4Fan(); break;
                    case Step::Stage4Hold: step = stage4Hold(); break;
                    }
                }
            }
        };

        // 0x94A8C0. The carrier's tick of plan 12.
        Result carrierPlan12Tick(Guest &g)
        {
            Frame frame{g, 64, 48, 3, 0};
            if (!frame.enter()) return Result::Declined;
            Plan12Tick tick(g);
            if (tick.run() == Step::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x94B400);
        }
    }

    void addPlan12Rewrites()
    {
        auto plan12 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p12x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan12("Pes6Ai_CarrierPlan12Tick", 0x94A8C0, carrierPlan12Tick, 1u << v0);
    }
}
