// The original AI's free-kick behaviour (one per decision +0x1DD, table 0xCA9DF0), rewritten readable
// (docs/GAME_AI.md §13, docs/REWRITE.md §30), group aibhv (part of the "Classic AI, deciphered" variant
// PES6_REWRITE=aiclassic):
//   0xC68E00  Pes6AiBhv_FreeKick    (decision 2, a free kick: the attackers' run patterns, the defenders' line)
//
// How it is written: as ai_behaviours2.cpp. The logic reads as the game does it; every call goes through the function
// table, every backward branch is a real checkpoint (with the registers live at its target), the frame and the
// callee-saved registers (s0-s4, f20/f21) are the original's at every call. The callees include leaf functions
// (0xBBB990/0xBBB9C0, 0x9B3070, 0x9B32D0, 0x9B34C0, 0xBAB6B0, 0x9835C0), so every scratch register the original writes
// is mirrored ("footprint" lines, no game logic). The run-pattern jump table 0xCB4B00 is read from RAM (Declined when an
// entry is not one of the four known labels).
#include "ai_freekick.h"
#include "game_types.h"
#include "ps2_math.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        FreeKickTuning g_freeKick;
    }
    FreeKickTuning &freeKickTuning() { return g_freeKick; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kTaker = 0x00591E4Du;       // u8: the id taking the restart (255 = none -> record 1)
        constexpr uint32_t kRecords = 0x0058E5B0u;     // the player records, id * 0x240
        constexpr uint32_t kRecordSide = kRecords + 0x13u;
        constexpr uint32_t kSquads = 0x00592980u, kSquadTeamStride = 0x6900u, kSquadPlayerStride = 0x348u;
        constexpr uint32_t kPointX = 0x00CB531Cu, kPointZ = 0x00CB5320u, kPointDir = 0x00CB5324u; // the target point
        constexpr uint32_t kLineX = 0x00591E90u;       // float[2] by side: the side's offside line (0x907230)
        constexpr uint32_t kSideLine = 0x00591E80u;    // float[2] by side: a line the attackers blend toward [?]
        constexpr uint32_t kTacticByte = 0x00591EEEu;  // u8[2] by team: a tactic setting, the blend weight [?]
        constexpr uint32_t kLineHeight = 0x00CB530Eu;  // s16[2] by side: the defensive line height (decision 36)
        constexpr uint32_t kBallPtr = 0x003E7574u;     // *(gp - 32252): the ball object (+0x10 x, +0x18 z)
        constexpr uint32_t kDeadBall = 0x00591F24u;    // u8: 1 = the restart is still to be taken [I]
        constexpr uint32_t kBallLandX = 0x00591F38u;   // s32: where a ball in the air lands, 32767 = none
        constexpr uint32_t kKeeperHolds = 0x00591F14u; // u8: != 0 = a keeper holds the ball
        constexpr uint32_t kRepickTable = 0x00CA8130u; // game.ovl data: u32[5] = 3..7, the patterns a re-pick draws from
        constexpr uint32_t kPatternTable = 0x00CB4B00u; // game.ovl data: u32[8] by pattern -> the case label
        constexpr uint32_t kWaitLabel = 0x00C68EDCu, kCheckLabel = 0x00C6910Cu, kLineLabel = 0x00C69180u,
                           kAroundLabel = 0x00C691ECu;
        // the player record's fields
        constexpr uint32_t kSubStep = 0x1DEu, kPattern = 0x1E0u, kPatternZ = 0x1E4u, kApartId = 0x1E8u;
        constexpr uint32_t kJob = 0x1F0u;              // s32: the free-kick job the layout gives (0, 1, 2, 3 = runner) [I]
        constexpr uint32_t kMarkedId = 0x1D9u;         // u8: the man he picks up (1..22) [I]
        constexpr uint32_t kNearest = 0x1B4u;          // u8[2][11] by side: the opponents by distance [I]
        constexpr uint32_t kJitterX = 0x1CEu, kJitterZ = 0x1D0u; // s16: his own jitter of the point
        constexpr uint32_t kDistSq = 0x158u;           // u32[id]: the squared distance to each player [I]
        constexpr uint32_t kClass = 0x16u, kMode = 0x18u, kBusy = 0x1Cu, kRole = 0x10u, kTeam = 0x12u, kSide = 0x13u;
        constexpr uint32_t kX = 0xE0u, kZ = 0xE8u, kHomeX = 0x6Cu, kHomeZ = 0x70u, kHeading = 0x26u;

        // the functions it calls
        constexpr uint32_t fnLayout = 0x928A50u;       // (p): the free-kick layout: the point, +0x1F0 job, +0x1E0/4 [?]
        constexpr uint32_t fnRescale = 0x288670u;      // (v, base): an ability scaled to base
        constexpr uint32_t fnDice = 0xBBB780u;         // (n): rand() % 100 < n
        constexpr uint32_t fnRandom = 0xBBB8C0u;       // (n): 0 .. n-1
        constexpr uint32_t fnOwnKeeper = 0xAFBAB0u;    // (id): the first id of his team (1 or 12)
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;      // (p): the player takes part
        constexpr uint32_t fnSin = 0xBBB990u, fnCos = 0xBBB9C0u; // (angle, r): r * sin/cos(angle) >> 12, leaf
        constexpr uint32_t fnLerpPercent = 0x9835C0u;  // f0 = lerp(f12, f13, f14 %), leaf
        constexpr uint32_t fnOwnStride = 0x9142F0u;    // (p): his decision's own turn
        constexpr uint32_t fnKeepApart = 0x914430u;    // (p, d, &p->+0x1E8): the point kept away from a nearby player
        constexpr uint32_t fnGoalLineGuard = 0xC68C40u; // (p): 1 = he guards the goal line (nobody else there) [I]
        constexpr uint32_t fnDistance = 0x9B33A0u;     // (p, x, z): the squared distance to the point (unsigned)
        constexpr uint32_t fnSqrt = 0x1CD9E0u;         // sqrtf(f12)
        constexpr uint32_t fnDirection = 0x9B34C0u;    // (f12 x0, f13 z0, f14 x1, f15 z1): the u16 direction 0 -> 1, leaf
        constexpr uint32_t fnTurnToward = 0x9B32D0u;   // (target, current, step): current turned toward target, leaf
        constexpr uint32_t fnHeadingDistance = 0x9B3070u; // (a, b): the u16 angle between two headings, leaf
        constexpr uint32_t fnInWall = 0xBAB6B0u;       // (p): dead ball and his id in the wall list 0xCBBE10+17 [I], leaf
        constexpr uint32_t fnMoveTo = 0x9840C0u;       // (p, x, z): the dead-ball move there
        constexpr uint32_t fnEndDecision = 0xC6A440u;  // the decision ends: free the team task, pick the rest decision

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20,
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
            uint32_t bits(int r) const
            {
                uint32_t b;
                std::memcpy(&b, &c->f[r], 4);
                return b;
            }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            // a float constant built with lui (+ ori) in a GPR, then mtc1
            void fconst(int f, int r, float v)
            {
                s32(r, bitsOf(v));
                c->f[f] = v;
            }
            // mtc1 r, $fa; cvt.s.w $fd, $fa
            void cvt(int fd, int fa, int32_t v)
            {
                std::memcpy(&c->f[fa], &v, 4);
                c->f[fd] = FPU_CVT_S_W(v);
            }
            // trunc.w.s (the recompiler's cvt.w.s) in place: the integer bits
            int32_t truncw(int f)
            {
                const int32_t v = FPU_CVT_W_S(c->f[f]);
                std::memcpy(&c->f[f], &v, 4);
                return v;
            }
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
        // div rs, rt as the recompiled code does it (LO, HI)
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
        // mult rd, rs, rs then maddu rd2, rt, rt: the squared length dx^2 + dz^2 as the original leaves HI/LO
        int32_t multSquare(R5900Context *c, int32_t v)
        {
            const int64_t r = int64_t(v) * int64_t(v);
            c->lo = uint64_t(int64_t(int32_t(r)));
            c->hi = uint64_t(int64_t(int32_t(r >> 32)));
            return int32_t(r);
        }
        int32_t maddSquare(R5900Context *c, uint32_t v)
        {
            const uint64_t acc = Ps2HiLoToU64(c->hi, c->lo);
            const uint64_t res = acc + uint64_t(v) * uint64_t(v);
            c->lo = Ps2SignExt32ToU64(uint32_t(res));
            c->hi = Ps2SignExt32ToU64(uint32_t(res >> 32));
            return int32_t(uint32_t(res));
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
        // 0xC68E00 Pes6AiBhv_FreeKick (decision 2; a0 = the player)
        //   A free kick. First tick: sub-step 1 when the taker (0x591E4D) is on his side, else 2.
        //   Sub-step 1 (the attackers): the free-kick layout (0x928A50) gives the point; then the run pattern +0x1E0
        //     (jump table 0xCB4B00):
        //       0 waiting: a dice rand(100) < attack / 10 (+5 for each of two squad flags); on success a man without a
        //         job (+0x1F0 = 0) starts pattern 3, the runner (job 3) pattern 1 when no team-mate is in pattern 1 and he
        //         stands within 2048 of the opponents' offside line;
        //       1 check back: the point 1024 behind his own x; once 2048 off the offside line -> 2;
        //       2 on the line: the point on the opponents' offside line; beyond it (offside) -> 0, and back to 0 while
        //         +0x1C is 0;
        //       3..7 around his man (+0x1D9, else the nearest opponent): when the man is within 1280, the spot is the
        //         man (3), 1280 in front of him (4), behind (5), at his side (6, 7); a spot within 2048 of the point is
        //         taken, a farther one draws a new pattern 3..7;
        //       8 and up: back to 0.
        //     Then roles 8..28 blend x toward the side's line 0x591E80 by 5 x tactic byte percent, class 7 men in mode 4
        //     on their turn draw a jitter (-512..512 in steps of 256) kept in +0x1CE/+0x1D0; |x| <= 12057; kept 1536
        //     from a nearby player (0x914430).
        //   Sub-steps 2/3 (the defenders): the layout's point; roles from 10 x blended toward their own offside line by
        //     (20 - 5 x tactic byte) percent and the same jitter; everybody never deeper than the middle of the line
        //     height 0xCB530E and the offside line; the goal-line guard (0xC68C40) goes to (-10649 x goal dir, 0); kept
        //     768 from a nearby player (0x914430, the man +0x1E8).
        //   Everybody: within 2984 of the ball the point goes 2856 (9.15 m) from it, in its direction turned toward his
        //   own by at most 45 degrees (3368 when the point was farther and the turn is under 67.5 degrees); near the taker
        //   (1024) the point is 1024 from the taker, away from the ball. Before the kick (0x591F24 = 1): a wall man
        //   (0xBAB6B0) takes +0x1E0/+0x1E4 as his home +0x6C/+0x70; everybody but the taker runs there (0x9840C0). After
        //   the kick: the decision ends (0xC6A440) when the ball is not in the air (0x591F38 = 32767), a keeper holds it,
        //   or the ball or the player is within 6732.5 of halfway; else nothing.
        enum FreeKickPath : int
        {
            F_FirstAttack, F_FirstDefend, F_Attack, F_Defend, F_OtherStep, F_PatternOut, F_Wait, F_WaitDiceNo,
            F_WaitJob0, F_WaitJob12, F_WaitJobOther, F_WaitRunner, F_RunnerTaken, F_RunnerFar, F_RunnerStarts,
            F_Check, F_CheckLeaves, F_Line, F_LineOffside, F_LineReset, F_Around, F_AroundMarked, F_AroundNearest,
            F_ManFar, F_Pattern3, F_Pattern4, F_Pattern5, F_Pattern6, F_Pattern7, F_PatternOther, F_SpotTaken,
            F_Repick, F_AttackLine, F_Jitter, F_ClampNeg, F_ClampPos, F_DefendLine, F_DefendClamp, F_GoalLine,
            F_NearBall, F_NearBallWide, F_NearTaker, F_Wall, F_NotWall, F_Move, F_TakerStays, F_EndGround,
            F_EndKeeper, F_EndBallX, F_EndPlayerX, F_Waits, F_Count
        };
        const char *const kFreeKickNames[F_Count] = {
            "firstAttack", "firstDefend", "attack", "defend", "otherStep", "patternOut", "wait", "waitDiceNo",
            "waitJob0", "waitJob12", "waitJobOther", "waitRunner", "runnerTaken", "runnerFar", "runnerStarts",
            "check", "checkLeaves", "line", "lineOffside", "lineReset", "around", "aroundMarked", "aroundNearest",
            "manFar", "pattern3", "pattern4", "pattern5", "pattern6", "pattern7", "patternOther", "spotTaken",
            "repick", "attackLine", "jitter", "clampNeg", "clampPos", "defendLine", "defendClamp", "goalLine",
            "nearBall", "nearBallWide", "nearTaker", "wall", "notWall", "move", "takerStays", "endGround",
            "endKeeper", "endBallX", "endPlayerX", "waits"};
        uint64_t g_freeKickHits[F_Count];
        const Coverage g_freeKickCov{"0xC68E00 Pes6AiBhv_FreeKick", kFreeKickNames, g_freeKickHits, F_Count};
        void hit(int path) { ++g_freeKickHits[path]; }

        // the state the helpers share
        struct Fk
        {
            Guest &g;
            R5900Context *c;
            Cpu R;
            const ai::FreeKickTuning &T;
            uint32_t sp, p;
            uint32_t ball() const { return g.read<uint32_t>(kBallPtr); }
            float f32(uint32_t a) const { return g.read<float>(a); }
        };
#define FK_LOCALS                                                                                                      \
    Guest &g = k.g;                                                                                                    \
    R5900Context *c = k.c;                                                                                             \
    Cpu &R = k.R;                                                                                                      \
    const ai::FreeKickTuning &T = k.T;                                                                                 \
    const uint32_t p = k.p;                                                                                            \
    (void)T;                                                                                                           \
    (void)p

        // the record of an id (255 -> record 1) in the register shape the original uses: the id in idReg, the slot by
        // the div by 23 in idReg (mfhi), then slot << 3, slot * 9, slot * 576 in tmpReg; the record base in baseReg
        uint32_t recordOf(Fk &k, uint8_t id, int idReg, int k23Reg, uint32_t &slot)
        {
            Cpu &R = k.R;
            if (id == 255u)
            {
                R.s32(idReg, 1u);
                slot = 1u;
            }
            else
            {
                R.s32(k23Reg, 23u);
                divide(k.c, id, 23);
                R.u64(idReg, k.c->hi);
                slot = id % 23u;
            }
            return kRecords + slot * 0x240u;
        }

        // ---- pattern 0, the runner: nobody of his team already in pattern 1 of this decision (labels 0xC69010..)
        bool runnerStarts(Fk &k)
        {
            FK_LOCALS;
            const uint8_t id = g.read<uint8_t>(p + 0x00u);
            R.ze32(a0, id);
            R.s32(s1, 1u);
            PES6_CALL_B(fnOwnKeeper, 0x00C69014u);
            R.u64(v1, R(v0) & 0xFFu);
            uint32_t slot;
            if (R(v1) == 255u)
            {
                R.s32(v0, 255u); // footprint
                R.u64(a0, R(s1));
                slot = 1u;
            }
            else
            {
                R.s32(v0, 255u); // footprint
                R.ze32(a0, id);
                PES6_CALL_B(fnOwnKeeper, 0x00C6902Cu);
                R.u64(v1, R(v0) & 0xFFu);
                R.s32(v0, 23u);
                divide(c, int32_t(R.u32(v1)), 23);
                R.u64(a0, c->hi);
                slot = R.u32(v1) % 23u;
            }
            R.s32(v1, slot << 3); // footprint
            R.s32(v0, 0x00590000u);
            R.s32(v1, slot * 9u);
            R.s32(v0, kRecords);
            R.s32(v1, slot * 576u);
            R.u64(s0, 0u);
            R.s32(s2, kRecords + slot * 0x240u);
            for (;;) // (label 0xC6906C) his team's 11 records
            {
                R.u64(a0, R(s2));
                PES6_CALL_B(fnOnPitch, 0x00C6906Cu);
                if (R(v0) != 0u && R(s4) != R(s2))
                {
                    const uint32_t q = R.u32(s2);
                    const uint8_t dec = g.read<uint8_t>(q + 0x1DDu);
                    R.ze32(v1, dec); // footprint
                    R.s32(v0, 2u);
                    if (dec == 2u)
                    {
                        const int32_t pat = g.read<int32_t>(q + kPattern);
                        R.s32(v1, uint32_t(pat)); // footprint
                        R.s32(v0, 1u);
                        if (pat == 1)
                            R.u64(s1, 0u);
                    }
                }
                R.s32(s0, R.u32(s0) + 1u);
                const bool more = int32_t(R.u32(s0)) < 11;
                R.u64(v0, more ? 1u : 0u);
                R.s32(s2, R.u32(s2) + 576u);
                if (!more)
                    break;
                PES6_BACK_B(0x00C690B0u, 0x00C6906Cu);
            }
            if (R(s1) == 0u)
            {
                hit(F_RunnerTaken);
                return true;
            }
            const uint8_t side = g.read<uint8_t>(p + kSide);
            R.ze32(v1, side); // footprint
            R.s32(v0, 0x00590000u);
            R.s32(v0, kLineX);
            c->f[0] = k.f32(p + kX);
            R.u64(v1, side ^ 1u);
            R.s32(v1, (side ^ 1u) << 2);
            R.s32(v0, kLineX + 4u * (side ^ 1u));
            c->f[1] = k.f32(kLineX + 4u * (side ^ 1u));
            c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.runnerNearLine);
            if (!R.lt(1, 0))
            {
                hit(F_RunnerFar);
                return true;
            }
            hit(F_RunnerStarts);
            R.s32(v0, 1u);
            g.write<int32_t>(p + kPattern, 1);
            return true;
        }

        // ---- pattern 0, waiting (label 0xC68EDC)
        bool patternWait(Fk &k)
        {
            FK_LOCALS;
            hit(F_Wait);
            const uint8_t team = g.read<uint8_t>(p + kTeam), idx = g.read<uint8_t>(p + 0x11u);
            const uint32_t squad = kSquads + kSquadTeamStride * team + kSquadPlayerStride * idx;
            const uint8_t attack = g.read<uint8_t>(squad + 0x81u);
            R.s32(a1, uint32_t(T.abilityScale));
            R.s32(a2, 105u * team); // footprint
            R.s32(v1, kSquads + kSquadTeamStride * team);
            R.s32(s0, squad);
            R.ze32(v0, attack);
            R.u64(a0, attack & 0x7Fu);
            PES6_CALL_B(fnRescale, 0x00C68F24u);
            const uint32_t scaled = R.u32(v0);
            R.s32(v1, 0x66666667u);
            const int64_t prod = int64_t(int32_t(0x66666667)) * int64_t(int32_t(scaled));
            c->lo = uint64_t(int64_t(int32_t(prod)));
            c->hi = uint64_t(int64_t(int32_t(prod >> 32)));
            const int32_t tenth = (int32_t(prod >> 32) >> 2) + int32_t(scaled >> 31); // scaled / 10
            const uint8_t flags7b = g.read<uint8_t>(squad + 0x7Bu);
            const uint8_t attack2 = g.read<uint8_t>(squad + 0x81u);
            const uint32_t f7b = flags7b >> 7, f81 = attack2 >> 7;
            const int32_t chanceA = tenth + int32_t(f7b) * T.flagBonus;
            const int32_t chance = int32_t(f81) * T.flagBonus + chanceA;
            R.s32(a3, uint32_t(tenth)); // footprint
            R.s32(a2, uint32_t(chanceA));
            R.s32(a1, 26880u * team);
            R.u64(v1, f81);
            R.s32(v0, uint32_t(chance));
            R.u64(a0, uint64_t(int64_t(int16_t(uint16_t(chance)))));
            PES6_CALL_B(fnDice, 0x00C68FC0u);
            if (R(v0) == 0u)
            {
                hit(F_WaitDiceNo);
                return true;
            }
            const int32_t job = g.read<int32_t>(p + kJob);
            R.s32(a0, uint32_t(job)); // footprint
            R.s32(v1, 3u);
            if (job == 3)
            {
                hit(F_WaitRunner);
                return runnerStarts(k);
            }
            R.s32(v0, 1u); // footprint
            if (job != 1)
                R.s32(v0, 2u);
            if (job == 1 || job == 2)
                hit(F_WaitJob12);
            else if (job == 0)
            {
                hit(F_WaitJob0);
                g.write<int32_t>(p + kPattern, 3);
            }
            else
            {
                hit(F_WaitJobOther);
                R.ze32(v1, g.read<uint8_t>(p + kRole)); // footprint (0xC69004)
            }
            return true;
        }

        // ---- pattern 1, check back (label 0xC6910C)
        void patternCheck(Fk &k)
        {
            FK_LOCALS;
            hit(F_Check);
            R.s32(v1, 0x00CB0000u); // footprint
            c->f[2] = k.f32(kPointDir);
            c->f[1] = k.f32(p + kX);
            R.fbits(0, 0u);
            R.fconst(3, v0, T.dashBack);
            R.s32(v0, 0x00CB0000u); // footprint
            R.s32(v1, kLineX);
            FPU_SET_ACC(c, FPU_ADD_S(c->f[0], c->f[1]));
            c->f[0] = FPU_SUB_S(c->f_acc, FPU_MUL_S(c->f[3], c->f[2]));
            g.write<float>(kPointX, c->f[0]);
            const uint8_t side = g.read<uint8_t>(p + kSide);
            c->f[0] = k.f32(p + kX);
            R.s32(v0, kLineX + 4u * (side ^ 1u)); // footprint
            c->f[1] = k.f32(kLineX + 4u * (side ^ 1u));
            c->f[0] = FPU_SUB_S(c->f[0], c->f[1]);
            c->f[1] = FPU_ABS_S(c->f[0]);
            R.fconst(0, v0, T.dashLeave);
            if (!R.le(1, 0))
            {
                hit(F_CheckLeaves);
                R.s32(v0, 2u);
                g.write<int32_t>(p + kPattern, 2);
            }
        }

        // ---- pattern 2, on the offside line (label 0xC69180)
        bool patternLine(Fk &k)
        {
            FK_LOCALS;
            hit(F_Line);
            const uint8_t side = g.read<uint8_t>(p + kSide);
            const uint32_t line = kLineX + 4u * (side ^ 1u);
            R.s32(v0, 0x00CB0000u); // footprint
            R.ze32(a1, side);
            c->f[2] = k.f32(kPointDir);
            R.s32(a0, kLineX);
            R.s32(v1, 0x00CB0000u);
            c->f[0] = k.f32(line);
            g.write<float>(kPointX, c->f[0]);
            const uint8_t side2 = g.read<uint8_t>(p + kSide);
            const uint32_t line2 = kLineX + 4u * (side2 ^ 1u);
            c->f[0] = k.f32(p + kX);
            R.s32(v0, line2); // footprint
            c->f[1] = k.f32(line2);
            c->f[0] = FPU_MUL_S(c->f[0], c->f[2]);
            c->f[1] = FPU_MUL_S(c->f[1], c->f[2]);
            if (!R.le(0, 1))
            {
                hit(F_LineOffside);
                g.write<int32_t>(p + kPattern, 0);
                PES6_BACK_B(0x00C6983Cu, 0x00C691D8u);
            }
            // (label 0xC691D8)
            const int32_t busy = g.read<int32_t>(p + kBusy);
            R.s32(v0, uint32_t(busy)); // footprint
            if (busy == 0)
            {
                hit(F_LineReset);
                g.write<int32_t>(p + kPattern, 0);
            }
            return true;
        }

        // ---- patterns 3..7, around his man (label 0xC691EC); v0 = the pattern
        bool patternAround(Fk &k)
        {
            FK_LOCALS;
            hit(F_Around);
            const uint8_t marked = g.read<uint8_t>(p + kMarkedId);
            R.ze32(a0, marked); // footprint
            R.u64(at, 0 < marked ? 1u : 0u);
            R.u64(s3, 0u);
            uint32_t slot;
            if (marked > 0u && (R.u64(at, marked < 23u ? 1u : 0u), marked < 23u))
            {
                // his man +0x1D9
                hit(F_AroundMarked);
                recordOf(k, marked, a1, v1, slot);
                R.s32(a0, slot << 3); // footprint
                R.s32(v1, 0x00590000u);
                R.s32(a0, slot * 9u);
                R.s32(v1, kRecords);
                R.s32(a0, slot * 576u);
                R.s32(s0, kRecords + slot * 0x240u);
            }
            else
            {
                // (label 0xC69844) the nearest opponent
                hit(F_AroundNearest);
                const uint8_t side = g.read<uint8_t>(p + kSide);
                const uint32_t o = side ^ 1u;
                R.ze32(a0, side); // footprint
                R.s32(v1, 255u);
                R.u64(a1, o);
                R.s32(a0, o * 11u + p);
                const uint8_t man = g.read<uint8_t>(p + kNearest + 11u * o);
                R.ze32(a0, man);
                recordOf(k, man, a1, v1, slot);
                R.s32(a0, slot << 3); // footprint
                R.s32(v1, 0x00590000u);
                R.s32(a0, slot * 9u);
                R.s32(v1, kRecords);
                R.s32(a0, slot * 576u);
                R.s32(s0, kRecords + slot * 0x240u);
                PES6_BACK_B(0x00C6989Cu, 0x00C69244u);
            }
            // (label 0xC69244)
            const uint32_t man = R.u32(s0);
            R.s32(a0, 0x00CB0000u); // footprint
            R.s32(v1, 0x00CB0000u);
            c->f[21] = k.f32(kPointX);
            R.s32(at, T.manNearSquared);
            c->f[20] = k.f32(kPointZ);
            const uint8_t manId = g.read<uint8_t>(man + 0x00u);
            R.ze32(a0, manId); // footprint
            R.s32(v1, manId * 4u + p);
            R.s32(v1, g.read<uint32_t>(p + kDistSq + 4u * manId));
            R.u64(at, R(v1) < R(at) ? 1u : 0u);
            c->f[2] = FPU_MOV_S(c->f[20]);
            if (R(at) == 0u)
                hit(F_ManFar);
            else
            {
                // the spot by the pattern (v0, still the pattern)
                const uint64_t pat = R(v0);
                int idx = -1;
                for (int i = 4; i >= 0; --i)
                {
                    R.s32(v1, uint32_t(3 + i)); // footprint
                    if (pat == uint64_t(3 + i))
                    {
                        idx = i;
                        break;
                    }
                }
                if (idx >= 0)
                {
                    hit(F_Pattern3 + idx);
                    const uint16_t angle = T.patternAngle[idx];
                    if (idx == 0 || idx == 2 || idx == 4)
                        R.u64(v0, angle); // footprint
                    R.s32(s2, uint32_t(T.patternRadius[idx]));
                    R.u64(s1, angle);
                }
                else
                    hit(F_PatternOther);
                const uint16_t heading = g.read<uint16_t>(man + kHeading);
                R.ze32(v0, heading);
                R.u64(s1, R(s1) & 0xFFFFu);
                R.s32(v1, heading + R.u32(s1));
                R.u64(v0, R(v1) & 0xFFFFu);
                if (int64_t(R(v1)) < 0 && R(v0) != 0u) // (never: a sum of two u16)
                    R.s32(v0, R.u32(v0));
                R.u64(a0, R(v0) & 0xFFFFu);
                R.u64(a1, R(s2));
                PES6_CALL_B(fnSin, 0x00C69320u);
                R.cvt(1, 0, int32_t(R.u32(v0)));
                const uint16_t heading2 = g.read<uint16_t>(man + kHeading);
                R.ze32(a0, heading2);
                R.s32(v1, 0x00CB0000u); // footprint
                R.s32(v0, 0x00CB0000u);
                R.s32(a1, heading2 + R.u32(s1));
                R.u64(a0, R(a1) & 0xFFFFu);
                c->f[0] = k.f32(kPointX);
                c->f[20] = k.f32(kPointZ);
                c->f[21] = FPU_ADD_S(c->f[0], c->f[1]);
                if (int64_t(R(a1)) < 0 && R(a0) != 0u) // (never)
                    R.s32(a0, R.u32(a0));
                R.u64(a0, R(a0) & 0xFFFFu);
                R.u64(a1, R(s2));
                PES6_CALL_B(fnCos, 0x00C69364u);
                R.cvt(0, 0, int32_t(R.u32(v0)));
                c->f[2] = FPU_ADD_S(c->f[20], c->f[0]);
            }
            // (label 0xC6937C) the spot (f21, f2) near enough the point?
            R.s32(v0, 0x00CB0000u); // footprint
            c->f[1] = k.f32(kPointX);
            c->f[0] = FPU_SUB_S(c->f[20], c->f[2]);
            const int32_t dz = R.truncw(0);
            c->f[1] = FPU_SUB_S(c->f[1], c->f[21]);
            const int32_t dx = R.truncw(1);
            R.s32(v0, uint32_t(dx));
            R.s32(v1, uint32_t(dz));
            R.s32(v0, uint32_t(multSquare(c, dx)));
            R.s32(v1, uint32_t(maddSquare(c, uint32_t(dz))));
            R.s32(v0, 0x00400000u);
            const bool near = int64_t(R(v1)) < int64_t(T.acceptSquared);
            R.u64(v0, near ? 1u : 0u);
            if (near)
            {
                hit(F_SpotTaken);
                R.s32(v1, 0x00CB0000u); // footprint
                R.s32(v0, 0x00CB0000u);
                g.write<float>(kPointX, c->f[21]);
                g.write<float>(kPointZ, c->f[2]);
                PES6_BACK_B(0x00C698B0u, 0x00C693B8u);
            }
            else
                R.s32(s3, 1u);
            // (label 0xC693B8)
            if (R(s3) == 0u)
                return true;
            hit(F_Repick);
            // a new pattern from the table 3..7 (copied to the frame)
            R.s32(v0, 0x00CB0000u); // footprint
            R.s32(v1, 0x00CB0000u);
            R.fbits(4, g.read<uint32_t>(kRepickTable + 0u));
            R.s32(a0, 5u);
            R.fbits(3, g.read<uint32_t>(kRepickTable + 4u));
            R.fbits(2, g.read<uint32_t>(kRepickTable + 8u));
            R.fbits(1, g.read<uint32_t>(kRepickTable + 12u));
            g.write<uint32_t>(k.sp + 112u, R.bits(4));
            g.write<uint32_t>(k.sp + 116u, R.bits(3));
            R.fbits(0, g.read<uint32_t>(kRepickTable + 16u));
            g.write<uint32_t>(k.sp + 120u, R.bits(2));
            g.write<uint32_t>(k.sp + 124u, R.bits(1));
            g.write<uint32_t>(k.sp + 128u, R.bits(0));
            PES6_CALL_B(fnRandom, 0x00C693FCu);
            R.s32(v0, R.u32(v0) << 2);
            R.s32(v0, R.u32(v0) + k.sp);
            const uint32_t next = g.read<uint32_t>(R.u32(v0) + 112u);
            R.s32(v0, next);
            g.write<uint32_t>(p + kPattern, next);
            return true;
        }

        // the point x = f0 (the blend's result), then the jitter of a class-7 man in mode 4 on his turn, added to the
        // point (labels 0xC69480 / 0xC69908); backPc != 0: the defenders' copy ends with the branch back to 0xC695D0
        bool jitterPoint(Fk &k, uint32_t siteTurn, uint32_t siteDiceX, uint32_t siteDiceZ, uint32_t backPc)
        {
            FK_LOCALS;
            R.s32(v0, 0x00CB0000u); // footprint
            R.s32(v1, 7u);
            g.write<float>(kPointX, c->f[0]);
            const uint8_t cls = g.read<uint8_t>(p + kClass);
            R.ze32(v0, cls); // footprint
            if (cls == 7u)
            {
                const uint16_t mode = g.read<uint16_t>(p + kMode);
                R.ze32(v1, mode); // footprint
                R.s32(v0, 4u);
                if (mode == 4u)
                {
                    const int32_t busy = g.read<int32_t>(p + kBusy);
                    R.s32(v0, uint32_t(busy)); // footprint
                    if (busy == 0)
                    {
                        R.u64(a0, R(s4));
                        PES6_CALL_B(fnOwnStride, siteTurn);
                        if (R(v0) == 0u)
                        {
                            hit(F_Jitter);
                            R.s32(a0, uint32_t(T.jitterChoices));
                            PES6_CALL_B(fnRandom, siteDiceX);
                            R.s32(v0, R.u32(v0) * uint32_t(T.jitterStep));
                            R.s32(a0, uint32_t(T.jitterChoices));
                            R.s32(v0, R.u32(v0) - uint32_t(T.jitterOffset));
                            g.write<uint16_t>(p + kJitterX, uint16_t(R.u32(v0)));
                            PES6_CALL_B(fnRandom, siteDiceZ);
                            R.s32(v0, R.u32(v0) * uint32_t(T.jitterStep));
                            R.s32(v0, R.u32(v0) - uint32_t(T.jitterOffset));
                            g.write<uint16_t>(p + kJitterZ, uint16_t(R.u32(v0)));
                        }
                    }
                }
            }
            // (label 0xC694EC / 0xC69974) add the jitter
            const int16_t jx = g.read<int16_t>(p + kJitterX);
            R.s32(a1, uint32_t(int32_t(jx)));
            c->f[1] = k.f32(kPointX);
            c->f[0] = k.f32(kPointZ);
            R.s32(a0, 0x00CB0000u); // footprint
            R.s32(v0, 0x00CB0000u);
            R.cvt(2, 2, jx);
            c->f[1] = FPU_ADD_S(c->f[1], c->f[2]);
            g.write<float>(kPointX, c->f[1]);
            const int16_t jz = g.read<int16_t>(p + kJitterZ);
            R.s32(v1, uint32_t(int32_t(jz)));
            R.cvt(1, 1, jz);
            c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
            g.write<float>(kPointZ, c->f[0]);
            if (backPc != 0u)
                PES6_BACK_B(backPc, 0x00C695D0u);
            return true;
        }

        // ---- the attackers' point after the pattern (label 0xC6941C): the line blend, the jitter, the pitch, apart
        bool attackPoint(Fk &k)
        {
            FK_LOCALS;
            const uint8_t role = g.read<uint8_t>(p + kRole);
            R.ze32(v1, role);
            R.u64(v0, role < 8u ? 1u : 0u);
            bool blend = role >= 8u;
            if (blend)
            {
                R.u64(at, role < 29u ? 1u : 0u);
                blend = role < 29u;
            }
            if (blend)
            {
                hit(F_AttackLine);
                const uint8_t team = g.read<uint8_t>(p + kTeam), side = g.read<uint8_t>(p + kSide);
                R.ze32(a2, team); // footprint
                c->f[12] = k.f32(kPointX);
                R.ze32(a0, side);
                R.s32(v1, kSideLine);
                const uint8_t w = g.read<uint8_t>(kTacticByte + team);
                R.ze32(a1, w);
                c->f[13] = k.f32(kSideLine + 4u * side);
                R.s32(v0, w * uint32_t(T.lineStep));
                R.cvt(14, 0, int32_t(R.u32(v0)));
                PES6_CALL_B(fnLerpPercent, 0x00C69478u);
                if (!jitterPoint(k, 0x00C694B4u, 0x00C694C4u, 0x00C694D8u, 0u))
                    return false;
            }
            // (label 0xC69530) |x| at most the pitch
            R.s32(v0, 0x00CB0000u); // footprint
            c->f[1] = k.f32(kPointX);
            c->f[2] = FPU_ABS_S(c->f[1]);
            R.fconst(0, v0, T.pitchX);
            if (!R.le(2, 0))
            {
                R.fbits(0, 0u);
                const bool neg = R.lt(1, 0);
                hit(neg ? F_ClampNeg : F_ClampPos);
                R.s32(v0, neg ? 0xFFFFFFFFu : 1u);
                R.cvt(1, 0, int32_t(R.u32(v0)));
                R.s32(v1, bitsOf(T.pitchX)); // footprint
                R.s32(v0, 0x00CB0000u);
                c->f[0] = T.pitchX;
                c->f[0] = FPU_MUL_S(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
            }
            R.u64(a0, R(s4));
            R.s32(a1, uint32_t(T.attackApart));
            R.s32(a2, p + kApartId);
            PES6_CALL_B(fnKeepApart, 0x00C695A8u);
            return true;
        }

        // ---- sub-step 1, the attackers (label 0xC68EA8)
        bool attackStep(Fk &k)
        {
            FK_LOCALS;
            hit(F_Attack);
            R.u64(a0, R(s4));
            PES6_CALL_B(fnLayout, 0x00C68EA8u);
            const int32_t pat = g.read<int32_t>(p + kPattern);
            R.s32(v0, uint32_t(pat));
            R.u64(at, R(v0) < 8u ? 1u : 0u);
            if (R(at) == 0u)
            {
                hit(F_PatternOut);
                g.write<int32_t>(p + kPattern, 0);
                return attackPoint(k);
            }
            const uint32_t label = g.read<uint32_t>(kPatternTable + 4u * uint32_t(pat));
            // footprint: the jump table
            R.s32(a0, kPatternTable);
            R.s32(v1, kPatternTable + 4u * uint32_t(pat));
            R.s32(v1, label);
            if (label == kWaitLabel)
            {
                if (!patternWait(k))
                    return false;
            }
            else if (label == kCheckLabel)
                patternCheck(k);
            else if (label == kLineLabel)
            {
                if (!patternLine(k))
                    return false;
            }
            else if (!patternAround(k))
                return false;
            return attackPoint(k);
        }

        // ---- sub-steps 2/3, the defenders (label 0xC695B8)
        bool defendStep(Fk &k)
        {
            FK_LOCALS;
            hit(F_Defend);
            R.u64(a0, R(s4));
            PES6_CALL_B(fnLayout, 0x00C695B8u);
            const uint8_t role = g.read<uint8_t>(p + kRole);
            R.ze32(v0, role);
            R.u64(at, role < 10u ? 1u : 0u);
            if (role >= 10u)
            {
                // (label 0xC698B8) x toward his own offside line, the jitter
                hit(F_DefendLine);
                const uint8_t team = g.read<uint8_t>(p + kTeam), side = g.read<uint8_t>(p + kSide);
                R.ze32(a3, team); // footprint
                c->f[12] = k.f32(kPointX);
                R.ze32(a0, side);
                R.s32(v1, kLineX);
                R.s32(a1, uint32_t(T.defendLineBase));
                const uint8_t w = g.read<uint8_t>(kTacticByte + team);
                R.ze32(a2, w);
                c->f[13] = k.f32(kLineX + 4u * side);
                R.s32(v0, uint32_t(T.defendLineBase) - w * uint32_t(T.lineStep));
                R.cvt(14, 0, int32_t(R.u32(v0)));
                PES6_CALL_B(fnLerpPercent, 0x00C69900u);
                if (!jitterPoint(k, 0x00C6993Cu, 0x00C6994Cu, 0x00C69960u, 0x00C699B4u))
                    return false;
            }
            // (label 0xC695D0) never deeper than the middle of the line height and the offside line
            {
                const uint8_t side = g.read<uint8_t>(p + kSide);
                R.ze32(a2, side); // footprint
                c->f[4] = k.f32(kPointDir);
                R.s32(a1, uint32_t(side) << 1);
                R.s32(a0, kLineHeight + 2u * side);
                R.fconst(1, v0, T.lineDiv);
                c->f[0] = k.f32(kPointX);
                R.s32(v0, kLineX + 4u * side); // footprint
                const int16_t height = g.read<int16_t>(kLineHeight + 2u * side);
                R.s32(v1, uint32_t(int32_t(height)));
                c->f[2] = k.f32(kLineX + 4u * side);
                c->f[0] = FPU_MUL_S(c->f[0], c->f[4]);
                R.cvt(3, 3, height);
                c->f[2] = FPU_ADD_S(c->f[3], c->f[2]);
                c->f[2] = g.fdiv(c->f[2], c->f[1]);
                c->f[1] = FPU_MUL_S(c->f[4], c->f[2]);
                if (!R.le(1, 0))
                {
                    hit(F_DefendClamp);
                    R.s32(v0, 0x00CB0000u); // footprint
                    g.write<float>(kPointX, c->f[2]);
                    PES6_BACK_B(0x00C699C0u, 0x00C69640u);
                }
            }
            // (label 0xC69640) the goal-line guard
            R.u64(a0, R(s4));
            PES6_CALL_B(fnGoalLineGuard, 0x00C69640u);
            if (R(v0) != 0u)
            {
                hit(F_GoalLine);
                R.s32(a0, 0x00CB0000u); // footprint
                c->f[0] = k.f32(kPointDir);
                R.fconst(1, v0, -T.goalLineX);
                R.s32(v1, 0x00CB0000u); // footprint
                R.s32(v0, 0x00CB0000u);
                g.write<uint32_t>(kPointZ, 0u);
                c->f[0] = FPU_MUL_S(c->f[1], c->f[0]);
                g.write<float>(kPointX, c->f[0]);
                PES6_BACK_B(0x00C699ECu, 0x00C69650u);
            }
            // (label 0xC69650)
            R.u64(a0, R(s4));
            R.s32(a1, uint32_t(T.defendApart));
            R.s32(a2, p + kApartId);
            PES6_CALL_B(fnKeepApart, 0x00C69658u);
            return true;
        }

        // ---- everybody: the distance from the ball (label 0xC69660)
        bool awayFromBall(Fk &k)
        {
            FK_LOCALS;
            {
                const uint32_t b = k.ball();
                R.s32(v0, b);
                c->f[1] = k.f32(b + 0x10u);
                c->f[0] = k.f32(b + 0x18u);
                R.s32(a1, uint32_t(R.truncw(1)));
                R.s32(a2, uint32_t(R.truncw(0)));
                R.u64(a0, R(s4));
                PES6_CALL_B(fnDistance, 0x00C6967Cu);
                if (int64_t(R(v0)) < 0) // (the unsigned conversion)
                {
                    R.s32(v1, R.u32(v0) >> 1);
                    R.u64(v0, R(v0) & 1u);
                    R.u64(v1, R(v1) | R(v0));
                    R.cvt(12, 0, int32_t(R.u32(v1)));
                    c->f[12] = FPU_ADD_S(c->f[12], c->f[12]);
                }
                else
                    R.cvt(12, 0, int32_t(R.u32(v0)));
                PES6_CALL_B(fnSqrt, 0x00C696B4u);
            }
            {
                const uint32_t b = k.ball();
                R.s32(v0, b);
                const int32_t dist = R.truncw(0);
                c->f[13] = k.f32(b + 0x18u);
                c->f[14] = k.f32(p + kX);
                c->f[15] = k.f32(p + kZ);
                R.s32(s0, uint32_t(dist));
                c->f[12] = k.f32(b + 0x10u);
                PES6_CALL_B(fnDirection, 0x00C696D4u);
            }
            const bool nearBall = int32_t(R.u32(s0)) < T.ballArea;
            R.u64(v1, nearBall ? 1u : 0u);
            R.u64(s1, R(v0) & 0xFFFFu); // the direction ball -> him
            if (!nearBall)
                return true;
            // (label 0xC699F4) the point's direction from the ball, turned toward his
            hit(F_NearBall);
            {
                const uint32_t b = k.ball();
                R.s32(v0, 0x00CB0000u); // footprint
                R.s32(v1, b);
                c->f[14] = k.f32(kPointX);
                c->f[15] = k.f32(kPointZ);
                c->f[13] = k.f32(b + 0x18u);
                c->f[12] = k.f32(b + 0x10u);
                PES6_CALL_B(fnDirection, 0x00C69A0Cu);
            }
            R.u64(a0, R(v0));
            R.u64(a1, R(s1));
            R.s32(a2, T.ballTurn);
            PES6_CALL_B(fnTurnToward, 0x00C69A1Cu);
            R.u64(s0, R(v0) & 0xFFFFu);
            {
                const uint32_t b = k.ball();
                R.s32(v1, b);
                R.s32(v0, 0x00CB0000u); // footprint
                R.s32(s2, uint32_t(T.ballKeep));
                c->f[2] = k.f32(kPointX);
                c->f[3] = k.f32(b + 0x10u);
                c->f[1] = k.f32(b + 0x18u);
                c->f[0] = k.f32(kPointZ);
                c->f[2] = FPU_SUB_S(c->f[3], c->f[2]);
                c->f[0] = FPU_SUB_S(c->f[1], c->f[0]);
                c->f[1] = c->f[2];
                const int32_t dx = R.truncw(1);
                const int32_t dz = R.truncw(0);
                R.s32(v0, uint32_t(dx));
                R.s32(v1, uint32_t(dz));
                R.s32(v0, uint32_t(multSquare(c, dx)));
                R.s32(at, uint32_t(T.ballFarSquared));
                R.s32(v0, uint32_t(maddSquare(c, uint32_t(dz))));
                R.u64(at, int64_t(R(v0)) < int64_t(R(at)) ? 1u : 0u);
            }
            if (R(at) == 0u)
            {
                R.u64(a0, R(s1));
                R.u64(a1, R(s0));
                PES6_CALL_B(fnHeadingDistance, 0x00C69A80u);
                R.u64(v0, R(v0) & 0xFFFFu);
                R.u64(at, int64_t(R(v0)) < int64_t(T.ballWideTurn) ? 1u : 0u);
                if (R(at) != 0u)
                {
                    hit(F_NearBallWide);
                    R.s32(s2, uint32_t(T.ballKeepWide));
                }
            }
            // (label 0xC69A9C) the point = the ball + s2 along s0
            R.u64(a0, R(s0));
            R.u64(a1, R(s2));
            PES6_CALL_B(fnSin, 0x00C69AA0u);
            {
                const uint32_t b = k.ball();
                R.fbits(0, R.u32(v0));
                R.s32(v1, b);
                R.u64(a0, R(s0));
                R.u64(a1, R(s2));
                c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[0] = k.f32(b + 0x10u);
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointX, c->f[0]);
            }
            PES6_CALL_B(fnCos, 0x00C69AC8u);
            {
                const uint32_t b = k.ball();
                R.fbits(0, R.u32(v0));
                R.s32(a0, b);
                R.s32(v1, 0x00CB0000u); // footprint
                c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
                c->f[0] = k.f32(b + 0x18u);
                c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
                g.write<float>(kPointZ, c->f[0]);
            }
            PES6_BACK_B(0x00C69AE8u, 0x00C696E8u);
            return true;
        }

        // ---- everybody: away from the taker (label 0xC696E8)
        bool awayFromTaker(Fk &k)
        {
            FK_LOCALS;
            R.s32(v1, 0x00590000u); // footprint
            R.s32(a0, 255u);
            const uint8_t taker = g.read<uint8_t>(kTaker);
            R.ze32(a1, taker);
            uint32_t slot;
            const uint32_t rec = recordOf(k, taker, a1, v1, slot);
            R.s32(v1, slot << 3); // footprint
            R.s32(a0, 0x00590000u);
            R.s32(a1, slot * 9u);
            R.s32(a0, kRecords);
            R.s32(a1, slot * 576u);
            R.s32(v1, T.takerNearSquared);
            R.s32(s0, rec);
            const uint8_t tid = g.read<uint8_t>(rec + 0x00u);
            R.ze32(a0, tid); // footprint
            R.s32(a0, tid * 4u + p);
            R.s32(a0, g.read<uint32_t>(p + kDistSq + 4u * tid));
            R.u64(v1, R(a0) < R(v1) ? 1u : 0u);
            if (R(v1) == 0u)
                return true;
            // (label 0xC69AF0) 1024 from the taker, along the ball's direction to him
            hit(F_NearTaker);
            R.u64(a0, R(s1));
            R.s32(a1, uint32_t(T.takerKeep));
            PES6_CALL_B(fnSin, 0x00C69AF4u);
            R.fbits(1, R.u32(v0));
            R.s32(v1, 0x00CB0000u); // footprint
            c->f[0] = k.f32(rec + kX);
            R.u64(a0, R(s1));
            c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
            R.s32(a1, uint32_t(T.takerKeep));
            c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
            g.write<float>(kPointX, c->f[0]);
            PES6_CALL_B(fnCos, 0x00C69B18u);
            R.fbits(1, R.u32(v0));
            R.s32(v1, 0x00CB0000u); // footprint
            c->f[0] = k.f32(rec + kZ);
            c->f[1] = FPU_CVT_S_W(int32_t(R.u32(v0)));
            c->f[0] = FPU_ADD_S(c->f[0], c->f[1]);
            g.write<float>(kPointZ, c->f[0]);
            PES6_BACK_B(0x00C69B34u, 0x00C6974Cu);
            return true;
        }

        // ---- the wall men take their wall spot as home (label 0xC6974C)
        bool wallHome(Fk &k)
        {
            FK_LOCALS;
            R.s32(v1, 0x00590000u); // footprint
            R.s32(a0, 1u);
            const uint8_t dead = g.read<uint8_t>(kDeadBall);
            R.ze32(v1, dead);
            if (dead != 1u)
                return true;
            R.u64(a0, R(s4));
            PES6_CALL_B(fnInWall, 0x00C69B3Cu);
            if (R(v0) == 0u)
            {
                hit(F_NotWall);
                PES6_BACK_B(0x00C69B44u, 0x00C69760u);
                return true;
            }
            hit(F_Wall);
            c->f[0] = FPU_CVT_S_W(g.read<int32_t>(p + kPattern));
            g.write<float>(p + kHomeX, c->f[0]);
            c->f[0] = FPU_CVT_S_W(g.read<int32_t>(p + kPatternZ));
            g.write<float>(p + kHomeZ, c->f[0]);
            PES6_BACK_B(0x00C69B60u, 0x00C69760u);
            return true;
        }

        Result freeKick(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 144u, p = g.reg(4);
            if (!Guest::isPlainRam(sp, 144u) || !Guest::isPlainRam(p, sizeof(game::MatchPlayer)))
                return Result::Declined;
            for (uint32_t i = 0; i < 8u; ++i) // (a pattern target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kPatternTable + 4u * i);
                if (label != kWaitLabel && label != kCheckLabel && label != kLineLabel && label != kAroundLabel)
                    return Result::Declined;
            }
            Fk k{g, c, Cpu{c}, ai::freeKickTuning(), sp, p};
            Cpu &R = k.R;
            auto finish = [&]() -> Result {
                // footprint: the epilogue (0xC69B7C)
                R.u64(ra, g.read<uint64_t>(sp + 96));
                R.fbits(21, g.read<uint32_t>(sp + 4));
                SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
                R.fbits(20, g.read<uint32_t>(sp + 0));
                SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
                SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
                SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
                SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
                R.s32(spr, sp + 144u);
                c->branch_pc = 0x00C69B9Cu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            };

            // footprint: the prologue (frame of 144: ra, s0-s4, f20/f21; the re-pick table at 112..131)
            R.s32(spr, sp);
            R.s32(v0, 0x00590000u);
            g.write64(sp + 96, g.reg64(ra));
            R.s32(v1, 255u);
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            R.u64(s4, R(a0));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<uint32_t>(sp + 4, R.bits(21));
            g.write<uint32_t>(sp + 0, R.bits(20));
            {
                // the taker's side
                const uint8_t taker = g.read<uint8_t>(kTaker);
                R.ze32(a0, taker);
                uint32_t slot;
                recordOf(k, taker, a0, v0, slot);
                R.s32(v0, slot << 3); // footprint
                R.s32(v1, 0x00590000u);
                R.s32(a0, slot * 9u);
                R.s32(a0, slot * 576u);
                const uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.ze32(v0, step);
                R.s32(v1, kRecordSide + slot * 576u);
                const uint8_t takerSide = g.read<uint8_t>(kRecordSide + slot * 576u);
                R.ze32(a1, takerSide);
                if (step == 0u)
                {
                    // first tick (label 0xC69810): 1 for the taker's side, else 2
                    g.write<int32_t>(p + kApartId, 0);
                    R.u64(v1, R(a1) & 0xFFu);
                    const uint8_t side = g.read<uint8_t>(p + kSide);
                    R.ze32(v0, side);
                    const bool ours = R(v1) == R(v0);
                    hit(ours ? F_FirstAttack : F_FirstDefend);
                    R.s32(v0, ours ? 1u : 2u);
                    g.write<uint8_t>(p + kSubStep, ours ? 1u : 2u);
                    PES6_BACK(ours ? 0x00C69828u : 0x00C69834u, 0x00C68E78u);
                }
            }
            // ---- by sub-step (label 0xC68E78)
            {
                const uint8_t step = g.read<uint8_t>(p + kSubStep);
                R.ze32(v1, step);
                R.s32(v0, 3u);
                bool defend = step == 3u;
                if (!defend)
                {
                    R.s32(v0, 2u);
                    defend = step == 2u;
                }
                if (defend)
                {
                    if (!defendStep(k))
                        return Result::Resumed;
                }
                else
                {
                    R.s32(v0, 1u);
                    if (step == 1u)
                    {
                        if (!attackStep(k))
                            return Result::Resumed;
                    }
                    else
                        hit(F_OtherStep);
                }
            }
            // ---- everybody (label 0xC69660)
            if (!awayFromBall(k) || !awayFromTaker(k) || !wallHome(k))
                return Result::Resumed;
            // ---- (label 0xC69760) before the kick: run to the point; after: the end tests
            R.s32(v1, 0x00590000u); // footprint
            R.s32(a0, 1u);
            const uint8_t dead = g.read<uint8_t>(kDeadBall);
            R.ze32(v1, dead);
            if (dead == 1u)
            {
                R.s32(v1, 0x00590000u); // footprint
                const uint8_t id = g.read<uint8_t>(p + 0x00u), taker = g.read<uint8_t>(kTaker);
                R.ze32(a0, id);
                R.ze32(v1, taker);
                if (id == taker)
                {
                    hit(F_TakerStays);
                    return finish();
                }
                hit(F_Move);
                R.s32(v0, 0x00CB0000u); // footprint
                c->f[12] = g.read<float>(kPointX);
                c->f[13] = g.read<float>(kPointZ);
                R.u64(a0, R(s4));
                PES6_CALL(fnMoveTo, 0x00C69800u);
                return finish();
            }
            bool end = false;
            {
                R.s32(v1, 0x00590000u); // footprint
                R.s32(a0, 32767u);
                const int32_t land = g.read<int32_t>(kBallLandX);
                R.s32(v1, uint32_t(land));
                if (land == 32767)
                {
                    hit(F_EndGround);
                    end = true;
                }
            }
            if (!end)
            {
                R.s32(v1, 0x00590000u); // footprint
                const uint8_t holds = g.read<uint8_t>(kKeeperHolds);
                R.ze32(v1, holds);
                if (holds != 0u)
                {
                    hit(F_EndKeeper);
                    end = true;
                }
            }
            if (!end)
            {
                const uint32_t b = g.read<uint32_t>(kBallPtr);
                R.s32(v1, b);
                c->f[0] = FPU_ABS_S(g.read<float>(b + 0x10u));
                R.s32(v1, bitsOf(k.T.endX));
                c->f[1] = k.T.endX;
                if (R.lt(0, 1))
                {
                    hit(F_EndBallX);
                    end = true;
                }
                else
                {
                    c->f[0] = FPU_ABS_S(g.read<float>(p + kX));
                    if (!R.lt(0, 1))
                    {
                        hit(F_Waits);
                        return finish();
                    }
                    hit(F_EndPlayerX);
                    end = true;
                }
            }
            // (label 0xC69B68) the end
            R.u64(a0, R(s4));
            PES6_CALL(fnEndDecision, 0x00C69B6Cu);
            PES6_BACK(0x00C69B74u, 0x00C69808u);
            return finish();
        }
#undef FK_LOCALS
#undef PES6_CALL
#undef PES6_BACK
#undef PES6_CALL_B
#undef PES6_BACK_B
    }

    void addAiFreekickRewrites()
    {
        Rewrite r{"Pes6AiBhv_FreeKick", "aibhv", 0x00C68E00u, &freeKick, false, 4000000, 200000, 1024, 0, {}};
        r.image = "game";
        r.wholeRam = true;
        add(r);
    }
}
