// The team AI's threat rating (docs/GAME_AI.md §11.1), rewritten readable, group aiteam (part of the "Classic AI,
// deciphered" variant PES6_REWRITE=aiclassic), in the training_free overlay:
//   0x911160  Pes6AiJob_ThreatRating  (list 1 phase DC: +0x1D4 of every attacker, 0..3; the defenders' countdown)
//
// How it is written: as ai_jobs.cpp. The logic reads as the game does it, one helper per rule set; every call goes
// through the function table, every taken backward branch is a real checkpoint (with the registers live at its
// target; the out-of-line blocks branch back to the loop ends), the frame and the callee-saved registers (s0, s1, f20,
// f21) are the original's at every call. Several callees are leaf functions (0x905220, 0x9047D0, 0x983610, 0x2AE670,
// 0xBEEA30, 0x9975E0), so every scratch register the original writes is mirrored ("footprint" lines, no game logic).
#include "ai_threat.h"
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        ThreatTuning g_threat;
    }
    ThreatTuning &threatTuning() { return g_threat; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordStride = 0x240u; // the match players, by id % 23
        constexpr uint32_t kLines = 0x00591E00u;        // the base register of the side tables below
        constexpr uint32_t kBallOwner = 0x00591E4Cu;    // u8: the id on the ball, 0 = none
        constexpr uint32_t kRestartTaker = 0x00591E4Du; // u8: the set piece's taker [?]
        constexpr uint32_t kFirstMan = 0x00591E4Fu;     // u8[2][2]: per side the first man to the ball (+ 2 * side)
        constexpr uint32_t kFrontX = 0x00591E80u;       // float[2] by side: the side's most advanced outfielder's x
        constexpr uint32_t kBackX = 0x00591E88u;        // float[2] by side: written by 0x907230 with the lines [?]
        constexpr uint32_t kLineX = 0x00591E90u;        // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kRestart = 0x00591F24u;      // u8: the restart kind (2, 3, 6: a set-piece spot)
        constexpr uint32_t kTicks3 = 0x005926DFu, kTicks6 = 0x005926E2u; // u8: frames -> ticks (3, 6)
        constexpr uint32_t kTactics = 0x005A2020u, kTacticsStride = 360u; // per team: +335, +355 for 0x290B80 [?]
        constexpr uint32_t kThreatWarmup = 0x00CB52C8u; // u8: +1 per call to 255 (the jobs' gate G)
        constexpr uint32_t kThreatCalls = 0x00CB5352u;  // u8: +1 per call (wraps): the defenders' countdown clock
        constexpr uint32_t kPointX = 0x00CB531Cu;       // float: the positioning output, here "where he will be"
        constexpr uint32_t kBallPtr = 0x003E7574u;      // *(gp - 32252): the ball object (+0x10 x, +0x18 z)
        constexpr uint32_t kBy14 = 0x92492493u;         // the multiplier of x / 14
        // the player record
        constexpr uint32_t kId = 0x00u, kTeam = 0x12u, kSide = 0x13u, kDir = 0x14u, kAimX = 0x6Cu, kX = 0xE0u,
                           kZ = 0xE8u, kVelX = 0xF0u, kThreat = 0x1D4u, kDecision = 0x1DDu;
        constexpr uint8_t kSetPieceDecision = 3u, kWasThreat = 255u;
        // the frame (80 bytes): f20 +0, f21 +4, s0 +16, s1 +32, ra +48; the ball's (or the set piece's) point
        constexpr uint32_t kFrame = 80u, kBallZ = 72u, kBallX = 76u;

        // the functions it calls
        constexpr uint32_t fnFirstOutfield = 0x98EC40u;  // (0: the team with the ball, 1: without): its first outfield record
        constexpr uint32_t fnBallPast6016 = 0x98F410u;   // (p): the ball (as p's team sees it) past +-6016 ahead
        constexpr uint32_t fnPhaseOf = 0x98ED30u;        // (id): MatchPlayer::teamPhase
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;        // (p): the player takes part
        constexpr uint32_t fnUnmarkedRun = 0x905220u;    // (p): class 5 with +0x18 = 0x81/0x82, leaf
        constexpr uint32_t fnOpenToGoal = 0x905270u;     // (p): nobody of the opponents in his lane to goal (1/2), 0 = blocked [?]
        constexpr uint32_t fnBlend10 = 0x983610u;        // (f12 a, f13 b, f14 w): (a (10 - w) + b w) / 10, leaf
        constexpr uint32_t fnTeamValue = 0x290B80u;      // (a, b): a team table lookup [?]
        constexpr uint32_t fnIsRunner = 0x9047D0u;       // (p): p is one of the runners 0xCB5301..03 (tasks 9-11), leaf
        constexpr uint32_t fnTicks = 0x2AE670u;          // (n): frames -> ticks, leaf
        constexpr uint32_t fnWidestOnFlank = 0x90D0B0u;  // (side, flank): the id of the widest attacker on that flank, 0 = none
        constexpr uint32_t fnInPlay = 0xA07B40u;         // the ball in play
        constexpr uint32_t fnInOpponentBox = 0x98F290u;  // (p): dir * x > 9241 and |z| < 5160
        constexpr uint32_t fnSetPiecePoint = 0xB798F0u;  // (&x, &z, taker): the set piece's spot
        constexpr uint32_t fnInSetPieceList = 0xBEEA30u; // (p): his id is one of the 3 bytes 0xCBBE51..53, leaf [?]
        constexpr uint32_t fnDistance = 0x9B33A0u;       // (p, x, z): a distance measure to the point (squared) [?]
        constexpr uint32_t fnCanAct = 0x9975E0u;         // (p): his info +0x2C set and class not 255/79/70/20/17, leaf [?]

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, s0 = 16, s1 = 17, spr = 29, ra = 31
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
            // c.lt.s / c.le.s: the condition bit, returned
            bool lt(int a, int b)
            {
                const bool v = FPU_C_OLT_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            bool le(int a, int b)
            {
                const bool v = FPU_C_OLE_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
        };
        // div rs, rt as the recompiled code does it (LO, HI; a zero divisor leaves the R5900's values)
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
        // r / 14 by the multiply (mult 0x92492493, (hi + r) >> 3, + the sign bit): LO/HI as mult leaves them
        int32_t byFourteen(R5900Context *c, uint32_t r)
        {
            const int64_t prod = int64_t(int32_t(kBy14)) * int64_t(int32_t(r));
            c->lo = uint64_t(int64_t(int32_t(prod)));
            c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
            return (int32_t(uint32_t(prod >> 32) + r) >> 3) + int32_t(r >> 31);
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
// the same inside a helper returning bool (false: stopped, the caller returns Resumed)
#define PES6_CALL_B(target, site)                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return false;                                                                                              \
    } while (0)
#define PES6_BACK_B(branchPc, head)                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return false;                                                                                              \
    } while (0)

        // =============================================================================================================
        // 0x911160 Pes6AiJob_ThreatRating (team job, list 1 phase DC; a0, the job period, is never read)
        //   The point: the ball, or for restarts 2, 3, 6 the set piece's spot (0xB798F0). 0xCB52C8 + 1 (to 255),
        //   0xCB5352 + 1.
        //   1. Defenders (the team without the ball), every ticks(3)-th call: +0x1D4 - 1 (not below 0); in the zone
        //      (0x98F410, dir * x > 7961, |z| < 4392) only every ticks(6)-th call as well.
        //   2. Attackers (the team with the ball): a 3 who is not his side's first man becomes 255 ("was dangerous":
        //      more reach this time), everybody else 0. Then by the attacking team's phase (the first outfielder's):
        //      4/5 (deep, rateDeep): only men in the opponents' half, not on the ball: 3 on an unmarked run
        //        (0x905220); 3 with the predicted x (aim + 2 x) / 3 + 24 vx within 1536 (+ (|line| - 9241) 2/3 beyond
        //        a high line, + 1024 when 255 or else + 512 with an open lane 0x905270) of the line and |z| < 5160;
        //        wide: 2 when |blend10(z, -ball z / 2, 1)| < 5672; 2 when x * dir > 7449 - (13465 - |ball x|) / 3
        //        and |z| < 3368; 1 when x * dir > 6544 - 512 v / 14 (v: the opponents' tactics value 0x290B80);
        //      2/3 (middle, rateMiddle): in the opponents' half, not the first man: 3 on an unmarked run; 3 in
        //        decision 13 ahead of the ball; 3 with the predicted x within 2048 (+ (|line| - 9241) / 2, + 1024
        //        when 255) of the line, not more than 1024 behind the ball, |blend10(z, -ball z / 2, 2)| < 3368;
        //        a runner (0xCB5301..03) within 2048 of the ball on the ball's side (z sign): 2; within 2048 of the
        //        ball and an open lane: 3; within 2048 of the line or of his own front: 3; |blend10(z, -ball z, 1)| <
        //        5160, ahead of the ball - 2048 and of 0x591E88[side]: 2; where he will be (x + vx ticks(44) when
        //        running forward) past the ball: 2; else 1 when |z - ball z| <= 5120 + 512 v/14, not more than
        //        768 v/14 behind the ball, and beyond 3272 - 512 v/14;
        //      0/1 (high, rateHigh): not the first man: 3 on an unmarked run; within 2048 (+ 1024 when 255) of the
        //        ball and an open lane: 3; (aim + 2 x) / 3 within 2560 (+ 1024) of the line or of his front: 3;
        //        |z| < 5160, ahead of the ball - 2048 and of 0x591E88[side]: 2; a runner on the ball's side: 1;
        //        running forward and where he will be not more than 512 v/14 behind the ball: 1.
        //   3. The widest attacker of each flank (0x90D0B0) gets 1 if he has nothing; the 255 left become 0.
        //   4. Dead ball (0xA07B40 = 0): men in the opponents' box (0x98F290) get 3. Restart 2: see rateFreeKick.
        //   5. Men who cannot act (0x9975E0 = 0) get 0.
        enum ThreatPath : int
        {
            P_RestartPoint, P_BallPoint, P_WarmupCount, P_WarmupFull, P_CountdownTick, P_DefZone, P_DefZoneTick,
            P_DefCountdown, P_DefAtZero, P_LastThreat, P_PhaseDeep, P_PhaseMiddle, P_PhaseHigh,
            D_NotOnPitch, D_OwnHalf, D_OnBall, D_Run3, D_HighLine, D_WasThreat, D_OpenLane, D_Line3, D_Wide2, D_WideOut,
            D_Ahead2, D_Flank1, D_None,
            M_NotOnPitch, M_OwnHalf, M_FirstMan, M_Run3, M_OneTwo3, M_HighLine, M_WasThreat, M_Line3, M_RunnerSide2,
            M_OpenLane3, M_NearLine3, M_NearFront3, M_Ahead2, M_Lead, M_PastBall2, M_Wide, M_Behind, M_Shallow, M_Deep1,
            H_NotOnPitch, H_FirstMan, H_Run3, H_WasThreat, H_OpenLane3, H_Line3, H_Front3, H_Ahead2, H_RunnerSide1,
            H_Lead, H_NotRunning, H_Behind, H_Deep1,
            P_WidestLeft, P_WidestRight, P_Widest255, P_ClearExcluded, P_NotInPlay, P_DeadInBox3, P_FreeKick,
            F_Taker0, F_NotIn3, F_ListNear3, F_ListBehind0, F_ListFar1, F_NotInList0, F_DeepList3, F_DeepDrop1,
            F_DeepKeep, P_CannotAct0, P_Count
        };
        const char *const kThreatNames[P_Count] = {
            "restartPoint", "ballPoint", "warmupCount", "warmupFull", "countdownTick", "defZone", "defZoneTick",
            "defCountdown", "defAtZero", "lastThreat", "phaseDeep", "phaseMiddle", "phaseHigh",
            "d.notOnPitch", "d.ownHalf", "d.onBall", "d.run3", "d.highLine", "d.wasThreat", "d.openLane", "d.line3",
            "d.wide2", "d.wideOut", "d.ahead2", "d.flank1", "d.none",
            "m.notOnPitch", "m.ownHalf", "m.firstMan", "m.run3", "m.oneTwo3", "m.highLine", "m.wasThreat", "m.line3",
            "m.runnerSide2", "m.openLane3", "m.nearLine3", "m.nearFront3", "m.ahead2", "m.lead", "m.pastBall2",
            "m.wide", "m.behind", "m.shallow", "m.deep1",
            "h.notOnPitch", "h.firstMan", "h.run3", "h.wasThreat", "h.openLane3", "h.line3", "h.front3", "h.ahead2",
            "h.runnerSide1", "h.lead", "h.notRunning", "h.behind", "h.deep1",
            "widestLeft", "widestRight", "widest255", "clearExcluded", "notInPlay", "deadInBox3", "freeKick",
            "f.taker0", "f.notIn3", "f.listNear3", "f.listBehind0", "f.listFar1", "f.notInList0", "f.deepList3",
            "f.deepDrop1", "f.deepKeep", "cannotAct0"};
        uint64_t g_threatHits[P_Count];
        const Coverage g_threatCov{"0x911160 Pes6AiJob_ThreatRating", kThreatNames, g_threatHits, P_Count};
        void hit(int path) { ++g_threatHits[path]; }

        // ---- shared blocks (the same code at several addresses)
        // the loops' step: rt = (s0 + 1) & 0xFFFF < 10, s1 += 0x240 (the delay slot); true = one more player
        bool nextPlayer(Cpu &R, int rt)
        {
            R.s32(rt, R.u32(s0) + 1u);
            R.u64(s0, R(rt) & 0xFFFFu);
            R.u64(rt, int64_t(R(s0)) < 10 ? 1u : 0u);
            R.s32(s1, R.u32(s1) + kRecordStride);
            return R(rt) != 0u;
        }
        // +0x1D4 = v (li v0, v; sb)
        void rate(Guest &g, Cpu &R, uint32_t p, uint8_t v)
        {
            R.s32(v0, v);
            g.write<uint8_t>(p + kThreat, v);
        }
        // x * dir < 0: in his own half
        bool inOwnHalf(Guest &g, Cpu &R, uint32_t p)
        {
            R5900Context *c = R.c;
            c->f[1] = g.read<float>(p + kX);
            R.fbits(0, 0u);
            c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
            return R.lt(1, 0);
        }
        // his side's first man to the ball
        bool isFirstMan(Guest &g, Cpu &R, uint32_t p)
        {
            const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + kId);
            const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
            R.s32(v1, uint32_t(side) << 1); // footprint
            R.ze32(a0, id);
            R.ze32(v0, first);
            return id == first;
        }
        // a runner (0xCB5301..03) not more than behindBall behind the ball, on the ball's side of the pitch (the signs
        // of z and the ball's z, 0 counted positive)
        bool runnerOnBallSide(Guest &g, Cpu &R, const ai::ThreatTuning &T, uint32_t sp, uint32_t p)
        {
            R5900Context *c = R.c;
            c->f[0] = g.read<float>(sp + kBallX);
            R.s32(v0, bitsOf(T.behindBall));
            c->f[3] = g.read<float>(p + kX);
            c->f[2] = T.behindBall;
            R.fbits(1, 0u);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
            c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[21]));
            if (!R.lt(0, 2))
                return false;
            c->f[0] = g.read<float>(p + kZ);
            R.s32(v1, R.lt(0, 1) ? 0xFFFFFFFFu : 1u);
            c->f[1] = g.read<float>(sp + kBallZ);
            R.fbits(0, 0u);
            R.s32(v0, R.lt(1, 0) ? 0xFFFFFFFFu : 1u);
            return R(v0) == R(v1);
        }
        // the opponents' tactics value: 0x290B80(byte 335 + 33, byte 355) of the table 0x5A2020 + 360 (team ^ 1)
        bool teamValue(Guest &g, Cpu &R, uint32_t p, uint32_t site)
        {
            R5900Context *c = R.c;
            const uint8_t team = g.read<uint8_t>(p + kTeam);
            const uint32_t table = kTactics + kTacticsStride * (team ^ 1u);
            const uint8_t first = g.read<uint8_t>(table + 335u), second = g.read<uint8_t>(table + 355u);
            R.s32(v1, table); // footprint
            R.s32(v0, first + 33u);
            R.ze32(a1, second);
            R.u64(a0, (first + 33u) & 0xFFu);
            PES6_CALL_B(fnTeamValue, site);
            return true;
        }
        // where he will be: 0xCB531C = x, + vx x ticks(leadFrames) when running forward (vx * dir > 0); the ticks call
        // at site, then the join back to resume (a backward branch at backPc)
        bool leadPoint(Guest &g, Cpu &R, const ai::ThreatTuning &T, uint32_t p, uint32_t site, uint32_t backPc,
                       uint32_t resume, int path)
        {
            R5900Context *c = R.c;
            c->f[1] = g.read<float>(p + kX);
            R.s32(v0, kPointX & 0xFFFF0000u); // footprint
            R.fbits(0, 0u);
            g.write<float>(kPointX, c->f[1]);
            c->f[1] = g.read<float>(p + kVelX);
            c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
            if (R.le(1, 0))
                return true;
            hit(path);
            R.s32(a0, uint32_t(T.leadFrames));
            PES6_CALL_B(fnTicks, site);
            const int32_t ticks = int32_t(R.u32(v0));
            R.fint(0, ticks);
            c->f[2] = g.read<float>(p + kVelX);
            c->f[3] = FPU_CVT_S_W(ticks);
            R.s32(v0, kPointX & 0xFFFF0000u); // footprint
            c->f[1] = g.read<float>(kPointX);
            R.fbits(0, 0u);
            c->f_acc = FPU_ADD_S(c->f[0], c->f[1]);
            c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
            g.write<float>(kPointX, c->f[0]);
            PES6_BACK_B(backPc, resume);
            return true;
        }

        // ---- 1. the defenders' countdown (from 0x911200)
        bool defenderCountdown(Guest &g, const ai::ThreatTuning &T)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            R.s32(a0, 1u);
            PES6_CALL_B(fnFirstOutfield, 0x00911200u);
            R.u64(s1, R(v0));
            R.u64(s0, 0);
            for (;;)
            {
                const uint32_t p = R.u32(s1);
                R.u64(a0, R(s1));
                PES6_CALL_B(fnBallPast6016, 0x00911210u);
                bool every = true; // the plain countdown (label 0x9112C8)
                if (R(v0) != 0u)
                {
                    const int16_t dir = g.read<int16_t>(p + kDir);
                    R.s32(v1, uint32_t(int32_t(dir)));
                    R.fconst(0, v0, T.defenderDeepX);
                    c->f[1] = g.read<float>(p + kX);
                    R.fint(2, dir);
                    c->f[2] = FPU_CVT_S_W(int32_t(dir));
                    c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                    if (!R.le(1, 0))
                    {
                        // |z| as an integer
                        c->f[0] = g.read<float>(p + kZ);
                        int32_t z = FPU_CVT_W_S(c->f[0]);
                        R.fint(0, z);
                        R.s32(v0, uint32_t(z));
                        if (z <= 0)
                        {
                            z = int32_t(0u - uint32_t(z));
                            R.s32(v0, uint32_t(z));
                        }
                        R.fint(0, z);
                        c->f[1] = FPU_CVT_S_W(z);
                        R.fconst(0, v0, T.defenderWidth);
                        if (R.lt(1, 0))
                        {
                            hit(P_DefZone);
                            every = false;
                            const uint8_t calls = g.read<uint8_t>(kThreatCalls), period = g.read<uint8_t>(kTicks6);
                            R.s32(v1, kThreatCalls & 0xFFFF0000u); // footprint
                            R.s32(v0, kTicks6 & 0xFFFF0000u);
                            R.ze32(v1, calls);
                            R.ze32(v0, period);
                            divide(c, calls, period);
                            R.u64(v0, c->hi);
                            if (R(v0) == 0u)
                            {
                                hit(P_DefZoneTick);
                                every = true;
                            }
                        }
                    }
                }
                if (every)
                {
                    const uint8_t t = g.read<uint8_t>(p + kThreat);
                    R.ze32(v0, t);
                    if (t != 0u)
                    {
                        hit(P_DefCountdown);
                        R.s32(v0, t - 1u);
                        g.write<uint8_t>(p + kThreat, uint8_t(t - 1u));
                    }
                    else
                        hit(P_DefAtZero);
                }
                if (!nextPlayer(R, v0))
                    return true;
                PES6_BACK_B(0x009112E8u, 0x00911210u);
            }
        }

        // ---- 2. last call's dangerous men (3, not the first man) become 255, the others 0 (from 0x9112F0)
        bool markLastThreats(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            R.u64(a0, 0);
            PES6_CALL_B(fnFirstOutfield, 0x009112F0u);
            R.s32(a1, kLines);
            R.u64(t0, 0);
            R.s32(a0, kWasThreat);
            R.s32(a3, 3u);
            for (;;)
            {
                const uint32_t p = R.u32(v0);
                const uint8_t t = g.read<uint8_t>(p + kThreat);
                R.ze32(v1, t);
                bool was = false;
                if (t == 3u)
                {
                    const uint8_t side = g.read<uint8_t>(p + kSide), id = g.read<uint8_t>(p + kId);
                    const uint8_t first = g.read<uint8_t>(kFirstMan + 2u * side);
                    R.ze32(a2, id);
                    R.ze32(v1, first);
                    if (id != first)
                    {
                        hit(P_LastThreat);
                        g.write<uint8_t>(p + kThreat, kWasThreat);
                        was = true;
                    }
                }
                if (!was)
                {
                    g.write<uint8_t>(p + kThreat, 0);
                    PES6_BACK_B(0x00911B80u, 0x00911338u);
                }
                R.s32(v1, R.u32(t0) + 1u);
                R.u64(t0, R(v1) & 0xFFFFu);
                R.u64(v1, int64_t(R(t0)) < 10 ? 1u : 0u);
                R.s32(v0, R.u32(v0) + kRecordStride);
                if (R(v1) == 0u)
                    return true;
                PES6_BACK_B(0x00911344u, 0x0091130Cu);
            }
        }

        // ---- phases 4/5: the ball deep in the attacking half (one player, from 0x9113AC to the loop end 0x911CA0)
        bool rateDeep(Guest &g, const ai::ThreatTuning &T, uint32_t sp)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t p = R.u32(s1);
            R.u64(a0, R(s1));
            PES6_CALL_B(fnOnPitch, 0x009113ACu);
            if (R(v0) == 0u)
            {
                hit(D_NotOnPitch);
                return true;
            }
            if (inOwnHalf(g, R, p))
            {
                hit(D_OwnHalf);
                return true;
            }
            {
                const uint8_t id = g.read<uint8_t>(p + kId), owner = g.read<uint8_t>(kBallOwner);
                R.s32(v0, kLines & 0xFFFF0000u); // footprint
                R.ze32(v1, id);
                R.ze32(v0, owner);
                if (id == owner)
                {
                    hit(D_OnBall);
                    return true;
                }
            }
            R.u64(a0, R(s1));
            PES6_CALL_B(fnUnmarkedRun, 0x009113ECu);
            if (R(v0) != 0u)
            {
                hit(D_Run3);
                rate(g, R, p, 3);
                return true;
            }
            // the reach's margin f20: behind a high line, (|line| - highLine) x 2 / 3
            const uint8_t side = g.read<uint8_t>(p + kSide);
            const uint32_t other = (side ^ 1u) << 2;
            R.s32(v0, kLines + other); // footprint
            R.s32(v1, other);
            c->f[1] = g.read<float>(kLineX + other);
            c->f[2] = FPU_ABS_S(c->f[1]);
            R.fconst(0, v0, T.highLine);
            if (R.le(2, 0))
                R.fbits(20, 0u);
            else
            {
                hit(D_HighLine);
                c->f[1] = FPU_ABS_S(c->f[1]);
                R.s32(v1, bitsOf(T.deepLineGain));
                c->f[1] = FPU_SUB_S(c->f[1], c->f[0]);
                R.s32(v0, bitsOf(T.deepLineDiv));
                c->f[2] = T.deepLineGain;
                c->f[0] = T.deepLineDiv;
                c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
                c->f[20] = g.fdiv(c->f[1], c->f[0]);
            }
            // + 1024 for last call's dangerous man, else + 512 with an open lane to goal
            {
                const uint8_t t = g.read<uint8_t>(p + kThreat);
                R.ze32(v1, t);
                R.s32(v0, kWasThreat);
                if (t == kWasThreat)
                {
                    hit(D_WasThreat);
                    R.fconst(0, v0, T.wasThreatMargin);
                    c->f[20] = FPU_ADD_S(c->f[20], c->f[0]);
                }
                else
                {
                    R.u64(a0, R(s1));
                    PES6_CALL_B(fnOpenToGoal, 0x00911B98u);
                    if (R(v0) == 0u)
                        PES6_BACK_B(0x00911BA0u, 0x00911498u);
                    else
                    {
                        hit(D_OpenLane);
                        R.fconst(0, v0, T.openLaneMargin);
                        c->f[20] = FPU_ADD_S(c->f[20], c->f[0]);
                        PES6_BACK_B(0x00911BB0u, 0x00911498u);
                    }
                }
            }
            // the predicted x near the line (label 0x911498)
            R.fconst(5, v0, T.velLead);
            c->f[2] = g.read<float>(p + kAimX);
            R.fconst(3, v0, T.posShare);
            R.fbits(1, 0u);
            R.fconst(0, v0, T.shares);
            R.s32(v1, other);
            c->f[4] = g.read<float>(p + kX);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
            c->f[6] = g.read<float>(p + kVelX);
            R.s32(v0, kLines + other);
            c->f[2] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[4]));
            c->f[0] = g.fdiv(c->f[2], c->f[0]);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[0]);
            c->f[0] = g.read<float>(kLineX + other);
            c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[5], c->f[6]));
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.deepReach);
            c->f[0] = FPU_ADD_S(c->f[0], c->f[20]);
            if (R.lt(1, 0))
            {
                c->f[12] = g.read<float>(p + kZ);
                c->f[1] = FPU_ABS_S(c->f[12]);
                R.fconst(0, v0, T.centralWidth);
                if (R.lt(1, 0))
                {
                    hit(D_Line3);
                    rate(g, R, p, 3);
                    return true;
                }
                // wide: z a tenth toward the ball's mirrored half z (label 0x911BB8)
                R.s32(v0, bitsOf(T.deepWideBlend));
                c->f[0] = g.read<float>(sp + kBallZ);
                c->f[14] = T.deepWideBlend;
                c->f[0] = FPU_NEG_S(c->f[0]);
                c->f[13] = g.fdiv(c->f[0], c->f[3]);
                PES6_CALL_B(fnBlend10, 0x00911BD4u);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.fconst(0, v0, T.deepWideWidth);
                if (R.lt(1, 0))
                {
                    hit(D_Wide2);
                    rate(g, R, p, 2);
                    return true;
                }
                hit(D_WideOut);
                PES6_BACK_B(0x00911BF4u, 0x00911548u);
            }
            // well ahead and central (label 0x911548): x * dir > 7449 - (13465 - |ball x|) / 3, |z| < 3368
            c->f[0] = g.read<float>(sp + kBallX);
            c->f[2] = FPU_ABS_S(c->f[0]);
            R.s32(v0, bitsOf(T.deepAheadGoal));
            R.s32(v1, bitsOf(T.deepAheadDiv));
            c->f[1] = T.deepAheadGoal;
            c->f[0] = T.deepAheadDiv;
            c->f[1] = FPU_SUB_S(c->f[1], c->f[2]);
            R.s32(v0, bitsOf(T.deepAheadBase));
            c->f[1] = g.fdiv(c->f[1], c->f[0]);
            c->f[0] = T.deepAheadBase;
            c->f[2] = g.read<float>(p + kX);
            c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
            c->f[1] = FPU_MUL_S(c->f[2], c->f[21]);
            if (!R.le(1, 0))
            {
                c->f[0] = g.read<float>(p + kZ);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.fconst(0, v0, T.deepAheadWidth);
                if (R.lt(1, 0))
                {
                    hit(D_Ahead2);
                    rate(g, R, p, 2);
                    return true;
                }
            }
            // deep enough for the opponents' tactics (label 0x911C08): x * dir > 6544 - 512 v / 14
            if (!teamValue(g, R, p, 0x00911C3Cu))
                return false;
            {
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a1, r);
                R.s32(v0, kBy14);
                const int32_t q = byFourteen(c, r);
                R.s32(a0, r >> 31);
                R.u64(v1, c->hi);
                c->f[0] = g.read<float>(p + kX);
                const uint32_t step = uint32_t(q) * uint32_t(T.teamValueStep);
                R.s32(v1, step);
                R.s32(v0, uint32_t(T.deepFlankBase) - step);
                R.fbits(1, R.u32(v0));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
                c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                if (R.le(0, 1))
                {
                    hit(D_None);
                    return true;
                }
                hit(D_Flank1);
                rate(g, R, p, 1);
                return true;
            }
        }

        // ---- phases 2/3, the fallback of rateMiddle (from 0x911CC4; every rating branches back to 0x9117C0)
        bool rateMiddleRest(Guest &g, const ai::ThreatTuning &T, uint32_t sp, uint32_t p)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint8_t side = g.read<uint8_t>(p + kSide);
            const uint32_t own = uint32_t(side) << 2, other = (side ^ 1u) << 2;
            // a runner on the ball's side
            R.u64(a0, R(s1));
            PES6_CALL_B(fnIsRunner, 0x00911CC4u);
            if (R(v0) != 0u && runnerOnBallSide(g, R, T, sp, p))
            {
                hit(M_RunnerSide2);
                rate(g, R, p, 2);
                PES6_BACK_B(0x00911D40u, 0x009117C0u);
                return true;
            }
            // near the ball with an open lane to goal (label 0x911D48)
            c->f[0] = g.read<float>(sp + kBallX);
            R.s32(v0, bitsOf(T.behindBall));
            c->f[3] = g.read<float>(p + kX);
            c->f[2] = T.behindBall;
            R.fbits(1, 0u);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
            c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[21], c->f[3]));
            if (R.lt(0, 1))
            {
                R.u64(a0, R(s1));
                PES6_CALL_B(fnOpenToGoal, 0x00911DE4u);
                if (R(v0) != 0u)
                {
                    hit(M_OpenLane3);
                    rate(g, R, p, 3);
                    PES6_BACK_B(0x00911DF8u, 0x009117C0u);
                    return true;
                }
                PES6_BACK_B(0x00911DECu, 0x00911D78u);
            }
            // on the line, or level with his own front (label 0x911D78)
            R.ze32(a0, side);
            R.s32(v1, kLines);
            c->f[2] = g.read<float>(p + kX);
            R.s32(v0, kLines + other);
            c->f[0] = g.read<float>(kLineX + other);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[0] = FPU_ABS_S(c->f[0]);
            R.fconst(1, v0, T.nearLine);
            if (R.lt(0, 1))
            {
                hit(M_NearLine3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x00911E00u, 0x009117C0u);
                return true;
            }
            R.s32(v0, kLines + own);
            c->f[0] = g.read<float>(kFrontX + own);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[0] = FPU_ABS_S(c->f[0]);
            if (R.lt(0, 1))
            {
                hit(M_NearFront3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x00911DDCu, 0x009117C0u);
                return true;
            }
            // central (z a tenth toward the ball's mirrored z), ahead of the ball - 2048 and of his back (label 0x911E08)
            c->f[0] = g.read<float>(sp + kBallZ);
            R.s32(v0, bitsOf(T.middleWideBlend));
            c->f[12] = g.read<float>(p + kZ);
            c->f[14] = T.middleWideBlend;
            c->f[13] = FPU_NEG_S(c->f[0]);
            PES6_CALL_B(fnBlend10, 0x00911E14u);
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.centralWidth);
            if (R.lt(1, 0))
            {
                c->f[1] = g.read<float>(sp + kBallX);
                R.s32(v0, bitsOf(T.behindBall));
                c->f[2] = g.read<float>(p + kX);
                c->f[0] = T.behindBall;
                c->f[1] = FPU_MUL_S(c->f[21], c->f[1]);
                c->f[2] = FPU_MUL_S(c->f[21], c->f[2]);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                if (R.lt(0, 2))
                {
                    R.s32(v1, own);
                    R.s32(v0, kLines + own);
                    c->f[0] = g.read<float>(kBackX + own);
                    c->f[0] = FPU_MUL_S(c->f[21], c->f[0]);
                    if (R.lt(0, 2))
                    {
                        hit(M_Ahead2);
                        rate(g, R, p, 2);
                        PES6_BACK_B(0x00911E94u, 0x009117C0u);
                        return true;
                    }
                }
            }
            // where he will be (label 0x911E9C), past the ball (label 0x911EC4)
            if (!leadPoint(g, R, T, p, 0x00911EF0u, 0x00911F20u, 0x00911EC4u, M_Lead))
                return false;
            R.s32(v0, kPointX & 0xFFFF0000u); // footprint
            c->f[1] = g.read<float>(sp + kBallX);
            c->f[0] = g.read<float>(kPointX);
            c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
            if (R.lt(1, 0))
            {
                hit(M_PastBall2);
                rate(g, R, p, 2);
                PES6_BACK_B(0x00911EE8u, 0x009117C0u);
                return true;
            }
            c->f[1] = g.read<float>(p + kZ);
            // a threat (1): close enough across (label 0x911F28) ...
            c->f[0] = g.read<float>(sp + kBallZ);
            c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
            c->f[20] = FPU_ABS_S(c->f[0]);
            if (!teamValue(g, R, p, 0x00911F68u))
                return false;
            {
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a1, r);
                R.s32(v0, kBy14);
                const int32_t q = byFourteen(c, r);
                R.s32(a0, r >> 31);
                R.u64(v1, c->hi);
                R.fconst(0, v0, T.laneWidthBase);
                R.s32(v0, uint32_t(q) * uint32_t(T.teamValueStep));
                R.fbits(1, R.u32(v0));
                c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                if (!R.le(20, 0))
                {
                    hit(M_Wide);
                    PES6_BACK_B(0x00911FB8u, 0x009117C0u);
                    return true;
                }
            }
            // ... not too far behind the ball ...
            if (!teamValue(g, R, p, 0x00911FF4u))
                return false;
            {
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a1, r);
                R.s32(v0, kBy14);
                const int32_t q = byFourteen(c, r);
                R.s32(a0, r >> 31);
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                c->f[0] = g.read<float>(kPointX);
                c->f[1] = g.read<float>(sp + kBallX);
                R.s32(v1, uint32_t(q));
                R.s32(v0, uint32_t(q) * uint32_t(T.behindStep));
                R.fbits(2, R.u32(v0));
                c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
                c->f[2] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
                c->f[1] = FPU_SUB_S(c->f[1], c->f[2]);
                if (R.lt(0, 1))
                {
                    hit(M_Behind);
                    PES6_BACK_B(0x00912054u, 0x009117C0u);
                    return true;
                }
            }
            // ... and far enough up the pitch
            if (!teamValue(g, R, p, 0x00912090u))
                return false;
            {
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a2, r);
                R.s32(v0, kBy14);
                const int32_t q = byFourteen(c, r);
                R.s32(a1, r >> 31);
                R.u64(a0, c->hi);
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                c->f[0] = g.read<float>(kPointX);
                R.s32(v1, uint32_t(T.farBase));
                R.s32(v0, uint32_t(T.farBase) - uint32_t(q) * uint32_t(T.teamValueStep));
                R.fbits(1, R.u32(v0));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
                c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                if (R.le(0, 1))
                {
                    hit(M_Shallow);
                    PES6_BACK_B(0x009120E8u, 0x009117C0u);
                    return true;
                }
            }
            hit(M_Deep1);
            rate(g, R, p, 1);
            PES6_BACK_B(0x009120F4u, 0x009117C0u);
            return true;
        }

        // ---- phases 2/3: the ball in the middle (one player, from 0x9115CC to the loop end 0x9117C0)
        bool rateMiddle(Guest &g, const ai::ThreatTuning &T, uint32_t sp)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t p = R.u32(s1);
            R.u64(a0, R(s1));
            PES6_CALL_B(fnOnPitch, 0x009115CCu);
            if (R(v0) == 0u)
            {
                hit(M_NotOnPitch);
                return true;
            }
            if (inOwnHalf(g, R, p))
            {
                hit(M_OwnHalf);
                return true;
            }
            if (isFirstMan(g, R, p))
            {
                hit(M_FirstMan);
                return true;
            }
            R.u64(a0, R(s1));
            PES6_CALL_B(fnUnmarkedRun, 0x0091161Cu);
            if (R(v0) != 0u)
            {
                hit(M_Run3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x00911CBCu, 0x009117C0u);
                return true;
            }
            // the one-two runner ahead of the ball
            {
                const uint8_t dec = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, dec);
                R.s32(v0, T.oneTwoDecision);
                if (dec == T.oneTwoDecision)
                {
                    c->f[1] = g.read<float>(p + kX);
                    c->f[0] = g.read<float>(sp + kBallX);
                    c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
                    c->f[0] = FPU_MUL_S(c->f[21], c->f[0]);
                    if (R.lt(0, 1))
                    {
                        hit(M_OneTwo3);
                        rate(g, R, p, 3);
                        return true;
                    }
                }
            }
            // the reach's margin f6: behind a high line, (|line| - highLine) / 2; + 1024 for last call's dangerous man
            const uint8_t side = g.read<uint8_t>(p + kSide);
            const uint32_t other = (side ^ 1u) << 2;
            R.s32(v1, other);
            R.s32(v0, kLines + other);
            c->f[7] = g.read<float>(kLineX + other);
            c->f[1] = FPU_ABS_S(c->f[7]);
            R.fconst(0, v0, T.highLine);
            if (R.le(1, 0))
                R.fbits(6, 0u);
            else
            {
                hit(M_HighLine);
                c->f[1] = FPU_ABS_S(c->f[7]);
                R.s32(v0, bitsOf(T.middleLineDiv));
                c->f[1] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[0] = T.middleLineDiv;
                c->f[6] = g.fdiv(c->f[1], c->f[0]);
            }
            {
                const uint8_t t = g.read<uint8_t>(p + kThreat);
                R.ze32(v1, t);
                R.s32(v0, kWasThreat);
                if (t == kWasThreat)
                {
                    hit(M_WasThreat);
                    R.fconst(0, v0, T.wasThreatMargin);
                    c->f[6] = FPU_ADD_S(c->f[6], c->f[0]);
                }
            }
            // not more than 1024 behind the ball: the predicted x near the line, central
            c->f[1] = g.read<float>(sp + kBallX);
            R.s32(v0, bitsOf(T.middleBehindBall));
            c->f[5] = g.read<float>(p + kX);
            c->f[0] = T.middleBehindBall;
            R.fbits(4, 0u);
            c->f_acc = FPU_ADD_S(c->f[4], c->f[0]);
            c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
            c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[5], c->f[21]));
            if (R.lt(1, 0))
            {
                R.fconst(2, v0, T.velLead);
                c->f[1] = g.read<float>(p + kAimX);
                R.fconst(14, v0, T.posShare);
                c->f[3] = g.read<float>(p + kVelX);
                R.fconst(0, v0, T.shares);
                c->f_acc = FPU_ADD_S(c->f[4], c->f[1]);
                c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[14], c->f[5]));
                c->f[0] = g.fdiv(c->f[1], c->f[0]);
                c->f_acc = FPU_ADD_S(c->f[4], c->f[0]);
                c->f[0] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[2], c->f[3]));
                c->f[0] = FPU_SUB_S(c->f[0], c->f[7]);
                c->f[1] = FPU_ABS_S(c->f[0]);
                R.fconst(0, v0, T.middleReach);
                c->f[0] = FPU_ADD_S(c->f[0], c->f[6]);
                if (R.lt(1, 0))
                {
                    c->f[0] = g.read<float>(sp + kBallZ);
                    c->f[12] = g.read<float>(p + kZ);
                    c->f[0] = FPU_NEG_S(c->f[0]);
                    c->f[13] = g.fdiv(c->f[0], c->f[14]);
                    PES6_CALL_B(fnBlend10, 0x00911790u);
                    c->f[1] = FPU_ABS_S(c->f[0]);
                    R.fconst(0, v0, T.middleWidth);
                    if (R.lt(1, 0))
                    {
                        hit(M_Line3);
                        rate(g, R, p, 3);
                        return true;
                    }
                }
            }
            return rateMiddleRest(g, T, sp, p);
        }

        // ---- phases 0/1: the ball high, near halfway (one player, from 0x9117DC to the loop end 0x911968)
        bool rateHigh(Guest &g, const ai::ThreatTuning &T, uint32_t sp)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t p = R.u32(s1);
            R.u64(a0, R(s1));
            PES6_CALL_B(fnOnPitch, 0x009117DCu);
            if (R(v0) == 0u)
            {
                hit(H_NotOnPitch);
                return true;
            }
            if (isFirstMan(g, R, p))
            {
                hit(H_FirstMan);
                return true;
            }
            R.u64(a0, R(s1));
            PES6_CALL_B(fnUnmarkedRun, 0x00911810u);
            if (R(v0) != 0u)
            {
                hit(H_Run3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x009120FCu, 0x00911968u);
                return true;
            }
            // the margin f20: + 1024 for last call's dangerous man
            {
                const uint8_t t = g.read<uint8_t>(p + kThreat);
                R.ze32(v1, t);
                R.fbits(20, 0u);
                R.s32(v0, kWasThreat);
                if (t == kWasThreat)
                {
                    hit(H_WasThreat);
                    R.fconst(0, v0, T.wasThreatMargin);
                    c->f[20] = FPU_ADD_S(c->f[20], c->f[0]);
                }
            }
            // near the ball with an open lane to goal
            c->f[0] = g.read<float>(sp + kBallX);
            R.s32(v0, bitsOf(T.behindBall));
            c->f[3] = g.read<float>(p + kX);
            c->f[2] = T.behindBall;
            R.fbits(1, 0u);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
            c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[21], c->f[3]));
            c->f[1] = FPU_ADD_S(c->f[20], c->f[1]);
            if (R.lt(0, 1))
            {
                R.u64(a0, R(s1));
                PES6_CALL_B(fnOpenToGoal, 0x00912104u);
                if (R(v0) != 0u)
                {
                    hit(H_OpenLane3);
                    rate(g, R, p, 3);
                    PES6_BACK_B(0x00912118u, 0x00911968u);
                    return true;
                }
                PES6_BACK_B(0x0091210Cu, 0x00911878u);
            }
            // (aim + 2 x) / 3 near the line or level with his own front (label 0x911878)
            const uint8_t side = g.read<uint8_t>(p + kSide);
            const uint32_t own = uint32_t(side) << 2, other = (side ^ 1u) << 2;
            c->f[2] = g.read<float>(p + kAimX);
            R.s32(v0, bitsOf(T.posShare));
            c->f[4] = g.read<float>(p + kX);
            c->f[3] = T.posShare;
            R.ze32(a0, side);
            R.fbits(1, 0u);
            R.s32(v1, kLines);
            R.fconst(0, v0, T.shares);
            c->f_acc = FPU_ADD_S(c->f[1], c->f[2]);
            c->f[1] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[4]));
            c->f[2] = g.fdiv(c->f[1], c->f[0]);
            R.s32(v0, kLines + other);
            c->f[0] = g.read<float>(kLineX + other);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[3] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.highReach);
            c->f[1] = FPU_ADD_S(c->f[0], c->f[20]);
            if (R.lt(3, 1))
            {
                hit(H_Line3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x00912120u, 0x00911968u);
                return true;
            }
            R.s32(v0, own);
            R.s32(v1, kLines + own);
            c->f[0] = g.read<float>(kFrontX + own);
            c->f[0] = FPU_SUB_S(c->f[2], c->f[0]);
            c->f[0] = FPU_ABS_S(c->f[0]);
            if (R.lt(0, 1))
            {
                hit(H_Front3);
                rate(g, R, p, 3);
                PES6_BACK_B(0x00912128u, 0x00911968u);
                return true;
            }
            // central, ahead of the ball - 2048 and of his back
            c->f[0] = g.read<float>(p + kZ);
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.centralWidth);
            if (R.lt(1, 0))
            {
                c->f[1] = g.read<float>(sp + kBallX);
                R.s32(v0, bitsOf(T.behindBall));
                c->f[0] = T.behindBall;
                c->f[2] = FPU_MUL_S(c->f[21], c->f[4]);
                c->f[1] = FPU_MUL_S(c->f[21], c->f[1]);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                if (R.lt(0, 2))
                {
                    c->f[0] = g.read<float>(kBackX + own);
                    c->f[0] = FPU_MUL_S(c->f[21], c->f[0]);
                    if (R.lt(0, 2))
                    {
                        hit(H_Ahead2);
                        rate(g, R, p, 2);
                        return true;
                    }
                }
            }
            // a runner on the ball's side (label 0x912130)
            R.u64(a0, R(s1));
            PES6_CALL_B(fnIsRunner, 0x00912130u);
            if (R(v0) != 0u && runnerOnBallSide(g, R, T, sp, p))
            {
                hit(H_RunnerSide1);
                rate(g, R, p, 1);
                PES6_BACK_B(0x009121ACu, 0x00911968u);
                return true;
            }
            // where he will be (label 0x9121B4); running forward (vx as an s16, label 0x9121DC)
            if (!leadPoint(g, R, T, p, 0x009122B8u, 0x009122E8u, 0x009121DCu, H_Lead))
                return false;
            {
                c->f[1] = g.read<float>(p + kVelX);
                R.fbits(0, 0u);
                const int32_t vx = FPU_CVT_W_S(c->f[1]);
                R.fint(1, vx);
                R.s32(v0, uint32_t(vx));
                const int16_t vx16 = int16_t(vx);
                R.u64(v0, uint64_t(int64_t(vx16)));
                R.fint(1, vx16);
                c->f[1] = FPU_CVT_S_W(int32_t(vx16));
                c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
                if (R.le(1, 0))
                {
                    hit(H_NotRunning);
                    PES6_BACK_B(0x00912210u, 0x00911968u);
                    return true;
                }
            }
            // not too far behind the ball
            if (!teamValue(g, R, p, 0x0091224Cu))
                return false;
            {
                const uint32_t r = R.u32(v0) & 0xFFu;
                R.u64(a1, r);
                R.s32(v0, kBy14);
                const int32_t q = byFourteen(c, r);
                R.s32(a0, r >> 31);
                R.u64(v1, c->hi);
                R.s32(v0, kPointX & 0xFFFF0000u); // footprint
                c->f[0] = g.read<float>(kPointX);
                c->f[1] = g.read<float>(sp + kBallX);
                R.s32(v0, uint32_t(q) * uint32_t(T.teamValueStep));
                R.fbits(2, R.u32(v0));
                c->f[1] = FPU_MUL_S(c->f[1], c->f[21]);
                c->f[2] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                c->f[0] = FPU_MUL_S(c->f[0], c->f[21]);
                c->f[1] = FPU_SUB_S(c->f[1], c->f[2]);
                if (R.le(0, 1))
                {
                    hit(H_Behind);
                    PES6_BACK_B(0x009122A4u, 0x00911968u);
                    return true;
                }
            }
            hit(H_Deep1);
            rate(g, R, p, 1);
            PES6_BACK_B(0x009122B0u, 0x00911968u);
            return true;
        }

        // ---- 3. the widest man of a flank (0x90D0B0's id, 255 = record 1) gets 1 when he has nothing
        void flagWidest(Guest &g, Cpu &R, uint32_t id)
        {
            R5900Context *c = R.c;
            R.s32(v0, 255u);
            uint32_t index = 1u;
            if (id == 255u)
            {
                hit(P_Widest255);
                R.s32(a0, 1u);
            }
            else
            {
                R.s32(v0, 23u);
                divide(c, int32_t(id), 23);
                R.u64(a0, c->hi);
                index = R.u32(a0);
            }
            const uint32_t rec = kRecords + index * kRecordStride;
            R.s32(v1, rec);
            const uint8_t t = g.read<uint8_t>(rec + kThreat);
            R.ze32(v0, t);
            if (t == 0u)
                rate(g, R, rec, 1);
        }

        // ---- 4. restart 2 (one player, from 0x911AA8 to the loop end 0x9123F0)
        //   the taker: 0; men in decision 3 only (the others keep their rating): the ball shallow for him (x * dir <=
        //   6732.5): named in the set-piece list (0xBEEA30): near the ball (0x9B33A0 < 0x844001) and ahead of the
        //   ball - 256: 3, near and behind: 0, far: 1; not named: 0. The ball deep: named: 3; else a 2/3 drops to 1.
        bool rateFreeKick(Guest &g, const ai::ThreatTuning &T, uint32_t sp)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const uint32_t p = R.u32(s1);
            R.u64(a0, R(s1));
            PES6_CALL_B(fnOnPitch, 0x00911AA8u);
            if (R(v0) == 0u)
                return true;
            {
                const uint8_t id = g.read<uint8_t>(p + kId), taker = g.read<uint8_t>(kRestartTaker);
                R.s32(v0, kLines & 0xFFFF0000u); // footprint
                R.ze32(v1, id);
                R.ze32(v0, taker);
                if (id == taker)
                {
                    hit(F_Taker0);
                    g.write<uint8_t>(p + kThreat, 0);
                    return true;
                }
            }
            {
                const uint8_t dec = g.read<uint8_t>(p + kDecision);
                R.ze32(v1, dec);
                R.s32(v0, kSetPieceDecision);
                if (dec != kSetPieceDecision)
                {
                    hit(F_NotIn3);
                    return true;
                }
            }
            const int16_t dir = g.read<int16_t>(p + kDir);
            R.s32(v1, uint32_t(int32_t(dir)));
            R.s32(v0, bitsOf(T.freeKickDeep));
            c->f[1] = g.read<float>(sp + kBallX);
            c->f[0] = T.freeKickDeep;
            R.fint(2, dir);
            c->f[2] = FPU_CVT_S_W(int32_t(dir));
            c->f[1] = FPU_MUL_S(c->f[2], c->f[1]);
            if (R.le(1, 0))
            {
                R.u64(a0, R(s1));
                PES6_CALL_B(fnInSetPieceList, 0x00911B0Cu);
                if (R(v0) == 0u)
                {
                    hit(F_NotInList0);
                    g.write<uint8_t>(p + kThreat, 0);
                    return true;
                }
                // near the ball (label 0x912350)
                c->f[1] = g.read<float>(sp + kBallX);
                c->f[0] = g.read<float>(sp + kBallZ);
                const int32_t bx = FPU_CVT_W_S(c->f[1]), bz = FPU_CVT_W_S(c->f[0]);
                R.fint(1, bx);
                R.fint(0, bz);
                R.s32(a1, uint32_t(bx));
                R.s32(a2, uint32_t(bz));
                R.u64(a0, R(s1));
                PES6_CALL_B(fnDistance, 0x00912368u);
                R.u64(v0, R(v0) & 0xFFFFFFFFull);
                R.u64(at, R(v0) < uint64_t(T.nearDistance) ? 1u : 0u);
                if (R(at) == 0u)
                {
                    hit(F_ListFar1);
                    rate(g, R, p, 1);
                    return true;
                }
                R.s32(v1, uint32_t(int32_t(dir)));
                R.s32(v0, bitsOf(T.freeKickAhead));
                c->f[2] = g.read<float>(sp + kBallX);
                c->f[0] = g.read<float>(p + kX);
                c->f[1] = T.freeKickAhead;
                R.fint(3, dir);
                c->f[3] = FPU_CVT_S_W(int32_t(dir));
                c->f[2] = FPU_MUL_S(c->f[3], c->f[2]);
                c->f[0] = FPU_MUL_S(c->f[3], c->f[0]);
                c->f[1] = FPU_SUB_S(c->f[2], c->f[1]);
                if (R.lt(1, 0))
                {
                    hit(F_ListNear3);
                    rate(g, R, p, 3);
                    return true;
                }
                hit(F_ListBehind0);
                g.write<uint8_t>(p + kThreat, 0);
                return true;
            }
            R.u64(a0, R(s1));
            PES6_CALL_B(fnInSetPieceList, 0x00911B28u);
            if (R(v0) != 0u)
            {
                hit(F_DeepList3);
                rate(g, R, p, 3);
                return true;
            }
            const uint8_t t = g.read<uint8_t>(p + kThreat);
            R.ze32(v0, t);
            R.u64(v0, t < 2u ? 1u : 0u);
            if (t < 2u)
            {
                hit(F_DeepKeep);
                return true;
            }
            hit(F_DeepDrop1);
            rate(g, R, p, 1);
            return true;
        }

        Result threatRating(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{c};
            const ai::ThreatTuning &T = ai::threatTuning();
            const uint32_t sp = g.sp() - kFrame;
            if (!Guest::isPlainRam(sp, kFrame))
                return Result::Declined;
            // footprint: the prologue (frame of 80: ra, s0-s1 as quadwords, f20-f21)
            R.s32(spr, sp);
            R.s32(v0, kLines & 0xFFFF0000u);
            g.write64(sp + 48, g.reg64(ra));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);

            // ---- the point: the ball, or the set piece's spot for restarts 2, 3, 6
            {
                const uint8_t restart = g.read<uint8_t>(kRestart);
                R.ze32(v1, restart);
                if (restart == 2u || restart == 3u || restart == 6u)
                {
                    hit(P_RestartPoint);
                    R.s32(v0, kLines & 0xFFFF0000u); // footprint
                    R.ze32(a2, g.read<uint8_t>(kRestartTaker));
                    R.s32(a0, sp + kBallX);
                    R.s32(a1, sp + kBallZ);
                    PES6_CALL(fnSetPiecePoint, 0x00911B64u);
                    PES6_BACK(0x00911B6Cu, 0x009111B8u);
                }
                else
                {
                    hit(P_BallPoint);
                    const uint32_t ball = g.read<uint32_t>(kBallPtr);
                    R.s32(v0, ball);
                    c->f[0] = g.read<float>(ball + 0x10u);
                    g.write<float>(sp + kBallX, c->f[0]);
                    c->f[0] = g.read<float>(ball + 0x18u);
                    g.write<float>(sp + kBallZ, c->f[0]);
                }
            }
            // ---- the warm-up count (to 255) and the call count
            {
                const uint8_t warmup = g.read<uint8_t>(kThreatWarmup);
                R.ze32(v1, warmup);
                R.u64(v0, warmup < 255u ? 1u : 0u);
                if (warmup < 255u)
                {
                    hit(P_WarmupCount);
                    R.s32(v1, warmup + 1u);
                    R.s32(v0, kThreatWarmup & 0xFFFF0000u); // footprint
                    g.write<uint8_t>(kThreatWarmup, uint8_t(warmup + 1u));
                    PES6_BACK(0x00911B78u, 0x009111CCu);
                }
                else
                    hit(P_WarmupFull);
            }
            {
                const uint8_t before = g.read<uint8_t>(kThreatCalls);
                R.s32(a0, kThreatCalls & 0xFFFF0000u); // footprint
                R.s32(a1, before + 1u);
                g.write<uint8_t>(kThreatCalls, uint8_t(before + 1u));
                const uint8_t period = g.read<uint8_t>(kTicks3), calls = g.read<uint8_t>(kThreatCalls);
                R.ze32(v0, period);
                R.ze32(v1, calls);
                divide(c, calls, period);
                R.u64(v0, c->hi);
            }
            // ---- 1. the defenders' countdown, every ticks(3)-th call
            if (R(v0) == 0u)
            {
                hit(P_CountdownTick);
                if (!defenderCountdown(g, T))
                    return Result::Resumed;
            }
            // ---- 2. the attackers
            if (!markLastThreats(g))
                return Result::Resumed;
            R.u64(a0, 0);
            PES6_CALL(fnFirstOutfield, 0x0091134Cu);
            {
                const uint32_t first = R.u32(v0);
                const int16_t dir = g.read<int16_t>(first + kDir);
                R.s32(v1, uint32_t(int32_t(dir)));
                R.u64(s1, R(v0));
                R.ze32(a0, g.read<uint8_t>(first + kId));
                R.fint(0, dir);
                c->f[21] = FPU_CVT_S_W(int32_t(dir));
            }
            PES6_CALL(fnPhaseOf, 0x00911364u);
            {
                const uint32_t phase = R.u32(v0) & 0xFFu;
                R.u64(v1, phase);
                R.s32(v0, phase >= 2u && phase <= 5u ? phase : 5u);
                R.u64(s0, 0);
                if (phase == 2u || phase == 3u)
                {
                    hit(P_PhaseMiddle);
                    for (;;)
                    {
                        if (!rateMiddle(g, T, sp))
                            return Result::Resumed;
                        if (!nextPlayer(R, v0))
                            break;
                        PES6_BACK(0x009117CCu, 0x009115CCu);
                    }
                }
                else if (phase == 4u || phase == 5u)
                {
                    hit(P_PhaseDeep);
                    for (;;)
                    {
                        if (!rateDeep(g, T, sp))
                            return Result::Resumed;
                        if (!nextPlayer(R, v0))
                            break;
                        PES6_BACK(0x00911CACu, 0x009113ACu);
                    }
                    PES6_BACK(0x00911CB4u, 0x0091197Cu);
                }
                else
                {
                    hit(P_PhaseHigh);
                    for (;;)
                    {
                        if (!rateHigh(g, T, sp))
                            return Result::Resumed;
                        if (!nextPlayer(R, v0))
                            break;
                        PES6_BACK(0x00911974u, 0x009117DCu);
                    }
                }
                R.u64(a0, 0);
            }
            // ---- 3. the widest man of each flank, then the 255 left become 0
            PES6_CALL(fnFirstOutfield, 0x00911980u);
            R.ze32(a0, g.read<uint8_t>(R.u32(v0) + kSide));
            R.u64(s0, R(v0));
            R.s32(a1, 1u);
            PES6_CALL(fnWidestOnFlank, 0x00911990u);
            R.ze32(a0, g.read<uint8_t>(R.u32(s0) + kSide));
            R.u64(a1, 0);
            R.u64(s0, R(v0) & 0xFFu);
            PES6_CALL(fnWidestOnFlank, 0x009119A0u);
            R.u64(a1, R(v0) & 0xFFu);
            if (R(s0) != 0u)
            {
                hit(P_WidestLeft);
                flagWidest(g, R, R.u32(s0));
            }
            if (R(a1) != 0u)
            {
                hit(P_WidestRight);
                flagWidest(g, R, R.u32(a1));
            }
            R.u64(a0, 0);
            PES6_CALL(fnFirstOutfield, 0x00911A40u);
            R.u64(a1, 0);
            R.s32(a0, kWasThreat);
            for (;;)
            {
                const uint32_t p = R.u32(v0);
                const uint8_t t = g.read<uint8_t>(p + kThreat);
                R.ze32(v1, t);
                if (t == kWasThreat)
                {
                    hit(P_ClearExcluded);
                    g.write<uint8_t>(p + kThreat, 0);
                }
                R.s32(v1, R.u32(a1) + 1u);
                R.u64(a1, R(v1) & 0xFFFFu);
                R.u64(v1, int64_t(R(a1)) < 10 ? 1u : 0u);
                R.s32(v0, R.u32(v0) + kRecordStride);
                if (R(v1) == 0u)
                    break;
                PES6_BACK(0x00911A6Cu, 0x00911A50u);
            }
            // ---- 4. dead ball: the men in the opponents' box are dangerous
            PES6_CALL(fnInPlay, 0x00911A74u);
            if (R(v0) == 0u)
            {
                hit(P_NotInPlay);
                R.u64(a0, 0);
                PES6_CALL(fnFirstOutfield, 0x009122F0u);
                R.u64(s1, R(v0));
                R.u64(s0, 0);
                for (;;)
                {
                    R.u64(a0, R(s1));
                    PES6_CALL(fnOnPitch, 0x00912300u);
                    if (R(v0) != 0u)
                    {
                        R.u64(a0, R(s1));
                        PES6_CALL(fnInOpponentBox, 0x0091232Cu);
                        if (R(v0) == 0u)
                            PES6_BACK(0x00912334u, 0x00912310u);
                        else
                        {
                            hit(P_DeadInBox3);
                            rate(g, R, R.u32(s1), 3);
                            PES6_BACK(0x00912340u, 0x00912310u);
                        }
                    }
                    if (!nextPlayer(R, v0))
                        break;
                    PES6_BACK(0x0091231Cu, 0x00912300u);
                }
                PES6_BACK(0x00912324u, 0x00911A84u);
            }
            // restart 2 (label 0x911A84)
            {
                const uint8_t restart = g.read<uint8_t>(kRestart);
                R.s32(v1, 2u);
                R.ze32(v0, restart);
                if (restart == 2u)
                {
                    hit(P_FreeKick);
                    R.u64(a0, 0);
                    PES6_CALL(fnFirstOutfield, 0x00911A98u);
                    R.u64(s1, R(v0));
                    R.u64(s0, 0);
                    for (;;)
                    {
                        if (!rateFreeKick(g, T, sp))
                            return Result::Resumed;
                        if (!nextPlayer(R, v0))
                            break;
                        PES6_BACK(0x009123FCu, 0x00911AA8u);
                    }
                }
            }
            // ---- 5. the men who cannot act: 0 (label 0x912408)
            R.u64(a0, 0);
            PES6_CALL(fnFirstOutfield, 0x00912408u);
            R.u64(s1, R(v0));
            R.u64(s0, 0);
            for (;;)
            {
                R.u64(a0, R(s1));
                PES6_CALL(fnCanAct, 0x00912418u);
                if (R(v0) == 0u)
                {
                    hit(P_CannotAct0);
                    g.write<uint8_t>(R.u32(s1) + kThreat, 0);
                }
                if (!nextPlayer(R, v1))
                    break;
                PES6_BACK(0x00912434u, 0x00912418u);
            }
            // the epilogue (0x912440)
            R.u64(ra, g.read<uint64_t>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            c->f[20] = g.read<float>(sp + 0);
            R.s32(spr, sp + kFrame);
            c->branch_pc = 0x00912454u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }
#undef PES6_CALL
#undef PES6_BACK
#undef PES6_CALL_B
#undef PES6_BACK_B
    }

    void addAiThreatRewrites()
    {
        Rewrite r{"Pes6AiJob_ThreatRating", "aiteam", 0x00911160u, &threatRating, false, 4000000, 200000, 1024, 0, {}};
        r.image = "training_free";
        r.wholeRam = true;
        add(r);
    }
}
