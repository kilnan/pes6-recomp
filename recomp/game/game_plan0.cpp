// The ball carrier's plan 0 tick ("keep the ball"), 0x9699C0 (game.ovl).
//
// Plan 0 is the carrier's default plan (+0x1E0 = 0): the tick 0x957640 runs it when no special order is active
// (docs/GAME_AI.md section 16). It is a transitional plan: each tick it clears the side's per-tick flags, measures how
// much pressure the nearest opponent puts on him (squared distance to where that opponent will be in 3 ticks: under
// 3 m, under 9 m, or free), and then walks a ladder. The ladder can end the tick early (he is already running along
// the ball's path, a safe pass was posted, the plan became 14), post requests into the carrier queue (kinds 7 and 12,
// event kinds 6, 8 and 5, a shot at a loose ball), and finally rolls the dice for the next plan (2 = cautious
// build-up, 1 = normal), loads one of the flank carry tables (0x953060) and hands over to the shoot-or-kick decision
// 0x96A850.
//
// Conventions: headings are u16 with 0x10000 = a full turn (value * 360 / 65536 degrees), distances are in 1/256 of a
// metre (value / 256 m; squared distances in the same unit squared, so 0x90000 is (3 m)^2), hex offsets. The function
// is resumable: every call goes through the table with its own original call site (PES6_CALL) and every backward
// branch of the original, taken, is a PES6_BACK (32 cycles and a possible stop) with the original resume label. The
// original is full of jumps back to earlier labels; here each one is the step the structured code continues with,
// preceded by its PES6_BACK. All registers (including the 128-bit halves, kept by the 64-bit setters), HI/LO and the
// FPU registers are left as the original leaves them, because the callees read the arguments and the game's later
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
            // the 32-bit signed view the original's bgez / bgtz / blez use
            int32_t i32(int r) const { return GPR_S32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            // c.lt.s and friends: the FPU condition bit of FCR31
            bool compare(bool condition)
            {
                c->fcr31 = condition ? c->fcr31 | 0x800000u : c->fcr31 & ~0x800000u;
                return condition;
            }
        };

        // The 112-byte frame: ra at +0x50, s4..s0 below it (128 bit each), no float saves.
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
            Leave,   // the tick is over (an action was posted, a plan changed, or nothing more to try)
            Stopped, // the scheduler stopped us at a call or a backward branch: the original resumes from there
        };

        // The caller has already executed the delay slot.
#define PES6_CALL(target, site) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (!g.call(target, site)) return Flow::Stopped; } while (0)
#define PES6_BACK(site, head) do { c->branch_pc = (site); c->in_delay_slot = false; \
    if (g.backEdge(head)) return Flow::Stopped; } while (0)

        // ---- the carrier's player record (MatchPlayer, docs/GAME_PLAYERS.md) -------------------------------------
        constexpr uint32_t kId = 0x00;            // u8 id of the player (0..22)
        constexpr uint32_t kSlot = 0x11;          // u8 squad slot
        constexpr uint32_t kTeam = 0x12;          // u8 0 home / 1 away: row of the squad table
        constexpr uint32_t kSide = 0x13;          // u8 side index of the per-side tables
        constexpr uint32_t kGoalDirection = 0x14; // s16 +1 / -1, the way he attacks along x
        constexpr uint32_t kActionClass = 0x16;   // u8 action class (14 = running with the ball under the plan)
        constexpr uint32_t kActionCode = 0x18;    // u16 sub-code of the class
        constexpr uint32_t kSpeed = 0x1C;         // s32 his speed (0 = standing)
        constexpr uint32_t kBodyHeading = 0x26;   // u16 where the body faces
        constexpr uint32_t kMoveHeading = 0x28;   // u16 direction of travel
        constexpr uint32_t kAimHeading = 0x2A;    // u16 the aim of the ball (the pad's direction)
        constexpr uint32_t kPosX = 0xE0;          // float, along the pitch
        constexpr uint32_t kPosZ = 0xE8;          // float, across the pitch
        constexpr uint32_t kVelX = 0xF0;          // float, velocity along the pitch (of any player record)
        constexpr uint32_t kVelZ = 0xF8;          // float, velocity across the pitch
        constexpr uint32_t kRunHeading = 0x10C;   // u16 the heading of his run
        constexpr uint32_t kBallTime = 0x114;     // u32 a time / distance to the ball (GAME_AI.md: "+0x114")
        constexpr uint32_t kPlanState = 0x1F0;    // u32 plan state, cleared at the start of the tick

        // ---- the squad record (0x592980 + 26880 * team + 840 * slot) ------------------------------------------------
        constexpr uint32_t kSquadTable = 0x592980;
        constexpr uint32_t kSquadRoleBitA = 0x78;   // bit 7: a role flag (carries on, no pressure shortcut)
        constexpr uint32_t kSquadRoleBitB = 0x79;   // bit 7: role flag that raises the carry chance by 20
        constexpr uint32_t kSquadRoleBitC = 0x7C;   // bit 7: role flag
        constexpr uint32_t kSquadRoleBitD = 0x7D;   // bit 7: role flag
        constexpr uint32_t kSquadAttackAttr = 0x72; // attribute rescaled to 0..40 for the carry chance
        constexpr uint32_t kSquadSkillAttr = 0x80;  // attribute rescaled to 0..40 for the run-on roll
        constexpr uint32_t kSquadCoolAttr = 0x84;   // low 3 bits: narrow the shielding cone by 3.9 degrees per point

        // ---- globals -----------------------------------------------------------------------------------------------
        constexpr uint32_t kMatchPlayers = 0x58E5B0;    // 23 records of 576 bytes (index = id), x at +0xE0
        constexpr uint32_t kMatchPlayerStride = 576;
        constexpr uint32_t kTacticRows = 0x5A2020;      // 360 bytes per team: tactic percentages
        constexpr uint32_t kTacticRowStride = 360;
        constexpr uint32_t kTacticLongShare = 8552;     // 0x5A2168 + 360 * team: byte +0x148 of the row
        constexpr uint32_t kTacticMainShare = 8553;     // 0x5A2169 + 360 * team: byte +0x149 of the row
        constexpr uint32_t kPlayClockHalf = 0x591DCD;   // u8 a play-clock byte (0 = not running)
        constexpr uint32_t kSideTimer = 0xCB5360;       // u32[side]: the side's time-since-event counter
        constexpr uint32_t kSideTurnedAway = 0xCB5372;  // u8[side]: the carrier faces away from his aim
        constexpr uint32_t kSidePlanCode = 0xCB537E;    // u8[side]: the team plan code (1..15)
        constexpr uint32_t kSideClearFlag = 0xCB538A;   // u8[side]: cleared every plan 0 tick
        constexpr uint32_t kSideCarrierFlag = 0xCB539C; // u8[side]: set every plan 0 tick
        constexpr uint32_t kLaneFlag = 0xCB5396;        // u8: a per-match pass-lane flag
        constexpr uint32_t kRoomFlag = 0xCB5397;        // u8: "the carrier has room" flag (GAME_AI.md: 0xCB5397)
        constexpr uint32_t kBreakState = 0xCB5308;      // u8: team break state (nonzero = a break is on)
        constexpr int32_t kRequestTablePtr = -31080;    // gp-relative: pointer to the request records (side flags +0/+1)
        constexpr int32_t kBallPtr = -32252;            // gp-relative: pointer to the ball
        constexpr uint32_t kBallSpeed = 0x50;           // s32 the ball's horizontal speed
        constexpr uint32_t kBallDirection = 0x58;       // u16 the ball's direction of travel

        constexpr uint32_t kTurnedAwayWindow = 18433;   // heading difference < 101.25 degrees
        constexpr uint32_t kAlongBallWindow = 12288;    // within 67.5 degrees of the ball's direction
        constexpr uint32_t kAheadWindow = 8193;         // within 45 degrees
        constexpr uint32_t kBallTimeLimit = 513;        // kBallTime must reach this to stop him doing anything

        constexpr uint32_t kDistance3m = 0x90000;       // (3 m)^2; the original compares with "< value | 1"
        constexpr uint32_t kDistance8m = 0x400000;      // (8 m)^2
        constexpr uint32_t kDistance9m = 0x510000;      // (9 m)^2

        // The pressure mode (s2): what the ladder does after measuring.
        constexpr uint32_t kModeSkip = 0;               // nothing special: the generic tail
        constexpr uint32_t kModeLadder = 1;             // the opponent-distance ladder (under 3 m / 9 m / free)
        constexpr uint32_t kModeLanePass = 2;           // an open pass lane: may switch to plan 14

        // divu / div as the recompiled code leaves HI and LO
        void divide(R5900Context *c, int32_t value, int32_t divisor)
        {
            if (divisor != 0)
            {
                c->lo = uint64_t(int64_t(int32_t(int64_t(value) / divisor)));
                c->hi = uint64_t(int64_t(int64_t(value) % divisor));
            }
            else
            {
                c->lo = value < 0 ? 1 : ~uint64_t(0);
                c->hi = uint64_t(int64_t(value));
            }
        }

        // mult: HI:LO = a * b (signed 32 bit), as the recompiled code leaves them (the rd = zero form)
        void multiply(R5900Context *c, int32_t a, int32_t b)
        {
            const int64_t result = int64_t(a) * int64_t(b);
            c->lo = uint64_t(int64_t(int32_t(result)));
            c->hi = uint64_t(int64_t(int32_t(result >> 32)));
        }

        struct Plan0Tick
        {
            Guest &g;
            R5900Context *c;
            Regs r;

            explicit Plan0Tick(Guest &guest) : g(guest), c(guest.ctx()), r{guest.ctx()} {}

            uint32_t carrier() const { return r.u32(s0); }
            uint8_t byteOf(uint32_t off) const { return g.read<uint8_t>(carrier() + off); }
            uint16_t halfOf(uint32_t off) const { return g.read<uint16_t>(carrier() + off); }
            uint32_t wordOf(uint32_t off) const { return g.read<uint32_t>(carrier() + off); }
            float floatOf(uint32_t off) const { return g.read<float>(carrier() + off); }
            uint8_t side() const { return byteOf(kSide); }
            uint8_t byteAt(uint32_t addr) const { return g.read<uint8_t>(addr); }
            uint32_t requestTable() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kRequestTablePtr)); }
            uint32_t ballPtr() const { return g.read<uint32_t>(r.u32(gp) + uint32_t(kBallPtr)); }

            // dsll32 / dsrl32 pair: bit 7 of a byte
            static uint64_t bit7(uint8_t b) { return uint64_t(b) >> 7; }

            // The side's request flag, with v1 = side already loaded: v0 = table[side] (lw, addu, lbu).
            void loadSideRequestFlag()
            {
                r.s32(v0, requestTable());
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.u64(v0, byteAt(r.u32(v0)));
            }

            // bgez S / sra / addiu / sra / move S,v0 : S = S / 2 (rounded toward zero), v0 = the result
            void halveWithV0(int sReg)
            {
                r.s32(v0, uint32_t(r.i32(sReg) >> 1));
                if (r.i32(sReg) < 0)
                {
                    r.s32(v0, r.u32(sReg) + 1);
                    r.s32(v0, uint32_t(r.i32(v0) >> 1));
                }
                r.u64(sReg, r(v0));
            }

            // The squad record of the carrier, first form (used with the attribute bits): the team in a1, the base in
            // a0, the slot in v1. Leaves a1 = 105 * team, a0 = the table, v0 = 840 * slot, v1 = the record.
            uint32_t squadRecordInV1()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a1, team * 105);
                r.s32(a0, kSquadTable);
                r.s32(v0, slot * 840);
                r.s32(v1, kSquadTable + team * 26880 + slot * 840);
                return r.u32(v1);
            }

            // Second form (used with the attribute rescale): the team in a2, the attribute scale 40 in a1, the team's
            // block in v1, the record in v0. Leaves a2 = 105 * team, a0 = the table, a1 = 40.
            uint32_t squadRecordInV0()
            {
                const uint32_t team = byteOf(kTeam), slot = byteOf(kSlot);
                r.s32(a2, team * 105);
                r.s32(a0, kSquadTable);
                r.s32(a1, 40);
                r.s32(v1, kSquadTable + team * 26880);
                r.s32(v0, kSquadTable + team * 26880 + slot * 840);
                return r.u32(v0);
            }

            // The team's tactic row: a1 = 15 * team, a0 = 360 * team, v1 = the byte at base + 360 * team.
            void tacticByteInV1(uint32_t baseOffset)
            {
                const uint32_t team = r.u32(a1);
                r.s32(a1, team * 15);
                r.s32(a0, team * kTacticRowStride);
                r.s32(v1, 0x5A0000 + baseOffset + team * kTacticRowStride);
                r.u64(v1, byteAt(r.u32(v1)));
            }

            // =========================================================================================================
            // Step 1. The carrier facing away from his aim (aim vs body heading >= 101.25 degrees) marks the side's
            // flag; the flag is cleared first on every tick.
            Flow noteTurnedAway()
            {
                r.u64(s0, r(a0));
                r.u64(v1, side());
                r.s32(v0, kSideTurnedAway + r.u32(v1));
                g.write<uint8_t>(r.u32(v0), 0);
                r.u64(a1, halfOf(kBodyHeading));
                r.u64(a0, halfOf(kAimHeading));
                PES6_CALL(0x9B3070, 0x9699F8); // Pes6Heading_Distance(aim, body)
                r.u64(v0, r(v0) & 0xFFFF);
                r.u64(at, r.s(v0) < kTurnedAwayWindow);
                if (!r(at)) // he faces away from his aim
                {
                    r.u64(v1, side());
                    r.s32(v0, kSideTurnedAway + r.u32(v1));
                    r.s32(a0, 1);
                    g.write<uint8_t>(r.u32(v0), uint8_t(r.u32(a0)));
                    PES6_BACK(0x96A248, 0x969A10);
                }
                return Flow::Next;
            }

            // Step 2. Per-tick state: the side's clear flag 0, the plan state 0, the side's carrier flag 1, and the
            // flank table choice 0x950B20 in mode 1.
            Flow resetSideState()
            {
                r.u64(a2, side());
                r.s32(a1, 1);
                r.u64(a0, r(s0));
                g.write<uint8_t>(kSideClearFlag + r.u32(a2), 0);
                g.write<uint32_t>(carrier() + kPlanState, 0);
                r.u64(v1, side());
                r.s32(v0, kSideCarrierFlag + r.u32(v1));
                g.write<uint8_t>(r.u32(v0), uint8_t(r.u32(a1)));
                PES6_CALL(0x950B20, 0x969A40); // Pes6Ai_CarrierPickFlankCarryTable(p, 1)
                return Flow::Next;
            }

            // Step 3. The pressure: the squared distance from the carrier to where the nearest opponent will be in 3
            // ticks (his position plus 3 times his velocity, truncated to integers), kept in s1. Then the zone test
            // 0x98F6C0 (deep in his own half) with the pressure mode s2 = 0.
            Flow measurePressure()
            {
                r.u64(a0, r(s0));
                r.s32(a1, 1);
                r.u64(a2, 0);
                PES6_CALL(0x98FFA0, 0x969A50); // Pes6Ai_FindNearestOutfieldPlayer(p, 1, 0)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                if (r(v1) == r(v0)) // nobody: record 1
                {
                    r.s32(a0, 1);
                }
                else // asked again, and reduced into the 23 records
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 1);
                    r.u64(a2, 0);
                    PES6_CALL(0x98FFA0, 0x969A70);
                    r.u64(v1, r(v0) & 0xFF);
                    r.s32(v0, 23);
                    divide(c, int32_t(r.u32(v1)), int32_t(r.u32(v0)));
                    r.u64(a0, c->hi);
                }
                r.s32(v0, r.u32(a0) << 3);
                r.s32(v1, 0x590000);
                r.s32(a0, r.u32(v0) + r.u32(a0)); // 9 * index
                r.s32(a1, r.u32(a0) << 6);        // 576 * index
                r.s32(v0, 0x40400000);            // 3.0f
                r.s32(v1, kMatchPlayers + r.u32(a1));
                const uint32_t opponent = r.u32(v1);
                c->f[2] = g.read<float>(opponent + kPosX);
                c->f[5] = g.read<float>(opponent + kVelX);
                c->f[0] = g.read<float>(opponent + kPosZ);
                c->f[1] = g.read<float>(opponent + kVelZ);
                c->f[3] = std::bit_cast<float>(uint32_t(0));
                c->f[4] = std::bit_cast<float>(r.u32(v0));
                FPU_SET_ACC(c, FPU_ADD_S(c->f[3], c->f[2]));
                c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[5])); // x + 3 * vx
                FPU_SET_ACC(c, FPU_ADD_S(c->f[3], c->f[0]));
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[1])); // z + 3 * vz
                c->f[2] = std::bit_cast<float>(FPU_CVT_W_S(c->f[2]));
                c->f[0] = std::bit_cast<float>(FPU_CVT_W_S(c->f[0]));
                SET_GPR_U32(c, a1, std::bit_cast<uint32_t>(c->f[2]));
                SET_GPR_U32(c, a2, std::bit_cast<uint32_t>(c->f[0]));
                r.u64(a0, r(s0));
                PES6_CALL(0x9B33A0, 0x969ADC); // Pes6Player_PlanarDistanceSqToPoint(p, x, z)
                r.u64(s1, r(v0));
                r.u64(a0, r(s0));
                r.u64(s2, kModeSkip);
                PES6_CALL(0x98F6C0, 0x969AEC); // Pes6Player_TestPitchZoneB (deep in his own half)
                return Flow::Next;
            }

            // Step 4. The mode. Deep in his own half (zone B true) the mode stays 0. Otherwise it starts at 1; in his
            // own half (zone C) it stays 1, further up the pitch a clear 32 m cone along his aim makes it 0; a team
            // action class 11 with code 4 makes it 0; the lane flag 0xCB5396 makes it 2; a lane receiver found with
            // the tactic dice makes it 2; and the side's request flag makes it 0 again.
            Flow chooseMode()
            {
                if (r(v0) != 0) // zone B
                    return actOnMode();

                r.u64(a0, r(s0));
                r.s32(s2, kModeLadder);
                PES6_CALL(0x98F750, 0x96A250); // Pes6Player_TestPitchZoneC
                if (r(v0) == 0)
                {
                    r.u64(a1, halfOf(kAimHeading));
                    r.u64(a0, r(s0));
                    r.s32(a2, 2560);
                    r.s32(a3, 0x4000000);
                    PES6_CALL(0x952420, 0x96A2F0); // Pes6Ai_IsConeClear(p, aim, 14 deg, (32 m)^2)
                    if (!r(v0))
                    {
                        PES6_BACK(0x96A2F8, 0x96A260);
                    }
                    else
                    {
                        r.u64(s2, kModeSkip); // clear run ahead: no pressure logic
                        PES6_BACK(0x96A300, 0x96A260);
                    }
                }

                // 96a260: the special class 11 / code 4 state cancels the mode; the lane flag raises it to 2
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 11);
                if (r(v1) == r(v0))
                {
                    r.u64(v1, halfOf(kActionCode));
                    r.s32(v0, 4);
                    if (r(v1) == r(v0))
                        r.u64(s2, kModeSkip);
                }
                r.u64(v0, byteAt(kLaneFlag));
                if (r(v0) == 0)
                {
                    PES6_BACK(0x96A310, 0x96A288);
                }
                else
                {
                    r.s32(s2, kModeLanePass);
                    PES6_BACK(0x96A318, 0x96A288);
                }

                // 96a288: the tactic dice (long-ball share - 30 percent) may find a receiver in the lane
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x96A288); // Pes6Random_Below(100)
                r.u64(a1, byteOf(kTeam));
                tacticByteInV1(kTacticLongShare);
                r.s32(v1, r.u32(v1) + uint32_t(-30));
                r.u64(v0, r.s(v0) < r.s(v1));
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(0x9550C0, 0x96A320); // Pes6Ai_PickPassReceiverInLane
                    if (!r(v0))
                    {
                        PES6_BACK(0x96A328, 0x96A2C8);
                    }
                    else
                    {
                        r.s32(s2, kModeLanePass);
                        PES6_BACK(0x96A330, 0x96A2C8);
                    }
                }

                // 96a2c8: a pending request of the side cancels the mode
                r.u64(v1, side());
                loadSideRequestFlag();
                if (r(v0) == 0)
                {
                    PES6_BACK(0x96A2D8, 0x969AFC);
                }
                else
                {
                    r.u64(s2, kModeSkip);
                    PES6_BACK(0x96A2E0, 0x969AFC);
                }
                return actOnMode();
            }

            // Step 5. Act on the mode (969afc). Mode 2: the lane-pass dice. Mode 1: by the pressure distance, free
            // (9 m or more), close (3 m to 9 m: nothing) or tight (under 3 m). Mode 0: the generic tail.
            Flow actOnMode()
            {
                r.s32(v0, 2);
                if (r(s2) == r(v0))
                {
                    r.u64(a1, byteOf(kTeam));
                    return laneDice();
                }
                r.s32(v0, 1);
                if (r(s2) != r(v0))
                    return keepGate();
                r.s32(at, kDistance9m);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(s1) < r.s(at));
                if (!r(at)) // the opponent is 9 m or more away
                {
                    r.u64(v1, side());
                    return freeOpponent();
                }
                return closeOpponent();
            }

            // Mode 2. A lane receiver exists: with a probability of one in (4 + long-ball share / 10, halved when
            // the dice beat the share) he gives up the carry for plan 14, if the opponent is 8 m or more away. When
            // the team plan code is 15 or 1 the die is random(0), which always passes.
            Flow laneDice()
            {
                const uint32_t team = r.u32(a1);
                r.s32(v1, 0x5A0000 + kTacticMainShare);
                r.s32(v0, 0x66666667);
                r.s32(a2, 4);
                r.s32(a0, team * 16);
                r.s32(a1, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(a1) << 2);
                r.s32(a0, r.u32(a0) - r.u32(a1));
                r.s32(a0, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.u64(v1, byteAt(r.u32(v1)));
                multiply(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
                r.s32(v1, r.u32(v1) >> 31);
                r.u64(v0, c->hi);
                r.s32(a0, 100);
                r.s32(v0, uint32_t(r.i32(v0) >> 2));
                r.s32(v0, r.u32(v0) + r.u32(v1));
                r.s32(s2, r.u32(a2) + r.u32(v0));
                PES6_CALL(0xBBB8C0, 0x969CA4); // Pes6Random_Below(100)

                r.u64(a1, byteOf(kTeam));
                tacticByteInV1(kTacticLongShare);
                r.u64(at, r.s(v0) < r.s(v1));
                if (r(at))
                    halveWithV0(s2);

                r.u64(a0, side());
                r.u64(v1, byteAt(kSidePlanCode + r.u32(a0)));
                r.s32(v0, 15);
                bool alwaysPass = r(v1) == r(v0);
                if (!alwaysPass)
                {
                    r.s32(v0, 1);
                    alwaysPass = r(v1) == r(v0);
                }
                if (alwaysPass)
                {
                    r.u64(s2, 0);
                    r.u64(a0, r(s2));
                }
                else
                {
                    r.u64(a0, r(s2));
                }
                PES6_CALL(0xBBB8C0, 0x969D30); // Pes6Random_Below(s2)
                if (r(v0) != 0)
                    return keepGate();
                r.s32(at, kDistance8m);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(s1) < r.s(at));
                if (r(at)) // the opponent is within 8 m
                    return keepGate();
                r.u64(a0, r(s0));
                r.s32(a1, 14);
                PES6_CALL(0x961710, 0x969D58); // Pes6Ai_SetCarrierPlan(p, 14)
                return Flow::Leave;
            }

            // Mode 1, opponent 3 m to 9 m away: only when he is within 3 m does the tight ladder run.
            Flow closeOpponent()
            {
                r.s32(at, kDistance3m);
                r.u64(at, r(at) | 1);
                r.u64(at, r.s(s1) < r.s(at));
                if (!r(at))
                    return keepGate();
                return tightPressure();
            }

            // Mode 1, opponent under 3 m: unless he is deep in his own half (attack-signed x below -36.1 m) and
            // unless 0x967690 is true or a squad flag says "no", a blocked cone along his aim (its half-width shrinks
            // with the squad attribute +0x84) lets him post a safe pass (0x95E510); if that works the tick ends.
            Flow tightPressure()
            {
                r.s32(v1, uint32_t(int32_t(int16_t(halfOf(kGoalDirection)))));
                r.s32(v0, 0xC6106400);
                c->f[1] = floatOf(kPosX);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                c->f[2] = FPU_CVT_S_W(int32_t(r.u32(v1)));
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))) // deep in his own half
                    return keepGate();
                r.u64(a0, r(s0));
                PES6_CALL(0x967690, 0x969B70); // Pes6Player_TestRecordWithinLimit
                if (r(v0) != 0)
                    return keepGate();

                const uint32_t record = squadRecordInV1();
                r.u64(v0, bit7(byteAt(record + kSquadRoleBitA)));
                if (r(v0) != 0)
                    return keepGate();
                r.u64(v0, bit7(byteAt(record + kSquadRoleBitC)));
                if (r(v0) != 0)
                    return keepGate();
                r.u64(v1, byteAt(record + kSquadCoolAttr));
                r.s32(v0, 0x66666667);
                r.u64(a0, r(v1) & 7);
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v1, r.u32(v1) - r.u32(a0));
                r.s32(v1, r.u32(v1) << 9); // 3584 * attribute
                multiply(c, int32_t(r.u32(v0)), int32_t(r.u32(v1)));
                r.s32(a2, r.u32(v1) >> 31);
                r.u64(v1, c->hi);
                r.u64(a1, halfOf(kAimHeading));
                r.s32(v0, 12288);
                r.u64(a0, r(s0));
                r.s32(a3, 0x240000);
                r.s32(v1, uint32_t(r.i32(v1) >> 1)); // 3584 * attribute / 5
                r.s32(v1, r.u32(v1) + r.u32(a2));
                r.s32(v0, r.u32(v0) - r.u32(v1)); // 67.5 degrees less 3.9 degrees per attribute point
                r.u64(a2, r(v0) & 0xFFFF);
                PES6_CALL(0x952420, 0x969C30); // Pes6Ai_IsConeClear(p, aim, half-width, (6 m)^2)
                if (r(v0) != 0)                // clear: nothing to shield from
                    return keepGate();
                r.u64(a0, r(s0));
                PES6_CALL(0x95E510, 0x969C40); // Pes6Ai_CarrierPostSafePassRequest
                if (r(v0) == 0)
                    return keepGate();
                return Flow::Leave;
            }

            // Mode 1, the opponent is 9 m or more away (v1 = side). When the side's counter has run for (256 frames
            // in ticks) the close ladder is skipped. Otherwise by the plan stage +0x1E4: stage 3 keeps; stage 2 (a
            // special action 0x9F4F00 and a slow run) re-binds slot 3 or steers toward his aim; stages 0 and 1 compare
            // the two teams' table deltas (0x991380) to decide whether to re-bind slot 2.
            Flow freeOpponent()
            {
                r.s32(v0, kSideTimer + (r.u32(v1) << 2));
                r.s32(v1, r.u32(v1) << 2);
                r.s32(s2, g.read<uint32_t>(r.u32(v0)));
                r.s32(a0, 256);
                PES6_CALL(0x2AE670, 0x96A34C); // frames to ticks (256 frames)
                r.u64(at, r(s2) < r(v0));
                if (!r(at)) // the side's counter has not run yet
                {
                    PES6_BACK(0x96A358, 0x969B2C);
                    return closeOpponent();
                }
                r.s32(v1, wordOf(0x1E4));
                r.s32(v0, 3);
                if (r(v1) == r(v0))
                {
                    PES6_BACK(0x96A368, 0x969D68);
                    return keepGate();
                }
                r.s32(v0, 2);
                if (r(v1) == r(v0))
                {
                    r.u64(a0, r(s0));
                    return stageTwo();
                }
                r.s32(v0, 1);
                if (r(v1) == r(v0) || r(v1) == 0)
                    return stageZeroOrOne();
                PES6_BACK(0x96A390, 0x969D68);
                return keepGate();
            }

            // Stage 2: while a special action runs and he moves slowly (speed < 4096) he binds slot 3 and goes on
            // with the generic tail; otherwise, when his body is not within 45 degrees of his aim, he steers
            // toward the aim (0x96D0A0); the tick ends.
            Flow stageTwo()
            {
                PES6_CALL(0x9F4F00, 0x96A3EC); // Pes6Player_IsSpecialActionCode
                if (r(v0) != 0)
                {
                    r.s32(v0, wordOf(kSpeed));
                    r.u64(at, r.s(v0) < 4096);
                    if (r(at))
                    {
                        r.u64(a0, r(s0));
                        r.s32(a1, 3);
                        PES6_CALL(0x960F50, 0x96A410); // Pes6Player_BindSlotIndex(p, 3)
                        PES6_BACK(0x96A418, 0x969D68);
                        return keepGate();
                    }
                }
                r.u64(s1, halfOf(kAimHeading));
                r.u64(a0, halfOf(kBodyHeading));
                r.u64(a1, r(s1));
                PES6_CALL(0x9B3070, 0x96A4D4); // Pes6Heading_Distance(body, aim)
                r.u64(v1, r(v0) & 0xFFFF);
                r.u64(at, r.s(v1) < kAheadWindow);
                if (!r(at))
                {
                    r.u64(a0, r(s0));
                    r.u64(a1, r(s1));
                    r.u64(a2, 0);
                    PES6_CALL(0x96D0A0, 0x96A4F8); // Pes6Player_WriteCodeEntry(p, aim, 0): steer toward the aim
                    PES6_BACK(0x96A500, 0x96A4EC);
                }
                return Flow::Leave;
            }

            // Stages 0 and 1: with the play clock running, the difference of the two teams' table values
            // (0x991380) decides: when his team's value is higher the kind of re-bind depends on 0x9909D0 and the
            // squad flags, and slot 2 is bound; otherwise the generic tail.
            Flow stageZeroOrOne()
            {
                r.u64(v0, byteAt(kPlayClockHalf));
                if (r.i32(v0) <= 0)
                {
                    PES6_BACK(0x96A3A0, 0x969D68);
                    return keepGate();
                }
                r.u64(v0, byteOf(kTeam));
                r.u64(v0, r(v0) ^ 1);
                r.u64(a0, r(v0) & 0xFF);
                PES6_CALL(0x991380, 0x96A3B0); // Pes6Match_AddTableDeltaWhenTagged(other team)
                r.u64(a0, byteOf(kTeam));
                r.u64(s1, r(v0));
                PES6_CALL(0x991380, 0x96A3BC); // ... (own team)
                r.s32(s1, r.u32(v0) - r.u32(s1));
                r.u64(s2, 0);
                if (r.i32(s1) > 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, kDistance9m);
                    PES6_CALL(0x9909D0, 0x96A424); // Pes6Ai_MinIndexedWordBelow(p, 9 m)
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0x96A430, 0x96A3D0);
                        return rebindSlot2();
                    }
                    r.s32(v0, 2);
                    if (r(s1) == r(v0))
                    {
                        r.u64(a1, byteOf(kTeam));
                        const uint32_t record = squadRecordInV1();
                        r.u64(v0, bit7(byteAt(record + kSquadRoleBitD)));
                        if (r(v0) == 0)
                        {
                            r.u64(v0, bit7(byteAt(record + kSquadRoleBitC)));
                            if (r(v0) == 0)
                            {
                                PES6_BACK(0x96A4B4, 0x96A3D0);
                                return rebindSlot2();
                            }
                        }
                        r.s32(s2, 1);
                        PES6_BACK(0x96A4BC, 0x96A3D0);
                        return rebindSlot2();
                    }
                    r.s32(v0, 1);
                    if (r(s1) == r(v0))
                    {
                        PES6_BACK(0x96A448, 0x96A3D0);
                        return rebindSlot2();
                    }
                    r.u64(s2, r(v0));
                    PES6_BACK(0x96A4C4, 0x96A3D0);
                    return rebindSlot2();
                }
                return rebindSlot2();
            }

            // 96a3d0: s2 = 0 goes on with the generic tail; otherwise slot 2 is bound and the tick ends.
            Flow rebindSlot2()
            {
                if (r(s2) == 0)
                {
                    PES6_BACK(0x96A3D0, 0x969D68);
                    return keepGate();
                }
                r.u64(a0, r(s0));
                r.s32(a1, 2);
                PES6_CALL(0x960F50, 0x96A3DC); // Pes6Player_BindSlotIndex(p, 2)
                return Flow::Leave;
            }

            // =========================================================================================================
            // The generic tail (969d68). Moving carriers running along the ball's path (his travel heading and his
            // run heading both within 67.5 degrees of the ball's direction, and +0x114 at 513 or more) are left
            // alone: the tick ends. Everyone else goes on to the requests.
            Flow keepGate()
            {
                r.s32(v0, wordOf(kSpeed));
                if (r(v0) != 0)
                {
                    r.s32(v0, ballPtr());
                    r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallDirection));
                    r.u64(a0, halfOf(kMoveHeading));
                    PES6_CALL(0x9B3070, 0x96A50C); // Pes6Heading_Distance(travel, ball direction)
                    r.u64(v0, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v0) < kAlongBallWindow);
                    if (!r(at))
                    {
                        PES6_BACK(0x96A51C, 0x969D74);
                        return carrierRequests();
                    }
                    r.s32(v0, ballPtr());
                    r.u64(a1, g.read<uint16_t>(r.u32(v0) + kBallDirection));
                    r.u64(a0, halfOf(kRunHeading));
                    PES6_CALL(0x9B3070, 0x96A52C); // Pes6Heading_Distance(run, ball direction)
                    r.u64(v1, r(v0) & 0xFFFF);
                    r.u64(at, r.s(v1) < kAlongBallWindow);
                    if (!r(at))
                    {
                        PES6_BACK(0x96A53C, 0x969D74);
                        return carrierRequests();
                    }
                    r.s32(v1, wordOf(kBallTime));
                    r.u64(at, r(v1) < kBallTimeLimit);
                    if (r(at))
                    {
                        PES6_BACK(0x96A54C, 0x969D74);
                        return carrierRequests();
                    }
                    return Flow::Leave; // already running along the ball's path: nothing to do
                }
                return carrierRequests();
            }

            // Requests (969d74). In action class 14 a passing forward gate (0x9683B0) posts carrier request kind 7.
            // Then, when the side has no pending request, a skill roll (random(120 - rescaled attribute +0x80) = 0)
            // and a slow run with the ball nearly at rest may ask for request kind 12 (0x9909D0 must agree).
            Flow carrierRequests()
            {
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 14);
                if (r(v1) != r(v0))
                {
                    r.u64(a0, r(s0));
                    return pressureDice();
                }
                r.u64(a0, r(s0));
                PES6_CALL(0x9683B0, 0x969D84); // Pes6Ai_CarrierForwardGate
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 7);
                    PES6_CALL(0xC04AD0, 0x96A55C); // Pes6Ai_QueueCarrierRequest(p, 7)
                    r.u64(v1, side());
                    PES6_BACK(0x96A564, 0x969D98);
                }
                else
                {
                    r.u64(v1, side());
                }
                loadSideRequestFlag();
                r.u64(s1, 0);
                if (r(v0) != 0)
                {
                    r.u64(v0, 0);
                    return queueKind12If();
                }
                return skillRollForKind12();
            }

            // 96a56c: the run-on roll. v0 = 1 queues request kind 12.
            Flow skillRollForKind12()
            {
                const uint32_t record = squadRecordInV0();
                r.u64(v0, byteAt(record + kSquadSkillAttr));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x96A5B4); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                r.s32(v1, 120);
                r.s32(a0, r.u32(v1) - r.u32(v0));
                PES6_CALL(0xBBB8C0, 0x96A5C0); // Pes6Random_Below(120 - rescaled)
                if (r(v0) != 0)
                {
                    r.u64(v0, 0);
                    PES6_BACK(0x96A5C8, 0x969DB0);
                    return queueKind12If();
                }
                r.u64(v1, byteOf(kActionClass));
                r.s32(v0, 14);
                if (r(v1) == r(v0))
                {
                    r.s32(v0, wordOf(kSpeed));
                    r.u64(at, r.s(v0) < 2560);
                    if (r(at))
                    {
                        r.s32(v0, ballPtr());
                        r.s32(v0, g.read<uint32_t>(r.u32(v0) + kBallSpeed));
                        r.u64(at, r.s(v0) < 2048);
                        if (r(at))
                            r.s32(s1, 1);
                    }
                }
                if (r(s1) != 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 0x100000);
                    PES6_CALL(0x9909D0, 0x96A618); // Pes6Ai_MinIndexedWordBelow(p, 16 m)
                    r.u64(v0, r(v0) & 0xFF);
                    if (r(v0) != 0)
                    {
                        PES6_BACK(0x96A624, 0x96A610);
                        r.u64(v0, 0);
                        PES6_BACK(0x96A610, 0x969DB0);
                        return queueKind12If();
                    }
                    r.u64(v0, 1);
                    PES6_BACK(0x96A62C, 0x969DB0);
                    return queueKind12If();
                }
                r.u64(v0, 0);
                PES6_BACK(0x96A610, 0x969DB0);
                return queueKind12If();
            }

            // 969db0: v0 != 0 queues carrier request kind 12.
            Flow queueKind12If()
            {
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s0));
                    return pressureDice();
                }
                r.u64(a0, r(s0));
                r.s32(a1, 12);
                PES6_CALL(0xC04AD0, 0x969DBC); // Pes6Ai_QueueCarrierRequest(p, 12)
                r.u64(a0, r(s0));
                return pressureDice();
            }

            // 96a638: 0x963340 gives a percentage (s1); when the roll beats it and the side has no pending request
            // nor the room flag, event kind 8 is posted. Then the loose-ball shot.
            Flow pressureDice()
            {
                PES6_CALL(0x963340, 0x96A638);
                r.u64(s1, r(v0));
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x96A644); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s1));
                if (!r(at))
                {
                    PES6_BACK(0x96A650, 0x969E00);
                    return shootLooseBall();
                }
                r.u64(v1, side());
                PES6_BACK(0x96A658, 0x969DCC);
                loadSideRequestFlag();
                if (r(v0) == 0)
                {
                    r.u64(v0, byteAt(kRoomFlag));
                    if (r(v0) == 0)
                    {
                        r.u64(a0, r(s0));
                        r.s32(a1, 8);
                        r.s32(a2, 255);
                        PES6_CALL(0xC04830, 0x969DF8); // Pes6Match_FindOrAddEventRecord(p, 8, 255)
                    }
                }
                return shootLooseBall();
            }

            // 969e00: a shot at a loose ball (0xA37D50, ball at his own x/z): event kind 6. Without it, a second
            // dice (s1 percent) with no pending request and in zone B posts kind 6 anyway unless the last three
            // table owners are all his team-mates.
            Flow shootLooseBall()
            {
                c->f[12] = floatOf(kPosX);
                c->f[13] = floatOf(kPosZ);
                r.u64(a0, r(s0));
                PES6_CALL(0xA37D50, 0x969E08); // Pes6Ai_PressShootLooseBall
                if (r(v0) != 0)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 6);
                    r.s32(a2, 255);
                    PES6_CALL(0xC04830, 0x969E20); // event kind 6
                    return chooseNextPlan();
                }
                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x96A660); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s1));
                if (!r(at))
                {
                    PES6_BACK(0x96A66C, 0x969E28);
                    return chooseNextPlan();
                }
                r.u64(v1, side());
                loadSideRequestFlag();
                if (r(v0) != 0)
                {
                    PES6_BACK(0x96A684, 0x969E28);
                    return chooseNextPlan();
                }
                r.u64(a0, r(s0));
                PES6_CALL(0x98F6C0, 0x96A68C); // Pes6Player_TestPitchZoneB
                if (r(v0) == 0)
                {
                    r.u64(v0, 0);
                }
                else
                {
                    // the three request records' actors (+8, +0x48, +0x88): is any of them not on his side?
                    r.s32(v1, requestTable());
                    r.s32(v0, 255);
                    r.u64(a0, byteAt(r.u32(v1) + 8));
                    if (r(a0) == r(v0))
                    {
                        r.s32(a1, 1);
                    }
                    else
                    {
                        r.s32(v0, 23);
                        divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v0)));
                        r.u64(a1, c->hi);
                    }
                    r.s32(a0, r.u32(a1) << 3);
                    r.u64(v0, side());
                    r.s32(a1, r.u32(a0) + r.u32(a1));
                    r.s32(a0, 0x590000);
                    r.s32(a1, r.u32(a1) << 6);
                    r.s32(a0, r.u32(a0) + uint32_t(-6717));
                    r.s32(a0, r.u32(a0) + r.u32(a1));
                    r.u64(a0, byteAt(r.u32(a0)));
                    bool differs = r(v0) != r(a0);
                    if (!differs)
                    {
                        r.u64(a1, byteAt(r.u32(v1) + 0x48));
                        r.s32(a0, 255);
                        if (r(a1) == r(a0))
                        {
                            r.s32(a2, 1);
                        }
                        else
                        {
                            r.s32(a0, 23);
                            divide(c, int32_t(r.u32(a1)), int32_t(r.u32(a0)));
                            r.u64(a2, c->hi);
                        }
                        r.s32(a1, r.u32(a2) << 3);
                        r.s32(a0, 0x590000);
                        r.s32(a1, r.u32(a1) + r.u32(a2));
                        r.s32(a1, r.u32(a1) << 6);
                        r.s32(a0, r.u32(a0) + uint32_t(-6717));
                        r.s32(a0, r.u32(a0) + r.u32(a1));
                        r.u64(a0, byteAt(r.u32(a0)));
                        differs = r(v0) != r(a0);
                    }
                    if (!differs)
                    {
                        r.u64(a0, byteAt(r.u32(v1) + 0x88));
                        r.s32(v1, 255);
                        if (r(a0) == r(v1))
                        {
                            r.s32(a1, 1);
                        }
                        else
                        {
                            r.s32(v1, 23);
                            divide(c, int32_t(r.u32(a0)), int32_t(r.u32(v1)));
                            r.u64(a1, c->hi);
                        }
                        r.s32(a0, r.u32(a1) << 3);
                        r.s32(v1, 0x590000);
                        r.s32(a0, r.u32(a0) + r.u32(a1));
                        r.s32(v1, r.u32(v1) + uint32_t(-6717));
                        r.s32(a0, r.u32(a0) << 6);
                        r.s32(v1, r.u32(v1) + r.u32(a0));
                        r.u64(v1, byteAt(r.u32(v1)));
                        differs = r(v0) != r(v1);
                    }
                    if (differs)
                        r.s32(v0, 1);
                    else
                        r.u64(v0, 0);
                }
                if (r(v0) == 0)
                {
                    PES6_BACK(0x96A770, 0x969E28);
                    return chooseNextPlan();
                }
                r.u64(a0, r(s0));
                r.s32(a1, 6);
                r.s32(a2, 255);
                PES6_CALL(0xC04830, 0x96A780); // event kind 6
                r.u64(a2, byteOf(kTeam));
                PES6_BACK(0x96A788, 0x969E2C);
                return chooseNextPlan();
            }

            // 969e28: the chance (s1, percent) to go on with the cautious build-up: half of the rescaled attribute
            // +0x72 (0..40), +20 with role flag +0x79, else +10 with +0x7D or +0x7C; then by the team plan code
            // (halved for 1..3, +20 for 4, 5, 6 and 12), halved when 0x991F40 answers 1 or 2, else halved when the
            // break state is on.
            Flow chooseNextPlan()
            {
                r.u64(a2, byteOf(kTeam));
                const uint32_t block = squadRecordInV0();
                r.u64(v0, byteAt(block + kSquadAttackAttr));
                r.u64(a0, r(v0) & 0x7F);
                PES6_CALL(0x288670, 0x969E70); // Pes6Attribute_Rescale(attr & 0x7F, 40)
                r.s32(s1, uint32_t(r.i32(v0) >> 1));
                if (r.i32(v0) < 0)
                {
                    r.s32(v0, r.u32(v0) + 1);
                    r.s32(s1, uint32_t(r.i32(v0) >> 1));
                }

                r.u64(a1, byteOf(kTeam));
                const uint32_t record = squadRecordInV1();
                r.u64(v0, bit7(byteAt(record + kSquadRoleBitB)));
                if (r(v0) != 0)
                {
                    r.s32(s1, r.u32(s1) + 20);
                }
                else
                {
                    r.u64(v0, bit7(byteAt(record + kSquadRoleBitD)));
                    bool plus10 = r(v0) != 0;
                    if (!plus10)
                    {
                        r.u64(v0, bit7(byteAt(record + kSquadRoleBitC)));
                        plus10 = r(v0) != 0;
                    }
                    if (plus10)
                    {
                        r.s32(s1, r.u32(s1) + 10);
                        PES6_BACK(0x96A790, 0x969F04);
                    }
                }

                // 969f04: the team plan code
                r.u64(a0, side());
                r.u64(v1, byteAt(kSidePlanCode + r.u32(a0)));
                const uint32_t code = uint32_t(r(v1));
                if (code >= 1 && code <= 3)
                {
                    r.s32(v0, code);
                    halveWithV0(s1);
                }
                else if (code == 6 || code == 5 || code == 4 || code == 12)
                {
                    r.s32(v0, code);
                    r.s32(s1, r.u32(s1) + 20);
                }
                else
                {
                    r.s32(v0, 12);
                }
                r.u64(a0, r(s0));
                r.s32(a1, r.u32(spr) + 111);
                PES6_CALL(0x991F40, 0x969F94); // Pes6Ai_ResolveBallRequest(p, &out)
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 2);
                bool answered = r(v1) == r(v0);
                if (!answered)
                {
                    r.s32(v0, 1);
                    answered = r(v1) == r(v0);
                }
                if (answered)
                {
                    halveWithV0(s1);
                }
                else
                {
                    r.u64(v0, byteAt(kBreakState));
                    if (r(v0) != 0)
                        halveWithV0(s1);
                }

                r.s32(a0, 100);
                PES6_CALL(0xBBB8C0, 0x969FF8); // Pes6Random_Below(100)
                r.u64(at, r.s(v0) < r.s(s1));
                bool planOne = !r(at);
                if (!planOne)
                {
                    r.u64(v1, side());
                    loadSideRequestFlag();
                    planOne = r(v0) != 0;
                }
                if (planOne)
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 1);
                    PES6_CALL(0x961710, 0x96A79C); // Pes6Ai_SetCarrierPlan(p, 1)
                    r.u64(v1, side());
                    PES6_BACK(0x96A7A4, 0x96A034);
                }
                else
                {
                    r.u64(a0, r(s0));
                    r.s32(a1, 2);
                    PES6_CALL(0x961710, 0x96A028); // Pes6Ai_SetCarrierPlan(p, 2)
                    r.u64(v1, side());
                }
                return afterPlanChoice();
            }

            // 96a034: with no pending request of the side, 0xC0A040 (a gate) and a team plan code of 9, 7 or 5 post
            // event kind 5; then the flank carry table by side (0x953060 with 3 for side 0, else 2).
            Flow afterPlanChoice()
            {
                loadSideRequestFlag();
                if (r(v0) == 0)
                {
                    r.u64(a0, r(s0));
                    PES6_CALL(0xC0A040, 0x96A7AC);
                    if (r(v0) == 0)
                    {
                        PES6_BACK(0x96A7B4, 0x96A048);
                    }
                    else
                    {
                        r.u64(a0, side());
                        r.u64(v1, byteAt(kSidePlanCode + r.u32(a0)));
                        bool postsEvent = false;
                        r.s32(v0, 9);
                        postsEvent = r(v1) == r(v0);
                        if (!postsEvent)
                        {
                            r.s32(v0, 7);
                            postsEvent = r(v1) == r(v0);
                        }
                        if (!postsEvent)
                        {
                            r.s32(v0, 5);
                            postsEvent = r(v1) == r(v0);
                        }
                        if (postsEvent)
                        {
                            r.u64(a0, r(s0));
                            r.s32(a1, 5);
                            r.s32(a2, 255);
                            PES6_CALL(0xC04830, 0x96A804); // event kind 5
                            PES6_BACK(0x96A80C, 0x96A048);
                        }
                        else
                        {
                            r.u64(v0, side());
                            PES6_BACK(0x96A7F4, 0x96A04C);
                        }
                    }
                }
                r.u64(v0, side());
                if (r(v0) == 0)
                {
                    r.s32(a0, 3);
                    PES6_CALL(0x953060, 0x96A064); // Pes6Ai_SetCarryTables(3)
                }
                else
                {
                    r.s32(a0, 2);
                    PES6_CALL(0x953060, 0x96A054); // Pes6Ai_SetCarryTables(2)
                }
                return runOrFlank();
            }

            // 96a06c: while no break is on and he is within 13.2 m of the centre line across (|z| < 3368) and 28.1 m
            // along (|x| < 7193), a clear 22.5 degree cone toward 0x4000 loads table 0 and one toward 0xC000 loads
            // table 1; when neither is clear he counts the opponents ahead of him on each side and takes the less
            // crowded flank. Otherwise the table follows the sign of z.
            Flow runOrFlank()
            {
                r.u64(v0, byteAt(kBreakState));
                if (r(v0) != 0)
                    return tableBySideOfPitch();
                c->f[0] = floatOf(kPosZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45528000);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return tableBySideOfPitch();
                c->f[0] = floatOf(kPosX);
                c->f[1] = FPU_ABS_S(c->f[0]);
                r.s32(v0, 0x45E0C800);
                c->f[0] = std::bit_cast<float>(r.u32(v0));
                if (!r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                    return tableBySideOfPitch();

                r.u64(a0, r(s0));
                r.s32(a1, 16384);
                r.s32(a2, 5120);
                r.s32(a3, 0x1000000);
                r.u64(s1, 0);
                PES6_CALL(0x952420, 0x96A0D4); // Pes6Ai_IsConeClear(p, 0x4000, 22.5 deg, (16 m)^2)
                if (r(v0) != 0)
                {
                    r.u64(a0, 0);
                    PES6_CALL(0x953060, 0x96A0E4); // Pes6Ai_SetCarryTables(0)
                    r.s32(s1, 1);
                }
                r.u64(a0, r(s0));
                r.u64(a1, 0xC000);
                r.s32(a2, 5120);
                r.s32(a3, 0x1000000);
                PES6_CALL(0x952420, 0x96A0FC); // Pes6Ai_IsConeClear(p, 0xC000, 22.5 deg, (16 m)^2)
                if (r(v0) != 0)
                {
                    r.s32(a0, 1);
                    PES6_CALL(0x953060, 0x96A814); // Pes6Ai_SetCarryTables(1)
                    r.s32(s1, 1);
                    PES6_BACK(0x96A81C, 0x96A10C);
                }
                if (r(s1) != 0)
                    return shotOrKick();
                return countCrowdedFlank();
            }

            // 96a114: the ten records of the other side from the first id (0xAFBA70): for each on the pitch whose
            // |x| is beyond his own, count it for the low-z flank (s1) or the high-z flank (s2); table 0 when the
            // high-z flank is not the more crowded one, else table 1.
            Flow countCrowdedFlank()
            {
                r.u64(a0, byteOf(kId));
                r.u64(s1, 0);
                r.u64(s2, 0);
                PES6_CALL(0xAFBA70, 0x96A11C); // Pes6Util_ByteBelowTwelveGivesTwelve
                r.u64(v1, r(v0) & 0xFF);
                r.s32(v0, 255);
                r.s32(v1, r.u32(v1) + 1);
                if (r(v1) == r(v0))
                {
                    r.s32(a0, 1);
                }
                else
                {
                    r.u64(a0, byteOf(kId));
                    PES6_CALL(0xAFBA70, 0x96A138);
                    r.u64(v0, r(v0) & 0xFF);
                    r.s32(a0, r.u32(v0) + 1);
                }
                r.s32(v1, r.u32(a0) << 3);
                r.s32(v0, 0x590000);
                r.s32(v1, r.u32(v1) + r.u32(a0));
                r.s32(v0, r.u32(v0) + uint32_t(-6736));
                r.s32(v1, r.u32(v1) << 6);
                r.u64(s3, 0);
                r.s32(s4, r.u32(v0) + r.u32(v1));
                for (;;)
                {
                    r.u64(a0, r(s4));
                    PES6_CALL(0xBDB8B0, 0x96A164); // Pes6Player_IsOnPitch
                    if (r(v0) != 0)
                    {
                        c->f[0] = floatOf(kPosX);
                        c->f[1] = FPU_ABS_S(c->f[0]);
                        c->f[0] = g.read<float>(r.u32(s4) + kPosX);
                        c->f[0] = FPU_ABS_S(c->f[0]);
                        if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0]))) // he is further out than the carrier
                        {
                            c->f[1] = floatOf(kPosZ);
                            c->f[0] = g.read<float>(r.u32(s4) + kPosZ);
                            if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                                r.s32(s2, r.u32(s2) + 1);
                            else
                                r.s32(s1, r.u32(s1) + 1);
                        }
                    }
                    r.s32(s3, r.u32(s3) + 1);
                    r.u64(v0, r.s(s3) < 10);
                    r.s32(s4, r.u32(s4) + kMatchPlayerStride);
                    if (!r(v0))
                        break;
                    PES6_BACK(0x96A1C0, 0x96A164);
                }
                r.u64(at, r.s(s2) < r.s(s1));
                if (!r(at))
                {
                    r.s32(a0, 1);
                    PES6_CALL(0x953060, 0x96A1E4); // Pes6Ai_SetCarryTables(1)
                }
                else
                {
                    r.u64(a0, 0);
                    PES6_CALL(0x953060, 0x96A1D4); // Pes6Ai_SetCarryTables(0)
                }
                return shotOrKick();
            }

            // 96a1f4: the carry table follows the sign of his z: table 1 for z < 0, else table 0.
            Flow tableBySideOfPitch()
            {
                c->f[1] = floatOf(kPosZ);
                c->f[0] = std::bit_cast<float>(uint32_t(0));
                if (r.compare(FPU_C_OLT_S(c->f[1], c->f[0])))
                {
                    r.s32(a0, 1);
                    PES6_CALL(0x953060, 0x96A20C); // Pes6Ai_SetCarryTables(1)
                }
                else
                {
                    r.u64(a0, 0);
                    PES6_CALL(0x953060, 0x96A21C); // Pes6Ai_SetCarryTables(0)
                }
                return shotOrKick();
            }

            // 96a224: the shoot-or-send-it decision ends the tick.
            Flow shotOrKick()
            {
                r.u64(a0, r(s0));
                PES6_CALL(0x96A850, 0x96A228); // Pes6Ai_CarrierShotOrKickDecision
                return Flow::Leave;
            }

            Flow run()
            {
                Flow f = noteTurnedAway();
                if (f != Flow::Next) return f;
                f = resetSideState();
                if (f != Flow::Next) return f;
                f = measurePressure();
                if (f != Flow::Next) return f;
                return chooseMode();
            }
        };

        // 0x9699C0. The carrier's tick of plan 0.
        Result carrierPlan0Tick(Guest &g)
        {
            Frame frame{g, 112, 80, 5, 0};
            if (!frame.enter()) return Result::Declined;
            Plan0Tick tick(g);
            if (tick.run() == Flow::Stopped)
                return Result::Resumed;
            return frame.restoreAndReturn(0x96A83C);
        }
    }

    void addPlan0Rewrites()
    {
        auto plan0 = [](const char *name, uint32_t addr, RewriteFn fn, uint32_t returns = 0) {
            Rewrite r{.name = name, .group = "p0x", .addr = addr, .run = fn,
                      .atomic = false, .maxCycles = 400000, .maxCheckpoints = 50000,
                      .stackBytes = 4096, .returns = returns, .writes = {}};
            r.image = addr < 0x61F800 ? nullptr : "game";
            r.wholeRam = true;
            add(r);
        };
        plan0("Pes6Ai_CarrierPlan0Tick", 0x9699C0, carrierPlan0Tick, 1u << v0);
    }
}
