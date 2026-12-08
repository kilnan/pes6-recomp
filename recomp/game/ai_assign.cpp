// The team AI's marking assignment (docs/GAME_AI.md §11.1), rewritten readable, group aiteam (part of the "Classic AI,
// deciphered" variant PES6_REWRITE=aiclassic), in the training_free overlay:
//   0x90D6F0  Pes6AiJob_MarkingAssignment  (list 1 phase E6: who of the team without the ball marks which dangerous
//                                           attacker, +0x1D5/+0x1D6; 0xCB52D8, 0xCB52DC, 0xCB5348[10], 0xCB53C5/C6)
//
// How it is written: as ai_threat.cpp. The logic reads as the game does it, one helper per step; every call goes through
// the function table, every taken backward branch is a real checkpoint (the out-of-line blocks after the loops branch
// back into them: 0x90EF00.. 0x90F108), the frame (304 bytes) and the callee-saved registers (s0-s8, f20, f21) are the
// original's at every call. The job keeps nearly all its state in registers and its callees are small, so every scratch
// register the original writes is mirrored: the instructions' register effects are written with the small Cpu helpers
// below (named after the instructions), the game logic around them.
#include "ai_assign.h"
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::ai
{
    namespace
    {
        AssignTuning g_assign;
    }
    AssignTuning &assignTuning() { return g_assign; }
}

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u, kRecordStride = 0x240u; // the match players, by id % 23
        constexpr uint32_t kLines = 0x00591E00u;        // base of the side tables: +0x4F first man [side * 2], +0x88
                                                        // back x [side], +0x90 offside line x [side]
        constexpr uint32_t kFirstManOff = 0x4Fu, kBackOff = 0x88u, kLineOff = 0x90u;
        constexpr uint32_t kCpuLevel = 0x00591BBCu;     // u8: the CPU level of a CPU-kept man [?]
        constexpr uint32_t kKeeperHolds = 0x00591F14u;  // u8: the keeper holds the ball (not open play)
        constexpr uint32_t kSquads = 0x00592980u;       // [2][32] x 0x348 (team stride 0x6900)
        constexpr uint32_t kTacticsPlan = 0x005A2021u;  // u8 per team (stride 360): the chosen plan
        constexpr uint32_t kTacticsMarking = 0x005A2073u; // u8 per team, + 82 x plan: the marking style (2: zonal only) [?]
        constexpr uint32_t kTacticsStride = 360u, kPlanStride = 82u;
        constexpr uint32_t kBallPtr = 0x003E7574u;      // *(gp - 32252): the ball object (+0x10 x, +0x18 z)
        constexpr uint32_t kBreakState = 0x003E7A08u;   // *(gp - 31080): per side breakaway flags
        constexpr uint32_t kJobBase = 0x00CB52A0u;      // the team-job block (lui 0xCB + 0x52A0)
        constexpr uint32_t kFlank = 0x00CB52D8u;        // float: the ball flank (+-5160, eased)
        constexpr uint32_t kCoverTick = 0x00CB52DCu;    // u8: counter mod 4 while everybody is covered
        constexpr uint32_t kRunnersClear = 0x00CB5308u; // u8: 0x905AE0's "fewer than 2 blockers" timer
        constexpr uint32_t kFreeDefenders = 0x00CB5348u; // u8[10]: the free defenders' ids (255 = none / taken)
        constexpr uint32_t kFreeOff = 168u;             // kFreeDefenders - kJobBase
        constexpr uint32_t kCarrierSpace = 0x00CB5397u; // u8: 0x905600, the carrier has room ahead
        constexpr uint32_t kAllCovered = 0x00CB53C5u;   // u8: 0x90F270: 2 every dangerous attacker marked close, 1, 0
        constexpr uint32_t kSomeoneFree = 0x00CB53C6u;  // u8: a dangerous attacker without a marker within 2048
        constexpr uint32_t kRoleJump = 0x0092E260u;     // training_free data: the jump table by the later man's role 0..7
        constexpr uint32_t kPairCase = 0x0090E628u, kNoPairCase = 0x0090E6B8u; // its two targets
        // the player record
        constexpr uint32_t kId = 0x00u, kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kDir = 0x14u,
                           kState16 = 0x16u, kCpuKept = 0x24u, kZoneZ = 0x78u, kX = 0xE0u, kZ = 0xE8u, kVelX = 0xF0u,
                           kDistSq = 0x158u, kThreat = 0x1D4u, kMarked = 0x1D5u, kMarkType = 0x1D6u,
                           kDesignated = 0x1D8u, kDecision = 0x1DDu, kSubStep = 0x1DEu;
        constexpr uint32_t kSquadAbility6B = 0x6Bu;
        constexpr uint8_t kZonalOnly = 2u, kMarkingDecision = 39u, kOffState = 11u;
        // the frame (304 bytes): f20 +0, f21 +4, s0..s8 +16..+144 (quadwords), ra +160; locals: the candidate loop's
        // index +176 and pointer +192, the threat list's pointer +208, the best cost +224, the threat count +240, the
        // threat list (10 words) +256
        constexpr uint32_t kFrame = 304u, kCandIdx = 176u, kCandPtr = 192u, kListPtr = 208u, kBest = 224u,
                           kCount = 240u, kList = 256u;

        // the functions it calls
        constexpr uint32_t fnInPlay = 0xA07B40u;          // the ball in play
        constexpr uint32_t fnFirstOutfield = 0x98EC40u;   // (0: the team with the ball, 1: without): its first outfield record
        constexpr uint32_t fnPhaseOf = 0x98ED30u;         // (id): MatchPlayer::teamPhase
        constexpr uint32_t fnLerpPercent = 0x9835C0u;     // f0 = lerp(f12, f13, f14 %), leaf
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;         // (p): the player takes part
        constexpr uint32_t fnCoverage = 0x90F270u;        // 2: every dangerous attacker marked close, 1, 0: one free ahead
        constexpr uint32_t fnFreeToDrop = 0x910D80u;      // (p): his man no longer needs marking / he is busy
        constexpr uint32_t fnCloserMate = 0x90F150u;      // (p): a team-mate on the same man with a better claim
        constexpr uint32_t fnRescale = 0x288670u;         // (v, base): (v - base) * 100 / (100 - base)
        constexpr uint32_t fnPartnership = 0x99F400u;     // (a, b): the squad's pair byte of a and b (same team) [?]
        constexpr uint32_t fnMatesBehind = 0x9040C0u;     // (p, 1): his team-mates deeper than him (not the first man)
        constexpr uint32_t fnAttackerClass = 0x90B8B0u;   // (p, 1): +0x1FD: 0 / 1 / 2 [?]
        constexpr uint32_t fnMarkFollowUp = 0x90F650u;    // the designated markers' follow-up (marking type 2) [?]

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, t0 = 8, t1 = 9, t2 = 10, t3 = 11, t4 = 12, t5 = 13,
            t6 = 14, t7 = 15, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20, s5 = 21, s6 = 22, s7 = 23, spr = 29, s8 = 30,
            ra = 31
        };
        uint32_t bitsOf(float f)
        {
            uint32_t b;
            std::memcpy(&b, &f, 4);
            return b;
        }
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
        // the register effects of the instructions, as the recompiled macros write them (low 64 bits)
        struct Cpu
        {
            Guest &g;
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            int64_t s64(int r) const { return GPR_S64(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            uint32_t lbu(int r, uint32_t a)
            {
                const uint8_t v = g.read<uint8_t>(a);
                SET_GPR_ZE32(c, r, v);
                return v;
            }
            uint32_t lw(int r, uint32_t a)
            {
                const uint32_t v = g.read<uint32_t>(a);
                s32(r, v);
                return v;
            }
            void sb(uint32_t a, int r) { g.write<uint8_t>(a, uint8_t(u32(r))); }
            void sw(uint32_t a, int r) { g.write<uint32_t>(a, u32(r)); }
            void lwc1(int f, uint32_t a) { c->f[f] = g.read<float>(a); }
            void swc1(uint32_t a, int f) { g.write<float>(a, c->f[f]); }
            void li(int r, int32_t v) { s32(r, uint32_t(v)); }
            void lui(int r, uint32_t imm) { s32(r, imm << 16); }
            void move(int r, int s) { u64(r, (*this)(s)); }
            void addiu(int r, int s, int32_t imm) { s32(r, u32(s) + uint32_t(imm)); }
            void addu(int r, int a, int b) { s32(r, u32(a) + u32(b)); }
            void subu(int r, int a, int b) { s32(r, u32(a) - u32(b)); }
            void negu(int r, int s) { s32(r, 0u - u32(s)); }
            void sll(int r, int s, int n) { s32(r, u32(s) << n); }
            void srl(int r, int s, int n) { s32(r, u32(s) >> n); }
            void andi(int r, int s, uint16_t m) { u64(r, (*this)(s) & m); }
            void xori(int r, int s, uint16_t m) { u64(r, (*this)(s) ^ m); }
            void or_(int r, int a, int b) { u64(r, (*this)(a) | (*this)(b)); }
            void slti(int r, int s, int32_t imm) { u64(r, s64(s) < int64_t(imm) ? 1u : 0u); }
            void sltiu(int r, int s, int32_t imm) { u64(r, (*this)(s) < uint64_t(int64_t(imm)) ? 1u : 0u); }
            void slt(int r, int a, int b) { u64(r, s64(a) < s64(b) ? 1u : 0u); }
            void sltu(int r, int a, int b) { u64(r, (*this)(a) < (*this)(b) ? 1u : 0u); }
            // div rs, rt; mfhi rd
            void modulo(int rd, int rs, int rt)
            {
                divide(c, int32_t(u32(rs)), int32_t(u32(rt)));
                u64(rd, c->hi);
            }
            // a float constant built with lui (+ ori) in a GPR
            void fconst(int r, float v) { s32(r, bitsOf(v)); }
            void fbits(int f, uint32_t b) { std::memcpy(&c->f[f], &b, 4); }
            void mtc1(int f, int r) { fbits(f, u32(r)); }
            void mfc1(int r, int f)
            {
                uint32_t b;
                std::memcpy(&b, &c->f[f], 4);
                s32(r, b);
            }
            void cvtsw(int fd, int fs)
            {
                int32_t t;
                std::memcpy(&t, &c->f[fs], 4);
                c->f[fd] = FPU_CVT_S_W(t);
            }
            void cvtws(int fd, int fs)
            {
                const int32_t t = FPU_CVT_W_S(c->f[fs]);
                std::memcpy(&c->f[fd], &t, 4);
            }
            void abs(int fd, int fs) { c->f[fd] = FPU_ABS_S(c->f[fs]); }
            void add(int fd, int a, int b) { c->f[fd] = FPU_ADD_S(c->f[a], c->f[b]); }
            void sub(int fd, int a, int b) { c->f[fd] = FPU_SUB_S(c->f[a], c->f[b]); }
            void mul(int fd, int a, int b) { c->f[fd] = FPU_MUL_S(c->f[a], c->f[b]); }
            void adda(int a, int b) { c->f_acc = FPU_ADD_S(c->f[a], c->f[b]); }
            void madd(int fd, int a, int b) { c->f[fd] = FPU_ADD_S(c->f_acc, FPU_MUL_S(c->f[a], c->f[b])); }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            bool clt(int a, int b)
            {
                const bool v = FPU_C_OLT_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            bool cle(int a, int b)
            {
                const bool v = FPU_C_OLE_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            // trunc.w.s f0, fs; mfc1 r, f0; |r| (blez / negu)
            int32_t absTrunc(int r, int fs)
            {
                cvtws(0, fs);
                mfc1(r, 0);
                if (s64(r) <= 0)
                    negu(r, r);
                return int32_t(u32(r));
            }
            // the record of an id: id % 23 (255 -> 1) x 0x240 + 0x58E5B0, the game's three-instruction multiply
            // (rd = slot << 3 + slot, << 6); the address goes to dst
            void recordOf(int dst, int slotReg, int tmp, int baseReg)
            {
                sll(tmp, slotReg, 3);
                addu(tmp, tmp, slotReg);
                sll(tmp, tmp, 6);
                addu(dst, baseReg, tmp);
            }
        };
        struct Job
        {
            Guest &g;
            R5900Context *c;
            Cpu &R;
            const ai::AssignTuning &T;
            uint32_t sp;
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
#define PES6_JOB                                                                                                       \
    Guest &g = J.g;                                                                                                    \
    R5900Context *c = J.c;                                                                                             \
    Cpu &R = J.R;                                                                                                      \
    const ai::AssignTuning &T = J.T;                                                                                   \
    (void)g;                                                                                                           \
    (void)c;                                                                                                           \
    (void)T

        // =============================================================================================================
        // 0x90D6F0 Pes6AiJob_MarkingAssignment (team job, list 1 phase E6; no arguments)
        //   0xCB53C6 = 0. Only in play (0xA07B40) and when the keeper does not hold the ball (0x591F14 = 0).
        //   0. Zonal tactics (the team's marking style 0x5A2073[plan * 82] = 2): every man of the defending team in
        //      decision 43/44 drops his man (+0x1D5 = 0); nothing else.
        //   1. The ball flank 0xCB52D8: +-5160 by the ball's z side when |ball z| > 5160, else 3 % per call toward the
        //      ball's z; then 3 % toward 0 when the carrier has room (0xCB5397), the attackers break away
        //      ((gp-31080)[side ^ 1]) or the defending phase is 4/5.
        //   2. The threat list (10 words, 255 = none): the attackers on the pitch rated 3 (+0x1D4), not "off" (+0x16 =
        //      11), not their side's first man; phase 5 leaves out the wide ones (|z| > 5160, or on the ball's side,
        //      wider than the ball and than 2344).
        //   3. 0xCB53C5 = 0x90F270() (2: every dangerous attacker marked close); when 2 the rest runs only every 4th
        //      call (0xCB52DC = (+1) & 3, run when 0).
        //   4. Stale marks: a defender drops his man when 0x910D80 frees him, when the man is rated 0, or when
        //      0x90F150 finds a team-mate with a better claim on him.
        //   5. The free defenders (+0x1D8 < 2: not a designated marker; the designated ones keep theirs): near his own
        //      line (6144) and deeper than his back x or a role < 24, or in a special marking (decision 39 sub-step
        //      5/7/8/9/10, marking type 1/4); others, roles 4/5 (sweepers) and CPU-kept men released by the CPU level
        //      drop their man. A man who keeps his man (the special marking, or phase-dependent tests) takes that man
        //      off the threat list; everybody else goes into the free list 0xCB5348.
        //   6. The threat list sorted by |flank - z| + 4 |x - ball x| (ahead of the ball) or 4 |x - line| + 16 |vx|
        //      (running toward goal); the free defenders by |flank - z| (+ 4 |x - ball x|); centre-backs 8/9 ordered
        //      by z when closer than 512 + 16 x their partnership.
        //   7. Each threat in order takes the free defender with the lowest cost (see markCost) below 26930:
        //      +0x1D5 = the attacker, +0x1D6 = 0, the defender leaves the free list.
        //   8. The defenders left free drop their man; 0xCB53C6 = 1 when a threat still listed has no defender on him
        //      within 2048 (squared distances +0x158); then 0x90F650.
        enum AssignPath : int
        {
            P_NotInPlay, P_KeeperHolds, P_Zonal, P_ZonalDrop, P_FlankEase, P_FlankEdge, P_FlankToZero,
            L_NotOnPitch, L_Off, L_FirstMan, L_Phase5Wide, L_Phase5Side, L_Listed,
            C_AllCovered, C_TickWait, C_TickRun,
            S_Freed, S_ManCalm, S_CloserMate,
            D_Designated, D_Freed, D_NearLineDeep, D_NearLineRole, D_Special, D_Released, D_Sweeper,
            D_CpuKept, D_CpuOther, D_CpuRelease, D_CpuAbility, D_NoMan, D_KeepSpecial, D_DeepKeep, D_DeepWide,
            D_MidKeep, D_MidSide, D_LineKeep, D_ToFreeList, D_KeepListed, D_KeepUnlisted,
            O_ThreatSwap, O_FreeSwap, O_Pair, O_PairSwap8, O_PairSwap9,
            A_Breakaway, A_OutOfZone, A_NearLine, A_FewBehind, A_WideZone, A_SameMan1, A_SameMan2, A_SameMan0,
            A_FullBackSkip, A_FullBackWide, A_FullBackOut, A_CentreBack, A_AheadOfMan, A_Midfield, A_MidfieldCost,
            A_Forward1, A_Forward2, A_ForwardOther, A_HighPhase, A_Best, A_Assigned, A_Nobody,
            U_Drop, U_Uncovered, U_FarMarker, P_Count
        };
        const char *const kAssignNames[P_Count] = {
            "notInPlay", "keeperHolds", "zonal", "zonalDrop", "flankEase", "flankEdge", "flankToZero",
            "l.notOnPitch", "l.off", "l.firstMan", "l.phase5Wide", "l.phase5Side", "l.listed",
            "allCovered", "tickWait", "tickRun",
            "s.freed", "s.manCalm", "s.closerMate",
            "d.designated", "d.freed", "d.nearLineDeep", "d.nearLineRole", "d.special", "d.released", "d.sweeper",
            "d.cpuKept", "d.cpuOther", "d.cpuRelease", "d.cpuAbility", "d.noMan", "d.keepSpecial", "d.deepKeep",
            "d.deepWide", "d.midKeep", "d.midSide", "d.lineKeep", "d.toFreeList", "d.keepListed", "d.keepUnlisted",
            "o.threatSwap", "o.freeSwap", "o.pair", "o.pairSwap8", "o.pairSwap9",
            "a.breakaway", "a.outOfZone", "a.nearLine", "a.fewBehind", "a.wideZone", "a.sameMan1", "a.sameMan2",
            "a.sameMan0", "a.fullBackSkip", "a.fullBackWide", "a.fullBackOut", "a.centreBack", "a.aheadOfMan",
            "a.midfield", "a.midfieldCost", "a.forward1", "a.forward2", "a.forwardOther", "a.highPhase", "a.best",
            "a.assigned", "a.nobody",
            "u.drop", "u.uncovered", "u.farMarker"};
        uint64_t g_assignHits[P_Count];
        const Coverage g_assignCov{"0x90D6F0 Pes6AiJob_MarkingAssignment", kAssignNames, g_assignHits, P_Count};
        void hit(int path) { ++g_assignHits[path]; }

        // +0x1D5 = 0 if set (lbu v0; beqz; sb zero)
        void dropMan(Job &J, uint32_t p)
        {
            PES6_JOB;
            if (R.lbu(v0, p + kMarked) != 0u)
                g.write<uint8_t>(p + kMarked, 0);
        }

        // ---- the epilogue (0x90F110)
        Result finish(Job &J)
        {
            PES6_JOB;
            const uint32_t sp = J.sp;
            R.u64(ra, g.read<uint64_t>(sp + 160));
            SET_GPR_VEC(c, s8, g.read<__m128i>(sp + 144));
            c->f[21] = g.read<float>(sp + 4);
            SET_GPR_VEC(c, s7, g.read<__m128i>(sp + 128));
            c->f[20] = g.read<float>(sp + 0);
            SET_GPR_VEC(c, s6, g.read<__m128i>(sp + 112));
            SET_GPR_VEC(c, s5, g.read<__m128i>(sp + 96));
            SET_GPR_VEC(c, s4, g.read<__m128i>(sp + 80));
            SET_GPR_VEC(c, s3, g.read<__m128i>(sp + 64));
            SET_GPR_VEC(c, s2, g.read<__m128i>(sp + 48));
            SET_GPR_VEC(c, s1, g.read<__m128i>(sp + 32));
            SET_GPR_VEC(c, s0, g.read<__m128i>(sp + 16));
            R.s32(spr, sp + kFrame);
            c->branch_pc = 0x0090F140u;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // ---- 0. the team's marking style (0x90D75C): true = zonal (2)
        bool zonalStyle(Job &J)
        {
            PES6_JOB;
            const uint32_t first = R.u32(s4);
            const uint32_t team = R.lbu(a3, first + kTeam);
            const uint32_t table = kTacticsStride * team;
            const uint32_t plan = g.read<uint8_t>(kTacticsPlan + table);
            const uint32_t style = g.read<uint8_t>(kTacticsMarking + table + kPlanStride * plan);
            // footprint: a3 = 15 team, a2 = plan, a1 = 82 plan, a0 = the style, v1 = 2, s7 = the phase
            R.s32(a3, 15u * team);
            R.s32(a2, plan);
            R.s32(a1, kPlanStride * plan);
            R.s32(a0, style);
            R.li(v1, kZonalOnly);
            R.andi(s7, v0, 0xFF);
            return style == kZonalOnly;
        }
        // zonal: the 11 from the first outfielder drop their man in decision 43/44 (0x90D7B8)
        bool zonalDrop(Job &J)
        {
            PES6_JOB;
            R.u64(a0, 0);
            for (;;)
            {
                const uint32_t p = R.u32(s4);
                const uint32_t d = R.lbu(v1, p + kDecision);
                R.s32(v1, d - 43u);
                R.sltiu(at, v1, 2);
                if (R(at) != 0u && R.lbu(v1, p + kMarked) != 0u)
                {
                    hit(P_ZonalDrop);
                    g.write<uint8_t>(p + kMarked, 0);
                }
                R.addiu(a0, a0, 1);
                R.slti(v1, a0, 11);
                R.addiu(s4, s4, int32_t(kRecordStride));
                if (R(v1) == 0u)
                    break;
                PES6_BACK_B(0x0090D7E8u, 0x0090D7BCu);
            }
            return true;
        }

        // ---- 1. the ball flank 0xCB52D8 (0x90D7F8)
        bool ballFlank(Job &J)
        {
            PES6_JOB;
            const uint32_t ball = R.lw(v0, kBallPtr);
            R.lwc1(13, ball + 0x18u);
            R.abs(1, 13);
            R.fconst(v0, T.flankWidth);
            R.mtc1(0, v0);
            if (R.cle(1, 0))
            {
                hit(P_FlankEase); // (0x90EF00)
                R.lui(v0, 0xCB);
                R.fconst(v1, T.flankEase);
                R.mtc1(14, v1);
                R.lwc1(12, kFlank);
                PES6_CALL_B(fnLerpPercent, 0x0090EF0Cu);
                R.lui(v0, 0xCB);
                R.swc1(kFlank, 0);
                PES6_BACK_B(0x0090EF18u, 0x0090D868u);
            }
            else
            {
                hit(P_FlankEdge);
                R.fbits(0, 0);
                R.li(v0, R.clt(13, 0) ? -1 : 1);
                R.mtc1(0, v0);
                R.cvtsw(1, 0);
                R.s32(v0, bitsOf(T.flankWidth) & 0xFFFF0000u); // lui v0; ori v1, v0
                R.fconst(v1, T.flankWidth);
                R.lui(v0, 0xCB);
                R.mtc1(0, v1);
                R.mul(0, 0, 1);
                R.swc1(kFlank, 0);
            }
            // 0x90D868: back toward 0 when the carrier has room, a breakaway, or phase 4/5
            R.lui(v0, 0xCB);
            bool toZero = R.lbu(v0, kCarrierSpace) != 0u;
            if (!toZero)
            {
                R.lbu(v1, R.u32(s4) + kSide);
                R.lw(v0, kBreakState);
                R.xori(v1, v1, 1);
                R.addu(v0, v0, v1);
                toZero = R.lbu(v0, R.u32(v0)) != 0u;
                if (!toZero)
                {
                    R.slti(at, s7, 4);
                    toZero = R(at) == 0u;
                }
            }
            if (toZero)
            {
                hit(P_FlankToZero); // (0x90EF20)
                R.fconst(v0, T.flankEase);
                R.mtc1(14, v0);
                R.fbits(13, 0);
                R.lui(v0, 0xCB);
                R.lwc1(12, kFlank);
                PES6_CALL_B(fnLerpPercent, 0x0090EF30u);
                R.lui(v0, 0xCB);
                R.swc1(kFlank, 0);
                PES6_BACK_B(0x0090EF3Cu, 0x0090D8A0u);
            }
            return true;
        }

        // ---- 2. the threat list (0x90D8A0)
        // one attacker (after 0xBDB8B0 at 0x90D8F0): s0 = his record, s1 = the list's end
        void listThreat(Job &J)
        {
            PES6_JOB;
            const uint32_t p = R.u32(s0);
            if (R(v0) == 0u)
            {
                hit(L_NotOnPitch);
                return;
            }
            const uint32_t state = R.lbu(v1, p + kState16);
            R.li(v0, kOffState);
            if (state == kOffState)
            {
                hit(L_Off);
                return;
            }
            const uint32_t side = R.lbu(v1, p + kSide);
            R.lui(v0, 0x59);
            R.addiu(v0, v0, int32_t(kLines & 0xFFFFu));
            const uint32_t id = R.lbu(a0, p + kId);
            R.sll(v1, v1, 1);
            R.addu(v0, v0, v1);
            const uint32_t first = R.lbu(v0, kLines + 2u * side + kFirstManOff);
            if (id == first)
            {
                hit(L_FirstMan);
                return;
            }
            R.li(v0, 5);
            if (R(s7) == 5u)
            {
                R.lwc1(2, p + kZ);
                R.abs(1, 2);
                R.fconst(v0, T.phase5Width);
                R.mtc1(0, v0);
                if (!R.cle(1, 0))
                {
                    hit(L_Phase5Wide);
                    return;
                }
                R.fbits(0, 0);
                R.li(v1, R.clt(2, 0) ? -1 : 1);
                const uint32_t ball = R.lw(v0, kBallPtr);
                R.fbits(0, 0);
                R.lwc1(1, ball + 0x18u);
                R.li(v0, R.clt(1, 0) ? -1 : 1);
                if (R(v0) == R(v1))
                {
                    R.abs(1, 1);
                    R.abs(0, 2);
                    if (R.clt(1, 0))
                    {
                        R.abs(1, 2);
                        R.fconst(v0, T.phase5Wide);
                        R.mtc1(0, v0);
                        if (!R.cle(1, 0))
                        {
                            hit(L_Phase5Side);
                            return;
                        }
                    }
                }
            }
            // 0x90D9E4
            const uint32_t threat = R.lbu(v1, p + kThreat);
            R.li(v0, 3);
            if (threat != 3u)
                return;
            hit(L_Listed);
            R.lw(v0, J.sp + kCount);
            R.andi(v1, a0, 0xFF);
            R.sw(R.u32(s1), v1);
            R.addiu(s1, s1, 4);
            R.addiu(v0, v0, 1);
            R.sw(J.sp + kCount, v0);
        }
        bool threatList(Job &J)
        {
            PES6_JOB;
            const uint32_t sp = J.sp;
            R.addiu(v0, spr, int32_t(kList));
            R.u64(a0, 0);
            R.sw(sp + kListPtr, v0);
            R.move(a1, v0);
            R.li(v1, 255);
            for (;;) // two rows of 5
            {
                const uint32_t row = R.u32(a1);
                R.sw(row + 0, v1);
                R.addiu(a0, a0, 5);
                R.sw(row + 4, v1);
                R.slti(v0, a0, 10);
                R.sw(row + 8, v1);
                R.sw(row + 12, v1);
                R.sw(row + 16, v1);
                R.addiu(a1, a1, 20);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090D8D0u, 0x0090D8B4u);
            }
            R.u64(a0, 0);
            PES6_CALL_B(fnFirstOutfield, 0x0090D8D8u);
            R.lw(s1, sp + kListPtr);
            R.move(s0, v0);
            g.write<uint32_t>(sp + kCount, 0);
            R.u64(s2, 0);
            for (;;)
            {
                R.move(a0, s0);
                PES6_CALL_B(fnOnPitch, 0x0090D8F0u);
                listThreat(J);
                R.addiu(s2, s2, 1);
                R.slti(v0, s2, 10);
                R.addiu(s0, s0, int32_t(kRecordStride));
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090DA14u, 0x0090D8F0u);
            }
            return true;
        }

        // ---- 3. all covered: true = go on (0x90DA1C)
        bool coverage(Job &J, bool &goOn)
        {
            PES6_JOB;
            PES6_CALL_B(fnCoverage, 0x0090DA1Cu);
            R.lui(a0, 0xCB);
            R.lui(v1, 0xCB);
            R.sb(kAllCovered, v0);
            const uint32_t covered = R.lbu(v1, kAllCovered);
            R.li(a0, 2);
            goOn = true;
            if (covered != 2u)
                return true;
            hit(C_AllCovered); // (0x90EF44)
            R.lui(v1, 0xCB);
            R.lui(a0, 0xCB);
            R.lbu(a1, kCoverTick);
            R.addiu(a1, a1, 1);
            R.lui(v1, 0xCB);
            R.sb(kCoverTick, a1);
            R.lbu(v1, kCoverTick);
            R.andi(a1, v1, T.coveredMask); // (bgez v1: a byte, always taken)
            R.lui(a0, 0xCB);
            R.lui(v1, 0xCB);
            R.sb(kCoverTick, a1);
            if (R.lbu(v1, kCoverTick) != 0u)
            {
                hit(C_TickWait);
                goOn = false;
                return true;
            }
            hit(C_TickRun);
            PES6_BACK_B(0x0090EF84u, 0x0090DA40u);
            return true;
        }

        // ---- 4. stale marks (0x90DA40)
        bool staleMarks(Job &J)
        {
            PES6_JOB;
            R.move(s1, s4);
            R.u64(s0, 0);
            for (;;)
            {
                const uint32_t p = R.u32(s1);
                if (R.lbu(v0, p + kMarked) != 0u)
                {
                    R.move(a0, s1);
                    PES6_CALL_B(fnFreeToDrop, 0x0090DA54u);
                    if (R(v0) != 0u)
                    {
                        hit(S_Freed);
                        dropMan(J, p);
                    }
                    else
                    {
                        // the man rated 0 (0x90DA78)
                        const uint32_t man = R.lbu(a1, p + kMarked);
                        R.li(v0, 255);
                        if (man == 255u)
                            R.li(a0, 1);
                        else
                        {
                            R.li(v0, 23);
                            R.modulo(a0, a1, v0);
                        }
                        R.sll(v1, a0, 3);
                        R.lui(v0, 0x59);
                        R.addu(v1, v1, a0);
                        R.addiu(v0, v0, int32_t(kRecords - 0x00590000u));
                        R.sll(v1, v1, 6);
                        R.addu(v0, v0, v1);
                        if (R.lbu(v0, R.u32(v0) + kThreat) == 0u && man != 0u)
                        {
                            hit(S_ManCalm);
                            g.write<uint8_t>(p + kMarked, 0);
                        }
                        R.move(a0, s1);
                        PES6_CALL_B(fnCloserMate, 0x0090DAD0u);
                        if (R(v0) != 0u)
                        {
                            hit(S_CloserMate);
                            dropMan(J, p);
                        }
                    }
                }
                R.addiu(s0, s0, 1);
                R.slti(v0, s0, 10);
                R.addiu(s1, s1, int32_t(kRecordStride));
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090DAF8u, 0x0090DA48u);
            }
            // the free list: 10 x 255 (0x90DB00)
            R.lui(a1, 0xCB);
            R.u64(a0, 0);
            R.addiu(a1, a1, int32_t(kJobBase & 0xFFFFu));
            R.li(v1, 255);
            for (;;)
            {
                const uint32_t row = R.u32(a1) + kFreeOff;
                R.sb(row + 0, v1);
                R.addiu(a0, a0, 5);
                R.sb(row + 1, v1);
                R.slti(v0, a0, 10);
                R.sb(row + 2, v1);
                R.sb(row + 3, v1);
                R.sb(row + 4, v1);
                R.addiu(a1, a1, 5);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090DB2Cu, 0x0090DB10u);
            }
            return true;
        }

        // ---- 5. the free defenders (0x90DB34)
        // a special marking: decision (in ld, k = 39 set by the caller) 39 with sub-step 9/8/7/10/5, or marking type
        // +0x1D6 4/1; k = the result (1/0)
        bool specialMarking(Job &J, uint32_t p, int ld, int k)
        {
            PES6_JOB;
            if (R(ld) == kMarkingDecision)
            {
                const uint32_t sub = R.lbu(ld, p + kSubStep);
                for (const int32_t s : {9, 8, 7, 10, 5})
                {
                    R.li(k, s);
                    if (sub == uint32_t(s))
                    {
                        R.li(k, 1);
                        return true;
                    }
                }
            }
            const uint32_t type = R.lbu(ld, p + kMarkType);
            R.li(k, 4);
            if (type == 4u)
            {
                R.li(k, 1);
                return true;
            }
            R.li(k, 1);
            if (type == 1u)
                return true; // (daddiu k, zero, 1)
            R.u64(k, 0);
            return false;
        }
        // a CPU-kept man (0x90EF94; a0 = 1, a1 = his role): how the CPU level lets him mark.
        // entry = 0: go on at 0x90DCDC, 1: at 0x90DCE0 (v1 = his man loaded), 2: released (next defender)
        bool cpuKept(Job &J, uint32_t p, int &entry)
        {
            PES6_JOB;
            hit(D_CpuKept);
            R.lui(v0, 0x59);
            R.li(v1, 2);
            const uint32_t level = R.lbu(v0, kCpuLevel);
            auto release = [&](uint32_t branchPc, uint32_t storePc) -> bool {
                hit(D_CpuRelease);
                entry = 2;
                if (R.lbu(v0, p + kMarked) == 0u)
                {
                    PES6_BACK_B(branchPc, 0x0090E07Cu);
                    return true;
                }
                g.write<uint8_t>(p + kMarked, 0);
                PES6_BACK_B(storePc, 0x0090E07Cu);
                return true;
            };
            entry = 0;
            if (level == 2u)
            {
                R.slti(v0, a1, T.cpuRoleLevel1);
                if (R(v0) != 0u)
                {
                    PES6_BACK_B(0x0090F004u, 0x0090DCDCu);
                    return true;
                }
                // the squad's +0x6B rescaled (0x90F00C)
                const uint32_t team = R.lbu(a2, p + kTeam);
                R.lui(a0, 0x59);
                const uint32_t slot = R.lbu(v1, p + kSlot);
                R.addiu(a0, a0, int32_t(kSquads & 0xFFFFu));
                R.li(a1, T.cpuAbilityBase);
                const uint32_t squad = kSquads + 0x6900u * team + 0x348u * slot;
                R.s32(a2, 105u * team); // footprint: a2 = 105 team, v1 = 0x6900 team + kSquads
                R.s32(v1, kSquads + 0x6900u * team);
                R.lbu(v0, squad + kSquadAbility6B);
                R.andi(a0, v0, 0x7F);
                PES6_CALL_B(fnRescale, 0x0090F054u);
                R.slti(at, v0, T.cpuAbilityMin);
                if (R(at) == 0u)
                {
                    PES6_BACK_B(0x0090F060u, 0x0090DCDCu);
                    return true;
                }
                hit(D_CpuAbility);
                return release(0x0090F06Cu, 0x0090F074u);
            }
            if (level == R.u32(a0))
            {
                R.slti(v0, a1, T.cpuRoleLevel1);
                if (R(v0) != 0u)
                {
                    PES6_BACK_B(0x0090EFE4u, 0x0090DCDCu);
                    return true;
                }
                return release(0x0090EFF0u, 0x0090EFF8u);
            }
            if (level == 0u)
            {
                R.slti(v0, a1, T.cpuRoleLevel0);
                if (R(v0) != 0u)
                {
                    PES6_BACK_B(0x0090EFC4u, 0x0090DCDCu);
                    return true;
                }
                return release(0x0090EFD0u, 0x0090EFD8u);
            }
            hit(D_CpuOther);
            R.lbu(v1, p + kMarked);
            entry = 1;
            PES6_BACK_B(0x0090EFB8u, 0x0090DCE0u);
            return true;
        }
        // phases 4/5: does he keep his man? (0x90DDF8; v0 = the man's record, a0 = the special-marking result)
        void keepDeep(Job &J, uint32_t p)
        {
            PES6_JOB;
            const uint32_t man = R.u32(v0);
            R.mtc1(0, s8);
            R.fconst(a1, T.deepAhead);
            R.lwc1(3, p + kX);
            R.cvtsw(4, 0);
            R.mtc1(1, a1);
            R.fbits(0, 0);
            R.lwc1(2, man + kX);
            R.adda(0, 1);
            R.mul(1, 3, 4);
            R.madd(0, 2, 4);
            if (!R.clt(1, 0))
                return;
            R.lui(a1, 0xCB);
            bool near = R.lbu(a1, kRunnersClear) != 0u;
            if (!near)
            {
                R.lbu(a1, p + kRole);
                R.slti(at, a1, T.deepRole);
                near = R(at) != 0u;
            }
            if (near)
            {
                R.lwc1(1, p + kZ);
                R.lwc1(0, man + kZ);
                R.sub(0, 1, 0);
                R.abs(1, 0);
                R.fconst(a1, T.deepWidth);
                R.mtc1(0, a1);
                if (R.clt(1, 0))
                {
                    hit(D_DeepKeep);
                    R.li(a0, 1);
                }
            }
            // 0x90DE78: a back-line role (< 8) lets go of a man wider than deepCentral
            R.lbu(a1, p + kRole);
            R.slti(at, a1, T.deepCentralRole);
            if (R(at) == 0u)
                return;
            R.lwc1(0, man + kZ);
            R.abs(1, 0);
            R.fconst(v0, T.deepCentral);
            R.mtc1(0, v0);
            if (R.cle(1, 0))
                return;
            hit(D_DeepWide);
            R.u64(a0, 0);
        }
        // phases 2/3 (0x90DEB4)
        void keepMiddle(Job &J, uint32_t p)
        {
            PES6_JOB;
            const uint32_t man = R.u32(v0);
            R.lui(a1, 0xCB);
            bool test = R.lbu(a1, kRunnersClear) != 0u;
            if (!test)
            {
                R.lui(a1, 0xCB);
                R.lbu(a1, kAllCovered);
                R.slti(a1, a1, 2);
                if (R(a1) == 0u)
                {
                    R.lbu(a1, p + kRole);
                    R.slti(at, a1, T.midRole);
                    test = R(at) != 0u;
                }
            }
            if (test)
            {
                R.mtc1(1, s8);
                R.fconst(a1, T.midAhead);
                R.lwc1(3, p + kX);
                R.cvtsw(4, 1);
                R.lwc1(2, man + kX);
                R.mul(3, 3, 4);
                R.mtc1(0, a1);
                R.fbits(1, 0);
                R.adda(1, 0);
                R.madd(0, 2, 4);
                if (R.clt(3, 0))
                {
                    R.lwc1(0, man + kZ);
                    R.lwc1(3, p + kZ);
                    R.sub(0, 3, 0);
                    R.abs(2, 0);
                    R.fconst(v0, T.midWidth);
                    R.mtc1(0, v0);
                    if (R.clt(2, 0))
                    {
                        const uint32_t ball = R.lw(v0, kBallPtr);
                        R.lwc1(2, ball + 0x18u);
                        R.sub(0, 3, 2);
                        R.abs(4, 0);
                        R.fconst(v0, T.midBallWidth);
                        R.mtc1(0, v0);
                        if (R.clt(4, 0))
                        {
                            hit(D_MidKeep);
                            R.li(a0, 1);
                        }
                        else
                        {
                            R.li(a1, R.clt(3, 1) ? -1 : 1);
                            R.fbits(0, 0);
                            R.li(v0, R.clt(2, 0) ? -1 : 1);
                            if (R(v0) == R(a1))
                            {
                                R.abs(1, 3);
                                R.fconst(v0, T.midCentral);
                                R.mtc1(0, v0);
                                if (R.clt(1, 0))
                                {
                                    hit(D_MidSide);
                                    R.li(a0, 1);
                                }
                            }
                        }
                    }
                }
            }
            // 0x90DFD4: near his own line and central
            const uint32_t side = R.lbu(a1, p + kSide);
            R.lui(v0, 0x59);
            R.addiu(v0, v0, int32_t(kLines & 0xFFFFu));
            R.lwc1(0, p + kX);
            R.sll(a1, a1, 2);
            R.addu(v0, v0, a1);
            R.lwc1(1, kLines + kLineOff + 4u * side);
            R.sub(0, 0, 1);
            R.abs(1, 0);
            R.fconst(v0, T.midLineBand);
            R.mtc1(0, v0);
            if (!R.clt(1, 0))
                return;
            R.lwc1(0, p + kZ);
            R.abs(1, 0);
            R.fconst(v0, T.midLineWidth);
            R.mtc1(0, v0);
            if (R.clt(1, 0))
            {
                hit(D_LineKeep);
                R.li(a0, 1);
            }
        }
        // he has a man (0x90DCE8; v1 = the man's id, a0 = 0): a0 = 1 when he keeps him
        void keepsMan(Job &J, uint32_t p)
        {
            PES6_JOB;
            R.andi(a1, v1, 0xFF);
            R.li(v0, 255);
            if (R(a1) == 255u)
                R.li(a2, 1);
            else
            {
                R.li(v0, 23);
                R.modulo(a2, a1, v0);
            }
            R.sll(a1, a2, 3);
            R.lui(v0, 0x59);
            R.addu(a1, a1, a2);
            R.addiu(v0, v0, int32_t(kRecords - 0x00590000u));
            R.lbu(a2, p + kDecision);
            R.sll(a3, a1, 6);
            R.li(a1, kMarkingDecision);
            R.addu(v0, v0, a3);
            if (specialMarking(J, p, a2, a1))
            {
                hit(D_KeepSpecial);
                R.li(a0, 1);
            }
            // by the defending phase
            const uint64_t phase = R(s7);
            R.li(a1, 3);
            if (phase == 3u)
                return keepMiddle(J, p);
            R.li(a1, 2);
            if (phase == 2u)
                return keepMiddle(J, p);
            R.li(a1, 4);
            if (phase == 4u)
                return keepDeep(J, p);
            R.li(a1, 5);
            if (phase == 5u)
                return keepDeep(J, p);
        }
        // one defender (s0 = his record, s1 = the free list's end); tail = 1 when the next-defender step is entered
        // past its s2 + 1 by a backward branch (0x90F08C)
        bool freeDefender(Job &J, int &tail)
        {
            PES6_JOB;
            const uint32_t sp = J.sp, p = R.u32(s0);
            tail = 0;
            R.lbu(v0, p + kDesignated);
            R.slti(at, v0, 2);
            if (R(at) == 0u)
            {
                hit(D_Designated);
                return true;
            }
            R.move(a0, s0);
            PES6_CALL_B(fnFreeToDrop, 0x0090DB58u);
            if (R(v0) != 0u)
            {
                hit(D_Freed);
                dropMan(J, p);
                return true;
            }
            // 0x90DB7C: near his own line, and deeper than his back x or a low role
            bool candidate = false;
            {
                const uint32_t side = R.lbu(v1, p + kSide);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, int32_t(kLines & 0xFFFFu));
                R.lwc1(3, p + kX);
                R.sll(v1, v1, 2);
                R.addu(v1, v0, v1);
                R.lwc1(0, kLines + kLineOff + 4u * side);
                R.sub(0, 3, 0);
                R.abs(1, 0);
                R.fconst(v0, T.lineBand);
                R.mtc1(0, v0);
                if (R.cle(1, 0))
                {
                    R.mtc1(1, s8);
                    R.lwc1(0, kLines + kBackOff + 4u * side);
                    R.cvtsw(2, 1);
                    R.mul(1, 0, 2);
                    R.mul(0, 3, 2);
                    if (R.cle(0, 1))
                    {
                        hit(D_NearLineDeep);
                        candidate = true;
                    }
                    else
                    {
                        R.lbu(v0, p + kRole);
                        R.slti(v0, v0, T.lineRoleLimit);
                        if (R(v0) != 0u)
                        {
                            hit(D_NearLineRole);
                            candidate = true;
                        }
                    }
                }
            }
            if (!candidate)
            {
                // 0x90DBE8: only in a special marking
                R.lbu(v1, p + kDecision);
                R.li(v0, kMarkingDecision);
                if (!specialMarking(J, p, v1, v0))
                {
                    hit(D_Released);
                    dropMan(J, p);
                    return true;
                }
                hit(D_Special);
            }
            // 0x90DC94: the sweepers (roles 5, 4) never
            const uint32_t role = R.lbu(a1, p + kRole);
            R.li(v0, 5);
            bool sweeper = role == 5u;
            if (!sweeper)
            {
                R.li(v0, 4);
                sweeper = role == 4u;
            }
            if (sweeper)
            {
                hit(D_Sweeper);
                dropMan(J, p);
                return true;
            }
            const uint32_t kept = R.lbu(v0, p + kCpuKept);
            R.li(a0, 1);
            int entry = 0;
            if (kept == 1u)
            {
                if (!cpuKept(J, p, entry))
                    return false;
                if (entry == 2)
                    return true;
            }
            if (entry == 0)
                R.lbu(v1, p + kMarked); // 0x90DCDC
            // 0x90DCE0
            R.u64(a0, 0);
            if (R(v1) != 0u)
                keepsMan(J, p);
            else
                hit(D_NoMan);
            // 0x90E038
            if (R(a0) == 0u)
            {
                hit(D_ToFreeList); // (0x90F094)
                R.lbu(v0, p + kId);
                R.sb(R.u32(s1) + kFreeOff, v0);
                R.addiu(s1, s1, 1);
                PES6_BACK_B(0x0090F09Cu, 0x0090E07Cu);
                return true;
            }
            // he keeps his man: the man leaves the threat list (0x90E040)
            R.lw(a2, sp + kListPtr);
            R.u64(a1, 0);
            R.andi(v1, v1, 0xFF);
            R.li(a0, 255);
            for (;;)
            {
                const uint32_t e = R.lw(v0, R.u32(a2));
                if (e != 255u && R(v1) == R(v0))
                {
                    hit(D_KeepListed);
                    R.lw(v0, sp + kCount);
                    R.sll(v1, a1, 2);
                    R.addiu(v0, v0, -1);
                    R.sw(sp + kCount, v0);
                    R.addu(v0, v1, spr);
                    R.sw(R.u32(v0) + kList, a0);
                    return true;
                }
                // 0x90F07C
                R.addiu(a1, a1, 1);
                R.slti(v0, a1, 10);
                R.addiu(a2, a2, 4);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090F084u, 0x0090E050u);
            }
            hit(D_KeepUnlisted);
            tail = 1;
            return true;
        }
        bool freeDefenders(Job &J)
        {
            PES6_JOB;
            R.s32(s8, uint32_t(int32_t(g.read<int16_t>(R.u32(s4) + kDir))));
            R.lui(s1, 0xCB);
            R.move(s0, s4);
            R.u64(s2, 0);
            R.addiu(s1, s1, int32_t(kJobBase & 0xFFFFu));
            for (;;)
            {
                int tail = 0;
                if (!freeDefender(J, tail))
                    return false;
                R.addiu(s2, s2, 1);
                if (tail == 1)
                    PES6_BACK_B(0x0090F08Cu, 0x0090E080u);
                R.slti(v0, s2, 10);
                R.addiu(s0, s0, int32_t(kRecordStride));
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090E084u, 0x0090DB48u);
            }
            return true;
        }

        // ---- 6. the orders
        // a threat's sort key into dst (0x90E100 for t0 -> s0, first = true; 0x90E220 for t1 -> s1): |flank - z| +
        // 4 |x - ball x| ahead of the ball (else 4 |x - the defenders' line|) + 16 |vx| running toward goal
        void threatKey(Job &J, int idReg, int dst, bool first)
        {
            PES6_JOB;
            if (R(idReg) == R(t2))
                R.move(v1, a2);
            else
                R.modulo(v1, idReg, a3);
            R.recordOf(v1, v1, v0, a1);
            const uint32_t q = R.u32(v1);
            R.lwc1(0, q + kZ);
            R.sub(0, 6, 0);
            R.absTrunc(v0, 0);
            if (first)
                R.lwc1(5, R.u32(t3));
            R.lwc1(1, q + kX);
            if (first)
                R.mul(4, 5, 3);
            R.mul(0, 3, 1);
            if (R.cle(0, 4))
            {
                const uint32_t side = R.lbu(dst, q + kSide);
                R.xori(dst, dst, 1);
                R.sll(dst, dst, 2);
                R.addu(dst, a0, dst);
                R.lwc1(0, kLines + kLineOff + 4u * (side ^ 1u));
                R.sub(0, 1, 0);
            }
            else
                R.sub(0, 1, 5);
            R.absTrunc(dst, 0);
            R.sll(dst, dst, T.threatDepthShift);
            R.addu(dst, v0, dst);
            R.lwc1(1, q + kVelX);
            R.mul(0, 1, 3);
            if (!R.cle(0, 2))
            {
                R.absTrunc(v0, 1);
                R.sll(v0, v0, T.threatRunShift);
                R.addu(dst, dst, v0);
            }
        }
        bool sortThreats(Job &J)
        {
            PES6_JOB;
            R.mtc1(0, s8);
            R.lui(v0, 0xCB);
            R.lw(v1, kBallPtr);
            R.lui(a1, 0x59);
            R.lw(t7, J.sp + kListPtr);
            R.lwc1(6, kFlank);
            R.cvtsw(3, 0);
            R.lui(a0, 0x59);
            R.u64(t5, 0);
            R.li(a2, 1);
            R.li(a3, 23);
            R.addiu(a1, a1, int32_t(kRecords - 0x00590000u));
            R.addiu(a0, a0, int32_t(kLines & 0xFFFFu));
            R.li(t2, 255);
            R.addiu(t3, v1, 16);
            R.fbits(2, 0);
            for (;;)
            {
                if (R.lw(v0, R.u32(t7)) != 255u)
                {
                    R.addiu(t4, t5, 1);
                    R.slti(at, t4, 10);
                    if (R(at) != 0u)
                    {
                        R.sll(v0, t4, 2);
                        R.addu(v0, v0, spr);
                        R.addiu(t6, v0, int32_t(kList));
                        for (;;)
                        {
                            if (R.lw(t1, R.u32(t6)) != 255u)
                            {
                                R.lw(t0, R.u32(t7));
                                threatKey(J, t0, s0, true);
                                threatKey(J, t1, s1, false);
                                R.sltu(at, s1, s0);
                                if (R(at) != 0u)
                                {
                                    hit(O_ThreatSwap);
                                    R.sw(R.u32(t7), t1);
                                    R.sw(R.u32(t6), t0);
                                }
                            }
                            R.addiu(t4, t4, 1);
                            R.slti(v0, t4, 10);
                            R.addiu(t6, t6, 4);
                            if (R(v0) == 0u)
                                break;
                            PES6_BACK_B(0x0090E350u, 0x0090E0F4u);
                        }
                    }
                }
                R.addiu(t5, t5, 1);
                R.slti(v0, t5, 10);
                R.addiu(t7, t7, 4);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090E360u, 0x0090E0CCu);
            }
            return true;
        }
        // the free defenders: the earlier one's key |flank - z| + 4 |x - ball x| (ahead of the ball), the later one's
        // |flank - z| only (0x90E368)
        bool sortFree(Job &J)
        {
            PES6_JOB;
            const uint32_t ball = R.lw(v0, kBallPtr);
            R.mtc1(0, s8);
            R.lui(t6, 0xCB);
            R.u64(t4, 0);
            R.addiu(t6, t6, int32_t(kJobBase & 0xFFFFu));
            R.li(v1, 1);
            R.cvtsw(2, 0);
            R.li(a0, 23);
            R.lui(t7, 0xCB);
            R.li(t0, 255);
            R.move(a3, t6);
            R.s32(t1, ball + 16u);
            R.lui(v0, 0x59);
            R.addiu(v0, v0, int32_t(kRecords - 0x00590000u));
            for (;;)
            {
                if (R.lbu(a1, R.u32(t6) + kFreeOff) != 255u)
                {
                    R.addiu(t3, t4, 1);
                    R.slti(at, t3, 10);
                    if (R(at) != 0u)
                    {
                        R.addu(t5, a3, t3);
                        for (;;)
                        {
                            const uint32_t later = R.lbu(a2, R.u32(t5) + kFreeOff);
                            if (later != 255u)
                            {
                                if (R.lbu(a1, R.u32(t6) + kFreeOff) == 255u)
                                    R.move(s0, v1);
                                else
                                    R.modulo(s0, a1, a0);
                                R.recordOf(s0, s0, t2, v0);
                                const uint32_t q = R.u32(s0);
                                R.lwc1(5, kFlank);
                                R.lwc1(0, q + kZ);
                                R.sub(0, 5, 0);
                                R.absTrunc(t2, 0);
                                R.lwc1(3, q + kX);
                                R.lwc1(4, R.u32(t1));
                                R.mul(1, 2, 3);
                                R.mul(0, 4, 2);
                                if (!R.cle(1, 0))
                                {
                                    R.sub(0, 3, 4);
                                    R.absTrunc(s0, 0);
                                    R.sll(s0, s0, T.freeDepthShift);
                                    R.addu(t2, t2, s0);
                                }
                                if (later == 255u)
                                    R.move(s1, v1);
                                else
                                    R.modulo(s1, a2, a0);
                                R.recordOf(s0, s1, s0, v0);
                                R.lwc1(0, R.u32(s0) + kZ);
                                R.sub(0, 5, 0);
                                R.absTrunc(s0, 0);
                                R.sltu(at, s0, t2);
                                if (R(at) != 0u)
                                {
                                    hit(O_FreeSwap);
                                    R.sb(R.u32(t6) + kFreeOff, a2);
                                    R.sb(R.u32(t5) + kFreeOff, a1);
                                }
                            }
                            R.addiu(t3, t3, 1);
                            R.slti(a1, t3, 10);
                            R.addiu(t5, t5, 1);
                            if (R(a1) == 0u)
                                break;
                            PES6_BACK_B(0x0090E4E0u, 0x0090E3C0u);
                        }
                    }
                }
                R.addiu(t4, t4, 1);
                R.slti(a1, t4, 10);
                R.addiu(t6, t6, 1);
                if (R(a1) == 0u)
                    break;
                PES6_BACK_B(0x0090E4F0u, 0x0090E3A0u);
            }
            return true;
        }
        // two free defenders (s1 = the earlier slot, s0 = the later): centre-backs close in z are ordered by z
        // (0x90E530); ends with s5 + 1
        bool pairCentreBacks(Job &J)
        {
            PES6_JOB;
            const uint32_t later = R.lbu(a1, R.u32(s0) + kFreeOff);
            R.li(v0, 255);
            if (later != 255u)
            {
                if (R.lbu(v1, R.u32(s1) + kFreeOff) == R(v0))
                    R.li(a0, 1);
                else
                {
                    R.li(v0, 23);
                    R.modulo(a0, v1, v0);
                }
                R.sll(v0, a0, 3);
                R.lui(v1, 0x59);
                R.addu(a0, v0, a0);
                R.addiu(v1, v1, int32_t(kRecords - 0x00590000u));
                R.sll(a0, a0, 6);
                R.li(v0, 255);
                R.addu(s2, v1, a0);
                if (later == 255u)
                    R.li(a0, 1);
                else
                {
                    R.li(v0, 23);
                    R.modulo(a0, a1, v0);
                }
                R.sll(v1, a0, 3);
                R.lui(v0, 0x59);
                R.addu(v1, v1, a0);
                R.addiu(v0, v0, int32_t(kRecords - 0x00590000u));
                R.sll(v1, v1, 6);
                R.addu(s3, v0, v1);
                const uint32_t pa = R.u32(s2), pb = R.u32(s3);
                R.lwc1(1, pa + kZ);
                R.lwc1(0, pb + kZ);
                R.sub(0, 1, 0);
                R.abs(20, 0);
                R.move(a0, s2);
                R.move(a1, s3);
                PES6_CALL_B(fnPartnership, 0x0090E5C8u);
                R.andi(v1, v0, 0xFF);
                R.sll(v1, v1, 4);
                R.fconst(v0, T.pairBase);
                R.mtc1(1, v1);
                R.mtc1(0, v0);
                R.cvtsw(1, 1);
                R.add(0, 0, 1);
                if (R.cle(20, 0))
                {
                    const uint32_t roleB = R.lbu(v0, pb + kRole);
                    R.sltiu(at, v0, 8);
                    if (R(at) != 0u)
                    {
                        R.lui(v1, 0x93);
                        R.sll(v0, v0, 2);
                        R.addiu(v1, v1, int32_t(kRoleJump - 0x00930000u));
                        R.addu(v0, v0, v1);
                        if (R.lw(v0, kRoleJump + 4u * roleB) == kPairCase)
                        {
                            hit(O_Pair);
                            const uint32_t roleA = R.lbu(v1, pa + kRole);
                            R.li(v0, 8);
                            if (roleA != 8u)
                            {
                                R.li(v0, 9);
                                if (roleA != 9u)
                                {
                                    R.addiu(s5, s5, 1); // (b 0x90E6BC, s5 + 1 in the delay slot)
                                    return true;
                                }
                            }
                            R.mtc1(2, s8);
                            R.lwc1(1, pa + kZ);
                            R.cvtsw(2, 2);
                            R.lwc1(0, pb + kZ);
                            R.mul(1, 1, 2);
                            R.mul(0, 0, 2);
                            // role 9: the later one first when he is further along z * dir; role 8: when not
                            const bool swap = roleA == 9u ? R.clt(1, 0) : !R.cle(1, 0);
                            if (swap)
                            {
                                hit(roleA == 9u ? O_PairSwap9 : O_PairSwap8);
                                R.lbu(v1, R.u32(s1) + kFreeOff);
                                R.lbu(v0, R.u32(s0) + kFreeOff);
                                R.sb(R.u32(s1) + kFreeOff, v0);
                                R.sb(R.u32(s0) + kFreeOff, v1);
                            }
                        }
                    }
                }
            }
            R.addiu(s5, s5, 1);
            return true;
        }
        bool pairs(Job &J)
        {
            PES6_JOB;
            R.lui(s1, 0xCB);
            R.u64(s6, 0);
            R.addiu(s1, s1, int32_t(kJobBase & 0xFFFFu));
            for (;;)
            {
                const uint32_t earlier = R.lbu(v1, R.u32(s1) + kFreeOff);
                R.li(v0, 255);
                if (earlier != 255u)
                {
                    R.addiu(s5, s6, 1);
                    R.slti(at, s5, 10);
                    if (R(at) != 0u)
                    {
                        R.lui(v0, 0xCB);
                        R.addiu(v0, v0, int32_t(kJobBase & 0xFFFFu));
                        R.addu(s0, v0, s5);
                        for (;;)
                        {
                            if (!pairCentreBacks(J))
                                return false;
                            R.slti(v0, s5, 10);
                            R.addiu(s0, s0, 1);
                            if (R(v0) == 0u)
                                break;
                            PES6_BACK_B(0x0090E6C0u, 0x0090E530u);
                        }
                    }
                }
                R.addiu(s6, s6, 1);
                R.slti(v0, s6, 10);
                R.addiu(s1, s1, 1);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090E6D0u, 0x0090E504u);
            }
            return true;
        }

        // ---- 7. the assignment
        // the unsigned cost as float, + f (madd: + f20 x f3 in phase 3, add for the centre-backs), back to unsigned
        // (cvt of the halved value, or-ed bit, and the 2^31 saturation of the game's (u32) cast)
        void addToCostUnsigned(Job &J, int fsum)
        {
            PES6_JOB;
            if (R.s64(s0) >= 0)
            {
                R.mtc1(0, s0);
                R.cvtsw(fsum, 0);
            }
            else
            {
                R.srl(a0, s0, 1);
                R.andi(v1, s0, 1);
                R.or_(a0, a0, v1);
                R.mtc1(0, a0);
                R.cvtsw(fsum, 0);
                R.add(fsum, fsum, fsum);
            }
        }
        void costBackToUnsigned(Job &J)
        {
            PES6_JOB;
            R.s32(v1, 0x4F000000u); // 2^31
            R.mtc1(0, v1);
            if (R.cle(0, 1))
            {
                R.sub(0, 1, 0);
                R.s32(v1, 0x80000000u);
                R.cvtws(0, 0);
                R.mfc1(s0, 0);
                R.or_(s0, s0, v1);
            }
            else
            {
                R.cvtws(0, 1);
                R.mfc1(s0, 0);
            }
        }
        // the cost of the free defender at *(sp + 192) on the threat s6 (0x90E73C); s3 / *(sp + 224) the best so far.
        // The caller goes on at 0x90ECDC.
        bool markCost(Job &J)
        {
            PES6_JOB;
            const uint32_t sp = J.sp;
            const uint32_t ptr = R.lw(v0, sp + kCandPtr);
            R.lbu(v1, ptr + kFreeOff);
            R.li(v0, 255);
            if (R(v1) == 255u)
                return true;
            R.li(v0, 23);
            R.modulo(v1, v1, v0);
            R.sll(v0, v1, 3);
            R.lui(a0, 0x59);
            R.addu(v0, v0, v1);
            R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
            R.sll(a1, v0, 6);
            const uint32_t A = R.u32(s6);
            const uint32_t side = R.lbu(v1, A + kSide);
            const uint32_t flags = R.lw(v0, kBreakState);
            R.xori(v1, v1, 1);
            R.addu(v0, v0, v1);
            const uint32_t breakaway = R.lbu(v0, flags + (side ^ 1u));
            R.addu(s5, a0, a1);
            const uint32_t D = R.u32(s5);
            if (breakaway != 0u)
            {
                hit(A_Breakaway); // (0x90F0A4)
                R.lwc1(21, D + kZ);
                PES6_BACK_B(0x0090F0A4u, 0x0090E7CCu);
            }
            else
            {
                R.lwc1(21, D + kZoneZ);
                R.lwc1(0, A + kZ);
                R.sub(0, 21, 0);
                R.abs(1, 0);
                R.fconst(v0, T.zoneReach);
                R.mtc1(0, v0);
                if (!R.cle(1, 0))
                {
                    hit(A_OutOfZone);
                    return true;
                }
            }
            // 0x90E7CC: the base cost, |A z - (D z + zone z) / 2| (+ |D x - line| - 2048 away from his line)
            {
                const uint32_t dside = R.lbu(v1, D + kSide);
                R.lui(v0, 0x59);
                R.addiu(v0, v0, int32_t(kLines & 0xFFFFu));
                R.lwc1(0, D + kX);
                R.sll(v1, v1, 2);
                R.addu(v0, v0, v1);
                R.lwc1(1, kLines + kLineOff + 4u * dside);
                R.sub(1, 0, 1);
                R.abs(2, 1);
                R.fconst(v0, T.nearLine);
                R.mtc1(0, v0);
                const bool nearLine = R.clt(2, 0);
                if (!nearLine)
                    R.absTrunc(a0, 1);
                else
                    hit(A_NearLine);
                R.lwc1(1, D + kZ);
                R.fconst(v0, T.zoneShares);
                R.mtc1(20, v0);
                R.lwc1(0, A + kZ);
                R.add(1, 1, 21);
                c->f[1] = g.fdiv(c->f[1], c->f[20]);
                R.sub(0, 0, 1);
                if (nearLine)
                    R.absTrunc(s0, 0);
                else
                {
                    R.absTrunc(v1, 0);
                    R.addiu(v0, a0, -T.lineSlack);
                    R.addu(s0, v0, v1);
                }
            }
            R.move(a0, s5);
            R.li(a1, 1);
            PES6_CALL_B(fnMatesBehind, 0x0090E8B4u);
            R.andi(v1, v0, 0xFF);
            R.lw(v0, sp + kCount);
            R.slt(at, v0, v1);
            if (R(at) == 0u)
            {
                hit(A_FewBehind); // not more team-mates behind him than threats: x 3/4
                R.sll(v0, s0, 1);
                R.addu(v0, v0, s0);
                R.srl(s0, v0, 2);
            }
            // 0x90E8DC: the man far from his zone
            R.lwc1(4, A + kZ);
            R.sub(0, 4, 21);
            R.abs(1, 0);
            R.fconst(v0, T.wideZone);
            R.mtc1(0, v0);
            if (!R.cle(1, 0))
            {
                hit(A_WideZone);
                R.add(0, 4, 21);
                R.absTrunc(v0, 0);
                R.mtc1(0, v0);
                R.cvtsw(1, 0);
                R.fconst(v0, T.wideZone);
                R.mtc1(0, v0);
                R.sub(0, 0, 1);
                R.absTrunc(v0, 0);
                R.addu(s0, s0, v0);
            }
            // 0x90E96C: a change of man costs
            const uint32_t cur = R.lbu(v1, D + kMarked);
            if (cur == R.lbu(v0, A + kId))
            {
                R.lui(v0, 0xCB);
                R.li(v1, 1);
                const uint32_t covered = R.lbu(a0, kAllCovered);
                if (covered == 1u)
                {
                    hit(A_SameMan1);
                    R.sll(v0, s0, 1);
                    R.addu(v0, v0, s0);
                    R.srl(v0, v0, 2);
                    R.addiu(s0, v0, T.keepAll1);
                }
                else
                {
                    R.li(v0, 2);
                    if (covered == 2u)
                    {
                        hit(A_SameMan2);
                        R.sll(v0, s0, 1);
                        R.srl(v0, v0, 2);
                        R.addiu(s0, v0, T.keepAll2);
                    }
                    else
                    {
                        hit(A_SameMan0);
                        R.addiu(s0, s0, T.switchCost);
                    }
                }
            }
            else
                R.addiu(s0, s0, T.switchCost);
            // 0x90E9D8: by his role
            const uint32_t role = R.lbu(v0, D + kRole);
            R.li(v1, 9);
            bool centreBack = role == 9u;
            if (!centreBack)
            {
                R.li(v1, 8);
                centreBack = role == 8u;
            }
            if (centreBack)
            {
                // 0x90EB70: + (2344 - |z|) for a central man
                R.abs(1, 4);
                R.fconst(v1, T.centreBackWidth);
                R.mtc1(0, v1);
                if (R.clt(1, 0))
                {
                    hit(A_CentreBack);
                    R.absTrunc(v1, 4);
                    R.mtc1(0, v1);
                    R.cvtsw(1, 0);
                    R.fconst(v1, T.centreBackWidth);
                    R.mtc1(0, v1);
                    R.sub(1, 0, 1);
                    addToCostUnsigned(J, 0);
                    R.add(1, 0, 1);
                    costBackToUnsigned(J);
                }
            }
            else
            {
                bool fullBack = false;
                for (const int32_t r : {7, 1, 3})
                {
                    R.li(v1, r);
                    if (role == uint32_t(r))
                    {
                        fullBack = true;
                        break;
                    }
                }
                if (fullBack)
                {
                    // 0x90EA20
                    const uint64_t phase = R(s7);
                    R.li(v1, 3);
                    if (phase == 3u)
                    {
                        // 0x90EA74
                        R.abs(1, 4);
                        R.fconst(v1, T.fullBackWidth);
                        R.mtc1(0, v1);
                        if (!R.cle(1, 0))
                        {
                            hit(A_FullBackWide);
                            R.absTrunc(v1, 4);
                            R.mtc1(0, v1);
                            R.cvtsw(1, 0);
                            R.fconst(v1, T.fullBackWidth);
                            R.mtc1(0, v1);
                            R.sub(3, 1, 0);
                            addToCostUnsigned(J, 2);
                            R.fbits(1, 0);
                            R.s32(v1, 0x4F000000u);
                            R.mtc1(0, v1);
                            R.adda(1, 2);
                            R.madd(1, 20, 3);
                            if (R.cle(0, 1))
                            {
                                R.sub(0, 1, 0);
                                R.s32(v1, 0x80000000u);
                                R.cvtws(0, 0);
                                R.mfc1(s0, 0);
                                R.or_(s0, s0, v1);
                            }
                            else
                            {
                                R.cvtws(0, 1);
                                R.mfc1(s0, 0);
                            }
                        }
                        // 0x90EB48
                        R.abs(1, 4);
                        R.fconst(v1, T.fullBackOut);
                        R.mtc1(0, v1);
                        if (!R.cle(1, 0))
                        {
                            hit(A_FullBackOut);
                            return true;
                        }
                    }
                    else
                    {
                        R.li(v1, 4);
                        bool deep = phase == 4u;
                        if (!deep)
                        {
                            R.li(v1, 5);
                            deep = phase == 5u;
                        }
                        if (deep)
                        {
                            // 0x90EA4C: a full-back does not take a central man in the deep phases
                            R.abs(1, 4);
                            R.fconst(v1, T.fullBackWidth);
                            R.mtc1(0, v1);
                            if (!R.cle(1, 0))
                            {
                                hit(A_FullBackSkip);
                                return true;
                            }
                        }
                    }
                }
            }
            // 0x90EC3C: D ahead of his man along dir: + |dx|
            R.mtc1(0, s8);
            R.lwc1(2, A + kX);
            R.cvtsw(0, 0);
            R.lwc1(3, D + kX);
            R.mul(1, 2, 0);
            R.mul(0, 3, 0);
            if (R.clt(1, 0))
            {
                hit(A_AheadOfMan);
                R.sub(0, 2, 3);
                R.absTrunc(v1, 0);
                R.addu(s0, s0, v1);
            }
            // 0x90EC88: midfielders and forwards
            R.slti(at, v0, T.midfieldRole);
            if (R(at) == 0u)
            {
                hit(A_Midfield); // (0x90F0AC)
                R.move(a0, s6);
                R.li(a1, 1);
                PES6_CALL_B(fnAttackerClass, 0x0090F0B0u);
                R.andi(v0, v0, 0xFF);
                R.slti(v0, v0, 2);
                if (R(v0) != 0u)
                    PES6_BACK_B(0x0090F0C0u, 0x0090EC94u);
                else
                {
                    hit(A_MidfieldCost);
                    R.addiu(s0, s0, T.midfieldCost);
                    PES6_BACK_B(0x0090F0C8u, 0x0090EC94u);
                }
            }
            // 0x90EC94
            R.lbu(v0, D + kRole);
            R.slti(at, v0, T.forwardRole);
            bool atSet = false;
            if (R(at) == 0u)
            {
                R.move(a0, s6); // (0x90F0D0)
                R.li(a1, 1);
                PES6_CALL_B(fnAttackerClass, 0x0090F0D4u);
                R.andi(v1, v0, 0xFF);
                R.li(v0, 1);
                if (R(v1) == 1u)
                {
                    hit(A_Forward1);
                    R.addiu(s0, s0, T.forwardCost);
                    PES6_BACK_B(0x0090F100u, 0x0090ECA4u);
                }
                else
                {
                    R.li(v0, 2);
                    if (R(v1) == 2u)
                    {
                        hit(A_Forward2);
                        PES6_BACK_B(0x0090F0F0u, 0x0090ECDCu);
                        return true;
                    }
                    hit(A_ForwardOther);
                    R.slti(at, s7, 3);
                    atSet = true;
                    PES6_BACK_B(0x0090F0F8u, 0x0090ECA8u);
                }
            }
            if (!atSet)
                R.slti(at, s7, 3); // 0x90ECA4
            // 0x90ECA8: phases 0-2, a high role costs
            if (R(at) != 0u)
            {
                R.lbu(v0, D + kRole);
                R.slti(v0, v0, T.highRole);
                if (R(v0) == 0u)
                {
                    hit(A_HighPhase);
                    R.addiu(s0, s0, T.highCost);
                }
            }
            // 0x90ECC4: the best so far
            R.lw(v0, sp + kBest);
            R.sltu(at, s0, v0);
            if (R(at) != 0u)
            {
                hit(A_Best);
                R.lbu(s3, D + kId);
                R.sw(sp + kBest, s0);
            }
            return true;
        }
        // one threat (s2 -> its list word, v1 = its id, s3 = 255): the cheapest free defender marks him (0x90E6F0)
        bool assignThreat(Job &J)
        {
            PES6_JOB;
            const uint32_t sp = J.sp;
            R.li(v0, T.maxCost);
            R.sw(sp + kBest, v0);
            R.li(v0, 23);
            R.modulo(a0, v1, v0);
            R.sll(v0, a0, 3);
            R.lui(v1, 0x59);
            R.addu(v0, v0, a0);
            R.addiu(v1, v1, int32_t(kRecords - 0x00590000u));
            R.sll(a0, v0, 6);
            g.write<uint32_t>(sp + kCandIdx, 0);
            R.lui(v0, 0xCB);
            R.addu(s6, v1, a0);
            R.addiu(v0, v0, int32_t(kJobBase & 0xFFFFu));
            R.sw(sp + kCandPtr, v0);
            for (;;)
            {
                if (!markCost(J))
                    return false;
                // 0x90ECDC
                R.lw(v0, sp + kCandPtr);
                R.addiu(v0, v0, 1);
                R.sw(sp + kCandPtr, v0);
                R.lw(v0, sp + kCandIdx);
                R.addiu(v0, v0, 1);
                R.sw(sp + kCandIdx, v0);
                R.slti(v0, v0, 10);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090ECF8u, 0x0090E73Cu);
            }
            // 0x90ED00
            R.li(v0, 255);
            if (R(s3) == 255u)
            {
                hit(A_Nobody);
                return true;
            }
            hit(A_Assigned);
            R.li(v0, 23);
            R.modulo(a0, s3, v0);
            R.lbu(v0, R.u32(s6) + kId);
            R.sll(v1, a0, 3);
            R.addu(v1, v1, a0);
            R.lui(a2, 0xCB);
            R.lui(a0, 0x59);
            R.sll(a1, v1, 6);
            R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
            R.li(v1, 255);
            R.addu(a0, a0, a1);
            R.sw(R.u32(s2), v1);
            R.u64(a1, 0);
            R.addiu(a2, a2, int32_t(kJobBase & 0xFFFFu));
            R.sb(R.u32(a0) + kMarked, v0);
            g.write<uint8_t>(R.u32(a0) + kMarkType, 0);
            for (;;) // he leaves the free list
            {
                R.lbu(v0, R.u32(a2) + kFreeOff);
                if (R(s3) == R(v0))
                {
                    R.sb(R.u32(a2) + kFreeOff, v1);
                    PES6_BACK_B(0x0090F108u, 0x0090ED70u);
                }
                R.addiu(a1, a1, 1);
                R.slti(v0, a1, 10);
                R.addiu(a2, a2, 1);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090ED7Cu, 0x0090ED64u);
            }
            return true;
        }
        bool assignAll(Job &J)
        {
            PES6_JOB;
            R.lw(s2, J.sp + kListPtr);
            R.u64(s1, 0);
            for (;;)
            {
                const uint32_t id = R.lw(v1, R.u32(s2));
                R.li(s3, 255);
                if (id != 255u && !assignThreat(J))
                    return false;
                R.addiu(s1, s1, 1);
                R.slti(v0, s1, 10);
                R.addiu(s2, s2, 4);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090ED90u, 0x0090E6E0u);
            }
            return true;
        }

        // ---- 8. the defenders left free drop their man (0x90ED98); someone free (0x90EE18)
        bool leftovers(Job &J)
        {
            PES6_JOB;
            const uint32_t sp = J.sp;
            R.lui(t1, 0xCB);
            R.lui(a0, 0x59);
            R.u64(t0, 0);
            R.addiu(t1, t1, int32_t(kJobBase & 0xFFFFu));
            R.li(a1, 1);
            R.li(a2, 23);
            R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
            R.li(a3, 255);
            for (;;)
            {
                if (R.lbu(v0, R.u32(t1) + kFreeOff) != 255u)
                {
                    R.modulo(v1, v0, a2);
                    R.recordOf(v1, v1, v0, a0);
                    const uint32_t q = R.u32(v1);
                    if (R.lbu(v0, q + kMarked) != 0u)
                    {
                        hit(U_Drop);
                        g.write<uint8_t>(q + kMarked, 0);
                    }
                }
                R.addiu(t0, t0, 1);
                R.slti(v0, t0, 10);
                R.addiu(t1, t1, 1);
                if (R(v0) == 0u)
                    break;
                PES6_BACK_B(0x0090EE10u, 0x0090EDB8u);
            }
            R.lui(a2, 0x59);
            R.u64(v0, 0);
            R.li(a3, 1);
            R.li(t0, 23);
            R.addiu(a2, a2, int32_t(kRecords - 0x00590000u));
            R.lui(a0, 0xCB);
            R.li(t1, 255);
            for (;;)
            {
                const uint32_t ptr = R.lw(v1, sp + kListPtr);
                if (R.lw(v1, ptr) != 255u)
                {
                    R.modulo(a1, v1, t0);
                    R.sll(v1, a1, 3);
                    R.move(t3, s4);
                    R.addu(v1, v1, a1);
                    R.u64(t4, 0);
                    R.sll(v1, v1, 6);
                    R.u64(t2, 0);
                    R.addu(v1, a2, v1);
                    const uint32_t man = R.lbu(a1, R.u32(v1) + kId);
                    for (;;)
                    {
                        const uint32_t q = R.u32(t3);
                        if (R.lbu(v1, q + kMarked) == man)
                        {
                            R.andi(v1, a1, 0xFF);
                            R.s32(at, T.coverDistSq);
                            R.sll(v1, v1, 2);
                            R.addu(v1, t3, v1);
                            R.lw(v1, q + kDistSq + 4u * man);
                            R.sltu(at, v1, at);
                            if (R(at) != 0u)
                                R.move(t4, a3);
                            else
                                hit(U_FarMarker);
                            break;
                        }
                        R.addiu(t2, t2, 1);
                        R.slti(v1, t2, 10);
                        R.addiu(t3, t3, int32_t(kRecordStride));
                        if (R(v1) == 0u)
                            break;
                        PES6_BACK_B(0x0090EEBCu, 0x0090EE80u);
                    }
                    if (R(t4) == 0u)
                    {
                        hit(U_Uncovered);
                        R.sb(kSomeoneFree, a3);
                    }
                }
                R.lw(v1, sp + kListPtr);
                R.addiu(v0, v0, 1);
                R.addiu(v1, v1, 4);
                R.sw(sp + kListPtr, v1);
                R.slti(v1, v0, 10);
                if (R(v1) == 0u)
                    break;
                PES6_BACK_B(0x0090EEE8u, 0x0090EE34u);
            }
            return true;
        }

        Result markingAssignment(Guest &g)
        {
            R5900Context *c = g.ctx();
            const ai::AssignTuning &T = ai::assignTuning();
            const uint32_t sp = g.sp() - kFrame;
            if (!Guest::isPlainRam(sp, kFrame))
                return Result::Declined;
            for (uint32_t i = 0; i < 8u; ++i) // (a role target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kRoleJump + 4u * i);
                if (label != kPairCase && label != kNoPairCase)
                    return Result::Declined;
            }
            Cpu R{g, c};
            Job J{g, c, R, T, sp};
            // footprint: the prologue (frame of 304: ra, s0-s8 as quadwords, f20-f21)
            R.s32(spr, sp);
            R.lui(v0, 0xCB);
            g.write64(sp + 160, g.reg64(ra));
            g.write128(sp + 144, g.reg128(s8));
            g.write128(sp + 128, g.reg128(s7));
            g.write128(sp + 112, g.reg128(s6));
            g.write128(sp + 96, g.reg128(s5));
            g.write128(sp + 80, g.reg128(s4));
            g.write128(sp + 64, g.reg128(s3));
            g.write128(sp + 48, g.reg128(s2));
            g.write128(sp + 32, g.reg128(s1));
            g.write128(sp + 16, g.reg128(s0));
            g.write<float>(sp + 4, c->f[21]);
            g.write<float>(sp + 0, c->f[20]);
            g.write<uint8_t>(kSomeoneFree, 0);
            PES6_CALL(fnInPlay, 0x0090D728u);
            if (R(v0) == 0u)
            {
                hit(P_NotInPlay);
                return finish(J);
            }
            R.lui(v1, 0x59);
            if (R.lbu(v1, kKeeperHolds) != 0u)
            {
                hit(P_KeeperHolds);
                return finish(J);
            }
            R.li(a0, 1);
            PES6_CALL(fnFirstOutfield, 0x0090D748u);
            R.lbu(a0, R.u32(v0) + kId);
            R.move(s4, v0);
            PES6_CALL(fnPhaseOf, 0x0090D754u);
            // ---- 0. zonal tactics
            if (zonalStyle(J))
            {
                hit(P_Zonal);
                if (!zonalDrop(J))
                    return Result::Resumed;
                return finish(J);
            }
            // ---- 1-2
            if (!ballFlank(J) || !threatList(J))
                return Result::Resumed;
            // ---- 3
            bool goOn = true;
            if (!coverage(J, goOn))
                return Result::Resumed;
            if (!goOn)
                return finish(J);
            // ---- 4-8
            if (!staleMarks(J) || !freeDefenders(J) || !sortThreats(J) || !sortFree(J) || !pairs(J) || !assignAll(J) ||
                !leftovers(J))
                return Result::Resumed;
            PES6_CALL(fnMarkFollowUp, 0x0090EEF0u);
            return finish(J);
        }
#undef PES6_CALL
#undef PES6_BACK
#undef PES6_CALL_B
#undef PES6_BACK_B
#undef PES6_JOB
    }

    void addAiAssignRewrites()
    {
        Rewrite r{"Pes6AiJob_MarkingAssignment", "aiteam", 0x0090D6F0u, &markingAssignment, false, 4000000, 200000, 1024,
                  0, {}};
        r.image = "training_free";
        r.wholeRam = true;
        add(r);
    }
}
