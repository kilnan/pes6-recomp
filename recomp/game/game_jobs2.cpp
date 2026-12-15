// Three team jobs of the training_free overlay (docs/GAME_AI.md §11.1), rewritten readable, group "j2x":
//   0x91F2D0  Pes6AiJob_LateRunAndPress  (the gate of the two jobs below, list 2: open play, ball in play, warm-up over)
//   0x91F370  Pes6AiJob_LateBoxRunner    (the midfielder who makes the late run into the box: 0xCB52A4, decision 20)
//   0x91F8D0  Pes6AiJob_WidePresser      (the player who presses the build-up: 0xCB52A5, decision 53)
//
// How they are written: as ai_jobs.cpp. The logic reads as the game does it, one block per decision; every call goes
// through the function table with its own call site, every backward branch of the original is a real checkpoint with
// the original's resume label, the frame and the callee-saved registers are the original's at every call. The jobs
// keep everything in registers and their callees are small, so every scratch register the original writes is mirrored
// with the small Cpu helpers below (named after the instructions): the "footprint" lines.
#include "game_types.h"
#include "rewrite.h"

#include "ps2_runtime_macros.h"

#include <cstring>

namespace pes6::rewrite
{
    namespace
    {
        // ---- the data
        constexpr uint32_t kRecords = 0x0058E5B0u;       // the match players, 0x240 bytes each, by id % 23
        constexpr uint32_t kSquads = 0x00592980u;        // [2][32] x 0x348 (team stride 0x6900)
        constexpr uint32_t kSides = 0x00591E00u;         // side tables: +0x80 most advanced man's x, +0x88 back x,
                                                         // +0x90 offside line x, all float[side]
        constexpr uint32_t kFrontOff = 0x80u, kBackOff = 0x88u, kLineOff = 0x90u;
        constexpr uint32_t kNotHavingBall = 0x00591E67u; // u8 per team: 1 = the team does not have the ball
        constexpr uint32_t kTeamLevel = 0x00591EEEu;     // u8 per team: attack/defence level 0..4
        constexpr uint32_t kKeeperHolds = 0x00591F14u;   // u8: the keeper holds the ball (not open play)
        constexpr uint32_t kCpuLevel = 0x00591BBCu;      // u8: the CPU level
        constexpr uint32_t kWarmupTicks = 0x005926ECu;   // u8: the frames-to-ticks table entry for 4 frames
        constexpr uint32_t kBallPtr = 0x003E7574u;       // *(gp - 32252): the ball object (+0x18 z)
        constexpr int32_t kBallPtrGp = -0x7DFC;          // its offset from gp
        constexpr uint32_t kBoxRunner = 0x00CB52A4u;     // u8: the late box runner's id (0 = nobody), decision 20
        constexpr uint32_t kWidePresser = 0x00CB52A5u;   // u8: the presser's id (0 = nobody), decision 53
        constexpr uint32_t kPossessionAge = 0x00CB52C8u; // u8: counts up, set by ThreatRating (0x911160)
        constexpr uint32_t kRoleJump = 0x0092E790u;      // training_free data: jump table by role 10..21 (12 words)
        constexpr uint32_t kCaseSkip = 0x0091F450u, kCaseSupportCheck = 0x0091F528u, kCaseDecisionTest = 0x0091F5D0u;
        // the player record
        constexpr uint32_t kId = 0x00u, kRole = 0x10u, kSlot = 0x11u, kTeam = 0x12u, kSide = 0x13u, kDir = 0x14u,
                           kCpuKept = 0x24u, kX = 0xE0u, kZ = 0xE8u, kThreat = 0x1D4u, kMarked = 0x1D5u,
                           kDecision = 0x1DDu;
        constexpr uint32_t kRecordStride = 0x240u;
        constexpr uint8_t kDecisionHold = 8, kDecisionBoxRun = 20, kDecisionMarkMan = 39, kDecisionPress = 53,
                          kDecisionRest = 36;
        constexpr int32_t kMaxLineGap = 0x3499;          // 13465 = 52.6 m: the furthest a fallback runner may be
        constexpr int32_t kNoCost = 0x7FFFFFFF;

        // the functions they call
        constexpr uint32_t fnInPlay = 0xA07B40u;          // the ball in play
        constexpr uint32_t fnRecordsOf = 0x98EC40u;       // (0: the team with the ball, 1: without): its first record
        constexpr uint32_t fnBallInAttackZone = 0x98F4A0u; // (p): the ball (as p's team sees it) past +-3008 ahead
        constexpr uint32_t fnOnPitch = 0xBDB8B0u;         // (p): the player takes part
        constexpr uint32_t fnKeenDice = 0x9041F0u;        // (p): keenness +0x1CA >= 2 and a dice of +0x1CA + 20 %
        constexpr uint32_t fnSupportClass = 0x90B990u;    // (p): +0x1DC 0/1/7 -> 0; 3/4/5 -> 2; else 1
        constexpr uint32_t fnAttackerClass = 0x90B8B0u;   // (p, 1): 0 / 1 / 2
        constexpr uint32_t fnAlwaysNo = 0x905170u;        // (p): empty in this build (returns what v0 held)
        constexpr uint32_t fnBackCount = 0x904C00u;       // (id, 1): his team's role < 10 within 4096 of 0x591E90[side]
        constexpr uint32_t fnOpponentKeeper = 0xAFBA70u;  // (id): the other team's first record (12 or 1)
        constexpr uint32_t fnForwardCount = 0x904D10u;    // (id, 1): that team's role >= 29 within 6144 of the other line
        constexpr uint32_t fnRandom = 0xBBB8C0u;          // (n): 0 .. n-1
        constexpr uint32_t fnBoxRunner = 0x91F370u, fnWidePresser = 0x91F8D0u;

        enum : int
        {
            at = 1, v0 = 2, v1 = 3, a0 = 4, a1 = 5, a2 = 6, a3 = 7, s0 = 16, s1 = 17, s2 = 18, s3 = 19, s4 = 20, s5 = 21,
            s6 = 22, gp = 28, spr = 29, ra = 31
        };

        // the register effects of the instructions, as the recompiled macros write them (low 64 bits)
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
        struct Cpu
        {
            Guest &g;
            R5900Context *c;
            uint64_t operator()(int r) const { return GPR_U64(c, r); }
            uint32_t u32(int r) const { return GPR_U32(c, r); }
            int32_t i32(int r) const { return GPR_S32(c, r); }
            void s32(int r, uint32_t v) { SET_GPR_S32(c, r, int32_t(v)); }
            void u64(int r, uint64_t v) { SET_GPR_U64(c, r, v); }
            uint32_t lbu(int r, uint32_t a)
            {
                const uint8_t v = g.read<uint8_t>(a);
                SET_GPR_ZE32(c, r, v);
                return v;
            }
            void lh(int r, uint32_t a) { s32(r, uint32_t(int32_t(int16_t(g.read<uint16_t>(a))))); }
            uint32_t lw(int r, uint32_t a)
            {
                const uint32_t v = g.read<uint32_t>(a);
                s32(r, v);
                return v;
            }
            void ld(int r, uint32_t a) { u64(r, g.read<uint64_t>(a)); }
            void sb(uint32_t a, int r) { g.write<uint8_t>(a, uint8_t(u32(r))); }
            void lwc1(int f, uint32_t a) { c->f[f] = g.read<float>(a); }
            void li(int r, int32_t v) { s32(r, uint32_t(v)); }          // addiu rd, zero, imm
            void lui(int r, uint32_t imm) { s32(r, imm << 16); }
            void clear(int r) { u64(r, 0); }                            // daddu rd, zero, zero
            void move(int r, int s) { u64(r, (*this)(s)); }             // daddu rd, rs, zero
            void addiu(int r, int s, int32_t imm) { s32(r, u32(s) + uint32_t(imm)); }
            void addu(int r, int a, int b) { s32(r, u32(a) + u32(b)); }
            void subu(int r, int a, int b) { s32(r, u32(a) - u32(b)); }
            void negu(int r, int s) { s32(r, 0u - u32(s)); }
            void sll(int r, int s, int n) { s32(r, u32(s) << n); }
            void sra(int r, int s, int n) { s32(r, uint32_t(i32(s) >> n)); }
            void andi(int r, int s, uint16_t m) { u64(r, (*this)(s) & m); }
            void ori(int r, int s, uint16_t m) { u64(r, (*this)(s) | m); }
            void slti(int r, int s, int32_t imm) { u64(r, int64_t(GPR_S64(c, s)) < int64_t(imm) ? 1u : 0u); }
            void sltiu(int r, int s, int32_t imm) { u64(r, (*this)(s) < uint64_t(int64_t(imm)) ? 1u : 0u); }
            void slt(int r, int a, int b) { u64(r, GPR_S64(c, a) < GPR_S64(c, b) ? 1u : 0u); }
            void sltu(int r, int a, int b) { u64(r, (*this)(a) < (*this)(b) ? 1u : 0u); }
            // bit 7 of a byte: dsll32 24, dsrl32 31
            void bit7(int r) { u64(r, ((*this)(r) << (32 + 24)) >> (32 + 31)); }
            // div rs, rt; mfhi rd
            void modulo(int rd, int rs, int rt)
            {
                divide(c, int32_t(u32(rs)), int32_t(u32(rt)));
                u64(rd, c->hi);
            }
            void mtc1(int f, int r)
            {
                const uint32_t b = u32(r);
                std::memcpy(&c->f[f], &b, 4);
            }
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
            void add(int fd, int a, int b) { c->f[fd] = FPU_ADD_S(c->f[a], c->f[b]); }
            void sub(int fd, int a, int b) { c->f[fd] = FPU_SUB_S(c->f[a], c->f[b]); }
            void mul(int fd, int a, int b) { c->f[fd] = FPU_MUL_S(c->f[a], c->f[b]); }
            void div(int fd, int a, int b) { c->f[fd] = g.fdiv(c->f[a], c->f[b]); }
            void fcc(bool v) { c->fcr31 = v ? (c->fcr31 | 0x800000u) : (c->fcr31 & ~0x800000u); }
            bool cle(int a, int b) // c.le.s: the condition bit of FCR31
            {
                const bool v = FPU_C_OLE_S(c->f[a], c->f[b]);
                fcc(v);
                return v;
            }
            // trunc: cvt.w.s f0, fs; mfc1 rd, f0
            void truncTo(int rd, int fs)
            {
                cvtws(0, fs);
                mfc1(rd, 0);
            }
        };

        // The player's squad record (0x592980 + team * 0x6900 + slot * 0x348) and the three skill flags in it (bit 7 of
        // the bytes +0x7D, +0x7C, +0x78: a player who does not run off the ball [?]). The registers are the original's
        // (a2 / a0 / a1 / v1 hold the intermediate products). Returns 0 when none of the three is set, else the 1-based
        // number of the first flag found (its branch is a taken backward branch of the caller).
        int squadSkillFlag(Cpu &R, int rec)
        {
            R.lbu(a2, R.u32(rec) + kTeam);
            R.lui(a1, 0x59);
            R.lbu(a0, R.u32(rec) + kSlot);
            R.addiu(a1, a1, int32_t(kSquads - 0x00590000u));
            R.sll(v1, a2, 4);
            R.subu(a2, v1, a2);
            R.sll(v1, a0, 4);
            R.subu(a0, v1, a0);
            R.sll(v1, a2, 3);
            R.subu(a2, v1, a2);
            R.sll(v1, a0, 3);
            R.subu(v1, v1, a0);
            R.sll(a0, a2, 8);
            R.sll(v1, v1, 3);
            R.addu(a0, a1, a0);
            R.addu(a0, v1, a0);
            static const uint32_t kFlagBytes[3] = {0x7Du, 0x7Cu, 0x78u};
            for (int i = 0; i < 3; ++i)
            {
                R.lbu(v1, R.u32(a0) + kFlagBytes[i]);
                R.bit7(v1);
                if (R(v1) != 0)
                    return i + 1;
            }
            return 0;
        }

#define J2_CALL(ret, target, site)                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (site);                                                                                         \
        c->in_delay_slot = false;                                                                                      \
        if (!g.call((target), (site)))                                                                                 \
            return ret;                                                                                                \
    } while (0)
#define J2_BACK(ret, branchPc, head)                                                                                   \
    do                                                                                                                 \
    {                                                                                                                  \
        c->branch_pc = (branchPc);                                                                                     \
        c->in_delay_slot = false;                                                                                      \
        if (g.backEdge(head))                                                                                          \
            return ret;                                                                                                \
    } while (0)

        // how a block of a candidate's evaluation ends
        enum class Flow
        {
            Next,       // on to the next candidate (the loop tail)
            Stopped,    // a call or checkpoint stopped: the original resumes
            Chosen,     // a runner is chosen: his id is in the job byte, leave the scan loop
            Leave,      // leave the job at once
        };

        // =============================================================================================================
        // 0x91F2D0 Pes6AiJob_LateRunAndPress (team job, list 2; no arguments)
        //   The gate (as the overlap runner's G, ai_jobs.cpp): open play (0x591F14 = 0), the ball in play (0xA07B40)
        //   and the possession counter 0xCB52C8 at least ticks(4) (0x5926EC). Passed: the box runner (0x91F370) and then
        //   the presser (0x91F8D0) run. Failed: both job bytes, 0xCB52A4 and 0xCB52A5, are cleared (nobody runs).
        Result lateRunAndPress(Guest &g)
        {
            R5900Context *c = g.ctx();
            Cpu R{g, c};
            const uint32_t sp = g.sp() - 16u;
            if (!Guest::isPlainRam(sp, 16u))
                return Result::Declined;
            // footprint: the prologue (frame of 16: ra)
            R.s32(spr, sp);
            R.lui(v1, 0x59);
            g.write64(sp + 0, g.reg64(ra));
            R.lbu(v1, kKeeperHolds);

            // v1 is the gate's answer; it is joined at 0x91F2EC (v1 & 0xFF: the jobs run when it is 1)
            if (R(v1) == 0u)
            {
                J2_CALL(Result::Resumed, fnInPlay, 0x0091F30Cu);
                if (R(v0) == 0u)
                {
                    // not in play: v1 = 0 (delay slot), back to the join
                    R.clear(v1);
                    J2_BACK(Result::Resumed, 0x0091F31Cu, 0x0091F2ECu);
                }
                else
                {
                    R.lui(a0, 0xCB);
                    R.lui(v1, 0x59);
                    R.lbu(a0, kPossessionAge);
                    R.lbu(v1, kWarmupTicks);
                    R.slt(at, a0, v1);
                    if (R(at) == 0u)
                    {
                        // the warm-up is over: v1 = 1 (delay slot of the beql), back to the join
                        R.li(v1, 1);
                        J2_BACK(Result::Resumed, 0x0091F338u, 0x0091F2ECu);
                    }
                    else
                    {
                        // still warming up: v1 = 0 (delay slot), back to the join
                        R.clear(v1);
                        J2_BACK(Result::Resumed, 0x0091F340u, 0x0091F2ECu);
                    }
                }
            }
            else
            {
                R.clear(v1); // the keeper holds the ball: no jobs
            }
            R.andi(v1, v1, 0xFF); // 0x91F2EC
            if (R(v1) != 0u)
            {
                J2_CALL(Result::Resumed, fnBoxRunner, 0x0091F348u);
                J2_CALL(Result::Resumed, fnWidePresser, 0x0091F350u);
            }
            else
            {
                // nobody runs: both job bytes cleared
                R.lui(a0, 0xCB);
                R.lui(v1, 0xCB);
                R.sb(kBoxRunner, 0);
                R.sb(kWidePresser, 0);
            }
            // the epilogue (0x91F358)
            R.ld(ra, sp + 0);
            R.s32(spr, sp + 16u);
            c->branch_pc = 0x0091F35Cu;
            c->in_delay_slot = false;
            g.ret();
            return Result::Done;
        }

        // =============================================================================================================
        // 0x91F370 Pes6AiJob_LateBoxRunner (team job; no arguments)
        //   Chooses the midfielder of the team with the ball who makes the late run into the box (decision 20); his id
        //   goes into 0xCB52A4 (0 = nobody), the player's dispatcher does the rest.
        //   1. A runner is set and still in decision 20: he keeps the job, nothing else.
        //   2. Else the runner is cleared. Only when the team's level (0x591EEE) is below 4 and the ball is in the
        //      attacking zone (0x98F4A0 of the first record of the team with the ball).
        //   3. First scan, the team's 10 outfield records: on the pitch, keen (0x9041F0), role 10..23 (wings 15/16
        //      excluded by the role table at 0x92E790), his x * dir not past the midpoint of his side's most advanced man
        //      (0x591E80) and back x (0x591E88); roles 17..21 need a support class (0x90B990) of 1 or 2 and none of the
        //      three squad skill flags (a second 0x90B990 < 2 for them); roles 10..14 skip those tests. Then: already in
        //      decision 20 = he keeps it, no new order; else 0x905170 (always no here) must say no and he must be in
        //      decision 8 (holding his position): chosen. The first one chosen ends the scan (0x91F468 sees the byte).
        //   4. Second scan (nobody found): role 10..23, support class < 2, roles 17..23 with the skill flags and
        //      class > 0 tests, decision 8: chosen.
        //   5. Still nobody: the fallback. With his team's back count (0x904C00) >= the opponents' forward count
        //      (0x904D10) a dice of 1 in 5 x level (0x591EEE) triggers the scan; with fewer, it scans at once: of the
        //      on-pitch roles 10..23 with support class < 2, in decision 8, whose |x - offside line (0x591E90)| is the
        //      smallest below 13465 (52.6 m) the first one wins and ends it.
        struct BoxRunner
        {
            Guest &g;
            R5900Context *c;
            Cpu &R;
            uint32_t sp;

            // the epilogue (0x91F8AC; 0x91F478 and 0x91F6C0 do the same ld ra in a delay slot)
            Result leave()
            {
                R.ld(ra, sp + 0x40u);
                c->f[20] = g.read<float>(sp + 0);
                SET_GPR_VEC(c, s2, g.read<__m128i>((sp + 0x30u) & ~0xFu));
                SET_GPR_VEC(c, s1, g.read<__m128i>((sp + 0x20u) & ~0xFu));
                SET_GPR_VEC(c, s0, g.read<__m128i>((sp + 0x10u) & ~0xFu));
                R.s32(spr, sp + 0x50u);
                c->branch_pc = 0x0091F8C0u;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // The first scan's per-candidate test (0x91F480 .. 0x91F5F8); a0 = the record when entered.
            Flow firstScanCandidate()
            {
                J2_CALL(Flow::Stopped, fnKeenDice, 0x0091F480u);
                R.andi(v1, v0, 0xFF);
                if (R(v1) == 0u) // not keen
                {
                    J2_BACK(Flow::Stopped, 0x0091F48Cu, 0x0091F450u);
                    return Flow::Next;
                }
                R.lbu(a2, R.u32(s0) + kRole);
                R.slti(at, a2, 10);
                if (R(at) != 0u) // defender
                {
                    J2_BACK(Flow::Stopped, 0x0091F49Cu, 0x0091F450u);
                    return Flow::Next;
                }
                R.slti(at, a2, 24);
                if (R(at) == 0u) // forward
                {
                    J2_BACK(Flow::Stopped, 0x0091F4A8u, 0x0091F450u);
                    return Flow::Next;
                }
                // his x * dir must not be past the midpoint between his side's most advanced man and its back x
                R.lbu(a1, R.u32(s0) + kSide);
                R.lui(v1, 0x4000);
                R.mtc1(1, v1); // f1 = 2.0
                R.lui(a0, 0x59);
                R.lwc1(0, R.u32(s0) + kX);
                R.addiu(a0, a0, int32_t(kSides - 0x00590000u));
                R.sll(v1, a1, 2);
                R.addu(v1, a0, v1);
                R.lwc1(3, R.u32(v1) + kBackOff);
                R.lwc1(2, R.u32(v1) + kFrontOff);
                R.mul(0, 0, 20);  // x * dir
                R.add(2, 3, 2);   // back + front
                R.div(1, 2, 1);   // / 2
                R.mul(1, 20, 1);  // dir * midpoint
                if (!R.cle(0, 1))
                {
                    J2_BACK(Flow::Stopped, 0x0091F4F0u, 0x0091F450u);
                    return Flow::Next;
                }
                // the role table: roles 10..21 by 0x92E790
                R.addiu(v1, a2, -10);
                R.sltiu(at, v1, 12);
                if (R(at) == 0u) // roles 22, 23
                {
                    J2_BACK(Flow::Stopped, 0x0091F500u, 0x0091F450u);
                    return Flow::Next;
                }
                R.lui(a0, 0x93);
                R.sll(v1, v1, 2);
                R.addiu(a0, a0, int32_t(kRoleJump - 0x00930000u));
                R.addu(v1, v1, a0);
                const uint32_t target = R.lw(v1, R.u32(v1)); // jr v1 (a known case: checked at the entry)
                if (target == kCaseSkip)
                    return Flow::Next; // wings: no checkpoint (the jump goes to a label, not a branch)
                if (target == kCaseSupportCheck)
                {
                    // roles 17..21: a support class above 0, and none of the three skill flags
                    R.move(a0, s0);
                    J2_CALL(Flow::Stopped, fnSupportClass, 0x0091F528u);
                    R.andi(v1, v0, 0xFF);
                    if (R.i32(v1) > 0)
                    {
                        const int flag = squadSkillFlag(R, s0);
                        if (flag != 0)
                        {
                            static const uint32_t kBranch[3] = {0x0091F588u, 0x0091F59Cu, 0x0091F5B0u};
                            J2_BACK(Flow::Stopped, kBranch[flag - 1], 0x0091F450u);
                            return Flow::Next;
                        }
                    }
                    R.move(a0, s0);
                    J2_CALL(Flow::Stopped, fnSupportClass, 0x0091F5B8u);
                    R.andi(v1, v0, 0xFF);
                    R.slti(at, v1, 2);
                    if (R(at) == 0u) // support class 2
                    {
                        J2_BACK(Flow::Stopped, 0x0091F5C8u, 0x0091F450u);
                        return Flow::Next;
                    }
                }
                // 0x91F5D0: roles 10..14 join here
                R.lbu(a0, R.u32(s0) + kDecision);
                R.li(v1, kDecisionBoxRun);
                if (R(a0) == R(v1))
                {
                    // already running the late run: he keeps it, no new order
                    R.lbu(a0, R.u32(s0) + kId);
                    R.lui(v1, 0xCB);
                    R.sb(R.u32(v1) + 21156u, a0);
                    return Flow::Leave;
                }
                R.move(a0, s0);
                J2_CALL(Flow::Stopped, fnAlwaysNo, 0x0091F5E0u);
                if (R(v0) != 0u)
                {
                    J2_BACK(Flow::Stopped, 0x0091F5E8u, 0x0091F450u);
                    return Flow::Next;
                }
                R.lbu(a0, R.u32(s0) + kDecision);
                R.li(v1, kDecisionHold);
                if (R(a0) != R(v1)) // not holding his position
                {
                    J2_BACK(Flow::Stopped, 0x0091F5F8u, 0x0091F450u);
                    return Flow::Next;
                }
                // chosen: his id into the job byte, back to the check after the scan (0x91F468)
                R.lbu(a0, R.u32(s0) + kId);
                R.lui(v1, 0xCB);
                R.sb(R.u32(v1) + 21156u, a0);
                J2_BACK(Flow::Stopped, 0x0091F608u, 0x0091F468u);
                return Flow::Chosen;
            }

            // The second scan's per-candidate test (0x91F62C .. 0x91F760), s1 = the record. Flow::Chosen: his id
            // was written; Next: the loop tail at 0x91F698.
            Flow secondScanCandidate()
            {
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnOnPitch, 0x0091F62Cu);
                if (R(v0) == 0u)
                    return Flow::Next;
                R.lbu(v1, R.u32(s1) + kRole);
                R.slti(at, v1, 10);
                if (R(at) != 0u)
                    return Flow::Next;
                R.slti(at, v1, 24);
                if (R(at) == 0u)
                    return Flow::Next;
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnSupportClass, 0x0091F658u);
                R.andi(v1, v0, 0xFF);
                R.slti(at, v1, 2);
                if (R(at) == 0u)
                    return Flow::Next;
                R.lbu(v1, R.u32(s1) + kRole);
                R.slti(at, v1, 17);
                if (R(at) == 0u)
                {
                    // roles 17..23: the support class and the skill flags first (0x91F6C8)
                    R.move(a0, s1);
                    J2_CALL(Flow::Stopped, fnSupportClass, 0x0091F6C8u);
                    R.andi(v1, v0, 0xFF);
                    if (R.i32(v1) > 0)
                    {
                        const int flag = squadSkillFlag(R, s1);
                        if (flag != 0)
                        {
                            static const uint32_t kBranch[3] = {0x0091F728u, 0x0091F73Cu, 0x0091F750u};
                            J2_BACK(Flow::Stopped, kBranch[flag - 1], 0x0091F698u);
                            return Flow::Next;
                        }
                        J2_BACK(Flow::Stopped, 0x0091F758u, 0x0091F680u);
                    }
                    else
                    {
                        J2_BACK(Flow::Stopped, 0x0091F6D4u, 0x0091F680u);
                    }
                }
                // 0x91F680: holding his position = chosen
                R.lbu(a0, R.u32(s1) + kDecision);
                R.li(v1, kDecisionHold);
                if (R(a0) == R(v1))
                {
                    R.lbu(a0, R.u32(s1) + kId);
                    R.lui(v1, 0xCB);
                    R.sb(R.u32(v1) + 21156u, a0);
                    J2_BACK(Flow::Stopped, 0x0091F768u, 0x0091F6B0u);
                    return Flow::Chosen;
                }
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnAlwaysNo, 0x0091F690u);
                return Flow::Next;
            }

            // The fallback scan (0x91F7B4..0x91F86C), s1 = the record; Chosen / Next as above, Leave: chosen with the
            // id written (ends the job).
            Flow fallbackCandidate()
            {
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnOnPitch, 0x0091F7B4u);
                if (R(v0) == 0u)
                    return Flow::Next;
                R.lbu(v1, R.u32(s1) + kRole);
                R.slti(at, v1, 10);
                if (R(at) != 0u)
                    return Flow::Next;
                R.slti(at, v1, 24);
                if (R(at) == 0u)
                    return Flow::Next;
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnSupportClass, 0x0091F7E0u);
                R.andi(v1, v0, 0xFF);
                R.slti(at, v1, 2);
                if (R(at) == 0u)
                    return Flow::Next;
                // |offside line x - his x| below the best so far (s2, unsigned)
                R.lbu(a0, R.u32(s1) + kSide);
                R.lui(v1, 0x59);
                R.addiu(v1, v1, int32_t(kSides - 0x00590000u));
                R.lwc1(0, R.u32(s1) + kX);
                R.sll(a0, a0, 2);
                R.addu(v1, v1, a0);
                R.lwc1(1, R.u32(v1) + kLineOff);
                R.sub(0, 1, 0);
                R.truncTo(v1, 0);
                if (R.i32(v1) <= 0)
                    R.negu(v1, v1);
                R.sltu(at, v1, s2);
                if (R(at) == 0u)
                    return Flow::Next;
                R.move(s2, v1);
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnAlwaysNo, 0x0091F83Cu);
                if (R(v0) != 0u)
                    return Flow::Next;
                R.lbu(a0, R.u32(s1) + kDecision);
                R.li(v1, kDecisionHold);
                if (R(a0) != R(v1))
                    return Flow::Next;
                R.lbu(a0, R.u32(s1) + kId);
                R.lui(v1, 0xCB);
                R.sb(R.u32(v1) + 21156u, a0);
                return Flow::Leave;
            }

            Result run()
            {
                // footprint: the prologue (frame of 80: ra, s0-s2 as quadwords, f20)
                R.s32(spr, sp);
                R.lui(v1, 0xCB);
                g.write64(sp + 0x40u, g.reg64(ra));
                g.write128((sp + 0x30u) & ~0xFu, g.reg128(s2));
                g.write128((sp + 0x20u) & ~0xFu, g.reg128(s1));
                g.write128((sp + 0x10u) & ~0xFu, g.reg128(s0));
                g.write<float>(sp + 0, c->f[20]);

                // ---- 1. a runner is set and still in decision 20: he keeps the job
                R.lbu(v1, kBoxRunner);
                if (R(v1) != 0u)
                {
                    R.andi(a0, v1, 0xFF);
                    R.li(v1, 0xFF);
                    if (R(a0) == R(v1))
                        R.li(a1, 1);
                    else
                    {
                        R.li(v1, 23);
                        R.modulo(a1, a0, v1); // the record of his id
                    }
                    R.sll(v1, a1, 3);
                    R.lui(a0, 0x59);
                    R.addu(a1, v1, a1);
                    R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
                    R.sll(a1, a1, 6);
                    R.li(v1, kDecisionBoxRun);
                    R.addu(a0, a0, a1);
                    R.lbu(a0, R.u32(a0) + kDecision);
                    if (R(a0) == R(v1))
                        return leave();
                }

                // ---- 2. cleared; level below 4 and the ball in the attacking zone
                R.lui(v0, 0xCB);
                R.clear(a0);
                R.sb(R.u32(v0) + 21156u, 0); // (delay slot of the call) the runner is cleared
                J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F3E4u);
                R.lbu(a1, R.u32(v0) + kTeam);
                R.lui(v1, 0x59);
                R.addiu(v1, v1, int32_t(kTeamLevel - 0x00590000u));
                R.addu(v1, v1, a1);
                R.lbu(v1, R.u32(v1));
                R.slti(at, v1, 4);
                R.move(a0, v0); // (delay slot)
                if (R(at) == 0u)
                    return leave();
                J2_CALL(Result::Resumed, fnBallInAttackZone, 0x0091F40Cu);
                if (R(v0) == 0u)
                    return leave();

                // ---- 3. first scan over the team's 10 outfield records
                R.clear(a0);
                J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F41Cu);
                R.move(s0, v0);
                R.clear(s1);
                R.lh(v0, R.u32(v0) + kDir);
                R.mtc1(0, v0);
                R.cvtsw(20, 0); // f20 = the team's attacking direction (+-1)
                for (;;)
                {
                    R.move(a0, s0);
                    J2_CALL(Result::Resumed, fnOnPitch, 0x0091F43Cu);
                    if (R(v0) != 0u)
                    {
                        R.move(a0, s0); // (delay slot of the bnel)
                        const Flow f = firstScanCandidate();
                        if (f == Flow::Stopped)
                            return Result::Resumed;
                        if (f == Flow::Leave)
                            return leave();
                        if (f == Flow::Chosen)
                            break;
                    }
                    R.addiu(v1, s1, 1); // 0x91F450
                    R.andi(s1, v1, 0xFF);
                    R.slti(v1, s1, 10);
                    R.addiu(s0, s0, int32_t(kRecordStride));
                    if (R(v1) == 0u)
                        break;
                    J2_BACK(Result::Resumed, 0x0091F45Cu, 0x0091F43Cu);
                }
                R.lui(v1, 0xCB); // 0x91F468
                R.lbu(v1, kBoxRunner);
                if (R(v1) != 0u)
                    return leave(); // somebody was chosen
                R.clear(a0);        // (delay slot of the beql)

                // ---- 4. second scan, the same team
                J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F61Cu);
                R.move(s1, v0);
                R.clear(s0);
                for (;;)
                {
                    const Flow f = secondScanCandidate();
                    if (f == Flow::Stopped)
                        return Result::Resumed;
                    if (f == Flow::Chosen)
                        break; // the branch back to 0x91F6B0 skips the loop tail
                    R.addiu(v1, s0, 1); // 0x91F698
                    R.andi(s0, v1, 0xFF);
                    R.slti(v1, s0, 10);
                    R.addiu(s1, s1, int32_t(kRecordStride));
                    if (R(v1) == 0u)
                        break;
                    J2_BACK(Result::Resumed, 0x0091F6A4u, 0x0091F62Cu);
                }
                R.lui(v1, 0xCB); // 0x91F6B0
                R.lbu(v1, kBoxRunner);
                if (R(v1) != 0u)
                    return leave();
                R.clear(a0); // (delay slot of the beql)

                // ---- 5. the fallback
                R.li(s2, kMaxLineGap); // (delay slot of the call)
                J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F770u);
                R.lbu(a0, R.u32(v0) + kId);
                R.move(s1, v0);
                R.li(a1, 1);
                J2_CALL(Result::Resumed, fnBackCount, 0x0091F780u);
                R.lbu(a0, R.u32(s1) + kId);
                R.andi(s0, v0, 0xFF); // (delay slot) his team's back count
                J2_CALL(Result::Resumed, fnOpponentKeeper, 0x0091F78Cu);
                R.move(a0, v0);
                R.li(a1, 1);
                J2_CALL(Result::Resumed, fnForwardCount, 0x0091F798u);
                R.andi(v0, v0, 0xFF);
                R.slt(at, s0, v0);
                if (R(at) == 0u)
                {
                    // enough cover at the back: only a dice of 1 in 5 x level starts the scan
                    R.lbu(v1, R.u32(s1) + kTeam); // (delay slot of the beql)
                    R.lui(v0, 0x59);
                    R.addiu(v0, v0, int32_t(kTeamLevel - 0x00590000u));
                    R.addu(v0, v0, v1);
                    R.lbu(v1, R.u32(v0));
                    R.sll(v0, v1, 2);
                    R.addu(a0, v0, v1);
                    J2_CALL(Result::Resumed, fnRandom, 0x0091F89Cu);
                    if (R(v0) != 0u)
                        return leave();
                    J2_BACK(Result::Resumed, 0x0091F8A4u, 0x0091F7B0u);
                }
                R.clear(s0); // 0x91F7B0
                for (;;)
                {
                    const Flow f = fallbackCandidate();
                    if (f == Flow::Stopped)
                        return Result::Resumed;
                    if (f == Flow::Leave)
                        return leave();
                    R.addiu(v1, s0, 1); // 0x91F86C
                    R.andi(s0, v1, 0xFF);
                    R.slti(v1, s0, 10);
                    R.addiu(s1, s1, int32_t(kRecordStride));
                    if (R(v1) == 0u)
                        break;
                    J2_BACK(Result::Resumed, 0x0091F878u, 0x0091F7B4u);
                }
                return leave(); // 0x91F880 -> 0x91F8AC
            }
        };

        Result lateBoxRunner(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 0x50u;
            if (!Guest::isPlainRam(sp, 0x50u))
                return Result::Declined;
            for (uint32_t i = 0; i < 12u; ++i) // (a role target the recompiled switch does not know: the original runs)
            {
                const uint32_t label = g.read<uint32_t>(kRoleJump + 4u * i);
                if (label != kCaseSkip && label != kCaseSupportCheck && label != kCaseDecisionTest)
                    return Result::Declined;
            }
            Cpu R{g, c};
            BoxRunner J{g, c, R, sp};
            return J.run();
        }

        // =============================================================================================================
        // 0x91F8D0 Pes6AiJob_WidePresser (team job; no arguments)
        //   Chooses who of the team WITHOUT the ball (0x98EC40(1)) presses the build-up (decision 53); his id goes into
        //   0xCB52A5 (0 = nobody).
        //   1. The current presser is kept while his team still has no ball (0x591E67) and he is in decision 53; with
        //      the flag off his job is cleared and the rest runs anyway.
        //   2. The job is cleared. A CPU-kept first record (+0x24 = 1) at CPU level below 3 ends it; so does the ball
        //      being in the attacking zone (0x98F4A0).
        //   3. Up to three passes (s2 = 0..2) over the 10 outfield records: on the pitch, keen (0x9041F0), not role 15,
        //      16, 22, 23 nor below 10 nor 29 and up (so 10..14, 17..21 and 24..28; 24..28 only from pass 1, and a
        //      pass-1 candidate needs an attacker class (0x90B8B0) other than 2), and in a decision that may be
        //      pulled: 39 (man-marking, only in pass 2 and only when his man is rated below 3), 20, 53, 36, 8, or any
        //      other when 0x905170 (always no here) says no. In the early passes (below 2) his x * dir must not be
        //      behind his side's back x * dir. Cost = |z| (halved for roles 10..14) + |x - offside line| + |z - ball z|;
        //      the lowest cost wins (best starts at 0x7FFFFFFF, s3 = his id, 0xFF = none).
        //   4. Nobody in any pass: leave. Else 0xCB52A5 = the id of the record the winner's id leads to.
        struct WidePresser
        {
            Guest &g;
            R5900Context *c;
            Cpu &R;
            uint32_t sp;

            // the epilogue (0x91FDBC; 0x91F9A4 does the same ld ra in a delay slot)
            Result leave()
            {
                R.ld(ra, sp + 0x70u);
                SET_GPR_VEC(c, s6, g.read<__m128i>((sp + 0x60u) & ~0xFu));
                SET_GPR_VEC(c, s5, g.read<__m128i>((sp + 0x50u) & ~0xFu));
                SET_GPR_VEC(c, s4, g.read<__m128i>((sp + 0x40u) & ~0xFu));
                SET_GPR_VEC(c, s3, g.read<__m128i>((sp + 0x30u) & ~0xFu));
                SET_GPR_VEC(c, s2, g.read<__m128i>((sp + 0x20u) & ~0xFu));
                SET_GPR_VEC(c, s1, g.read<__m128i>((sp + 0x10u) & ~0xFu));
                SET_GPR_VEC(c, s0, g.read<__m128i>((sp + 0x00u) & ~0xFu));
                R.s32(spr, sp + 0x80u);
                c->branch_pc = 0x0091FDDCu;
                c->in_delay_slot = false;
                g.ret();
                return Result::Done;
            }

            // The cost tail (0x91FC14 on, the lowest cost wins): a1 holds the z part, a0 the side, f2 = z.
            Flow costTail()
            {
                R.lui(v1, 0x59);
                R.addiu(v1, v1, int32_t(kSides - 0x00590000u));
                R.lwc1(0, R.u32(s1) + kX);
                R.sll(a0, a0, 2);
                R.addu(v1, v1, a0);
                R.lwc1(1, R.u32(v1) + kLineOff);
                R.sub(0, 0, 1);
                R.truncTo(v1, 0);
                if (R.i32(v1) <= 0)
                {
                    R.negu(v1, v1);
                    R.addu(a0, a1, v1);
                }
                else
                    R.addu(a0, a1, v1); // |x - offside line| + the z part
                R.lw(v1, R.u32(gp) + uint32_t(kBallPtrGp));
                R.lwc1(0, R.u32(v1) + 0x18u);
                R.sub(0, 2, 0);
                R.truncTo(v1, 0);
                if (R.i32(v1) <= 0)
                {
                    R.negu(v1, v1);
                    R.addu(v1, a0, v1);
                }
                else
                    R.addu(v1, a0, v1); // + |z - ball z|
                R.sltu(at, v1, s5);
                if (R(at) != 0u)
                {
                    R.lbu(s3, R.u32(s1) + kId); // the best so far
                    R.move(s5, v1);
                }
                return Flow::Next;
            }

            // from the decision test (0x91FAAC) on: may this decision be pulled, and the cost
            Flow decisionStage()
            {
                R.lbu(a0, R.u32(s1) + kDecision); // 0x91FAAC
                R.li(v1, kDecisionMarkMan);
                if (R(a0) == R(v1))
                {
                    // man-marking: only in the last pass, when his man is rated below 3
                    R.li(v1, 2);
                    if (R(s0) != R(v1))
                        return Flow::Next;
                    R.lbu(v1, R.u32(s1) + kMarked);
                    if (R(v1) == 0u)
                        return Flow::Next;
                    R.andi(a0, v1, 0xFF);
                    R.li(v1, 0xFF);
                    if (R(a0) == R(v1))
                        R.li(a1, 1);
                    else
                    {
                        R.li(v1, 23);
                        R.modulo(a1, a0, v1);
                    }
                    R.sll(a0, a1, 3);
                    R.lui(v1, 0x59);
                    R.addu(a0, a0, a1);
                    R.addiu(v1, v1, int32_t(kRecords - 0x00590000u));
                    R.sll(a0, a0, 6);
                    R.addu(v1, v1, a0);
                    R.lbu(v1, R.u32(v1) + kThreat);
                    R.slti(at, v1, 3);
                    if (R(at) == 0u)
                        return Flow::Next;
                    R.slti(at, s0, 2); // (delay slot of the b to 0x91FB7C)
                }
                else
                {
                    bool always = false;
                    static const uint8_t kWelcome[4] = {kDecisionBoxRun, kDecisionPress, kDecisionRest, kDecisionHold};
                    for (uint8_t d : kWelcome)
                    {
                        R.li(v1, d);
                        if (R(a0) == R(v1))
                        {
                            always = true;
                            break;
                        }
                    }
                    if (!always)
                    {
                        R.move(a0, s1); // (delay slot of the b to 0x91FB68)
                        J2_CALL(Flow::Stopped, fnAlwaysNo, 0x0091FB68u);
                        if (R(v0) != 0u)
                            return Flow::Next;
                    }
                    R.slti(at, s0, 2); // 0x91FB78
                }
                // 0x91FB7C: in the early passes (below 2) his x * dir must not be behind his side's back x * dir
                if (R(at) != 0u)
                {
                    R.lbu(a0, R.u32(s1) + kSide);
                    R.mtc1(1, s6);
                    R.lui(v1, 0x59);
                    R.cvtsw(2, 1); // f2 = the first record's dir
                    R.addiu(v1, v1, int32_t(kSides - 0x00590000u));
                    R.sll(a0, a0, 2);
                    R.addu(v1, v1, a0);
                    R.lwc1(0, R.u32(s1) + kX);
                    R.lwc1(1, R.u32(v1) + kBackOff);
                    R.mul(0, 0, 2);
                    R.mul(1, 1, 2);
                    if (!R.cle(0, 1))
                        return Flow::Next;
                }
                // 0x91FBBC: the z part of the cost: |z| / 2 for roles 10..14, |z| for the others
                R.lbu(a0, R.u32(s1) + kRole);
                R.slti(v1, a0, 10);
                bool halved = false;
                if (R(v1) == 0u)
                {
                    R.slti(at, a0, 15);
                    halved = R(at) != 0u;
                }
                if (halved)
                {
                    R.lwc1(2, R.u32(s1) + kZ);
                    R.truncTo(v1, 2);
                    if (R.i32(v1) <= 0)
                    {
                        R.negu(v1, v1);
                        R.sra(a1, v1, 1);
                    }
                    else
                        R.sra(a1, v1, 1);
                    if (!(R.i32(v1) >= 0)) // (only for -2^31)
                    {
                        R.addiu(v1, v1, 1);
                        R.sra(a1, v1, 1);
                    }
                    R.lbu(a0, R.u32(s1) + kSide);
                }
                else
                {
                    R.lwc1(2, R.u32(s1) + kZ); // 0x91FD90
                    R.truncTo(a1, 2);
                    if (R.i32(a1) <= 0)
                        R.negu(a1, a1);
                    R.lbu(a0, R.u32(s1) + kSide); // (delay slot)
                    J2_BACK(Flow::Stopped, 0x0091FDB4u, 0x0091FC14u);
                }
                return costTail();
            }

            // One candidate of a pass (0x91F9EC .. 0x91FC98), s1 = the record, s0 = the pass
            Flow candidate()
            {
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnOnPitch, 0x0091F9ECu);
                if (R(v0) == 0u)
                    return Flow::Next;
                R.move(a0, s1);
                J2_CALL(Flow::Stopped, fnKeenDice, 0x0091F9FCu);
                R.andi(v1, v0, 0xFF);
                if (R(v1) == 0u)
                    return Flow::Next;
                R.lbu(a0, R.u32(s1) + kRole);
                R.slti(at, a0, 10);
                if (R(at) != 0u) // defender
                    return Flow::Next;
                static const uint8_t kExcluded[4] = {15, 16, 22, 23}; // wide men and the roles at 22/23
                for (uint8_t role : kExcluded)
                {
                    R.li(v1, role);
                    if (R(a0) == R(v1))
                        return Flow::Next;
                }
                R.slti(at, a0, 29);
                if (R(at) == 0u) // forward
                    return Flow::Next;
                R.slti(v1, a0, 24);
                if (R(v1) != 0u)
                {
                    // roles 10..14 and 17..21: 0x91FD28
                    R.move(a0, s1);
                    R.li(a1, 1);
                    J2_CALL(Flow::Stopped, fnAttackerClass, 0x0091FD2Cu);
                    R.andi(a0, v0, 0xFF);
                    R.li(v1, 2);
                    if (R(a0) == R(v1))
                    {
                        J2_BACK(Flow::Stopped, 0x0091FD3Cu, 0x0091FC98u);
                        return Flow::Next;
                    }
                    R.lbu(a0, R.u32(s1) + kRole);
                    static const uint8_t kWelcomeRole[4] = {13, 11, 20, 18};
                    bool welcomeRole = false;
                    for (uint8_t role : kWelcomeRole)
                    {
                        R.li(v1, role);
                        if (R(a0) == R(v1))
                        {
                            welcomeRole = true;
                            break;
                        }
                    }
                    if (welcomeRole && R(s0) == 0u)
                    {
                        J2_BACK(Flow::Stopped, 0x0091FD80u, 0x0091FC98u);
                        return Flow::Next;
                    }
                    J2_BACK(Flow::Stopped, welcomeRole ? 0x0091FD88u : 0x0091FD78u, 0x0091FAACu);
                    return decisionStage();
                }
                // roles 24..28 (not in pass 0)
                if (R(s0) == 0u)
                    return Flow::Next;
                R.move(a0, s1);
                R.li(a1, 1);
                J2_CALL(Flow::Stopped, fnAttackerClass, 0x0091FA74u);
                R.andi(a0, v0, 0xFF);
                R.li(v1, 1);
                if (R(a0) == R(v1))
                {
                    R.slti(at, s0, 2); // attacker class 1: not in pass 1
                    if (R(at) != 0u)
                        return Flow::Next;
                }
                else
                {
                    R.li(v1, 2);
                    if (R(a0) == R(v1)) // attacker class 2
                        return Flow::Next;
                }
                return decisionStage();
            }

            Result run()
            {
                // footprint: the prologue (frame of 128: ra, s0-s6 as quadwords)
                R.s32(spr, sp);
                R.li(a0, 1);
                g.write64(sp + 0x70u, g.reg64(ra));
                g.write128((sp + 0x60u) & ~0xFu, g.reg128(s6));
                g.write128((sp + 0x50u) & ~0xFu, g.reg128(s5));
                g.write128((sp + 0x40u) & ~0xFu, g.reg128(s4));
                g.write128((sp + 0x30u) & ~0xFu, g.reg128(s3));
                g.write128((sp + 0x20u) & ~0xFu, g.reg128(s2));
                g.write128((sp + 0x10u) & ~0xFu, g.reg128(s1));
                g.write128((sp + 0x00u) & ~0xFu, g.reg128(s0)); // (delay slot of the call)
                J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F8F4u);

                // ---- 1. the current presser keeps the job while his team has no ball and he is in decision 53
                R.lui(v1, 0xCB);
                R.lbu(v1, kWidePresser);
                R.move(a0, v0); // (delay slot)
                if (R(v1) != 0u)
                {
                    R.andi(a0, v1, 0xFF);
                    R.li(v1, 0xFF);
                    if (R(a0) == R(v1))
                        R.li(a1, 1);
                    else
                    {
                        R.li(v1, 23);
                        R.modulo(a1, a0, v1); // the record of his id
                    }
                    R.sll(v1, a1, 3);
                    R.lui(a0, 0x59);
                    R.addu(a1, v1, a1);
                    R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
                    R.sll(a1, a1, 6);
                    R.lui(v1, 0x59);
                    R.addu(a0, a0, a1);
                    R.addiu(v1, v1, int32_t(kNotHavingBall - 0x00590000u));
                    R.lbu(a1, R.u32(a0) + kTeam);
                    R.addu(v1, v1, a1);
                    R.lbu(v1, R.u32(v1));
                    if (R(v1) == 0u)
                    {
                        // his team has the ball now: his job is cleared (delay slot) and the rest runs
                        R.lui(v1, 0xCB);
                        R.sb(kWidePresser, 0);
                        J2_BACK(Result::Resumed, 0x0091F9B0u, 0x0091F978u);
                    }
                    else
                    {
                        R.lbu(a1, R.u32(a0) + kDecision);
                        R.li(v1, kDecisionPress);
                        if (R(a1) == R(v1))
                            return leave(); // still pressing
                    }
                }

                // ---- 2. cleared; a CPU-kept first record at a low CPU level, or the ball in the attacking zone: end
                R.lui(v1, 0xCB); // 0x91F978
                R.li(a1, 1);
                R.sb(kWidePresser, 0);
                R.lbu(v1, R.u32(a0) + kCpuKept);
                bool cpuLow = false;
                if (R(v1) == R(a1))
                {
                    R.lui(v1, 0x59);
                    R.lbu(v1, kCpuLevel);
                    R.slti(at, v1, 3);
                    cpuLow = R(at) != 0u;
                }
                if (cpuLow)
                    return leave();
                R.lh(s6, R.u32(a0) + kDir); // (delay slot of the call): s6 = the record's dir
                J2_CALL(Result::Resumed, fnBallInAttackZone, 0x0091F9B8u);
                if (R(v0) != 0u)
                    return leave();

                // ---- 3. up to three passes, each over the 10 outfield records
                R.lui(v0, 0x7FFF);
                R.u64(s3, 0xFF); // daddiu s3, zero, 0xFF: nobody yet
                R.ori(s5, v0, 0xFFFF); // the best cost so far
                R.clear(s2);
                for (;;)
                {
                    R.li(a0, 1); // (delay slot of the call)
                    J2_CALL(Result::Resumed, fnRecordsOf, 0x0091F9D8u);
                    R.move(s1, v0);
                    R.clear(s4);
                    R.andi(s0, s2, 0xFF);
                    for (;;)
                    {
                        const Flow f = candidate();
                        if (f == Flow::Stopped)
                            return Result::Resumed;
                        R.addiu(v1, s4, 1); // 0x91FC98
                        R.andi(s4, v1, 0xFF);
                        R.slti(v1, s4, 10);
                        R.addiu(s1, s1, int32_t(kRecordStride)); // (delay slot)
                        if (R(v1) == 0u)
                            break;
                        J2_BACK(Result::Resumed, 0x0091FCA4u, 0x0091F9ECu);
                    }
                    R.andi(a0, s3, 0xFF);
                    R.li(v1, 0xFF);
                    if (R(a0) != R(v1))
                        break; // somebody found
                    R.addiu(v1, s2, 1);
                    R.andi(s2, v1, 0xFF);
                    R.slti(v1, s2, 3);
                    if (R(v1) == 0u)
                        break; // three passes, nobody
                    J2_BACK(Result::Resumed, 0x0091FCC8u, 0x0091F9D8u);
                }

                // ---- 4. the winner's record gives the job byte
                R.li(v1, 0xFF); // 0x91FCD0
                if (R(a0) == R(v1))
                    return leave();
                R.li(v1, 23);
                R.modulo(a1, a0, v1);
                R.sll(v1, a1, 3);
                R.lui(a0, 0x59);
                R.addu(a1, v1, a1);
                R.addiu(a0, a0, int32_t(kRecords - 0x00590000u));
                R.sll(a1, a1, 6);
                R.lui(v1, 0xCB);
                R.addu(a0, a0, a1);
                R.lbu(a0, R.u32(a0) + kId);
                R.sb(R.u32(v1) + 21157u, a0);
                return leave();
            }
        };

        Result widePresser(Guest &g)
        {
            R5900Context *c = g.ctx();
            const uint32_t sp = g.sp() - 0x80u;
            if (!Guest::isPlainRam(sp, 0x80u))
                return Result::Declined;
            Cpu R{g, c};
            WidePresser J{g, c, R, sp};
            return J.run();
        }
#undef J2_CALL
#undef J2_BACK
    }

    void addJobs2Rewrites()
    {
        auto job = [](const char *name, uint32_t addr, RewriteFn fn) {
            Rewrite r{name, "j2x", addr, fn, false, 4000000, 200000, 1024, 0, {}};
            r.image = "training_free";
            r.wholeRam = true;
            add(r);
        };
        job("Pes6AiJob_LateRunAndPress", 0x0091F2D0u, &lateRunAndPress);
        job("Pes6AiJob_LateBoxRunner", 0x0091F370u, &lateBoxRunner);
        job("Pes6AiJob_WidePresser", 0x0091F8D0u, &widePresser);
    }
}
