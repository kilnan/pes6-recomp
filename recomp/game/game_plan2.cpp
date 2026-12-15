// The ball carrier's plan 2 ("cautious build-up") tick, 0x954910 (game.ovl).
//
// Plan 2 is chosen by the carrier's tick 0x957640 (docs/GAME_AI.md section 16): the player on the ball plays it while
// his team builds up slowly. Each tick walks one decision ladder and ends with at most one action posted (a shot or
// pass through the action chooser, a request into the queue 0xCB56DC: kind 0 kick, kind 1 kick toward a heading,
// kind 3 carry, kind 6 "get rid of it"), or with a change of plan (0x961710) or of sub-stage (+0x1E4).
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared), hex offsets. The function is resumable: every
// call goes through the table with its own original call site (PES6_CALL) and every backward branch of the original,
// taken, is a PES6_BACK (32 cycles and a possible stop). All registers (including the 128-bit halves, kept by the
// 64-bit setters) are left as the original leaves them, because the callees read the arguments and the game's later
// code can see the scratch registers.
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

        // The 112-byte frame: ra at +0x60, s5..s0 below it (128 bit each), no float saves.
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
            Next,    // nothing decided here: go on with the next step of the ladder
            Leave,   // the tick is over (an action was posted, a plan changed, or nothing more to try)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kSlot = 0x11;          // u8 squad slot
        constexpr uint32_t kTeam = 0x12;          // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;          // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14; // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kBodyHeading = 0x26;   // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;    // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kHeldTicks = 0x5C;     // u8 how long the ball has been at his feet
        constexpr uint32_t kPosX = 0xE0;          // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;          // float, across the pitch
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kTargetDistance2 = 0x124; // u32 its squared distance
        constexpr uint32_t kStage = 0x1E4;        // u32 sub-stage of the plan: 0 = just started, 1 = settled
        constexpr uint32_t kStageTimer = 0x1F4;   // u32 countdown refilled from kStageTimerReload at start

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kStageTimerReload = 0x5926EC; // u8
        constexpr uint32_t kPlayClock = 0x591BE4;        // u8 counted in 4-tick units (compared with the side timers)
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot: squad record, attribute +0x81
        constexpr uint32_t kSideTimer = 0xCB5360;        // u32[side]: the side's time-since-event counter
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]: per-side flag read as "free to hold the ball"
        constexpr uint32_t kSideBackHeading = 0xCB5386;  // u16[side]: per-side saved heading
        constexpr uint32_t kHeadingListSide0 = 0xCB5408; // u8 list of sectors of side 0 (side 1: +9 bytes)
        constexpr uint32_t kHeadingThreshold = 0xCA9960; // u8[3] thresholds of the three list scans
        constexpr int32_t kForwardFlagTablePtr = -31080; // gp-relative: pointer to u8[side] "push forward" flags

        constexpr uint32_t kNoHeading = 0xFFFF;          // "no heading found"
        constexpr uint32_t kSector45 = 8192;             // 45 degrees
        constexpr uint32_t kTurn180 = 0x8000;            // half a turn
        // plain comparisons of the original, named by what they mean
        constexpr uint32_t kShotWindow = 12289;          // heading difference < 67.5 degrees
        constexpr uint32_t kPassAheadWindow = 8193;      // within 45 degrees
        constexpr uint32_t kWideOfAim = 16384;           // 90 degrees
        constexpr uint32_t kBackwardOfAim = 18433;       // 101.25 degrees
        constexpr uint32_t kHeadingAheadWindow = 12288;  // 67.5 degrees

        struct Plan2Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan2Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s2); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint8_t side() const { return byteOf(kSide); }

            // -------------------------------------------------------------------------------------------------
            // Step 1. A plan that has just started (stage 0) binds its slot (0x960F50 sets stage 1) and loads the
            // stage timer, then the tick goes on from the top.
            Flow startStage()
            {
                r.s32(v0, wordOf(kStage));
                if (r(v0) == 0)
                {
                    r.s32(a1, 1);
                    PES6_CALL(0x960F50, 0x954960); // Pes6Player_BindSlotIndex(p, 1)
                    r.u64(v0, g.read<uint8_t>(kStageTimerReload));
                    g.write<uint32_t>(carrier() + kStageTimer, r.u32(v0));
                    PES6_BACK(0x954970, 0x95493C);
                }
                return Flow::Next;
            }

            // Step 2. The aim snapped to the 45 degree grid (s0 = heading of the best free sector).
            Flow readAimSector()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x967760, 0x95493C); // Pes6Ai_BestSectorHeading
                r.u64(s0, r(v0) & 0xFFFF);
                return Flow::Next;
            }

            // Step 3. The action chooser may shoot or pass at once: then the tick is done.
            Flow letChooserAct()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x95BCD0, 0x954948); // Pes6Ai_CarrierChooseAction
                return r(v0) ? Flow::Leave : Flow::Next;
            }

            // Step 4. Team phase 4 (all-out attack) abandons the build-up for plan 3. Otherwise the per-tick dice
            // "play a pass to a mate now" (0x95C5E0) may fire.
            Flow switchPlanOrPassDice()
            {
                r.u64(a0, byteOf(0));
                PES6_CALL(0x98ED30, 0x954978); // Pes6Match_GetTeamPhase(id)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 4);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 3);
                    PES6_CALL(0x961710, 0x9549B0); // Pes6Ai_SetCarrierPlan(p, 3)
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0x95C5E0, 0x954994); // Pes6Ai_CarrierTryPassToMate(p, 0)
                return r(v0) ? Flow::Leave : Flow::Next;
            }

            // Step 5. With fewer than 3 opponents in the 45 degree cone ahead (up to the target distance) the carrier
            // may take the ball on himself: he rolls a die against the squad attribute +0x81 (scaled by 0x288670),
            // must be within 20.1 m of the centre line across the pitch, and an opponent must be inside the 33.75
            // degree, 5 m cone along his aim (0x952420 = 0 when somebody is in). Then he asks to carry it (request
            // kind 3, toward the target bearing). Every way out of this step jumps back to the side-flag kick.
            Flow carryOnWhenOpen()
            {
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a3, wordOf(kTargetDistance2));
                r.s32(a2, kSector45);
                r.s32(t0, 1);
                PES6_CALL(0x990590, 0x9549D0); // Pes6Ai_CountMatesInCone(p, bearing, 45 deg, dist2, opponents)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 3);
                if (!r(at))
                    return Flow::Next; // crowded: no carry, fall into the side-flag kick

                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x954AC0); // Pes6Random_Below(100)
                r.u64(s3, r(v0));              // the roll
                // squad record of this player: kSquadTable + 26880 * team + 840 * slot, attribute byte +0x81
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a2, team * 105);
                r.s32(v1, kSquadTable + team * 26880);
                r.s32(a1, 40);
                r.u64(v0, g.read<uint8_t>(r.u32(v1) + slot * 840 + 0x81));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x954B14); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                r.u64(at, r.s(v0) < r.s(s3));  // the roll must beat the scaled attribute
                if (!r(at))
                {
                    PES6_BACK(0x954B20, 0x9549E8);
                    return Flow::Next;
                }

                // across the pitch: |z| < 20.1 m (0x45A14000 = 5152)
                c->f[0] = floatOf(kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45A14000);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    PES6_BACK(0x954B44, 0x9549E8);
                    return Flow::Next;
                }

                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 6144);
                r.s32(a3, 0x190000);
                PES6_CALL(0x952420, 0x954B58); // Pes6Ai_IsConeClear(p, aim, 33.75 deg, 5 m^2)
                if (r(v0))
                {
                    PES6_BACK(0x954B60, 0x9549E8); // lane is clear: nothing to take on
                    return Flow::Next;
                }
                r.u64(a2, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a1, 3);
                PES6_CALL(0xC04F80, 0x954B70); // Pes6Ai_PostKickRequest(p, 3 = carry, bearing)
                r.u64(v1, side());             // the original loads it in the branch delay slot
                PES6_BACK(0x954B78, 0x9549EC);
                return Flow::Next;
            }

            // Step 6. When the side's "push forward" flag is set and he is within 36.1 m of the centre (|x| < 9241,
            // 0x46106400), he asks for a kick (request kind 0) along his aim.
            Flow kickAheadOnSideFlag()
            {
                r.u64(v1, side());
                r.s32(v0, g.read<uint32_t>(r.u32(gp) + uint32_t(kForwardFlagTablePtr)));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                {
                    c->f[0] = floatOf(kPosX);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    r.s32(v0, 0x46106400);
                    c->f[0] = std::bit_cast<float>(r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.u64(a2, halfOf(kAimHeading));
                        r.u64(a0, r(s2));
                        r.u64(a1, 0);
                        PES6_CALL(0xC04F80, 0x954A2C); // Pes6Ai_PostKickRequest(p, 0 = kick, aim)
                    }
                }
                return Flow::Next;
            }

            // The end of the build-up: when the sector of the target bearing is cheap (octant byte < 31) he kicks
            // ahead toward it (request kind 1); otherwise the same with the alternative heading s1; otherwise nothing.
            // Entered with v0 = the stage timer already loaded.
            Flow releaseOrKickAhead()
            {
                if (!r(v0)) // timer expired: may the build-up still go on?
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x954230, 0x954A50); // Pes6Ai_CanPlayPlan2Kick
                    r.u64(v0, r(v0) & 0xFF);
                    if (!r(v0))
                    {
                        r.u64(a0, r(s2));
                        r.s32(a1, 1);
                        PES6_CALL(0x961710, 0x954A68); // Pes6Ai_SetCarrierPlan(p, 1): back to plan 1
                        return Flow::Leave;
                    }
                }
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x952A50, 0x954A78); // Pes6Math_OctantByteFromBearing(bearing)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 31);
                if (r(at))
                {
                    r.u64(a2, halfOf(kTargetBearing));
                    r.u64(a0, r(s2));
                    r.s32(a1, 1);
                    PES6_CALL(0xC04F80, 0x955084); // kick ahead toward the target bearing
                    PES6_BACK(0x95508C, 0x954AB8);
                    return Flow::Leave;
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x952A50, 0x954A90); // octant byte of the alternative heading
                r.u64(v1, r(v0) & 0xFF);
                r.u64(at, r.s(v1) < 31);
                if (!r(at))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                r.u64(a2, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0xC04F80, 0x954AB0); // kick ahead toward the alternative heading
                return Flow::Leave;
            }

            // -------------------------------------------------------------------------------------------------
            // Stage 1 (the settled build-up). Aim vs the sector heading within 67.5 degrees, zone B and the ball
            // held for 3/4 of 20 frames: shot, lob or pass through 0x965B10.
            Flow shotPassOrCrossWhenHeld()
            {
                r.u64(a1, halfOf(kAimHeading));
                r.u64(v0, kNoHeading);
                r.u64(a0, r(s0));
                r.u64(s1, r(v0) & 0xFFFF); // s1 = "no heading yet"
                PES6_CALL(0x9B3070, 0x954B8C); // Pes6Heading_Distance(sector, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kShotWindow);
                if (!r(at))
                    return Flow::Next;
                r.u64(a0, r(s2));
                PES6_CALL(0x98F6C0, 0x954BA4); // Pes6Player_TestPitchZoneB
                if (!r(v0))
                    return Flow::Next;
                r.u64(s3, byteOf(kHeldTicks));
                r.s32(a0, 20);
                PES6_CALL(0x2AE670, 0x954BB8); // frames to ticks (20 frames)
                r.s32(v1, r.u32(v0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(v0)); // 3 * ticks
                r.s32(v0, int32_t(r.u32(v1)) >> 2);
                if (int32_t(r.u32(v1)) < 0)
                {
                    r.s32(v0, r.u32(v1) + 3);
                    r.s32(v0, int32_t(r.u32(v0)) >> 2);
                }
                r.u64(v0, r.s(s3) < r.s(v0)); // held for less than 3/4 of it: not yet
                if (r(v0))
                    return Flow::Next;
                r.u64(a0, r(s2));
                PES6_CALL(0x965B10, 0x954BE4); // Pes6Ai_CarrierShotPassCross
                return r(v0) ? Flow::Leave : Flow::Next;
            }

            // The pass options of the pressed carrier (0x954460): 1 = done, 255 = nothing but go on, 0 = take the
            // side's saved heading as the way out (s1). Leaves a0 = side for the timer test that follows.
            Flow tryPressedPassOptions()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x954460, 0x954BF4); // Pes6Ai_CarrierPressedRunHeadingOrEscapePass
                r.u64(a0, r(v0) & 0xFF);
                r.u64(v1, 0xFF);
                if (r(a0) != r(v1))
                {
                    r.s32(v1, 1);
                    if (r(a0) == r(v1))
                        return Flow::Leave;
                    if (r(a0) == 0)
                    {
                        r.u64(v1, side());
                        r.s32(v0, kSideBackHeading + 2 * r.u32(v1));
                        r.s32(v1, r.u32(v1) << 1);
                        r.u64(s1, g.read<uint16_t>(r.u32(v0)));
                    }
                }
                r.u64(a0, side());
                return Flow::Next;
            }

            // After the side's timer has run (4 * play clock < timer) he turns the ball back: a kick request toward
            // the reversed heading when its sector is cheap (octant < 30), and the plan restarts at 1.
            Flow turnBackWhenTimerRan()
            {
                r.s32(v1, kSideTimer);
                r.u64(v0, g.read<uint8_t>(kPlayClock));
                r.s32(a0, r.u32(a0) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(v1)));
                r.s32(v0, r.u32(v0) << 2);
                r.u64(at, r(v0) < r(v1));
                if (!r(at))
                    return Flow::Next;
                r.u64(v0, r(s1) & 0xFFFF);
                r.s32(v0, r.u32(v0) + 32767);
                r.s32(s3, r.u32(v0) + 1); // reversed heading (+0x8000)
                r.u64(a0, r(s3) & 0xFFFF);
                PES6_CALL(0x952A50, 0x954C7C); // octant byte of the reversed heading
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 30);
                if (!r(at))
                    return Flow::Next;
                r.u64(a2, r(s3) & 0xFFFF);
                r.u64(a0, r(s2));
                r.s32(a1, 1);
                PES6_CALL(0xC04F80, 0x954C9C); // kick toward the reversed heading
                r.u64(a0, r(s2));
                r.s32(a1, 1);
                PES6_CALL(0x961710, 0x954CA8); // Pes6Ai_SetCarrierPlan(p, 1)
                return Flow::Next;
            }

            // In his own half (0x98F7E0), with no heading or a heading within 45 degrees of his body, the build-up
            // pass ladder 0x95EBD0 may play.
            Flow ownHalfBuildUpPass()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x98F7E0, 0x954CB0); // Pes6Ai_IsPlayInOwnHalf
                if (!r(v0))
                    return Flow::Next;
                r.u64(v1, r(s1) & 0xFFFF);
                r.u64(v0, kNoHeading);
                bool bodyAhead = true; // no heading to compare: try anyway
                if (r(v1) != r(v0))
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x954CD4); // Pes6Heading_Distance(body, aim)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kPassAheadWindow);
                    bodyAhead = r(at) != 0;
                }
                if (bodyAhead)
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x95EBD0, 0x954CEC); // Pes6Ai_CarrierPassAlongHeadings
                    if (r(v0))
                        return Flow::Leave;
                }
                return Flow::Next;
            }

            // The three-times pass search when there is a heading (s1): free when the way is behind him and the
            // side's timer ran. Counts the opponents on him (0x9916B0), turns that into a pass power (60 - 3n, at least
            // 1) and a cone (45 degrees + 11.25 per opponent, at most 180), and tries the pass along the sector heading
            // s0 (0x949020) with that cone, then with the cone widened by 33.75 degrees, then (in his own half) a third
            // time with the power raised by 30. Next = nothing played, go on to the pressure check.
            Flow pressedPassSearch()
            {
                r.u64(a0, r(s2));
                r.u64(s3, 60);
                PES6_CALL(0x9916B0, 0x954D98); // Pes6Table_CountLeadingKeyMatches
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s5, r.u32(s3) - r.u32(v0)); // 60 - 3n
                if (!(r.s(s5) > 0))
                    r.s32(s5, 1);
                r.u64(a0, r(s2));
                r.u64(s3, kSector45);
                PES6_CALL(0x9916B0, 0x954DC0); // the same count again
                r.u64(v0, r(v0) & 0xFF);
                const uint32_t widened = kSector45 + ((r.u32(v0) << 11) & 0xFFFF); // 45 deg + 11.25 deg * n
                r.s32(v0, widened);
                r.u64(s3, widened & 0xFFFF);
                r.u64(at, (widened & 0xFFFF) < 0x8001);
                if (!r(at))
                {
                    r.u64(v0, kTurn180); // at most 180 degrees
                    r.u64(s3, kTurn180);
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.u64(a2, r(s5));
                r.u64(a3, r(s3));
                PES6_CALL(0x949020, 0x954E00); // Pes6Ai_TryPassAlongHeading(p, sector, power, cone)
                if (r(v0))
                    return Flow::Leave;

                r.u64(v0, r(s3) & 0xFFFF);
                r.u64(a0, r(s2));
                r.s32(s3, r.u32(v0) + 6144); // cone + 33.75 degrees
                r.u64(a1, r(s0));
                r.u64(a3, r(s3) & 0xFFFF);
                r.u64(a2, r(s5));
                PES6_CALL(0x949020, 0x954F30);
                if (r(v0))
                    return Flow::Leave;
                r.u64(a0, r(s2));
                PES6_CALL(0x98F7E0, 0x954F40); // Pes6Ai_IsPlayInOwnHalf
                if (!r(v0))
                {
                    PES6_BACK(0x954F48, 0x954E3C);
                    return Flow::Next;
                }
                r.s32(a2, r.u32(s5) + 30); // more power
                r.u64(a3, r(s3) & 0xFFFF);
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                PES6_CALL(0x949020, 0x954F5C);
                if (!r(v0))
                {
                    PES6_BACK(0x954F64, 0x954E3C);
                    return Flow::Next;
                }
                return Flow::Leave;
            }

            // No heading at all: pass along the sector heading with power 80 and a 101 degree cone, then along the aim
            // with power 50 and a 78 degree cone, and finally scan the side's lists of sectors (0xCB5408 / 0xCB5411)
            // for the first one above each of three thresholds (0x952FE0) to find a heading for the pressure check.
            Flow passAlongSectorOrScanLists()
            {
                r.u64(a0, r(s2));
                r.u64(a1, r(s0));
                r.s32(a2, 80);
                r.s32(a3, 18432);
                PES6_CALL(0x949020, 0x954E24); // Pes6Ai_TryPassAlongHeading(p, sector, 80, 101 deg)
                if (r(v0))
                    return Flow::Leave;
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s2));
                r.s32(a2, 50);
                r.s32(a3, 14336);
                PES6_CALL(0x949020, 0x954F80); // along the aim, power 50, 78.75 deg
                if (r(v0))
                    return Flow::Leave;
                r.u64(s3, 0);
                for (;;)
                {
                    const uint32_t index = r.u32(s3) & 0xFFFF;
                    r.u64(v1, index);
                    r.s32(v0, kHeadingThreshold + index);
                    const bool firstSide = byteOf(kSide) == 0;
                    r.s32(a0, firstSide ? kHeadingListSide0 : kHeadingListSide0 + 9);
                    r.u64(a2, g.read<uint8_t>(r.u32(v0)));
                    r.s32(a1, 8);
                    PES6_CALL(0x952FE0, firstSide ? 0x954FBC : 0x954FEC); // Pes6Util_FirstListEntryAboveThreshold
                    r.u64(s1, r(v0) & 0xFFFF);
                    r.u64(s4, r(s1) & 0xFFFF);
                    r.u64(v0, kNoHeading);
                    if (r(s4) != r(v0))
                    {
                        PES6_BACK(0x955000, 0x954E3C); // found a heading
                        return Flow::Next;
                    }
                    r.s32(v0, r.u32(s3) + 1);
                    r.u64(s3, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(s3) < 3);
                    if (!r(v0))
                    {
                        PES6_BACK(0x95501C, 0x954E3C); // all three thresholds scanned
                        return Flow::Next;
                    }
                    PES6_BACK(0x955014, 0x954F94);
                }
            }

            // There is a heading s1: if it is within 90 degrees of the body and (within 101 degrees of the aim, or the
            // side's flag is clear), and the side's timer has run long enough (3 * clock < timer), the pressed pass
            // search runs; else go on to the pressure check.
            Flow passSearchWithHeading()
            {
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(s1));
                PES6_CALL(0x9B3070, 0x954D10); // Pes6Heading_Distance(body, heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kWideOfAim);
                if (!r(at))
                    return pressedPassSearch();
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, r(s1));
                PES6_CALL(0x9B3070, 0x954D2C); // Pes6Heading_Distance(heading, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kBackwardOfAim);
                if (!r(at))
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideBlockFlag);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (!r(v0))
                        return pressedPassSearch();
                }
                // timer test: 3 * play clock below the side's timer
                r.u64(a1, side());
                r.s32(a0, kSideTimer);
                r.u64(v1, g.read<uint8_t>(kPlayClock));
                r.s32(v0, r.u32(a1) << 2);
                r.s32(v0, r.u32(a0) + r.u32(v0));
                r.s32(a0, g.read<uint32_t>(r.u32(v0)));
                r.s32(v0, r.u32(v1) << 1);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(at, r(v0) < r(a0));
                if (!r(at))
                    return Flow::Next;
                return pressedPassSearch();
            }

            // The pressure check that ends the settled stage. Fewer than 10 records of the request table with this
            // key, and a heading: 0x964E20 ("must release now") posts request kind 6; in his own half beyond 36.1 m
            // (goal direction * x < -9241, 0xC6106400) 0x964DA0 does the same; otherwise a pass along the reversed aim
            // within 67.5 degrees of the heading, then a steer toward the heading (0x96D0A0) and the end of the
            // build-up. With 10 or more records, or no heading, the plan goes back to 1 (0x961710).
            Flow pressureCheck()
            {
                r.u64(a0, r(s2));
                PES6_CALL(0x9916B0, 0x954E3C); // Pes6Table_CountLeadingKeyMatches
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 10);
                bool giveUp = !r(at);
                if (!giveUp)
                {
                    r.u64(v0, kNoHeading);
                    giveUp = r(s4) == r(v0);
                }
                if (giveUp)
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 1);
                    PES6_CALL(0x961710, 0x955028); // Pes6Ai_SetCarrierPlan(p, 1)
                    return Flow::Leave;
                }
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                PES6_CALL(0x964E20, 0x954E64); // Pes6Ai_CarrierMustReleaseNow(p, heading)
                if (r(v0))
                    return postReleaseRequest(0x955040);

                r.s32(v1, int16_t(halfOf(kGoalDirection)));
                r.s32(v0, 0xC6106400);
                c->f[1] = floatOf(kPosX);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v1))); // mtc1 + cvt.s.w
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))) // deep in his own half
                {
                    r.u64(a0, r(s2));
                    r.u64(a1, r(s1));
                    PES6_CALL(0x964DA0, 0x955054); // Pes6Player_FarFromTargetOutsideZone(p, heading)
                    if (r(v0))
                        return postReleaseRequest(0x95506C);
                    PES6_BACK(0x95505C, 0x954EA4);
                }

                // pass along the reversed aim when the side's flag is clear
                r.u64(v1, side());
                r.s32(v0, kSideBlockFlag);
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                {
                    r.u64(v0, halfOf(kAimHeading));
                    r.u64(a0, r(s1));
                    r.s32(v0, r.u32(v0) + 32767);
                    r.s32(v0, r.u32(v0) + 1);
                    r.u64(a1, r(v0) & 0xFFFF);
                    PES6_CALL(0x9B3070, 0x954ED0); // Pes6Heading_Distance(heading, reversed aim)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kHeadingAheadWindow);
                    if (r(at))
                    {
                        r.u64(a1, r(s0));
                        r.u64(a0, r(s2));
                        r.s32(a2, 35);
                        r.s32(a3, 14336);
                        PES6_CALL(0x949020, 0x954EF4); // TryPassAlongHeading(p, sector, 35, 78.75 deg)
                        if (r(v0))
                            return Flow::Leave;
                    }
                }
                // steer toward the heading, then the end of the build-up with a fresh timer read
                r.u64(a0, r(s2));
                r.u64(a1, r(s1));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x954F0C);
                r.s32(v0, wordOf(kStageTimer));
                PES6_BACK(0x954F14, 0x954A48);
                return releaseOrKickAhead();
            }

            // Request kind 6 ("get rid of it now") for the carrier.
            Flow postReleaseRequest(uint32_t site)
            {
                r.u64(a0, r(s2));
                r.s32(a1, 6);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, site); // Pes6Match_FindOrAddEventRecord(p, 6, 255)
                return Flow::Leave;
            }

            // Stage 1 as a whole.
            Flow settledStage()
            {
                Flow f = shotPassOrCrossWhenHeld();
                if (f != Flow::Next) return f;
                f = tryPressedPassOptions();
                if (f != Flow::Next) return f;
                f = turnBackWhenTimerRan();
                if (f != Flow::Next) return f;
                f = ownHalfBuildUpPass();
                if (f != Flow::Next) return f;
                r.u64(s4, r(s1) & 0xFFFF);
                r.u64(v0, kNoHeading);
                if (r(s4) == r(v0))
                    f = passAlongSectorOrScanLists();
                else
                    f = passSearchWithHeading();
                if (f != Flow::Next) return f;
                return pressureCheck();
            }

            Flow run()
            {
                r.u64(s2, r(a0));
                Flow f = startStage();
                if (f != Flow::Next) return f;
                f = readAimSector();
                if (f != Flow::Next) return f;
                f = letChooserAct();
                if (f != Flow::Next) return f;
                f = switchPlanOrPassDice();
                if (f != Flow::Next) return f;
                f = carryOnWhenOpen();
                if (f != Flow::Next) return f;
                f = kickAheadOnSideFlag();
                if (f != Flow::Next) return f;
                r.s32(v1, wordOf(kStage));
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                    return settledStage();
                r.s32(v0, wordOf(kStageTimer));
                return releaseOrKickAhead();
            }
        };

        // 0x954910. The carrier's tick of plan 2.
        Result carrierPlan2Tick(Guest &g)
        {
            Frame frame{g, 112, 96, 6, 0};
            if (!frame.enter()) return Result::Declined;
            Plan2Tick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x9550B0);
        }
    }

    void addPlan2Rewrites()
    {
        auto plan2 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p2x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan2("Pes6Ai_CarrierPlan2Tick", 0x954910, carrierPlan2Tick, 1u << v0);
    }
}
