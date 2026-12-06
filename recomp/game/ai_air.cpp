// The original AI's man-marking spot and header chase, rewritten readable (docs/GAME_AI.md §13, docs/REWRITE.md §30),
// group aibhv (part of the "Classic AI, deciphered" variant PES6_REWRITE=aiclassic):
//   0x90BD80  Pes6AiMark_GoalSideSpot  (the spot of a man-marker, called by 0x912460 Pes6AiMark_Spot; training_free)
//   0x970F70  Pes6AiBhv_ChaseAir       (the header / aerial-duel state machine of the ball chase 0x970590; game)
//
// How it is written: as ai_chase.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint (with the registers live at its target), the frame and the
// callee-saved registers are the original's at every call. The callees include leaf functions (0x983550, 0x983610,
// 0x9835C0, 0x2AE670, 0xBDBB60), so every scratch register the original writes is mirrored ("footprint" lines, no
// game logic).
#include "ai_air.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        GoalSideTuning g_goalSide;
        AirChaseTuning g_airChase;
    }
    GoalSideTuning &goalSideTuning() { return g_goalSide; }
    AirChaseTuning &airChaseTuning() { return g_airChase; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kSidePairs = 0x00591E4Fu;   // u8[2][2]: per side the first man to the ball, then the next
        constexpr uint32_t kSideLineX = 0x00591E90u;   // float[2] by side: the side's offside line x
        constexpr uint32_t kLineHeight = 0x00CB530Eu;  // s16[2] by side: the defending line height (0x906220)
        constexpr uint32_t kCarrierSpace = 0x00CB5397u; // u8: 0x905600, the carrier has room ahead
        constexpr uint32_t kBreakPtr = 0x003E7A08u;    // *(gp - 31080): per side breakaway flags [0..1]
        constexpr uint32_t kBallPtr = 0x003E7574u;     // *(gp - 32252): the ball object (+0x10 x, +0x18 z)
        constexpr uint32_t kTicks16 = 0x005926ECu;     // u8: ticks(16) (the frames -> ticks table 0x5926DC)
        constexpr uint32_t kTeamTactics = 0x005A2185u; // u8 per team (stride 360): 0/1/2 the line keeping [?]
        constexpr uint32_t kRecords = 0x0058E5B0u;     // the player records, id * 0x240
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u; // the positioning output
        // the player record
        constexpr uint32_t kId = 0x00u, kTeam = 0x12u, kSide = 0x13u, kDir = 0x14u, kClass = 0x16u, kSpeed = 0x1Cu;
        constexpr uint32_t kHeading = 0x26u, kTarget = 0x48u, kSpeedStat = 0x58u, kPace = 0x5Cu;
        constexpr uint32_t kAimX = 0x6Cu, kAimZ = 0x70u, kPosX = 0xE0u, kPosZ = 0xE8u, kVelX = 0xF0u, kVelZ = 0xF8u;
        constexpr uint32_t kStamp = 0x110u;            // u32 [?]: the man's below the marker's: a dead-ball lead
        constexpr uint32_t kBearings = 0x128u;         // u16[23]: the direction to each id
        constexpr uint32_t kMarkDistance = 0x1D2u, kThreat = 0x1D4u, kDecision = 0x1DDu, kSubStep = 0x1DEu;
        constexpr uint32_t kMarkedMan = 0x1E8u;

        // the functions they call
        constexpr uint32_t fnInPlay = 0xA07B40u;       // the ball in play
        constexpr uint32_t fnClampNear = 0x983550u;    // (f12 a, f13 b, f14 step): a, kept within step of b, leaf
        constexpr uint32_t fnBlend10 = 0x983610u;      // (f12 a, f13 b, f14 w): (a (10 - w) + b w) / 10, leaf
        constexpr uint32_t fnBlend100 = 0x9835C0u;     // (f12 a, f13 b, f14 w): (a (100 - w) + b w) / 100, leaf
        constexpr uint32_t fnBoxSide = 0xBDBB60u;      // (f12 x, f13 z): sign(x) inside a penalty box, else 0, leaf
        constexpr uint32_t fnPhaseOf = 0x98ED30u;      // (id): MatchPlayer::teamPhase
        constexpr uint32_t fnIsRunner = 0x9047D0u;     // (p): p is one of the runners 0xCB5301..03 (tasks 9-11)
        constexpr uint32_t fnHeadingDistance = 0x9B3070u; // (a, b): the u16 angle between two headings
        constexpr uint32_t fnTicks = 0x2AE670u;        // (n): frames -> ticks, leaf
        constexpr uint32_t fnSpotAdjust = 0x90BA60u;   // (marker, man): more touches of the spot x [?]
        constexpr uint32_t fnOpponentKeeper = 0xAFBA70u; // (id): the other team's first record (12 or 1)
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;      // (p): the player takes part

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20,
            spr = 29, ra = 31
        };
        uint32_t bitsOf(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }
        struct Cpu
        {
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void ze32(int r, uint32_t v) { SET_GPR_ZE32(c, r, v); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            void fbits(int r, uint32_t bits) { std::memcpy(&c->f[r], &bits, 4); }
            void fint(int r, int32_t v) { std::memcpy(&c->f[r], &v, 4); } // mtc1 of an integer
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            // a float constant built with lui (+ ori) in a GPR, then mtc1
            void fconst(int f, int r, float v)
            {
                s32(r, bitsOf(v));
                c->f[f] = v;
            }
        };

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
        // 0x90BD80 Pes6AiMark_GoalSideSpot (a0 = the marker, a1 = the man's record, a2 = the distance (unused: the
        // smoothed +0x1D2 is read), a3 = the team phase); out: the spot 0xCB531C/0xCB5320. dir = the marker's +0x14.
        //   The opponents' first man to the ball: x = blend10(his x, -13465 * dir, 2), z = his z, nothing else.
        //   x: x' = his x, or in play in class 7 his aim kept within speed/8 of him (0x983550). A man coming at goal
        //     (his aim behind him for the marker, or standing in the box he attacks, 0xBDBB60): x = (x + 3 x') / 4 - d
        //     * dir; else (x' + 7 x) / 8 - d * dir (d = +0x1D2). Running at goal (vx * dir < 0): + vx * (his +0x58 -
        //     the marker's +0x58) / 10 (not below 0). Decision 39 sub-step 6 ("in front"): (x' + 7 x) / 8 + 256 dir.
        //     |x| clamped to 12569 (team phase 4) or 12057, keeping the sign.
        //   By the man's threat +0x1D4 (16 when he is one of the runners 0xCB5301..03):
        //     16: x not deeper than the line height 0xCB530E; running at goal with his aim deeper than x: x =
        //       blend10(x, aim, 3); z = blend100((z + aim z) / 2, z / 2, 15 + |dz to the ball| / 256 (+20 breakaway,
        //       +50 ball beyond |x| 9241)): toward the middle;
        //     3 in play: z pulled to the centre by |z| / 16, then by |dz to the ball| / 8 when the ball is more than
        //       4364.5 away; phase 4: z = his z + 256 toward the ball; the marker turned away from him (> 20480):
        //       z = (marker z + his z) / 2; coming inside: + 32 vz, then halfway to his aim z (class 7) or his z; the
        //       marker in the channel (1576 < |z| < 5160, wider than the ball): blend10(z, 0, 1); the marker faster
        //       than 6400 - 12 x his +0x5C: z = his z;
        //     3 dead ball: z = his z, and when his +0x110 is below the marker's, + vz * ticks(16) + 128 toward the
        //       ball; phase 4 in sub-step 6: blend100(z, -ball z / 2, 8);
        //     else (1, 2, ...): z = his z + 32 vz, x = his x (his aim within 1024 when running at goal) - 256 dir;
        //       z = blend100(z, z / 2, 15 + |dz| / 768 (+20 without a breakaway)); running at goal: x + vx *
        //       ticks(48); without carrier space (0xCB5397) or breakaway: not deeper than the offside line + 256.
        //   Dead ball: |x| <= 12057, else -12057 dir. In play: 0x90BA60; a pass on its way to him (an opponent of the
        //   marker in class 5/6/8 targetting the marked man) or a breakaway: at least 768 goal-side of him; without a
        //   breakaway in phases 0-3, deeper than the offside line by the team's margin (64/384/1280 by 0x5A2185) and
        //   the marker more than 1024/1536/3072 from the ball in x: x = the offside line. The ball beyond |x| 12057:
        //   |x| <= (13081 + |ball x|) / 2, else -dir times it; otherwise |x| <= 12569 (phase 4, sign kept) or 12057
        //   (else -12057 dir).
        enum SpotPath : int
        {
            S_BallMan, S_AimClass7, S_AtGoal, S_InBox, S_Behind, S_Lead, S_LeadNone, S_InFront, S_ClampWide,
            S_ClampWideHit, S_ClampNarrow, S_ClampNarrowHit, S_Runner, S_RunnerLine, S_RunnerCut, S_RunnerBreak,
            S_RunnerWide, S_T3Play, S_T3Far, S_T3Phase4, S_T3Turned, S_T3Inward, S_T3InwardC7, S_T3Channel, S_T3Fast,
            S_T3Dead, S_T3DeadLead, S_T3InFront, S_Other, S_OtherRun, S_OtherBreak, S_OtherAhead, S_OtherLine,
            S_DeadClamp, S_InPlay, S_PassFound, S_PassNone, S_Break, S_PassGoalSide, S_LineKeep, S_LineSnap,
            S_DeepBall, S_DeepBallClamp, S_EndWide, S_EndWideHit, S_EndNarrow, S_EndNarrowHit, S_Count
        };
        const char *const kSpotNames[S_Count] = {
            "ballMan", "aimClass7", "atGoal", "inBox", "behind", "lead", "leadNone", "inFront", "clampWide",
            "clampWideHit", "clampNarrow", "clampNarrowHit", "runner", "runnerLine", "runnerCut", "runnerBreak",
            "runnerWide", "t3Play", "t3Far", "t3Phase4", "t3Turned", "t3Inward", "t3InwardC7", "t3Channel", "t3Fast",
            "t3Dead", "t3DeadLead", "t3InFront", "other", "otherRun", "otherBreak", "otherAhead", "otherLine",
            "deadClamp", "inPlay", "passFound", "passNone", "break", "passGoalSide", "lineKeep", "lineSnap",
            "deepBall", "deepBallClamp", "endWide", "endWideHit", "endNarrow", "endNarrowHit"};
        uint64_t g_spotHits[S_Count];
        const Coverage g_spotCov{"0x90BD80 Pes6AiMark_GoalSideSpot", kSpotNames, g_spotHits, S_Count};
        Result goalSideSpot(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::GoalSideTuning &T = ai::goalSideTuning();
            const uint32_t sp = g.sp() - 112u, p = g.reg(4), m = g.reg(5);
            if (!Guest::isPlainRam(sp, 112u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)) ||
                !Guest::isPlainRam(m, sizeof(game::MatchPlayer)))
                return Result::Declined;
            auto hit = [](int path) { ++g_spotHits[path]; };
            auto f32at = [&](uint32_t a) { return g.read<float>(a); };
            auto ball = [&]() { return g.read<uint32_t>(kBallPtr); };
            auto setX = [&](float x) { g.write<float>(kPointX, x); };
            auto setZ = [&](float z) { g.write<float>(kPointZ, z); };
            auto pointX = [&]() { return g.read<float>(kPointX); };
            auto pointZ = [&]() { return g.read<float>(kPointZ); };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 96));
                c->f[22] = g.read<float>(sp + 8);
                SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
                c->f[21] = g.read<float>(sp + 4);
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
                c->f[20] = g.read<float>(sp + 0);
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 112u);
                c->branch_pc = 0x0090CDE4u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            // |x| beyond the limit: limit with the sign of x (labels 0x90BF48 / 0x90BFBC / 0x90CD10)
            auto clampSigned = [&](float limit, int ra1, int ra2) -> bool {
                R.s32(ra1, kPointX & 0xFFFF0000u); // footprint
                c->f[1] = pointX();
                c->f[2] = FPU_ABS_S(c->f[1]);
                R.fconst(0, ra1, limit);
                const bool inside = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(inside);
                if (inside)
                    return false;
                R.fbits(0, 0u);
                const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(neg);
                R.s32(ra1, neg ? 0xFFFFFFFFu : 1u);
                R.fint(0, neg ? -1 : 1);
                c->f[1] = FPU_CVT_S_W(neg ? -1 : 1);
                R.s32(ra1, bitsOf(limit) & 0xFFFF0000u); // footprint (lui, then ori into the other register)
                R.s32(ra2, bitsOf(limit));
                R.s32(ra1, kPointX & 0xFFFF0000u);
                c->f[0] = limit;
                c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                setX(c->f[0]);
                return true;
            };
            // |x| beyond the limit: limit toward his own goal (-dir) (labels 0x90C7C4 / 0x90CD84)
            auto clampOwnGoal = [&](float limit) -> bool {
                R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                c->f[0] = FPU_ABS_S(pointX());
                R.fconst(1, v1, limit);
                const bool inside = FPU_C_OLE_S(c->f[0], c->f[1]);
                R.fcc(inside);
                if (inside)
                    return false;
                c->f[0] = FPU_NEG_S(c->f[22]);
                R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                setX(c->f[0]);
                return true;
            };
            // the other side's breakaway flag (*(gp - 31080))[side ^ 1]: side in rs, pointer in rp
            auto breakaway = [&](int rs, int rp, int rx, int rb) {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t ptr = g.read<uint32_t>(kBreakPtr);
                R.ze32(rs, side);
                R.s32(rp, ptr);
                R.u64(rx, side ^ 1u);
                R.s32(rp, ptr + (side ^ 1u));
                const uint8_t flag = g.read<uint8_t>(ptr + (side ^ 1u));
                R.ze32(rb, flag);
                return flag;
            };

            // footprint: the prologue (frame of 112: ra, s0-s4 as quadwords, f20-f22)
            R.s32(spr, sp);
            R.s32(v0, kSidePairs);
            g.write64(sp + 96, g.reg64(ra));
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            R.u64(s2, R(a0));
            g.write128(sp + 16, g.reg128(s0));
            R.u64(s1, R(a1));
            g.write<float>(sp + 8, c->f[22]);
            R.u64(s0, R(a3));
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
            const float dir = FPU_CVT_S_W(int32_t(g.read<int16_t>(p + kDir)));
            {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const int16_t dirInt = g.read<int16_t>(p + kDir);
                const uint8_t manId = g.read<uint8_t>(m + kId);
                const uint8_t otherFirst = g.read<uint8_t>(kSidePairs + ((side ^ 1u) << 1));
                R.s32(v1, (side ^ 1u) << 1); // footprint
                R.s32(a2, uint32_t(int32_t(dirInt)));
                R.ze32(a1, manId);
                R.fint(0, dirInt);
                R.ze32(v0, otherFirst);
                c->f[22] = dir;
                // ---- the opponents' first man to the ball: blended toward their goal line, his z
                if (manId == otherFirst)
                {
                    hit(S_BallMan);
                    R.s32(v1, bitsOf(T.ballManX)); // footprint
                    R.s32(v0, bitsOf(T.ballManBlend));
                    c->f[0] = T.ballManX;
                    c->f[12] = f32at(m + kPosX);
                    c->f[14] = T.ballManBlend;
                    c->f[13] = FPU_MUL_S(c->f[0], dir);
                    PES6_CALL(fnBlend10, 0x0090C81Cu);
                    R.s32(a0, kPointX & 0xFFFF0000u); // footprint
                    R.s32(v1, kPointX & 0xFFFF0000u);
                    setX(c->f[0]);
                    c->f[0] = f32at(m + kPosZ);
                    setZ(c->f[0]);
                    return finish();
                }
            }

            // ---- x': his position, or in play in class 7 his aim kept within speed/8 of him
            PES6_CALL(fnInPlay, 0x0090BDE4u);
            bool aimed = false;
            if (R(v0) != 0u)
            {
                const uint8_t cls = g.read<uint8_t>(m + kClass);
                R.ze32(v1, cls); // footprint
                R.s32(v0, 7u);
                aimed = cls == 7u;
            }
            if (aimed)
            {
                hit(S_AimClass7);
                const int32_t speed = g.read<int32_t>(m + kSpeed);
                R.s32(v1, uint32_t(speed)); // footprint
                R.s32(v0, uint32_t(speed / 8));
                R.fint(0, speed / 8);
                c->f[12] = f32at(m + kAimX);
                c->f[13] = f32at(m + kPosX);
                c->f[14] = FPU_CVT_S_W(speed / 8);
                PES6_CALL(fnClampNear, 0x0090C85Cu);
                c->f[20] = c->f[0];
                PES6_BACK(0x0090C864u, 0x0090BE10u);
            }
            else
                c->f[20] = f32at(m + kPosX);
            // ---- x: goal-side of him by the marking distance
            c->f[12] = f32at(m + kPosX);
            c->f[1] = f32at(m + kAimX);
            c->f[0] = FPU_MUL_S(c->f[12], dir);
            c->f[1] = FPU_MUL_S(c->f[1], dir);
            bool atGoal = FPU_C_OLT_S(c->f[1], c->f[0]); // his aim behind him: he runs at the marker's goal
            R.fcc(atGoal);
            if (atGoal)
                hit(S_AtGoal);
            else
            {
                const int16_t manDir = g.read<int16_t>(m + kDir);
                R.s32(s3, uint32_t(int32_t(manDir)));
                c->f[13] = f32at(m + kPosZ);
                PES6_CALL(fnBoxSide, 0x0090C870u);
                if (R(s3) == R(v0)) // in the box he attacks
                {
                    hit(S_InBox);
                    PES6_BACK(0x0090C878u, 0x0090BE2Cu);
                    atGoal = true;
                }
            }
            if (atGoal)
            {
                // (x + 3 x') / 4 - d * dir
                c->f[2] = f32at(m + kPosX);
                R.fconst(3, v0, T.atGoalAimShare);
                const int16_t d = g.read<int16_t>(p + kMarkDistance);
                R.s32(v1, uint32_t(int32_t(d)));
                R.fbits(1, 0u);
                R.fconst(0, v0, T.atGoalShares);
                c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[20]));
                c->f[0] = g.fdiv(c->f[2], c->f[0]);
                R.fint(4, d);
                c->f_acc = FPU_ADD_S(c->f[1], c->f[0]);
                c->f[4] = FPU_CVT_S_W(int32_t(d));
                c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[22]));
                setX(c->f[0]);
            }
            else
            {
                // (x' + 7 x) / 8 - d * dir
                hit(S_Behind);
                c->f[3] = f32at(m + kPosX);
                R.s32(v0, bitsOf(T.aimShare)); // footprint
                R.fbits(1, 0u);
                R.s32(v1, bitsOf(T.shares));
                c->f[2] = T.aimShare;
                const int16_t d = g.read<int16_t>(p + kMarkDistance);
                R.s32(a0, uint32_t(int32_t(d)));
                c->f_acc = FPU_ADD_S(c->f[1], c->f[20]);
                c->f[0] = T.shares;
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                c->f[0] = g.fdiv(c->f[2], c->f[0]);
                R.fint(4, d);
                c->f_acc = FPU_ADD_S(c->f[1], c->f[0]);
                c->f[0] = FPU_CVT_S_W(int32_t(d));
                c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[0], c->f[22]));
                setX(c->f[0]);
                PES6_BACK(0x0090C8BCu, 0x0090BE70u);
            }
            // ---- running at goal: ahead of him by vx * (his +0x58 - the marker's) / 10 (label 0x90BE70)
            c->f[3] = f32at(m + kVelX);
            R.fbits(0, 0u);
            c->f[1] = FPU_MUL_S(c->f[3], dir);
            {
                const bool running = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(running);
                if (running)
                {
                    const int32_t his = g.read<int32_t>(m + kSpeedStat), mine = g.read<int32_t>(p + kSpeedStat);
                    R.s32(a0, uint32_t(his)); // footprint
                    R.s32(v1, uint32_t(mine));
                    const int32_t diff = int32_t(uint32_t(his) - uint32_t(mine));
                    R.s32(v1, uint32_t(diff));
                    const int64_t prod = int64_t(int32_t(0x66666667)) * int64_t(diff);
                    c->lo = uint64_t(int64_t(int32_t(prod)));
                    c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
                    R.s32(v1, uint32_t(diff) >> 31);
                    int32_t lead = (int32_t(prod >> 32) >> 2) + int32_t(uint32_t(diff) >> 31); // diff / 10
                    R.s32(v0, uint32_t(lead));
                    if (lead < 0)
                    {
                        hit(S_LeadNone);
                        lead = 0;
                        R.u64(v0, 0u);
                        PES6_BACK(0x0090C8C4u, 0x0090BEBCu);
                    }
                    else
                        hit(S_Lead);
                    R.fint(0, lead);
                    c->f[2] = FPU_CVT_S_W(lead);
                    R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                    c->f[1] = pointX();
                    R.fbits(0, 0u);
                    c->f_acc = FPU_ADD_S(c->f[0], c->f[1]);
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
                    setX(c->f[0]);
                }
            }
            // ---- decision 39 sub-step 6: in front of him (label 0x90BEE8)
            {
                const uint8_t dec = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, dec); // footprint
                R.s32(v0, 39u);
                if (dec == 39u)
                {
                    const uint8_t sub = g.read<uint8_t>(p + kSubStep);
                    R.ze32(v1, sub); // footprint
                    R.s32(v0, 6u);
                    if (sub == 6u)
                    {
                        hit(S_InFront);
                        c->f[3] = f32at(m + kPosX);
                        R.fconst(4, v1, T.inFront);
                        R.s32(v0, bitsOf(T.aimShare)); // footprint
                        R.fbits(1, 0u);
                        R.s32(v1, bitsOf(T.shares));
                        c->f[2] = T.aimShare;
                        c->f_acc = FPU_ADD_S(c->f[1], c->f[20]);
                        c->f[0] = T.shares;
                        R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                        c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                        c->f[0] = g.fdiv(c->f[2], c->f[0]);
                        c->f_acc = FPU_ADD_S(c->f[1], c->f[0]);
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[4], c->f[22]));
                        setX(c->f[0]);
                    }
                }
            }
            // ---- |x| clamped, sign kept: 12569 in team phase 4, else 12057 (label 0x90C8CC)
            R.ze32(a0, g.read<uint8_t>(p + kId));
            PES6_CALL(fnPhaseOf, 0x0090C8CCu);
            R.u64(v1, R(v0) & 0xFFu);
            R.s32(v0, 4u);
            if (R(v1) != 4u)
            {
                PES6_BACK(0x0090C8DCu, 0x0090BFBCu);
                hit(clampSigned(T.clampNarrow, v0, v1) ? S_ClampNarrowHit : S_ClampNarrow);
            }
            else
            {
                PES6_BACK(0x0090C8E4u, 0x0090BF48u);
                hit(clampSigned(T.clampWide, v0, v1) ? S_ClampWideHit : S_ClampWide);
            }

            // ---- z, by the man's threat (label 0x90C02C)
            {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint8_t manId = g.read<uint8_t>(m + kId);
                R.ze32(v1, side); // footprint
                R.s32(v0, kSidePairs);
                R.ze32(a0, manId);
                R.s32(v1, (side ^ 1u) << 1);
                R.s32(v0, kSidePairs + ((side ^ 1u) << 1));
                const uint8_t otherFirst = g.read<uint8_t>(kSidePairs + ((side ^ 1u) << 1));
                R.ze32(v0, otherFirst);
                R.ze32(s3, g.read<uint8_t>(m + kThreat));
                if (manId == otherFirst)
                    R.s32(s3, 3u);
            }
            R.u64(a0, R(s1));
            PES6_CALL(fnIsRunner, 0x0090C058u);
            if (R(v0) != 0u)
                R.s32(s3, 16u);
            const uint64_t threat = R(s3);
            R.s32(v0, 1u); // footprint (the compares)
            if (threat != 1u)
            {
                R.s32(v0, 2u);
                if (threat != 2u)
                {
                    R.s32(v0, 3u);
                    if (threat != 3u)
                        R.s32(v0, 16u);
                }
            }
            if (threat == 16u)
            {
                // ---- a runner: not deeper than the line height; cut toward his aim; z toward the middle
                hit(S_Runner);
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                R.s32(v1, kPointX & 0xFFFF0000u);
                c->f[0] = pointX();
                const uint8_t side = g.read<uint8_t>(p + kSide);
                R.ze32(a0, side);
                R.s32(v1, kLineHeight);
                R.s32(v0, side << 1);
                R.s32(v0, kLineHeight + (side << 1));
                const int16_t line = g.read<int16_t>(kLineHeight + 2u * side);
                R.s32(v0, uint32_t(int32_t(line)));
                c->f[2] = FPU_MUL_S(c->f[0], dir);
                R.fint(0, line);
                c->f[1] = FPU_CVT_S_W(int32_t(line));
                c->f[0] = FPU_MUL_S(c->f[1], dir);
                const bool deeper = FPU_C_OLT_S(c->f[2], c->f[0]);
                R.fcc(deeper);
                if (deeper)
                {
                    hit(S_RunnerLine);
                    R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                    setX(c->f[1]);
                    PES6_BACK(0x0090C8F0u, 0x0090C0E4u);
                }
                c->f[0] = f32at(m + kVelX);
                R.fbits(1, 0u);
                c->f[0] = FPU_MUL_S(c->f[0], dir);
                bool cut = FPU_C_OLT_S(c->f[0], c->f[1]);
                R.fcc(cut);
                if (cut)
                {
                    c->f[13] = f32at(m + kAimX);
                    c->f[0] = f32at(m + kPosX);
                    c->f[0] = FPU_SUB_S(c->f[13], c->f[0]);
                    c->f[0] = FPU_MUL_S(c->f[22], c->f[0]);
                    cut = FPU_C_OLT_S(c->f[0], c->f[1]);
                    R.fcc(cut);
                    if (cut)
                    {
                        R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                        c->f[12] = pointX();
                        c->f[1] = FPU_MUL_S(c->f[13], dir);
                        c->f[0] = FPU_MUL_S(c->f[12], dir);
                        cut = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(cut);
                        if (cut)
                        {
                            hit(S_RunnerCut);
                            R.fconst(14, v0, 3.0f);
                            PES6_CALL(fnBlend10, 0x0090C140u);
                            R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                            setX(c->f[0]);
                        }
                    }
                }
                // z = blend100((z + aim z) / 2, z / 2, 15 + |dz| / 256 (+20 breakaway, +50 ball wide in x))
                const uint32_t b = ball();
                R.s32(a0, b);
                c->f[2] = f32at(m + kPosZ);
                c->f[0] = f32at(b + 0x18u);
                c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
                const int32_t dz = FPU_CVT_W_S(c->f[0]);
                R.fint(0, dz);
                int32_t ad = dz, q;
                R.s32(v1, uint32_t(ad));
                if (ad <= 0)
                    ad = int32_t(0u - uint32_t(ad));
                q = ad >> 8;
                if (ad < 0)
                    q = int32_t(uint32_t(ad) + 255u) >> 8;
                R.s32(v1, uint32_t(ad)); // footprint
                R.s32(v0, uint32_t(q));
                int32_t w = int32_t(uint32_t(q) + 15u);
                R.s32(a1, uint32_t(w));
                if (breakaway(v1, v0, v1, v0) != 0u)
                {
                    hit(S_RunnerBreak);
                    w = int32_t(uint32_t(w) + 20u);
                    R.s32(a1, uint32_t(w));
                }
                c->f[0] = f32at(b + 0x10u);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.fconst(0, v0, T.runnerBallX);
                const bool near = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(near);
                if (!near)
                {
                    hit(S_RunnerWide);
                    w = int32_t(uint32_t(w) + 50u);
                    R.s32(a1, uint32_t(w));
                }
                R.fint(1, w);
                R.fconst(0, v0, 2.0f);
                c->f[14] = FPU_CVT_S_W(w);
                c->f[1] = f32at(m + kAimZ);
                c->f[13] = g.fdiv(c->f[2], c->f[0]);
                c->f[1] = FPU_ADD_S(c->f[2], c->f[1]);
                c->f[12] = g.fdiv(c->f[1], c->f[0]);
                PES6_CALL(fnBlend100, 0x0090C210u);
                R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                setZ(c->f[0]);
            }
            else if (threat == 3u)
            {
                PES6_CALL(fnInPlay, 0x0090C224u);
                if (R(v0) != 0u)
                {
                    // ---- threat 3 in play: z toward the centre, by the ball, the marker's turn and pace
                    hit(S_T3Play);
                    c->f[0] = f32at(m + kPosZ);
                    R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                    setZ(c->f[0]);
                    c->f[0] = f32at(m + kPosZ);
                    {
                        int32_t az = FPU_CVT_W_S(c->f[0]), q;
                        R.fint(0, az);
                        if (az <= 0)
                            az = int32_t(0u - uint32_t(az));
                        q = az >> 4;
                        if (az < 0)
                            q = int32_t(uint32_t(az) + 15u) >> 4;
                        R.s32(v1, uint32_t(az)); // footprint
                        R.s32(v0, uint32_t(q));
                        R.fint(0, q);
                        R.fbits(12, 0u);
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        c->f[13] = pointZ();
                        c->f[14] = FPU_CVT_S_W(q);
                    }
                    PES6_CALL(fnClampNear, 0x0090C288u);
                    {
                        const uint32_t b = ball();
                        R.s32(v1, b); // footprint
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        setZ(c->f[0]);
                        c->f[1] = f32at(b + 0x18u);
                        c->f[1] = FPU_SUB_S(c->f[1], c->f[0]);
                        int32_t ad = FPU_CVT_W_S(c->f[1]);
                        R.fint(1, ad);
                        R.s32(v0, uint32_t(ad));
                        if (ad <= 0)
                        {
                            ad = int32_t(0u - uint32_t(ad));
                            R.s32(v0, uint32_t(ad));
                        }
                        R.fint(1, ad);
                        c->f[2] = FPU_CVT_S_W(ad);
                        R.fconst(1, v0, 4364.5f);
                        const bool close = FPU_C_OLE_S(c->f[2], c->f[1]);
                        R.fcc(close);
                        if (!close)
                        {
                            hit(S_T3Far);
                            R.fconst(1, v0, 8.0f);
                            R.fbits(12, 0u);
                            c->f[14] = g.fdiv(c->f[2], c->f[1]);
                            c->f[13] = c->f[0];
                            PES6_CALL(fnClampNear, 0x0090C914u);
                            R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                            setZ(c->f[0]);
                            PES6_BACK(0x0090C920u, 0x0090C2ECu);
                        }
                    }
                    R.ze32(a0, g.read<uint8_t>(p + kId));
                    PES6_CALL(fnPhaseOf, 0x0090C2ECu);
                    R.u64(v1, R(v0) & 0xFFu);
                    R.s32(v0, 4u);
                    if (R(v1) == 4u)
                    {
                        // phase 4: his z + 256 toward the ball
                        hit(S_T3Phase4);
                        const uint32_t b = ball();
                        R.s32(v0, b); // footprint
                        c->f[2] = f32at(m + kPosZ);
                        R.fbits(0, 0u);
                        c->f[1] = f32at(b + 0x18u);
                        c->f[1] = FPU_SUB_S(c->f[1], c->f[2]);
                        const bool neg = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(neg);
                        const int32_t step = (neg ? -1 : 1) * 256;
                        R.s32(v0, neg ? 0xFFFFFFFFu : 1u); // footprint
                        R.s32(v1, uint32_t(step));
                        R.fint(0, step);
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        c->f[0] = FPU_CVT_S_W(step);
                        c->f[0] = FPU_ADD_S(c->f[2], c->f[0]);
                        setZ(c->f[0]);
                    }
                    {
                        const uint8_t manId = g.read<uint8_t>(m + kId);
                        R.s32(v0, p + (uint32_t(manId) << 1)); // footprint
                        R.ze32(a0, g.read<uint16_t>(p + kBearings + (uint32_t(manId) << 1)));
                        R.ze32(a1, g.read<uint16_t>(p + kHeading));
                    }
                    PES6_CALL(fnHeadingDistance, 0x0090C358u);
                    R.u64(v0, R(v0) & 0xFFFFu);
                    R.u64(at, int64_t(R(v0)) < 20481 ? 1u : 0u);
                    if (R(at) == 0u)
                    {
                        // turned away from him: halfway between the two
                        hit(S_T3Turned);
                        c->f[2] = f32at(p + kPosZ);
                        R.fconst(0, v0, 2.0f);
                        c->f[1] = f32at(m + kPosZ);
                        R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                        c->f[1] = FPU_ADD_S(c->f[2], c->f[1]);
                        c->f[0] = g.fdiv(c->f[1], c->f[0]);
                        setZ(c->f[0]);
                        PES6_BACK(0x0090C94Cu, 0x0090C370u);
                    }
                    // coming inside (z and vz of opposite signs): + 32 vz, then halfway to his aim z / his z
                    c->f[1] = f32at(m + kPosZ);
                    R.fbits(0, 0u);
                    bool inward = false, general = true;
                    {
                        const bool left = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(left);
                        if (left)
                        {
                            c->f[3] = f32at(m + kVelZ);
                            const bool out = FPU_C_OLE_S(c->f[3], c->f[0]);
                            R.fcc(out);
                            if (!out)
                            {
                                PES6_BACK(0x0090C95Cu, 0x0090C3ACu);
                                inward = true;
                                general = false;
                            }
                            else
                                PES6_BACK(0x0090C964u, 0x0090C388u);
                        }
                    }
                    if (general)
                    {
                        R.fbits(0, 0u);
                        const bool notRight = FPU_C_OLE_S(c->f[1], c->f[0]);
                        R.fcc(notRight);
                        if (!notRight)
                        {
                            c->f[3] = f32at(m + kVelZ);
                            inward = FPU_C_OLT_S(c->f[3], c->f[0]);
                            R.fcc(inward);
                        }
                    }
                    if (inward)
                    {
                        hit(S_T3Inward);
                        R.s32(v1, kPointZ & 0xFFFF0000u); // footprint
                        R.s32(v0, bitsOf(T.leadVz));
                        c->f[1] = pointZ();
                        R.fbits(0, 0u);
                        c->f[2] = T.leadVz;
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        c->f_acc = FPU_ADD_S(c->f[0], c->f[1]);
                        R.s32(v1, 7u);
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                        setZ(c->f[0]);
                        const uint8_t cls = g.read<uint8_t>(m + kClass);
                        R.ze32(v0, cls);
                        if (cls == 7u)
                            hit(S_T3InwardC7);
                        R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                        c->f[1] = pointZ();
                        c->f[2] = f32at(m + (cls == 7u ? kAimZ : kPosZ));
                        R.fconst(0, v0, 2.0f);
                        c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
                        c->f[0] = g.fdiv(c->f[1], c->f[0]);
                        R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                        setZ(c->f[0]);
                    }
                    // the marker in the channel, wider than the ball: 1/10 toward the middle (label 0x90C43C)
                    c->f[1] = f32at(p + kPosZ);
                    c->f[2] = FPU_ABS_S(c->f[1]);
                    R.fconst(0, v0, 1576.0f);
                    bool channel = !FPU_C_OLE_S(c->f[2], c->f[0]);
                    R.fcc(!channel);
                    if (channel)
                    {
                        c->f[2] = FPU_ABS_S(c->f[1]);
                        R.fconst(0, v0, 5160.0f);
                        channel = FPU_C_OLT_S(c->f[2], c->f[0]);
                        R.fcc(channel);
                        if (channel)
                        {
                            c->f[1] = FPU_ABS_S(c->f[1]);
                            const uint32_t b = ball();
                            R.s32(v0, b); // footprint
                            c->f[0] = f32at(b + 0x18u);
                            c->f[0] = FPU_ABS_S(c->f[0]);
                            channel = !FPU_C_OLE_S(c->f[1], c->f[0]);
                            R.fcc(!channel);
                            if (channel)
                            {
                                hit(S_T3Channel);
                                R.fconst(14, v0, 1.0f);
                                R.fbits(13, 0u);
                                R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                                c->f[12] = pointZ();
                                PES6_CALL(fnBlend10, 0x0090C4A8u);
                                R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                                setZ(c->f[0]);
                            }
                        }
                    }
                    // the marker faster than 6400 - 12 x his +0x5C: his z (label 0x90C4B8)
                    {
                        const uint8_t pace = g.read<uint8_t>(p + kPace);
                        const int32_t speed = g.read<int32_t>(p + kSpeed);
                        R.ze32(a1, pace); // footprint
                        R.s32(v1, 6400u);
                        R.s32(v0, uint32_t(speed));
                        R.s32(a0, uint32_t(pace) * 12u);
                        const int32_t limit = int32_t(6400u - uint32_t(pace) * 12u);
                        R.s32(v1, uint32_t(limit));
                        R.u64(at, limit < speed ? 1u : 0u);
                        if (limit < speed)
                        {
                            hit(S_T3Fast);
                            c->f[0] = f32at(m + kPosZ);
                            R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                            setZ(c->f[0]);
                        }
                    }
                }
                else
                {
                    // ---- threat 3, dead ball: his z, led by his velocity when his +0x110 is below the marker's
                    hit(S_T3Dead);
                    c->f[0] = f32at(m + kPosZ);
                    R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                    setZ(c->f[0]);
                    const uint32_t mine = g.read<uint32_t>(p + kStamp), his = g.read<uint32_t>(m + kStamp);
                    R.s32(v1, mine); // footprint
                    R.s32(v0, his);
                    R.u64(at, uint64_t(int64_t(int32_t(his))) < uint64_t(int64_t(int32_t(mine))) ? 1u : 0u);
                    if (R(at) != 0u)
                    {
                        hit(S_T3DeadLead);
                        const uint8_t ticks = g.read<uint8_t>(kTicks16);
                        R.ze32(v0, ticks); // footprint
                        c->f[3] = f32at(m + kVelZ);
                        R.fint(0, ticks);
                        c->f[1] = FPU_CVT_S_W(int32_t(ticks));
                        R.s32(v1, kPointZ & 0xFFFF0000u); // footprint
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        c->f[0] = pointZ();
                        R.fbits(2, 0u);
                        const uint32_t b = ball();
                        R.s32(v1, b);
                        c->f_acc = FPU_ADD_S(c->f[2], c->f[0]);
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[1]));
                        setZ(c->f[0]);
                        c->f[0] = f32at(m + kPosZ);
                        c->f[1] = f32at(b + 0x18u);
                        c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                        const bool neg = FPU_C_OLT_S(c->f[0], c->f[2]);
                        R.fcc(neg);
                        const int32_t step = (neg ? -1 : 1) * 128;
                        R.s32(v0, uint32_t(step)); // footprint
                        R.s32(v1, kPointZ & 0xFFFF0000u);
                        R.fint(1, step);
                        c->f[0] = pointZ();
                        c->f[1] = FPU_CVT_S_W(step);
                        R.s32(v0, kPointZ & 0xFFFF0000u);
                        c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                        setZ(c->f[0]);
                    }
                }
                // ---- phase 4, decision 39 sub-step 6: z 8 % toward -ball z / 2 (label 0x90C5AC)
                R.u64(v1, R(s0) & 0xFFu);
                R.s32(v0, 4u);
                if (R(v1) == 4u)
                {
                    const uint8_t dec = g.read<uint8_t>(p + kDecision);
                    R.ze32(v1, dec); // footprint
                    R.s32(v0, 39u);
                    if (dec == 39u)
                    {
                        const uint8_t sub = g.read<uint8_t>(p + kSubStep);
                        R.ze32(v1, sub); // footprint
                        R.s32(v0, 6u);
                        if (sub == 6u)
                        {
                            hit(S_T3InFront);
                            const uint32_t b = ball();
                            R.s32(v1, b); // footprint
                            R.fconst(0, v0, 2.0f);
                            R.fconst(14, v0, 8.0f);
                            c->f[1] = f32at(b + 0x18u);
                            R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                            c->f[12] = pointZ();
                            c->f[1] = FPU_NEG_S(c->f[1]);
                            c->f[13] = g.fdiv(c->f[1], c->f[0]);
                            PES6_CALL(fnBlend100, 0x0090C614u);
                            R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                            setZ(c->f[0]);
                        }
                    }
                }
            }
            else
            {
                // ---- threat 1, 2 (and the rest): 256 goal-side, z led by his velocity and pulled to the middle
                hit(S_Other);
                c->f[1] = f32at(m + kPosZ);
                R.s32(v0, bitsOf(T.leadVz)); // footprint
                c->f[3] = f32at(m + kVelZ);
                R.fbits(0, 0u);
                c->f[2] = T.leadVz;
                R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                c->f_acc = FPU_ADD_S(c->f[0], c->f[1]);
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                setZ(c->f[0]);
                c->f[13] = f32at(m + kPosX);
                c->f[12] = f32at(m + kAimX);
                c->f[0] = FPU_MUL_S(c->f[13], dir);
                c->f[1] = FPU_MUL_S(c->f[12], dir);
                const bool run = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(run);
                if (run)
                {
                    hit(S_OtherRun);
                    R.s32(v1, bitsOf(T.goalSide)); // footprint
                    R.fconst(14, v0, T.goalSideRun);
                    c->f[21] = T.goalSide;
                    c->f[20] = FPU_MUL_S(c->f[21], dir);
                    PES6_CALL(fnClampNear, 0x0090C97Cu);
                    c->f[0] = FPU_SUB_S(c->f[0], c->f[20]);
                    R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                    setX(c->f[0]);
                    PES6_BACK(0x0090C98Cu, 0x0090C684u);
                }
                else
                {
                    R.s32(v1, bitsOf(T.goalSide)); // footprint
                    R.s32(v0, kPointX & 0xFFFF0000u);
                    c->f[21] = T.goalSide;
                    c->f[20] = FPU_MUL_S(c->f[21], dir);
                    c->f[0] = FPU_SUB_S(c->f[13], c->f[20]);
                    setX(c->f[0]);
                }
                // z = blend100(z, z / 2, 15 + |dz| / 768 (+20 without a breakaway)) (label 0x90C684)
                {
                    const uint32_t b = ball();
                    R.s32(v0, b); // footprint
                    c->f[2] = f32at(m + kPosZ);
                    c->f[0] = f32at(b + 0x18u);
                    c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
                    int32_t ad = FPU_CVT_W_S(c->f[0]);
                    R.fint(0, ad);
                    if (ad <= 0)
                        ad = int32_t(0u - uint32_t(ad));
                    R.s32(v1, uint32_t(ad)); // footprint
                    R.u64(v0, 0x2AAAAAABu);
                    const int64_t prod = int64_t(0x2AAAAAAB) * int64_t(ad);
                    c->lo = uint64_t(int64_t(int32_t(prod)));
                    c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
                    R.s32(a1, uint32_t(ad) >> 31);
                    int32_t w = int32_t(uint32_t(int32_t(prod >> 32) >> 7) + (uint32_t(ad) >> 31)); // |dz| / 768
                    const uint8_t flag = breakaway(v1, v0, v1, v0);
                    w = int32_t(uint32_t(w) + 15u);
                    if (flag == 0u)
                    {
                        hit(S_OtherBreak);
                        w = int32_t(uint32_t(w) + 20u);
                    }
                    R.s32(a0, uint32_t(w));
                    R.fconst(0, v0, 2.0f);
                    R.fint(1, w);
                    c->f[13] = g.fdiv(c->f[2], c->f[0]);
                    R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                    c->f[14] = FPU_CVT_S_W(w);
                    c->f[12] = pointZ();
                }
                PES6_CALL(fnBlend100, 0x0090C718u);
                R.s32(v0, kPointZ & 0xFFFF0000u); // footprint
                setZ(c->f[0]);
                c->f[1] = f32at(m + kVelX);
                R.fbits(0, 0u);
                c->f[1] = FPU_MUL_S(c->f[1], dir);
                const bool ahead = FPU_C_OLT_S(c->f[1], c->f[0]);
                R.fcc(ahead);
                if (ahead)
                {
                    // running at goal: x + vx * ticks(48)
                    hit(S_OtherAhead);
                    R.s32(a0, uint32_t(T.leadFrames));
                    PES6_CALL(fnTicks, 0x0090C994u);
                    const int32_t ticks = int32_t(R.u32(v0));
                    R.fint(0, ticks);
                    c->f[2] = f32at(m + kVelX);
                    c->f[3] = FPU_CVT_S_W(ticks);
                    R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                    c->f[1] = pointX();
                    R.fbits(0, 0u);
                    c->f_acc = FPU_ADD_S(c->f[0], c->f[1]);
                    c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                    setX(c->f[0]);
                    PES6_BACK(0x0090C9C4u, 0x0090C744u);
                }
                // without carrier space or a breakaway: not deeper than the offside line + 256 (label 0x90C744)
                const uint8_t space = g.read<uint8_t>(kCarrierSpace);
                R.ze32(v0, space); // footprint
                if (space == 0u)
                {
                    const uint8_t side = g.read<uint8_t>(p + kSide);
                    const uint32_t ptr = g.read<uint32_t>(kBreakPtr);
                    R.ze32(a0, side); // footprint
                    R.s32(v0, ptr);
                    R.u64(v1, side ^ 1u);
                    R.s32(v0, ptr + (side ^ 1u));
                    const uint8_t flag = g.read<uint8_t>(ptr + (side ^ 1u));
                    R.ze32(v0, flag);
                    if (flag == 0u)
                    {
                        R.s32(v1, side << 2); // footprint
                        R.s32(v0, kSideLineX);
                        R.s32(v1, kSideLineX + (side << 2));
                        R.s32(v0, kPointX & 0xFFFF0000u);
                        c->f[1] = pointX();
                        R.fbits(0, 0u);
                        c->f[2] = f32at(kSideLineX + 4u * side);
                        c->f_acc = FPU_ADD_S(c->f[0], c->f[21]);
                        c->f[1] = FPU_MUL_S(c->f[1], dir);
                        c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], dir));
                        const bool deeper = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(deeper);
                        if (deeper)
                        {
                            hit(S_OtherLine);
                            c->f[0] = FPU_ADD_S(c->f[2], c->f[20]);
                            R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                            setX(c->f[0]);
                        }
                    }
                }
            }

            // ---- the last touches (label 0x90C7B4)
            PES6_CALL(fnInPlay, 0x0090C7B4u);
            if (R(v0) == 0u)
            {
                hit(S_DeadClamp);
                clampOwnGoal(T.clampNarrow);
                return finish();
            }
            hit(S_InPlay);
            R.u64(a0, R(s2));
            R.u64(a1, R(s1));
            PES6_CALL(fnSpotAdjust, 0x0090C9D0u);
            bool goalSide = breakaway(a0, v1, a0, v1) != 0u;
            if (goalSide)
                hit(S_Break);
            else
            {
                // a pass on its way to the marked man: an opponent in class 5, 6 or 8 targetting him
                R.ze32(a0, g.read<uint8_t>(p + kId));
                PES6_CALL(fnOpponentKeeper, 0x0090C9F4u);
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(v0, 255u);
                uint32_t idx;
                if (R(v1) == 255u)
                {
                    idx = 1u;
                    R.s32(a0, 1u);
                }
                else
                {
                    R.ze32(a0, g.read<uint8_t>(p + kId));
                    PES6_CALL(fnOpponentKeeper, 0x0090CA0Cu);
                    const uint32_t first = R.u32(v0) & 0xFFu;
                    R.u64(v1, first);
                    R.s32(v0, 23u);
                    c->lo = uint64_t(int64_t(int32_t(first) / 23));
                    c->hi = uint64_t(int64_t(int32_t(first) % 23));
                    idx = first % 23u;
                    R.u64(a0, c->hi);
                }
                R.s32(v1, idx * 9u); // footprint
                R.s32(v0, kRecords);
                R.s32(v1, idx * 576u);
                R.u64(s3, 0u);
                R.s32(s4, kRecords + idx * 0x240u);
                for (;;)
                {
                    R.u64(a0, R(s4));
                    PES6_CALL(fnOnPitch, 0x0090CA4Cu);
                    if (R(v0) != 0u)
                    {
                        const uint32_t o = R.u32(s4);
                        const uint8_t cls = g.read<uint8_t>(o + kClass);
                        R.ze32(a0, cls); // footprint
                        R.s32(v1, 8u);
                        if (cls != 8u)
                        {
                            R.s32(v1, 5u);
                            if (cls != 5u)
                                R.s32(v1, 6u);
                        }
                        if (cls == 8u || cls == 5u || cls == 6u)
                        {
                            const uint8_t target = g.read<uint8_t>(o + kTarget);
                            const int32_t marked = g.read<int32_t>(p + kMarkedMan);
                            R.ze32(a0, target); // footprint
                            R.s32(v1, uint32_t(marked));
                            if (R(a0) == R(v1))
                            {
                                R.u64(v1, 1u);
                                goalSide = true;
                                break;
                            }
                        }
                    }
                    R.s32(s3, R.u32(s3) + 1u);
                    R.u64(v1, int64_t(R(s3)) < 11 ? 1u : 0u);
                    R.s32(s4, R.u32(s4) + 576u);
                    if (R(v1) == 0u)
                        break;
                    PES6_BACK(0x0090CAB0u, 0x0090CA4Cu);
                }
                if (!goalSide)
                {
                    hit(S_PassNone);
                    R.u64(v1, 0u);
                }
                else
                    hit(S_PassFound);
            }
            if (goalSide)
            {
                // at least 768 goal-side of him (label 0x90CAC4)
                c->f[3] = f32at(m + kPosX);
                R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                c->f[2] = pointX();
                c->f[0] = FPU_MUL_S(c->f[3], dir);
                R.fconst(1, v1, T.passGoalSide);
                c->f[2] = FPU_MUL_S(c->f[2], dir);
                c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
                const bool ok = FPU_C_OLE_S(c->f[2], c->f[0]);
                R.fcc(ok);
                if (!ok)
                {
                    hit(S_PassGoalSide);
                    R.fbits(0, 0u);
                    R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                    c->f_acc = FPU_ADD_S(c->f[0], c->f[3]);
                    c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[1], c->f[22]));
                    setX(c->f[0]);
                }
            }
            // without a breakaway, phases 0-3: hold the offside line when the man is deep (label 0x90CB04)
            {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t ptr = g.read<uint32_t>(kBreakPtr);
                R.ze32(a1, side); // footprint
                R.s32(v1, ptr);
                R.u64(a0, side ^ 1u);
                R.s32(v1, ptr + (side ^ 1u));
                const uint8_t flag = g.read<uint8_t>(ptr + (side ^ 1u));
                R.ze32(v1, flag);
                if (flag == 0u)
                {
                    R.u64(v1, R(s0) & 0xFFu);
                    R.u64(at, int64_t(R(v1)) < 4 ? 1u : 0u);
                    if (R(at) != 0u)
                    {
                        R.s32(v1, kSideLineX); // footprint
                        R.s32(a0, kSideLineX + (side << 2));
                        R.s32(v1, kPointX & 0xFFFF0000u);
                        c->f[3] = f32at(kSideLineX + 4u * side);
                        c->f[0] = pointX();
                        c->f[2] = FPU_MUL_S(c->f[3], dir);
                        c->f[0] = FPU_MUL_S(c->f[0], dir);
                        const bool deeper = FPU_C_OLT_S(c->f[0], c->f[2]);
                        R.fcc(deeper);
                        if (deeper)
                        {
                            hit(S_LineKeep);
                            const uint8_t team = g.read<uint8_t>(p + kTeam);
                            const uint8_t keeping = g.read<uint8_t>(kTeamTactics + uint32_t(team) * 360u);
                            R.s32(a2, uint32_t(team) * 15u); // footprint
                            R.s32(a1, uint32_t(team) * 360u);
                            R.ze32(a0, keeping);
                            int32_t margin, reach;
                            R.s32(v1, 2u);
                            if (keeping == 2u)
                                margin = 1280, reach = 3072;
                            else
                            {
                                R.s32(v1, 1u);
                                if (keeping == 1u)
                                    margin = 384, reach = 1536;
                                else if (keeping == 0u)
                                    margin = 64, reach = 1024;
                                else
                                    margin = 384, reach = 1536;
                            }
                            R.u64(v1, uint64_t(margin));
                            R.u64(a1, uint64_t(reach));
                            c->f[0] = f32at(m + kPosX);
                            c->f[1] = FPU_MUL_S(c->f[0], dir);
                            R.fint(0, margin);
                            c->f[0] = FPU_CVT_S_W(margin);
                            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
                            const bool deep = FPU_C_OLT_S(c->f[1], c->f[0]);
                            R.fcc(deep);
                            if (deep)
                            {
                                const uint32_t b = ball();
                                R.s32(v1, b); // footprint
                                c->f[1] = f32at(p + kPosX);
                                c->f[0] = f32at(b + 0x10u);
                                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                                c->f[1] = FPU_ABS_S(c->f[0]);
                                R.fint(0, reach);
                                c->f[0] = FPU_CVT_S_W(reach);
                                const bool near = FPU_C_OLE_S(c->f[1], c->f[0]);
                                R.fcc(near);
                                if (!near)
                                {
                                    hit(S_LineSnap);
                                    R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                                    setX(c->f[3]);
                                }
                            }
                        }
                    }
                }
            }
            // ---- the ball deep (|x| > 12057): |x| <= (13081 + |ball x|) / 2 toward his own goal (label 0x90CC68)
            {
                const uint32_t b = ball();
                R.s32(v1, b); // footprint
                c->f[3] = f32at(b + 0x10u);
                c->f[1] = FPU_ABS_S(c->f[3]);
                R.fconst(0, v1, T.clampNarrow);
                const bool inside = FPU_C_OLE_S(c->f[1], c->f[0]);
                R.fcc(inside);
                if (!inside)
                {
                    hit(S_DeepBall);
                    R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                    c->f[0] = pointX();
                    c->f[4] = FPU_ABS_S(c->f[0]);
                    c->f[0] = FPU_ABS_S(c->f[3]);
                    R.s32(v1, bitsOf(T.deepBallX) & 0xFFFF0000u);
                    R.s32(a0, bitsOf(T.deepBallX));
                    c->f[1] = T.deepBallX;
                    R.fconst(2, v1, 2.0f);
                    c->f[0] = FPU_ADD_S(c->f[1], c->f[0]);
                    c->f[0] = g.fdiv(c->f[0], c->f[2]);
                    const bool ok = FPU_C_OLE_S(c->f[4], c->f[0]);
                    R.fcc(ok);
                    if (ok)
                        return finish();
                    hit(S_DeepBallClamp);
                    c->f[0] = FPU_ABS_S(c->f[3]);
                    R.s32(v1, kPointX & 0xFFFF0000u); // footprint
                    c->f[0] = FPU_ADD_S(c->f[1], c->f[0]);
                    c->f[1] = FPU_NEG_S(c->f[22]);
                    c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                    c->f[0] = g.fdiv(c->f[0], c->f[2]);
                    setX(c->f[0]);
                    PES6_BACK(0x0090CCF0u, 0x0090C7FCu);
                    return finish();
                }
            }
            R.ze32(a0, g.read<uint8_t>(p + kId));
            PES6_CALL(fnPhaseOf, 0x0090CCF8u);
            R.u64(a0, R(v0) & 0xFFu);
            R.s32(v1, 4u);
            if (R(a0) == 4u)
            {
                if (clampSigned(T.clampWide, v1, a0))
                {
                    hit(S_EndWideHit);
                    PES6_BACK(0x0090CD7Cu, 0x0090C7FCu);
                }
                else
                    hit(S_EndWide);
            }
            else if (clampOwnGoal(T.clampNarrow))
            {
                hit(S_EndNarrowHit);
                PES6_BACK(0x0090CDB8u, 0x0090C7FCu);
            }
            else
                hit(S_EndNarrow);
            return finish();
        }

        // =============================================================================================================
        // 0x970F70 Pes6AiBhv_ChaseAir (a0 = the player): the header / aerial-duel steps of the ball chase (mode 2 of
        // 0x970590), the state in +0x210.
        //   Nothing when a CPU-kept man at level 0 (0x591BBC) has his team without the ball (0x591E67), out of play,
        //   while the countdown +0x41 runs (unless the ball is in action 4), or in classes 4-6 / 8-10 (jump table
        //   0xCA9EF0). The state (jump table 0xCA9ED0):
        //     0 choose: attacking (7) when 0x98F410, x * dir > 6732, or within 6732 of 0x591E80[side] in his attacking
        //       half; else defensive (1); then the new state runs at once;
        //     1 defensive (0x971720): 3 -> state 4 and shoot (+0xB4 |= 0x8000); 2 -> without the cooldown +0x20E state
        //       6, the header button (+0xB4 |= 0x4000), target +0x48 = 0; 0 -> the stick toward the ball;
        //     7 attacking (0x9728C0): 4 -> state 5; 0 -> the stick; 2 -> without the cooldown, not turned away from
        //       the ball (+0x10C within 20480, or slower than 4352 - 12 x +0x5C), not in motion 569, the ball's path
        //       above his head (as 0x970590: -(144 x (148 + squad +0x8C >> 2)) / 183) and either above -256 now or
        //       |ball +0x30| >= 1504: state 6, header button, +0x48 = 0;
        //     2 the duel (class 27 only, else state 0): in a breakaway (*(gp - 31080))[side] only within the reach
        //       ((squad +0x86 bit 0) << 10 + 10 x 0x288670(+0x7A, 30) + 4096)^2 of +0x124; the man may go for it when
        //       squad +0x86 bit 0, or the dice 0xBBB780(0x288670(+0x81, 40)), or 0xBBB780(0x288670(+0x78, 30)): then
        //       +0x124 below 0x2400000 and +0x120 within 6144 of +0x2A: state 5; the ball above -336: +0x90 =
        //       0x9F42B0(p, 336); in a breakaway, shoot not pressed and 0x952A50(+0x120) below 60: the stick toward
        //       +0x120, and nothing else this tick;
        //     4 shoot held (state 2 once in class 14); 5 the stick toward his aim, shoot, +0x4C = 0 (state 2 in class
        //       14); 6 recover: state 0 and the cooldown ticks(8), unless class 36; 3 and above 7: nothing.
        //   The tail: in class 7 state 0 and the cooldown ticks(8); without shoot pressed the stick toward the ball
        //   (0x951980).
        enum AirPath : int
        {
            A_CpuWaits, A_NotInPlay, A_Countdown, A_ClassSkip, A_ChooseOwn, A_ChooseFar, A_ChooseNear, A_ChooseDeep,
            A_D_Shot, A_D_Header, A_D_HeaderCool, A_D_Stick, A_D_Other, A_A_Aim, A_A_Stick, A_A_Other, A_A_Cool,
            A_A_TooFast, A_A_Motion, A_A_Low, A_A_HighNow, A_A_Lift, A_A_NoLift, A_Aim_Class14, A_Aim_Steer,
            A_Rec_Keep, A_Rec_Reset, A_Hold_Class14, A_Hold_Shot, A_Duel_NotClass27, A_Duel_Reach, A_Duel_OutOfReach,
            A_Duel_Bit, A_Duel_Dice1, A_Duel_Dice2, A_Duel_NoDice, A_Duel_Close, A_Duel_High, A_Duel_Space,
            A_Duel_NoSpace, A_StateNone, A_TailClass7, A_TailStick, A_TailPressed, A_Count
        };
        const char *const kAirNames[A_Count] = {
            "cpuWaits", "notInPlay", "countdown", "classSkip", "chooseOwn", "chooseFar", "chooseNear", "chooseDeep",
            "defShot", "defHeader", "defHeaderCool", "defStick", "defOther", "attAim", "attStick", "attOther", "attCool",
            "attTooFast", "attMotion", "attLow", "attHighNow", "attLift", "attNoLift", "aimClass14", "aimSteer",
            "recKeep", "recReset", "holdClass14", "holdShot", "duelNotClass27", "duelReach", "duelOutOfReach",
            "duelBit", "duelDice1", "duelDice2", "duelNoDice", "duelClose", "duelHigh", "duelSpace", "duelNoSpace",
            "stateNone", "tailClass7", "tailStick", "tailPressed"};
        uint64_t g_airHits[A_Count];
        const Coverage g_airCov{"0x970F70 Pes6AiBhv_ChaseAir", kAirNames, g_airHits, A_Count};

        constexpr uint32_t kWithoutBall = 0x00591E67u; // u8[2] by team: 1 = the team does not have the ball
        constexpr uint32_t kLevel = 0x00591BBCu;       // u8: the CPU level of a CPU-kept man [?]
        constexpr uint32_t kSideRefX = 0x00591E80u;    // float[2] by side: the side's most advanced outfielder x [I]
        constexpr uint32_t kTicks0 = 0x005926DCu;      // u8: ticks(0): the path step looked at "now"
        constexpr uint32_t kTicks8 = 0x005926E4u;      // u8: ticks(8): the cooldown +0x20E after a header
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kClassTable = 0x00CA9EF0u;  // u32[7]: classes 4..10 -> go on / nothing
        constexpr uint32_t kStateTable = 0x00CA9ED0u;  // u32[8]: +0x210 -> its label
        constexpr uint32_t kClassGo = 0x00971024u, kClassSkip = 0x00971488u;
        constexpr uint32_t kStTail = 0x00971460u, kStDefend = 0x0097105Cu, kStDuel = 0x00971310u,
                           kStHold = 0x00971438u, kStAim = 0x009712D0u, kStRecover = 0x009712ECu,
                           kStAttack = 0x009710F0u;
        // the record's chase fields
        constexpr uint32_t kInfo = 0x04u, kSlot = 0x11u, kControl = 0x24u, kMoveDir = 0x2Au, kCountdown = 0x41u;
        constexpr uint32_t kTarget2 = 0x4Cu, kLookOut = 0x90u, kButtons = 0xB0u, kPressed = 0xB4u;
        constexpr uint32_t kBallBearing = 0x10Cu, kGoalBearing = 0x120u, kDuelDistance = 0x124u;
        constexpr uint32_t kChaseTimer = 0x20Eu, kChaseStep = 0x210u;
        // the functions
        constexpr uint32_t fnAttackSide = 0x98F410u;   // (p): != 0 = an attacking header [?]
        constexpr uint32_t fnDefendAir = 0x971720u;    // (p): the defensive step: 3 shoot, 2 header, 0 steer
        constexpr uint32_t fnAttackAir = 0x9728C0u;    // (p): the attacking step: 4 aim, 2 header, 0 steer
        constexpr uint32_t fnChaseDir = 0x951980u;     // (p): the direction to steer (free 45 degree sectors) [I]
        constexpr uint32_t fnStickBits = 0x99E430u;    // (dir): the stick bits of +0xB0 for a direction [I]
        constexpr uint32_t fnPointDir = 0x9B3480u;     // (p, f12 x, f13 z): the direction to a point [I]
        constexpr uint32_t fnScaled = 0x288670u;       // (ability, n): an ability scaled to n [?]
        constexpr uint32_t fnChance = 0xBBB780u;       // (n): a dice, != 0 = it comes up [?]
        constexpr uint32_t fnLookOut = 0x9F42B0u;      // (p, 336): into +0x90 [?]
        constexpr uint32_t fnSpace = 0x952A50u;        // (dir): the space score of a direction [I]
        bool knownState(uint32_t label)
        {
            return label == kStTail || label == kStDefend || label == kStDuel || label == kStHold || label == kStAim ||
                   label == kStRecover || label == kStAttack;
        }

        Result chaseAir(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::AirChaseTuning &T = ai::airChaseTuning();
            const uint32_t sp = g.sp() - 80u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 80u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 7u; ++i) // (a target the recompiled switches do not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kClassTable + 4u * i);
                if (label != kClassGo && label != kClassSkip)
                    return Result::Declined;
            }
            for (uint32_t i = 0; i < 8u; ++i)
                if (!knownState(g.read<uint32_t>(kStateTable + 4u * i)))
                    return Result::Declined;
            auto hit = [](int path) { ++g_airHits[path]; };
            auto finish = [&]() -> Result {
                // footprint: the epilogue
                R.u64(ra, g.read<uint64_t>(sp + 64));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 16));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 0));
                R.s32(spr, sp + 80u);
                c->branch_pc = 0x0097170Cu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };
            auto setStep = [&](uint8_t step) {
                R.s32(v1, step); // footprint
                g.write<uint8_t>(p + kChaseStep, step);
            };
            auto orPressed = [&](uint32_t bit) {
                R.s32(v1, g.read<uint32_t>(p + kPressed));
                R.u64(v1, R(v1) | bit);
                g.write<uint32_t>(p + kPressed, R.u32(v1));
            };
            // the stick toward the ball: +0xB0 |= stick(0x951980(p))
            auto stick = [&](uint32_t siteDir, uint32_t siteBits) -> Result {
                R.u64(a0, R(s0));
                PES6_CALL(fnChaseDir, siteDir);
                R.u64(a0, R(v0));
                PES6_CALL(fnStickBits, siteBits);
                R.s32(v1, g.read<uint32_t>(p + kButtons));
                R.u64(v1, R(v1) | R(v0));
                g.write<uint32_t>(p + kButtons, R.u32(v1));
                return Result::Done;
            };
            auto readClass = [&](uint32_t cmp) {
                const uint8_t cls = g.read<uint8_t>(p + kClass);
                R.ze32(a0, cls); // footprint
                R.s32(v1, cmp);
                return cls;
            };
            // the squad record's address, as the original builds it: team in rt (x 15, x 105), slot in rs
            auto squadOf = [&](uint32_t team, uint32_t slot) {
                return kSquads + team * kSquadTeamStride + slot * kSquadPlayerStride;
            };
            // the breakaway flag of his own side (*(gp - 31080))[side] (labels 0x971320 / 0x9713E0)
            auto breakaway = [&]() {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t ptr = g.read<uint32_t>(kBreakPtr);
                R.ze32(a0, side); // footprint
                R.s32(v1, ptr + side);
                const uint8_t flag = g.read<uint8_t>(ptr + side);
                R.ze32(v1, flag);
                return flag;
            };

            // footprint: the prologue (frame of 80: ra, s0-s3 as quadwords)
            R.s32(spr, sp);
            R.s32(a1, 1u);
            g.write64(sp + 64, g.reg64(ra));
            g.write128(sp + 48, g.reg128(s3));
            g.write128(sp + 32, g.reg128(s2));
            g.write128(sp + 16, g.reg128(s1));
            g.write128(sp + 0, g.reg128(s0));
            {
                const uint8_t control = g.read<uint8_t>(p + kControl);
                R.ze32(v1, control); // footprint
                R.u64(s0, R(a0));
                if (control == 1u)
                {
                    const uint8_t level = g.read<uint8_t>(kLevel);
                    R.ze32(v1, level); // footprint
                    if (level == 0u)
                    {
                        const uint8_t team = g.read<uint8_t>(p + kTeam);
                        R.ze32(a0, team); // footprint
                        const uint8_t wb = g.read<uint8_t>(kWithoutBall + team);
                        R.ze32(v1, wb);
                        if (wb == 1u)
                        {
                            hit(A_CpuWaits);
                            return finish();
                        }
                    }
                }
            }
            PES6_CALL(fnInPlay, 0x00970FC4u);
            if (R(v0) == 0u)
            {
                hit(A_NotInPlay);
                return finish();
            }
            {
                const uint32_t ball = g.read<uint32_t>(kBallPtr);
                const uint16_t action = g.read<uint16_t>(ball + 0x84u);
                R.s32(v1, 4u); // footprint
                R.ze32(a0, action);
                if (action != 4u)
                {
                    const uint8_t countdown = g.read<uint8_t>(p + kCountdown);
                    R.ze32(v1, countdown); // footprint
                    if (countdown != 0u)
                    {
                        hit(A_Countdown);
                        return finish();
                    }
                }
            }
            {
                const uint8_t cls = g.read<uint8_t>(p + kClass);
                const uint32_t k = uint32_t(cls) - 4u;
                R.s32(v1, k); // footprint
                R.u64(at, R(v1) < 7u ? 1u : 0u);
                if (k < 7u)
                {
                    R.s32(a0, kClassTable); // footprint
                    R.s32(v1, kClassTable + 4u * k);
                    const uint32_t label = g.read<uint32_t>(kClassTable + 4u * k);
                    R.s32(v1, label);
                    if (label == kClassSkip)
                    {
                        hit(A_ClassSkip);
                        return finish();
                    }
                }
            }
            // ---- state 0: choose attacking (7) or defensive (1), then run it (label 0x971024)
            {
                const uint8_t step = g.read<uint8_t>(p + kChaseStep);
                R.ze32(v1, step); // footprint
                if (step == 0u)
                {
                    R.u64(a0, R(s0));
                    PES6_CALL(fnAttackSide, 0x00971490u);
                    bool attack = R(v0) != 0u;
                    if (attack)
                        hit(A_ChooseOwn);
                    else
                    {
                        const int16_t dirInt = g.read<int16_t>(p + kDir);
                        R.s32(a0, uint32_t(int32_t(dirInt))); // footprint
                        R.s32(v1, bitsOf(T.attackX));
                        c->f[3] = g.read<float>(p + kPosX);
                        c->f[1] = T.attackX;
                        R.fint(0, dirInt);
                        c->f[0] = FPU_CVT_S_W(int32_t(dirInt));
                        c->f[2] = FPU_MUL_S(c->f[3], c->f[0]);
                        const bool notFar = FPU_C_OLE_S(c->f[2], c->f[1]);
                        R.fcc(notFar);
                        if (!notFar)
                        {
                            hit(A_ChooseFar);
                            attack = true;
                        }
                        else
                        {
                            const uint8_t side = g.read<uint8_t>(p + kSide);
                            R.ze32(a0, side); // footprint
                            R.s32(v1, kSideRefX + 4u * side);
                            R.s32(a0, uint32_t(side) << 2);
                            c->f[0] = g.read<float>(kSideRefX + 4u * side);
                            c->f[0] = FPU_SUB_S(c->f[3], c->f[0]);
                            c->f[0] = FPU_ABS_S(c->f[0]);
                            const bool near = FPU_C_OLT_S(c->f[0], c->f[1]);
                            R.fcc(near);
                            if (near)
                            {
                                R.fbits(0, 0u);
                                const bool own = FPU_C_OLE_S(c->f[2], c->f[0]);
                                R.fcc(own);
                                attack = !own;
                            }
                            hit(attack ? A_ChooseNear : A_ChooseDeep);
                        }
                    }
                    setStep(attack ? 7u : 1u);
                    PES6_BACK(attack ? 0x00971514u : 0x00971520u, 0x00971030u);
                }
            }
            // ---- by the state (label 0x971030, jump table 0xCA9ED0)
            uint32_t label = kStTail;
            {
                const uint8_t step = g.read<uint8_t>(p + kChaseStep);
                R.ze32(v1, step); // footprint
                R.u64(at, step < 8u ? 1u : 0u);
                if (step < 8u)
                {
                    R.s32(a0, kStateTable); // footprint
                    R.s32(v1, kStateTable + 4u * step);
                    label = g.read<uint32_t>(kStateTable + 4u * step);
                    R.s32(v1, label);
                }
            }
            if (label == kStDefend)
            {
                // ---- 1, defensive
                R.u64(a0, R(s0));
                PES6_CALL(fnDefendAir, 0x0097105Cu);
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a0, r);
                R.s32(v1, 3u); // footprint
                if (r == 3u)
                {
                    hit(A_D_Shot);
                    setStep(4u);
                    orPressed(0x8000u);
                }
                else
                {
                    R.s32(v1, 2u); // footprint
                    if (r == 2u)
                    {
                        const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
                        R.ze32(v1, timer); // footprint
                        if (timer != 0u)
                            hit(A_D_HeaderCool);
                        else
                        {
                            hit(A_D_Header);
                            setStep(6u);
                            orPressed(0x4000u);
                            g.write<uint8_t>(p + kTarget, 0);
                        }
                    }
                    else if (r == 0u)
                    {
                        hit(A_D_Stick);
                        if (stick(0x00971090u, 0x00971098u) == Result::Resumed)
                            return Result::Resumed;
                    }
                    else
                        hit(A_D_Other);
                }
            }
            else if (label == kStAttack)
            {
                // ---- 7, attacking
                R.u64(a0, R(s0));
                PES6_CALL(fnAttackAir, 0x009710F0u);
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a0, r);
                R.s32(v1, 2u); // footprint
                if (r == 2u)
                {
                    // a header: not on cooldown, not turned away at pace, not in motion 569, the ball above his head
                    bool header = false;
                    const uint8_t timer = g.read<uint8_t>(p + kChaseTimer);
                    R.ze32(v1, timer); // footprint
                    if (timer != 0u)
                        hit(A_A_Cool);
                    else
                    {
                        R.ze32(a1, g.read<uint16_t>(p + kHeading));
                        R.ze32(a0, g.read<uint16_t>(p + kBallBearing));
                        PES6_CALL(fnHeadingDistance, 0x00971160u);
                        R.u64(v1, R(v0) & 0xFFFFu);
                        R.u64(v1, int64_t(R(v1)) < T.turnLimit ? 1u : 0u);
                        bool ok = true;
                        if (R(v1) == 0u)
                        {
                            const uint8_t pace = g.read<uint8_t>(p + kPace);
                            const int32_t speed = g.read<int32_t>(p + kSpeed);
                            R.ze32(a1, pace); // footprint
                            R.s32(a2, uint32_t(speed));
                            R.s32(a0, uint32_t(pace) * 12u);
                            const int32_t limit = int32_t(uint32_t(T.turnPaceBase) - uint32_t(pace) * 12u);
                            R.s32(v1, uint32_t(limit));
                            R.u64(at, limit < speed ? 1u : 0u);
                            if (limit < speed)
                            {
                                hit(A_A_TooFast);
                                ok = false;
                            }
                        }
                        if (ok)
                        {
                            const uint32_t info = g.read<uint32_t>(p + kInfo);
                            R.s32(a0, info); // footprint
                            R.s32(v1, T.noHeaderMotion);
                            const uint16_t motion = g.read<uint16_t>(info + 0x30u);
                            R.ze32(a0, motion);
                            if (motion == T.noHeaderMotion)
                            {
                                hit(A_A_Motion);
                                ok = false;
                            }
                        }
                        if (ok)
                        {
                            // his head height (as 0x970590): -(144 x (148 + squad +0x8C >> 2)) / 183
                            const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                            const uint32_t ball = g.read<uint32_t>(kBallPtr);
                            const uint32_t path = ball + 0x7FCu;
                            const uint8_t byte = g.read<uint8_t>(squadOf(team, slot) + 0x8Cu);
                            const int32_t cm = int32_t(byte >> 2) + 148;
                            const int32_t scaled = -cm * 144;
                            const int64_t prod = int64_t(int32_t(0xB30F6353u)) * int64_t(scaled);
                            c->lo = uint64_t(int64_t(int32_t(prod)));
                            c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
                            const int32_t head =
                                (int32_t(uint32_t(int32_t(prod >> 32)) + uint32_t(scaled)) >> 7) + int32_t(uint32_t(scaled) >> 31);
                            const uint8_t step = g.read<uint8_t>(kTicks0);
                            R.s32(t1, uint32_t(team) * 105u); // footprint
                            R.s32(t0, uint32_t(scaled));
                            R.s32(a3, uint32_t(scaled) >> 31);
                            R.s32(a2, uint32_t(head));
                            R.s32(v1, path);
                            R.s32(a1, path + 4u * step);
                            R.fint(0, head);
                            c->f[1] = FPU_CVT_S_W(head);
                            c->f[0] = g.read<float>(path + 4u * step);
                            R.s32(a0, ball);
                            const bool above = FPU_C_OLT_S(c->f[0], c->f[1]);
                            R.fcc(above);
                            if (!above)
                                hit(A_A_Low);
                            else
                            {
                                c->f[1] = g.read<float>(path);
                                R.fconst(0, v1, T.highPath);
                                const bool high = FPU_C_OLT_S(c->f[1], c->f[0]);
                                R.fcc(high);
                                if (high)
                                {
                                    hit(A_A_HighNow);
                                    header = true;
                                }
                                else
                                {
                                    c->f[0] = g.read<float>(ball + 0x30u);
                                    int32_t lift = FPU_CVT_W_S(c->f[0]);
                                    R.fint(0, lift);
                                    if (lift <= 0)
                                        lift = int32_t(0u - uint32_t(lift));
                                    const bool low = lift < T.nearLift;
                                    R.u64(v1, low ? 1u : 0u);
                                    hit(low ? A_A_NoLift : A_A_Lift);
                                    header = !low;
                                }
                            }
                        }
                    }
                    if (header)
                    {
                        setStep(6u);
                        orPressed(0x4000u);
                        g.write<uint8_t>(p + kTarget, 0);
                    }
                }
                else
                {
                    R.s32(v1, 4u); // footprint
                    if (r == 4u)
                    {
                        hit(A_A_Aim);
                        setStep(5u);
                    }
                    else if (r == 0u)
                    {
                        hit(A_A_Stick);
                        if (stick(0x00971124u, 0x0097112Cu) == Result::Resumed)
                            return Result::Resumed;
                    }
                    else
                        hit(A_A_Other);
                }
            }
            else if (label == kStAim)
            {
                // ---- 5, the stick toward his aim and shoot (state 2 once in class 14)
                if (readClass(14u) == 14u)
                {
                    hit(A_Aim_Class14);
                    setStep(2u);
                }
                else
                {
                    hit(A_Aim_Steer);
                    c->f[12] = g.read<float>(p + kAimX);
                    c->f[13] = g.read<float>(p + kAimZ);
                    R.u64(a0, R(s0));
                    PES6_CALL(fnPointDir, 0x00971530u);
                    R.u64(a0, R(v0));
                    PES6_CALL(fnStickBits, 0x00971538u);
                    R.s32(a0, g.read<uint32_t>(p + kButtons));
                    R.u64(v1, 0x8000u);
                    R.u64(a0, R(a0) | R(v0));
                    g.write<uint32_t>(p + kButtons, R.u32(a0));
                    g.write<uint32_t>(p + kPressed, 0x8000u);
                    g.write<uint8_t>(p + kTarget2, 0);
                    PES6_BACK(0x00971554u, 0x00971460u);
                }
            }
            else if (label == kStRecover)
            {
                // ---- 6, recover: back to 0 with the cooldown (not in class 36)
                if (readClass(36u) == 36u)
                    hit(A_Rec_Keep);
                else
                {
                    hit(A_Rec_Reset);
                    g.write<uint8_t>(p + kChaseStep, 0);
                    const uint8_t cooldown = g.read<uint8_t>(kTicks8);
                    R.ze32(v1, cooldown); // footprint
                    g.write<uint8_t>(p + kChaseTimer, cooldown);
                }
            }
            else if (label == kStHold)
            {
                // ---- 4, shoot held (state 2 once in class 14)
                if (readClass(14u) == 14u)
                {
                    hit(A_Hold_Class14);
                    setStep(2u);
                }
                else
                {
                    hit(A_Hold_Shot);
                    orPressed(0x8000u);
                }
            }
            else if (label == kStDuel)
            {
                // ---- 2, the duel (class 27)
                if (readClass(27u) != 27u)
                {
                    hit(A_Duel_NotClass27);
                    g.write<uint8_t>(p + kChaseStep, 0);
                    PES6_BACK(0x009716BCu, 0x00971460u);
                }
                else
                {
                    enum { AtSquad, AtDistance, AtClose, AtHigh } at_ = AtSquad;
                    if (breakaway() != 0u)
                    {
                        // in a breakaway only within the reach^2 (+0x124)
                        const uint8_t team = g.read<uint8_t>(p + kTeam), slot = g.read<uint8_t>(p + kSlot);
                        const uint32_t squad = squadOf(team, slot);
                        const uint32_t dist = g.read<uint32_t>(p + kDuelDistance);
                        R.s32(s2, dist); // footprint
                        R.s32(v0, kSquads + team * kSquadTeamStride);
                        R.s32(a2, uint32_t(slot) * 105u);
                        R.s32(v1, uint32_t(team) * kSquadTeamStride);
                        R.s32(a0, uint32_t(slot) * kSquadPlayerStride);
                        R.s32(s3, squad);
                        R.s32(s1, uint32_t(g.read<uint8_t>(squad + 0x86u) & 1u) << 10);
                        R.s32(a1, 30u);
                        R.ze32(v0, g.read<uint8_t>(squad + 0x7Au));
                        R.u64(a0, R(v0) & 0x7Fu);
                        R.u64(v1, g.read<uint8_t>(squad + 0x86u) & 1u);
                        PES6_CALL(fnScaled, 0x009715B4u);
                        {
                            const uint8_t ability = g.read<uint8_t>(squad + 0x7Au);
                            const uint32_t r1 = R.u32(v0) * 10u + uint32_t(T.reachBase);
                            R.ze32(v1, ability); // footprint
                            R.s32(a0, R.u32(v0) << 2);
                            R.s32(v0, r1);
                            R.s32(a1, 30u);
                            R.s32(s1, R.u32(s1) + r1);
                            R.u64(a0, ability & 0x7Fu);
                        }
                        PES6_CALL(fnScaled, 0x009715D8u);
                        {
                            const uint8_t bit = g.read<uint8_t>(squad + 0x86u) & 1u;
                            const uint32_t r2 = R.u32(v0) * 10u + uint32_t(T.reachBase);
                            R.s32(a0, r2); // footprint
                            const uint32_t reach2 = (uint32_t(bit) << 10) + r2;
                            const int64_t prod = int64_t(int32_t(R.u32(s1))) * int64_t(int32_t(reach2));
                            c->lo = uint64_t(int64_t(int32_t(prod)));
                            c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
                            R.s32(v1, uint32_t(int32_t(prod)));
                            R.u64(at, R(s2) < R(v1) ? 1u : 0u);
                        }
                        if (R(at) == 0u)
                        {
                            hit(A_Duel_OutOfReach);
                            PES6_BACK(0x00971608u, 0x009713C4u);
                            at_ = AtHigh;
                        }
                        else
                        {
                            hit(A_Duel_Reach);
                            R.ze32(a2, g.read<uint8_t>(p + kTeam));
                            PES6_BACK(0x00971610u, 0x0097133Cu);
                        }
                    }
                    else
                        R.ze32(a2, g.read<uint8_t>(p + kTeam));
                    if (at_ == AtSquad)
                    {
                        // may he go for it: squad +0x86 bit 0, or one of two dice (label 0x97133C)
                        const uint32_t team = R.u32(a2);
                        const uint8_t slot = g.read<uint8_t>(p + kSlot);
                        const uint32_t squad = squadOf(team, slot);
                        R.s32(a1, kSquads); // footprint
                        R.s32(a2, team * 105u);
                        R.s32(a0, squad);
                        const uint8_t bit = g.read<uint8_t>(squad + 0x86u) & 1u;
                        R.u64(v1, bit);
                        if (bit != 0u)
                        {
                            hit(A_Duel_Bit);
                            at_ = AtDistance;
                        }
                        else
                        {
                            R.ze32(v0, g.read<uint8_t>(squad + 0x81u));
                            R.s32(a1, 40u);
                            R.u64(a0, R(v0) & 0x7Fu);
                            PES6_CALL(fnScaled, 0x00971620u);
                            R.u64(a0, uint64_t(int64_t(int16_t(R(v0) & 0xFFFFu))));
                            PES6_CALL(fnChance, 0x0097162Cu);
                            if (R(v0) != 0u)
                            {
                                hit(A_Duel_Dice1);
                                PES6_BACK(0x00971634u, 0x00971388u);
                                at_ = AtDistance;
                            }
                            else
                            {
                                const uint8_t team2 = g.read<uint8_t>(p + kTeam), slot2 = g.read<uint8_t>(p + kSlot);
                                const uint32_t squad2 = squadOf(team2, slot2);
                                R.s32(a2, uint32_t(team2) * 105u); // footprint
                                R.s32(a0, kSquads);
                                R.s32(a1, 30u);
                                R.s32(v1, kSquads + team2 * kSquadTeamStride);
                                R.ze32(v0, g.read<uint8_t>(squad2 + 0x78u));
                                R.u64(a0, R(v0) & 0x7Fu);
                                PES6_CALL(fnScaled, 0x00971684u);
                                R.u64(a0, uint64_t(int64_t(int16_t(R(v0) & 0xFFFFu))));
                                PES6_CALL(fnChance, 0x00971690u);
                                if (R(v0) == 0u)
                                {
                                    hit(A_Duel_NoDice);
                                    PES6_BACK(0x00971698u, 0x009713C4u);
                                    at_ = AtHigh;
                                }
                                else
                                {
                                    hit(A_Duel_Dice2);
                                    R.s32(v1, g.read<uint32_t>(p + kDuelDistance));
                                    PES6_BACK(0x009716A0u, 0x0097138Cu);
                                    at_ = AtClose;
                                }
                            }
                        }
                    }
                    if (at_ == AtDistance)
                    {
                        R.s32(v1, g.read<uint32_t>(p + kDuelDistance)); // (label 0x971388)
                        at_ = AtClose;
                    }
                    bool done = false;
                    if (at_ == AtClose)
                    {
                        // close and facing it: state 5 (label 0x97138C)
                        R.s32(at, T.closeDistance);
                        R.u64(at, R(v1) < uint64_t(int64_t(int32_t(T.closeDistance))) ? 1u : 0u);
                        if (R(at) != 0u)
                        {
                            R.ze32(a1, g.read<uint16_t>(p + kMoveDir));
                            R.ze32(a0, g.read<uint16_t>(p + kGoalBearing));
                            PES6_CALL(fnHeadingDistance, 0x009713A0u);
                            R.u64(v1, R(v0) & 0xFFFFu);
                            R.u64(at, int64_t(R(v1)) < T.closeTurn ? 1u : 0u);
                            if (R(at) != 0u)
                            {
                                hit(A_Duel_Close);
                                setStep(5u);
                                done = true;
                            }
                        }
                    }
                    if (!done)
                    {
                        // the ball high: 0x9F42B0 (label 0x9713C4)
                        const uint32_t ball = g.read<uint32_t>(kBallPtr);
                        R.s32(a0, ball); // footprint
                        R.fconst(0, v1, T.highBall);
                        c->f[1] = g.read<float>(ball + 0x14u);
                        const bool high = FPU_C_OLT_S(c->f[1], c->f[0]);
                        R.fcc(high);
                        if (high)
                        {
                            hit(A_Duel_High);
                            R.u64(a0, R(s0));
                            R.s32(a1, 336u);
                            PES6_CALL(fnLookOut, 0x009716ACu);
                            g.write<uint32_t>(p + kLookOut, R.u32(v0));
                            PES6_BACK(0x009716B4u, 0x009713E0u);
                        }
                        // in a breakaway, shoot not pressed, little space toward +0x120: steer there, nothing else
                        if (breakaway() != 0u)
                        {
                            R.s32(v1, g.read<uint32_t>(p + kPressed));
                            R.u64(v1, R(v1) & 0x8000u);
                            if (R(v1) == 0u)
                            {
                                R.ze32(a0, g.read<uint16_t>(p + kGoalBearing));
                                PES6_CALL(fnSpace, 0x00971408u);
                                R.u64(v1, R(v0) & 0xFFu);
                                R.u64(at, int64_t(R(v1)) < T.spaceBelow ? 1u : 0u);
                                if (R(at) != 0u)
                                {
                                    hit(A_Duel_Space);
                                    R.ze32(a0, g.read<uint16_t>(p + kGoalBearing));
                                    PES6_CALL(fnStickBits, 0x00971420u);
                                    R.s32(v1, g.read<uint32_t>(p + kButtons));
                                    R.u64(v1, R(v1) | R(v0));
                                    g.write<uint32_t>(p + kButtons, R.u32(v1));
                                    return finish();
                                }
                                hit(A_Duel_NoSpace);
                            }
                        }
                    }
                }
            }
            else
                hit(A_StateNone);

            // ---- the tail: class 7 ends the header; the stick toward the ball unless shoot is pressed (0x971460)
            if (readClass(7u) == 7u)
            {
                hit(A_TailClass7);
                g.write<uint8_t>(p + kChaseStep, 0);
                const uint8_t cooldown = g.read<uint8_t>(kTicks8);
                R.ze32(v1, cooldown); // footprint
                g.write<uint8_t>(p + kChaseTimer, cooldown);
                PES6_BACK(0x009716D0u, 0x00971470u);
            }
            R.s32(v1, g.read<uint32_t>(p + kPressed));
            R.u64(v1, R(v1) & 0x8000u);
            if (R(v1) == 0u)
            {
                hit(A_TailStick);
                if (stick(0x009716D8u, 0x009716E0u) == Result::Resumed)
                    return Result::Resumed;
                PES6_BACK(0x009716F0u, 0x00971480u);
            }
            else
                hit(A_TailPressed);
            return finish();
        }
#undef PES6_CALL
#undef PES6_BACK
    }

    void addAiAirRewrites()
    {
        Rewrite spot{"Pes6AiMark_GoalSideSpot", "aibhv", 0x0090BD80u, &goalSideSpot, false, 4000000, 200000, 1024, 0, {}};
        spot.image = "training_free";
        spot.wholeRam = true;
        add(spot);
        Rewrite air{"Pes6AiBhv_ChaseAir", "aibhv", 0x00970F70u, &chaseAir, false, 4000000, 200000, 1024, 0, {}};
        air.image = "game";
        air.wholeRam = true;
        add(air);
    }
}
