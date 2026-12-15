// Four decisions of the ball carrier's action layer (game.ovl): the action chooser, the shot / lob / pass chooser, the
// shoot decision and the shoot-or-kick decision.
//
//   0x95BCD0 Pes6Ai_CarrierChooseAction     the ordered action list of the normal plan: dribble, shot lane, attacking
//                                           action, a random(18) draw in the attacking third, a pass in a 112 degree cone
//   0x965B10 Pes6Ai_CarrierShotPassCross    shot / lob-cross / pass target, then back to the default plan
//   0x941FE0 Pes6Ai_CarrierShootDecision   the shot band and the skill rolls
//   0x96A850 Pes6Ai_CarrierShotOrKickDecision  random(100) against attribute +0x72, cones along +0x120
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared, so 0x100000 is (4 m)^2), hex offsets. 0x952420
// returns 1 when the cone is CLEAR (0 when an opponent is inside); 0x591E4C is the id of the player on the ball (0 =
// nobody); 0x288670 rescales an attribute byte (arguments: value & 0x7F, scale); 0xBBB8C0 is random(n), 0xBBB780 rolls a
// percentage; 0x961710(p, n) writes the plan +0x1E0.
//
// Every function is resumable: every call goes through the table with its own original call site (PES6_CALL) and every
// backward branch of the original, taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume
// label; after such a branch the structured code continues with the step that starts at that label. All registers
// (including the 128-bit halves, kept by the 64-bit setters), HI/LO, the FPU registers and FCR31 are left as the
// original leaves them, because the callees read the arguments and the game's later code can see the scratch registers.
//
// Dead paths of the original that are not written: in 0x95BCD0 the second test "s0 == 255" at 0x95BF8C and the one at
// 0x95C004 can never be true (s0 was just compared with 255 and is callee-saved), and the branch at 0x96A888 (in 0x96A850) after
// "level >= 2" can never be taken (the same comparison was just made).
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

        // The frame: ra at raOffset, then the saved s registers below it (128 bit each).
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

        // What a step of a decision tells the caller to do next.
        enum class Flow
        {
            Next,    // go on with the next step
            Return,  // the function is over: v0 holds the result
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;             // u8 player id (index of the squad slot on the pitch)
        constexpr uint32_t kRole = 0x10;           // u8 role flag, 0 = the cursor-free player
        constexpr uint32_t kSlot = 0x11;           // u8 squad slot
        constexpr uint32_t kTeam = 0x12;           // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;           // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14;  // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kPositionClass = 0x16;  // u8 position class (14 = a goalkeeper-type class in these tests)
        constexpr uint32_t kBodyHeading = 0x26;    // u16 where the body faces
        constexpr uint32_t kAimHeading = 0x2A;     // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kRecvAimTarget = 0x48;  // u8 pass target id (cleared / set by the shot-pass-cross step)
        constexpr uint32_t kRecvFlag = 0x4C;       // u8 "the target is a team-mate" flag
        constexpr uint32_t kPosX = 0xE0;           // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;           // float, across the pitch
        constexpr uint32_t kButtonMask = 0xB4;     // u32 virtual button: 0x8000 shot, 0x2000 lob / cross
        constexpr uint32_t kTimeToBall = 0x110;    // u32 time-like counter compared between the two first men
        constexpr uint32_t kThreatHeading = 0x10C; // u16 heading of that opponent
        constexpr uint32_t kTargetBearing = 0x120; // u16 bearing of the point he is heading for
        constexpr uint32_t kTargetDistance2 = 0x124; // u32 its squared distance
        constexpr uint32_t kMateHeading = 0x128;   // u16[id] heading toward each team-mate

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kPlayerTable = 0x58E5B0;      // + 576 * index: the pitch player records
        constexpr uint32_t kSquadTable = 0x592980;       // + 26880 * team + 840 * slot: squad record
        constexpr uint32_t kBallOwner = 0x591E4C;        // u8 id of the player on the ball, 0 = nobody
        constexpr uint32_t kOpponentFirstMan = 0x591E4F; // u8 + 2 * (side ^ 1): the opponents' first man
        constexpr uint32_t kStageTimerReload = 0x5926EC; // u8 frames-to-ticks table entry
        constexpr uint32_t kSideBlockFlag = 0xCB5372;    // u8[side]
        constexpr uint32_t kPressureLevel = 0xCB5382;    // u8 how hard the side is pressed (0..)
        constexpr uint32_t kSideTimer = 0xCB5360;        // u32[side] time-since-event counter
        constexpr int32_t kMatchGlobalPtr = -32252;      // gp-relative: pointer to the match global struct
        constexpr int32_t kSideFlagTablePtr = -31080;    // gp-relative: pointer to u8[side] flags
        constexpr uint32_t kMatchRefHeading = 0x5C;      // u16 in the match global: reference heading
        constexpr uint32_t kMatchPhase = 0x84;           // u16 in the match global: phase (5 = attack phase)
        constexpr uint32_t kMatchClock = 0x6E;           // u16 in the match global: clock compared with the timer
        constexpr uint32_t kMatchScore = 0x14;           // float in the match global (negative = team behind)

        // squad record attributes (byte, bit 7 = flag)
        constexpr uint32_t kAttrShooting = 0x72, kAttrFinishing = 0x74, kAttrPassing = 0x79, kAttrVision = 0x7A,
                           kAttrFlags = 0x78, kAttrDribbling = 0x81, kAttrRoleBits = 0x86;

        // plain thresholds of the original, named by what they mean
        constexpr uint32_t kSector45 = 8192;             // 45 degrees
        constexpr uint32_t kWithin67 = 12289;            // heading difference < 67.5 degrees
        constexpr uint32_t kWithin90 = 16384;            // 90 degrees
        constexpr uint32_t kRayRange5m = 0x190000;       // (6.25 m)^2 range of a cone test
        constexpr uint32_t kBallSquaredAhead = 0x2710000; // a team-mate farther than this (squared) is not a target

        constexpr uint32_t kPitchHalfWidth17mBits = 0x45894000;
        constexpr uint32_t kFarAcross33mBits = 0x46046400;  // 8473.0
        constexpr uint32_t kAttackLine36mBits = 0x46106400; // 9241.0: 36.1 m from the centre
        constexpr uint32_t kShootZoneFar48mBits = 0x46426400; // 12441.0: 48.6 m
        constexpr uint32_t kShootZoneAcross20mBits = 0x45A14000; // 5152.0: 20.1 m off the centre line
        constexpr uint32_t kTrailingBits = 0xC3800000;   // -256.0

        // A guest function and its machine state: the registers and a few memory helpers.
        struct Core
        {
            Guest &g;
            R5900Context *c;
            Regs r;
            int pReg; // the register holding the player (s1, s2 or s3)

            Core(Guest &guest, int player) : g(guest), c(guest.ctx()), r{guest.ctx()}, pReg(player) {}

            uint32_t player() const { return r.u32(pReg); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(player() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(player() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(player() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(player() + off); }
            uint32_t gpWord(int32_t off) const { return g.read<uint32_t>(r.u32(gp) + uint32_t(off)); }

            // mtc1 / mfc1
            void mtc1(int f, uint32_t bits) { c->f[f] = std::bit_cast<float>(bits); }

            // div (signed) as the recompiled code leaves HI and LO
            void divide(int32_t dividend, int32_t divisor)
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
                    c->lo = (dividend < 0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;
                    c->hi = uint64_t(int64_t(dividend));
                }
            }

            // The pair "bgez v0; sra dst,v0,shift; addiu v0,v0,round; sra dst,v0,shift": dst = v0 / 2^shift rounded
            // toward zero (the shift is in the delay slot, so it always runs; a negative v0 is rounded up first).
            void divideByPowerOfTwo(int dst, int shift)
            {
                r.s32(dst, uint32_t(int32_t(r.u32(v0)) >> shift));
                if (r.s(v0) < 0)
                {
                    r.s32(v0, r.u32(v0) + ((1u << shift) - 1));
                    r.s32(dst, uint32_t(int32_t(r.u32(v0)) >> shift));
                }
            }

            // The squad record of the player (kSquadTable + 26880 * team + 840 * slot) and the byte `attr` of it, as
            // the original's index arithmetic leaves the registers right before the call of 0x288670 (attribute
            // rescale): a2 = 105 * team, v1 = table + 26880 * team, v0 = the byte, a0 = byte & 0x7F, a1 = scale;
            // recReg (when not 0) = the record address.
            void loadSquadAttribute(uint32_t attr, uint32_t scale, int recReg = 0)
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                const uint32_t rec = kSquadTable + 26880 * team + 840 * slot;
                r.s32(a2, 105 * team);
                r.s32(v1, kSquadTable + 26880 * team);
                if (recReg)
                    r.s32(recReg, rec);
                r.u64(v0, g.read<uint8_t>(rec + attr));
                r.u64(a0, r(v0) & 0x7F);
                r.s32(a1, scale);
            }
            // The same with the other register allocation (a3 = 15 * team, a2 = 26880 * team, v1 = 15 * slot).
            void loadSquadAttributeAlt(uint32_t attr, uint32_t scale)
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                const uint32_t rec = kSquadTable + 26880 * team + 840 * slot;
                r.s32(a3, 15 * team);
                r.s32(a2, 26880 * team);
                r.s32(v1, 15 * slot);
                r.u64(v0, g.read<uint8_t>(rec + attr));
                r.u64(a0, r(v0) & 0x7F);
                r.s32(a1, scale);
            }
            // dsll32 a0,x,16 / dsra32 a0,a0,16: the signed 16-bit value of x as the percentage argument
            void percentArgument(uint64_t value)
            {
                r.u64(a0, value << 48);
                r.u64(a0, uint64_t(int64_t(r(a0)) >> 48));
            }
        };

        // ==============================================================================================================
        // 0x95BCD0 Pes6Ai_CarrierChooseAction(p): the ordered list of actions of the normal plan. Returns 1 when one
        // was posted (0xC04E00: kind 0 shot, 3 carry, 4 attacking action, 1 shot at the keeper), 2 when a pass to a
        // team-mate was ordered, 0 when he does nothing.
        // ==============================================================================================================
        struct ChooseAction : Core
        {
            ChooseAction(Guest &guest) : Core(guest, s1) {}

            // Step 1 (class 14 only): the best sector heading must lie within 67.5 degrees of the match's reference
            // heading, else he does nothing. 0x95BD34.
            Flow classHeadingGate()
            {
                r.s32(v0, gpWord(kMatchGlobalPtr)); // delay slot of the taken branch
                r.u64(a0, g.read<uint16_t>(r.u32(v0) + kMatchRefHeading));
                PES6_CALL(0x9B3070, 0x95BD34); // Pes6Heading_Distance(reference, sector)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kWithin67));
                if (!r(at))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                PES6_BACK(0x95BD44, 0x95BCFC);
                return Flow::Next;
            }

            // Step 2: when both per-side flags are set the side holds the ball: no action. 0x95BCFC.
            Flow sideFlagsGate()
            {
                r.u64(v1, byteOf(kSide));
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                {
                    r.s32(v0, gpWord(kSideFlagTablePtr));
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                    if (r(v0))
                    {
                        r.u64(v0, 0);
                        return Flow::Return;
                    }
                }
                return Flow::Next;
            }

            // Step 4: in the attacking third (match phase 5, within 17 m of the centre line across, more than 36 m up
            // the pitch, the time counter at least 0x24001) he rolls random(18) against a quarter of his dribbling
            // attribute. Leaves 1 in v0 when the roll succeeds, else 0. Entered with a0 = the sector heading,
            // a1 = the match global, v1 = its phase, v0 = 5.
            Flow attackingThirdRoll()
            {
                if (r(v1) == r(v0))
                {
                    c->f[0] = floatOf(kPosZ);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    r.s32(v0, kPitchHalfWidth17mBits);
                    mtc1(0, r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    {
                        r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                        r.s32(v0, kAttackLine36mBits);
                        c->f[1] = floatOf(kPosX);
                        mtc1(0, r.u32(v0));
                        mtc1(2, r.u32(v1));
                        c->f[2] = FPU_CVT_S_W(std::bit_cast<uint32_t>(c->f[2]));
                        c->f[1] = ps2::mul(c->f[2], c->f[1]); // goalDirection * x: how far up the pitch
                        if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                        {
                            r.s32(v0, wordOf(kTimeToBall));
                            r.u64(at, r(v0) < 0x24001ull);
                            if (!r(at))
                            {
                                r.u64(a1, g.read<uint16_t>(r.u32(a1) + kMatchRefHeading));
                                PES6_CALL(0x9B3070, 0x95BE10); // Pes6Heading_Distance(sector, reference)
                                r.u64(v0, r(v0) & 0xFFFF);
                                r.u64(at, r.s(v0) < int64_t(kSector45));
                                if (r(at))
                                {
                                    r.s32(a0, 18);
                                    PES6_CALL(0xBBB8C0, 0x95BE28); // Pes6Random_Below(18)
                                    r.u64(s0, r(v0));
                                    loadSquadAttribute(kAttrDribbling, 40);
                                    PES6_CALL(0x288670, 0x95BE7C); // Pes6Attribute_Rescale
                                    divideByPowerOfTwo(v1, 2);
                                    r.u64(at, r.s(s0) < r.s(v1)); // the roll is under a quarter of the attribute
                                    if (r(at))
                                    {
                                        r.s32(v0, 1);
                                        return Flow::Next;
                                    }
                                }
                            }
                        }
                    }
                }
                r.u64(v0, 0);
                return Flow::Next;
            }

            // The pass to a team-mate (0x95BF44): the candidate comes from 0x948F20 inside a cone of the target
            // bearing (50 candidates, 112 degrees), must be at most 0x2710000 away (squared) and its body within 45
            // degrees of his aim; then the pass is ordered through 0x961C80 and an action 0xC04E00 for him.
            Flow passToMate()
            {
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x952A50, 0x95BF44); // Pes6Math_OctantByteFromBearing(bearing)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 75);
                if (r(at)) // octant byte under 75: the bearing is not worth a pass
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x95BF5C, 0x95BEE4);
                    return lastResort();
                }
                r.u64(a1, halfOf(kTargetBearing)); // delay slot of the taken branch
                r.s32(t0, 1);
                r.u64(a0, r(s1));
                r.s32(a2, 50);
                r.s32(a3, 20480);
                r.u64(t1, r(t0));
                PES6_CALL(0x948F20, 0x95BF74); // Pes6Ai_PickMateInCone(p, bearing, 50, 112 deg, 1, 1)
                r.u64(s0, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(s0) == r(v0)) // nobody found
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x95BF84, 0x95BEE4);
                    return lastResort();
                }
                r.s32(v0, 23);
                divide(int32_t(r.u32(s0)), 23);
                r.u64(a0, c->hi); // pitch slot of the candidate: id % 23
                // the candidate's record
                r.s32(v0, r.u32(a0) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(v1, r.u32(v1) + uint32_t(-6736));
                r.s32(a0, r.u32(a0) << 6);
                r.s32(v0, kBallSquaredAhead);
                r.s32(a1, r.u32(v1) + r.u32(a0));
                r.s32(v1, g.read<uint32_t>(r.u32(a1) + kTargetDistance2));
                r.u64(v0, r(v1) < r(v0));
                if (!r(v0)) // too far from the ball (squared distance)
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x95BFCC, 0x95BEE4);
                    return lastResort();
                }
                r.u64(a0, g.read<uint16_t>(r.u32(a1) + kBodyHeading));
                r.u64(a1, g.read<uint16_t>(r.u32(a1) + kTargetBearing));
                PES6_CALL(0x9B3070, 0x95BFD4); // Pes6Heading_Distance(his body, his aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < int64_t(kSector45));
                if (!r(at)) // he does not face where he wants to go
                {
                    PES6_BACK(0x95BFE4, 0x95BFCC);
                    r.u64(v0, 0);
                    PES6_BACK(0x95BFCC, 0x95BEE4);
                    return lastResort();
                }
                r.u64(a0, r(s1));
                r.u64(a1, r(s0));
                r.s32(a2, 1);
                r.u64(a3, 0);
                PES6_CALL(0x961C80, 0x95BFF8); // Pes6Player_SetPendingEvent(p, mate, 1, 0)
                // (the original compares s0 with 255 again here: never true, s0 was checked above)
                r.s32(v0, 23);
                divide(int32_t(r.u32(s0)), 23);
                r.u64(a0, c->hi);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a1, 0);
                r.s32(a0, r.u32(v0) + r.u32(v1));
                PES6_CALL(0xC04E00, 0x95C030); // Pes6Ai_PostAction(mate record, 0)
                r.u64(v0, 1);
                PES6_BACK(0x95C038, 0x95BEE4);
                return lastResort();
            }

            // 0x95BEE4: v0 = 0 means "no pass": the last action (the shot at the keeper), else the pass counts (2).
            Flow lastResort()
            {
                if (r(v0))
                {
                    r.s32(v0, 2);
                    return Flow::Return;
                }
                r.u64(a0, r(s1)); // delay slot of the taken branch
                PES6_CALL(0x9595A0, 0x95C040); // Pes6Ai_CarrierShotAtKeeper
                if (!r(v0))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                r.u64(a0, r(s1));
                r.s32(a1, 1);
                PES6_CALL(0xC04E00, 0x95C058); // Pes6Ai_PostAction(p, 1)
                r.s32(v0, 1);
                return Flow::Return;
            }

            Flow run()
            {
                r.u64(s1, r(a0));
                PES6_CALL(0x967760, 0x95BCE0); // Pes6Ai_BestSectorHeading(p)
                r.u64(v1, byteOf(kPositionClass));
                r.u64(a1, r(v0) & 0xFFFF);
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    Flow f = classHeadingGate();
                    if (f != Flow::Next)
                        return f;
                }
                Flow f = sideFlagsGate();
                if (f != Flow::Next)
                    return f;

                // the predicates, in order: carry the ball, shot lane, attacking action
                r.u64(a0, r(s1));
                PES6_CALL(0x95A660, 0x95BD54); // Pes6Ai_CarrierShouldDribble
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    r.s32(a1, 3);
                    PES6_CALL(0xC04E00, 0x95BEF4); // Pes6Ai_PostAction(p, 3 = carry)
                    r.s32(v0, 1);
                    return Flow::Return;
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x95A220, 0x95BD64); // Pes6Ai_CarrierShotLaneOk
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, 0);
                    PES6_CALL(0xC04E00, 0x95BF04); // Pes6Ai_PostAction(p, 0 = shot)
                    r.s32(v0, 1);
                    return Flow::Return;
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x959C00, 0x95BD74); // Pes6Ai_CarrierAttackingActionGate
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    r.s32(a1, 4);
                    PES6_CALL(0xC04E00, 0x95BF14); // Pes6Ai_PostAction(p, 4 = attacking action)
                    r.s32(v0, 1);
                    return Flow::Return;
                }

                // the dice of the attacking third
                r.u64(a0, r(s1));
                PES6_CALL(0x967760, 0x95BD84); // Pes6Ai_BestSectorHeading(p)
                r.s32(a1, gpWord(kMatchGlobalPtr));
                r.u64(a0, r(v0) & 0xFFFF);
                r.s32(v0, 5);
                r.u64(v1, g.read<uint16_t>(r.u32(a1) + kMatchPhase));
                f = attackingThirdRoll();
                if (f != Flow::Next)
                    return f;
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, 0);
                    PES6_CALL(0xC04E00, 0x95BF24); // Pes6Ai_PostAction(p, 0 = shot)
                    r.s32(v0, 1);
                    return Flow::Return;
                }
                r.u64(a0, r(s1));
                PES6_CALL(0x9598D0, 0x95BEB4); // Pes6Ai_CarrierShotFromCentre
                if (r(v0))
                {
                    r.u64(a0, r(s1));
                    r.u64(a1, 0);
                    PES6_CALL(0xC04E00, 0x95BF34); // Pes6Ai_PostAction(p, 0 = shot)
                    r.s32(v0, 1);
                    return Flow::Return;
                }

                // the pass: only when the side flag allows it
                r.u64(v1, byteOf(kSide));
                r.s32(v0, kSideBlockFlag + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (r(v0))
                    return passToMate();
                r.u64(v0, 0);
                return lastResort();
            }
        };

        // 0x95BCD0
        Result carrierChooseAction(Guest &g)
        {
            Frame frame{g, 48, 32, 2};
            if (!frame.enter()) return Result::Declined;
            ChooseAction step(g);
            if (step.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x95C070);
        }

        // ==============================================================================================================
        // 0x965B10 Pes6Ai_CarrierShotPassCross(p): when the opponents' first man is ahead in time and faces within 90
        // degrees, nothing is done (returns 0). Otherwise he turns his aim toward his body (0x9B32D0), steers, and
        // chooses what to press: a lob / cross (0x2000) when he is in the left-over zone, a pass target (+0x48 = id,
        // +0x4C = 1 for a team-mate) when a candidate qualifies, or the shot (0x8000); at the end the plan is reset to
        // 0 (0x961710) and the side's timer cleared. Returns 1.
        // ==============================================================================================================
        struct ShotPassCross : Core
        {
            ShotPassCross(Guest &guest) : Core(guest, s3) {}

            // 0x965D3C: reset the carrier's plan to 0, clear the side's event timer, return 1.
            Flow resetPlanAndReturn()
            {
                r.u64(a0, r(s3));
                r.u64(a1, 0);
                PES6_CALL(0x961710, 0x965D40); // Pes6Ai_SetCarrierPlan(p, 0)
                r.u64(a0, byteOf(kSide));
                r.s32(v1, kSideTimer);
                r.s32(v0, 1);
                r.s32(a0, r.u32(a0) << 2);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                g.write<uint32_t>(r.u32(v1), 0);
                return Flow::Return;
            }

            // 0x965DB8: no shot wanted by the target: the shot (or a lob / cross) with the roll
            // random(6 - pressure level): zero keeps the target and lobs, else the plain shot.
            Flow buttonByRoll()
            {
                r.s32(v0, 6);
                r.s32(a0, r.u32(v0) - r.u32(v1));
                PES6_CALL(0xBBB8C0, 0x965DB8); // Pes6Random_Below(6 - level)
                if (!r(v0))
                {
                    g.write<uint8_t>(r.u32(s3) + kRecvAimTarget, uint8_t(r(s1)));
                    r.s32(v0, 8192);
                    g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                    if (r(s0))
                    {
                        r.s32(v0, 1);
                        g.write<uint8_t>(r.u32(s3) + kRecvFlag, uint8_t(r(v0)));
                        PES6_BACK(0x965DE4, 0x965D3C);
                    }
                    else
                    {
                        g.write<uint8_t>(r.u32(s3) + kRecvFlag, 0);
                        PES6_BACK(0x965DD8, 0x965D3C);
                    }
                    return resetPlanAndReturn();
                }
                r.s32(v0, 0xCB0000);
                r.s32(v1, 6);
                r.u64(v0, g.read<uint8_t>(kPressureLevel));
                r.s32(a0, r.u32(v1) - r.u32(v0));
                PES6_CALL(0xBBB8C0, 0x965DF8); // Pes6Random_Below(6 - level)
                if (r(v0))
                {
                    r.s32(v0, 0x8000);
                    g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                    PES6_BACK(0x965E1C, 0x965D3C);
                    return resetPlanAndReturn();
                }
                g.write<uint8_t>(r.u32(s3) + kRecvAimTarget, uint8_t(r(s1)));
                r.s32(v0, 8192);
                g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                g.write<uint8_t>(r.u32(s3) + kRecvFlag, 0);
                PES6_BACK(0x965E14, 0x965D3C);
                return resetPlanAndReturn();
            }

            // 0x965D18: s2 says whether the shot is wanted (the lane to the team-mate is blocked or no lane test).
            Flow shotOrLob()
            {
                if (r(s2))
                {
                    r.s32(v0, 0x8000);
                    g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                    PES6_BACK(0x965DB0, 0x965D3C);
                    return resetPlanAndReturn();
                }
                r.s32(v0, 0xCB0000);
                r.u64(v1, g.read<uint8_t>(kPressureLevel));
                r.u64(at, r.s(v1) < 3);
                if (!r(at)) // pressed hard: roll between lob and shot
                    return buttonByRoll();
                r.s32(v0, 0x8000);
                g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                return resetPlanAndReturn();
            }

            // 0x965CDC (a0 = pitch index of the receiver): the heading from the carrier to the receiver decides
            // whether the space test 0x9909D0 and the lane 0x952420 (4096 wide, (6 m)^2 deep) allow the pass.
            Flow receiverLaneTest()
            {
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(a0, r(s3));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0) + kId));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + r.u32(s3));
                r.u64(s4, g.read<uint16_t>(r.u32(v0) + kMateHeading));
                r.s32(a1, 0x90000);
                PES6_CALL(0x9909D0, 0x965D04); // Pes6Ai_MinIndexedWordBelow(p, 0x90000)
                if (!r(v0))
                {
                    r.u64(a1, r(s4));
                    r.u64(a0, r(s3));
                    r.s32(a2, 4096);
                    r.s32(a3, 0x240000);
                    PES6_CALL(0x952420, 0x965D98); // Pes6Ai_IsConeClear(p, heading, 4096, 0x240000)
                    if (r(v0))
                    {
                        PES6_BACK(0x965DA0, 0x965D18);
                        return shotOrLob();
                    }
                    r.u64(s2, 1);
                    PES6_BACK(0x965DA8, 0x965D18);
                    return shotOrLob();
                }
                r.u64(s2, 1);
                return shotOrLob();
            }

            // 0x965C14: the receiver search: the nearest eligible mate (0xBDB3B0) is dropped when his squared target
            // distance exceeds 0x4D2CE837 as a float; then the pass index is derived from him (or from the first
            // man 0xAFBA50) and the lane tests follow.
            Flow receiverSearch()
            {
                r.u64(a0, byteOf(kSide));
                r.u64(s2, 0);
                PES6_CALL(0xBDB3B0, 0x965C18); // Pes6Ai_NearestEligibleMate(side)
                r.u64(s1, r(v0) & 0xFF);
                if (r(s1))
                {
                    r.s32(v0, 255);
                    if (r(s1) == r(v0))
                        r.u64(a0, 1);
                    else
                    {
                        r.s32(v0, 23);
                        divide(int32_t(r.u32(s1)), 23);
                        r.u64(a0, c->hi);
                    }
                    r.s32(v1, r.u32(a0) << 3);
                    r.s32(v0, 0x590000);
                    r.s32(v1, r.u32(v1) + r.u32(a0));
                    r.s32(v0, r.u32(v0) + uint32_t(-6444)); // kPlayerTable + kTargetDistance2
                    r.s32(v1, r.u32(v1) << 6);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    r.s32(v0, g.read<uint32_t>(r.u32(v0)));
                    if (r.s(v0) < 0) // bltzl: the unsigned conversion of a word with bit 31 set
                    {
                        r.s32(v1, r.u32(v0) >> 1);
                        r.u64(v0, r(v0) & 1);
                        r.u64(v1, r(v1) | r(v0));
                        mtc1(0, r.u32(v1));
                        c->f[1] = FPU_CVT_S_W(std::bit_cast<uint32_t>(c->f[0]));
                        c->f[1] = ps2::add(c->f[1], c->f[1]);
                    }
                    else
                    {
                        mtc1(0, r.u32(v0));
                        c->f[1] = FPU_CVT_S_W(std::bit_cast<uint32_t>(c->f[0]));
                    }
                    r.s32(v0, 0x4D2CE837);
                    mtc1(0, r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[0], c->f[1])))
                        r.u64(s1, 0); // too far away: no candidate
                }
                r.u64(s0, r(s1) & 0xFF);
                if (r(s0))
                {
                    r.u64(v0, r(s0) ^ 0xFF);
                    r.u64(v0, uint64_t(0) < r(v0));
                }
                else
                {
                    r.u64(a0, g.read<uint8_t>(r.u32(s3) + kId));
                    PES6_CALL(0xAFBA50, 0x965CB8); // Pes6Lookup_ByteBelow12ToTwelveElseOne(id)
                    r.u64(v0, r(v0) & 0xFF);
                }
                if (r(v0)) // a candidate: index from him (or from the lookup of the carrier's own id)
                {
                    if (r(s0))
                    {
                        r.s32(v0, 23);
                        divide(int32_t(r.u32(s0)), 23);
                        r.u64(a0, c->hi);
                    }
                    else
                    {
                        r.u64(a0, g.read<uint8_t>(r.u32(s3) + kId));
                        PES6_CALL(0xAFBA50, 0x965D70);
                        r.u64(a0, r(v0) & 0xFF);
                    }
                    r.s32(v1, r.u32(a0) << 3);
                    PES6_BACK(0x965D88, 0x965CDC);
                    return receiverLaneTest();
                }
                r.u64(a0, 1);
                r.s32(v1, r.u32(a0) << 3);
                return receiverLaneTest();
            }

            Flow run()
            {
                // the opponents' first man: byte at kOpponentFirstMan + 2 * (side ^ 1); 255 = nobody (record 1)
                r.s32(v1, kOpponentFirstMan);
                r.s32(v0, 255);
                r.u64(s3, r(a0));
                r.u64(a0, g.read<uint8_t>(r.u32(a0) + kSide));
                r.u64(a0, r(a0) ^ 1);
                r.s32(a0, r.u32(a0) << 1);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, g.read<uint8_t>(r.u32(v1)));
                if (r(v1) == r(v0))
                    r.u64(a0, 1);
                else
                {
                    r.s32(v0, 23);
                    divide(int32_t(r.u32(v1)), 23);
                    r.u64(a0, c->hi);
                }
                // his record: if he is ahead in time (smaller +0x110) and faces within 90 degrees of the
                // carrier's heading, the carrier does nothing
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(a0, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(a0, r.u32(a0) << 6);
                r.s32(v1, wordOf(kTimeToBall));
                r.s32(a0, r.u32(v0) + r.u32(a0));
                r.s32(v0, g.read<uint32_t>(r.u32(a0) + kTimeToBall));
                r.u64(at, r(v0) < r(v1));
                if (r(at))
                {
                    r.u64(a1, g.read<uint16_t>(r.u32(a0) + kThreatHeading));
                    r.u64(a0, halfOf(kThreatHeading));
                    PES6_CALL(0x9B3070, 0x965B94); // Pes6Heading_Distance(carrier, opponent)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < int64_t(kWithin90));
                    if (r(at))
                    {
                        r.u64(v0, 0);
                        return Flow::Return;
                    }
                }

                // turn the aim toward the body by at most 90 degrees, steer, and test the zone
                r.u64(a0, halfOf(kAimHeading));
                r.u64(a1, halfOf(kBodyHeading));
                r.s32(a2, kWithin90);
                PES6_CALL(0x9B32D0, 0x965BBC); // Pes6Heading_TurnToward(aim, body, 90 deg)
                r.u64(a1, r(v0));
                r.u64(a0, r(s3));
                r.u64(a2, 0);
                PES6_CALL(0x96D0A0, 0x965BCC); // Pes6Player_WriteCodeEntry(p, heading, 0)
                r.u64(a0, r(s3));
                PES6_CALL(0x98F750, 0x965BD4); // pitch zone test
                if (!r(v0))
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, halfOf(kBodyHeading));
                    PES6_CALL(0x9B3070, 0x965BE8); // Pes6Heading_Distance(body, aim)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < 10241);
                    if (r(at)) // not in the zone and aim near the body: a lob / cross without a target
                    {
                        g.write<uint8_t>(r.u32(s3) + kRecvAimTarget, 0);
                        r.s32(v0, 8192);
                        g.write<uint32_t>(r.u32(s3) + kButtonMask, r.u32(v0));
                        g.write<uint8_t>(r.u32(s3) + kRecvFlag, 0);
                        return resetPlanAndReturn();
                    }
                }
                return receiverSearch();
            }
        };

        // 0x965B10
        Result carrierShotPassCross(Guest &g)
        {
            Frame frame{g, 96, 80, 5};
            if (!frame.enter()) return Result::Declined;
            ShotPassCross step(g);
            if (step.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x965E3C);
        }

        // ==============================================================================================================
        // 0x941FE0 Pes6Ai_CarrierShootDecision(p): returns 1 when he should shoot now. Gates: the octant byte of the
        // across heading must be under 80; he must stand in the shooting zone (more than 20.1 m off the centre line
        // across, 36.1 m to 48.6 m up the pitch); a kind from 0x906200 and a skill roll (a percentage built from the
        // squad attributes +0x81 and +0x72 halved plus 30 when attribute +0x78 has bit 7) decide the rest.
        // ==============================================================================================================
        struct ShootDecision : Core
        {
            ShootDecision(Guest &guest) : Core(guest, s1) {}

            // s0 = the skill percentage; the roll as 0xBBB780(int16 s0)
            // 0x942204: the cone along the bearing (8192, 0x240000) must be clear; then a roll on half the skill.
            Flow coneThenHalfSkill()
            {
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s1));
                r.s32(a2, 8192);
                r.s32(a3, 0x240000);
                PES6_CALL(0x952420, 0x942210); // Pes6Ai_IsConeClear(p, bearing, 45 deg, 0x240000)
                if (!r(v0))
                    return bandAndRolls();
                r.s32(v0, uint32_t(int32_t(r.u32(s0)) >> 1));
                if (r.s(s0) < 0)
                {
                    r.s32(v0, r.u32(s0) + 1);
                    r.s32(v0, uint32_t(int32_t(r.u32(v0)) >> 1));
                }
                percentArgument(r(v0));
                PES6_CALL(0xBBB780, 0x942234); // Pes6Random_RollPercentBelow(skill / 2)
                if (!r(v0))
                    return bandAndRolls();
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x94224C: the final band test and rolls.
            Flow bandAndRolls()
            {
                r.u64(a0, r(s1));
                PES6_CALL(0x98F290, 0x942250); // Pes6Player_IsInFoulDistanceBand: the attacking band
                if (!r(v0))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                percentArgument(r(s0));
                PES6_CALL(0xBBB780, 0x94226C); // Pes6Random_RollPercentBelow(skill)
                if (r(v0))
                {
                    // a second skill: squad attribute +0x72 plus 30 when bit 7 of +0x78
                    loadSquadAttribute(kAttrShooting, 40, s0);
                    PES6_CALL(0x288670, 0x9422C4);
                    r.u64(v1, g.read<uint8_t>(r.u32(s0) + kAttrFlags));
                    r.u64(v1, r(v1) << 56);
                    r.u64(a0, r(v1) >> 63);
                    r.s32(v1, r.u32(a0) << 4);
                    r.s32(v1, r.u32(v1) - r.u32(a0));
                    r.s32(v1, r.u32(v1) << 1);
                    r.s32(v0, r.u32(v0) + r.u32(v1));
                    percentArgument(r(v0));
                    PES6_CALL(0xBBB780, 0x9422EC); // Pes6Random_RollPercentBelow(second skill)
                    if (r(v0))
                    {
                        r.s32(v0, 1);
                        return Flow::Return;
                    }
                }
                // the last chance: random(100) under the role value 0x962900(p, 18)
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x9422FC); // Pes6Random_Below(100)
                r.u64(a0, r(s1));
                r.u64(s0, r(v0));
                r.s32(a1, 18);
                PES6_CALL(0x962900, 0x94230C); // Pes6Tactic_RowSlotLookup(p, 18)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(s0) < r.s(v0));
                if (!r(at))
                {
                    PES6_BACK(0x94231C, 0x942260);
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                r.s32(v0, 1);
                return Flow::Return;
            }

            Flow run()
            {
                c->f[13] = std::bit_cast<float>(uint32_t(0));
                c->f[12] = g.read<float>(r.u32(a0) + kPosX); // lwc1 through a0 = p, before s1 = a0
                r.u64(s1, r(a0));
                PES6_CALL(0x9B3480, 0x941FFC); // Pes6Player_AngleTo(p, posX, 0): the heading across the pitch
                r.u64(a0, r(v0) & 0xFFFF);
                PES6_CALL(0x952A50, 0x942004); // Pes6Math_OctantByteFromBearing(across heading)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(v0, r.s(v0) < 80);
                if (!r(v0)) // the octant byte of the across heading is 80 or more
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }

                // the skill: half the rescaled attribute +0x81 plus half the rescaled +0x72 plus 30 for flag bit +0x78
                loadSquadAttribute(kAttrDribbling, 40);
                PES6_CALL(0x288670, 0x94206C);
                divideByPowerOfTwo(s0, 1);
                loadSquadAttribute(kAttrShooting, 40, s2);
                PES6_CALL(0x288670, 0x9420CC);
                divideByPowerOfTwo(a0, 1);
                r.u64(v0, g.read<uint8_t>(r.u32(s2) + kAttrFlags));
                c->f[0] = floatOf(kPosZ);
                r.u64(v0, r(v0) << 56);
                r.u64(v1, r(v0) >> 63);
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(a0) + r.u32(v0));
                r.s32(s0, r.u32(s0) + r.u32(v0));

                // the shooting zone: more than 20.1 m off the centre line across, 36.1 m to 48.6 m up the pitch
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kShootZoneAcross20mBits);
                mtc1(0, r.u32(v0));
                bool inZone = false;
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    c->f[1] = floatOf(kPosX);
                    c->f[2] = FPU_ABS_S(c->f[1]);
                    r.s32(v0, kShootZoneFar48mBits);
                    mtc1(0, r.u32(v0));
                    if (r.compare(FPU_C_OLT_S(c->f[2], c->f[0])))
                    {
                        c->f[1] = FPU_ABS_S(c->f[1]);
                        r.s32(v0, kAttackLine36mBits);
                        mtc1(0, r.u32(v0));
                        if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                            inZone = true;
                    }
                }
                if (!inZone)
                    return bandAndRolls();

                r.u64(a0, r(s1));
                r.u64(a1, 0);
                PES6_CALL(0x906200, 0x942170); // Pes6Ai_ShotKind(p, 0)
                percentArgument(r(s0));
                r.u64(s2, r(v0) & 0xFF);
                PES6_CALL(0xBBB780, 0x942180); // Pes6Random_RollPercentBelow(skill)
                if (!r(v0))
                    return bandAndRolls();
                r.u64(v1, r(s2) & 0xFF);
                r.s32(v0, 3);
                if (r(v1) == r(v0))
                    return coneThenHalfSkill();
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                    return coneThenHalfSkill();
                r.s32(v0, 1);
                if (r(v1) == r(v0))
                {
                    // kind 1: shoots at once when the space test fails and the 8192 / 0x240000 cone is clear
                    r.u64(a0, r(s1));
                    r.s32(a1, 0x90000);
                    PES6_CALL(0x9909D0, 0x9421CC); // Pes6Ai_MinIndexedWordBelow(p, 0x90000)
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0))
                        return coneThenHalfSkill();
                    r.u64(a1, halfOf(kTargetBearing));
                    r.u64(a0, r(s1));
                    r.s32(a2, 8192);
                    r.s32(a3, 0x240000);
                    PES6_CALL(0x952420, 0x9421EC); // Pes6Ai_IsConeClear(p, bearing, 45 deg, 0x240000)
                    if (!r(v0))
                        return coneThenHalfSkill();
                    r.s32(v0, 1);
                    return Flow::Return;
                }
                if (!r(v1)) // kind 0: shoot (v0 is 1 here)
                    return Flow::Return;
                return bandAndRolls(); // any other kind
            }
        };

        // 0x941FE0
        Result carrierShootDecision(Guest &g)
        {
            Frame frame{g, 64, 48, 3};
            if (!frame.enter()) return Result::Declined;
            ShootDecision step(g);
            if (step.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x942338);
        }

        // ==============================================================================================================
        // 0x96A850 Pes6Ai_CarrierShotOrKickDecision(p): the carrier's shoot-or-send-it decision. Returns 1 after
        // posting a request (a shot 0xC04E00 kind 0, or a kick toward a heading 0xC04F80), 0 when he does nothing.
        //   - pressure level under 2: he kicks straight ahead (kind 1 toward 0x952840) and, when he is not the cursor
        //     player, queues the "get rid of it" event, returns 1;
        //   - otherwise random(100) must not beat the rescaled attribute +0x72, else 0;
        //   - more than 33 m from the centre line across: kick toward the centre line (kind 1), returns 1;
        //   - two flags (s1 "trailing, class 14", s0 "wants the dice-assisted forward run") come from the ball owner
        //     (class-14 test against the match score) or, with nobody on the ball, from dice on attributes +0x79,
        //     +0x7A and the role row 14;
        //   - with s1: the shot when the cones along +0x120 are clear; s0: the shot of the forward run; else the
        //     request queue test 0xC050E0, the pass-to-mate action 0x95C5E0, and the kick to the aim or the
        //     cheapest neighbouring column.
        // ==============================================================================================================
        struct ShotOrKick : Core
        {
            ShotOrKick(Guest &guest) : Core(guest, s2) {}

            // 0x96AF64: s0 says whether a kick is wanted: toward the target bearing when the side flag is set, else
            // toward the aim; when the octant byte of that heading is 51 or more, toward the cheapest neighbour column.
            Flow kickOrNothing()
            {
                if (!r(s0))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                r.u64(v1, byteOf(kSide));
                r.s32(v0, gpWord(kSideFlagTablePtr));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, g.read<uint8_t>(r.u32(v0)));
                if (!r(v0))
                    r.u64(v0, halfOf(kAimHeading));
                else
                    r.u64(v0, halfOf(kTargetBearing));
                r.u64(s0, r(v0) & 0xFFFF);
                r.u64(a0, r(s0));
                PES6_CALL(0x952A50, 0x96AF8C); // Pes6Math_OctantByteFromBearing(heading)
                r.u64(v0, r(v0) & 0xFF);
                r.u64(at, r.s(v0) < 51);
                if (!r(at))
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, r(s2));
                    PES6_CALL(0x952910, 0x96AFA8); // Pes6Field_CheapestNeighbourColumn(p, aim)
                    r.u64(s0, r(v0) & 0xFFFF);
                }
                r.u64(a0, r(s2));
                r.u64(a2, r(s0));
                r.u64(a1, 0);
                PES6_CALL(0xC04F80, 0x96AFBC); // Pes6Ai_PostKickRequest(p, 0 = kick, heading)
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x96AF40: the pass-to-mate action with s0 as its flag; when it does nothing, the last dice that
            // decide whether he kicks (s0): with nobody on the ball the pitch-zone test 0x98F4A0, the lane sums
            // 0x990A30 and random(100) under the kick-ahead percentage 0x9694E0(p, 0).
            Flow passOrKickDice()
            {
                r.u64(a1, r(s0));
                r.u64(a0, r(s2));
                PES6_CALL(0x95C5E0, 0x96AF44); // Pes6Ai_CarrierTryPassToMate(p, flag)
                if (r(v0))
                {
                    r.s32(v0, 1);
                    return Flow::Return;
                }
                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                r.u64(s0, 0);
                if (!r(v0)) // nobody on the ball
                {
                    r.u64(a0, r(s2));
                    PES6_CALL(0x98F4A0, 0x96AFFC); // Pes6Player_TestPitchZoneA(p)
                    if (!r(v0))
                    {
                        PES6_BACK(0x96B004, 0x96AF64);
                        return kickOrNothing();
                    }
                    r.u64(a0, byteOf(kTeam));
                    PES6_CALL(0x990A30, 0x96B00C); // Pes6Ai_CompareLaneSums(team)
                    if (!r(v0))
                        r.u64(s0, 1);
                    r.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0x96B020); // Pes6Random_Below(100)
                    r.u64(s1, r(v0));
                    r.u64(a0, r(s2));
                    r.u64(a1, 0);
                    PES6_CALL(0x9694E0, 0x96B030); // Pes6Ai_CarrierKickAheadPercent(p, 0)
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(s1) < r.s(v0));
                    if (!r(at))
                    {
                        PES6_BACK(0x96B040, 0x96AF64);
                        return kickOrNothing();
                    }
                    r.s32(s0, 1);
                    PES6_BACK(0x96B048, 0x96AF64);
                }
                return kickOrNothing();
            }

            // 0x96AE5C: nothing shot: a pending request (0xC050E0(p, 3)) ends it; else, with nobody on the ball and
            // the clock past the stage timer, random(100) under the rescaled attribute +0x74 / 2 (+ 30 when the
            // pressure level is 3 or more, + 30 for bit 0 of +0x86) or random under role row 14 sets s0.
            Flow requestQueueAndDice()
            {
                r.u64(a0, r(s2));
                r.s32(a1, 3);
                PES6_CALL(0xC050E0, 0x96AE60); // Pes6Table_HasKeyAndWord(p, 3): a request is already queued
                if (r(v0))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }
                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                r.u64(s0, 0);
                if (r(v0))
                    return passOrKickDice();
                r.s32(v1, gpWord(kMatchGlobalPtr));
                r.s32(v0, 0x590000);
                r.u64(v0, g.read<uint8_t>(kStageTimerReload));
                r.u64(v1, g.read<uint16_t>(r.u32(v1) + kMatchClock));
                r.u64(v0, r.s(v1) < r.s(v0));
                if (r(v0))
                    return passOrKickDice();

                loadSquadAttribute(kAttrFinishing, 30, s1);
                PES6_CALL(0x288670, 0x96AEE4); // Pes6Attribute_Rescale
                divideByPowerOfTwo(a1, 1);
                r.u64(v1, g.read<uint8_t>(r.u32(s1) + kAttrRoleBits));
                r.s32(v0, 0xCB0000);
                r.u64(v0, g.read<uint8_t>(kPressureLevel));
                r.u64(a0, r(v1) & 1);
                r.s32(v1, r.u32(a0) << 4);
                r.u64(v0, r.s(v0) < 3);
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.s32(v1, r.u32(v1) << 1);
                r.s32(s1, r.u32(a1) + r.u32(v1));
                if (!r(v0))
                    r.s32(s1, r.u32(s1) + 30);
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x96AF28); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s1));
                if (!r(at))
                {
                    r.s32(a0, 100);
                    PES6_CALL(0xBBB8C0, 0x96AFCC); // Pes6Random_Below(100)
                    r.u64(s1, r(v0));
                    r.u64(a0, r(s2));
                    r.s32(a1, 14);
                    PES6_CALL(0x962900, 0x96AFDC); // Pes6Tactic_RowSlotLookup(p, 14)
                    r.u64(v0, r(v0) & 0xFF);
                    r.u64(at, r.s(s1) < r.s(v0));
                    if (!r(at))
                    {
                        PES6_BACK(0x96AFEC, 0x96AF40);
                        return passOrKickDice();
                    }
                    r.u64(s0, 1);
                    PES6_BACK(0x96AFF4, 0x96AF40);
                    return passOrKickDice();
                }
                r.u64(s0, 1);
                return passOrKickDice();
            }

            // 0x96AB6C: the forward run (s0 set): the target 4 m to 16 m away (squared 0x1000001..0x3FFFFFF), within
            // 5888 of the aim, the 4096 / 0x900000 and 12288 / 0x400000 cones clear, the space test 0x9909D0 failing,
            // the body within 4096 of the threat heading and the speed window 0x9634B0: then the shot.
            Flow forwardRunShot()
            {
                if (!r(s0))
                    return requestQueueAndDice();
                r.s32(v0, wordOf(kTargetDistance2));
                r.s32(at, 0x1000001);
                r.u64(at, r(v0) < r(at));
                if (r(at))
                    return requestQueueAndDice();
                r.s32(at, 0x4000000);
                r.u64(at, r(v0) < r(at));
                if (!r(at))
                    return requestQueueAndDice();
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x9B3070, 0x96ABA0); // Pes6Heading_Distance(bearing, aim)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 5888);
                if (!r(at))
                    return requestQueueAndDice();
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a2, 4096);
                r.s32(a3, 0x900000);
                PES6_CALL(0x952420, 0x96ABC4); // Pes6Ai_IsConeClear(p, bearing, 4096, 0x900000)
                if (!r(v0))
                    return requestQueueAndDice();
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a2, 12288);
                r.s32(a3, 0x400000);
                PES6_CALL(0x952420, 0x96ABE0); // Pes6Ai_IsConeClear(p, bearing, 12288, 0x400000)
                if (!r(v0))
                    return requestQueueAndDice();
                r.u64(a0, r(s2));
                r.s32(a1, 0x100000);
                PES6_CALL(0x9909D0, 0x96ABF4); // Pes6Ai_MinIndexedWordBelow(p, 0x100000)
                if (r(v0))
                    return requestQueueAndDice();
                r.u64(a1, halfOf(kThreatHeading));
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x9B3070, 0x96AC08); // Pes6Heading_Distance(bearing, threat heading)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < 4096);
                if (!r(at))
                    return requestQueueAndDice();
                PES6_CALL(0x9634B0, 0x96AC20); // Pes6Match_TestSpeedWindowB
                if (!r(v0))
                    return requestQueueAndDice();
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0xC04E00, 0x96AC34); // Pes6Ai_PostAction(p, 0 = shot)
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x96AB3C: the lane is blocked: when his team trails (match score under -256) he shoots anyway,
            // else the forward-run test.
            Flow shootWhenTrailing()
            {
                r.s32(v1, gpWord(kMatchGlobalPtr));
                r.s32(v0, kTrailingBits);
                mtc1(0, r.u32(v0));
                c->f[1] = g.read<float>(r.u32(v1) + kMatchScore);
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return forwardRunShot();
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0xC04E00, 0x96AB5C); // Pes6Ai_PostAction(p, 0 = shot)
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x96AE14: the 2048 cone was clear; the wider cones (8192 / 0x190000, 16384 / 0x100000) must be clear
            // too for the shot.
            Flow shotWhenLaneClear()
            {
                r.u64(a0, r(s2));
                r.s32(a2, 8192);
                r.s32(a3, 0x190000);
                PES6_CALL(0x952420, 0x96AE1C); // Pes6Ai_IsConeClear(p, bearing, 8192, 0x190000)
                if (!r(v0))
                {
                    PES6_BACK(0x96AE24, 0x96AB3C);
                    return shootWhenTrailing();
                }
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a2, 16384);
                r.s32(a3, 0x100000);
                PES6_CALL(0x952420, 0x96AE38); // Pes6Ai_IsConeClear(p, bearing, 16384, 0x100000)
                if (!r(v0))
                {
                    PES6_BACK(0x96AE40, 0x96AB3C);
                    return shootWhenTrailing();
                }
                r.u64(a0, r(s2));
                r.u64(a1, 0);
                PES6_CALL(0xC04E00, 0x96AE4C); // Pes6Ai_PostAction(p, 0 = shot)
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x96AB20: the shot lane: the narrow cone (2048, 0x240000) along the target bearing.
            Flow shotLane()
            {
                r.u64(a1, halfOf(kTargetBearing));
                r.u64(a0, r(s2));
                r.s32(a2, 2048);
                r.s32(a3, 0x240000);
                PES6_CALL(0x952420, 0x96AB2C); // Pes6Ai_IsConeClear(p, bearing, 2048, 0x240000)
                if (r(v0))
                {
                    r.u64(a1, halfOf(kTargetBearing));
                    return shotWhenLaneClear();
                }
                return shootWhenTrailing();
            }

            // 0x96A9A0: with s1 (trailing class-14 player, or the dice said so): the target must be near (squared
            // distance under 0x2400000) with the aim within 33.75 degrees (6144), or his squad attributes allow a
            // longer shot: target distance below (0x1000 + 10 * rescaled +0x79)^2 / 2^... as the original's product, and
            // the aim within 16 * rescaled(+0x81) + 6144 of the bearing; then the shot lane. Without s1: the forward run.
            Flow afterFlags()
            {
                if (!r(s1))
                    return forwardRunShot();
                r.s32(v0, wordOf(kTargetDistance2));
                r.s32(at, 0x2400000);
                r.u64(at, r(v0) < r(at));
                if (r(at))
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, halfOf(kTargetBearing));
                    PES6_CALL(0x9B3070, 0x96A9C0); // Pes6Heading_Distance(bearing, aim)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(v0, r.s(v0) < 6144);
                    if (r(v0))
                        return shotLane();
                }
                r.s32(s3, wordOf(kTargetDistance2));
                loadSquadAttribute(kAttrPassing, 30);
                PES6_CALL(0x288670, 0x96AA24); // Pes6Attribute_Rescale(+0x79, 30)
                r.s32(v1, r.u32(v0) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(s1, r.u32(v0) + 4096);
                loadSquadAttributeAlt(kAttrPassing, 30);
                PES6_CALL(0x288670, 0x96AA84); // Pes6Attribute_Rescale(+0x79, 30)
                r.s32(v1, r.u32(v0) << 2);
                r.s32(v0, r.u32(v1) + r.u32(v0));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(v0, r.u32(v0) + 4096);
                {
                    const int64_t product = int64_t(int32_t(r.u32(s1))) * int64_t(int32_t(r.u32(v0)));
                    c->lo = uint64_t(int64_t(int32_t(product)));
                    c->hi = uint64_t(int64_t(int32_t(product >> 32)));
                    r.s32(v0, uint32_t(int32_t(product)));
                }
                r.u64(at, r(s3) < r(v0));
                if (!r(at))
                    return forwardRunShot();
                r.u64(a1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kTargetBearing));
                PES6_CALL(0x9B3070, 0x96AAB0); // Pes6Heading_Distance(bearing, aim)
                r.u64(s1, r(v0) & 0xFFFF);
                loadSquadAttribute(kAttrDribbling, 40);
                PES6_CALL(0x288670, 0x96AB04); // Pes6Attribute_Rescale(+0x81, 40)
                r.s32(v0, r.u32(v0) << 4);
                r.s32(v0, r.u32(v0) + 6144);
                r.u64(at, r.s(s1) < r.s(v0));
                if (!r(at))
                    return forwardRunShot();
                return shotLane();
            }

            // 0x96AC68: nobody is on the ball: s1 and s0 come from dice. s1 when random(100) is under
            // (rescaled +0x7A / 2 + 30 * bit0 of +0x86 + role row 14); s0 when random(100) is under
            // (rescaled +0x79 / 2 + 30 * bit0 of +0x86 + role row 14 + 10 when the +0x79 rescale is 90 or more).
            Flow dicesWithNobodyOnTheBall()
            {
                loadSquadAttribute(kAttrVision, 30, s3);
                PES6_CALL(0x288670, 0x96ACB0); // Pes6Attribute_Rescale(+0x7A, 30)
                divideByPowerOfTwo(a2, 1);
                r.u64(v0, g.read<uint8_t>(r.u32(s3) + kAttrRoleBits));
                r.u64(a0, r(s2));
                r.s32(a1, 14);
                r.u64(v1, r(v0) & 1);
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(s3, r.u32(a2) + r.u32(v0));
                PES6_CALL(0x962900, 0x96ACE4); // Pes6Tactic_RowSlotLookup(p, 14)
                r.u64(v0, r(v0) & 0xFF);
                r.s32(a0, 100);
                r.s32(s3, r.u32(v0) + r.u32(s3));
                PES6_CALL(0xBBB8C0, 0x96ACF4); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s3));
                if (r(at))
                    r.s32(s1, 1);

                loadSquadAttribute(kAttrPassing, 30, s3);
                PES6_CALL(0x288670, 0x96AD54); // Pes6Attribute_Rescale(+0x79, 30)
                divideByPowerOfTwo(a2, 1);
                r.u64(v0, g.read<uint8_t>(r.u32(s3) + kAttrRoleBits));
                r.u64(a0, r(s2));
                r.s32(a1, 14);
                r.u64(v1, r(v0) & 1);
                r.s32(v0, r.u32(v1) << 4);
                r.s32(v0, r.u32(v0) - r.u32(v1));
                r.s32(v0, r.u32(v0) << 1);
                r.s32(s3, r.u32(a2) + r.u32(v0));
                PES6_CALL(0x962900, 0x96AD88); // Pes6Tactic_RowSlotLookup(p, 14)
                r.u64(a2, byteOf(kTeam));
                r.u64(v0, r(v0) & 0xFF);
                r.s32(s3, r.u32(v0) + r.u32(s3));
                loadSquadAttributeAlt(kAttrPassing, 30);
                PES6_CALL(0x288670, 0x96ADE0); // Pes6Attribute_Rescale(+0x79, 30)
                r.u64(v0, r.s(v0) < 90);
                if (!r(v0))
                    r.s32(s3, r.u32(s3) + 10); // a good passer
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x96ADF8); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s3));
                if (!r(at))
                {
                    PES6_BACK(0x96AE04, 0x96A9A0);
                    return afterFlags();
                }
                r.s32(s0, 1);
                PES6_BACK(0x96AE0C, 0x96A9A0);
                return afterFlags();
            }

            // 0x96AC44: more than 33 m across: kick toward the centre line (the heading from 0x9B3480).
            Flow kickTowardCentreLine()
            {
                c->f[13] = std::bit_cast<float>(uint32_t(0));
                r.u64(a0, r(s2));
                PES6_CALL(0x9B3480, 0x96AC48); // Pes6Player_AngleTo(p, posX, 0)
                r.u64(a0, r(s2));
                r.u64(a2, r(v0));
                r.s32(a1, 1);
                PES6_CALL(0xC04F80, 0x96AC58); // Pes6Ai_PostKickRequest(p, 1, heading)
                r.s32(v0, 1);
                return Flow::Return;
            }

            // 0x96A890: pressure level under 2: kick straight ahead along the sector toward the body heading, and
            // queue "get rid of it" unless he is the cursor-free player; returns 1.
            Flow kickAhead()
            {
                r.u64(a1, halfOf(kBodyHeading));
                PES6_CALL(0x952840, 0x96A890); // Pes6Ai_SectorHeading(p, body heading)
                r.u64(a2, r(v0) & 0xFFFF);
                r.u64(a0, r(s2));
                r.s32(a1, 1);
                PES6_CALL(0xC04F80, 0x96A8A0); // Pes6Ai_PostKickRequest(p, 1, heading)
                r.u64(v0, byteOf(kRole));
                if (!r(v0))
                {
                    r.u64(a0, r(s2));
                    r.s32(a1, 6);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x96A8C0); // Pes6Match_FindOrAddEventRecord(p, 6, 255)
                    PES6_BACK(0x96A8C8, 0x96A8B4);
                }
                r.s32(v0, 1);
                return Flow::Return;
            }

            Flow run()
            {
                r.s32(v0, 0xCB0000);
                r.u64(v0, g.read<uint8_t>(kPressureLevel));
                r.u64(at, r.s(v0) < 2);
                r.u64(s2, r(a0));
                if (r(at))
                    return kickAhead();
                r.u64(at, r.s(v0) < 2); // never taken: the same comparison again
                r.s32(a0, 100);

                // the shooting attribute +0x72 must not be beaten by a random(100) roll
                PES6_CALL(0xBBB8C0, 0x96A8D0); // Pes6Random_Below(100)
                r.u64(s0, r(v0));
                loadSquadAttribute(kAttrShooting, 40);
                PES6_CALL(0x288670, 0x96A924); // Pes6Attribute_Rescale(+0x72, 40)
                r.u64(at, r.s(v0) < r.s(s0));
                if (r(at))
                {
                    r.u64(v0, 0);
                    return Flow::Return;
                }

                // farther than 33 m across: kick toward the centre line
                c->f[0] = floatOf(kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, kFarAcross33mBits);
                mtc1(0, r.u32(v0));
                if (!r.compare(FPU_C_OLE_S(c->f[1], c->f[0])))
                {
                    c->f[12] = floatOf(kPosX);
                    return kickTowardCentreLine();
                }

                r.s32(v0, 0x590000);
                r.u64(s1, 0);
                r.u64(v0, g.read<uint8_t>(kBallOwner));
                r.u64(s0, 0);
                if (!r(v0))
                    return dicesWithNobodyOnTheBall();

                // somebody has the ball: s1 = a class-14 player while the team trails by more than 256
                r.u64(v1, byteOf(kPositionClass));
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    r.s32(v1, gpWord(kMatchGlobalPtr));
                    r.s32(v0, kTrailingBits);
                    mtc1(0, r.u32(v0));
                    c->f[1] = g.read<float>(r.u32(v1) + kMatchScore);
                    if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                        r.s32(s1, 1);
                }
                return afterFlags();
            }
        };

        // 0x96A850
        Result carrierShotOrKickDecision(Guest &g)
        {
            Frame frame{g, 80, 64, 4};
            if (!frame.enter()) return Result::Declined;
            ShotOrKick step(g);
            if (step.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x96B068);
        }
    }

    void addAtoms1Rewrites()
    {
        auto atoms = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{.name = name, .group = "at1x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = 1u << v0, .writes = {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        };
        atoms("Pes6Ai_CarrierChooseAction", 0x95BCD0, carrierChooseAction);
        // excluded: never called in the two reference matches, so not verified (15/12)
        // atoms("Pes6Ai_CarrierShotPassCross", 0x965B10, carrierShotPassCross);
        atoms("Pes6Ai_CarrierShootDecision", 0x941FE0, carrierShootDecision);
        atoms("Pes6Ai_CarrierShotOrKickDecision", 0x96A850, carrierShotOrKickDecision);
    }
}
