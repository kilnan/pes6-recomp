// The original AI's behaviours, second batch (one per decision +0x1DD, table 0xCA9DF0), rewritten readable
// (docs/GAME_AI.md §13, docs/REWRITE.md §30), group aibhv (part of the "Classic AI, deciphered" variant
// PES6_REWRITE=aiclassic):
//   0x98B5B0  Pes6AiBhv_CloseDown           (decision 41, the second man closes down: chase, cover, shadow a pass)
//   0xC661A0  Pes6AiBhv_CarryBall           (decision 12, on the ball: the dribble heading toward goal)
//   0xC65990  Pes6AiBhv_KeeperHoldsShape    (decision 7, the keeper holds the ball: the shape for the distribution)
//
// How it is written: as ai_behaviours.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint (with the registers live at its target), the frame and the
// callee-saved registers are the original's at every call. The callees include leaf functions (0x9B3070, 0x9B32D0,
// 0xBBB990/0xBBB9C0, 0x983610), so every scratch register the original writes is mirrored ("footprint" lines, no game
// logic).
#include "ai_behaviours2.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        CloseDownTuning g_closeDown;
        CarryTuning g_carry;
        KeeperShapeTuning g_keeperShape;
    }
    CloseDownTuning &closeDownTuning() { return g_closeDown; }
    CarryTuning &carryTuning() { return g_carry; }
    KeeperShapeTuning &keeperShapeTuning() { return g_keeperShape; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kWithoutBall = 0x00591E67u; // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kSidePairs = 0x00591E4Fu;   // u8[2][2]: per side the first man to the ball, then the second
        constexpr uint32_t kBallLandX = 0x00591F38u, kBallLandZ = 0x00591F3Cu; // s32: where a ball in the air lands, 32767 = none
        constexpr uint32_t kBreakState = 0x003E7A08u;  // *(gp - 31080): per side breakaway flags, timers, +4 a state
        constexpr uint32_t kBallPtr = 0x003E7574u;     // *(gp - 32252): the ball object
        constexpr uint32_t kBallOwner = 0x00591E4Cu;   // u8: the id on the ball, 0 = none
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kGoalDir = 0x00CB5386u;     // u16[2] by side: the direction of the goal to attack [I]
        constexpr uint32_t kCarryCounter = 0x00CB5382u; // u8: a counter of the carrier (0x957640) [?]
        constexpr uint32_t kCarryFlag = 0x00CB5392u, kCarryFlag2 = 0x00CB538Au, kCarryFlag3 = 0x00CB53BFu; // u8[2] by side [?]
        constexpr uint32_t kRecords = 0x0058E5B0u;     // the player records, id * 0x240
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u, kPointDir = 0x00CB5324u; // the target point
        constexpr uint32_t kLineX = 0x00591E90u;       // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kKeeperHolds = 0x00591F14u; // u8: != 0 = a keeper holds the ball
        // the ball object
        constexpr uint32_t kBallAction = 0x84u;        // u16: 7 / 2 = a pass under way [I]
        constexpr uint32_t kBallDir = 0x58u;           // u16: the ball's direction of travel
        // the player record's fields
        constexpr uint32_t kSubStep = 0x1DEu, kChaseTimer = 0x20Eu, kChaseMode = 0x20Fu, kChaseStep = 0x210u;
        constexpr uint32_t kClass = 0x16u, kHeading = 0x118u, kButtons = 0xB0u, kChannelSet = 0x201u;
        constexpr uint32_t kSettleTime = 0x110u;       // u32: compared with 0x400000 [?]
        constexpr uint32_t kDistSq = 0x158u;           // u32[id]: the squared distance to each player [I]
        constexpr uint32_t kDirTo = 0x128u;            // u16[id]: the direction to each player [I]

        // the functions they call
        constexpr uint32_t fnEndDecision = 0xC6A440u;  // the decision ends: free the team task, pick the rest decision
        constexpr uint32_t fnClearMarked = 0x90BA30u;  // (p): +0x1D5 = 0 (stop marking)
        constexpr uint32_t fnCloseDown = 0xC5EAB0u;    // (p): the dispatcher's close-down test (still true = go on)
        constexpr uint32_t fnPlayInOwnHalf = 0x98F7E0u; // (p): the play (ball and reference point) in p's half
        constexpr uint32_t fnHeadingDistance = 0x9B3070u; // (a, b): the u16 angle between two headings, leaf
        constexpr uint32_t fnOpponentTouched = 0xA09950u; // the last touch 0x591E19 is not on p's side
        constexpr uint32_t fnChaseBall = 0x970590u;    // (p): the ball-chasing core of decision 37
        constexpr uint32_t fnTurnToward = 0x9B32D0u;   // (target, current, step): current turned toward target, leaf
        constexpr uint32_t fnLeadX = 0xBBB990u, fnLeadZ = 0xBBB9C0u; // (angle, r): r * sin/cos(angle) >> 12, leaf
        constexpr uint32_t fnLerpTenths = 0x983610u;   // f0 = lerp(f12, f13, f14 / 10), f14 clamped to 0..10
        constexpr uint32_t fnRunTo = 0x9842D0u;        // (p, x, z): run there
        // decision 12
        constexpr uint32_t fnCarryStart = 0x961710u;   // (p, 0): the first tick's set-up [?]
        constexpr uint32_t fnCarryReset = 0x953060u;   // (255, side) [?]
        constexpr uint32_t fnBreakTest = 0x98F9B0u;    // (p, +0x120): 0 = the side's break flag is set [?]
        constexpr uint32_t fnActionRun = 0x944A50u;    // (p): the action state machine's run step
        constexpr uint32_t fnFreeDir = 0x951980u;      // (p): the direction to steer (free 45 degree sectors) [I]
        constexpr uint32_t fnSteer = 0x96D0A0u;        // (p, dir, 0): steer the dribble that way (+0xB0) [I]
        constexpr uint32_t fnOnOrReceiving = 0x967560u; // (p): on the ball or in a receiving class (2/11/14/19/25/27)
        constexpr uint32_t fnCarryTick = 0x957640u;    // (p): the carrier's tick (0xCB5382 ...) [?]
        constexpr uint32_t fnNotReceiving = 0x997EB0u; // (p): != 0 = not a receiver of the loose ball [?]
        constexpr uint32_t fnRestricted = 0xC050E0u;   // (p, 3 / 4): != 0 = no turning toward goal [?]
        constexpr uint32_t fnDribbleLevel = 0x962BC0u; // (p): a level 0..5 (CPU level 0x591BBC, squad abilities) [?]
        constexpr uint32_t fnRescale = 0x288670u;      // (v, base)
        constexpr uint32_t fnSpaceAround = 0x9909D0u;  // (p, range): 0 = run the pressure tests [?]
        constexpr uint32_t fnPressure = 0x952420u;     // (p, dir, width, range): != 0 = opponents in that cone [I]
        constexpr uint32_t fnSpaceDir = 0x952910u;     // (p): a direction (u16) [?]
        constexpr uint32_t fnSpaceScore = 0x952A50u;   // (dir): the space score of a direction (u8, 99 and up = blocked) [I]
        constexpr uint32_t fnReceiveDir = 0xAA3740u;   // (p, goal dir, range): the heading to receive with [I]
        constexpr uint32_t fnOpenDir = 0x952760u;      // (p): an open direction [I]
        constexpr uint32_t fnHeading = 0x967760u;      // (p): his heading on the ball [I]
        // decision 7
        constexpr uint32_t fnDefensivePoint = 0x912530u; // (p, 0): the off-ball point without the ball (aipos)
        constexpr uint32_t fnOffBallPoint = 0x912D50u; // (p, 0): the off-ball point with the ball (aipos)
        constexpr uint32_t fnMarkFactor = 0x90B8B0u;   // (p, 1): 0 / 1 / 2, the keeper's opponents' settle factor [?]
        constexpr uint32_t fnSupportFactor = 0x90B990u; // (p): 0 / 1 / 2, the keeper's team's settle factor [?]

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, s0 = 16, s1 = 17, s2 = 18,
            spr = 29, ra = 31
        };
        struct Cpu
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void fbits(int r, uint32_t bits) { std::memcpy(&c->f[r], &bits, 4); }
            uint32_t bits(int r) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[r], 4);
                return b;
            }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
        };
        // div by 23 (the id -> record slot of 0x591E4F), as the original leaves HI/LO
        uint32_t div23(R5900Context *c, uint32_t v)
        {
            c->lo = uint64_t(int64_t(int32_t(v) / 23));
            c->hi = uint64_t(int64_t(int32_t(v) % 23));
            return uint32_t(int32_t(v) % 23);
        }

#define PES6_CALL(target, site)                                                                                        \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return Result::Resumed;                                                                                    \
    } while (0)
#define PES6_BACK(branchPc, head)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return Result::Resumed;                                                                                    \
    } while (0)

        // =============================================================================================================
        // 0x98B5B0 Pes6AiBhv_CloseDown (decision 41; a0 = the player)
        //   The side's second man closes the ball down in support of the first man. Every tick: the chase state is
        //   reset on the first tick (+0x20E/+0x20F/+0x210), the chase cooldown +0x20E counts down, marking stops.
        //   Sub-step 1: the decision ends when the dispatcher's close-down test 0xC5EAB0 fails, when he is no longer
        //     his side's second man, when he has become the first man, or when his team has won the ball (unless the
        //     last touch was the other side's, 0xA09950); in break state 10 with the play in his half and his heading
        //     within 12288 of the ball's direction those end tests are skipped. A pass under way (ball action 7 or 2):
        //     sub-step 2. Else the chase core (0x970590); then, when he is in class 7 (not on an action), he takes a
        //     spot: near the first man (squared distance below 1024^2) 1024 from him, in the first man's direction to
        //     him turned toward his own heading by at most 45 degrees; otherwise 2048 ahead of the ball along his
        //     heading; and runs there.
        //   Sub-step 2 (a pass): shadow the first man from behind: x = his x - 2560 x goal direction (|x| <= 9241),
        //     z = the ball z (or the landing point pulled 5/10 toward his own z) pulled 1/10 toward the middle, kept 1024
        //     from the first man's z; run there; back to sub-step 1 when the pass is over.
        enum ClosePath : int
        {
            D_FirstTick, D_Timer, D_Sub1, D_Sub2, D_OtherStep, D_NoCloseDown, D_NotSecond, D_Break10, D_BreakOwnHalf,
            D_BreakFacing, D_TeamHasBall, D_OpponentTouched, D_FirstMan, D_PassStarts, D_Chase, D_NotClass7,
            D_NoFirstMan, D_Near, D_Far, D_PassNoFirstMan, D_PassClampX, D_PassLanding, D_PassBallZ, D_PassApart,
            D_PassGoesOn, D_PassOver, D_Count
        };
        const char *const kCloseNames[D_Count] = {
            "firstTick", "timer", "sub1", "sub2", "otherStep", "noCloseDown", "notSecond", "break10", "breakOwnHalf",
            "breakFacing", "teamHasBall", "opponentTouched", "firstMan", "passStarts", "chase", "notClass7",
            "noFirstMan", "near", "far", "passNoFirstMan", "passClampX", "passLanding", "passBallZ", "passApart",
            "passGoesOn", "passOver"};
        uint64_t g_closeHits[D_Count];
        const Coverage g_closeCov{"0x98B5B0 Pes6AiBhv_CloseDown", kCloseNames, g_closeHits, D_Count};
        Result closeDown(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::CloseDownTuning &T = ai::closeDownTuning();
            const uint32_t sp = g.sp() - 80u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 80u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_closeHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 64));
                R.fbits(20, g.read<uint32_t>(sp + 0));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 80u);
                c->branch_pc = 0x0098BAF4u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // the record of the side's first man (0x591E4F + 2 * side; 255 = nobody -> record 1), into s0;
            // footprint of both copies (sub-step 2 uses v1/v0/a0/a1, sub-step 1 a0/v1/v0)
            auto firstManIndex = [&](bool &nobody) {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                const uint8_t first = g.read<uint8_t>(kSidePairs + 2u * side);
                R.s32(v0, 255u); // footprint
                nobody = first == 255u;
                if (nobody)
                    return 1u;
                R.s32(v0, 23u); // footprint
                return div23(c, first);
            };
            auto firstManLoads = [&]() {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.s32(a0, 2u * side); // footprint
                R.ze32(v1, g.read<uint8_t>(kSidePairs + 2u * side));
            };
            auto endDecision = [&](uint32_t site) -> Result {
                R.u64(a0, R(s1));
                PES6_CALL(fnEndDecision, site);
                return finish();
            };

            // footprint: the prologue (frame of 80: ra, s0-s2 as quadwords, f20)
            R.s32(spr, sp);
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, R(a0));
            g.write<uint32_t>(sp + 0, R.bits(20));
            const int16_t dirS = g.read<int16_t>(p + 0x14u); // the goal direction, +-1
            {
                const uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.s32(v1, uint32_t(int32_t(dirS))); // footprint
                R.ze32(v0, step);
                R.fbits(0, uint32_t(int32_t(dirS)));
                c->f[20] = FPU_CVT_S_W(int32_t(dirS));
                if (step == 0u)
                {
                    hit(D_FirstTick);
                    R.s32(v0, 1u); // footprint
                    g.write<uint8_t>(p + kSubStep, 1);
                    g.write<uint8_t>(p + kChaseMode, 0);
                    g.write<uint8_t>(p + kChaseStep, 0);
                    g.write<uint8_t>(p + kChaseTimer, 0);
                    PES6_BACK(0x0098B894u, 0x0098B5E0u);
                }
            }
            // ---- every tick: the chase cooldown counts down, marking stops
            {
                const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
                R.ze32(v0, timer); // footprint
                if (timer != 0u)
                {
                    hit(D_Timer);
                    R.s32(v0, timer - 1u); // footprint
                    g.write<uint8_t>(p + kChaseTimer, uint8_t(timer - 1u));
                }
            }
            R.u64(a0, R(s1));
            PES6_CALL(fnClearMarked, 0x0098B89Cu);
            const uint8_t step = g.read<uint8_t>(p + kSubStep);
            R.ze32(a0, step); // footprint
            R.s32(v1, 2u);
            if (step == 2u)
            {
                // ================= sub-step 2: a pass under way, shadow the first man from behind
                hit(D_Sub2);
                PES6_BACK(0x0098B8ACu, 0x0098B6C8u);
                firstManLoads();
                bool nobody;
                const uint32_t idx = firstManIndex(nobody);
                if (nobody)
                    hit(D_PassNoFirstMan);
                R.s32(v1, idx); // footprint
                R.s32(v0, idx * 9u);
                R.s32(a0, kRecords);
                R.s32(a1, idx * 576u);
                R.s32(v1, 0x45200000u);
                const uint32_t first = kRecords + idx * 0x240u;
                R.s32(s0, first);
                R.s32(v0, 0x00CB0000u);
                // x: behind the first man (toward his own goal), at most 9241 from the middle
                c->f[0] = g.read<float>(first + 0xE0u);
                R.fbits(1, 0u);
                c->f[2] = T.passBehind;
                FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[0]));
                c->f[2] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[20]));
                g.write<float>(kPointX, c->f[2]);
                c->f[3] = FPU_ABS_S(c->f[2]);
                R.s32(v0, 0x46106400u); // footprint
                c->f[0] = T.passMaxX;
                const bool inside = FPU_C_OLE_S(c->f[3], c->f[0]);
                R.fcc(inside);
                if (!inside)
                {
                    hit(D_PassClampX);
                    const bool neg = FPU_C_OLT_S(c->f[2], c->f[1]);
                    R.fcc(neg);
                    const int32_t sign = neg ? -1 : 1;
                    R.fbits(0, uint32_t(sign)); // footprint
                    c->f[1] = FPU_CVT_S_W(sign);
                    R.s32(v1, 0x46106400u);
                    R.s32(v0, 0x00CB0000u);
                    c->f[0] = T.passMaxX;
                    c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                    g.write<float>(kPointX, c->f[0]);
                }
                // z: the ball z, or the landing point pulled toward his own z
                const int32_t landX = g.read<int32_t>(kBallLandX);
                R.s32(v1, 32767u); // footprint
                R.s32(v0, uint32_t(landX));
                if (landX != 32767)
                {
                    hit(D_PassLanding);
                    R.s32(v0, 0x00590000u); // footprint
                    R.s32(v1, 0x40A00000u);
                    R.fbits(0, g.read<uint32_t>(kBallLandZ));
                    c->f[13] = g.read<float>(p + 0xE8u);
                    c->f[14] = T.landingPull;
                    c->f[12] = FPU_CVT_S_W(int32_t(R.bits(0)));
                    PES6_CALL(fnLerpTenths, 0x0098BACCu);
                    R.s32(v0, 0x00CB0000u); // footprint
                    g.write<float>(kPointZ, c->f[0]);
                    PES6_BACK(0x0098BAD8u, 0x0098B7C0u);
                }
                else
                {
                    hit(D_PassBallZ);
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    R.s32(v1, ball); // footprint
                    R.s32(v0, 0x00CB0000u);
                    c->f[0] = g.read<float>(ball + 0x18u);
                    g.write<float>(kPointZ, c->f[0]);
                }
                // ... pulled toward the middle (label 0x98B7C0)
                R.s32(v0, 0x3F800000u); // footprint
                c->f[14] = T.centrePull;
                R.fbits(13, 0u);
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[12] = g.read<float>(kPointZ);
                PES6_CALL(fnLerpTenths, 0x0098B7D0u);
                c->f[2] = g.read<float>(first + 0xE8u);
                R.s32(v0, 0x00CB0000u); // footprint
                g.write<float>(kPointZ, c->f[0]);
                // ... and kept apart (in z) from the first man
                c->f[1] = FPU_SUB_S(c->f[0], c->f[2]);
                c->f[3] = FPU_ABS_S(c->f[1]);
                R.s32(v0, 0x44800000u); // footprint
                R.fbits(0, 0x44800000u);
                const bool close = FPU_C_OLT_S(c->f[3], FPU_CVT_S_W(T.zApart));
                R.fcc(close);
                if (close)
                {
                    hit(D_PassApart);
                    R.fbits(0, 0u); // footprint
                    const bool below = FPU_C_OLT_S(c->f[1], c->f[0]);
                    R.fcc(below);
                    const int32_t sign = below ? -1 : 1;
                    R.s32(v0, uint32_t(sign)); // footprint
                    const int32_t apart = sign * T.zApart;
                    R.s32(v1, uint32_t(apart));
                    R.fbits(0, uint32_t(apart));
                    R.s32(v0, 0x00CB0000u);
                    c->f[0] = FPU_CVT_S_W(apart);
                    c->f[0] = FPU_ADD_S(c->f[2], c->f[0]);
                    g.write<float>(kPointZ, c->f[0]);
                }
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[12] = g.read<float>(kPointX);
                c->f[13] = g.read<float>(kPointZ);
                R.u64(a0, R(s1));
                PES6_CALL(fnRunTo, 0x0098B84Cu);
                // back to sub-step 1 when the pass is over
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                R.s32(a0, ball); // footprint
                R.s32(v1, 7u);
                R.ze32(a0, action);
                if (action != 7u)
                {
                    R.s32(v1, 2u); // footprint
                    if (action != 2u)
                    {
                        hit(D_PassOver);
                        R.s32(v1, 1u); // footprint
                        g.write<uint8_t>(p + kSubStep, 1);
                        return finish();
                    }
                }
                hit(D_PassGoesOn);
                return finish();
            }
            R.s32(v1, 1u); // footprint
            if (step != 1u)
            {
                hit(D_OtherStep);
                PES6_BACK(0x0098B8C0u, 0x0098B87Cu);
                return finish();
            }
            // ================= sub-step 1: close down
            hit(D_Sub1);
            PES6_BACK(0x0098B8B8u, 0x0098B5F8u);
            R.u64(a0, R(s1));
            PES6_CALL(fnCloseDown, 0x0098B5F8u);
            if (R(v0) == 0u)
            {
                hit(D_NoCloseDown);
                return endDecision(0x0098B8C8u);
            }
            const uint8_t side = g.read<uint8_t>(p + 0x13u), id = g.read<uint8_t>(p + 0x00u);
            {
                const uint8_t second = g.read<uint8_t>(kSidePairs + 1u + 2u * side);
                R.s32(v1, kSidePairs + 1u + 2u * side); // footprint
                R.ze32(a1, id);
                R.s32(a0, 2u * side);
                R.ze32(v1, second);
                if (id != second)
                {
                    hit(D_NotSecond);
                    return endDecision(0x0098B8D8u);
                }
            }
            // the end tests, skipped in break state 10 when the play is in his half and he faces the ball's way
            bool ends; // (v1 at label 0x98B68C)
            bool tests = true;
            {
                const uint32_t bs = g.read<uint32_t>(kBreakState);
                const uint32_t state = g.read<uint32_t>(bs + 4u);
                R.s32(a0, state); // footprint
                R.s32(v1, 10u);
                if (state == 10u)
                {
                    hit(D_Break10);
                    R.u64(a0, R(s1));
                    PES6_CALL(fnPlayInOwnHalf, 0x0098B8E8u);
                    if (R(v0) == 0u)
                        PES6_BACK(0x0098B8F0u, 0x0098B640u);
                    else
                    {
                        hit(D_BreakOwnHalf);
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        R.s32(v0, ball); // footprint
                        R.ze32(a1, g.read<uint16_t>(ball + kBallDir));
                        R.ze32(a0, g.read<uint16_t>(p + kHeading));
                        PES6_CALL(fnHeadingDistance, 0x0098B900u);
                        R.u64(v1, R(v0) & 0xFFFFu);
                        const bool facing = int64_t(R(v1)) < int64_t(T.facingBelow);
                        R.u64(at, facing ? 1u : 0u);
                        if (!facing)
                            PES6_BACK(0x0098B910u, 0x0098B640u);
                        else
                        {
                            hit(D_BreakFacing);
                            tests = false;
                            R.u64(v1, 0u);
                            PES6_BACK(0x0098B918u, 0x0098B68Cu);
                        }
                    }
                }
            }
            ends = false;
            if (tests)
            {
                // his team has won the ball (unless the last touch was the other side's): the decision ends
                bool firstManTest = true;
                const uint8_t team = g.read<uint8_t>(p + 0x12u);
                const uint8_t wb = g.read<uint8_t>(kWithoutBall + team);
                R.ze32(a0, team); // footprint
                R.s32(v1, kWithoutBall + team);
                R.ze32(v1, wb);
                if (wb == 0u)
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(fnOpponentTouched, 0x0098B920u);
                    if (R(v0) != 0u)
                    {
                        hit(D_OpponentTouched);
                        PES6_BACK(0x0098B928u, 0x0098B65Cu);
                    }
                    else
                    {
                        hit(D_TeamHasBall);
                        firstManTest = false;
                        ends = true;
                        R.u64(v1, 1u);
                        PES6_BACK(0x0098B930u, 0x0098B68Cu);
                    }
                }
                if (firstManTest)
                {
                    // he has become the first man: the decision ends
                    const uint8_t first = g.read<uint8_t>(kSidePairs + 2u * side);
                    R.s32(v1, kSidePairs + 2u * side); // footprint
                    R.ze32(a1, id);
                    R.s32(a0, 2u * side);
                    R.ze32(v1, first);
                    ends = id == first;
                    R.u64(v1, ends ? 1u : 0u);
                }
            }
            if (ends)
            {
                hit(D_FirstMan);
                return endDecision(0x0098B938u);
            }
            {
                // a pass under way: sub-step 2 (from the next tick)
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + kBallAction);
                R.s32(a0, ball); // footprint
                R.s32(v1, 7u);
                R.ze32(a0, action);
                if (action != 7u)
                    R.s32(v1, 2u); // footprint
                if (action == 7u || action == 2u)
                {
                    hit(D_PassStarts);
                    R.s32(v1, 2u); // footprint
                    g.write<uint8_t>(p + kSubStep, 2);
                    return finish();
                }
            }
            // ---- the chase, then (in class 7) the cover spot
            hit(D_Chase);
            R.u64(a0, R(s1));
            PES6_CALL(fnChaseBall, 0x0098B94Cu);
            {
                const uint8_t cls = g.read<uint8_t>(p + kClass);
                R.ze32(a0, cls); // footprint
                R.s32(v1, 7u);
                if (cls != 7u)
                {
                    hit(D_NotClass7);
                    return finish();
                }
            }
            firstManLoads();
            bool nobody;
            const uint32_t idx = firstManIndex(nobody);
            if (nobody)
                hit(D_NoFirstMan);
            R.s32(a0, idx); // footprint (mfhi a0 / li a0, 1)
            R.s32(v1, idx * 9u);
            R.s32(v0, kRecords);
            R.s32(v1, idx * 576u);
            R.s32(at, 0x00100000u);
            const uint32_t first = kRecords + idx * 0x240u;
            R.s32(s0, first);
            const uint8_t firstId = g.read<uint8_t>(first + 0x00u);
            const uint32_t distSq = g.read<uint32_t>(p + kDistSq + 4u * firstId);
            R.s32(v0, distSq); // footprint
            const bool near = uint64_t(R(v0)) < uint64_t(int64_t(int32_t(T.nearSquared)));
            R.u64(at, near ? 1u : 0u);
            if (near)
            {
                // beside the first man: his direction to him, turned toward his own heading by at most 45 degrees
                hit(D_Near);
                R.s32(v0, 2u * id + first); // footprint
                R.ze32(a0, g.read<uint16_t>(p + kHeading));
                R.ze32(a1, g.read<uint16_t>(first + kDirTo + 2u * id));
                R.s32(a2, T.coverTurn);
                PES6_CALL(fnTurnToward, 0x0098B9ECu);
                R.u64(s2, R(v0) & 0xFFFFu);
                R.s32(a1, uint32_t(T.coverDistance));
                R.u64(a0, R(s2));
                PES6_CALL(fnLeadX, 0x0098B9FCu);
                R.fbits(1, R.u32(v0));
                R.s32(v1, 0x00CB0000u); // footprint
                c->f[0] = g.read<float>(first + 0xE0u);
                R.u64(a0, R(s2));
                c->f[1] = FPU_CVT_S_W(int32_t(R.bits(1)));
                R.s32(a1, uint32_t(T.coverDistance));
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
                PES6_CALL(fnLeadZ, 0x0098BA20u);
                R.fbits(1, R.u32(v0));
                c->f[0] = g.read<float>(first + 0xE8u);
                c->f[1] = FPU_CVT_S_W(int32_t(R.bits(1)));
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointZ, c->f[0]);
            }
            else
            {
                // ahead of the ball along his heading
                hit(D_Far);
                R.ze32(s0, g.read<uint16_t>(p + kHeading));
                R.s32(a1, uint32_t(T.ballLead));
                R.u64(a0, R(s0));
                PES6_CALL(fnLeadX, 0x0098BA4Cu);
                R.fbits(0, R.u32(v0));
                uint32_t ball = g.read<uint32_t>(kBallPtr);
                R.s32(v1, ball); // footprint
                R.u64(a0, R(s0));
                R.s32(a1, uint32_t(T.ballLead));
                c->f[1] = FPU_CVT_S_W(int32_t(R.bits(0)));
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[0] = g.read<float>(ball + 0x10u);
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
                PES6_CALL(fnLeadZ, 0x0098BA74u);
                R.fbits(0, R.u32(v0));
                ball = g.read<uint32_t>(kBallPtr);
                R.s32(v1, ball); // footprint
                c->f[1] = FPU_CVT_S_W(int32_t(R.bits(0)));
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[0] = g.read<float>(ball + 0x18u);
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointZ, c->f[0]);
            }
            R.s32(v0, 0x00CB0000u); // footprint
            c->f[12] = g.read<float>(kPointX);
            c->f[13] = g.read<float>(kPointZ);
            R.u64(a0, R(s1));
            PES6_CALL(fnRunTo, 0x0098BAA8u);
            PES6_BACK(0x0098BAB0u, 0x0098B87Cu);
            return finish();
        }
        // =============================================================================================================
        // 0xC661A0 Pes6AiBhv_CarryBall (decision 12; a0 = the player)
        //   On the ball, the movement (the pass/shot choice runs elsewhere, 0xC23AA0): marking stops, channel 3 off
        //   (+0x201 = 4), 0xCB5392[side] = 0. The first tick (sub-step 0; any sub-step but 1 the same): 0x961710 (p, 0),
        //   the marking scratch +0x1E8..+0x1F0 cleared, 0xCB538A[side] = 0, 0x953060 (255, side), sub-step 1, the side's
        //   break flag = !0x98F9B0 (p, +0x120), 0xCB53BF[side] = 0, 0x944A50 (p), then a first steer toward the free
        //   direction 0x951980 (0x96D0A0 (p, dir, 0)); and on to sub-step 1 in the same tick.
        //   Sub-step 1: the decision ends when he is no longer on the ball or receiving it (0x967560). 0x957640 (p).
        //   "Receiving" = the ball loose (0x591E4C = 0) and 0x997EB0 false. "May turn toward goal" unless any of:
        //   0xC050E0 (p, 3), 0xC050E0 (p, 4), 0x962BC0 (p) < 2, 0x962BC0 = 2 with the squad +0x72 skill below 80,
        //   0x9909D0 (p, 0x100000) false and all three pressure tests 0x952420 (p, goal dir, 4096 / 8192 / 16384,
        //   0x310000 / 0x1E4000 / 0x100000) true, button 0x800 held (+0xB0), or 0xCB5382 >= 4 with no space ahead
        //   (0x952A50 (0x952910 (p)) = 0). Then:
        //     receiving and may turn: the heading 0xAA3740 (p, goal dir, 0x100000), or 0x952760 (p) when its space score
        //       0x952A50 is 99 or more; steered (0x96D0A0) when 6145 or more away from the goal direction;
        //     on the ball (0x591E4C = him) and may turn: his heading 0x967760 (p) against the goal direction d:
        //       12288 <= d <= 20480 -> turned toward goal by 45 degrees (0x9B32D0, 8192), steered when its score is
        //       below 99; 20480 < d < 28672 -> turned by 90 degrees (16384), steered when its score is below the
        //       straight goal direction's; nearer the goal direction or turned away: nothing.
        //   Ends with +0x201 = 4.
        enum CarryPath : int
        {
            B_FirstTick, B_OtherStep, B_OffBall, B_Loose, B_Receiving, B_Restrict3, B_Restrict4, B_LowLevel, B_Skill,
            B_SkillLow, B_Pressure, B_Press1Clear, B_Press2Clear, B_Press3Clear, B_Pressed, B_Button, B_Counter,
            B_CounterSpace, B_CounterNoSpace, B_Receive, B_ReceiveBlocked, B_ReceiveSteer, B_ReceiveStraight,
            B_NotOwner, B_NoTurn, B_Straight, B_Turn45, B_Turn45Steer, B_Turn90, B_Turn90Steer, B_Behind, B_Count
        };
        const char *const kCarryNames[B_Count] = {
            "firstTick", "otherStep", "offBall", "loose", "receiving", "restrict3", "restrict4", "lowLevel", "skill",
            "skillLow", "pressure", "press1Clear", "press2Clear", "press3Clear", "pressed", "button", "counter",
            "counterSpace", "counterNoSpace", "receive", "receiveBlocked", "receiveSteer", "receiveStraight",
            "notOwner", "noTurn", "straight", "turn45", "turn45Steer", "turn90", "turn90Steer", "behind"};
        uint64_t g_carryHits[B_Count];
        const Coverage g_carryCov{"0xC661A0 Pes6AiBhv_CarryBall", kCarryNames, g_carryHits, B_Count};
        Result carryBall(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::CarryTuning &T = ai::carryTuning();
            const uint32_t sp = g.sp() - 64u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 64u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_carryHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 64u);
                c->branch_pc = 0x00C666B8u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // the goal direction 0xCB5386[side], as the original loads it (v1 = 2 * side, v0 = its address)
            auto goalDir = [&]() -> uint16_t {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.s32(v1, 2u * side); // footprint
                R.s32(v0, kGoalDir + 2u * side);
                return g.read<uint16_t>(kGoalDir + 2u * side);
            };
            auto steer = [&](uint32_t site) -> Result {
                R.u64(a1, R(s1));
                R.u64(a0, R(s0));
                R.u64(a2, 0u);
                PES6_CALL(fnSteer, site);
                return Result::Done;
            };
            auto endTick = [&]() -> Result {
                // label 0xC6651C
                R.s32(v1, 4u); // footprint
                g.write<uint8_t>(p + kChannelSet, 4);
                return finish();
            };

            // footprint: the prologue (frame of 64: ra, s0-s2 as quadwords)
            R.s32(spr, sp);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            R.u64(s0, R(a0));
            PES6_CALL(fnClearMarked, 0x00C661B4u);
            {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.s32(v0, 4u); // footprint
                g.write<uint8_t>(p + kChannelSet, 4);
                R.ze32(a0, side);
                R.s32(v1, kCarryFlag + side);
                g.write<uint8_t>(kCarryFlag + side, 0);
                R.s32(v0, 1u);
            }
            const uint8_t step = g.read<uint8_t>(p + kSubStep);
            R.ze32(v1, step); // footprint
            if (step != 1u)
            {
                // ---- the first tick: reset, the side's break flag, a first steer toward free space
                hit(step == 0u ? B_FirstTick : B_OtherStep);
                R.u64(a0, R(s0));
                R.u64(a1, 0u);
                PES6_CALL(fnCarryStart, 0x00C66530u);
                g.write<uint32_t>(p + 0x1E8u, 0);
                g.write<uint32_t>(p + 0x1ECu, 0);
                g.write<uint32_t>(p + 0x1F0u, 0);
                {
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    R.s32(v0, 1u); // footprint
                    R.ze32(a1, side);
                    R.s32(a0, 255u);
                    R.s32(v1, kCarryFlag2 + side);
                    g.write<uint8_t>(kCarryFlag2 + side, 0);
                    g.write<uint8_t>(p + kSubStep, 1);
                }
                PES6_CALL(fnCarryReset, 0x00C66560u);
                R.ze32(a1, g.read<uint16_t>(p + 0x120u));
                R.u64(a0, R(s0));
                PES6_CALL(fnBreakTest, 0x00C6656Cu);
                R.u64(v0, R(v0) & 0xFFu);
                {
                    const bool clear = R(v0) != 0u;
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    const uint32_t bs = g.read<uint32_t>(kBreakState);
                    R.ze32(v1, side); // footprint
                    if (!clear)
                        R.s32(a0, 1u);
                    R.s32(v0, bs + side);
                    g.write<uint8_t>(bs + side, clear ? 0u : 1u);
                }
                {
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    R.ze32(v1, side); // footprint
                    R.s32(v0, kCarryFlag3 + side);
                    R.u64(a0, R(s0));
                    g.write<uint8_t>(kCarryFlag3 + side, 0);
                }
                PES6_CALL(fnActionRun, 0x00C665B8u);
                R.u64(a0, R(s0));
                PES6_CALL(fnFreeDir, 0x00C665C0u);
                R.u64(a1, R(v0));
                R.u64(a0, R(s0));
                R.u64(a2, 0u);
                PES6_CALL(fnSteer, 0x00C665D0u);
                PES6_BACK(0x00C665D8u, 0x00C661F8u);
            }
            // ================= sub-step 1
            R.u64(a0, R(s0));
            PES6_CALL(fnOnOrReceiving, 0x00C661F8u);
            if (R(v0) == 0u)
            {
                hit(B_OffBall);
                R.u64(a0, R(s0));
                PES6_CALL(fnEndDecision, 0x00C6669Cu);
                PES6_BACK(0x00C666A4u, 0x00C66524u);
                return finish();
            }
            R.u64(a0, R(s0));
            PES6_CALL(fnCarryTick, 0x00C66208u);
            // receiving: the ball loose and 0x997EB0 false (s2); may turn toward goal (s1)
            {
                const uint8_t owner = g.read<uint8_t>(kBallOwner);
                R.u64(s2, 0u);
                R.ze32(v0, owner); // footprint
                R.u64(s1, 1u);
                if (owner == 0u)
                {
                    hit(B_Loose);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnNotReceiving, 0x00C66224u);
                    if (R(v0) == 0u)
                    {
                        hit(B_Receiving);
                        R.u64(s2, R(s1));
                    }
                }
            }
            R.u64(a0, R(s0));
            R.s32(a1, 3u);
            PES6_CALL(fnRestricted, 0x00C6623Cu);
            if (R(v0) != 0u)
            {
                hit(B_Restrict3);
                R.u64(s1, 0u);
            }
            R.u64(a0, R(s0));
            R.s32(a1, 4u);
            PES6_CALL(fnRestricted, 0x00C66254u);
            if (R(v0) != 0u)
            {
                hit(B_Restrict4);
                R.u64(s1, 0u);
            }
            R.u64(a0, R(s0));
            PES6_CALL(fnDribbleLevel, 0x00C66268u);
            {
                const bool low = int64_t(R(v0)) < int64_t(T.restrictLevel);
                R.u64(at, low ? 1u : 0u); // footprint
                if (low)
                {
                    hit(B_LowLevel);
                    R.u64(s1, 0u);
                }
            }
            R.u64(a0, R(s0));
            PES6_CALL(fnDribbleLevel, 0x00C66280u);
            R.s32(v1, 2u); // footprint
            if (R(v0) == uint64_t(T.skillLevel))
            {
                hit(B_Skill);
                const uint8_t team = g.read<uint8_t>(p + 0x12u), slot = g.read<uint8_t>(p + 0x11u);
                const uint32_t teamBase = kSquads + team * kSquadTeamStride;
                const uint8_t skill = g.read<uint8_t>(teamBase + slot * kSquadPlayerStride + 0x72u);
                R.s32(a2, team * 105u); // footprint
                R.s32(v1, teamBase);
                R.s32(a1, 40u);
                R.ze32(v0, skill);
                R.u64(a0, skill & 0x7Fu);
                PES6_CALL(fnRescale, 0x00C662DCu);
                const bool weak = int64_t(R(v0)) < int64_t(T.skillBelow);
                R.u64(at, weak ? 1u : 0u); // footprint
                if (weak)
                {
                    hit(B_SkillLow);
                    R.u64(s1, 0u);
                }
            }
            R.u64(a0, R(s0));
            R.s32(a1, T.spaceRange);
            PES6_CALL(fnSpaceAround, 0x00C662F8u);
            R.u64(v1, R(v0) & 0xFFu);
            if (R(v1) == 0u)
            {
                // the three pressure tests toward goal: all true -> pressed
                hit(B_Pressure);
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.ze32(v1, side); // footprint
                const uint16_t dir1 = goalDir();
                R.u64(a0, R(s0));
                R.s32(a2, T.pressWidth[0]);
                R.ze32(a1, dir1);
                R.s32(a3, T.pressRange[0]);
                PES6_CALL(fnPressure, 0x00C665FCu);
                if (R(v0) == 0u)
                {
                    hit(B_Press1Clear);
                    PES6_BACK(0x00C66604u, 0x00C6630Cu);
                }
                else
                {
                    const uint16_t dir2 = goalDir();
                    R.s32(v1, kGoalDir); // footprint
                    R.s32(a3, T.pressRange[1]);
                    R.u64(a0, R(s0));
                    R.ze32(a1, dir2);
                    R.s32(a2, T.pressWidth[1]);
                    PES6_CALL(fnPressure, 0x00C66630u);
                    if (R(v0) == 0u)
                    {
                        hit(B_Press2Clear);
                        PES6_BACK(0x00C66638u, 0x00C6630Cu);
                    }
                    else
                    {
                        const uint16_t dir3 = goalDir();
                        R.u64(a0, R(s0));
                        R.s32(a2, T.pressWidth[2]);
                        R.ze32(a1, dir3);
                        R.s32(a3, T.pressRange[2]);
                        PES6_CALL(fnPressure, 0x00C66660u);
                        if (R(v0) == 0u)
                        {
                            hit(B_Press3Clear);
                            PES6_BACK(0x00C66668u, 0x00C6630Cu);
                        }
                        else
                        {
                            hit(B_Pressed);
                            R.u64(s1, 0u);
                            PES6_BACK(0x00C66670u, 0x00C6630Cu);
                        }
                    }
                }
            }
            // (label 0xC6630C) button 0x800 held
            {
                const uint32_t buttons = g.read<uint32_t>(p + kButtons);
                R.s32(v1, buttons); // footprint
                R.u64(v1, R(v1) & 0x800u);
                if (R(v1) != 0u)
                {
                    hit(B_Button);
                    R.u64(s1, 0u);
                }
            }
            {
                const uint8_t counter = g.read<uint8_t>(kCarryCounter);
                R.ze32(v1, counter); // footprint
                const bool early = int64_t(counter) < int64_t(T.counterFrom);
                R.u64(at, early ? 1u : 0u);
                if (!early)
                {
                    // from the counter on: only with space ahead
                    hit(B_Counter);
                    R.ze32(a1, g.read<uint16_t>(p + 0x2Au));
                    R.u64(a0, R(s0));
                    PES6_CALL(fnSpaceDir, 0x00C66678u);
                    R.u64(a0, R(v0) & 0xFFFFu);
                    PES6_CALL(fnSpaceScore, 0x00C66680u);
                    R.u64(v1, R(v0) & 0xFFu);
                    if (int32_t(R.u32(v1)) > 0)
                    {
                        hit(B_CounterSpace);
                        PES6_BACK(0x00C6668Cu, 0x00C66334u);
                    }
                    else
                    {
                        hit(B_CounterNoSpace);
                        R.u64(s1, 0u);
                        PES6_BACK(0x00C66694u, 0x00C66334u);
                    }
                }
            }
            // ---- (label 0xC66334) the heading
            if (R(s2) != 0u && R(s1) != 0u)
            {
                // receiving a loose ball
                hit(B_Receive);
                const uint16_t dir = goalDir();
                R.u64(a0, R(s0));
                R.ze32(a1, dir);
                R.s32(a2, T.receiveRange);
                PES6_CALL(fnReceiveDir, 0x00C66360u);
                R.u64(s1, R(v0) & 0xFFFFu);
                R.u64(a0, R(s1));
                PES6_CALL(fnSpaceScore, 0x00C6636Cu);
                R.u64(v0, R(v0) & 0xFFu);
                R.u64(v0, int64_t(R(v0)) < int64_t(T.blockedFrom) ? 1u : 0u);
                if (R(v0) == 0u)
                {
                    hit(B_ReceiveBlocked);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnOpenDir, 0x00C66384u);
                    R.u64(s1, R(v0) & 0xFFFFu);
                }
                const uint16_t dir2 = goalDir();
                R.ze32(a1, dir2);
                R.u64(a0, R(s1));
                PES6_CALL(fnHeadingDistance, 0x00C663A8u);
                R.u64(v1, R(v0) & 0xFFFFu);
                const bool near = int64_t(R(v1)) < int64_t(T.receiveTurn);
                R.u64(at, near ? 1u : 0u);
                if (near)
                {
                    hit(B_ReceiveStraight);
                    return endTick();
                }
                hit(B_ReceiveSteer);
                if (steer(0x00C663C8u) == Result::Resumed)
                    return Result::Resumed;
                return endTick();
            }
            {
                const uint8_t id = g.read<uint8_t>(p + 0x00u), owner = g.read<uint8_t>(kBallOwner);
                R.ze32(a0, id); // footprint
                R.ze32(v1, owner);
                if (owner != id)
                {
                    hit(B_NotOwner);
                    return endTick();
                }
            }
            if (R(s1) == 0u)
            {
                hit(B_NoTurn);
                return endTick();
            }
            R.u64(a0, R(s0));
            PES6_CALL(fnHeading, 0x00C663F4u);
            {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.ze32(v1, side); // footprint
                R.u64(s1, R(v0) & 0xFFFFu);
            }
            {
                const uint16_t dir = goalDir();
                R.ze32(a1, dir);
                R.u64(a0, R(s1));
            }
            PES6_CALL(fnHeadingDistance, 0x00C66418u);
            R.u64(a0, R(v0) & 0xFFFFu);
            const int64_t d = int64_t(R(a0));
            R.u64(v1, d < int64_t(T.turn45From) ? 1u : 0u);
            if (R(v1) == 0u)
            {
                const bool band45 = d < int64_t(T.turn45To) + 1;
                R.u64(at, band45 ? 1u : 0u); // footprint
                if (band45)
                {
                    // turned toward goal by 45 degrees, steered when there is space
                    hit(B_Turn45);
                    const uint16_t dir = goalDir();
                    R.u64(a1, R(s1));
                    R.ze32(a0, dir);
                    R.s32(a2, T.turn45Step);
                    PES6_CALL(fnTurnToward, 0x00C66458u);
                    R.u64(s1, R(v0) & 0xFFFFu);
                    R.u64(a0, R(s1));
                    PES6_CALL(fnSpaceScore, 0x00C66464u);
                    R.u64(v1, R(v0) & 0xFFu);
                    const bool open = int64_t(R(v1)) < int64_t(T.blockedFrom);
                    R.u64(at, open ? 1u : 0u);
                    if (open)
                    {
                        hit(B_Turn45Steer);
                        if (steer(0x00C66484u) == Result::Resumed)
                            return Result::Resumed;
                    }
                    return endTick();
                }
            }
            // (label 0xC66494)
            R.u64(v1, d < int64_t(T.turn45To) ? 1u : 0u);
            if (R(v1) != 0u)
            {
                hit(B_Straight);
                return endTick();
            }
            {
                const bool band90 = d < int64_t(T.turn90To);
                R.u64(at, band90 ? 1u : 0u); // footprint
                if (!band90)
                {
                    hit(B_Behind);
                    return endTick();
                }
            }
            // turned toward goal by 90 degrees, steered when freer than straight at goal
            hit(B_Turn90);
            {
                const uint16_t dir = goalDir();
                R.u64(a1, R(s1));
                R.ze32(a0, dir);
                R.s32(a2, T.turn90Step);
            }
            PES6_CALL(fnTurnToward, 0x00C664C8u);
            {
                const uint8_t side = g.read<uint8_t>(p + 0x13u);
                R.ze32(v1, side); // footprint
                R.u64(s1, R(v0) & 0xFFFFu);
                const uint16_t dir = goalDir();
                R.ze32(a0, dir);
            }
            PES6_CALL(fnSpaceScore, 0x00C664E8u);
            R.u64(s2, R(v0) & 0xFFu);
            R.u64(a0, R(s1));
            PES6_CALL(fnSpaceScore, 0x00C664F4u);
            R.u64(v1, R(v0) & 0xFFu);
            {
                const bool freer = int64_t(R(v1)) < int64_t(R(s2));
                R.u64(at, freer ? 1u : 0u); // footprint
                if (freer)
                {
                    hit(B_Turn90Steer);
                    if (steer(0x00C66514u) == Result::Resumed)
                        return Result::Resumed;
                }
            }
            return endTick();
        }
        // =============================================================================================================
        // 0xC65990 Pes6AiBhv_KeeperHoldsShape (decision 7; a0 = the player)
        //   The keeper holds the ball (0x591F14): every outfield player takes a shape for the distribution. First tick:
        //   sub-step 2 for the keeper's opponents, 4 for his team. The man on the ball (0x591E4C) or in class 11 goes
        //   to sub-step 6 at once. Sub-step 6: the decision ends (0xC6A440) and he runs to +0x6C/+0x70.
        //   Sub-steps 2/3 (the keeper's opponents): the defensive point (0x912530); defenders (role < 10) 4096 deeper;
        //     the others x pulled 1/10 toward their own offside line 0x591E90[side], then 2048 deeper; z * 8 / 10.
        //   Sub-steps 4/5 (the keeper's team): the off-ball point (0x912D50); the non-defenders 2048 higher, but never
        //     closer than 512 to the opponents' offside line.
        //   "Settled" (3 / 5): |x - +0x6C| < 2048 x a factor: opponents 0x90B8B0 (p, 1): 2 -> 2, 0 -> 0, else 1 (roles
        //     below 8: 0); team 0x90B990 (p): 2 -> 1, 0 -> 4, else 2 (roles from 29: 0); not when +0x110 is below
        //     0x400000, 0x90B8B0 (p, 1) = 0 / 0x90B990 (p) = 2, or |z - point z| > 4364.5. When the keeper no longer
        //     holds the ball: sub-step 6 (the end, next tick). Then run to the point (0x9842D0).
        enum KeeperPath : int
        {
            K_FirstDefend, K_FirstAttack, K_OnBall, K_Class11, K_End, K_OtherStep, K_Defend, K_DefDrop, K_DefLine,
            K_DefM2, K_DefM1, K_DefM0, K_DefLowRole, K_DefSettled, K_DefTimer, K_DefNotReady, K_DefWide,
            K_DefRelease, K_Attack, K_AttPush, K_AttOffside, K_AttM2, K_AttM1, K_AttM0, K_AttHighRole,
            K_AttSettled, K_AttTimer, K_AttBusy, K_AttWide, K_AttRelease, K_Count
        };
        const char *const kKeeperNames[K_Count] = {
            "firstDefend", "firstAttack", "onBall", "class11", "end", "otherStep", "defend", "defDrop", "defLine",
            "defM2", "defM1", "defM0", "defLowRole", "defSettled", "defTimer", "defNotReady", "defWide",
            "defRelease", "attack", "attPush", "attOffside", "attM2", "attM1", "attM0", "attHighRole",
            "attSettled", "attTimer", "attBusy", "attWide", "attRelease"};
        uint64_t g_keeperHits[K_Count];
        const Coverage g_keeperCov{"0xC65990 Pes6AiBhv_KeeperHoldsShape", kKeeperNames, g_keeperHits, K_Count};
        Result keeperHoldsShape(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::KeeperShapeTuning &T = ai::keeperShapeTuning();
            const uint32_t sp = g.sp() - 32u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 32u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_keeperHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 32u);
                c->branch_pc = 0x00C65E40u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto setStep = [&](uint8_t s) {
                R.s32(v0, s); // footprint
                g.write<uint8_t>(p + kSubStep, s);
            };
            // |x - +0x6C| < settleUnit x factor (labels 0xC65B04 / 0xC65C6C); factor in register r
            auto settled = [&](int r) {
                c->f[1] = g.read<float>(p + 0xE0u);
                c->f[0] = g.read<float>(p + 0x6Cu);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[2] = FPU_ABS_S(c->f[0]);
                R.s32(v0, 0x45000000u); // footprint
                R.fbits(0, R.u32(r));
                c->f[1] = T.settleUnit;
                c->f[0] = FPU_CVT_S_W(int32_t(R.u32(r)));
                c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                const bool near = FPU_C_OLT_S(c->f[2], c->f[0]);
                R.fcc(near);
                return near;
            };
            auto timeShort = [&]() {
                const uint32_t t = g.read<uint32_t>(p + kSettleTime);
                R.s32(v1, t); // footprint
                R.s32(v0, 0x00400000u);
                const bool shortT = R(v1) < uint64_t(int64_t(int32_t(T.settleTime)));
                R.u64(v0, shortT ? 1u : 0u);
                return shortT;
            };
            auto zWide = [&]() {
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[1] = g.read<float>(p + 0xE8u);
                c->f[0] = g.read<float>(kPointZ);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.s32(v0, 0x45886400u); // footprint
                c->f[0] = T.settleZ;
                const bool inside = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(inside);
                return !inside;
            };
            auto stillHolds = [&]() {
                const uint8_t holds = g.read<uint8_t>(kKeeperHolds);
                R.ze32(v0, holds); // footprint
                return holds != 0u;
            };

            // footprint: the prologue (frame of 32: ra, s0)
            R.s32(spr, sp);
            g.write64(sp + 16, g.reg64(ra));
            g.write128(sp + 0, g.reg128(s0));
            {
                const uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.ze32(v0, step); // footprint
                R.u64(s0, R(a0));
                if (step == 0u)
                {
                    // first tick: 2 for the keeper's opponents, 4 for his team
                    const uint8_t team = g.read<uint8_t>(p + 0x12u);
                    const uint8_t wb = g.read<uint8_t>(kWithoutBall + team);
                    R.ze32(v1, team); // footprint
                    R.ze32(v0, wb);
                    hit(wb != 0u ? K_FirstDefend : K_FirstAttack);
                    setStep(wb != 0u ? 2u : 4u);
                }
            }
            {
                // the man on the ball (or in class 11): the end at once
                const uint8_t id = g.read<uint8_t>(p + 0x00u), owner = g.read<uint8_t>(kBallOwner);
                R.ze32(v1, id); // footprint
                R.ze32(v0, owner);
                bool toEnd = id == owner;
                if (toEnd)
                    hit(K_OnBall);
                else
                {
                    const uint8_t cls = g.read<uint8_t>(p + kClass);
                    R.ze32(v1, cls); // footprint
                    R.s32(v0, 11u);
                    toEnd = cls == 11u;
                    if (toEnd)
                        hit(K_Class11);
                }
                if (toEnd)
                {
                    setStep(6);
                    PES6_BACK(0x00C65D68u, 0x00C659F8u);
                }
            }
            // ---- by sub-step (label 0xC659F8)
            const uint8_t step = g.read<uint8_t>(p + kSubStep);
            R.ze32(v1, step); // footprint
            R.s32(v0, 6u);
            if (step == 6u)
            {
                hit(K_End);
                R.u64(a0, R(s0));
                PES6_CALL(fnEndDecision, 0x00C65D44u);
                c->f[12] = g.read<float>(p + 0x6Cu);
                c->f[13] = g.read<float>(p + 0x70u);
                R.u64(a0, R(s0));
                PES6_CALL(fnRunTo, 0x00C65D54u);
                return finish();
            }
            R.s32(v0, 5u); // footprint
            bool attack = step == 5u;
            if (!attack)
            {
                R.s32(v0, 4u); // footprint
                attack = step == 4u;
            }
            bool defend = false;
            if (!attack)
            {
                R.s32(v0, 3u); // footprint
                defend = step == 3u;
                if (!defend)
                {
                    R.s32(v0, 2u); // footprint
                    defend = step == 2u;
                }
            }
            if (defend)
            {
                // ================= the keeper's opponents: the defensive point, deeper and narrower
                hit(K_Defend);
                R.u64(a0, R(s0));
                R.u64(a1, 0u);
                PES6_CALL(fnDefensivePoint, 0x00C65A44u);
                const uint8_t role = g.read<uint8_t>(p + 0x10u);
                R.ze32(v0, role); // footprint
                R.u64(at, role < 10u ? 1u : 0u);
                if (role < T.defenderRole)
                {
                    hit(K_DefDrop);
                    R.s32(v1, 0x00CB0000u); // footprint
                    R.s32(v0, 0x00CB0000u);
                    c->f[3] = T.dropDeep;
                    c->f[2] = g.read<float>(kPointDir);
                    c->f[1] = g.read<float>(kPointX);
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                    c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                    g.write<float>(kPointX, c->f[0]);
                }
                else
                {
                    hit(K_DefLine);
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    R.s32(a0, kLineX); // footprint
                    R.ze32(a1, side);
                    c->f[12] = g.read<float>(kPointX);
                    R.s32(v1, 0x3F800000u);
                    c->f[14] = T.linePull;
                    R.s32(v0, kLineX + 4u * side);
                    c->f[13] = g.read<float>(kLineX + 4u * side);
                    PES6_CALL(fnLerpTenths, 0x00C65D94u);
                    R.s32(v1, 0x00CB0000u); // footprint
                    c->f[2] = g.read<float>(kPointDir);
                    R.fbits(1, 0u);
                    c->f[3] = T.lineBack;
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[1], c->f[0]));
                    R.s32(v0, 0x00CB0000u); // footprint
                    c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x00C65DBCu, 0x00C65A88u);
                }
                // (label 0xC65A88) narrower: z * 8 / 10
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[1] = g.read<float>(kPointZ);
                R.u64(a0, R(s0));
                c->f[2] = T.zNarrowMul;
                R.s32(a1, 1u);
                R.s32(v1, 0x41200000u); // footprint
                c->f[0] = T.zNarrowDiv;
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                g.write<float>(kPointZ, c->f[0]);
                PES6_CALL(fnMarkFactor, 0x00C65AC0u);
                R.u64(v1, R(v0) & 0xFFu);
                const uint8_t r = uint8_t(R(v1));
                R.s32(a0, 2u); // footprint
                if (r == 2u)
                    hit(K_DefM2);
                else
                {
                    // (0x90B8B0 returns 0..2: the original's "else 1" for other values is the same as 1)
                    R.s32(v0, 1u); // footprint
                    if (r == 0u)
                    {
                        hit(K_DefM0);
                        R.u64(a0, 0u);
                    }
                    else
                    {
                        hit(K_DefM1);
                        R.s32(a0, 1u);
                    }
                }
                {
                    const uint8_t role2 = g.read<uint8_t>(p + 0x10u);
                    R.ze32(v0, role2); // footprint
                    R.u64(at, role2 < 8u ? 1u : 0u);
                    if (role2 < 8u)
                    {
                        hit(K_DefLowRole);
                        R.u64(a0, 0u);
                    }
                }
                const bool near = settled(a0);
                if (near)
                    hit(K_DefSettled);
                setStep(near ? 3u : 2u);
                if (timeShort())
                {
                    hit(K_DefTimer);
                    setStep(2);
                    PES6_BACK(0x00C65DC4u, 0x00C65B5Cu);
                }
                R.u64(a0, R(s0));
                R.s32(a1, 1u);
                PES6_CALL(fnMarkFactor, 0x00C65B60u);
                R.u64(v0, R(v0) & 0xFFu);
                if (R(v0) == 0u)
                {
                    hit(K_DefNotReady);
                    setStep(2);
                    PES6_BACK(0x00C65DCCu, 0x00C65B74u);
                }
                if (zWide())
                {
                    hit(K_DefWide);
                    setStep(2);
                    PES6_BACK(0x00C65DD4u, 0x00C65BA4u);
                }
                if (!stillHolds())
                {
                    hit(K_DefRelease);
                    setStep(6);
                }
            }
            else if (attack)
            {
                // ================= the keeper's team: the off-ball point, higher, onside
                hit(K_Attack);
                R.u64(a0, R(s0));
                R.u64(a1, 0u);
                PES6_CALL(fnOffBallPoint, 0x00C65BC4u);
                const uint8_t role = g.read<uint8_t>(p + 0x10u);
                R.ze32(v0, role); // footprint
                R.u64(at, role < 10u ? 1u : 0u);
                if (!(role < T.defenderRole))
                {
                    hit(K_AttPush);
                    R.s32(v1, 0x00CB0000u); // footprint
                    R.s32(v0, 0x00CB0000u);
                    c->f[3] = T.pushUp;
                    c->f[2] = g.read<float>(kPointDir);
                    c->f[1] = g.read<float>(kPointX);
                    R.fbits(0, 0u);
                    FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                    g.write<float>(kPointX, c->f[0]);
                    PES6_BACK(0x00C65E00u, 0x00C65BDCu);
                }
                // (label 0xC65BDC) never closer than 512 to the opponents' offside line
                {
                    const uint8_t side = g.read<uint8_t>(p + 0x13u);
                    c->f[4] = g.read<float>(kPointDir);
                    R.s32(v1, 0x44000000u); // footprint
                    R.ze32(a1, side);
                    R.s32(a0, kLineX);
                    c->f[1] = T.offsideMargin;
                    c->f[0] = g.read<float>(kPointX);
                    R.s32(v0, kLineX + 4u * (side ^ 1u));
                    c->f[3] = g.read<float>(kLineX + 4u * (side ^ 1u));
                    c->f[2] = FPU_MUL_S(c->f[0], c->f[4]);
                    c->f[0] = FPU_MUL_S(c->f[3], c->f[4]);
                    c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                    const bool onside = FPU_C_OLE_S(c->f[2], c->f[0]);
                    R.fcc(onside);
                    if (!onside)
                    {
                        hit(K_AttOffside);
                        R.fbits(0, 0u);
                        R.s32(v0, 0x00CB0000u); // footprint
                        FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[3]));
                        c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[4]));
                        g.write<float>(kPointX, c->f[0]);
                        PES6_BACK(0x00C65E18u, 0x00C65C28u);
                    }
                }
                R.u64(a0, R(s0));
                PES6_CALL(fnSupportFactor, 0x00C65C28u);
                R.u64(v1, R(v0) & 0xFFu);
                {
                    const uint8_t r = uint8_t(R(v1));
                    R.s32(v0, 2u); // footprint
                    if (r == 2u)
                    {
                        hit(K_AttM2);
                        R.s32(v1, 1u);
                    }
                    else
                    {
                        // (0x90B990 returns 0..2: the original's "else 2" for other values is the same as 1)
                        R.s32(v0, 1u); // footprint
                        if (r == 0u)
                        {
                            hit(K_AttM0);
                            R.s32(v1, 4u);
                        }
                        else
                        {
                            hit(K_AttM1);
                            R.s32(v1, 2u);
                        }
                    }
                }
                {
                    const uint8_t role2 = g.read<uint8_t>(p + 0x10u);
                    R.u64(v0, role2 < 29u ? 1u : 0u); // footprint
                    if (!(role2 < 29u))
                    {
                        hit(K_AttHighRole);
                        R.u64(v1, 0u);
                    }
                }
                const bool near = settled(v1);
                if (near)
                    hit(K_AttSettled);
                setStep(near ? 5u : 4u);
                if (timeShort())
                {
                    hit(K_AttTimer);
                    setStep(4);
                    PES6_BACK(0x00C65E20u, 0x00C65CC4u);
                }
                R.u64(a0, R(s0));
                PES6_CALL(fnSupportFactor, 0x00C65CC4u);
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(v0, 2u); // footprint
                if (R(v1) == 2u)
                {
                    hit(K_AttBusy);
                    setStep(4);
                    PES6_BACK(0x00C65E28u, 0x00C65CDCu);
                }
                if (zWide())
                {
                    hit(K_AttWide);
                    setStep(4);
                    PES6_BACK(0x00C65E30u, 0x00C65D0Cu);
                }
                if (!stillHolds())
                {
                    hit(K_AttRelease);
                    setStep(6);
                }
            }
            else
                hit(K_OtherStep);
            // ---- (label 0xC65D24) run to the point
            R.s32(v0, 0x00CB0000u); // footprint
            c->f[12] = g.read<float>(kPointX);
            c->f[13] = g.read<float>(kPointZ);
            R.u64(a0, R(s0));
            PES6_CALL(fnRunTo, 0x00C65D34u);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiBehaviour2Rewrites()
    {
        struct Def
        {
            const char *name;
            uint32_t addr;
            RewriteFn fn;
        };
        const Def defs[] = {
            {"Pes6AiBhv_CloseDown", 0x0098B5B0u, &closeDown},
            {"Pes6AiBhv_CarryBall", 0x00C661A0u, &carryBall},
            {"Pes6AiBhv_KeeperHoldsShape", 0x00C65990u, &keeperHoldsShape},
        };
        for (const Def &d : defs)
        {
            Rewrite r{d.name, "aibhv", d.addr, d.fn, false, 4000000, 200000, 1024, 0, {}};
            r.image = "game";
            r.wholeRam = true;
            add(r);
        }
    }
}
